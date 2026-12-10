#include "AlbionWorldActor.h"
#include "AlbionSkinnedMeshComponent.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "AlbionAudioComponent.h"
#include "AlbionGameInstance.h"
#include "AlbionInputBindings.h"
#include "AlbionTexDecoder.h"
#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "InputKeyEventArgs.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/PointLightComponent.h"
#include "Components/PostProcessComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/StaticMesh.h"
#include "MeshDescription.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshResources.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerInput.h"
#include "HAL/PlatformMisc.h"
#include "ImageWriteQueue.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "ProceduralMeshComponent.h"
#include "RHI.h"
#include "RenderCore.h"
#include "TextureResource.h"
#include "UnrealClient.h"
#include "Widgets/SWindow.h"

namespace
{
bool IsTravelDestinationPicker(uint32 Screen, uint32 Modal, uint32 Mode)
{
    return Screen == 23u && Modal == 7u && Mode == 4u;
}
}

AAlbionWorldActor::AAlbionWorldActor()
{
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.TickGroup = TG_PrePhysics;

    RootScene = CreateDefaultSubobject<USceneComponent>(TEXT("RootScene"));
    SetRootComponent(RootScene);

    GuestCamera = CreateDefaultSubobject<UCameraComponent>(TEXT("GuestCamera"));
    GuestCamera->SetupAttachment(RootScene);
    GuestCamera->FieldOfView = 65.0f;
    GuestCamera->bConstrainAspectRatio = false;
    // Disable UE camera motion blur so 30 Hz guest combat snaps never smear radially at 160+ FPS
    GuestCamera->PostProcessSettings.bOverride_MotionBlurAmount = true;
    GuestCamera->PostProcessSettings.MotionBlurAmount = 0.0f;
    GuestCamera->PostProcessSettings.bOverride_MotionBlurMax = true;
    GuestCamera->PostProcessSettings.MotionBlurMax = 0.0f;
    GuestCamera->PostProcessSettings.bOverride_MotionBlurPerObjectSize = true;
    GuestCamera->PostProcessSettings.MotionBlurPerObjectSize = 0.0f;

    SunLight = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("SunLight"));
    SunLight->SetupAttachment(RootScene);
    SunLight->SetMobility(EComponentMobility::Movable);
    SunLight->SetRelativeRotation(FRotator(-42.0f, -35.0f, 0.0f));
    SunLight->SetIntensity(9.5f);
    SunLight->SetLightColor(FLinearColor(1.0f, 0.95f, 0.86f));
    SunLight->SetAtmosphereSunLight(true);
    SunLight->DynamicShadowDistanceMovableLight = 12000.0f;
    SunLight->DynamicShadowCascades = 3;

    SkyAtmosphere = CreateDefaultSubobject<USkyAtmosphereComponent>(TEXT("SkyAtmosphere"));
    SkyAtmosphere->SetupAttachment(RootScene);

    SkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLight"));
    SkyLight->SetupAttachment(RootScene);
    SkyLight->SetMobility(EComponentMobility::Movable);
    SkyLight->SourceType = ESkyLightSourceType::SLS_CapturedScene;
    SkyLight->bRealTimeCapture = true;
    SkyLight->bLowerHemisphereIsBlack = false;
    SkyLight->LowerHemisphereColor = FLinearColor(0.28f, 0.26f, 0.22f, 1.0f);
    SkyLight->SetIntensity(2.25f);
    SkyLight->SetLightColor(FLinearColor(0.88f, 0.93f, 1.0f));

    HeightFog = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("HeightFog"));
    HeightFog->SetupAttachment(RootScene);
    HeightFog->FogDensity = 0.0016f;
    HeightFog->FogHeightFalloff = 0.16f;
    HeightFog->StartDistance = 1600.0f;
    HeightFog->FogMaxOpacity = 0.72f;
    HeightFog->FogInscatteringLuminance = FLinearColor(0.52f, 0.60f, 0.72f, 1.0f);

    PostProcess = CreateDefaultSubobject<UPostProcessComponent>(TEXT("PostProcess"));
    PostProcess->SetupAttachment(RootScene);
    PostProcess->bUnbound = true;
    // Note: DefaultEngine.ini sets ExtendDefaultLuminanceRange=True, so Min/MaxBrightness are EV100!
    PostProcess->Settings.bOverride_AutoExposureMethod = true;
    PostProcess->Settings.AutoExposureMethod = EAutoExposureMethod::AEM_Basic;
    PostProcess->Settings.bOverride_AutoExposureMinBrightness = true;
    PostProcess->Settings.AutoExposureMinBrightness = -1.35f;
    PostProcess->Settings.bOverride_AutoExposureMaxBrightness = true;
    PostProcess->Settings.AutoExposureMaxBrightness = 2.60f;
    PostProcess->Settings.bOverride_AutoExposureBias = true;
    PostProcess->Settings.AutoExposureBias = DayExposureBias;
    PostProcess->Settings.bOverride_BloomIntensity = true;
    PostProcess->Settings.BloomIntensity = 0.32f;
    PostProcess->Settings.bOverride_BloomThreshold = true;
    PostProcess->Settings.BloomThreshold = 1.15f;
    // Explicitly zero motion blur globally to prevent velocity-buffer smearing during rapid combat camera snaps
    PostProcess->Settings.bOverride_MotionBlurAmount = true;
    PostProcess->Settings.MotionBlurAmount = 0.0f;
    PostProcess->Settings.bOverride_MotionBlurMax = true;
    PostProcess->Settings.MotionBlurMax = 0.0f;
    PostProcess->Settings.bOverride_MotionBlurPerObjectSize = true;
    PostProcess->Settings.MotionBlurPerObjectSize = 0.0f;

    AudioComp = CreateDefaultSubobject<UAlbionAudioComponent>(TEXT("AlbionAudio"));
    AudioComp->SetupAttachment(RootScene);
}

UTexture2D* AAlbionWorldActor::CreateTransientBgraTexture(
    int32 Width, int32 Height, const TArray<uint8>& BgraPixels, bool bSRGB, TextureAddress AddressMode)
{
    if (Width <= 0 || Height <= 0 || BgraPixels.Num() < Width * Height * 4) return nullptr;
    UTexture2D* Tex = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8);
    if (!Tex || !Tex->GetPlatformData() || Tex->GetPlatformData()->Mips.Num() == 0) return nullptr;

    Tex->SRGB = bSRGB;
    Tex->Filter = TF_Bilinear;
    Tex->AddressX = AddressMode;
    Tex->AddressY = AddressMode;
    Tex->NeverStream = true;

    FTexture2DMipMap& Mip0 = Tex->GetPlatformData()->Mips[0];
    void* Dst = Mip0.BulkData.Lock(LOCK_READ_WRITE);
    if (Dst)
    {
        FMemory::Memcpy(Dst, BgraPixels.GetData(), Width * Height * 4);
    }
    Mip0.BulkData.Unlock();
    Tex->UpdateResource();
    return Tex;
}

void AAlbionWorldActor::BeginPlay()
{
    Super::BeginPlay();
    GcDelegateHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddWeakLambda(this, [this]()
    {
        LastGarbageCollectAt = FPlatformTime::Seconds();
        ++GarbageCollectCount;
    });

    // Load cooked Engine PBR, masked, terrain splat, and water materials
    static const TCHAR* CandidateMaterials[] = {
        TEXT("/Game/Materials/M_AlbionLit.M_AlbionLit"),
        TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"),
        TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial"),
        TEXT("/Engine/EngineMaterials/DefaultMaterial.DefaultMaterial"),
    };
    for (const TCHAR* Path : CandidateMaterials)
    {
        if (UMaterialInterface* Mat = LoadObject<UMaterialInterface>(nullptr, Path))
        {
            SurfaceMaterial = Mat;
            UE_LOG(LogAlbionHost, Display, TEXT("[World] Using surface material: %s"), Path);
            break;
        }
    }

    SurfaceFadeMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/M_AlbionLitFade.M_AlbionLitFade"));
    MaskedFadeMaterial = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/M_AlbionMaskedFade.M_AlbionMaskedFade"));
    UE_LOG(LogAlbionHost, Display, TEXT("[World] Dithered entity fade materials %s"),
        (SurfaceFadeMaterial && MaskedFadeMaterial) ? TEXT("loaded") : TEXT("missing (fades fall back to the 50%% camera-fade hide)"));
    if (UMaterialInterface* MaskMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/M_AlbionMasked.M_AlbionMasked")))
    {
        MaskedMaterial = MaskMat;
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Using masked material: /Game/Materials/M_AlbionMasked.M_AlbionMasked"));
    }
    else
    {
        MaskedMaterial = SurfaceMaterial;
    }

    if (UMaterialInterface* TerrMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/M_AlbionTerrain.M_AlbionTerrain")))
    {
        TerrainSplatMaterial = TerrMat;
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Using terrain splat material: /Game/Materials/M_AlbionTerrain.M_AlbionTerrain"));
    }

    if (UMaterialInterface* WatMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/M_AlbionWater.M_AlbionWater")))
    {
        WaterMaterial = WatMat;
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Using water material: /Game/Materials/M_AlbionWater.M_AlbionWater"));
    }

    if (UMaterialInterface* PAlphaMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/M_AlbionParticleAlpha.M_AlbionParticleAlpha")))
    {
        ParticleAlphaMaterial = PAlphaMat;
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Using particle alpha material: /Game/Materials/M_AlbionParticleAlpha.M_AlbionParticleAlpha"));
    }

    if (UMaterialInterface* PAddMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/M_AlbionParticleAdd.M_AlbionParticleAdd")))
    {
        ParticleAddMaterial = PAddMat;
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Using particle add material: /Game/Materials/M_AlbionParticleAdd.M_AlbionParticleAdd"));
    }

    if (UMaterialInterface* PrevMat = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/Materials/M_AlbionItemPreview.M_AlbionItemPreview")))
    {
        ItemPreviewUiMaterial = PrevMat;
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Using 3D item preview UI material: /Game/Materials/M_AlbionItemPreview.M_AlbionItemPreview"));
    }

    // 1x1 fallback textures (BGRA8 layout: B, G, R, A)
    DefaultFlatNormalTex = CreateTransientBgraTexture(1, 1, { 255, 128, 128, 255 }, false, TA_Wrap);
    DefaultWhiteTex      = CreateTransientBgraTexture(1, 1, { 255, 255, 255, 255 }, true,  TA_Wrap);
    DefaultBlackTex      = CreateTransientBgraTexture(1, 1, { 0, 0, 0, 255 },       false, TA_Wrap);
    {
        // Soft round sprite for particles whose texture does not resolve: a smooth radial falloff in alpha
        // (white RGB, tinted by the particle colour) instead of an opaque white square.
        constexpr int32 GlowSize = 64;
        TArray<uint8> Glow;
        Glow.SetNumUninitialized(GlowSize * GlowSize * 4);
        for (int32 y = 0; y < GlowSize; ++y)
        {
            for (int32 x = 0; x < GlowSize; ++x)
            {
                const float DX = (static_cast<float>(x) + 0.5f) / GlowSize * 2.0f - 1.0f;
                const float DY = (static_cast<float>(y) + 0.5f) / GlowSize * 2.0f - 1.0f;
                const float R = FMath::Sqrt(DX * DX + DY * DY);
                const float A = FMath::Clamp(FMath::Exp(-R * R * 4.5f) - 0.011f, 0.0f, 1.0f) / (1.0f - 0.011f);
                uint8* Px = Glow.GetData() + (y * GlowSize + x) * 4;
                Px[0] = 255; Px[1] = 255; Px[2] = 255;
                Px[3] = static_cast<uint8>(FMath::RoundToInt(A * 255.0f));
            }
        }
        DefaultParticleGlowTex = CreateTransientBgraTexture(GlowSize, GlowSize, Glow, true, TA_Clamp);
    }

    if (SkyLight)
    {
        SkyLight->RecaptureSky();
    }

    if (APlayerController* PC = GetWorld()->GetFirstPlayerController())
    {
        PC->SetViewTarget(this);
        PC->bShowMouseCursor = true;
        FInputModeGameAndUI InputMode;
        InputMode.SetHideCursorDuringCapture(false);
        PC->SetInputMode(InputMode);
    }

    if (GEngine && GEngine->GameViewport && GEngine->GameViewport->GetWindow().IsValid())
    {
        GEngine->GameViewport->GetWindow()->SetTitle(FText::FromString(TEXT("Oakshield")));
    }

    if (GEngine && GEngine->GameViewport)
    {
        OverlayWidget = SNew(SAlbionOverlayWidget)
            .OnFrontEndAction(FOnAlbionFrontEndAction::CreateUObject(this, &AAlbionWorldActor::HandleFrontEndAction))
            .OnPauseTabSelect(FOnAlbionPauseTabSelect::CreateUObject(this, &AAlbionWorldActor::HandlePauseTabSelect))
            .OnPauseRowHovered(FOnAlbionPauseRowAction::CreateUObject(this, &AAlbionWorldActor::HandlePauseRowHovered))
            .OnPauseRowClicked(FOnAlbionPauseRowAction::CreateUObject(this, &AAlbionWorldActor::HandlePauseRowClicked))
            .OnDisplayBoxAction(FOnAlbionBoxAction::CreateUObject(this, &AAlbionWorldActor::HandleDisplayBoxAction))
            .OnOptionsPageAdjust(FOnAlbionOptionsPageAdjust::CreateUObject(this, &AAlbionWorldActor::HandleOptionsPageAdjust))
            .OnOptionsPageAction(FOnAlbionOptionsPageAction::CreateUObject(this, &AAlbionWorldActor::HandleOptionsPageAction))
            .OnBgfHitHovered(FOnAlbionBgfHitAction::CreateUObject(this, &AAlbionWorldActor::HandleBgfHitHovered))
            .OnBgfHitClicked(FOnAlbionBgfHitAction::CreateUObject(this, &AAlbionWorldActor::HandleBgfHitClicked))
            .OnBgfMouseWheel(FOnAlbionBgfWheelAction::CreateUObject(this, &AAlbionWorldActor::HandleBgfMouseWheel))
            .OnPauseBack(FOnAlbionSimpleAction::CreateUObject(this, &AAlbionWorldActor::HandlePauseBack))
            .OnPauseSave(FOnAlbionSimpleAction::CreateUObject(this, &AAlbionWorldActor::HandlePauseSave))
            .OnPauseResume(FOnAlbionSimpleAction::CreateUObject(this, &AAlbionWorldActor::HandlePauseResume))
            .OnCheatMenuOpen(FOnAlbionSimpleAction::CreateUObject(this, &AAlbionWorldActor::HandleCheatMenuOpen))
            .OnPressTitleStart(FOnAlbionSimpleAction::CreateUObject(this, &AAlbionWorldActor::HandleTitleStart))
            .OnSkipVideo(FOnAlbionSimpleAction::CreateUObject(this, &AAlbionWorldActor::HandleSkipVideo))
            .OnQuitRequested(FOnAlbionSimpleAction::CreateUObject(this, &AAlbionWorldActor::HandleQuitRequested));
        GEngine->GameViewport->AddViewportWidgetContent(OverlayWidget.ToSharedRef(), 100);
    }

    UAlbionGameInstance* GI = Cast<UAlbionGameInstance>(GetGameInstance());
    if (!GI) return;

    bLiveQaMode = FParse::Param(FCommandLine::Get(), TEXT("AlbionLiveQa"));
    bLiveQaSaveTest = FParse::Param(FCommandLine::Get(), TEXT("AlbionLiveQaSaveTest"));
    FParse::Value(FCommandLine::Get(), TEXT("-AlbionLiveQaDir="), LiveQaOutputDir);
    FParse::Value(FCommandLine::Get(), TEXT("-AlbionLiveQaScript="), LiveQaScriptPath);
    bOverrideMouseLook = FParse::Value(FCommandLine::Get(), TEXT("-AlbionMouseLook="), MouseLookDegreesPerCount);
    FParse::Value(FCommandLine::Get(), TEXT("-AlbionMouseAim="), MouseAimDegreesPerCount);
    MouseLookDegreesPerCount = FMath::Clamp(MouseLookDegreesPerCount, 0.05f, 2.0f);
    MouseAimDegreesPerCount = FMath::Clamp(MouseAimDegreesPerCount, 0.05f, 2.0f);
    if (!LiveQaScriptPath.IsEmpty())
    {
        bLiveQaMode = true;
    }
    if (!LiveQaOutputDir.IsEmpty() || bLiveQaSaveTest)
    {
        bLiveQaMode = true;
    }
    LiveQaStage = 0;
    LiveQaStageStart = FPlatformTime::Seconds();
    bLiveQaShotTaken = false;

    if (bLiveQaMode || FParse::Param(FCommandLine::Get(), TEXT("AlbionUnfocusedAudio")))
    {
        // Keep XAudio2/WASAPI audio mixer active when running background/unfocused windowed checks
        FApp::SetUnfocusedVolumeMultiplier(0.15f);
        UE_LOG(LogAlbionHost, Display, TEXT("[Audio] Enabled unfocused audio mixer (multiplier=0.15)"));
    }

    bUseStaticEntityInstancing = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoStaticInstancing"));
    bUseStaticTerrainMeshes = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoStaticTerrain"));
    bPerfCulling = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoPerfCulling"));
    bGuestPacedEntitySync = !FParse::Param(FCommandLine::Get(), TEXT("AlbionPerFrameEntitySync"));
    bSkinRateLod = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoSkinRateLod"));
    bStaticMorphEntities = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoStaticMorphEntities"));
    bStaticSkinnedEntities = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoStaticSkinnedMesh"));
    bStatedPropShadows = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoStatedPropShadows"));
    bTreeLod = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoTreeLod"));
    bBlendNpcMotion = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoNpcMotionBlend"));
    bBlendNpcChildren = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoNpcChildBlend"));
    bCameraFadeHide = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoCameraFadeHide"));
    bDitherFade = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoDitherFade"));
    bStatedDrawDistances = !FParse::Param(FCommandLine::Get(), TEXT("AlbionNoStatedDrawDistance"));
    UE_LOG(LogAlbionHost, Display, TEXT("[Perf] Tree _LOD1 distance switching %s"), bTreeLod ? TEXT("enabled") : TEXT("disabled (-AlbionNoTreeLod)"));
    // TSR at native resolution: a 100% history (Epic quality defaults to 200%) looked identical in A/B crops
    // and saves ~0.35 ms of GPU per frame at 1280x720 (more at higher resolutions). Override: -AlbionTsrHistory200.
    if (!FParse::Param(FCommandLine::Get(), TEXT("AlbionTsrHistory200")))
    {
        if (IConsoleVariable* TsrHistory = IConsoleManager::Get().FindConsoleVariable(TEXT("r.TSR.History.ScreenPercentage")))
        {
            TsrHistory->Set(100.0f, ECVF_SetByCode);
        }
    }
    UE_LOG(LogAlbionHost, Display, TEXT("[Perf] Stated prop shadow casting (foliage off, per-placement flags, tree _shadow proxies) %s"),
        bStatedPropShadows ? TEXT("enabled") : TEXT("disabled (-AlbionNoStatedPropShadows)"));
    UE_LOG(LogAlbionHost, Display, TEXT("[Perf] Cached-draw skinned entity meshes %s"),
        bStaticSkinnedEntities ? TEXT("enabled") : TEXT("disabled (-AlbionNoStaticSkinnedMesh)"));
    UE_LOG(LogAlbionHost, Display, TEXT("[Perf] Static terrain/water meshes %s; guest-paced entity sync %s; skin rate LOD %s; static morph entities %s"),
        bUseStaticTerrainMeshes ? TEXT("enabled") : TEXT("disabled (-AlbionNoStaticTerrain)"),
        bGuestPacedEntitySync ? TEXT("enabled") : TEXT("disabled (-AlbionPerFrameEntitySync)"),
        bSkinRateLod ? TEXT("enabled") : TEXT("disabled (-AlbionNoSkinRateLod)"),
        bStaticMorphEntities ? TEXT("enabled") : TEXT("disabled (-AlbionNoStaticMorphEntities)"));
    bForceSynchronousSkinning = FParse::Param(FCommandLine::Get(), TEXT("AlbionSyncSkinning"));
    UE_LOG(LogAlbionHost, Display, TEXT("[Perf] Static entity instancing %s"), bUseStaticEntityInstancing ? TEXT("enabled") : TEXT("disabled (-AlbionNoStaticInstancing)"));
    bGuestBooted = GI->EnsureGuestBooted();
    BnkFs = GI->GetBnkFileSystem();
    ModHost = GI->GetModHost();
    BnkMountDone = MakeShared<TAtomic<bool>>(BnkFs.IsValid() && BnkFs->IsMounted());
    bBnkMounting = false;
    if (bGuestBooted && AudioComp)
    {
        AudioComp->AttachToGuestRing();
        AudioComp->Start();
        UE_LOG(LogAlbionHost, Display, TEXT("[Audio] Started UAlbionAudioComponent after guest boot (isPlaying=%s)"),
            AudioComp->IsPlaying() ? TEXT("yes") : TEXT("no"));
    }
    bSilentAudioDrainAvailable = bGuestBooted && FAlbionHostBridge::Get().HasRuntimeAudioRing() &&
        (FParse::Param(FCommandLine::Get(), TEXT("nosound")) || !FApp::CanEverRenderAudio());
    SilentAudioScratch.SetNumUninitialized(16 * FAlbionHostBridge::GuestAudioFloatsPerFrame);
    // Off by default: an always-running guest audio worker made the CJ-54 lock stall far more
    // frequent. QA scripts enable it with "audiodrain 1" around dialogue-timed quest beats.
    bSilentAudioDrain = bSilentAudioDrainAvailable && FParse::Param(FCommandLine::Get(), TEXT("AlbionAudioDrain"));
    if (bSilentAudioDrain)
    {
        UE_LOG(LogAlbionHost, Display, TEXT("[Audio] No audio device: draining guest audio silently at 48 kHz"));
    }
}

void AAlbionWorldActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
    StopLiveQaRecording();
    VideoPlayer.Stop();
    if (OverlayWidget.IsValid() && GEngine && GEngine->GameViewport)
    {
        GEngine->GameViewport->RemoveViewportWidgetContent(OverlayWidget.ToSharedRef());
        OverlayWidget.Reset();
    }
    ClearRegionMeshes();
    TextureCache.Reset();
    MaterialCache.Reset();
    MatArgsByMaterial.Reset();
    TextureCutoutFlags.Reset();
    FailedTextures.Reset();
    ModHost.Reset();
    BnkFs.Reset();
    Super::EndPlay(EndPlayReason);
}

void AAlbionWorldActor::Tick(float DeltaTime)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionWorldTick);
    Super::Tick(DeltaTime);

    const float SafeDelta = FMath::Clamp(DeltaTime, 0.0005f, 0.1f);
    // Time-constant smoothing (~0.15 s), independent of frame rate.
    SmoothedFps = FMath::Lerp(SmoothedFps, 1.0f / SafeDelta, 1.0f - FMath::Exp(-SafeDelta / 0.15f));

    if (!bGuestBooted)
    {
        UpdateOverlay(SafeDelta);
        return;
    }

    if (bSilentAudioDrain)
    {
        SilentAudioFrameAccumulator = FMath::Min(SilentAudioFrameAccumulator + DeltaTime * (48000.0 / 256.0), 16.0);
        const uint32 WantFrames = static_cast<uint32>(SilentAudioFrameAccumulator);
        if (WantFrames > 0)
        {
            const uint32 Popped = FAlbionHostBridge::Get().PopAudioFrames(SilentAudioScratch.GetData(), FMath::Min(WantFrames, 16u));
            SilentAudioFramesDrained += Popped;
            SilentAudioFrameAccumulator = FMath::Max(0.0, SilentAudioFrameAccumulator - static_cast<double>(WantFrames));
        }
    }

    UAlbionGameInstance* GI = Cast<UAlbionGameInstance>(GetGameInstance());
    const FString GameDir = GI ? GI->GetIsolationConfig().GameDirectory : FString();

    const double TTickStart = FPlatformTime::Seconds();
    CurrentFramePerf = FPerfFrameSample{};
    CurrentFramePerf.FrameMs = DeltaTime * 1000.0f;
    CurrentFramePerf.GameThreadMs = static_cast<float>(FPlatformTime::ToMilliseconds(GGameThreadTime));
    CurrentFramePerf.RenderThreadMs = static_cast<float>(FPlatformTime::ToMilliseconds(GRenderThreadTime));
    CurrentFramePerf.RhiThreadMs = static_cast<float>(FPlatformTime::ToMilliseconds(GRHIThreadTime));
    CurrentFramePerf.GpuMs = static_cast<float>(FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles()));

    const bool bFsReady = BnkFs.IsValid() && BnkMountDone.IsValid() && BnkMountDone->Load();
    if (bFsReady && !bFontLibraryLoadAttempted && !GameDir.IsEmpty())
    {
        bFontLibraryLoadAttempted = true;
        FontLibrary.LoadFromGameDataRoot(GameDir);
    }

    const double TModStart = FPlatformTime::Seconds();
    PumpModEvents();
    PumpGuiNativeCalls();
    if (bFsReady)
    {
        BgfToldStore.Pump(FAlbionHostBridge::Get(), *BnkFs, TModStart);
    }
    const double TModEnd = FPlatformTime::Seconds();
    CurrentFramePerf.ModGuiMs = static_cast<float>((TModEnd - TModStart) * 1000.0);

    PumpInput(SafeDelta);
    VideoPlayer.Tick(SafeDelta, GameDir, bFsReady ? BnkFs.Get() : nullptr, AudioComp);
    SyncLevelAndWorld();
    SyncCamera(SafeDelta);

    const double TLightsStart = FPlatformTime::Seconds();
    SyncLighting();
    SyncLocalLights();
    const double TLightsMid = FPlatformTime::Seconds();

    SyncEntities(SafeDelta);
    const double TEntEnd = FPlatformTime::Seconds();
    CurrentFramePerf.EntitiesTotalMs = static_cast<float>((TEntEnd - TLightsMid) * 1000.0);

    const double TFxStart = FPlatformTime::Seconds();
    SyncFxMeshes();
    SyncParticles();
    const double TFxEnd = FPlatformTime::Seconds();
    CurrentFramePerf.LightsFxPtxMs = static_cast<float>(((TLightsMid - TLightsStart) + (TFxEnd - TFxStart)) * 1000.0);

    const double TStepStart = FPlatformTime::Seconds();
    PumpGuestStep(SafeDelta);
    const double NowSec = FPlatformTime::Seconds();
    CurrentFramePerf.GuestStepMs = static_cast<float>((NowSec - TStepStart) * 1000.0);

    TickPendingSaveAction(NowSec);
    TickPendingOptionsAdjust(NowSec);
    TickHeldQuestRewardCleanup(NowSec);

    const double TOverlayStart = FPlatformTime::Seconds();
    UpdateOverlay(SafeDelta);
    const double TTickEnd = FPlatformTime::Seconds();
    CurrentFramePerf.OverlayMs = static_cast<float>((TTickEnd - TOverlayStart) * 1000.0);

    // Drain incremental GC purge strictly in bounded slices (preferring covered transition frames)
    PumpTransitionPurge(bLastFrameVisuallyCovered || IsRegionCovered());

    if (bTransitionPostLoadCaptureActive && !IsRegionCovered() && !bLastFrameVisuallyCovered &&
        FAlbionHostBridge::Get().WorldIsReady())
    {
        if (TransitionPostLoadVisibleFramesMs.Num() == 0 && TransitionDetectedAt > 0.0)
        {
            TransitionTotalWallMs = (FPlatformTime::Seconds() - TransitionDetectedAt) * 1000.0;
        }
        TransitionPostLoadVisibleFramesMs.Add(DeltaTime * 1000.0f);
        if (TransitionPostLoadVisibleFramesMs.Num() >= 5)
        {
            bTransitionPostLoadCaptureActive = false;
            UE_LOG(LogAlbionHost, Display,
                TEXT("[World][Transition] SUMMARY '%s' | coverWaitFrames=%d landedOnVisible=%d | totalTransitionMs=%.2f coverAfterLoadMs=%.2f | destroyMs=%.2f gcMarkMs=%.2f incPurgeTotalMs=%.2f(slices=%d maxSlice=%.2fms visibleSlices=%d) assetLoadMs=%.2f(terrain=%.1f water=%.1f propDec=%.1f propTex=%.1f propMesh=%.1f propInst=%.1f sky=%.1f) | first5VisibleFramesMs=[%.2f, %.2f, %.2f, %.2f, %.2f]"),
                *TransitionLabel,
                TransitionCoverWaitFrames,
                bTransitionLandedOnVisibleFrame ? 1 : 0,
                TransitionTotalWallMs,
                TransitionCoverAfterLoadMs,
                TransitionDestroyMs,
                TransitionGcMarkMs,
                TransitionIncPurgeTotalMs,
                TransitionIncPurgeSlices,
                TransitionIncPurgeMaxSliceMs,
                TransitionIncPurgeVisibleSlices,
                TransitionAssetLoadMs,
                TransitionTerrainMs,
                TransitionWaterMs,
                TransitionPropDecodeMs,
                TransitionPropTexMs,
                TransitionPropMeshMs,
                TransitionPropInstMs,
                TransitionSkyMs,
                TransitionPostLoadVisibleFramesMs[0],
                TransitionPostLoadVisibleFramesMs[1],
                TransitionPostLoadVisibleFramesMs[2],
                TransitionPostLoadVisibleFramesMs[3],
                TransitionPostLoadVisibleFramesMs[4]);
        }
    }

    CurrentFramePerf.TickTotalMs = static_cast<float>((FPlatformTime::Seconds() - TTickStart) * 1000.0);
    CurrentFramePerf.EntityTotal = ScratchEntities.Num();
    CurrentFramePerf.EntityRendered = (EntityComponents.Num() + StaticEntityInstances.Num());
    CurrentFramePerf.SkinRigs = ActiveSkinnedRigs;
    CurrentFramePerf.BgfQuads = LastBgfHudQuadCount + LastBgfScreenQuadCount;

    if (bPerfRecording)
    {
        PerfSamples.Add(CurrentFramePerf);
        if (CurrentFramePerf.FrameMs > 16.7f)
        {
            // Hitch attribution: FrameMs is the previous frame's wall time; thread/GPU times are the engine's last
            // completed values, the tick fields are this frame's host work. GC age separates collector stalls.
            const FPerfFrameSample& H = CurrentFramePerf;
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Hitch] '%s' frame=%.2fms GT=%.2f RT=%.2f RHI=%.2f GPU=%.2f | tick=%.2f ent=%.2f(get=%.2f loop=%.2f miss=%.2f(n=%d) create=%.2f skin=%.2f xform=%.2f) guest=%.2f lfx=%.2f ovl=%.2f mod=%.2f | sinceGC=%.2fs gcCount=%d"),
                *PerfLabel, H.FrameMs, H.GameThreadMs, H.RenderThreadMs, H.RhiThreadMs, H.GpuMs, H.TickTotalMs, H.EntitiesTotalMs,
                H.EntitiesGetMs, H.EntitiesLoopMs, H.EntitiesMissingMs, H.EntitiesMissingCount, H.EntitiesCreateMs, H.EntitiesSkinMs,
                H.EntitiesXformMs, H.GuestStepMs, H.LightsFxPtxMs, H.OverlayMs, H.ModGuiMs,
                LastGarbageCollectAt > 0.0 ? FPlatformTime::Seconds() - LastGarbageCollectAt : -1.0, GarbageCollectCount);
        }
        if (PerfEndSec > 0.0 && TTickEnd >= PerfEndSec)
        {
            FinishPerfCapture();
        }
    }

    if (NowSec >= NextAudioLogAt)
    {
        NextAudioLogAt = NowSec + 4.0;
        LogAudioTelemetry(TEXT("Periodic"));
    }
}

void AAlbionWorldActor::BeginPerfCapture(const FString& Label, double DurationSeconds)
{
    PerfLabel = Label;
    PerfSamples.Reset();
    PerfSamples.Reserve(FMath::Clamp(static_cast<int32>(FMath::Max(DurationSeconds, 5.0) * 180.0), 256, 8192));
    PerfStartSec = FPlatformTime::Seconds();
    PerfEndSec = (DurationSeconds > 0.0) ? (PerfStartSec + DurationSeconds) : 0.0;
    bPerfRecording = true;
    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][PerfBench] START '%s' dur=%.2fs lvl=%s ents=%d rendered=%d skinned=%d"),
        *PerfLabel, DurationSeconds, *CurrentLevelName, ScratchEntities.Num(), (EntityComponents.Num() + StaticEntityInstances.Num()), ActiveSkinnedRigs);
}

void AAlbionWorldActor::FinishPerfCapture()
{
    if (!bPerfRecording) return;
    bPerfRecording = false;
    const double Elapsed = FMath::Max(1e-4, FPlatformTime::Seconds() - PerfStartSec);
    const int32 N = PerfSamples.Num();
    if (N == 0)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[LiveQA][PerfBench] END '%s' (0 frames captured)"), *PerfLabel);
        return;
    }

    auto StatField = [&](TFunctionRef<float(const FPerfFrameSample&)> Getter, float& OutMed, float& OutP95, float& OutP99, float& OutMin, float& OutMax, float& OutAvg)
    {
        TArray<float> V;
        V.SetNumUninitialized(N);
        double Sum = 0.0;
        for (int32 i = 0; i < N; ++i)
        {
            const float X = Getter(PerfSamples[i]);
            V[i] = X;
            Sum += X;
        }
        V.Sort();
        OutMin = V[0];
        OutMax = V[N - 1];
        OutMed = V[N / 2];
        OutP95 = V[FMath::Clamp(static_cast<int32>(0.95f * static_cast<float>(N - 1)), 0, N - 1)];
        OutP99 = V[FMath::Clamp(static_cast<int32>(0.99f * static_cast<float>(N - 1)), 0, N - 1)];
        OutAvg = static_cast<float>(Sum / static_cast<double>(N));
    };

    float FMed, FP95, FP99, FMin, FMax, FAvg;
    StatField([](const FPerfFrameSample& S){ return S.FrameMs; }, FMed, FP95, FP99, FMin, FMax, FAvg);
    int32 Over16 = 0, Over33 = 0, Over50 = 0;
    double SumEnt = 0, SumRend = 0, SumXform = 0, SumRig = 0, SumSkinUp = 0, SumSkinSec = 0, SumSkinV = 0, SumBgfQ = 0;
    for (const FPerfFrameSample& S : PerfSamples)
    {
        if (S.FrameMs > 16.67f) ++Over16;
        if (S.FrameMs > 33.33f) ++Over33;
        if (S.FrameMs > 50.00f) ++Over50;
        SumEnt += S.EntityTotal; SumRend += S.EntityRendered; SumXform += S.XformCalls;
        SumRig += S.SkinRigs; SumSkinUp += S.SkinUpdated; SumSkinSec += S.SkinSections;
        SumSkinV += S.SkinVerts; SumBgfQ += S.BgfQuads;
    }

    float GtMed, GtP95, RtMed, RtP95, RhiMed, RhiP95, GpuMed, GpuP95, D1, D2, D3, D4;
    StatField([](const FPerfFrameSample& S){ return S.GameThreadMs; }, GtMed, GtP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.RenderThreadMs; }, RtMed, RtP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.RhiThreadMs; }, RhiMed, RhiP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.GpuMs; }, GpuMed, GpuP95, D1, D2, D3, D4);

    float TickMed, TickP95, StepMed, StepP95, EntMed, EntP95, GetEMed, GetEP95, XfMed, XfP95, SkMed, SkP95, CrMed, CrP95;
    float LfxMed, LfxP95, OvMed, OvP95, BgfMed, BgfP95, MgMed, MgP95;
    StatField([](const FPerfFrameSample& S){ return S.TickTotalMs; }, TickMed, TickP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.GuestStepMs; }, StepMed, StepP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.EntitiesTotalMs; }, EntMed, EntP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.EntitiesGetMs; }, GetEMed, GetEP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.EntitiesXformMs; }, XfMed, XfP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.EntitiesSkinMs; }, SkMed, SkP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.EntitiesCreateMs; }, CrMed, CrP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.LightsFxPtxMs; }, LfxMed, LfxP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.OverlayMs; }, OvMed, OvP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.BgfEvalMs; }, BgfMed, BgfP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.ModGuiMs; }, MgMed, MgP95, D1, D2, D3, D4);
    float LoopMed, LoopP95, MissMed, MissP95, TailMed, TailP95, MissCMed, MissCP95;
    StatField([](const FPerfFrameSample& S){ return S.EntitiesLoopMs; }, LoopMed, LoopP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.EntitiesMissingMs; }, MissMed, MissP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return S.EntitiesTailMs; }, TailMed, TailP95, D1, D2, D3, D4);
    StatField([](const FPerfFrameSample& S){ return static_cast<float>(S.EntitiesMissingCount); }, MissCMed, MissCP95, D1, D2, D3, D4);

    UE_LOG(LogAlbionHost, Display,
        TEXT("[LiveQA][PerfBench] RESULT '%s' | lvl=%s frames=%d elapsed=%.2fs | frameMs(med=%.2f p95=%.2f p99=%.2f min=%.2f max=%.2f avg=%.2f) | fps(med=%.1f p95=%.1f avg=%.1f) | hitches(>16.7ms=%d >33.3ms=%d >50ms=%d)"),
        *PerfLabel, *CurrentLevelName, N, Elapsed,
        FMed, FP95, FP99, FMin, FMax, FAvg,
        (FMed > 1e-3f) ? (1000.0f / FMed) : 0.0f,
        (FP95 > 1e-3f) ? (1000.0f / FP95) : 0.0f,
        static_cast<float>(N) / static_cast<float>(Elapsed),
        Over16, Over33, Over50);
    UE_LOG(LogAlbionHost, Display,
        TEXT("[LiveQA][PerfBench]  THREADS(med/p95 ms): Game=%.2f/%.2f Render=%.2f/%.2f RHI=%.2f/%.2f GPU=%.2f/%.2f"),
        GtMed, GtP95, RtMed, RtP95, RhiMed, RhiP95, GpuMed, GpuP95);
    UE_LOG(LogAlbionHost, Display,
        TEXT("[LiveQA][PerfBench]  ACTOR_TICK(med/p95 ms): Total=%.2f/%.2f Entities=%.2f/%.2f [GetEnt=%.2f/%.2f Xform=%.2f/%.2f Skin=%.2f/%.2f Create=%.2f/%.2f] GuestStep=%.2f/%.2f LightsFxPtx=%.2f/%.2f Overlay=%.2f/%.2f [Bgf=%.2f/%.2f] ModGui=%.2f/%.2f"),
        TickMed, TickP95, EntMed, EntP95, GetEMed, GetEP95, XfMed, XfP95, SkMed, SkP95, CrMed, CrP95,
        StepMed, StepP95, LfxMed, LfxP95, OvMed, OvP95, BgfMed, BgfP95, MgMed, MgP95);
    UE_LOG(LogAlbionHost, Display,
        TEXT("[LiveQA][PerfBench]  ENT_PHASES(med/p95 ms): Loop=%.2f/%.2f Missing=%.2f/%.2f (count %.0f/%.0f) Tail=%.2f/%.2f"),
        LoopMed, LoopP95, MissMed, MissP95, MissCMed, MissCP95, TailMed, TailP95);
    UE_LOG(LogAlbionHost, Display,
        TEXT("[LiveQA][PerfBench]  COUNTS(avg/frame): ents=%.0f rendered=%.0f xformCalls=%.0f skinRigs=%.0f skinUpdated=%.1f skinSections=%.1f skinVerts=%.0f bgfQuads=%.1f staticInst=%d procEnt=%d ismComps=%d"),
        SumEnt / N, SumRend / N, SumXform / N, SumRig / N, SumSkinUp / N, SumSkinSec / N, SumSkinV / N, SumBgfQ / N,
        StaticEntityInstances.Num(), EntityComponents.Num(), StaticEntityISMs.Num());
    {
        // Why entities are still procedural (dynamic relevance): skinned rigs vs non-skinned by model-hash kind.
        int32 PSkinned = 0, PStaticMorph = 0, PStaticHashed = 0, PStaticTris = 0;
        for (const auto& Pair : EntityComponents)
        {
            const UProceduralMeshComponent* C = Pair.Value;
            if (!C) continue;
            if (EntityRigs.Contains(Pair.Key)) { ++PSkinned; continue; }
            if (EntityMorphAddresses.Contains(Pair.Key)) ++PStaticMorph; else ++PStaticHashed;
            for (int32 s = 0; s < C->GetNumSections(); ++s)
            {
                if (const FProcMeshSection* S = const_cast<UProceduralMeshComponent*>(C)->GetProcMeshSection(s)) PStaticTris += S->ProcIndexBuffer.Num() / 3;
            }
        }
        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][PerfBench]  PROC_ENT: skinned=%d nonSkinnedMorph=%d nonSkinnedHashed=%d nonSkinnedTris=%d"),
            PSkinned, PStaticMorph, PStaticHashed, PStaticTris);
    }

    if (Over16 > 0)
    {
        TArray<int32> HitchIdx;
        HitchIdx.Reserve(Over16);
        for (int32 i = 0; i < N; ++i)
        {
            if (PerfSamples[i].FrameMs > 16.67f) HitchIdx.Add(i);
        }
        HitchIdx.Sort([&](int32 A, int32 B) { return PerfSamples[A].FrameMs > PerfSamples[B].FrameMs; });
        const int32 ShowCount = FMath::Min(HitchIdx.Num(), 3);
        for (int32 k = 0; k < ShowCount; ++k)
        {
            const int32 Idx = HitchIdx[k];
            const FPerfFrameSample& S = PerfSamples[Idx];
            UE_LOG(LogAlbionHost, Display,
                TEXT("[LiveQA][PerfBench]  WORST_FRAME[%d] idx=%d/%d frame=%.2fms | Thr(Game=%.2f Render=%.2f RHI=%.2f GPU=%.2f) | Tick=%.2f [Ent=%.2f(Get=%.2f Xf=%.2f Sk=%.2f Cr=%.2f) Step=%.2f Lfx=%.2f Ov=%.2f(Bgf=%.2f) ModGui=%.2f] | xform=%d skinUp=%d skinV=%d"),
                k, Idx, N, S.FrameMs, S.GameThreadMs, S.RenderThreadMs, S.RhiThreadMs, S.GpuMs,
                S.TickTotalMs, S.EntitiesTotalMs, S.EntitiesGetMs, S.EntitiesXformMs, S.EntitiesSkinMs, S.EntitiesCreateMs,
                S.GuestStepMs, S.LightsFxPtxMs, S.OverlayMs, S.BgfEvalMs, S.ModGuiMs,
                S.XformCalls, S.SkinUpdated, S.SkinVerts);
        }
    }
}

void AAlbionWorldActor::LogAudioTelemetry(const TCHAR* Context)
{
    if (!AudioComp) return;
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    const FAlbionAudioTelemetry T = AudioComp->GetTelemetry();
    uint32 Q = 0;
    uint64 Push = 0, Pop = 0, Drop = 0;
    bool bDrv = false;
    Bridge.AudioStats(Q, Push, Pop, Drop, bDrv);
    UE_LOG(LogAlbionHost, Display,
        TEXT("[Audio %s] playing=%d attached=%d rate=%d ch=%d cbs=%llu pulled=%llu samples=%llu nonzero=%llu vidNonZero=%llu nonFinite=%llu peak=%.4f rms=%.4f | guest(drv=%d q=%u push=%llu pop=%llu drop=%llu)"),
        Context, AudioComp->IsPlaying() ? 1 : 0, T.bConsumerAttached ? 1 : 0,
        T.SampleRate, T.Channels, T.Callbacks, T.FramesPulled,
        T.TotalSamplesOut, T.NonZeroSamplesOut, T.VideoNonZeroSamples, T.NonFiniteSanitized,
        T.PeakAbs, T.RecentRms, bDrv ? 1 : 0, Q, Push, Pop, Drop);
}

bool AAlbionWorldActor::TryGetHeroWorldPosGuest(FVector& OutGuestPos) const
{
    OutGuestPos = FVector::ZeroVector;
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    FAlbionHeroVitals V;
    if (!Bridge.TryGetHeroVitals(V) || V.Hero == 0u) return false;
    for (const FAlbionGuestEntity& E : ScratchEntities)
    {
        if (E.Address == V.Hero)
        {
            OutGuestPos = E.Position;
            return true;
        }
    }
    return false;
}

void AAlbionWorldActor::SyncLighting()
{
    const double Now = FPlatformTime::Seconds();
    if (Now < NextLightSyncAt) return;
    NextLightSyncAt = Now + 0.35;

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsInGame() || !SunLight || !SkyLight) return;

    FAlbionClassicFrame Frame;
    const bool bHaveFrame = Bridge.TryGetClassicFrame(Frame);

    float Tod = 0.5f;
    int32 Day = 0, Moon = 0;
    bool bFrozen = false;
    const bool bHaveTod = Bridge.TryGetTimeOfDay(Tod, Day, bFrozen, Moon);
    if (bHaveTod)
    {
        Tod = FMath::Frac(Tod);
    }

    if (bHaveFrame && Frame.bHasScene)
    {
        const FVector WindUE = FAlbionHostBridge::GuestDirToUnreal(Frame.WindDirGuest);
        if (!WindUE.IsNearlyZero())
        {
            CurrentWindDirUE = WindUE.GetSafeNormal();
        }
        CurrentWindSpeed = FMath::Clamp(Frame.WindSpeed, 0.2f, 12.0f);
    }

    // Determine whether this region has an outdoor sky (Engine_LightingFrame.cs:456-469, 578-587).
    // Sky-less caves/tombs (e.g. Thag's Cave) state zero sky/main light and rely on local torch/brazier lights
    // plus subtle cave ambient; keeping outdoor SkyAtmosphere/SunLight/SkyLight on floods caves and reflects
    // bright white outdoor sky across subterranean water pools.
    // Bandit Coast and Lion's Head Isle are outdoors despite their Caves paths.
    const bool bOutdoorCaveRegion =
        CurrentLevelName.EndsWith(TEXT("WestcliffExterior"), ESearchCase::IgnoreCase) ||
        CurrentLevelName.EndsWith(TEXT("TreasureIsland"), ESearchCase::IgnoreCase);
    const bool bIsCaveLevel = !bOutdoorCaveRegion && (
        CurrentLevelName.Contains(TEXT("Caves\\"), ESearchCase::IgnoreCase) ||
        CurrentLevelName.Contains(TEXT("Caves/"), ESearchCase::IgnoreCase) ||
        CurrentLevelName.Contains(TEXT("Tombs\\"), ESearchCase::IgnoreCase) ||
        CurrentLevelName.Contains(TEXT("Tombs/"), ESearchCase::IgnoreCase));
    const bool bHasSky = (bHaveFrame && Frame.bHasScene)
        ? (!bIsCaveLevel && (Frame.bHasSky || Frame.bHasSunTwin))
        : !bIsCaveLevel;
    const bool bSkyModeChanged = (bHasSky != bLastRegionHasSky);

    if (LastLoggedLightingRegion != LoadedRegionKey && !LoadedRegionKey.IsEmpty())
    {
        LastLoggedLightingRegion = LoadedRegionKey;
        UE_LOG(LogAlbionHost, Display,
            TEXT("[Lighting] Region '%s' hasSky=%d (cave=%d frameScene=%d frameSky=%d sunTwin=%d) | sun=(%.3f,%.3f,%.3f) themeMain=(%.3f,%.3f,%.3f) amb=(%.3f,%.3f,%.3f) rayleigh=(%.3f,%.3f,%.3f) mie=(%.3f,%.3f,%.3f) tod=%.2f"),
            *LoadedRegionKey, bHasSky ? 1 : 0, bIsCaveLevel ? 1 : 0,
            (bHaveFrame && Frame.bHasScene) ? 1 : 0, (bHaveFrame && Frame.bHasSky) ? 1 : 0, (bHaveFrame && Frame.bHasSunTwin) ? 1 : 0,
            Frame.SunColor.R, Frame.SunColor.G, Frame.SunColor.B,
            Frame.ThemeMainLightColor.R, Frame.ThemeMainLightColor.G, Frame.ThemeMainLightColor.B,
            Frame.AmbientColor.R, Frame.AmbientColor.G, Frame.AmbientColor.B,
            Frame.AtmosphereRayleigh.R, Frame.AtmosphereRayleigh.G, Frame.AtmosphereRayleigh.B,
            Frame.AtmosphereMie.R, Frame.AtmosphereMie.G, Frame.AtmosphereMie.B,
            Tod);
    }

    if (SkyAtmosphere && SkyAtmosphere->IsVisible() != bHasSky)
    {
        SkyAtmosphere->SetVisibility(bHasSky);
    }

    if (!bHasSky)
    {
        // Sky-less cave / tomb lighting: hide SkyAtmosphere and disable real-time SkyLight capture
        // (avoids UE5's red "requires SkyAtmosphere" on-screen warning and stops bright outdoor sky
        // reflections on subterranean pools). Provide soft non-shadowed ambient fill derived from
        // guest ClassicFrame.AmbientColor while live local torches/braziers (SyncLocalLights) supply
        // warm directional cave pools.
        if (SkyLight)
        {
            if (SkyLight->bRealTimeCapture)
            {
                SkyLight->bRealTimeCapture = false;
                SkyLight->MarkRenderStateDirty();
            }
            if (SkyLight->IsVisible())
            {
                SkyLight->SetVisibility(false);
            }
        }

        FLinearColor CaveAmb(0.55f, 0.56f, 0.62f, 1.0f);
        float CaveFillIntensity = 1.45f;
        if (bHaveFrame)
        {
            const float MaxAmb = FMath::Max3(Frame.AmbientColor.R, Frame.AmbientColor.G, Frame.AmbientColor.B);
            if (MaxAmb > 0.02f)
            {
                CaveAmb = FLinearColor(
                    FMath::Lerp(0.55f, Frame.AmbientColor.R / MaxAmb, 0.50f),
                    FMath::Lerp(0.56f, Frame.AmbientColor.G / MaxAmb, 0.50f),
                    FMath::Lerp(0.62f, Frame.AmbientColor.B / MaxAmb, 0.50f),
                    1.0f);
                CaveFillIntensity = FMath::Clamp(0.95f + MaxAmb * 1.15f, 1.05f, 1.85f);
            }
        }
        SunLight->SetRelativeRotation(FRotator(-72.0f, -35.0f, 0.0f));
        SunLight->SetCastShadows(false);
        SunLight->SetLightColor(CaveAmb);
        SunLight->SetIntensity(CaveFillIntensity);
        if (PostProcess && !FMath::IsNearlyEqual(PostProcess->Settings.AutoExposureBias, DayExposureBias, 0.005f))
        {
            PostProcess->Settings.AutoExposureBias = DayExposureBias; // caves keep the daytime exposure contract
        }

        if (bSkyModeChanged)
        {
            bLastRegionHasSky = false;
            LastSkyRecaptureSunRot = FRotator(-999.0f, -999.0f, 0.0f);
        }

        // Keep subterranean pools translucent & naturally tinted (no outdoor bright sky sheen)
        for (UMaterialInstanceDynamic* WMid : WaterDynamicMaterials)
        {
            if (!WMid) continue;
            WMid->SetVectorParameterValue(TEXT("SurfaceColor"), FLinearColor(0.08f, 0.17f, 0.20f, 1.0f));
            WMid->SetVectorParameterValue(TEXT("DeepColor"), FLinearColor(0.02f, 0.06f, 0.085f, 1.0f));
            WMid->SetScalarParameterValue(TEXT("MinOpacity"), 0.16f);
            WMid->SetScalarParameterValue(TEXT("MaxOpacity"), 0.58f);
            WMid->SetScalarParameterValue(TEXT("WaterRoughness"), 0.22f);
            WMid->SetScalarParameterValue(TEXT("WaterSpecular"), 0.30f);
            WMid->SetScalarParameterValue(TEXT("DepthFadeDist"), 250.0f);
        }

        if (HeightFog)
        {
            Bridge.GetClassicMists(ScratchMists);
            ActiveMistVolumeCount = ScratchMists.Num();
            HeightFog->SetFogDensity(0.00065f);
            HeightFog->SetStartDistance(1400.0f);
            HeightFog->SetFogInscatteringColor(FLinearColor(0.05f, 0.06f, 0.075f, 1.0f));
            HeightFog->SetFogMaxOpacity(0.42f);
        }
        return;
    }

    // Outdoor sky-lit region
    if (!SunLight->CastShadows)
    {
        SunLight->SetCastShadows(true);
    }
    if (SkyLight)
    {
        if (!SkyLight->bRealTimeCapture)
        {
            SkyLight->bRealTimeCapture = true;
            SkyLight->MarkRenderStateDirty();
        }
        if (!SkyLight->IsVisible())
        {
            SkyLight->SetVisibility(true);
        }
        SkyLight->bLowerHemisphereIsBlack = false;
    }
    if (bSkyModeChanged)
    {
        bLastRegionHasSky = true;
        LastSkyRecaptureSunRot = FRotator(-999.0f, -999.0f, 0.0f);
        if (SkyLight) SkyLight->RecaptureSky();
        for (UMaterialInstanceDynamic* WMid : WaterDynamicMaterials)
        {
            if (!WMid) continue;
            WMid->SetScalarParameterValue(TEXT("MinOpacity"), 0.22f);
            WMid->SetScalarParameterValue(TEXT("MaxOpacity"), 0.70f);
            WMid->SetScalarParameterValue(TEXT("WaterRoughness"), 0.18f);
            WMid->SetScalarParameterValue(TEXT("WaterSpecular"), 0.42f);
            WMid->SetScalarParameterValue(TEXT("DepthFadeDist"), 200.0f);
        }
    }

    // Determine sun direction and daylight factor combining live guest ClassicFrame + TimeOfDay
    const float SunArc = (Tod - 0.25f) * 2.0f * PI;
    const float SunElev = FMath::Sin(SunArc);
    const bool bIsDay = !bHaveTod || (SunElev > -0.08f);
    const float DayFactor = bHaveTod ? FMath::Clamp((SunElev + 0.08f) / 0.42f, 0.0f, 1.0f) : 1.0f;

    FRotator DesiredSunRot(-42.0f, -35.0f, 0.0f);
    FLinearColor DesiredSunCol(1.0f, 0.95f, 0.86f, 1.0f);
    float DesiredSunIntensity = 9.5f;
    FLinearColor DesiredSkyCol(0.86f, 0.92f, 1.0f, 1.0f);
    float DesiredSkyIntensity = 2.25f;

    if (bHaveFrame && Frame.bHasScene)
    {
        // Guest SunDirGuest is travel direction from sun (downward when Z < 0)
        FVector DirUE = FAlbionHostBridge::GuestDirToUnreal(Frame.SunDirGuest).GetSafeNormal();
        if (DirUE.Z > -0.18)
        {
            // Keep directional key light angled down enough to cast clean shadows & illuminate terrain
            DirUE.Z = -0.35;
            DirUE = DirUE.GetSafeNormal();
        }
        DesiredSunRot = DirUE.Rotation();

        const float MaxSunRgb = FMath::Max3(Frame.SunColor.R, Frame.SunColor.G, Frame.SunColor.B);
        if (MaxSunRgb > 0.05f)
        {
            // Normalize color chroma while keeping vibrant warm sun / cool moon tint
            FLinearColor NormSun(
                FMath::Lerp(1.0f, Frame.SunColor.R / MaxSunRgb, 0.55f),
                FMath::Lerp(0.95f, Frame.SunColor.G / MaxSunRgb, 0.55f),
                FMath::Lerp(0.88f, Frame.SunColor.B / MaxSunRgb, 0.55f),
                1.0f);
            DesiredSunCol = NormSun;
        }
        else if (!bIsDay)
        {
            DesiredSunCol = FLinearColor(0.72f, 0.82f, 1.0f, 1.0f);
        }

        if (bIsDay)
        {
            DesiredSunIntensity = FMath::Lerp(5.8f, 11.5f, DayFactor);
            DesiredSkyIntensity = FMath::Lerp(1.85f, 2.65f, DayFactor);
        }
        else
        {
            DesiredSunIntensity = 3.4f;
            DesiredSkyIntensity = 1.65f;
        }

        const float MaxAmbRgb = FMath::Max3(Frame.AmbientColor.R, Frame.AmbientColor.G, Frame.AmbientColor.B);
        if (MaxAmbRgb > 0.02f)
        {
            DesiredSkyCol = FLinearColor(
                FMath::Lerp(0.86f, Frame.AmbientColor.R / MaxAmbRgb, 0.45f),
                FMath::Lerp(0.91f, Frame.AmbientColor.G / MaxAmbRgb, 0.45f),
                FMath::Lerp(1.00f, Frame.AmbientColor.B / MaxAmbRgb, 0.45f),
                1.0f);
        }
    }
    else if (bIsDay)
    {
        const float Pitch = -FMath::Lerp(22.0f, 58.0f, FMath::Clamp(SunElev, 0.0f, 1.0f));
        const float Yaw = -90.0f + (Tod - 0.25f) * 360.0f;
        DesiredSunRot = FRotator(Pitch, Yaw, 0.0f);
        DesiredSunIntensity = FMath::Lerp(5.8f, 11.5f, DayFactor);
        DesiredSunCol = FMath::Lerp(FLinearColor(1.0f, 0.84f, 0.66f), FLinearColor(1.0f, 0.96f, 0.88f), DayFactor);
        DesiredSkyIntensity = FMath::Lerp(1.85f, 2.65f, DayFactor);
        DesiredSkyCol = FLinearColor(0.86f, 0.92f, 1.0f);
    }
    else
    {
        DesiredSunRot = FRotator(-38.0f, 120.0f, 0.0f);
        DesiredSunIntensity = 3.4f;
        DesiredSunCol = FLinearColor(0.72f, 0.82f, 1.0f);
        DesiredSkyIntensity = 1.65f;
        DesiredSkyCol = FLinearColor(0.68f, 0.78f, 0.95f);
    }

    // Night must read as night. The moon key light stays the atmosphere light and auto exposure would lift a
    // dim scene straight back to daylight, so deepen with the sun's depth below the horizon: dimmer moon and
    // sky fill, a cooler sky tint, and a negative exposure bias that stops the eye adapting it away.
    const float NightFactor = bHaveTod ? FMath::SmoothStep(0.0f, 1.0f, FMath::Clamp((-SunElev - 0.08f) / 0.55f, 0.0f, 1.0f)) : 0.0f;
    if (NightFactor > 0.0f)
    {
        DesiredSunIntensity = FMath::Lerp(DesiredSunIntensity, 2.3f, NightFactor);
        DesiredSkyIntensity = FMath::Lerp(DesiredSkyIntensity, 1.05f, NightFactor);
        DesiredSkyCol = FMath::Lerp(DesiredSkyCol, FLinearColor(0.50f, 0.62f, 0.95f, 1.0f), NightFactor * 0.6f);
        DesiredSunCol = FMath::Lerp(DesiredSunCol, FLinearColor(0.66f, 0.76f, 1.0f, 1.0f), NightFactor * 0.5f);
    }
    if (PostProcess)
    {
        const float Bias = FMath::Lerp(DayExposureBias, NightExposureBias, NightFactor);
        if (!FMath::IsNearlyEqual(PostProcess->Settings.AutoExposureBias, Bias, 0.005f))
        {
            PostProcess->Settings.AutoExposureBias = Bias;
        }
    }
    LastNightFactor = NightFactor;

    SunLight->SetRelativeRotation(DesiredSunRot);
    SunLight->SetIntensity(DesiredSunIntensity);
    SunLight->SetLightColor(DesiredSunCol);
    SkyLight->SetIntensity(DesiredSkyIntensity);
    SkyLight->SetLightColor(DesiredSkyCol);
    SkyLight->LowerHemisphereColor = bIsDay
        ? FLinearColor(0.30f, 0.28f, 0.23f, 1.0f)
        : FLinearColor(0.14f, 0.16f, 0.22f, 1.0f);

    if (FMath::Abs(DesiredSunRot.Pitch - LastSkyRecaptureSunRot.Pitch) > 6.0f ||
        FMath::Abs(DesiredSunRot.Yaw - LastSkyRecaptureSunRot.Yaw) > 10.0f)
    {
        LastSkyRecaptureSunRot = DesiredSunRot;
        SkyLight->RecaptureSky();
    }

    // Atmospheric fog & live guest .mist volumes
    if (HeightFog)
    {
        Bridge.GetClassicMists(ScratchMists);
        ActiveMistVolumeCount = ScratchMists.Num();

        float TargetDensity = bIsDay ? 0.0014f : 0.0020f;
        float TargetStart = bIsDay ? 1800.0f : 1200.0f;
        FLinearColor TargetFogCol = bIsDay
            ? FLinearColor(0.55f, 0.64f, 0.76f, 1.0f)
            : FLinearColor(0.22f, 0.28f, 0.42f, 1.0f);

        if (bHaveFrame && Frame.bHasScene)
        {
            const float MaxAtm = FMath::Max3(Frame.AtmosphereRayleigh.R, Frame.AtmosphereRayleigh.G, Frame.AtmosphereRayleigh.B);
            if (MaxAtm > 0.02f)
            {
                TargetFogCol = FLinearColor(
                    FMath::Clamp(FMath::Lerp(TargetFogCol.R, Frame.AtmosphereRayleigh.R / MaxAtm * 0.72f, 0.45f), 0.18f, 0.85f),
                    FMath::Clamp(FMath::Lerp(TargetFogCol.G, Frame.AtmosphereRayleigh.G / MaxAtm * 0.75f, 0.45f), 0.20f, 0.88f),
                    FMath::Clamp(FMath::Lerp(TargetFogCol.B, Frame.AtmosphereRayleigh.B / MaxAtm * 0.82f, 0.45f), 0.26f, 0.92f),
                    1.0f);
            }
        }

        // Blend active mist volumes overlapping or near the camera
        const FVector CamGuest(LastValidCameraPos.X * 0.01, -LastValidCameraPos.Y * 0.01, LastValidCameraPos.Z * 0.01);
        for (const FAlbionClassicMist& M : ScratchMists)
        {
            const bool bNear =
                CamGuest.X >= M.MinGuest.X - 60.0 && CamGuest.X <= M.MaxGuest.X + 60.0 &&
                CamGuest.Y >= M.MinGuest.Y - 60.0 && CamGuest.Y <= M.MaxGuest.Y + 60.0;
            if (!bNear) continue;
            const float MistBoost = FMath::Clamp(M.Density * M.Weight * 0.08f, 0.0f, 0.0045f);
            TargetDensity = FMath::Max(TargetDensity, 0.0016f + MistBoost);
            TargetStart = FMath::Min(TargetStart, 950.0f);
            const float MaxM = FMath::Max3(M.Color.R, M.Color.G, M.Color.B);
            if (MaxM > 0.02f)
            {
                const FLinearColor MistTint(
                    FMath::Clamp(M.Color.R / MaxM * 0.72f, 0.15f, 0.90f),
                    FMath::Clamp(M.Color.G / MaxM * 0.76f, 0.18f, 0.90f),
                    FMath::Clamp(M.Color.B / MaxM * 0.84f, 0.22f, 0.92f),
                    1.0f);
                TargetFogCol = FMath::Lerp(TargetFogCol, MistTint, 0.55f);
            }
            break;
        }

        HeightFog->SetFogDensity(TargetDensity);
        HeightFog->SetStartDistance(TargetStart);
        HeightFog->SetFogInscatteringColor(TargetFogCol);
        HeightFog->SetFogMaxOpacity(0.72f);
    }
}

void AAlbionWorldActor::SyncLocalLights()
{
    if (RegionPhase == ERegionPhase::WaitingForCover) return;

    const double Now = FPlatformTime::Seconds();
    if (Now < NextLocalLightSyncAt) return;
    NextLocalLightSyncAt = Now + 0.25;

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsInGame() || !Bridge.WorldIsActive())
    {
        ActiveLocalLightCount = 0;
        for (UPointLightComponent* PL : LocalLightPool)
        {
            if (PL && PL->IsVisible()) PL->SetVisibility(false);
        }
        return;
    }

    Bridge.GetClassicLights(ScratchLights);
    struct FCandLight { double DistSq; int32 Idx; };
    TArray<FCandLight> Candidates;
    for (int32 i = 0; i < ScratchLights.Num(); ++i)
    {
        const FAlbionClassicLight& L = ScratchLights[i];
        if (L.Type != 8 && L.Type != 9) continue; // Point or Spot only
        if (L.Intensity <= 0.01f) continue;
        const FVector PosUE = FAlbionHostBridge::GuestPosToUnreal(L.GuestPos);
        const double DistSq = FVector::DistSquared(PosUE, LastValidCameraPos);
        if (DistSq > (8500.0 * 8500.0)) continue;
        Candidates.Add({ DistSq, i });
    }
    Candidates.Sort([](const FCandLight& A, const FCandLight& B) { return A.DistSq < B.DistSq; });

    constexpr int32 MaxPooledLights = 16;
    const int32 UseCount = FMath::Min(Candidates.Num(), MaxPooledLights);

    for (int32 i = 0; i < UseCount; ++i)
    {
        const FAlbionClassicLight& L = ScratchLights[Candidates[i].Idx];
        const FVector PosUE = FAlbionHostBridge::GuestPosToUnreal(L.GuestPos);
        const float EffRadiusCm = FMath::Clamp(FMath::Max(L.Range * L.RangeScale, L.Radius) * 100.0f, 180.0f, 4500.0f);
        const float MaxRgb = FMath::Max3(L.Color.R, L.Color.G, L.Color.B);
        const FLinearColor NormCol = (MaxRgb > 1e-4f)
            ? FLinearColor(L.Color.R / MaxRgb, L.Color.G / MaxRgb, L.Color.B / MaxRgb, 1.0f)
            : FLinearColor(1.0f, 0.85f, 0.65f, 1.0f);
        const float UeIntensity = FMath::Clamp(L.Intensity * FMath::Max(MaxRgb, 0.5f) * 6.0f, 0.5f, 35.0f);
        const FColor NewFCol = NormCol.ToFColor(true);

        if (i >= LocalLightPool.Num())
        {
            // Configure all light parameters BEFORE RegisterComponent() so the initial proxy is created once
            // with final transform/radius/color/intensity (no redundant mid-frame proxy mutations).
            UPointLightComponent* PL = NewObject<UPointLightComponent>(this);
            PL->SetupAttachment(RootScene);
            PL->SetMobility(EComponentMobility::Movable);
            PL->SetCastShadows(false);
            PL->bUseInverseSquaredFalloff = false;
            PL->LightFalloffExponent = 2.0f;
            PL->AttenuationRadius = EffRadiusCm;
            PL->LightColor = NewFCol;
            PL->Intensity = UeIntensity;
            PL->SetRelativeLocation(PosUE);
            PL->SetVisibility(true);
            PL->RegisterComponent();
            LocalLightPool.Add(PL);
            continue;
        }

        UPointLightComponent* PL = LocalLightPool[i];
        if (!PL) continue;

        const bool bWasVisible = PL->IsVisible();
        const bool bPosChanged = !PL->GetComponentLocation().Equals(PosUE, 0.5);
        const bool bRadiusChanged = !FMath::IsNearlyEqual(PL->AttenuationRadius, EffRadiusCm, 1.0f);
        const bool bColorChanged = (PL->LightColor != NewFCol);
        const bool bIntChanged = !FMath::IsNearlyEqual(PL->Intensity, UeIntensity, 0.05f);

        if (!bWasVisible)
        {
            if (bPosChanged) PL->SetWorldLocation(PosUE);
            PL->AttenuationRadius = EffRadiusCm;
            PL->LightColor = NewFCol;
            PL->Intensity = UeIntensity;
            // Toggling visibility false -> true calls MarkRenderStateDirty(), creating a fresh proxy with all new fields.
            PL->SetVisibility(true);
        }
        else
        {
            if (bPosChanged) PL->SetWorldLocation(PosUE);
            if (bRadiusChanged)
            {
                // UE 5.7 ULocalLightComponent::SetAttenuationRadius on non-shadow-casting lights calls
                // FLocalLightSceneProxy::UpdateRadius_GameThread() directly without enqueueing a SceneLightInfoUpdates
                // command, causing GPUScene.cpp:820 LightData stale ensure when only radius changes (e.g. flickering torches).
                // MarkRenderTransformDirty() forces SendRenderTransform_Concurrent() -> Scene->UpdateLightTransform(),
                // keeping both FScene::Lights bounds and GPUScene LightDataBuffer/LightDataArray synchronized.
                PL->SetAttenuationRadius(EffRadiusCm);
                PL->MarkRenderTransformDirty();
            }
            if (bColorChanged) PL->SetLightColor(NormCol);
            if (bIntChanged) PL->SetIntensity(UeIntensity);
        }
    }
    for (int32 i = UseCount; i < LocalLightPool.Num(); ++i)
    {
        if (LocalLightPool[i] && LocalLightPool[i]->IsVisible())
        {
            LocalLightPool[i]->SetVisibility(false);
        }
    }
    ActiveLocalLightCount = UseCount;
}

void AAlbionWorldActor::SyncFxMeshes()
{
    const double Now = FPlatformTime::Seconds();
    if (Now < NextFxSyncAt) return;
    NextFxSyncAt = Now + 0.1;

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsInGame() || !Bridge.WorldIsActive() || !BnkFs.IsValid() || !BnkMountDone.IsValid() || !BnkMountDone->Load())
    {
        ActiveFxMeshCount = 0;
        return;
    }

    Bridge.GetFxMeshes(ScratchFxMeshes);
    TSet<uint32> SeenFx;
    int32 Active = 0;
    constexpr int32 MaxActiveFx = 32;

    for (const FAlbionFxMesh& Fx : ScratchFxMeshes)
    {
        if (Active >= MaxActiveFx) break;
        if ((Fx.Flags & 0x800u) != 0u || Fx.Tint.A < 0.02f) continue;
        const FVector PosUE = FAlbionHostBridge::GuestPosToUnreal(Fx.GuestPos);
        if (FVector::DistSquared(PosUE, LastValidCameraPos) > (8000.0 * 8000.0)) continue;

        const uint32 Key = (Fx.Descriptor != 0u) ? Fx.Descriptor : Fx.ModelHash;
        SeenFx.Add(Key);

        UProceduralMeshComponent* Comp = FxMeshComponents.FindRef(Key);
        if (!Comp)
        {
            FString MdlPath;
            TSharedPtr<FAlbionDecodedModel> Model;
            if (!BnkFs->ResolveHash(Fx.ModelHash, MdlPath) || !GetOrDecodeModel(MdlPath, Model) || !Model.IsValid())
            {
                continue;
            }
            Comp = NewObject<UProceduralMeshComponent>(this);
            Comp->SetupAttachment(RootScene);
            Comp->SetCastShadow(false);
            Comp->RegisterComponent();
            Comp->bUseAsyncCooking = false;
            BuildProceduralMeshFromModels(Comp, { Model });
            FxMeshComponents.Add(Key, Comp);
        }

        // Convert guest 3x3 basis rows under Y reflection (x, -y, z)
        const FVector RX(Fx.Row0.X, -Fx.Row0.Y, Fx.Row0.Z);
        const FVector RY(-Fx.Row1.X, Fx.Row1.Y, -Fx.Row1.Z);
        const FVector RZ(Fx.Row2.X, -Fx.Row2.Y, Fx.Row2.Z);
        const double SX = FMath::Clamp(RX.Size(), 0.01, 50.0);
        const double SY = FMath::Clamp(RY.Size(), 0.01, 50.0);
        const double SZ = FMath::Clamp(RZ.Size(), 0.01, 50.0);
        FMatrix RotMat(RX / SX, RY / SY, RZ / SZ, FVector::ZeroVector);
        Comp->SetWorldLocationAndRotation(PosUE, FQuat(RotMat).GetNormalized());
        Comp->SetWorldScale3D(FVector(SX, SY, SZ));
        ++Active;
    }

    TArray<uint32> RemoveKeys;
    for (const auto& Pair : FxMeshComponents)
    {
        if (!SeenFx.Contains(Pair.Key)) RemoveKeys.Add(Pair.Key);
    }
    for (uint32 K : RemoveKeys)
    {
        if (UProceduralMeshComponent* Comp = FxMeshComponents.FindRef(K))
        {
            Comp->DestroyComponent();
        }
        FxMeshComponents.Remove(K);
    }
    ActiveFxMeshCount = Active;
}

void AAlbionWorldActor::SyncParticles()
{
    const double Now = FPlatformTime::Seconds();
    if (Now < NextParticleSyncAt) return;
    NextParticleSyncAt = Now + 0.033; // ~30 Hz matching guest sim rate

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsInGame() || !Bridge.WorldIsActive() || !BnkFs.IsValid() || !BnkMountDone.IsValid() || !BnkMountDone->Load())
    {
        ActiveParticleGroups = 0;
        ActiveParticleQuads = 0;
        return;
    }
    if (!ParticleAlphaMaterial && !ParticleAddMaterial) return;

    const uint32 Used = Bridge.GetClassicParticlesRaw(ScratchParticles);
    const int32 NumGroups = (Used >= 2u) ? static_cast<int32>(ScratchParticles[0]) : 0;

    constexpr int32 HeaderFloats = 340;
    constexpr int32 RecordFloats = 12;
    constexpr int32 MaxRenderedGroups = 24;
    constexpr int32 MaxQuadsPerGroup = 128;

    const FRotationMatrix CamRotMat(LastValidCameraRot);
    const FVector CamRight = CamRotMat.GetUnitAxis(EAxis::Y);
    const FVector CamUp = CamRotMat.GetUnitAxis(EAxis::Z);
    const FVector CamFwd = CamRotMat.GetUnitAxis(EAxis::X);

    TSet<uint32> SeenGroups;
    int32 RenderedGroups = 0;
    int32 TotalQuads = 0;

    int32 At = 2;
    for (int32 g = 0; g < NumGroups && At + HeaderFloats <= static_cast<int32>(Used); ++g)
    {
        const float* H = ScratchParticles.GetData() + At;
        const int32 Count = FMath::Max(0, static_cast<int32>(H[2]));
        const int32 GroupSpan = HeaderFloats + Count * RecordFloats;
        if (At + GroupSpan > static_cast<int32>(Used)) break;

        uint32 Addr = 0;
        FMemory::Memcpy(&Addr, &H[0], sizeof(uint32));
        const bool bDisplacement = (H[43] != 0.0f);

        if (bDisplacement || Count <= 0 || Addr == 0u || RenderedGroups >= MaxRenderedGroups)
        {
            At += GroupSpan;
            continue;
        }

        // Group world transform (guest 4x4 row-major at H[21..36])
        const float* M16 = H + 21;
        auto TransformGuestPoint = [M16](const FVector& P) -> FVector
        {
            const double GX = P.X * M16[0] + P.Y * M16[4] + P.Z * M16[8]  + M16[12];
            const double GY = P.X * M16[1] + P.Y * M16[5] + P.Z * M16[9]  + M16[13];
            const double GZ = P.X * M16[2] + P.Y * M16[6] + P.Z * M16[10] + M16[14];
            return FVector(GX, GY, GZ);
        };

        // Distance cull against camera using first particle or group origin
        const float* R0 = H + HeaderFloats;
        const FVector FirstGuest = TransformGuestPoint(FVector(R0[4], R0[5], R0[6]));
        const FVector FirstUE = FAlbionHostBridge::GuestPosToUnreal(FirstGuest);
        if (FirstUE.ContainsNaN() || FVector::DistSquared(FirstUE, LastValidCameraPos) > (8500.0 * 8500.0))
        {
            At += GroupSpan;
            continue;
        }

        // Decode blend mode & texture 0 (offset +254: key word + start + divX + divY + 16 words BE ASCII path)
        const int32 SrcBlend = static_cast<int32>(H[39]);
        const int32 DstBlend = static_cast<int32>(H[40]);
        const bool bAdditive = (SrcBlend == 4 && DstBlend == 1) || (SrcBlend == 1 && DstBlend == 1);
        const int32 TexCount = FMath::Clamp(static_cast<int32>(H[38]), 0, 4);

        FString TexPath;
        uint32 TexKey = 0;
        int32 DivX = 1, DivY = 1;
        if (TexCount > 0)
        {
            const float* T0 = H + 254;
            FMemory::Memcpy(&TexKey, &T0[0], sizeof(uint32));
            DivX = FMath::Clamp(FMath::RoundToInt(T0[2]), 1, 16);
            DivY = FMath::Clamp(FMath::RoundToInt(T0[3]), 1, 16);
            uint32 FirstPathWord = 0;
            FMemory::Memcpy(&FirstPathWord, &T0[4], sizeof(uint32));
            if (FirstPathWord != 0u)
            {
                TArray<ANSICHAR> PathChars;
                PathChars.Reserve(65);
                bool bDone = false;
                for (int32 w = 0; w < 16 && !bDone; ++w)
                {
                    uint32 Word = 0;
                    FMemory::Memcpy(&Word, &T0[4 + w], sizeof(uint32));
                    for (int32 b = 3; b >= 0; --b)
                    {
                        const uint8 Ch = static_cast<uint8>((Word >> (8 * b)) & 0xFFu);
                        if (Ch == 0) { bDone = true; break; }
                        PathChars.Add(static_cast<ANSICHAR>(Ch));
                    }
                }
                // Some groups do not carry an inline path in this slot (the words are other data). Accept only a
                // plausible printable asset path; otherwise fall through to the texture key's hash.
                bool bPlausible = PathChars.Num() >= 4;
                for (const ANSICHAR Ch : PathChars)
                {
                    if (Ch < 0x20 || Ch > 0x7E) { bPlausible = false; break; }
                }
                if (bPlausible)
                {
                    FUTF8ToTCHAR Conv(PathChars.GetData(), PathChars.Num());
                    TexPath = FString(Conv.Length(), Conv.Get());
                    if (!TexPath.Contains(TEXT("\\")) && !TexPath.Contains(TEXT("/")) && !TexPath.Contains(TEXT(".")))
                    {
                        TexPath.Reset();
                    }
                }
            }
            if (TexPath.IsEmpty() && TexKey != 0u)
            {
                BnkFs->ResolveHash(TexKey, TexPath);
            }
        }

        // Fixed axes vs camera-facing billboard
        const bool bFixedAxes = (H[45] != 0.0f);
        FVector AxisR = CamRight;
        FVector AxisU = CamUp;
        if (bFixedAxes)
        {
            const FQuat FQ = FAlbionHostBridge::GuestQuatToUnreal(FQuat(H[46], H[47], H[48], H[49]));
            AxisR = FQ.RotateVector(FVector(1.0, 0.0, 0.0));
            AxisU = FQ.RotateVector(FVector(0.0, 1.0, 0.0));
        }

        // Keyframe tables at H + 64 (10 floats per key, up to 19 keys)
        const float GlobalScale = FMath::IsFinite(H[17]) && H[17] > 0.001f ? FMath::Clamp(H[17], 0.05f, 20.0f) : 1.0f;
        const int32 NumKeys = FMath::Clamp(static_cast<int32>(H[50]), 0, 19);

        ScratchPartVerts.Reset();
        ScratchPartTris.Reset();
        ScratchPartNormals.Reset();
        ScratchPartUVs.Reset();
        ScratchPartColors.Reset();

        const int32 UseCount = FMath::Min(Count, MaxQuadsPerGroup);
        ScratchPartVerts.Reserve(UseCount * 4);
        ScratchPartTris.Reserve(UseCount * 6);
        ScratchPartNormals.Reserve(UseCount * 4);
        ScratchPartUVs.Reserve(UseCount * 4);
        ScratchPartColors.Reserve(UseCount * 4);

        const float InvDivX = 1.0f / static_cast<float>(DivX);
        const float InvDivY = 1.0f / static_cast<float>(DivY);

        for (int32 r = 0; r < UseCount; ++r)
        {
            const float* Rec = H + HeaderFloats + r * RecordFloats;
            const float KfTime = FMath::Clamp(Rec[0], 0.0f, 19.0f);
            const float Rot = FMath::IsFinite(Rec[1]) ? Rec[1] : 0.0f;
            float SizeX = FMath::IsFinite(Rec[2]) ? Rec[2] : 0.0f;
            float SizeY = FMath::IsFinite(Rec[3]) ? Rec[3] : 0.0f;

            FLinearColor Col(1.0f, 0.9f, 0.75f, 0.85f);
            if (NumKeys > 0)
            {
                const int32 K0 = FMath::Clamp(FMath::FloorToInt(KfTime), 0, NumKeys - 1);
                const int32 K1 = FMath::Min(K0 + 1, NumKeys - 1);
                const float Frac = FMath::Clamp(KfTime - static_cast<float>(K0), 0.0f, 1.0f);
                const float* KF0 = H + 64 + K0 * 10;
                const float* KF1 = H + 64 + K1 * 10;

                Col.R = FMath::Lerp(KF0[0], KF1[0], Frac);
                Col.G = FMath::Lerp(KF0[1], KF1[1], Frac);
                Col.B = FMath::Lerp(KF0[2], KF1[2], Frac);
                Col.A = FMath::Lerp(KF0[3], KF1[3], Frac);

                const float KSx = FMath::Lerp(KF0[4] * KF0[6], KF1[4] * KF1[6], Frac) * GlobalScale;
                const float KSy = FMath::Lerp(KF0[5] * KF0[7], KF1[5] * KF1[7], Frac) * GlobalScale;
                if (FMath::IsFinite(KSx) && KSx > 0.001f) SizeX *= KSx;
                if (FMath::IsFinite(KSy) && KSy > 0.001f) SizeY *= KSy;
            }
            else
            {
                SizeX *= GlobalScale;
                SizeY *= GlobalScale;
            }

            if (Col.A < 0.015f || SizeX < 0.005f || SizeY < 0.005f) continue;

            const FVector CenterGuest = TransformGuestPoint(FVector(Rec[4], Rec[5], Rec[6]));
            const FVector CenterUE = FAlbionHostBridge::GuestPosToUnreal(CenterGuest);
            if (CenterUE.ContainsNaN()) continue;

            const double HalfW = FMath::Clamp(static_cast<double>(SizeX) * 50.0, 1.5, 650.0);
            const double HalfH = FMath::Clamp(static_cast<double>(SizeY) * 50.0, 1.5, 650.0);
            const float CosR = FMath::Cos(Rot);
            const float SinR = FMath::Sin(Rot);
            const FVector RVec = (AxisR * CosR + AxisU * SinR) * HalfW;
            const FVector UVec = (-AxisR * SinR + AxisU * CosR) * HalfH;

            const int32 BaseV = ScratchPartVerts.Num();
            ScratchPartVerts.Add(CenterUE - RVec - UVec);
            ScratchPartVerts.Add(CenterUE + RVec - UVec);
            ScratchPartVerts.Add(CenterUE + RVec + UVec);
            ScratchPartVerts.Add(CenterUE - RVec + UVec);

            const FVector N = -CamFwd;
            ScratchPartNormals.Add(N);
            ScratchPartNormals.Add(N);
            ScratchPartNormals.Add(N);
            ScratchPartNormals.Add(N);

            ScratchPartUVs.Add(FVector2D(0.0f, InvDivY));
            ScratchPartUVs.Add(FVector2D(InvDivX, InvDivY));
            ScratchPartUVs.Add(FVector2D(InvDivX, 0.0f));
            ScratchPartUVs.Add(FVector2D(0.0f, 0.0f));

            const FColor VCol(
                static_cast<uint8>(FMath::Clamp(Col.R * 255.0f, 0.0f, 255.0f)),
                static_cast<uint8>(FMath::Clamp(Col.G * 255.0f, 0.0f, 255.0f)),
                static_cast<uint8>(FMath::Clamp(Col.B * 255.0f, 0.0f, 255.0f)),
                static_cast<uint8>(FMath::Clamp(Col.A * 255.0f, 0.0f, 255.0f)));
            ScratchPartColors.Add(VCol);
            ScratchPartColors.Add(VCol);
            ScratchPartColors.Add(VCol);
            ScratchPartColors.Add(VCol);

            ScratchPartTris.Add(BaseV + 0);
            ScratchPartTris.Add(BaseV + 1);
            ScratchPartTris.Add(BaseV + 2);
            ScratchPartTris.Add(BaseV + 0);
            ScratchPartTris.Add(BaseV + 2);
            ScratchPartTris.Add(BaseV + 3);
        }

        if (ScratchPartTris.Num() < 3)
        {
            At += GroupSpan;
            continue;
        }

        SeenGroups.Add(Addr);
        UProceduralMeshComponent* Comp = ParticleComponents.FindRef(Addr);
        if (!Comp)
        {
            Comp = NewObject<UProceduralMeshComponent>(this);
            Comp->SetupAttachment(RootScene);
            Comp->SetCastShadow(false);
            Comp->RegisterComponent();
            Comp->bUseAsyncCooking = false;
            ParticleComponents.Add(Addr, Comp);
        }

        static const TArray<FProcMeshTangent> EmptyTans;
        Comp->CreateMeshSection(0, ScratchPartVerts, ScratchPartTris, ScratchPartNormals, ScratchPartUVs, ScratchPartColors, EmptyTans, false);

        const FString MatSig = FString::Printf(TEXT("%c|%s"), bAdditive ? TEXT('A') : TEXT('T'), *TexPath);
        FString* ExistingSig = ParticleMaterialKeys.Find(Addr);
        if (!ExistingSig || *ExistingSig != MatSig)
        {
            UMaterialInterface* BaseMat = (bAdditive && ParticleAddMaterial) ? ParticleAddMaterial.Get()
                : (ParticleAlphaMaterial ? ParticleAlphaMaterial.Get() : SurfaceMaterial.Get());
            if (BaseMat)
            {
                UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(BaseMat, this);
                if (Mid)
                {
                    bool bDummyCut = false;
                    UTexture2D* PTex = TexPath.IsEmpty() ? nullptr : GetOrLoadTexture(TexPath, true, bDummyCut);
                    if (!PTex)
                    {
                        static TSet<FString> LoggedMissingParticleTex;
                        const FString Key = FString::Printf(TEXT("%s|%08X"), *TexPath, TexKey);
                        if (!LoggedMissingParticleTex.Contains(Key))
                        {
                            LoggedMissingParticleTex.Add(Key);
                            UE_LOG(LogAlbionHost, Display, TEXT("[Particles] texture unresolved (soft glow fallback): path='%s' key=0x%08X texCount=%d additive=%d"),
                                *TexPath, TexKey, TexCount, bAdditive ? 1 : 0);
                        }
                    }
                    Mid->SetTextureParameterValue(TEXT("ParticleTex"), PTex ? PTex : (DefaultParticleGlowTex ? DefaultParticleGlowTex.Get() : DefaultWhiteTex.Get()));
                    ParticleMaterials.Add(Addr, Mid);
                    ParticleMaterialKeys.Add(Addr, MatSig);
                    Comp->SetMaterial(0, Mid);
                }
            }
        }
        else if (UMaterialInstanceDynamic* ExistingMid = ParticleMaterials.FindRef(Addr))
        {
            Comp->SetMaterial(0, ExistingMid);
        }

        ++RenderedGroups;
        TotalQuads += ScratchPartTris.Num() / 6;
        At += GroupSpan;
    }

    TArray<uint32> RemoveGroups;
    for (const auto& Pair : ParticleComponents)
    {
        if (!SeenGroups.Contains(Pair.Key)) RemoveGroups.Add(Pair.Key);
    }
    for (uint32 K : RemoveGroups)
    {
        if (UProceduralMeshComponent* Comp = ParticleComponents.FindRef(K))
        {
            Comp->DestroyComponent();
        }
        ParticleComponents.Remove(K);
        ParticleMaterials.Remove(K);
        ParticleMaterialKeys.Remove(K);
    }

    ActiveParticleGroups = RenderedGroups;
    ActiveParticleQuads = TotalQuads;
}

void AAlbionWorldActor::PumpInput(float DeltaTime)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionInput);
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp()) return;

    // QA key injection (disposable profiles only) feeds the real PumpInput key path without needing OS focus or the physical devices.
    const bool bFocused = (FSlateApplication::IsInitialized() && FSlateApplication::Get().IsActive()) || (bLiveQaMode && bLiveQaKbmInject);
    APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;

    uint32 Buttons = 0;
    uint32 LeftTrigger = 0;
    uint32 RightTrigger = 0;
    int32 LX = 0, LY = 0, RX = 0, RY = 0;
    bool bSpellHotkeysEnabled = false;

    if (TitleStartPulseTimer > 0.0f)
    {
        TitleStartPulseTimer -= DeltaTime;
        Buttons |= AlbionXInput::ButtonA | AlbionXInput::Start;
    }
    if (ManualBackPulseTimer > 0.0f)
    {
        ManualBackPulseTimer -= DeltaTime;
        Buttons |= AlbionXInput::ButtonB;
    }
    if (ManualResumePulseTimer > 0.0f)
    {
        ManualResumePulseTimer -= DeltaTime;
        Buttons |= AlbionXInput::Start;
    }
    if (ManualConfirmPulseTimer > 0.0f)
    {
        ManualConfirmPulseTimer -= DeltaTime;
        Buttons |= AlbionXInput::ButtonA;
    }

    // Pending pause tab switch: RefiiHostPauseTabSelect requires PauseScr == 0 (pause root).
    // If inside a subscreen (e.g. Options scr=18), pulse ButtonB cleanly to return to pause root, then select tab!
    if (PendingMapShortcutAt > 0.0 && FPlatformTime::Seconds() >= PendingMapShortcutAt)
    {
        uint32 Screen = 31u, Modal = 0u, Mode = 0u, Tab = 0u;
        if (Bridge.TryGetPauseState(Screen, Modal, Mode, Tab) && Screen == 0u && Modal == 0u)
        {
            PendingMapShortcutAt = 0.0;
            HandlePauseTabSelect(2);
        }
        else if (FPlatformTime::Seconds() - PendingMapShortcutAt > 2.0)
        {
            PendingMapShortcutAt = 0.0;
        }
    }

    if (PendingPauseTab >= 0)
    {
        const double Now = FPlatformTime::Seconds();
        uint32 PScr = 999, PMod = 0, PMode = 0, PTab = 0;
        const bool bHavePause = Bridge.IsInGame() && Bridge.TryGetPauseState(PScr, PMod, PMode, PTab);
        if (!bHavePause || Now > PendingPauseTabDeadline)
        {
            UE_LOG(LogAlbionHost, Display, TEXT("[World] PendingPauseTab(%d) cancelled/timed out (have=%d scr=%u mod=%u)"),
                PendingPauseTab, bHavePause ? 1 : 0, PScr, PMod);
            PendingPauseTab = -1;
            PauseBackPulseTimer = 0.0f;
        }
        else if (PScr == 0u && PMod == 0u)
        {
            const uint32 TargetTab = static_cast<uint32>(PendingPauseTab);
            PendingPauseTab = -1;
            PauseBackPulseTimer = 0.0f;
            const bool bOk = Bridge.PauseTabSelect(TargetTab);
            UE_LOG(LogAlbionHost, Display, TEXT("[World] PauseTabSelect(%u) after root return -> %s"),
                TargetTab, bOk ? TEXT("ok") : TEXT("rejected"));
        }
        else
        {
            PauseBackPulseTimer -= DeltaTime;
            if (PauseBackPulseTimer <= 0.0f)
            {
                PauseBackPulseTimer = 0.32f; // 0.12s press + 0.20s release
            }
            if (PauseBackPulseTimer > 0.20f)
            {
                Buttons |= AlbionXInput::ButtonB;
            }
        }
    }

    if (bFocused && PC)
    {
        // Live prompt device: PC keyboard/mouse labels are the default; they flip to controller labels
        // only while real gamepad input is arriving and flip straight back on any keyboard/mouse input.
        {
            float PromptMouseDX = 0.0f, PromptMouseDY = 0.0f;
            PC->GetInputMouseDelta(PromptMouseDX, PromptMouseDY);
            if (FAlbionInputBindings::HasAnyGamepadInput(PC))
            {
                FAlbionInputBindings::SetGamepadActive(true);
            }
            else if (FAlbionInputBindings::HasAnyKeyboardMouseInput(PC, PromptMouseDX, PromptMouseDY))
            {
                FAlbionInputBindings::SetGamepadActive(false);
            }
        }

        if (PC->WasInputKeyJustPressed(EKeys::H))
        {
            bShowHelp = !bShowHelp;
        }
        if (PC->WasInputKeyJustPressed(EKeys::F9))
        {
            bShowTelemetry = !bShowTelemetry;
        }
        if (VideoPlayer.IsPlaying() &&
            (PC->WasInputKeyJustPressed(EKeys::SpaceBar) ||
             PC->WasInputKeyJustPressed(EKeys::Enter) ||
             PC->WasInputKeyJustPressed(EKeys::Escape) ||
             PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom)))
        {
            VideoPlayer.Skip(TEXT("player key"));
        }

        float MoveX = 0.0f, MoveY = 0.0f;
        if (PC->IsInputKeyDown(EKeys::D)) MoveX += 1.0f;
        if (PC->IsInputKeyDown(EKeys::A)) MoveX -= 1.0f;
        if (PC->IsInputKeyDown(EKeys::W)) MoveY += 1.0f;
        if (PC->IsInputKeyDown(EKeys::S)) MoveY -= 1.0f;
        if (PC->IsInputKeyDown(EKeys::LeftAlt) || PC->IsInputKeyDown(EKeys::RightAlt))
        {
            MoveX *= 0.5f;
            MoveY *= 0.5f;
        }

        MoveX = FMath::Clamp(MoveX + PC->GetInputAnalogKeyState(EKeys::Gamepad_LeftX), -1.0f, 1.0f);
        MoveY = FMath::Clamp(MoveY + PC->GetInputAnalogKeyState(EKeys::Gamepad_LeftY), -1.0f, 1.0f);
        LX = FMath::Clamp(FMath::RoundToInt(MoveX * 32767.0f), -32768, 32767);
        LY = FMath::Clamp(FMath::RoundToInt(MoveY * 32767.0f), -32768, 32767);

        const float PadRX = FMath::Clamp(PC->GetInputAnalogKeyState(EKeys::Gamepad_RightX), -1.0f, 1.0f);
        const float PadRY = FMath::Clamp(PC->GetInputAnalogKeyState(EKeys::Gamepad_RightY), -1.0f, 1.0f);
        RX = FMath::Clamp(FMath::RoundToInt(PadRX * 32767.0f), -32768, 32767);
        RY = FMath::Clamp(FMath::RoundToInt(PadRY * 32767.0f), -32768, 32767);

        const bool bInGame = Bridge.IsInGame();
        uint32 PauseScr = 0, PauseMod = 0, PauseMode = 0, PauseTab = 0;
        const bool bHavePause = bInGame && Bridge.TryGetPauseState(PauseScr, PauseMod, PauseMode, PauseTab);
        uint32 EffectiveScr = (bHavePause ? PauseScr : 31u);
        if (bInGame && EffectiveScr == 31u && (LastActiveInGameScreenId == 12u || LastActiveInGameScreenId == 11u ||
            LastActiveInGameScreenId == 8u))
        {
            EffectiveScr = LastActiveInGameScreenId;
        }
        const bool bIsQuestCompletionModal = bInGame && (EffectiveScr == 12u || EffectiveScr == 11u);
        const bool bIsReceivedItem = bInGame && EffectiveScr == 8u;
        const bool bDisplayBoxUp = bInGame && (LastDisplayBoxAddr != 0u);
        FAlbionMenuBoxState TravelMenu;
        const bool bTravelPickerUp = bHavePause && IsTravelDestinationPicker(PauseScr, PauseMod, PauseMode) &&
            Bridge.TryGetMenuBox(TravelMenu) && TravelMenu.bOpen && TravelMenu.Count > 0;
        const bool bRouterModalUp = bInGame && bHavePause && PauseScr != 31u && !bIsReceivedItem &&
            (PauseMode == 2u || PauseMode == 3u || PauseMode == 5u);
        enum class EInputContext : uint8 { FrontEnd, Gameplay, PauseBook, Modal };
        EInputContext InputContext = EInputContext::Gameplay;
        if (!bInGame)
        {
            InputContext = EInputContext::FrontEnd;
        }
        else if (bIsQuestCompletionModal || bIsReceivedItem || (bDisplayBoxUp && ActiveDisplayBoxKind != 5) || bRouterModalUp || bTravelPickerUp)
        {
            InputContext = EInputContext::Modal;
        }
        else if (bHavePause && PauseScr != 31u)
        {
            InputContext = EInputContext::PauseBook;
        }
        const bool bPlaying = InputContext == EInputContext::Gameplay;
        const bool bMenuOpen = !bPlaying;
        bSpellHotkeysEnabled = bPlaying && !VideoPlayer.IsPlaying() && !IsRegionCovered() &&
            !bLastSpellWheelOpen && !bGuestWheelOpen &&
            !PC->IsInputKeyDown(EKeys::Q) && !PC->IsInputKeyDown(EKeys::LeftShift) &&
            !PC->IsInputKeyDown(EKeys::LeftControl) && !PC->IsInputKeyDown(EKeys::RightControl);
        if (bMouseLookCaptured != bPlaying)
        {
            bMouseLookCaptured = bPlaying;
            PC->bShowMouseCursor = !bPlaying;
            if (bPlaying)
            {
                PC->SetInputMode(FInputModeGameOnly());
            }
            else
            {
                FInputModeGameAndUI InputMode;
                InputMode.SetHideCursorDuringCapture(false);
                PC->SetInputMode(InputMode);
            }
        }
        const bool bMouseLookEnabled = bPlaying && !FAlbionInputBindings::IsGamepadActive();
        Bridge.SetMouseLookDevice(bMouseLookEnabled);
        if (bMouseLookEnabled && PC->PlayerInput && !PC->IsInputKeyDown(EKeys::Q) && !bLastSpellWheelOpen)
        {
            const bool bNativeMouseAim = Bridge.IsRangedMouseAimActive();
            const bool bFallbackMouseAim = bLastReticuleActive &&
                (PC->IsInputKeyDown(EKeys::R) || PC->IsInputKeyDown(EKeys::E));
            float MouseDX = 0.0f, MouseDY = 0.0f;
            if (bNativeMouseAim || bFallbackMouseAim || bOverrideMouseLook)
            {
                MouseDX = PC->PlayerInput->GetRawKeyValue(EKeys::MouseX);
                MouseDY = PC->PlayerInput->GetRawKeyValue(EKeys::MouseY);
            }
            else
            {
                PC->GetInputMouseDelta(MouseDX, MouseDY);
            }
            if (bNativeMouseAim || bFallbackMouseAim)
            {
                LX = 0;
                LY = 0;
            }
            if (bFallbackMouseAim && !bNativeMouseAim)
            {
                // This guest can expose the ranged reticle before publishing native mouse aim.
                // Use its ranged stick steering with mouse motion only, at a frame-rate-independent rate.
                constexpr float CountsPerSecondAtFullStick = 240.0f;
                const float AxisScale = (MouseAimDegreesPerCount / 0.10f) / (DeltaTime * CountsPerSecondAtFullStick);
                LX = FMath::RoundToInt(FMath::Clamp(MouseDX * AxisScale, -1.0f, 1.0f) * 32767.0f);
                LY = FMath::RoundToInt(FMath::Clamp(MouseDY * AxisScale, -1.0f, 1.0f) * 32767.0f);
            }
            else if (FMath::Abs(MouseDX) > 0.001f || FMath::Abs(MouseDY) > 0.001f)
            {
                const float DegreesPerCount = bNativeMouseAim ? MouseAimDegreesPerCount : MouseLookDegreesPerCount;
                Bridge.PostMouseLook(MouseDX * DegreesPerCount, MouseDY * DegreesPerCount);
            }
        }

        auto FindShippedModalCodes = [](uint32 ModalId, uint32 ScreenId, uint32 Mode,
            uint32& OutConfirm, bool& bOutHasCancel, uint32& OutCancel, bool& bOutHasAlt, uint32& OutAlt) -> bool
        {
            OutConfirm = 0u;
            bOutHasCancel = false;
            OutCancel = 0u;
            bOutHasAlt = false;
            OutAlt = 0u;
            if (Mode == 2u)
            {
                // Shipped MessageBoxes (Engine_UiModals.cs:72-78)
                if (ModalId == 0u && ScreenId == 22u) { OutConfirm = 36u; return true; }
                if (ModalId == 0u && ScreenId == 28u) { OutConfirm = 46u; return true; }
                switch (ModalId)
                {
                    case 1u: case 12u: case 16u: case 18u: case 21u: case 22u: case 38u:
                        OutConfirm = 36u;
                        return true;
                    default:
                        return false;
                }
            }
            if (Mode == 3u)
            {
                // Shipped QueryBoxes (Engine_UiModals.cs:54-70)
                switch (ModalId)
                {
                    case 2u: case 3u: case 4u: case 5u: case 6u: case 8u: case 9u: case 10u: case 11u:
                    case 15u: case 17u: case 19u: case 23u: case 24u: case 25u:
                    case 29u: case 30u: case 31u: case 32u: case 33u: case 34u:
                        OutConfirm = 46u; bOutHasCancel = true; OutCancel = 47u; return true;
                    case 26u: case 27u: case 28u: case 44u:
                        OutConfirm = 36u; bOutHasCancel = true; OutCancel = 37u; return true;
                    case 13u:
                        OutConfirm = 39u; bOutHasCancel = true; OutCancel = 37u; return true;
                    case 20u:
                        OutConfirm = 36u; bOutHasCancel = false; bOutHasAlt = true; OutAlt = 75u; return true;
                    default:
                        return false;
                }
            }
            if (Mode == 5u)
            {
                OutConfirm = 46u; bOutHasCancel = true; OutCancel = 47u; return true;
            }
            return false;
        };

        uint32 ModalConfirmCode = 0u, ModalCancelCode = 0u, ModalAltCode = 0u;
        bool bModalHasCancel = false, bModalHasAlt = false;
        const bool bRouterModalOwned = bRouterModalUp &&
            FindShippedModalCodes(PauseMod, PauseScr, PauseMode, ModalConfirmCode, bModalHasCancel, ModalCancelCode, bModalHasAlt, ModalAltCode);

        // Exact Engine_PauseBackKeys latching: Escape takes its meaning (Start in play, Back in menu)
        // when pressed down and ignores mode changes until released so holding Escape never bounces.
        const bool bEscDown = PC->IsInputKeyDown(EKeys::Escape);
        const bool bBackKeyDown = PC->IsInputKeyDown(EKeys::BackSpace);
        if (!bEscDown && !bBackKeyDown)
        {
            bEscapePressedInPlay = bPlaying;
        }
        bool bLatchedStart = false;
        bool bLatchedBack = false;
        if (bEscDown && bEscapePressedInPlay == bPlaying)
        {
            if (bPlaying) bLatchedStart = true;
            else bLatchedBack = true;
        }
        if (bPlaying && PC->WasInputKeyJustPressed(EKeys::M))
        {
            PendingMapShortcutAt = FPlatformTime::Seconds() + 0.25;
            ManualResumePulseTimer = 0.12f;
            bLatchedStart = true;
        }
        if (bBackKeyDown && !bPlaying && bEscapePressedInPlay == bPlaying)
        {
            bLatchedBack = true;
        }

        // 1. Router modal box (PauseMode 2=MessageBox, 3=QueryBox, 5=Adjuster) takes exclusive input priority
        // before any underlying Pause/Shop/RealEstate/Crime folder stack or menu row!
        bool bHandledByRouterModal = false;
        if (bTravelPickerUp)
        {
            bHandledByRouterModal = true;
            const bool bUp = PC->WasInputKeyJustPressed(EKeys::W) || PC->WasInputKeyJustPressed(EKeys::Up) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_DPad_Up);
            const bool bDown = PC->WasInputKeyJustPressed(EKeys::S) || PC->WasInputKeyJustPressed(EKeys::Down) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_DPad_Down);
            if (bUp != bDown)
            {
                const int32 Next = (TravelMenu.Selected + TravelMenu.Count + (bUp ? -1 : 1)) % TravelMenu.Count;
                Bridge.PostFrontEndAction(FString::Printf(TEXT("MenuBoxSelect:%d"), Next));
            }
            else if (PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Enter) ||
                     PC->WasInputKeyJustPressed(EKeys::SpaceBar) || PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom))
            {
                Bridge.PostFrontEndAction(FString::Printf(TEXT("MenuBoxAnswer:%d"), TravelMenu.Selected + 1));
            }
            else if (TravelMenu.bHasBack && (PC->WasInputKeyJustPressed(EKeys::C) || PC->WasInputKeyJustPressed(EKeys::Escape) ||
                     PC->WasInputKeyJustPressed(EKeys::BackSpace) || PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Right)))
            {
                Bridge.PostFrontEndAction(TEXT("MenuBoxAnswer:0"));
                bSuppressBackKeyUntilRelease = true;
            }
            bLatchedBack = false;
            bLatchedStart = false;
        }
        else if (bRouterModalUp)
        {
            bHandledByRouterModal = true;
            if (bRouterModalOwned)
            {
                const bool bAcceptPress = PC->WasInputKeyJustPressed(EKeys::E) ||
                    PC->WasInputKeyJustPressed(EKeys::Enter) ||
                    PC->WasInputKeyJustPressed(EKeys::SpaceBar) ||
                    PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom);
                const bool bBackPress = PC->WasInputKeyJustPressed(EKeys::C) ||
                    PC->WasInputKeyJustPressed(EKeys::Escape) ||
                    PC->WasInputKeyJustPressed(EKeys::BackSpace) ||
                    PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Right);
                const bool bAltPress = PC->WasInputKeyJustPressed(EKeys::F) ||
                    PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Left);
                const bool bReloadQuery = PauseMode == 3u && PauseMod == 13u;
                const bool bReloadPress = bReloadQuery &&
                    (PC->WasInputKeyJustPressed(EKeys::R) ||
                     PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Top));

                if (PauseMode == 5u)
                {
                    if (PC->WasInputKeyJustPressed(EKeys::Up) || PC->WasInputKeyJustPressed(EKeys::W) || PC->WasInputKeyJustPressed(EKeys::Gamepad_DPad_Up))
                    {
                        Bridge.ScreenAction(28u);
                        Bridge.ScreenAction(32u);
                    }
                    else if (PC->WasInputKeyJustPressed(EKeys::Down) || PC->WasInputKeyJustPressed(EKeys::S) || PC->WasInputKeyJustPressed(EKeys::Gamepad_DPad_Down))
                    {
                        Bridge.ScreenAction(29u);
                        Bridge.ScreenAction(33u);
                    }
                    else if (bAcceptPress)
                    {
                        HandleRouterModalAction(46u);
                    }
                    else if (bBackPress)
                    {
                        HandleRouterModalAction(47u);
                        bSuppressBackKeyUntilRelease = true;
                    }
                }
                else
                {
                    if ((bReloadQuery ? bReloadPress : bAcceptPress) && ModalConfirmCode != 0u)
                    {
                        HandleRouterModalAction(ModalConfirmCode);
                    }
                    else if (bBackPress && bModalHasCancel && ModalCancelCode != 0u)
                    {
                        HandleRouterModalAction(ModalCancelCode);
                        bSuppressBackKeyUntilRelease = true;
                    }
                    else if (bAltPress && bModalHasAlt && ModalAltCode != 0u)
                    {
                        HandleRouterModalAction(ModalAltCode);
                    }
                }
                bLatchedBack = false;
                bLatchedStart = false;
            }
        }

        if (!bHandledByRouterModal && bIsReceivedItem && !bDisplayBoxUp)
        {
            bHandledByRouterModal = true;
            uint32 Action = 0u;
            if (PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Enter) ||
                PC->WasInputKeyJustPressed(EKeys::SpaceBar) || PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom))
            {
                Action = 36u;
            }
            else if (PC->WasInputKeyJustPressed(EKeys::R) || PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Top))
            {
                Action = 39u;
            }
            else if (ReceivedItemCard.bUsable &&
                (PC->WasInputKeyJustPressed(EKeys::LeftMouseButton) || PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Left)))
            {
                Action = 75u;
            }
            if (Action != 0u)
            {
                const uint32 Queued = Bridge.PostFrontEndAction(FString::Printf(TEXT("ReceiveItemsAction:%u"), Action));
                UE_LOG(LogAlbionHost, Display, TEXT("[ReceiveItem] action=%u queued=%u"), Action, Queued);
            }
            bLatchedBack = false;
            bLatchedStart = false;
        }

        // 1b. Stock Quest Completion / Minigame Completion modals (Screen 12 questcompletion.bgf, Screen 11 minigamecompleted.bgf):
        // Dismissed via Engine_UiScreenInput.Dismiss (ScreenAction(6)) on [E]/[Enter]/[Space]/[C]/[Esc]/Gamepad A.
        if (!bHandledByRouterModal && bIsQuestCompletionModal)
        {
            bHandledByRouterModal = true;
            const bool bDismissPress = PC->WasInputKeyJustPressed(EKeys::E) ||
                PC->WasInputKeyJustPressed(EKeys::Enter) ||
                PC->WasInputKeyJustPressed(EKeys::SpaceBar) ||
                PC->WasInputKeyJustPressed(EKeys::C) ||
                PC->WasInputKeyJustPressed(EKeys::Escape) ||
                PC->WasInputKeyJustPressed(EKeys::BackSpace) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Right);
            if (bDismissPress)
            {
                const uint32 Q = Bridge.ScreenAction(6u);
                bSuppressBackKeyUntilRelease = true;
                UE_LOG(LogAlbionHost, Display, TEXT("[QuestModal] Dismissed Screen %u via ScreenAction(6) -> queue=%u"), EffectiveScr, Q);
            }
            bLatchedBack = false;
            bLatchedStart = false;
        }

        // 1c. Guest DisplayBox / Quest Repeatable Card (kind 4 questrepeatable.bgf) / MessageBox / QueryBox:
        // Handle both Accept ([E]/[Enter]/[Space]/Gamepad A) and Back ([C]/[Esc]/[BackSpace]/Gamepad B).
        // Kind 5 (intermissionbox.bgf, e.g. "GIANT BEETLES") is a passive display-only strip with no modal input.
        if (!bHandledByRouterModal && bDisplayBoxUp && ActiveDisplayBoxKind != 5)
        {
            const bool bAcceptPress = PC->WasInputKeyJustPressed(EKeys::E) ||
                PC->WasInputKeyJustPressed(EKeys::Enter) ||
                PC->WasInputKeyJustPressed(EKeys::SpaceBar) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom);
            const bool bBackPress = PC->WasInputKeyJustPressed(EKeys::Escape) ||
                PC->WasInputKeyJustPressed(EKeys::BackSpace) ||
                PC->WasInputKeyJustPressed(EKeys::C) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Right);

            if (ActiveDisplayBoxKind == 4)
            {
                // Stock questrepeatable.bgf (CQuestInfoBox): single dismiss action BoxAction:36
                bHandledByRouterModal = true;
                if (bAcceptPress || bBackPress)
                {
                    HandleDisplayBoxAction(36u);
                    if (bBackPress) bSuppressBackKeyUntilRelease = true;
                }
                bLatchedBack = false;
                bLatchedStart = false;
            }
            else if (ActiveDisplayBoxKind == 3)
            {
                bHandledByRouterModal = true;
                bLatchedBack = false;
                bLatchedStart = false;
                if (bAcceptPress || bBackPress)
                {
                    HandleDisplayBoxAction(bBackPress ? 47u : 46u);
                    if (bBackPress) bSuppressBackKeyUntilRelease = true;
                }
                else
                {
                    const bool bIncrease = PC->IsInputKeyDown(EKeys::Up) ||
                        PC->IsInputKeyDown(EKeys::Gamepad_DPad_Up);
                    const bool bDecrease = PC->IsInputKeyDown(EKeys::Down) ||
                        PC->IsInputKeyDown(EKeys::Gamepad_DPad_Down);
                    const int32 Direction = static_cast<int32>(bIncrease) - static_cast<int32>(bDecrease);
                    const double Now = FPlatformTime::Seconds();
                    if (Direction != 0 && (Direction != DisplayAdjusterDirection || Now >= NextDisplayAdjusterStepAt))
                    {
                        HandleDisplayBoxAction(Direction > 0 ? 28u : 29u);
                        NextDisplayAdjusterStepAt = Now + 0.15;
                    }
                    DisplayAdjusterDirection = Direction;
                }
            }
            else if (ActiveDisplayBoxKind == 2)
            {
                // DisplayBox Query (CQueryBox): Yes=46, No=47
                bHandledByRouterModal = true;
                if (bAcceptPress) HandleDisplayBoxAction(46u);
                else if (bBackPress)
                {
                    HandleDisplayBoxAction(47u);
                    bSuppressBackKeyUntilRelease = true;
                }
                bLatchedBack = false;
                bLatchedStart = false;
            }
            else if (bBackPress || (bAcceptPress && ActiveDisplayBoxKind == 0))
            {
                if (bBackPress) bSuppressBackKeyUntilRelease = true;
                const bool bIsGamePausedBox =
                    ActiveDisplayBoxBody.Contains(TEXT("Game Paused"), ESearchCase::IgnoreCase) ||
                    ActiveDisplayBoxTitle.Equals(TEXT("Unnamed"), ESearchCase::IgnoreCase);
                if (bIsGamePausedBox)
                {
                    Bridge.PostFrontEndAction(FString::Printf(TEXT("BoxAction:36@%08X"), LastDisplayBoxAddr));
                    PendingManualUnpauseAt = FPlatformTime::Seconds() + 0.08;
                }
                else
                {
                    HandleDisplayBoxAction(36u);
                }
                bLatchedBack = false;
                bLatchedStart = false;
            }
        }

        // If inside Pause / Shop / RealEstate / Crime / Cheat Menu (with no router modal or display box active)
        // and Back/Escape/C was just pressed, route through HandlePauseBack():
        // - Inside a folder (e.g. Shop BuyItems) -> pops cleanly to parent without exiting screen
        // - At screen root -> dispatches ScreenAction(37) + ButtonB pulse so shopscreen/subscreens actually exit!
        if (!PC->IsInputKeyDown(EKeys::C) && !PC->IsInputKeyDown(EKeys::Escape) && !PC->IsInputKeyDown(EKeys::BackSpace))
        {
            bSuppressBackKeyUntilRelease = false;
        }
        bool bHandledMenuBackThisFrame = false;
        if (!bHandledByRouterModal && bMenuOpen && bInGame && !bDisplayBoxUp &&
            !bLastAbilitiesBladeOpen && !bLastOptionsPageOpen &&
            (bCheatMenuOpen || PauseFolderStack.Num() > 0 || CachedPauseRows.Num() > 0) &&
            (PC->WasInputKeyJustPressed(EKeys::Escape) || PC->WasInputKeyJustPressed(EKeys::BackSpace) || PC->WasInputKeyJustPressed(EKeys::C)))
        {
            HandlePauseBack();
            bHandledMenuBackThisFrame = true;
            bSuppressBackKeyUntilRelease = true;
            bLatchedBack = false;
        }

        if (bHandledByRouterModal)
        {
            // Router modal owns all navigation; do not fall through to underlying screen rows/tabs/blade.
        }
        else if (bMenuOpen && bInGame && bCheatMenuOpen && !bDisplayBoxUp && !bHandledMenuBackThisFrame)
        {
            if (PC->WasInputKeyJustPressed(EKeys::W) || PC->WasInputKeyJustPressed(EKeys::Up) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_DPad_Up))
            {
                MoveCheatMenuSelection(-1);
            }
            else if (PC->WasInputKeyJustPressed(EKeys::S) || PC->WasInputKeyJustPressed(EKeys::Down) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_DPad_Down))
            {
                MoveCheatMenuSelection(1);
            }
            if (PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Enter) ||
                PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Bottom))
            {
                HandlePauseRowClicked(HighlightedCheatRowIdx);
            }
        }
        else if (bMenuOpen && bInGame && bLastAbilitiesBladeOpen && !bCheatMenuOpen && !bDisplayBoxUp)
        {
            // Direct PC keyboard control of Abilities Page4 SpellAssigning blade (Engine_UiSpellAssignSet.cs:380):
            // Screen 14's blade consumes ScreenAction directional press+release (28..31 + 32..35), 36 (copy down), 37 (done).
            if (PC->WasInputKeyJustPressed(EKeys::Up) || PC->WasInputKeyJustPressed(EKeys::W))
            {
                Bridge.ScreenAction(28u);
                Bridge.ScreenAction(32u);
            }
            if (PC->WasInputKeyJustPressed(EKeys::Down) || PC->WasInputKeyJustPressed(EKeys::S))
            {
                Bridge.ScreenAction(29u);
                Bridge.ScreenAction(33u);
            }
            if (PC->WasInputKeyJustPressed(EKeys::Left) || PC->WasInputKeyJustPressed(EKeys::A))
            {
                Bridge.ScreenAction(30u);
                Bridge.ScreenAction(34u);
            }
            if (PC->WasInputKeyJustPressed(EKeys::Right) || PC->WasInputKeyJustPressed(EKeys::D))
            {
                Bridge.ScreenAction(31u);
                Bridge.ScreenAction(35u);
            }
            if (PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Enter) || PC->WasInputKeyJustPressed(EKeys::SpaceBar))
            {
                Bridge.ScreenAction(36u);
            }
            if (PC->WasInputKeyJustPressed(EKeys::C) || PC->WasInputKeyJustPressed(EKeys::Escape) || PC->WasInputKeyJustPressed(EKeys::BackSpace))
            {
                Bridge.ScreenAction(37u);
                bSuppressBackKeyUntilRelease = true;
                bLatchedBack = false;
            }
        }
        else if (bMenuOpen && bInGame && bLastOptionsPageOpen && !bCheatMenuOpen)
        {
            if (PC->WasInputKeyJustPressed(EKeys::Up) || PC->WasInputKeyJustPressed(EKeys::W))    { HandleOptionsPageAction(28u); }
            if (PC->WasInputKeyJustPressed(EKeys::Down) || PC->WasInputKeyJustPressed(EKeys::S))  { HandleOptionsPageAction(29u); }
            if (PC->WasInputKeyJustPressed(EKeys::Left) || PC->WasInputKeyJustPressed(EKeys::A))  { HandleOptionsPageAction(30u); }
            if (PC->WasInputKeyJustPressed(EKeys::Right) || PC->WasInputKeyJustPressed(EKeys::D)) { HandleOptionsPageAction(31u); }
            if (PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Enter) || PC->WasInputKeyJustPressed(EKeys::SpaceBar))
            {
                HandleOptionsPageAction(36u);
            }
            if (PC->WasInputKeyJustPressed(EKeys::C) || PC->WasInputKeyJustPressed(EKeys::Escape) || PC->WasInputKeyJustPressed(EKeys::BackSpace))
            {
                HandleOptionsPageAction(37u);
                bSuppressBackKeyUntilRelease = true;
                bLatchedBack = false;
            }
        }
        else if (bMenuOpen && bInGame && !bDisplayBoxUp && !bCheatMenuOpen && !bLastOptionsPageOpen && CachedPauseRows.Num() > 0)
        {
            // Direct PC keyboard navigation inside Gameface Pause / Subscreen ExpandableMenu lists
            const bool bUpPress = PC->WasInputKeyJustPressed(EKeys::Up) || PC->WasInputKeyJustPressed(EKeys::W);
            const bool bDownPress = PC->WasInputKeyJustPressed(EKeys::Down) || PC->WasInputKeyJustPressed(EKeys::S);
            const bool bLeftPress = PC->WasInputKeyJustPressed(EKeys::Left) || PC->WasInputKeyJustPressed(EKeys::A);
            const bool bRightPress = PC->WasInputKeyJustPressed(EKeys::Right) || PC->WasInputKeyJustPressed(EKeys::D);
            const bool bAcceptPress = PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Enter) || PC->WasInputKeyJustPressed(EKeys::SpaceBar);
            const bool bDiscardPress = (PauseScr == 14u) && PC->WasInputKeyJustPressed(EKeys::R);
            const bool bPrevTabPress = PC->WasInputKeyJustPressed(EKeys::Z) || PC->WasInputKeyJustPressed(EKeys::PageUp);
            const bool bNextTabPress = PC->WasInputKeyJustPressed(EKeys::PageDown);

            if ((bLeftPress || bRightPress) &&
                (PauseScr == 14u || PauseScr == 15u || PauseScr == 16u || PauseScr == 22u || PauseScr == 23u || PauseScr == 28u))
            {
                ActiveBookSubPage = (ActiveBookSubPage == 0) ? 1 : 0;
            }

            if (bUpPress || bDownPress || bAcceptPress || bDiscardPress)
            {
                FAlbionMenuBoxState CurBox;
                const bool bHasCurBox = Bridge.TryGetMenuBox(CurBox);
                TArray<FAlbionVisiblePauseRow> VisRows;
                FString DummyBc;
                BuildVisiblePauseRows(LastPauseMenuScreenId, CachedPauseRows, CurBox, bHasCurBox, VisRows, DummyBc);
                if (VisRows.Num() > 0)
                {
                    int32 SelVis = 0;
                    for (int32 vi = 0; vi < VisRows.Num(); ++vi)
                    {
                        if (VisRows[vi].bIsSelected) { SelVis = vi; break; }
                    }
                    if (bUpPress)
                    {
                        SelVis = (SelVis - 1 + VisRows.Num()) % VisRows.Num();
                        HandlePauseRowHovered(VisRows[SelVis].RawRowIndex);
                    }
                    else if (bDownPress)
                    {
                        SelVis = (SelVis + 1) % VisRows.Num();
                        HandlePauseRowHovered(VisRows[SelVis].RawRowIndex);
                    }
                    else if (bAcceptPress)
                    {
                        HandlePauseRowClicked(VisRows[SelVis].RawRowIndex);
                    }
                    else if (bDiscardPress && CachedPauseRows.IsValidIndex(VisRows[SelVis].RawRowIndex) && ModHost.IsValid())
                    {
                        const FAlbionMenuRow& AbRow = CachedPauseRows[VisRows[SelVis].RawRowIndex];
                        if (AbRow.EventType == 20 || AbRow.EventType == 21 || AbRow.EventType == 22)
                        {
                            FAlbionAbilityDetailsResult AbDet;
                            FAlbionHeroVitals AbVitals;
                            Bridge.TryGetHeroVitals(AbVitals);
                            if (ModHost->ResolveAbilityDetails(AbRow.Name, AbRow.Label, AbVitals.AbilityLevels, AbVitals.ExperienceAvailable, nullptr, AbDet) &&
                                AbDet.bValid && AbDet.Type >= 1 && AbDet.Type <= 14 && AbDet.Level > 0)
                            {
                                Bridge.PostFrontEndAction(FString::Printf(TEXT("Ability:unlearn:%d"), AbDet.Type));
                                UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Posted Ability:unlearn:%d for '%s' (level=%d)"), AbDet.Type, *AbRow.Name, AbDet.Level);
                            }
                        }
                    }
                }
            }
            if (bPrevTabPress || bNextTabPress)
            {
                static const uint32 TabOrder[7] = { 2u, 3u, 4u, 5u, 6u, 7u, 8u };
                const uint32 Mask = Bridge.PauseTabsAvailable();
                int32 CurIdx = -1;
                for (int32 ti = 0; ti < 7; ++ti)
                {
                    if (TabOrder[ti] == PauseTab) { CurIdx = ti; break; }
                }
                const int32 Step = bNextTabPress ? 1 : -1;
                for (int32 tries = 0; tries < 7; ++tries)
                {
                    CurIdx = (CurIdx + Step + 7) % 7;
                    if ((Mask & (1u << TabOrder[CurIdx])) != 0u)
                    {
                        HandlePauseTabSelect(TabOrder[CurIdx]);
                        break;
                    }
                }
            }
        }
        else if (!bInGame && Bridge.FrontEndGuiIsUp() && !VideoPlayer.IsPlaying())
        {
            FAlbionFrontEndState FeState;
            if (Bridge.TryGetFrontEnd(FeState))
            {
                const bool bAcceptPress = PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Enter) || PC->WasInputKeyJustPressed(EKeys::SpaceBar);
                const bool bBackPress = PC->WasInputKeyJustPressed(EKeys::C) || PC->WasInputKeyJustPressed(EKeys::Escape) || PC->WasInputKeyJustPressed(EKeys::BackSpace);
                if (FeState.ScreenKind == 1u)
                {
                    if (bAcceptPress) HandleTitleStart();
                }
                else
                {
                    if (bFrontEndChooseCardOpen)
                    {
                        if (PC->WasInputKeyJustPressed(EKeys::Left) || PC->WasInputKeyJustPressed(EKeys::A))
                        {
                            FrontEndChooseCardChoice = 1; // Boy
                        }
                        if (PC->WasInputKeyJustPressed(EKeys::Right) || PC->WasInputKeyJustPressed(EKeys::D))
                        {
                            FrontEndChooseCardChoice = 2; // Girl
                        }
                        if (bAcceptPress && FrontEndChooseCardChoice != 0)
                        {
                            const FString Act = (FrontEndChooseCardChoice == 2) ? TEXT("New Game Female") : TEXT("New Game");
                            bFrontEndChooseCardOpen = false;
                            HandleFrontEndAction(Act);
                        }
                        if (bBackPress)
                        {
                            bFrontEndChooseCardOpen = false;
                            FrontEndChooseCardChoice = 0;
                            bSuppressBackKeyUntilRelease = true;
                            bLatchedBack = false;
                        }
                    }
                    else if (bFrontEndSaveCardsOpen && CachedSaveCards.Num() > 0)
                    {
                        if (PC->WasInputKeyJustPressed(EKeys::Left) || PC->WasInputKeyJustPressed(EKeys::A))
                        {
                            FrontEndSaveCardCursor = (FrontEndSaveCardCursor - 1 + CachedSaveCards.Num()) % CachedSaveCards.Num();
                        }
                        if (PC->WasInputKeyJustPressed(EKeys::Right) || PC->WasInputKeyJustPressed(EKeys::D))
                        {
                            FrontEndSaveCardCursor = (FrontEndSaveCardCursor + 1) % CachedSaveCards.Num();
                        }
                        if (bAcceptPress && CachedSaveCards.IsValidIndex(FrontEndSaveCardCursor))
                        {
                            HandleFrontEndAction(FString::Printf(TEXT("LoadSave:%d"), CachedSaveCards[FrontEndSaveCardCursor].Index));
                        }
                        if (bBackPress)
                        {
                            bFrontEndSaveCardsOpen = false;
                            bSuppressBackKeyUntilRelease = true;
                            bLatchedBack = false;
                        }
                    }
                    else
                    {
                        // Four rows match what the stock book draws: Load Game / New Game (Boy) / New Game (Girl) / Exit.
                        const bool bHasSaves = CachedSaveCards.Num() > 0;
                        constexpr int32 NumFeRows = 4;
                        FrontEndMenuCursor = FMath::Clamp(FrontEndMenuCursor, 0, NumFeRows - 1);
                        if (PC->WasInputKeyJustPressed(EKeys::Up) || PC->WasInputKeyJustPressed(EKeys::W))
                        {
                            FrontEndMenuCursor = (FrontEndMenuCursor - 1 + NumFeRows) % NumFeRows;
                        }
                        if (PC->WasInputKeyJustPressed(EKeys::Down) || PC->WasInputKeyJustPressed(EKeys::S))
                        {
                            FrontEndMenuCursor = (FrontEndMenuCursor + 1) % NumFeRows;
                        }
                        if (bAcceptPress)
                        {
                            if (FrontEndMenuCursor == 0)
                            {
                                FAlbionSaveState FeSaveSt;
                                const bool bHaveSaveSt = Bridge.TryGetSaveState(FeSaveSt) && FeSaveSt.Count > 0;
                                if (bHasSaves || bHaveSaveSt)
                                {
                                    HandleFrontEndAction(TEXT("Load Game"));
                                    bFrontEndSaveCardsOpen = true;
                                }
                            }
                            else if (FrontEndMenuCursor == 1)
                            {
                                HandleFrontEndAction(TEXT("New Game"));
                            }
                            else if (FrontEndMenuCursor == 2)
                            {
                                HandleFrontEndAction(TEXT("New Game Female"));
                            }
                            else
                            {
                                HandleQuitRequested();
                            }
                        }
                    }
                }
            }
        }

        uint32 UserButtons = 0u;
        const bool bExpressionHeld = bPlaying && PC->IsInputKeyDown(EKeys::Q);
        const bool bMenuAccept = !bPlaying || bExpressionHeld;
        const bool bMoving = LX != 0 || LY != 0;
        if (PC->IsInputKeyDown(EKeys::Gamepad_FaceButton_Bottom) ||
            (bMenuAccept && (PC->IsInputKeyDown(EKeys::E) || PC->IsInputKeyDown(EKeys::SpaceBar) || PC->IsInputKeyDown(EKeys::Enter))) ||
            (bPlaying && !bExpressionHeld && (PC->IsInputKeyDown(EKeys::Tab) ||
                (bMoving && (PC->IsInputKeyDown(EKeys::RightMouseButton) || PC->IsInputKeyDown(EKeys::MiddleMouseButton))))))
        {
            UserButtons |= AlbionXInput::ButtonA;
        }
        if ((PC->IsInputKeyDown(EKeys::C) && !bSuppressBackKeyUntilRelease) ||
            PC->IsInputKeyDown(EKeys::Gamepad_FaceButton_Right) || bLatchedBack)
        {
            if (!(bMenuOpen && bInGame && (bCheatMenuOpen || PauseFolderStack.Num() > 0 || bLastAbilitiesBladeOpen || bLastOptionsPageOpen || bRouterModalOwned || bHandledMenuBackThisFrame)))
            {
                UserButtons |= AlbionXInput::ButtonB;
            }
        }
        if (PC->IsInputKeyDown(EKeys::F) || PC->IsInputKeyDown(EKeys::Gamepad_FaceButton_Left) ||
            (bInGame && !bMenuOpen && PC->IsInputKeyDown(EKeys::LeftMouseButton)))
        {
            UserButtons |= AlbionXInput::ButtonX;
        }
        const bool bEKeyDown = PC->IsInputKeyDown(EKeys::E);
        bSuppressRangedKeyUntilRelease = bEKeyDown &&
            (bSuppressRangedKeyUntilRelease || bMenuAccept || bLastSpellWheelOpen || PC->IsInputKeyDown(EKeys::LeftShift));
        if (PC->IsInputKeyDown(EKeys::R) || (bEKeyDown && !bSuppressRangedKeyUntilRelease) ||
            PC->IsInputKeyDown(EKeys::Gamepad_FaceButton_Top))
        {
            UserButtons |= AlbionXInput::ButtonY;
        }
        if (PC->IsInputKeyDown(EKeys::Gamepad_Special_Right) || bLatchedStart)
        {
            UserButtons |= AlbionXInput::Start;
        }
        if (PC->IsInputKeyDown(EKeys::Q) || PC->IsInputKeyDown(EKeys::Gamepad_Special_Left))
        {
            UserButtons |= AlbionXInput::Back;
        }

        // Exact Fable2Input.cs button mask + _heldAcrossUnmask protection (applied to UserButtons only
        // so host-generated ManualBackPulseTimer / PauseBackPulseTimer / ManualResumePulseTimer pulses
        // are never stripped, and Pause Root B/Escape cleanly resumes gameplay when no folder is open):
        const bool bHostOwnedModalOverlay = bRouterModalOwned || bTravelPickerUp || bIsQuestCompletionModal || bIsReceivedItem ||
            (bDisplayBoxUp && ActiveDisplayBoxKind != 5);
        uint32 HostMaskBits = 0u;
        if (bHostOwnedModalOverlay)
        {
            HostMaskBits = AlbionXInput::ButtonA | AlbionXInput::ButtonB | AlbionXInput::ButtonX | AlbionXInput::ButtonY |
                AlbionXInput::Start | AlbionXInput::DpadUp | AlbionXInput::DpadDown | AlbionXInput::DpadLeft | AlbionXInput::DpadRight;
        }
        else if (bMenuOpen && bInGame && !bDisplayBoxUp &&
            (bCheatMenuOpen || bLastAbilitiesBladeOpen || bLastOptionsPageOpen || CachedPauseRows.Num() > 0))
        {
            HostMaskBits = AlbionXInput::ButtonA | AlbionXInput::ButtonB | AlbionXInput::ButtonX | AlbionXInput::ButtonY |
                AlbionXInput::DpadUp | AlbionXInput::DpadDown | AlbionXInput::DpadLeft | AlbionXInput::DpadRight;
            if (bCheatMenuOpen || bLastAbilitiesBladeOpen || bLastOptionsPageOpen || PauseFolderStack.Num() > 0)
            {
                HostMaskBits |= AlbionXInput::LeftShoulder | AlbionXInput::RightShoulder;
            }
        }
        HeldAcrossHostUnmaskButtons |= (PrevHostMaskButtons & ~HostMaskBits & UserButtons);
        HeldAcrossHostUnmaskButtons &= UserButtons;
        PrevHostMaskButtons = HostMaskBits;
        UserButtons &= ~(HostMaskBits | HeldAcrossHostUnmaskButtons);
        Buttons |= UserButtons;
        if (bHostOwnedModalOverlay)
        {
            LX = 0; LY = 0;
        }
        // Expression Wheel (QuickWheel) host bridge: Fable 2's hosted guest opens/drives the
        // expression wheel via PostFrontEndAction("QuickWheel:*") rather than raw pad Back alone.
        const double NowWheelSec = FPlatformTime::Seconds();
        if (bPlaying && (!bLiveQaMode || bLiveQaKbmInject))
        {
            const bool bWheelNow = (Buttons & AlbionXInput::Back) != 0u;
            if (bWheelNow && !bQuickWheelHeld)
            {
                bQuickWheelHeld = true;
                bQuickWheelAcceptHeld = false;
                LastQuickWheelSector = -1;
                bGuestWheelOpen = true;
                bGuestWheelSubmenu = false;
                GuestWheelSelectedSlot = 0;
                Bridge.PostFrontEndAction(TEXT("QuickWheel:open"));
            }
            else if (!bWheelNow && bQuickWheelHeld)
            {
                if (bQuickWheelAcceptHeld || bLastExpressionMeterUp)
                {
                    Bridge.PostFrontEndAction(TEXT("QuickWheel:release"));
                    Bridge.PostModCommand(TEXT("release_expression 1"));
                    LastExprReleaseCmdAt = NowWheelSec;
                    bQuickWheelAcceptHeld = false;
                }
                bQuickWheelHeld = false;
                bGuestWheelOpen = false;
                LastQuickWheelSector = -1;
                LastWheelOrExpressionSec = NowWheelSec;
                Bridge.PostFrontEndAction(TEXT("QuickWheel:close"));
            }
            else if (bWheelNow && bQuickWheelHeld)
            {
                const bool bAcceptNow = (Buttons & AlbionXInput::ButtonA) != 0u;
                if (bAcceptNow && !bQuickWheelAcceptHeld)
                {
                    bQuickWheelAcceptHeld = true;
                    Bridge.PostFrontEndAction(TEXT("QuickWheel:select"));
                }
                else if (!bAcceptNow && bQuickWheelAcceptHeld)
                {
                    bQuickWheelAcceptHeld = false;
                    Bridge.PostFrontEndAction(TEXT("QuickWheel:release"));
                    Bridge.PostModCommand(TEXT("release_expression 1"));
                    LastExprReleaseCmdAt = NowWheelSec;
                    LastWheelOrExpressionSec = NowWheelSec;
                }
                if (PC->WasInputKeyJustPressed(EKeys::C) || PC->WasInputKeyJustPressed(EKeys::Gamepad_FaceButton_Right))
                {
                    bGuestWheelSubmenu = false;
                    Bridge.PostFrontEndAction(TEXT("QuickWheel:back"));
                }
                const float SX = static_cast<float>(LX) / 32767.0f;
                const float SY = static_cast<float>(LY) / 32767.0f;
                if ((SX * SX + SY * SY) > 0.16f)
                {
                    // Match Fable II WheelSector (GameUi.cs): sector 0 = SE (-45 deg), counter-clockwise with Y up.
                    float AngDeg = FMath::RadiansToDegrees(FMath::Atan2(SY, SX)) + 45.0f;
                    if (AngDeg < 0.0f) AngDeg += 360.0f;
                    const int32 Sector = FMath::FloorToInt((AngDeg + 22.5f) / 45.0f) % 8;
                    if (Sector != LastQuickWheelSector)
                    {
                        LastQuickWheelSector = Sector;
                        GuestWheelSelectedSlot = Sector;
                        Bridge.PostFrontEndAction(FString::Printf(TEXT("QuickWheel:point:%d"), Sector));
                    }
                }
            }
        }
        else if (bQuickWheelHeld)
        {
            if (bQuickWheelAcceptHeld || bLastExpressionMeterUp)
            {
                Bridge.PostFrontEndAction(TEXT("QuickWheel:release"));
                Bridge.PostModCommand(TEXT("release_expression 1"));
                LastExprReleaseCmdAt = NowWheelSec;
            }
            bQuickWheelHeld = false;
            bQuickWheelAcceptHeld = false;
            bGuestWheelOpen = false;
            LastQuickWheelSector = -1;
            LastWheelOrExpressionSec = NowWheelSec;
            Bridge.PostFrontEndAction(TEXT("QuickWheel:close"));
        }
        if (PC->IsInputKeyDown(EKeys::Up) || PC->IsInputKeyDown(EKeys::F1) || PC->IsInputKeyDown(EKeys::Gamepad_DPad_Up))
        {
            Buttons |= AlbionXInput::DpadUp;
        }
        if (PC->IsInputKeyDown(EKeys::Down) || PC->IsInputKeyDown(EKeys::F2) || PC->IsInputKeyDown(EKeys::Gamepad_DPad_Down))
        {
            Buttons |= AlbionXInput::DpadDown;
        }
        if (PC->IsInputKeyDown(EKeys::Left) || PC->IsInputKeyDown(EKeys::F3) || PC->IsInputKeyDown(EKeys::Gamepad_DPad_Left))
        {
            Buttons |= AlbionXInput::DpadLeft;
        }
        if (PC->IsInputKeyDown(EKeys::Right) || PC->IsInputKeyDown(EKeys::F4) || PC->IsInputKeyDown(EKeys::Gamepad_DPad_Right))
        {
            Buttons |= AlbionXInput::DpadRight;
        }
        if (PC->IsInputKeyDown(EKeys::Z) || PC->IsInputKeyDown(EKeys::PageUp) || PC->IsInputKeyDown(EKeys::Gamepad_LeftShoulder))
        {
            Buttons |= AlbionXInput::LeftShoulder;
        }
        if (PC->IsInputKeyDown(EKeys::PageDown) || PC->IsInputKeyDown(EKeys::Gamepad_RightShoulder))
        {
            Buttons |= AlbionXInput::RightShoulder;
        }
        if (PC->IsInputKeyDown(EKeys::V) || PC->IsInputKeyDown(EKeys::Gamepad_RightThumbstick))
        {
            Buttons |= AlbionXInput::RightThumb;
        }

        float LT = PC->GetInputAnalogKeyState(EKeys::Gamepad_LeftTriggerAxis);
        if (PC->IsInputKeyDown(EKeys::T) || (bPlaying && !bExpressionHeld && PC->IsInputKeyDown(EKeys::SpaceBar))) LT = 1.0f;
        float RT = PC->GetInputAnalogKeyState(EKeys::Gamepad_RightTriggerAxis);
        if (PC->IsInputKeyDown(EKeys::LeftControl) || PC->IsInputKeyDown(EKeys::RightControl) ||
            (bPlaying && PC->IsInputKeyDown(EKeys::LeftShift))) RT = 1.0f;

        // While the in-world Spell Selector is open, move through tiers with keys or the mouse wheel.
        if (bPlaying && bLastSpellWheelOpen && RT > 0.5f)
        {
            if (PC->WasInputKeyJustPressed(EKeys::Up) || PC->WasInputKeyJustPressed(EKeys::W) ||
                PC->WasInputKeyJustPressed(EKeys::MouseScrollUp))
            {
                Bridge.PostFrontEndAction(TEXT("SpellBlade:up"));
                Bridge.PostFrontEndAction(TEXT("SpellBlade:release"));
            }
            if (PC->WasInputKeyJustPressed(EKeys::Down) || PC->WasInputKeyJustPressed(EKeys::S) ||
                PC->WasInputKeyJustPressed(EKeys::MouseScrollDown))
            {
                Bridge.PostFrontEndAction(TEXT("SpellBlade:down"));
                Bridge.PostFrontEndAction(TEXT("SpellBlade:release"));
            }
            if (PC->WasInputKeyJustPressed(EKeys::Left) || PC->WasInputKeyJustPressed(EKeys::A))
            {
                Bridge.PostFrontEndAction(TEXT("SpellBlade:left"));
                Bridge.PostFrontEndAction(TEXT("SpellBlade:release"));
            }
            if (PC->WasInputKeyJustPressed(EKeys::Right) || PC->WasInputKeyJustPressed(EKeys::D))
            {
                Bridge.PostFrontEndAction(TEXT("SpellBlade:right"));
                Bridge.PostFrontEndAction(TEXT("SpellBlade:release"));
            }
            if (PC->WasInputKeyJustPressed(EKeys::E) || PC->WasInputKeyJustPressed(EKeys::Enter))
            {
                Bridge.PostFrontEndAction(TEXT("SpellBlade:copydown"));
            }
        }

        LeftTrigger = static_cast<uint32>(FMath::Clamp(LT, 0.0f, 1.0f) * 255.0f);
        RightTrigger = static_cast<uint32>(FMath::Clamp(RT, 0.0f, 1.0f) * 255.0f);
    }

    const FKey SpellKeys[] = { EKeys::One, EKeys::Two, EKeys::Three, EKeys::Four, EKeys::Five };
    const FKey SpellNumpadKeys[] = { EKeys::NumPadOne, EKeys::NumPadTwo, EKeys::NumPadThree, EKeys::NumPadFour, EKeys::NumPadFive };
    uint8 SpellHotkeys = 0;
    if (bFocused && PC)
    {
        for (int32 Slot = 0; Slot < UE_ARRAY_COUNT(SpellKeys); ++Slot)
        {
            if (PC->IsInputKeyDown(SpellKeys[Slot]) || PC->IsInputKeyDown(SpellNumpadKeys[Slot]))
            {
                SpellHotkeys |= 1u << Slot;
            }
        }
    }
    const uint8 PressedSpellHotkeys = SpellHotkeys & ~LastSpellHotkeys;
    LastSpellHotkeys = SpellHotkeys;
    const bool bCanRequestNumberedWill = bSpellHotkeysEnabled &&
        !(Buttons & AlbionXInput::ButtonB) && RightTrigger < 128u;
    // Keep a newly pressed hotkey while it is held so the previous cast can finish first.
    // Releasing it before then cancels the request.
    PendingSpellHotkeys = bCanRequestNumberedWill ?
        ((PendingSpellHotkeys | PressedSpellHotkeys) & SpellHotkeys) : 0;
    const double NowWill = FPlatformTime::Seconds();
    if (WillHotkeyPhase == EWillHotkeyPhase::Idle && PendingSpellHotkeys && NowWill >= WillHotkeyDeadline)
    {
        for (int32 Slot = 0; Slot < UE_ARRAY_COUNT(SpellKeys); ++Slot)
        {
            const uint8 SlotBit = static_cast<uint8>(1u << Slot);
            if (!(PendingSpellHotkeys & SlotBit))
            {
                continue;
            }
            FAlbionSpellAssignState Assign;
            const bool bHaveAssign = Bridge.TryGetSpellAssign(Assign);
            if (!bHaveAssign || Assign.bCharging || Assign.bCasting)
            {
                WillHotkeyDeadline = NowWill + 0.10;
                break;
            }
            PendingSpellHotkeys &= ~SlotBit;
            const int32 SpellType = Assign.Assigned[Slot];
            FAlbionHeroVitals Vitals;
            const bool bQueued = Assign.Offers(Slot, SpellType) && Assign.Offers(0, SpellType) &&
                Bridge.TryGetHeroVitals(Vitals) && Vitals.Health > 0.0f &&
                Bridge.PostModCommand(FString::Printf(TEXT("charge_spell 1 %d 1"), SpellType));
            if (bQueued)
            {
                int32 MaxTier = 0;
                while (MaxTier < 4 && Assign.Offers(MaxTier + 1, SpellType)) ++MaxTier;
                // Quick-charge restarts can restore tier one before the release
                // animation performs. Keep the selected spell through that launch.
                Bridge.SetWillLaunchOverride(SpellType, MaxTier);
                WillHotkeyPhase = EWillHotkeyPhase::Lending;
                WillHotkeySlot = Slot;
                WillHotkeySpell = SpellType;
                WillHotkeyDeadline = NowWill + 0.75;
                bWillHotkeyLent = false;
                bWillHotkeyLaunched = false;
            }
            if (bLiveQaMode)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Will] key=%d type=%d assigned=%d charging=%d casting=%d queued=%d"),
                    Slot + 1, SpellType, bHaveAssign, Assign.bCharging, Assign.bCasting, bQueued);
            }
            break;
        }
    }

    if (WillHotkeyPhase != EWillHotkeyPhase::Idle)
    {
        // The runtime lends the spell without making a loadout choice. Mirror its B
        // press only once the lend has arrived. Keep the loan until the cast launches.
        bool bFinish = !bSpellHotkeysEnabled || RightTrigger >= 128u;
        if (!bFinish && WillHotkeyPhase == EWillHotkeyPhase::Lending)
        {
            FAlbionSpellAssignState Assign;
            if (bWillHotkeyLent && Bridge.TryGetSpellAssign(Assign) && Assign.Assigned[0] == WillHotkeySpell)
            {
                WillHotkeyPhase = EWillHotkeyPhase::Held;
                WillHotkeyDeadline = NowWill + 0.10;
                if (bLiveQaMode) UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Will] Charging type %d"), WillHotkeySpell);
            }
            else
            {
                bFinish = NowWill >= WillHotkeyDeadline;
            }
        }
        if (!bFinish && WillHotkeyPhase == EWillHotkeyPhase::Held &&
            !(SpellHotkeys & (1u << WillHotkeySlot)) && NowWill >= WillHotkeyDeadline)
        {
            WillHotkeyPhase = EWillHotkeyPhase::Releasing;
            WillHotkeyDeadline = NowWill + 2.5;
        }
        if (!bFinish && WillHotkeyPhase == EWillHotkeyPhase::Releasing)
        {
            FAlbionSpellAssignState Assign;
            bFinish = NowWill >= WillHotkeyDeadline ||
                (bWillHotkeyLaunched && Bridge.TryGetSpellAssign(Assign) && !Assign.bCharging && !Assign.bCasting);
        }
        if (bFinish)
        {
            Bridge.SetWillLaunchOverride(-1);
            Bridge.PostModCommand(FString::Printf(TEXT("charge_spell 1 %d 0"), WillHotkeySpell));
            if (bLiveQaMode) UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Will] Released type %d launched=%d"), WillHotkeySpell, bWillHotkeyLaunched);
            WillHotkeyPhase = EWillHotkeyPhase::Idle;
            // The guest clears its casting flag before the release animation can accept
            // another charge. An unlaunched loan also has a one-second restore window.
            WillHotkeyDeadline = NowWill + (bWillHotkeyLaunched ? 0.85 : 1.15);
        }
        if (bSpellHotkeysEnabled)
        {
            Buttons &= ~AlbionXInput::ButtonB;
            if (WillHotkeyPhase == EWillHotkeyPhase::Held) Buttons |= AlbionXInput::ButtonB;
        }
    }

    if (bLiveQaMode)
    {
        TickLiveQaDriver(DeltaTime, Buttons, LX, LY, RX, RY);
        LeftTrigger = FMath::Max(LeftTrigger, LiveQaForceLT);
        RightTrigger = FMath::Max(RightTrigger, LiveQaForceRT);
    }

    // Immediate Escape / Start after closing the expression wheel or finishing an expression:
    // Stock Fable II opens a transient "Game Paused" MessageBox instead of the Pause Book while
    // a held expression or expression wind-down is still active. Release any held expression and
    // automatically transition past that transient box into pausemainmenu.bgf (without altering
    // stock cutscene/modal "Game Paused" when no recent wheel/expression occurred).
    {
        const double NowP = FPlatformTime::Seconds();
        if (PendingManualUnpauseAt > 0.0 && NowP >= PendingManualUnpauseAt)
        {
            PendingManualUnpauseAt = 0.0;
            ManualResumePulseTimer = 0.10f;
            Buttons |= AlbionXInput::Start;
        }
        if (bLastExpressionMeterUp)
        {
            LastWheelOrExpressionSec = NowP;
        }
        const bool bSelfPulseActive = (ManualResumePulseTimer > 0.0f);
        const bool bStartDownNow = !bSelfPulseActive && ((Buttons & AlbionXInput::Start) != 0u);
        const bool bStartRising = bStartDownNow && !bPrevStartButtonDown;
        bPrevStartButtonDown = bStartDownNow;

        const bool bInGameNow = Bridge.IsInGame();
        uint32 PScrNow = 31u, PModNow = 0u, PModeNow = 0u, PTabNow = 0u;
        const bool bHavePauseNow = bInGameNow && Bridge.TryGetPauseState(PScrNow, PModNow, PModeNow, PTabNow);

        if (bHavePauseNow && PScrNow != 31u)
        {
            if (PendingPauseBookDeadline > 0.0)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Post-wheel/expression recovery succeeded -> Pause Book (scr=%u)"), PScrNow);
            }
            PendingPauseBookDeadline = 0.0;
            PendingPauseInitialHoldUntil = 0.0;
            bPendingPauseNeedsUnpause = false;
            ManualResumePulseTimer = 0.0f;
            LastDismissedPauseBoxAddr = 0u;
        }
        else if (PendingPauseBookDeadline <= 0.0 && bInGameNow && (!bHavePauseNow || PScrNow == 31u) && LastDisplayBoxAddr == 0u && bStartRising)
        {
            if (bLastExpressionMeterUp || bGuestWheelOpen || (NowP - LastWheelOrExpressionSec) < 6.0)
            {
                if (bGuestWheelOpen)
                {
                    bGuestWheelOpen = false;
                    Bridge.PostFrontEndAction(TEXT("QuickWheel:close"));
                }
                if (bLastExpressionMeterUp)
                {
                    Bridge.PostModCommand(TEXT("release_expression 1"));
                    LastExprReleaseCmdAt = NowP;
                    PendingPauseInitialHoldUntil = 0.0;
                    Buttons &= ~AlbionXInput::Start;
                }
                else
                {
                    PendingPauseInitialHoldUntil = NowP + 0.12;
                }
                PendingPauseBookDeadline = NowP + 6.0;
                NextPendingPauseActionAt = NowP + 0.85;
                bPendingPauseNeedsUnpause = false;
                LastDismissedPauseBoxAddr = 0u;
                UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Armed post-wheel/expression pause-book recovery (expr=%d dt=%.2fs)"),
                    bLastExpressionMeterUp ? 1 : 0, NowP - LastWheelOrExpressionSec);
            }
        }

        if (PendingPauseBookDeadline > 0.0)
        {
            if (!bInGameNow || NowP >= PendingPauseBookDeadline || (bHavePauseNow && PScrNow != 31u))
            {
                PendingPauseBookDeadline = 0.0;
                PendingPauseInitialHoldUntil = 0.0;
                bPendingPauseNeedsUnpause = false;
                LastDismissedPauseBoxAddr = 0u;
            }
            else if (LastDisplayBoxAddr != 0u)
            {
                const bool bIsGamePausedBox =
                    ActiveDisplayBoxBody.Contains(TEXT("Game Paused"), ESearchCase::IgnoreCase) ||
                    ActiveDisplayBoxTitle.Equals(TEXT("Unnamed"), ESearchCase::IgnoreCase);
                PendingPauseInitialHoldUntil = 0.0;
                ManualResumePulseTimer = 0.0f;
                Buttons &= ~AlbionXInput::Start;
                if (bIsGamePausedBox && (LastDisplayBoxAddr != LastDismissedPauseBoxAddr || NowP >= NextPendingPauseActionAt))
                {
                    const bool bRetrySame = (LastDisplayBoxAddr == LastDismissedPauseBoxAddr);
                    LastDismissedPauseBoxAddr = LastDisplayBoxAddr;
                    const uint32 DismissCode = bRetrySame ? 37u : 36u;
                    const FString DismissCmd = FString::Printf(TEXT("BoxAction:%u@%08X"), DismissCode, LastDisplayBoxAddr);
                    Bridge.PostFrontEndAction(DismissCmd);
                    if (bLastExpressionMeterUp && (NowP - LastExprReleaseCmdAt) > 0.35)
                    {
                        Bridge.PostModCommand(TEXT("release_expression 1"));
                        LastExprReleaseCmdAt = NowP;
                    }
                    // BoxAction:36 closes the messageboxmulti UI box while leaving the guest paused;
                    // schedule an immediate Start unpause pulse in 80ms so the expression outro runs unpaused.
                    bPendingPauseNeedsUnpause = true;
                    NextPendingPauseActionAt = NowP + 0.08;
                    UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Dismissed transient 'Game Paused' box (%s); scheduling immediate unpause"), *DismissCmd);
                }
            }
            else
            {
                if (NowP > PendingPauseInitialHoldUntil && ManualResumePulseTimer <= 0.0f)
                {
                    Buttons &= ~AlbionXInput::Start;
                }
                if (bLastExpressionMeterUp)
                {
                    if ((NowP - LastExprReleaseCmdAt) > 0.35)
                    {
                        Bridge.PostModCommand(TEXT("release_expression 1"));
                        LastExprReleaseCmdAt = NowP;
                    }
                }
                else if (NowP >= NextPendingPauseActionAt)
                {
                    if (bPendingPauseNeedsUnpause)
                    {
                        bPendingPauseNeedsUnpause = false;
                        ManualResumePulseTimer = 0.10f;
                        Buttons |= AlbionXInput::Start;
                        // Give the Hero ~0.85s of unpaused simulation time to finish the expression outro before re-opening Pause Book.
                        NextPendingPauseActionAt = NowP + 0.85;
                    }
                    else
                    {
                        ManualResumePulseTimer = 0.12f;
                        Buttons |= AlbionXInput::Start;
                        NextPendingPauseActionAt = NowP + 0.85;
                    }
                }
            }
        }
    }

    if (bLiveQaMode && bLiveQaKbmInject)
    {
        const uint32 Sig = Buttons ^ (LeftTrigger << 16) ^ (RightTrigger << 24) ^ static_cast<uint32>(LX * 31 + LY * 17);
        if (Sig != LastLoggedQaInputSig)
        {
            LastLoggedQaInputSig = Sig;
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Input] pad buttons=0x%08X LT=%u RT=%u LX=%d LY=%d device=%s"),
                Buttons, LeftTrigger, RightTrigger, LX, LY, FAlbionInputBindings::IsGamepadActive() ? TEXT("gamepad") : TEXT("keyboard/mouse"));
        }
    }
    Bridge.SetControllerState(0, true, Buttons, LeftTrigger, RightTrigger, LX, LY, RX, RY);
}

void AAlbionWorldActor::TickLiveQaDriver(float DeltaTime, uint32& InOutButtons, int32& InOutLX, int32& InOutLY, int32& InOutRX, int32& InOutRY)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    const double Now = FPlatformTime::Seconds();
    const double Elapsed = Now - LiveQaStageStart;

    auto AdvanceTo = [&](int32 NextStage, const TCHAR* Label)
    {
        LiveQaStage = NextStage;
        LiveQaStageStart = Now;
        bLiveQaShotTaken = false;
        uint32 PScr = 999, PMod = 0, PMode = 0, PTab = 0, IGScr = 0, IGCur = 0;
        const bool bP = Bridge.IsInGame() && Bridge.TryGetPauseState(PScr, PMod, PMode, PTab);
        const bool bIG = Bridge.IsInGame() && Bridge.TryGetInGameScreen(IGScr, IGCur);
        TArray<FAlbionMenuRow> Rows;
        uint64 RowGen = 0;
        if (Bridge.IsInGame()) Bridge.GetMenuRows(Rows, RowGen);
        FVector HeroGuest = FVector::ZeroVector;
        const bool bHaveHeroPos = TryGetHeroWorldPosGuest(HeroGuest);
        UE_LOG(LogAlbionHost, Display,
            TEXT("[LiveQA] Stage %d (%s) | lvl=%s | ents=%d (%d rendered, %d skinned, %d cloth) | terrain=%d (splat=%d, lmp=%d) | water=%d | props=%d (%d cells) | lights=%d fx=%d ptx=%d(%dg) mists=%d | tex=%d | heroGuest=(%.2f,%.2f,%.2f,ok=%d) cam=(%.1f,%.1f,%.1f) rot=(P=%.1f,Y=%.1f) pause=%d(scr=%u mod=%u mode=%u tab=%u rows=%d depth=%d) ig=%d(%u) mask=0x%X"),
            NextStage, Label, *CurrentLevelName, ScratchEntities.Num(), (EntityComponents.Num() + StaticEntityInstances.Num()), ActiveSkinnedRigs, ActiveClothRigs,
            TerrainComponents.Num(), TerrainSplatChunkCount, TerrainLightmapCount, ActiveWaterBodyCount,
            TotalStaticPropInstances, PropComponents.Num() + PropISMComponents.Num(), ActiveLocalLightCount, ActiveFxMeshCount,
            ActiveParticleQuads, ActiveParticleGroups, ActiveMistVolumeCount, TextureCache.Num(),
            HeroGuest.X, HeroGuest.Y, HeroGuest.Z, bHaveHeroPos ? 1 : 0,
            LastValidCameraPos.X, LastValidCameraPos.Y, LastValidCameraPos.Z,
            LastValidCameraRot.Pitch, LastValidCameraRot.Yaw,
            bP ? 1 : 0, PScr, PMod, PMode, PTab, Rows.Num(), PauseFolderStack.Num(), bIG ? 1 : 0, IGScr,
            Bridge.IsInGame() ? Bridge.PauseTabsAvailable() : 0u);
        LogAudioTelemetry(Label);
    };

    auto TakeQaShot = [&](const TCHAR* FileName)
    {
        if (bLiveQaShotTaken || LiveQaOutputDir.IsEmpty()) return;
        bLiveQaShotTaken = true;
        const FString FullPath = FPaths::Combine(LiveQaOutputDir, FileName);
        FScreenshotRequest::RequestScreenshot(FullPath, true, false);
        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Requested backbuffer+UI screenshot: %s"), *FullPath);
    };

    switch (LiveQaStage)
    {
        case 0:
            if (Bridge.FrontEndGuiIsUp())
            {
                AdvanceTo(1, TEXT("FrontEndMenuReady"));
            }
            break;
        case 1:
            if (VideoPlayer.IsPlaying())
            {
                HandleSkipVideo();
                LiveQaStageStart = Now;
                break;
            }
            if (FParse::Param(FCommandLine::Get(), TEXT("AlbionLiveQaFrontEndScript")) && !LiveQaScriptPath.IsEmpty())
            {
                LiveQaScript.Reset();
                FFileHelper::LoadFileToStringArray(LiveQaScript, *LiveQaScriptPath);
                LiveQaPc = 0;
                bLiveQaCmdActive = false;
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] FrontEnd script '%s' loaded: %d lines"), *LiveQaScriptPath, LiveQaScript.Num());
                AdvanceTo(30, TEXT("FrontEndScriptStart"));
                break;
            }
            if (FParse::Param(FCommandLine::Get(), TEXT("AlbionLiveQaLoadSave")))
            {
                FAlbionFrontEndState Fe;
                const bool bGotFe = Bridge.TryGetFrontEnd(Fe);
                static bool bShotTitle = false;
                static bool bShotMain = false;
                static bool bShotLoadCards = false;
                static bool bShotMultiSaveAlt = false;
                static bool bLoggedMultiSave = false;
                static double MainMenuEnteredAt = -1.0;
                static double LoadCardsOpenedAt = -1.0;
                static double MultiSaveSwitchedAt = -1.0;
                static double LastLoadMenuPost = 0.0;

                int32 DesiredSaveIndex = 0;
                FParse::Value(FCommandLine::Get(), TEXT("AlbionLiveQaSaveIndex="), DesiredSaveIndex);
                const bool bMultiSave = CachedSaveCards.Num() > 1;

                if (!LiveQaOutputDir.IsEmpty() && bGotFe)
                {
                    if (!bShotTitle && Fe.ScreenKind == 1u && Elapsed >= 0.70)
                    {
                        bShotTitle = true;
                        FScreenshotRequest::RequestScreenshot(FPaths::Combine(LiveQaOutputDir, TEXT("00a-fe-title.png")), true, false);
                        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Captured FrontEnd Title (kind=%u state=%d canA=%d bgfScr=%d)"),
                            Fe.ScreenKind, Fe.State, Fe.bCanPressA ? 1 : 0, LastBgfScreenQuadCount);
                    }
                    if (Fe.ScreenKind != 1u && MainMenuEnteredAt < 0.0)
                    {
                        MainMenuEnteredAt = Now;
                    }
                    if (!bShotMain && Fe.ScreenKind != 1u && !bFrontEndSaveCardsOpen && MainMenuEnteredAt >= 0.0 && (Now - MainMenuEnteredAt) >= 0.55)
                    {
                        bShotMain = true;
                        FScreenshotRequest::RequestScreenshot(FPaths::Combine(LiveQaOutputDir, TEXT("00b-fe-mainmenu.png")), true, false);
                        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Captured FrontEnd MainMenu (kind=%u state=%d bgfScr=%d)"),
                            Fe.ScreenKind, Fe.State, LastBgfScreenQuadCount);
                    }
                    FAlbionLoadingScreenInfo QaLoad;
                    const bool bLoadFading = Bridge.TryGetLoadingScreen(QaLoad) && QaLoad.Screen != 0 && QaLoad.Fade > 0.05f;
                    static bool bMultiSaveCursorSwitched = false;
                    if (!bShotLoadCards && bFrontEndSaveCardsOpen && CachedSaveCards.Num() > 0 && LoadCardsOpenedAt >= 0.0 &&
                        ((!bLoadFading && (Now - LoadCardsOpenedAt) >= (bMultiSave ? 0.35 : 0.18)) || (Now - LoadCardsOpenedAt) >= 1.60))
                    {
                        bShotLoadCards = true;
                        if (!bLoggedMultiSave)
                        {
                            bLoggedMultiSave = true;
                            for (int32 ci = 0; ci < CachedSaveCards.Num(); ++ci)
                            {
                                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][SaveCard] #%d idx=%d folder='%s' desc='%s'"),
                                    ci, CachedSaveCards[ci].Index, *CachedSaveCards[ci].FolderName, *CachedSaveCards[ci].Description);
                            }
                        }
                        FScreenshotRequest::RequestScreenshot(FPaths::Combine(LiveQaOutputDir, TEXT("00c-fe-loadcards.png")), true, false);
                        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Captured FrontEnd LoadCards slot=%d (cards=%d bgfScr=%d loadFade=%.2f)"),
                            FrontEndSaveCardCursor, CachedSaveCards.Num(), LastBgfScreenQuadCount, bLoadFading ? QaLoad.Fade : 0.0f);
                        MultiSaveSwitchedAt = Now;
                    }
                    // Switch cursor on a subsequent frame (after 00c screenshot completes) so 00c captures Slot 0 and 00d captures Slot 1
                    if (bMultiSave && bShotLoadCards && !bMultiSaveCursorSwitched && MultiSaveSwitchedAt >= 0.0 && (Now - MultiSaveSwitchedAt) >= 0.15)
                    {
                        bMultiSaveCursorSwitched = true;
                        FrontEndSaveCardCursor = 1;
                    }
                    if (bMultiSave && bShotLoadCards && bMultiSaveCursorSwitched && !bShotMultiSaveAlt && MultiSaveSwitchedAt >= 0.0 && (Now - MultiSaveSwitchedAt) >= 0.45)
                    {
                        bShotMultiSaveAlt = true;
                        FScreenshotRequest::RequestScreenshot(FPaths::Combine(LiveQaOutputDir, TEXT("00d-fe-loadcards-slot1.png")), true, false);
                        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Captured FrontEnd LoadCards switched slot=%d (cards=%d bgfScr=%d)"),
                            FrontEndSaveCardCursor, CachedSaveCards.Num(), LastBgfScreenQuadCount);
                    }
                }
                // Advance Title -> MainMenu by pulsing ButtonA after Title capture
                if (bGotFe && Fe.ScreenKind == 1u && Elapsed >= 1.0)
                {
                    const double Phase = FMath::Fmod(Elapsed - 1.0, 0.45);
                    if (Phase < 0.20)
                    {
                        InOutButtons |= AlbionXInput::ButtonA;
                    }
                    if (Elapsed >= 1.8 && !bPostedTitleEndStarted)
                    {
                        bPostedTitleEndStarted = true;
                        Bridge.PostFrontEndAction(TEXT("PresentationEvent:frontendstartupscreen::END_STARTED"));
                    }
                }
                // Open Load Game fan after capturing MainMenu (or fallback at 4.0s).
                // On 2+ saves, genuinely post "Load Game" so the guest opens its Save Cards screen and stamps portraits;
                // on 1 save, wait to post "Load Game" until after the card preview shot because stock Fable II auto-loads a lone save.
                if ((bShotMain || Elapsed >= 4.0) && !bFrontEndSaveCardsOpen && (Now - LastLoadMenuPost) > 1.5)
                {
                    LastLoadMenuPost = Now;
                    LoadCardsOpenedAt = Now;
                    if (CachedSaveCards.Num() == 1)
                    {
                        bFrontEndSaveCardsOpen = true;
                        FrontEndSaveCardCursor = 0;
                    }
                    else
                    {
                        HandleFrontEndAction(TEXT("Load Game"));
                    }
                }
                const bool bReadyToLoadSave = bMultiSave
                    ? (bShotMultiSaveAlt && MultiSaveSwitchedAt >= 0.0 && (Now - MultiSaveSwitchedAt) >= 0.90)
                    : (bShotLoadCards && LoadCardsOpenedAt >= 0.0 && (Now - LoadCardsOpenedAt) >= 1.15);
                if (bReadyToLoadSave || Elapsed >= (bMultiSave ? 8.5 : 6.8))
                {
                    TakeQaShot(TEXT("01-menu.png"));
                    if (!bFrontEndSaveCardsOpen)
                    {
                        HandleFrontEndAction(TEXT("Load Game"));
                    }
                    const int32 TargetIdx = (CachedSaveCards.Num() > 0)
                        ? CachedSaveCards[FMath::Clamp(DesiredSaveIndex, 0, CachedSaveCards.Num() - 1)].Index
                        : FMath::Max(0, DesiredSaveIndex);
                    FrontEndSaveCardCursor = FMath::Clamp(DesiredSaveIndex, 0, FMath::Max(0, CachedSaveCards.Num() - 1));
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Posting LoadSave:%d (requested=%d cards=%d)"),
                        TargetIdx, DesiredSaveIndex, CachedSaveCards.Num());
                    HandleFrontEndAction(FString::Printf(TEXT("LoadSave:%d"), TargetIdx));
                    AdvanceTo(2, TEXT("PostedLoadSave0"));
                }
            }
            else
            {
                if (Elapsed >= 1.5)
                {
                    TakeQaShot(TEXT("01-menu.png"));
                }
                if (Elapsed >= 3.0)
                {
                    HandleFrontEndAction(TEXT("New Game"));
                    AdvanceTo(2, TEXT("PostedNewGame"));
                }
            }
            break;
        case 2:
            if (VideoPlayer.IsPlaying())
            {
                const FString VidName = VideoPlayer.GetCurrentMovieName();
                if (VidName.Contains(TEXT("Intro.bik")))
                {
                    AdvanceTo(3, TEXT("IntroVideoPlaying"));
                }
                else
                {
                    HandleSkipVideo();
                }
            }
            else if (Bridge.IsInGame() && Bridge.WorldIsActive() && Bridge.WorldIsReady() && TerrainComponents.Num() > 0 && Elapsed >= 8.0)
            {
                AdvanceTo(4, TEXT("WorldSettling"));
            }
            break;
        case 3:
            if (!VideoPlayer.IsPlaying())
            {
                AdvanceTo(4, TEXT("WorldSettling"));
            }
            else
            {
                if (Elapsed >= 1.5) TakeQaShot(TEXT("02-intro-video.png"));
                if (Elapsed >= 2.5)
                {
                    HandleSkipVideo();
                    AdvanceTo(4, TEXT("SkippedIntro_WorldSettling"));
                }
            }
            break;
        case 4:
            if (VideoPlayer.IsPlaying())
            {
                HandleSkipVideo();
            }
            if (Bridge.IsInGame() && Bridge.WorldIsActive() && (EntityComponents.Num() + StaticEntityInstances.Num()) > 50 && Elapsed >= 4.5)
            {
                TakeQaShot(TEXT("03-world.png"));
            }
            if (Bridge.IsInGame() && Bridge.WorldIsActive() && (EntityComponents.Num() + StaticEntityInstances.Num()) > 50 && Elapsed >= 5.5)
            {
                LiveQaBeforeInputCam = LastValidCameraPos;
                TryGetHeroWorldPosGuest(LiveQaBeforeInputHeroGuest);
                if (!LiveQaScriptPath.IsEmpty())
                {
                    LiveQaScript.Reset();
                    FFileHelper::LoadFileToStringArray(LiveQaScript, *LiveQaScriptPath);
                    LiveQaPc = 0;
                    bLiveQaCmdActive = false;
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Script '%s' loaded: %d lines"), *LiveQaScriptPath, LiveQaScript.Num());
                    AdvanceTo(30, TEXT("ScriptStart"));
                }
                else
                {
                    AdvanceTo(5, TEXT("WorldSettled_StartingInput"));
                }
            }
            break;
        case 30:
            TickLiveQaScript(DeltaTime, InOutButtons, InOutLX, InOutLY, InOutRX, InOutRY);
            break;
        case 5:
            InOutLY = 28000;
            InOutRX = bLiveQaSaveTest ? 0 : 16000;
            if (!bLiveQaSaveTest)
            {
                Bridge.SetMouseLookDevice(true);
                Bridge.PostMouseLook(25.0f * DeltaTime, 0.0f);
            }
            if (Elapsed >= (bLiveQaSaveTest ? 3.5 : 3.0))
            {
                LiveQaAfterInputCam = LastValidCameraPos;
                TryGetHeroWorldPosGuest(LiveQaAfterInputHeroGuest);
                UE_LOG(LogAlbionHost, Display,
                    TEXT("[LiveQA] Movement delta: cam=%.1f cm (%.1f,%.1f,%.1f -> %.1f,%.1f,%.1f) | heroGuest=%.2f m (%.2f,%.2f,%.2f -> %.2f,%.2f,%.2f)"),
                    FVector::Dist(LiveQaBeforeInputCam, LiveQaAfterInputCam),
                    LiveQaBeforeInputCam.X, LiveQaBeforeInputCam.Y, LiveQaBeforeInputCam.Z,
                    LiveQaAfterInputCam.X, LiveQaAfterInputCam.Y, LiveQaAfterInputCam.Z,
                    FVector::Dist(LiveQaBeforeInputHeroGuest, LiveQaAfterInputHeroGuest),
                    LiveQaBeforeInputHeroGuest.X, LiveQaBeforeInputHeroGuest.Y, LiveQaBeforeInputHeroGuest.Z,
                    LiveQaAfterInputHeroGuest.X, LiveQaAfterInputHeroGuest.Y, LiveQaAfterInputHeroGuest.Z);
                AdvanceTo(6, TEXT("AfterInputSettling"));
            }
            break;
        case 6:
            if (Elapsed >= 1.5)
            {
                TakeQaShot(TEXT("04-after-input.png"));
            }
            if (Elapsed >= 2.5)
            {
                AdvanceTo(7, TEXT("OpeningPauseMenu"));
            }
            break;
        case 7:
            InOutButtons |= AlbionXInput::Start;
            if (Elapsed >= 0.3)
            {
                AdvanceTo(8, TEXT("WaitPauseOpen"));
            }
            break;
        case 8:
        {
            uint32 Scr = 0, Mod = 0, Mode = 0, Tab = 0;
            const bool bPaused = Bridge.TryGetPauseState(Scr, Mod, Mode, Tab) && Scr == 0 && Mode == 1;
            if (bPaused || Elapsed >= 2.0)
            {
                if (bLiveQaSaveTest)
                {
                    // Test clickable Save Game action directly from Pause Menu!
                    HandlePauseSave();
                    AdvanceTo(20, TEXT("SaveTestTriggered"));
                }
                else
                {
                    HandlePauseTabSelect(8);
                    AdvanceTo(9, TEXT("PauseOptionsTab"));
                }
            }
            break;
        }
        case 9:
            if (Elapsed >= 1.8)
            {
                TakeQaShot(TEXT("05-pause-options.png"));
            }
            if (Elapsed >= 2.6)
            {
                bLiveQaClickedFolder = false;
                bLiveQaClickedBack = false;
                HandlePauseTabSelect(4);
                AdvanceTo(10, TEXT("PauseItemsTab"));
            }
            break;
        case 10:
            // Exercise interactive pause row folder click & Back navigation!
            if (Elapsed >= 1.2 && !bLiveQaClickedFolder && CachedPauseRows.Num() > 0)
            {
                // Find first folder row (e.g. Suits or KeyItems or Miscellaneous)
                TSet<FString> Parents;
                for (const FAlbionMenuRow& R : CachedPauseRows)
                {
                    if (!R.Parent.IsEmpty() && !R.Parent.Equals(TEXT("Root"), ESearchCase::IgnoreCase))
                    {
                        Parents.Add(R.Parent.ToLower());
                    }
                }
                for (int32 i = 0; i < CachedPauseRows.Num(); ++i)
                {
                    if (Parents.Contains(CachedPauseRows[i].Name.ToLower()))
                    {
                        bLiveQaClickedFolder = true;
                        HandlePauseRowClicked(i);
                        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Pause folder click test: clicked row[%d] '%s' -> depth=%d"),
                            i, *CachedPauseRows[i].Name, PauseFolderStack.Num());
                        break;
                    }
                }
            }
            if (Elapsed >= 2.0)
            {
                TakeQaShot(TEXT("06-pause-items.png"));
            }
            if (Elapsed >= 2.5 && bLiveQaClickedFolder && !bLiveQaClickedBack)
            {
                bLiveQaClickedBack = true;
                HandlePauseBack();
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Pause Back test: popped folder -> depth=%d"), PauseFolderStack.Num());
            }
            if (Elapsed >= 3.2)
            {
                HandlePauseTabSelect(2);
                AdvanceTo(11, TEXT("PauseMapTab"));
            }
            break;
        case 11:
            if (Elapsed >= 2.2)
            {
                TakeQaShot(TEXT("07-pause-map.png"));
            }
            if (Elapsed >= 3.0)
            {
                AdvanceTo(12, TEXT("LiveQaComplete"));
                FPlatformMisc::RequestExit(false);
            }
            break;
        case 20:
            if (Elapsed >= 1.5)
            {
                TakeQaShot(TEXT("05-save-triggered.png"));
            }
            if (Elapsed >= 4.5)
            {
                Bridge.RefreshSaveState();
                FAlbionSaveState SState;
                Bridge.TryGetSaveState(SState);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] SaveTest complete: status='%s' signedIn=%d count=%d/%d"),
                    *SaveStatusText, SState.bSignedIn ? 1 : 0, SState.Count, SState.Limit);
                AdvanceTo(21, TEXT("SaveTestComplete"));
                FPlatformMisc::RequestExit(false);
            }
            break;
        default:
            break;
    }
}

void AAlbionWorldActor::LiveQaLogState(const FString& Label, float NearRadiusMeters, const FString& Filter)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    FAlbionLevelInfo Lvl;
    const bool bLvl = Bridge.TryGetCurrentLevel(Lvl);
    FAlbionLevelChangeInfo Chg;
    const bool bChg = Bridge.TryGetLevelChange(Chg);
    FAlbionLoadingScreenInfo Load;
    const bool bLoad = Bridge.TryGetLoadingScreen(Load);
    FAlbionHeroVitals V;
    const bool bV = Bridge.TryGetHeroVitals(V);
    FVector Hero = FVector::ZeroVector;
    const bool bHeroPos = TryGetHeroWorldPosGuest(Hero);
    uint32 PScr = 999, PMod = 0, PMode = 0, PTab = 0, IGScr = 0, IGCur = 0;
    const bool bP = Bridge.IsInGame() && Bridge.TryGetPauseState(PScr, PMod, PMode, PTab);
    const bool bIG = Bridge.IsInGame() && Bridge.TryGetInGameScreen(IGScr, IGCur);
    int32 UnposedRigs = 0, UnposedNear = 0;
    for (const TPair<uint32, FAlbionEntityRigData>& RigPair : EntityRigs)
    {
        if (RigPair.Value.bHasSkinned && !RigPair.Value.bAppliedPoseOnce)
        {
            ++UnposedRigs;
            const FAlbionEntityTransformCache* Tf = EntityLastTransforms.Find(RigPair.Key);
            if (Tf && Tf->bValid && FVector::DistSquared(Tf->Pos, LastValidCameraPos) <= FMath::Square(3800.0)) ++UnposedNear;
        }
    }
    UE_LOG(LogAlbionHost, Display,
        TEXT("[LiveQA][State] '%s' | inGame=%d worldActive=%d worldReady=%d | lvl=%s/%s/%s(ok=%d) change(ok=%d world=%s level=%s ent=%s state=%u travel=%u full=%d) loading(ok=%d mgr=%u scr=%u fade=%.2f req=%d done=%d) | hero=0x%X gold=%d hp=%.1f/%.1f inv=%d cantDie=%d pos=(%.2f,%.2f,%.2f,ok=%d) | pause=%d(scr=%u mod=%u mode=%u tab=%u optPage=%d) ig=%d(%u cur=%u) | ents=%d rendered=%d skinned=%d | camSnap=(maxDeg=%.1f maxJumpCm=%.1f cuts=%d) heroBlendFrames=%d npcBlendFrames=%d attachBlendFrames=%d attach=%d dog=0x%X rigMapFail=%d unposedRigs=%d/%d (near38m=%d) fadeSwaps=%d staticFades=%d | hud=(fade=%d topBox=%d sprites=%d/%d reticule=%d(prog=%.2f mode=%u aim=0x%X) expr=%d(run=%d pip=%.2f band=%d) dispBox=0x%X(kind=%d) preview=0x%X bgfQuads=%d bgfScr=%d bgfTop=%d bgfFill=%d bgfWhl=%d bgfTxt=%d bgfClip=%d told=%llu/%llu/%d fonts=%d) | video=%d"),
        *Label, Bridge.IsInGame() ? 1 : 0, Bridge.WorldIsActive() ? 1 : 0, Bridge.WorldIsReady() ? 1 : 0,
        *Lvl.World, *Lvl.Level, *Lvl.Entrance, bLvl ? 1 : 0,
        bChg ? 1 : 0, *Chg.World, *Chg.Level, *Chg.Entrance, Chg.State, Chg.TravelType, Chg.bFullLoad ? 1 : 0,
        bLoad ? 1 : 0, Load.Manager, Load.Screen, Load.Fade, Load.bRequested ? 1 : 0, Load.bDone ? 1 : 0,
        V.Hero, V.Gold, V.Health, V.MaxHealth, V.bInvulnerable ? 1 : 0, V.bCantDie ? 1 : 0, Hero.X, Hero.Y, Hero.Z, bHeroPos ? 1 : 0,
        bP ? 1 : 0, PScr, PMod, PMode, PTab, ActiveOptionsPage, bIG ? 1 : 0, IGScr, IGCur,
        ScratchEntities.Num(), (EntityComponents.Num() + StaticEntityInstances.Num()), ActiveSkinnedRigs,
        LiveQaMaxCamAngSnapDeg, LiveQaMaxCamPosJumpCm, LiveQaCameraCutCount, LiveQaInterpolatedHeroFrames, LiveQaInterpolatedNpcFrames,
        LiveQaAttachedBlendFrames, AttachParentByChild.Num(), LastCompanionDogAddress, RigMapFailures, UnposedRigs, EntityRigs.Num(), UnposedNear, EntityFadeSwaps, StaticFadeStarts,
        bLastScreenFadeCovering ? 1 : 0, bLastTopBoxPresent ? 1 : 0, LastProjectedWorldMarkerCount, LastRawWorldSpriteCount,
        bLastReticuleActive ? 1 : 0, LastReticuleProgress, LastReticuleMode, LastReticuleAimObj,
        bLastExpressionMeterUp ? 1 : 0, bLastExpressionPipRunning ? 1 : 0, LastExpressionPipPos, LastExpressionBand,
        LastDisplayBoxAddr, ActiveDisplayBoxKind, bItemPreviewActive ? ActiveItemPreviewModelHash : 0u,
        LastBgfHudQuadCount, LastBgfScreenQuadCount,
        LastBgfHudReport.bDrewTopBox ? 1 : 0, LastBgfHudReport.bDrewExpressionFill ? 1 : 0,
        LastBgfHudReport.bDrewWheel ? 1 : 0, LastBgfHudReport.TextQuads, LastBgfHudReport.ClippedQuads,
        BgfToldStore.GetTotalStatements(), BgfToldStore.GetTotalTexts(), BgfToldStore.GetTrackedPresentationCount(),
        FontLibrary.GetLoadedBucketCount(),
        VideoPlayer.IsPlaying() ? 1 : 0);
    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][GuestProgress] '%s' %s"), *Label, *Bridge.DescribeGuestProgress());

    if (NearRadiusMeters > 0.0f && bHeroPos)
    {
        TArray<TPair<float, int32>> Near;
        for (int32 i = 0; i < ScratchEntities.Num(); ++i)
        {
            const FAlbionGuestEntity& E = ScratchEntities[i];
            if (E.Address == V.Hero) continue;
            const float D = FVector::Dist(E.Position, Hero);
            if (D > NearRadiusMeters) continue;
            if (!Filter.IsEmpty())
            {
                FString FPath;
                if (!BnkFs.IsValid() || !BnkFs->ResolveHash(E.ModelHash, FPath) || !FPath.Contains(Filter, ESearchCase::IgnoreCase)) continue;
            }
            Near.Add(TPair<float, int32>(D, i));
        }
        Near.Sort([](const TPair<float, int32>& A, const TPair<float, int32>& B) { return A.Key < B.Key; });
        const int32 MaxLines = FMath::Min(Near.Num(), Filter.IsEmpty() ? 14 : 60);
        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Near] %d entities within %.1f m (showing %d)"), Near.Num(), NearRadiusMeters, MaxLines);
        for (int32 n = 0; n < MaxLines; ++n)
        {
            const FAlbionGuestEntity& E = ScratchEntities[Near[n].Value];
            FString Path;
            if (BnkFs.IsValid()) BnkFs->ResolveHash(E.ModelHash, Path);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Near]  %.2f m addr=0x%X model=0x%08X '%s' flags=0x%X drawable=%d pos=(%.2f,%.2f,%.2f)"),
                Near[n].Key, E.Address, E.ModelHash, *Path, E.Flags, E.IsDrawable() ? 1 : 0, E.Position.X, E.Position.Y, E.Position.Z);
        }
    }
}

void AAlbionWorldActor::PumpModEvents()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionModEvents);
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp()) return;

    const double Now = FPlatformTime::Seconds();
    if (!bModEventMaskArmed)
    {
        bModEventMaskArmed = true;
        if (Bridge.HasModCommandChannel())
        {
            Bridge.SetModEventMaskAll();
            if (bLiveQaMode)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Mod] command channel present=%d; event mask armed"), Bridge.HasModCommandChannel() ? 1 : 0);
            }
        }
    }

    static TMap<int32, int32> EventCounts;
    static double NextSummary = 0.0;

    TArray<TPair<int32, FString>> Events;
    Bridge.DrainModEvents(Events);
    for (const TPair<int32, FString>& E : Events)
    {
        if ((E.Key == 24 && E.Value.Contains(TEXT("from_save=true"))) ||
            (E.Key == 36 && E.Value.Contains(TEXT("completed=true")) &&
                (E.Value.Contains(TEXT("quest='QC085_MonksQuest2'")) || E.Value.Contains(TEXT("quest='QO160_CemeterySummoning'")))))
        {
            NextHeldRewardCheckAt = Now + 2.0;
            RemainingHeldRewardChecks = 5;
        }

        if (WillHotkeyPhase == EWillHotkeyPhase::Lending && E.Key == 1002 &&
            E.Value.StartsWith(TEXT("op='press',player=1,button='B',held=1")))
        {
            bWillHotkeyLent = true;
        }
        if (WillHotkeyPhase == EWillHotkeyPhase::Releasing && E.Key == 18 && E.Value.Contains(TEXT(",player=1,")))
        {
            bWillHotkeyLaunched = true;
        }
        if (E.Key == 1002)
        {
            const int32 SgIdx = E.Value.Find(TEXT("title='NAVSG "));
            if (SgIdx != INDEX_NONE)
            {
                const FString Rest = E.Value.Mid(SgIdx + 13);
                TArray<FString> Parts;
                Rest.Left(Rest.Find(TEXT("'"))).ParseIntoArray(Parts, TEXT(","));
                if (Parts.Num() == 3)
                {
                    LiveQaNavSubgoal = FVector(FCString::Atod(*Parts[0]), FCString::Atod(*Parts[1]), FCString::Atod(*Parts[2]));
                    LiveQaNavSubgoalAt = Now;
                }
            }
            const int32 GoalIdx = E.Value.Find(TEXT("title='NAVGOAL "));
            if (GoalIdx != INDEX_NONE)
            {
                const FString Rest = E.Value.Mid(GoalIdx + 15);
                TArray<FString> Parts;
                Rest.Left(Rest.Find(TEXT("'"))).ParseIntoArray(Parts, TEXT(","));
                if (Parts.Num() == 3)
                {
                    LiveQaNavGoal = FVector(FCString::Atod(*Parts[0]), FCString::Atod(*Parts[1]), FCString::Atod(*Parts[2]));
                    LiveQaNavGoalAt = Now;
                }
            }
        }
        if (ModHost.IsValid() && (E.Key == 1002 || E.Key == 1003))
        {
            ModHost->HandleGuestModEvent(E.Key, E.Value, Now);
        }
        if (E.Key == 1006)
        {
            TMap<FString, FString> Fields;
            FAlbionModHost::ParseBusFields(E.Value, Fields);
            auto U32 = [&Fields](const TCHAR* Key)
            {
                return static_cast<uint32>(FCString::Strtoui64(*Fields.FindRef(Key), nullptr, 0));
            };
            ReceivedItemCard = {};
            if (U32(TEXT("up")) != 0u)
            {
                ReceivedItemCard.bUp = true;
                ReceivedItemCard.bFront = U32(TEXT("front")) != 0u;
                ReceivedItemCard.bUsable = U32(TEXT("usable")) != 0u;
                ReceivedItemCard.Record = U32(TEXT("record"));
                ReceivedItemCard.Model = U32(TEXT("model"));
                ReceivedItemCard.Icon = U32(TEXT("icon"));
            }
        }

        // Keep host wheel/expression timing synced with authoritative guest events (kind=107 wheel open/close,
        // kind=41 expression performed, kind=46 dog trick).
        if (E.Key == 107 && E.Value.Contains(TEXT("player=1"), ESearchCase::IgnoreCase))
        {
            if (E.Value.Contains(TEXT("open=false"), ESearchCase::IgnoreCase))
            {
                bGuestWheelOpen = false;
                LastWheelOrExpressionSec = Now;
            }
            else if (E.Value.Contains(TEXT("open=true"), ESearchCase::IgnoreCase))
            {
                bGuestWheelOpen = true;
            }
        }
        else if ((E.Key == 41 && E.Value.Contains(TEXT("player=1"), ESearchCase::IgnoreCase)) || E.Key == 46)
        {
            LastWheelOrExpressionSec = Now;
        }

        if (bLiveQaMode)
        {
            int32& Count = EventCounts.FindOrAdd(E.Key);
            ++Count;
            if (Count <= 25 || E.Key == 1000 || E.Key == 1002 || E.Key == 1003)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][ModEvent] kind=%d %s"), E.Key, *E.Value.Left(600));
            }
        }
    }

    TArray<FString> Errors;
    Bridge.DrainModErrors(Errors);
    for (const FString& Er : Errors)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Mods][Error] %s"), *Er.Left(600));
    }

    if (ModHost.IsValid())
    {
        FString OpenMenuName;
        if (ModHost->ConsumePendingOpenMenu(OpenMenuName))
        {
            bCheatMenuOpen = true;
            CheatMenuStack.Reset();
            CheatMenuStack.Add(OpenMenuName);
            HighlightedCheatRowIdx = -1;
            UE_LOG(LogAlbionHost, Display, TEXT("[CheatMenu] Opened mod-requested menu '%s'"), *OpenMenuName);
        }
    }

    if (bLiveQaMode && Now >= NextSummary && EventCounts.Num() > 0)
    {
        NextSummary = Now + 10.0;
        FString Sum;
        for (const TPair<int32, int32>& KV : EventCounts) Sum += FString::Printf(TEXT("%d:%d "), KV.Key, KV.Value);
        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][ModEvent] counts by kind: %s"), *Sum);
    }
}

void AAlbionWorldActor::TickHeldQuestRewardCleanup(double Now)
{
    if (RemainingHeldRewardChecks == 0 || Now < NextHeldRewardCheckAt || IsRegionCovered() || VideoPlayer.IsPlaying()) return;

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    uint32 Screen = 0, Modal = 0, Mode = 0, Tab = 0;
    if (!Bridge.HasModCommandChannel() || !Bridge.WorldIsReady() ||
        !Bridge.TryGetPauseState(Screen, Modal, Mode, Tab) || Screen != 31u || Modal != 0u) return;

    // Verified quest epilogues can leave an action-spawned trophy in the weapon hand.
    // The inventory reward is a separate object. Clear only the idle presentation copy.
    static const TCHAR* Cleanup = TEXT(
        "run_lua local h=GetPlayerHero();local p=Refii.player_hero(1);"
        "if not h or not p or Player.IsCutsceneInEffect(h) or Refii.current_action(p) then return end;"
        "local slot=DummyObjects.HAND_RIGHT;local held=Carrying.GetEntityInSlot(h,slot);"
        "if not held or not held:IsAlive() or held:GetName()~='ActionSpawnedEntity' then return end;"
        "local decimalUid=tostring(held):match('UID = (%d+)');if not decimalUid then return end;"
        // Convert the displayed UID to the bridge's hex form without the guest's 32-bit hex conversion.
        "local words={0,0,0,0};"
        "for digit=1,#decimalUid do local carry=decimalUid:byte(digit)-48;"
        "for word=4,1,-1 do local value=words[word]*10+carry;"
        "words[word]=value%65536;carry=math.floor(value/65536) end;"
        "if carry>0 then return end end;"
        "local heldUid=string.format('0x%04x%04x%04x%04x',unpack(words));"
        "local x,y,z=Refii.position(p);if not x then return end;"
        "for _,e in ipairs(Refii.near(x,y,z,3,false) or {}) do "
        "if Refii.uid(e)==heldUid then "
        "local definition=Refii.definition(e);"
        "local quest=({['0x160904a6']='QC085_MonksQuest2',['0xf7b02e56']='QO160_CemeterySummoning'})[definition];"
        "if quest and QuestTracker.IsCompleted(h,quest) and Refii.item_count(p,definition)>0 then "
        "Carrying.RemoveEntityFromSlot(h,slot) end;return end end");
    if (Bridge.PostModCommand(Cleanup))
    {
        --RemainingHeldRewardChecks;
    }
    NextHeldRewardCheckAt = Now + 2.0;
}

void AAlbionWorldActor::PumpGuiNativeCalls()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionGuiEvents);
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp()) return;

    TArray<FAlbionGuiNativeCall> Calls;
    if (Bridge.TakeGuiNativeCalls(Calls) == 0u) return;

    auto ParseHexU32 = [](const FString& S) -> uint32
    {
        FString Clean = S;
        Clean.RemoveFromStart(TEXT("0x"), ESearchCase::IgnoreCase);
        return static_cast<uint32>(FCString::Strtoui64(*Clean, nullptr, 16));
    };
    auto ParseU32Auto = [](const FString& S) -> uint32
    {
        FString Clean = S.TrimStartAndEnd();
        if (Clean.StartsWith(TEXT("0x"), ESearchCase::IgnoreCase))
        {
            return static_cast<uint32>(FCString::Strtoui64(*Clean.Mid(2), nullptr, 16));
        }
        bool bHasHexAlpha = false;
        for (TCHAR Ch : Clean)
        {
            if ((Ch >= TEXT('a') && Ch <= TEXT('f')) || (Ch >= TEXT('A') && Ch <= TEXT('F')))
            {
                bHasHexAlpha = true;
                break;
            }
        }
        return static_cast<uint32>(FCString::Strtoui64(*Clean, nullptr, bHasHexAlpha ? 16 : 10));
    };

    for (const FAlbionGuiNativeCall& C : Calls)
    {
        if (C.Name.Equals(TEXT("@Reticule"), ESearchCase::CaseSensitive) && C.Args.Num() >= 2)
        {
            const int32 Slot = (C.Args[0] == TEXT("1")) ? 1 : 0;
            const uint32 AimAddr = ParseHexU32(C.Args[1]);
            TrackedReticuleObject[Slot] = AimAddr;
            if (bLiveQaMode)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] @Reticule player=%d aim=0x%08X arg2='%s'"),
                    Slot, AimAddr, C.Args.IsValidIndex(2) ? *C.Args[2] : TEXT(""));
            }
        }
        else if (C.Name.Equals(TEXT("SetMeterRatioOverTime"), ESearchCase::CaseSensitive) && C.Args.Num() >= 2)
        {
            const float ValPct = FCString::Atof(*C.Args[1]) * 100.0f;
            if (FMath::IsFinite(ValPct))
            {
                GuiMeterValues.Add(C.Args[0], ValPct);
                if (bLiveQaMode && C.Args[0].Contains(TEXT("Expression")))
                {
                    UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] MeterRatio '%s' = %.1f%%"), *C.Args[0], ValPct);
                }
            }
        }
        else if (C.Name.Equals(TEXT("SetMeterPercentOverTime"), ESearchCase::CaseSensitive) && C.Args.Num() >= 2)
        {
            const float ValPct = FCString::Atof(*C.Args[1]);
            if (FMath::IsFinite(ValPct))
            {
                GuiMeterValues.Add(C.Args[0], ValPct);
                if (bLiveQaMode && C.Args[0].Contains(TEXT("Expression")))
                {
                    UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] MeterPercent '%s' = %.1f%%"), *C.Args[0], ValPct);
                }
            }
        }
        else if (C.Name.Equals(TEXT("@Gui.Meter"), ESearchCase::CaseSensitive) && C.Args.Num() >= 4)
        {
            const int32 Reg = FCString::Atoi(*C.Args[0]);
            if (Reg == 1)
            {
                const uint32 Hash = ParseU32Auto(C.Args[1]);
                const float Val = FCString::Atof(*C.Args[3]);
                if (Hash != 0u && FMath::IsFinite(Val))
                {
                    RegistryMeterValues.Add(Hash, FMath::Clamp(Val, 0.0f, 100.0f));
                }
            }
        }
        else if (C.Name.Equals(TEXT("@Gui.Slide"), ESearchCase::CaseSensitive) && C.Args.Num() >= 3)
        {
            const uint32 Hash = ParseU32Auto(C.Args[1]);
            const int32 Slide = FCString::Atoi(*C.Args[2]);
            if (Hash != 0u) RegistrySlideValues.Add(Hash, Slide);
        }
        else if (C.Name.Equals(TEXT("@Gui.Image"), ESearchCase::CaseSensitive) && C.Args.Num() >= 2)
        {
            const uint32 Hash = ParseU32Auto(C.Args[0]);
            const uint32 TexH = ParseU32Auto(C.Args[1]);
            if (Hash != 0u) RegistryImageValues.Add(Hash, TexH);
        }
        else if (C.Name.Equals(TEXT("SetGUIText"), ESearchCase::CaseSensitive) && C.Args.Num() >= 2)
        {
            const uint32 Hash = FAlbionModHost::Fnv1Exact(C.Args[0]);
            const FString Res = ModHost.IsValid() ? ModHost->ResolveText(C.Args[1]) : C.Args[1];
            RegistryTextValues.Add(Hash, Res);
        }
        else if (C.Name.Equals(TEXT("SetGoldRewardInEpilogueScreen"), ESearchCase::CaseSensitive) && C.Args.Num() >= 1)
        {
            const int32 GoldAmt = FMath::TruncToInt(FCString::Atof(*C.Args[0]));
            const FString GoldLbl = (GoldAmt == 0)
                ? FString()
                : (ModHost.IsValid() ? ModHost->ResolveText(TEXT("GUI_QUEST_COMPLETION_GOLD")) : TEXT("Gold"));
            RegistryTextValues.Add(FAlbionModHost::Fnv1Exact(TEXT("EpilogueRenown")), GoldLbl);
            RegistryTextValues.Add(FAlbionModHost::Fnv1Exact(TEXT("EpilogueRenownAmt")),
                GoldAmt == 0 ? FString() : FString::FromInt(GoldAmt));
            if (bLiveQaMode)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] SetGoldRewardInEpilogueScreen gold=%d"), GoldAmt);
            }
        }
        else if (C.Name.Equals(TEXT("AddItemRewardToEpilogueScreen"), ESearchCase::CaseSensitive) && C.Args.Num() >= 1)
        {
            ++EpilogueRewardCount;
            const FString ElemName = (EpilogueRewardCount > 1) ? TEXT("EpilogueItem2") : TEXT("EpilogueItem1");
            const uint32 ElemHash = FAlbionModHost::Fnv1Exact(ElemName);
            const FString Res = ModHost.IsValid() ? ModHost->ResolveText(C.Args[0]) : C.Args[0];
            RegistryTextValues.Add(ElemHash, Res);
            RegistrySlideValues.Add(ElemHash, 2);
            if (bLiveQaMode)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] AddItemRewardToEpilogueScreen slot=%s text='%s'"), *ElemName, *Res.Left(120));
            }
        }
        else if (C.Name.Equals(TEXT("@ExpressionWheel.Item"), ESearchCase::CaseSensitive) && C.Args.Num() >= 4)
        {
            FAlbionWheelItemData Item;
            Item.RingPath = C.Args[0];
            Item.Slot = FCString::Atoi(*C.Args[1]);
            Item.Title = C.Args[2];
            Item.TextureHash = ParseHexU32(C.Args[3]);
            if (C.Args.IsValidIndex(4)) Item.Tag = C.Args[4];
            const FString Key = FString::Printf(TEXT("%s#%d"), *Item.RingPath, Item.Slot);
            WheelItemsByKey.Add(Key, Item);
            bGuestWheelSubmenu = Item.RingPath.Contains(TEXT("submenu"), ESearchCase::IgnoreCase);
            if (bLiveQaMode && LoggedWheelItemCount < 48)
            {
                ++LoggedWheelItemCount;
                UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] @ExpressionWheel.Item args=(%s)"),
                    *FString::Join(C.Args, TEXT(" | ")));
            }
        }
        else if (C.Name.Equals(TEXT("@MenuBox.Open"), ESearchCase::CaseSensitive) && C.Args.Num() >= 4)
        {
            StatedMenuBoxAddress = ParseHexU32(C.Args[0]);
            StatedMenuBoxTitle = ModHost.IsValid() ? ModHost->ResolveDisplayText(C.Args[1]) : C.Args[1];
            StatedMenuBoxLabels.Reset();
            for (int32 Index = 4; Index < C.Args.Num(); ++Index)
            {
                FString Label = C.Args[Index];
                if (Label.StartsWith(TEXT("+")) || Label.StartsWith(TEXT("-"))) Label.RightChopInline(1);
                if (ModHost.IsValid()) Label = ModHost->ResolveDisplayText(Label);
                StatedMenuBoxLabels.Add(MoveTemp(Label));
            }
        }
        else if (C.Name.Equals(TEXT("@MenuBox.Close"), ESearchCase::CaseSensitive) &&
                 C.Args.Num() > 0 && ParseHexU32(C.Args[0]) == StatedMenuBoxAddress)
        {
            StatedMenuBoxAddress = 0;
            StatedMenuBoxTitle.Reset();
            StatedMenuBoxLabels.Reset();
        }
        else if (C.Name.Equals(TEXT("@Modal.Open"), ESearchCase::CaseSensitive) && C.Args.Num() >= 3)
        {
            ActiveRouterModalKind = static_cast<uint32>(FCString::Atoi(*C.Args[0]));
            ActiveRouterModalId   = static_cast<uint32>(FCString::Atoi(*C.Args[1]));
            ActiveRouterModalBodyRaw = C.Args[2];
            ActiveRouterModalBody = ModHost.IsValid() ? ModHost->ResolveDisplayText(C.Args[2]) : C.Args[2];
            UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] @Modal.Open kind=%u id=%u text='%s'"),
                ActiveRouterModalKind, ActiveRouterModalId, *ActiveRouterModalBody.Left(220));
        }
        else if (C.Name.Equals(TEXT("@DisplayBox.Open"), ESearchCase::CaseSensitive) && C.Args.Num() >= 4)
        {
            const FString RawBody = C.Args[2];
            ActiveDisplayBoxKind = FCString::Atoi(*C.Args[3]);
            ActiveDisplayBoxTitle = ModHost.IsValid() ? ModHost->ResolveDisplayText(C.Args[1]) : C.Args[1];
            ActiveDisplayBoxBodyRaw = ModHost.IsValid() ? ModHost->ResolveText(RawBody) : RawBody;
            ActiveDisplayBoxBody = ModHost.IsValid() ? ModHost->ResolveDisplayText(RawBody) : RawBody;
            ActiveDisplayBoxFields.Reset();
            DisplayAdjusterDirection = 0;
            for (int32 fi = 4; fi < C.Args.Num(); ++fi)
            {
                ActiveDisplayBoxFields.Add(C.Args[fi]);
            }
            if (bLiveQaMode)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] @DisplayBox.Open addr=%s kind=%d title='%s' body='%s' fields=%d (%s)"),
                    *C.Args[0], ActiveDisplayBoxKind, *ActiveDisplayBoxTitle.Left(120), *ActiveDisplayBoxBody.Left(200),
                    ActiveDisplayBoxFields.Num(), *FString::Join(ActiveDisplayBoxFields, TEXT(" | ")).Left(260));
            }
        }
        else if (C.Name.Equals(TEXT("@Adjuster.Render"), ESearchCase::CaseSensitive) && C.Args.Num() >= 6)
        {
            if (ActiveDisplayBoxKind == 3 && ActiveDisplayBoxFields.IsValidIndex(5) &&
                ParseHexU32(C.Args[0]) == ParseHexU32(ActiveDisplayBoxFields[5]))
            {
                for (int32 Index = 0; Index < 5; ++Index)
                {
                    ActiveDisplayBoxFields[Index] = C.Args[Index + 1];
                }
                if (bLiveQaMode)
                {
                    UE_LOG(LogAlbionHost, Display, TEXT("[HUD][Adjuster] value=%s min=%s max=%s"),
                        *C.Args[1], *C.Args[2], *C.Args[3]);
                }
            }
        }
        else if (C.Name.Equals(TEXT("@MessageBox.Open"), ESearchCase::CaseSensitive) && C.Args.Num() >= 3)
        {
            // Some guest message boxes serialize Babel hashes as signed decimal strings.
            auto ResolveSignedTextHash = [this](const FString& Text) -> FString
            {
                if (!ModHost.IsValid() || !Text.StartsWith(TEXT("-"))) return Text;

                const TCHAR* Digits = *Text + 1;
                if (*Digits < TEXT('0') || *Digits > TEXT('9')) return Text;
                TCHAR* End = nullptr;
                const uint64 Magnitude = FCString::Strtoui64(Digits, &End, 10);
                if (*End != TEXT('\0') || Magnitude == 0 || Magnitude > 0x80000000ull) return Text;

                const FString Resolved = ModHost->ResolveBabelHashRaw(0u - static_cast<uint32>(Magnitude));
                return Resolved.IsEmpty() ? Text : Resolved;
            };
            // The opener supplies a queue identity here. Numeric identities are not visible titles.
            const FString& Identity = C.Args[1];
            const FString RawBody = ResolveSignedTextHash(C.Args[2]);
            ActiveDisplayBoxKind = 0;
            ActiveDisplayBoxTitle = Identity.IsNumeric() ? FString() :
                (ModHost.IsValid() ? ModHost->ResolveDisplayText(Identity) : Identity);
            ActiveDisplayBoxBodyRaw = ModHost.IsValid() ? ModHost->ResolveText(RawBody) : RawBody;
            ActiveDisplayBoxBody = ModHost.IsValid() ? ModHost->ResolveDisplayText(RawBody) : RawBody;
            ActiveDisplayBoxFields.Reset();
            if (bLiveQaMode)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] @MessageBox.Open addr=%s identity='%s' title='%s' body='%s'"),
                    *C.Args[0], *Identity.Left(120), *ActiveDisplayBoxTitle.Left(120), *ActiveDisplayBoxBody.Left(200));
            }
        }
        else if (C.Name.Equals(TEXT("@PauseMap.Key"), ESearchCase::CaseSensitive) && C.Args.Num() >= 6)
        {
            // Engine_UiPauseMapKey.cs: presentation (hex), row (1-based), label path, image path, text, hash (hex), tag
            const uint32 PresAddr = ParseHexU32(C.Args[0]);
            const int32 Row = FCString::Atoi(*C.Args[1]);
            const FString& LabelPath = C.Args[2];
            const FString& ImagePath = C.Args[3];
            const FString& LabelText = C.Args[4];
            const uint32 IconHash = ParseHexU32(C.Args[5]);
            if (PresAddr != 0u && Row >= 1 && !LabelPath.IsEmpty() && !ImagePath.IsEmpty())
            {
                if (PresAddr != PauseMapKeyPresentation || Row == 1)
                {
                    PauseMapKeyPresentation = PresAddr;
                    PauseMapKeyRowCount = 0;
                    PauseMapKeyTexts.Reset();
                    PauseMapKeyTextures.Reset();
                }
                PauseMapKeyRowCount = FMath::Max(PauseMapKeyRowCount, Row);
                PauseMapKeyTexts.Add(LabelPath, LabelText);
                PauseMapKeyTextures.Add(ImagePath, IconHash);
            }
        }
        else if (C.Name.Equals(TEXT("@DisplayBox.Close"), ESearchCase::CaseSensitive) ||
                 C.Name.Equals(TEXT("@MessageBox.Close"), ESearchCase::CaseSensitive))
        {
            ActiveDisplayBoxKind = -1;
            ActiveDisplayBoxTitle.Reset();
            ActiveDisplayBoxBodyRaw.Reset();
            ActiveDisplayBoxBody.Reset();
            ActiveDisplayBoxFields.Reset();
        }
        else if (bLiveQaMode && (C.Name.Contains(TEXT("WorldIcon")) || C.Name.Contains(TEXT("Expression"))))
        {
            // QA diagnostics only: characterise pooled world-icon fills and expression natives (bounded).
            static int32 LoggedIconNatives = 0;
            if (LoggedIconNatives < 80)
            {
                ++LoggedIconNatives;
                UE_LOG(LogAlbionHost, Display, TEXT("[HUD][GuiNative] %s args=(%s)"),
                    *C.Name, *FString::Join(C.Args, TEXT(" | ")).Left(240));
            }
        }
        else if ((C.Name.Equals(TEXT("DisplayMessageBox"), ESearchCase::CaseSensitive) ||
                  C.Name.Equals(TEXT("DisplayInfoBox"), ESearchCase::CaseSensitive)) && C.Args.Num() >= 1)
        {
            const FString Resolved = ModHost.IsValid() ? ModHost->ResolveDisplayText(C.Args[0]) : C.Args[0];
            if (!Resolved.IsEmpty())
            {
                ActiveDisplayBoxBody = Resolved;
            }
        }
    }
}

void AAlbionWorldActor::TickPendingOptionsAdjust(double Now)
{
    if (PendingOptionsPage < 0 || PendingOptionsSteps == 0)
    {
        return;
    }

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp() || !Bridge.IsInGame() || Now > PendingOptionsDeadline)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[Options] Pending adjust timed out/cancelled (page=%d row=%d rem=%d)"),
            PendingOptionsPage, PendingOptionsRow, PendingOptionsSteps);
        PendingOptionsPage = -1;
        PendingOptionsSteps = 0;
        bPendingOptionsOpenedPage = false;
        return;
    }

    if (Now < NextOptionsStepAt)
    {
        return;
    }

    uint32 PScr = 999, PMod = 0, PMode = 0, PTab = 0;
    const bool bHavePause = Bridge.TryGetPauseState(PScr, PMod, PMode, PTab);
    if (!bHavePause || PScr != 18u)
    {
        PendingOptionsPage = -1;
        PendingOptionsSteps = 0;
        bPendingOptionsOpenedPage = false;
        return;
    }

    static const TCHAR* PageRowNames[4]  = { TEXT("Game"), TEXT("Controls"), TEXT("Video"), TEXT("Audio") };
    static const TCHAR* PageRowLabels[4] = {
        TEXT("GUI_SCREEN_OPTIONS_GAME"),
        TEXT("GUI_SCREEN_OPTIONS_CONTROLS"),
        TEXT("GUI_SCREEN_OPTIONS_VIDEO"),
        TEXT("GUI_SCREEN_OPTIONS_AUDIO")
    };
    static const int32  PageEventTypes[4] = { 70, 71, 72, 73 };

    // 1. Ensure the exact target guest Options subpage (0=Game, 1=Controls, 2=Video, 3=Audio) is explicitly entered
    if (bExplicitOptionsPageOpen && ActiveOptionsPage != PendingOptionsPage)
    {
        // Close currently open Options subpage first (Revert/Back)
        Bridge.ScreenAction(37u);
        bExplicitOptionsPageOpen = false;
        ActiveOptionsPage = -1;
        bPendingOptionsOpenedPage = false;
        NextOptionsStepAt = Now + 0.50;
        UE_LOG(LogAlbionHost, Display, TEXT("[Options] Closing current options page before opening page %d"), PendingOptionsPage);
        return;
    }

    if (!bExplicitOptionsPageOpen)
    {
        // Screen 18 (Options) has CommitsByHighlight = true: state the highlighted row
        // (EventType 70..73) and press Select (ScreenAction(36)) to open the guest subpage.
        const int32 P = FMath::Clamp(PendingOptionsPage, 0, 3);
        const TCHAR* WantName = PageRowNames[P];
        const TCHAR* WantLabel = PageRowLabels[P];
        const int32 EvType = PageEventTypes[P];
        Bridge.SetHighlightedRow(18u, EvType, 0, WantName, WantLabel);
        const uint32 Q = Bridge.ScreenAction(36u);
        ActiveOptionsPage = P;
        bExplicitOptionsPageOpen = true;
        bPendingOptionsOpenedPage = true;
        OptionsPageOpenedAt = Now;
        // Wait >0.55s (Engine_UiScreenLevel.OpenQuiet) to clear guest widget entry timer (sub_829907F0)
        NextOptionsStepAt = Now + 0.70;
        UE_LOG(LogAlbionHost, Display, TEXT("[Options] Entered guest Options page '%s' (idx=%d, SetHighlightedRow+ScreenAction(36) type=%d q=%u)"), WantName, P, EvType, Q);
        return;
    }

    FAlbionOptionsPageState Page;
    const bool bGotPage = Bridge.TryGetOptionsPage(static_cast<uint32>(PendingOptionsPage), Page);
    if (!bGotPage || Page.Cursor < 0)
    {
        NextOptionsStepAt = Now + 0.15;
        return;
    }

    // 2. Move cursor to PendingOptionsRow using Up(28)/Down(29) + Release(32/33)
    if (Page.Cursor < PendingOptionsRow)
    {
        Bridge.ScreenAction(29u);
        Bridge.ScreenAction(33u);
        NextOptionsStepAt = Now + 0.16;
        return;
    }
    if (Page.Cursor > PendingOptionsRow)
    {
        Bridge.ScreenAction(28u);
        Bridge.ScreenAction(32u);
        NextOptionsStepAt = Now + 0.16;
        return;
    }

    // 3. Step value Left(30)/Right(31) + Release(34/35)
    if (PendingOptionsSteps > 0)
    {
        Bridge.ScreenAction(31u);
        Bridge.ScreenAction(35u);
        --PendingOptionsSteps;
    }
    else if (PendingOptionsSteps < 0)
    {
        Bridge.ScreenAction(30u);
        Bridge.ScreenAction(34u);
        ++PendingOptionsSteps;
    }
    NextOptionsStepAt = Now + 0.16;
    if (PendingOptionsSteps == 0)
    {
        UE_LOG(LogAlbionHost, Display, TEXT("[Options] Completed queued adjust on page=%d row=%d (prevVal=%.3f prevIdx=%d)"),
            PendingOptionsPage, PendingOptionsRow,
            Page.Values.IsValidIndex(PendingOptionsRow) ? Page.Values[PendingOptionsRow] : -1.0f,
            Page.Indices.IsValidIndex(PendingOptionsRow) ? Page.Indices[PendingOptionsRow] : -1);
        PendingOptionsPage = -1;
        bPendingOptionsOpenedPage = false;
    }
}

void AAlbionWorldActor::StopLiveQaRecording()
{
    if (!LiveQaVideoCaptureHandle.IsValid()) return;

    UGameViewportClient::OnScreenshotCaptured().Remove(LiveQaVideoCaptureHandle);
    LiveQaVideoCaptureHandle.Reset();
    auto& Queue = FModuleManager::GetModuleChecked<IImageWriteQueueModule>("ImageWriteQueue").GetWriteQueue();
    Queue.CreateFence().Wait();
    const FString Manifest = FPaths::Combine(LiveQaOutputDir, TEXT("Replay"), TEXT("frames.csv"));
    FFileHelper::SaveStringToFile(LiveQaVideoTiming, *Manifest);
    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Replay] %d frames in %.2fs"), LiveQaVideoFrame,
        FPlatformTime::Seconds() - LiveQaRecordingStart);
    LiveQaRecordingStart = 0.0;
}

void AAlbionWorldActor::TickLiveQaScript(float DeltaTime, uint32& InOutButtons, int32& InOutLX, int32& InOutLY, int32& InOutRX, int32& InOutRY)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    const double Now = FPlatformTime::Seconds();
    if (LiveQaRecordingStart > 0.0 && Now >= LiveQaNextVideoFrame &&
        !FScreenshotRequest::IsScreenshotRequested())
    {
        FScreenshotRequest::RequestScreenshot(FPaths::Combine(LiveQaOutputDir, TEXT("Replay"), TEXT("capture.png")), true, false);
        LiveQaNextVideoFrame = FMath::Max(LiveQaNextVideoFrame + 1.0 / 60.0, Now);
    }
    LiveQaForceLT = 0;
    LiveQaForceRT = 0;

    auto NextCmd = [&]() { ++LiveQaPc; bLiveQaCmdActive = false; };
    auto ParseButtons = [](const FString& S) -> uint32
    {
        uint32 M = 0;
        TArray<FString> Parts;
        S.ParseIntoArray(Parts, TEXT("+"));
        for (const FString& P : Parts)
        {
            if (P == TEXT("A")) M |= AlbionXInput::ButtonA;
            else if (P == TEXT("B")) M |= AlbionXInput::ButtonB;
            else if (P == TEXT("X")) M |= AlbionXInput::ButtonX;
            else if (P == TEXT("Y")) M |= AlbionXInput::ButtonY;
            else if (P == TEXT("START")) M |= AlbionXInput::Start;
            else if (P == TEXT("BACK")) M |= AlbionXInput::Back;
            else if (P == TEXT("LB")) M |= AlbionXInput::LeftShoulder;
            else if (P == TEXT("RB")) M |= AlbionXInput::RightShoulder;
            else if (P == TEXT("LS")) M |= AlbionXInput::LeftThumb;
            else if (P == TEXT("RS")) M |= AlbionXInput::RightThumb;
            else if (P == TEXT("UP")) M |= AlbionXInput::DpadUp;
            else if (P == TEXT("DOWN")) M |= AlbionXInput::DpadDown;
            else if (P == TEXT("LEFT")) M |= AlbionXInput::DpadLeft;
            else if (P == TEXT("RIGHT")) M |= AlbionXInput::DpadRight;
        }
        return M;
    };

    // Mod events are now drained every tick in PumpModEvents().

    if (bLiveQaSkipMovies && VideoPlayer.IsPlaying())
    {
        HandleSkipVideo();
    }

    while (LiveQaScript.IsValidIndex(LiveQaPc))
    {
        FString Line = LiveQaScript[LiveQaPc].TrimStartAndEnd();
        if (Line.IsEmpty() || Line.StartsWith(TEXT("#")))
        {
            ++LiveQaPc;
            continue;
        }
        // "ifpaused <command>" / "ifunpaused <command>": run the command only when the pause
        // menu is (or is not) open. Evaluated once when the line starts, so a Start press
        // that changes the state mid-command does not re-evaluate it.
        {
            const bool bIfPaused = Line.StartsWith(TEXT("ifpaused "), ESearchCase::IgnoreCase);
            const bool bIfUnpaused = Line.StartsWith(TEXT("ifunpaused "), ESearchCase::IgnoreCase);
            if (bIfPaused || bIfUnpaused)
            {
                if (LiveQaCondPc != LiveQaPc)
                {
                    FAlbionHostBridge& CondBridge = FAlbionHostBridge::Get();
                    uint32 PScr = 0, PMod = 0, PMode = 0, PTab = 0;
                    bool bHave = CondBridge.TryGetPauseState(PScr, PMod, PMode, PTab);
                    FAlbionInGameScreens IgCond;
                    const uint32 IgScr = CondBridge.TryGetInGameScreens(IgCond) ? IgCond.ActiveScreenId : 31u;
                    if ((!bHave || PScr == 31u) && (IgScr == 12u || IgScr == 11u || IgScr == 8u))
                    {
                        bHave = true;
                        PScr = IgScr;
                    }
                    const bool bPausedNow = bHave && PScr != 31u;
                    LiveQaCondPc = LiveQaPc;
                    bLiveQaCondResult = bIfPaused ? bPausedNow : !bPausedNow;
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Script] #%d: %s -> paused=%d run=%d"),
                        LiveQaPc, *Line, bPausedNow ? 1 : 0, bLiveQaCondResult ? 1 : 0);
                }
                if (!bLiveQaCondResult)
                {
                    LiveQaCondPc = -1;
                    ++LiveQaPc;
                    bLiveQaCmdActive = false;
                    continue;
                }
                Line = Line.Mid(bIfPaused ? 9 : 11).TrimStartAndEnd();
            }
        }
        // "ifzabove <z> <command>" / "ifzbelow <z> <command>": run the command only when the
        // Hero's guest Z is above (or below) the threshold when the line starts. Lets retry
        // ladders stop after a vault or drop has landed. No Hero position means skip.
        {
            const bool bIfZAbove = Line.StartsWith(TEXT("ifzabove "), ESearchCase::IgnoreCase);
            const bool bIfZBelow = Line.StartsWith(TEXT("ifzbelow "), ESearchCase::IgnoreCase);
            if (bIfZAbove || bIfZBelow)
            {
                FString Rest = Line.Mid(9).TrimStartAndEnd();
                FString ZText;
                if (!Rest.Split(TEXT(" "), &ZText, &Rest))
                {
                    ZText = Rest;
                    Rest.Reset();
                }
                Rest = Rest.TrimStartAndEnd();
                if (LiveQaCondPc != LiveQaPc)
                {
                    const double Threshold = FCString::Atod(*ZText);
                    FVector CondHero;
                    const bool bHaveHero = TryGetHeroWorldPosGuest(CondHero);
                    LiveQaCondPc = LiveQaPc;
                    bLiveQaCondResult = bHaveHero && !Rest.IsEmpty()
                        && (bIfZAbove ? CondHero.Z > Threshold : CondHero.Z < Threshold);
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Script] #%d: %s -> z=%.2f run=%d"),
                        LiveQaPc, *Line, bHaveHero ? CondHero.Z : -1.0, bLiveQaCondResult ? 1 : 0);
                }
                if (!bLiveQaCondResult)
                {
                    LiveQaCondPc = -1;
                    ++LiveQaPc;
                    bLiveQaCmdActive = false;
                    continue;
                }
                Line = Rest;
            }
        }
        TArray<FString> T;
        Line.ParseIntoArrayWS(T);
        const FString Cmd = T[0].ToLower();
        const double Elapsed = Now - LiveQaCmdStart;
        auto Arg = [&](int32 i, const FString& Def) { return T.IsValidIndex(i) ? T[i] : Def; };

        if (!bLiveQaCmdActive)
        {
            bLiveQaCmdActive = true;
            bLiveQaHoldShotDone = false;
            bLiveQaHoldStateDone = false;
            LiveQaCmdStart = Now;
            LiveQaNextStageCheckAt = Now;
            if (Cmd == TEXT("walkto") || Cmd == TEXT("navwalk")) LiveQaWalkLevel = CurrentLevelName;
            if (Cmd == TEXT("navwalk")) { LiveQaNavSubgoalAt = -1.0; LiveQaNavGoalAt = -1.0; LiveQaNavNextQueryAt = 0.0; LiveQaNavLastPlanAt = -100.0; LiveQaNavStaleSince = -1.0; }
            LiveQaJobLastPosition = -1.0f;
            LiveQaJobPressUntil = 0.0;
            LiveQaJobNextLog = 0.0;
            bLiveQaJobStruck = false;
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Script] #%d: %s"), LiveQaPc, *Line);
        }
        const double CmdElapsed = Now - LiveQaCmdStart;
        (void)Elapsed;

        if (Cmd == TEXT("wait"))
        {
            if (CmdElapsed >= FCString::Atod(*Arg(1, TEXT("1")))) { NextCmd(); continue; }
            return;
        }
        if (Cmd == TEXT("movies"))
        {
            const FString Mode = Arg(1, TEXT("")).ToLower();
            if (Mode == TEXT("play") || Mode == TEXT("skip"))
            {
                bLiveQaSkipMovies = Mode == TEXT("skip");
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Automatic movie skipping %s"),
                    bLiveQaSkipMovies ? TEXT("enabled") : TEXT("disabled"));
            }
            else
            {
                UE_LOG(LogAlbionHost, Warning, TEXT("[LiveQA] Expected 'movies play' or 'movies skip'"));
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("awaitstage"))
        {
            // awaitstage <filename.qa> <timeoutSeconds>
            const FString Name = Arg(1, TEXT(""));
            const double Timeout = FMath::Clamp(FCString::Atod(*Arg(2, TEXT("120"))), 1.0, 600.0);
            if (Name != FPaths::GetCleanFilename(Name) || !Name.EndsWith(TEXT(".qa")) || Name.Contains(TEXT(":")))
            {
                UE_LOG(LogAlbionHost, Error, TEXT("[LiveQA][Stage] Expected a .qa filename beside the entry script: '%s'"), *Name);
                FPlatformMisc::RequestExitWithStatus(false, 2);
                return;
            }
            if (CmdElapsed >= Timeout)
            {
                UE_LOG(LogAlbionHost, Error, TEXT("[LiveQA][Stage] Timed out waiting for '%s' after %.1fs"), *Name, Timeout);
                FPlatformMisc::RequestExitWithStatus(false, 2);
                return;
            }
            if (Now < LiveQaNextStageCheckAt) return;
            LiveQaNextStageCheckAt = Now + 0.25;

            const FString Path = FPaths::Combine(FPaths::GetPath(LiveQaScriptPath), Name);
            const int64 Size = IFileManager::Get().FileSize(*Path);
            if (Size <= 0) return;
            if (Size > 64 * 1024)
            {
                UE_LOG(LogAlbionHost, Error, TEXT("[LiveQA][Stage] Stage '%s' exceeds 64 KiB (%lld bytes)"), *Path, Size);
                FPlatformMisc::RequestExitWithStatus(false, 2);
                return;
            }
            // A publisher may still be filling or replacing the file. Keep waiting within the stage deadline.
            TArray<FString> StageLines;
            if (!FFileHelper::LoadFileToStringArray(StageLines, *Path) || StageLines.IsEmpty() ||
                IFileManager::Get().FileSize(*Path) != Size)
            {
                return;
            }
            const int32 NumLines = StageLines.Num();
            NextCmd();
            LiveQaScript.Insert(MoveTemp(StageLines), LiveQaPc);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Stage] Loaded '%s' with %d lines"), *Name, NumLines);
            continue;
        }
        if (Cmd == TEXT("forge"))
        {
            // forge <targetGold> <timeoutSeconds> [leadInPipSteps]
            FAlbionHeroVitals Vitals;
            const int32 TargetGold = FCString::Atoi(*Arg(1, TEXT("20300")));
            const bool bReachedTarget = Bridge.TryGetHeroVitals(Vitals) && Vitals.Gold >= TargetGold;
            // If the green band shrinks below what two adjacent samples can safely
            // cover, bank the existing streak instead of guessing at a strike.
            const bool bStalled = Now - FMath::Max(LiveQaCmdStart, LiveQaJobPressUntil) >= 14.0;
            if (bReachedTarget || bStalled || CmdElapsed >= FCString::Atod(*Arg(2, TEXT("120"))))
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Forge] End gold=%d target=%d stalled=%d"),
                    Vitals.Gold, TargetGold, bStalled ? 1 : 0);
                NextCmd();
                continue;
            }
            if (Now < LiveQaJobPressUntil)
            {
                InOutButtons |= AlbionXInput::ButtonA;
            }
            FAlbionExpressionMeter Meter;
            if (!Bridge.TryGetExpressionMeter(Meter) || Meter.Mode == 0 || !Meter.bPipRunning)
            {
                bLiveQaJobStruck = false;
                LiveQaJobLastPosition = -1.0f;
                return;
            }
            if (Meter.Position == LiveQaJobLastPosition)
            {
                return;
            }
            const float Step = LiveQaJobLastPosition < 0.0f ? 0.0f : Meter.Position - LiveQaJobLastPosition;
            LiveQaJobLastPosition = Meter.Position;
            if (bLiveQaJobStruck || FMath::IsNearlyZero(Step) || FMath::Abs(Step) > 30.0f)
            {
                return;
            }
            static const uint32 PositionHash = FAlbionModHost::Fnv1Exact(TEXT("ExpressionFillPos"));
            static const uint32 SizeHash = FAlbionModHost::Fnv1Exact(TEXT("ExpressionFillSize"));
            const float* Position = RegistryMeterValues.Find(PositionHash);
            const float* Size = RegistryMeterValues.Find(SizeHash);
            if (const float* GuiPosition = GuiMeterValues.Find(TEXT("ExpressionFillPos"))) Position = GuiPosition;
            if (const float* GuiSize = GuiMeterValues.Find(TEXT("ExpressionFillSize"))) Size = GuiSize;
            TArray<TPair<uint32, float>> Meters;
            Bridge.GetHudMeters(Meters);
            for (const auto& Entry : Meters)
            {
                if (Entry.Key == PositionHash) Position = &Entry.Value;
                if (Entry.Key == SizeHash) Size = &Entry.Value;
            }
            if (Now >= LiveQaJobNextLog)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Forge] Meter mode=%d pip=%.2f step=%.2f speed=%.2f center=%.2f size=%.2f"),
                    Meter.Mode, Meter.Position, Step, Meter.Speed, Position ? *Position : -1.0f, Size ? *Size : -1.0f);
                LiveQaJobNextLog = Now + 10.0;
            }
            if (!Position || !Size || *Size <= 0.0f)
            {
                return;
            }
            const float Lead = FCString::Atof(*Arg(3, TEXT("1.0")));
            const float Offset = Meter.Position - *Position;
            const float PredictedOffset = Offset + Lead * Step;
            const float HalfWidth = *Size * 0.5f - 1.0f;
            // The guest can consume the button on this meter sample or the next one.
            if (FMath::Abs(Offset) <= HalfWidth && FMath::Abs(PredictedOffset) <= HalfWidth)
            {
                bLiveQaJobStruck = true;
                LiveQaJobPressUntil = Now + 0.075;
                InOutButtons |= AlbionXInput::ButtonA;
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Forge] Strike gold=%d pip=%.2f step=%.2f center=%.2f size=%.2f"),
                    Vitals.Gold, Meter.Position, Step, *Position, *Size);
            }
            return;
        }
        if (Cmd == TEXT("estatebuy"))
        {
            uint32 Screen = 0, Modal = 0, Mode = 0, Tab = 0;
            FAlbionRealEstateState Estate;
            FAlbionHeroVitals Vitals;
            const bool bEstate = Bridge.TryGetPauseState(Screen, Modal, Mode, Tab) &&
                Screen == 28u && Bridge.TryGetRealEstate(Estate);
            const bool bAffordable = bEstate && !Estate.bOwned && Estate.SalePrice > 0 &&
                Bridge.TryGetHeroVitals(Vitals) && Vitals.Gold - Estate.SalePrice >= 100000;
            if (bAffordable && !bLiveQaHoldShotDone && Modal == 0u)
            {
                const int32 Buy = CachedPauseRows.IndexOfByPredicate([](const FAlbionMenuRow& Row)
                {
                    return Row.EventType == 111;
                });
                if (Buy != INDEX_NONE)
                {
                    bLiveQaHoldShotDone = true;
                    HandlePauseRowClicked(Buy);
                }
            }
            if (bLiveQaHoldShotDone && !bLiveQaHoldStateDone && Screen == 28u && Modal == 30u && Mode == 3u)
            {
                bLiveQaHoldStateDone = true;
                HandleRouterModalAction(bAffordable ? 46u : 47u);
            }
            if (CmdElapsed >= 1.0 || (bLiveQaHoldStateDone && Screen == 31u))
            {
                if ((Screen == 28u || Screen == 22u) && Modal == 0u) HandlePauseBack();
                NextCmd();
                continue;
            }
            return;
        }
        if (Cmd == TEXT("estatequote"))
        {
            FAlbionRealEstateState Estate;
            uint32 Screen = 0, Modal = 0, Mode = 0, Tab = 0;
            if (Bridge.TryGetPauseState(Screen, Modal, Mode, Tab) && Screen == 28u && Bridge.TryGetRealEstate(Estate))
            {
                FAlbionRealEstateGdbDetails Details;
                if (ModHost) ModHost->ResolveRealEstateDetails(Estate.Record, Estate.BonusesRecord, Estate.TitleRecord, Details);
                UE_LOG(LogAlbionHost, Display,
                    TEXT("[LiveQA][EstatePrice] label=%s record=%08X type=%u owned=%d value=%d price=%d name='%s'"),
                    *Arg(1, TEXT("property")), Estate.Record, Estate.TypeMask, Estate.bOwned ? 1 : 0,
                    Estate.Value, Estate.SalePrice, *Details.BuildingName);
                NextCmd();
                continue;
            }
            if (CmdElapsed >= 0.5)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][EstatePrice] label=%s unavailable"), *Arg(1, TEXT("property")));
                NextCmd();
                continue;
            }
            return;
        }
        if (Cmd == TEXT("record"))
        {
            const FString Folder = FPaths::Combine(LiveQaOutputDir, TEXT("Replay"));
            if (Arg(1, TEXT("")) == TEXT("start") && !LiveQaOutputDir.IsEmpty())
            {
                StopLiveQaRecording();
                IFileManager::Get().MakeDirectory(*Folder, true);
                LiveQaRecordingStart = LiveQaNextVideoFrame = Now;
                LiveQaVideoFrame = 0;
                LiveQaVideoTiming = TEXT("file,seconds\n");
                auto& Queue = FModuleManager::LoadModuleChecked<IImageWriteQueueModule>("ImageWriteQueue").GetWriteQueue();
                LiveQaVideoCaptureHandle = UGameViewportClient::OnScreenshotCaptured().AddLambda(
                    [this, &Queue, Folder](int32 Width, int32 Height, const TArray<FColor>& Colors)
                    {
                        if (Queue.GetNumPendingTasks() >= 12) return;
                        const FString File = FString::Printf(TEXT("frame-%05d.jpg"), LiveQaVideoFrame);
                        auto Task = MakeUnique<FImageWriteTask>();
                        Task->Filename = FPaths::Combine(Folder, File);
                        Task->Format = EImageFormat::JPEG;
                        Task->CompressionQuality = 92;
                        TArray64<FColor> Pixels(Colors);
                        Task->PixelData = MakeUnique<TImagePixelData<FColor>>(FIntPoint(Width, Height), MoveTemp(Pixels));
                        if (Queue.Enqueue(MoveTemp(Task), false).IsValid())
                        {
                            ++LiveQaVideoFrame;
                            LiveQaVideoTiming += FString::Printf(TEXT("%s,%.6f\n"), *File,
                                FPlatformTime::Seconds() - LiveQaRecordingStart);
                        }
                    });
            }
            else
            {
                StopLiveQaRecording();
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("state"))
        {
            LiveQaLogState(Arg(1, TEXT("state")), FCString::Atof(*Arg(2, TEXT("0"))), Arg(3, TEXT("")));
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("guestthreads"))
        {
            const FString Label = Arg(1, TEXT("guestthreads"));
            for (const FString& Row : Bridge.DescribeGuestThreads())
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][GuestThread] '%s' %s"), *Label, *Row);
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("shot"))
        {
            if (CmdElapsed < 0.05)
            {
                const FString FullPath = FPaths::Combine(LiveQaOutputDir, Arg(1, TEXT("shot.png")));
                FScreenshotRequest::RequestScreenshot(FullPath, true, false);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Requested backbuffer+UI screenshot: %s"), *FullPath);
                return;
            }
            if (CmdElapsed >= 0.8) { NextCmd(); continue; }
            return;
        }
        if (Cmd == TEXT("hold") || Cmd == TEXT("tap"))
        {
            // hold <sec> [player=2] [btn=A+X] [lx=n] [ly=n] [rx=n] [ry=n] [lt=n] [rt=n] [look=yawdeg_per_sec] [shot=file.png] [shot_at=sec] [state_at=sec] [state_label=lbl]
            // tap <btn> -> 0.15 s press
            double Dur = 0.15;
            uint32 Btn = 0;
            int32 LX = 0, LY = 0, RX = 0, RY = 0;
            uint32 LT = 0, RT = 0;
            bool bSecondPlayer = false;
            float LookYaw = 0.0f;
            FString HoldShotFile;
            double HoldShotAt = -1.0;
            double HoldStateAt = -1.0;
            FString HoldStateLabel = TEXT("mid_hold");
            if (Cmd == TEXT("tap"))
            {
                Btn = ParseButtons(Arg(1, TEXT("")).ToUpper());
                if (T.IsValidIndex(2)) Dur = FCString::Atod(*T[2]);
            }
            else
            {
                Dur = FCString::Atod(*Arg(1, TEXT("1")));
                for (int32 i = 2; i < T.Num(); ++i)
                {
                    FString K, Vv;
                    if (!T[i].Split(TEXT("="), &K, &Vv)) continue;
                    K = K.ToLower();
                    if (K == TEXT("player")) bSecondPlayer = (Vv == TEXT("2"));
                    else if (K == TEXT("btn")) Btn = ParseButtons(Vv.ToUpper());
                    else if (K == TEXT("lx")) LX = FCString::Atoi(*Vv);
                    else if (K == TEXT("ly")) LY = FCString::Atoi(*Vv);
                    else if (K == TEXT("rx")) RX = FCString::Atoi(*Vv);
                    else if (K == TEXT("ry")) RY = FCString::Atoi(*Vv);
                    else if (K == TEXT("lt")) LT = static_cast<uint32>(FCString::Atoi(*Vv));
                    else if (K == TEXT("rt")) RT = static_cast<uint32>(FCString::Atoi(*Vv));
                    else if (K == TEXT("look")) LookYaw = FCString::Atof(*Vv);
                    else if (K == TEXT("shot")) HoldShotFile = Vv;
                    else if (K == TEXT("shot_at")) HoldShotAt = FCString::Atod(*Vv);
                    else if (K == TEXT("state_at")) HoldStateAt = FCString::Atod(*Vv);
                    else if (K == TEXT("state_label")) HoldStateLabel = Vv;
                }
            }
            if (!HoldShotFile.IsEmpty() && !bLiveQaHoldShotDone)
            {
                const double AtSec = (HoldShotAt >= 0.0) ? HoldShotAt : (Dur * 0.65);
                if (CmdElapsed >= AtSec && !LiveQaOutputDir.IsEmpty())
                {
                    bLiveQaHoldShotDone = true;
                    const FString FullPath = FPaths::Combine(LiveQaOutputDir, HoldShotFile);
                    FScreenshotRequest::RequestScreenshot(FullPath, true, false);
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Requested mid-hold backbuffer+UI screenshot (t=%.2fs): %s"), CmdElapsed, *FullPath);
                }
            }
            if (HoldStateAt >= 0.0 && !bLiveQaHoldStateDone && CmdElapsed >= HoldStateAt)
            {
                bLiveQaHoldStateDone = true;
                LiveQaLogState(HoldStateLabel, 0.0f, TEXT(""));
            }
            if (bSecondPlayer)
            {
                const bool bHolding = CmdElapsed < Dur;
                Bridge.SetControllerState(1, true, bHolding ? Btn : 0u,
                    bHolding ? LT : 0u, bHolding ? RT : 0u,
                    bHolding ? LX : 0, bHolding ? LY : 0,
                    bHolding ? RX : 0, bHolding ? RY : 0);
                if (bHolding)
                {
                    return;
                }
                NextCmd();
                continue;
            }
            if (CmdElapsed >= Dur) { NextCmd(); continue; }
            InOutButtons |= Btn;
            InOutLX = LX; InOutLY = LY; InOutRX = RX; InOutRY = RY;
            LiveQaForceLT = LT; LiveQaForceRT = RT;
            if (!FMath::IsNearlyZero(LookYaw))
            {
                Bridge.SetMouseLookDevice(true);
                Bridge.PostMouseLook(LookYaw * DeltaTime, 0.0f);
            }
            return;
        }
        if (Cmd == TEXT("walkto"))
        {
            // walkto <guestX> <guestY> [timeoutSec=20] [tolMeters=1.5] [shotPrefix|speed=stickMagnitude]
            if (!CurrentLevelName.IsEmpty())
            {
                if (LiveQaWalkLevel.IsEmpty()) LiveQaWalkLevel = CurrentLevelName;
                if (CurrentLevelName != LiveQaWalkLevel)
                {
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Walk] ended at region change %s -> %s"),
                        *LiveQaWalkLevel, *CurrentLevelName);
                    NextCmd();
                    continue;
                }
            }
            const FVector2D Target(FCString::Atod(*Arg(1, TEXT("0"))), FCString::Atod(*Arg(2, TEXT("0"))));
            const double Timeout = FCString::Atod(*Arg(3, TEXT("20")));
            const double Tol = FCString::Atod(*Arg(4, TEXT("1.5")));
            const FString WalkOption = Arg(5, TEXT(""));
            FString StickMagnitudeText = WalkOption;
            const bool bHasStickMagnitude = StickMagnitudeText.RemoveFromStart(TEXT("speed="));
            const double StickMagnitude = bHasStickMagnitude
                ? FMath::Clamp(FCString::Atod(*StickMagnitudeText), 8000.0, 32767.0)
                : 30000.0;
            FVector Hero;
            if (!TryGetHeroWorldPosGuest(Hero))
            {
                if (CmdElapsed > Timeout) { NextCmd(); continue; }
                return;
            }
            const FVector2D ToTarget = Target - FVector2D(Hero.X, Hero.Y);
            const double Dist = ToTarget.Size();
            if (Dist <= Tol || CmdElapsed >= Timeout)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Script] walkto done: dist=%.2f m after %.1fs hero=(%.2f,%.2f,%.2f) reached=%d"),
                    Dist, CmdElapsed, Hero.X, Hero.Y, Hero.Z, Dist <= Tol ? 1 : 0);
                NextCmd();
                continue;
            }
            static double LastWalkLog = 0.0;
            static double LastWalkShot = 0.0;
            if (CmdElapsed < 0.2) { LastWalkShot = Now; }
            if (!bHasStickMagnitude && !WalkOption.IsEmpty() && (Now - LastWalkShot) >= 12.0 && !LiveQaOutputDir.IsEmpty())
            {
                LastWalkShot = Now;
                static int32 WalkShotIdx = 0;
                const FString ShotPath = FPaths::Combine(LiveQaOutputDir, FString::Printf(TEXT("%s-%02d.png"), *WalkOption, WalkShotIdx++));
                FScreenshotRequest::RequestScreenshot(ShotPath, true, false);
            }
            if (Now - LastWalkLog >= 3.0)
            {
                LastWalkLog = Now;
                FAlbionLevelInfo WLvl;
                Bridge.TryGetCurrentLevel(WLvl);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Walk] t=%.1fs hero=(%.2f,%.2f,%.2f) dist=%.1f m level=%s"), CmdElapsed, Hero.X, Hero.Y, Hero.Z, Dist, *WLvl.Level);
            }
            // Camera forward in guest XY (UE X = guestX*100, UE Y = -guestY*100)
            const FVector2D CamG(LastValidCameraPos.X / 100.0, -LastValidCameraPos.Y / 100.0);
            FVector2D Fwd = FVector2D(Hero.X, Hero.Y) - CamG;
            if (!Fwd.Normalize()) Fwd = FVector2D(1.0, 0.0);
            const FVector2D Right(Fwd.Y, -Fwd.X);
            FVector2D Dir = ToTarget / Dist;

            // Crude obstacle escape: if the hero stalls while commanded, steer sideways for a while,
            // alternating sides with growing detour time, then resume goal seeking.
            static FVector2D StallRefPos = FVector2D::ZeroVector;
            static double StallRefTime = 0.0;
            static double DetourUntil = 0.0;
            static int32 DetourCount = 0;
            static double DetourAngleDeg = 90.0;
            if (CmdElapsed < 0.2)
            {
                StallRefPos = FVector2D(Hero.X, Hero.Y);
                StallRefTime = Now;
                DetourUntil = 0.0;
                DetourCount = 0;
            }
            if (Now >= DetourUntil && (Now - StallRefTime) >= 1.2)
            {
                const double Moved = FVector2D::Distance(StallRefPos, FVector2D(Hero.X, Hero.Y));
                // Precision walks should keep their requested direction near interactive props.
                if (!bHasStickMagnitude && Moved < 0.9)
                {
                    ++DetourCount;
                    DetourAngleDeg = ((DetourCount % 2) ? 90.0 : -90.0) * (1.0 + 0.35 * (DetourCount / 4));
                    DetourUntil = Now + 2.5 + 0.6 * FMath::Min(DetourCount, 10);
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Walk] stalled at (%.2f,%.2f) moved=%.2f m -> detour #%d angle=%.0f for %.1fs"),
                        Hero.X, Hero.Y, Moved, DetourCount, DetourAngleDeg, DetourUntil - Now);
                }
                StallRefPos = FVector2D(Hero.X, Hero.Y);
                StallRefTime = Now;
            }
            if (Now < DetourUntil)
            {
                const double Rad = FMath::DegreesToRadians(DetourAngleDeg);
                Dir = FVector2D(Dir.X * FMath::Cos(Rad) - Dir.Y * FMath::Sin(Rad), Dir.X * FMath::Sin(Rad) + Dir.Y * FMath::Cos(Rad));
            }
            InOutLY = FMath::RoundToInt(FVector2D::DotProduct(Dir, Fwd) * StickMagnitude);
            InOutLX = FMath::RoundToInt(FVector2D::DotProduct(Dir, Right) * StickMagnitude);
            return;
        }
        if (Cmd == TEXT("navwalk"))
        {
            // navwalk <guestX> <guestY> <guestZ> [timeoutSec=60] [tolMeters=1.5] [speed=stickMagnitude]
            // navwalk entity <nameSubstring> [timeoutSec=30] [tolMeters=1.6] [speed=stickMagnitude]
            //   follows the nearest living guest entity whose name contains the substring (reported as 'NAVGOAL x,y,z').
            // Normal stick input only. The guest navigator is asked for the next path corner
            // (Navigation.MoveToPosition + GetCurrentSubgoal, reported as a 'NAVSG x,y,z' notice)
            // and the left stick is steered toward that corner instead of straight at the goal.
            if (!CurrentLevelName.IsEmpty() && !LiveQaWalkLevel.IsEmpty() && CurrentLevelName != LiveQaWalkLevel)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][NavWalk] ended at region change %s -> %s"), *LiveQaWalkLevel, *CurrentLevelName);
                NextCmd();
                continue;
            }
            const bool bEntityGoal = Arg(1, TEXT("")).Equals(TEXT("entity"), ESearchCase::IgnoreCase);
            const FString EntityPattern = bEntityGoal ? Arg(2, TEXT("")).Replace(TEXT("\""), TEXT("")).Replace(TEXT("'"), TEXT("")) : FString();
            const int32 OptBase = bEntityGoal ? 3 : 4;
            if (bEntityGoal && LiveQaNavGoalAt < 0.0 && CmdElapsed > 1.5)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Script] navwalk done: no living entity matching '%s'"), *EntityPattern);
                NextCmd();
                continue;
            }
            const FVector Goal = bEntityGoal
                ? LiveQaNavGoal
                : FVector(FCString::Atod(*Arg(1, TEXT("0"))), FCString::Atod(*Arg(2, TEXT("0"))), FCString::Atod(*Arg(3, TEXT("0"))));
            const double Timeout = FCString::Atod(*Arg(OptBase, bEntityGoal ? TEXT("30") : TEXT("60")));
            const double Tol = FCString::Atod(*Arg(OptBase + 1, bEntityGoal ? TEXT("1.6") : TEXT("1.5")));
            FString SpeedText = Arg(OptBase + 2, TEXT(""));
            const double StickMagnitude = SpeedText.RemoveFromStart(TEXT("speed="))
                ? FMath::Clamp(FCString::Atod(*SpeedText), 8000.0, 32767.0) : 24000.0;
            FVector Hero;
            if (!TryGetHeroWorldPosGuest(Hero))
            {
                if (CmdElapsed > Timeout) { NextCmd(); continue; }
                return;
            }
            const bool bGoalKnown = !bEntityGoal || LiveQaNavGoalAt >= 0.0;
            const double GoalDist = bGoalKnown ? FVector2D::Distance(FVector2D(Goal.X, Goal.Y), FVector2D(Hero.X, Hero.Y)) : 1.0e9;
            if ((bGoalKnown && GoalDist <= Tol) || CmdElapsed >= Timeout)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Script] navwalk done: dist=%.2f m after %.1fs hero=(%.2f,%.2f,%.2f) reached=%d"),
                    GoalDist, CmdElapsed, Hero.X, Hero.Y, Hero.Z, GoalDist <= Tol ? 1 : 0);
                Bridge.PostModCommand(TEXT("run_lua pcall(function() Navigation.MoveToPosition(GetPlayerHero(),{position=GetPlayerHero():GetPosition(),radius=5}) end)"));
                NextCmd();
                continue;
            }
            if (Now >= LiveQaNavNextQueryAt)
            {
                LiveQaNavNextQueryAt = Now + (bEntityGoal ? 0.5 : 0.3);
                if (bEntityGoal)
                {
                    Bridge.PostModCommand(FString::Printf(TEXT(
                        "run_lua pcall(function() local h=GetPlayerHero();local x,y,z=Refii.position(Refii.hero());local bx,by,bz,bd;"
                        "for _,e in ipairs(Refii.near(x,y,z,60,false) or {}) do local n=tostring(Refii.name(e));local hp=Refii.health(e);"
                        "if n:find('%s',1,true) and hp and hp>0 then local a,b,cc=Refii.position(e);local d=(a-x)*(a-x)+(b-y)*(b-y);if not bd or d<bd then bx,by,bz,bd=a,b,cc,d end end end;"
                        "if bx then Refii.notice(string.format('NAVGOAL %%.2f,%%.2f,%%.2f',bx,by,bz));Navigation.MoveToPosition(h,{position=CVector3(bx,by,bz),radius=0.8});"
                        "local sg=Navigation.GetCurrentSubgoal(h);if sg then Refii.notice(string.format('NAVSG %%.2f,%%.2f,%%.2f',sg:GetX(),sg:GetY(),sg:GetZ())) end end end)"),
                        *EntityPattern));
                }
                else
                {
                    // Plan at the start and every 6 s, never while the guest is still constructing a path
                    // (re-requesting cancels long constructions). The corner is only reported once a path exists.
                    const bool bCornerReached = LiveQaNavSubgoalAt >= 0.0 &&
                        FVector2D::Distance(FVector2D(LiveQaNavSubgoal.X, LiveQaNavSubgoal.Y), FVector2D(Hero.X, Hero.Y)) < 0.5;
                    const bool bPlan = CmdElapsed < 0.6 || Now - LiveQaNavLastPlanAt >= 6.0 || (bCornerReached && Now - LiveQaNavLastPlanAt >= 1.0);
                    if (bPlan) LiveQaNavLastPlanAt = Now;
                    Bridge.PostModCommand(FString::Printf(TEXT(
                        "run_lua pcall(function() local h=GetPlayerHero();local c=Navigation.IsConstructingPath(h);%s"
                        "local sg=Navigation.GetCurrentSubgoal(h);if sg and not c then Refii.notice(string.format('NAVSG %%.2f,%%.2f,%%.2f',sg:GetX(),sg:GetY(),sg:GetZ())) end end)"),
                        bPlan ? *FString::Printf(TEXT("if not c then Navigation.MoveToPosition(h,{position=CVector3(%.3f,%.3f,%.3f),radius=0.8}) end;"), Goal.X, Goal.Y, Goal.Z) : TEXT("")));
                }
            }
            if (!bGoalKnown) return;
            // While a fresh path is being built (no corner yet, or only the hero's own spot), hold still
            // for up to 4 s after the plan request instead of walking blindly into walls.
            const bool bCornerFresh = LiveQaNavSubgoalAt >= 0.0 && Now - LiveQaNavSubgoalAt < 1.5 &&
                FVector2D::Distance(FVector2D(LiveQaNavSubgoal.X, LiveQaNavSubgoal.Y), FVector2D(Hero.X, Hero.Y)) > 0.35;
            if (bCornerFresh) LiveQaNavStaleSince = -1.0;
            else if (LiveQaNavStaleSince < 0.0) LiveQaNavStaleSince = Now;
            if (!bEntityGoal && !bCornerFresh && GoalDist > 3.0 && Now - LiveQaNavStaleSince < 2.0) return;
            FVector2D Target(Goal.X, Goal.Y);
            if (LiveQaNavSubgoalAt >= 0.0 && Now - LiveQaNavSubgoalAt < 3.0 && GoalDist > 3.0)
            {
                const FVector2D Sg(LiveQaNavSubgoal.X, LiveQaNavSubgoal.Y);
                if (FVector2D::Distance(Sg, FVector2D(Hero.X, Hero.Y)) > 0.35) Target = Sg;
            }
            static double LastNavLog = 0.0;
            if (Now - LastNavLog >= 2.0)
            {
                LastNavLog = Now;
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][NavWalk] t=%.1fs hero=(%.2f,%.2f,%.2f) subgoal=(%.2f,%.2f,%.2f) age=%.1f goal=%.1f m"),
                    CmdElapsed, Hero.X, Hero.Y, Hero.Z, LiveQaNavSubgoal.X, LiveQaNavSubgoal.Y, LiveQaNavSubgoal.Z,
                    LiveQaNavSubgoalAt >= 0.0 ? Now - LiveQaNavSubgoalAt : -1.0, GoalDist);
            }
            const FVector2D ToTarget = Target - FVector2D(Hero.X, Hero.Y);
            const double Dist = ToTarget.Size();
            if (Dist < 0.05) return;
            const FVector2D CamG(LastValidCameraPos.X / 100.0, -LastValidCameraPos.Y / 100.0);
            FVector2D Fwd = FVector2D(Hero.X, Hero.Y) - CamG;
            if (!Fwd.Normalize()) Fwd = FVector2D(1.0, 0.0);
            const FVector2D Right(Fwd.Y, -Fwd.X);
            FVector2D Dir = ToTarget / Dist;
            // Stall escape: when the hero has not moved for a while (stuck on geometry, or the navigator
            // reports the hero's own spot as the next corner), sidestep at alternating angles.
            static FVector2D NavStallRef = FVector2D::ZeroVector;
            static double NavStallRefAt = 0.0;
            static double NavDetourUntil = 0.0;
            static int32 NavDetourCount = 0;
            static double NavDetourDeg = 90.0;
            if (CmdElapsed < 0.2)
            {
                NavStallRef = FVector2D(Hero.X, Hero.Y);
                NavStallRefAt = Now;
                NavDetourUntil = 0.0;
                NavDetourCount = 0;
            }
            if (Now >= NavDetourUntil && Now - NavStallRefAt >= 1.5)
            {
                const double Moved = FVector2D::Distance(NavStallRef, FVector2D(Hero.X, Hero.Y));
                if (Moved < 0.6 && GoalDist > Tol + 0.5)
                {
                    ++NavDetourCount;
                    NavDetourDeg = ((NavDetourCount % 2) ? 70.0 : -70.0) * (1.0 + 0.3 * (NavDetourCount / 2));
                    NavDetourUntil = Now + 1.2 + 0.4 * FMath::Min(NavDetourCount, 8);
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][NavWalk] stalled at (%.2f,%.2f) -> detour #%d angle=%.0f"),
                        Hero.X, Hero.Y, NavDetourCount, NavDetourDeg);
                }
                NavStallRef = FVector2D(Hero.X, Hero.Y);
                NavStallRefAt = Now;
            }
            if (Now < NavDetourUntil)
            {
                const double Rad = FMath::DegreesToRadians(NavDetourDeg);
                Dir = FVector2D(Dir.X * FMath::Cos(Rad) - Dir.Y * FMath::Sin(Rad), Dir.X * FMath::Sin(Rad) + Dir.Y * FMath::Cos(Rad));
            }
            InOutLY = FMath::RoundToInt(FVector2D::DotProduct(Dir, Fwd) * StickMagnitude);
            InOutLX = FMath::RoundToInt(FVector2D::DotProduct(Dir, Right) * StickMagnitude);
            return;
        }
        if (Cmd == TEXT("waitlevel"))
        {
            // waitlevel <substring> [timeout=60]
            FAlbionLevelInfo Lvl;
            const bool bOk = Bridge.TryGetCurrentLevel(Lvl);
            const bool bMatch = bOk && (Lvl.Level.Contains(Arg(1, TEXT("")), ESearchCase::IgnoreCase) || CurrentLevelName.Contains(Arg(1, TEXT("")), ESearchCase::IgnoreCase));
            if ((bMatch && Bridge.WorldIsReady() && (EntityComponents.Num() + StaticEntityInstances.Num()) > 20 && !VideoPlayer.IsPlaying() && CmdElapsed >= 1.0) ||
                CmdElapsed >= FCString::Atod(*Arg(2, TEXT("60"))))
            {
                FAlbionHeroVitals LvlVitals;
                Bridge.TryGetHeroVitals(LvlVitals);
                const uint32 HeroGen = (LvlVitals.Hero != 0u) ? Bridge.GetEntityGender(LvlVitals.Hero) : 0u;
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Script] waitlevel '%s' -> match=%d after %.1fs (render level=%s hero=0x%08X gender=%u)"),
                    *Arg(1, TEXT("")), bMatch ? 1 : 0, CmdElapsed, *CurrentLevelName, LvlVitals.Hero, HeroGen);
                NextCmd();
                continue;
            }
            return;
        }
        if (Cmd == TEXT("waitworld"))
        {
            if ((Bridge.IsInGame() && Bridge.WorldIsActive() && Bridge.WorldIsReady() && (EntityComponents.Num() + StaticEntityInstances.Num()) > 20 && CmdElapsed >= 1.0) ||
                CmdElapsed >= FCString::Atod(*Arg(1, TEXT("30"))))
            {
                NextCmd();
                continue;
            }
            return;
        }
        if (Cmd == TEXT("cam"))
        {
            // cam <guestX> <guestY> <guestZ> <pitchDeg> <yawDeg> [fov]  |  cam off
            if (Arg(1, TEXT("")).ToLower() == TEXT("off"))
            {
                bLiveQaCamOverride = false;
            }
            else
            {
                LiveQaCamPos = FVector(FCString::Atod(*Arg(1, TEXT("0"))) * 100.0, -FCString::Atod(*Arg(2, TEXT("0"))) * 100.0, FCString::Atod(*Arg(3, TEXT("0"))) * 100.0);
                LiveQaCamRot = FRotator(FCString::Atof(*Arg(4, TEXT("-90"))), FCString::Atof(*Arg(5, TEXT("0"))), 0.0f);
                LiveQaCamFov = FCString::Atof(*Arg(6, TEXT("90")));
                bLiveQaCamOverride = true;
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("cmd") || Cmd == TEXT("lua"))
        {
            // cmd <raw command line>  |  lua <chunk>  (posted as "run_lua <chunk>")
            const int32 SpaceIdx = Line.Find(TEXT(" "));
            const FString Rest = SpaceIdx == INDEX_NONE ? FString() : Line.Mid(SpaceIdx + 1).TrimStartAndEnd();
            const FString Posted = (Cmd == TEXT("lua")) ? (TEXT("run_lua ") + Rest) : Rest;
            const bool bOk = Bridge.PostModCommand(Posted);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Mod] posted (ok=%d): %s"), bOk ? 1 : 0, *Posted.Left(400));
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("fe"))
        {
            const int32 SpaceIdx = Line.Find(TEXT(" "));
            const FString Rest = SpaceIdx == INDEX_NONE ? FString() : Line.Mid(SpaceIdx + 1).TrimStartAndEnd();
            const uint32 Q = Bridge.PostFrontEndAction(Rest);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][FE] PostFrontEndAction('%s') -> q=%u"), *Rest, Q);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("audiodrain"))
        {
            bSilentAudioDrain = bSilentAudioDrainAvailable && Arg(1, TEXT("1")) != TEXT("0");
            SilentAudioFrameAccumulator = 0.0;
            UE_LOG(LogAlbionHost, Display, TEXT("[Audio] Silent guest audio drain %s (available=%d)"),
                bSilentAudioDrain ? TEXT("on") : TEXT("off"), bSilentAudioDrainAvailable ? 1 : 0);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("pausetab")) { HandlePauseTabSelect(static_cast<uint32>(FCString::Atoi(*Arg(1, TEXT("4"))))); NextCmd(); continue; }
        if (Cmd == TEXT("pauseback")) { HandlePauseBack(); NextCmd(); continue; }
        if (Cmd == TEXT("pausesave")) { HandlePauseSave(); NextCmd(); continue; }
        if (Cmd == TEXT("cheatopen"))
        {
            HandleCheatMenuOpen();
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("cheatback"))
        {
            HandlePauseBack();
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("cheatlist"))
        {
            const FString CurMenu = CheatMenuStack.Num() > 0 ? CheatMenuStack.Last() : FString();
            FString Title;
            TArray<FAlbionModMenuViewRow> Rows;
            if (ModHost.IsValid() && !CurMenu.IsEmpty())
            {
                ModHost->BuildMenuRows(CurMenu, 1, Title, Rows);
            }
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][CheatMenu] open=%d menu='%s' title='%s' depth=%d rows=%d"),
                bCheatMenuOpen ? 1 : 0, *CurMenu, *Title, CheatMenuStack.Num(), Rows.Num());
            for (int32 i = 0; i < FMath::Min(Rows.Num(), 40); ++i)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][CheatMenu]  [%d] name='%s' label='%s' opens='%s' cmd='%s'"),
                    i, *Rows[i].Name, *Rows[i].Label, *Rows[i].Opens, *Rows[i].Command);
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("cheatclick"))
        {
            const int32 SpaceIdx = Line.Find(TEXT(" "));
            const FString Query = SpaceIdx == INDEX_NONE ? FString() : Line.Mid(SpaceIdx + 1).TrimStartAndEnd();
            const FString CurMenu = CheatMenuStack.Num() > 0 ? CheatMenuStack.Last() : FString();
            FString Title;
            if (ModHost.IsValid() && !CurMenu.IsEmpty())
            {
                ModHost->BuildMenuRows(CurMenu, 1, Title, CachedCheatRows);
            }
            int32 MatchIdx = INDEX_NONE;
            for (int32 i = 0; i < CachedCheatRows.Num(); ++i)
            {
                if (CachedCheatRows[i].Name.Equals(Query, ESearchCase::IgnoreCase) ||
                    CachedCheatRows[i].Label.Equals(Query, ESearchCase::IgnoreCase))
                {
                    MatchIdx = i;
                    break;
                }
            }
            if (MatchIdx == INDEX_NONE)
            {
                for (int32 i = 0; i < CachedCheatRows.Num(); ++i)
                {
                    if (CachedCheatRows[i].Label.Contains(Query, ESearchCase::IgnoreCase) ||
                        CachedCheatRows[i].Name.Contains(Query, ESearchCase::IgnoreCase))
                    {
                        MatchIdx = i;
                        break;
                    }
                }
            }
            if (MatchIdx != INDEX_NONE)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][CheatMenu] clicking [%d] '%s' ('%s') in '%s'"),
                    MatchIdx, *CachedCheatRows[MatchIdx].Name, *CachedCheatRows[MatchIdx].Label, *CurMenu);
                HandlePauseRowClicked(MatchIdx);
            }
            else
            {
                UE_LOG(LogAlbionHost, Warning, TEXT("[LiveQA][CheatMenu] cheatclick '%s' not found in '%s' (%d rows)"),
                    *Query, *CurMenu, CachedCheatRows.Num());
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("menurows"))
        {
            TArray<FAlbionMenuRow> Rows;
            uint64 Gen = 0;
            Bridge.GetMenuRows(Rows, Gen);
            FAlbionMenuBoxState Box;
            const bool bBox = Bridge.TryGetMenuBox(Box);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Menu] screen=%u rows=%d box(ok=%d count=%d sel=%d open=%d modal=%d back=%d)"),
                Bridge.GetMenuScreenId(), Rows.Num(), bBox ? 1 : 0, Box.Count, Box.Selected, Box.bOpen ? 1 : 0, Box.bModal ? 1 : 0, Box.bHasBack ? 1 : 0);
            for (int32 i = 0; i < FMath::Min(Rows.Num(), 40); ++i)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Menu]  [%d] name='%s' parent='%s' label='%s' type=%d id=%u"), i, *Rows[i].Name, *Rows[i].Parent, *Rows[i].Label, Rows[i].EventType, Rows[i].Id);
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("achievements"))
        {
            // This read-only audit reports guest writes retained in this process.
            TArray<FAlbionAchievementUnlock> Unlocks;
            const bool bAvailable = Bridge.TryGetAchievementUnlocks(0, Unlocks);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Achievements] available=%d reported=%d"),
                bAvailable ? 1 : 0, Unlocks.Num());
            for (const FAlbionAchievementUnlock& Unlock : Unlocks)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Achievements] id=%u user=%u sequence=%llu"),
                    Unlock.Id, Unlock.User, static_cast<unsigned long long>(Unlock.Sequence));
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("invcount"))
        {
            FString HexStr = Arg(1, TEXT("0"));
            HexStr.RemoveFromStart(TEXT("0x"), ESearchCase::IgnoreCase);
            const uint32 DefHash = static_cast<uint32>(FCString::Strtoui64(*HexStr, nullptr, 16));
            const int32 PlayerIdx = FCString::Atoi(*Arg(2, TEXT("1")));
            const int32 Cnt = Bridge.GetItemCount(PlayerIdx, DefHash);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][InvCount] player=%d def=0x%08X count=%d"), PlayerIdx, DefHash, Cnt);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("worldmap"))
        {
            FAlbionWorldMapRegion R;
            const bool bOk = Bridge.TryGetWorldMapRegion(R);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][WorldMap] ok=%d count=%u index=%u name='%s' dist='%s' travel='%s' level='%s' key=%u scenario='%s'"),
                bOk ? 1 : 0, R.Count, R.Index, *R.Name, *R.Distance, *R.Travel, *R.LevelName, R.LevelKey, *R.Scenario);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("menuevent"))
        {
            // menuevent <rowIndex> : commit the live menu row via guest MenuEvent
            TArray<FAlbionMenuRow> Rows;
            uint64 Gen = 0;
            Bridge.GetMenuRows(Rows, Gen);
            const int32 Idx = FCString::Atoi(*Arg(1, TEXT("0")));
            if (Rows.IsValidIndex(Idx))
            {
                const FAlbionMenuRow& R = Rows[Idx];
                const uint32 Scr = Bridge.GetMenuScreenId();
                Bridge.SetHighlightedRow(Scr, R.EventType, static_cast<int32>(R.Id), R.Name, R.Label);
                const uint32 Q = Bridge.MenuEvent(R.Name, R.EventType, R.Id);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Menu] MenuEvent row[%d] '%s' -> queue=%u"), Idx, *R.Name, Q);
            }
            else
            {
                UE_LOG(LogAlbionHost, Warning, TEXT("[LiveQA][Menu] menuevent row %d out of range (%d rows)"), Idx, Rows.Num());
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("pauseclick"))
        {
            const int32 SpaceIdx = Line.Find(TEXT(" "));
            const FString Query = SpaceIdx == INDEX_NONE ? FString() : Line.Mid(SpaceIdx + 1).TrimStartAndEnd();
            // UpdateOverlay already keeps CachedPauseRows populated with synthesized Screen 17 (Logbook) /
            // Screen 18 (Options) / filtered Screen 28 rows every frame; only fall back to raw GetMenuRows if empty.
            if (CachedPauseRows.Num() == 0)
            {
                uint64 Gen = 0;
                Bridge.GetMenuRows(CachedPauseRows, Gen);
            }
            int32 MatchIdx = INDEX_NONE;
            for (int32 i = 0; i < CachedPauseRows.Num(); ++i)
            {
                if (CachedPauseRows[i].Name.Equals(Query, ESearchCase::IgnoreCase) ||
                    CachedPauseRows[i].Label.Equals(Query, ESearchCase::IgnoreCase))
                {
                    MatchIdx = i;
                    break;
                }
            }
            if (MatchIdx == INDEX_NONE)
            {
                for (int32 i = 0; i < CachedPauseRows.Num(); ++i)
                {
                    if (CachedPauseRows[i].Label.Contains(Query, ESearchCase::IgnoreCase) ||
                        CachedPauseRows[i].Name.Contains(Query, ESearchCase::IgnoreCase))
                    {
                        MatchIdx = i;
                        break;
                    }
                }
            }
            if (MatchIdx != INDEX_NONE)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Pause] pauseclick '%s' -> row[%d] name='%s' label='%s'"),
                    *Query, MatchIdx, *CachedPauseRows[MatchIdx].Name, *CachedPauseRows[MatchIdx].Label);
                HandlePauseRowClicked(MatchIdx);
            }
            else
            {
                UE_LOG(LogAlbionHost, Warning, TEXT("[LiveQA][Pause] pauseclick '%s' not found (%d rows)"), *Query, CachedPauseRows.Num());
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("optadjust"))
        {
            const int32 PageIdx = FCString::Atoi(*Arg(1, TEXT("3")));
            const int32 RowIdx  = FCString::Atoi(*Arg(2, TEXT("0")));
            const int32 Delta   = FCString::Atoi(*Arg(3, TEXT("-2")));
            HandleOptionsPageAdjust(PageIdx, RowIdx, Delta);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("optaction"))
        {
            const FString Act = Arg(1, TEXT("36")).ToLower();
            uint32 Code = 36u;
            if (Act == TEXT("commit") || Act == TEXT("apply") || Act == TEXT("a")) Code = 36u;
            else if (Act == TEXT("cancel") || Act == TEXT("revert") || Act == TEXT("b")) Code = 37u;
            else if (Act == TEXT("up")) Code = 28u;
            else if (Act == TEXT("down")) Code = 29u;
            else if (Act == TEXT("left")) Code = 30u;
            else if (Act == TEXT("right")) Code = 31u;
            else Code = static_cast<uint32>(FCString::Atoi(*Act));
            HandleOptionsPageAction(Code);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("optlog"))
        {
            FAlbionOptionsSliders Sl;
            const bool bSl = Bridge.TryGetOptionsSliders(Sl);
            FAlbionGameOptions GO;
            const bool bGO = Bridge.TryGetGameOptions(GO);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Options] sliders(ok=%d gamma=%.3f sfx=%.3f music=%.3f speech=%.3f spk=%d) gameOpts(ok=%d sub=%d tut=%d orbs=%d autoJoin=%d invCam=%d crumb=%.2f) activePage=%d"),
                bSl ? 1 : 0, Sl.Gamma, Sl.Sfx, Sl.Music, Sl.Speech, Sl.Speaker,
                bGO ? 1 : 0, GO.bSubtitles ? 1 : 0, GO.bTutorialBoxes ? 1 : 0, GO.MultiplayerOrbs,
                GO.bAutoJoinable ? 1 : 0, GO.bInvertCamera ? 1 : 0, GO.Breadcrumb, ActiveOptionsPage);
            for (uint32 p = 0; p < 4u; ++p)
            {
                FAlbionOptionsPageState Pg;
                if (Bridge.TryGetOptionsPage(p, Pg))
                {
                    FString Vals;
                    for (int32 r = 0; r < Pg.Values.Num(); ++r)
                    {
                        Vals += FString::Printf(TEXT("[%d:idx=%d,val=%.3f] "), r, Pg.Indices[r], Pg.Values[r]);
                    }
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Options]  page[%u] cursor=%d rows=%d %s"), p, Pg.Cursor, Pg.Values.Num(), *Vals);
                }
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("spriteslog"))
        {
            TArray<FAlbionWorldSprite> Sp;
            Bridge.GetWorldSprites(Sp);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Sprites] raw=%d projected=%d"), Sp.Num(), LastProjectedWorldMarkerCount);
            for (int32 i = 0; i < FMath::Min(Sp.Num(), 30); ++i)
            {
                const FAlbionWorldSprite& S = Sp[i];
                FString TexPath;
                if (BnkFs.IsValid() && S.TextureHash != 0u) BnkFs->ResolveHash(S.TextureHash, TexPath);
                float NX = 0.0f, NY = 0.0f; double Dep = 0.0;
                const bool bInView = ProjectGuestPointToNormScreen(S.AnchorGuest, NX, NY, Dep);
                int32 TexW = 0, TexH = 0;
                if (!TexPath.IsEmpty())
                {
                    bool bCutQa = false;
                    if (const UTexture2D* QaTex = GetOrLoadTexture(TexPath, true, bCutQa))
                    {
                        TexW = QaTex->GetSizeX();
                        TexH = QaTex->GetSizeY();
                    }
                }
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Sprites]  [%d] type=%u pooled=%d slot=%d pers=%d p2=%d alpha=%.2f scale=%.2f inView=%d(%.2f,%.2f d=%.0fcm) tex=0x%08X('%s' %dx%d) title='%s' op='%s'"),
                    i, S.Type, S.bPooled ? 1 : 0, S.Slot, S.bPersistent ? 1 : 0, S.bPlayerTwo ? 1 : 0,
                    S.Color.A, S.Scale, bInView ? 1 : 0, NX, NY, Dep, S.TextureHash, *TexPath, TexW, TexH, *S.Title, *S.Opinion);
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("dispbox"))
        {
            HandleDisplayBoxAction(static_cast<uint32>(FCString::Atoi(*Arg(1, TEXT("46")))));
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("propsnear"))
        {
            // propsnear <guestX> <guestY> <guestZ> <radiusM>: level prop instances near a point, with model and rotation.
            const FVector PG(FCString::Atod(*Arg(1, TEXT("0"))), FCString::Atod(*Arg(2, TEXT("0"))), FCString::Atod(*Arg(3, TEXT("0"))));
            const double RadiusCm = FCString::Atod(*Arg(4, TEXT("5"))) * 100.0;
            const FVector PUE = FAlbionHostBridge::GuestPosToUnreal(PG);
            int32 Shown = 0;
            for (const TPair<TObjectPtr<UInstancedStaticMeshComponent>, FString>& Pair : PropISMModelPaths)
            {
                UInstancedStaticMeshComponent* Ism = Pair.Key.Get();
                if (!Ism) continue;
                for (int32 i = 0; i < Ism->GetInstanceCount() && Shown < 4000; ++i)
                {
                    FTransform InstTf;
                    if (!Ism->GetInstanceTransform(i, InstTf, true)) continue;
                    const double D = FVector::Dist(InstTf.GetLocation(), PUE);
                    if (D > RadiusCm) continue;
                    ++Shown;
                    const FRotator R = InstTf.Rotator();
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][PropsNear] %.2f m %s rot=(P%.1f Y%.1f R%.1f) scale=%.2f shadowOnly=%d"),
                        D / 100.0, *Pair.Value, R.Pitch, R.Yaw, R.Roll, InstTf.GetScale3D().X, Ism->bRenderInMainPass ? 0 : 1);
                }
            }
            for (const TPair<uint32, TObjectPtr<UProceduralMeshComponent>>& Fx : FxMeshComponents)
            {
                const UProceduralMeshComponent* C = Fx.Value.Get();
                if (!C || !C->IsVisible()) continue;
                const double D = FVector::Dist(C->Bounds.Origin, PUE);
                if (D > RadiusCm + C->Bounds.SphereRadius) continue;
                FString Path;
                if (BnkFs.IsValid()) BnkFs->ResolveHash(Fx.Key, Path);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][PropsNear] FX key=0x%08X '%s' center %.2f m radius %.2f m"), Fx.Key, *Path, D / 100.0, C->Bounds.SphereRadius / 100.0);
            }
            for (UMeshComponent* W : WaterComponents)
            {
                if (!W) continue;
                const double D = FVector::Dist(W->Bounds.Origin, PUE);
                if (D > RadiusCm + W->Bounds.SphereRadius) continue;
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][PropsNear] WATER %s center %.2f m radius %.2f m z=%.1f"), *W->GetName(), D / 100.0, W->Bounds.SphereRadius / 100.0, W->Bounds.Origin.Z / 100.0);
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("entparts"))
        {
            // entparts <guestX> <guestY> <guestZ> <radiusM>: part lists (resolved model paths) of entities near a point.
            const FVector PG(FCString::Atod(*Arg(1, TEXT("0"))), FCString::Atod(*Arg(2, TEXT("0"))), FCString::Atod(*Arg(3, TEXT("0"))));
            const double R = FCString::Atod(*Arg(4, TEXT("3")));
            for (const FAlbionGuestEntity& E : ScratchEntities)
            {
                if (E.Address == 0 || FVector::Dist(E.Position, PG) > R) continue;
                TArray<uint32> Parts;
                uint32 Built = 0, Total = 0;
                Bridge.GetEntityMorphParts(E.Address, Parts, Built);
                const TCHAR* Kind = TEXT("morph");
                if (Parts.Num() == 0) { Bridge.GetEntityMeshParts(E.Address, Parts, Total); Kind = TEXT("mesh"); }
                FString ModelPath;
                if (E.ModelHash && BnkFs.IsValid()) BnkFs->ResolveHash(E.ModelHash, ModelPath);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][EntParts] 0x%08X pos=(%.2f,%.2f,%.2f) model='%s' kind=%s parts=%d static=%d proc=%d drawable=%d alpha=%.3f camAlpha=%.3f appFlags=0x%X parent=0x%08X"),
                    E.Address, E.Position.X, E.Position.Y, E.Position.Z, *ModelPath, Kind, Parts.Num(),
                    StaticEntityInstances.Contains(E.Address) ? 1 : 0, EntityComponents.Contains(E.Address) ? 1 : 0, E.IsDrawable() ? 1 : 0,
                    E.Alpha, E.CameraAlpha, E.AppearanceFlags, AttachParentByChild.FindRef(E.Address));
                for (const uint32 H : Parts)
                {
                    FString Path;
                    if (BnkFs.IsValid()) BnkFs->ResolveHash(H, Path);
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][EntParts]   0x%08X %s"), H, *Path);
                }
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("heroparts"))
        {
            // Lists the hero's decoded parts and each section's material/textures (visual accuracy audits).
            const uint32 HeroAddr = LastSyncHeroAddress;
            const FAlbionEntityRigData* Rig = EntityRigs.Find(HeroAddr);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][HeroParts] hero=0x%08X rig=%d"), HeroAddr, Rig ? 1 : 0);
            if (Rig)
            {
                int32 SecIdx = 0;
                for (const TSharedPtr<FAlbionDecodedModel>& M : Rig->Models)
                {
                    if (!M.IsValid()) continue;
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][HeroParts] model=%s bones=%d sections=%d"), *M->VirtualPath, M->Bones.Num(), M->Sections.Num());
                    for (const FAlbionMeshSection& Sec : M->Sections)
                    {
                        if (Sec.Triangles.Num() < 3) continue;
                        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][HeroParts]   sec=%d mat='%s' diff='%s' norm='%s' spec='%s' tris=%d skinned=%d cloth=%d"),
                            SecIdx, *Sec.MaterialName, *Sec.DiffuseTexturePath, *Sec.NormalTexturePath, *Sec.SpecularTexturePath,
                            Sec.Triangles.Num() / 3, Sec.bIsSkinned ? 1 : 0, Sec.bHasCloth ? 1 : 0);
                        ++SecIdx;
                    }
                }
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("perfbench"))
        {
            // The generic prologue above already set bLiveQaCmdActive for this command, so a dedicated
            // per-command flag decides whether the capture has been started yet.
            if (!bPerfBenchStartedForCmd)
            {
                bPerfBenchStartedForCmd = true;
                const FString Label = Arg(1, TEXT("bench"));
                const double Secs = FMath::Max(0.5, static_cast<double>(FCString::Atof(*Arg(2, TEXT("5.0")))));
                BeginPerfCapture(Label, Secs);
                return;
            }
            if (!bPerfRecording)
            {
                bPerfBenchStartedForCmd = false;
                NextCmd();
                continue;
            }
            return;
        }
        if (Cmd == TEXT("kbm"))
        {
            // kbm <seconds> <Key[+Key...]> : inject real PlayerController key events (e.g. kbm 0.4 E, kbm 1 W+LeftShift,
            // kbm 0.3 Gamepad_FaceButton_Bottom) so the genuine PumpInput mapping runs without OS focus or physical input.
            // Optional positional arguments: screenshot (or "-"), mouse X/Y counts per second, screenshot fraction.
            APlayerController* KbmPc = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr;
            TArray<FKey> Keys;
            {
                TArray<FString> Parts;
                Arg(2, TEXT("")).ParseIntoArray(Parts, TEXT("+"));
                for (const FString& P : Parts) { const FKey K(*P); if (K.IsValid()) Keys.Add(K); }
            }
            const double KbmDur = FCString::Atod(*Arg(1, TEXT("0.3")));
            const FString HoldShot = Arg(3, TEXT(""));
            const float MouseXPerSecond = FCString::Atof(*Arg(4, TEXT("0")));
            const float MouseYPerSecond = FCString::Atof(*Arg(5, TEXT("0")));
            const double ShotFraction = FMath::Clamp(FCString::Atod(*Arg(6, TEXT("0.5"))), 0.0, 0.95);
            bLiveQaKbmInject = true;
            if (KbmPc && !bQaKbmPressed)
            {
                bQaKbmPressed = true;
                LiveQaInterpolatedCameraTurns = 0;
                for (const FKey& K : Keys)
                {
                    KbmPc->InputKey(FInputKeyEventArgs(GEngine && GEngine->GameViewport ? GEngine->GameViewport->Viewport : nullptr,
                        FInputDeviceId::CreateFromInternalId(0), K, IE_Pressed, 1.0f, false, 0u));
                }
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Kbm] press %s"), *Arg(2, TEXT("")));
            }
            if (!bLiveQaHoldShotDone && !HoldShot.IsEmpty() && HoldShot != TEXT("-") && CmdElapsed >= KbmDur * ShotFraction)
            {
                bLiveQaHoldShotDone = true;
                FScreenshotRequest::RequestScreenshot(FPaths::Combine(LiveQaOutputDir, HoldShot), true, false);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Kbm] %s %s aim=%d yaw=%.2f pitch=%.2f"),
                    ShotFraction == 0.5 ? TEXT("midpoint") : TEXT("capture"),
                    *Arg(2, TEXT("")), Bridge.IsRangedMouseAimActive() || bLastReticuleActive, LastValidCameraRot.Yaw, LastValidCameraRot.Pitch);
            }
            if (KbmPc && CmdElapsed >= KbmDur * 0.5 && CmdElapsed < KbmDur &&
                (MouseXPerSecond != 0.0f || MouseYPerSecond != 0.0f))
            {
                FViewport* Viewport = GEngine && GEngine->GameViewport ? GEngine->GameViewport->Viewport : nullptr;
                const FInputDeviceId Device = FInputDeviceId::CreateFromInternalId(0);
                KbmPc->InputKey(FInputKeyEventArgs(Viewport, Device, EKeys::MouseX, MouseXPerSecond * DeltaTime, DeltaTime, 1, 0u));
                KbmPc->InputKey(FInputKeyEventArgs(Viewport, Device, EKeys::MouseY, MouseYPerSecond * DeltaTime, DeltaTime, 1, 0u));
            }
            if (CmdElapsed >= KbmDur || !KbmPc)
            {
                if (KbmPc)
                {
                    for (const FKey& K : Keys)
                    {
                        KbmPc->InputKey(FInputKeyEventArgs(GEngine && GEngine->GameViewport ? GEngine->GameViewport->Viewport : nullptr,
                            FInputDeviceId::CreateFromInternalId(0), K, IE_Released, 0.0f, false, 0u));
                    }
                }
                bQaKbmPressed = false;
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Kbm] release %s"), *Arg(2, TEXT("")));
                if (!HoldShot.IsEmpty())
                {
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Kbm] end %s aim=%d yaw=%.2f pitch=%.2f intermediateTurns=%d"),
                        *Arg(2, TEXT("")), Bridge.IsRangedMouseAimActive() || bLastReticuleActive,
                        LastValidCameraRot.Yaw, LastValidCameraRot.Pitch, LiveQaInterpolatedCameraTurns);
                }
                NextCmd();
                continue;
            }
            return;
        }
        if (Cmd == TEXT("waitfe"))
        {
            // waitfe [kind=0] [timeout=20] : wait for FrontEnd screen (1=Title, 2=MainMenu, 0=any)
            const uint32 WantKind = static_cast<uint32>(FCString::Atoi(*Arg(1, TEXT("0"))));
            const double Timeout = FCString::Atod(*Arg(2, TEXT("20")));
            FAlbionFrontEndState Fe;
            const bool bGotFe = Bridge.FrontEndGuiIsUp() && Bridge.TryGetFrontEnd(Fe);
            const bool bKindMatch = bGotFe && (WantKind == 0u || (WantKind == 1u ? Fe.ScreenKind == 1u : Fe.ScreenKind != 1u));
            if ((bKindMatch && CmdElapsed >= 0.35) || CmdElapsed >= Timeout)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][FrontEnd] waitfe kind=%u -> got=%d screenKind=%u state=%u feCursor=%d saveCards=%d saves=%d after %.2fs"),
                    WantKind, bKindMatch ? 1 : 0, Fe.ScreenKind, Fe.State, FrontEndMenuCursor,
                    bFrontEndSaveCardsOpen ? 1 : 0, CachedSaveCards.Num(), CmdElapsed);
                NextCmd();
                continue;
            }
            return;
        }
        if (Cmd == TEXT("festate"))
        {
            const FString Tag = Arg(1, TEXT("fe"));
            FAlbionFrontEndState Fe;
            Bridge.TryGetFrontEnd(Fe);
            FAlbionSaveState FeSS;
            Bridge.TryGetSaveState(FeSS);
            FAlbionHeroVitals FeVit;
            Bridge.TryGetHeroVitals(FeVit);
            const uint32 HeroGen = (FeVit.Hero != 0u) ? Bridge.GetEntityGender(FeVit.Hero) : 0u;
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][FrontEnd] '%s' | feUp=%d screenKind=%u state=%u feCursor=%d saveCardsOpen=%d saveCardCursor=%d cards=%d saveState=%d | inGame=%d worldActive=%d hero=0x%08X gender=%u"),
                *Tag, Bridge.FrontEndGuiIsUp() ? 1 : 0, Fe.ScreenKind, Fe.State, FrontEndMenuCursor,
                bFrontEndSaveCardsOpen ? 1 : 0, FrontEndSaveCardCursor, CachedSaveCards.Num(), FeSS.Count,
                Bridge.IsInGame() ? 1 : 0, Bridge.WorldIsActive() ? 1 : 0, FeVit.Hero, HeroGen);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("wheel"))
        {
            // wheel <delta> [normalizedX normalizedY]
            const float Delta = FCString::Atof(*Arg(1, TEXT("-1.0")));
            const int32 PrevFe = FrontEndMenuCursor;
            const int32 PrevPause = HighlightedPauseRawIdx;
            const FVector2f Pointer(FCString::Atof(*Arg(2, TEXT("-1"))), FCString::Atof(*Arg(3, TEXT("-1"))));
            HandleBgfMouseWheel(Delta, Pointer);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Wheel] delta=%.2f feCursor(%d->%d) pauseRow(%d->%d) saveCardCursor=%d"),
                Delta, PrevFe, FrontEndMenuCursor, PrevPause, HighlightedPauseRawIdx, FrontEndSaveCardCursor);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("promptaudit"))
        {
            // promptaudit : log the live prompt label for every bound action on the active device, plus real stock strings.
            for (int32 i = 0; i <= static_cast<int32>(EAlbionInputAction::ToggleHelp); ++i)
            {
                const EAlbionInputAction Act = static_cast<EAlbionInputAction>(i);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Prompt] action=%d pc=%s pad=%s active=%s"), i,
                    FAlbionInputBindings::GetActionPromptLabel(Act, false), FAlbionInputBindings::GetActionPromptLabel(Act, true),
                    FAlbionInputBindings::GetActionPromptLabel(Act));
            }
            if (ModHost.IsValid())
            {
                static const uint32 SampleHashes[] = { 0xA860D21Au, 0xE6AEEDB2u, 0xF6E45F77u, 0xEE9DE2B6u, 0x242B7CE1u, 0x09960E7Cu, 0xB9B431DAu, 0x3E918635u };
                for (uint32 H : SampleHashes)
                {
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Prompt] 0x%08X -> %s"), H, *ModHost->ResolveBabelHash(H));
                }
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("bgfnames"))
        {
            // bgfnames <substring> : list hud.bgf nodes whose name/image/text/primitive contains the substring.
            const FString Needle = Arg(1, TEXT("button"));
            // Optional 2nd arg: dump another installed presentation by stem (e.g. `bgfnames Page abilitiesscreen`).
            const FString StemArg = Arg(2, FString());
            TSharedPtr<FAlbionBgfPresentation> OtherDoc;
            if (!StemArg.IsEmpty() && BnkFs.IsValid()) OtherDoc = BgfToldStore.GetOrLoadPresentation(*BnkFs, StemArg);
            const TArray<FAlbionBgfPresentation::FNode>& HudNodes = OtherDoc.IsValid() ? OtherDoc->GetNodes() : HudBgfPresentation.GetNodes();
            int32 Hits = 0;
            for (const FAlbionBgfPresentation::FNode& N : HudNodes)
            {
                if (N.Name.Contains(Needle, ESearchCase::IgnoreCase) || N.ImageName.Contains(Needle, ESearchCase::IgnoreCase) ||
                    N.TextName.Contains(Needle, ESearchCase::IgnoreCase) || N.PrimDescName.Contains(Needle, ESearchCase::IgnoreCase) ||
                    N.Text.TagOrLiteral.Contains(Needle, ESearchCase::IgnoreCase))
                {
                    const FString ParentName = HudNodes.IsValidIndex(N.ParentOrdinal) ? HudNodes[N.ParentOrdinal].Name : FString();
                    const FString GrandName = HudNodes.IsValidIndex(N.ParentOrdinal) && HudNodes.IsValidIndex(HudNodes[N.ParentOrdinal].ParentOrdinal) ? HudNodes[HudNodes[N.ParentOrdinal].ParentOrdinal].Name : FString();
                    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][BgfNames] ord=%d type=%d path=%s/%s/%s image='%s' text='%s' prim='%s' visible=%d op=%.1f rawop=%.1f meter='%s' quad=%d tex='%s' rgb=(%.2f,%.2f,%.2f) tint=%.2f scale=(%.2f,%.2f) pos=(%.1f,%.1f)"),
                        N.Ordinal, static_cast<int32>(N.Type), *GrandName, *ParentName, *N.Name, *N.ImageName, *N.TextName, *N.PrimDescName, N.bVisible ? 1 : 0,
                        N.Opacity, N.RawOpacity, *N.MeterName, N.Quad.bHasQuad ? 1 : 0, *N.Quad.TexturePath, N.Quad.R, N.Quad.G, N.Quad.B, N.Quad.TintAmount,
                        N.ScaleX, N.ScaleY, N.PosX, N.PosY);
                    if (!N.Text.TagOrLiteral.IsEmpty())
                    {
                        UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][BgfNames] ord=%d authored text='%s'"),
                            N.Ordinal, *N.Text.TagOrLiteral.Left(200));
                    }
                    if (++Hits >= 80) break;
                }
            }
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][BgfNames] '%s' -> %d nodes (hud nodes=%d)"), *Needle, Hits, HudNodes.Num());
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("babeldump"))
        {
            // babeldump <substring> : list stock Babel strings containing a tag/word (diagnostics for prompt accuracy).
            if (ModHost.IsValid()) ModHost->DumpBabelContaining(Arg(1, TEXT("rightbutton.img")), 120);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("console"))
        {
            // console <engine console command...> : benchmark A/B attribution (e.g. console ShowFlag.DynamicShadows 0).
            // Disposable-profile QA only; the command text is everything after the verb.
            const int32 SpaceIdx = Line.Find(TEXT(" "));
            const FString ConsoleCmd = SpaceIdx == INDEX_NONE ? FString() : Line.Mid(SpaceIdx + 1).TrimStartAndEnd();
            if (!ConsoleCmd.IsEmpty() && GEngine)
            {
                const bool bHandled = GEngine->Exec(GetWorld(), *ConsoleCmd);
                UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][Console] '%s' handled=%d"), *ConsoleCmd, bHandled ? 1 : 0);
            }
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("perfstart"))
        {
            BeginPerfCapture(Arg(1, TEXT("route")), 0.0);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("perfstop"))
        {
            FinishPerfCapture();
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("feaction"))
        {
            const int32 SpaceIdx = Line.Find(TEXT(" "));
            const FString Act = SpaceIdx == INDEX_NONE ? FString() : Line.Mid(SpaceIdx + 1).TrimStartAndEnd();
            const double NowAct = FPlatformTime::Seconds();
            if (Act.Equals(TEXT("QuickWheel:open"), ESearchCase::IgnoreCase))
            {
                bGuestWheelOpen = true;
                bGuestWheelSubmenu = false;
                GuestWheelSelectedSlot = 0;
            }
            else if (Act.Equals(TEXT("QuickWheel:release"), ESearchCase::IgnoreCase))
            {
                bGuestWheelOpen = false;
                LastWheelOrExpressionSec = NowAct;
                Bridge.PostModCommand(TEXT("release_expression 1"));
                LastExprReleaseCmdAt = NowAct;
            }
            else if (Act.Equals(TEXT("QuickWheel:close"), ESearchCase::IgnoreCase))
            {
                bGuestWheelOpen = false;
                LastWheelOrExpressionSec = NowAct;
                if (bLastExpressionMeterUp)
                {
                    Bridge.PostModCommand(TEXT("release_expression 1"));
                    LastExprReleaseCmdAt = NowAct;
                }
            }
            else if (Act.StartsWith(TEXT("QuickWheel:point:"), ESearchCase::IgnoreCase))
            {
                GuestWheelSelectedSlot = FCString::Atoi(*Act.Mid(17));
            }
            else if (Act.Equals(TEXT("QuickWheel:back"), ESearchCase::IgnoreCase))
            {
                bGuestWheelSubmenu = false;
            }
            const uint32 Q = Bridge.PostFrontEndAction(Act);
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA][FEAction] '%s' -> queue=%u"), *Act, Q);
            NextCmd();
            continue;
        }
        if (Cmd == TEXT("quit"))
        {
            LiveQaLogState(TEXT("final"), 0.0f, TEXT(""));
            LogAudioTelemetry(TEXT("LiveQaScriptComplete"));
            UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Script complete"));
            FPlatformMisc::RequestExit(false);
            ++LiveQaPc;
            return;
        }
        UE_LOG(LogAlbionHost, Warning, TEXT("[LiveQA][Script] unknown command '%s'"), *Line);
        NextCmd();
    }

    // Script exhausted without explicit quit
    UE_LOG(LogAlbionHost, Display, TEXT("[LiveQA] Script exhausted; exiting"));
    FPlatformMisc::RequestExit(false);
}

void AAlbionWorldActor::PumpGuestStep(float DeltaTime)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionGuestStep);
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp()) return;

    // Hold WorldBuildPending while a covered region transition / purge is active so the guest
    // keeps its loading screen / fade until the new region is fully built.
    Bridge.SetWorldBuildPending(IsRegionCovered());
    Bridge.SetTimeBaseFrozen(false);

    const uint32 GuestFrame = Bridge.GetGuestFrame();
    uint64 Unconsumed = 0;
    bool bInFlight = false;
    if (GuestFrame != 0u)
    {
        Bridge.TryGetUnconsumedTimeBaseSteps(Unconsumed, bInFlight);
    }
    bool bWithheld = false;
    const int32 Steps = GuestPacer.Advance(DeltaTime, Unconsumed, bWithheld);

    if (Steps > 0)
    {
        Bridge.AdvanceTimeBase(static_cast<uint32>(Steps));
    }
    else
    {
        Bridge.EndTimeBaseReadWindow();
    }
    Bridge.FrameMark();

    for (int32 i = 0; i < Steps; ++i)
    {
        if (!Bridge.StepGuest())
        {
            UE_LOG(LogAlbionHost, Warning, TEXT("[World] Guest stopped: %s"), *Bridge.GetHostedStatus());
            bGuestBooted = false;
            return;
        }
    }
}

void AAlbionWorldActor::SyncCamera(float DeltaTime)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    FAlbionGuestCamera PrevCam, LiveCam;
    const bool bHasPair = Bridge.TryGetCameraPair(PrevCam, LiveCam);
    if ((!bHasPair && !Bridge.TryGetCamera(LiveCam)) || !GuestCamera) return;

    if (bLiveQaCamOverride)
    {
        // QA-only debug camera (script `cam` command); never active during normal play
        GuestCamera->SetWorldLocationAndRotation(LiveQaCamPos, LiveQaCamRot, false, nullptr, ETeleportType::TeleportPhysics);
        GuestCamera->SetFieldOfView(LiveQaCamFov);
        if (APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
        {
            if (PC->PlayerCameraManager) PC->PlayerCameraManager->SetGameCameraCutThisFrame();
        }
        return;
    }

    const FVector PosUE = FAlbionHostBridge::GuestPosToUnreal(LiveCam.Position);
    const FVector FwdUE = FAlbionHostBridge::GuestDirToUnreal(LiveCam.Forward).GetSafeNormal();
    const FVector UpUE  = FAlbionHostBridge::GuestDirToUnreal(LiveCam.Up).GetSafeNormal();

    if (!PosUE.ContainsNaN() && PosUE.Size() < 1e8 && !FwdUE.IsNearlyZero() && !UpUE.IsNearlyZero())
    {
        const FMatrix Basis = FRotationMatrix::MakeFromXZ(FwdUE, UpUE);
        const FQuat NewRot(Basis);
        const FQuat LastRot = LastValidCameraRot.Quaternion();
        const bool bNewPose = PosUE != LastValidCameraPos || !NewRot.Equals(LastRot, 1e-8);
        const bool bGuestCutFlag = bHasPair && LiveCam.bFlag;
        // The guest can publish the same cut flag for several render frames.
        const bool bNewGuestCut = bGuestCutFlag && (bNewPose || !bLastGuestCameraCutFlag);
        bLastGuestCameraCutFlag = bGuestCutFlag;
        bool bCameraCut = !bHasValidCamera || bNewGuestCut;
        if (bHasValidCamera)
        {
            const double PosJumpCm = FVector::Dist(LastValidCameraPos, PosUE);
            const float AngDeltaDeg = FMath::RadiansToDegrees(LastRot.AngularDistance(NewRot));
            if (bLiveQaMode)
            {
                if (AngDeltaDeg > LiveQaMaxCamAngSnapDeg) LiveQaMaxCamAngSnapDeg = AngDeltaDeg;
                if (PosJumpCm > LiveQaMaxCamPosJumpCm) LiveQaMaxCamPosJumpCm = PosJumpCm;
            }
            if (PosJumpCm > 120.0 || AngDeltaDeg > 18.0f)
            {
                bCameraCut = true;
            }
        }

        // The guest only publishes at 30 Hz. Advance both halves of the camera pose
        // across the same interval. A shorter rotation blend stops the turn halfway
        // through each interval and leaves the camera still until the next guest pose.
        constexpr float GuestCameraPeriod = static_cast<float>(FAlbionGuestPacer::Period);
        const bool bBlendPose = !bCameraCut && bMouseLookCaptured && !IsRegionCovered() &&
            !bLastReticuleActive && !Bridge.IsRangedMouseAimActive();
        if (!bBlendPose)
        {
            CameraBlendStart = PosUE;
            CameraBlendStartRotation = NewRot;
            CameraBlendElapsed = GuestCameraPeriod;
        }
        else if (bNewPose)
        {
            CameraBlendStart = GuestCamera->GetComponentLocation();
            CameraBlendStartRotation = GuestCamera->GetComponentQuat();
            CameraBlendElapsed = 0.0f;
        }
        CameraBlendElapsed = FMath::Min(CameraBlendElapsed + DeltaTime, GuestCameraPeriod);
        const float PositionAlpha = CameraBlendElapsed / GuestCameraPeriod;
        const FVector RenderPosition = FMath::Lerp(CameraBlendStart, PosUE, PositionAlpha);
        const FQuat RenderRotation = FQuat::Slerp(CameraBlendStartRotation, NewRot, PositionAlpha);
        if (bLiveQaMode && !RenderRotation.Equals(NewRot, 1e-6) &&
            !RenderRotation.Equals(GuestCamera->GetComponentQuat(), 1e-6))
        {
            ++LiveQaInterpolatedCameraTurns;
        }
        bHasValidCamera = true;
        LastValidCameraPos = PosUE;
        LastValidCameraRot = NewRot.Rotator();

        float Aspect = 16.0f / 9.0f;
        if (GEngine && GEngine->GameViewport)
        {
            FVector2D ViewportSize;
            GEngine->GameViewport->GetViewportSize(ViewportSize);
            if (ViewportSize.X > 1.0f && ViewportSize.Y > 1.0f)
            {
                Aspect = ViewportSize.X / ViewportSize.Y;
            }
        }

        const float VFovDeg = LiveCam.GetVerticalFovDegrees();
        if (FMath::IsFinite(VFovDeg) && VFovDeg >= 15.0f && VFovDeg <= 140.0f)
        {
            const float HFovRad = 2.0f * FMath::Atan(FMath::Tan(FMath::DegreesToRadians(VFovDeg) * 0.5f) * Aspect);
            LastValidCameraFov = FMath::Clamp(FMath::RadiansToDegrees(HFovRad), 30.0f, 130.0f);
        }

        GuestCamera->SetWorldLocationAndRotation(
            RenderPosition, RenderRotation, false, nullptr,
            bCameraCut ? ETeleportType::TeleportPhysics : ETeleportType::None);
        GuestCamera->SetFieldOfView(LastValidCameraFov);

        if (bCameraCut)
        {
            ++LiveQaCameraCutCount;
            if (APlayerController* PC = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
            {
                if (PC->PlayerCameraManager)
                {
                    PC->PlayerCameraManager->SetGameCameraCutThisFrame();
                }
            }
        }
    }
}

bool AAlbionWorldActor::ProjectGuestPointToNormScreen(const FVector& GuestMeters, float& OutNormX, float& OutNormY, double& OutDepthCm, bool bAllowOffscreenClamp) const
{
    OutNormX = 0.5f;
    OutNormY = 0.5f;
    OutDepthCm = 0.0;
    if (!bHasValidCamera || GuestMeters.ContainsNaN()) return false;

    const FVector WorldUE = FAlbionHostBridge::GuestPosToUnreal(GuestMeters);
    const FVector CameraPosition = GuestCamera ? GuestCamera->GetComponentLocation() : LastValidCameraPos;
    const FRotator CameraRotation = GuestCamera ? GuestCamera->GetComponentRotation() : LastValidCameraRot;
    const FVector Delta = WorldUE - CameraPosition;
    const FRotationMatrix CamMat(CameraRotation);
    const FVector CamFwd   = CamMat.GetUnitAxis(EAxis::X);
    const FVector CamRight = CamMat.GetUnitAxis(EAxis::Y);
    const FVector CamUp    = CamMat.GetUnitAxis(EAxis::Z);

    const double Forward = FVector::DotProduct(Delta, CamFwd);
    if (Forward <= 15.0) return false; // Behind camera or clipped

    float Aspect = 16.0f / 9.0f;
    if (GEngine && GEngine->GameViewport)
    {
        FVector2D ViewportSize;
        GEngine->GameViewport->GetViewportSize(ViewportSize);
        if (ViewportSize.X > 1.0f && ViewportSize.Y > 1.0f)
        {
            Aspect = ViewportSize.X / ViewportSize.Y;
        }
    }

    const double CameraFov = GuestCamera ? GuestCamera->FieldOfView : LastValidCameraFov;
    const double TanHalfHFov = FMath::Tan(FMath::DegreesToRadians(CameraFov * 0.5));
    const double TanHalfVFov = TanHalfHFov / static_cast<double>(Aspect);
    if (TanHalfHFov <= 1e-4 || TanHalfVFov <= 1e-4) return false;

    const double Right = FVector::DotProduct(Delta, CamRight);
    const double Up    = FVector::DotProduct(Delta, CamUp);
    const double NdcX = Right / (Forward * TanHalfHFov);
    const double NdcY = Up    / (Forward * TanHalfVFov);

    OutNormX = static_cast<float>(0.5 + 0.5 * NdcX);
    OutNormY = static_cast<float>(0.5 - 0.5 * NdcY);
    OutDepthCm = Forward;
    if (bAllowOffscreenClamp)
    {
        OutNormX = FMath::Clamp(OutNormX, 0.1f, 0.9f);
        OutNormY = FMath::Clamp(OutNormY, 0.1f, 0.9f);
        return true;
    }
    return (OutNormX >= 0.02f && OutNormX <= 0.98f && OutNormY >= 0.04f && OutNormY <= 0.96f);
}

void AAlbionWorldActor::SyncLevelAndWorld()
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionRegionDispatch);
    if (!BnkFs.IsValid() || !BnkMountDone.IsValid() || !BnkMountDone->Load()) return;

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    FAlbionLevelInfo Lvl;
    if (!Bridge.TryGetCurrentLevel(Lvl) || Lvl.Level.IsEmpty())
    {
        return;
    }

    CurrentLevelName = Lvl.Level;
    CurrentScenarioName = Bridge.GetActiveScenario();
    if (CurrentScenarioName.IsEmpty())
    {
        CurrentScenarioName = Bridge.GetStartScenario();
    }

    const FString RegionKey = FString::Printf(TEXT("%s/%s/%s"), *Lvl.World, *Lvl.Level, *CurrentScenarioName).ToLower();
    if (RegionKey != LoadedRegionKey && !Lvl.World.IsEmpty())
    {
        if (RegionPhase != ERegionPhase::WaitingForCover || PendingRegionKey != RegionKey)
        {
            FAlbionLoadingScreenInfo LoadInfo;
            const bool bLoadUp = Bridge.TryGetLoadingScreen(LoadInfo) && LoadInfo.Screen != 0 && LoadInfo.Fade > 0.01f;
            FLinearColor FadeCol = FLinearColor::Transparent;
            float FadeProg = 0.0f;
            bool bFadeLock = false;
            const bool bFadeUp = Bridge.TryGetScreenFade(FadeCol, FadeProg, bFadeLock) && FadeCol.A > 0.01f;

            const bool bHadPriorRegion = !LoadedRegionKey.IsEmpty() &&
                (TerrainComponents.Num() + EntityComponents.Num() + StaticEntityISMs.Num() + PropISMComponents.Num()) > 0;
            const bool bAlreadyCovered = bLastFrameVisuallyCovered || bLoadUp || (bFadeUp && FadeCol.A >= 0.90f);

            PendingRegionWorld = Lvl.World;
            PendingRegionLevel = Lvl.Level;
            PendingRegionScenario = CurrentScenarioName;
            PendingRegionKey = RegionKey;
            TransitionLabel = FString::Printf(TEXT("%s -> %s"),
                LoadedRegionKey.IsEmpty() ? TEXT("boot") : *LoadedRegionKey, *RegionKey);
            TransitionDetectedAt = FPlatformTime::Seconds();
            TransitionCoverSettledStartAt = 0.0;
            TransitionPostLoadCoveredFrames = 0;
            TransitionPendingNearbyEntities = 0;
            TransitionCoverWaitFrames = 0;
            bTransitionLandedOnVisibleFrame = false;
            TransitionDestroyMs = 0.0;
            TransitionGcMarkMs = 0.0;
            TransitionAssetLoadMs = 0.0;
            TransitionTerrainMs = 0.0;
            TransitionWaterMs = 0.0;
            TransitionPropDecodeMs = 0.0;
            TransitionPropTexMs = 0.0;
            TransitionPropMeshMs = 0.0;
            TransitionPropInstMs = 0.0;
            TransitionSkyMs = 0.0;
            TransitionCoverAfterLoadMs = 0.0;
            TransitionTotalWallMs = 0.0;
            TransitionIncPurgeTotalMs = 0.0;
            TransitionIncPurgeMaxSliceMs = 0.0;
            TransitionIncPurgeSlices = 0;
            TransitionIncPurgeVisibleSlices = 0;
            bTransitionPostLoadCaptureActive = false;
            TransitionPostLoadVisibleFramesMs.Reset();

            Bridge.SetWorldBuildPending(true);
            UE_LOG(LogAlbionHost, Display,
                TEXT("[World][Transition] Detected %s | loading=%d(fade=%.2f) screenFade=%.2f prevCovered=%d worldActive=%d worldReady=%d priorRegion=%d"),
                *TransitionLabel, bLoadUp ? 1 : 0, bLoadUp ? LoadInfo.Fade : 0.0f, bFadeUp ? FadeCol.A : 0.0f,
                bLastFrameVisuallyCovered ? 1 : 0, Bridge.WorldIsActive() ? 1 : 0, Bridge.WorldIsReady() ? 1 : 0, bHadPriorRegion ? 1 : 0);

            if (bHadPriorRegion && !bAlreadyCovered)
            {
                // Present one clean opaque transition cover frame first so teardown/GC NEVER lands on a visible frame.
                RegionPhase = ERegionPhase::WaitingForCover;
                TransitionCoverStartedAt = FPlatformTime::Seconds();
                TransitionCoverWaitFrames = 1;
                return;
            }
            RegionPhase = (IsRegionCovered() || bHadPriorRegion || bAlreadyCovered) ?
                ERegionPhase::UploadingCovered : ERegionPhase::Stable;
            if (bHadPriorRegion || bAlreadyCovered)
            {
                TransitionCoverStartedAt = FPlatformTime::Seconds();
            }
        }
        else if (!bLastFrameVisuallyCovered && TransitionCoverWaitFrames < 2)
        {
            ++TransitionCoverWaitFrames;
            return;
        }

        if (RegionPhase == ERegionPhase::WaitingForCover)
        {
            RegionPhase = ERegionPhase::UploadingCovered;
        }
        LoadedRegionKey = PendingRegionKey;
        LoadRegionAssets(PendingRegionWorld, PendingRegionLevel, PendingRegionScenario);
    }
}

void AAlbionWorldActor::ClearRegionMeshes()
{
    LongRangeStructureModelHashes.Reset();
    PendingSkinWork.Reset();
    if (SkinBatchPhase == ESkinBatchPhase::Computing)
    {
        SkinBatchPhase = ESkinBatchPhase::Retired;
    }

    const double TDestroyStart = FPlatformTime::Seconds();
    const bool bHadRegionObjects =
        (TerrainComponents.Num() + WaterComponents.Num() + PropComponents.Num() + PropISMComponents.Num() +
         EntityComponents.Num() + StaticEntityISMs.Num() + RegionTransientTextures.Num()) > 0;

    for (UMeshComponent* Comp : TerrainComponents)
    {
        if (Comp) Comp->DestroyComponent();
    }
    TerrainComponents.Reset();
    TerrainSplatChunkCount = 0;

    for (UMeshComponent* Comp : WaterComponents)
    {
        if (Comp) Comp->DestroyComponent();
    }
    WaterComponents.Reset();
    RegionStaticMeshes.Reset();
    ActiveWaterBodyCount = 0;

    for (UProceduralMeshComponent* Comp : PropComponents)
    {
        if (Comp) Comp->DestroyComponent();
    }
    PropComponents.Reset();

    for (UInstancedStaticMeshComponent* Comp : PropISMComponents)
    {
        if (Comp) Comp->DestroyComponent();
    }
    PropISMComponents.Reset();
    PropISMModelPaths.Reset();
    TotalStaticPropInstances = 0;

    for (auto& Pair : FxMeshComponents)
    {
        if (Pair.Value) Pair.Value->DestroyComponent();
    }
    FxMeshComponents.Reset();
    ActiveFxMeshCount = 0;

    for (auto& Pair : ParticleComponents)
    {
        if (Pair.Value) Pair.Value->DestroyComponent();
    }
    ParticleComponents.Reset();
    ParticleMaterials.Reset();
    ParticleMaterialKeys.Reset();
    ActiveParticleGroups = 0;
    ActiveParticleQuads = 0;
    ActiveMistVolumeCount = 0;
    TerrainLightmapCount = 0;
    ActiveClothRigs = 0;

    // Destroy pooled local lights cleanly across region swaps
    for (UPointLightComponent* PL : LocalLightPool)
    {
        if (PL) PL->DestroyComponent();
    }
    LocalLightPool.Reset();
    ActiveLocalLightCount = 0;

    for (auto& Pair : EntityComponents)
    {
        if (Pair.Value) Pair.Value->DestroyComponent();
    }
    EntityComponents.Reset();
    for (auto& Pair : StaticEntityISMs)
    {
        if (Pair.Value) Pair.Value->DestroyComponent();
    }
    StaticEntityISMs.Reset();
    for (TPair<uint32, FAlbionStaticEntityInstance>& FadePair : StaticEntityInstances)
    {
        ReleaseStaticEntityFade(FadePair.Value, false);
    }
    StaticEntityInstances.Reset();
    // Keep StaticModelMeshCache and PropStaticMeshCache persistent across region transitions:
    // models are keyed by globally unique BNK hash/path and share persistent MaterialCache/TextureCache,
    // eliminating redundant UStaticMesh rebuilds and GC churn when returning to visited regions.
    EntityLastTransforms.Reset();
    EntityAppearanceSigs.Reset();
    EntityMorphAddresses.Reset();
    EntityRigs.Reset();
    NonVisualRetryAt.Reset();
    ActiveSkinnedRigs = 0;
    TransitionPendingNearbyEntities = 0;

    RegionTransientTextures.Reset();
    RegionDynamicMaterials.Reset();
    WaterDynamicMaterials.Reset();
    LastLoggedLightingRegion.Reset();
    PauseMapKeyPresentation = 0u;
    PauseMapKeyRowCount = 0;
    PauseMapKeyTexts.Reset();
    PauseMapKeyTextures.Reset();

    // Reset lighting/FX/menu sync caches so region transitions & returns never carry stale state
    bHasValidCamera = false;
    LastSkyRecaptureSunRot = FRotator(-999.0f, -999.0f, 0.0f);
    NextLightSyncAt = 0.0;
    NextLocalLightSyncAt = 0.0;
    NextFxSyncAt = 0.0;
    NextParticleSyncAt = 0.0;
    NextEntityAppearanceCheckAt = 0.0;
    PauseFolderStack.Reset();
    CachedPauseRows.Reset();
    HighlightedPauseRawIdx = -1;
    bCheatMenuOpen = false;
    CheatMenuStack.Reset();
    CachedCheatRows.Reset();
    HighlightedCheatRowIdx = -1;

    TransitionDestroyMs = (FPlatformTime::Seconds() - TDestroyStart) * 1000.0;

    // Mark & sweep destroyed prior-region components and reset UE's periodic GC timer during the covered
    // transition WITHOUT forcing a blocking 137-258 ms synchronous full purge (bPerformFullPurge=false).
    // Pending object destruction then drains via bounded incremental purge slices while covered!
    if (bHadRegionObjects && !IsEngineExitRequested() && GetWorld() && !GetWorld()->bIsTearingDown)
    {
        const bool bCoveredNow = bLastFrameVisuallyCovered || IsRegionCovered();
        if (!bCoveredNow)
        {
            bTransitionLandedOnVisibleFrame = true;
        }
        const double TGCStart = FPlatformTime::Seconds();
        CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge=*/false);
        TransitionGcMarkMs = (FPlatformTime::Seconds() - TGCStart) * 1000.0;
        UE_LOG(LogAlbionHost, Display,
            TEXT("[World][Transition] Teardown '%s' | covered=%d destroyMs=%.2f gcMarkMs=%.2f incPurgePending=%d"),
            *TransitionLabel, bCoveredNow ? 1 : 0, TransitionDestroyMs, TransitionGcMarkMs,
            IsIncrementalPurgePending() ? 1 : 0);
    }
}

UTexture2D* AAlbionWorldActor::CreateDecodedTexture2D(const FAlbionDecodedTexture& Dec, bool bSRGB, TextureAddress AddressMode)
{
    const EPixelFormat PF = Dec.GetUnrealPixelFormat();
    if (PF == PF_Unknown || Dec.Width <= 0 || Dec.Height <= 0 || Dec.Mips.Num() == 0)
    {
        return nullptr;
    }
    if (Dec.Format != EAlbionTexFormat::BGRA8 && ((Dec.Width % 4) != 0 || (Dec.Height % 4) != 0))
    {
        return nullptr;
    }

    UTexture2D* Tex = UTexture2D::CreateTransient(Dec.Width, Dec.Height, PF);
    if (!Tex || !Tex->GetPlatformData() || Tex->GetPlatformData()->Mips.Num() == 0)
    {
        return nullptr;
    }

    Tex->SRGB = bSRGB;
    Tex->Filter = TF_Trilinear;
    Tex->AddressX = AddressMode;
    Tex->AddressY = AddressMode;
    Tex->NeverStream = true;

    FTexturePlatformData* PlatformData = Tex->GetPlatformData();
    {
        FTexture2DMipMap& Mip0 = PlatformData->Mips[0];
        const TArray<uint8>& Src0 = Dec.Mips[0].Bytes;
        void* Dst0 = Mip0.BulkData.Lock(LOCK_READ_WRITE);
        const int64 DstSize = Mip0.BulkData.GetBulkDataSize();
        if (Dst0 && DstSize >= Src0.Num())
        {
            FMemory::Memcpy(Dst0, Src0.GetData(), Src0.Num());
            if (DstSize > Src0.Num())
            {
                FMemory::Memzero(static_cast<uint8*>(Dst0) + Src0.Num(), DstSize - Src0.Num());
            }
        }
        Mip0.BulkData.Unlock();
    }

    int32 PrevW = Dec.Width;
    int32 PrevH = Dec.Height;
    for (int32 m = 1; m < Dec.Mips.Num(); ++m)
    {
        const FAlbionDecodedMip& SrcM = Dec.Mips[m];
        const int32 ExpW = FMath::Max(1, PrevW / 2);
        const int32 ExpH = FMath::Max(1, PrevH / 2);
        if (SrcM.Width != ExpW || SrcM.Height != ExpH) break;
        if (Dec.Format != EAlbionTexFormat::BGRA8 && (SrcM.Width < 4 || SrcM.Height < 4 || (SrcM.Width % 4) != 0 || (SrcM.Height % 4) != 0))
        {
            break;
        }
        FTexture2DMipMap* NewMip = new FTexture2DMipMap(SrcM.Width, SrcM.Height, 1);
        NewMip->BulkData.Lock(LOCK_READ_WRITE);
        void* Dst = NewMip->BulkData.Realloc(SrcM.Bytes.Num());
        if (Dst)
        {
            FMemory::Memcpy(Dst, SrcM.Bytes.GetData(), SrcM.Bytes.Num());
        }
        NewMip->BulkData.Unlock();
        PlatformData->Mips.Add(NewMip);
        PrevW = SrcM.Width;
        PrevH = SrcM.Height;
    }

    Tex->UpdateResource();
    return Tex;
}

void AAlbionWorldActor::PreloadTexturesParallel(const TArray<TPair<FString, bool>>& TexRequests)
{
    if (!BnkFs.IsValid() || TexRequests.Num() == 0) return;

    struct FTexWork
    {
        FString Norm;
        FString CacheKey;
        bool bSRGB = true;
        bool bOk = false;
        FAlbionDecodedTexture Dec;
    };

    TArray<FTexWork> Work;
    Work.Reserve(TexRequests.Num());
    TSet<FString> QueuedKeys;

    for (const TPair<FString, bool>& Req : TexRequests)
    {
        if (Req.Key.IsEmpty()) continue;
        FString Norm = FAlbionBnkFileSystem::NormalizeVirtualPath(Req.Key);
        if (Norm.IsEmpty()) continue;
        if (!Norm.EndsWith(TEXT(".tex")))
        {
            Norm += TEXT(".tex");
        }
        if (FailedTextures.Contains(Norm)) continue;
        const FString CacheKey = Norm + (Req.Value ? TEXT("|S") : TEXT("|L"));
        if (TextureCache.Contains(CacheKey) || QueuedKeys.Contains(CacheKey)) continue;
        QueuedKeys.Add(CacheKey);

        FTexWork W;
        W.Norm = MoveTemp(Norm);
        W.CacheKey = CacheKey;
        W.bSRGB = Req.Value;
        Work.Add(MoveTemp(W));
    }

    if (Work.Num() == 0) return;

    FAlbionBnkFileSystem* Fs = BnkFs.Get();
    ParallelFor(Work.Num(), [&](int32 Idx)
    {
        FTexWork& W = Work[Idx];
        TArray<uint8> Bytes;
        bool bRead = Fs->ReadFile(W.Norm, Bytes);
        if (!bRead && W.Norm.StartsWith(TEXT("data/")))
        {
            bRead = Fs->ReadFile(W.Norm.Mid(5), Bytes);
        }
        if (!bRead && !W.Norm.StartsWith(TEXT("textures/")) && !W.Norm.StartsWith(TEXT("data/")))
        {
            bRead = Fs->ReadFile(TEXT("textures/") + W.Norm, Bytes);
        }
        if (!bRead && !W.Norm.StartsWith(TEXT("data/")))
        {
            bRead = Fs->ReadFile(TEXT("data/") + W.Norm, Bytes);
        }
        if (!bRead) return;

        FString Err;
        if (FAlbionTexDecoder::Decode(Bytes, W.Dec, Err) && W.Dec.Mips.Num() > 0)
        {
            W.bOk = true;
        }
    });

    for (const FTexWork& W : Work)
    {
        if (!W.bOk)
        {
            FailedTextures.Add(W.Norm);
            continue;
        }
        if (UTexture2D* Tex = CreateDecodedTexture2D(W.Dec, W.bSRGB, TA_Wrap))
        {
            TextureCache.Add(W.CacheKey, Tex);
            TextureCutoutFlags.Add(W.Norm, W.Dec.bHasCutoutAlpha);
        }
        else
        {
            FailedTextures.Add(W.Norm);
        }
    }
}

UTexture2D* AAlbionWorldActor::GetOrLoadTexture(const FString& TexturePath, bool bSRGB, bool& bOutCutoutAlpha)
{
    bOutCutoutAlpha = false;
    if (TexturePath.IsEmpty() || !BnkFs.IsValid()) return nullptr;

    FString Norm = FAlbionBnkFileSystem::NormalizeVirtualPath(TexturePath);
    if (Norm.IsEmpty()) return nullptr;
    if (!Norm.EndsWith(TEXT(".tex")))
    {
        Norm += TEXT(".tex");
    }

    const FString CacheKey = Norm + (bSRGB ? TEXT("|S") : TEXT("|L"));
    if (FailedTextures.Contains(Norm)) return nullptr;
    if (TObjectPtr<UTexture2D>* Cached = TextureCache.Find(CacheKey))
    {
        if (const bool* CutFlag = TextureCutoutFlags.Find(Norm))
        {
            bOutCutoutAlpha = *CutFlag;
        }
        return Cached->Get();
    }

    TArray<uint8> Bytes;
    bool bRead = BnkFs->ReadFile(Norm, Bytes);
    if (!bRead && Norm.StartsWith(TEXT("data/")))
    {
        bRead = BnkFs->ReadFile(Norm.Mid(5), Bytes);
    }
    if (!bRead && !Norm.StartsWith(TEXT("textures/")) && !Norm.StartsWith(TEXT("data/")))
    {
        bRead = BnkFs->ReadFile(TEXT("textures/") + Norm, Bytes);
    }
    if (!bRead && !Norm.StartsWith(TEXT("data/")))
    {
        bRead = BnkFs->ReadFile(TEXT("data/") + Norm, Bytes);
    }
    if (!bRead)
    {
        FailedTextures.Add(Norm);
        return nullptr;
    }

    FAlbionDecodedTexture Dec;
    FString Err;
    if (!FAlbionTexDecoder::Decode(Bytes, Dec, Err) || Dec.Mips.Num() == 0)
    {
        FailedTextures.Add(Norm);
        return nullptr;
    }

    UTexture2D* Tex = CreateDecodedTexture2D(Dec, bSRGB, TA_Wrap);
    if (!Tex)
    {
        FailedTextures.Add(Norm);
        return nullptr;
    }

    TextureCache.Add(CacheKey, Tex);
    TextureCutoutFlags.Add(Norm, Dec.bHasCutoutAlpha);
    bOutCutoutAlpha = Dec.bHasCutoutAlpha;
    return Tex;
}

UMaterialInterface* AAlbionWorldActor::GetOrCreateMaterialForSection(
    const FString& DiffusePath,
    const FString& NormalPath,
    const FString& SpecularPath,
    const FString& EmissivePath,
    float EmissiveScale,
    bool bForceMasked,
    bool bAllowCutout,
    bool bFade)
{
    if (!SurfaceMaterial) return nullptr;
    if (bFade && (!SurfaceFadeMaterial || !MaskedFadeMaterial)) bFade = false;
    if (DiffusePath.IsEmpty() && NormalPath.IsEmpty() && SpecularPath.IsEmpty() && EmissivePath.IsEmpty())
    {
        return bFade ? SurfaceFadeMaterial.Get() : SurfaceMaterial.Get();
    }

    bool bCutout = false;
    UTexture2D* DiffTex = DiffusePath.IsEmpty() ? nullptr : GetOrLoadTexture(DiffusePath, true, bCutout);
    if (!DiffTex && NormalPath.IsEmpty() && SpecularPath.IsEmpty() && EmissivePath.IsEmpty())
    {
        return bFade ? SurfaceFadeMaterial.Get() : SurfaceMaterial.Get();
    }

    const bool bUseMasked = (bForceMasked || (bAllowCutout && bCutout)) && MaskedMaterial != nullptr;
    const int32 EmQ = FMath::RoundToInt(FMath::Clamp(EmissiveScale, 0.0f, 10.0f) * 10.0f);
    const FString CacheKey = FString::Printf(TEXT("%s|%s|%s|%s|%d|%c"),
        *FAlbionBnkFileSystem::NormalizeVirtualPath(DiffusePath),
        *FAlbionBnkFileSystem::NormalizeVirtualPath(NormalPath),
        *FAlbionBnkFileSystem::NormalizeVirtualPath(SpecularPath),
        *FAlbionBnkFileSystem::NormalizeVirtualPath(EmissivePath),
        EmQ,
        bUseMasked ? (bFade ? TEXT('m') : TEXT('M')) : (bFade ? TEXT('o') : TEXT('O')));

    if (TObjectPtr<UMaterialInstanceDynamic>* Cached = MaterialCache.Find(CacheKey))
    {
        return Cached->Get();
    }

    UMaterialInterface* BaseMat = bFade ? (bUseMasked ? MaskedFadeMaterial.Get() : SurfaceFadeMaterial.Get())
                                        : (bUseMasked ? MaskedMaterial.Get() : SurfaceMaterial.Get());
    UMaterialInstanceDynamic* Mid = UMaterialInstanceDynamic::Create(BaseMat, this);
    if (!Mid) return BaseMat;
    if (!bFade)
    {
        FAlbionMatArgs& Args = MatArgsByMaterial.FindOrAdd(Mid);
        Args.Diff = DiffusePath; Args.Norm = NormalPath; Args.Spec = SpecularPath; Args.Emis = EmissivePath;
        Args.EmScale = EmissiveScale; Args.bForceMasked = bForceMasked; Args.bAllowCutout = bAllowCutout;
    }

    Mid->SetTextureParameterValue(TEXT("BaseColorTex"), DiffTex ? DiffTex : DefaultWhiteTex.Get());
    Mid->SetVectorParameterValue(TEXT("TintColor"), FLinearColor::White);

    bool bDummyCut = false;
    UTexture2D* NormTex = NormalPath.IsEmpty() ? nullptr : GetOrLoadTexture(NormalPath, false, bDummyCut);
    if (NormTex)
    {
        Mid->SetTextureParameterValue(TEXT("NormalTex"), NormTex);
        Mid->SetScalarParameterValue(TEXT("HasNormalTex"), 1.0f);
    }
    else
    {
        Mid->SetTextureParameterValue(TEXT("NormalTex"), DefaultFlatNormalTex.Get());
        Mid->SetScalarParameterValue(TEXT("HasNormalTex"), 0.0f);
    }

    UTexture2D* SpecTex = SpecularPath.IsEmpty() ? nullptr : GetOrLoadTexture(SpecularPath, false, bDummyCut);
    if (SpecTex)
    {
        Mid->SetTextureParameterValue(TEXT("SpecularTex"), SpecTex);
        Mid->SetScalarParameterValue(TEXT("HasSpecularTex"), 1.0f);
    }
    else
    {
        Mid->SetScalarParameterValue(TEXT("HasSpecularTex"), 0.0f);
    }

    UTexture2D* EmisTex = EmissivePath.IsEmpty() ? nullptr : GetOrLoadTexture(EmissivePath, true, bDummyCut);
    if (EmisTex)
    {
        Mid->SetTextureParameterValue(TEXT("EmissiveTex"), EmisTex);
        Mid->SetScalarParameterValue(TEXT("EmissiveScale"), FMath::Clamp(EmissiveScale > 0.01f ? EmissiveScale : 1.0f, 0.25f, 8.0f));
    }
    else
    {
        Mid->SetTextureParameterValue(TEXT("EmissiveTex"), DefaultBlackTex.Get());
        Mid->SetScalarParameterValue(TEXT("EmissiveScale"), 0.0f);
    }

    MaterialCache.Add(CacheKey, Mid);
    return Mid;
}

void AAlbionWorldActor::LoadRegionAssets(const FString& WorldName, const FString& LevelName, const FString& ScenarioName)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionLoadRegionAssets);
    ClearRegionMeshes();
    const double StartLoadSec = FPlatformTime::Seconds();
    UE_LOG(LogAlbionHost, Display, TEXT("[World] Loading region assets for %s / %s (scenario=%s)"),
        *WorldName, *LevelName, *ScenarioName);

    const FString WorldLow = WorldName.ToLower();
    const FString LevelLow = LevelName.ToLower();
    const FString LevelPrefix = FString::Printf(TEXT("worlds/%s/%s/"), *WorldLow, *LevelLow);

    // The Spire's assembled architecture has origins well beyond the dock's normal entity radius.
    if (LevelLow == TEXT("tatteredspire"))
    {
        for (const TCHAR* Group : { TEXT("pieces"), TEXT("structures") })
        {
            TArray<FString> ModelPaths;
            BnkFs->FindFiles(FString::Printf(TEXT("art/environment/regions/the_spire/%s/"), Group), TEXT(".mdl"), ModelPaths);
            for (const FString& ModelPath : ModelPaths)
            {
                LongRangeStructureModelHashes.Add(FAlbionBnkFileSystem::HashResourcePath(ModelPath));
            }
        }
    }

    // 1. Resolve scenario manifest (.list)
    FAlbionScenarioManifest Manifest;
    FString ManifestPathUsed;
    TArray<FString> ScenarioCandidates;
    if (!ScenarioName.IsEmpty()) ScenarioCandidates.AddUnique(ScenarioName.ToLower());
    ScenarioCandidates.AddUnique(TEXT("defaultscenario"));

    for (const FString& Cand : ScenarioCandidates)
    {
        const FString ListPath = FString::Printf(TEXT("worlds/%s/%s/%s/%s.list"), *WorldLow, *LevelLow, *Cand, *Cand);
        TArray<uint8> ListBytes;
        if (BnkFs->ReadFile(ListPath, ListBytes) && FAlbionAssetDecoders::ParseScenarioManifest(ListBytes, Manifest))
        {
            ManifestPathUsed = ListPath;
            break;
        }
    }

    // 2. Select exact scenario .engine_level
    FString SelectedEngineLevelPath;
    FAlbionDecodedLevelFile DecLevel;
    bool bHaveEngineLevel = false;

    for (const FString& ElLine : Manifest.EngineLevelPaths)
    {
        TArray<uint8> ElBytes;
        FString Err;
        if (BnkFs->ReadFile(ElLine, ElBytes) && FAlbionAssetDecoders::DecodeEngineLevelFile(ElBytes, DecLevel, Err))
        {
            SelectedEngineLevelPath = ElLine;
            bHaveEngineLevel = true;
            break;
        }
    }
    if (!bHaveEngineLevel)
    {
        TArray<FString> AllElFiles;
        BnkFs->FindFiles(LevelPrefix, TEXT(".engine_level"), AllElFiles);
        AllElFiles.Sort([&](const FString& A, const FString& B)
        {
            const bool AMatch = (!ScenarioName.IsEmpty() && A.Contains(ScenarioName.ToLower())) || A.Contains(TEXT("defaultscenario"));
            const bool BMatch = (!ScenarioName.IsEmpty() && B.Contains(ScenarioName.ToLower())) || B.Contains(TEXT("defaultscenario"));
            if (AMatch != BMatch) return AMatch;
            return A < B;
        });
        for (const FString& ElPath : AllElFiles)
        {
            TArray<uint8> ElBytes;
            FString Err;
            if (BnkFs->ReadFile(ElPath, ElBytes) && FAlbionAssetDecoders::DecodeEngineLevelFile(ElBytes, DecLevel, Err))
            {
                SelectedEngineLevelPath = ElPath;
                bHaveEngineLevel = true;
                break;
            }
        }
    }

    if (bHaveEngineLevel)
    {
        int32 StaticBlockCount = 0, FoliageBlockCount = 0;
        for (const FAlbionLevelPropBlock& B : DecLevel.PropBlocks)
        {
            if (B.bIsFoliage) ++FoliageBlockCount; else ++StaticBlockCount;
        }
        UE_LOG(LogAlbionHost, Display,
            TEXT("[World] EngineLevel '%s' v%u entries=%u stoppedAtType=%u | hf=%d water=%d mist=%d | blocks: %d static, %d foliage"),
            *SelectedEngineLevelPath, DecLevel.Version, DecLevel.EntryCount, DecLevel.StoppedAtType,
            DecLevel.HeightfieldPaths.Num(), DecLevel.WaterPaths.Num(), DecLevel.MistPaths.Num(),
            StaticBlockCount, FoliageBlockCount);
    }

    // 3. Resolve playable .ghf heightfields AND vista .ehf heightfields
    TMap<FString, FString> ManifestGhfByStem;
    for (const FString& GhfLine : Manifest.GhfPaths)
    {
        if (BnkFs->FileExists(GhfLine))
        {
            ManifestGhfByStem.Add(FAlbionAssetDecoders::GetPathStem(GhfLine), GhfLine);
        }
    }

    TMap<FString, FString> EhfByStem;
    if (bHaveEngineLevel)
    {
        for (const FString& EhfPath : DecLevel.HeightfieldPaths)
        {
            EhfByStem.Add(FAlbionAssetDecoders::GetPathStem(EhfPath), EhfPath);
        }
    }

    TArray<FString> SelectedGhfPaths;
    TSet<FString> LoadedFieldStems;
    if (bHaveEngineLevel && DecLevel.HeightfieldPaths.Num() > 0)
    {
        for (const FString& EhfPath : DecLevel.HeightfieldPaths)
        {
            const FString Stem = FAlbionAssetDecoders::GetPathStem(EhfPath);
            if (const FString* StatedGhf = ManifestGhfByStem.Find(Stem))
            {
                SelectedGhfPaths.AddUnique(*StatedGhf);
            }
        }
    }
    if (SelectedGhfPaths.Num() == 0 && Manifest.GhfPaths.Num() > 0)
    {
        for (const FString& GhfLine : Manifest.GhfPaths)
        {
            if (BnkFs->FileExists(GhfLine))
            {
                SelectedGhfPaths.AddUnique(GhfLine);
            }
        }
    }
    if (SelectedGhfPaths.Num() == 0)
    {
        TArray<FString> AllGhfs;
        BnkFs->FindFiles(LevelPrefix, TEXT(".ghf"), AllGhfs);
        for (const FString& GhfPath : AllGhfs)
        {
            if (GhfPath.Contains(TEXT("defaultscenario")) || (!ScenarioName.IsEmpty() && GhfPath.Contains(ScenarioName.ToLower())))
            {
                SelectedGhfPaths.Add(GhfPath);
                break;
            }
        }
        if (SelectedGhfPaths.Num() == 0 && AllGhfs.Num() > 0)
        {
            SelectedGhfPaths.Add(AllGhfs[0]);
        }
    }

    // 3b. Load baked terrain lightmaps (.lmp) for this level/scenario
    FAlbionLightmapContainer LevelLightmaps;
    bool bHaveLmp = false;
    FString LmpPathUsed;
    {
        TArray<FString> LmpCandidates;
        for (const FString& GdbPath : Manifest.GdbPaths)
        {
            int32 DotIdx = INDEX_NONE;
            if (GdbPath.FindLastChar(TEXT('.'), DotIdx))
            {
                LmpCandidates.AddUnique(GdbPath.Left(DotIdx) + TEXT(".lmp"));
            }
        }
        if (!SelectedEngineLevelPath.IsEmpty())
        {
            int32 DotIdx = INDEX_NONE;
            if (SelectedEngineLevelPath.FindLastChar(TEXT('.'), DotIdx))
            {
                LmpCandidates.AddUnique(SelectedEngineLevelPath.Left(DotIdx) + TEXT(".lmp"));
            }
        }
        TArray<FString> AllLmps;
        BnkFs->FindFiles(LevelPrefix, TEXT(".lmp"), AllLmps);
        for (const FString& P : AllLmps) LmpCandidates.AddUnique(P);

        for (const FString& LmpPath : LmpCandidates)
        {
            TArray<uint8> LmpBytes;
            bool bReadLmp = BnkFs->ReadFile(LmpPath, LmpBytes);
            if (!bReadLmp && !LmpPath.StartsWith(TEXT("data/")))
            {
                bReadLmp = BnkFs->ReadFile(TEXT("data/") + LmpPath, LmpBytes);
            }
            FString LmpErr;
            if (bReadLmp && FAlbionAssetDecoders::DecodeLmpFile(LmpBytes, LevelLightmaps, LmpErr))
            {
                bHaveLmp = true;
                LmpPathUsed = LmpPath;
                UE_LOG(LogAlbionHost, Display, TEXT("[World] Decoded baked lightmaps '%s' (v%u, terrainLightmaps=%d)"),
                    *LmpPath, LevelLightmaps.Version, LevelLightmaps.TerrainLightmaps.Num());
                break;
            }
        }
    }

    TArray<FAlbionHeightfield> LoadedGroundFields;

    auto SpawnHeightfieldMesh = [&](const FAlbionHeightfield& Field, const FString& Stem, bool bAllowSplat)
    {
        FString EhfPath;
        if (const FString* Found = EhfByStem.Find(Stem)) EhfPath = *Found;
        else if (bHaveEngineLevel && DecLevel.HeightfieldPaths.Num() > 0) EhfPath = DecLevel.HeightfieldPaths[0];

        // Resolve matching baked terrain lightmap texture from .lmp by exact 64-bit LmKey or sample-grid match
        UTexture2D* FieldLightmapTex = nullptr;
        if (bHaveLmp)
        {
            const FAlbionTerrainLightmap* MatchedLm = nullptr;
            if (bHaveEngineLevel)
            {
                if (const uint64* KeyPtr = DecLevel.HeightfieldLightmapKeys.Find(Stem))
                {
                    MatchedLm = LevelLightmaps.TerrainLightmaps.Find(*KeyPtr);
                }
            }
            if (!MatchedLm)
            {
                for (const auto& Pair : LevelLightmaps.TerrainLightmaps)
                {
                    if (static_cast<int32>(Pair.Value.SamplesX) == Field.Width &&
                        static_cast<int32>(Pair.Value.SamplesY) == Field.Height)
                    {
                        MatchedLm = &Pair.Value;
                        break;
                    }
                }
            }
            if (MatchedLm && MatchedLm->Blob.Num() > 0)
            {
                FAlbionDecodedTexture DecLm;
                FString LmTexErr;
                if (FAlbionTexDecoder::Decode(MatchedLm->Blob, DecLm, LmTexErr))
                {
                    FieldLightmapTex = CreateDecodedTexture2D(DecLm, true, TA_Clamp);
                    if (FieldLightmapTex)
                    {
                        RegionTransientTextures.Add(FieldLightmapTex);
                        ++TerrainLightmapCount;
                        UE_LOG(LogAlbionHost, Display, TEXT("[World] Bound .lmp terrain lightmap for '%s' (%dx%d texels, key=0x%llX)"),
                            *Stem, DecLm.Width, DecLm.Height, static_cast<unsigned long long>(MatchedLm->Key));
                    }
                }
            }
        }

        FAlbionEhfSplatData Splat;
        bool bHaveSplat = false;
        TArray<uint8> EhfBytes;
        if (!EhfPath.IsEmpty() && BnkFs->ReadFile(EhfPath, EhfBytes))
        {
            FString SplatErr;
            if (bAllowSplat && TerrainSplatMaterial && FAlbionAssetDecoders::DecodeEhfSplatData(EhfBytes, Splat, SplatErr))
            {
                bHaveSplat = true;
                UE_LOG(LogAlbionHost, Display,
                    TEXT("[World] Decoded EHF splat '%s': %d LOD materials, %dx%d chunks, %dx%d weight grid"),
                    *EhfPath, Splat.Lods.Num(), Splat.ChunkWidth, Splat.ChunkHeight, Splat.WeightWidth, Splat.WeightHeight);
            }
        }

        // Resolve fallback single-layer opaque material if splat is unavailable
        UMaterialInterface* FallbackMat = SurfaceMaterial.Get();
        float FallbackUvTileMeters = 0.0f;
        if (!bHaveSplat && EhfBytes.Num() > 0)
        {
            FString BaseDiff;
            float RawScale = 0.0f;
            if (FAlbionAssetDecoders::ExtractEhfBaseDiffuse(EhfBytes, BaseDiff, RawScale) && !BaseDiff.IsEmpty())
            {
                // Strictly opaque (bAllowCutout = false) so terrain NEVER gets alpha-clipped holes!
                FallbackMat = GetOrCreateMaterialForSection(BaseDiff, TEXT(""), TEXT(""), TEXT(""), 0.0f, false, false);
                if (RawScale > 0.01f && RawScale < 1.0f) FallbackUvTileMeters = FMath::Clamp(1.0f / RawScale, 2.0f, 24.0f);
                else if (RawScale >= 1.0f && RawScale <= 32.0f) FallbackUvTileMeters = RawScale;
                else FallbackUvTileMeters = 8.0f;
            }
        }

        constexpr int32 ChunkCells = 64;
        struct FChunkJob
        {
            int32 CX = 0, EndX = 0, CY = 0, EndY = 0;
            bool bBakedSplat = false;
            FAlbionChunkSplatBake Bake;
            FAlbionMeshSection Sec;
            FMeshDescription MD; // filled on the worker when static terrain meshes are on
        };
        TArray<FChunkJob> ChunkJobs;
        for (int32 cy = 0; cy < Field.Height - 1; cy += ChunkCells)
        {
            const int32 EndY = FMath::Min(Field.Height - 1, cy + ChunkCells);
            for (int32 cx = 0; cx < Field.Width - 1; cx += ChunkCells)
            {
                const int32 EndX = FMath::Min(Field.Width - 1, cx + ChunkCells);
                FChunkJob J;
                J.CX = cx; J.EndX = EndX; J.CY = cy; J.EndY = EndY;
                ChunkJobs.Add(J);
            }
        }

        // Parallel terrain splat weight baking & chunk geometry build
        ParallelFor(ChunkJobs.Num(), [&](int32 Idx)
        {
            FChunkJob& J = ChunkJobs[Idx];
            if (bHaveSplat && FAlbionAssetDecoders::BakeChunkSplatWeights(Splat, Field, J.CX, J.EndX, J.CY, J.EndY, J.Bake))
            {
                J.bBakedSplat = true;
                FAlbionAssetDecoders::BuildTerrainChunkMesh(Field, J.CX, J.EndX, J.CY, J.EndY, J.Sec, 0.0f, /*bChunkLocalUv0=*/true);
            }
            else
            {
                FAlbionAssetDecoders::BuildTerrainChunkMesh(Field, J.CX, J.EndX, J.CY, J.EndY, J.Sec, FallbackUvTileMeters, false);
            }
            if (bUseStaticTerrainMeshes)
            {
                TArray<const FAlbionMeshSection*> Secs = { &J.Sec };
                TArray<int32> Used;
                if (!FillRuntimeMeshDescription(J.MD, Secs, Used)) J.MD.Empty();
            }
        });

        // Preload terrain splat layer textures in parallel before material binding
        if (bHaveSplat)
        {
            TArray<TPair<FString, bool>> TerrainTexReqs;
            for (const FAlbionEhfLodMaterial& LM : Splat.Lods)
            {
                if (!LM.BaseDiffuse.IsEmpty()) TerrainTexReqs.Add({ LM.BaseDiffuse, true });
                if (!LM.BaseNormal.IsEmpty()) TerrainTexReqs.Add({ LM.BaseNormal, false });
                if (!LM.DetailDiffuse.IsEmpty()) TerrainTexReqs.Add({ LM.DetailDiffuse, true });
                if (!LM.DetailNormal.IsEmpty()) TerrainTexReqs.Add({ LM.DetailNormal, false });
            }
            PreloadTexturesParallel(TerrainTexReqs);
        }

        for (FChunkJob& J : ChunkJobs)
        {
            UMaterialInterface* ChunkMat = FallbackMat;
            if (J.bBakedSplat)
            {
                UTexture2D* WeightTex = CreateTransientBgraTexture(J.Bake.TextureSize, J.Bake.TextureSize, J.Bake.BgraWeightPixels, false, TA_Clamp);
                UMaterialInstanceDynamic* Mid = WeightTex ? UMaterialInstanceDynamic::Create(TerrainSplatMaterial, this) : nullptr;
                if (Mid && WeightTex)
                {
                    RegionTransientTextures.Add(WeightTex);
                    RegionDynamicMaterials.Add(Mid);
                    Mid->SetTextureParameterValue(TEXT("WeightMapTex"), WeightTex);

                    float Scales[4] = { 0.125f, 0.125f, 0.125f, 0.125f };
                    float CliffMask[4] = {};
                    bool bAnyNormal = false;
                    static const FName DiffNames[4] = { TEXT("Layer0Tex"), TEXT("Layer1Tex"), TEXT("Layer2Tex"), TEXT("Layer3Tex") };
                    static const FName NormNames[4] = { TEXT("Layer0Normal"), TEXT("Layer1Normal"), TEXT("Layer2Normal"), TEXT("Layer3Normal") };

                    UTexture2D* FirstValidDiff = nullptr;
                    for (int32 s = 0; s < 4; ++s)
                    {
                        const int32 MIdx = FMath::Clamp(J.Bake.MaterialIndices[s], 0, Splat.Lods.Num() - 1);
                        const FAlbionEhfLodMaterial& LM = Splat.Lods[MIdx];
                        const bool bDet = J.Bake.bIsDetailLayer[s];
                        const FString& DPath = (bDet && !LM.DetailDiffuse.IsEmpty()) ? LM.DetailDiffuse : LM.BaseDiffuse;
                        const FString& NPath = (bDet && !LM.DetailNormal.IsEmpty()) ? LM.DetailNormal : LM.BaseNormal;
                        Scales[s] = bDet ? LM.DetailTileScale : LM.BaseTileScale;

                        bool bCut = false;
                        UTexture2D* DTex = DPath.IsEmpty() ? nullptr : GetOrLoadTexture(DPath, true, bCut);
                        if (DTex && !FirstValidDiff) FirstValidDiff = DTex;
                        Mid->SetTextureParameterValue(DiffNames[s], DTex ? DTex : (FirstValidDiff ? FirstValidDiff : DefaultWhiteTex.Get()));

                        const bool bProjectCliff = bDet && DTex && !LM.DetailDiffuse.IsEmpty();
                        if (bProjectCliff)
                        {
                            CliffMask[s] = 1.0f;
                            Mid->SetTextureParameterValue(TEXT("CliffTex"), DTex);
                            Mid->SetScalarParameterValue(TEXT("CliffTileScale"), Scales[s]);
                        }

                        // Cliff projection uses the surface normal. The original
                        // planar normal map would reintroduce stretched lighting.
                        UTexture2D* NTex = (bProjectCliff || NPath.IsEmpty()) ? nullptr : GetOrLoadTexture(NPath, false, bCut);
                        if (NTex) bAnyNormal = true;
                        Mid->SetTextureParameterValue(NormNames[s], NTex ? NTex : DefaultFlatNormalTex.Get());
                    }

                    Mid->SetVectorParameterValue(TEXT("LayerTileScales"), FLinearColor(Scales[0], Scales[1], Scales[2], Scales[3]));
                    Mid->SetVectorParameterValue(TEXT("CliffLayerMask"), FLinearColor(CliffMask[0], CliffMask[1], CliffMask[2], CliffMask[3]));
                    Mid->SetScalarParameterValue(TEXT("HasLayerNormals"), bAnyNormal ? 1.0f : 0.0f);
                    if (FieldLightmapTex)
                    {
                        const float DenW = static_cast<float>(FMath::Max(1, Field.Width - 1));
                        const float DenH = static_cast<float>(FMath::Max(1, Field.Height - 1));
                        const float U0 = static_cast<float>(J.CX) / DenW;
                        const float V0 = static_cast<float>(J.CY) / DenH;
                        const float US = static_cast<float>(J.EndX - J.CX) / DenW;
                        const float VS = static_cast<float>(J.EndY - J.CY) / DenH;
                        Mid->SetTextureParameterValue(TEXT("LightmapTex"), FieldLightmapTex);
                        Mid->SetVectorParameterValue(TEXT("LightmapRect"), FLinearColor(U0, V0, US, VS));
                        Mid->SetScalarParameterValue(TEXT("LightmapStrength"), 0.65f);
                    }
                    else
                    {
                        Mid->SetTextureParameterValue(TEXT("LightmapTex"), DefaultWhiteTex.Get());
                        Mid->SetScalarParameterValue(TEXT("LightmapStrength"), 0.0f);
                    }
                    ChunkMat = Mid;
                    ++TerrainSplatChunkCount;
                }
                else
                {
                    FAlbionAssetDecoders::BuildTerrainChunkMesh(Field, J.CX, J.EndX, J.CY, J.EndY, J.Sec, FallbackUvTileMeters, false);
                    J.MD.Empty(); // geometry changed: the worker-filled description is stale
                }
            }

            // Static terrain: runtime static mesh with cached draw commands (procedural fallback inside).
            const FMeshDescription* ChunkMD = J.MD.Triangles().Num() > 0 ? &J.MD : nullptr;
            if (UMeshComponent* ChunkComp = SpawnStaticRegionMesh(J.Sec, ChunkMat, /*bCastShadow=*/true, ChunkMD))
            {
                TerrainComponents.Add(ChunkComp);
            }
        }
    };

    const double TTerrainStart = FPlatformTime::Seconds();
    int32 LoadedFields = 0;
    for (const FString& GhfPath : SelectedGhfPaths)
    {
        TArray<uint8> Bytes;
        FAlbionHeightfield Field;
        FString Err;
        if (BnkFs->ReadFile(GhfPath, Bytes) && FAlbionAssetDecoders::DecodeGhfHeightfield(Bytes, Field, Err))
        {
            const FString Stem = FAlbionAssetDecoders::GetPathStem(GhfPath);
            LoadedFieldStems.Add(Stem);
            SpawnHeightfieldMesh(Field, Stem, true);
            LoadedGroundFields.Add(MoveTemp(Field));
            ++LoadedFields;
            UE_LOG(LogAlbionHost, Display, TEXT("[World] Loaded stated GHF %s (%dx%d origin=(%.1f,%.1f) h=[%.1f..%.1f])"),
                *GhfPath, LoadedGroundFields.Last().Width, LoadedGroundFields.Last().Height,
                LoadedGroundFields.Last().OriginX, LoadedGroundFields.Last().OriginY,
                LoadedGroundFields.Last().MinHeight, LoadedGroundFields.Last().MaxHeight);
        }
    }

    // Also load any additional stated .ehf heightfields (e.g., vista / distant cliffs / sea basins)
    // whose stem was not already covered by a playable .ghf!
    if (bHaveEngineLevel)
    {
        for (const FString& EhfPath : DecLevel.HeightfieldPaths)
        {
            const FString Stem = FAlbionAssetDecoders::GetPathStem(EhfPath);
            if (LoadedFieldStems.Contains(Stem)) continue;
            TArray<uint8> EhfBytes;
            FAlbionHeightfield Field;
            FString Err;
            if (BnkFs->ReadFile(EhfPath, EhfBytes) && FAlbionAssetDecoders::DecodeEhfHeightfield(EhfBytes, Field, Err))
            {
                LoadedFieldStems.Add(Stem);
                SpawnHeightfieldMesh(Field, Stem, true);
                LoadedGroundFields.Add(MoveTemp(Field));
                ++LoadedFields;
                UE_LOG(LogAlbionHost, Display, TEXT("[World] Loaded vista/secondary EHF %s (%dx%d spacing=%.1f origin=(%.1f,%.1f) h=[%.1f..%.1f])"),
                    *EhfPath, LoadedGroundFields.Last().Width, LoadedGroundFields.Last().Height,
                    LoadedGroundFields.Last().Spacing, LoadedGroundFields.Last().OriginX, LoadedGroundFields.Last().OriginY,
                    LoadedGroundFields.Last().MinHeight, LoadedGroundFields.Last().MaxHeight);
            }
        }
    }
    TransitionTerrainMs = (FPlatformTime::Seconds() - TTerrainStart) * 1000.0;

    // 4. Decode and spawn Water surfaces (.water files from .engine_level type-5 + folder fallback)
    const double TWaterStart = FPlatformTime::Seconds();
    TArray<FString> WaterPathsToLoad;
    if (bHaveEngineLevel)
    {
        WaterPathsToLoad = DecLevel.WaterPaths;
    }
    if (WaterPathsToLoad.Num() == 0)
    {
        BnkFs->FindFiles(LevelPrefix, TEXT(".water"), WaterPathsToLoad);
    }

    struct FWaterBodyJob
    {
        FAlbionWaterBody Body;
        FAlbionMeshSection WaterSec;
        int32 MaskW = 0, MaskH = 0;
        TArray<uint8> MaskBgra;
        bool bOk = false;
        FMeshDescription MD; // filled on the worker when static region meshes are on
    };
    TArray<FWaterBodyJob> WaterJobs;
    for (const FString& WPath : WaterPathsToLoad)
    {
        TArray<uint8> WBytes;
        FString NormW = FAlbionBnkFileSystem::NormalizeVirtualPath(WPath);
        bool bReadW = BnkFs->ReadFile(NormW, WBytes);
        if (!bReadW && NormW.StartsWith(TEXT("data/"))) bReadW = BnkFs->ReadFile(NormW.Mid(5), WBytes);
        if (!bReadW) continue;

        FAlbionWaterScene WScene;
        FString WErr;
        if (!FAlbionAssetDecoders::DecodeWaterFile(WBytes, WScene, WErr)) continue;
        for (FAlbionWaterBody& Body : WScene.Bodies)
        {
            FWaterBodyJob J;
            J.Body = MoveTemp(Body);
            WaterJobs.Add(MoveTemp(J));
        }
    }

    ParallelFor(WaterJobs.Num(), [&](int32 Idx)
    {
        FWaterBodyJob& J = WaterJobs[Idx];
        J.bOk = FAlbionAssetDecoders::BuildWaterBodyMeshAndMask(J.Body, LoadedGroundFields, J.WaterSec, J.MaskW, J.MaskH, J.MaskBgra);
        if (J.bOk && bUseStaticTerrainMeshes)
        {
            TArray<const FAlbionMeshSection*> Secs = { &J.WaterSec };
            TArray<int32> Used;
            if (!FillRuntimeMeshDescription(J.MD, Secs, Used)) J.MD.Empty();
        }
    });

    {
        TArray<TPair<FString, bool>> WaterTexReqs;
        for (const FWaterBodyJob& J : WaterJobs)
        {
            if (J.bOk && !J.Body.NormalMapPath.IsEmpty())
            {
                WaterTexReqs.Add({ J.Body.NormalMapPath, false });
            }
        }
        PreloadTexturesParallel(WaterTexReqs);
    }

    for (const FWaterBodyJob& J : WaterJobs)
    {
        if (!J.bOk) continue;

        UMaterialInterface* WaterSurfaceMat = nullptr;
        if (WaterMaterial)
        {
            UMaterialInstanceDynamic* WMid = UMaterialInstanceDynamic::Create(WaterMaterial, this);
            UTexture2D* MaskTex = CreateTransientBgraTexture(J.MaskW, J.MaskH, J.MaskBgra, false, TA_Clamp);
            if (WMid && MaskTex)
            {
                RegionTransientTextures.Add(MaskTex);
                RegionDynamicMaterials.Add(WMid);
                bool bCut = false;
                UTexture2D* WNormTex = J.Body.NormalMapPath.IsEmpty() ? nullptr : GetOrLoadTexture(J.Body.NormalMapPath, false, bCut);
                // Guard against uncalibrated pale/white .water color slots (Fable II overrides colors via WaterTheme,
                // Engine_WaterTheme.cs: Shallow=(0.37,0.47,0.75) sRGB -> ~(0.14,0.28,0.34), Deep=(0.03,0.10,0.14)).
                FLinearColor SurfCol = J.Body.SurfaceColor;
                FLinearColor DeepCol = J.Body.DeepColor;
                const float SurfLuma = 0.2126f * SurfCol.R + 0.7152f * SurfCol.G + 0.0722f * SurfCol.B;
                const float DeepLuma = 0.2126f * DeepCol.R + 0.7152f * DeepCol.G + 0.0722f * DeepCol.B;
                if (SurfLuma > 0.50f || DeepLuma > 0.35f)
                {
                    SurfCol = FLinearColor(0.14f, 0.28f, 0.34f, 1.0f);
                    DeepCol = FLinearColor(0.03f, 0.10f, 0.14f, 1.0f);
                }
                if (ActiveWaterBodyCount < 4)
                {
                    UE_LOG(LogAlbionHost, Display,
                        TEXT("[World][Water#%d] h=%.2fm rawSurf=(%.2f,%.2f,%.2f) rawDeep=(%.2f,%.2f,%.2f) -> surf=(%.2f,%.2f,%.2f) deep=(%.2f,%.2f,%.2f) norm='%s'"),
                        ActiveWaterBodyCount, J.Body.BaseHeight,
                        J.Body.SurfaceColor.R, J.Body.SurfaceColor.G, J.Body.SurfaceColor.B,
                        J.Body.DeepColor.R, J.Body.DeepColor.G, J.Body.DeepColor.B,
                        SurfCol.R, SurfCol.G, SurfCol.B, DeepCol.R, DeepCol.G, DeepCol.B,
                        *J.Body.NormalMapPath);
                }
                WMid->SetTextureParameterValue(TEXT("WaterMaskTex"), MaskTex);
                WMid->SetTextureParameterValue(TEXT("WaterNormalTex"), WNormTex ? WNormTex : DefaultFlatNormalTex.Get());
                WMid->SetVectorParameterValue(TEXT("SurfaceColor"), SurfCol);
                WMid->SetVectorParameterValue(TEXT("DeepColor"), DeepCol);
                WMid->SetScalarParameterValue(TEXT("WaveScale0"), J.Body.NormalScale0);
                WMid->SetScalarParameterValue(TEXT("WaveScale1"), J.Body.NormalScale1);
                WMid->SetScalarParameterValue(TEXT("NormalStrength"), J.Body.NormalStrength);
                WaterDynamicMaterials.Add(WMid);
                WaterSurfaceMat = WMid;
            }
        }
        const FMeshDescription* WaterMD = J.MD.Triangles().Num() > 0 ? &J.MD : nullptr;
        if (UMeshComponent* WaterComp = SpawnStaticRegionMesh(J.WaterSec, WaterSurfaceMat, /*bCastShadow=*/false, WaterMD))
        {
            WaterComponents.Add(WaterComp);
        }
        ++ActiveWaterBodyCount;
    }
    TransitionWaterMs = (FPlatformTime::Seconds() - TWaterStart) * 1000.0;

    // 5. Instanced static props & foliage using persistent cross-region UStaticMesh cache + spatially chunked ISMs.
    // Replaces CPU vertex-baking millions of prop vertices into giant UProceduralMeshComponents, preserving
    // identical stock geometry, PBR materials, foliage alpha-cutout, shadows, and instance transforms.
    int32 StaticPropInsts = 0;
    int32 FoliageInsts = 0;
    int32 TreeShadowProxyInsts = 0;
    int32 TreeLodInsts = 0;
    int32 TreeBlockCount = 0, TreeBlocksWithLod = 0;
    TArray<float> FoliageDrawSamples, StaticDrawSamples;
    int32 NearDrawInsts = 0;
    TArray<float> TreeLodSamples, TreeDrawSamples, TreeShadowSamples;
    int32 DecodedBlocks = 0;
    int32 FailedBlocks = 0;
    TArray<FString> SampleFailedPaths;
    constexpr int32 MaxFoliageInstances = 12000;

    if (bHaveEngineLevel && DecLevel.PropBlocks.Num() > 0)
    {
        // Order: 0 = static props, 1 = trees/large vegetation, 2 = ground cover foliage
        // so trees are never starved by the foliage instance cap!
        TArray<int32> BlockOrder;
        BlockOrder.Reserve(DecLevel.PropBlocks.Num());
        for (int32 i = 0; i < DecLevel.PropBlocks.Num(); ++i) BlockOrder.Add(i);
        BlockOrder.Sort([&](int32 A, int32 B)
        {
            auto Rank = [&](int32 Idx) -> int32
            {
                const FAlbionLevelPropBlock& Blk = DecLevel.PropBlocks[Idx];
                if (!Blk.bIsFoliage) return 0;
                if (Blk.ModelPath.Contains(TEXT("tree"), ESearchCase::IgnoreCase) ||
                    Blk.ModelPath.Contains(TEXT("oak"), ESearchCase::IgnoreCase) ||
                    Blk.ModelPath.Contains(TEXT("birch"), ESearchCase::IgnoreCase) ||
                    Blk.ModelPath.Contains(TEXT("beech"), ESearchCase::IgnoreCase) ||
                    Blk.ModelPath.Contains(TEXT("pine"), ESearchCase::IgnoreCase) ||
                    Blk.ModelPath.Contains(TEXT("bush"), ESearchCase::IgnoreCase))
                {
                    return 1;
                }
                return 2;
            };
            const int32 RA = Rank(A);
            const int32 RB = Rank(B);
            if (RA != RB) return RA < RB;
            return A < B;
        });

        // 5a. Determine active blocks up to MaxFoliageInstances & pre-decode missing unique models in parallel
        const double TPropDecStart = FPlatformTime::Seconds();
        TArray<int32> ActiveBlockIndices;
        ActiveBlockIndices.Reserve(BlockOrder.Num());
        TArray<FString> MissingModelPaths;
        TSet<FString> SeenMissingModels;
        int32 EstFoliage = 0;
        for (int32 BlockIdx : BlockOrder)
        {
            const FAlbionLevelPropBlock& Block = DecLevel.PropBlocks[BlockIdx];
            if (Block.bIsFoliage && EstFoliage >= MaxFoliageInstances) continue;
            ActiveBlockIndices.Add(BlockIdx);
            if (Block.bIsFoliage)
            {
                EstFoliage += Block.Instances.Num();
            }
            const FString Norm = FAlbionBnkFileSystem::NormalizeVirtualPath(Block.ModelPath);
            if (!Norm.IsEmpty() && !ModelCache.Contains(Norm) && !FailedModels.Contains(Norm) && !SeenMissingModels.Contains(Norm))
            {
                SeenMissingModels.Add(Norm);
                MissingModelPaths.Add(Norm);
            }
        }

        if (MissingModelPaths.Num() > 0)
        {
            struct FMdlJob
            {
                FString Norm;
                TSharedPtr<FAlbionDecodedModel> Model;
                bool bOk = false;
            };
            TArray<FMdlJob> MdlJobs;
            MdlJobs.SetNum(MissingModelPaths.Num());
            for (int32 i = 0; i < MissingModelPaths.Num(); ++i) MdlJobs[i].Norm = MissingModelPaths[i];

            FAlbionBnkFileSystem* Fs = BnkFs.Get();
            ParallelFor(MdlJobs.Num(), [&](int32 Idx)
            {
                FMdlJob& J = MdlJobs[Idx];
                TArray<uint8> Bytes;
                bool bRead = Fs->ReadFile(J.Norm, Bytes);
                if (!bRead && J.Norm.StartsWith(TEXT("data/"))) bRead = Fs->ReadFile(J.Norm.Mid(5), Bytes);
                if (!bRead && !J.Norm.EndsWith(TEXT(".mdl"))) bRead = Fs->ReadFile(J.Norm + TEXT(".mdl"), Bytes);
                if (!bRead) return;

                TSharedPtr<FAlbionDecodedModel> Dec = MakeShared<FAlbionDecodedModel>();
                FString Err;
                if (FAlbionAssetDecoders::DecodeMdlModel(Bytes, J.Norm, *Dec, Err))
                {
                    J.Model = MoveTemp(Dec);
                    J.bOk = true;
                }
            });

            for (FMdlJob& J : MdlJobs)
            {
                if (J.bOk && J.Model.IsValid())
                {
                    ModelCache.Add(J.Norm, MoveTemp(J.Model));
                }
                else
                {
                    FailedModels.Add(J.Norm);
                }
            }
        }
        TransitionPropDecodeMs = (FPlatformTime::Seconds() - TPropDecStart) * 1000.0;

        // 5b. Gather per-(ModelPath, bIsFoliage) instance transform lists and preload missing textures in parallel
        struct FPropGroup
        {
            FString NormModelPath;
            FString MeshKey;
            bool bIsFoliage = false;
            bool bCastShadow = true;
            bool bShadowOnly = false;
            int32 InstMinDrawCm = 0;  // per-instance GPU distance cull (tree main/LOD bands)
            int32 InstEndCullCm = 0;
            TSharedPtr<FAlbionDecodedModel> Model;
            TArray<FTransform> Transforms;
        };
        TMap<FString, FPropGroup> PropGroups;
        TArray<TPair<FString, bool>> PropTexReqs;

        for (int32 BlockIdx : ActiveBlockIndices)
        {
            const FAlbionLevelPropBlock& Block = DecLevel.PropBlocks[BlockIdx];
            if (Block.bIsFoliage && FoliageInsts >= MaxFoliageInstances) continue;

            TSharedPtr<FAlbionDecodedModel> Model;
            if (!GetOrDecodeModel(Block.ModelPath, Model) || !Model.IsValid())
            {
                ++FailedBlocks;
                if (SampleFailedPaths.Num() < 6)
                {
                    SampleFailedPaths.Add(Block.ModelPath);
                }
                continue;
            }
            ++DecodedBlocks;

            const FString NormPath = FAlbionBnkFileSystem::NormalizeVirtualPath(Block.ModelPath);
            const FString MeshKey = NormPath + (Block.bIsFoliage ? TEXT("|F") : TEXT("|S"));

            // The guest's casting contract (Engine_LevelProps.MarkCasting): foliage blocks cast nothing,
            // a placement whose flags say "no cast" casts nothing, and a TreeMesh casts only through its
            // cast-only `_shadow` model, never through its main model.
            TSharedPtr<FAlbionDecodedModel> ShadowModel;
            if (bStatedPropShadows && !Block.bIsFoliage && Model->bIsTreeMesh && !Block.ShadowModelPath.IsEmpty())
            {
                if (!GetOrDecodeModel(Block.ShadowModelPath, ShadowModel) || !ShadowModel.IsValid()) ShadowModel.Reset();
            }
            const bool bTreeShadowProxy = ShadowModel.IsValid();

            auto GroupFor = [&](const FString& InNorm, const FString& InMeshKey, const TSharedPtr<FAlbionDecodedModel>& InModel,
                                bool bCast, bool bShadowOnly, int32 MinDrawCm = 0, int32 EndCullCm = 0) -> FPropGroup&
            {
                FString GroupKey = InMeshKey + (bShadowOnly ? TEXT("|SH") : (bCast ? TEXT("|C") : TEXT("|N")));
                if (MinDrawCm > 0 || EndCullCm > 0) GroupKey += FString::Printf(TEXT("|R%d-%d"), MinDrawCm, EndCullCm);
                FPropGroup& Group = PropGroups.FindOrAdd(GroupKey);
                if (!Group.Model.IsValid())
                {
                    Group.NormModelPath = InNorm;
                    Group.MeshKey = InMeshKey;
                    Group.bIsFoliage = Block.bIsFoliage;
                    Group.bCastShadow = bCast || bShadowOnly;
                    Group.bShadowOnly = bShadowOnly;
                    Group.Model = InModel;
                    Group.InstMinDrawCm = MinDrawCm;
                    Group.InstEndCullCm = EndCullCm;
                    if (!bShadowOnly && !PropStaticMeshCache.Contains(InMeshKey))
                    {
                        for (const FAlbionMeshSection& Sec : InModel->Sections)
                        {
                            if (!Sec.DiffuseTexturePath.IsEmpty()) PropTexReqs.Add({ Sec.DiffuseTexturePath, true });
                            if (!Sec.NormalTexturePath.IsEmpty()) PropTexReqs.Add({ Sec.NormalTexturePath, false });
                            if (!Sec.SpecularTexturePath.IsEmpty()) PropTexReqs.Add({ Sec.SpecularTexturePath, false });
                            if (!Sec.EmissiveTexturePath.IsEmpty()) PropTexReqs.Add({ Sec.EmissiveTexturePath, true });
                        }
                    }
                }
                return Group;
            };

            const FString ShadowNorm = bTreeShadowProxy ? FAlbionBnkFileSystem::NormalizeVirtualPath(Block.ShadowModelPath) : FString();

            // TreeMesh distance LOD (guest sub_82208310 via upstream Engine_PropDrawRange): the main model below L,
            // the `_LOD1` model from 0.75*L to max(L, D), both drawn in the band between. Applied per instance by
            // GPU instance culling (ISM InstanceMinDrawDistance / InstanceEndCullDistance).
            TSharedPtr<FAlbionDecodedModel> LodModel;
            if (bTreeLod && !Block.bIsFoliage && Model->bIsTreeMesh && !Block.LodModelPath.IsEmpty())
            {
                if (!GetOrDecodeModel(Block.LodModelPath, LodModel) || !LodModel.IsValid()) LodModel.Reset();
            }
            const FString LodNorm = LodModel.IsValid() ? FAlbionBnkFileSystem::NormalizeVirtualPath(Block.LodModelPath) : FString();
            if (!Block.bIsFoliage && Model->bIsTreeMesh)
            {
                ++TreeBlockCount;
                if (!Block.LodModelPath.IsEmpty()) ++TreeBlocksWithLod;
                for (const FAlbionLevelPropInstance& TI : Block.Instances)
                {
                    TreeLodSamples.Add(TI.LodDistance);
                    TreeDrawSamples.Add(TI.DrawDistance);
                    TreeShadowSamples.Add(TI.ShadowDistance);
                }
            }
            for (const FAlbionLevelPropInstance& Inst : Block.Instances)
            {
                if (Block.bIsFoliage)
                {
                    if (FoliageInsts >= MaxFoliageInstances) break;
                    ++FoliageInsts;
                }
                else
                {
                    ++StaticPropInsts;
                }
                const FTransform Tf(Inst.RotationUnreal, Inst.PositionUnreal, FVector(Inst.Scale));
                // Stated draw distance (guest contract): foliage blocks cut hard at the block's D; static
                // placements are drawn to their own D (Engine_PropDrawRange). Bucketed to 4 m so groups stay merged.
                int32 StatedEndCm = 0;
                int32 StatedNearCm = 0;
                if (bStatedDrawDistances)
                {
                    if (!Block.bIsFoliage && !Model->bIsTreeMesh && Inst.NearDrawDistance >= 1.0f && Inst.NearDrawDistance < 500.0f)
                    {
                        StatedNearCm = FMath::FloorToInt(Inst.NearDrawDistance) * 100;
                        ++NearDrawInsts;
                    }
                    const float StatedD = Block.bIsFoliage ? Block.FoliageDrawDistance : (Model->bIsTreeMesh ? 0.0f : Inst.DrawDistance);
                    if (StatedD >= 5.0f && StatedD < 4000.0f)
                    {
                        StatedEndCm = FMath::CeilToInt(StatedD / 4.0f) * 400;
                        (Block.bIsFoliage ? FoliageDrawSamples : StaticDrawSamples).Add(StatedD);
                    }
                }
                const bool bStatedCast = !bStatedPropShadows || (!Block.bIsFoliage && (Inst.CastBits & 1u) != 0);
                if (LodModel.IsValid())
                {
                    const float L = FMath::Max(0.0f, Inst.LodDistance);
                    const float D = FMath::Max(Inst.DrawDistance, L);
                    const int32 LCm = FMath::RoundToInt(L * 100.0f);
                    const int32 EndCm = D > 0.0f ? FMath::RoundToInt(D * 100.0f) : 0;
                    if (LCm > 0)
                    {
                        GroupFor(NormPath, MeshKey, Model, bStatedCast && !bTreeShadowProxy, false, 0, LCm).Transforms.Add(Tf);
                    }
                    GroupFor(LodNorm, LodNorm + TEXT("|S"), LodModel, bStatedCast && !bTreeShadowProxy, false,
                        FMath::RoundToInt(LCm * 0.75f), EndCm).Transforms.Add(Tf);
                    ++TreeLodInsts;
                }
                else
                {
                    GroupFor(NormPath, MeshKey, Model, bStatedCast && !bTreeShadowProxy, false, StatedNearCm,
                        StatedEndCm > 0 ? StatedEndCm : (StatedNearCm > 0 ? 4000000 : 0)).Transforms.Add(Tf);
                }
                if (bTreeShadowProxy && (Inst.CastBits & 1u) != 0)
                {
                    GroupFor(ShadowNorm, ShadowNorm + TEXT("|S"), ShadowModel, true, true).Transforms.Add(Tf);
                    ++TreeShadowProxyInsts;
                }
            }
        }

        const double TPropTexStart = FPlatformTime::Seconds();
        PreloadTexturesParallel(PropTexReqs);
        TransitionPropTexMs = (FPlatformTime::Seconds() - TPropTexStart) * 1000.0;

        // 5c. Build/fetch persistent UStaticMesh per unique prop model
        const double TPropMeshStart = FPlatformTime::Seconds();
        TMap<FString, UStaticMesh*> GroupMeshes;
        GroupMeshes.Reserve(PropGroups.Num());
        for (const auto& Pair : PropGroups)
        {
            if (Pair.Value.Transforms.Num() == 0) continue;
            if (UStaticMesh* SM = GetOrBuildPropStaticMesh(Pair.Value.NormModelPath, Pair.Value.Model, Pair.Value.bIsFoliage && !Pair.Value.bShadowOnly))
            {
                GroupMeshes.Add(Pair.Key, SM);
            }
        }
        TransitionPropMeshMs = (FPlatformTime::Seconds() - TPropMeshStart) * 1000.0;

        // 5d. Spawn spatially chunked UInstancedStaticMeshComponents populated BEFORE RegisterComponent()
        const double TPropInstStart = FPlatformTime::Seconds();
        constexpr double CoarseCellCm = 9600.0; // 96m cells for frustum culling high-count foliage
        auto SpawnPropISM = [&](UStaticMesh* Mesh, const TArray<FTransform>& Transforms, const FPropGroup& Group)
        {
            if (!Mesh || Transforms.Num() == 0) return;
            UInstancedStaticMeshComponent* ISM = NewObject<UInstancedStaticMeshComponent>(this);
            ISM->SetupAttachment(RootScene);
            ISM->SetMobility(EComponentMobility::Movable);
            ISM->SetStaticMesh(Mesh);
            ConfigureVisualMeshComponent(ISM);
            if (Group.bShadowOnly)
            {
                // Cast-only tree proxy: drawn by the shadow cascades alone.
                ISM->SetCastShadow(true);
                ISM->SetRenderInMainPass(false);
                ISM->SetRenderInDepthPass(false);
                ISM->bCastHiddenShadow = false;
            }
            else
            {
                ApplySmallMeshPerfSettings(ISM, Mesh, /*bAllowDistanceCull=*/Group.InstEndCullCm <= 0);
                if (!Group.bCastShadow) ISM->SetCastShadow(false);
            }
            if (Group.InstEndCullCm > 0)
            {
                ISM->InstanceMinDrawDistance = Group.InstMinDrawCm;
                ISM->InstanceStartCullDistance = Group.InstEndCullCm;
                ISM->InstanceEndCullDistance = Group.InstEndCullCm;
            }
            ISM->AddInstances(Transforms, /*bShouldReturnIndices=*/false, /*bWorldSpace=*/false);
            ISM->RegisterComponent();
            PropISMComponents.Add(ISM);
            PropISMModelPaths.Add(ISM, Group.NormModelPath);
        };

        for (const auto& Pair : PropGroups)
        {
            UStaticMesh* Mesh = GroupMeshes.FindRef(Pair.Key);
            if (!Mesh) continue;
            const TArray<FTransform>& AllTfs = Pair.Value.Transforms;
            if (AllTfs.Num() <= 64)
            {
                SpawnPropISM(Mesh, AllTfs, Pair.Value);
            }
            else
            {
                TMap<uint64, TArray<FTransform>> CoarseCells;
                for (const FTransform& Tf : AllTfs)
                {
                    const FVector P = Tf.GetLocation();
                    const int32 CX = FMath::FloorToInt(P.X / CoarseCellCm);
                    const int32 CY = FMath::FloorToInt(P.Y / CoarseCellCm);
                    const uint64 CellKey = (static_cast<uint64>(static_cast<uint32>(CX)) << 32) |
                                           static_cast<uint64>(static_cast<uint32>(CY));
                    CoarseCells.FindOrAdd(CellKey).Add(Tf);
                }
                for (const auto& CellPair : CoarseCells)
                {
                    SpawnPropISM(Mesh, CellPair.Value, Pair.Value);
                }
            }
        }
        TransitionPropInstMs = (FPlatformTime::Seconds() - TPropInstStart) * 1000.0;
    }

    TotalStaticPropInstances = StaticPropInsts + FoliageInsts;
    UE_LOG(LogAlbionHost, Display, TEXT("[World] Prop shadows: %s, tree shadow proxy instances=%d, tree LOD instances=%d"),
        bStatedPropShadows ? TEXT("stated") : TEXT("all cast"), TreeShadowProxyInsts, TreeLodInsts);
    {
        auto Pct = [](TArray<float>& V, float P) { if (V.IsEmpty()) return 0.0f; V.Sort(); return V[FMath::Clamp(static_cast<int32>(P * (V.Num() - 1)), 0, V.Num() - 1)]; };
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Trees: blocks=%d withLod=%d placements=%d | L(min/p10/med/p90)=%.1f/%.1f/%.1f/%.1f D(med)=%.1f S(med)=%.1f"),
            TreeBlockCount, TreeBlocksWithLod, TreeLodSamples.Num(),
            Pct(TreeLodSamples, 0.0f), Pct(TreeLodSamples, 0.1f), Pct(TreeLodSamples, 0.5f), Pct(TreeLodSamples, 0.9f),
            Pct(TreeDrawSamples, 0.5f), Pct(TreeShadowSamples, 0.5f));
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Stated draw distances: foliage n=%d D(min/med/max)=%.0f/%.0f/%.0f | static n=%d D(min/p10/med/p90)=%.0f/%.0f/%.0f/%.0f | foliageV11=%d nearDraw=%d"),
            FoliageDrawSamples.Num(), Pct(FoliageDrawSamples, 0.0f), Pct(FoliageDrawSamples, 0.5f), Pct(FoliageDrawSamples, 1.0f),
            StaticDrawSamples.Num(), Pct(StaticDrawSamples, 0.0f), Pct(StaticDrawSamples, 0.1f), Pct(StaticDrawSamples, 0.5f), Pct(StaticDrawSamples, 0.9f),
            DecLevel.FoliageV11Instances, NearDrawInsts);
    }
    const double TSkyStart = FPlatformTime::Seconds();
    if (SkyLight)
    {
        SkyLight->RecaptureSky();
    }
    TransitionSkyMs = (FPlatformTime::Seconds() - TSkyStart) * 1000.0;

    TransitionAssetLoadMs = (FPlatformTime::Seconds() - StartLoadSec) * 1000.0;
    bTransitionPostLoadCaptureActive = true;
    TransitionPostLoadCoveredFrames = 0;
    TransitionCoverSettledStartAt = 0.0;
    TransitionPostLoadVisibleFramesMs.Reset();
    UE_LOG(LogAlbionHost, Display,
        TEXT("[World] Loaded %s in %.2fs | timing(terrain=%.1fms water=%.1fms propDec=%.1fms propTex=%.1fms propMesh=%.1fms propInst=%.1fms sky=%.1fms) | manifest=%s | engine_level=%s | terrain=%d chunks (%d splat, %d fields) | water=%d | props=%d static + %d foliage (blocks ok=%d fail=%d) in %d ISMs (cachedMeshes=%d) | textures=%d"),
        *LoadedRegionKey,
        TransitionAssetLoadMs * 0.001,
        TransitionTerrainMs, TransitionWaterMs, TransitionPropDecodeMs, TransitionPropTexMs,
        TransitionPropMeshMs, TransitionPropInstMs, TransitionSkyMs,
        ManifestPathUsed.IsEmpty() ? TEXT("<fallback>") : *ManifestPathUsed,
        SelectedEngineLevelPath.IsEmpty() ? TEXT("<none>") : *SelectedEngineLevelPath,
        TerrainComponents.Num(), TerrainSplatChunkCount, LoadedFields,
        ActiveWaterBodyCount,
        StaticPropInsts, FoliageInsts, DecodedBlocks, FailedBlocks, PropISMComponents.Num(), PropStaticMeshCache.Num(),
        TextureCache.Num());
    if (SampleFailedPaths.Num() > 0)
    {
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Sample failed prop model paths: %s"),
            *FString::Join(SampleFailedPaths, TEXT(", ")));
    }
    // Reset cover timer after synchronous region asset load finishes so incremental GC purge
    // drains completely while the loading/fade cover is still opaque (visibleSlices=0).
    if (IsRegionCovered())
    {
        TransitionCoverStartedAt = FPlatformTime::Seconds();
    }
}

bool AAlbionWorldActor::GetOrDecodeModel(const FString& VirtualPath, TSharedPtr<FAlbionDecodedModel>& OutModel)
{
    FString Norm = FAlbionBnkFileSystem::NormalizeVirtualPath(VirtualPath);
    if (Norm.IsEmpty()) return false;
    if (FailedModels.Contains(Norm)) return false;

    if (TSharedPtr<FAlbionDecodedModel>* Cached = ModelCache.Find(Norm))
    {
        OutModel = *Cached;
        return true;
    }

    TArray<uint8> Bytes;
    bool bRead = BnkFs.IsValid() && BnkFs->ReadFile(Norm, Bytes);
    if (!bRead && BnkFs.IsValid() && Norm.StartsWith(TEXT("data/")))
    {
        bRead = BnkFs->ReadFile(Norm.Mid(5), Bytes);
    }
    if (!bRead && BnkFs.IsValid() && !Norm.EndsWith(TEXT(".mdl")))
    {
        bRead = BnkFs->ReadFile(Norm + TEXT(".mdl"), Bytes);
    }
    if (!bRead)
    {
        FailedModels.Add(Norm);
        return false;
    }

    TSharedPtr<FAlbionDecodedModel> Decoded = MakeShared<FAlbionDecodedModel>();
    FString Err;
    if (!FAlbionAssetDecoders::DecodeMdlModel(Bytes, Norm, *Decoded, Err))
    {
        FailedModels.Add(Norm);
        return false;
    }

    ModelCache.Add(Norm, Decoded);
    OutModel = Decoded;
    return true;
}

void AAlbionWorldActor::BuildProceduralMeshFromModels(UProceduralMeshComponent* Comp, const TArray<TSharedPtr<FAlbionDecodedModel>>& Models)
{
    if (!Comp) return;
    Comp->ClearAllMeshSections();
    if (UAlbionSkinnedMeshComponent* Skinned = Cast<UAlbionSkinnedMeshComponent>(Comp))
    {
        Skinned->ResetSkinnedPoses();
    }
    int32 SecIdx = 0;
    for (const TSharedPtr<FAlbionDecodedModel>& Model : Models)
    {
        if (!Model.IsValid()) continue;
        for (const FAlbionMeshSection& Sec : Model->Sections)
        {
            if (Sec.Triangles.Num() < 3) continue;
            Comp->CreateMeshSection(
                SecIdx, Sec.Vertices, Sec.Triangles, Sec.Normals, Sec.UVs,
                Sec.VertexColors, Sec.Tangents, false);
            UMaterialInterface* Mat = GetOrCreateMaterialForSection(
                Sec.DiffuseTexturePath, Sec.NormalTexturePath, Sec.SpecularTexturePath,
                Sec.EmissiveTexturePath, Sec.EmissiveScale, false, true);
            if (Mat)
            {
                Comp->SetMaterial(SecIdx, Mat);
            }
            if (!Mat || Mat == SurfaceMaterial)
            {
                // Untextured fallback: log once per model section so missing textures are visible in QA logs.
                static TSet<FString> LoggedFallbacks;
                const FString Key = FString::Printf(TEXT("%s#%d"), *Model->VirtualPath, SecIdx);
                if (!LoggedFallbacks.Contains(Key))
                {
                    LoggedFallbacks.Add(Key);
                    UE_LOG(LogAlbionHost, Display, TEXT("[MatFallback] model=%s sec=%d material='%s' diff='%s' norm='%s' tris=%d skinned=%d"),
                        *Model->VirtualPath, SecIdx, *Sec.MaterialName, *Sec.DiffuseTexturePath, *Sec.NormalTexturePath,
                        Sec.Triangles.Num() / 3, Sec.bIsSkinned ? 1 : 0);
                }
            }
            ++SecIdx;
        }
    }
}

UMaterialInterface* AAlbionWorldActor::GetFadeVariant(UMaterialInterface* Normal)
{
    if (!Normal) return SurfaceFadeMaterial;
    if (Normal == SurfaceMaterial) return SurfaceFadeMaterial;
    if (Normal == MaskedMaterial) return MaskedFadeMaterial;
    if (const FAlbionMatArgs* A = MatArgsByMaterial.Find(Normal))
    {
        return GetOrCreateMaterialForSection(A->Diff, A->Norm, A->Spec, A->Emis, A->EmScale, A->bForceMasked, A->bAllowCutout, true);
    }
    return SurfaceFadeMaterial;
}

void AAlbionWorldActor::UpdateStaticEntityFade(FAlbionStaticEntityInstance& SI, float Opacity)
{
    // Static instances cannot fade per instance: while faded, a single mesh component with the dithered-fade
    // materials stands in and the ISM instance is collapsed to zero scale (its id stays valid for other code).
    UInstancedStaticMeshComponent* Ism = StaticEntityISMs.FindRef(SI.Sig);
    if (!Ism) return;
    const FTransform Tf(SI.LastRot, SI.LastPos, FVector(SI.LastScale));
    if (Opacity < 0.995f)
    {
        UStaticMeshComponent* FC = SI.FadeComp.Get();
        if (!SI.bFaded || !FC)
        {
            FC = NewObject<UStaticMeshComponent>(this);
            FC->SetupAttachment(RootScene);
            FC->SetMobility(EComponentMobility::Movable);
            FC->SetStaticMesh(Ism->GetStaticMesh());
            ConfigureVisualMeshComponent(FC);
            FC->SetCastShadow(Ism->CastShadow);
            for (int32 m = 0; m < Ism->GetNumMaterials(); ++m)
            {
                FC->SetMaterial(m, GetFadeVariant(Ism->GetMaterial(m)));
            }
            FC->SetWorldTransform(Tf);
            FC->SetCustomPrimitiveDataFloat(0, Opacity);
            FC->RegisterComponent();
            SI.FadeComp = FC;
            SI.bFaded = true;
            SI.LastFadeOpacity = Opacity;
            Ism->UpdateInstanceTransformById(SI.InstanceId, FTransform(SI.LastRot, SI.LastPos, FVector(1e-4)), true, true);
            ++EntityFadeSwaps;
            ++StaticFadeStarts;
            return;
        }
        if (!FC->GetComponentTransform().Equals(Tf, 0.01)) FC->SetWorldTransform(Tf);
        if (!FMath::IsNearlyEqual(SI.LastFadeOpacity, Opacity, 0.004f))
        {
            FC->SetCustomPrimitiveDataFloat(0, Opacity);
            SI.LastFadeOpacity = Opacity;
        }
    }
    else if (SI.bFaded)
    {
        ReleaseStaticEntityFade(SI, true);
        ++EntityFadeSwaps;
    }
}

void AAlbionWorldActor::ReleaseStaticEntityFade(FAlbionStaticEntityInstance& SI, bool bRestoreInstance)
{
    if (!SI.bFaded) return;
    if (UStaticMeshComponent* FC = SI.FadeComp.Get()) FC->DestroyComponent();
    SI.FadeComp = nullptr;
    SI.bFaded = false;
    SI.LastFadeOpacity = 1.0f;
    if (bRestoreInstance)
    {
        if (UInstancedStaticMeshComponent* Ism = StaticEntityISMs.FindRef(SI.Sig))
        {
            Ism->UpdateInstanceTransformById(SI.InstanceId, FTransform(SI.LastRot, SI.LastPos, FVector(SI.LastScale)), true, true);
        }
    }
}

void AAlbionWorldActor::ApplyEntityFadeMaterials(UProceduralMeshComponent* Comp, const TArray<TSharedPtr<FAlbionDecodedModel>>& Models, bool bFade)
{
    if (!Comp) return;
    int32 SecIdx = 0;
    for (const TSharedPtr<FAlbionDecodedModel>& Model : Models)
    {
        if (!Model.IsValid()) continue;
        for (const FAlbionMeshSection& Sec : Model->Sections)
        {
            if (Sec.Triangles.Num() < 3) continue;
            if (UMaterialInterface* Mat = GetOrCreateMaterialForSection(
                    Sec.DiffuseTexturePath, Sec.NormalTexturePath, Sec.SpecularTexturePath,
                    Sec.EmissiveTexturePath, Sec.EmissiveScale, false, true, bFade))
            {
                if (Comp->GetMaterial(SecIdx) != Mat) Comp->SetMaterial(SecIdx, Mat);
            }
            ++SecIdx;
        }
    }
}

void AAlbionWorldActor::ConfigureVisualMeshComponent(UPrimitiveComponent* Comp)
{
    if (!Comp) return;
    Comp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Comp->SetGenerateOverlapEvents(false);
    Comp->SetCanEverAffectNavigation(false);
    Comp->bAffectDistanceFieldLighting = false;
}

UStaticMesh* AAlbionWorldActor::BuildRuntimeStaticMeshFromModels(
    const TArray<TSharedPtr<FAlbionDecodedModel>>& Models,
    bool bForceMasked)
{
    TArray<const FAlbionMeshSection*> Sections;
    TArray<UMaterialInterface*> Materials;
    for (const TSharedPtr<FAlbionDecodedModel>& Model : Models)
    {
        if (!Model.IsValid()) continue;
        for (const FAlbionMeshSection& Sec : Model->Sections)
        {
            const int32 NV = Sec.Vertices.Num();
            if (Sec.Triangles.Num() < 3 || NV < 3 || Sec.Normals.Num() != NV) continue;
            UMaterialInterface* Mat = GetOrCreateMaterialForSection(
                Sec.DiffuseTexturePath, Sec.NormalTexturePath, Sec.SpecularTexturePath,
                Sec.EmissiveTexturePath, Sec.EmissiveScale, bForceMasked, true);
            Sections.Add(&Sec);
            Materials.Add(Mat ? Mat : SurfaceMaterial.Get());
        }
    }
    return BuildRuntimeStaticMeshFromSections(Sections, Materials);
}

UStaticMesh* AAlbionWorldActor::BuildRuntimeStaticMeshFromSections(
    const TArray<const FAlbionMeshSection*>& Sections,
    const TArray<UMaterialInterface*>& Materials)
{
    FMeshDescription MD;
    TArray<int32> UsedSections;
    if (!FillRuntimeMeshDescription(MD, Sections, UsedSections))
    {
        return nullptr;
    }
    return CreateRuntimeStaticMesh(MD, UsedSections, Materials);
}

// Thread-safe (no UObjects): fills a mesh description from decoded sections. One polygon group per usable
// section, slot names S0..Sn in order; OutUsedSections maps each slot back to its index in Sections.
bool AAlbionWorldActor::FillRuntimeMeshDescription(
    FMeshDescription& MD,
    const TArray<const FAlbionMeshSection*>& Sections,
    TArray<int32>& OutUsedSections)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionFillRuntimeMeshDescription);
    OutUsedSections.Reset();
    FStaticMeshAttributes Attr(MD);
    Attr.Register();
    TVertexAttributesRef<FVector3f> Pos = Attr.GetVertexPositions();
    TVertexInstanceAttributesRef<FVector3f> Nrm = Attr.GetVertexInstanceNormals();
    TVertexInstanceAttributesRef<FVector3f> Tan = Attr.GetVertexInstanceTangents();
    TVertexInstanceAttributesRef<float> Sign = Attr.GetVertexInstanceBinormalSigns();
    TVertexInstanceAttributesRef<FVector4f> Col = Attr.GetVertexInstanceColors();
    TVertexInstanceAttributesRef<FVector2f> UV = Attr.GetVertexInstanceUVs();
    TPolygonGroupAttributesRef<FName> SlotNames = Attr.GetPolygonGroupMaterialSlotNames();
    UV.SetNumChannels(1);

    TArray<FVertexInstanceID> VIDs;
    TArray<FEdgeID> EdgeScratch;
    int32 TotalVerts = 0;
    int32 TotalTris = 0;
    for (const FAlbionMeshSection* SecPtr : Sections)
    {
        if (SecPtr && SecPtr->Normals.Num() == SecPtr->Vertices.Num())
        {
            TotalVerts += SecPtr->Vertices.Num();
            TotalTris += SecPtr->Triangles.Num() / 3;
        }
    }
    MD.ReserveNewVertices(TotalVerts);
    MD.ReserveNewVertexInstances(TotalVerts);
    MD.ReserveNewTriangles(TotalTris);
    MD.ReserveNewEdges(TotalTris * 2);
    for (int32 SecIdx = 0; SecIdx < Sections.Num(); ++SecIdx)
    {
        {
            if (!Sections[SecIdx]) continue;
            const FAlbionMeshSection& Sec = *Sections[SecIdx];
            const int32 NV = Sec.Vertices.Num();
            if (Sec.Triangles.Num() < 3 || NV < 3 || Sec.Normals.Num() != NV) continue;
            const bool bUv = Sec.UVs.Num() == NV;
            const bool bCol = Sec.VertexColors.Num() == NV;
            const bool bTan = Sec.Tangents.Num() == NV;

            const FPolygonGroupID PG = MD.CreatePolygonGroup();
            const FName Slot(*FString::Printf(TEXT("S%d"), OutUsedSections.Num()));
            SlotNames[PG] = Slot;
            OutUsedSections.Add(SecIdx);

            VIDs.Reset(NV);
            for (int32 v = 0; v < NV; ++v)
            {
                const FVertexID VID = MD.CreateVertex();
                Pos[VID] = FVector3f(Sec.Vertices[v]);
                const FVertexInstanceID VI = MD.CreateVertexInstance(VID);
                const FVector N = Sec.Normals[v].GetSafeNormal(1e-6, FVector::UpVector);
                Nrm[VI] = FVector3f(N);
                if (bTan)
                {
                    Tan[VI] = FVector3f(Sec.Tangents[v].TangentX.GetSafeNormal(1e-6, FVector(1.0, 0.0, 0.0)));
                    Sign[VI] = Sec.Tangents[v].bFlipTangentY ? -1.0f : 1.0f;
                }
                else
                {
                    Tan[VI] = FVector3f(1.0f, 0.0f, 0.0f);
                    Sign[VI] = 1.0f;
                }
                UV.Set(VI, 0, bUv ? FVector2f(static_cast<float>(Sec.UVs[v].X), static_cast<float>(Sec.UVs[v].Y)) : FVector2f::ZeroVector);
                // The mesh builder sRGB-encodes colors; decode so the stored FColor bytes round-trip unchanged.
                Col[VI] = bCol ? FVector4f(FLinearColor::FromSRGBColor(Sec.VertexColors[v])) : FVector4f(1.0f, 1.0f, 1.0f, 1.0f);
                VIDs.Add(VI);
            }
            for (int32 t = 0; t + 2 < Sec.Triangles.Num(); t += 3)
            {
                const int32 A = Sec.Triangles[t], B = Sec.Triangles[t + 1], C = Sec.Triangles[t + 2];
                if (A < 0 || B < 0 || C < 0 || A >= NV || B >= NV || C >= NV) continue;
                const FVertexInstanceID Tri[3] = { VIDs[A], VIDs[B], VIDs[C] };
                MD.CreateTriangle(PG, MakeArrayView(Tri, 3), &EdgeScratch);
            }
        }
    }
    return OutUsedSections.Num() > 0 && MD.Triangles().Num() > 0;
}

// Game thread: wraps a filled mesh description in a transient runtime UStaticMesh (fast build, cached draws).
UStaticMesh* AAlbionWorldActor::CreateRuntimeStaticMesh(
    const FMeshDescription& MD,
    const TArray<int32>& UsedSections,
    const TArray<UMaterialInterface*>& Materials)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionCreateRuntimeStaticMesh);
    if (UsedSections.Num() == 0 || MD.Triangles().Num() == 0)
    {
        return nullptr;
    }
    TArray<UMaterialInterface*> Mats;
    Mats.Reserve(UsedSections.Num());
    for (const int32 SecIdx : UsedSections)
    {
        UMaterialInterface* Mat = Materials.IsValidIndex(SecIdx) ? Materials[SecIdx] : nullptr;
        Mats.Add(Mat ? Mat : SurfaceMaterial.Get());
    }

    UStaticMesh* Mesh = NewObject<UStaticMesh>(this, NAME_None, RF_Transient);
    for (int32 i = 0; i < Mats.Num(); ++i)
    {
        FStaticMaterial SM(Mats[i], FName(*FString::Printf(TEXT("S%d"), i)));
        SM.UVChannelData = FMeshUVChannelInfo(1.0f);
        Mesh->GetStaticMaterials().Add(SM);
    }
    UStaticMesh::FBuildMeshDescriptionsParams Params;
    Params.bMarkPackageDirty = false;
    Params.bBuildSimpleCollision = false;
    Params.bCommitMeshDescription = false;
    Params.bFastBuild = true;
    TArray<const FMeshDescription*> MDs;
    MDs.Add(&MD);
    if (!Mesh->BuildFromMeshDescriptions(MDs, Params))
    {
        return nullptr;
    }
    return Mesh;
}

// Builds (once per entity model signature) a transient runtime UStaticMesh from already-decoded stock sections.
// Same vertex data / materials as the procedural path, but with a cached draw path and instancing.
UStaticMesh* AAlbionWorldActor::GetOrBuildStaticMeshForSig(uint64 Sig, const TArray<TSharedPtr<FAlbionDecodedModel>>& Models)
{
    if (const TObjectPtr<UStaticMesh>* Found = StaticModelMeshCache.Find(Sig))
    {
        return Found->Get();
    }
    if (FailedStaticMeshSigs.Contains(Sig)) return nullptr;

    UStaticMesh* Mesh = BuildRuntimeStaticMeshFromModels(Models, /*bForceMasked=*/false);
    if (!Mesh)
    {
        FailedStaticMeshSigs.Add(Sig);
        return nullptr;
    }
    StaticModelMeshCache.Add(Sig, Mesh);
    return Mesh;
}

UMeshComponent* AAlbionWorldActor::SpawnStaticRegionMesh(const FAlbionMeshSection& Sec, UMaterialInterface* Mat, bool bCastShadow,
    const FMeshDescription* PrefilledMD)
{
    if (bUseStaticTerrainMeshes)
    {
        TArray<UMaterialInterface*> Mats;
        Mats.Add(Mat);
        UStaticMesh* Mesh = nullptr;
        if (PrefilledMD && PrefilledMD->Triangles().Num() > 0)
        {
            // Mesh description already filled on a worker in the region's parallel geometry pass.
            static const TArray<int32> SingleSection = { 0 };
            Mesh = CreateRuntimeStaticMesh(*PrefilledMD, SingleSection, Mats);
        }
        else
        {
            TArray<const FAlbionMeshSection*> Secs;
            Secs.Add(&Sec);
            Mesh = BuildRuntimeStaticMeshFromSections(Secs, Mats);
        }
        if (Mesh)
        {
            RegionStaticMeshes.Add(Mesh);
            UStaticMeshComponent* SMC = NewObject<UStaticMeshComponent>(this);
            SMC->SetupAttachment(RootScene);
            SMC->SetMobility(EComponentMobility::Movable);
            SMC->SetStaticMesh(Mesh);
            ConfigureVisualMeshComponent(SMC);
            SMC->SetCastShadow(bCastShadow);
            SMC->RegisterComponent();
            return SMC;
        }
    }

    // Fallback: the original procedural path (used if the runtime static mesh build fails).
    UProceduralMeshComponent* Comp = NewObject<UProceduralMeshComponent>(this);
    Comp->SetupAttachment(RootScene);
    ConfigureVisualMeshComponent(Comp);
    Comp->SetCastShadow(bCastShadow);
    Comp->bUseAsyncCooking = false;
    Comp->CreateMeshSection(0, Sec.Vertices, Sec.Triangles, Sec.Normals, Sec.UVs, Sec.VertexColors, Sec.Tangents, false);
    if (Mat)
    {
        Comp->SetMaterial(0, Mat);
    }
    Comp->RegisterComponent();
    return Comp;
}

UStaticMesh* AAlbionWorldActor::GetOrBuildPropStaticMesh(
    const FString& ModelPath,
    const TSharedPtr<FAlbionDecodedModel>& Model,
    bool bIsFoliage)
{
    if (!Model.IsValid()) return nullptr;
    const FString CacheKey = ModelPath + (bIsFoliage ? TEXT("|F") : TEXT("|S"));
    if (const TObjectPtr<UStaticMesh>* Found = PropStaticMeshCache.Find(CacheKey))
    {
        return Found->Get();
    }
    if (FailedPropStaticMeshes.Contains(CacheKey)) return nullptr;

    TArray<TSharedPtr<FAlbionDecodedModel>> OneModel;
    OneModel.Add(Model);
    UStaticMesh* Mesh = BuildRuntimeStaticMeshFromModels(OneModel, bIsFoliage);
    if (!Mesh)
    {
        FailedPropStaticMeshes.Add(CacheKey);
        return nullptr;
    }
    PropStaticMeshCache.Add(CacheKey, Mesh);
    return Mesh;
}

UInstancedStaticMeshComponent* AAlbionWorldActor::GetOrCreateStaticEntityISM(uint64 Sig, UStaticMesh* Mesh)
{
    if (const TObjectPtr<UInstancedStaticMeshComponent>* Found = StaticEntityISMs.Find(Sig))
    {
        return Found->Get();
    }
    if (!Mesh) return nullptr;
    UInstancedStaticMeshComponent* ISM = NewObject<UInstancedStaticMeshComponent>(this);
    ISM->SetupAttachment(RootScene);
    ISM->SetMobility(EComponentMobility::Movable);
    ISM->SetStaticMesh(Mesh);
    ConfigureVisualMeshComponent(ISM);
    // Entity ISMs span the whole region, so only the shadow saving applies (no component distance cull).
    ApplySmallMeshPerfSettings(ISM, Mesh, /*bAllowDistanceCull=*/false);
    ISM->RegisterComponent();
    StaticEntityISMs.Add(Sig, ISM);
    return ISM;
}

void AAlbionWorldActor::ApplySmallMeshPerfSettings(UInstancedStaticMeshComponent* Ism, const UStaticMesh* Mesh, bool bAllowDistanceCull) const
{
    if (!bPerfCulling || !Ism || !Mesh) return;
    const float Radius = Mesh->GetBounds().SphereRadius;
    // Tiny clutter (mugs, bowls, quills...) contributes almost nothing to the shadow map but costs a
    // shadow-depth draw per cascade every frame.
    if (Radius > 0.0f && Radius < 30.0f)
    {
        Ism->SetCastShadow(false);
    }
    // Small prop chunks: stop drawing well beyond where they cover a pixel or two. Large structures
    // (radius >= 6 m) are never distance culled.
    if (bAllowDistanceCull && Radius > 0.0f && Radius < 600.0f)
    {
        const float MaxDraw = FMath::Clamp(Radius * 300.0f, 15000.0f, 60000.0f);
        Ism->LDMaxDrawDistance = MaxDraw;
        Ism->CachedMaxDrawDistance = MaxDraw;
    }
}

void AAlbionWorldActor::UpdateEntitySkinning(
    uint32 EntityAddr,
    const FVector& WorldPosUE,
    const FQuat& WorldRotUE,
    UProceduralMeshComponent* Comp,
    FAlbionEntityRigData& Rig,
    double Now)
{
    if (!Comp || !Rig.bHasSkinned || SkinBatchPhase != ESkinBatchPhase::Idle) return;
    const double SkinDt = Now - Rig.LastSkinUpdateAt;
    if (SkinDt < 0.030) return;
    if (Rig.SkinVertCount == 0)
    {
        for (const TSharedPtr<FAlbionDecodedModel>& M : Rig.Models)
        {
            if (!M.IsValid()) continue;
            for (const FAlbionMeshSection& Sec : M->Sections)
            {
                if (Sec.bIsSkinned) Rig.SkinVertCount += Sec.Vertices.Num();
            }
        }
        Rig.SkinVertCount = FMath::Max(1, Rig.SkinVertCount);
    }
    // A crowd turning into view can make many rigs due at once. Keep their uploads within the time-based
    // frame budget (SkinFrameBudget), with room for one larger rig when it is first in line. Rigs that do
    // not fit are carried in DeferredSkinCandidates and drained on the following frames.
    if (SkinQueuedVertsThisFrame > 0 && SkinQueuedVertsThisFrame + Rig.SkinVertCount > SkinFrameBudget) return;

    // Update damped world velocity for cloth secondary motion
    if (Rig.bHasPrevWorldPos && SkinDt > 0.001 && SkinDt < 0.5)
    {
        const FVector InstVel = (WorldPosUE - Rig.PrevWorldPos) / SkinDt;
        const FVector ClampedVel = InstVel.GetClampedToMaxSize(600.0);
        Rig.SmoothedVel = FMath::Lerp(Rig.SmoothedVel, ClampedVel, 0.25);
    }
    else
    {
        Rig.SmoothedVel = FVector::ZeroVector;
    }
    Rig.PrevWorldPos = WorldPosUE;
    Rig.bHasPrevWorldPos = true;

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();

    if (!Rig.bRigMapped)
    {
        if (Now < Rig.NextPoseRetryAt) return;
        TArray<FString> GuestNames;
        if (!Bridge.GetEntityBoneNames(EntityAddr, GuestNames) || GuestNames.Num() == 0)
        {
            Rig.NextPoseRetryAt = Now + 1.0;
            return;
        }
        TMap<FString, int32> NameToGuest;
        NameToGuest.Reserve(GuestNames.Num());
        for (int32 g = 0; g < GuestNames.Num(); ++g)
        {
            const FString Key = GuestNames[g].ToLower();
            if (!Key.IsEmpty() && !NameToGuest.Contains(Key))
            {
                NameToGuest.Add(Key, g);
            }
        }
        Rig.GuestBoneCount = GuestNames.Num();
        Rig.ModelToGuest.SetNum(Rig.Models.Num());
        int32 TotalMapped = 0;
        for (int32 mi = 0; mi < Rig.Models.Num(); ++mi)
        {
            const TSharedPtr<FAlbionDecodedModel>& M = Rig.Models[mi];
            TArray<int32>& Map = Rig.ModelToGuest[mi];
            if (!M.IsValid() || M->Bones.Num() == 0) continue;
            Map.Init(-1, M->Bones.Num());
            for (int32 b = 0; b < M->Bones.Num(); ++b)
            {
                if (const int32* GIdx = NameToGuest.Find(M->Bones[b].Name.ToLower()))
                {
                    Map[b] = *GIdx;
                    ++TotalMapped;
                }
            }
        }
        {
            // Rig diagnostics, once per model: a part whose bones mostly fail to map renders in its bind pose.
            static TSet<FString> LoggedRigMaps;
            for (int32 mi = 0; mi < Rig.Models.Num(); ++mi)
            {
                const TSharedPtr<FAlbionDecodedModel>& M = Rig.Models[mi];
                if (!M.IsValid() || !M->bHasSkinnedSections || M->Bones.Num() == 0 || LoggedRigMaps.Contains(M->VirtualPath)) continue;
                int32 Mapped = 0;
                for (const int32 G : Rig.ModelToGuest[mi]) if (G >= 0) ++Mapped;
                if (TotalMapped == 0 || Mapped * 2 < M->Bones.Num())
                {
                    LoggedRigMaps.Add(M->VirtualPath);
                    FString Missing;
                    int32 Shown = 0;
                    for (int32 b = 0; b < M->Bones.Num() && Shown < 6; ++b)
                    {
                        if (Rig.ModelToGuest[mi][b] < 0) { Missing += M->Bones[b].Name + TEXT(" "); ++Shown; }
                    }
                    UE_LOG(LogAlbionHost, Display, TEXT("[RigMap] weak mapping model=%s mapped=%d/%d guestBones=%d missing(sample)=%s"),
                        *M->VirtualPath, Mapped, M->Bones.Num(), GuestNames.Num(), *Missing);
                }
            }
        }
        if (TotalMapped == 0)
        {
            Rig.bHasSkinned = false;
            ++RigMapFailures;
            return;
        }
        Rig.bRigMapped = true;
    }

    uint32 Space = 0;
    bool bTorn = false;
    if (!Bridge.GetEntityPose(EntityAddr, ScratchPoseTfs, ScratchPoseParents, Space, bTorn))
    {
        return;
    }
    if (bTorn || (Space != 1u && Space != 2u) || ScratchPoseParents.Num() != Rig.GuestBoneCount)
    {
        return;
    }

    int32 ModelVotes = 0;
    int32 LocalVotes = 0;
    for (int32 mi = 0; mi < Rig.Models.Num(); ++mi)
    {
        const TSharedPtr<FAlbionDecodedModel>& M = Rig.Models[mi];
        if (!M.IsValid() || !M->bHasSkinnedSections) continue;
        const TArray<int32>& Map = Rig.ModelToGuest[mi];
        for (int32 b = 0; b < M->Bones.Num(); ++b)
        {
            const int32 P = M->Bones[b].ParentId;
            if (P < 0 || P >= M->Bones.Num() || M->Bones[b].LocalRestLengthMeters < 0.04f) continue;
            const int32 GB = Map[b];
            const int32 GP = Map[P];
            if (GB < 0 || GP < 0) continue;

            const FVector TB(ScratchPoseTfs[GB * 12 + 4], ScratchPoseTfs[GB * 12 + 5], ScratchPoseTfs[GB * 12 + 6]);
            const FVector TP(ScratchPoseTfs[GP * 12 + 4], ScratchPoseTfs[GP * 12 + 5], ScratchPoseTfs[GP * 12 + 6]);
            if (TB.ContainsNaN() || TP.ContainsNaN() || TB.SizeSquared() > 2500.0 || TP.SizeSquared() > 2500.0)
            {
                return;
            }

            const float RestLen = M->Bones[b].LocalRestLengthMeters;
            const float ModelStep = static_cast<float>((TB - TP).Size());
            const float LocalLen = static_cast<float>(TB.Size());
            const float ErrModel = FMath::Abs(ModelStep - RestLen);
            const float ErrLocal = FMath::Abs(LocalLen - RestLen);
            if (ErrModel + 0.02f < ErrLocal) ++ModelVotes;
            else if (ErrLocal + 0.02f < ErrModel) ++LocalVotes;
        }
    }

    if (LocalVotes > ModelVotes || (LocalVotes >= 3 && ModelVotes >= 3 && LocalVotes * 3 >= ModelVotes))
    {
        return;
    }

    Rig.LastSkinUpdateAt = Now;
    SkinQueuedVertsThisFrame += Rig.SkinVertCount;
    if (!Rig.bAppliedPoseOnce)
    {
        Rig.bAppliedPoseOnce = true;
        ++ActiveSkinnedRigs;
        if (Rig.bHasCloth) ++ActiveClothRigs;
    }

    static const TArray<FVector2D> EmptyUVs;
    static const TArray<FColor> EmptyColors;
    static const TArray<FProcMeshTangent> EmptyTangents;

    TArray<FTransform> PoseGlobal;
    TArray<uint8> PoseComputed;
    TSharedPtr<TArray<FMatrix>, ESPMode::ThreadSafe> SkinMats;

    int32 SecIdx = 0;
    for (int32 mi = 0; mi < Rig.Models.Num(); ++mi)
    {
        const TSharedPtr<FAlbionDecodedModel>& M = Rig.Models[mi];
        if (!M.IsValid()) continue;

        const bool bSkinModel = M->bHasSkinnedSections && M->Bones.Num() > 0 && Rig.ModelToGuest.IsValidIndex(mi);
        if (bSkinModel)
        {
            const int32 NumBones = M->Bones.Num();
            const TArray<int32>& Map = Rig.ModelToGuest[mi];
            PoseGlobal.Init(FTransform::Identity, NumBones);
            PoseComputed.Init(0, NumBones);
            SkinMats = MakeShared<TArray<FMatrix>, ESPMode::ThreadSafe>();
            SkinMats->SetNumUninitialized(NumBones);

            TFunction<void(int32, int32)> ComputePoseGlobal = [&](int32 Idx, int32 Depth)
            {
                if (Idx < 0 || Idx >= NumBones || PoseComputed[Idx] != 0 || Depth > 256) return;
                PoseComputed[Idx] = 1;
                const int32 G = Map[Idx];
                if (G >= 0 && G < Rig.GuestBoneCount)
                {
                    const float* F = ScratchPoseTfs.GetData() + G * 12;
                    const FQuat QG(F[0], F[1], F[2], F[3]);
                    const FVector TG(F[4], F[5], F[6]);
                    auto SafeScale = [](float V) -> float
                    {
                        return (FMath::IsFinite(V) && V > 0.05f && V < 10.0f) ? V : 1.0f;
                    };
                    if (TG.ContainsNaN() || TG.SizeSquared() > 2500.0)
                    {
                        PoseGlobal[Idx] = M->GlobalRestUnreal[Idx];
                    }
                    else
                    {
                        PoseGlobal[Idx] = FTransform(
                            FAlbionHostBridge::GuestQuatToUnreal(QG),
                            FAlbionHostBridge::GuestPosToUnreal(TG),
                            FVector(SafeScale(F[8]), SafeScale(F[9]), SafeScale(F[10])));
                    }
                }
                else
                {
                    const int32 P = M->Bones[Idx].ParentId;
                    if (P >= 0 && P < NumBones && P != Idx)
                    {
                        ComputePoseGlobal(P, Depth + 1);
                        FTransform ParentNoScale = PoseGlobal[P];
                        ParentNoScale.SetScale3D(FVector::OneVector);
                        PoseGlobal[Idx] = M->Bones[Idx].LocalRestUnreal * ParentNoScale;
                    }
                    else
                    {
                        PoseGlobal[Idx] = M->Bones[Idx].LocalRestUnreal;
                    }
                }
            };

            for (int32 b = 0; b < NumBones; ++b)
            {
                ComputePoseGlobal(b, 0);
                (*SkinMats)[b] = M->InvBindUnreal[b].ToMatrixWithScale() * PoseGlobal[b].ToMatrixWithScale();
            }
        }

        for (const FAlbionMeshSection& Sec : M->Sections)
        {
            if (Sec.Triangles.Num() < 3) continue;
            if (bSkinModel && Sec.bIsSkinned && Sec.BoneIndices.Num() == Sec.Vertices.Num())
            {
                const int32 VCount = Sec.Vertices.Num();
                const bool bApplyCloth = Sec.bHasCloth && Sec.ClothFreedom.Num() == VCount;
                FVector LocalClothForce = FVector::ZeroVector;
                if (bApplyCloth)
                {
                    // Inertia drag (-velocity) + guest wind converted into entity local space, bounded <= 7cm
                    const FVector WorldForce = (-Rig.SmoothedVel * 0.015) + (CurrentWindDirUE * (CurrentWindSpeed * 1.4));
                    LocalClothForce = WorldRotUE.UnrotateVector(WorldForce).GetClampedToMaxSize(6.5);
                }

                // The batch owns the cooked model and bone matrices for the worker.
                FAlbionSkinWorkItem& Item = PendingSkinWork.AddDefaulted_GetRef();
                Item.Comp = Comp;
                Item.SecIdx = SecIdx;
                Item.Model = M;
                Item.Sec = &Sec;
                Item.Mats = SkinMats;
                Item.bApplyCloth = bApplyCloth;
                Item.ClothForce = LocalClothForce;
                Item.Now = Now;
                Item.bPackPose = Comp->IsA<UAlbionSkinnedMeshComponent>();
            }
            ++SecIdx;
        }
    }
}

void AAlbionWorldActor::FlushSkinWork()
{
    if (PendingSkinWork.IsEmpty()) return;
    check(SkinBatchPhase == ESkinBatchPhase::Idle);
    if (bForceSynchronousSkinning || IsRegionCovered() ||
        (SkinQueuedVertsThisFrame < 8000 && CurrentFramePerf.SkinSections == 0))
    {
        ComputeSkinWork(PendingSkinWork);
        ApplySkinWork(PendingSkinWork);
        PendingSkinWork.Reset();
        return;
    }

    SkinBatch = UE::Tasks::Launch(TEXT("AlbionSkinBatch"), [Work = MoveTemp(PendingSkinWork)]() mutable
    {
        ComputeSkinWork(Work);
        return MoveTemp(Work);
    });
    SkinBatchPhase = ESkinBatchPhase::Computing;
}

void AAlbionWorldActor::CollectSkinWork()
{
    if (SkinBatchPhase == ESkinBatchPhase::Idle || !SkinBatch.IsCompleted()) return;
    if (SkinBatchPhase == ESkinBatchPhase::Computing)
    {
        PendingSkinWork = MoveTemp(SkinBatch.GetResult());
        ApplySkinWork(PendingSkinWork);
        PendingSkinWork.Reset();
    }
    SkinBatch = {};
    SkinBatchPhase = ESkinBatchPhase::Idle;
}

void AAlbionWorldActor::ComputeSkinWork(TArray<FAlbionSkinWorkItem>& Work)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionComputeSkinWork);
    ParallelFor(Work.Num(), [&Work](int32 Index)
    {
        FAlbionSkinWorkItem& It = Work[Index];
        const FAlbionMeshSection& Sec = *It.Sec;
        const TArray<FMatrix>& Mats = *It.Mats;
        const int32 VCount = Sec.Vertices.Num();
        const int32 MaxB = Mats.Num();
        TSharedPtr<FAlbionSkinnedSectionPose, ESPMode::ThreadSafe> Pose;
        const bool bSkinTangents = Sec.Tangents.Num() == VCount;
        if (It.bPackPose)
        {
            Pose = MakeShared<FAlbionSkinnedSectionPose, ESPMode::ThreadSafe>();
            Pose->Positions.SetNumUninitialized(VCount);
            Pose->Tangents.SetNumUninitialized(VCount * 2);
        }
        else
        {
            It.OutP.SetNumUninitialized(VCount);
            It.OutN.SetNumUninitialized(VCount);
        }
        for (int32 v = 0; v < VCount; ++v)
        {
            const FIntVector4& BI = Sec.BoneIndices[v];
            const FVector4f& BW = Sec.BoneWeights[v];
            const FVector& BindP = Sec.Vertices[v];
            const FVector& BindN = Sec.Normals[v];

            FVector OutP = FVector::ZeroVector;
            FVector OutN = FVector::ZeroVector;
            FVector OutT = FVector::ZeroVector;
            const FVector BindT = bSkinTangents ? Sec.Tangents[v].TangentX : FVector(1.0, 0.0, 0.0);
            const int32 IdxArr[4] = { BI.X, BI.Y, BI.Z, BI.W };
            const float WtArr[4] = { BW.X, BW.Y, BW.Z, BW.W };
            for (int32 k = 0; k < 4; ++k)
            {
                const float W = WtArr[k];
                if (W <= 0.0f) continue;
                const int32 B = IdxArr[k];
                if (B >= 0 && B < MaxB)
                {
                    OutP += Mats[B].TransformPosition(BindP) * W;
                    OutN += Mats[B].TransformVector(BindN) * W;
                    if (Pose.IsValid()) OutT += Mats[B].TransformVector(BindT) * W;
                }
            }
            if (It.bApplyCloth)
            {
                const float Free = Sec.ClothFreedom[v];
                if (Free > 0.02f)
                {
                    const float Flutter = FMath::Sin(static_cast<float>(It.Now * 4.5) + static_cast<float>(BindP.X * 0.08 + BindP.Y * 0.08)) * 0.85f;
                    OutP += (It.ClothForce + FVector(0.0, Flutter, -0.45)) * static_cast<double>(Free);
                }
            }
            const FVector N = OutN.GetSafeNormal(1e-6, FVector::UpVector);
            if (Pose.IsValid())
            {
                // Tangent frame follows the bones (normal maps stay aligned); Gram-Schmidt keeps it orthogonal.
                FVector T = OutT - N * FVector::DotProduct(OutT, N);
                if (!T.Normalize(1e-6)) T = FVector::CrossProduct(N, FMath::Abs(N.Z) < 0.9 ? FVector::UpVector : FVector::ForwardVector).GetSafeNormal();
                Pose->Positions[v] = FVector3f(OutP);
                FPackedNormal PZ{FVector3f(N)};
                PZ.Vector.W = (bSkinTangents && Sec.Tangents[v].bFlipTangentY) ? -127 : 127;
                Pose->Tangents[v * 2] = FPackedNormal(FVector3f(T));
                Pose->Tangents[v * 2 + 1] = PZ;
            }
            else
            {
                It.OutP[v] = OutP;
                It.OutN[v] = N;
            }
        }
        It.OutPose = MoveTemp(Pose);
    });

}

void AAlbionWorldActor::ApplySkinWork(const TArray<FAlbionSkinWorkItem>& Work)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionApplySkinWork);
    static const TArray<FVector2D> EmptyUVs;
    static const TArray<FColor> EmptyColors;
    static const TArray<FProcMeshTangent> EmptyTangents;
    for (const FAlbionSkinWorkItem& It : Work)
    {
        if (UProceduralMeshComponent* C = It.Comp.Get(); C && C->IsRegistered())
        {
            if (It.OutPose.IsValid())
            {
                if (UAlbionSkinnedMeshComponent* S = Cast<UAlbionSkinnedMeshComponent>(C))
                {
                    S->UpdateSkinnedSection(It.SecIdx, It.OutPose);
                    ++CurrentFramePerf.SkinSections;
                    CurrentFramePerf.SkinVerts += It.OutPose->Positions.Num();
                }
                continue;
            }
            C->UpdateMeshSection(It.SecIdx, It.OutP, It.OutN, EmptyUVs, EmptyColors, EmptyTangents);
            ++CurrentFramePerf.SkinSections;
            CurrentFramePerf.SkinVerts += It.OutP.Num();
        }
    }
}

void AAlbionWorldActor::AdvanceEntityBlends(float DeltaTime)
{
    constexpr float GuestPeriod = static_cast<float>(FAlbionGuestPacer::Period);
    for (auto& Pair : EntityLastTransforms)
    {
        FAlbionEntityTransformCache& TfCache = Pair.Value;
        if (TfCache.BlendRemaining <= 0.0f) continue;
        UProceduralMeshComponent* Comp = EntityComponents.FindRef(Pair.Key);
        const bool bIsHeroEnt = Pair.Key == LastSyncHeroAddress;
        const bool bBlendHero = TfCache.bValid && TfCache.bBlendAllowed && (!bIsHeroEnt || bLastBlendHeroPresentation);
        if (!Comp || !bBlendHero)
        {
            TfCache.BlendRemaining = 0.0f;
            if (Comp)
            {
                Comp->SetWorldLocationAndRotation(TfCache.Pos, TfCache.Rot, false, nullptr);
                ++CurrentFramePerf.XformCalls;
            }
            continue;
        }
        TfCache.BlendRemaining = FMath::Max(0.0f, TfCache.BlendRemaining - DeltaTime);
        const float Alpha = 1.0f - TfCache.BlendRemaining / GuestPeriod;
        const FVector DrawPos = FMath::Lerp(TfCache.BlendStartPosition, TfCache.Pos, Alpha);
        const FQuat DrawRot = FQuat::Slerp(TfCache.BlendStartRotation, TfCache.Rot, Alpha);
        Comp->SetWorldLocationAndRotation(DrawPos, DrawRot, false, nullptr);
        ++CurrentFramePerf.XformCalls;
        if (bLiveQaMode && Alpha < 1.0f && !DrawPos.Equals(TfCache.Pos, 0.01))
        {
            if (bIsHeroEnt) ++LiveQaInterpolatedHeroFrames; else ++LiveQaInterpolatedNpcFrames;
        }
    }
}

void AAlbionWorldActor::ApplyHeroAttachmentPresentation()
{
    // While a parent's mesh is blended between guest poses (the hero under mouse-look, nearby moving NPCs),
    // items the guest has attached to it (weapons in hand or sheathed, carried props) would otherwise jump
    // straight to the new guest pose and lead the hand by up to one guest tick. Move them by the parent's
    // presentation offset; restore the guest pose once the parent's blend ends.
    TMap<uint32, FTransform, TInlineSetAllocator<32>> ParentDelta;
    TSet<uint32, DefaultKeyFuncs<uint32>, TInlineSetAllocator<64>> OffsetNow;
    bool bHeroOffset = false;
    for (const TPair<uint32, uint32>& Pair : AttachParentByChild)
    {
        const uint32 Parent = Pair.Value;
        if (!bBlendNpcChildren && Parent != LastSyncHeroAddress && !AttachOffsetChildren.Contains(Pair.Key)) continue;
        const FTransform* Delta = ParentDelta.Find(Parent);
        if (!Delta)
        {
            FTransform D = FTransform::Identity;
            const FAlbionEntityTransformCache* PTf = EntityLastTransforms.Find(Parent);
            if (PTf && PTf->bValid && PTf->BlendRemaining > 0.0f)
            {
                if (UProceduralMeshComponent* PComp = EntityComponents.FindRef(Parent))
                {
                    const FTransform Guest(PTf->Rot, PTf->Pos);
                    const FTransform Drawn(PComp->GetComponentQuat(), PComp->GetComponentLocation());
                    D = Guest.Inverse() * Drawn;
                }
            }
            Delta = &ParentDelta.Add(Parent, D);
        }
        const bool bOffset = !Delta->GetLocation().IsNearlyZero(0.05) || !Delta->GetRotation().Equals(FQuat::Identity, 1e-5);
        if (!bOffset && !AttachOffsetChildren.Contains(Pair.Key)) continue;

        if (const FAlbionStaticEntityInstance* SI = StaticEntityInstances.Find(Pair.Key))
        {
            if (UStaticMeshComponent* FC = SI->bFaded ? SI->FadeComp.Get() : nullptr)
            {
                const FTransform G(SI->LastRot, SI->LastPos, FVector(SI->LastScale));
                FC->SetWorldTransform(bOffset ? G * *Delta : G);
            }
            else if (UInstancedStaticMeshComponent* Ism = StaticEntityISMs.FindRef(SI->Sig))
            {
                const FTransform G(SI->LastRot, SI->LastPos, FVector(SI->LastScale));
                Ism->UpdateInstanceTransformById(SI->InstanceId, bOffset ? G * *Delta : G, true, false);
                ++CurrentFramePerf.XformCalls;
            }
        }
        else if (UProceduralMeshComponent* C = EntityComponents.FindRef(Pair.Key))
        {
            const FAlbionEntityTransformCache* T = EntityLastTransforms.Find(Pair.Key);
            if (!T || !T->bValid || T->BlendRemaining > 0.0f) continue;
            const FTransform G(T->Rot, T->Pos);
            const FTransform D = bOffset ? G * *Delta : G;
            C->SetWorldLocationAndRotation(D.GetLocation(), D.GetRotation(), false, nullptr);
            ++CurrentFramePerf.XformCalls;
        }
        if (bOffset)
        {
            OffsetNow.Add(Pair.Key);
            if (Parent == LastSyncHeroAddress) bHeroOffset = true;
        }
    }
    if (bHeroOffset) ++LiveQaAttachedBlendFrames;
    AttachOffsetChildren.Reset();
    for (const uint32 C : OffsetNow) AttachOffsetChildren.Add(C);
}

void AAlbionWorldActor::DrainDeferredSkinCandidates(double Now, float DeltaTime)
{
    if (DeferredSkinCandidates.IsEmpty() || SkinBatchPhase != ESkinBatchPhase::Idle) return;
    int32 Consumed = 0;
    for (; Consumed < DeferredSkinCandidates.Num(); ++Consumed)
    {
        const FDeferredSkinCand& Cand = DeferredSkinCandidates[Consumed];
        UProceduralMeshComponent* Comp = EntityComponents.FindRef(Cand.Address);
        FAlbionEntityRigData* Rig = EntityRigs.Find(Cand.Address);
        if (!Comp || !Rig) continue;
        if (SkinQueuedVertsThisFrame > 0 && SkinQueuedVertsThisFrame + FMath::Max(1, Rig->SkinVertCount) > SkinFrameBudget) break;
        const double Prev = Rig->LastSkinUpdateAt;
        UpdateEntitySkinning(Cand.Address, Cand.Position, Cand.Rotation, Comp, *Rig, Now);
        if (Rig->LastSkinUpdateAt != Prev) ++CurrentFramePerf.SkinUpdated;
    }
    if (Consumed > 0)
    {
        DeferredSkinCandidates.RemoveAt(0, Consumed, EAllowShrinking::No);
    }
}

void AAlbionWorldActor::SyncEntities(float DeltaTime)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionSyncEntities);
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsInGame() || !Bridge.WorldIsActive()) return;
    if (!BnkFs.IsValid() || !BnkMountDone.IsValid() || !BnkMountDone->Load()) return;

    const double TCollectSkinStart = FPlatformTime::Seconds();
    CollectSkinWork();
    CurrentFramePerf.EntitiesSkinMs += static_cast<float>((FPlatformTime::Seconds() - TCollectSkinStart) * 1000.0);
    SkinQueuedVertsThisFrame = 0;

    // Guest-paced gate: entity state only changes when the guest advances (30 Hz). Re-scan when the guest
    // frame changes, while covered or catching up on spawns, or after two guest periods as a time fallback.
    // Everything else on in-between frames is time-based (hero blend, deferred skin budget), never frame-count based.
    {
        const double GateNow = FPlatformTime::Seconds();
        const uint32 GuestFrameNow = Bridge.GetGuestFrame();
        const bool bGateCovered = IsRegionCovered() || bLastFrameVisuallyCovered;
        const bool bFullSync = !bGuestPacedEntitySync || bGateCovered || bEntitySyncPendingWork ||
            GuestFrameNow == 0u || GuestFrameNow != LastEntitySyncGuestFrame ||
            (GateNow - LastEntityFullSyncAt) >= 2.0 * FAlbionGuestPacer::Period;
        if (!bFullSync)
        {
            TRACE_CPUPROFILER_EVENT_SCOPE(AlbionSyncEntitiesLight);
            const double TLight = FPlatformTime::Seconds();
            AdvanceEntityBlends(DeltaTime);
            ApplyHeroAttachmentPresentation();
            CurrentFramePerf.EntitiesXformMs += static_cast<float>((FPlatformTime::Seconds() - TLight) * 1000.0);
            const double TSkinLight = FPlatformTime::Seconds();
            DrainDeferredSkinCandidates(GateNow, DeltaTime);
            FlushSkinWork();
            CurrentFramePerf.EntitiesSkinMs += static_cast<float>((FPlatformTime::Seconds() - TSkinLight) * 1000.0);
            return;
        }
        LastEntitySyncGuestFrame = GuestFrameNow;
        LastEntityFullSyncAt = GateNow;
    }

    const double TGetEntStart = FPlatformTime::Seconds();
    uint32 Unknown = 0;
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(AlbionReadGuestEntities);
        Bridge.GetEntities(ScratchEntities, Unknown);
        Bridge.GetAttachments(ScratchAttachments);
        AttachParentByChild.Reset();
        for (const FAlbionGuestAttachment& A : ScratchAttachments)
        {
            if (A.Child != 0u && A.Parent != 0u) AttachParentByChild.Add(A.Child, A.Parent);
        }
        LastCompanionDogAddress = Bridge.GetCompanionDog();
    }
    CurrentFramePerf.EntitiesGetMs = static_cast<float>((FPlatformTime::Seconds() - TGetEntStart) * 1000.0);

    TSet<uint32> Seen;
    Seen.Reserve(ScratchEntities.Num());

    const double Now = FPlatformTime::Seconds();
    const bool bCovered = IsRegionCovered() || bLastFrameVisuallyCovered;
    FAlbionHeroVitals HeroVitals;
    Bridge.TryGetHeroVitals(HeroVitals);
    const bool bBlendHeroPresentation = bMouseLookCaptured && !bCovered && !bLastReticuleActive &&
        !Bridge.IsRangedMouseAimActive();
    LastSyncHeroAddress = HeroVitals.Hero;
    bLastBlendHeroPresentation = bBlendHeroPresentation;
    const bool bCheckAppearance = (Now >= NextEntityAppearanceCheckAt);
    if (bCheckAppearance)
    {
        NextEntityAppearanceCheckAt = Now + 0.4;
    }
    int32 NewMeshesThisFrame = 0;
    const int32 MaxNewMeshesPerFrame = bCovered ? 64 : 8;
    const double CreateBudgetMs = bCovered ? 14.0 : 3.0;
    const double SyncCreateWallStart = FPlatformTime::Seconds();

    struct FMissingEntityCand
    {
        int32 EntityIdx = 0;
        FVector PosUE = FVector::ZeroVector;
        double DistSq = 0.0;
    };
    TArray<FMissingEntityCand> MissingEntities;

    struct FSkinCandidate
    {
        uint32 Address;
        FVector Position;
        FQuat Rotation;
        UProceduralMeshComponent* Component;
        double LastUpdateAt;
        double DistanceSq;
    };
    TArray<FSkinCandidate, TInlineAllocator<128>> SkinCandidates;
    const FVector CameraForward = GuestCamera ? GuestCamera->GetForwardVector() : FVector::ForwardVector;
    const double SkinViewDot = GuestCamera ?
        FMath::Cos(FMath::DegreesToRadians(FMath::Min(85.0, static_cast<double>(GuestCamera->FieldOfView) * 0.5 + 40.0))) : 0.0;

    TArray<uint32> PartHashes;
    TArray<TSharedPtr<FAlbionDecodedModel>> DecodedParts;

    const double TPhaseLoopStart = FPlatformTime::Seconds();

    // Read-only classification in parallel (no container is modified until the serial pass below): culling,
    // map lookups and the "instanced and unchanged" test, which covers most of a town's ~4,400 entities.
    ScratchEntityPre.SetNumUninitialized(ScratchEntities.Num());
    FAlbionEntityPre* Pre = ScratchEntityPre.GetData();
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(AlbionEntityClassify);
        const FVector CamPos = LastValidCameraPos;
        const bool bAppearanceFrame = bCheckAppearance;
        const uint32 HeroAddr = HeroVitals.Hero;
        const uint32 DogAddr = LastCompanionDogAddress;
        auto IsPrincipalAddr = [HeroAddr, DogAddr](uint32 A) { return A != 0u && (A == HeroAddr || A == DogAddr); };
        const bool bFadeReady = bDitherFade && SurfaceFadeMaterial && MaskedFadeMaterial;
        ParallelFor(TEXT("AlbionEntityClassify"), ScratchEntities.Num(), 256, [&](int32 Idx)
        {
            FAlbionEntityPre& P = Pre[Idx];
            P = FAlbionEntityPre{};
            const FAlbionGuestEntity& E = ScratchEntities[Idx];
            if (E.Address == 0) return;
            // Principals and what hangs on them are never hidden by the camera-occlusion fade (guest sub_822112D8).
            const uint32* ParentAddr = AttachParentByChild.Find(E.Address);
            const bool bPrincipal = IsPrincipalAddr(E.Address) || (ParentAddr && IsPrincipalAddr(*ParentAddr));
            if (!E.IsDrawnFor(bPrincipal)) return;
            P.Opacity = FMath::Clamp(bPrincipal ? E.Alpha : E.Alpha * E.CameraAlpha, 0.0f, 1.0f);
            // The camera-occlusion fade (CameraAlpha alone, not gameplay Alpha) is a dithered fade in the guest; with
            // no per-entity fade in our materials, hide occluders once they are more than half faded, not draw solid.
            // Rigged characters fade with dithered materials below; static instances cannot, so they keep the hide.
            if (!bPrincipal && bCameraFadeHide && E.CameraAlpha < 0.5f && !bFadeReady) return;
            if (E.Position.ContainsNaN() || E.Position.Size() > 50000.0) return;
            P.PosUE = FAlbionHostBridge::GuestPosToUnreal(E.Position);
            P.DistSq = FVector::DistSquared(P.PosUE, CamPos);
            constexpr double EntityRadiusCm = 14000.0;
            constexpr double StructureRadiusCm = 42000.0;
            if (P.DistSq > FMath::Square(EntityRadiusCm) &&
                (P.DistSq > FMath::Square(StructureRadiusCm) || !LongRangeStructureModelHashes.Contains(E.ModelHash)))
            {
                return;
            }
            P.bInRange = true;
            P.SI = StaticEntityInstances.Find(E.Address);
            if (P.SI && !(P.SI->bMorph && bAppearanceFrame && P.DistSq <= (1800.0 * 1800.0)))
            {
                const FQuat SiRot = FAlbionHostBridge::GuestQuatToUnreal(E.Rotation);
                const float SiScale = (FMath::IsFinite(E.Scale) && E.Scale > 0.01f && E.Scale < 50.0f) ? E.Scale : 1.0f;
                P.bStaticUnchanged = !P.SI->bFaded && (!bFadeReady || P.Opacity >= 0.995f) && P.SI->LastPos.Equals(P.PosUE, 0.01) && P.SI->LastRot.Equals(SiRot, 1e-6) &&
                    FMath::IsNearlyEqual(P.SI->LastScale, SiScale, 1e-4f);
            }
        });
    }

    for (int32 EntIdx = 0; EntIdx < ScratchEntities.Num(); ++EntIdx)
    {
        const FAlbionEntityPre& P = Pre[EntIdx];
        if (!P.bInRange) continue;
        const FAlbionGuestEntity& E = ScratchEntities[EntIdx];
        Seen.Add(E.Address);
        if (P.bStaticUnchanged) continue;

        const FVector PosUE = P.PosUE;
        const double DistSq = P.DistSq;

        // Already instanced (non-skinned stock model): only touch the instance when its transform really changed.
        FAlbionStaticEntityInstance* SI = P.SI;
        if (SI && SI->bMorph && bCheckAppearance && DistSq <= (1800.0 * 1800.0) && NewMeshesThisFrame < MaxNewMeshesPerFrame)
        {
            // Same appearance check as the procedural path: a changed part list respawns the entity.
            PartHashes.Reset();
            uint32 BuiltCount = 0;
            Bridge.GetEntityMorphParts(E.Address, PartHashes, BuiltCount);
            if (PartHashes.Num() == 0)
            {
                uint32 MeshTotal = 0;
                Bridge.GetEntityMeshParts(E.Address, PartHashes, MeshTotal);
            }
            if (PartHashes.Num() > 0)
            {
                uint64 LiveSig = 1469598103934665603ULL;
                for (uint32 H : PartHashes)
                {
                    LiveSig = (LiveSig ^ H) * 1099511628211ULL;
                }
                if ((LiveSig | (1ULL << 63)) != SI->Sig)
                {
                    ReleaseStaticEntityFade(*SI, false);
                    if (UInstancedStaticMeshComponent* OldIsm = StaticEntityISMs.FindRef(SI->Sig))
                    {
                        OldIsm->RemoveInstanceById(SI->InstanceId);
                    }
                    StaticEntityInstances.Remove(E.Address);
                    SI = nullptr;
                    MissingEntities.Add({ EntIdx, PosUE, DistSq });
                    continue;
                }
            }
        }
        if (SI)
        {
            const FQuat SiRot = FAlbionHostBridge::GuestQuatToUnreal(E.Rotation);
            const float SiScale = (FMath::IsFinite(E.Scale) && E.Scale > 0.01f && E.Scale < 50.0f) ? E.Scale : 1.0f;
            const bool bMoved = !SI->LastPos.Equals(PosUE, 0.01) || !SI->LastRot.Equals(SiRot, 1e-6) || !FMath::IsNearlyEqual(SI->LastScale, SiScale, 1e-4f);
            if (bMoved)
            {
                if (UInstancedStaticMeshComponent* SiIsm = SI->bFaded ? nullptr : StaticEntityISMs.FindRef(SI->Sig))
                {
                    const double TXf = FPlatformTime::Seconds();
                    const bool bJump = FVector::DistSquared(SI->LastPos, PosUE) > (200.0 * 200.0);
                    SiIsm->UpdateInstanceTransformById(SI->InstanceId, FTransform(SiRot, PosUE, FVector(SiScale)), true, bJump);
                    ++CurrentFramePerf.XformCalls;
                    CurrentFramePerf.EntitiesXformMs += static_cast<float>((FPlatformTime::Seconds() - TXf) * 1000.0);
                }
                SI->LastPos = PosUE;
                SI->LastRot = SiRot;
                SI->LastScale = SiScale;
            }
            if (bDitherFade && SurfaceFadeMaterial && MaskedFadeMaterial && (SI->bFaded || P.Opacity < 0.995f))
            {
                UpdateStaticEntityFade(*SI, P.Opacity);
            }
            continue;
        }

        UProceduralMeshComponent* Comp = EntityComponents.FindRef(E.Address);

        // Periodically verify nearby morphable/skinned entities (e.g. Hero equipping new weapons/clothing)
        if (Comp && bCheckAppearance && DistSq <= (1800.0 * 1800.0) && E.ModelHash == 0u && NewMeshesThisFrame < MaxNewMeshesPerFrame)
        {
            PartHashes.Reset();
            uint32 BuiltCount = 0;
            Bridge.GetEntityMorphParts(E.Address, PartHashes, BuiltCount);
            if (PartHashes.Num() == 0)
            {
                uint32 MeshTotal = 0;
                Bridge.GetEntityMeshParts(E.Address, PartHashes, MeshTotal);
            }
            if (PartHashes.Num() > 0)
            {
                uint64 LiveSig = 1469598103934665603ULL;
                for (uint32 H : PartHashes)
                {
                    LiveSig = (LiveSig ^ H) * 1099511628211ULL;
                }
                const uint64* OldSig = EntityAppearanceSigs.Find(E.Address);
                if (!OldSig || *OldSig != LiveSig)
                {
                    Comp->DestroyComponent();
                    if (FAlbionEntityRigData* OldRig = EntityRigs.Find(E.Address))
                    {
                        if (OldRig->bAppliedPoseOnce && ActiveSkinnedRigs > 0) --ActiveSkinnedRigs;
                        if (OldRig->bAppliedPoseOnce && OldRig->bHasCloth && ActiveClothRigs > 0) --ActiveClothRigs;
                    }
                    EntityComponents.Remove(E.Address);
                    EntityAppearanceSigs.Remove(E.Address);
                    EntityMorphAddresses.Remove(E.Address);
                    EntityRigs.Remove(E.Address);
                    Comp = nullptr;
                }
            }
        }

        if (!Comp)
        {
            if (const double* RetryAt = NonVisualRetryAt.Find(E.Address))
            {
                if (Now < *RetryAt) continue;
            }
            MissingEntities.Add({ EntIdx, PosUE, DistSq });
            continue;
        }

        const double TXformStart = FPlatformTime::Seconds();
        const FQuat RotUE = FAlbionHostBridge::GuestQuatToUnreal(E.Rotation);
        const float SafeScale = (FMath::IsFinite(E.Scale) && E.Scale > 0.01f && E.Scale < 50.0f) ? E.Scale : 1.0f;
        FAlbionEntityTransformCache& TfCache = EntityLastTransforms.FindOrAdd(E.Address);
        const bool bTfUnchanged = TfCache.bValid &&
            TfCache.Pos.Equals(PosUE, 0.01) && TfCache.Rot.Equals(RotUE, 1e-6) && FMath::IsNearlyEqual(TfCache.Scale, SafeScale, 1e-4f);
        constexpr float GuestPeriod = static_cast<float>(FAlbionGuestPacer::Period);
        // Smooth guest-tick motion: the hero while mouse-look drives the camera, and (since 2026-12-10) moving
        // skinned NPCs, creatures and the dog within 20 m, so 30 Hz guest steps do not judder at high frame rates.
        const bool bIsHeroEnt = E.Address == HeroVitals.Hero;
        const bool bBlendHero = TfCache.bValid && (bIsHeroEnt ? bBlendHeroPresentation
            : (bBlendNpcMotion && !bCovered && DistSq <= (2000.0 * 2000.0) && EntityRigs.Contains(E.Address)));
        TfCache.bBlendAllowed = bBlendHero;
        if (!bTfUnchanged)
        {
            const bool bLargeJump = FVector::DistSquared(Comp->GetComponentLocation(), PosUE) > (200.0 * 200.0);
            if (bBlendHero && !bLargeJump)
            {
                TfCache.BlendStartPosition = Comp->GetComponentLocation();
                TfCache.BlendStartRotation = Comp->GetComponentQuat();
                TfCache.BlendRemaining = GuestPeriod;
            }
            else
            {
                TfCache.BlendRemaining = 0.0f;
                const ETeleportType MoveTel = bLargeJump ? ETeleportType::TeleportPhysics : ETeleportType::None;
                Comp->SetWorldLocationAndRotation(PosUE, RotUE, false, nullptr, MoveTel);
                ++CurrentFramePerf.XformCalls;
            }
            if (!TfCache.bValid || !FMath::IsNearlyEqual(TfCache.Scale, SafeScale, 1e-4f))
            {
                Comp->SetWorldScale3D(FVector(SafeScale));
            }
            TfCache.Pos = PosUE;
            TfCache.Rot = RotUE;
            TfCache.Scale = SafeScale;
            TfCache.bValid = true;
        }
        if (TfCache.BlendRemaining > 0.0f)
        {
            TfCache.BlendRemaining = bBlendHero ? FMath::Max(0.0f, TfCache.BlendRemaining - DeltaTime) : 0.0f;
            const float Alpha = 1.0f - TfCache.BlendRemaining / GuestPeriod;
            const FVector DrawPos = FMath::Lerp(TfCache.BlendStartPosition, TfCache.Pos, Alpha);
            const FQuat DrawRot = FQuat::Slerp(TfCache.BlendStartRotation, TfCache.Rot, Alpha);
            Comp->SetWorldLocationAndRotation(DrawPos, DrawRot, false, nullptr);
            ++CurrentFramePerf.XformCalls;
            if (bLiveQaMode && Alpha < 1.0f && !DrawPos.Equals(TfCache.Pos, 0.01))
            {
                if (bIsHeroEnt) ++LiveQaInterpolatedHeroFrames; else ++LiveQaInterpolatedNpcFrames;
            }
        }
        CurrentFramePerf.EntitiesXformMs += static_cast<float>((FPlatformTime::Seconds() - TXformStart) * 1000.0);

        // Dithered entity fade (guest sub_82572A58 opacity = Alpha * CameraAlpha; principals ignore CameraAlpha).
        if (bDitherFade && SurfaceFadeMaterial && MaskedFadeMaterial)
        {
            if (FAlbionEntityRigData* FadeRig = EntityRigs.Find(E.Address))
            {
                const uint32* FadeParent = AttachParentByChild.Find(E.Address);
                const auto IsPrin = [&](uint32 A) { return A != 0u && (A == HeroVitals.Hero || A == LastCompanionDogAddress); };
                const bool bPrin = IsPrin(E.Address) || (FadeParent && IsPrin(*FadeParent));
                const float Opacity = FMath::Clamp(bPrin ? E.Alpha : E.Alpha * E.CameraAlpha, 0.0f, 1.0f);
                const bool bWantFade = Opacity < 0.995f;
                if (bWantFade != FadeRig->bFadeMaterials)
                {
                    ApplyEntityFadeMaterials(Comp, FadeRig->Models, bWantFade);
                    FadeRig->bFadeMaterials = bWantFade;
                    FadeRig->LastFadeOpacity = -1.0f;
                    ++EntityFadeSwaps;
                }
                if (bWantFade && !FMath::IsNearlyEqual(FadeRig->LastFadeOpacity, Opacity, 0.004f))
                {
                    Comp->SetCustomPrimitiveDataFloat(0, Opacity);
                    FadeRig->LastFadeOpacity = Opacity;
                }
            }
        }

        // Rigs are drawn out to the 140 m entity radius, so they must be posed out there too, or distant NPCs
        // stand in their bind (T) pose. Beyond 38 m: a first pose at once, then 2 Hz while in view.
        if (SkinBatchPhase == ESkinBatchPhase::Idle && DistSq <= (14000.0 * 14000.0))
        {
            FAlbionEntityRigData* Rig = EntityRigs.Find(E.Address);
            // Re-skinning is invisible work for rigs well outside the view: skip them (already-posed rigs only,
            // generous angular margin and always-on inside 6 m) and they resume the moment they turn toward the view.
            bool bSkinInView = true;
            if (Rig && Rig->bAppliedPoseOnce && DistSq > (600.0 * 600.0) && GuestCamera)
            {
                const FVector ToEnt = (PosUE - LastValidCameraPos).GetSafeNormal();
                bSkinInView = FVector::DotProduct(ToEnt, CameraForward) >= SkinViewDot;
            }
            // Distance-based skin rate (time-based): full guest rate up close, 15 Hz mid-range, 10 Hz far.
            // Each skinned section upload is a full PMC vertex-buffer rebuild on the render thread.
            const double SkinInterval = (!bSkinRateLod || DistSq <= (1500.0 * 1500.0)) ? 0.030
                : (DistSq <= (2500.0 * 2500.0) ? 0.062 : (DistSq <= (3800.0 * 3800.0) ? 0.095 : 0.5));
            if (Rig && Rig->bHasSkinned && bSkinInView && Now - Rig->LastSkinUpdateAt >= SkinInterval)
            {
                SkinCandidates.Add({ E.Address, PosUE, RotUE, Comp, Rig->LastSkinUpdateAt, DistSq });
            }
        }
    }

    CurrentFramePerf.EntitiesLoopMs = static_cast<float>((FPlatformTime::Seconds() - TPhaseLoopStart) * 1000.0);
    if (!SkinCandidates.IsEmpty())
    {
        const double TSkinStart = FPlatformTime::Seconds();
        const uint32 HeroAddress = HeroVitals.Hero;
        SkinCandidates.Sort([HeroAddress](const FSkinCandidate& A, const FSkinCandidate& B)
        {
            const bool bHeroA = A.Address == HeroAddress;
            const bool bHeroB = B.Address == HeroAddress;
            if (bHeroA != bHeroB) return bHeroA;
            if (A.LastUpdateAt != B.LastUpdateAt) return A.LastUpdateAt < B.LastUpdateAt;
            return A.DistanceSq < B.DistanceSq;
        });
        // Spread this guest frame's rig updates over the guest period by time, not frame parity: each frame takes a
        // share proportional to its DeltaTime, and what does not fit waits in DeferredSkinCandidates for the next frames.
        int32 TotalCandVerts = 0;
        for (const FSkinCandidate& Candidate : SkinCandidates)
        {
            if (const FAlbionEntityRigData* R = EntityRigs.Find(Candidate.Address)) TotalCandVerts += FMath::Max(1, R->SkinVertCount);
        }
        const double ShareOfPeriod = FMath::Clamp(static_cast<double>(DeltaTime) / FAlbionGuestPacer::Period, 0.05, 1.0);
        SkinFrameBudget = FMath::Clamp(static_cast<int32>(TotalCandVerts * ShareOfPeriod) + 1, 6000, MaxSkinVertsPerFrame);
        DeferredSkinCandidates.Reset();
        for (int32 ci = 0; ci < SkinCandidates.Num(); ++ci)
        {
            const FSkinCandidate& Candidate = SkinCandidates[ci];
            FAlbionEntityRigData& Rig = EntityRigs.FindChecked(Candidate.Address);
            if (SkinQueuedVertsThisFrame > 0 && SkinQueuedVertsThisFrame + FMath::Max(1, Rig.SkinVertCount) > SkinFrameBudget)
            {
                for (int32 rest = ci; rest < SkinCandidates.Num(); ++rest)
                {
                    const FSkinCandidate& R = SkinCandidates[rest];
                    DeferredSkinCandidates.Add({ R.Address, R.Position, R.Rotation, R.DistanceSq });
                }
                break;
            }
            UpdateEntitySkinning(Candidate.Address, Candidate.Position, Candidate.Rotation, Candidate.Component, Rig, Now);
            if (Rig.LastSkinUpdateAt != Candidate.LastUpdateAt) ++CurrentFramePerf.SkinUpdated;
        }
        CurrentFramePerf.EntitiesSkinMs += static_cast<float>((FPlatformTime::Seconds() - TSkinStart) * 1000.0);
    }
    else
    {
        DeferredSkinCandidates.Reset();
    }

    // Spawn missing entities prioritized closest-to-camera first under a strict frame-time budget
    // so nearby Hero/NPCs appear immediately and distant streaming never causes 130-170ms visible frame hitches.
    int32 PendingNearbyCount = 0;
    bEntitySyncPendingWork = false;
    const double TPhaseMissingStart = FPlatformTime::Seconds();
    if (MissingEntities.Num() > 0)
    {
        if (MissingEntities.Num() > 1)
        {
            MissingEntities.Sort([](const FMissingEntityCand& A, const FMissingEntityCand& B) { return A.DistSq < B.DistSq; });
        }

        // While covered, parallel pre-decode models & textures for the closest batch so entity warmup finishes rapidly
        if (bCovered)
        {
            const int32 PreBatch = FMath::Min(MissingEntities.Num(), 96);
            TArray<FString> MissingMdls;
            TSet<FString> SeenMdls;
            for (int32 mi = 0; mi < PreBatch; ++mi)
            {
                const FAlbionGuestEntity& E = ScratchEntities[MissingEntities[mi].EntityIdx];
                if (E.ModelHash != 0u)
                {
                    FString MdlPath;
                    if (BnkFs->ResolveHash(E.ModelHash, MdlPath))
                    {
                        const FString Norm = FAlbionBnkFileSystem::NormalizeVirtualPath(MdlPath);
                        if (!Norm.IsEmpty() && !ModelCache.Contains(Norm) && !FailedModels.Contains(Norm) && !SeenMdls.Contains(Norm))
                        {
                            SeenMdls.Add(Norm);
                            MissingMdls.Add(Norm);
                        }
                    }
                }
            }
            if (MissingMdls.Num() > 0)
            {
                struct FEntMdlJob { FString Norm; TSharedPtr<FAlbionDecodedModel> Model; bool bOk = false; };
                TArray<FEntMdlJob> Jobs;
                Jobs.SetNum(MissingMdls.Num());
                for (int32 i = 0; i < MissingMdls.Num(); ++i) Jobs[i].Norm = MissingMdls[i];
                FAlbionBnkFileSystem* Fs = BnkFs.Get();
                ParallelFor(Jobs.Num(), [&](int32 Idx)
                {
                    FEntMdlJob& J = Jobs[Idx];
                    TArray<uint8> Bytes;
                    bool bRead = Fs->ReadFile(J.Norm, Bytes);
                    if (!bRead && J.Norm.StartsWith(TEXT("data/"))) bRead = Fs->ReadFile(J.Norm.Mid(5), Bytes);
                    if (!bRead && !J.Norm.EndsWith(TEXT(".mdl"))) bRead = Fs->ReadFile(J.Norm + TEXT(".mdl"), Bytes);
                    if (!bRead) return;
                    TSharedPtr<FAlbionDecodedModel> Dec = MakeShared<FAlbionDecodedModel>();
                    FString Err;
                    if (FAlbionAssetDecoders::DecodeMdlModel(Bytes, J.Norm, *Dec, Err))
                    {
                        J.Model = MoveTemp(Dec);
                        J.bOk = true;
                    }
                });
                TArray<TPair<FString, bool>> BatchTexReqs;
                for (FEntMdlJob& J : Jobs)
                {
                    if (J.bOk && J.Model.IsValid())
                    {
                        for (const FAlbionMeshSection& Sec : J.Model->Sections)
                        {
                            if (!Sec.DiffuseTexturePath.IsEmpty()) BatchTexReqs.Add({ Sec.DiffuseTexturePath, true });
                            if (!Sec.NormalTexturePath.IsEmpty()) BatchTexReqs.Add({ Sec.NormalTexturePath, false });
                            if (!Sec.SpecularTexturePath.IsEmpty()) BatchTexReqs.Add({ Sec.SpecularTexturePath, false });
                            if (!Sec.EmissiveTexturePath.IsEmpty()) BatchTexReqs.Add({ Sec.EmissiveTexturePath, true });
                        }
                        ModelCache.Add(J.Norm, MoveTemp(J.Model));
                    }
                    else
                    {
                        FailedModels.Add(J.Norm);
                    }
                }
                PreloadTexturesParallel(BatchTexReqs);
            }
        }

        int32 ProcessedIdx = 0;
        for (; ProcessedIdx < MissingEntities.Num(); ++ProcessedIdx)
        {
            const FMissingEntityCand& Cand = MissingEntities[ProcessedIdx];
            const FAlbionGuestEntity& E = ScratchEntities[Cand.EntityIdx];
            const bool bFastCachedStatic = bUseStaticEntityInstancing && (E.ModelHash != 0u) &&
                StaticModelMeshCache.Contains(static_cast<uint64>(E.ModelHash));
            const double ElapsedCreateMs = (FPlatformTime::Seconds() - SyncCreateWallStart) * 1000.0;
            if (!bFastCachedStatic)
            {
                if (NewMeshesThisFrame >= MaxNewMeshesPerFrame) break;
                if (NewMeshesThisFrame > 0 && ElapsedCreateMs >= CreateBudgetMs) break;
            }
            else if (ElapsedCreateMs >= (bCovered ? 16.0 : 4.5))
            {
                break;
            }

            PartHashes.Reset();
            if (E.ModelHash != 0u)
            {
                PartHashes.Add(E.ModelHash);
            }
            else
            {
                uint32 BuiltCount = 0;
                Bridge.GetEntityMorphParts(E.Address, PartHashes, BuiltCount);
                if (PartHashes.Num() == 0)
                {
                    uint32 MeshTotal = 0;
                    Bridge.GetEntityMeshParts(E.Address, PartHashes, MeshTotal);
                }
            }

            if (PartHashes.Num() == 0)
            {
                NonVisualRetryAt.Add(E.Address, Now + 2.5);
                continue;
            }

            DecodedParts.Reset();
            uint64 Sig = 1469598103934665603ULL;
            bool bAnySkinned = false;
            bool bAnyHiddenRegion = false;
            TMap<uint32, TSet<FString>> HiddenRegions;
            if (E.ModelHash == 0u && PartHashes.Num() > 1)
            {
                Bridge.GetEntityHiddenRegions(E.Address, HiddenRegions);
            }
            for (uint32 H : PartHashes)
            {
                Sig = (Sig ^ H) * 1099511628211ULL;
                FString MdlPath;
                TSharedPtr<FAlbionDecodedModel> Model;
                if (BnkFs->ResolveHash(H, MdlPath) && GetOrDecodeModel(MdlPath, Model) && Model.IsValid())
                {
                    if (const TSet<FString>* Covered = HiddenRegions.Find(H))
                    {
                        auto IsCovered = [Covered](const FAlbionMeshSection& Section)
                        {
                            if (Section.HideRegion.IsEmpty()) return false;
                            TArray<FString> Names;
                            Section.HideRegion.ToLower().ParseIntoArray(Names, TEXT(";"), true);
                            return Names.ContainsByPredicate([Covered](const FString& Name) { return Covered->Contains(Name); });
                        };
                        if (Model->Sections.ContainsByPredicate(IsCovered))
                        {
                            Model = MakeShared<FAlbionDecodedModel>(*Model);
                            const int32 Hidden = Model->Sections.RemoveAll(IsCovered);
                            bAnyHiddenRegion = true;
                            if (bLiveQaMode)
                            {
                                UE_LOG(LogAlbionHost, Display, TEXT("[Clothing] entity=0x%X part='%s' hidden=%d"), E.Address, *MdlPath, Hidden);
                            }
                            if (Model->Sections.IsEmpty()) continue;
                        }
                    }
                    if (Model->bHasSkinnedSections) bAnySkinned = true;
                    DecodedParts.Add(Model);
                }
            }

            if (DecodedParts.Num() == 0)
            {
                NonVisualRetryAt.Add(E.Address, Now + 5.0);
                continue;
            }

            // Non-skinned single stock model: render as an instance of a cached runtime static mesh.
            // Non-skinned morph-part entities (ModelHash == 0, no hidden regions) share this path keyed by their part signature.
            const bool bStockStatic = E.ModelHash != 0u && DecodedParts.Num() == 1;
            const bool bMorphStatic = bStaticMorphEntities && E.ModelHash == 0u && !bAnyHiddenRegion;
            if (bUseStaticEntityInstancing && !bAnySkinned && (bStockStatic || bMorphStatic))
            {
                const uint64 StaticSig = bStockStatic ? static_cast<uint64>(E.ModelHash) : (Sig | (1ULL << 63));
                const double TStaticStart = FPlatformTime::Seconds();
                const bool bHadMesh = StaticModelMeshCache.Contains(StaticSig);
                UStaticMesh* SMesh = GetOrBuildStaticMeshForSig(StaticSig, DecodedParts);
                if (!bHadMesh) ++NewMeshesThisFrame;
                if (SMesh)
                {
                    if (UInstancedStaticMeshComponent* Ism = GetOrCreateStaticEntityISM(StaticSig, SMesh))
                    {
                        const FQuat NewRot = FAlbionHostBridge::GuestQuatToUnreal(E.Rotation);
                        const float NewScale = (FMath::IsFinite(E.Scale) && E.Scale > 0.01f && E.Scale < 50.0f) ? E.Scale : 1.0f;
                        FAlbionStaticEntityInstance NewInst;
                        NewInst.Sig = StaticSig;
                        NewInst.bMorph = !bStockStatic;
                        NewInst.InstanceId = Ism->AddInstanceById(FTransform(NewRot, Cand.PosUE, FVector(NewScale)), true);
                        NewInst.LastPos = Cand.PosUE;
                        NewInst.LastRot = NewRot;
                        NewInst.LastScale = NewScale;
                        StaticEntityInstances.Add(E.Address, NewInst);
                        NonVisualRetryAt.Remove(E.Address);
                        CurrentFramePerf.EntitiesCreateMs += static_cast<float>((FPlatformTime::Seconds() - TStaticStart) * 1000.0);
                        continue;
                    }
                }
            }

            const double TCreateStart = FPlatformTime::Seconds();
            ++NewMeshesThisFrame;
            const FQuat RotUE = FAlbionHostBridge::GuestQuatToUnreal(E.Rotation);
            const float SafeScale = (FMath::IsFinite(E.Scale) && E.Scale > 0.01f && E.Scale < 50.0f) ? E.Scale : 1.0f;
            UProceduralMeshComponent* Comp = bStaticSkinnedEntities
                ? NewObject<UAlbionSkinnedMeshComponent>(this)
                : NewObject<UProceduralMeshComponent>(this);
            Comp->SetupAttachment(RootScene);
            ConfigureVisualMeshComponent(Comp);
            Comp->bUseAsyncCooking = false;
            BuildProceduralMeshFromModels(Comp, DecodedParts);
            if (UAlbionSkinnedMeshComponent* SkinComp = Cast<UAlbionSkinnedMeshComponent>(Comp))
            {
                SkinComp->SetUsePoseSafeBounds(bAnySkinned); // static entities keep their tight bind-pose bounds
            }
            Comp->SetRelativeLocationAndRotation(Cand.PosUE, RotUE);
            Comp->SetRelativeScale3D(FVector(SafeScale));
            Comp->RegisterComponent();
            CurrentFramePerf.EntitiesCreateMs += static_cast<float>((FPlatformTime::Seconds() - TCreateStart) * 1000.0);

            EntityComponents.Add(E.Address, Comp);
            EntityAppearanceSigs.Add(E.Address, Sig);
            if (E.ModelHash == 0u) EntityMorphAddresses.Add(E.Address);
            NonVisualRetryAt.Remove(E.Address);
            FAlbionEntityTransformCache& TfCache = EntityLastTransforms.FindOrAdd(E.Address);
            TfCache.Pos = Cand.PosUE;
            TfCache.Rot = RotUE;
            TfCache.Scale = SafeScale;
            TfCache.bValid = true;

            if (bAnySkinned)
            {
                FAlbionEntityRigData Rig;
                Rig.Models = DecodedParts;
                Rig.bHasSkinned = true;
                for (const TSharedPtr<FAlbionDecodedModel>& M : DecodedParts)
                {
                    if (!M.IsValid()) continue;
                    for (const FAlbionMeshSection& S : M->Sections)
                    {
                        if (S.bHasCloth) { Rig.bHasCloth = true; break; }
                    }
                    if (Rig.bHasCloth) break;
                }
                FAlbionEntityRigData& AddedRig = EntityRigs.Add(E.Address, MoveTemp(Rig));
                if (Cand.DistSq <= (3800.0 * 3800.0))
                {
                    const double TSkinStart = FPlatformTime::Seconds();
                    const double PrevSkinAt = AddedRig.LastSkinUpdateAt;
                    UpdateEntitySkinning(E.Address, Cand.PosUE, RotUE, Comp, AddedRig, Now);
                    if (AddedRig.LastSkinUpdateAt != PrevSkinAt)
                    {
                        ++CurrentFramePerf.SkinUpdated;
                    }
                    CurrentFramePerf.EntitiesSkinMs += static_cast<float>((FPlatformTime::Seconds() - TSkinStart) * 1000.0);
                }
            }
        }

        // Spawning stopped on budget: keep full scans running until the backlog is created.
        bEntitySyncPendingWork = ProcessedIdx < MissingEntities.Num();

        // Count remaining unspawned entities within 35 m so covered transition readiness knows when nearby scene is populated
        for (int32 rem = ProcessedIdx; rem < MissingEntities.Num(); ++rem)
        {
            if (MissingEntities[rem].DistSq <= (3500.0 * 3500.0))
            {
                ++PendingNearbyCount;
            }
        }
    }
    TransitionPendingNearbyEntities = PendingNearbyCount;
    CurrentFramePerf.EntitiesMissingMs = static_cast<float>((FPlatformTime::Seconds() - TPhaseMissingStart) * 1000.0);
    CurrentFramePerf.EntitiesMissingCount = MissingEntities.Num();

    const double TSkinFlush = FPlatformTime::Seconds();
    FlushSkinWork();
    CurrentFramePerf.EntitiesSkinMs += static_cast<float>((FPlatformTime::Seconds() - TSkinFlush) * 1000.0);

    ApplyHeroAttachmentPresentation();
    const double TPhaseTailStart = FPlatformTime::Seconds();
    ON_SCOPE_EXIT { CurrentFramePerf.EntitiesTailMs = static_cast<float>((FPlatformTime::Seconds() - TPhaseTailStart) * 1000.0); };
    TArray<uint32> StaticToRemove;
    for (const auto& Pair : StaticEntityInstances)
    {
        if (!Seen.Contains(Pair.Key))
        {
            StaticToRemove.Add(Pair.Key);
        }
    }
    for (uint32 Addr : StaticToRemove)
    {
        if (FAlbionStaticEntityInstance* SI = StaticEntityInstances.Find(Addr))
        {
            ReleaseStaticEntityFade(*SI, false);
            if (UInstancedStaticMeshComponent* SiIsm = StaticEntityISMs.FindRef(SI->Sig))
            {
                SiIsm->RemoveInstanceById(SI->InstanceId);
            }
        }
        StaticEntityInstances.Remove(Addr);
    }

    TArray<uint32> ToRemove;
    for (const auto& Pair : EntityComponents)
    {
        if (!Seen.Contains(Pair.Key))
        {
            ToRemove.Add(Pair.Key);
        }
    }
    for (uint32 Addr : ToRemove)
    {
        if (UProceduralMeshComponent* Comp = EntityComponents.FindRef(Addr))
        {
            Comp->DestroyComponent();
        }
        if (FAlbionEntityRigData* Rig = EntityRigs.Find(Addr))
        {
            if (Rig->bAppliedPoseOnce && ActiveSkinnedRigs > 0) --ActiveSkinnedRigs;
            if (Rig->bAppliedPoseOnce && Rig->bHasCloth && ActiveClothRigs > 0) --ActiveClothRigs;
        }
        EntityComponents.Remove(Addr);
        EntityAppearanceSigs.Remove(Addr);
        EntityMorphAddresses.Remove(Addr);
        EntityRigs.Remove(Addr);
        EntityLastTransforms.Remove(Addr);
    }
}

void AAlbionWorldActor::UpdateOverlay(float DeltaTime)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionOverlay);
    if (!OverlayWidget.IsValid()) return;
    LastOverlayDeltaTime = DeltaTime;

    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    UAlbionGameInstance* GI = Cast<UAlbionGameInstance>(GetGameInstance());

    FAlbionUiSnapshot Snap;
    Snap.bGuestUp = Bridge.IsGuestUp();
    Snap.bBnkMounted = BnkMountDone.IsValid() && BnkMountDone->Load();
    Snap.bFrontEndUp = Bridge.FrontEndGuiIsUp();
    Snap.bInGame = Bridge.IsInGame();
    Snap.bPlayingVideo = VideoPlayer.IsPlaying();
    Snap.VideoTexture = VideoPlayer.GetTexture();
    Snap.VideoName = VideoPlayer.GetCurrentMovieName();
    Snap.bShowHelp = bShowHelp;
    Snap.bShowTelemetry = bShowTelemetry || FParse::Param(FCommandLine::Get(), TEXT("AlbionShowTelemetry"));
    Snap.Fps = SmoothedFps;
    Snap.LevelName = CurrentLevelName;
    Snap.ScenarioName = CurrentScenarioName;
    Snap.EntityCount = ScratchEntities.Num();
    Snap.RenderedEntities = (EntityComponents.Num() + StaticEntityInstances.Num());
    Snap.TerrainChunks = TerrainComponents.Num();
    Snap.TerrainLightmaps = TerrainLightmapCount;
    Snap.PropMeshes = TotalStaticPropInstances;
    Snap.WaterBodies = ActiveWaterBodyCount;
    Snap.LocalLights = ActiveLocalLightCount;
    Snap.FxMeshes = ActiveFxMeshCount;
    Snap.ParticleQuads = ActiveParticleQuads;
    Snap.MistVolumes = ActiveMistVolumeCount;
    if (AudioComp)
    {
        const FAlbionAudioTelemetry AT = AudioComp->GetTelemetry();
        Snap.AudioFramesPulled = AT.FramesPulled;
        Snap.AudioRms = AT.RecentRms;
    }
    Snap.VerifiedSaveRoot = GI ? GI->GetVerifiedSaveRoot() : FString();
    if (Snap.VerifiedSaveRoot.IsEmpty() && Snap.bGuestUp)
    {
        Snap.VerifiedSaveRoot = Bridge.GetSaveRoot();
    }

    if (Snap.bGuestUp)
    {
        double SimSec = 0.0;
        Bridge.TryGetSimClock(SimSec, Snap.SimTick);

        if (Snap.bFrontEndUp)
        {
            Bridge.TryGetFrontEnd(Snap.FrontEnd);
            {
                static double LastTitleEventPost = 0.0;
                const double NowFe = FPlatformTime::Seconds();
                if (Snap.FrontEnd.ScreenKind == 1 && !Snap.FrontEnd.bCanPressA && (!bPostedTitleLegalEvents || (NowFe - LastTitleEventPost) >= 0.45))
                {
                    bPostedTitleLegalEvents = true;
                    LastTitleEventPost = NowFe;
                    Bridge.PostFrontEndAction(TEXT("PresentationEvent:frontendstartupscreen::END_LEGAL"));
                    Bridge.PostFrontEndAction(TEXT("PresentationEvent:frontendstartupscreen::CAN_PRESS_A"));
                }
                else if (Snap.FrontEnd.ScreenKind == 1 && Snap.FrontEnd.State == 10 && (!bPostedTitleEndStarted || (NowFe - LastTitleEventPost) >= 0.45))
                {
                    bPostedTitleEndStarted = true;
                    LastTitleEventPost = NowFe;
                    Bridge.PostFrontEndAction(TEXT("PresentationEvent:frontendstartupscreen::END_STARTED"));
                }
            }
            const double Now = FPlatformTime::Seconds();
            if (Now >= SaveCardsRefreshAt)
            {
                SaveCardsRefreshAt = Now + 0.25;
                uint32 Cursor = 0;
                Bridge.GetSaveCards(CachedSaveCards, Cursor);
                Bridge.TryGetSaveState(Snap.SaveState);
                if (Snap.SaveState.Count < 0)
                {
                    Bridge.RefreshSaveState();
                    Bridge.TryGetSaveState(Snap.SaveState);
                }
            }
            else
            {
                Bridge.TryGetSaveState(Snap.SaveState);
            }
            Snap.SaveCards = CachedSaveCards;

            // Original Fable II FrontEnd Gameface presentations:
            // Layer 1: scrollingbackground.bgf (painted Albion panorama backdrop)
            // Layer 2: frontendstartupscreen.bgf (Title) or frontendmainmenu.bgf (Main Menu + Load Game 6-card fan)
            const bool bCanFeBgf = BnkFs.IsValid() && BnkMountDone.IsValid() && BnkMountDone->Load() && !Snap.bInGame && !Snap.bPlayingVideo;
            if (bCanFeBgf)
            {
                const uint32 FePres = Bridge.GetFrontEndPresentation();
                FString FeBgfName;
                if (const FAlbionBgfToldStore::FPresentationState* FeTold = BgfToldStore.FindState(FePres))
                {
                    FeBgfName = FeTold->SourceFile;
                }
                if (FeBgfName.IsEmpty())
                {
                    FeBgfName = (Snap.FrontEnd.ScreenKind == 1u) ? TEXT("frontendstartupscreen") : TEXT("frontendmainmenu");
                }
                const FString FeStem = FPaths::GetBaseFilename(FeBgfName).ToLower();

                float Aspect = 16.0f / 9.0f;
                if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
                {
                    const FIntPoint Sz = GEngine->GameViewport->Viewport->GetSizeXY();
                    if (Sz.X > 0 && Sz.Y > 0) Aspect = static_cast<float>(Sz.X) / static_cast<float>(Sz.Y);
                }

                auto ResolveTexFn = [&](const FString& TexPath) -> UTexture2D*
                {
                    bool bDummyCut = false;
                    return GetOrLoadTexture(TexPath, true, bDummyCut);
                };
                auto ResolveTextFn = [&](const FString& Tag) -> FString
                {
                    return ModHost.IsValid() ? ModHost->ResolveText(Tag) : Tag;
                };

                const double TBgfStart = FPlatformTime::Seconds();
                Snap.BgfScreenQuads.Reset();
                Snap.BgfScreenHitRects.Reset();

                // Layer 1: scrollingbackground.bgf panorama behind Title / Main Menu
                if (TSharedPtr<FAlbionBgfPresentation> ScrollDoc = BgfToldStore.GetOrLoadPresentation(*BnkFs, TEXT("scrollingbackground")))
                {
                    const uint32 ScrollPres = BgfToldStore.FindPresentationAddrByStem(TEXT("scrollingbackground"));
                    FAlbionBgfScreenOverrides BgOv;
                    BgOv.bApplyRestState = true;
                    BgOv.bApplyWidescreen = true;
                    BgOv.bAppendToOutQuads = false;
                    BgOv.LayerZBias = 120.0f;
                    ScrollDoc->EvaluatePresentation(
                        ScrollPres, 1, Now, Aspect, *BnkFs,
                        FontLibrary.IsLoaded() ? &FontLibrary : nullptr,
                        &BgfToldStore, ResolveTexFn, ResolveTextFn,
                        Snap.BgfScreenQuads, nullptr, nullptr, &BgOv, nullptr);
                }

                // Layer 2: frontendstartupscreen.bgf or frontendmainmenu.bgf
                if (TSharedPtr<FAlbionBgfPresentation> FeDoc = BgfToldStore.GetOrLoadPresentation(*BnkFs, FeBgfName))
                {
                    FAlbionBgfScreenOverrides FeOv;
                    FeOv.bAppendToOutQuads = (Snap.BgfScreenQuads.Num() > 0);
                    FeOv.LayerZBias = 0.0f;
                    BuildFrontEndBgfOverrides(Snap, FeStem, FeOv);
                    ApplyFooterHintFade(FeOv, FeStem);

                    int32 TextQ = 0, ToldA = 0;
                    FeDoc->EvaluatePresentation(
                        FePres,
                        Snap.FrontEnd.SceneSlide,
                        Now,
                        Aspect,
                        *BnkFs,
                        FontLibrary.IsLoaded() ? &FontLibrary : nullptr,
                        &BgfToldStore,
                        ResolveTexFn,
                        ResolveTextFn,
                        Snap.BgfScreenQuads,
                        &TextQ,
                        &ToldA,
                        &FeOv,
                        &Snap.BgfScreenHitRects);
                }
                CurrentFramePerf.BgfEvalMs += static_cast<float>((FPlatformTime::Seconds() - TBgfStart) * 1000.0);
                Snap.bBgfFrontEndActive = (Snap.BgfScreenQuads.Num() > 0);
                LastBgfScreenQuadCount = Snap.BgfScreenQuads.Num();
            }
        }

        if (Bridge.TryGetLoadingScreen(Snap.Loading) && Snap.Loading.Screen != 0 && Snap.Loading.Fade > 0.01f)
        {
            Snap.bLoadingScreen = true;
            Snap.LoadingArtName = Bridge.GetLoadingScreenArtName();
            if (!Snap.LoadingArtName.IsEmpty() && BnkFs.IsValid() && BnkMountDone.IsValid() && BnkMountDone->Load())
            {
                bool bDummyCut = false;
                UTexture2D* ArtTex = GetOrLoadTexture(Snap.LoadingArtName, true, bDummyCut);
                if (!ArtTex && !Snap.LoadingArtName.Contains(TEXT("/")))
                {
                    ArtTex = GetOrLoadTexture(TEXT("art/gui/loadingscreens/") + Snap.LoadingArtName, true, bDummyCut);
                }
                Snap.LoadingArtTexture = ArtTex;
            }
            {
                float LoadAspect = 16.0f / 9.0f;
                if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
                {
                    const FIntPoint Sz = GEngine->GameViewport->Viewport->GetSizeXY();
                    if (Sz.X > 0 && Sz.Y > 0) LoadAspect = static_cast<float>(Sz.X) / static_cast<float>(Sz.Y);
                }
                BuildLoadingScreenQuads(Snap, LoadAspect);
            }
        }

        // Runtime Guest Screen Fade (above HUD/FrontEnd, below Loading Screen & Video)
        {
            FLinearColor FadeCol = FLinearColor::Transparent;
            float FadeProg = 0.0f;
            bool bFadeLocked = false;
            if (Bridge.TryGetScreenFade(FadeCol, FadeProg, bFadeLocked) && FadeCol.A > 0.01f)
            {
                Snap.bScreenFadeCovering = true;
                Snap.ScreenFadeColor = FLinearColor(
                    FMath::Clamp(FadeCol.R, 0.0f, 1.0f),
                    FMath::Clamp(FadeCol.G, 0.0f, 1.0f),
                    FMath::Clamp(FadeCol.B, 0.0f, 1.0f),
                    FMath::Clamp(FadeCol.A, 0.0f, 1.0f));
            }
            if (IsRegionCovered())
            {
                Snap.bScreenFadeCovering = true;
                Snap.ScreenFadeColor = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);
            }
            bLastScreenFadeCovering = Snap.bScreenFadeCovering;
            bLastFrameVisuallyCovered = (Snap.bLoadingScreen && Snap.Loading.Fade >= 0.90f) ||
                (Snap.bScreenFadeCovering && Snap.ScreenFadeColor.A >= 0.90f) ||
                Snap.bPlayingVideo || IsRegionCovered();
        }

        if (Snap.bInGame)
        {
            if (!bRegisteredInGamePlayer)
            {
                Bridge.PostFrontEndAction(TEXT("RegisterPlayer"));
                bRegisteredInGamePlayer = true;
            }
            Bridge.TryGetHeroVitals(Snap.Vitals);
            const double NowUi = FPlatformTime::Seconds();
            Snap.bHasCheatMenu = ModHost.IsValid() && ModHost->HasCheatMenu();
            if (ModHost.IsValid())
            {
                Snap.ModNoticeText = ModHost->GetLastNoticeSummary();
                FAlbionModNotice ActiveNotice;
                if (ModHost->GetRecentNotice(NowUi, ActiveNotice))
                {
                    Snap.ModNoticeActiveHud = ActiveNotice.Text.IsEmpty() ? ActiveNotice.Title : ActiveNotice.Text;
                }
            }
            uint32 PauseScr = 0, PauseMod = 0, PauseMode = 0, PauseTab = 0;
            bool bHavePause = Bridge.TryGetPauseState(PauseScr, PauseMod, PauseMode, PauseTab);
            uint32 IgActiveScr = 31u;
            {
                FAlbionInGameScreens IgCheck;
                if (Bridge.TryGetInGameScreens(IgCheck))
                {
                    IgActiveScr = IgCheck.ActiveScreenId;
                }
            }
            LastActiveInGameScreenId = IgActiveScr;
            if ((!bHavePause || PauseScr == 31u) && (IgActiveScr == 12u || IgActiveScr == 11u || IgActiveScr == 8u))
            {
                bHavePause = true;
                PauseScr = IgActiveScr;
                PauseMod = 0u;
                PauseMode = 1u;
                PauseTab = 0u;
            }
            if (PauseScr != 12u)
            {
                EpilogueRewardCount = 0;
            }
            if (bHavePause && PauseScr != 31u)
            {
                Snap.bPauseMenuOpen = true;
                Snap.PauseTab = PauseTab;
                Snap.PauseScreenId = PauseScr;
                Snap.PauseModalId = PauseMod;
                Snap.PauseModalMode = PauseMode;
                bLastRouterModalUp = (PauseMode == 2u || PauseMode == 3u || PauseMode == 5u);
                LastRouterModalId = PauseMod;
                LastRouterModalMode = PauseMode;
                LastRouterModalScreenId = PauseScr;
                if (!bLastRouterModalUp)
                {
                    ActiveRouterModalKind = 0u;
                    ActiveRouterModalId = 0u;
                    ActiveRouterModalBodyRaw.Reset();
                    ActiveRouterModalBody.Reset();
                }
                else
                {
                    Snap.RouterModalBody = ActiveRouterModalBody;
                }
                Snap.PauseTabsMask = Bridge.PauseTabsAvailable();
                Snap.MenuScreenId = Bridge.GetMenuScreenId();
                Snap.bHasMenuBox = Bridge.TryGetMenuBox(Snap.MenuBox);
                if (IsTravelDestinationPicker(PauseScr, PauseMod, PauseMode) && Snap.bHasMenuBox && Snap.MenuBox.bOpen &&
                    StatedMenuBoxAddress != 0u && Snap.MenuBox.Count == StatedMenuBoxLabels.Num())
                {
                    Snap.TravelDestinationTitle = StatedMenuBoxTitle;
                    Snap.TravelDestinationLabels = StatedMenuBoxLabels;
                }
                if (PauseScr == 18u && PauseTab == 8u)
                {
                    // Options Screen (18) uses canonical static category rows (Game:70, Controls:71, Video:72, Audio:73)
                    static const struct { const TCHAR* Name; const TCHAR* Label; int32 EvType; } OptRows[4] = {
                        { TEXT("Game"),     TEXT("Game Options"),     70 },
                        { TEXT("Controls"), TEXT("Controls Options"), 71 },
                        { TEXT("Video"),    TEXT("Video / Gamma"),    72 },
                        { TEXT("Audio"),    TEXT("Audio / Volume"),   73 },
                    };
                    Snap.MenuRows.Reset();
                    for (int32 oi = 0; oi < 4; ++oi)
                    {
                        FAlbionMenuRow R;
                        R.Name = OptRows[oi].Name;
                        R.Parent = TEXT("Root");
                        R.Label = OptRows[oi].Label;
                        R.EventType = OptRows[oi].EvType;
                        R.Id = 0u;
                        Snap.MenuRows.Add(MoveTemp(R));
                    }
                    Snap.MenuScreenId = 18u;
                }
                else
                {
                    uint64 RowGen = 0;
                    Bridge.GetMenuRows(Snap.MenuRows, RowGen);

                    // Strip stale FrontEnd rows and cross-screen rows that linger in the guest menu buffer
                    // when transitioning between FrontEnd, Pause, Real Estate (28), Shop (22), Crime (21), and Abilities (14).
                    Snap.MenuRows.RemoveAll([PauseScr](const FAlbionMenuRow& R)
                    {
                        if (R.EventType == 302) return true; // FrontEnd LanguageSelection
                        if (R.EventType == 2 &&
                            (R.Name.Equals(TEXT("New Game"), ESearchCase::IgnoreCase) ||
                             R.Name.Equals(TEXT("Load Game"), ESearchCase::IgnoreCase) ||
                             R.Name.Equals(TEXT("Downloadable Content"), ESearchCase::IgnoreCase) ||
                             R.Name.Equals(TEXT("Language"), ESearchCase::IgnoreCase) ||
                             R.Name.Equals(TEXT("Subtitles"), ESearchCase::IgnoreCase) ||
                             R.Name.Equals(TEXT("SubtitlesOn"), ESearchCase::IgnoreCase) ||
                             R.Name.Equals(TEXT("SubtitlesOff"), ESearchCase::IgnoreCase)))
                        {
                            return true;
                        }
                        if (PauseScr == 28u) // Real Estate: EventTypes 110..129 only
                        {
                            return !(R.EventType >= 110 && R.EventType <= 129);
                        }
                        if (PauseScr == 22u) // Shop: Buy(30), Sell(31), and Shop category folders(301)
                        {
                            if (R.EventType == 30 || R.EventType == 31) return false;
                            if (R.EventType == 301 &&
                                (R.Name.StartsWith(TEXT("Buy"), ESearchCase::IgnoreCase) ||
                                 R.Name.StartsWith(TEXT("Sell"), ESearchCase::IgnoreCase)))
                            {
                                return false;
                            }
                            return true;
                        }
                        if (PauseScr == 21u) // Crime: PayFine(50), ResistArrest(51), CommunityService(52)
                        {
                            return !(R.EventType >= 50 && R.EventType <= 52);
                        }
                        if (PauseScr == 14u) // Abilities: Learn(20..22), AssignSpells(23), Unlearn(24), Submenu(301)
                        {
                            if (R.EventType >= 20 && R.EventType <= 24) return false;
                            if (R.EventType == 301 &&
                                (R.Name.Equals(TEXT("Strength"), ESearchCase::IgnoreCase) ||
                                 R.Name.Equals(TEXT("Skill"), ESearchCase::IgnoreCase) ||
                                 R.Name.Equals(TEXT("Will"), ESearchCase::IgnoreCase)))
                            {
                                return false;
                            }
                            return true;
                        }
                        return false;
                    });

                    // Crime (Screen 21) has static CrimeMenu actions (PayFine:50, CommunityService:52, ResistArrest:51)
                    if (PauseScr == 21u && Snap.MenuRows.Num() == 0)
                    {
                        auto AddCrime = [&](const TCHAR* Name, int32 EvType)
                        {
                            FAlbionMenuRow R;
                            R.Name = Name;
                            R.Parent = TEXT("Root");
                            R.EventType = EvType;
                            R.Id = 0u;
                            Snap.MenuRows.Add(MoveTemp(R));
                        };
                        AddCrime(TEXT("PayFine"), 50);
                        AddCrime(TEXT("CommunityService"), 52);
                        AddCrime(TEXT("ResistArrest"), 51);
                    }

                    // Shop (Screen 22) spawns dynamic item rows under BuyItems/SellItems/BuyWeapons/SellWeapons/BuyClothing/SellClothing;
                    // synthesize any missing parent category folders so nested browsing matches stock ShopMenu.
                    if (PauseScr == 22u && Snap.MenuRows.Num() > 0)
                    {
                        TSet<FString> ExistingNames;
                        TSet<FString> ReferencedParents;
                        for (const FAlbionMenuRow& R : Snap.MenuRows)
                        {
                            if (!R.Name.IsEmpty()) ExistingNames.Add(R.Name.ToLower());
                            if (!R.Parent.IsEmpty() && !R.Parent.Equals(TEXT("Root"), ESearchCase::IgnoreCase))
                            {
                                ReferencedParents.Add(R.Parent.ToLower());
                            }
                        }
                        static const TCHAR* kShopFolders[6] = {
                            TEXT("BuyItems"), TEXT("SellItems"),
                            TEXT("BuyWeapons"), TEXT("SellWeapons"),
                            TEXT("BuyClothing"), TEXT("SellClothing")
                        };
                        TArray<FAlbionMenuRow> Prefixed;
                        for (const TCHAR* Folder : kShopFolders)
                        {
                            const FString Low = FString(Folder).ToLower();
                            if (ReferencedParents.Contains(Low) && !ExistingNames.Contains(Low))
                            {
                                FAlbionMenuRow FR;
                                FR.Name = Folder;
                                FR.Parent = TEXT("Root");
                                FR.EventType = 301;
                                FR.Id = 0u;
                                Prefixed.Add(MoveTemp(FR));
                            }
                        }
                        if (Prefixed.Num() > 0)
                        {
                            Prefixed.Append(MoveTemp(Snap.MenuRows));
                            Snap.MenuRows = MoveTemp(Prefixed);
                        }
                    }

                    // Logbook (Screen 17) exposes only dynamic child rows (Parent="Expressions"/"CompletedQuests"/"Help")
                    // without its static LogbookMenu root folders. Prepend the canonical Fable II LogbookMenu categories
                    // (Engine_UiGameTemplates.cs) whenever no Root rows are present so Personality & folders navigate cleanly.
                    if (PauseScr == 17u)
                    {
                        bool bHasRootRow = false;
                        for (const FAlbionMenuRow& R : Snap.MenuRows)
                        {
                            if (R.Parent.IsEmpty() || R.Parent.Equals(TEXT("Root"), ESearchCase::IgnoreCase))
                            {
                                bHasRootRow = true;
                                break;
                            }
                        }
                        if (!bHasRootRow)
                        {
                            TArray<FAlbionMenuRow> Combined;
                            Combined.Reserve(Snap.MenuRows.Num() + 10);
                            auto AddCat = [&](const TCHAR* Name, const TCHAR* Parent, const TCHAR* Label, int32 EvType)
                            {
                                FAlbionMenuRow R;
                                R.Name = Name;
                                R.Parent = Parent;
                                R.Label = Label;
                                R.EventType = EvType;
                                R.Id = 0u;
                                Combined.Add(MoveTemp(R));
                            };
                            AddCat(TEXT("Personality"),     TEXT("Root"),        TEXT("Personality"),      301);
                            AddCat(TEXT("Alignment"),       TEXT("Personality"), TEXT("Alignment"),        64);
                            AddCat(TEXT("Renown"),          TEXT("Personality"), TEXT("Renown"),           65);
                            AddCat(TEXT("Attractiveness"),  TEXT("Personality"), TEXT("Attractiveness"),   66);
                            AddCat(TEXT("Stats"),           TEXT("Personality"), TEXT("Stats"),            67);
                            AddCat(TEXT("Dog"),             TEXT("Personality"), TEXT("Dog"),              68);
                            AddCat(TEXT("Expressions"),     TEXT("Root"),        TEXT("Expressions"),      301);
                            AddCat(TEXT("CompletedQuests"), TEXT("Root"),        TEXT("Completed Quests"), 301);
                            AddCat(TEXT("Help"),            TEXT("Root"),        TEXT("Help"),             301);
                            for (FAlbionMenuRow& Dyn : Snap.MenuRows)
                            {
                                Combined.Add(MoveTemp(Dyn));
                            }
                            Snap.MenuRows = MoveTemp(Combined);
                        }
                    }
                }
                CachedPauseRows = Snap.MenuRows;

                // Poll secondary situational stock screen data from ABI 248 when active
                if (PauseScr == 14u || PauseScr == 17u)
                {
                    Bridge.TryGetHeroDerived(Snap.HeroDerived);
                }
                if (PauseScr == 17u)
                {
                    Bridge.GetCompletedQuests(Snap.CompletedQuests);
                }
                if (PauseScr == 14u)
                {
                    Snap.bAbilitiesSpellBladeOpen = Bridge.IsAbilitiesAssignmentOpen();
                    bLastAbilitiesBladeOpen = Snap.bAbilitiesSpellBladeOpen;
                    if (Snap.bAbilitiesSpellBladeOpen)
                    {
                        Bridge.TryGetSpellAssign(Snap.SpellAssign);
                        Bridge.TryGetSpellBlade(Snap.SpellBlade);
                    }
                }
                else
                {
                    bLastAbilitiesBladeOpen = false;
                }
                if (PauseScr == 22u)
                {
                    Bridge.TryGetShopFront(Snap.ShopFront);
                }
                else if (PauseScr == 21u)
                {
                    Bridge.TryGetCrimeScreen(Snap.CrimeScreen);
                }
                else if (PauseScr == 28u)
                {
                    Bridge.TryGetRealEstate(Snap.RealEstate);
                    // Real Estate keeps prior open's rows in the guest buffer (e.g. stale 'Buy' after purchase
                    // or duplicate 'Adjust Prices' rows on reopen). Filter by live ownership & deduplicate.
                    if (Snap.RealEstate.bKnown)
                    {
                        const bool bOwned = Snap.RealEstate.bOwned;
                        Snap.MenuRows.RemoveAll([bOwned](const FAlbionMenuRow& R)
                        {
                            if (bOwned && R.EventType == 111) return true;  // stale Buy on owned property
                            if (!bOwned && R.EventType != 111) return true; // stale owned actions on unowned property
                            return false;
                        });
                    }
                    TSet<FString> SeenKeys;
                    TArray<FAlbionMenuRow> Deduped;
                    for (int32 i = Snap.MenuRows.Num() - 1; i >= 0; --i)
                    {
                        const FAlbionMenuRow& R = Snap.MenuRows[i];
                        const FString Key = FString::Printf(TEXT("%s|%d|%u"), *R.Name.ToLower(), R.EventType, R.Id);
                        if (!SeenKeys.Contains(Key))
                        {
                            SeenKeys.Add(Key);
                            Deduped.Add(R);
                        }
                    }
                    Algo::Reverse(Deduped);
                    Snap.MenuRows = MoveTemp(Deduped);
                    CachedPauseRows = Snap.MenuRows;
                }

                // Reset folder stack whenever we change pause tab or guest menu screen
                if (Snap.MenuScreenId != LastPauseMenuScreenId || PauseTab != LastPauseTabSeen || PauseScr != LastPauseScreenIdSeen)
                {
                    LastPauseMenuScreenId = Snap.MenuScreenId;
                    LastPauseScreenIdSeen = PauseScr;
                    LastPauseTabSeen = PauseTab;
                    PauseFolderStack.Reset();
                    HighlightedPauseRawIdx = -1;
                    ActiveBookSubPage = 0;
                    ActiveOptionsPage = -1;
                    bExplicitOptionsPageOpen = false;
                    bLastOptionsPageOpen = false;
                    Bridge.SetListFoldDepth(Snap.MenuScreenId, 0u);
                }

                if (bCheatMenuOpen && ModHost.IsValid() && CheatMenuStack.Num() > 0)
                {
                    Snap.bCheatMenuOpen = true;
                    const FString CurMenu = CheatMenuStack.Last();
                    ModHost->BuildMenuRows(CurMenu, 1, Snap.CheatMenuTitle, CachedCheatRows);
                    if (!CachedCheatRows.IsValidIndex(HighlightedCheatRowIdx) || CachedCheatRows[HighlightedCheatRowIdx].bGhosted)
                    {
                        HighlightedCheatRowIdx = INDEX_NONE;
                        MoveCheatMenuSelection(1);
                    }

                    TArray<FString> BreadcrumbParts;
                    for (const FString& MName : CheatMenuStack)
                    {
                        if (const FAlbionModMenuDef* MDef = ModHost->FindMenuDef(MName))
                        {
                            BreadcrumbParts.Add(MDef->TitleTag.IsEmpty() ? MName : ModHost->ResolveDisplayText(MDef->TitleTag));
                        }
                        else
                        {
                            BreadcrumbParts.Add(MName);
                        }
                    }
                    Snap.PauseBreadcrumb = FString::Join(BreadcrumbParts, TEXT(" > "));
                    Snap.PauseFolderDepth = CheatMenuStack.Num();

                    Snap.VisiblePauseRows.Reset();
                    for (int32 i = 0; i < CachedCheatRows.Num(); ++i)
                    {
                        const FAlbionModMenuViewRow& CR = CachedCheatRows[i];
                        FAlbionVisiblePauseRow VR;
                        VR.RawRowIndex = i;
                        VR.Label = CR.Label;
                        VR.bIsFolder = CR.bIsFolder;
                        VR.bIsSelected = (HighlightedCheatRowIdx == i);
                        VR.bIsEnabled = !CR.bGhosted;
                        Snap.VisiblePauseRows.Add(MoveTemp(VR));
                    }
                }
                else
                {
                    BuildVisiblePauseRows(Snap.MenuScreenId, Snap.MenuRows, Snap.MenuBox, Snap.bHasMenuBox, Snap.VisiblePauseRows, Snap.PauseBreadcrumb);
                    Snap.PauseFolderDepth = PauseFolderStack.Num();
                }

                Snap.bCanTriggerSave = true;
                Snap.SaveStatusText = SaveStatusText;

                Bridge.TryGetOptionsSliders(Snap.OptionsSliders);
                Bridge.TryGetGameOptions(Snap.GameOptions);
                Snap.bHasSubtitles = Bridge.TryGetSubtitles(Snap.bSubtitlesEnabled);

                if (PauseTab == 8u && PauseScr == 18u && !bCheatMenuOpen)
                {
                    FAlbionOptionsPageState LiveOptPage;
                    if (bExplicitOptionsPageOpen && ActiveOptionsPage >= 0 && ActiveOptionsPage < 4 &&
                        Bridge.TryGetOptionsPage(static_cast<uint32>(ActiveOptionsPage), LiveOptPage))
                    {
                        Snap.bOptionsPageOpen = true;
                        Snap.ActiveOptionsPage = ActiveOptionsPage;
                        Snap.OptionsPage = MoveTemp(LiveOptPage);
                    }
                    else
                    {
                        Snap.bOptionsPageOpen = false;
                        Snap.ActiveOptionsPage = -1;
                    }
                    bLastOptionsPageOpen = Snap.bOptionsPageOpen;
                }
                else
                {
                    ActiveOptionsPage = -1;
                    bExplicitOptionsPageOpen = false;
                    bLastOptionsPageOpen = false;
                }

                Bridge.TryGetSaveState(Snap.SaveState);
                Snap.bHasWorldMapRegion = Bridge.TryGetWorldMapRegion(Snap.WorldMapRegion);
                if (Snap.bHasWorldMapRegion && ModHost.IsValid())
                {
                    Snap.WorldMapRegion.Name = ModHost->ResolveDisplayText(Snap.WorldMapRegion.Name);
                }
                Bridge.GetMapMarkers(Snap.MapMarkers);
            }
            else
            {
                bLastRouterModalUp = false;
                LastRouterModalId = 0u;
                LastRouterModalMode = 1u;
                LastRouterModalScreenId = 31u;
                ActiveRouterModalKind = 0u;
                ActiveRouterModalId = 0u;
                ActiveRouterModalBodyRaw.Reset();
                ActiveRouterModalBody.Reset();
                ActiveOptionsPage = -1;
                bExplicitOptionsPageOpen = false;
                bLastOptionsPageOpen = false;
                bLastAbilitiesBladeOpen = false;
                ActiveBookSubPage = 0;
                LastPauseScreenIdSeen = 0xFFFFFFFFu;
                PendingOptionsPage = -1;
                PendingOptionsSteps = 0;
                if (PauseFolderStack.Num() > 0 || CachedPauseRows.Num() > 0 || bCheatMenuOpen)
                {
                    PauseFolderStack.Reset();
                    CachedPauseRows.Reset();
                    HighlightedPauseRawIdx = -1;
                    LastPauseTabSeen = 0xFFFFFFFFu;
                    bCheatMenuOpen = false;
                    CheatMenuStack.Reset();
                    CachedCheatRows.Reset();
                    HighlightedCheatRowIdx = -1;
                }
            }

            TArray<TPair<uint32, FString>> Texts;
            Bridge.GetHudTexts(Texts);
            for (int32 i = 0; i < FMath::Min(Texts.Num(), 5); ++i)
            {
                if (!Texts[i].Value.IsEmpty())
                {
                    const FString ResolvedLine = ModHost.IsValid() ? ModHost->ResolveDisplayText(Texts[i].Value) : Texts[i].Value;
                    if (!ResolvedLine.IsEmpty())
                    {
                        Snap.HudTextLines.Add(ResolvedLine);
                    }
                }
            }

            // Runtime Guest TopBox (quest objectives, tutorials, region prompts)
            FString TopBoxTitleRawForBgf;
            FString TopBoxBodyRawForBgf;
            bool bTopBoxShowAForBgf = false, bTopBoxHoldAForBgf = false;
            bool bTopBoxShowYForBgf = false, bTopBoxHoldYForBgf = false;
            {
                FAlbionTopBox TB;
                if (Bridge.TryGetTopBox(TB) && TB.bPresent)
                {
                    Snap.bTopBoxPresent = true;
                    bTopBoxShowAForBgf = TB.bShowA;
                    bTopBoxHoldAForBgf = TB.bHoldA;
                    bTopBoxShowYForBgf = TB.bShowY;
                    bTopBoxHoldYForBgf = TB.bHoldY;
                    if (ModHost.IsValid() && TB.TitleTag != 0u)
                    {
                        TopBoxTitleRawForBgf = ModHost->ResolveBabelHashRaw(TB.TitleTag);
                        Snap.TopBoxTitle = ModHost->ResolveBabelHash(TB.TitleTag);
                    }
                    if (TB.BodyClass == 3 && !TB.Literal.IsEmpty())
                    {
                        TopBoxBodyRawForBgf = ModHost.IsValid() ? ModHost->ResolveText(TB.Literal) : TB.Literal;
                        Snap.TopBoxBody = ModHost.IsValid() ? ModHost->ResolveDisplayText(TB.Literal) : TB.Literal;
                    }
                    else if (ModHost.IsValid() && TB.BodyKey != 0u)
                    {
                        FString BodyRaw = ModHost->ResolveBabelHashRaw(TB.BodyKey);
                        if (TB.BodyClass == 1)
                        {
                            BodyRaw.ReplaceInline(TEXT("%1"), *FString::FromInt(static_cast<int32>(TB.Second)));
                            BodyRaw.ReplaceInline(TEXT("%2"), *FString::FromInt(static_cast<int32>(TB.Third)));
                            BodyRaw.ReplaceInline(TEXT("%3"), *FString::FromInt(static_cast<int32>(TB.Fourth)));
                        }
                        else if (TB.BodyClass == 2)
                        {
                            const FString S1 = TB.Second != 0u ? ModHost->ResolveBabelHashRaw(TB.Second) : FString();
                            const FString S2 = TB.Third  != 0u ? ModHost->ResolveBabelHashRaw(TB.Third)  : FString();
                            const FString S3 = TB.Fourth != 0u ? ModHost->ResolveBabelHashRaw(TB.Fourth) : FString();
                            if (!S1.IsEmpty()) { BodyRaw.ReplaceInline(TEXT("%s"), *S1); BodyRaw.ReplaceInline(TEXT("%1"), *S1); }
                            if (!S2.IsEmpty()) { BodyRaw.ReplaceInline(TEXT("%2"), *S2); }
                            if (!S3.IsEmpty()) { BodyRaw.ReplaceInline(TEXT("%3"), *S3); }
                        }
                        TopBoxBodyRawForBgf = BodyRaw;
                        Snap.TopBoxBody = ModHost->ResolveDisplayText(BodyRaw);
                    }
                    TArray<FString> Prompts;
                    // Live labels from the shared binding table: PC keyboard/mouse by default, controller
                    // labels only while a gamepad is the active input device (never both, never RB on PC).
                    const FString KeyA = FAlbionInputBindings::IsGamepadActive() ? TEXT("[A]") : TEXT("[Tab]");
                    const FString KeyY = FAlbionInputBindings::IsGamepadActive() ? TEXT("[Y]") : TEXT("[E]");
                    auto StripBrackets = [](FString L) { L.RemoveFromStart(TEXT("[")); L.RemoveFromEnd(TEXT("]")); return L; };
                    if (TB.bHoldA) Prompts.Add(FString::Printf(TEXT("[Hold %s]"), *StripBrackets(KeyA)));
                    else if (TB.bShowA) Prompts.Add(FString::Printf(TEXT("[Press %s]"), *StripBrackets(KeyA)));
                    if (TB.bHoldY) Prompts.Add(FString::Printf(TEXT("[Hold %s]"), *StripBrackets(KeyY)));
                    else if (TB.bShowY) Prompts.Add(FString::Printf(TEXT("[Press %s]"), *StripBrackets(KeyY)));
                    Snap.TopBoxPrompts = FString::Join(Prompts, TEXT("  "));
                }
                bLastTopBoxPresent = Snap.bTopBoxPresent;
                {
                    // Change-only QA trace of the stock TopBox banner text (objectives, tutorials) so quest progress is auditable from logs.
                    static FString LastLoggedTopBox;
                    const FString Cur = Snap.bTopBoxPresent
                        ? FString::Printf(TEXT("title='%s' body='%s'"), *Snap.TopBoxTitle, *Snap.TopBoxBody.Left(200).Replace(TEXT("\n"), TEXT(" ")))
                        : FString(TEXT("(none)"));
                    if (Cur != LastLoggedTopBox)
                    {
                        LastLoggedTopBox = Cur;
                        UE_LOG(LogAlbionHost, Display, TEXT("[HUD][TopBox] %s"), *Cur);
                    }
                }
            }

            // Runtime Guest WorldSprites (NPC titles/opinions, property signs, interaction prompts, quest icons)
            if (!Snap.bPauseMenuOpen && !Snap.bLoadingScreen && !Snap.bPlayingVideo)
            {
                Bridge.GetWorldSprites(ScratchWorldSprites);
                LastRawWorldSpriteCount = ScratchWorldSprites.Num();
                struct FCandMarker { double Depth; FAlbionProjectedWorldMarker Marker; };
                TArray<FCandMarker> Cands;
                Cands.Reserve(FMath::Min(ScratchWorldSprites.Num(), 48));
                const bool bCanTex = BnkFs.IsValid() && BnkMountDone.IsValid() && BnkMountDone->Load();
                for (const FAlbionWorldSprite& S : ScratchWorldSprites)
                {
                    if (S.bPlayerTwo) continue;
                    // Skip off-screen hero/henchman edge pins (types 52/53)
                    if (S.bPooled && (S.Type == 52u || S.Type == 53u)) continue;
                    if (!S.bPooled && S.Color.A < 0.04f) continue;

                    float NX = 0.0f, NY = 0.0f;
                    double DepthCm = 0.0;
                    if (!ProjectGuestPointToNormScreen(S.AnchorGuest, NX, NY, DepthCm)) continue;
                    if (DepthCm > 12000.0) continue;

                    FAlbionProjectedWorldMarker M;
                    M.NormX = NX;
                    M.NormY = NY;
                    M.Color = (S.bPooled && S.Color.A < 0.04f)
                        ? FLinearColor(0.98f, 0.88f, 0.48f, 0.96f)
                        : S.Color;
                    M.Scale = FMath::Clamp(S.Scale, 0.5f, 2.0f);
                    M.bPooled = S.bPooled;
                    M.Type = S.Type;
                    M.Title = ModHost.IsValid() ? ModHost->ResolveDisplayText(S.Title) : S.Title;
                    M.Opinion = ModHost.IsValid() ? ModHost->ResolveDisplayText(S.Opinion) : S.Opinion;
                    if (bCanTex && S.TextureHash != 0u)
                    {
                        FString TexPath;
                        if (BnkFs->ResolveHash(S.TextureHash, TexPath) && !TexPath.IsEmpty())
                        {
                            bool bDummyCut = false;
                            M.IconTexture = GetOrLoadTexture(TexPath, true, bDummyCut);
                        }
                    }
                    // Pooled world interaction icons (type 34 etc.) carry their title/button art on hud.bgf WorldIcon1..16 Told statements
                    if (S.bPooled && S.Slot >= 0 && S.Slot < 17 && HudBgfPresentation.IsLoaded() &&
                        M.Title.IsEmpty() && M.IconTexture == nullptr)
                    {
                        FString ToldTitle, ToldOp, ToldTex;
                        const uint32 HudPres = BgfToldStore.FindPresentationAddrByStem(TEXT("hud"));
                        if (HudBgfPresentation.TryResolvePooledWorldIconTold(S.Slot, &BgfToldStore, HudPres, *BnkFs, ToldTitle, ToldOp, ToldTex))
                        {
                            if (!ToldTitle.IsEmpty())
                            {
                                M.Title = ModHost.IsValid() ? ModHost->ResolveDisplayText(ToldTitle) : ToldTitle;
                            }
                            if (!ToldOp.IsEmpty())
                            {
                                M.Opinion = ModHost.IsValid() ? ModHost->ResolveDisplayText(ToldOp) : ToldOp;
                            }
                            if (!ToldTex.IsEmpty())
                            {
                                const FString LowT = ToldTex.ToLower();
                                const bool bIsPadBtn = !FAlbionInputBindings::IsGamepadActive() &&
                                    (LowT.Contains(TEXT("art/gui/controller/")) || LowT.Contains(TEXT("abyx")) || LowT.Contains(TEXT("button_a")));
                                if (bIsPadBtn)
                                {
                                    const FString KeyA = TEXT("[Tab]");
                                    if (!M.Title.Contains(KeyA))
                                    {
                                        M.Title = M.Title.IsEmpty() ? KeyA : FString::Printf(TEXT("%s %s"), *KeyA, *M.Title);
                                    }
                                }
                                else if (bCanTex)
                                {
                                    bool bDummyCut = false;
                                    M.IconTexture = GetOrLoadTexture(ToldTex, true, bDummyCut);
                                }
                            }
                        }
                    }
                    if (S.bPooled && S.Slot == 16)
                    {
                        // Stock hold-to-fill prompt (FillWorldIcon, pool index 16): the guest publishes the hold fraction x 100 on the
                        // hud.bgf meter binding named `FillWorldIcon` (FNV-1 0xAABA615D; measured 10 -> 35 -> 70 -> 100 over a 3 s hold); the button is the PC interact key (never the controller glyph on keyboard/mouse).
                        static const uint32 HoldMeterHash = FAlbionModHost::Fnv1Exact(TEXT("FillWorldIcon"));
                        float HoldPct = 0.0f;
                        if (const float* RM = RegistryMeterValues.Find(HoldMeterHash)) HoldPct = *RM;
                        if (const float* GM = GuiMeterValues.Find(TEXT("FillWorldIcon"))) HoldPct = *GM;
                        {
                            TArray<TPair<uint32, float>> HoldMeters;
                            Bridge.GetHudMeters(HoldMeters);
                            for (const TPair<uint32, float>& HM : HoldMeters)
                            {
                                if (HM.Key == HoldMeterHash) HoldPct = HM.Value;
                            }
                        }
                        M.HoldProgress = FMath::Clamp(HoldPct * 0.01f, 0.0f, 1.0f);
                        const FString HoldKey = TEXT("[Tab]");
                        M.Title = M.Title.IsEmpty()
                            ? FString::Printf(TEXT("Hold %s"), *HoldKey)
                            : FString::Printf(TEXT("Hold %s  %s"), *HoldKey, *M.Title);
                        static double LastHoldLog = 0.0;
                        const double HoldNow = FPlatformTime::Seconds();
                        if (HoldNow - LastHoldLog > 0.5)
                        {
                            LastHoldLog = HoldNow;
                            UE_LOG(LogAlbionHost, Display, TEXT("[HUD][HoldIcon] title='%s' meter=%.1f d=%.0fcm"), *M.Title, HoldPct, DepthCm);
                        }
                    }
                    if (!M.Title.IsEmpty() || !M.Opinion.IsEmpty() || M.IconTexture != nullptr)
                    {
                        // Sort pooled interaction prompts slightly ahead so active [A] prompts never get crowded out
                        const double SortDepth = M.bPooled ? (DepthCm * 0.5) : DepthCm;
                        Cands.Add({ SortDepth, MoveTemp(M) });
                    }
                }
                Cands.Sort([](const FCandMarker& A, const FCandMarker& B) { return A.Depth < B.Depth; });
                const int32 TakeMarkers = FMath::Min(Cands.Num(), 18);
                Snap.WorldMarkers.Reserve(TakeMarkers);
                for (int32 i = 0; i < TakeMarkers; ++i)
                {
                    Snap.WorldMarkers.Add(MoveTemp(Cands[i].Marker));
                }
                LastProjectedWorldMarkerCount = Snap.WorldMarkers.Num();

                // Runtime Guest Ranged Aim Reticule (uses @Reticule aimObj + ML[14] fallback + unclipped projection)
                FAlbionAimReticule Ret;
                if (Bridge.TryGetAimReticule(Ret, TrackedReticuleObject[0]) && Ret.bActive)
                {
                    float RX = 0.5f, RY = 0.5f;
                    double RDepth = 0.0;
                    bool bPlaced = false;
                    if (Ret.bHasWorldAnchor)
                    {
                        bPlaced = ProjectGuestPointToNormScreen(Ret.AnchorGuest, RX, RY, RDepth, /*bAllowOffscreenClamp=*/true);
                    }
                    if (!bPlaced)
                    {
                        // Fallback to guest 1280x720 pixel coordinates in record[1..2]
                        RX = FMath::Clamp(0.5f + (Ret.GuestScreenPx.X / 1280.0f), 0.1f, 0.9f);
                        RY = FMath::Clamp(0.5f - (Ret.GuestScreenPx.Y / 720.0f), 0.1f, 0.9f);
                        bPlaced = true;
                    }
                    if (bPlaced)
                    {
                        Snap.bReticuleActive = true;
                        Snap.ReticuleNormX = RX;
                        Snap.ReticuleNormY = RY;
                        Snap.ReticuleProgress = Ret.Progress;
                        Snap.ReticuleMode = Ret.Mode;
                        Snap.ReticuleCounter = Ret.Counter;
                        Snap.ReticuleColor = Ret.Color;
                        if (bCanTex)
                        {
                            const TCHAR* ArtPath = (Ret.Mode == 0u) ? TEXT("art/gui/persistant/targeta.tex")
                                : (Ret.Mode <= 2u) ? TEXT("art/gui/persistant/targetb.tex")
                                : TEXT("art/gui/persistant/target.tex");
                            bool bDummyCut = false;
                            Snap.ReticulePetalTexture = GetOrLoadTexture(ArtPath, true, bDummyCut);
                        }
                    }
                }
                bLastReticuleActive = Snap.bReticuleActive;
                LastReticuleProgress = Snap.ReticuleProgress;
                LastReticuleMode = Snap.ReticuleMode;
                LastReticuleAimObj = Ret.AimObject;

                // Runtime Guest Expression Timing Meter (guest Position is 0..100; FillPos/FillSize from HUD meters)
                FAlbionExpressionMeter EM;
                if (Bridge.TryGetExpressionMeter(EM) && EM.bUp)
                {
                    Snap.bExpressionMeterUp = true;
                    Snap.bExpressionPipRunning = EM.bPipRunning;
                    Snap.ExpressionPipPos = FMath::Clamp(EM.Position * 0.01f, 0.0f, 1.0f);
                    Snap.ExpressionBand = EM.Band;

                    // Resolve sweet-spot center & width from exact-case FNV-1 registry hashes (Engine_UiBindings.cs:200)
                    static const uint32 FillPosHash  = FAlbionModHost::Fnv1Exact(TEXT("ExpressionFillPos"));
                    static const uint32 FillSizeHash = FAlbionModHost::Fnv1Exact(TEXT("ExpressionFillSize"));
                    float FillPosPct = 50.0f;
                    float FillSizePct = 0.0f;
                    if (const float* FP = RegistryMeterValues.Find(FillPosHash)) FillPosPct = *FP;
                    if (const float* FS = RegistryMeterValues.Find(FillSizeHash)) FillSizePct = *FS;
                    if (const float* FP = GuiMeterValues.Find(TEXT("ExpressionFillPos"))) FillPosPct = *FP;
                    if (const float* FS = GuiMeterValues.Find(TEXT("ExpressionFillSize"))) FillSizePct = *FS;
                    {
                        TArray<TPair<uint32, float>> HudMeters;
                        Bridge.GetHudMeters(HudMeters);
                        for (const TPair<uint32, float>& HM : HudMeters)
                        {
                            if (HM.Key == FillPosHash)  FillPosPct  = HM.Value;
                            if (HM.Key == FillSizeHash) FillSizePct = HM.Value;
                        }
                    }
                    Snap.ExpressionFillPos = FMath::Clamp(FillPosPct * 0.01f, 0.0f, 1.0f);
                    Snap.ExpressionFillSize = FMath::Clamp(FillSizePct * 0.01f, 0.0f, 1.0f);
                }
                bLastExpressionMeterUp = Snap.bExpressionMeterUp;
                bLastExpressionPipRunning = Snap.bExpressionPipRunning;
                LastExpressionPipPos = Snap.ExpressionPipPos;
                LastExpressionBand = Snap.ExpressionBand;

                // Runtime Guest Quick Spell Wheel
                FAlbionSpellWheelState SW;
                FAlbionSpellAssignState LiveSpellAssign;
                if (Bridge.TryGetSpellWheel(1u, SW) && SW.bKnown && SW.OpenFlags != 0u)
                {
                    Snap.bSpellWheelOpen = true;
                    Bridge.TryGetSpellAssign(LiveSpellAssign);
                    Snap.SpellWheelSummary = FString::Printf(
                        TEXT("QUICK SPELL WHEEL\nTier %d | Slot %d / %d"),
                        SW.Row + 1,
                        SW.SelectedCell + 1,
                        (SW.Row >= 0 && SW.Row < 5) ? FMath::Max(1, SW.RowCounts[SW.Row]) : 1);
                }
                bLastSpellWheelOpen = Snap.bSpellWheelOpen;

                // Ensure 3D item preview stage is completely idle during gameplay (0.00 ms PerfGate cost)
                if (bItemPreviewActive)
                {
                    UpdateItemPreviewStage(0u, FVector3f::ZeroVector, DeltaTime, false);
                }

                // Runtime Guest DisplayBox Modal Prompt (including Screen 5 questrepeatable.bgf)
                uint32 BoxAddr = 0u, BoxVt = 0u;
                if (Bridge.TryGetDisplayBox(BoxAddr, BoxVt) && BoxAddr != 0u)
                {
                    Snap.bDisplayBoxOpen = true;
                    Snap.DisplayBoxAddr = BoxAddr;
                    Snap.DisplayBoxTitle = ActiveDisplayBoxTitle;
                    Snap.DisplayBoxBody = ActiveDisplayBoxBody;
                    LastDisplayBoxAddr = BoxAddr;
                    const uint32 BoxTu1Vt = Bridge.GuestAddressToTu1(BoxVt);
                    if (BoxTu1Vt == 0x820AE6C8u && ActiveDisplayBoxKind != 4)
                    {
                        ActiveDisplayBoxKind = 4;
                    }
                    else if (BoxTu1Vt == 0x820AE688u && ActiveDisplayBoxKind < 0)
                    {
                        ActiveDisplayBoxKind = 2;
                    }
                    else if (BoxTu1Vt == 0x820AE668u && ActiveDisplayBoxKind < 0)
                    {
                        ActiveDisplayBoxKind = 0;
                    }
                    if (ActiveDisplayBoxKind == 3 && ActiveDisplayBoxFields.IsValidIndex(5))
                    {
                        const int32 Value = FCString::Atoi(*ActiveDisplayBoxFields[0]);
                        const int32 Min = FCString::Atoi(*ActiveDisplayBoxFields[1]);
                        const int32 Max = FCString::Atoi(*ActiveDisplayBoxFields[2]);
                        const int32 Flags = FCString::Atoi(*ActiveDisplayBoxFields[4]);
                        Snap.DisplayAdjusterValue = FText::AsNumber(Value).ToString();
                        if ((Flags & 3) == 1) Snap.DisplayAdjusterValue += TEXT(" gold");
                        else if ((Flags & 3) == 2) Snap.DisplayAdjusterValue += TEXT("%");
                        if ((Flags & 4) != 0 && Value > 0) Snap.DisplayAdjusterValue.InsertAt(0, TEXT("+"));
                        Snap.bDisplayAdjusterCanIncrease = Value < Max;
                        Snap.bDisplayAdjusterCanDecrease = Value > Min;
                    }

                    // Render stock questrepeatable.bgf (Screen 5, Engine_UiQuestBoxPage.cs) whenever a QuestInfoBox is open!
                    if (bCanTex && ActiveDisplayBoxKind == 4)
                    {
                        if (TSharedPtr<FAlbionBgfPresentation> QuestDoc = BgfToldStore.GetOrLoadPresentation(*BnkFs, TEXT("questrepeatable")))
                        {
                            float Aspect = 16.0f / 9.0f;
                            if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
                            {
                                const FIntPoint Sz = GEngine->GameViewport->Viewport->GetSizeXY();
                                if (Sz.X > 0 && Sz.Y > 0) Aspect = static_cast<float>(Sz.X) / static_cast<float>(Sz.Y);
                            }
                            auto ResolveTexFn = [&](const FString& TexPath) -> UTexture2D*
                            {
                                bool bDummyCut = false;
                                return GetOrLoadTexture(TexPath, true, bDummyCut);
                            };
                            auto ResolveTextFn = [&](const FString& Tag) -> FString
                            {
                                return ModHost.IsValid() ? ModHost->ResolveText(Tag) : Tag;
                            };
                            auto FieldInt = [&](int32 Idx) -> int32
                            {
                                return ActiveDisplayBoxFields.IsValidIndex(Idx) ? FCString::Atoi(*ActiveDisplayBoxFields[Idx]) : 0;
                            };
                            auto FieldText = [&](int32 Idx) -> FString
                            {
                                if (!ActiveDisplayBoxFields.IsValidIndex(Idx) || ActiveDisplayBoxFields[Idx].IsEmpty()) return FString();
                                return ModHost.IsValid() ? ModHost->ResolveText(ActiveDisplayBoxFields[Idx]) : ActiveDisplayBoxFields[Idx];
                            };

                            FAlbionBgfScreenOverrides QOv;
                            QOv.bApplyRestState = true;
                            QOv.bApplyWidescreen = true;
                            QOv.bSuppressGamepadIconsOnPc = true;
                            QOv.LayerZBias = -180.0f;

                            const int32 QuestType = FieldInt(0);
                            const int32 RiskLevel = FieldInt(1);
                            const int32 Conditions = FieldInt(2);
                            if (QuestType > 0)
                            {
                                QOv.HostSlides.Add(TEXT("#0"), QuestType);
                            }
                            if (RiskLevel >= 1 && RiskLevel <= 5)
                            {
                                QOv.HostSlides.Add(TEXT("elements.Stars"), RiskLevel + 5);
                            }
                            const FString Desc = !ActiveDisplayBoxBodyRaw.IsEmpty() ? ActiveDisplayBoxBodyRaw : ActiveDisplayBoxBody;
                            QOv.HostTexts.Add(TEXT("elements.QuestDescription"), Desc);
                            QOv.HostTexts.Add(TEXT("elements.DetailsGroup.OccupationAmount"), FieldText(5));
                            QOv.HostTexts.Add(TEXT("elements.DetailsGroup.AppearanceAmount"), FieldText(6));
                            QOv.HostTexts.Add(TEXT("elements.DetailsGroup.FeaturesAmount"), FieldText(7));
                            QOv.HostTexts.Add(TEXT("elements.DetailsGroup.NameAmount"), FieldText(8));
                            QOv.HostTexts.Add(TEXT("elements.DetailsGroup.WhereaboutsAmount"), FieldText(9));
                            QOv.HostTexts.Add(TEXT("elements.DetailsGroup.ReasonAmount"), FieldText(10));
                            QOv.HostActive.Add(TEXT("elements.QuestDescription2"), false);
                            QOv.HostActive.Add(TEXT("elements.Remember"), Conditions > 0);
                            QOv.HostActive.Add(TEXT("elements.Condition1"), Conditions > 0);
                            QOv.HostActive.Add(TEXT("elements.Condition2"), Conditions > 1);
                            QOv.HostTexts.Add(TEXT("elements.Condition1"), Conditions > 0 ? FieldText(3) : FString());
                            QOv.HostTexts.Add(TEXT("elements.Condition2"), Conditions > 1 ? FieldText(4) : FString());

                            const uint32 QuestPres = BgfToldStore.FindPresentationAddrByStem(TEXT("questrepeatable"));
                            Snap.BgfScreenQuads.Reset();
                            Snap.BgfScreenHitRects.Reset();
                            QuestDoc->EvaluatePresentation(
                                QuestPres, 0, NowUi, Aspect, *BnkFs,
                                FontLibrary.IsLoaded() ? &FontLibrary : nullptr,
                                &BgfToldStore,
                                ResolveTexFn,
                                ResolveTextFn,
                                Snap.BgfScreenQuads,
                                nullptr, nullptr,
                                &QOv, nullptr);

                            FAlbionBgfHitRect DismissHit;
                            DismissHit.Kind = EAlbionBgfHitKind::ModalAction;
                            DismissHit.MinX = 0.25f; DismissHit.MaxX = 0.75f;
                            DismissHit.MinY = 0.20f; DismissHit.MaxY = 0.85f;
                            DismissHit.Index = 36;
                            DismissHit.ActionName = TEXT("BoxAction:36");
                            Snap.BgfScreenHitRects.Add(DismissHit);

                            Snap.bBgfDisplayBoxActive = (Snap.BgfScreenQuads.Num() > 0);
                            LastBgfScreenQuadCount = Snap.BgfScreenQuads.Num();
                        }
                    }
                    // Render stock intermissionbox.bgf (Kind 5, Engine_UiOwnedSurfaces.cs Intermission)
                    // for enemy/boss intro banners ("GIANT BEETLES", etc.) — passive, no modal buttons.
                    else if (bCanTex && ActiveDisplayBoxKind == 5)
                    {
                        if (TSharedPtr<FAlbionBgfPresentation> InterDoc = BgfToldStore.GetOrLoadPresentation(*BnkFs, TEXT("intermissionbox")))
                        {
                            float Aspect = 16.0f / 9.0f;
                            if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
                            {
                                const FIntPoint Sz = GEngine->GameViewport->Viewport->GetSizeXY();
                                if (Sz.X > 0 && Sz.Y > 0) Aspect = static_cast<float>(Sz.X) / static_cast<float>(Sz.Y);
                            }
                            auto ResolveTexFn = [&](const FString& TexPath) -> UTexture2D*
                            {
                                bool bDummyCut = false;
                                return GetOrLoadTexture(TexPath, true, bDummyCut);
                            };
                            auto ResolveTextFn = [&](const FString& Tag) -> FString
                            {
                                return ModHost.IsValid() ? ModHost->ResolveText(Tag) : Tag;
                            };

                            FAlbionBgfScreenOverrides IOv;
                            IOv.bApplyRestState = true;
                            IOv.bApplyWidescreen = true;
                            IOv.bSuppressGamepadIconsOnPc = true;
                            IOv.LayerZBias = -180.0f;
                            IOv.HostSlides.Add(TEXT("#0"), 1); // Intro slide (sub_8299EB40)
                            const FString Desc = !ActiveDisplayBoxBodyRaw.IsEmpty() ? ActiveDisplayBoxBodyRaw : ActiveDisplayBoxBody;
                            IOv.HostTexts.Add(TEXT("Group.Text"), Desc);
                            IOv.HostTexts.Add(TEXT("Text"), Desc);

                            const uint32 InterPres = BgfToldStore.FindPresentationAddrByStem(TEXT("intermissionbox"));
                            Snap.BgfScreenQuads.Reset();
                            Snap.BgfScreenHitRects.Reset();
                            InterDoc->EvaluatePresentation(
                                InterPres, 0, NowUi, Aspect, *BnkFs,
                                FontLibrary.IsLoaded() ? &FontLibrary : nullptr,
                                &BgfToldStore,
                                ResolveTexFn,
                                ResolveTextFn,
                                Snap.BgfScreenQuads,
                                nullptr, nullptr,
                                &IOv, nullptr);

                            Snap.bBgfDisplayBoxActive = (Snap.BgfScreenQuads.Num() > 0);
                            LastBgfScreenQuadCount = Snap.BgfScreenQuads.Num();
                        }
                    }
                }
                else
                {
                    LastDisplayBoxAddr = 0u;
                    ActiveDisplayBoxKind = -1;
                    ActiveDisplayBoxTitle.Reset();
                    ActiveDisplayBoxBodyRaw.Reset();
                    ActiveDisplayBoxBody.Reset();
                    ActiveDisplayBoxFields.Reset();
                }

                // Runtime Guest Targeted Citizen Readout
                FAlbionTargetedQuery TQ;
                if (Bridge.TryGetTargetedQuery(TQ) && TQ.bPresent)
                {
                    Snap.bTargetedQueryPresent = true;
                    const TCHAR* Axis = (TQ.SlideSet == 1) ? TEXT("Love") : ((TQ.SlideSet == 2) ? TEXT("Fear") : TEXT("Attraction"));
                    Snap.TargetedSummary = FString::Printf(TEXT("Target: %s %.0f%%%s"),
                        Axis, TQ.Opinion * 100.0f, TQ.bGift ? TEXT(" [Gift Ready]") : TEXT(""));
                }

                // Original Fable II Gameface HUD (hud.bgf + hud.fac + hud.bsg + .tex + .bft + ToldStore)
                if (bCanTex && !bHudBgfLoadAttempted)
                {
                    bHudBgfLoadAttempted = true;
                    HudBgfPresentation.LoadFromBnk(*BnkFs, TEXT("hud"));
                }
                const bool bModalBgfDisplayBox = Snap.bBgfDisplayBoxActive && ActiveDisplayBoxKind != 5;
                if (bCanTex && HudBgfPresentation.IsLoaded() && !bModalBgfDisplayBox)
                {
                    const double TBgfStart = FPlatformTime::Seconds();
                    FAlbionBgfHudInputs BgfIn;
                    BgfIn.bInGame = true;
                    // Suppress the redundant Spell Assigner info banner while the Quick Spell Blade is up (Engine_UiHudTopBox.cs)
                    const bool bSuppressSpellInfoTopBox = Snap.bSpellWheelOpen &&
                        TopBoxTitleRawForBgf.Contains(TEXT("Spell"), ESearchCase::IgnoreCase);
                    BgfIn.bTopBoxPresent = Snap.bTopBoxPresent && !bSuppressSpellInfoTopBox;
                    BgfIn.TopBoxTitleRaw = TopBoxTitleRawForBgf;
                    BgfIn.TopBoxBodyRaw = TopBoxBodyRawForBgf;
                    BgfIn.bTopBoxShowA = bTopBoxShowAForBgf;
                    BgfIn.bTopBoxHoldA = bTopBoxHoldAForBgf;
                    BgfIn.bTopBoxShowY = bTopBoxShowYForBgf;
                    BgfIn.bTopBoxHoldY = bTopBoxHoldYForBgf;
                    BgfIn.bExpressionMeterUp = Snap.bExpressionMeterUp;
                    BgfIn.bExpressionPipRunning = Snap.bExpressionPipRunning;
                    BgfIn.HealthPercent = (Snap.Vitals.MaxHealth > 1e-3f)
                        ? FMath::Clamp((Snap.Vitals.Health / Snap.Vitals.MaxHealth) * 100.0f, 0.0f, 100.0f)
                        : 100.0f;
                    BgfIn.HealthMaxPercent = 100.0f;
                    if (FMath::Abs(BgfIn.HealthPercent - LastHealthPctSeen) > 0.5f)
                    {
                        LastHealthPctSeen = BgfIn.HealthPercent;
                        HealthBarVisibleUntilSec = NowUi + 4.0;
                    }
                    BgfIn.bShowHealthBar = (BgfIn.HealthPercent < 99.5f) || (NowUi < HealthBarVisibleUntilSec);
                    BgfIn.bSubtitlesEnabled = Snap.bSubtitlesEnabled;
                    for (const FAlbionProjectedWorldMarker& WM : Snap.WorldMarkers)
                    {
                        if (WM.HoldProgress >= 0.0f)
                        {
                            BgfIn.bHoldPromptActive = true;
                            BgfIn.HoldPromptNormX = WM.NormX;
                            BgfIn.HoldPromptNormY = WM.NormY;
                            BgfIn.HoldPromptProgress = WM.HoldProgress;
                            FString CleanHold = WM.Title;
                            const FString HoldKey = TEXT("[Tab]");
                            CleanHold.RemoveFromStart(FString::Printf(TEXT("Hold %s  "), *HoldKey), ESearchCase::IgnoreCase);
                            CleanHold.RemoveFromStart(FString::Printf(TEXT("Hold %s"), *HoldKey), ESearchCase::IgnoreCase);
                            BgfIn.HoldPromptTitleRaw = CleanHold.TrimStartAndEnd();
                            break;
                        }
                    }
                    BgfIn.ExpressionPipPos = Snap.ExpressionPipPos * 100.0f;
                    BgfIn.ExpressionFillPos = Snap.ExpressionFillPos * 100.0f;
                    BgfIn.ExpressionFillSize = Snap.ExpressionFillSize * 100.0f;
                    BgfIn.ExpressionBand = Snap.ExpressionBand;
                    BgfIn.bWheelOpen = bGuestWheelOpen && WheelItemsByKey.Num() > 0;
                    BgfIn.bWheelSubmenu = bGuestWheelSubmenu;
                    BgfIn.WheelSelectedSlot = GuestWheelSelectedSlot;
                    for (const TPair<FString, FAlbionWheelItemData>& WKV : WheelItemsByKey)
                    {
                        BgfIn.WheelItems.Add(WKV.Value);
                    }
                    if (Snap.bSpellWheelOpen && SW.bKnown)
                    {
                        static const TCHAR* kWillNameTags[8] = {
                            TEXT("GUI_SCREEN_ABILITIES_WILL_LIGHTNING_NAME_LEVEL_06"),
                            TEXT("GUI_SCREEN_ABILITIES_WILL_FIREBALL_NAME_LEVEL_06"),
                            TEXT("GUI_SCREEN_ABILITIES_WILL_SLOWTIME_NAME_LEVEL_06"),
                            TEXT("GUI_SCREEN_ABILITIES_WILL_SWORDS_NAME_LEVEL_06"),
                            TEXT("GUI_SCREEN_ABILITIES_WILL_VORTEX_NAME_LEVEL_06"),
                            TEXT("GUI_SCREEN_ABILITIES_WILL_CHAOS_NAME_LEVEL_06"),
                            TEXT("GUI_SCREEN_ABILITIES_WILL_FORCE_PUSH_NAME_LEVEL_06"),
                            TEXT("GUI_SCREEN_ABILITIES_WILL_DEAD_RISING_NAME_LEVEL_06")
                        };
                        static const TCHAR* kWillNameFb[8] = {
                            TEXT("Shock"), TEXT("Inferno"), TEXT("Time Control"), TEXT("Blades"),
                            TEXT("Vortex"), TEXT("Chaos"), TEXT("Force Push"), TEXT("Raise Dead")
                        };
                        FAlbionBgfSpellAssignInput& SA = BgfIn.SpellAssign;
                        SA.bActive = true;
                        int32 MaxRow = 0;
                        for (int32 r = 0; r < 5; ++r)
                        {
                            SA.Assigned[r] = LiveSpellAssign.bKnown ? LiveSpellAssign.Assigned[r] : -1;
                            int32 Cnt = FMath::Clamp(SW.RowCounts[r], 0, 8);
                            if (Cnt > 0)
                            {
                                SA.OfferedCount[r] = Cnt;
                                for (int32 c = 0; c < Cnt; ++c) SA.OfferedWills[r][c] = SW.RowLists[r][c];
                                MaxRow = r;
                            }
                            else if (LiveSpellAssign.bKnown)
                            {
                                int32 OutC = 0;
                                for (int32 w = 0; w < 8; ++w)
                                {
                                    if (LiveSpellAssign.Offers(r, w)) SA.OfferedWills[r][OutC++] = w;
                                }
                                SA.OfferedCount[r] = OutC;
                                if (OutC > 0) MaxRow = r;
                            }
                        }
                        SA.MaxAssignableRow = MaxRow;
                        SA.ActiveRow = FMath::Clamp(SW.Row, 0, MaxRow);
                        const int32 RowC = SA.OfferedCount[SA.ActiveRow];
                        SA.ActiveCell = (RowC > 0) ? FMath::Clamp(SW.RowCells[SA.ActiveRow], 0, RowC - 1) : 0;
                        const int32 NamedWill = (RowC > 0) ? SA.OfferedWills[SA.ActiveRow][SA.ActiveCell] : -1;
                        if (NamedWill >= 0 && NamedWill < 8)
                        {
                            FString Res = ModHost.IsValid() ? ModHost->ResolveDisplayText(kWillNameTags[NamedWill]) : FString();
                            SA.ActiveSpellName = (!Res.IsEmpty() && !Res.Equals(kWillNameTags[NamedWill], ESearchCase::IgnoreCase))
                                ? Res : FString(kWillNameFb[NamedWill]);
                        }
                        SA.PromptHint = FAlbionInputBindings::IsGamepadActive()
                            ? TEXT("[D-Pad] Tier / Spell   [A] Copy Down")
                            : TEXT("[W]/[S] Tier   [A]/[D] Spell   [E] Copy Down");
                    }
                    BgfIn.bTargetedQueryPresent = Snap.bTargetedQueryPresent;
                    BgfIn.TargetedSlideSet = TQ.SlideSet;
                    BgfIn.TargetedOpinionPct = FMath::Clamp(TQ.Opinion * 100.0f, 0.0f, 100.0f);
                    BgfIn.bTargetedGift = TQ.bGift;
                    BgfIn.bTargetedButton = TQ.bButton;
                    BgfIn.RegistrySlides = RegistrySlideValues;
                    BgfIn.RegistryImages = RegistryImageValues;
                    BgfIn.HudPresentationAddr = BgfToldStore.FindPresentationAddrByStem(TEXT("hud"));
                    BgfIn.NowSeconds = NowUi;

                    for (const TPair<uint32, float>& RM : RegistryMeterValues)
                    {
                        BgfIn.GuestHudMeters.Add(RM.Key, RM.Value);
                    }
                    TArray<TPair<uint32, float>> HudMeters;
                    Bridge.GetHudMeters(HudMeters);
                    for (const TPair<uint32, float>& HM : HudMeters)
                    {
                        BgfIn.GuestHudMeters.Add(HM.Key, HM.Value);
                    }
                    TArray<TPair<uint32, FString>> HudTexts;
                    Bridge.GetHudTexts(HudTexts);
                    static const uint32 TqTitleHash = FAlbionModHost::Fnv1Exact(TEXT("TargetedQueryTitle"));
                    for (const TPair<uint32, FString>& HT : HudTexts)
                    {
                        const FString Res = ModHost.IsValid() ? ModHost->ResolveText(HT.Value) : HT.Value;
                        BgfIn.GuestHudTexts.Add(HT.Key, Res);
                        if (HT.Key == TqTitleHash) BgfIn.TargetedTitleRaw = Res;
                    }

                    float ViewportAspect = 16.0f / 9.0f;
                    if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
                    {
                        const FIntPoint Sz = GEngine->GameViewport->Viewport->GetSizeXY();
                        if (Sz.X > 0 && Sz.Y > 0)
                        {
                            ViewportAspect = static_cast<float>(Sz.X) / static_cast<float>(Sz.Y);
                        }
                    }

                    FAlbionBgfHudEvalReport Report;
                    HudBgfPresentation.EvaluateHudSlice(
                        BgfIn,
                        ViewportAspect,
                        *BnkFs,
                        FontLibrary.IsLoaded() ? &FontLibrary : nullptr,
                        &BgfToldStore,
                        [&](const FString& TexPath) -> UTexture2D*
                        {
                            bool bDummyCut = false;
                            return GetOrLoadTexture(TexPath, true, bDummyCut);
                        },
                        [&](const FString& Tag) -> FString
                        {
                            return ModHost.IsValid() ? ModHost->ResolveText(Tag) : Tag;
                        },
                        Snap.BgfHudQuads,
                        Report);
                    CurrentFramePerf.BgfEvalMs += static_cast<float>((FPlatformTime::Seconds() - TBgfStart) * 1000.0);
                    Snap.bBgfHudActive = (Snap.BgfHudQuads.Num() > 0);
                    Snap.bBgfHudReady = true;
                    Snap.bBgfTopBoxActive = Report.bDrewTopBox;
                    Snap.bBgfSpellAssignActive = Report.bDrewSpellAssign;
                    LastBgfHudQuadCount = Snap.BgfHudQuads.Num();
                    LastBgfHudReport = Report;
                }
                else
                {
                    LastBgfHudQuadCount = 0;
                    LastBgfHudReport = FAlbionBgfHudEvalReport{};
                }
                if (!Snap.bBgfDisplayBoxActive)
                {
                    LastBgfScreenQuadCount = 0;
                }
            }
            else
            {
                LastRawWorldSpriteCount = 0;
                LastProjectedWorldMarkerCount = 0;
                bLastReticuleActive = false;
                bLastExpressionMeterUp = false;
                bLastExpressionPipRunning = false;
                LastDisplayBoxAddr = 0u;
                LastBgfHudQuadCount = 0;
                LastBgfHudReport = FAlbionBgfHudEvalReport{};

                // Original Fable II Pause / In-Game Subscreen .bgf presentation (Pause root, Options, Items/Weapons,
                // Clothing, Logbook, World Map, Abilities) + menucycler.bgf top tab strip
                const bool bCanPauseBgf = Snap.bPauseMenuOpen && !Snap.bPlayingVideo && BnkFs.IsValid() && BnkMountDone.IsValid() && BnkMountDone->Load();
                if (bCanPauseBgf)
                {
                    FAlbionInGameScreens IgScrs;
                    uint32 ActivePres = 0u;
                    if (Bridge.TryGetInGameScreens(IgScrs))
                    {
                        ActivePres = IgScrs.PresentationForScreen(static_cast<int32>(Snap.PauseScreenId));
                        if (ActivePres == 0u) ActivePres = IgScrs.PresentationForScreen(static_cast<int32>(IgScrs.ActiveScreenId));
                    }
                    FString PauseBgfFile;
                    if (const FAlbionBgfToldStore::FPresentationState* PT = BgfToldStore.FindState(ActivePres))
                    {
                        PauseBgfFile = PT->SourceFile;
                    }
                    const TCHAR* CanonicalStem = CanonicalBgfStemForScreenId(Snap.PauseScreenId, Snap.PauseTab);
                    if (PauseBgfFile.IsEmpty() && CanonicalStem && CanonicalStem[0] != TEXT('\0'))
                    {
                        PauseBgfFile = CanonicalStem;
                        if (ActivePres == 0u)
                        {
                            ActivePres = BgfToldStore.FindPresentationAddrByStem(PauseBgfFile);
                        }
                    }
                    if (!PauseBgfFile.IsEmpty())
                    {
                        const FString ActiveStem = FPaths::GetBaseFilename(PauseBgfFile).ToLower();
                        if (TSharedPtr<FAlbionBgfPresentation> PauseDoc = BgfToldStore.GetOrLoadPresentation(*BnkFs, PauseBgfFile))
                        {
                            float Aspect = 16.0f / 9.0f;
                            if (GEngine && GEngine->GameViewport && GEngine->GameViewport->Viewport)
                            {
                                const FIntPoint Sz = GEngine->GameViewport->Viewport->GetSizeXY();
                                if (Sz.X > 0 && Sz.Y > 0) Aspect = static_cast<float>(Sz.X) / static_cast<float>(Sz.Y);
                            }
                            auto ResolveTexFn = [&](const FString& TexPath) -> UTexture2D*
                            {
                                bool bDummyCut = false;
                                return GetOrLoadTexture(TexPath, true, bDummyCut);
                            };
                            auto ResolveTextFn = [&](const FString& Tag) -> FString
                            {
                                return ModHost.IsValid() ? ModHost->ResolveText(Tag) : Tag;
                            };

                            const double TBgfStart = FPlatformTime::Seconds();
                            Snap.BgfScreenQuads.Reset();
                            Snap.BgfScreenHitRects.Reset();

                            FAlbionBgfScreenOverrides PauseOv;
                            BuildPauseBgfOverrides(Snap, ActiveStem, PauseOv);
                            ApplyFooterHintFade(PauseOv, ActiveStem);

                            PauseDoc->EvaluatePresentation(
                                ActivePres, 0, NowUi, Aspect, *BnkFs,
                                FontLibrary.IsLoaded() ? &FontLibrary : nullptr,
                                &BgfToldStore,
                                ResolveTexFn,
                                ResolveTextFn,
                                Snap.BgfScreenQuads,
                                nullptr, nullptr,
                                &PauseOv,
                                &Snap.BgfScreenHitRects,
                                &WorldMapScrollBounds);

                            if (Snap.PauseScreenId == 12u || Snap.PauseScreenId == 11u)
                            {
                                FAlbionBgfHitRect DoneHit;
                                DoneHit.Kind = EAlbionBgfHitKind::ModalAction;
                                DoneHit.MinX = 0.25f; DoneHit.MaxX = 0.75f;
                                DoneHit.MinY = 0.20f; DoneHit.MaxY = 0.88f;
                                DoneHit.Index = 6;
                                DoneHit.ActionName = TEXT("ScreenAction:6");
                                Snap.BgfScreenHitRects.Add(DoneHit);
                            }

                            // Layer 3: Composite stock Gameface modal dialog (messageboxmulti.bgf / querybox.bgf)
                            // on top of the active screen whenever the guest router raises a modal (PauseMode 2 or 3).
                            if (Snap.PauseModalMode == 2u || Snap.PauseModalMode == 3u)
                            {
                                const bool bIsMsgBox = (Snap.PauseModalMode == 2u);
                                const FString ModalStem = bIsMsgBox ? TEXT("messageboxmulti") : TEXT("querybox");
                                if (TSharedPtr<FAlbionBgfPresentation> ModalDoc = BgfToldStore.GetOrLoadPresentation(*BnkFs, ModalStem))
                                {
                                    const uint32 ModalPres = BgfToldStore.FindPresentationAddrByStem(ModalStem);
                                    FString BodyRaw = (ActiveRouterModalKind == Snap.PauseModalMode && ActiveRouterModalId == Snap.PauseModalId && !ActiveRouterModalBodyRaw.IsEmpty())
                                        ? ActiveRouterModalBodyRaw
                                        : FString();
                                    if (BodyRaw.IsEmpty() && ModalPres != 0u)
                                    {
                                        if (bIsMsgBox)
                                        {
                                            TArray<FString> MsgSufs = {
                                                TEXT("MessageBox.MessageText1"), TEXT("MessageBox.MessageText2"),
                                                TEXT("MessageBox.MessageText3"), TEXT("MessageBox.MessageText4"),
                                                TEXT("MessageBox.MessageText5"), TEXT("MessageBox.MessageText6")
                                            };
                                            BodyRaw = ModalDoc->FindFirstNonEmptyToldText(&BgfToldStore, ModalPres, MsgSufs);
                                        }
                                        else
                                        {
                                            TArray<FString> QSufs = { TEXT("QueryBox.Text") };
                                            BodyRaw = ModalDoc->FindFirstNonEmptyToldText(&BgfToldStore, ModalPres, QSufs);
                                        }
                                    }
                                    const FString BodyResolved = ModHost.IsValid() ? ModHost->ResolveText(BodyRaw) : BodyRaw;

                                    FAlbionBgfScreenOverrides ModalOv;
                                    ModalOv.bApplyRestState = true;
                                    ModalOv.bApplyWidescreen = true;
                                    ModalOv.bSuppressGamepadIconsOnPc = true;
                                    ModalOv.bAppendToOutQuads = true;
                                    ModalOv.LayerZBias = -200.0f;

                                    // Prevent mouse clicks from hitting shop/pause rows behind the active modal
                                    Snap.BgfScreenHitRects.Reset();

                                    if (bIsMsgBox)
                                    {
                                        const int32 SizeIdx = ModalDoc->FindMessageBoxTextSize(BodyResolved, FontLibrary);
                                        const int32 SlideIdx = ModalDoc->FindSlideIndexByName(TEXT("paper"), FString::Printf(TEXT("type%d"), SizeIdx));
                                        if (SlideIdx > 0)
                                        {
                                            ModalOv.HostSlides.Add(TEXT("paper"), SlideIdx);
                                        }
                                        for (int32 ti = 1; ti <= 6; ++ti)
                                        {
                                            const FString Key = FString::Printf(TEXT("MessageBox.MessageText%d"), ti);
                                            ModalOv.HostActive.Add(Key, ti == SizeIdx);
                                            if (ti == SizeIdx && !BodyResolved.IsEmpty())
                                            {
                                                ModalOv.HostTexts.Add(Key, BodyResolved);
                                            }
                                        }
                                        // Hide marketplace X Action row unconditionally (Engine_UiBoxes.cs:443)
                                        ModalOv.HostActive.Add(TEXT("MessageBox.Action"), false);

                                        const uint32 DismissCode = (Snap.PauseModalId == 0u && Snap.PauseScreenId == 28u) ? 46u : 36u;
                                        FAlbionBgfHitRect ConfirmHit;
                                        ConfirmHit.Kind = EAlbionBgfHitKind::ModalAction;
                                        ConfirmHit.MinX = 0.30f; ConfirmHit.MaxX = 0.70f;
                                        ConfirmHit.MinY = 0.32f; ConfirmHit.MaxY = 0.68f;
                                        ConfirmHit.Index = static_cast<int32>(DismissCode);
                                        Snap.BgfScreenHitRects.Add(ConfirmHit);
                                    }
                                    else
                                    {
                                        if (!BodyResolved.IsEmpty())
                                        {
                                            ModalOv.HostTexts.Add(TEXT("QueryBox.Text"), BodyResolved);
                                        }
                                        const bool bXA = (Snap.PauseModalId == 20u);
                                        const bool bReload = (Snap.PauseModalId == 13u);
                                        // The router opens these authored rows via slides on the presentation root.
                                        ModalOv.HostSlides.Add(TEXT("#0"), bReload ? 5 : (bXA ? 3 : 1));

                                        uint32 ConfirmCode = 46u, CancelCode = 47u;
                                        bool bHasCancel = true;
                                        if (bXA)
                                        {
                                            ConfirmCode = 36u;
                                            CancelCode = 75u;
                                            ModalOv.PcMeleePromptOverride = TEXT("[F]");
                                        }
                                        else if (bReload) { ConfirmCode = 39u; CancelCode = 37u; }
                                        else if (Snap.PauseModalId == 26u || Snap.PauseModalId == 27u || Snap.PauseModalId == 28u || Snap.PauseModalId == 44u)
                                        {
                                            ConfirmCode = 36u; CancelCode = 37u;
                                        }

                                        FAlbionBgfHitRect LeftHit;
                                        LeftHit.Kind = EAlbionBgfHitKind::ModalAction;
                                        LeftHit.MinX = 0.30f; LeftHit.MaxX = 0.50f;
                                        LeftHit.MinY = 0.50f; LeftHit.MaxY = 0.72f;
                                        LeftHit.Index = static_cast<int32>(ConfirmCode);
                                        const float QueryXScale = (16.0f / 9.0f) / Aspect;
                                        if (bXA)
                                        {
                                            // Continue is the lower of the two right-aligned shop actions.
                                            LeftHit.MinX = 0.5f + 0.040f * QueryXScale;
                                            LeftHit.MaxX = 0.5f + 0.190f * QueryXScale;
                                            LeftHit.MinY = 0.660f;
                                            LeftHit.MaxY = 0.712f;
                                        }
                                        else if (bReload)
                                        {
                                            // The reload slide stacks the actions at the bottom-right.
                                            LeftHit.MinX = 0.5f + 0.049f * QueryXScale;
                                            LeftHit.MaxX = 0.5f + 0.151f * QueryXScale;
                                            LeftHit.MinY = 0.66f;
                                            LeftHit.MaxY = 0.71f;
                                        }
                                        Snap.BgfScreenHitRects.Add(LeftHit);

                                        if (bHasCancel)
                                        {
                                            FAlbionBgfHitRect RightHit;
                                            RightHit.Kind = EAlbionBgfHitKind::ModalAction;
                                            RightHit.MinX = 0.50f; RightHit.MaxX = 0.70f;
                                            RightHit.MinY = 0.50f; RightHit.MaxY = 0.72f;
                                            RightHit.Index = static_cast<int32>(CancelCode);
                                            if (bXA)
                                            {
                                                RightHit.MinX = 0.5f - 0.010f * QueryXScale;
                                                RightHit.MaxX = 0.5f + 0.190f * QueryXScale;
                                                RightHit.MinY = 0.605f;
                                                RightHit.MaxY = 0.660f;
                                            }
                                            else if (bReload)
                                            {
                                                RightHit.MinX = 0.5f + 0.082f * QueryXScale;
                                                RightHit.MaxX = 0.5f + 0.187f * QueryXScale;
                                                RightHit.MinY = 0.606f;
                                                RightHit.MaxY = 0.66f;
                                            }
                                            Snap.BgfScreenHitRects.Add(RightHit);
                                        }
                                    }

                                    ModalDoc->EvaluatePresentation(
                                        ModalPres, 0, NowUi, Aspect, *BnkFs,
                                        FontLibrary.IsLoaded() ? &FontLibrary : nullptr,
                                        &BgfToldStore,
                                        ResolveTexFn,
                                        ResolveTextFn,
                                        Snap.BgfScreenQuads,
                                        nullptr, nullptr,
                                        &ModalOv, nullptr);
                                    Snap.bBgfModalActive = true;
                                }
                            }

                            // Layer 2: Composite menucycler.bgf top tab bar (Map | Abilities | Items | Weapons | Clothing | Logbook | Options)
                            // with PC [Z] / [PgDn] prompts and clickable tab hitboxes!
                            if (!Snap.bCheatMenuOpen &&
                                (Snap.PauseScreenId == 0u || Snap.PauseScreenId == 14u || Snap.PauseScreenId == 15u ||
                                 Snap.PauseScreenId == 16u || Snap.PauseScreenId == 17u || Snap.PauseScreenId == 18u ||
                                 Snap.PauseScreenId == 23u))
                            {
                                if (TSharedPtr<FAlbionBgfPresentation> CyclerDoc = BgfToldStore.GetOrLoadPresentation(*BnkFs, TEXT("menucycler")))
                                {
                                    const uint32 CyclerPres = BgfToldStore.FindPresentationAddrByStem(TEXT("menucycler"));
                                    FAlbionBgfScreenOverrides CycOv;
                                    CycOv.bApplyRestState = true;
                                    CycOv.bApplyWidescreen = true;
                                    CycOv.bSuppressGamepadIconsOnPc = true;
                                    CycOv.bAppendToOutQuads = true;
                                    CycOv.LayerZBias = -120.0f;
                                    CyclerDoc->EvaluatePresentation(
                                        CyclerPres, 1, NowUi, Aspect, *BnkFs,
                                        FontLibrary.IsLoaded() ? &FontLibrary : nullptr,
                                        &BgfToldStore,
                                        ResolveTexFn,
                                        ResolveTextFn,
                                        Snap.BgfScreenQuads,
                                        nullptr, nullptr,
                                        &CycOv, nullptr);
                                }

                                // Emit authentic .bft tab labels & clickable hitboxes along the top cycler ribbon
                                if (FontLibrary.IsLoaded())
                                {
                                    struct FCycTab { uint32 Id; const TCHAR* Label; };
                                    static const FCycTab kTabs[7] = {
                                        { 2u, TEXT("Map") }, { 3u, TEXT("Abilities") }, { 4u, TEXT("Items") },
                                        { 5u, TEXT("Weapons") }, { 6u, TEXT("Clothing") }, { 7u, TEXT("Logbook") },
                                        { 8u, TEXT("Options") }
                                    };
                                    const float BaseH = 712.0f;
                                    const float BaseW = BaseH * Aspect;
                                    const FString PrevLbl = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::LeftBumper_LB);
                                    const FString NextLbl = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RightBumper_RB);
                                    const float StartX = -345.0f;
                                    const float StepX = 115.0f;
                                    const float BarY = 328.0f;

                                    auto EmitBarText = [&](const FString& Txt, float CX, float CY, const FLinearColor& Col, int32 Pt, int32 Ord)
                                    {
                                        FAlbionBgfTextParams TP;
                                        TP.Text = Txt;
                                        TP.PointSize = Pt;
                                        TP.HorzAlign = 1;
                                        TP.VertAlign = 1;
                                        TP.Color = Col;
                                        TP.Opacity01 = 0.98f;
                                        TP.SortZ = -140.0f;
                                        TP.DocOrder = Ord;
                                        TP.bDropShadow = true;
                                        const float M6[6] = { 1.0f, 0.0f, CX, 0.0f, 1.0f, CY };
                                        FontLibrary.EmitTextQuads(TP, M6, BaseW, BaseH, false, FVector4f::Zero(), ResolveTexFn, Snap.BgfScreenQuads);
                                    };

                                    if (!FAlbionInputBindings::IsGamepadActive())
                                    {
                                        FontLibrary.EmitKeycapBadge(PrevLbl, StartX - 78.0f, BarY, 13, 0.96f, -140.0f, 960000, BaseW, BaseH, false, FVector4f::Zero(), ResolveTexFn, Snap.BgfScreenQuads);
                                        FontLibrary.EmitKeycapBadge(NextLbl, StartX + 6.0f * StepX + 78.0f, BarY, 13, 0.96f, -140.0f, 960001, BaseW, BaseH, false, FVector4f::Zero(), ResolveTexFn, Snap.BgfScreenQuads);
                                    }
                                    else
                                    {
                                        EmitBarText(PrevLbl, StartX - 78.0f, BarY, FLinearColor(0.95f, 0.85f, 0.50f, 1.0f), 15, 960000);
                                        EmitBarText(NextLbl, StartX + 6.0f * StepX + 78.0f, BarY, FLinearColor(0.95f, 0.85f, 0.50f, 1.0f), 15, 960001);
                                    }

                                    for (int32 ti = 0; ti < 7; ++ti)
                                    {
                                        const bool bActive = (Snap.PauseTab == kTabs[ti].Id);
                                        const bool bAvail = ((Snap.PauseTabsMask & (1u << kTabs[ti].Id)) != 0u);
                                        const float TX = StartX + static_cast<float>(ti) * StepX;
                                        const FLinearColor TCol = bActive
                                            ? FLinearColor(1.0f, 0.97f, 0.78f, 1.0f)
                                            : (bAvail ? FLinearColor(0.86f, 0.76f, 0.48f, 1.0f) : FLinearColor(0.45f, 0.42f, 0.36f, 0.65f));
                                        EmitBarText(FString(kTabs[ti].Label),
                                            TX, BarY, TCol, bActive ? 18 : 15, 960010 + ti);
                                        if (bActive)
                                        {
                                            // Crisp gold underline marker beneath the active tab (no synthetic ASCII brackets)
                                            const FVector2f UlC[4] = {
                                                FVector2f(TX - 34.0f, BarY - 11.0f), FVector2f(TX - 34.0f, BarY - 13.5f),
                                                FVector2f(TX + 34.0f, BarY - 13.5f), FVector2f(TX + 34.0f, BarY - 11.0f)
                                            };
                                            FAlbionBgfPresentation::EmitSolidQuad(
                                                UlC, FLinearColor(0.98f, 0.86f, 0.46f, 0.95f),
                                                -139.5f, 960050 + ti, BaseW, BaseH, false, FVector4f::Zero(), Snap.BgfScreenQuads);
                                        }

                                        if (bAvail)
                                        {
                                            FAlbionBgfHitRect THR;
                                            THR.Kind = EAlbionBgfHitKind::PauseTab;
                                            THR.Index = static_cast<int32>(kTabs[ti].Id);
                                            const float NX = 0.5f + (TX / BaseW);
                                            const float NY = 0.5f - (BarY / BaseH);
                                            THR.MinX = NX - 0.044f; THR.MaxX = NX + 0.044f;
                                            THR.MinY = NY - 0.028f; THR.MaxY = NY + 0.028f;
                                            Snap.BgfScreenHitRects.Add(THR);
                                        }
                                    }
                                }
                            }

                            CurrentFramePerf.BgfEvalMs += static_cast<float>((FPlatformTime::Seconds() - TBgfStart) * 1000.0);
                            Snap.bBgfPauseActive = (Snap.BgfScreenQuads.Num() > 0);
                            LastBgfScreenQuadCount = Snap.BgfScreenQuads.Num();
                        }
                    }
                    else
                    {
                        LastBgfScreenQuadCount = 0;
                    }
                }
                else
                {
                    LastBgfScreenQuadCount = 0;
                }
            }
        }

        Snap.StatusMessage = Bridge.GetHostedStatus();
    }
    else
    {
        Snap.StatusMessage = GI ? GI->GetBootError() : TEXT("Booting...");
    }

    OverlayWidget->UpdateSnapshot(Snap);
}

void AAlbionWorldActor::HandleFrontEndAction(const FString& ActionName)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp()) return;
    if (ActionName.Equals(TEXT("Load Game"), ESearchCase::IgnoreCase))
    {
        bFrontEndSaveCardsOpen = true;
        FrontEndSaveCardCursor = 0;
    }
    const uint32 Res = Bridge.PostFrontEndAction(ActionName);
    UE_LOG(LogAlbionHost, Display, TEXT("[World] Posted FrontEndAction '%s' -> %u"), *ActionName, Res);
}

void AAlbionWorldActor::HandlePauseTabSelect(uint32 TabIndex)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp()) return;

    bCheatMenuOpen = false;
    CheatMenuStack.Reset();
    CachedCheatRows.Reset();
    HighlightedCheatRowIdx = -1;

    uint32 PScr = 999, PMod = 0, PMode = 0, PTab = 0;
    const bool bHavePause = Bridge.TryGetPauseState(PScr, PMod, PMode, PTab);
    if (bHavePause && PScr == 0u && PMod == 0u)
    {
        PendingPauseTab = -1;
        const bool bOk = Bridge.PauseTabSelect(TabIndex);
        UE_LOG(LogAlbionHost, Display, TEXT("[World] PauseTabSelect(%u) -> %s"), TabIndex, bOk ? TEXT("ok") : TEXT("rejected"));
    }
    else if (bHavePause)
    {
        // Guest requires being at pause root (scr=0, mod=0) before switching tabs.
        // Queue a clean ButtonB return-to-root followed by PauseTabSelect(TabIndex).
        PendingPauseTab = static_cast<int32>(TabIndex);
        PendingPauseTabDeadline = FPlatformTime::Seconds() + 2.5;
        PauseBackPulseTimer = 0.32f;
        UE_LOG(LogAlbionHost, Display, TEXT("[World] Queued PauseTabSelect(%u) via root return (from scr=%u tab=%u)"),
            TabIndex, PScr, PTab);
    }
    else
    {
        const bool bOk = Bridge.PauseTabSelect(TabIndex);
        UE_LOG(LogAlbionHost, Display, TEXT("[World] PauseTabSelect(%u) -> %s"), TabIndex, bOk ? TEXT("ok") : TEXT("rejected"));
    }
}

void AAlbionWorldActor::BuildVisiblePauseRows(
    uint32 MenuScreenId,
    const TArray<FAlbionMenuRow>& AllRows,
    const FAlbionMenuBoxState& Box,
    bool bHasBox,
    TArray<FAlbionVisiblePauseRow>& OutVisible,
    FString& OutBreadcrumb)
{
    OutVisible.Reset();
    OutBreadcrumb = TEXT("Root");
    if (AllRows.Num() == 0) return;

    auto CleanRowLabel = [&](const FAlbionMenuRow& Row) -> FString
    {
        FString Text = Row.Label;
        if (Text.IsEmpty() && !Row.Name.IsEmpty())
        {
            static const struct { const TCHAR* RowName; const TCHAR* BabelTag; const TCHAR* Fallback; } kStaticRowTags[] = {
                { TEXT("SpellAssigning"),   TEXT("GUI_SCREEN_ABILITIES_SPELL_ASSIGNER"), TEXT("Assign Spells") },
                { TEXT("Strength"),         TEXT("GUI_SCREEN_ABILITIES_LEARN_STRENGTH"), TEXT("Strength") },
                { TEXT("Skill"),            TEXT("GUI_SCREEN_ABILITIES_LEARN_SKILL"),    TEXT("Skill") },
                { TEXT("Will"),             TEXT("GUI_SCREEN_ABILITIES_LEARN_WILL"),     TEXT("Will") },
                { TEXT("BuyItems"),         TEXT("GUI_SCREEN_SHOP_BUY_ITEMS"),           TEXT("Buy Items") },
                { TEXT("SellItems"),        TEXT("GUI_SCREEN_SHOP_SELL_ITEMS"),          TEXT("Sell Items") },
                { TEXT("BuyWeapons"),       TEXT("GUI_SCREEN_SHOP_BUY_WEAPONS"),         TEXT("Buy Weapons") },
                { TEXT("SellWeapons"),      TEXT("GUI_SCREEN_SHOP_SELL_WEAPONS"),        TEXT("Sell Weapons") },
                { TEXT("BuyClothing"),      TEXT("GUI_SCREEN_SHOP_BUY_CLOTHING"),        TEXT("Buy Clothing") },
                { TEXT("SellClothing"),     TEXT("GUI_SCREEN_SHOP_SELL_CLOTHING"),       TEXT("Sell Clothing") },
                { TEXT("PayFine"),          TEXT("GUI_SCREEN_CRIME_PAY_FINE"),           TEXT("Pay Fine") },
                { TEXT("CommunityService"), TEXT("GUI_SCREEN_CRIME_COMMUNITY_SERVICE"),  TEXT("Community Service") },
                { TEXT("ResistArrest"),     TEXT("GUI_SCREEN_CRIME_RESIST_ARREST"),      TEXT("Resist Arrest") },
            };
            for (const auto& E : kStaticRowTags)
            {
                if (Row.Name.Equals(E.RowName, ESearchCase::IgnoreCase))
                {
                    if (ModHost.IsValid())
                    {
                        const FString Res = ModHost->ResolveDisplayText(E.BabelTag);
                        if (!Res.IsEmpty() && !Res.Equals(E.BabelTag, ESearchCase::IgnoreCase))
                        {
                            Text = Res;
                        }
                    }
                    if (Text.IsEmpty())
                    {
                        Text = E.Fallback;
                    }
                    break;
                }
            }
            if (Text.IsEmpty())
            {
                // Humanize any unknown CamelCase internal row key rather than showing raw identifiers
                for (int32 c = 0; c < Row.Name.Len(); ++c)
                {
                    const TCHAR Ch = Row.Name[c];
                    if (c > 0 && FChar::IsUpper(Ch) && FChar::IsLower(Row.Name[c - 1]))
                    {
                        Text.AppendChar(TEXT(' '));
                    }
                    Text.AppendChar(Ch);
                }
            }
        }
        // Preserve authentic <exclamation.img> inline icon so AlbionBitmapFont renders art/gui/controller/24x24/exclamation.tex
        constexpr TCHAR kExclPlaceholder[] = TEXT("__ALBION_EXCL__");
        Text.ReplaceInline(TEXT("<exclamation.img>"), kExclPlaceholder, ESearchCase::IgnoreCase);
        int32 LtIdx = INDEX_NONE;
        while (Text.FindChar(TEXT('<'), LtIdx))
        {
            const int32 GtIdx = Text.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, LtIdx);
            if (GtIdx == INDEX_NONE) break;
            Text.RemoveAt(LtIdx, GtIdx - LtIdx + 1);
        }
        Text.ReplaceInline(kExclPlaceholder, TEXT(" <exclamation.img>"));
        return Text;
    };

    // Detect which rows act as folders (their Name is referenced by another row's Parent)
    TSet<FString> FolderNames;
    for (const FAlbionMenuRow& R : AllRows)
    {
        if (!R.Parent.IsEmpty() && !R.Parent.Equals(TEXT("Root"), ESearchCase::IgnoreCase))
        {
            FolderNames.Add(R.Parent.ToLower());
        }
    }

    // Validate PauseFolderStack against current rows; pop stale levels if guest refreshed list
    while (PauseFolderStack.Num() > 0)
    {
        const FString& Top = PauseFolderStack.Last();
        if (FolderNames.Contains(Top.ToLower())) break;
        PauseFolderStack.Pop();
        FAlbionHostBridge::Get().SetListFoldDepth(MenuScreenId, static_cast<uint32>(PauseFolderStack.Num()));
    }

    const FString ActiveParent = (PauseFolderStack.Num() > 0) ? PauseFolderStack.Last() : TEXT("Root");
    if (PauseFolderStack.Num() > 0)
    {
        OutBreadcrumb = TEXT("Root > ") + FString::Join(PauseFolderStack, TEXT(" > "));
    }

    for (int32 i = 0; i < AllRows.Num(); ++i)
    {
        const FAlbionMenuRow& R = AllRows[i];
        bool bMatch = false;
        if (PauseFolderStack.Num() == 0)
        {
            bMatch = R.Parent.IsEmpty() || R.Parent.Equals(TEXT("Root"), ESearchCase::IgnoreCase);
        }
        else
        {
            bMatch = R.Parent.Equals(ActiveParent, ESearchCase::IgnoreCase);
        }
        if (!bMatch) continue;

        FAlbionVisiblePauseRow VR;
        VR.RawRowIndex = i;
        VR.Label = CleanRowLabel(R);
        VR.bIsFolder = !R.Name.IsEmpty() && FolderNames.Contains(R.Name.ToLower());
        VR.bIsSelected = (HighlightedPauseRawIdx == i) || (HighlightedPauseRawIdx < 0 && bHasBox && Box.Selected == i);
        VR.bIsEnabled = true;
        OutVisible.Add(MoveTemp(VR));
    }

    // Integrate F2MOD pause-root Cheat Menu natively inside Pause Root's ExpandableMenu
    // (eliminating the need for any synthetic bottom-right Slate utility bar).
    if (MenuScreenId == 0u && PauseFolderStack.Num() == 0 && ModHost.IsValid() && ModHost->HasCheatMenu())
    {
        FAlbionVisiblePauseRow CheatRow;
        CheatRow.RawRowIndex = -1001;
        CheatRow.Label = TEXT("Cheat Menu");
        CheatRow.bIsFolder = true;
        CheatRow.bIsSelected = (HighlightedPauseRawIdx == -1001);
        CheatRow.bIsEnabled = true;
        OutVisible.Add(MoveTemp(CheatRow));
    }
}

void AAlbionWorldActor::HandleCheatMenuOpen()
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp() || !ModHost.IsValid() || !ModHost->HasCheatMenu()) return;

    bCheatMenuOpen = true;
    CheatMenuStack.Reset();
    CheatMenuStack.Add(ModHost->GetCheatMenuRootName());
    HighlightedCheatRowIdx = -1;

    // Notify guest mod Lua (cheat_menu/mod/init.lua listens to pause-root / cheat_menu.menu to populate starter pages)
    const FString RowCmd = FAlbionModHost::BuildMenuRowCommandLine(
        TEXT("pause-root"),
        ModHost->GetCheatMenuPauseRowName(),
        1,
        ModHost->GetCheatMenuOwnerMod());
    const bool bOk = Bridge.PostModCommand(RowCmd);
    UE_LOG(LogAlbionHost, Display, TEXT("[CheatMenu] Opened '%s' (posted menu_row ok=%d)"),
        *ModHost->GetCheatMenuRootName(), bOk ? 1 : 0);
}

void AAlbionWorldActor::HandlePauseRowHovered(int32 RawRowIndex)
{
    if (bCheatMenuOpen)
    {
        if (CachedCheatRows.IsValidIndex(RawRowIndex) && !CachedCheatRows[RawRowIndex].bGhosted)
        {
            HighlightedCheatRowIdx = RawRowIndex;
        }
        return;
    }
    if (bLastRouterModalUp) return;
    if (RawRowIndex == -1001)
    {
        HighlightedPauseRawIdx = -1001;
        return;
    }
    if (!CachedPauseRows.IsValidIndex(RawRowIndex)) return;
    if (HighlightedPauseRawIdx != RawRowIndex)
    {
        ActiveBookSubPage = 0;
    }
    HighlightedPauseRawIdx = RawRowIndex;
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    const FAlbionMenuRow& R = CachedPauseRows[RawRowIndex];
    const uint32 Scr = Bridge.GetMenuScreenId();
    Bridge.SetHighlightedRow(Scr, R.EventType, static_cast<int32>(R.Id), R.Name, R.Label);
    if (Scr == 22u && (R.EventType == 30 || R.EventType == 31))
    {
        Bridge.SetShopPrice(R.Id, R.EventType == 31);
    }
    if (Scr == 23u && R.EventType == 41 && R.Id >= 999u)
    {
        const int32 RegionIdx = static_cast<int32>(R.Id - 999u);
        LastWorldMapRegionRequested = RegionIdx;
        Bridge.SetWorldMapRegion(static_cast<uint32>(RegionIdx));
    }
}

void AAlbionWorldActor::MoveCheatMenuSelection(int32 Step)
{
    const int32 Count = CachedCheatRows.Num();
    int32 Cursor = CachedCheatRows.IsValidIndex(HighlightedCheatRowIdx)
        ? HighlightedCheatRowIdx : (Step > 0 ? Count - 1 : 0);
    for (int32 Attempt = 0; Attempt < Count; ++Attempt)
    {
        Cursor = (Cursor + Step + Count) % Count;
        if (!CachedCheatRows[Cursor].bGhosted)
        {
            HighlightedCheatRowIdx = Cursor;
            return;
        }
    }
}

void AAlbionWorldActor::HandlePauseRowClicked(int32 RawRowIndex)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (bLastRouterModalUp) return;
    if (bCheatMenuOpen)
    {
        if (!ModHost.IsValid() || CheatMenuStack.Num() == 0 || !CachedCheatRows.IsValidIndex(RawRowIndex) ||
            CachedCheatRows[RawRowIndex].bGhosted) return;
        const FString CurMenu = CheatMenuStack.Last();
        const FAlbionModMenuViewRow Row = CachedCheatRows[RawRowIndex];
        HighlightedCheatRowIdx = RawRowIndex;

        // 1. Always raise ModMenuRow on guest tick so dynamic catalog pages populate via Refii.set_menu_rows
        const FString RowLine = FAlbionModHost::BuildMenuRowCommandLine(CurMenu, Row.Name, 1, Row.OwnerMod, Row.Command);
        Bridge.PostModCommand(RowLine);

        // 2. Submenu navigation
        if (!Row.Opens.IsEmpty() && ModHost->FindMenuDef(Row.Opens) != nullptr)
        {
            CheatMenuStack.Add(Row.Opens);
            HighlightedCheatRowIdx = -1;
            UE_LOG(LogAlbionHost, Display, TEXT("[CheatMenu] Navigated '%s' -> '%s' (depth=%d)"),
                *CurMenu, *Row.Opens, CheatMenuStack.Num());
            return;
        }

        // 3. Leaf Mod:lua:<fn>[:<arg>] execution via Refii._menu_row
        if (!Row.Command.IsEmpty())
        {
            const FString LuaLine = FAlbionModHost::BuildModLuaCommandLine(Row.Command, CurMenu, Row.Name, 1, Row.OwnerMod);
            if (!LuaLine.IsEmpty())
            {
                const bool bOk = Bridge.PostModCommand(LuaLine);
                UE_LOG(LogAlbionHost, Display, TEXT("[CheatMenu] Executed '%s' ('%s') cmd='%s' -> posted=%d"),
                    *Row.Name, *Row.Label, *Row.Command, bOk ? 1 : 0);
            }
        }
        return;
    }

    if (RawRowIndex == -1001)
    {
        HandleCheatMenuOpen();
        return;
    }
    if (!CachedPauseRows.IsValidIndex(RawRowIndex)) return;
    const FAlbionMenuRow& R = CachedPauseRows[RawRowIndex];
    const uint32 Scr = Bridge.GetMenuScreenId();
    HighlightedPauseRawIdx = RawRowIndex;
    Bridge.SetHighlightedRow(Scr, R.EventType, static_cast<int32>(R.Id), R.Name, R.Label);

    // Check if this row is a folder with children
    bool bHasChildren = false;
    if (!R.Name.IsEmpty())
    {
        for (const FAlbionMenuRow& Other : CachedPauseRows)
        {
            if (Other.Parent.Equals(R.Name, ESearchCase::IgnoreCase))
            {
                bHasChildren = true;
                break;
            }
        }
    }

    if (bHasChildren)
    {
        PauseFolderStack.Add(R.Name);
        HighlightedPauseRawIdx = -1;
        ActiveBookSubPage = 0;
        Bridge.SetListFoldDepth(Scr, static_cast<uint32>(PauseFolderStack.Num()));
        // Immediately notify guest of the first child row so Shop/Items detail pages populate live Told values
        for (int32 ci = 0; ci < CachedPauseRows.Num(); ++ci)
        {
            const FAlbionMenuRow& Child = CachedPauseRows[ci];
            if (Child.Parent.Equals(R.Name, ESearchCase::IgnoreCase))
            {
                HighlightedPauseRawIdx = ci;
                Bridge.SetHighlightedRow(Scr, Child.EventType, static_cast<int32>(Child.Id), Child.Name, Child.Label);
                if (Scr == 22u && (Child.EventType == 30 || Child.EventType == 31))
                {
                    Bridge.SetShopPrice(Child.Id, Child.EventType == 31);
                }
                break;
            }
        }
        UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Entered folder '%s' (depth=%d, scr=%u, firstChild=%d)"),
            *R.Name, PauseFolderStack.Num(), Scr, HighlightedPauseRawIdx);
        return;
    }

    // Track guest Options category page selection (0=Game, 1=Controls, 2=Video, 3=Audio)
    // Screen 18 (Options) has CommitsByHighlight = true: commit via SetHighlightedRow(18) + ScreenAction(36),
    // NOT MenuEvent.
    if (LastPauseTabSeen == 8u && (Scr == 18u || LastPauseMenuScreenId == 18u))
    {
        if (R.Name.Equals(TEXT("Game"), ESearchCase::IgnoreCase)) { ActiveOptionsPage = 0; bExplicitOptionsPageOpen = true; }
        else if (R.Name.Equals(TEXT("Controls"), ESearchCase::IgnoreCase)) { ActiveOptionsPage = 1; bExplicitOptionsPageOpen = true; }
        else if (R.Name.Equals(TEXT("Video"), ESearchCase::IgnoreCase)) { ActiveOptionsPage = 2; bExplicitOptionsPageOpen = true; }
        else if (R.Name.Equals(TEXT("Audio"), ESearchCase::IgnoreCase)) { ActiveOptionsPage = 3; bExplicitOptionsPageOpen = true; }
        OptionsPageOpenedAt = FPlatformTime::Seconds();
        Bridge.SetHighlightedRow(18u, R.EventType, static_cast<int32>(R.Id), R.Name, R.Label);
        const uint32 Q = Bridge.ScreenAction(36u);
        UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Clicked Options row '%s' ('%s') type=%d -> SetHighlightedRow(18)+ScreenAction(36) queue=%u"),
            *R.Name, *R.Label, R.EventType, Q);
        return;
    }

    // The Weapons book commits the record through the guest's inventory action.
    // Its menu row ID is a populate ticket, so a generic MenuEvent only highlights the preview.
    if (Scr == 15u && LastPauseTabSeen == 5u && R.EventType == 3 && ModHost.IsValid())
    {
        const uint32 Definition = ModHost->FindOwnedWeaponDefinition(R.Name,
            [&Bridge](uint32 Record) { return Bridge.GetItemCount(1, Record) > 0; });
        if (Definition != 0u)
        {
            const FString Command = FString::Printf(TEXT("Inventory:equip:%u"), Definition);
            const uint32 Queued = Bridge.PostFrontEndAction(Command);
            UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Equip '%s' (0x%08X) -> queue=%u"), *R.Name, Definition, Queued);
            if (Queued != 0u) return;
        }
    }

    // Leaf row: commit via guest's exact MenuEvent (and ScreenAction(36) if name/event empty)
    if (!R.Name.IsEmpty())
    {
        const uint32 Q = Bridge.MenuEvent(R.Name, R.EventType, R.Id);
        UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Clicked leaf row '%s' ('%s') type=%d id=%u -> MenuEvent queue=%u"),
            *R.Name, *R.Label, R.EventType, R.Id, Q);
    }
    else
    {
        const uint32 Q = Bridge.ScreenAction(36u);
        UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Clicked row '%s' -> ScreenAction(36) queue=%u"), *R.Label, Q);
    }
}

void AAlbionWorldActor::HandleRouterModalAction(uint32 ActionCode)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp() || ActionCode == 0u) return;

    uint32 PScr = 0, PMod = 0, PMode = 0, PTab = 0;
    if (!Bridge.TryGetPauseState(PScr, PMod, PMode, PTab) || (PMode != 2u && PMode != 3u && PMode != 5u))
    {
        return;
    }

    if (PMode == 5u)
    {
        const uint32 Q = Bridge.ScreenAction(ActionCode);
        UE_LOG(LogAlbionHost, Display, TEXT("[Modal] Answered adjuster mod=%u scr=%u -> ScreenAction(%u) queue=%u"),
            PMod, PScr, ActionCode, Q);
        return;
    }

    const FString Cmd = FString::Printf(TEXT("QueryAnswer:%u@%u"), ActionCode, PMod);
    const uint32 Q = Bridge.PostFrontEndAction(Cmd);
    UE_LOG(LogAlbionHost, Display, TEXT("[Modal] Answered %s mod=%u scr=%u -> '%s' queue=%u"),
        (PMode == 2u) ? TEXT("MessageBox") : TEXT("QueryBox"), PMod, PScr, *Cmd, Q);
}

void AAlbionWorldActor::HandlePauseBack()
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp()) return;
    if (bLastRouterModalUp) return;

    if (bCheatMenuOpen)
    {
        if (CheatMenuStack.Num() > 1)
        {
            const FString Popped = CheatMenuStack.Pop();
            HighlightedCheatRowIdx = -1;
            UE_LOG(LogAlbionHost, Display, TEXT("[CheatMenu] Back popped '%s' -> '%s' (depth=%d)"),
                *Popped, *CheatMenuStack.Last(), CheatMenuStack.Num());
        }
        else
        {
            bCheatMenuOpen = false;
            CheatMenuStack.Reset();
            CachedCheatRows.Reset();
            HighlightedCheatRowIdx = -1;
            UE_LOG(LogAlbionHost, Display, TEXT("[CheatMenu] Closed Cheat Menu back to Pause Menu"));
        }
        return;
    }

    if (PauseFolderStack.Num() > 0)
    {
        const FString Popped = PauseFolderStack.Pop();
        HighlightedPauseRawIdx = -1;
        const uint32 Scr = Bridge.GetMenuScreenId();
        Bridge.SetListFoldDepth(Scr, static_cast<uint32>(PauseFolderStack.Num()));
        UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Back popped folder '%s' -> depth=%d (scr=%u)"),
            *Popped, PauseFolderStack.Num(), Scr);
        return;
    }

    if (bLastOptionsPageOpen)
    {
        HandleOptionsPageAction(37u);
        return;
    }

    const uint32 Q = Bridge.ScreenAction(37u);
    ManualBackPulseTimer = 0.16f;
    UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Back at root -> ScreenAction(37) queue=%u + ButtonB pulse"), Q);
}

void AAlbionWorldActor::HandleOptionsPageAdjust(int32 PageIdx, int32 RowIdx, int32 Delta)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp() || !Bridge.IsInGame() || Delta == 0) return;

    PendingOptionsPage = FMath::Clamp(PageIdx, 0, 3);
    PendingOptionsRow = FMath::Max(0, RowIdx);
    PendingOptionsSteps = Delta;
    bPendingOptionsOpenedPage = false;
    const double Now = FPlatformTime::Seconds();
    NextOptionsStepAt = Now;
    PendingOptionsDeadline = Now + 6.0;
    UE_LOG(LogAlbionHost, Display, TEXT("[Options] Queued adjust page=%d row=%d delta=%d"),
        PendingOptionsPage, PendingOptionsRow, PendingOptionsSteps);
    TickPendingOptionsAdjust(Now);
}

void AAlbionWorldActor::HandleOptionsPageAction(uint32 ActionCode)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp() || !Bridge.IsInGame()) return;

    const uint32 Q = Bridge.ScreenAction(ActionCode);
    if (ActionCode >= 28u && ActionCode <= 31u)
    {
        // Pair directional press with release (32..35) so guest widget gate sub_828818E8 resets immediately
        Bridge.ScreenAction(ActionCode + 4u);
    }
    if (ActionCode == 36u || ActionCode == 37u)
    {
        ActiveOptionsPage = -1;
        bExplicitOptionsPageOpen = false;
        bLastOptionsPageOpen = false;
        PendingOptionsPage = -1;
        PendingOptionsSteps = 0;
        bPendingOptionsOpenedPage = false;
    }
    UE_LOG(LogAlbionHost, Display, TEXT("[Options] Posted ScreenAction(%u) -> queue=%u"), ActionCode, Q);
}

void AAlbionWorldActor::HandlePauseResume()
{
    PauseFolderStack.Reset();
    bCheatMenuOpen = false;
    CheatMenuStack.Reset();
    CachedCheatRows.Reset();
    HighlightedCheatRowIdx = -1;
    PendingPauseTab = -1;
    bPendingSaveTrigger = false;
    ManualResumePulseTimer = 0.18f;
    UE_LOG(LogAlbionHost, Display, TEXT("[Pause] Resume requested (Start pulse)"));
}

void AAlbionWorldActor::HandlePauseSave()
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp() || !Bridge.IsInGame()) return;

    bPendingSaveTrigger = true;
    bSaveDispatched = false;
    PendingSaveDeadline = FPlatformTime::Seconds() + 6.0;
    SaveStatusText = TEXT("Locating Save and Continue...");
    UE_LOG(LogAlbionHost, Display, TEXT("[Save] User/QA requested Save Game"));

    // Refresh live rows immediately and try dispatching right away if already visible
    uint64 DummyGen = 0;
    Bridge.GetMenuRows(CachedPauseRows, DummyGen);
    TickPendingSaveAction(FPlatformTime::Seconds());
}

void AAlbionWorldActor::TickPendingSaveAction(double Now)
{
    if (!bPendingSaveTrigger) return;
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp() || !Bridge.IsInGame() || Now > PendingSaveDeadline)
    {
        if (!bSaveDispatched)
        {
            SaveStatusText = TEXT("Save timed out (not on Pause/Options screen)");
            UE_LOG(LogAlbionHost, Warning, TEXT("[Save] Timed out locating Save and Continue row"));
        }
        bPendingSaveTrigger = false;
        return;
    }

    if (!bSaveDispatched)
    {
        // The guest only raises the "Save and Continue" confirmation modal from the pause ROOT screen
        // (screen 0). From a tab subscreen (Items scr=15, Options scr=18, ...) the dispatch lands in that
        // subscreen's handler, returns, and nothing is written. Return to root first, then dispatch.
        {
            uint32 RScr = 999, RMod = 0, RMode = 0, RTab = 0;
            if (Bridge.TryGetPauseState(RScr, RMod, RMode, RTab) && (RScr != 0u || RMod != 0u))
            {
                if (PendingPauseTab < 0)
                {
                    UE_LOG(LogAlbionHost, Display, TEXT("[Save] Not at pause root (scr=%u mod=%u tab=%u); returning to root before dispatch"), RScr, RMod, RTab);
                    HandlePauseTabSelect(1);
                }
                return;
            }
        }

        uint64 DummyGen = 0;
        TArray<FAlbionMenuRow> LiveRows;
        Bridge.GetMenuRows(LiveRows, DummyGen);

        int32 SaveIdx = INDEX_NONE;
        for (int32 i = 0; i < LiveRows.Num(); ++i)
        {
            const FAlbionMenuRow& R = LiveRows[i];
            if (R.Label.Contains(TEXT("Save and Continue"), ESearchCase::IgnoreCase) ||
                R.Name.Contains(TEXT("SaveAndContinue"), ESearchCase::IgnoreCase) ||
                R.Name.Contains(TEXT("Save_And_Continue"), ESearchCase::IgnoreCase) ||
                (R.Parent.Equals(TEXT("Saving"), ESearchCase::IgnoreCase) && R.Label.Contains(TEXT("Continue"), ESearchCase::IgnoreCase)))
            {
                SaveIdx = i;
                break;
            }
        }

        if (SaveIdx != INDEX_NONE)
        {
            const FAlbionMenuRow& R = LiveRows[SaveIdx];
            const uint32 Scr = Bridge.GetMenuScreenId();
            Bridge.SetListFoldDepth(Scr, 1u);
            Bridge.SetHighlightedRow(Scr, R.EventType, static_cast<int32>(R.Id), R.Name, R.Label);
            const uint32 Q = Bridge.MenuEvent(R.Name, R.EventType, R.Id);
            bSaveDispatched = true;
            SaveDispatchedAt = Now;
            SaveStatusText = FString::Printf(TEXT("Saving via '%s' (MenuEvent q=%u)..."), *R.Label, Q);
            UE_LOG(LogAlbionHost, Display, TEXT("[Save] Dispatched '%s' (name='%s' parent='%s' type=%d id=%u scr=%u) -> MenuEvent queue=%u"),
                *R.Label, *R.Name, *R.Parent, R.EventType, R.Id, Scr, Q);
        }
        else
        {
            // Return to Pause Root (Options/Main Pause list holds [Saving] Save and Continue)
            uint32 PScr = 999, PMod = 0, PMode = 0, PTab = 0;
            if (Bridge.TryGetPauseState(PScr, PMod, PMode, PTab) && PScr != 0u && PTab != 8u && PendingPauseTab < 0)
            {
                HandlePauseTabSelect(8);
            }
        }
    }
    else
    {
        // Check if guest popped a confirmation modal after Save and Continue
        uint32 PScr = 0, PMod = 0, PMode = 0, PTab = 0;
        if (Bridge.TryGetPauseState(PScr, PMod, PMode, PTab) && (PMode == 2u || PMode == 3u) && (Now - SaveDispatchedAt) > 0.4 && ManualConfirmPulseTimer <= 0.0f)
        {
            const uint32 ConfirmCode = (PMode == 3u) ? 46u : 36u;
            UE_LOG(LogAlbionHost, Display, TEXT("[Save] Guest modal active (mod=%u mode=%u); sending QueryAnswer:%u@%u"), PMod, PMode, ConfirmCode, PMod);
            HandleRouterModalAction(ConfirmCode);
            ManualConfirmPulseTimer = 0.14f;
        }
        if ((Now - SaveDispatchedAt) >= 2.2)
        {
            Bridge.RefreshSaveState();
            FAlbionSaveState S;
            Bridge.TryGetSaveState(S);
            SaveStatusText = FString::Printf(TEXT("Saved to isolated profile (saves=%d/%d)"), S.Count, S.Limit);
            UE_LOG(LogAlbionHost, Display, TEXT("[Save] Completed refresh: signedIn=%d count=%d/%d"), S.bSignedIn ? 1 : 0, S.Count, S.Limit);
            bPendingSaveTrigger = false;
        }
    }
}

void AAlbionWorldActor::HandleTitleStart()
{
    TitleStartPulseTimer = 0.25f;
}

void AAlbionWorldActor::HandleDisplayBoxAction(uint32 ActionCode)
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    if (!Bridge.IsGuestUp()) return;
    const FString Cmd = (LastDisplayBoxAddr != 0u)
        ? FString::Printf(TEXT("BoxAction:%u@%08X"), ActionCode, LastDisplayBoxAddr)
        : FString::Printf(TEXT("BoxAction:%u"), ActionCode);
    const uint32 Q = Bridge.PostFrontEndAction(Cmd);
    if (ActiveDisplayBoxKind == 3 && LastDisplayBoxAddr != 0u && (ActionCode == 28u || ActionCode == 29u))
    {
        Bridge.PostFrontEndAction(FString::Printf(TEXT("BoxAction:%u@%08X"), ActionCode + 4u, LastDisplayBoxAddr));
    }
    else if (ActiveDisplayBoxKind != 3)
    {
        if (ActionCode == 46u || ActionCode == 36u) ManualConfirmPulseTimer = 0.14f;
        else if (ActionCode == 47u) ManualBackPulseTimer = 0.14f;
    }
    UE_LOG(LogAlbionHost, Display, TEXT("[HUD] Posted DisplayBox action '%s' -> queue=%u"), *Cmd, Q);
}

void AAlbionWorldActor::HandleSkipVideo()
{
    VideoPlayer.Skip(TEXT("UI button"));
}

void AAlbionWorldActor::HandleQuitRequested()
{
    FPlatformMisc::RequestExit(false);
}

const TCHAR* AAlbionWorldActor::CanonicalBgfStemForScreenId(uint32 ScreenId, uint32 PauseTab)
{
    switch (ScreenId)
    {
        case 0u:  return TEXT("pausemainmenu");
        case 2u:  return TEXT("spellsmenu");
        case 5u:  return TEXT("questrepeatable");
        case 7u:  return TEXT("displaybox");
        case 8u:  return TEXT("receiveitemsscreen");
        case 10u: return TEXT("queryscreen");
        case 11u: return TEXT("minigamecompleted");
        case 12u: return TEXT("questcompletion");
        case 14u: return TEXT("abilitiesscreen");
        case 15u: return TEXT("giftgivingscreen");
        case 16u: return TEXT("equipmentscreen");
        case 17u: return TEXT("logbookscreen");
        case 18u: return TEXT("optionsscreen");
        case 21u: return TEXT("crimescreen");
        case 22u: return TEXT("shopscreen");
        case 23u: return TEXT("worldmapscreen");
        case 24u: return TEXT("coopscreen");
        case 25u: return TEXT("giftgivingscreen");
        case 26u: return TEXT("upgradefurniture");
        case 27u: return TEXT("giftgivingscreen");
        case 28u: return TEXT("realestatescreen");
        default: break;
    }
    switch (PauseTab)
    {
        case 2u: return TEXT("worldmapscreen");
        case 3u: return TEXT("abilitiesscreen");
        case 4u: return TEXT("giftgivingscreen");
        case 5u: return TEXT("giftgivingscreen");
        case 6u: return TEXT("equipmentscreen");
        case 7u: return TEXT("logbookscreen");
        case 8u: return TEXT("optionsscreen");
        default: return TEXT("pausemainmenu");
    }
}

void AAlbionWorldActor::BuildFrontEndBgfOverrides(
    const FAlbionUiSnapshot& Snap,
    const FString& Stem,
    FAlbionBgfScreenOverrides& OutOv) const
{
    const FString KeyA = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ConfirmInteract_A);
    const FString KeyB = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::MagicCancel_B);
    OutOv.bApplyWidescreen = true;
    OutOv.bSuppressGamepadIconsOnPc = true;

    if (Stem.Equals(TEXT("frontendstartupscreen"), ESearchCase::IgnoreCase) || Snap.FrontEnd.ScreenKind == 1u)
    {
        OutOv.bApplyRestState = true;
        OutOv.HostActive.Add(TEXT("Legal"), false);
        OutOv.HostActive.Add(TEXT("dialog"), false);
        OutOv.HostActive.Add(TEXT("logo"), true);
        OutOv.HostActive.Add(TEXT("PressStart"), true);
        OutOv.HostOpacities.Add(TEXT("White"), 0.0f);
        OutOv.HostTexts.Add(TEXT("PressStart.Text"), FString::Printf(TEXT("Press %s or Enter to Start"), *KeyA));
        return;
    }

    // frontendmainmenu.bgf: Main Menu ExpandableMenu + Load Game 6-card fan (ownedElsewhere: dialog, choosecard; pageRootUnit: Pages)
    OutOv.bApplyRestState = true;
    OutOv.HostActive.Add(TEXT("dialog"), false);
    OutOv.HostActive.Add(TEXT("choosecard"), false);
    OutOv.HostActive.Add(TEXT("Foreground.Book.Pages"), false);
    OutOv.bSuppressRawMenuButtons = true;
    OutOv.bIsFrontEndMenu = true;
    OutOv.bRenderExpandableMenu = true;
    OutOv.bMenuHasFocus = !(bFrontEndSaveCardsOpen && Snap.SaveCards.Num() > 0);
    OutOv.MenuHeaderText = TEXT("FABLE II");

    struct FFeEntry { const TCHAR* Label; const TCHAR* Action; };
    static const FFeEntry kFeRows[4] = {
        { TEXT("Load Game"),       TEXT("Load Game") },
        { TEXT("New Game (Boy)"),  TEXT("New Game") },
        { TEXT("New Game (Girl)"), TEXT("New Game Female") },
        { TEXT("Exit"),            TEXT("__QuitHost__") }
    };
    const int32 FeSaveCount = FMath::Max(Snap.SaveCards.Num(), FMath::Max(0, Snap.SaveState.Count));
    OutOv.MenuSelectedVisibleIdx = FMath::Clamp(FrontEndMenuCursor, 0, 3);
    for (int32 i = 0; i < 4; ++i)
    {
        FAlbionBgfMenuRowInput R;
        R.RawRowIndex = i;
        R.Label = (i == 0 && FeSaveCount > 0)
            ? FString::Printf(TEXT("Load Game (%d)"), FeSaveCount)
            : FString(kFeRows[i].Label);
        R.bIsHeading = true;
        R.Depth = 1;
        R.bIsSelected = (i == OutOv.MenuSelectedVisibleIdx);
        R.bIsEnabled = true;
        R.ActionName = kFeRows[i].Action;
        OutOv.MenuRows.Add(MoveTemp(R));
    }

    if (bFrontEndSaveCardsOpen && Snap.SaveCards.Num() > 0)
    {
        OutOv.bShowSaveCardsFan = true;
        OutOv.bHideLoadGamePage = false;
        OutOv.ActiveSaveCardCursor = FMath::Clamp(FrontEndSaveCardCursor, 0, Snap.SaveCards.Num() - 1);
        for (int32 i = 0; i < FMath::Min(Snap.SaveCards.Num(), 6); ++i)
        {
            const FAlbionSaveCard& SC = Snap.SaveCards[i];
            FAlbionBgfSaveCardInput CardIn;
            CardIn.Index = SC.Index;
            CardIn.Description = SC.Description;
            CardIn.bSelected = (i == OutOv.ActiveSaveCardCursor);
            OutOv.SaveCards.Add(MoveTemp(CardIn));
        }
        OutOv.FooterPromptText = FString::Printf(TEXT("[A]/[D] or [Left]/[Right] Select Save   %s Load Save   %s Back"), *KeyA, *KeyB);
    }
    else
    {
        OutOv.bHideLoadGamePage = true;
        OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Select   %s Confirm   %s Back"), *KeyA, *KeyB);
    }
}

void AAlbionWorldActor::BuildPauseBgfOverrides(
    const FAlbionUiSnapshot& Snap,
    const FString& Stem,
    FAlbionBgfScreenOverrides& OutOv)
{
    // Turn off 3D preview capture unless Screen 15/16/22 explicitly enables it on Page1 below
    const bool bIsItemPreviewScreen = (Snap.PauseScreenId == 8u || Snap.PauseScreenId == 15u ||
        Snap.PauseScreenId == 16u || Snap.PauseScreenId == 22u);
    if (!bIsItemPreviewScreen && bItemPreviewActive)
    {
        UpdateItemPreviewStage(0u, FVector3f::ZeroVector, LastOverlayDeltaTime, false);
    }

    const FString KeyA = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ConfirmInteract_A);
    const FString KeyB = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::MagicCancel_B);
    const FString KeyLB = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::LeftBumper_LB);
    const FString KeyRB = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RightBumper_RB);
    const FString KeyStart = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::Pause_Start);

    if (Snap.PauseScreenId == 8u || Stem.Equals(TEXT("receiveitemsscreen"), ESearchCase::IgnoreCase))
    {
        OutOv.bApplyRestState = !ReceivedItemCard.bUp;
        OutOv.bApplyWidescreen = true;
        OutOv.bSuppressGamepadIconsOnPc = true;
        uint32 Model = ReceivedItemCard.Model;
        FVector3f Rotation = FVector3f::ZeroVector;
        FAlbionUiPreviewObject Preview;
        if (FAlbionHostBridge::Get().TryGetUiPreviewObject(Preview) && Preview.ScreenId == 8u)
        {
            if (Preview.ModelHash != 0u) Model = Preview.ModelHash;
            Rotation = Preview.Rotation;
        }
        FString IconPath;
        if (ReceivedItemCard.Icon != 0u)
        {
            BnkFs->ResolveHash(ReceivedItemCard.Icon, IconPath);
        }
        if (ModHost.IsValid() && ReceivedItemCard.Record != 0u && (Model == 0u || IconPath.IsEmpty()))
        {
            FAlbionItemDetailsResult Item;
            if (ModHost->ResolveItemDetails(ReceivedItemCard.Record, FString(), Item))
            {
                if (Model == 0u) Model = Item.PreviewMeshHash;
                if (IconPath.IsEmpty()) IconPath = Item.IconTexPath;
            }
        }
        if (!IconPath.IsEmpty())
        {
            OutOv.HostTextures.Add(TEXT("Foreground.NameAndIcon.IconGraphic"), IconPath);
        }
        if (ReceivedItemCard.bUp)
        {
            OutOv.HostActive.Add(TEXT("Layer.Foreground"), ReceivedItemCard.bFront);
            OutOv.HostActive.Add(TEXT("Layer.CardBack"), !ReceivedItemCard.bFront);
            // Headless Gameface can leave these groups at their authored
            // intro opacity after the guest has made the card interactive.
            OutOv.HostOpacities.Add(
                ReceivedItemCard.bFront ? TEXT("Layer.Foreground") : TEXT("Layer.CardBack"), 100.0f);
        }
        if (UpdateItemPreviewStage(Model, Rotation, LastOverlayDeltaTime, ReceivedItemCard.bFront && Model != 0u))
        {
            OutOv.PreviewMaterial = ItemPreviewUiMID.Get();
            OutOv.PreviewAnchorSuffix = TEXT("Foreground.SpinningCube.Cube");
            OutOv.PreviewHalfExtentCanvas = 102.0f;
        }
        return;
    }

    OutOv.bApplyRestState = true;
    OutOv.bApplyWidescreen = true;
    OutOv.bSuppressRawMenuButtons = true;
    OutOv.bSuppressGamepadIconsOnPc = true;
    OutOv.bRenderExpandableMenu = true;
    OutOv.bMenuHasFocus = !Snap.bOptionsPageOpen;
    OutOv.bEmitBackButtonHit = Snap.bCheatMenuOpen;
    OutOv.MenuHeaderText = Snap.PauseBreadcrumb.IsEmpty() ? TEXT("Pause") : Snap.PauseBreadcrumb;

    // Populate authentic ExpandableMenu rows from live guest VisiblePauseRows
    int32 SelVis = 0;
    const FAlbionMenuRow* SelectedRawRow = nullptr;
    for (int32 i = 0; i < Snap.VisiblePauseRows.Num(); ++i)
    {
        const FAlbionVisiblePauseRow& VR = Snap.VisiblePauseRows[i];
        FAlbionBgfMenuRowInput MR;
        MR.RawRowIndex = VR.RawRowIndex;
        MR.Label = VR.Label;
        MR.bIsFolder = VR.bIsFolder;
        MR.bIsSelected = VR.bIsSelected;
        MR.bIsEnabled = VR.bIsEnabled;
        MR.bIsHeading = (Snap.PauseFolderDepth == 0);
        MR.Depth = Snap.PauseFolderDepth + 1;
        if (VR.bIsSelected)
        {
            SelVis = i;
            if (Snap.MenuRows.IsValidIndex(VR.RawRowIndex))
            {
                SelectedRawRow = &Snap.MenuRows[VR.RawRowIndex];
            }
        }
        OutOv.MenuRows.Add(MoveTemp(MR));
    }
    if (!SelectedRawRow && Snap.VisiblePauseRows.Num() > 0 && Snap.MenuRows.IsValidIndex(Snap.VisiblePauseRows[0].RawRowIndex))
    {
        SelectedRawRow = &Snap.MenuRows[Snap.VisiblePauseRows[0].RawRowIndex];
    }
    OutOv.MenuSelectedVisibleIdx = SelVis;

    // Helper: resolve Babel tag with English fallback
    auto BabelOr = [&](const FString& Tag, const TCHAR* Fallback) -> FString
    {
        if (ModHost.IsValid())
        {
            const FString R = ModHost->ResolveDisplayText(Tag);
            if (!R.IsEmpty() && !R.Equals(Tag, ESearchCase::IgnoreCase)) return R;
        }
        return FString(Fallback);
    };

    // Hide authored rest-opacity placeholder elements & apply canonical restPose / pageStackAt (Engine_UiGameTemplates.cs)
    OutOv.HostOpacities.Add(TEXT("Page1.Contents.DyeSwatch"), 0.0f);
    OutOv.HostPositions.Add(TEXT("Foreground.ExpandableMenu.KeyLight"), FVector3f(22.0f, NAN, NAN));
    OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages"), FVector3f(0.0f, 0.0f, 0.0f));
    if (Stem.Equals(TEXT("giftgivingscreen"), ESearchCase::IgnoreCase))
    {
        OutOv.HostOpacities.Add(TEXT("Foreground.ExpandableMenu.Title"), 0.0f);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page1_Background"), FVector3f(66.0f, NAN, NAN));
    }
    if (Stem.Equals(TEXT("worldmapscreen"), ESearchCase::IgnoreCase))
    {
        OutOv.HostOpacities.Add(TEXT("Foreground.Book.Pages.QuestsPage.Contents.Scrollbar"), 0.0f);
    }
    // ---- 1. Options Screen (Screen 18, optionsscreen.bgf) ----
    if (Stem.Equals(TEXT("optionsscreen"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 18u)
    {
        int32 ShownPage = Snap.bOptionsPageOpen ? Snap.ActiveOptionsPage : -1;
        if (ShownPage < 0 && SelectedRawRow)
        {
            if (SelectedRawRow->Name.Equals(TEXT("Game"), ESearchCase::IgnoreCase)) ShownPage = 0;
            else if (SelectedRawRow->Name.Equals(TEXT("Controls"), ESearchCase::IgnoreCase)) ShownPage = 1;
            else if (SelectedRawRow->Name.Equals(TEXT("Video"), ESearchCase::IgnoreCase)) ShownPage = 2;
            else if (SelectedRawRow->Name.Equals(TEXT("Audio"), ESearchCase::IgnoreCase)) ShownPage = 3;
        }
        if (ShownPage < 0) ShownPage = 0;

        static const TCHAR* kOptPages[4] = {
            TEXT("Foreground.Book.Pages.Page1"),
            TEXT("Foreground.Book.Pages.Page2"),
            TEXT("Foreground.Book.Pages.Page3"),
            TEXT("Foreground.Book.Pages.Page4")
        };
        for (int32 p = 0; p < 4; ++p)
        {
            OutOv.HostActive.Add(kOptPages[p], (p == ShownPage));
            if (p == ShownPage)
            {
                OutOv.HostPositions.Add(kOptPages[p], FVector3f(0.0f, 0.0f, 0.0f));
                OutOv.HostPositions.Add(FString(kOptPages[p]) + TEXT(".Contents"), FVector3f(0.0f, 0.0f, 0.0f));
            }
        }
        // Keep shared parchment page backing visible when viewing Page2/Page3/Page4
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page1_Background"), true);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page2_Background"), true);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page3_Background"), true);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page4_Background"), true);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page1_Background"), FVector3f(0.0f, 0.0f, 0.0f));
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page2_Background"), FVector3f(0.0f, 0.0f, 0.0f));
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page3_Background"), FVector3f(0.0f, 0.0f, 0.0f));
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page4_Background"), FVector3f(0.0f, 0.0f, 0.0f));

        const FString StrOff = BabelOr(TEXT("GUI_CONTROLS_OFF"), TEXT("Off"));
        const FString StrOn  = BabelOr(TEXT("GUI_CONTROLS_ON"), TEXT("On"));
        auto ToggleStr = [&](int32 Idx) { return (Idx != 0) ? StrOn : StrOff; };
        auto CrumbStr = [&](int32 Idx) -> FString
        {
            static const TCHAR* kTags[5] = {
                TEXT("GUI_OPTIONS_BCRUMB_OFF"), TEXT("GUI_OPTIONS_BCRUMB_LOW"),
                TEXT("GUI_OPTIONS_BCRUMB_MEDIUM"), TEXT("GUI_OPTIONS_BCRUMB_HIGH"),
                TEXT("GUI_OPTIONS_BCRUMB_VERYHIGH")
            };
            static const TCHAR* kFb[5] = { TEXT("Off"), TEXT("Low"), TEXT("Medium"), TEXT("High"), TEXT("Very High") };
            const int32 C = FMath::Clamp(Idx, 0, 4);
            return BabelOr(kTags[C], kFb[C]);
        };
        auto CrumbIdxFromFloat = [](float V) -> int32
        {
            if (V >= 2.0f) return 4;
            if (V >= 1.5f) return 3;
            if (V >= 1.0f) return 2;
            if (V >= 0.5f) return 1;
            return 0;
        };
        auto OrbsStr = [&](int32 Idx) -> FString
        {
            if (Idx == 1) return BabelOr(TEXT("GUI_SCREEN_OPTIONS_ORBS_FRIENDS"), TEXT("Friends"));
            if (Idx == 2) return BabelOr(TEXT("GUI_SCREEN_OPTIONS_ORBS_ALL"), TEXT("Everyone"));
            return StrOff;
        };
        auto SpkStr = [&](int32 Idx) -> FString
        {
            if (Idx == 1) return BabelOr(TEXT("GUI_SCREEN_OPTIONS_AUDIO_HIFI"), TEXT("Hi-Fi"));
            if (Idx == 2) return BabelOr(TEXT("GUI_SCREEN_OPTIONS_AUDIO_SURROUND"), TEXT("Surround"));
            return BabelOr(TEXT("GUI_SCREEN_OPTIONS_AUDIO_TV"), TEXT("TV"));
        };

        const bool bPage0Live = Snap.bOptionsPageOpen && Snap.ActiveOptionsPage == 0 && Snap.OptionsPage.Indices.Num() >= 5;
        const bool bPage1Live = Snap.bOptionsPageOpen && Snap.ActiveOptionsPage == 1 && Snap.OptionsPage.Indices.Num() >= 1;
        const bool bPage2Live = Snap.bOptionsPageOpen && Snap.ActiveOptionsPage == 2 && Snap.OptionsPage.Values.Num() >= 1;
        const bool bPage3Live = Snap.bOptionsPageOpen && Snap.ActiveOptionsPage == 3 && Snap.OptionsPage.Values.Num() >= 4;

        // Exact Engine_UiOptionsPage.cs text & slider pip paths (x = value * 440 - 210, y = 0, z = -1)
        OutOv.HostTexts.Add(TEXT("Options.Subtitles_pickbox.grp.text"),
            ToggleStr(bPage0Live ? Snap.OptionsPage.Indices[0] : (Snap.GameOptions.bSubtitles ? 1 : 0)));
        OutOv.HostTexts.Add(TEXT("Options.BreadcrumbSize_pickbox.grp.text"),
            CrumbStr(bPage0Live ? Snap.OptionsPage.Indices[1] : CrumbIdxFromFloat(Snap.GameOptions.Breadcrumb)));
        OutOv.HostTexts.Add(TEXT("Options.TutorialBoxes_pickbox.grp.text"),
            ToggleStr(bPage0Live ? Snap.OptionsPage.Indices[2] : (Snap.GameOptions.bTutorialBoxes ? 1 : 0)));
        OutOv.HostTexts.Add(TEXT("Options.MultiplayerOrbs_pickbox.grp.text"),
            OrbsStr(bPage0Live ? Snap.OptionsPage.Indices[3] : Snap.GameOptions.MultiplayerOrbs));
        OutOv.HostTexts.Add(TEXT("Options.Auto_joinable_pickbox.grp.text"),
            ToggleStr(bPage0Live ? Snap.OptionsPage.Indices[4] : (Snap.GameOptions.bAutoJoinable ? 1 : 0)));
        OutOv.HostTexts.Add(TEXT("Page2.Contents.pickbox1.grp.text"),
            ToggleStr(bPage1Live ? Snap.OptionsPage.Indices[0] : (Snap.GameOptions.bInvertCamera ? 1 : 0)));
        OutOv.HostTexts.Add(TEXT("Page4.Contents.pickbox1.grp.text"),
            SpkStr(bPage3Live ? Snap.OptionsPage.Indices[3] : Snap.OptionsSliders.Speaker));

        auto PlacePip = [&](const TCHAR* SliderPath, float Val)
        {
            const float C = FMath::Clamp(Val, 0.0f, 1.0f);
            OutOv.HostPositions.Add(FString(SliderPath) + TEXT(".grp.pip"), FVector3f(C * 440.0f - 210.0f, 0.0f, -1.0f));
        };
        PlacePip(TEXT("Page3.Contents.slider1"), bPage2Live ? Snap.OptionsPage.Values[0] : Snap.OptionsSliders.Gamma);
        PlacePip(TEXT("Page4.Contents.slider1"), bPage3Live ? Snap.OptionsPage.Values[0] : Snap.OptionsSliders.Sfx);
        PlacePip(TEXT("Page4.Contents.slider2"), bPage3Live ? Snap.OptionsPage.Values[1] : Snap.OptionsSliders.Music);
        PlacePip(TEXT("Page4.Contents.slider3"), bPage3Live ? Snap.OptionsPage.Values[2] : Snap.OptionsSliders.Speech);

        // Register interactive right-hand hitboxes & highlight the active Options control
        OutOv.InteractiveOptionsPageIdx = ShownPage;
        OutOv.InteractiveOptionsCursor = Snap.bOptionsPageOpen ? Snap.OptionsPage.Cursor : -1;
        if (ShownPage == 0)
        {
            OutOv.InteractiveOptionsRowPaths = {
                TEXT("Options.Subtitles_pickbox"), TEXT("Options.BreadcrumbSize_pickbox"),
                TEXT("Options.TutorialBoxes_pickbox"), TEXT("Options.MultiplayerOrbs_pickbox"),
                TEXT("Options.Auto_joinable_pickbox")
            };
            OutOv.InteractiveOptionsRowIsSlider = { false, false, false, false, false };
        }
        else if (ShownPage == 1)
        {
            OutOv.InteractiveOptionsRowPaths = { TEXT("Page2.Contents.pickbox1") };
            OutOv.InteractiveOptionsRowIsSlider = { false };
        }
        else if (ShownPage == 2)
        {
            OutOv.InteractiveOptionsRowPaths = { TEXT("Page3.Contents.slider1") };
            OutOv.InteractiveOptionsRowIsSlider = { true };
        }
        else if (ShownPage == 3)
        {
            OutOv.InteractiveOptionsRowPaths = {
                TEXT("Page4.Contents.slider1"), TEXT("Page4.Contents.slider2"),
                TEXT("Page4.Contents.slider3"), TEXT("Page4.Contents.pickbox1")
            };
            OutOv.InteractiveOptionsRowIsSlider = { true, true, true, false };
        }

        // Slide highlight frame on selected options widget (slide 2 = selected, 1 = unselected)
        for (int32 r = 0; r < OutOv.InteractiveOptionsRowPaths.Num(); ++r)
        {
            const bool bRowSel = Snap.bOptionsPageOpen && (Snap.OptionsPage.Cursor == r);
            OutOv.HostSlides.Add(OutOv.InteractiveOptionsRowPaths[r], bRowSel ? 2 : 1);
        }

        OutOv.FooterPromptText = Snap.bOptionsPageOpen
            ? FString::Printf(TEXT("[W]/[S] Row   [A]/[D] Adjust   %s Apply   %s Revert"), *KeyA, *KeyB)
            : FString::Printf(TEXT("[W]/[S] Category   %s Open Options   %s Back   %s/%s Tabs"), *KeyA, *KeyB, *KeyLB, *KeyRB);
        return;
    }

    // ---- 2. Logbook Screen (Screen 17, logbookscreen.bgf — Engine_UiLogbookPage.cs) ----
    if (Stem.Equals(TEXT("logbookscreen"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 17u)
    {
        static const TCHAR* kSubjectPages[8] = {
            TEXT("Foreground.Book.Pages.MoralityPage"),
            TEXT("Foreground.Book.Pages.ExpressionsPage"),
            TEXT("Foreground.Book.Pages.CompletedQuestsPage"),
            TEXT("Foreground.Book.Pages.RenownPage"),
            TEXT("Foreground.Book.Pages.AttractivenessPage"),
            TEXT("Foreground.Book.Pages.StatsPage"),
            TEXT("Foreground.Book.Pages.DogPage"),
            TEXT("Foreground.Book.Pages.HelpPage")
        };
        // Stock rule (Engine_UiLogbookPage.cs:22-39): a folder/heading (EventType == 301) shows NO subject page
        // (all 8 false, exposing the clean blank book leaf); leaf rows map strictly by EventType.
        int32 ActiveSubj = -1;
        const bool bIsLogbookFolder = !SelectedRawRow || SelectedRawRow->EventType == 301;
        if (!bIsLogbookFolder)
        {
            switch (SelectedRawRow->EventType)
            {
                case 60: case 64: ActiveSubj = 0; break;
                case 61: ActiveSubj = 1; break;
                case 62: ActiveSubj = 2; break;
                case 65: ActiveSubj = 3; break;
                case 66: ActiveSubj = 4; break;
                case 67: ActiveSubj = 5; break;
                case 68: ActiveSubj = 6; break;
                case 69: ActiveSubj = 7; break;
                default: break;
            }
        }
        for (int32 sp = 0; sp < 8; ++sp)
        {
            OutOv.HostActive.Add(kSubjectPages[sp], (sp == ActiveSubj));
            if (sp == ActiveSubj)
            {
                OutOv.HostSlides.Add(kSubjectPages[sp], 1);
                OutOv.HostPositions.Add(FString(kSubjectPages[sp]) + TEXT(".Contents"), FVector3f::ZeroVector);
            }
        }

        const FAlbionHeroDerived& HD = Snap.HeroDerived;
        const FString HeroTitle = (HD.bKnown && ModHost.IsValid()) ? ModHost->ResolveHeroTitle(HD.TitleTag) : FString();

        // Morality & Purity page (60/64)
        const float MorFrac = HD.bKnown ? HD.MoralityFraction() : FMath::Clamp((Snap.Vitals.Morality + 1000.0f) / 2000.0f, 0.0f, 1.0f);
        const float PurFrac = HD.bKnown ? HD.PurityFraction()   : FMath::Clamp((Snap.Vitals.Purity + 1000.0f) / 2000.0f, 0.0f, 1.0f);
        OutOv.HostSlides.Add(TEXT("MoralityPage.Contents.LogBook.Morality.slider"), 1);
        OutOv.HostSlides.Add(TEXT("MoralityPage.Contents.LogBook.Morality.slider2"), 1);
        OutOv.HostPositions.Add(TEXT("MoralityPage.Contents.LogBook.Morality.slider.grp.pip"), FVector3f(MorFrac * 440.0f - 210.0f, 0.0f, -1.0f));
        OutOv.HostPositions.Add(TEXT("MoralityPage.Contents.LogBook.Morality.slider2.grp.pip"), FVector3f(PurFrac * 440.0f - 210.0f, 0.0f, -1.0f));
        OutOv.HostTexts.Add(TEXT("MoralityPage.Contents.LogBook.Morality.Evil"), BabelOr(TEXT("GUI_SCREEN_PERSONALITY_MORALITY_EVIL"), TEXT("Evil")));
        OutOv.HostTexts.Add(TEXT("MoralityPage.Contents.LogBook.Morality.Good"), BabelOr(TEXT("GUI_SCREEN_PERSONALITY_MORALITY_GOOD"), TEXT("Good")));
        OutOv.HostTexts.Add(TEXT("MoralityPage.Contents.LogBook.Morality.Corrupt"), BabelOr(TEXT("GUI_SCREEN_PERSONALITY_MORALITY_CORRUPT"), TEXT("Corrupt")));
        OutOv.HostTexts.Add(TEXT("MoralityPage.Contents.LogBook.Morality.Pure"), BabelOr(TEXT("GUI_SCREEN_PERSONALITY_MORALITY_PURE"), TEXT("Pure")));
        if (HD.bKnown)
        {
            const TCHAR* MorBand = (MorFrac < 0.375f) ? TEXT("EVIL") : (MorFrac > 0.625f ? TEXT("GOOD") : TEXT("NEUTRAL"));
            const TCHAR* PurBand = (PurFrac < 0.375f) ? TEXT("CORRUPT") : (PurFrac > 0.625f ? TEXT("PURE") : TEXT("NEUTRAL"));
            OutOv.HostTexts.Add(TEXT("MoralityPage.Contents.LogBook.Morality.Name"),
                BabelOr(FString::Printf(TEXT("GUI_SCREEN_PERSONALITY_MORALITY_%s_%s_NAME"), MorBand, PurBand), TEXT("")));
            OutOv.HostTexts.Add(TEXT("MoralityPage.Contents.LogBook.Morality.Desc"),
                BabelOr(FString::Printf(TEXT("GUI_SCREEN_PERSONALITY_MORALITY_%s_%s_DESC"), MorBand, PurBand), TEXT("")));
            if (!HeroTitle.IsEmpty())
            {
                OutOv.HostTexts.Add(TEXT("MoralityPage.Contents.LogBook.Title"), HeroTitle);
                OutOv.HostTexts.Add(TEXT("RenownPage.Contents.LogBook.Title"), HeroTitle);
                OutOv.HostTexts.Add(TEXT("AttractivenessPage.Contents.LogBook.Title"), HeroTitle);
                OutOv.HostTexts.Add(TEXT("StatsPage.Contents.LogBook.Title"), HeroTitle);
            }
        }

        // Renown page (65)
        const int32 LiveRenown = HD.bKnown ? HD.Renown : Snap.Vitals.Renown;
        OutOv.HostSlides.Add(TEXT("RenownPage.Contents.LogBook.Scrollbar"), 1);
        OutOv.HostTexts.Add(TEXT("RenownPage.Contents.LogBook.Renown.CurrentStateValue"), FString::FromInt(LiveRenown));
        OutOv.HostTexts.Add(TEXT("RenownPage.Contents.LogBook.Renown.TotalRenownValue"), FString::FromInt(LiveRenown));
        if (HD.bKnown && ModHost.IsValid())
        {
            const FString RankText = ModHost->ResolveRenownRankLabel(LiveRenown);
            static const TCHAR* kRenownRegions[6] = {
                TEXT("BowerstoneValue"), TEXT("RavenscarValue"), TEXT("WestcliffValue"),
                TEXT("BloodstoneValue"), TEXT("FairfaxValue"), TEXT("BowerlakeValue")
            };
            for (const TCHAR* Reg : kRenownRegions)
            {
                OutOv.HostTexts.Add(FString::Printf(TEXT("RenownPage.Contents.LogBook.Renown.%s"), Reg), RankText);
            }
        }

        // Attractiveness page (66)
        OutOv.HostSlides.Add(TEXT("AttractivenessPage.Contents.LogBook.slider"), 1);
        if (HD.bKnown)
        {
            OutOv.HostPositions.Add(TEXT("AttractivenessPage.Contents.LogBook.slider.grp.pip"),
                FVector3f(FMath::Clamp(HD.AttractivenessFraction, 0.0f, 1.0f) * 440.0f - 210.0f, 0.0f, -1.0f));
            static const TCHAR* kAttrRows[11] = {
                TEXT("Attractiveness.ClothingValue"), TEXT("Attractiveness.HairValue"), TEXT("Attractiveness.BeardValue"),
                TEXT("Attractiveness.MoustacheValue"), TEXT("Attractiveness.MakeupValue"), TEXT("Attractiveness.TattooValue"),
                TEXT("Attractiveness.PurityCorruptionValue"), TEXT("Attractiveness.MuscleValue"), TEXT("Attractiveness.FatnessValue"),
                TEXT("Attractiveness.ScarsValue"), TEXT("Attractiveness.HomeBonusValue")
            };
            for (int32 ai = 0; ai < 11; ++ai)
            {
                OutOv.HostTexts.Add(kAttrRows[ai], FString::FromInt(static_cast<int32>(HD.Attractiveness[ai])));
            }
        }

        // Stats page (67)
        OutOv.HostSlides.Add(TEXT("StatsPage.Contents.LogBook.Scrollbar"), 1);
        if (ActiveSubj == 5 && HD.bKnown && HD.bStatsKnown)
        {
            static const struct { int32 Id; const TCHAR* Path; } kStatRows[] = {
                {2,TEXT("combat.DecapitationValue")},{3,TEXT("combat.GroinshotsValue")},{4,TEXT("combat.EnemiesDisarmedValue")},
                {5,TEXT("combat.ReversalsValue")},{6,TEXT("combat.DamageDealtValue")},{7,TEXT("combat.TotalManaSpentValue")},
                {8,TEXT("combat.DamageTakenValue")},{9,TEXT("combat.DeathsValue")},{11,TEXT("combat.ResurrectionPhialsValue")},
                {13,TEXT("combat.HitsTakenValue")},{14,TEXT("combat.AttacksBlockedValue")},{15,TEXT("combat.FlourishesDoneValue")},
                {16,TEXT("combat.CoopStrikesValue")},
                {109,TEXT("kills.TotalValue")},{110,TEXT("kills.BansheesKilledValue")},{111,TEXT("kills.BalverinesKilledValue")},
                {112,TEXT("kills.BanditsKilledValue")},{113,TEXT("kills.BeetlesKilledValue")},{114,TEXT("kills.TrollsKilledValue")},
                {115,TEXT("kills.ShardsKilledValue")},{116,TEXT("kills.ShadowsKilledValue")},{117,TEXT("kills.HollowmenKilledValue")},
                {118,TEXT("kills.GuardsKilledValue")},{119,TEXT("kills.LucienGuardsKilledValue")},{120,TEXT("kills.LucienSoldiersKilledValue")},
                {121,TEXT("kills.HobbesKilledValue")},{122,TEXT("kills.VillagersKilledValue")},{123,TEXT("kills.HighwayMenKilledValue")},
                {17,TEXT("money.MoneyPropertiesOwnedValue")},{18,TEXT("money.MoneyEarnedValue")},{19,TEXT("money.MoneySpentValue")},
                {20,TEXT("money.MoneyRightNowValue")},{22,TEXT("money.MoneyMadeMageDiceValue")},{23,TEXT("money.MoneyMadeBartendingValue")},
                {24,TEXT("money.MoneyMadeWoodchoppingValue")},{25,TEXT("money.MoneyMadeBlacksmithingValue")},{27,TEXT("money.MoneyMadeKeystoneValue")},
                {28,TEXT("money.MoneyMadeWizardsTowerValue")},{29,TEXT("money.MoneyMadeRealEstateValue")},{30,TEXT("money.MoneyMadeAssasinationsValue")},
                {31,TEXT("money.MoneyMadeBountyHuntsValue")},{32,TEXT("money.MoneyMadeSlaveryValue")},
                {33,TEXT("adventure.TotalRenownValue")},{106,TEXT("adventure.MostTrophyRenownValue")},{35,TEXT("adventure.GoldDonatedToTempleValue")},
                {36,TEXT("adventure.PeopleSacrificedToEvilValue")},{37,TEXT("adventure.AssassinationsCompletedValue")},{38,TEXT("adventure.BountiesCollectedValue")},
                {39,TEXT("adventure.SlavesRescuedValue")},{40,TEXT("adventure.PeoplePutIntoSlaveryValue")},{41,TEXT("adventure.MostGoodPointsValue")},
                {42,TEXT("adventure.MostEvilPointsValue")},{43,TEXT("adventure.MostNobilityPointsValue")},{44,TEXT("adventure.MostCorruptionPointsValue")},
                {45,TEXT("adventure.TotalExpEarnedValue")},{46,TEXT("adventure.TotalStrengthExpEarnedValue")},{47,TEXT("adventure.TotalSkillExpEarnedValue")},
                {48,TEXT("adventure.TotalWillExpEarnedValue")},{49,TEXT("adventure.TotalGenearalExpEarnedValue")},
                {50,TEXT("games.TopScoreWestcliffShootingValue")},{96,TEXT("games.BiggestWinMageDiceValue")},{97,TEXT("games.BiggestWinKeystoneValue")},
                {98,TEXT("games.BiggestWinWizardsTowerValue")},{83,TEXT("games.BestFullCrucibleTimeValue")},
                {54,TEXT("relationships.NumPeopleFallenInLoveWithYouValue")},{55,TEXT("relationships.TimesMarriedValue")},{56,TEXT("relationships.TimesDivorcedValue")},
                {57,TEXT("relationships.TimesWidowedValue")},{58,TEXT("relationships.NumChildrenValue")},{59,TEXT("relationships.MostLoveEarnedValue")},
                {60,TEXT("relationships.MostHumourEarnedValue")},{61,TEXT("relationships.MostFearEarnedValue")},{62,TEXT("relationships.MostHateEarnedValue")},
                {63,TEXT("relationships.TimesMaritalSexValue")},{64,TEXT("relationships.TimesExtraMaritalSexValue")},{65,TEXT("relationships.TimesPaidForSexValue")},
                {66,TEXT("relationships.NumNpcRewardsCollectedValue")},{67,TEXT("relationships.MostCoopExpressionBonusesValue")},
                {69,TEXT("crime.NumCrimesCommitedValue")},{70,TEXT("crime.CrimeFinesLeviedValue")},{71,TEXT("crime.CrimeFinesPaidValue")},
                {72,TEXT("crime.CrimeFinesPaidCommunityServiceValue")},
                {74,TEXT("other.TotalFoodDrinkConsumedValue")},{75,TEXT("other.TotalAlcoholConsumedValue")},{76,TEXT("other.TotalPotionsConsumedValue")},
                {77,TEXT("other.AmountOfTimeDrunkValue")},{78,TEXT("other.TotalVomitsValue")},{79,TEXT("other.TotalDistanceTraveledValue")},
                {80,TEXT("other.NumChickensKickedValue")},{81,TEXT("other.FurthestChickenKickValue")},{0,TEXT("other.ExpressionsValue")},
                {84,TEXT("other.STDsValue")},{1,TEXT("other.TimePlayedValue")}
            };
            for (const auto& SR : kStatRows)
            {
                if (SR.Id >= 0 && SR.Id < 124)
                {
                    OutOv.HostTexts.Add(FString::Printf(TEXT("Stats.%s"), SR.Path), FString::FromInt(HD.Stats[SR.Id]));
                }
            }
        }

        // Dog page (68)
        if (HD.bKnown && HD.bDogKnown)
        {
            if (!HD.DogName.IsEmpty())
            {
                OutOv.HostTexts.Add(TEXT("DogPage.Contents.LogBook.Title"), HD.DogName);
            }
            else if (HD.DogNameKey != 0u && ModHost.IsValid())
            {
                const FString DogLbl = ModHost->ResolveBabelHashRaw(HD.DogNameKey);
                if (!DogLbl.IsEmpty()) OutOv.HostTexts.Add(TEXT("DogPage.Contents.LogBook.Title"), DogLbl);
            }
            OutOv.HostSlides.Add(TEXT("DogPage.Contents.LogBook.Dog.CombatAmount"), FMath::Max(0, HD.DogCombat));
            OutOv.HostSlides.Add(TEXT("DogPage.Contents.LogBook.Dog.SearchingAmount"), FMath::Max(0, HD.DogSearching));
            OutOv.HostTexts.Add(TEXT("Dog.CombatAmount"), FString::FromInt(HD.DogCombat));
            OutOv.HostTexts.Add(TEXT("Dog.SearchingAmount"), FString::FromInt(HD.DogSearching));
            static const TCHAR* kDogStates[8] = {
                TEXT("GUI_SCREEN_LOGBOOK_DOG_STATE_NORMAL"), TEXT("GUI_SCREEN_LOGBOOK_DOG_STATE_HAPPY"),
                TEXT("GUI_SCREEN_LOGBOOK_DOG_STATE_ALERT"), TEXT("GUI_SCREEN_LOGBOOK_DOG_STATE_ANGRY"),
                TEXT("GUI_SCREEN_LOGBOOK_DOG_STATE_HEELING"), TEXT("GUI_SCREEN_LOGBOOK_DOG_STATE_SCARED"),
                TEXT("GUI_SCREEN_LOGBOOK_DOG_STATE_SAD"), TEXT("GUI_SCREEN_LOGBOOK_DOG_STATE_LEADING")
            };
            const int32 StateIdx = (HD.DogState >= 0 && HD.DogState < 8) ? HD.DogState : 0;
            OutOv.HostTexts.Add(TEXT("Dog.CurrentStateAmount"), BabelOr(kDogStates[StateIdx], TEXT("Normal")));
        }

        // Expressions page (61)
        OutOv.HostActive.Add(TEXT("ExpressionsPage.Contents.Description.InlineIcon"), false);
        if (ActiveSubj == 1 && SelectedRawRow)
        {
            FAlbionExpressionDetailsResult ExprDet;
            const bool bGotExpr = ModHost.IsValid() &&
                ModHost->ResolveLogbookExpressionDetails(SelectedRawRow->Id, SelectedRawRow->Name, SelectedRawRow->Label, ExprDet) &&
                ExprDet.bValid;
            OutOv.HostTexts.Add(TEXT("ExpressionsPage.Title"), bGotExpr ? ExprDet.Title : SelectedRawRow->Label);
            OutOv.HostTexts.Add(TEXT("ExpressionsPage.Contents.Description"), bGotExpr ? ExprDet.Description : FString());
            if (bGotExpr && !ExprDet.IconTexPath.IsEmpty())
            {
                OutOv.HostTextures.Add(TEXT("ExpressionsPage.Contents.Icon"), ExprDet.IconTexPath);
            }
            const int32 NumEff = bGotExpr ? FMath::Min(ExprDet.Effects.Num(), 4) : 0;
            OutOv.HostActive.Add(TEXT("ExpressionsPage.Contents.Effects.Stats"), NumEff > 0);
            OutOv.HostActive.Add(TEXT("ExpressionsPage.Contents.Effects.line"), NumEff > 0);
            for (int32 ei = 0; ei < 4; ++ei)
            {
                const bool bOn = (ei < NumEff);
                const FString KPath = FString::Printf(TEXT("ExpressionsPage.Contents.Effects.Effect%d"), ei + 1);
                const FString VPath = FString::Printf(TEXT("ExpressionsPage.Contents.Effects.EffectValue%d"), ei + 1);
                OutOv.HostActive.Add(KPath, bOn);
                OutOv.HostActive.Add(VPath, bOn);
                OutOv.HostTexts.Add(KPath, bOn ? ExprDet.Effects[ei].Key : FString());
                OutOv.HostTexts.Add(VPath, bOn ? ExprDet.Effects[ei].Value : FString());
            }
        }

        // Completed Quests page (62)
        if (ActiveSubj == 2 && SelectedRawRow && Snap.CompletedQuests.Num() > 0 && ModHost.IsValid())
        {
            const int64 QIdx = static_cast<int64>(SelectedRawRow->Id) - 1000LL;
            if (QIdx >= 0 && QIdx < Snap.CompletedQuests.Num())
            {
                struct FOrderedCQ { int32 OrigIdx; int32 Priority; FString Title; FString Body; };
                TArray<FOrderedCQ> Ordered;
                Ordered.Reserve(Snap.CompletedQuests.Num());
                for (int32 qi = 0; qi < Snap.CompletedQuests.Num(); ++qi)
                {
                    const FAlbionCompletedQuest& CQ = Snap.CompletedQuests[qi];
                    FOrderedCQ Item;
                    Item.OrigIdx = qi;
                    Item.Priority = 0;
                    ModHost->ResolveCompletedQuestDetails(CQ.Record, CQ.Money, CQ.Renown, CQ.Conclusion, Item.Title, Item.Body, Item.Priority);
                    Ordered.Add(MoveTemp(Item));
                }
                Ordered.StableSort([](const FOrderedCQ& A, const FOrderedCQ& B) { return A.Priority > B.Priority; });
                if (Ordered.IsValidIndex(static_cast<int32>(QIdx)))
                {
                    const FOrderedCQ& Chosen = Ordered[static_cast<int32>(QIdx)];
                    OutOv.HostTexts.Add(TEXT("CompletedQuestsPage.Contents.Title"), Chosen.Title.IsEmpty() ? SelectedRawRow->Label : Chosen.Title);
                    OutOv.HostTexts.Add(TEXT("CompletedQuestsPage.Contents.Quests.DescriptionValue"), Chosen.Body);
                }
            }
        }

        // Help page (69 — 16 tutorial subjects, key = index + 239, Engine_UiLogbookPage.cs:174-198)
        if (ActiveSubj == 7 && SelectedRawRow)
        {
            static const TCHAR* kHelpSubjects[16] = {
                TEXT("CAMERA"), TEXT("MELEE"), TEXT("BRUTAL"), TEXT("WILL"), TEXT("RANGED"), TEXT("SKILL"),
                TEXT("SAFETY"), TEXT("HOUSE"), TEXT("SHOP"), TEXT("PEOPLE"), TEXT("DOG"), TEXT("MARRIAGE"),
                TEXT("EXPERIENCE"), TEXT("COOP"), TEXT("RENOWN"), TEXT("FOLLOWERS")
            };
            const int64 HIdx = static_cast<int64>(SelectedRawRow->Id) - 239LL;
            if (HIdx >= 0 && HIdx < 16)
            {
                const TCHAR* Subj = kHelpSubjects[HIdx];
                OutOv.HostTexts.Add(TEXT("HelpPage.Contents.Title"),
                    BabelOr(FString::Printf(TEXT("TEXT_TUTORIAL_MENU_%s_NAME"), Subj), *SelectedRawRow->Label));
                OutOv.HostTexts.Add(TEXT("HelpPage.Contents.LogBook.Text"),
                    BabelOr(FString::Printf(TEXT("TEXT_TUTORIAL_MENU_%s_DESC"), Subj), TEXT("")));
            }
            else
            {
                OutOv.HostTexts.Add(TEXT("HelpPage.Contents.Title"), SelectedRawRow->Label);
            }
        }

        OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Browse   %s Open   %s Back   %s/%s Tabs"), *KeyA, *KeyB, *KeyLB, *KeyRB);
        return;
    }

    // ---- 3. World Map / Quests (Screen 23, worldmapscreen.bgf — Engine_UiWorldMapPage.cs + Fable2UiTemplates.cs) ----
    if (Stem.Equals(TEXT("worldmapscreen"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 23u)
    {
        // Stock WideGround spread (Fable2UiTemplates.cs:2168-2172 / Engine_UiOwnedBook.ApplyWideSpread):
        // scaling Layer.Background uniformly by GroundWiden43 (1280/960 = 1.3333) expands WorldMap_Spring_A..A2
        // and Background's +183 origin together. Also bind the original installed Art/GUI/WorldMap/WorldMap_Spring_A/C.tex
        // full-map quadrants (matching B/D in Art/GUI/WorldMap/) instead of the blackened Art/GUI/Frames/ menu-shadow copies.
        OutOv.WideGroundSuffixes.Add(TEXT("Layer.Background"));
        OutOv.HostTextures.Add(TEXT("Layer.Background.WorldMap_Spring_A"),  TEXT("art/gui/worldmap/worldmap_spring_a.tex"));
        OutOv.HostTextures.Add(TEXT("Layer.Background.WorldMap_Spring_C"),  TEXT("art/gui/worldmap/worldmap_spring_c.tex"));
        OutOv.HostTextures.Add(TEXT("Layer.Background.WorldMap_Spring_A2"), TEXT("art/gui/worldmap/worldmap_spring_a.tex"));
        OutOv.HostTextures.Add(TEXT("Layer.Background.WorldMap_Spring_C2"), TEXT("art/gui/worldmap/worldmap_spring_c.tex"));

        const bool bIsFolderRow = !SelectedRawRow || SelectedRawRow->EventType == 301 ||
            (OutOv.MenuRows.IsValidIndex(SelVis) && OutOv.MenuRows[SelVis].bIsFolder);
        const bool bIsRegionRow = !bIsFolderRow && SelectedRawRow->EventType == 41 && SelectedRawRow->Id >= 999u;
        const bool bIsQuestRow  = !bIsFolderRow && SelectedRawRow->EventType == 42;
        const bool bIsJobRow    = !bIsFolderRow && SelectedRawRow->EventType == 43;
        const bool bIsSalesRow  = !bIsFolderRow && SelectedRawRow->EventType == 44;
        const bool bIsFamilyRow = !bIsFolderRow && SelectedRawRow->EventType == 45;
        if (bIsRegionRow)
        {
            const int32 RegionIdx = static_cast<int32>(SelectedRawRow->Id - 999u);
            if (RegionIdx != LastWorldMapRegionRequested)
            {
                LastWorldMapRegionRequested = RegionIdx;
                FAlbionHostBridge::Get().SetWorldMapRegion(static_cast<uint32>(RegionIdx));
            }
        }
        const bool bShowMinimap = bIsRegionRow && (ActiveBookSubPage == 1);
        const int32 ScrollRegion = bIsRegionRow && !bShowMinimap ? static_cast<int32>(SelectedRawRow->Id - 999u) : -1;
        if (WorldMapScrollRegion != ScrollRegion)
        {
            WorldMapScrollRegion = ScrollRegion;
            WorldMapScrollOffset = 0.0f;
        }
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page1"), bIsRegionRow && !bShowMinimap);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page2"), bShowMinimap);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.QuestsPage"), bIsQuestRow);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.JobsPage"), bIsJobRow);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.SalesPage"), bIsSalesRow);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.FamilyPage"), bIsFamilyRow);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.FriendsPage"), false);
        if (bIsRegionRow && Snap.bHasWorldMapRegion && Snap.WorldMapRegion.Index == (SelectedRawRow->Id - 999u))
        {
            const FAlbionWorldMapRegion& WR = Snap.WorldMapRegion;
            const FString RegTitle = BabelOr(WR.Name, *WR.Name);
            OutOv.HostTexts.Add(TEXT("Page1.Contents.PageTitle"), RegTitle);
            OutOv.HostTexts.Add(TEXT("Text.DistanceAmount"), WR.Distance);
            OutOv.HostTexts.Add(TEXT("Text.TraveltimeAmount"), WR.Travel);
            OutOv.HostTexts.Add(TEXT("Text.FineAmount"), WR.Fine);
            OutOv.HostTexts.Add(TEXT("Text.MerchantsList"), WR.Merchants);
            OutOv.HostTexts.Add(TEXT("Text.OwnedAmount"), WR.Owned);
            OutOv.HostTexts.Add(TEXT("Text.ChestAmount"), WR.Chests);
            OutOv.HostTexts.Add(TEXT("Text.DigspotAmount"), WR.Digspots);
            OutOv.HostTexts.Add(TEXT("Text.DivespotsSearchedAmount"), WR.Divespots);
            const bool bMysteryIsland = WR.Name.EndsWith(TEXT("MysteryIsland"), ESearchCase::IgnoreCase);
            OutOv.HostTexts.Add(TEXT("Text.GargoylesDestroyedAmount"), bMysteryIsland ? WR.Gargoyles : FString());
            OutOv.HostTexts.Add(TEXT("Text.GargoylesDestroyed"), bMysteryIsland
                ? BabelOr(TEXT("GUI_SCREEN_WORLD_MAP_REGIONS_INFO_PAGE_GARGOYLES_DESTROYED"), TEXT("Gargoyles Destroyed"))
                : FString());
            OutOv.HostTexts.Add(TEXT("Text.SilverKeysFoundAmount"), WR.SilverKeys);
            OutOv.HostTexts.Add(TEXT("Text.SilverKeysFound"), BabelOr(
                bMysteryIsland ? TEXT("GUI_SCREEN_WORLD_MAP_REGIONS_INFO_PAGE_SILVERBOOKS_FOUND")
                               : TEXT("GUI_SCREEN_WORLD_MAP_REGIONS_INFO_PAGE_SILVERKEYS_FOUND"),
                bMysteryIsland ? TEXT("Silver Books") : TEXT("Silver Keys")));
            OutOv.HostActive.Add(TEXT("Page1.Contents.Text.GargoylesDestroyedAmount"), bMysteryIsland);
            OutOv.HostActive.Add(TEXT("Page1.Contents.Text.GargoylesDestroyed"), bMysteryIsland);
            if (!bShowMinimap)
            {
                const FString TextPath(TEXT("Foreground.Book.Pages.Page1.Contents.Text"));
                OutOv.FlowMeasuredSuffix = TextPath + TEXT(".MerchantsList");
                OutOv.FlowBaseSuffix = TextPath + TEXT(".MerchantListBase");
                OutOv.FlowTailAnchorSuffix = TextPath + TEXT(".GargoylesDestroyedAmount");
                OutOv.FlowTailMovedSuffixes = { TextPath + TEXT(".SilverKeysFoundAmount"), TextPath + TEXT(".SilverKeysFound") };
                for (const TCHAR* Row : { TEXT(".OwnedAmount"), TEXT(".BuildingsOwned"),
                        TEXT(".ChestAmount"), TEXT(".ChestsOpened"), TEXT(".DigspotAmount"), TEXT(".DigspotsDug"),
                        TEXT(".DivespotsSearchedAmount"), TEXT(".DivespotsSearched"), TEXT(".GargoylesDestroyedAmount"),
                        TEXT(".GargoylesDestroyed"), TEXT(".Lines.line10"), TEXT(".Lines.line11"), TEXT(".Lines.line12"),
                        TEXT(".Lines.line13"), TEXT(".Lines.line14") })
                {
                    OutOv.FlowMovedSuffixes.Add(TextPath + Row);
                }
                OutOv.ScrollContentSuffix = TextPath;
                OutOv.ScrollMaskSuffix = TEXT("MaskPage2");
                OutOv.ScrollBottomTextSuffix = TextPath + TEXT(".SilverKeysFound");
                OutOv.ScrollOffset = WorldMapScrollOffset;
            }
            if (WR.Stars >= 0)
            {
                OutOv.HostSlides.Add(TEXT("Page1.Contents.Text.StarRating"), FMath::Clamp(WR.Stars, 0, 5) + 1);
            }
        }
        if (bIsQuestRow && SelectedRawRow)
        {
            OutOv.HostTexts.Add(TEXT("QuestsPage.Contents.PageTitle"), SelectedRawRow->Label);
        }
        OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Browse   %s Select / Track   %s Back   %s/%s Tabs"), *KeyA, *KeyB, *KeyLB, *KeyRB);
        return;
    }

    // ---- 0. Quest Completion (Screen 12, questcompletion.bgf) & Minigame Completed (Screen 11) ----
    if (Stem.Equals(TEXT("questcompletion"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 12u)
    {
        OutOv.bRenderExpandableMenu = false;
        OutOv.bSuppressRawMenuButtons = false;
        PopulateBgfRegistryOverrides(OutOv);
        // Hide Bullet1/Bullet2 if their corresponding EpilogueItem1/2 toggle has not been enabled
        static const uint32 HashItem1 = FAlbionModHost::Fnv1Exact(TEXT("EpilogueItem1"));
        static const uint32 HashItem2 = FAlbionModHost::Fnv1Exact(TEXT("EpilogueItem2"));
        const int32* S1 = OutOv.RegistrySlides.Find(HashItem1);
        const int32* S2 = OutOv.RegistrySlides.Find(HashItem2);
        const FString* T1 = OutOv.RegistryTexts.Find(HashItem1);
        const FString* T2 = OutOv.RegistryTexts.Find(HashItem2);
        const bool bShowItem1 = (S1 && *S1 >= 2) || (T1 && !T1->IsEmpty());
        const bool bShowItem2 = (S2 && *S2 >= 2) || (T2 && !T2->IsEmpty());
        if (!bShowItem1) OutOv.HostActive.Add(TEXT("Bullet1"), false);
        if (!bShowItem2) OutOv.HostActive.Add(TEXT("Bullet2"), false);
        // questcompletion.bgf already renders its own authentic "Done [E]" button on the scroll
        return;
    }
    if (Stem.Equals(TEXT("minigamecompleted"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 11u)
    {
        OutOv.bRenderExpandableMenu = false;
        OutOv.bSuppressRawMenuButtons = false;
        PopulateBgfRegistryOverrides(OutOv);
        return;
    }

    // ---- 4. Items / Weapons (Screen 15, giftgivingscreen.bgf) & Clothing (Screen 16, equipmentscreen.bgf) ----
    if (Stem.Equals(TEXT("giftgivingscreen"), ESearchCase::IgnoreCase) ||
        Stem.Equals(TEXT("equipmentscreen"), ESearchCase::IgnoreCase) ||
        Snap.PauseScreenId == 15u || Snap.PauseScreenId == 16u)
    {
        const bool bIsEquip = Stem.Equals(TEXT("equipmentscreen"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 16u;
        const bool bOnFolder = !SelectedRawRow || SelectedRawRow->EventType == 301 || Snap.PauseFolderDepth == 0;
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page1"), ActiveBookSubPage == 0);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page2"), ActiveBookSubPage == 1);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page1.Contents"), FVector3f::ZeroVector);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page2.Contents"), FVector3f::ZeroVector);
        if (bIsEquip)
        {
            // Keep equipmentscreen.bgf in stock ItemOff layout (slide 4: ring on, parchment opaque, proxy centered)
            // and Footer on Normal (slide 1) (Fable2PageProviders.cs:1185-1304).
            OutOv.HostSlides.Add(TEXT("Page1.Contents.TypeSpecific"), 4);
            OutOv.HostPositions.Add(TEXT("Page1.Contents.TypeSpecific.model_proxy"), FVector3f(30.0f, 30.0f, 350.0f));
            OutOv.HostSlides.Add(TEXT("Page1.Contents.Footer"), 1);
        }
        else
        {
            OutOv.HostSlides.Add(TEXT("Page1.Contents.ModelHider"), 2);
        }

        uint32 DesiredPreviewHash = 0u;
        FVector3f DesiredPreviewRot = FVector3f::ZeroVector;
        if (SelectedRawRow)
        {
            OutOv.HostTexts.Add(TEXT("Contents.ItemName"), SelectedRawRow->Label.IsEmpty() ? SelectedRawRow->Name : SelectedRawRow->Label);
            FAlbionItemDetailsResult ItemDet;
            const bool bHaveDet = !bOnFolder && ModHost.IsValid() &&
                ModHost->ResolveItemDetails(SelectedRawRow->Id, SelectedRawRow->Name, ItemDet) &&
                ItemDet.bValid;
            const int32 Stars = (bHaveDet && ItemDet.Rating >= 1 && ItemDet.Rating <= 5)
                ? ItemDet.Rating
                : ((SelectedRawRow->Rating > 0) ? FMath::Clamp((SelectedRawRow->Rating + 1) / 2, 1, 5) : 0);
            if (Stars >= 1 && Stars <= 5)
            {
                OutOv.HostSlides.Add(TEXT("Contents.StarRating"), Stars);
            }
            if (bHaveDet)
            {
                if (!ItemDet.IconTexPath.IsEmpty())
                {
                    OutOv.HostTextures.Add(TEXT("Contents.ItemImage"), ItemDet.IconTexPath);
                    OutOv.HostTextures.Add(TEXT("TypeSpecific.ItemImage"), ItemDet.IconTexPath);
                }
                if (!ItemDet.PrimaryStat.Key.IsEmpty())
                {
                    OutOv.HostTexts.Add(TEXT("TextElements.Damage"), ItemDet.PrimaryStat.Key);
                    OutOv.HostTexts.Add(TEXT("TextElements.DamageValue"), ItemDet.PrimaryStat.Value);
                }
                if (ItemDet.BasePrice >= 0)
                {
                    OutOv.HostTexts.Add(TEXT("TextElements.ValueValue"), FString::Printf(TEXT("<gold_img>%d"), ItemDet.BasePrice));
                }

                // Populate Page2 stats / augments / description from local globals.gdb (same as shop Page2)
                const int32 NumLines = FMath::Min(ItemDet.StatLines.Num(), 8);
                const int32 NumAugs  = FMath::Min(ItemDet.Augments.Num(), 5);
                const FString StatGrp = TEXT("Page2.Contents.Text.Group");
                const FString AugGrp  = TEXT("Page2.Contents.Text.Group.Group");
                OutOv.HostActive.Add(StatGrp, true);
                OutOv.HostActive.Add(AugGrp, true);
                OutOv.HostActive.Add(StatGrp + TEXT(".Stats"), NumLines > 0);
                OutOv.HostActive.Add(StatGrp + TEXT(".line"), NumLines > 0);
                for (int32 si = 0; si < 8; ++si)
                {
                    const FString KPath = FString::Printf(TEXT("%s.Stat%d"), *StatGrp, si + 1);
                    const FString VPath = FString::Printf(TEXT("%s.StatValue%d"), *StatGrp, si + 1);
                    const bool bOn = (si < NumLines);
                    OutOv.HostActive.Add(KPath, bOn);
                    OutOv.HostActive.Add(VPath, bOn);
                    OutOv.HostTexts.Add(KPath, bOn ? ItemDet.StatLines[si].Key : FString());
                    OutOv.HostTexts.Add(VPath, bOn ? ItemDet.StatLines[si].Value : FString());
                }
                OutOv.HostActive.Add(AugGrp + TEXT(".Augments"), NumAugs > 0);
                OutOv.HostActive.Add(AugGrp + TEXT(".line2"), NumAugs > 0);
                OutOv.HostTexts.Add(AugGrp + TEXT(".Augments"), BabelOr(TEXT("GUI_SCREEN_AUGMENT_AUGMENTS"), TEXT("Augments")));
                for (int32 ai = 0; ai < 5; ++ai)
                {
                    const FString APath = FString::Printf(TEXT("%s.Augment%d"), *AugGrp, ai + 1);
                    const bool bOn = (ai < NumAugs);
                    OutOv.HostActive.Add(APath, bOn);
                    OutOv.HostTexts.Add(APath, bOn ? ItemDet.Augments[ai] : FString());
                }
                OutOv.HostTexts.Add(AugGrp + TEXT(".ItemDescription"), ItemDet.Description);

                if (ActiveBookSubPage == 0 && ItemDet.PreviewMeshHash != 0u)
                {
                    DesiredPreviewHash = ItemDet.PreviewMeshHash;
                    DesiredPreviewRot = ItemDet.PreviewRotation;
                }
            }
        }
        // Prefer guest's live RefiiHostGetUiPreviewObject when it matches this screen
        if (ActiveBookSubPage == 0 && !bOnFolder)
        {
            FAlbionUiPreviewObject GuestPrev;
            if (FAlbionHostBridge::Get().TryGetUiPreviewObject(GuestPrev) &&
                GuestPrev.ScreenId == Snap.PauseScreenId && GuestPrev.ModelHash != 0u)
            {
                DesiredPreviewHash = GuestPrev.ModelHash;
                DesiredPreviewRot = GuestPrev.Rotation;
            }
        }
        if (UpdateItemPreviewStage(DesiredPreviewHash, DesiredPreviewRot, LastOverlayDeltaTime, ActiveBookSubPage == 0 && DesiredPreviewHash != 0u))
        {
            OutOv.PreviewMaterial = ItemPreviewUiMID.Get();
            OutOv.PreviewAnchorSuffix = bIsEquip ? TEXT("Page1.Contents.TypeSpecific") : TEXT("Page1.Contents.ModelHider");
            OutOv.PreviewHalfExtentCanvas = bIsEquip ? 132.0f : 128.0f;
            OutOv.HostActive.Add(TEXT("Contents.ItemImage"), false);
            OutOv.HostActive.Add(TEXT("TypeSpecific.ItemImage"), false);
        }
        OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Browse   [A]/[D] Flip Page   %s Use / Equip   %s Back   %s/%s Tabs"), *KeyA, *KeyB, *KeyLB, *KeyRB);
        return;
    }

    // ---- 5. Abilities (Screen 14, abilitiesscreen.bgf) ----
    if (Stem.Equals(TEXT("abilitiesscreen"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 14u)
    {
        if (Snap.bAbilitiesSpellBladeOpen)
        {
            OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page1"), false);
            OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page2"), false);
            OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page4"), true);
            OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page4"), FVector3f::ZeroVector);
            OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page4.Contents"), FVector3f::ZeroVector);
            OutOv.bMenuHasFocus = false;

            static const TCHAR* kWillNameTags[8] = {
                TEXT("GUI_SCREEN_ABILITIES_WILL_LIGHTNING_NAME_LEVEL_06"),
                TEXT("GUI_SCREEN_ABILITIES_WILL_FIREBALL_NAME_LEVEL_06"),
                TEXT("GUI_SCREEN_ABILITIES_WILL_SLOWTIME_NAME_LEVEL_06"),
                TEXT("GUI_SCREEN_ABILITIES_WILL_SWORDS_NAME_LEVEL_06"),
                TEXT("GUI_SCREEN_ABILITIES_WILL_VORTEX_NAME_LEVEL_06"),
                TEXT("GUI_SCREEN_ABILITIES_WILL_CHAOS_NAME_LEVEL_06"),
                TEXT("GUI_SCREEN_ABILITIES_WILL_FORCE_PUSH_NAME_LEVEL_06"),
                TEXT("GUI_SCREEN_ABILITIES_WILL_DEAD_RISING_NAME_LEVEL_06")
            };
            static const TCHAR* kWillNameFb[8] = {
                TEXT("Shock"), TEXT("Inferno"), TEXT("Time Control"), TEXT("Blades"),
                TEXT("Vortex"), TEXT("Chaos"), TEXT("Force Push"), TEXT("Raise Dead")
            };
            FAlbionBgfSpellAssignInput& SA = OutOv.SpellAssign;
            SA.bActive = true;
            int32 MaxRow = 0;
            for (int32 r = 0; r < 5; ++r)
            {
                SA.Assigned[r] = Snap.SpellAssign.bKnown ? Snap.SpellAssign.Assigned[r] : -1;
                const int32 BladeCnt = Snap.SpellBlade.bKnown ? FMath::Clamp(Snap.SpellBlade.RowCounts[r], 0, 8) : 0;
                if (BladeCnt > 0)
                {
                    SA.OfferedCount[r] = BladeCnt;
                    for (int32 c = 0; c < BladeCnt; ++c) SA.OfferedWills[r][c] = Snap.SpellBlade.RowLists[r][c];
                    MaxRow = r;
                }
                else if (Snap.SpellAssign.bKnown)
                {
                    int32 OutC = 0;
                    for (int32 w = 0; w < 8; ++w)
                    {
                        if (Snap.SpellAssign.Offers(r, w)) SA.OfferedWills[r][OutC++] = w;
                    }
                    SA.OfferedCount[r] = OutC;
                    if (OutC > 0) MaxRow = r;
                }
            }
            SA.MaxAssignableRow = MaxRow;
            SA.ActiveRow = Snap.SpellBlade.bKnown ? FMath::Clamp(Snap.SpellBlade.Row, 0, MaxRow) : 0;
            const int32 RowC = SA.OfferedCount[SA.ActiveRow];
            int32 Cell = Snap.SpellBlade.bKnown ? Snap.SpellBlade.RowCells[SA.ActiveRow] : 0;
            if (!Snap.SpellBlade.bKnown && SA.Assigned[SA.ActiveRow] >= 0)
            {
                for (int32 c = 0; c < RowC; ++c)
                {
                    if (SA.OfferedWills[SA.ActiveRow][c] == SA.Assigned[SA.ActiveRow]) { Cell = c; break; }
                }
            }
            SA.ActiveCell = (RowC > 0) ? FMath::Clamp(Cell, 0, RowC - 1) : 0;
            const int32 NamedWill = (RowC > 0) ? SA.OfferedWills[SA.ActiveRow][SA.ActiveCell] : -1;
            if (NamedWill >= 0 && NamedWill < 8)
            {
                const FString WillName = BabelOr(kWillNameTags[NamedWill], kWillNameFb[NamedWill]);
                const FString BaseTitle = BabelOr(TEXT("GUI_SCREEN_ABILITIES_SPELL_ASSIGNER"), TEXT("Spell Selector"));
                // Place the selected spell name in the Page4 title header so it never collides with
                // Page4's authored "Move left and right..." instruction block below Spell1.
                OutOv.HostTexts.Add(TEXT("Page4.Contents.Title"), FString::Printf(TEXT("%s: %s"), *BaseTitle, *WillName));
            }
            OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Tier   [A]/[D] Assign Spell   %s Copy Down   %s Back"), *KeyA, *KeyB);
            return;
        }

        // Stock category/folder gate (Fable2PageProviders.cs:1365-1372, Engine_UiAbilityPage.cs:913):
        // Category rows (Strength/Skill/Will, EventType 301) and SpellAssigning (EventType 23) hide Page1 & Page2.
        const bool bIsAbilityCategory = !SelectedRawRow ||
            SelectedRawRow->EventType == 301 ||
            SelectedRawRow->EventType == 23 ||
            (OutOv.MenuRows.IsValidIndex(SelVis) && OutOv.MenuRows[SelVis].bIsFolder);

        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page1"), !bIsAbilityCategory && ActiveBookSubPage == 0);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page2"), !bIsAbilityCategory && ActiveBookSubPage == 1);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page4"), false);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page1.Contents"), FVector3f::ZeroVector);
        OutOv.bBlankAuthoredStatsText = true;
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page2.Contents"), FVector3f::ZeroVector);
        OutOv.HostTexts.Add(TEXT("Contents.experienceorbs.General.valueText"), FString::FromInt(static_cast<int32>(Snap.Vitals.ExperienceAvailable[0])));
        OutOv.HostTexts.Add(TEXT("Contents.experienceorbs.Strength.valueText"), FString::FromInt(static_cast<int32>(Snap.Vitals.ExperienceAvailable[1])));
        OutOv.HostTexts.Add(TEXT("Contents.experienceorbs.Skill.valueText"), FString::FromInt(static_cast<int32>(Snap.Vitals.ExperienceAvailable[2])));
        OutOv.HostTexts.Add(TEXT("Contents.experienceorbs.Will.valueText"), FString::FromInt(static_cast<int32>(Snap.Vitals.ExperienceAvailable[3])));

        if (!bIsAbilityCategory && SelectedRawRow)
        {
            const FString FallbackLbl = OutOv.MenuRows.IsValidIndex(SelVis) ? OutOv.MenuRows[SelVis].Label : SelectedRawRow->Label;
            FAlbionAbilityDetailsResult AbDet;
            const bool bGotAb = ModHost.IsValid() &&
                ModHost->ResolveAbilityDetails(
                    SelectedRawRow->Name,
                    FallbackLbl,
                    Snap.Vitals.AbilityLevels,
                    Snap.Vitals.ExperienceAvailable,
                    Snap.HeroDerived.bKnown ? Snap.HeroDerived.SpellDamage : nullptr,
                    AbDet) &&
                AbDet.bValid;

            if (bGotAb)
            {
                OutOv.HostTexts.Add(TEXT("Page1.Contents.AbilityName"), AbDet.Title);
                OutOv.HostTexts.Add(TEXT("Page2.Contents.AbilityName"), AbDet.Title);
                OutOv.HostTexts.Add(TEXT("Page1.Contents.TotalXP"), AbDet.TotalXp);
                OutOv.HostTexts.Add(TEXT("Page1.Contents.Target"), AbDet.Page1Target);
                OutOv.HostTexts.Add(TEXT("Page1.Contents.TargetValue"), AbDet.Page1TargetValue);
                OutOv.HostTexts.Add(TEXT("Page1.Contents.Range"), AbDet.Page1Range);
                OutOv.HostTexts.Add(TEXT("Page1.Contents.RangeValue"), AbDet.Page1RangeValue);
                OutOv.HostTexts.Add(TEXT("Contents.Buttons.Buttons.Learn.Learn"), AbDet.LearnLabel);
                OutOv.HostTexts.Add(TEXT("Contents.Buttons.Buttons.Unlearn.Unlearn"), AbDet.UnlearnLabel);
                OutOv.HostTexts.Add(TEXT("Page2.Contents.Text.Description"), AbDet.Description);
                if (!AbDet.TarotTexPath.IsEmpty())
                {
                    OutOv.HostTextures.Add(TEXT("Contents.tarot.tarot_card_frame"), AbDet.TarotTexPath);
                }

                static const TCHAR* kOrbGroups[4] = {
                    TEXT("Contents.experienceorbs.General"),
                    TEXT("Contents.experienceorbs.Strength"),
                    TEXT("Contents.experienceorbs.Skill"),
                    TEXT("Contents.experienceorbs.Will")
                };
                for (int32 oi = 0; oi < 4; ++oi)
                {
                    OutOv.HostSlides.Add(kOrbGroups[oi], AbDet.OrbSlides[oi]);
                }

                OutOv.HostTexts.Add(TEXT("Text.Stats.targetted.Stats"), AbDet.StatsHeading);
                for (int32 row = 1; row <= 7; ++row)
                {
                    const bool bHas = (row - 1) < AbDet.TargetedStats.Num();
                    OutOv.HostTexts.Add(FString::Printf(TEXT("Stats.targetted.Effect%d"), row), bHas ? AbDet.TargetedStats[row - 1].Key : FString());
                    OutOv.HostTexts.Add(FString::Printf(TEXT("Stats.targetted.EffectValue%d"), row), bHas ? AbDet.TargetedStats[row - 1].Value : FString());
                }
                for (int32 row = 1; row <= 4; ++row)
                {
                    const bool bHas = (row - 1) < AbDet.AreaStats.Num();
                    OutOv.HostTexts.Add(FString::Printf(TEXT("Stats.area.Effect%d"), row), bHas ? AbDet.AreaStats[row - 1].Key : FString());
                    OutOv.HostTexts.Add(FString::Printf(TEXT("Stats.area.EffectValue%d"), row), bHas ? AbDet.AreaStats[row - 1].Value : FString());
                }
            }
            else
            {
                OutOv.HostTexts.Add(TEXT("Page1.Contents.AbilityName"), FallbackLbl);
                OutOv.HostTexts.Add(TEXT("Page2.Contents.AbilityName"), FallbackLbl);
            }
        }
        OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Browse   [A]/[D] Flip Page   %s Open / Learn   [R] Discard   %s Back   %s/%s Tabs"), *KeyA, *KeyB, *KeyLB, *KeyRB);
        return;
    }

    // ---- 6. Shop Screen (Screen 22, shopscreen.bgf — Engine_UiShopFrontPage.cs + Engine_UiItemPage.cs + Fable2PageProviders.cs) ----
    if (Stem.Equals(TEXT("shopscreen"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 22u)
    {
        const bool bOnShopFolder = !SelectedRawRow || SelectedRawRow->EventType == 301 || Snap.PauseFolderDepth == 0;
        OutOv.HostActive.Add(TEXT("Foreground.FrontPage"), bOnShopFolder);
        OutOv.HostOpacities.Add(TEXT("Foreground.PageTextureNear"), bOnShopFolder ? 100.0f : 0.0f);
        // Stock shop book pages (Fable2PageProviders.cs:1324, Engine_UiItemPage.cs:326):
        // Page1 = Summary/Price/Value, Page2 = Stats/Augments/Description (2/2); Page3 is unused/hidden.
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page1"), !bOnShopFolder && ActiveBookSubPage == 0);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page2"), !bOnShopFolder && ActiveBookSubPage == 1);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page3"), false);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page1.Contents"), FVector3f::ZeroVector);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page2.Contents"), FVector3f::ZeroVector);
        OutOv.HostSlides.Add(TEXT("Page1.Contents.ModelHider"), 2);
        OutOv.HostActive.Add(TEXT("TextElements.Info"), false);
        OutOv.HostOpacities.Add(TEXT("TextElements.Info"), 0.0f);
        if (!bOnShopFolder && SelectedRawRow)
        {
            FAlbionHostBridge& ShopBridge = FAlbionHostBridge::Get();
            uint32 PriceTicket = 0u, PriceRecord = 0u;
            int32 AskingPrice = 0;
            bool bHaveAskingPrice = false;
            if (SelectedRawRow->EventType == 30 || SelectedRawRow->EventType == 31)
            {
                ShopBridge.SetShopPrice(SelectedRawRow->Id, SelectedRawRow->EventType == 31);
                if (ShopBridge.TryGetShopPrice(PriceTicket, AskingPrice, PriceRecord) && PriceTicket == SelectedRawRow->Id)
                {
                    bHaveAskingPrice = true;
                }
            }

            FAlbionItemDetailsResult ItemDet;
            const bool bHaveDet = ModHost.IsValid() &&
                ModHost->ResolveItemDetails(bHaveAskingPrice ? PriceRecord : 0u, SelectedRawRow->Name, ItemDet) &&
                ItemDet.bValid;

            const FString CleanRowLabel = SelectedRawRow->Label.IsEmpty() ? SelectedRawRow->Name : SelectedRawRow->Label;
            OutOv.HostTexts.Add(TEXT("Contents.ItemName"), CleanRowLabel);

            // Shop StarRating uses 5 slides (1star..5star) from GDB Rating (1..5), or half of half-star RatingSlide
            const int32 ShopStars = (bHaveDet && ItemDet.Rating >= 1 && ItemDet.Rating <= 5)
                ? ItemDet.Rating
                : ((SelectedRawRow->Rating > 0) ? FMath::Clamp((SelectedRawRow->Rating + 1) / 2, 1, 5) : 0);
            if (ShopStars >= 1 && ShopStars <= 5)
            {
                OutOv.HostSlides.Add(TEXT("Page1.Contents.StarRating"), ShopStars);
                OutOv.HostSlides.Add(TEXT("Page2.Contents.StarRating"), ShopStars);
            }

            if (bHaveAskingPrice)
            {
                OutOv.HostTexts.Add(TEXT("TextElements.PriceValue"), FString::Printf(TEXT("$%d"), AskingPrice));
            }
            if (bHaveDet)
            {
                if (!ItemDet.IconTexPath.IsEmpty())
                {
                    OutOv.HostTextures.Add(TEXT("Contents.ItemImage"), ItemDet.IconTexPath);
                }
                if (!ItemDet.PrimaryStat.Key.IsEmpty())
                {
                    OutOv.HostTexts.Add(TEXT("TextElements.Damage"), ItemDet.PrimaryStat.Key);
                    OutOv.HostTexts.Add(TEXT("TextElements.DamageValue"), ItemDet.PrimaryStat.Value);
                }
                if (ItemDet.BasePrice >= 0)
                {
                    OutOv.HostTexts.Add(TEXT("TextElements.ValueValue"), FString::Printf(TEXT("$%d"), ItemDet.BasePrice));
                }

                // Populate stock Shop Page2 stats grid + augments + description (Engine_UiItemPage.cs:335-396)
                const int32 NumLines = FMath::Min(ItemDet.StatLines.Num(), 8);
                const int32 NumAugs  = FMath::Min(ItemDet.Augments.Num(), 5);
                const FString StatGrp = TEXT("Page2.Contents.Text.Group");
                const FString AugGrp  = TEXT("Page2.Contents.Text.Group.Group");

                OutOv.HostActive.Add(StatGrp, true);
                OutOv.HostActive.Add(AugGrp, true);
                OutOv.HostActive.Add(StatGrp + TEXT(".Stats"), NumLines > 0);
                OutOv.HostActive.Add(StatGrp + TEXT(".line"), NumLines > 0);
                for (int32 si = 0; si < 8; ++si)
                {
                    const FString KPath = FString::Printf(TEXT("%s.Stat%d"), *StatGrp, si + 1);
                    const FString VPath = FString::Printf(TEXT("%s.StatValue%d"), *StatGrp, si + 1);
                    const bool bOn = (si < NumLines);
                    OutOv.HostActive.Add(KPath, bOn);
                    OutOv.HostActive.Add(VPath, bOn);
                    OutOv.HostTexts.Add(KPath, bOn ? ItemDet.StatLines[si].Key : FString());
                    OutOv.HostTexts.Add(VPath, bOn ? ItemDet.StatLines[si].Value : FString());
                }

                OutOv.HostActive.Add(AugGrp + TEXT(".Augments"), NumAugs > 0);
                OutOv.HostActive.Add(AugGrp + TEXT(".line2"), NumAugs > 0);
                OutOv.HostTexts.Add(AugGrp + TEXT(".Augments"),
                    BabelOr(TEXT("GUI_SCREEN_AUGMENT_AUGMENTS"), TEXT("Augments")));
                for (int32 ai = 0; ai < 5; ++ai)
                {
                    const FString APath = FString::Printf(TEXT("%s.Augment%d"), *AugGrp, ai + 1);
                    const bool bOn = (ai < NumAugs);
                    OutOv.HostActive.Add(APath, bOn);
                    OutOv.HostTexts.Add(APath, bOn ? ItemDet.Augments[ai] : FString());
                }

                OutOv.HostTexts.Add(AugGrp + TEXT(".ItemDescription"), ItemDet.Description);

                // Close vertical gap around populated stat/augment rows (Engine_UiItemPage.cs:388-396)
                const float GroupY = (NumLines > 0) ? (static_cast<float>(8 - NumLines) * 30.0f - 144.0f) : 0.0f;
                const float DescY  = ((NumAugs > 0) ? (static_cast<float>(5 - NumAugs) * 30.0f) : 175.0f)
                                   + ((NumLines == 0) ? 144.0f : 0.0f) - 115.0f;
                OutOv.HostPositions.Add(AugGrp, FVector3f(0.0f, GroupY, 0.0f));
                OutOv.HostPositions.Add(AugGrp + TEXT(".ItemDescription"), FVector3f(30.0f, DescY, 0.0f));

                // Live 3D item preview on Shop Page1 whenever the item carries a stock 3D mesh (weapons/clothing/etc.)
                uint32 ShopPreviewHash = ItemDet.PreviewMeshHash;
                FVector3f ShopPreviewRot = ItemDet.PreviewRotation;
                if (ActiveBookSubPage == 0)
                {
                    FAlbionUiPreviewObject GuestPrev;
                    if (ShopBridge.TryGetUiPreviewObject(GuestPrev) &&
                        GuestPrev.ScreenId == 22u && GuestPrev.ModelHash != 0u)
                    {
                        ShopPreviewHash = GuestPrev.ModelHash;
                        ShopPreviewRot = GuestPrev.Rotation;
                    }
                }
                if (UpdateItemPreviewStage(ShopPreviewHash, ShopPreviewRot, LastOverlayDeltaTime, ActiveBookSubPage == 0 && ShopPreviewHash != 0u))
                {
                    OutOv.PreviewMaterial = ItemPreviewUiMID.Get();
                    OutOv.PreviewAnchorSuffix = TEXT("Page1.Contents.ModelHider");
                    OutOv.PreviewHalfExtentCanvas = 128.0f;
                    OutOv.HostActive.Add(TEXT("Contents.ItemImage"), false);
                }
            }
            else
            {
                if (bItemPreviewActive)
                {
                    UpdateItemPreviewStage(0u, FVector3f::ZeroVector, LastOverlayDeltaTime, false);
                }
                // Clean fallback while record resolves: hide unpopulated template rows so "Base Value:" never leaks
                const FString StatGrp = TEXT("Page2.Contents.Text.Group");
                const FString AugGrp  = TEXT("Page2.Contents.Text.Group.Group");
                OutOv.HostActive.Add(StatGrp + TEXT(".Stats"), false);
                OutOv.HostActive.Add(StatGrp + TEXT(".line"), false);
                for (int32 si = 1; si <= 8; ++si)
                {
                    OutOv.HostActive.Add(FString::Printf(TEXT("%s.Stat%d"), *StatGrp, si), false);
                    OutOv.HostActive.Add(FString::Printf(TEXT("%s.StatValue%d"), *StatGrp, si), false);
                }
                OutOv.HostActive.Add(AugGrp + TEXT(".Augments"), false);
                OutOv.HostActive.Add(AugGrp + TEXT(".line2"), false);
                for (int32 ai = 1; ai <= 5; ++ai)
                {
                    OutOv.HostActive.Add(FString::Printf(TEXT("%s.Augment%d"), *AugGrp, ai), false);
                }
            }
        }
        if (bOnShopFolder && bItemPreviewActive)
        {
            UpdateItemPreviewStage(0u, FVector3f::ZeroVector, LastOverlayDeltaTime, false);
        }
        auto ShopLoc = [&](const FString& Key) -> FString
        {
            if (Key.IsEmpty()) return FString();
            const FString Direct = BabelOr(Key, TEXT(""));
            if (!Direct.IsEmpty()) return Direct;
            const FString Pref = BabelOr(TEXT("TEXT_") + Key, TEXT(""));
            return Pref.IsEmpty() ? Key : Pref;
        };
        if (Snap.ShopFront.bKnown)
        {
            const FAlbionShopFrontState& S = Snap.ShopFront;
            const FString P = TEXT("Foreground.FrontPage.Contents.");
            if (S.bTrader)
            {
                OutOv.HostTexts.Add(P + TEXT("ShopName"),
                    ShopLoc(S.bCrier ? TEXT("TEXT_CHARACTER_OCCUPATION_TOWN_CRIER") : TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_TRAVELING_TRADER")));
                OutOv.HostActive.Add(P + TEXT("Group.EconomyDescription"), false);
            }
            else
            {
                OutOv.HostTexts.Add(P + TEXT("ShopName"), ShopLoc(S.NameKey));
                OutOv.HostTexts.Add(P + TEXT("Group.EconomyDescription"), ShopLoc(S.AnecdoteKey));
            }
            OutOv.HostSlides.Add(P + TEXT("StarRating"), FMath::Clamp(2 * FMath::TruncToInt(S.Stars), 0, 10));

            const bool bMarkUp = S.Wealth > 1.0f;
            const float Amt = bMarkUp ? (S.Wealth - 1.0f) * 100.0f : (1.0f - S.Wealth) * 100.0f;
            OutOv.HostTexts.Add(P + TEXT("Group.Wealth.ShopWealthValue"),
                FString::Printf(TEXT("%.1f%% %s"), Amt,
                    *BabelOr(bMarkUp ? TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_MARK_UP") : TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_DISCOUNT"),
                             bMarkUp ? TEXT("Mark Up") : TEXT("Discount"))));
            if (S.bHasKeeperName)
            {
                OutOv.HostTexts.Add(P + TEXT("Group.OwnerKeeper.ShopKeeperValue"), S.KeeperName);
            }
            if (S.bOwner)
            {
                OutOv.HostSlides.Add(P + TEXT("Group.OwnerKeeper"), 2);
                if (!S.TitleKey.IsEmpty()) OutOv.HostTexts.Add(P + TEXT("Group.OwnerKeeper.ShopOwnerValue"), ShopLoc(S.TitleKey));
                OutOv.HostActive.Add(P + TEXT("Group.ShopkeeperOpinions"), false);
                OutOv.HostActive.Add(P + TEXT("Group.SpecialReward"), false);
                OutOv.HostTexts.Add(P + TEXT("Group.ShopOwnerDiscount.ShopOwnersDiscountValue"),
                    FString::Printf(TEXT("%d%%"), FMath::Abs(static_cast<int32>((1.0f - S.OwnerDiscount) * 100.0f))));
            }
            else
            {
                OutOv.HostSlides.Add(P + TEXT("Group.OwnerKeeper"), 1);
                OutOv.HostActive.Add(P + TEXT("Group.ShopOwnerDiscount"), false);
                const FString DiscStr = BabelOr(TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_DISCOUNT"), TEXT("Discount"));
                const FString MkStr   = BabelOr(TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_MARK_UP"), TEXT("Mark Up"));
                OutOv.HostTexts.Add(P + TEXT("Group.ShopkeeperOpinions.LoveValue"),
                    FString::Printf(TEXT("%d%% %s"), FMath::Abs(static_cast<int32>((1.0f - S.Love) * 100.0f)), *DiscStr));
                OutOv.HostTexts.Add(P + TEXT("Group.ShopkeeperOpinions.HateValue"),
                    FString::Printf(TEXT("%d%% %s"), FMath::Abs(static_cast<int32>((1.0f - S.Hate) * 100.0f)), *MkStr));
                OutOv.HostTexts.Add(P + TEXT("Group.ShopkeeperOpinions.FearValue"),
                    FString::Printf(TEXT("%d%% %s"), FMath::Abs(static_cast<int32>((1.0f - S.Fear) * 100.0f)), *DiscStr));
                if (S.Special < 1.0f)
                {
                    OutOv.HostTexts.Add(P + TEXT("Group.SpecialReward.SpecialRewardDiscountValue"),
                        FString::Printf(TEXT("%d%%"), static_cast<int32>((1.0f - S.Special) * 100.0f)));
                }
                else
                {
                    OutOv.HostActive.Add(P + TEXT("Group.SpecialReward"), false);
                }
            }
            const int32 SalePct = static_cast<int32>((1.0f - S.SaleFactor) * -100.0f);
            if (S.bSaleKnown && SalePct != 0)
            {
                OutOv.HostTexts.Add(P + TEXT("Group.SaleShortage.Sale"),
                    BabelOr(SalePct < 0 ? TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_SALE") : TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_SHORTAGE"),
                            SalePct < 0 ? TEXT("Sale") : TEXT("Shortage")));
                OutOv.HostTexts.Add(P + TEXT("Group.SaleShortage.PricesValue"),
                    FString::Printf(TEXT("%s%d%%"), SalePct > 0 ? TEXT("+") : TEXT(""), SalePct));
                FString DaysFmt = BabelOr(S.SaleDays == 1 ? TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_DAY") : TEXT("GUI_SCREEN_SHOP_FRONT_PAGE_DAYS"),
                    S.SaleDays == 1 ? TEXT("%1 day") : TEXT("%1 days"));
                DaysFmt.ReplaceInline(TEXT("%1"), *FString::FromInt(S.SaleDays));
                OutOv.HostTexts.Add(P + TEXT("Group.SaleShortage.TimeRemainingValue"), DaysFmt);
            }
            else
            {
                OutOv.HostActive.Add(P + TEXT("Group.SaleShortage"), false);
            }
        }
        OutOv.FooterPromptText = bOnShopFolder
            ? FString::Printf(TEXT("[W]/[S] Browse   %s Open Category   %s Back"), *KeyA, *KeyB)
            : FString::Printf(TEXT("[W]/[S] Browse   [A]/[D] Flip Page   %s Buy / Sell   %s Back"), *KeyA, *KeyB);
        return;
    }

    // ---- 7. Crime Screen (Screen 21, crimescreen.bgf — Engine_UiCrimePage.cs) ----
    if (Stem.Equals(TEXT("crimescreen"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 21u)
    {
        int32 CrimePage = 1; // 50=PayFine -> Page1, 51=ResistArrest -> Page2, 52=CommunityService -> Page3
        if (SelectedRawRow)
        {
            if (SelectedRawRow->EventType == 51 || SelectedRawRow->Name.Equals(TEXT("ResistArrest"), ESearchCase::IgnoreCase)) CrimePage = 2;
            else if (SelectedRawRow->EventType == 52 || SelectedRawRow->Name.Equals(TEXT("CommunityService"), ESearchCase::IgnoreCase)) CrimePage = 3;
        }
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page1"), CrimePage == 1);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page2"), CrimePage == 2);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page3"), CrimePage == 3);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page1.Contents"), FVector3f::ZeroVector);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page2.Contents"), FVector3f::ZeroVector);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page3.Contents"), FVector3f::ZeroVector);
        if (Snap.CrimeScreen.bKnown)
        {
            FString FineCaption = BabelOr(TEXT("GUI_SCREEN_CRIME_FINE_AMOUNT"), TEXT("Fine: %d"));
            const FString FineStr = FString::FromInt(Snap.CrimeScreen.Fine);
            if (FineCaption.Contains(TEXT("%d"))) FineCaption.ReplaceInline(TEXT("%d"), *FineStr);
            else FineCaption = FString::Printf(TEXT("%s %s"), *FineCaption, *FineStr);

            OutOv.HostTexts.Add(TEXT("Page1.Contents.Text"), FString::Printf(TEXT("%s\n\n%s"), *FineCaption, *Snap.CrimeScreen.Charge));
            OutOv.HostTexts.Add(TEXT("Page2.Contents.Text"), Snap.CrimeScreen.Charge);
            const FString Terms = Snap.CrimeScreen.bCanServe
                ? Snap.CrimeScreen.Service
                : BabelOr(TEXT("TEXT_AI_CRIME_THREE_STRIKES_BROKEN_PAROLE"), TEXT("Community service is not available."));
            OutOv.HostTexts.Add(TEXT("Page3.Contents.Text"), FString::Printf(TEXT("%s\n%s"), *Snap.CrimeScreen.Charge, *Terms));
        }
        OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Select   %s Confirm   %s Back"), *KeyA, *KeyB);
        return;
    }

    // ---- 8. Real Estate Screen (Screen 28, realestatescreen.bgf — Engine_UiRealEstatePage.cs) ----
    if (Stem.Equals(TEXT("realestatescreen"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 28u)
    {
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page1"), ActiveBookSubPage == 0);
        OutOv.HostActive.Add(TEXT("Foreground.Book.Pages.Page2"), ActiveBookSubPage == 1);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page1.Contents"), FVector3f::ZeroVector);
        OutOv.HostPositions.Add(TEXT("Foreground.Book.Pages.Page2.Contents"), FVector3f::ZeroVector);
        if (Snap.RealEstate.bKnown)
        {
            const FAlbionRealEstateState& E = Snap.RealEstate;
            FAlbionRealEstateGdbDetails EstateGdb;
            const bool bHaveGdb = ModHost.IsValid() &&
                ModHost->ResolveRealEstateDetails(E.Record, E.BonusesRecord, E.TitleRecord, EstateGdb);
            if (bHaveGdb)
            {
                if (!EstateGdb.BuildingName.IsEmpty())
                {
                    OutOv.HostTexts.Add(TEXT("Page1.Contents.Title"), EstateGdb.BuildingName);
                    OutOv.HostTexts.Add(TEXT("Page2.Contents.Title"), EstateGdb.BuildingName);
                }
                if (!EstateGdb.Address.IsEmpty())
                {
                    OutOv.HostTexts.Add(TEXT("Page2.Contents.Group.AddressAmount"), EstateGdb.Address);
                }
                if (!EstateGdb.Anecdotes.IsEmpty())
                {
                    const FString Legend = BabelOr(
                        ((E.TypeMask & 1u) != 0u) ? TEXT("GUI_SCREEN_REAL_ESTATE_HOUSE_LEGEND") : TEXT("GUI_SCREEN_REAL_ESTATE_SHOP_LEGEND"),
                        TEXT(""));
                    const FString HistoryText = Legend.IsEmpty()
                        ? EstateGdb.Anecdotes
                        : FString::Printf(TEXT("%s\n\n%s"), *EstateGdb.Anecdotes, *Legend);
                    OutOv.HostTexts.Add(TEXT("Page2.Contents.Group.HistoryAmount"), HistoryText);
                }
            }

            static const TCHAR* kTypeTags[12] = {
                TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_HOME"), TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_DOCK"),
                TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_FARM"), TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_TOWNHALL"),
                TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_WAREHOUSE"), TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_SHOP"),
                TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_BAR"), TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_BORDELLO"),
                TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_UNIQUE"), TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_STALL"),
                TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_HOUSE"), TEXT("GUI_SCREEN_REAL_ESTATE_BUILDING_TYPE_TEMPLE")
            };
            const int32 BType = E.GetBuildingType();
            if (BType >= 0 && BType < 12)
            {
                OutOv.HostTexts.Add(TEXT("Page1.Contents.Type"), BabelOr(kTypeTags[BType], TEXT("Property")));
            }
            OutOv.HostSlides.Add(TEXT("Page1.Contents.star"), FMath::Clamp(E.GetStars(), 0, 5));
            if (E.bHasTenant)
            {
                OutOv.HostTexts.Add(TEXT("Page1.Group.Owner"), BabelOr(TEXT("GUI_SCREEN_REAL_ESTATE_RENTER"), TEXT("Renter")));
                OutOv.HostTexts.Add(TEXT("Page1.Group.OwnerName"),
                    !E.Occupant.IsEmpty() ? E.Occupant : BabelOr(TEXT("GUI_SCREEN_REAL_ESTATE_TENANT_OTHER"), TEXT("Tenant")));
            }
            else if (E.bOwned)
            {
                if (bHaveGdb && !EstateGdb.HeroTitle.IsEmpty())
                {
                    OutOv.HostTexts.Add(TEXT("Page1.Group.OwnerName"), EstateGdb.HeroTitle);
                }
            }
            else
            {
                OutOv.HostTexts.Add(TEXT("Page1.Group.OwnerName"),
                    !E.Occupant.IsEmpty() ? E.Occupant : BabelOr(TEXT("GUI_SCREEN_REAL_ESTATE_OWNER_OTHER"), TEXT("Owner")));
            }
            OutOv.HostTexts.Add(TEXT("Page1.Group.BaseValueAmount"), FString::Printf(TEXT("<gold_img>%d"), E.Value - E.Economy - E.Decoration));
            OutOv.HostTexts.Add(TEXT("Page1.Group.DecorationAmount"), FString::Printf(TEXT("<gold_img>%d"), E.Decoration));
            OutOv.HostTexts.Add(TEXT("Page1.Group.EconomyAmount"), FString::Printf(TEXT("<gold_img>%d"), E.Economy));
            OutOv.HostTexts.Add(TEXT("Page1.Group.SalePriceAmount"), FString::Printf(TEXT("<gold_img>%d"), E.SalePrice));

            for (int32 slot = 1; slot <= 4; ++slot)
            {
                OutOv.HostTexts.Add(FString::Printf(TEXT("Page1.Group.Variable%d"), slot), FString());
                OutOv.HostTexts.Add(FString::Printf(TEXT("Page1.Group.Variable%dAmount"), slot), FString());
            }
            auto SetVarRow = [&](int32 Slot, const TCHAR* Tag, const TCHAR* Fb, int32 Amt)
            {
                OutOv.HostTexts.Add(FString::Printf(TEXT("Page1.Group.Variable%d"), Slot), BabelOr(Tag, Fb));
                OutOv.HostTexts.Add(FString::Printf(TEXT("Page1.Group.Variable%dAmount"), Slot), FString::Printf(TEXT("<gold_img>%d"), Amt));
            };
            if (E.bOwned)
            {
                const bool bAllowSell = bHaveGdb ? EstateGdb.bCanSell : (E.SellingFees != 0);
                if (bAllowSell)
                {
                    SetVarRow(1, TEXT("GUI_SCREEN_REAL_ESTATE_SELLING_FEES"), TEXT("Selling Fees"), E.SellingFees);
                }
                if (E.bHasTenant)
                {
                    SetVarRow(4, TEXT("GUI_RENT"), TEXT("Rent"), E.Income);
                }
                else if (((E.TypeMask & 0xEFEu) != 0u) && E.Income > 0)
                {
                    SetVarRow(4, TEXT("GUI_SCREEN_REAL_ESTATE_PROFIT"), TEXT("Profit"), E.Income);
                }
            }
            else
            {
                SetVarRow(1, TEXT("GUI_SCREEN_REAL_ESTATE_NOT_VACANT"), TEXT("Not Vacant"), E.NotVacant);
                SetVarRow(2, TEXT("GUI_SCREEN_REAL_ESTATE_OWNER_KILLED"), TEXT("Owner Killed"), E.OwnerKilled);
                SetVarRow(3, TEXT("GUI_SCREEN_REAL_ESTATE_HERO_OPINION"), TEXT("Hero Opinion"), E.HeroOpinion);
            }

            // Stock two-level GDB Bonuses list (Engine_UiRealEstatePage.cs:165-173, sub_82917F60)
            if (bLiveQaMode)
            {
                static uint32 LastLoggedEstateRec = 0u;
                static uint32 LastLoggedEstateBonusRec = 0u;
                if (E.Record != LastLoggedEstateRec || E.BonusesRecord != LastLoggedEstateBonusRec)
                {
                    LastLoggedEstateRec = E.Record;
                    LastLoggedEstateBonusRec = E.BonusesRecord;
                    UE_LOG(LogAlbionHost, Display, TEXT("[RealEstate] rec=0x%08X bonusRec=0x%08X titleRec=0x%08X name='%s' bonuses=%d (%s)"),
                        E.Record, E.BonusesRecord, E.TitleRecord, *EstateGdb.BuildingName,
                        EstateGdb.Bonuses.Num(), *FString::Join(EstateGdb.Bonuses, TEXT("; ")));
                }
            }
            if (bHaveGdb && EstateGdb.Bonuses.Num() > 0)
            {
                FString BonusLines;
                for (const FString& B : EstateGdb.Bonuses)
                {
                    BonusLines += FString::Printf(TEXT("- %s\n"), *B);
                }
                OutOv.HostActive.Add(TEXT("Group.Bonuses"), true);
                OutOv.HostActive.Add(TEXT("Group.BonusesList"), true);
                OutOv.HostOpacities.Add(TEXT("Group.Bonuses"), 100.0f);
                OutOv.HostOpacities.Add(TEXT("Group.BonusesList"), 100.0f);
                OutOv.HostTexts.Add(TEXT("Page1.Group.Bonuses"), BabelOr(TEXT("GUI_SCREEN_REAL_ESTATE_BONUSES"), TEXT("Bonuses")));
                OutOv.HostTexts.Add(TEXT("Page1.Group.BonusesList"), BonusLines);
            }
            else
            {
                OutOv.HostActive.Add(TEXT("Group.Bonuses"), false);
                OutOv.HostActive.Add(TEXT("Group.BonusesList"), false);
                OutOv.HostOpacities.Add(TEXT("Group.Bonuses"), 0.0f);
                OutOv.HostOpacities.Add(TEXT("Group.BonusesList"), 0.0f);
            }
        }
        OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Select   [A]/[D] Flip Page   %s Confirm   %s Back"), *KeyA, *KeyB);
        return;
    }

    // ---- 9. Spells Menu (Screen 2, spellsmenu.bgf) ----
    if (Stem.Equals(TEXT("spellsmenu"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 2u)
    {
        OutOv.FooterPromptText = FString::Printf(TEXT("[W]/[S] Select Spell   %s Assign   %s Back"), *KeyA, *KeyB);
        return;
    }

    // ---- 10. Pause Root (Screen 0, pausemainmenu.bgf) & other books ----
    if (Stem.Equals(TEXT("pausemainmenu"), ESearchCase::IgnoreCase) || Snap.PauseScreenId == 0u)
    {
        // Stock flow-measured legend & scroll mask (Fable2UiTemplates.cs:1070-1081, Engine_UiOwnedBook.cs:3484-3537):
        // hang MiniMap.Legend.Fixed directly below MiniMap.Legend.CurrentObjective's measured height and clip under Mask.
        OutOv.FlowMeasuredSuffix = TEXT("MiniMap.Legend.CurrentObjective");
        OutOv.FlowBaseSuffix = TEXT("MiniMap.Legend.Fixed");
        OutOv.FlowMovedSuffixes = { TEXT("MiniMap.Legend.Fixed") };
        OutOv.ScrollContentSuffix = TEXT("MiniMap.Legend");
        OutOv.ScrollMaskSuffix = TEXT("Mask");
        OutOv.bHideUnpairedLegendIcons = true;

        // Apply guest-stated @PauseMap.Key rows and hide rows past the last stated row (Engine_UiPauseMapKey.cs)
        if (PauseMapKeyRowCount > 0)
        {
            for (const TPair<FString, FString>& KV : PauseMapKeyTexts)
            {
                OutOv.HostTexts.Add(KV.Key, KV.Value);
            }
            if (BnkFs.IsValid())
            {
                for (const TPair<FString, uint32>& KV : PauseMapKeyTextures)
                {
                    FString TexPath;
                    if (KV.Value != 0u && BnkFs->ResolveHash(KV.Value, TexPath))
                    {
                        OutOv.HostTextures.Add(KV.Key, TexPath);
                    }
                }
            }
            for (int32 r = 1; r <= 13; ++r)
            {
                const bool bRowActive = (r <= PauseMapKeyRowCount);
                OutOv.HostActive.Add(FString::Printf(TEXT("MiniMap.Legend.Fixed.KeyName%d"), r), bRowActive);
                OutOv.HostActive.Add(FString::Printf(TEXT("MiniMap.Legend.Fixed.KeyImage%d"), r), bRowActive);
            }
        }
    }
    OutOv.FooterPromptText = Snap.bCheatMenuOpen
        ? FString::Printf(TEXT("[W]/[S] Select   %s Confirm   %s Back"), *KeyA, *KeyB)
        : FString::Printf(TEXT("[W]/[S] Select   %s Open   %s/%s Switch Tab   %s Back"),
            *KeyA, *KeyLB, *KeyRB, *KeyStart);
}

void AAlbionWorldActor::BuildLoadingScreenQuads(FAlbionUiSnapshot& Snap, float Aspect)
{
    // Stock Fable II loading screen (sdk GameLoadingScreen.cs): the loading painting (two-piece folded sheet, right strip
    // stored rotated), corner vignettes, the tip panel + badge, the spinner flipbook, the "Loading <level>" banner plate and
    // the localized tip. Every piece is cut from the installed art\gui\loadingscreens / frames textures; nothing is recreated.
    Snap.LoadingQuads.Reset();
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    FAlbionLoadingScreenLayout Layout;
    Bridge.TryGetLoadingScreenLayout(Layout);
    FAlbionLoadingScreenText Txt;
    const bool bHaveTxt = Bridge.TryGetLoadingScreenText(Txt);

    constexpr float CW = 1280.0f;
    constexpr float CH = 720.0f;
    const float Fade = FMath::Clamp(Snap.Loading.Fade, 0.0f, 1.0f);
    const float WinA = FMath::Max(Aspect, 0.25f); // window is WinA x 1 "units"
    const float SContain = FMath::Min(WinA / CW, 1.0f / CH);
    const float SCover = FMath::Max(WinA / CW, 1.0f / CH);
    const FVector2f FracContain(CW * SContain / WinA, CH * SContain);
    const FVector2f FracCover(CW * SCover / WinA, CH * SCover);

    auto LoadTex = [this](const TCHAR* Path) -> UTexture2D*
    {
        bool bCut = false;
        return GetOrLoadTexture(Path, true, bCut);
    };
    int32 Order = 0;
    auto ToNorm = [](const FVector2f& Frac, float X, float Y) -> FVector2f
    {
        return FVector2f(0.5f + (X / CW - 0.5f) * Frac.X, 0.5f + (Y / CH - 0.5f) * Frac.Y);
    };
    auto AddPoly = [&](UTexture2D* Tex, const FVector2f Norm[4], const FVector2f UV[4])
    {
        if (!Tex) return;
        FAlbionBgfDrawQuad Q;
        Q.Texture = Tex;
        Q.VertexCount = 4;
        for (int32 k = 0; k < 4; ++k)
        {
            Q.PolyNorm[k] = Norm[k];
            Q.PolyUV[k] = UV[k];
        }
        Q.Color = FLinearColor(1.0f, 1.0f, 1.0f, Fade);
        Q.DocOrder = Order++;
        Snap.LoadingQuads.Add(MoveTemp(Q));
    };
    // Axis-aligned canvas rectangle (TL,BL,BR,TR) with a UV rectangle given as fractions.
    auto AddRect = [&](UTexture2D* Tex, const FVector2f& Frac, float X, float Y, float W, float H,
                       float U0, float V0, float U1, float V1)
    {
        const FVector2f N[4] = { ToNorm(Frac, X, Y), ToNorm(Frac, X, Y + H), ToNorm(Frac, X + W, Y + H), ToNorm(Frac, X + W, Y) };
        const FVector2f UV[4] = { FVector2f(U0, V0), FVector2f(U0, V1), FVector2f(U1, V1), FVector2f(U1, V0) };
        AddPoly(Tex, N, UV);
    };

    // 1. The painting. Covers the window (cropped, never letterboxed).
    if (UTexture2D* Art = Snap.LoadingArtTexture)
    {
        const float W = static_cast<float>(Art->GetSizeX());
        const float H = static_cast<float>(Art->GetSizeY());
        const bool bSquareSheet = W > 0.0f && H > 0.0f && FMath::Abs(W / H - 1.0f) <= 0.2f;
        if (!Layout.IsSplit() || !bSquareSheet)
        {
            const float Inset = Layout.bNarrow ? 160.0f : 0.0f;
            AddRect(Art, FracCover, Inset, 0.0f, CW - Inset * 2.0f, CH, 0.0f, 0.0f, 1.0f, 1.0f);
        }
        else
        {
            constexpr float MainU = 0.9766f, MainV = 0.7031f, StripU = 0.7031f, StripVMin = 0.7266f, StripVMax = 1.0f;
            AddRect(Art, FracCover, 0.0f, 0.0f, 1000.0f, CH, 0.0f, 0.0f, MainU, MainV);
            // Right strip is stored rotated: screen X samples V, screen Y samples U, U increases upward.
            const FVector2f N[4] = { ToNorm(FracCover, 1000.0f, 0.0f), ToNorm(FracCover, 1000.0f, CH),
                                     ToNorm(FracCover, CW, CH), ToNorm(FracCover, CW, 0.0f) };
            const FVector2f UV[4] = { FVector2f(StripU, StripVMin), FVector2f(0.0f, StripVMin),
                                      FVector2f(0.0f, StripVMax), FVector2f(StripU, StripVMax) };
            AddPoly(Art, N, UV);
        }
    }

    // 2. Window-anchored corner vignettes (256 canvas units at the cover scale).
    if (UTexture2D* Vig = LoadTex(TEXT("art/gui/frames/vignette256")))
    {
        const float VW = 256.0f * SCover / WinA;
        const float VH = 256.0f * SCover;
        for (int32 c = 0; c < 4; ++c)
        {
            const bool bRight = (c & 1) != 0;
            const bool bBottom = (c & 2) != 0;
            const float X0 = bRight ? 1.0f - VW : 0.0f;
            const float Y0 = bBottom ? 1.0f - VH : 0.0f;
            const float U0 = bRight ? 1.0f : 0.0f, U1 = bRight ? 0.0f : 1.0f;
            const float V0 = bBottom ? 1.0f : 0.0f, V1 = bBottom ? 0.0f : 1.0f;
            const FVector2f N[4] = { FVector2f(X0, Y0), FVector2f(X0, Y0 + VH), FVector2f(X0 + VW, Y0 + VH), FVector2f(X0 + VW, Y0) };
            const FVector2f UV[4] = { FVector2f(U0, V0), FVector2f(U0, V1), FVector2f(U1, V1), FVector2f(U1, V0) };
            AddPoly(Vig, N, UV);
        }
    }

    if (!bHaveTxt) return;

    // 3. Furniture stays on screen (contain scale).
    UTexture2D* Framework = LoadTex(TEXT("art/gui/loadingscreens/Loading_Framework_V2"));
    if (Txt.bTipsEnabled && Framework)
    {
        AddRect(Framework, FracContain, 64.0f, 502.0f, 576.0f, 160.0f, 0.0f, 0.01953125f, 0.5625f, 0.01953125f + 0.3125f);
        AddRect(Framework, FracContain, 640.0f, 502.0f, 576.0f, 160.0f, 0.0009765625f, 0.328125f, 0.0009765625f + 0.5634765625f, 0.328125f + 0.3125f);
        AddRect(Framework, FracContain, 223.0f, 510.0f, 144.0f, 144.0f, 0.6171875f, 0.109375f, 0.6171875f + 0.140625f, 0.109375f + 0.28125f);
    }
    if (UTexture2D* Spin = LoadTex(TEXT("art/gui/loadingscreens/Loading_Animation")))
    {
        const float SheetW = static_cast<float>(Spin->GetSizeX());
        const float SheetH = static_cast<float>(Spin->GetSizeY());
        if (SheetW > 0.0f && SheetH > 0.0f)
        {
            const float Cell = 100.0f * (SheetW / 512.0f);
            const int32 Frame = static_cast<int32>(Txt.SpinnerFrame % 25u);
            const float Px = (Frame % 5) * Cell;
            const float Py = (Frame / 5) * Cell;
            AddRect(Spin, FracContain, 245.0f, 532.0f, 100.0f, 100.0f, Px / SheetW, Py / SheetH, (Px + Cell) / SheetW, (Py + Cell) / SheetH);
        }
    }

    if (!FontLibrary.IsLoaded()) return;
    auto ResolveTexFn = [this](const FString& TexPath) -> UTexture2D*
    {
        bool bCut = false;
        return GetOrLoadTexture(TexPath, true, bCut);
    };
    auto EmitText = [&](FAlbionBgfTextParams P, float AnchorX, float AnchorY)
    {
        P.PointSize = 18; // GUI_Normal at authored size
        P.Opacity01 = Fade;
        P.DocOrder = Order + 1000;
        const float M6[6] = { 1.0f, 0.0f, AnchorX - CW * 0.5f, 0.0f, 1.0f, CH * 0.5f - AnchorY };
        TArray<FAlbionBgfDrawQuad> Tmp;
        FontLibrary.EmitTextQuads(P, M6, CW, CH, false, FVector4f::Zero(), ResolveTexFn, Tmp);
        for (FAlbionBgfDrawQuad& Q : Tmp)
        {
            for (int32 k = 0; k < Q.VertexCount; ++k)
            {
                Q.PolyNorm[k] = FVector2f(0.5f + (Q.PolyNorm[k].X - 0.5f) * FracContain.X, 0.5f + (Q.PolyNorm[k].Y - 0.5f) * FracContain.Y);
            }
            Snap.LoadingQuads.Add(MoveTemp(Q));
        }
    };

    // 4. Banner: plate sized around the measured "Loading <level>" text, centred at x 640 (y 60..110).
    if (Txt.bBannerEnabled && !Txt.LevelName.IsEmpty() && Framework)
    {
        const FString Level = ModHost.IsValid() ? ModHost->ResolveLevelDisplayName(Txt.LevelName) : Txt.LevelName;
        FString Format = ModHost.IsValid() ? ModHost->ResolveText(TEXT("GUI_LOADING_SCREEN_LOADING_LEVEL")) : FString();
        if (Format.IsEmpty() || Format.Equals(TEXT("GUI_LOADING_SCREEN_LOADING_LEVEL")))
        {
            Format = TEXT("Loading %1");
        }
        const FString Banner = Format.Contains(TEXT("%1")) ? Format.Replace(TEXT("%1"), *Level) : (Format + TEXT(" ") + Level);

        FAlbionBgfTextParams BP;
        BP.Text = Banner;
        BP.PointSize = 18;
        BP.HorzAlign = 0;
        BP.VertAlign = 1;
        BP.Color = FLinearColor::White;
        float TW = 0.0f, TH = 0.0f; int32 TL = 0;
        FontLibrary.MeasureText(BP, TW, TH, TL);
        const float Left = 640.0f - TW * 0.5f;
        AddRect(Framework, FracContain, Left - 30.0f, 60.0f, TW + 60.0f, 50.0f,
                0.015625f, 0.673828125f, 0.015625f + 0.7578125f, 0.673828125f + 0.1875f);
        EmitText(BP, Left, 85.0f);
    }

    // 5. Tip (black, left aligned at x 358, vertically centred at y 582, wrapped to 690).
    if (Txt.bTipsEnabled)
    {
        FString Tip = Txt.Overlay;
        if (Tip.IsEmpty() && ModHost.IsValid())
        {
            Tip = ModHost->ResolveBabelHashRaw(Txt.TipKey);
        }
        if (!Tip.IsEmpty())
        {
            FAlbionBgfTextParams TP;
            TP.Text = Tip;
            TP.PointSize = 18;
            TP.HorzAlign = 0;
            TP.VertAlign = 1;
            TP.WrapMode = 1;
            TP.BoxWidth = 690.0f;
            TP.Color = FLinearColor::Black;
            EmitText(TP, 358.0f, 582.0f);
        }
    }
}

void AAlbionWorldActor::ApplyFooterHintFade(FAlbionBgfScreenOverrides& Ov, const FString& ScreenKey)
{
    // Stock Gameface books carry their own prompt glyphs (already swapped to live PC keys). The host's extra PC
    // hint strip is only a discoverability aid: show it for a few seconds whenever the screen or its state changes,
    // then fade it out. H (help overlay) pins it.
    if (Ov.FooterPromptText.IsEmpty()) return;
    const double Now = FPlatformTime::Seconds();
    const FString Key = ScreenKey + TEXT("|") + Ov.FooterPromptText;
    if (Key != FooterHintKey)
    {
        FooterHintKey = Key;
        FooterHintShownAt = Now;
    }
    constexpr double HoldSec = 6.0;
    constexpr double FadeSec = 1.5;
    const double Age = Now - FooterHintShownAt;
    Ov.FooterOpacity = bShowHelp ? 1.0f
        : (Age <= HoldSec ? 1.0f : static_cast<float>(FMath::Clamp(1.0 - (Age - HoldSec) / FadeSec, 0.0, 1.0)));
}

void AAlbionWorldActor::HandleBgfMouseWheel(float Delta, FVector2f Pointer)
{
    if (IsTravelDestinationPicker(LastRouterModalScreenId, LastRouterModalId, LastRouterModalMode)) return;
    // Mouse wheel scrolls the stock Gameface lists exactly like W/S: wheel up = previous row, wheel down = next row.
    if (FMath::IsNearlyZero(Delta)) return;
    const int32 Step = (Delta > 0.0f) ? -1 : 1;
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();

    if (!Bridge.IsInGame())
    {
        if (!Bridge.FrontEndGuiIsUp() || VideoPlayer.IsPlaying()) return;
        FAlbionFrontEndState FeState;
        if (!Bridge.TryGetFrontEnd(FeState) || FeState.ScreenKind == 1u) return;
        if (bFrontEndChooseCardOpen)
        {
            FrontEndChooseCardChoice = (Step < 0) ? 1 : 2;
        }
        else if (bFrontEndSaveCardsOpen && CachedSaveCards.Num() > 0)
        {
            const int32 N = CachedSaveCards.Num();
            FrontEndSaveCardCursor = (FrontEndSaveCardCursor + Step + N) % N;
        }
        else
        {
            FrontEndMenuCursor = (FMath::Clamp(FrontEndMenuCursor, 0, 3) + Step + 4) % 4;
        }
        return;
    }

    uint32 PauseScr = 0, PauseMod = 0, PauseMode = 0, PauseTab = 0;
    if (!Bridge.TryGetPauseState(PauseScr, PauseMod, PauseMode, PauseTab) || PauseScr == 31u) return;
    if (bLastOptionsPageOpen || LastDisplayBoxAddr != 0u) return;
    if (bCheatMenuOpen)
    {
        MoveCheatMenuSelection(Step);
        return;
    }
    if (PauseScr == 23u && PauseMode == 1u && WorldMapScrollBounds.Viewport.bIsValid &&
        WorldMapScrollBounds.Viewport.IsInsideOrOn(Pointer))
    {
        constexpr float ScrollUnitsPerNotch = 64.0f;
        WorldMapScrollOffset = FMath::Clamp(
            WorldMapScrollOffset - Delta * ScrollUnitsPerNotch, 0.0f, WorldMapScrollBounds.MaxOffset);
        return;
    }
    if (CachedPauseRows.Num() == 0) return;

    FAlbionMenuBoxState CurBox;
    const bool bHasCurBox = Bridge.TryGetMenuBox(CurBox);
    TArray<FAlbionVisiblePauseRow> VisRows;
    FString DummyBc;
    BuildVisiblePauseRows(LastPauseMenuScreenId, CachedPauseRows, CurBox, bHasCurBox, VisRows, DummyBc);
    if (VisRows.Num() == 0) return;
    int32 SelVis = 0;
    for (int32 vi = 0; vi < VisRows.Num(); ++vi)
    {
        if (VisRows[vi].bIsSelected) { SelVis = vi; break; }
    }
    SelVis = (SelVis + Step + VisRows.Num()) % VisRows.Num();
    HandlePauseRowHovered(VisRows[SelVis].RawRowIndex);
}

void AAlbionWorldActor::HandleBgfHitHovered(const FAlbionBgfHitRect& Hit, float RelX)
{
    if (IsTravelDestinationPicker(LastRouterModalScreenId, LastRouterModalId, LastRouterModalMode)) return;
    switch (Hit.Kind)
    {
        case EAlbionBgfHitKind::MenuRow:
            if (Hit.Index >= 0 || Hit.Index == -1001)
            {
                HandlePauseRowHovered(Hit.Index);
            }
            break;
        case EAlbionBgfHitKind::FrontEndAction:
            if (Hit.Index >= 0)
            {
                FrontEndMenuCursor = Hit.Index;
            }
            break;
        case EAlbionBgfHitKind::SaveCard:
            if (Hit.Extra >= 0)
            {
                FrontEndSaveCardCursor = Hit.Extra;
            }
            break;
        default:
            break;
    }
}

void AAlbionWorldActor::HandleBgfHitClicked(const FAlbionBgfHitRect& Hit, float RelX)
{
    if (IsTravelDestinationPicker(LastRouterModalScreenId, LastRouterModalId, LastRouterModalMode)) return;
    switch (Hit.Kind)
    {
        case EAlbionBgfHitKind::MenuRow:
            if (Hit.Index >= 0 || Hit.Index == -1001)
            {
                HandlePauseRowClicked(Hit.Index);
            }
            break;
        case EAlbionBgfHitKind::PauseTab:
            if (Hit.Index >= 2)
            {
                HandlePauseTabSelect(static_cast<uint32>(Hit.Index));
            }
            break;
        case EAlbionBgfHitKind::PauseBack:
            HandlePauseBack();
            break;
        case EAlbionBgfHitKind::OptionsSlider:
        {
            const int32 PageIdx = Hit.Extra;
            const int32 RowIdx = Hit.Index;
            FAlbionOptionsSliders Sl;
            FAlbionHostBridge::Get().TryGetOptionsSliders(Sl);
            float CurVal = 0.5f;
            FAlbionOptionsPageState Pg;
            if (bExplicitOptionsPageOpen && ActiveOptionsPage == PageIdx &&
                FAlbionHostBridge::Get().TryGetOptionsPage(static_cast<uint32>(PageIdx), Pg) &&
                Pg.Values.IsValidIndex(RowIdx))
            {
                CurVal = Pg.Values[RowIdx];
            }
            else if (PageIdx == 2 && RowIdx == 0) CurVal = Sl.Gamma;
            else if (PageIdx == 3 && RowIdx == 0) CurVal = Sl.Sfx;
            else if (PageIdx == 3 && RowIdx == 1) CurVal = Sl.Music;
            else if (PageIdx == 3 && RowIdx == 2) CurVal = Sl.Speech;

            const float TargetVal = FMath::Clamp(RelX, 0.0f, 1.0f);
            const int32 Steps = FMath::RoundToInt((TargetVal - CurVal) / 0.05f);
            if (Steps != 0)
            {
                HandleOptionsPageAdjust(PageIdx, RowIdx, Steps);
            }
            break;
        }
        case EAlbionBgfHitKind::OptionsRow:
        {
            const int32 Delta = (RelX < 0.5f) ? -1 : +1;
            HandleOptionsPageAdjust(Hit.Extra, Hit.Index, Delta);
            break;
        }
        case EAlbionBgfHitKind::OptionsAction:
            HandleOptionsPageAction(static_cast<uint32>(Hit.Index));
            break;
        case EAlbionBgfHitKind::SaveCard:
            if (!Hit.ActionName.IsEmpty())
            {
                FrontEndSaveCardCursor = FMath::Max(0, Hit.Extra);
                HandleFrontEndAction(Hit.ActionName);
            }
            break;
        case EAlbionBgfHitKind::FrontEndAction:
            if (Hit.ActionName.Equals(TEXT("__QuitHost__"), ESearchCase::IgnoreCase))
            {
                HandleQuitRequested();
            }
            else if (!Hit.ActionName.IsEmpty())
            {
                HandleFrontEndAction(Hit.ActionName);
            }
            break;
        case EAlbionBgfHitKind::ModalAction:
            if (Hit.ActionName.Equals(TEXT("ScreenAction:6"), ESearchCase::IgnoreCase))
            {
                FAlbionHostBridge::Get().ScreenAction(6u);
            }
            else if (Hit.ActionName.Equals(TEXT("BoxAction:36"), ESearchCase::IgnoreCase))
            {
                HandleDisplayBoxAction(36u);
            }
            else if (Hit.Index > 0)
            {
                HandleRouterModalAction(static_cast<uint32>(Hit.Index));
            }
            break;
        default:
            break;
    }
}

void AAlbionWorldActor::PopulateBgfRegistryOverrides(FAlbionBgfScreenOverrides& OutOv) const
{
    FAlbionHostBridge& Bridge = FAlbionHostBridge::Get();
    OutOv.RegistrySlides = RegistrySlideValues;
    OutOv.RegistryImages = RegistryImageValues;
    OutOv.RegistryTexts = RegistryTextValues;

    TArray<TPair<uint32, uint32>> ScriptTexts;
    Bridge.GetHudScriptTexts(ScriptTexts);
    for (const TPair<uint32, uint32>& ST : ScriptTexts)
    {
        if (ST.Value != 0u && ModHost.IsValid())
        {
            const FString Res = ModHost->ResolveBabelHashRaw(ST.Value);
            if (!Res.IsEmpty())
            {
                OutOv.RegistryTexts.Add(ST.Key, Res);
            }
        }
    }

    TArray<TPair<uint32, FString>> HudTexts;
    Bridge.GetHudTexts(HudTexts);
    for (const TPair<uint32, FString>& HT : HudTexts)
    {
        if (!HT.Value.IsEmpty())
        {
            const FString Res = ModHost.IsValid() ? ModHost->ResolveText(HT.Value) : HT.Value;
            OutOv.RegistryTexts.Add(HT.Key, Res);
        }
    }
}

void AAlbionWorldActor::EnsureItemPreviewStage()
{
    if (ItemPreviewCapture && ItemPreviewRT && ItemPreviewMeshComp && ItemPreviewUiMID)
    {
        return;
    }
    if (!ItemPreviewUiMaterial)
    {
        return;
    }

    static const FVector StageOrigin(0.0, 0.0, -50000.0);

    if (!ItemPreviewRT)
    {
        ItemPreviewRT = NewObject<UTextureRenderTarget2D>(this, TEXT("AlbionItemPreviewRT"));
        ItemPreviewRT->RenderTargetFormat = RTF_RGBA16f;
        ItemPreviewRT->bForceLinearGamma = true;
        ItemPreviewRT->ClearColor = FLinearColor(0.0f, 0.0f, 0.0f, 1.0f);
        ItemPreviewRT->InitAutoFormat(384, 384);
        ItemPreviewRT->UpdateResourceImmediate(true);
    }

    if (!ItemPreviewUiMID)
    {
        ItemPreviewUiMID = UMaterialInstanceDynamic::Create(ItemPreviewUiMaterial, this);
        if (ItemPreviewUiMID)
        {
            ItemPreviewUiMID->SetTextureParameterValue(TEXT("PreviewTex"), ItemPreviewRT);
        }
    }

    if (!ItemPreviewMeshComp)
    {
        ItemPreviewMeshComp = NewObject<UStaticMeshComponent>(this, TEXT("AlbionItemPreviewMesh"));
        ItemPreviewMeshComp->SetupAttachment(RootScene);
        ItemPreviewMeshComp->SetMobility(EComponentMobility::Movable);
        ItemPreviewMeshComp->SetCastShadow(false);
        ItemPreviewMeshComp->SetCollisionEnabled(ECollisionEnabled::NoCollision);
        ItemPreviewMeshComp->SetGenerateOverlapEvents(false);
        ItemPreviewMeshComp->SetWorldLocation(StageOrigin);
        ItemPreviewMeshComp->SetVisibility(false, true);
        ItemPreviewMeshComp->RegisterComponent();
    }

    if (!ItemPreviewKeyLight)
    {
        ItemPreviewKeyLight = NewObject<UPointLightComponent>(this, TEXT("AlbionItemPreviewKeyLight"));
        ItemPreviewKeyLight->SetupAttachment(RootScene);
        ItemPreviewKeyLight->SetMobility(EComponentMobility::Movable);
        ItemPreviewKeyLight->SetCastShadows(false);
        ItemPreviewKeyLight->SetIntensityUnits(ELightUnits::Candelas);
        ItemPreviewKeyLight->SetIntensity(26.0f);
        ItemPreviewKeyLight->SetAttenuationRadius(1200.0f);
        ItemPreviewKeyLight->SetLightColor(FLinearColor(1.0f, 0.94f, 0.84f));
        ItemPreviewKeyLight->SetWorldLocation(StageOrigin + FVector(-140.0, 120.0, 130.0));
        ItemPreviewKeyLight->SetVisibility(false);
        ItemPreviewKeyLight->RegisterComponent();
    }

    if (!ItemPreviewRimLight)
    {
        ItemPreviewRimLight = NewObject<UPointLightComponent>(this, TEXT("AlbionItemPreviewRimLight"));
        ItemPreviewRimLight->SetupAttachment(RootScene);
        ItemPreviewRimLight->SetMobility(EComponentMobility::Movable);
        ItemPreviewRimLight->SetCastShadows(false);
        ItemPreviewRimLight->SetIntensityUnits(ELightUnits::Candelas);
        ItemPreviewRimLight->SetIntensity(14.0f);
        ItemPreviewRimLight->SetAttenuationRadius(1200.0f);
        ItemPreviewRimLight->SetLightColor(FLinearColor(0.74f, 0.85f, 1.0f));
        ItemPreviewRimLight->SetWorldLocation(StageOrigin + FVector(120.0, -140.0, 60.0));
        ItemPreviewRimLight->SetVisibility(false);
        ItemPreviewRimLight->RegisterComponent();
    }

    if (!ItemPreviewCapture)
    {
        ItemPreviewCapture = NewObject<USceneCaptureComponent2D>(this, TEXT("AlbionItemPreviewCapture"));
        ItemPreviewCapture->SetupAttachment(RootScene);
        ItemPreviewCapture->SetMobility(EComponentMobility::Movable);
        ItemPreviewCapture->TextureTarget = ItemPreviewRT;
        ItemPreviewCapture->CaptureSource = ESceneCaptureSource::SCS_SceneColorHDR;
        ItemPreviewCapture->PrimitiveRenderMode = ESceneCapturePrimitiveRenderMode::PRM_UseShowOnlyList;
        ItemPreviewCapture->FOVAngle = 30.0f;
        ItemPreviewCapture->bCaptureEveryFrame = false;
        ItemPreviewCapture->bCaptureOnMovement = false;
        ItemPreviewCapture->bAlwaysPersistRenderingState = false;
        ItemPreviewCapture->ShowFlags.SetAtmosphere(false);
        ItemPreviewCapture->ShowFlags.SetFog(false);
        ItemPreviewCapture->ShowFlags.SetSkyLighting(false);
        ItemPreviewCapture->ShowFlags.SetMotionBlur(false);
        ItemPreviewCapture->ShowFlags.SetAntiAliasing(false);
        ItemPreviewCapture->ShowFlags.SetBloom(false);
        ItemPreviewCapture->ShowFlags.SetVolumetricFog(false);
        ItemPreviewCapture->ShowOnlyComponent(ItemPreviewMeshComp);
        ItemPreviewCapture->SetWorldLocation(StageOrigin + FVector(-215.0, 0.0, 0.0));
        ItemPreviewCapture->SetWorldRotation(FRotator(0.0f, 0.0f, 0.0f));
        ItemPreviewCapture->RegisterComponent();
    }
}

bool AAlbionWorldActor::UpdateItemPreviewStage(uint32 PreviewModelHash, const FVector3f& RotOffset, float DeltaTime, bool bShouldShow)
{
    if (!bShouldShow || PreviewModelHash == 0u || !ItemPreviewUiMaterial || !BnkFs.IsValid())
    {
        if (bItemPreviewActive)
        {
            bItemPreviewActive = false;
            ActiveItemPreviewModelHash = 0u;
            if (ItemPreviewMeshComp) ItemPreviewMeshComp->SetVisibility(false, true);
            if (ItemPreviewKeyLight) ItemPreviewKeyLight->SetVisibility(false);
            if (ItemPreviewRimLight) ItemPreviewRimLight->SetVisibility(false);
        }
        return false;
    }

    FString ModelPath;
    if (!BnkFs->ResolveHash(PreviewModelHash, ModelPath) || ModelPath.IsEmpty())
    {
        if (bItemPreviewActive)
        {
            bItemPreviewActive = false;
            ActiveItemPreviewModelHash = 0u;
            if (ItemPreviewMeshComp) ItemPreviewMeshComp->SetVisibility(false, true);
            if (ItemPreviewKeyLight) ItemPreviewKeyLight->SetVisibility(false);
            if (ItemPreviewRimLight) ItemPreviewRimLight->SetVisibility(false);
        }
        return false;
    }

    TSharedPtr<FAlbionDecodedModel> DecModel;
    if (!GetOrDecodeModel(ModelPath, DecModel) || !DecModel.IsValid() || DecModel->Sections.Num() == 0)
    {
        return false;
    }

    const uint64 Sig = (0x9E3779B97F4A7C15ULL ^ static_cast<uint64>(PreviewModelHash));
    TArray<TSharedPtr<FAlbionDecodedModel>> ModelList;
    ModelList.Add(DecModel);
    UStaticMesh* Mesh = GetOrBuildStaticMeshForSig(Sig, ModelList);
    if (!Mesh)
    {
        return false;
    }

    EnsureItemPreviewStage();
    if (!ItemPreviewCapture || !ItemPreviewMeshComp || !ItemPreviewUiMID)
    {
        return false;
    }

    static const FVector StageOrigin(0.0, 0.0, -50000.0);
    const bool bModelChanged = (!bItemPreviewActive || ActiveItemPreviewModelHash != PreviewModelHash);
    if (bModelChanged)
    {
        ActiveItemPreviewModelHash = PreviewModelHash;
        ItemPreviewYawDeg = 52.0f;
        ItemPreviewMeshComp->SetStaticMesh(Mesh);
        ItemPreviewCapture->ClearShowOnlyComponents();
        ItemPreviewCapture->ShowOnlyComponent(ItemPreviewMeshComp);
    }
    else
    {
        ItemPreviewYawDeg = FMath::Fmod(ItemPreviewYawDeg + FMath::Clamp(DeltaTime, 0.0f, 0.1f) * 38.0f, 360.0f);
    }

    const FBox Bounds = Mesh->GetBoundingBox();
    const FVector Extent = Bounds.GetExtent();
    const double MaxDim = FMath::Max(1.0, FMath::Max3(Extent.X, Extent.Y, Extent.Z) * 2.0);
    const double FitScale = FMath::Clamp(116.0 / MaxDim, 0.05, 100.0);

    // Apply artist rotation offset (radians -> degrees) + flattering diagonal hero angle + turntable yaw
    const float PitchDeg = FMath::Clamp(FMath::RadiansToDegrees(RotOffset.X) * 0.25f + 20.0f, -45.0f, 45.0f);
    const float RollDeg  = FMath::Clamp(FMath::RadiansToDegrees(RotOffset.Y) * 0.25f + 22.0f, -45.0f, 45.0f);
    const FQuat SpinRot = FRotator(PitchDeg, ItemPreviewYawDeg, RollDeg).Quaternion();
    const FVector ScaledCenter = Bounds.GetCenter() * FitScale;
    const FVector MeshLoc = StageOrigin - SpinRot.RotateVector(ScaledCenter);

    ItemPreviewMeshComp->SetWorldLocationAndRotation(MeshLoc, SpinRot);
    ItemPreviewMeshComp->SetWorldScale3D(FVector(FitScale));
    if (!bItemPreviewActive)
    {
        ItemPreviewMeshComp->SetVisibility(true, true);
        if (ItemPreviewKeyLight) ItemPreviewKeyLight->SetVisibility(true);
        if (ItemPreviewRimLight) ItemPreviewRimLight->SetVisibility(true);
    }
    bItemPreviewActive = true;

    const double Now = FPlatformTime::Seconds();
    if (bModelChanged || (Now - LastItemPreviewCaptureSec) >= (1.0 / 30.0))
    {
        LastItemPreviewCaptureSec = Now;
        ItemPreviewCapture->CaptureScene();
    }
    return true;
}

void AAlbionWorldActor::PumpTransitionPurge(bool bCovered)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(AlbionTransitionPurge);
    if (IsEngineExitRequested() || !GetWorld() || GetWorld()->bIsTearingDown)
    {
        RegionPhase = ERegionPhase::Stable;
        return;
    }

    if (IsIncrementalPurgePending())
    {
        // Drain destroyed prior-region objects in bounded slices: generous 8ms while black/loading cover is up,
        // strict 1.5ms fallback if any tail slice ever runs on a visible frame.
        const float BudgetSec = bCovered ? 0.008f : 0.0015f;
        const double T0 = FPlatformTime::Seconds();
        IncrementalPurgeGarbage(/*bUseTimeLimit=*/true, BudgetSec);
        const double SliceMs = (FPlatformTime::Seconds() - T0) * 1000.0;
        TransitionIncPurgeTotalMs += SliceMs;
        TransitionIncPurgeMaxSliceMs = FMath::Max(TransitionIncPurgeMaxSliceMs, SliceMs);
        ++TransitionIncPurgeSlices;
        if (!bCovered)
        {
            ++TransitionIncPurgeVisibleSlices;
        }
    }

    if (RegionPhase == ERegionPhase::UploadingCovered)
    {
        // The load frame submits uploads. Count settled frames starting with the next tick.
        RegionPhase = ERegionPhase::SettlingCovered;
        return;
    }

    if (RegionPhase == ERegionPhase::SettlingCovered)
    {
        const double Now = FPlatformTime::Seconds();
        if (TransitionCoverSettledStartAt <= 0.0)
        {
            TransitionCoverSettledStartAt = Now;
        }
        ++TransitionPostLoadCoveredFrames;

        const bool bPurgeDone = !IsIncrementalPurgePending();
        const bool bRenderSettled = (TransitionPostLoadCoveredFrames >= 2);
        const bool bWorldActive = FAlbionHostBridge::Get().WorldIsActive();
        const bool bNearbyReady = !bWorldActive || (TransitionPendingNearbyEntities == 0) || (TransitionPostLoadCoveredFrames >= 12);
        const double SettledAge = Now - TransitionCoverSettledStartAt;

        if ((bPurgeDone && bRenderSettled && bNearbyReady) || SettledAge >= 4.0)
        {
            RegionPhase = ERegionPhase::Stable;
            TransitionCoverAfterLoadMs = (Now - TransitionCoverStartedAt) * 1000.0;
            FAlbionHostBridge::Get().SetWorldBuildPending(false);
            UE_LOG(LogAlbionHost, Display,
                TEXT("[World][Transition] Cover lifted '%s' after %.2f ms (settledFrames=%d pendingNear=%d incPurgePending=%d slices=%d total=%.2f ms maxSlice=%.2f ms visibleSlices=%d)"),
                *TransitionLabel, TransitionCoverAfterLoadMs, TransitionPostLoadCoveredFrames,
                TransitionPendingNearbyEntities, IsIncrementalPurgePending() ? 1 : 0,
                TransitionIncPurgeSlices, TransitionIncPurgeTotalMs, TransitionIncPurgeMaxSliceMs, TransitionIncPurgeVisibleSlices);
        }
    }
}
