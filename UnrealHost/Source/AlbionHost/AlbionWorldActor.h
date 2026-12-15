#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "AlbionAssetDecoders.h"
#include "AlbionBitmapFont.h"
#include "AlbionBnkFileSystem.h"
#include "AlbionHostBridge.h"
#include "AlbionModHost.h"
#include "AlbionOverlayWidget.h"
#include "AlbionVideoPlayer.h"
#include "Engine/Texture.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Tasks/Task.h"
#include "AlbionWorldActor.generated.h"

class UCameraComponent;
class UDirectionalLightComponent;
class UPointLightComponent;
class USkyLightComponent;
class USkyAtmosphereComponent;
class UExponentialHeightFogComponent;
class UPostProcessComponent;
class UAlbionAudioComponent;
class UProceduralMeshComponent;
class UStaticMesh;
class UStaticMeshComponent;
class USceneCaptureComponent2D;
class UTextureRenderTarget2D;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UTexture2D;
class SAlbionOverlayWidget;
struct FAlbionDecodedTexture;
struct FMeshDescription;

struct FAlbionEntityRigData
{
    TArray<TSharedPtr<FAlbionDecodedModel>> Models;
    bool bHasSkinned = false;
    bool bHasCloth = false;
    bool bRigMapped = false;
    bool bFadeMaterials = false;   // sections currently use the dithered-fade materials
    float LastFadeOpacity = 1.0f;
    int32 GuestBoneCount = 0;
    TArray<TArray<int32>> ModelToGuest;
    double NextPoseRetryAt = 0.0;
    double LastSkinUpdateAt = 0.0;
    uint64 LastPoseHash = 0;
    bool bAppliedPoseOnce = false;
    FVector PrevWorldPos = FVector::ZeroVector;
    FVector SmoothedVel = FVector::ZeroVector;
    bool bHasPrevWorldPos = false;
    int32 SkinVertCount = 0;
};

struct FAlbionEntityTransformCache
{
    FVector Pos = FVector::ZeroVector;
    FQuat Rot = FQuat::Identity;
    float Scale = 1.0f;
    bool bValid = false;
    FVector BlendStartPosition = FVector::ZeroVector;
    FQuat BlendStartRotation = FQuat::Identity;
    float BlendRemaining = 0.0f;
    bool bBlendAllowed = false; // set each full sync: this entity's draw transform may lag-blend toward the guest pose
};

struct FAlbionSkinWorkItem
{
    TWeakObjectPtr<UProceduralMeshComponent> Comp;
    int32 SecIdx = 0;
    TSharedPtr<FAlbionDecodedModel> Model; // keeps Sec alive
    const FAlbionMeshSection* Sec = nullptr;
    TSharedPtr<TArray<FMatrix>, ESPMode::ThreadSafe> Mats;
    bool bApplyCloth = false;
    FVector ClothForce = FVector::ZeroVector;
    double Now = 0.0;
    bool bPackPose = false; // target is a UAlbionSkinnedMeshComponent: produce a packed pose instead of OutP/OutN
    TArray<FVector> OutP;
    TArray<FVector> OutN;
    TSharedPtr<const struct FAlbionSkinnedSectionPose, ESPMode::ThreadSafe> OutPose;
};

struct FAlbionStaticEntityInstance
{
    uint64 Sig = 0;
    FPrimitiveInstanceId InstanceId;
    FVector LastPos = FVector::ZeroVector;
    FQuat LastRot = FQuat::Identity;
    float LastScale = 1.0f;
    bool bMorph = false; // built from guest morph parts (ModelHash == 0): appearance is re-checked like the procedural path
    bool bFaded = false; // shown by FadeComp (dithered fade) while the ISM instance is collapsed to zero scale
    float LastFadeOpacity = 1.0f;
    TWeakObjectPtr<class UStaticMeshComponent> FadeComp;
};

// SyncEntities: read-only per-entity classification computed in parallel before the serial pass.
struct FAlbionEntityPre
{
    FVector PosUE = FVector::ZeroVector;
    double DistSq = 0.0;
    FAlbionStaticEntityInstance* SI = nullptr;
    bool bInRange = false;
    bool bStaticUnchanged = false;
    float Opacity = 1.0f; // guest draw opacity (Alpha * CameraAlpha; Alpha alone for principals)
};

UCLASS()
class AAlbionWorldActor : public AActor
{
    GENERATED_BODY()

public:
    AAlbionWorldActor();

    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
    virtual void Tick(float DeltaTime) override;

private:
    void PumpInput(float DeltaTime);
    void PumpModEvents();
    void TickHeldQuestRewardCleanup(double Now);
    void PumpGuiNativeCalls();
    void TickPendingOptionsAdjust(double Now);
    void TickLiveQaDriver(float DeltaTime, uint32& InOutButtons, int32& InOutLX, int32& InOutLY, int32& InOutRX, int32& InOutRY);
    void PumpGuestStep(float DeltaTime);
    void SyncCamera(float DeltaTime);
    void SyncLighting();
    void SyncLocalLights();
    void SyncFxMeshes();
    void SyncParticles();
    void SyncLevelAndWorld();
    void LoadRegionAssets(const FString& WorldName, const FString& LevelName, const FString& ScenarioName);
    void ClearRegionMeshes();
    void SyncEntities(float DeltaTime);
    void UpdateOverlay(float DeltaTime);
    void TickPendingSaveAction(double Now);
    void BuildVisiblePauseRows(
        uint32 MenuScreenId,
        const TArray<FAlbionMenuRow>& AllRows,
        const FAlbionMenuBoxState& Box,
        bool bHasBox,
        TArray<FAlbionVisiblePauseRow>& OutVisible,
        FString& OutBreadcrumb);
    void LogAudioTelemetry(const TCHAR* Context);
    bool TryGetHeroWorldPosGuest(FVector& OutGuestPos) const;
    bool ProjectGuestPointToNormScreen(const FVector& GuestMeters, float& OutNormX, float& OutNormY, double& OutDepthCm, bool bAllowOffscreenClamp = false) const;
    void HandleDisplayBoxAction(uint32 ActionCode);
    void HandleOptionsPageAdjust(int32 PageIdx, int32 RowIdx, int32 Delta);
    void HandleOptionsPageAction(uint32 ActionCode);
    void HandleBgfHitHovered(const FAlbionBgfHitRect& Hit, float RelX);
    void HandleBgfHitClicked(const FAlbionBgfHitRect& Hit, float RelX);
    void HandleBgfMouseWheel(float Delta, FVector2f Pointer);
    void ApplyFooterHintFade(struct FAlbionBgfScreenOverrides& Ov, const FString& ScreenKey);
    void BuildLoadingScreenQuads(FAlbionUiSnapshot& Snap, float Aspect);
    void BuildPauseBgfOverrides(
        const FAlbionUiSnapshot& Snap,
        const FString& Stem,
        FAlbionBgfScreenOverrides& OutOverrides);
    void BuildFrontEndBgfOverrides(
        const FAlbionUiSnapshot& Snap,
        const FString& Stem,
        FAlbionBgfScreenOverrides& OutOverrides) const;
    void EnsureItemPreviewStage();
    bool UpdateItemPreviewStage(uint32 PreviewModelHash, const FVector3f& RotOffset, float DeltaTime, bool bShouldShow);
    void PopulateBgfRegistryOverrides(FAlbionBgfScreenOverrides& OutOverrides) const;
    static const TCHAR* CanonicalBgfStemForScreenId(uint32 ScreenId, uint32 PauseTab);
    void PumpTransitionPurge(bool bCovered);

    bool GetOrDecodeModel(const FString& VirtualPath, TSharedPtr<FAlbionDecodedModel>& OutModel);
    void PreloadTexturesParallel(const TArray<TPair<FString, bool>>& TexRequests);
    UTexture2D* CreateDecodedTexture2D(const FAlbionDecodedTexture& Dec, bool bSRGB, TextureAddress AddressMode);
    UTexture2D* GetOrLoadTexture(const FString& TexturePath, bool bSRGB, bool& bOutCutoutAlpha);
    UTexture2D* CreateTransientBgraTexture(int32 Width, int32 Height, const TArray<uint8>& BgraPixels, bool bSRGB, TextureAddress AddressMode);
    UMaterialInterface* GetOrCreateMaterialForSection(
        const FString& DiffusePath,
        const FString& NormalPath,
        const FString& SpecularPath,
        const FString& EmissivePath,
        float EmissiveScale,
        bool bForceMasked = false,
        bool bAllowCutout = true,
        bool bFade = false);
    // Swaps an entity's sections between its normal and dithered-fade materials (same order as BuildProceduralMeshFromModels).
    void UpdateStaticEntityFade(FAlbionStaticEntityInstance& SI, float Opacity);
    void ReleaseStaticEntityFade(FAlbionStaticEntityInstance& SI, bool bRestoreInstance);
    UMaterialInterface* GetFadeVariant(UMaterialInterface* Normal);
    struct FAlbionMatArgs { FString Diff, Norm, Spec, Emis; float EmScale = 0.0f; bool bForceMasked = false; bool bAllowCutout = true; };
    TMap<TObjectPtr<UMaterialInterface>, FAlbionMatArgs> MatArgsByMaterial;
    void ApplyEntityFadeMaterials(UProceduralMeshComponent* Comp, const TArray<TSharedPtr<FAlbionDecodedModel>>& Models, bool bFade);
    void BuildProceduralMeshFromModels(UProceduralMeshComponent* Comp, const TArray<TSharedPtr<FAlbionDecodedModel>>& Models);
    static void ConfigureVisualMeshComponent(UPrimitiveComponent* Comp);
    UStaticMesh* BuildRuntimeStaticMeshFromModels(const TArray<TSharedPtr<FAlbionDecodedModel>>& Models, bool bForceMasked);
    UStaticMesh* GetOrBuildStaticMeshForSig(uint64 Sig, const TArray<TSharedPtr<FAlbionDecodedModel>>& Models);
    UStaticMesh* GetOrBuildPropStaticMesh(const FString& ModelPath, const TSharedPtr<FAlbionDecodedModel>& Model, bool bIsFoliage);
    UInstancedStaticMeshComponent* GetOrCreateStaticEntityISM(uint64 Sig, UStaticMesh* Mesh);
    void FlushSkinWork();
    void CollectSkinWork();
    static void ComputeSkinWork(TArray<FAlbionSkinWorkItem>& Work);
    void ApplySkinWork(const TArray<FAlbionSkinWorkItem>& Work);
    void UpdateEntitySkinning(uint32 EntityAddr, const FVector& WorldPosUE, const FQuat& WorldRotUE, UProceduralMeshComponent* Comp, FAlbionEntityRigData& Rig, double Now);

    void HandleFrontEndAction(const FString& ActionName);
    void HandlePauseTabSelect(uint32 TabIndex);
    void HandlePauseRowHovered(int32 RawRowIndex);
    void MoveCheatMenuSelection(int32 Step);
    void HandlePauseRowClicked(int32 RawRowIndex);
    void HandlePauseBack();
    void HandleRouterModalAction(uint32 ActionCode);
    void HandlePauseSave();
    void HandlePauseResume();
    void HandleCheatMenuOpen();
    void HandleTitleStart();
    void HandleSkipVideo();
    void HandleQuitRequested();

    UPROPERTY()
    TObjectPtr<USceneComponent> RootScene;

    UPROPERTY()
    TObjectPtr<UCameraComponent> GuestCamera;

    UPROPERTY()
    TObjectPtr<UDirectionalLightComponent> SunLight;

    UPROPERTY()
    TObjectPtr<USkyLightComponent> SkyLight;

    UPROPERTY()
    TObjectPtr<USkyAtmosphereComponent> SkyAtmosphere;

    UPROPERTY()
    TObjectPtr<UExponentialHeightFogComponent> HeightFog;

    UPROPERTY()
    TObjectPtr<UPostProcessComponent> PostProcess;
    static constexpr float DayExposureBias = 0.90f;
    static constexpr float NightExposureBias = -0.40f;
    float LastNightFactor = 0.0f;

    UPROPERTY()
    TObjectPtr<UAlbionAudioComponent> AudioComp;

    // -nosound has no audio device, so nothing pulls the guest audio ring. Without a consumer
    // the guest's voices never finish, which stretches dialogue and breaks timed quest scripts.
    // In that mode, discard guest audio at the hardware rate (48 kHz / 256-sample frames).
    int32 LiveQaCondPc = -1;
    bool bLiveQaCondResult = false;
    bool bSilentAudioDrain = false;
    bool bSilentAudioDrainAvailable = false;
    double SilentAudioFrameAccumulator = 0.0;
    uint64 SilentAudioFramesDrained = 0;
    TArray<float> SilentAudioScratch;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> SurfaceMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> MaskedMaterial;
    // Dithered-fade variants (custom primitive data [0] = FadeOpacity); null if the cook predates them.
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> SurfaceFadeMaterial;
    UPROPERTY(Transient)
    TObjectPtr<UMaterialInterface> MaskedFadeMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> TerrainSplatMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> WaterMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> ParticleAlphaMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> ParticleAddMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInterface> ItemPreviewUiMaterial;

    UPROPERTY()
    TObjectPtr<UMaterialInstanceDynamic> ItemPreviewUiMID;

    UPROPERTY()
    TObjectPtr<UTextureRenderTarget2D> ItemPreviewRT;

    UPROPERTY()
    TObjectPtr<UStaticMeshComponent> ItemPreviewMeshComp;

    UPROPERTY()
    TObjectPtr<USceneCaptureComponent2D> ItemPreviewCapture;

    UPROPERTY()
    TObjectPtr<UPointLightComponent> ItemPreviewKeyLight;

    UPROPERTY()
    TObjectPtr<UPointLightComponent> ItemPreviewRimLight;

    UPROPERTY()
    TObjectPtr<UTexture2D> DefaultFlatNormalTex;

    UPROPERTY()
    TObjectPtr<UTexture2D> DefaultWhiteTex;
    UPROPERTY(Transient)
    TObjectPtr<UTexture2D> DefaultParticleGlowTex;

    UPROPERTY()
    TObjectPtr<UTexture2D> DefaultBlackTex;

    UPROPERTY()
    TMap<FString, TObjectPtr<UTexture2D>> TextureCache;

    UPROPERTY()
    TMap<FString, TObjectPtr<UMaterialInstanceDynamic>> MaterialCache;

    UPROPERTY()
    TArray<TObjectPtr<UTexture2D>> RegionTransientTextures;

    UPROPERTY()
    TArray<TObjectPtr<UMaterialInstanceDynamic>> RegionDynamicMaterials;

    UPROPERTY()
    TArray<TObjectPtr<UMaterialInstanceDynamic>> WaterDynamicMaterials;

    bool bLastRegionHasSky = true;
    FString LastLoggedLightingRegion;

    // Pause root minimap legend state from guest @PauseMap.Key (Engine_UiPauseMapKey.cs)
    uint32 PauseMapKeyPresentation = 0u;
    int32 PauseMapKeyRowCount = 0;
    TMap<FString, FString> PauseMapKeyTexts;
    TMap<FString, uint32> PauseMapKeyTextures;

    TMap<FString, bool> TextureCutoutFlags;
    TSet<FString> FailedTextures;

    // Terrain chunks and water bodies never change after load, so they render as runtime static meshes
    // (cached mesh draw commands) instead of procedural meshes, which UE rebuilds on the render thread
    // every frame for every view and shadow cascade. Falls back to a procedural mesh if a build fails.
    UPROPERTY()
    TArray<TObjectPtr<UMeshComponent>> TerrainComponents;

    UPROPERTY()
    TArray<TObjectPtr<UMeshComponent>> WaterComponents;

    // Per-region runtime meshes owned by TerrainComponents / WaterComponents (released on region teardown).
    UPROPERTY()
    TArray<TObjectPtr<UStaticMesh>> RegionStaticMeshes;
    bool bUseStaticTerrainMeshes = true;
    // Render-thread savings for small static objects: distance-cull small prop chunks and skip dynamic
    // shadows for tiny meshes (opt-out: -AlbionNoPerfCulling).
    bool bPerfCulling = true;
    bool bSkinRateLod = true;
    // Skinned/morph entities draw through cached static draw commands (override: -AlbionNoStaticSkinnedMesh).
    bool bStaticSkinnedEntities = true;
    // Props follow the guest casting contract: foliage casts nothing, per-placement no-cast flags, trees cast via _shadow models.
    bool bStatedPropShadows = true;
    // TreeMesh main/_LOD1 switching at the stated L distance, per instance (override: -AlbionNoTreeLod).
    bool bTreeLod = true;
    // Moving skinned NPCs within 20 m blend between guest ticks like the hero (override: -AlbionNoNpcMotionBlend).
    bool bBlendNpcMotion = true;
    bool bBlendNpcChildren = true;
    // Hide non-principal entities once the guest's camera-occlusion fade passes 50% (override: -AlbionNoCameraFadeHide).
    bool bCameraFadeHide = true;
    // Rigged characters fade gradually with dithered fade materials (override: -AlbionNoDitherFade).
    bool bDitherFade = true;
    int32 EntityFadeSwaps = 0;
    int32 StaticFadeStarts = 0;
    double LastGarbageCollectAt = 0.0;
    int32 GarbageCollectCount = 0;
    FDelegateHandle GcDelegateHandle;
    // Props use the level file's stated draw distances per instance (override: -AlbionNoStatedDrawDistance).
    bool bStatedDrawDistances = true;
    bool bStaticMorphEntities = true;
    void ApplySmallMeshPerfSettings(UInstancedStaticMeshComponent* Ism, const UStaticMesh* Mesh, bool bAllowDistanceCull) const;

    UPROPERTY()
    TArray<TObjectPtr<UProceduralMeshComponent>> PropComponents;

    UPROPERTY()
    TArray<TObjectPtr<UInstancedStaticMeshComponent>> PropISMComponents;
    TMap<TObjectPtr<UInstancedStaticMeshComponent>, FString> PropISMModelPaths; // QA: propsnear

    UPROPERTY()
    TMap<FString, TObjectPtr<UStaticMesh>> PropStaticMeshCache;

    TSet<FString> FailedPropStaticMeshes;

    UPROPERTY()
    TArray<TObjectPtr<UPointLightComponent>> LocalLightPool;

    UPROPERTY()
    TMap<uint32, TObjectPtr<UProceduralMeshComponent>> FxMeshComponents;

    UPROPERTY()
    TMap<uint32, TObjectPtr<UProceduralMeshComponent>> ParticleComponents;

    UPROPERTY()
    TMap<uint32, TObjectPtr<UMaterialInstanceDynamic>> ParticleMaterials;

    TMap<uint32, FString> ParticleMaterialKeys;

    UPROPERTY()
    TMap<uint32, TObjectPtr<UProceduralMeshComponent>> EntityComponents;

    UPROPERTY()
    TMap<uint64, TObjectPtr<UStaticMesh>> StaticModelMeshCache;

    UPROPERTY()
    TMap<uint64, TObjectPtr<UInstancedStaticMeshComponent>> StaticEntityISMs;

    TMap<uint32, FAlbionStaticEntityInstance> StaticEntityInstances;
    TSet<uint32> LongRangeStructureModelHashes;
    TSet<uint64> FailedStaticMeshSigs;
    // Non-skinned stock entity models render as instances of cached runtime static meshes (override: -AlbionNoStaticInstancing).
    bool bUseStaticEntityInstancing = true;
    TMap<uint32, FAlbionEntityTransformCache> EntityLastTransforms;

    TMap<uint32, uint64> EntityAppearanceSigs;
    TSet<uint32> EntityMorphAddresses; // procedural entities created from morph parts (ModelHash == 0)
    TMap<uint32, FAlbionEntityRigData> EntityRigs;
    TMap<uint32, double> NonVisualRetryAt;
    TMap<FString, TSharedPtr<FAlbionDecodedModel>> ModelCache;
    TSet<FString> FailedModels;
    bool bPerfBenchStartedForCmd = false;

    TSharedPtr<FAlbionBnkFileSystem> BnkFs;
    TSharedPtr<FAlbionModHost> ModHost;
    FAlbionBitmapFontLibrary FontLibrary;
    bool bFontLibraryLoadAttempted = false;
    FAlbionBgfToldStore BgfToldStore;
    FAlbionBgfPresentation HudBgfPresentation;
    bool bHudBgfLoadAttempted = false;
    int32 LastBgfHudQuadCount = 0;
    int32 LastBgfScreenQuadCount = 0;
    FAlbionBgfHudEvalReport LastBgfHudReport;
    TMap<FString, FAlbionWheelItemData> WheelItemsByKey;
    bool bGuestWheelOpen = false;
    bool bGuestWheelSubmenu = false;
    int32 GuestWheelSelectedSlot = 0;
    TMap<uint32, float> RegistryMeterValues;
    TMap<uint32, int32> RegistrySlideValues;
    TMap<uint32, uint32> RegistryImageValues;
    TMap<uint32, FString> RegistryTextValues;
    int32 EpilogueRewardCount = 0;

    // Isolated 3D item preview turntable state (inactive during gameplay -> 0 ms PerfGate cost)
    bool bItemPreviewActive = false;
    uint32 ActiveItemPreviewModelHash = 0u;
    float ItemPreviewYawDeg = 25.0f;
    double LastItemPreviewCaptureSec = 0.0;
    float LastOverlayDeltaTime = 0.016f;
    uint32 LastActiveInGameScreenId = 31u;
    FAlbionGuestPacer GuestPacer;
    FAlbionVideoPlayer VideoPlayer;
    TSharedPtr<SAlbionOverlayWidget> OverlayWidget;

    TArray<FAlbionGuestEntity> ScratchEntities;
    TArray<FAlbionWorldSprite> ScratchWorldSprites;
    TArray<FAlbionClassicLight> ScratchLights;
    TArray<FAlbionClassicMist> ScratchMists;
    TArray<FAlbionFxMesh> ScratchFxMeshes;
    TArray<float> ScratchParticles;
    TArray<float> ScratchPoseTfs;
    TArray<int32> ScratchPoseParents;
    enum class ESkinBatchPhase : uint8 { Idle, Computing, Retired };
    ESkinBatchPhase SkinBatchPhase = ESkinBatchPhase::Idle;
    UE::Tasks::TTask<TArray<FAlbionSkinWorkItem>> SkinBatch;
    TArray<FAlbionSkinWorkItem> PendingSkinWork;
    bool bForceSynchronousSkinning = false;
    int32 SkinQueuedVertsThisFrame = 0;
    static constexpr int32 MaxSkinVertsPerFrame = 45000;

    // Guest-paced entity sync: the guest updates entities at 30 Hz, so the full scan (bridge read, map
    // lookups, transform diffing, spawn/despawn) runs only when the guest frame advances or one guest
    // period has elapsed. Frames in between only advance hero blending and drain deferred skinning.
    uint32 LastEntitySyncGuestFrame = 0u;
    double LastEntityFullSyncAt = 0.0;
    bool bEntitySyncPendingWork = false;
    bool bGuestPacedEntitySync = true;
    uint32 LastSyncHeroAddress = 0u;
    bool bLastBlendHeroPresentation = false;
    struct FDeferredSkinCand
    {
        uint32 Address = 0u;
        FVector Position = FVector::ZeroVector;
        FQuat Rotation = FQuat::Identity;
        double DistanceSq = 0.0;
    };
    TArray<FDeferredSkinCand> DeferredSkinCandidates;
    int32 SkinFrameBudget = MaxSkinVertsPerFrame;
    void DrainDeferredSkinCandidates(double Now, float DeltaTime);
    void ApplyHeroAttachmentPresentation();
    TArray<FAlbionGuestAttachment> ScratchAttachments;
    TMap<uint32, uint32> AttachParentByChild; // guest-stated attachments, refreshed every full entity sync
    uint32 LastCompanionDogAddress = 0;
    TSet<uint32> AttachOffsetChildren; // attached children currently drawn with a parent presentation offset
    int32 LiveQaInterpolatedNpcFrames = 0;
    int32 LiveQaAttachedBlendFrames = 0;
    int32 RigMapFailures = 0;
    void AdvanceEntityBlends(float DeltaTime);
    UStaticMesh* BuildRuntimeStaticMeshFromSections(const TArray<const FAlbionMeshSection*>& Sections, const TArray<UMaterialInterface*>& Materials);
    UMeshComponent* SpawnStaticRegionMesh(const FAlbionMeshSection& Sec, UMaterialInterface* Mat, bool bCastShadow,
        const FMeshDescription* PrefilledMD = nullptr);
    static bool FillRuntimeMeshDescription(FMeshDescription& MD, const TArray<const FAlbionMeshSection*>& Sections, TArray<int32>& OutUsedSections);
    UStaticMesh* CreateRuntimeStaticMesh(const FMeshDescription& MD, const TArray<int32>& UsedSections, const TArray<UMaterialInterface*>& Materials);
    TArray<FAlbionEntityPre> ScratchEntityPre; // per-entity parallel classification (SyncEntities)
    TArray<FVector> ScratchSkinVerts;
    TArray<FVector> ScratchSkinNormals;
    TArray<FVector> ScratchPartVerts;
    TArray<int32> ScratchPartTris;
    TArray<FVector> ScratchPartNormals;
    TArray<FVector2D> ScratchPartUVs;
    TArray<FColor> ScratchPartColors;

    FString LoadedRegionKey;
    FString CurrentLevelName;
    FString CurrentScenarioName;
    int32 TotalStaticPropInstances = 0;
    int32 ActiveSkinnedRigs = 0;
    int32 ActiveClothRigs = 0;
    int32 ActiveLocalLightCount = 0;
    int32 ActiveFxMeshCount = 0;
    int32 ActiveParticleGroups = 0;
    int32 ActiveParticleQuads = 0;
    int32 ActiveMistVolumeCount = 0;
    int32 ActiveWaterBodyCount = 0;
    int32 TerrainSplatChunkCount = 0;
    int32 TerrainLightmapCount = 0;
    FVector CurrentWindDirUE = FVector(1.0, 0.0, 0.0);
    float CurrentWindSpeed = 0.5f;
    FRotator LastSkyRecaptureSunRot = FRotator(-999.0f, -999.0f, 0.0f);
    bool bGuestBooted = false;
    bool bBnkMounting = false;
    bool bRegisteredInGamePlayer = false;
    bool bPostedTitleLegalEvents = false;
    bool bPostedTitleEndStarted = false;
    TSharedPtr<TAtomic<bool>> BnkMountDone;
    bool bShowHelp = false;
    FString FooterHintKey;
    double FooterHintShownAt = 0.0;
    bool bShowTelemetry = false;
    bool bMouseLookCaptured = false;
    uint8 LastSpellHotkeys = 0;
    uint8 PendingSpellHotkeys = 0;
    enum class EWillHotkeyPhase : uint8 { Idle, Lending, Held, Releasing };
    EWillHotkeyPhase WillHotkeyPhase = EWillHotkeyPhase::Idle;
    int32 WillHotkeySlot = INDEX_NONE;
    int32 WillHotkeySpell = INDEX_NONE;
    double WillHotkeyDeadline = 0.0;
    bool bWillHotkeyLent = false;
    bool bWillHotkeyLaunched = false;
    bool bOverrideMouseLook = false;
    float MouseLookDegreesPerCount = 0.25f;
    float MouseAimDegreesPerCount = 0.12f;
    bool bSuppressRangedKeyUntilRelease = false;
    double PendingMapShortcutAt = 0.0;
    float LastHealthPctSeen = 100.0f;
    double HealthBarVisibleUntilSec = 0.0;
    float SmoothPauseSelectedIdx = 0.0f;
    uint32 LastSmoothMenuKey = 0u;
    int32 LastWorldMapRegionRequested = -1;
    int32 WorldMapScrollRegion = -1;
    float WorldMapScrollOffset = 0.0f;
    FAlbionBgfScrollBounds WorldMapScrollBounds;
    float TitleStartPulseTimer = 0.0f;
    int32 PendingPauseTab = -1;
    double PendingPauseTabDeadline = 0.0;
    float PauseBackPulseTimer = 0.0f;
    float ManualBackPulseTimer = 0.0f;
    float ManualResumePulseTimer = 0.0f;
    float ManualConfirmPulseTimer = 0.0f;
    bool bEscapePressedInPlay = true;
    bool bPrevStartButtonDown = false;
    double LastWheelOrExpressionSec = -100.0;
    double PendingPauseBookDeadline = 0.0;
    double PendingPauseInitialHoldUntil = 0.0;
    double NextPendingPauseActionAt = 0.0;
    double PendingManualUnpauseAt = 0.0;
    bool bPendingPauseNeedsUnpause = false;
    double LastExprReleaseCmdAt = 0.0;
    uint32 LastDismissedPauseBoxAddr = 0u;

    // Interactive Pause Menu folder / row navigation, F2MOD Cheat Menu & Save state
    TArray<FString> PauseFolderStack;
    TArray<FAlbionMenuRow> CachedPauseRows;
    int32 HighlightedPauseRawIdx = -1;
    int32 ActiveBookSubPage = 0;
    uint32 LastPauseMenuScreenId = 0;
    uint32 LastPauseScreenIdSeen = 0xFFFFFFFFu;
    uint32 LastPauseTabSeen = 0xFFFFFFFFu;
    bool bLastAbilitiesBladeOpen = false;
    bool bLastSpellWheelOpen = false;
    bool bModEventMaskArmed = false;
    bool bCheatMenuOpen = false;
    TArray<FString> CheatMenuStack;
    TArray<FAlbionModMenuViewRow> CachedCheatRows;
    int32 HighlightedCheatRowIdx = -1;
    double NextEntityAppearanceCheckAt = 0.0;
    bool bPendingSaveTrigger = false;
    bool bSaveDispatched = false;
    double PendingSaveDeadline = 0.0;
    double SaveDispatchedAt = 0.0;
    FString SaveStatusText;

    float SmoothedFps = 60.0f;
    double SaveCardsRefreshAt = 0.0;
    double NextLightSyncAt = 0.0;
    double NextLocalLightSyncAt = 0.0;
    double NextFxSyncAt = 0.0;
    double NextParticleSyncAt = 0.0;
    double NextAudioLogAt = 0.0;
    TArray<FAlbionSaveCard> CachedSaveCards;

    FVector LastValidCameraPos = FVector(0.0f, 0.0f, 200.0f);
    FVector CameraBlendStart = FVector::ZeroVector;
    FQuat CameraBlendStartRotation = FQuat::Identity;
    float CameraBlendElapsed = 0.0f;
    bool bLastGuestCameraCutFlag = false;
    int32 LiveQaInterpolatedCameraTurns = 0;
    int32 LiveQaInterpolatedHeroFrames = 0;
    FRotator LastValidCameraRot = FRotator::ZeroRotator;
    float LastValidCameraFov = 65.0f;
    bool bHasValidCamera = false;
    float LiveQaMaxCamAngSnapDeg = 0.0f;
    double LiveQaMaxCamPosJumpCm = 0.0;
    int32 LiveQaCameraCutCount = 0;
    uint32 LastDisplayBoxAddr = 0;
    int32 ActiveDisplayBoxKind = -1; // Engine_UiDisplayBoxes: 0=Message, 2=Query, 3=Adjuster, 4=QuestBox (questrepeatable.bgf)
    FString ActiveDisplayBoxTitle;
    FString ActiveDisplayBoxBodyRaw;
    FString ActiveDisplayBoxBody;
    TArray<FString> ActiveDisplayBoxFields;
    double NextDisplayAdjusterStepAt = 0.0;
    int32 DisplayAdjusterDirection = 0;
    // Router modal box state (PauseMode 2=MessageBox, 3=QueryBox, 5=NumericAdjuster; @Modal.Open)
    uint32 ActiveRouterModalKind = 0u;
    uint32 ActiveRouterModalId = 0u;
    FString ActiveRouterModalBodyRaw;
    FString ActiveRouterModalBody;
    double NextHeldRewardCheckAt = 0.0;
    int32 RemainingHeldRewardChecks = 0;
    uint32 StatedMenuBoxAddress = 0;
    FString StatedMenuBoxTitle;
    TArray<FString> StatedMenuBoxLabels;
    bool bLastRouterModalUp = false;
    uint32 LastRouterModalId = 0u;
    uint32 LastRouterModalMode = 1u;
    uint32 LastRouterModalScreenId = 31u;
    // Buttons masked while a router modal or host-owned menu holds input (Fable2Input.cs _heldAcrossUnmask)
    uint32 PrevHostMaskButtons = 0u;
    uint32 HeldAcrossHostUnmaskButtons = 0u;
    bool bSuppressBackKeyUntilRelease = false;
    uint32 TrackedReticuleObject[2] = { 0u, 0u };
    TMap<FString, float> GuiMeterValues;
    int32 ActiveOptionsPage = -1; // -1 none, 0=Game, 1=Controls, 2=Video, 3=Audio
    bool bExplicitOptionsPageOpen = false;
    bool bLastOptionsPageOpen = false;
    double OptionsPageOpenedAt = 0.0;
    int32 PendingOptionsPage = -1;
    int32 PendingOptionsRow = 0;
    int32 PendingOptionsSteps = 0;
    double NextOptionsStepAt = 0.0;
    double PendingOptionsDeadline = 0.0;
    bool bPendingOptionsOpenedPage = false;
    bool bQuickWheelHeld = false;
    bool bQuickWheelAcceptHeld = false;
    int32 LastQuickWheelSector = -1;
    int32 LoggedWheelItemCount = 0;
    int32 LastRawWorldSpriteCount = 0;
    int32 LastProjectedWorldMarkerCount = 0;
    bool bLastReticuleActive = false;
    float LastReticuleProgress = 0.0f;
    uint32 LastReticuleMode = 0u;
    struct FReceivedItemCard
    {
        bool bUp = false;
        bool bFront = true;
        bool bUsable = false;
        uint32 Record = 0u;
        uint32 Model = 0u;
        uint32 Icon = 0u;
    };
    FReceivedItemCard ReceivedItemCard;
    uint32 LastReticuleAimObj = 0u;
    bool bLastExpressionMeterUp = false;
    bool bLastExpressionPipRunning = false;
    float LastExpressionPipPos = 0.0f;
    int32 LastExpressionBand = 0;
    bool bLastTopBoxPresent = false;
    bool bLastScreenFadeCovering = false;
    bool bLastFrameVisuallyCovered = false;

    // Front-End Gameface interactive navigation state (Main Menu, Boy/Girl card choice & Load Game card fan)
    int32 FrontEndMenuCursor = 0;
    bool bFrontEndSaveCardsOpen = false;
    int32 FrontEndSaveCardCursor = 0;
    bool bFrontEndChooseCardOpen = false;
    int32 FrontEndChooseCardChoice = 0; // 0=Neither, 1=Boy, 2=Girl
    bool bPrevMenuUp = false;
    bool bPrevMenuDown = false;
    bool bPrevMenuLeft = false;
    bool bPrevMenuRight = false;

    enum class ERegionPhase : uint8
    {
        Stable,
        WaitingForCover,
        UploadingCovered,
        SettlingCovered
    };
    ERegionPhase RegionPhase = ERegionPhase::Stable;
    bool IsRegionCovered() const { return RegionPhase != ERegionPhase::Stable; }
    double TransitionDetectedAt = 0.0;
    double TransitionCoverStartedAt = 0.0;
    double TransitionCoverSettledStartAt = 0.0;
    int32 TransitionPostLoadCoveredFrames = 0;
    int32 TransitionPendingNearbyEntities = 0;
    FString PendingRegionWorld;
    FString PendingRegionLevel;
    FString PendingRegionScenario;
    FString PendingRegionKey;
    FString TransitionLabel;
    int32 TransitionCoverWaitFrames = 0;
    bool bTransitionLandedOnVisibleFrame = false;
    double TransitionDestroyMs = 0.0;
    double TransitionGcMarkMs = 0.0;
    double TransitionAssetLoadMs = 0.0;
    double TransitionTerrainMs = 0.0;
    double TransitionWaterMs = 0.0;
    double TransitionPropDecodeMs = 0.0;
    double TransitionPropTexMs = 0.0;
    double TransitionPropMeshMs = 0.0;
    double TransitionPropInstMs = 0.0;
    double TransitionSkyMs = 0.0;
    double TransitionCoverAfterLoadMs = 0.0;
    double TransitionTotalWallMs = 0.0;
    double TransitionIncPurgeTotalMs = 0.0;
    double TransitionIncPurgeMaxSliceMs = 0.0;
    int32 TransitionIncPurgeSlices = 0;
    int32 TransitionIncPurgeVisibleSlices = 0;
    bool bTransitionPostLoadCaptureActive = false;
    TArray<float> TransitionPostLoadVisibleFramesMs;

    // Optional -AlbionLiveQa automated windowed QA state (inactive during normal play)
    bool bLiveQaMode = false;
    bool bLiveQaSaveTest = false;
    FString LiveQaOutputDir;
    int32 LiveQaStage = 0;
    double LiveQaStageStart = 0.0;
    bool bLiveQaShotTaken = false;
    FVector LiveQaBeforeInputCam = FVector::ZeroVector;
    FVector LiveQaAfterInputCam = FVector::ZeroVector;
    FVector LiveQaBeforeInputHeroGuest = FVector::ZeroVector;
    FVector LiveQaAfterInputHeroGuest = FVector::ZeroVector;
    bool bLiveQaClickedFolder = false;
    bool bLiveQaClickedBack = false;

    // Optional -AlbionLiveQaScript=<file> scripted gameplay QA (stage 30). Inactive during normal play.
    FString LiveQaScriptPath;
    TArray<FString> LiveQaScript;
    int32 LiveQaPc = 0;
    double LiveQaCmdStart = 0.0;
    double LiveQaNextStageCheckAt = 0.0;
    FString LiveQaWalkLevel;
    // navwalk: latest guest navigator subgoal reported through a 'NAVSG x,y,z' notice.
    FVector LiveQaNavSubgoal = FVector::ZeroVector;
    double LiveQaNavSubgoalAt = -1.0;
    double LiveQaNavNextQueryAt = 0.0;
    FVector LiveQaNavGoal = FVector::ZeroVector;
    double LiveQaNavGoalAt = -1.0;
    double LiveQaNavLastPlanAt = -100.0;
    double LiveQaNavStaleSince = -1.0;
    bool bLiveQaCmdActive = false;
    bool bLiveQaSkipMovies = true;
    bool bLiveQaHoldShotDone = false;
    bool bLiveQaHoldStateDone = false;
    bool bLiveQaKbmInject = false;
    float LiveQaJobLastPosition = -1.0f;
    double LiveQaJobPressUntil = 0.0;
    double LiveQaJobNextLog = 0.0;
    bool bLiveQaJobStruck = false;
    double LiveQaRecordingStart = 0.0;
    double LiveQaNextVideoFrame = 0.0;
    int32 LiveQaVideoFrame = 0;
    FString LiveQaVideoTiming;
    FDelegateHandle LiveQaVideoCaptureHandle;
    void StopLiveQaRecording();
    bool bQaKbmPressed = false;
    uint32 LastLoggedQaInputSig = 0xFFFFFFFFu;
    uint32 LiveQaForceLT = 0;
    uint32 LiveQaForceRT = 0;
    bool bLiveQaScriptLoaded = false;
    bool bLiveQaCamOverride = false;
    FVector LiveQaCamPos = FVector::ZeroVector;
    FRotator LiveQaCamRot = FRotator::ZeroRotator;
    float LiveQaCamFov = 90.0f;
    void TickLiveQaScript(float DeltaTime, uint32& InOutButtons, int32& InOutLX, int32& InOutLY, int32& InOutRX, int32& InOutRY);
    void LiveQaLogState(const FString& Label, float NearRadiusMeters, const FString& Filter);

    // Repeatable frame-time & subsystem attribution profiler (for perfbench / perfstart / perfstop QA commands)
    struct FPerfFrameSample
    {
        float FrameMs = 0.0f;
        float GameThreadMs = 0.0f;
        float RenderThreadMs = 0.0f;
        float RhiThreadMs = 0.0f;
        float GpuMs = 0.0f;
        float TickTotalMs = 0.0f;
        float ModGuiMs = 0.0f;
        float GuestStepMs = 0.0f;
        float EntitiesTotalMs = 0.0f;
        float EntitiesGetMs = 0.0f;
        float EntitiesXformMs = 0.0f;
        float EntitiesSkinMs = 0.0f;
        float EntitiesCreateMs = 0.0f;
        float EntitiesLoopMs = 0.0f;
        float EntitiesMissingMs = 0.0f;
        float EntitiesTailMs = 0.0f;
        int32 EntitiesMissingCount = 0;
        float LightsFxPtxMs = 0.0f;
        float OverlayMs = 0.0f;
        float BgfEvalMs = 0.0f;
        int32 EntityTotal = 0;
        int32 EntityRendered = 0;
        int32 XformCalls = 0;
        int32 SkinRigs = 0;
        int32 SkinUpdated = 0;
        int32 SkinSections = 0;
        int32 SkinVerts = 0;
        int32 BgfQuads = 0;
    };

    bool bPerfRecording = false;
    FString PerfLabel;
    double PerfStartSec = 0.0;
    double PerfEndSec = 0.0; // > 0 for timed perfbench; <= 0 for manual perfstart/perfstop
    TArray<FPerfFrameSample> PerfSamples;
    FPerfFrameSample CurrentFramePerf;

    void BeginPerfCapture(const FString& Label, double DurationSeconds);
    void FinishPerfCapture();
};
