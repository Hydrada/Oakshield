#include "AlbionAudioComponent.h"
#include "AlbionHostBridge.h"

namespace
{
    inline float SwapBigEndianFloat(float In)
    {
        uint32 Bits = 0;
        FMemory::Memcpy(&Bits, &In, sizeof(uint32));
        Bits = BYTESWAP_ORDER32(Bits);
        float Out = 0.0f;
        FMemory::Memcpy(&Out, &Bits, sizeof(float));
        return Out;
    }
}

UAlbionAudioComponent::UAlbionAudioComponent(const FObjectInitializer& ObjectInitializer)
    : Super(ObjectInitializer)
{
    PrimaryComponentTick.bCanEverTick = false;
    // Do NOT auto-activate during actor construction before refii_runtime.dll is loaded;
    // AAlbionWorldActor::BeginPlay explicitly attaches and starts audio after EnsureGuestBooted().
    bAutoActivate = false;
    bAllowSpatialization = false;
    bIsUISound = true;
}

UAlbionAudioComponent::~UAlbionAudioComponent()
{
    if (bConsumerAttached.Load())
    {
        FAlbionHostBridge::Get().SetAudioConsumerAttached(false);
        bConsumerAttached.Store(false);
    }
}

void UAlbionAudioComponent::AttachToGuestRing()
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (Bridge.HasRuntimeAudioRing())
    {
        Bridge.SetAudioConsumerAttached(true);
        const bool bPrev = bConsumerAttached.Exchange(true);
        if (!bPrev)
        {
            UE_LOG(LogAlbionHost, Display, TEXT("[Audio] Attached consumer to guest 48kHz PCM ring (rate=%u, spf=%u)"),
                Bridge.AudioSampleRate(), Bridge.AudioSamplesPerFrame());
        }
    }
}

bool UAlbionAudioComponent::Init(int32& SampleRate)
{
    NumChannels = 2;
    SampleRate = static_cast<int32>(FAlbionHostBridge::GuestAudioSampleRate);
    ActiveSampleRate.Store(SampleRate);
    ActiveChannels.Store(NumChannels);

    PlanarScratch.SetNumZeroed(FAlbionHostBridge::GuestAudioFloatsPerFrame * 4);
    PendingStereo.Reserve(4096 * 2);
    PendingReadPos = 0;

    AttachToGuestRing();
    UE_LOG(LogAlbionHost, Display, TEXT("[Audio] UAlbionAudioComponent::Init (rate=%d, ch=%d, hasRing=%s, attached=%s)"),
        SampleRate, NumChannels,
        FAlbionHostBridge::Get().HasRuntimeAudioRing() ? TEXT("yes") : TEXT("no"),
        bConsumerAttached.Load() ? TEXT("yes") : TEXT("no"));
    return true;
}

void UAlbionAudioComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    if (bConsumerAttached.Load())
    {
        FAlbionHostBridge::Get().SetAudioConsumerAttached(false);
        bConsumerAttached.Store(false);
    }
    Super::EndPlay(EndPlayReason);
}

FAlbionAudioTelemetry UAlbionAudioComponent::GetTelemetry() const
{
    FAlbionAudioTelemetry T;
    T.Callbacks = CallbackCount.Load();
    T.FramesPulled = FramesPulled.Load();
    T.TotalSamplesOut = TotalSamplesOut.Load();
    T.NonZeroSamplesOut = NonZeroSamplesOut.Load();
    T.VideoNonZeroSamples = VideoNonZeroSamples.Load();
    T.NonFiniteSanitized = NonFiniteSanitized.Load();
    T.PeakAbs = PeakAbs.Load();
    T.RecentRms = RecentRms.Load();
    T.SampleRate = ActiveSampleRate.Load();
    T.Channels = ActiveChannels.Load();
    T.bConsumerAttached = bConsumerAttached.Load();
    return T;
}

void UAlbionAudioComponent::PushVideoAudioStereo(const float* InterleavedStereo, int32 NumFrames)
{
    if (!InterleavedStereo || NumFrames <= 0) return;
    FScopeLock Lock(&VideoAudioLock);
    if (VideoAudioReadPos > 0 && VideoAudioReadPos >= VideoAudioQueue.Num())
    {
        VideoAudioQueue.Reset();
        VideoAudioReadPos = 0;
    }
    const int32 MaxQueuedSamples = 48000 * 2 * 2; // 2s cap
    if (VideoAudioQueue.Num() - VideoAudioReadPos < MaxQueuedSamples)
    {
        const int32 Base = VideoAudioQueue.Num();
        VideoAudioQueue.AddUninitialized(NumFrames * 2);
        FMemory::Memcpy(VideoAudioQueue.GetData() + Base, InterleavedStereo, NumFrames * 2 * sizeof(float));
    }
}

void UAlbionAudioComponent::ClearVideoAudio()
{
    FScopeLock Lock(&VideoAudioLock);
    VideoAudioQueue.Reset();
    VideoAudioReadPos = 0;
}

int32 UAlbionAudioComponent::OnGenerateAudio(float* OutAudio, int32 NumSamples)
{
    CallbackCount += 1;
    FMemory::Memzero(OutAudio, NumSamples * sizeof(float));

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!bConsumerAttached.Load() && Bridge.HasRuntimeAudioRing())
    {
        Bridge.SetAudioConsumerAttached(true);
        bConsumerAttached.Store(true);
    }

    const int32 NeededStereoSamples = NumSamples; // interleaved L,R
    const int32 AvailableGuest = PendingStereo.Num() - PendingReadPos;

    if (AvailableGuest < NeededStereoSamples && Bridge.HasRuntimeAudioRing())
    {
        // Compact pending buffer
        if (PendingReadPos > 0)
        {
            const int32 Rem = PendingStereo.Num() - PendingReadPos;
            if (Rem > 0)
            {
                FMemory::Memmove(PendingStereo.GetData(), PendingStereo.GetData() + PendingReadPos, Rem * sizeof(float));
            }
            PendingStereo.SetNum(Rem, EAllowShrinking::No);
            PendingReadPos = 0;
        }

        // Pull up to 4 frames (4 * 256 = 1024 stereo frames) from guest audio ring
        constexpr uint32 MaxPullFrames = 4;
        const uint32 Pulled = Bridge.PopAudioFrames(PlanarScratch.GetData(), MaxPullFrames);
        if (Pulled > 0)
        {
            FramesPulled += Pulled;
            const bool bMuted = bGuestAudioMuted.Load();
            constexpr uint32 SPF = FAlbionHostBridge::GuestAudioSamplesPerFrame;
            constexpr float CenterWeight = 0.70710678f;
            constexpr float SurroundWeight = 0.70710678f;
            constexpr float LfeWeight = 0.5f;

            const int32 Base = PendingStereo.Num();
            PendingStereo.AddUninitialized(static_cast<int32>(Pulled * SPF * 2));
            float* Dst = PendingStereo.GetData() + Base;

            uint64 LocalNonFinite = 0;
            auto SafeBeSample = [&LocalNonFinite](float Raw) -> float
            {
                const float V = SwapBigEndianFloat(Raw);
                if (!FMath::IsFinite(V) || FMath::Abs(V) > 16.0f)
                {
                    ++LocalNonFinite;
                    return 0.0f;
                }
                return V;
            };

            for (uint32 f = 0; f < Pulled; ++f)
            {
                const float* Frame = PlanarScratch.GetData() + f * FAlbionHostBridge::GuestAudioFloatsPerFrame;
                const float* FL  = Frame + 0 * SPF;
                const float* FR  = Frame + 1 * SPF;
                const float* FC  = Frame + 2 * SPF;
                const float* LFE = Frame + 3 * SPF;
                const float* BL  = Frame + 4 * SPF;
                const float* BR  = Frame + 5 * SPF;

                for (uint32 s = 0; s < SPF; ++s)
                {
                    if (bMuted)
                    {
                        *Dst++ = 0.0f;
                        *Dst++ = 0.0f;
                    }
                    else
                    {
                        const float C = SafeBeSample(FC[s]) * CenterWeight;
                        const float Sub = SafeBeSample(LFE[s]) * LfeWeight;
                        const float L = SafeBeSample(FL[s]) + C + Sub + SafeBeSample(BL[s]) * SurroundWeight;
                        const float R = SafeBeSample(FR[s]) + C + Sub + SafeBeSample(BR[s]) * SurroundWeight;
                        *Dst++ = FMath::Clamp(L * 0.7f, -1.0f, 1.0f);
                        *Dst++ = FMath::Clamp(R * 0.7f, -1.0f, 1.0f);
                    }
                }
            }
            if (LocalNonFinite > 0)
            {
                NonFiniteSanitized += LocalNonFinite;
            }
        }
    }

    const int32 CopyCount = FMath::Min(NeededStereoSamples, PendingStereo.Num() - PendingReadPos);
    if (CopyCount > 0)
    {
        FMemory::Memcpy(OutAudio, PendingStereo.GetData() + PendingReadPos, CopyCount * sizeof(float));
        PendingReadPos += CopyCount;
    }

    // Mix Bink video audio if present
    {
        FScopeLock Lock(&VideoAudioLock);
        const int32 VidAvail = VideoAudioQueue.Num() - VideoAudioReadPos;
        const int32 VidMix = FMath::Min(NeededStereoSamples, VidAvail);
        uint64 VidNonZero = 0;
        for (int32 i = 0; i < VidMix; ++i)
        {
            const float V = VideoAudioQueue[VideoAudioReadPos + i];
            if (FMath::Abs(V) > 1e-5f) ++VidNonZero;
            OutAudio[i] = FMath::Clamp(OutAudio[i] + V, -1.0f, 1.0f);
        }
        if (VidNonZero > 0)
        {
            VideoNonZeroSamples += VidNonZero;
        }
        VideoAudioReadPos += VidMix;
        if (VideoAudioReadPos > 16384 && VideoAudioReadPos * 2 >= VideoAudioQueue.Num())
        {
            const int32 Rem = VideoAudioQueue.Num() - VideoAudioReadPos;
            if (Rem > 0)
            {
                FMemory::Memmove(VideoAudioQueue.GetData(), VideoAudioQueue.GetData() + VideoAudioReadPos, Rem * sizeof(float));
            }
            VideoAudioQueue.SetNum(Rem, EAllowShrinking::No);
            VideoAudioReadPos = 0;
        }
    }

    // Objective PCM verification telemetry on the final mixed output handed to XAudio2/WASAPI
    uint64 BlockNonZero = 0;
    float BlockPeak = 0.0f;
    double SumSq = 0.0;
    for (int32 i = 0; i < NumSamples; ++i)
    {
        const float A = FMath::Abs(OutAudio[i]);
        if (A > 1e-5f) ++BlockNonZero;
        if (A > BlockPeak) BlockPeak = A;
        SumSq += static_cast<double>(OutAudio[i]) * static_cast<double>(OutAudio[i]);
    }
    TotalSamplesOut += static_cast<uint64>(NumSamples);
    if (BlockNonZero > 0)
    {
        NonZeroSamplesOut += BlockNonZero;
    }
    if (BlockPeak > PeakAbs.Load())
    {
        PeakAbs.Store(BlockPeak);
    }
    if (NumSamples > 0)
    {
        RecentRms.Store(static_cast<float>(FMath::Sqrt(SumSq / static_cast<double>(NumSamples))));
    }

    return NumSamples;
}
