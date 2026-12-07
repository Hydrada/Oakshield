#pragma once

#include "CoreMinimal.h"

class UTexture2D;
class UAlbionAudioComponent;
class FAlbionBnkFileSystem;

class FAlbionVideoPlayer
{
public:
    FAlbionVideoPlayer() = default;
    ~FAlbionVideoPlayer();

    void Tick(double DeltaSeconds, const FString& GameDirectory, FAlbionBnkFileSystem* BnkFs, UAlbionAudioComponent* AudioComp);
    bool Skip(const FString& Reason);
    void Stop();

    bool IsPlaying() const { return BinkHandle != nullptr; }
    UTexture2D* GetTexture() const { return VideoTexture.Get(); }
    FVector2D GetVideoSize() const { return FVector2D(VideoWidth, VideoHeight); }
    const FString& GetCurrentMovieName() const { return CurrentMovieName; }

private:
    bool StartMovie(const TArray<uint8>& Data, const FString& Name, UAlbionAudioComponent* AudioComp);
    void UploadFrameToTexture(int32 ChromaW, int32 ChromaH);

    void* BinkHandle = nullptr;
    TWeakObjectPtr<UTexture2D> VideoTexture;
    int32 VideoWidth = 0;
    int32 VideoHeight = 0;
    double FrameSeconds = 1.0 / 30.0;
    double FrameClock = 0.0;
    double PlayClock = 0.0;
    uint32 LastRequestGen = 0;
    FString CurrentMovieName;

    TArray<uint8> PlaneY;
    TArray<uint8> PlaneU;
    TArray<uint8> PlaneV;
    TArray<uint8> BgraBuffer;
    TArray<float> AudioScratch;
};
