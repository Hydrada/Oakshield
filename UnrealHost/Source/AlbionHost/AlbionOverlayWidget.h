#pragma once

#include "CoreMinimal.h"
#include "AlbionBgfPresentation.h"
#include "AlbionHostBridge.h"
#include "Styling/SlateBrush.h"
#include "Widgets/SCompoundWidget.h"

class UTexture2D;
class SScrollBox;
class SConstraintCanvas;

struct FAlbionProjectedWorldMarker
{
    float NormX = 0.5f;
    float NormY = 0.5f;
    FString Title;
    FString Opinion;
    FLinearColor Color = FLinearColor::White;
    float Scale = 1.0f;
    bool bPooled = false;
    uint32 Type = 0;
    UTexture2D* IconTexture = nullptr;
    // Stock hold-to-fill prompt (FillWorldIcon / HoldMeter): 0..1 while a hold prompt is lit, -1 otherwise.
    float HoldProgress = -1.0f;
};

struct FAlbionVisiblePauseRow
{
    int32 RawRowIndex = -1;
    FString Label;
    bool bIsFolder = false;
    bool bIsSelected = false;
    bool bIsEnabled = true;
};

struct FAlbionUiSnapshot
{
    bool bGuestUp = false;
    bool bBnkMounted = false;
    bool bFrontEndUp = false;
    bool bInGame = false;
    bool bLoadingScreen = false;
    bool bPlayingVideo = false;
    bool bPauseMenuOpen = false;
    bool bHasCheatMenu = false;
    bool bCheatMenuOpen = false;
    bool bShowHelp = false;
    bool bShowTelemetry = false;

    FAlbionFrontEndState FrontEnd;
    FAlbionHeroVitals Vitals;
    FAlbionHeroDerived HeroDerived;
    TArray<FAlbionCompletedQuest> CompletedQuests;
    FAlbionLoadingScreenInfo Loading;
    TArray<FAlbionSaveCard> SaveCards;
    TArray<FString> HudTextLines;

    // Pause subscreen live guest state
    uint32 PauseTab = 0;
    uint32 PauseScreenId = 0;
    uint32 PauseModalId = 0;
    uint32 PauseModalMode = 1;
    FString RouterModalBody;
    bool bBgfModalActive = false;
    uint32 PauseTabsMask = 0xFFFFu;
    uint32 MenuScreenId = 0;
    bool bHasMenuBox = false;
    FAlbionMenuBoxState MenuBox;
    TArray<FAlbionMenuRow> MenuRows;
    TArray<FAlbionVisiblePauseRow> VisiblePauseRows;
    FString PauseBreadcrumb;
    int32 PauseFolderDepth = 0;
    FString CheatMenuTitle;
    FString ModNoticeText;
    FString ModNoticeActiveHud;
    bool bCanTriggerSave = false;
    FString SaveStatusText;
    FAlbionOptionsSliders OptionsSliders;
    FAlbionGameOptions GameOptions;
    FAlbionOptionsPageState OptionsPage;
    int32 ActiveOptionsPage = -1; // 0=Game, 1=Controls, 2=Video, 3=Audio
    bool bOptionsPageOpen = false;
    bool bHasSubtitles = false;
    bool bSubtitlesEnabled = false;
    FAlbionSaveState SaveState;
    bool bHasWorldMapRegion = false;
    FAlbionWorldMapRegion WorldMapRegion;
    TArray<FAlbionMapMarker> MapMarkers;
    FAlbionShopFrontState ShopFront;
    FAlbionCrimeScreenState CrimeScreen;
    FAlbionRealEstateState RealEstate;
    bool bAbilitiesSpellBladeOpen = false;
    FAlbionSpellAssignState SpellAssign;
    FAlbionSpellWheelState SpellBlade;

    FString LevelName;
    FString ScenarioName;
    FString LoadingArtName;
    UTexture2D* LoadingArtTexture = nullptr;
    FString VideoName;
    FString VerifiedSaveRoot;
    FString StatusMessage;

    // Runtime-driven HUD/UI parity channels (ScreenFade, TopBox, WorldSprites, Reticule, ExpressionMeter, SpellWheel, DisplayBox)
    bool bScreenFadeCovering = false;
    FLinearColor ScreenFadeColor = FLinearColor::Transparent;
    bool bTopBoxPresent = false;
    FString TopBoxTitle;
    FString TopBoxBody;
    FString TopBoxPrompts;
    TArray<FAlbionProjectedWorldMarker> WorldMarkers;
    bool bReticuleActive = false;
    float ReticuleNormX = 0.5f;
    float ReticuleNormY = 0.5f;
    float ReticuleProgress = 0.0f;
    uint32 ReticuleMode = 0;
    int32 ReticuleCounter = 0;
    FLinearColor ReticuleColor = FLinearColor(1.0f, 0.92f, 0.55f, 0.95f);
    UTexture2D* ReticulePetalTexture = nullptr;
    bool bExpressionMeterUp = false;
    bool bExpressionPipRunning = false;
    float ExpressionPipPos = 0.5f;   // 0..1 normalized from guest 0..100
    float ExpressionFillPos = 0.5f;  // 0..1 sweet spot center
    float ExpressionFillSize = 0.0f; // 0..1 sweet spot width
    int32 ExpressionBand = 0;        // 0=Green, 1=Yellow, 2=Red
    bool bSpellWheelOpen = false;
    FString SpellWheelSummary;
    bool bDisplayBoxOpen = false;
    uint32 DisplayBoxAddr = 0;
    FString DisplayBoxTitle;
    FString DisplayBoxBody;
    FString DisplayAdjusterValue;
    FString TravelDestinationTitle;
    TArray<FString> TravelDestinationLabels;
    bool bDisplayAdjusterCanIncrease = false;
    bool bDisplayAdjusterCanDecrease = false;
    bool bTargetedQueryPresent = false;
    FString TargetedSummary;

    // Original Fable II Gameface .bgf/.fac/.bsg + .bft draw lists (zero recreated artwork)
    bool bBgfHudActive = false;
    // True whenever stock hud.bgf was evaluated for this frame, even when it legitimately drew nothing
    // (full health, no banner). The synthetic Slate vitals bar must stay hidden in that case.
    bool bBgfHudReady = false;
    bool bBgfTopBoxActive = false;
    bool bBgfSpellAssignActive = false;
    bool bBgfFrontEndActive = false;
    bool bBgfPauseActive = false;
    bool bBgfDisplayBoxActive = false;
    TArray<FAlbionBgfDrawQuad> BgfHudQuads;
    TArray<FAlbionBgfDrawQuad> BgfScreenQuads;
    TArray<FAlbionBgfDrawQuad> LoadingQuads; // stock loading screen (art + tip panel + banner + spinner), normalized viewport coords
    TArray<FAlbionBgfHitRect> BgfScreenHitRects;

    UTexture2D* VideoTexture = nullptr;
    int32 EntityCount = 0;
    int32 RenderedEntities = 0;
    int32 TerrainChunks = 0;
    int32 TerrainLightmaps = 0;
    int32 PropMeshes = 0;
    int32 WaterBodies = 0;
    int32 LocalLights = 0;
    int32 FxMeshes = 0;
    int32 ParticleQuads = 0;
    int32 MistVolumes = 0;
    uint32 SimTick = 0;
    uint64 AudioFramesPulled = 0;
    float AudioRms = 0.0f;
    float Fps = 0.0f;
};

DECLARE_DELEGATE_OneParam(FOnAlbionFrontEndAction, const FString&);
DECLARE_DELEGATE_OneParam(FOnAlbionPauseTabSelect, uint32);
DECLARE_DELEGATE_OneParam(FOnAlbionPauseRowAction, int32);
DECLARE_DELEGATE_OneParam(FOnAlbionBoxAction, uint32);
DECLARE_DELEGATE_ThreeParams(FOnAlbionOptionsPageAdjust, int32, int32, int32);
DECLARE_DELEGATE_OneParam(FOnAlbionOptionsPageAction, uint32);
DECLARE_DELEGATE_TwoParams(FOnAlbionBgfHitAction, const FAlbionBgfHitRect&, float);
DECLARE_DELEGATE_TwoParams(FOnAlbionBgfWheelAction, float, FVector2f);
DECLARE_DELEGATE(FOnAlbionSimpleAction);

class SAlbionOverlayWidget : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SAlbionOverlayWidget) {}
        SLATE_EVENT(FOnAlbionFrontEndAction, OnFrontEndAction)
        SLATE_EVENT(FOnAlbionPauseTabSelect, OnPauseTabSelect)
        SLATE_EVENT(FOnAlbionPauseRowAction, OnPauseRowHovered)
        SLATE_EVENT(FOnAlbionPauseRowAction, OnPauseRowClicked)
        SLATE_EVENT(FOnAlbionBoxAction, OnDisplayBoxAction)
        SLATE_EVENT(FOnAlbionOptionsPageAdjust, OnOptionsPageAdjust)
        SLATE_EVENT(FOnAlbionOptionsPageAction, OnOptionsPageAction)
        SLATE_EVENT(FOnAlbionBgfHitAction, OnBgfHitHovered)
        SLATE_EVENT(FOnAlbionBgfHitAction, OnBgfHitClicked)
        SLATE_EVENT(FOnAlbionBgfWheelAction, OnBgfMouseWheel)
        SLATE_EVENT(FOnAlbionSimpleAction, OnPauseBack)
        SLATE_EVENT(FOnAlbionSimpleAction, OnPauseSave)
        SLATE_EVENT(FOnAlbionSimpleAction, OnPauseResume)
        SLATE_EVENT(FOnAlbionSimpleAction, OnCheatMenuOpen)
        SLATE_EVENT(FOnAlbionSimpleAction, OnPressTitleStart)
        SLATE_EVENT(FOnAlbionSimpleAction, OnSkipVideo)
        SLATE_EVENT(FOnAlbionSimpleAction, OnQuitRequested)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs);
    void UpdateSnapshot(const FAlbionUiSnapshot& InSnapshot);

private:
    EVisibility GetVideoVisibility() const;
    EVisibility GetScreenFadeVisibility() const;
    EVisibility GetWorldMarkersVisibility() const;
    EVisibility GetBgfScreenVisibility() const;
    EVisibility GetTopBoxVisibility() const;
    EVisibility GetExpressionMeterVisibility() const;
    EVisibility GetSpellWheelVisibility() const;
    EVisibility GetDisplayBoxVisibility() const;
    EVisibility GetLoadingArtVisibility() const;
    EVisibility GetFrontEndVisibility() const;
    EVisibility GetTitlePromptVisibility() const;
    EVisibility GetMainMenuVisibility() const;
    EVisibility GetLoadingVisibility() const;
    EVisibility GetInGameHudVisibility() const;
    EVisibility GetSlateVitalsVisibility() const;
    EVisibility GetPauseBarVisibility() const;
    EVisibility GetBgfPauseUtilityVisibility() const;
    EVisibility GetOptionsControlsVisibility() const;
    EVisibility GetCheatButtonVisibility() const;
    EVisibility GetHelpVisibility() const;
    EVisibility GetTelemetryVisibility() const;

    const FSlateBrush* GetVideoBrush() const;
    const FSlateBrush* GetLoadingArtBrush() const;
    FSlateColor GetScreenFadeColor() const;
    FText GetTopBoxTitleText() const;
    FText GetTopBoxBodyText() const;
    FText GetDisplayBoxPromptText() const;
    FText GetExpressionHeaderText() const;
    FText GetSpellWheelText() const;
    TOptional<float> GetExpressionPipPercent() const;
    FText GetHeaderTelemetryText() const;
    FText GetSaveRootText() const;
    FText GetLoadingTitleText() const;
    FText GetLoadingDetailText() const;
    FText GetVitalsText() const;
    FText GetHudFeedText() const;
    FText GetVideoCaptionText() const;
    FText GetPauseHeaderText() const;
    FText GetPauseBreadcrumbText() const;
    FText GetPauseBackLabel() const;
    FText GetPauseDetailText() const;
    FSlateColor GetPauseTabTextColor(uint32 TabIndex) const;
    FSlateColor GetCheatButtonTextColor() const;
    bool IsPauseTabEnabled(uint32 TabIndex) const;
    bool IsSaveButtonEnabled() const;
    TOptional<float> GetHealthPercent() const;

    FReply HandleTitleStartClicked();
    FReply HandleActionClicked(FString ActionName);
    FReply HandlePauseTabClicked(uint32 TabIndex);
    FReply HandlePauseRowClicked(int32 RawRowIndex);
    void HandlePauseRowHovered(int32 RawRowIndex);
    FReply HandleDisplayBoxClicked(uint32 ActionCode);
    FReply HandleOptionsAdjustClicked(int32 PageIdx, int32 RowIdx, int32 Delta);
    TSharedRef<SWidget> MakeOptionsClickStrip(int32 PageIdx, int32 RowIdx, float CurrentValue);
    FReply HandleOptionsActionClicked(uint32 ActionCode);
    FReply HandlePauseBackClicked();
    FReply HandlePauseSaveClicked();
    FReply HandlePauseResumeClicked();
    FReply HandleCheatMenuClicked();
    FReply HandleSkipVideoClicked();
    FReply HandleQuitClicked();

    FAlbionUiSnapshot Snapshot;
    FSlateBrush VideoBrush;
    FSlateBrush LoadingArtBrush;
    FProgressBarStyle HealthBarStyle;
    FProgressBarStyle ExpressionBarStyle;
    TArray<TSharedPtr<FSlateBrush>> MarkerBrushes;
    TSharedPtr<class SVerticalBox> SaveCardsBox;
    TSharedPtr<class SScrollBox> PauseRowsScrollBox;
    TSharedPtr<class SVerticalBox> OptionsControlsBox;
    TSharedPtr<class SVerticalBox> TravelDestinationsBox;
    TSharedPtr<class SConstraintCanvas> WorldMarkersCanvas;
    TSharedPtr<class SConstraintCanvas> ExpressionMeterCanvas;
    TSharedPtr<class SAlbionBgfHudCanvas> BgfHudCanvas;
    TSharedPtr<class SAlbionBgfHudCanvas> BgfScreenCanvas;
    TSharedPtr<class SAlbionBgfHudCanvas> LoadingCanvas;
    int32 LastSaveCardCount = -1;
    FString LastPauseRowsSig;
    FString LastOptionsControlsSig;
    FString LastExpressionMeterSig;
    FString LastWorldMarkersSig;

    FOnAlbionFrontEndAction OnFrontEndAction;
    FOnAlbionPauseTabSelect OnPauseTabSelect;
    FOnAlbionPauseRowAction OnPauseRowHovered;
    FOnAlbionPauseRowAction OnPauseRowClicked;
    FOnAlbionBoxAction OnDisplayBoxAction;
    FOnAlbionOptionsPageAdjust OnOptionsPageAdjust;
    FOnAlbionOptionsPageAction OnOptionsPageAction;
    FOnAlbionBgfHitAction OnBgfHitHovered;
    FOnAlbionBgfHitAction OnBgfHitClicked;
    FOnAlbionBgfWheelAction OnBgfMouseWheel;
    FOnAlbionSimpleAction OnPauseBack;
    FOnAlbionSimpleAction OnPauseSave;
    FOnAlbionSimpleAction OnPauseResume;
    FOnAlbionSimpleAction OnCheatMenuOpen;
    FOnAlbionSimpleAction OnPressTitleStart;
    FOnAlbionSimpleAction OnSkipVideo;
    FOnAlbionSimpleAction OnQuitRequested;
};
