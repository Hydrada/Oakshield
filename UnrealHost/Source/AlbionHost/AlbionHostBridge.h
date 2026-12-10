#pragma once

#include "CoreMinimal.h"

DECLARE_LOG_CATEGORY_EXTERN(LogAlbionHost, Log, All);

class FAlbionBnkFileSystem;
class FAlbionModHost;

namespace AlbionXInput
{
    inline constexpr uint32 DpadUp        = 0x0001;
    inline constexpr uint32 DpadDown      = 0x0002;
    inline constexpr uint32 DpadLeft      = 0x0004;
    inline constexpr uint32 DpadRight     = 0x0008;
    inline constexpr uint32 Start         = 0x0010;
    inline constexpr uint32 Back          = 0x0020;
    inline constexpr uint32 LeftThumb     = 0x0040;
    inline constexpr uint32 RightThumb    = 0x0080;
    inline constexpr uint32 LeftShoulder  = 0x0100;
    inline constexpr uint32 RightShoulder = 0x0200;
    inline constexpr uint32 ButtonA       = 0x1000;
    inline constexpr uint32 ButtonB       = 0x2000;
    inline constexpr uint32 ButtonX       = 0x4000;
    inline constexpr uint32 ButtonY       = 0x8000;
}

struct FAlbionIsolationConfig
{
    FString InstallRoot;
    FString GameDirectory;
    FString CommonBinDir;
    FString TitleBinDir;
    FString BridgeDllPath;
    FString GeneratedDllPath;
    FString DefaultXexPath;

    FString IsolatedRoot;
    FString IsolatedConfigPath;
    FString IsolatedSaveRoot;
    FString IsolatedCacheRoot;
    FString IsolatedLogDir;

    bool bDisableRexNet = true;
};

struct FAlbionGuestCamera
{
    FVector Position = FVector::ZeroVector;   // Guest meters (RH Z-up)
    FVector Up = FVector::UpVector;
    FVector Forward = FVector::ForwardVector;
    float HorizontalFovRad = 1.0f;
    bool bFlag = false;

    float GetVerticalFovDegrees() const
    {
        const float VFovRad = 2.0f * FMath::Atan(0.75f * FMath::Tan(HorizontalFovRad * 0.5f));
        return FMath::RadiansToDegrees(VFovRad);
    }
};

struct FAlbionGuestEntity
{
    FVector Position = FVector::ZeroVector;   // Guest meters (RH Z-up)
    FQuat Rotation = FQuat::Identity;         // Guest quat
    uint32 ModelHash = 0;
    uint32 Address = 0;
    uint64 UniqueId = 0;
    uint32 Flags = 0;
    float Alpha = 1.0f;
    float CameraAlpha = 1.0f;
    float Scale = 1.0f;
    uint32 AppearanceFlags = 0;

    bool IsDrawable() const { return (AppearanceFlags & 1u) != 0u && (Alpha * CameraAlpha) > 1e-4f; }

    // The guest's draw test (sub_822112D8): drawable and opacity above 1e-4, except that a PRINCIPAL
    // (hero, co-op players, dog, or anything attached to them) is never hidden by the camera-occlusion fade.
    bool IsDrawnFor(bool bPrincipal) const
    {
        return (AppearanceFlags & 1u) != 0u && ((Alpha * CameraAlpha) > 1e-4f || (bPrincipal && Alpha >= 1e-4f));
    }
};

// One attachment the guest has stated: Child hangs on Parent's dummy (RefiiHostGetAttachments).
struct FAlbionGuestAttachment
{
    uint32 Child = 0;
    uint32 Parent = 0;
    int32 Index = 0;
    uint32 Ticket = 0;
};

struct FAlbionAchievementUnlock
{
    uint32 Id = 0;
    uint32 User = 0;
    uint64 Sequence = 0;
};

struct FAlbionFrontEndState
{
    bool bValid = false;
    uint32 GuiObject = 0;
    uint32 ActiveScreen = 0;
    uint32 ScreenKind = 0; // 0=None, 1=Title, 2=MainMenu
    uint32 State = 0;
    bool bCanPressA = false;
    uint32 Cursor = 0;
    int32 SceneSlide = 0;
    int32 SlideCount = 0;
};

struct FAlbionLevelInfo
{
    FString World;
    FString Level;
    FString Entrance;
    uint32 Key = 0;
};

struct FAlbionLevelChangeInfo
{
    FString World;
    FString Level;
    FString Entrance;
    uint32 State = 0;
    uint32 TravelType = 0;
    bool bFullLoad = false;
};

struct FAlbionLoadingScreenInfo
{
    uint32 Manager = 0;
    uint32 Screen = 0;
    float Fade = 0.0f;
    bool bRequested = false;
    bool bDone = false;
};

struct FAlbionLoadingScreenLayout
{
    bool bFixedArt = false;
    bool bQuitFade = false;
    bool bNarrow = false;
    bool IsSplit() const { return !bFixedArt && !bQuitFade; }
};

struct FAlbionLoadingScreenText
{
    uint32 TipKey = 0;
    int32 TipIndex = 0;
    int32 TipCount = 0;
    uint32 SpinnerFrame = 0;
    bool bTipsEnabled = false;
    bool bBannerEnabled = false;
    FString LevelName;
    FString Overlay;
};

struct FAlbionHeroVitals
{
    uint32 Hero = 0;
    int32 Gold = 0;
    float Health = 0.0f;
    float BaseHealth = 0.0f;
    float MaxHealth = 0.0f;
    bool bInvulnerable = false;
    bool bCantDie = false;
    float Morality = 0.0f;
    float Purity = 0.0f;
    int32 Renown = 0;
    float Strength = 0.0f;
    float Skill = 0.0f;
    float Will = 0.0f;
    float ExperienceAvailable[4] = {}; // General, Strength, Skill, Will
    float ExperienceEarned[4] = {};
    int32 AbilityLevels[15] = {};      // Indexed 1..14
};

struct FAlbionSaveCard
{
    int32 Index = 0;
    FString Description;
    FString FolderName;
};

struct FAlbionShopFrontState
{
    bool bKnown = false;
    bool bTrader = false;
    bool bCrier = false;
    bool bHasKeeperName = false;
    bool bOwner = false;
    bool bSaleKnown = false;
    float Stars = 0.0f;
    float Wealth = 1.0f;
    float OwnerDiscount = 1.0f;
    float Love = 1.0f;
    float Hate = 1.0f;
    float Fear = 1.0f;
    float Special = 1.0f;
    float SaleFactor = 1.0f;
    int32 SaleDays = 0;
    FString NameKey;
    FString AnecdoteKey;
    FString KeeperName;
    FString TitleKey;
};

struct FAlbionCrimeScreenState
{
    bool bKnown = false;
    int32 Fine = 0;
    bool bCanPay = false;
    bool bCanServe = false;
    FString Charge;
    FString Service;
};

struct FAlbionRealEstateState
{
    bool bKnown = false;
    uint32 Record = 0;
    uint32 TypeMask = 0;
    bool bOwned = false;
    bool bHasTenant = false;
    int32 Value = 0;
    int32 Economy = 0;
    int32 Decoration = 0;
    int32 Income = 0;
    int32 SalePrice = 0;
    int32 SellingFees = 0;
    int32 NotVacant = 0;
    int32 OwnerKilled = 0;
    int32 HeroOpinion = 0;
    uint32 BonusesRecord = 0;
    FString Occupant;
    uint32 TitleRecord = 0;

    int32 GetBuildingType() const
    {
        for (int32 Bit = 0; Bit < 12; ++Bit)
        {
            if ((TypeMask & (1u << Bit)) != 0u) return Bit;
        }
        return -1;
    }

    int32 GetStars() const
    {
        if (Value <= 0) return 0;
        if (Value < 5000) return 1;
        if (Value < 12000) return 2;
        if (Value < 26000) return 3;
        if (Value < 55000) return 4;
        return 5;
    }
};

struct FAlbionMenuBoxState
{
    int32 Count = 0;
    int32 Selected = 0;
    bool bOpen = false;
    bool bModal = false;
    uint32 EnabledMask = 0xFFFFFFFFu;
    bool bHasBack = false;
};

struct FAlbionMenuRow
{
    FString Name;
    FString Parent;
    uint32 Id = 0;
    int32 EventType = 0;
    int32 Rating = 0;
    FString Label;
};

struct FAlbionOptionsSliders
{
    bool bValid = false;
    float Gamma = 0.5f;
    float Sfx = 1.0f;
    float Music = 1.0f;
    float Speech = 1.0f;
    int32 Speaker = 0;
};

struct FAlbionGameOptions
{
    bool bKnown = false;
    bool bSubtitles = false;
    bool bTutorialBoxes = false;
    int32 MultiplayerOrbs = 0;
    bool bAutoJoinable = false;
    bool bInvertCamera = false;
    float Breadcrumb = 1.0f;
};

struct FAlbionOptionsPageState
{
    bool bKnown = false;
    int32 Cursor = -1;
    TArray<int32> Indices;
    TArray<float> Values;
};

struct FAlbionGuiNativeCall
{
    FString Name;
    TArray<FString> Args;
    TArray<uint8> ArgKinds;
};

struct FAlbionToldStatement
{
    uint32 Kind = 0;         // 1=GotoSlide, 2=Paused, 3=Attribute, 4=Active, 5=Texture
    uint32 Presentation = 0;
    uint32 RootOrSerial = 0; // root name hash (live) or headless serial
    uint32 OrdinalWord = 0;  // 0x80000000 | id when headless
    uint32 A = 0;
    uint32 B = 0;
};

struct FAlbionToldText
{
    uint32 Presentation = 0;
    uint32 RootOrSerial = 0;
    uint32 OrdinalWord = 0;
    FString Text;
};

struct FAlbionInGameScreens
{
    uint32 ActiveScreenId = 31u;
    TMap<uint32, int32> PresentationToScreenId;
    uint32 PresentationForScreen(int32 ScreenId) const
    {
        for (const TPair<uint32, int32>& KV : PresentationToScreenId)
        {
            if (KV.Value == ScreenId) return KV.Key;
        }
        return 0u;
    }
};

struct FAlbionMapMarker
{
    FString Kind;
    FVector GuestPos = FVector::ZeroVector;
};

struct FAlbionWorldMapRegion
{
    uint32 Count = 0;
    uint32 Index = 0;
    FString Name;
    FString Distance;
    FString Travel;
    FString Fine;
    FString Owned;
    FString Chests;
    FString Digspots;
    FString Divespots;
    FString Gargoyles;
    FString SilverKeys;
    FString Merchants;
    int32 Stars = 0;
    FString LevelName;
    uint32 LevelKey = 0;
    FString Scenario;
};

struct FAlbionHeroDerived
{
    bool bKnown = false;
    float Morality = 0.0f;
    float MoralityMin = -1000.0f;
    float MoralityMax = 1000.0f;
    float Purity = 0.0f;
    float PurityMin = -1000.0f;
    float PurityMax = 1000.0f;
    int32 Renown = 0;
    FString TitleTag;
    float Attractiveness[11] = {};
    float AttractivenessFraction = 0.5f;
    bool bDogKnown = false;
    int32 DogCombat = 0;
    int32 DogSearching = 0;
    int32 DogState = 0;
    FString DogName;
    uint32 DogNameKey = 0;
    bool bStatsKnown = false;
    int32 Stats[124] = {};
    float SpellDamage[6] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };

    static float SpanFrac(float V, float MinV, float MaxV)
    {
        const float Span = MaxV - MinV;
        if (Span <= 1e-4f) return 0.5f;
        return FMath::Clamp((V - MinV) / Span, 0.0f, 1.0f);
    }
    float MoralityFraction() const { return SpanFrac(Morality, MoralityMin, MoralityMax); }
    float PurityFraction() const { return SpanFrac(Purity, PurityMin, PurityMax); }
};

struct FAlbionCompletedQuest
{
    uint32 Record = 0;
    int32 Money = 0;
    int32 Renown = 0;
    FString Conclusion;
};

struct FAlbionSaveState
{
    bool bSignedIn = false;
    int32 Count = -1;
    int32 Limit = 0;
};

struct FAlbionClassicLight
{
    FVector GuestPos = FVector::ZeroVector;
    float Radius = 0.0f;
    FLinearColor Color = FLinearColor::White;
    float Intensity = 0.0f;
    FVector GuestDir = FVector::DownVector;
    int32 Type = 8; // 8=Point, 9=Spot, 10=Directional
    float Range = 0.0f;
    float ConeAngle = 0.0f;
    float RangeScale = 1.0f;
    int32 Flags = 0;
    uint32 Zone = 0;
    int32 Index = 0;
};

struct FAlbionFxMesh
{
    uint32 Descriptor = 0;
    uint32 ModelHash = 0;
    uint32 Flags = 0;
    FVector GuestPos = FVector::ZeroVector;
    FVector Row0 = FVector(1.0, 0.0, 0.0);
    FVector Row1 = FVector(0.0, 1.0, 0.0);
    FVector Row2 = FVector(0.0, 0.0, 1.0);
    FLinearColor Tint = FLinearColor::White;
    float FadeNear = 0.0f;
    float FadeSlope = 0.0f;
    float FadeFar = 0.0f;
    int32 TwinType = 0;
};

struct FAlbionClassicFrame
{
    bool bValid = false;
    bool bHasScene = false;
    bool bHasSky = true;
    bool bHasSunTwin = false;
    FLinearColor AmbientColor = FLinearColor(0.25f, 0.27f, 0.30f, 1.0f);
    FLinearColor LightmapColor = FLinearColor::White;
    FLinearColor DarkeningColor = FLinearColor::White;
    FLinearColor ThemeMainLightColor = FLinearColor::Black;
    FLinearColor SunColor = FLinearColor(1.0f, 0.94f, 0.84f, 1.0f);
    FVector SunDirGuest = FVector(0.3f, 0.4f, -0.8f); // travel direction
    FVector WindDirGuest = FVector::ZeroVector;
    float WindSpeed = 0.0f;
    FLinearColor AtmosphereRayleigh = FLinearColor(0.45f, 0.56f, 0.72f, 1.0f);
    FLinearColor AtmosphereMie = FLinearColor(0.65f, 0.70f, 0.78f, 1.0f);
};

struct FAlbionClassicMist
{
    FVector MinGuest = FVector::ZeroVector;
    FVector MaxGuest = FVector::ZeroVector;
    FLinearColor Color = FLinearColor(0.55f, 0.62f, 0.72f, 1.0f);
    float Density = 0.0f;
    float Weight = 1.0f;
    FVector ExtentsGuest = FVector::ZeroVector;
    FVector OriginGuest = FVector::ZeroVector;
};

struct FAlbionWorldSprite
{
    uint32 Type = 0;
    uint32 TextureHash = 0;
    FLinearColor Color = FLinearColor::White;
    uint32 Entity = 0;
    bool bPersistent = false;
    bool bFade = false;
    bool bPooled = false;
    int32 Slot = -1;
    FVector AnchorGuest = FVector::ZeroVector;
    float Scale = 1.0f;
    float SecondsLeft = 0.0f;
    float Age = 0.0f;
    FString Title;
    FString Opinion;
    uint32 ObjectAddr = 0;
    bool bPlayerTwo = false;
};

struct FAlbionTopBox
{
    bool bPresent = false;
    int32 BodyClass = 0;
    uint32 BodyKey = 0;
    uint32 Second = 0;
    uint32 Third = 0;
    uint32 Fourth = 0;
    uint32 TitleTag = 0;
    FString Literal;
    bool bShowA = false;
    bool bHoldA = false;
    bool bShowY = false;
    bool bHoldY = false;
    int32 Channel = 0;
};

struct FAlbionExpressionMeter
{
    bool bKnown = false;
    bool bUp = false;
    bool bPipRunning = false;
    bool bArmedA = false;
    bool bArmedB = false;
    bool bHitA = false;
    bool bHitB = false;
    bool bLive = false;
    int32 Mode = 0;
    int32 Band = 0;
    float Position = 0.0f; // Guest 0..100 range
    float Speed = 0.0f;
};

struct FAlbionSpellAssignState
{
    bool bKnown = false;
    uint32 Manager = 0;
    int32 Assigned[5] = { -1, -1, -1, -1, -1 };
    uint32 OfferedMask[5] = {};
    int32 ActiveSlot = -1;
    bool bCharging = false;
    bool bCasting = false;

    bool Offers(int32 Slot, int32 Spell) const
    {
        return Slot >= 0 && Slot < 5 && Spell >= 0 && Spell < 8 && ((OfferedMask[Slot] & (1u << Spell)) != 0u);
    }
};

struct FAlbionSpellWheelState
{
    bool bKnown = false;
    uint32 OpenFlags = 0;
    int32 Row = 0;
    int32 SelectedCell = 0;
    int32 RowCounts[5] = {};
    int32 RowCells[5] = {};
    int32 RowLists[5][8] = {};

    int32 GetSpellAt(int32 InRow, int32 InCell) const
    {
        if (InRow < 0 || InRow >= 5) return -1;
        const int32 Count = FMath::Clamp(RowCounts[InRow], 0, 8);
        if (InCell < 0 || InCell >= Count) return -1;
        return RowLists[InRow][InCell];
    }
};

struct FAlbionTargetedQuery
{
    bool bPresent = false;
    uint32 Entity = 0;
    bool bGift = false;
    bool bButton = false;
    int32 SlideSet = 0;
    float Opinion = 0.0f;
};

struct FAlbionAimReticule
{
    bool bActive = false;
    bool bHasWorldAnchor = false;
    FVector AnchorGuest = FVector::ZeroVector;
    FVector2D GuestScreenPx = FVector2D::ZeroVector;
    float Progress = 0.0f;
    FLinearColor Color = FLinearColor(1.0f, 0.92f, 0.65f, 1.0f);
    uint32 Mode = 0;
    int32 Counter = 0;
    uint32 AimObject = 0;
};

struct FAlbionUiPreviewObject
{
    uint32 ScreenId = 0;
    uint32 ModelHash = 0;
    uint32 Entity = 0;
    FVector3f Translation = FVector3f::ZeroVector;
    FVector3f Rotation = FVector3f::ZeroVector;
    float Scale = 0.0f;
    int32 RotationAxis = 0;
};

struct FAlbionGuestPacer
{
    static constexpr double StepsPerSecond = 30.0;
    static constexpr double Period = 1.0 / StepsPerSecond;
    static constexpr double HitchThresholdSeconds = 6.0 * Period;
    static constexpr int32 MaxStepsPerFrame = 4;
    static constexpr uint64 MaxUnconsumedHfSteps = 4ULL;

    double Accumulated = 0.0;

    void Reset() { Accumulated = 0.0; }

    int32 Advance(double DeltaSeconds, uint64 UnconsumedHfSteps, bool& bOutWithheld)
    {
        bOutWithheld = UnconsumedHfSteps >= MaxUnconsumedHfSteps;
        if (!(DeltaSeconds > 0.0) || !FMath::IsFinite(DeltaSeconds))
        {
            return 0;
        }
        if (DeltaSeconds >= HitchThresholdSeconds)
        {
            if (bOutWithheld)
            {
                Accumulated = FMath::Min(Accumulated + Period, Period * 0.999);
                return 0;
            }
            Accumulated = 0.0;
            return 1;
        }
        Accumulated += DeltaSeconds;
        if (bOutWithheld)
        {
            Accumulated = FMath::Min(Accumulated, Period * 0.999);
            return 0;
        }
        if (Accumulated < Period)
        {
            return 0;
        }
        const int32 Steps = static_cast<int32>(Accumulated / Period);
        const int32 AvailableSteps = static_cast<int32>(MaxUnconsumedHfSteps - UnconsumedHfSteps);
        const int32 Limit = FMath::Min(MaxStepsPerFrame, AvailableSteps);
        if (Steps > Limit)
        {
            Accumulated = 0.0;
            return Limit;
        }
        Accumulated -= static_cast<double>(Steps) * Period;
        return Steps;
    }
};

class FAlbionHostBridge
{
public:
    static constexpr int32 ExpectedAbiVersion = 248;
    static constexpr uint32 GuestAudioSampleRate = 48000;
    static constexpr uint32 GuestAudioChannels = 6;
    static constexpr uint32 GuestAudioSamplesPerFrame = 256;
    static constexpr uint32 GuestAudioFloatsPerFrame = GuestAudioSamplesPerFrame * GuestAudioChannels;

    static FAlbionHostBridge& Get();

    static bool BuildIsolationConfig(
        const FString& InstallRootIn,
        const FString& IsolatedRootIn,
        FAlbionIsolationConfig& OutConfig,
        FString& OutError);

    static bool PrepareIsolatedDirectoriesAndConfig(
        const FAlbionIsolationConfig& Config,
        FString& OutError);

    static bool IsPathUnderRoot(const FString& CandidatePath, const FString& RootPath);

    bool LoadLibraries(const FAlbionIsolationConfig& Config, FString& OutError);
    void UnloadLibraries();

    bool IsLoaded() const { return BridgeHandle != nullptr && RawAbiVersion == ExpectedAbiVersion; }
    int32 GetRawAbiVersion() const { return RawAbiVersion; }
    bool HasStartExport() const { return FnStart != nullptr; }
    bool HasInitializeExport() const { return FnInitialize != nullptr; }
    bool HasRuntimeAudioRing() const { return FnPopHostAudioFrames != nullptr && FnSetHostAudioConsumerAttached != nullptr; }
    bool HasBinkDecoder() const { return BinkHandle != nullptr && FnBinkOpen != nullptr; }

    bool ProbeGuestMemory(FString& OutMessage) const;
    bool InitializeGuestIsolated(const FAlbionIsolationConfig& Config, FString& OutMessage, FString& OutVerifiedSaveRoot);
    bool StepGuest();
    bool ShutdownGuest(FString& OutMessage);

    bool IsGuestUp() const;
    bool IsInGame() const;
    bool WorldIsActive() const;
    bool WorldIsReady() const;
    bool FrontEndGuiIsUp() const;
    FString GetHostedStatus() const;
    FString GetSaveRoot() const;
    void FrameMark() const;
    void NoteEngineState(const FString& State) const;
    void SetWorldBuildPending(bool bPending) const;

    // Pacing & clocks
    bool TryGetSimClock(double& OutSeconds, uint32& OutTick) const;
    FString DescribeGuestProgress() const;
    TArray<FString> DescribeGuestThreads() const;
    bool TryGetUnconsumedTimeBaseSteps(uint64& OutUnconsumedSteps, bool& bOutStepInFlight) const;
    void AdvanceTimeBase(uint32 Steps) const;
    void EndTimeBaseReadWindow() const;
    void SetTimeBaseFrozen(bool bFrozen);
    uint32 GetGuestFrame() const;

    // Level & world
    bool TryGetCurrentLevel(FAlbionLevelInfo& OutInfo) const;
    bool TryGetLevelChange(FAlbionLevelChangeInfo& OutInfo) const;
    FString GetActiveScenario() const;
    FString GetStartScenario() const;

    // Camera & entities
    bool TryGetCamera(FAlbionGuestCamera& OutCamera) const;
    bool TryGetCameraPair(FAlbionGuestCamera& OutPrev, FAlbionGuestCamera& OutLive) const;
    uint32 GetEntities(TArray<FAlbionGuestEntity>& OutEntities, uint32& OutUnknown) const;
    /** Every live attachment the guest has stated (child, parent, dummy index, ticket). */
    int32 GetAttachments(TArray<FAlbionGuestAttachment>& OutAttachments) const;
    /** The hero's dog (companion) entity address from the live minimap record, or 0. */
    uint32 GetCompanionDog() const;
    uint32 GetEntityMorphParts(uint32 EntityAddress, TArray<uint32>& OutHashes, uint32& OutBuilt) const;
    void GetEntityHiddenRegions(uint32 EntityAddress, TMap<uint32, TSet<FString>>& OutRegions) const;
    uint32 GetEntityMeshParts(uint32 EntityAddress, TArray<uint32>& OutHashes, uint32& OutTotal) const;
    bool GetEntityBoneNames(uint32 EntityAddress, TArray<FString>& OutNames) const;
    bool GetEntityPose(uint32 EntityAddress, TArray<float>& OutTransforms12, TArray<int32>& OutParents, uint32& OutSpace, bool& bOutTorn) const;
    bool TryGetHeroVitals(FAlbionHeroVitals& OutVitals) const;
    bool TryGetHeroDerived(FAlbionHeroDerived& OutDerived) const;
    uint32 GetCompletedQuests(TArray<FAlbionCompletedQuest>& OutQuests) const;
    uint32 GetEntityGender(uint32 EntityAddress) const;
    bool TryGetTimeOfDay(float& OutFraction, int32& OutDayCount, bool& bOutFrozen, int32& OutMoonPhase) const;

    // Input
    void SetControllerState(
        uint32 UserIndex, bool bConnected, uint32 Buttons,
        uint32 LeftTrigger, uint32 RightTrigger,
        int32 ThumbLx, int32 ThumbLy, int32 ThumbRx, int32 ThumbRy) const;
    void PostMouseLook(float YawDegrees, float PitchDegrees) const;
    void SetMouseLookDevice(bool bMouse) const;
    bool IsRangedMouseAimActive() const;

    // Front end / UI / Loading / Movies
    bool TryGetFrontEnd(FAlbionFrontEndState& OutState) const;
    uint32 PostFrontEndAction(const FString& ActionName) const;
    bool TryGetAchievementUnlocks(uint64 AfterSequence, TArray<FAlbionAchievementUnlock>& OutUnlocks) const;

    // Supported mod command channel (RefiiHostPostModCommand grammar: run_lua, spawn, add_item, query ...)
    bool HasModCommandChannel() const { return FnPostModCommand != nullptr; }
    bool PostModCommand(const FString& Line) const;
    void DrainModEvents(TArray<TPair<int32, FString>>& OutEvents) const;
    void DrainModErrors(TArray<FString>& OutErrors) const;
    void SetModEventMaskAll() const;
    void SetWillLaunchOverride(int32 Spell, int32 MaxTier = 0) const;
    void GetSaveCards(TArray<FAlbionSaveCard>& OutCards, uint32& OutCursor) const;
    bool TryGetShopFront(FAlbionShopFrontState& OutShop) const;
    void SetShopPrice(uint32 Ticket, bool bSell) const;
    bool TryGetShopPrice(uint32& OutTicket, int32& OutPrice, uint32& OutRecord) const;
    int32 GetItemCount(int32 Player, uint32 DefinitionHash) const;
    bool TryGetCrimeScreen(FAlbionCrimeScreenState& OutCrime) const;
    bool TryGetRealEstate(FAlbionRealEstateState& OutEstate) const;
    bool TryGetLoadingScreen(FAlbionLoadingScreenInfo& OutInfo) const;
    FString GetLoadingScreenArtName() const;
    bool TryGetLoadingScreenLayout(FAlbionLoadingScreenLayout& OutLayout) const;
    bool TryGetLoadingScreenText(FAlbionLoadingScreenText& OutText) const;
    bool TryGetInGameScreen(uint32& OutScreenId, uint32& OutCursor) const;
    bool TryGetInGameScreens(FAlbionInGameScreens& OutScreens) const;
    uint32 GetFrontEndPresentation() const;
    uint32 TakeToldStatements(TArray<FAlbionToldStatement>& OutStatements) const;
    uint32 TakeToldTexts(TArray<FAlbionToldText>& OutTexts) const;
    bool TryGetToldHeadlessFile(uint32 Presentation, uint32 Serial, FString& OutFile) const;
    bool TryGetToldHeadlessElement(uint32 Presentation, uint32 Serial, uint32 Id, uint32& OutParentId, uint32& OutNameHash) const;
    bool TryGetPauseState(uint32& OutScreenId, uint32& OutModalId, uint32& OutModalMode, uint32& OutCurrentTab) const;
    uint32 PauseTabsAvailable() const;
    bool PauseTabSelect(uint32 Tab) const;
    bool TryGetMenuBox(FAlbionMenuBoxState& OutBox) const;
    void GetMenuRows(TArray<FAlbionMenuRow>& OutRows, uint64& OutGeneration) const;
    uint32 GetMenuScreenId() const;
    void SetHighlightedRow(uint32 Screen, int32 EventType, int32 Id, const FString& Name, const FString& Label) const;
    void SetListFoldDepth(uint32 Screen, uint32 Depth) const;
    uint32 ScreenAction(uint32 Code) const;
    uint32 MenuEvent(const FString& Name, int32 EventType, uint32 Id) const;
    bool TryGetOptionsSliders(FAlbionOptionsSliders& OutSliders) const;
    bool TryGetGameOptions(FAlbionGameOptions& OutOptions) const;
    bool TryGetOptionsPage(uint32 PageIndex, FAlbionOptionsPageState& OutPage) const;
    bool TryGetSubtitles(bool& bOutEnabled) const;
    uint32 TakeGuiNativeCalls(TArray<FAlbionGuiNativeCall>& OutCalls) const;
    void GetMapMarkers(TArray<FAlbionMapMarker>& OutMarkers) const;
    bool TryGetWorldMapRegion(FAlbionWorldMapRegion& OutRegion) const;
    void SetWorldMapRegion(uint32 RegionIndex) const;
    bool TryGetSaveState(FAlbionSaveState& OutState) const;
    void RefreshSaveState() const;
    uint32 GetClassicLights(TArray<FAlbionClassicLight>& OutLights) const;
    bool TryGetClassicFrame(FAlbionClassicFrame& OutFrame) const;
    uint32 GetClassicMists(TArray<FAlbionClassicMist>& OutMists) const;
    uint32 GetClassicParticlesRaw(TArray<float>& OutBuffer) const;
    uint32 GetFxMeshes(TArray<FAlbionFxMesh>& OutMeshes) const;
    void GetHudTexts(TArray<TPair<uint32, FString>>& OutTexts) const;
    void GetHudScriptTexts(TArray<TPair<uint32, uint32>>& OutTexts) const;
    void GetHudMeters(TArray<TPair<uint32, float>>& OutMeters) const;
    bool TryGetUiPreviewObject(FAlbionUiPreviewObject& OutPreview) const;
    uint32 GuestAddressToTu1(uint32 Addr) const;
    bool TryGetScreenFade(FLinearColor& OutColor, float& OutProgress, bool& bOutLocked) const;
    uint32 GetWorldSprites(TArray<FAlbionWorldSprite>& OutSprites) const;
    bool TryGetTopBox(FAlbionTopBox& OutTopBox) const;
    bool TryGetExpressionMeter(FAlbionExpressionMeter& OutMeter) const;
    bool IsAbilitiesAssignmentOpen() const;
    bool TryGetSpellAssign(FAlbionSpellAssignState& OutState) const;
    bool TryGetSpellWheel(uint32 Player, FAlbionSpellWheelState& OutWheel) const;
    bool TryGetSpellBlade(FAlbionSpellWheelState& OutBlade) const;
    uint32 AssignSpell(int32 Slot, int32 Spell, int32 Player = 1) const;
    bool TryGetDisplayBox(uint32& OutBox, uint32& OutVtable) const;
    bool TryGetTargetedQuery(FAlbionTargetedQuery& OutQuery) const;
    bool TryGetHeroWeapons(uint32& OutMeleeRecord, uint32& OutRangedRecord) const;
    bool TryGetAimReticule(FAlbionAimReticule& OutReticule, uint32 OverrideAimObj = 0u) const;

    FString GetRequestedVideoName(uint32& OutGeneration) const;
    bool GetRequestedVideoBytes(TArray<uint8>& OutBytes, uint32& OutGeneration) const;
    uint32 GetMovieState() const;
    uint32 FinishMovie() const;
    bool TryGetMovieRect(float& OutX0, float& OutY0, float& OutX1, float& OutY1) const;

    // Stage 1 Audio (direct ring from refii_runtime.dll)
    uint32 AudioSampleRate() const;
    uint32 AudioSamplesPerFrame() const;
    void AudioStats(uint32& OutQueued, uint64& OutPushed, uint64& OutPopped, uint64& OutDropped, bool& bOutDriverInstalled) const;
    void SetAudioConsumerAttached(bool bAttached) const;
    uint32 PopAudioFrames(float* OutPlanarBigEndian, uint32 MaxFrames) const;

    // Host asset reader & hash resolver callbacks (must be bound before RefiiHostInitialize)
    void BindAssetFileSystem(TSharedPtr<FAlbionBnkFileSystem> InFs);
    void BindModTextHost(TSharedPtr<FAlbionModHost> InModHost);

    // Bink decoder (refii_binkdecode.dll)
    void* BinkOpen(const uint8* Data, int32 Size, FString& OutError) const;
    void BinkInfo(void* Handle, int32& OutWidth, int32& OutHeight, int32& OutFrames, int32& OutFpsNum, int32& OutFpsDen) const;
    bool BinkNextFrame(void* Handle, uint8* Y, int32 YCap, uint8* U, int32 UCap, uint8* V, int32 VCap, int32 OutDesc[4]) const;
    void BinkClose(void* Handle) const;
    int32 BinkAudioTrackCount(void* Handle) const;
    int32 BinkAudioTrackId(void* Handle, int32 Index) const;
    int32 BinkSelectAudio(void* Handle, const int32* Ids, int32 Count) const;
    int32 BinkAudioRate(void* Handle) const;
    int32 BinkTakeAudio(void* Handle, float* OutInterleavedStereo, int32 MaxFrames) const;

    // Coordinate conversions: Fable II (RH, Z-up, meters) <-> Unreal (LH, Z-up, cm)
    static FVector GuestPosToUnreal(const FVector& GuestMeters)
    {
        return FVector(GuestMeters.X * 100.0, -GuestMeters.Y * 100.0, GuestMeters.Z * 100.0);
    }

    static FVector GuestDirToUnreal(const FVector& GuestDir)
    {
        return FVector(GuestDir.X, -GuestDir.Y, GuestDir.Z);
    }

    static FQuat GuestQuatToUnreal(const FQuat& GuestQuat)
    {
        if (GuestQuat.ContainsNaN())
        {
            return FQuat::Identity;
        }
        const double LenSq = GuestQuat.SizeSquared();
        // Per GameEntities.cs: guest entities occasionally hold uninitialized/non-unit quats;
        // reject anything outside [0.98, 1.02] to Identity instead of normalizing garbage.
        if (LenSq < 0.98 || LenSq > 1.02)
        {
            return FQuat::Identity;
        }
        FQuat Q(-GuestQuat.X, GuestQuat.Y, -GuestQuat.Z, GuestQuat.W);
        Q.Normalize();
        return Q;
    }

private:
    FAlbionHostBridge() = default;
    ~FAlbionHostBridge();

    void ApplyInstalledCulturesAbiWorkaround(const FAlbionIsolationConfig& Config) const;

    void* BridgeHandle = nullptr;
    void* RuntimeHandle = nullptr;
    void* BinkHandle = nullptr;
    int32 RawAbiVersion = -1;
    int32 LastTimeBaseFrozen = -1;
    bool bGuestInitialized = false;
    bool bGuestEverInitialized = false;

    mutable TArray<uint32> EntityScratchWords;
    mutable TArray<uint32> UnknownVtableScratch;

    // Bridge function pointers
    int32 (*FnAbiVersion)() = nullptr;
    int32 (*FnProbeGuestMemory)(char*, size_t) = nullptr;
    int32 (*FnStart)(const char*, const char*, char*, size_t) = nullptr;
    int32 (*FnInitialize)(const char*, const char*, char*, size_t) = nullptr;
    int32 (*FnStep)() = nullptr;
    int32 (*FnShutdown)(char*, size_t) = nullptr;
    int32 (*FnIsGuestUp)() = nullptr;
    int32 (*FnIsRunning)() = nullptr;
    int32 (*FnHostedStatus)(char*, size_t) = nullptr;
    uint32 (*FnGetSaveRoot)(char*, uint32) = nullptr;
    void (*FnSetAppRoot)(const char*) = nullptr;
    void (*FnSetConfigPath)(const char*) = nullptr;
    void (*FnSetLogDirectory)(const char*) = nullptr;
    void (*FnFrameMark)() = nullptr;
    void (*FnNoteEngineState)(const char*) = nullptr;
    void (*FnSetWorldBuildPending)(uint32) = nullptr;
    void (*FnSetAssetReader)(void*) = nullptr;
    void (*FnSetAssetOverrideQuery)(void*) = nullptr;
    void (*FnSetAssetNameResolver)(void*) = nullptr;
    void (*FnSetModTextLookup)(void*) = nullptr;

    uint32 (*FnIsInGame)() = nullptr;
    uint32 (*FnWorldIsActive)() = nullptr;
    uint32 (*FnWorldIsReady)() = nullptr;
    int32 (*FnFrontEndGuiIsUp)() = nullptr;

    uint32 (*FnGetSimClock)(double*, uint32*) = nullptr;
    int32 (*FnSetTimeBaseMode)(int32, uint64*, uint64*, uint64*) = nullptr;
    void (*FnAdvanceTimeBase)(uint32) = nullptr;
    void (*FnSetTimeBaseFrozen)(uint32) = nullptr;
    uint32 (*FnGetGuestFrame)() = nullptr;

    uint32 (*FnGetCurrentLevel)(char*, char*, char*, uint32, uint32*) = nullptr;
    uint32 (*FnGetLevelChange)(char*, char*, char*, uint32, uint32*, uint32*, uint32*) = nullptr;
    int32 (*FnGetActiveScenario)(char*, uint32) = nullptr;
    int32 (*FnGetStartScenario)(char*, uint32) = nullptr;

    int32 (*FnGetCamera)(float*) = nullptr;
    int32 (*FnGetCameraPair)(float*) = nullptr;
    uint32 (*FnGetEntities)(uint32*, uint32, uint32*, uint32*, uint32, uint32*) = nullptr;
    uint32 (*FnGetAttachments)(uint32*, uint32, uint8*) = nullptr;
    uint32 (*FnGetMinimapLive)(uint32*, uint32) = nullptr;
    uint32 (*FnGetEntityMorphParts)(uint32, uint32*, uint32, uint32*) = nullptr;
    uint32 (*FnGetEntityPartHides)(uint32, uint8*, uint32) = nullptr;
    uint32 (*FnGetEntityMeshParts)(uint32, uint32*, uint32, uint32*) = nullptr;
    uint32 (*FnGetEntityPose)(uint32, float*, int32*, uint32, uint32*, uint32*) = nullptr;
    uint32 (*FnGetEntityBoneNames)(uint32, uint8*, uint32, uint32) = nullptr;
    uint32 (*FnGetHeroVitals)(uint32*, uint32, float*, uint32) = nullptr;
    int32 (*FnGetHeroDerived)(uint32*, uint32, float*, uint32, char*, uint32, char*, uint32, int32*, uint32, uint32*, uint32) = nullptr;
    uint32 (*FnGetCompletedQuests)(uint32, uint32*, int32*, int32*, char*, uint32) = nullptr;
    uint32 (*FnGetEntityGender)(uint32) = nullptr;
    uint32 (*FnGetTimeOfDay)(float*, int32*, int32*, int32*) = nullptr;

    void (*FnSetControllerState)(uint32, int32, uint32, uint32, uint32, int32, int32, int32, int32) = nullptr;
    void (*FnPostMouseLook)(float, float) = nullptr;
    void (*FnSetMouseLookDevice)(int32) = nullptr;

    int32 (*FnGetFrontEnd)(uint32*) = nullptr;
    uint32 (*FnPostFrontEndAction)(const char*) = nullptr;
    uint32 (*FnGetAchievementUnlocks)(uint64, uint32*, uint32*, uint64*, uint32) = nullptr;
    void (*FnPostModCommand)(const uint8*, uint32) = nullptr;
    uint32 (*FnDrainModEvents)(uint8*, uint32) = nullptr;
    uint32 (*FnDrainModErrors)(uint8*, uint32) = nullptr;
    void (*FnSetModEventMask)(uint64) = nullptr;
    void (*FnSetModEventMaskHigh)(uint64) = nullptr;
    using FModVerdictCallback = int32 (*)(int32, const uint8*, SIZE_T, uint8*, SIZE_T);
    void (*FnSetModVerdictHandler)(FModVerdictCallback) = nullptr;
    void (*FnSetModVerdictMask)(uint64) = nullptr;
    uint32 (*FnGetSaveCards)(uint32*, uint32*, char*, uint32) = nullptr;
    uint32 (*FnGetSaveCardNames)(char*, uint32) = nullptr;
    uint32 (*FnGetShopFront)(uint32*, uint32, char*, uint32) = nullptr;
    void (*FnSetShopPrice)(uint32, uint32) = nullptr;
    uint32 (*FnGetShopPrice)(uint32*, int32*, uint32*) = nullptr;
    int32 (*FnGetItemCount)(int32, uint32) = nullptr;
    int32 (*FnGetCrimeScreen)(int32*, uint32*, char*, uint32, char*, uint32) = nullptr;
    uint32 (*FnGetRealEstate)(uint32*, uint32, char*, uint32) = nullptr;
    int32 (*FnGetLoadingScreen)(uint32*, uint32*, float*, uint32*, uint32*) = nullptr;
    uint32 (*FnGetLoadingScreenArt)(uint32*, uint32*, char*, uint32) = nullptr;
    int32 (*FnGetLoadingScreenLayout)(uint32*) = nullptr;
    int32 (*FnGetLoadingScreenText)(uint32*, char*, uint32) = nullptr;
    int32 (*FnGetInGameScreen)(uint32*) = nullptr;
    int32 (*FnGetPauseState)(uint32*, uint32*, uint32*, uint32*) = nullptr;
    uint32 (*FnPauseTabsAvailable)() = nullptr;
    int32 (*FnPauseTabSelect)(uint32) = nullptr;
    uint32 (*FnGetMenuBox)(uint32*, uint32*, uint32*) = nullptr;
    uint32 (*FnGetMenuRow)(uint32, char*, uint32, char*, uint32, uint32*, int32*, uint64*, int32*) = nullptr;
    uint32 (*FnGetMenuRowLabel)(uint32, char*, uint32) = nullptr;
    uint32 (*FnGetMenuScreenId)() = nullptr;
    void (*FnSetHighlightedRow)(uint32, int32, int32, const char*, const char*) = nullptr;
    void (*FnSetListFoldDepth)(uint32, uint32) = nullptr;
    int32 (*FnGetOptionsSliders)(float*, float*, float*, float*, uint32*) = nullptr;
    int32 (*FnGetOptions)(uint32*, uint32, float*) = nullptr;
    uint32 (*FnGetOptionsPage)(uint32, int32*, int32*, float*, uint32) = nullptr;
    uint32 (*FnTakeGuiNativeCalls)(uint8*, uint32, uint8*, uint32, uint32) = nullptr;
    uint32 (*FnFrontEndPresentation)() = nullptr;
    uint32 (*FnTakeToldStatements)(uint32*, uint32) = nullptr;
    uint32 (*FnTakeToldTexts)(uint32*, uint32, uint16*, uint32) = nullptr;
    uint32 (*FnToldHeadlessFile)(uint32, uint32, char*, uint32) = nullptr;
    uint32 (*FnToldHeadlessElement)(uint32, uint32, uint32, uint32*, uint32*) = nullptr;
    int32 (*FnGetSubtitles)() = nullptr;
    uint32 (*FnGetMapMarkers)(uint32*, float*, uint32) = nullptr;
    uint32 (*FnGetWorldMapRegion)(
        uint32*, char*, uint32, char*, uint32, char*, uint32, char*, uint32,
        char*, uint32, int32*, char*, uint32, uint32*, char*, uint32) = nullptr;
    void (*FnSetWorldMapRegion)(uint32) = nullptr;
    uint32 (*FnGetSaveState)(uint32*, int32*, uint32*) = nullptr;
    void (*FnRefreshSaveState)() = nullptr;
    uint32 (*FnGetClassicFrame)(float*, uint32) = nullptr;
    uint32 (*FnGetClassicLights)(float*, uint32) = nullptr;
    uint32 (*FnGetClassicMists)(float*, uint32) = nullptr;
    uint32 (*FnGetClassicParticles)(float*, uint32) = nullptr;
    uint32 (*FnGetFxMeshes)(float*, uint32) = nullptr;
    uint32 (*FnGetHudTexts)(uint32*, uint32, char*, uint32) = nullptr;
    uint32 (*FnGetHudScriptTexts)(uint32*, uint32*, uint32) = nullptr;
    uint32 (*FnGetHudMeters)(uint32*, float*, uint32) = nullptr;
    uint32 (*FnGetUiPreviewObject)(uint32*, uint32*, float*, uint32) = nullptr;
    uint32 (*FnGetScreenFade)(float*, float*, uint32*) = nullptr;
    uint32 (*FnGetWorldSprites)(uint32*, uint32, float*, uint32, uint8*, uint32, uint32) = nullptr;
    uint32 (*FnGetTopBoxFront)(uint32*, uint32) = nullptr;
    uint32 (*FnGetTopBoxBody)(uint32*, uint32, uint8*, uint32) = nullptr;
    uint32 (*FnGetExpressionMeter)(float*, uint32) = nullptr;
    int32 (*FnGetAbilitiesMode)() = nullptr;
    int32 (*FnGetSpellAssign)(uint32*) = nullptr;
    int32 (*FnGetSpellWheel)(uint32, uint32*, uint32) = nullptr;
    int32 (*FnGetSpellBlade)(uint32*, uint32) = nullptr;
    uint32 (*FnGetDisplayBox)(uint32*) = nullptr;
    uint32 (*FnGetTargetedQuery)(uint32*, uint32) = nullptr;
    uint32 (*FnGetHeroWeapons)(uint32*, uint32*) = nullptr;
    uint32 (*FnGetMouseLook)(double*, uint32) = nullptr;
    uint32 (*FnPeek)(uint32, uint32*, uint32) = nullptr;
    uint32 (*FnGuestAddress)(uint32) = nullptr;
    uint32 (*FnGuestAddressToTu1)(uint32) = nullptr;

    uint32 (*FnGetRequestedVideoName)(char*, uint32, uint32*) = nullptr;
    int32 (*FnGetRequestedVideo)(uint8*, uint32, uint32*, uint32*) = nullptr;
    uint32 (*FnMovieState)() = nullptr;
    uint32 (*FnFinishMovie)() = nullptr;
    int32 (*FnGetMovieRect)(float*, float*, float*, float*) = nullptr;

    uint32 (*FnAudioSampleRate)() = nullptr;
    uint32 (*FnAudioSamplesPerFrame)() = nullptr;
    void (*FnAudioStats)(uint32*, uint64*, uint64*, uint64*, int32*) = nullptr;

    // refii_runtime.dll Stage-1 audio ring & runtime bridge
    void (*FnSetHostAudioConsumerAttached)(bool) = nullptr;
    uint32 (*FnPopHostAudioFrames)(float*, uint32) = nullptr;
    void* (*FnRexRuntimeInstance)() = nullptr;

    // refii_binkdecode.dll
    void* (*FnBinkOpen)(const uint8*, int32, char*, int32) = nullptr;
    void (*FnBinkInfo)(void*, int32*, int32*, int32*, int32*, int32*) = nullptr;
    int32 (*FnBinkNextFrame)(void*, uint8*, int32, uint8*, int32, uint8*, int32, int32*) = nullptr;
    void (*FnBinkClose)(void*) = nullptr;
    int32 (*FnBinkAudioTrackCount)(void*) = nullptr;
    int32 (*FnBinkAudioTrackInfo)(void*, int32, int32*, int32*, int32*) = nullptr;
    int32 (*FnBinkSelectAudio)(void*, const int32*, int32) = nullptr;
    int32 (*FnBinkAudioRate)(void*) = nullptr;
    int32 (*FnBinkTakeAudio)(void*, float*, int32) = nullptr;
};
