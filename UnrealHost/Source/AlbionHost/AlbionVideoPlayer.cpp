#include "AlbionVideoPlayer.h"
#include "AlbionAudioComponent.h"
#include "AlbionBnkFileSystem.h"
#include "AlbionHostBridge.h"
#include "Engine/Texture2D.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "TextureResource.h"

FAlbionVideoPlayer::~FAlbionVideoPlayer()
{
    Stop();
}

void FAlbionVideoPlayer::Stop()
{
    if (BinkHandle)
    {
        FAlbionHostBridge::Get().BinkClose(BinkHandle);
        BinkHandle = nullptr;
    }
    if (UTexture2D* Tex = VideoTexture.Get())
    {
        Tex->RemoveFromRoot();
    }
    VideoTexture.Reset();
    VideoWidth = 0;
    VideoHeight = 0;
    FrameClock = 0.0;
    PlayClock = 0.0;
    CurrentMovieName.Reset();
}

bool FAlbionVideoPlayer::Skip(const FString& Reason)
{
    if (!BinkHandle)
    {
        return false;
    }
    Stop();
    const uint32 Retired = FAlbionHostBridge::Get().FinishMovie();
    UE_LOG(LogAlbionHost, Display, TEXT("[Video] Skipped (%s); retired guest player=0x%08X"), *Reason, Retired);
    return true;
}

bool FAlbionVideoPlayer::StartMovie(const TArray<uint8>& Data, const FString& Name, UAlbionAudioComponent* AudioComp)
{
    Stop();
    if (AudioComp) AudioComp->ClearVideoAudio();

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.HasBinkDecoder() || Data.Num() == 0)
    {
        return false;
    }

    FString Err;
    BinkHandle = Bridge.BinkOpen(Data.GetData(), Data.Num(), Err);
    if (!BinkHandle)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Video] BinkOpen failed for %s: %s"), *Name, *Err);
        return false;
    }

    int32 Frames = 0, FpsNum = 30, FpsDen = 1;
    Bridge.BinkInfo(BinkHandle, VideoWidth, VideoHeight, Frames, FpsNum, FpsDen);
    if (VideoWidth <= 0 || VideoHeight <= 0)
    {
        Stop();
        return false;
    }

    FrameSeconds = (FpsNum > 0 && FpsDen > 0) ? (static_cast<double>(FpsDen) / static_cast<double>(FpsNum)) : (1.0 / 30.0);
    FrameClock = FrameSeconds; // Decode first frame immediately
    PlayClock = 0.0;
    CurrentMovieName = Name;

    // Select first audio track if available
    const int32 TrackCount = Bridge.BinkAudioTrackCount(BinkHandle);
    if (TrackCount > 0)
    {
        const int32 FirstId = Bridge.BinkAudioTrackId(BinkHandle, 0);
        if (FirstId >= 0)
        {
            Bridge.BinkSelectAudio(BinkHandle, &FirstId, 1);
        }
    }

    PlaneY.SetNumUninitialized(VideoWidth * VideoHeight);
    PlaneU.SetNumUninitialized(((VideoWidth + 1) / 2) * ((VideoHeight + 1) / 2));
    PlaneV.SetNumUninitialized(((VideoWidth + 1) / 2) * ((VideoHeight + 1) / 2));
    BgraBuffer.SetNumZeroed(VideoWidth * VideoHeight * 4);
    AudioScratch.SetNumUninitialized(4096 * 2);

    UTexture2D* NewTex = UTexture2D::CreateTransient(VideoWidth, VideoHeight, PF_B8G8R8A8);
    if (NewTex)
    {
        NewTex->AddToRoot();
        NewTex->SRGB = true;
        NewTex->UpdateResource();
        VideoTexture = NewTex;
    }

    UE_LOG(LogAlbionHost, Display, TEXT("[Video] Started '%s' (%dx%d, %d frames, %.2f fps, tracks=%d)"),
        *Name, VideoWidth, VideoHeight, Frames, 1.0 / FrameSeconds, TrackCount);
    return true;
}

void FAlbionVideoPlayer::UploadFrameToTexture(int32 ChromaW, int32 ChromaH)
{
    UTexture2D* Tex = VideoTexture.Get();
    if (!Tex || VideoWidth <= 0 || VideoHeight <= 0 || ChromaW <= 0 || ChromaH <= 0) return;

    // BT.601 YUV420p -> BGRA8
    uint8* Dst = BgraBuffer.GetData();
    const uint8* YData = PlaneY.GetData();
    const uint8* UData = PlaneU.GetData();
    const uint8* VData = PlaneV.GetData();

    for (int32 y = 0; y < VideoHeight; ++y)
    {
        const int32 Cy = FMath::Min(y >> 1, ChromaH - 1);
        const uint8* YRow = YData + y * VideoWidth;
        const uint8* URow = UData + Cy * ChromaW;
        const uint8* VRow = VData + Cy * ChromaW;
        uint8* OutRow = Dst + y * VideoWidth * 4;

        for (int32 x = 0; x < VideoWidth; ++x)
        {
            const int32 Cx = FMath::Min(x >> 1, ChromaW - 1);
            const int32 C = static_cast<int32>(YRow[x]) - 16;
            const int32 D = static_cast<int32>(URow[Cx]) - 128;
            const int32 E = static_cast<int32>(VRow[Cx]) - 128;

            const int32 R = FMath::Clamp((298 * C + 409 * E + 128) >> 8, 0, 255);
            const int32 G = FMath::Clamp((298 * C - 100 * D - 208 * E + 128) >> 8, 0, 255);
            const int32 B = FMath::Clamp((298 * C + 516 * D + 128) >> 8, 0, 255);

            OutRow[x * 4 + 0] = static_cast<uint8>(B);
            OutRow[x * 4 + 1] = static_cast<uint8>(G);
            OutRow[x * 4 + 2] = static_cast<uint8>(R);
            OutRow[x * 4 + 3] = 255;
        }
    }

    if (FTexturePlatformData* PlatformData = Tex->GetPlatformData())
    {
        if (PlatformData->Mips.Num() > 0)
        {
            void* MipData = PlatformData->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
            if (MipData)
            {
                FMemory::Memcpy(MipData, BgraBuffer.GetData(), BgraBuffer.Num());
                PlatformData->Mips[0].BulkData.Unlock();
                Tex->UpdateResource();
            }
        }
    }
}

void FAlbionVideoPlayer::Tick(double DeltaSeconds, const FString& GameDirectory, FAlbionBnkFileSystem* BnkFs, UAlbionAudioComponent* AudioComp)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp())
    {
        if (BinkHandle) Stop();
        return;
    }

    uint32 Gen = 0;
    const FString ReqName = Bridge.GetRequestedVideoName(Gen);
    if (Gen != 0 && Gen != LastRequestGen)
    {
        LastRequestGen = Gen;
        TArray<uint8> MovieBytes;

        if (!ReqName.IsEmpty())
        {
            // Try loose disk file under GameDirectory first, then BNK filesystem
            FString CleanName = ReqName;
            CleanName.ReplaceInline(TEXT("\\"), TEXT("/"));
            if (CleanName.StartsWith(TEXT("game:/"), ESearchCase::IgnoreCase)) CleanName.RightChopInline(6);
            while (CleanName.StartsWith(TEXT("/"))) CleanName.RightChopInline(1);

            const TArray<FString> Candidates = {
                FPaths::Combine(GameDirectory, CleanName),
                FPaths::Combine(GameDirectory, TEXT("data"), CleanName),
                FPaths::Combine(GameDirectory, TEXT("data"), TEXT("art"), TEXT("videos"), FPaths::GetCleanFilename(CleanName)),
            };
            for (const FString& DiskCand : Candidates)
            {
                if (FFileHelper::LoadFileToArray(MovieBytes, *DiskCand))
                {
                    break;
                }
            }
            if (MovieBytes.Num() == 0 && BnkFs && BnkFs->IsMounted())
            {
                if (!BnkFs->ReadFile(CleanName, MovieBytes))
                {
                    BnkFs->ReadFile(TEXT("data/art/videos/") + FPaths::GetCleanFilename(CleanName), MovieBytes);
                }
            }
        }

        if (MovieBytes.Num() == 0)
        {
            uint32 BytesGen = 0;
            Bridge.GetRequestedVideoBytes(MovieBytes, BytesGen);
        }

        if (MovieBytes.Num() > 0)
        {
            StartMovie(MovieBytes, ReqName.IsEmpty() ? TEXT("<embedded.bik>") : ReqName, AudioComp);
        }
        else
        {
            // If we could not locate the movie, retire it so the guest never stalls waiting for it!
            UE_LOG(LogAlbionHost, Warning, TEXT("[Video] Could not resolve requested movie '%s' — finishing immediately"), *ReqName);
            Bridge.FinishMovie();
        }
    }

    if (!BinkHandle)
    {
        return;
    }

    // If guest retired the movie on its own, stop cleanly
    if (Bridge.GetMovieState() == 0u)
    {
        Stop();
        return;
    }

    PlayClock += DeltaSeconds;
    FrameClock += DeltaSeconds;

    int32 Decoded = 0;
    while (FrameClock >= FrameSeconds && Decoded < 4)
    {
        FrameClock -= FrameSeconds;
        int32 Desc[4] = {};
        if (!Bridge.BinkNextFrame(
            BinkHandle,
            PlaneY.GetData(), PlaneY.Num(),
            PlaneU.GetData(), PlaneU.Num(),
            PlaneV.GetData(), PlaneV.Num(),
            Desc))
        {
            Stop();
            Bridge.FinishMovie();
            UE_LOG(LogAlbionHost, Display, TEXT("[Video] Movie finished naturally"));
            return;
        }

        UploadFrameToTexture(Desc[2], Desc[3]);
        if (AudioComp)
        {
            const int32 AudioFrames = Bridge.BinkTakeAudio(BinkHandle, AudioScratch.GetData(), 4096);
            if (AudioFrames > 0)
            {
                AudioComp->PushVideoAudioStereo(AudioScratch.GetData(), AudioFrames);
            }
        }
        ++Decoded;
    }
}
