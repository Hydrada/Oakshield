#pragma once

#include "CoreMinimal.h"
#include "Engine/GameInstance.h"
#include "AlbionHostBridge.h"
#include "AlbionGameInstance.generated.h"

class FAlbionBnkFileSystem;
class FAlbionModHost;

UCLASS()
class UAlbionGameInstance : public UGameInstance
{
    GENERATED_BODY()

public:
    virtual void Init() override;
    virtual void Shutdown() override;

    const FAlbionIsolationConfig& GetIsolationConfig() const { return IsolationConfig; }
    bool IsGuestRunning() const { return bGuestBooted; }
    bool IsCliProbeMode() const { return bCliProbeMode; }
    const FString& GetVerifiedSaveRoot() const { return VerifiedSaveRoot; }
    const FString& GetBootError() const { return BootError; }
    TSharedPtr<FAlbionBnkFileSystem> GetBnkFileSystem() const { return SharedBnkFs; }
    TSharedPtr<FAlbionModHost> GetModHost() const { return SharedModHost; }

    bool EnsureBnkMounted();
    bool EnsureGuestBooted();

private:
    int32 RunPreflightProbe();
    int32 RunBnkProbe();
    int32 RunBootProbe();
    int32 RunAssetExport(const FString& OutputDirectory);

    FAlbionIsolationConfig IsolationConfig;
    TSharedPtr<FAlbionBnkFileSystem> SharedBnkFs;
    TSharedPtr<FAlbionModHost> SharedModHost;
    FString VerifiedSaveRoot;
    FString BootError;
    bool bGuestBooted = false;
    bool bConfigReady = false;
    bool bCliProbeMode = false;
};
