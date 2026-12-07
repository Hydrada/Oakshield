#pragma once

#include "CoreMinimal.h"
#include "Components/SynthComponent.h"
#include "HAL/CriticalSection.h"
#include "AlbionAudioComponent.generated.h"

struct FAlbionAudioTelemetry
{
    uint64 Callbacks = 0;
    uint64 FramesPulled = 0;
    uint64 TotalSamplesOut = 0;
    uint64 NonZeroSamplesOut = 0;
    uint64 VideoNonZeroSamples = 0;
    uint64 NonFiniteSanitized = 0;
    float PeakAbs = 0.0f;
    float RecentRms = 0.0f;
    int32 SampleRate = 0;
    int32 Channels = 0;
    bool bConsumerAttached = false;
};

UCLASS(ClassGroup = Synth, meta = (BlueprintSpawnableComponent))
class UAlbionAudioComponent : public USynthComponent
{
    GENERATED_BODY()

public:
    UAlbionAudioComponent(const FObjectInitializer& ObjectInitializer);
    virtual ~UAlbionAudioComponent() override;

    virtual bool Init(int32& SampleRate) override;
    virtual int32 OnGenerateAudio(float* OutAudio, int32 NumSamples) override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

    void AttachToGuestRing();
    void PushVideoAudioStereo(const float* InterleavedStereo, int32 NumFrames);
    void ClearVideoAudio();
    void SetGuestMuted(bool bMuted) { bGuestAudioMuted = bMuted; }

    uint64 GetFramesPulled() const { return FramesPulled.Load(); }
    FAlbionAudioTelemetry GetTelemetry() const;

private:
    TArray<float> PlanarScratch;
    TArray<float> PendingStereo;
    int32 PendingReadPos = 0;

    FCriticalSection VideoAudioLock;
    TArray<float> VideoAudioQueue;
    int32 VideoAudioReadPos = 0;

    TAtomic<bool> bGuestAudioMuted{ false };
    TAtomic<bool> bConsumerAttached{ false };
    TAtomic<uint64> CallbackCount{ 0 };
    TAtomic<uint64> FramesPulled{ 0 };
    TAtomic<uint64> TotalSamplesOut{ 0 };
    TAtomic<uint64> NonZeroSamplesOut{ 0 };
    TAtomic<uint64> VideoNonZeroSamples{ 0 };
    TAtomic<uint64> NonFiniteSanitized{ 0 };
    TAtomic<float> PeakAbs{ 0.0f };
    TAtomic<float> RecentRms{ 0.0f };
    TAtomic<int32> ActiveSampleRate{ 0 };
    TAtomic<int32> ActiveChannels{ 0 };
};
