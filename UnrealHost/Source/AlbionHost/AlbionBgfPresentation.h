#pragma once

#include "CoreMinimal.h"
#include "Math/Box2D.h"

class FAlbionBnkFileSystem;
class FAlbionBitmapFontLibrary;
class FAlbionHostBridge;
class UTexture2D;

/**
 * A single 2D textured convex polygon (typically 4 corners, or 3..8 vertices after
 * Sutherland-Hodgman clipping against a Gameface Mask element) in normalized viewport space.
 */
struct FAlbionBgfDrawQuad
{
    UTexture2D* Texture = nullptr;
    UObject* MaterialResource = nullptr; // Optional MD_UI material (e.g. 3D item preview render target)
    bool bSolidColor = false;            // Uses Slate WhiteBrush for crisp PC keycap plates/rims
    int32 VertexCount = 4;
    FVector2f PolyNorm[8]; // Normalized viewport coords (0..1, Y down)
    FVector2f PolyUV[8];   // Atlas UV coords
    FLinearColor Color = FLinearColor::White;
    float SortZ = 0.0f;    // Painter's order (larger = further back -> drawn first)
    int32 DocOrder = 0;
};

struct FAlbionWheelItemData
{
    FString RingPath;   // "wheelmenu.icons.icons.menu.item" or "...submenu.item"
    int32 Slot = 0;     // 0..7
    FString Title;
    uint32 TextureHash = 0;
    FString Tag;
};

struct FAlbionBgfSpellAssignInput
{
    bool bActive = false;
    int32 ActiveRow = 0;        // 0..4 (Spell1 bottom .. Spell5 top)
    int32 ActiveCell = 0;       // index into OfferedWills[ActiveRow]
    int32 MaxAssignableRow = 0; // highest slot offering >= 1 will
    int32 Assigned[5] = { -1, -1, -1, -1, -1 };
    int32 OfferedCount[5] = {};
    int32 OfferedWills[5][8] = {};
    FString ActiveSpellName;
    FString PromptHint;
};

struct FAlbionBgfHudInputs
{
    bool bInGame = false;
    bool bTopBoxPresent = false;
    FString TopBoxTitleRaw;
    FString TopBoxBodyRaw;
    bool bTopBoxShowA = false;
    bool bTopBoxHoldA = false;
    bool bTopBoxShowY = false;
    bool bTopBoxHoldY = false;

    bool bExpressionMeterUp = false;
    bool bExpressionPipRunning = false;
    float HealthPercent = 100.0f;       // 0..100
    float HealthMaxPercent = 100.0f;    // 0..100
    float ExpressionPipPos = 50.0f;     // 0..100
    float ExpressionFillPos = 50.0f;    // 0..100
    float ExpressionFillSize = 0.0f;    // 0..100
    int32 ExpressionBand = 0;           // 0=Green, 1=Yellow, 2=Red

    bool bWheelOpen = false;
    bool bWheelSubmenu = false;
    int32 WheelSelectedSlot = -1;
    TArray<FAlbionWheelItemData> WheelItems;

    FAlbionBgfSpellAssignInput SpellAssign;

    bool bTargetedQueryPresent = false;
    FString TargetedTitleRaw;
    int32 TargetedSlideSet = 0;         // 1=Love, 2=Fear, 3=Ugly
    float TargetedOpinionPct = 50.0f;   // 0..100
    bool bTargetedGift = false;
    bool bTargetedButton = false;

    // Stock PlayerHealth visibility gate (Engine_HudView / Fable2: fades out at full health when idle)
    bool bShowHealthBar = false;

    // Stock FillWorldIcon hold-to-fill prompt (hud.bgf HoldMeter ring + PC keycap + .bft title)
    bool bHoldPromptActive = false;
    float HoldPromptNormX = 0.5f;
    float HoldPromptNormY = 0.5f;
    float HoldPromptProgress = 0.0f; // 0..1
    FString HoldPromptTitleRaw;

    // Stock Subtitles toggle (hud.bgf Subtitles)
    bool bSubtitlesEnabled = false;

    TMap<uint32, float> GuestHudMeters;      // Exact-case FNV-1 hash -> live guest meter value (0..100)
    TMap<uint32, FString> GuestHudTexts;     // Exact-case FNV-1 hash -> live guest text (raw markup)
    TMap<uint32, int32> RegistrySlides;      // (Registry<<24 ^ hash) or FNV-1 -> slide index
    TMap<uint32, uint32> RegistryImages;     // Exact-case FNV-1 -> texture hash
    uint32 HudPresentationAddr = 0u;
    double NowSeconds = 0.0;
};

struct FAlbionBgfHudEvalReport
{
    bool bDrewHealth = false;
    bool bDrewTopBox = false;
    bool bDrewExpressionMeter = false;
    bool bDrewExpressionFill = false;
    bool bDrewWheel = false;
    bool bDrewSpellAssign = false;
    bool bDrewTargetedQuery = false;
    int32 TextQuads = 0;
    int32 ClippedQuads = 0;
};

enum class EAlbionBgfHitKind : uint8
{
    None = 0,
    MenuRow,
    PauseTab,
    OptionsRow,
    OptionsSlider,
    OptionsAction,
    SaveCard,
    FrontEndAction,
    ModalAction,
    PauseBack,
    BookPageFlip,
    BookAction,
    TitleStart,
    GenderCard
};

struct FAlbionBgfHitRect
{
    EAlbionBgfHitKind Kind = EAlbionBgfHitKind::None;
    float MinX = 0.0f;
    float MinY = 0.0f;
    float MaxX = 0.0f;
    float MaxY = 0.0f;
    int32 Index = -1;
    int32 Extra = -1;
    FString ActionName;
};

struct FAlbionBgfScrollBounds
{
    FBox2f Viewport = FBox2f(ForceInit);
    float MaxOffset = 0.0f;
};

struct FAlbionBgfMenuRowInput
{
    int32 RawRowIndex = -1;
    FString Label;
    bool bIsFolder = false;
    bool bIsSelected = false;
    bool bIsEnabled = true;
    bool bIsHeading = true;
    int32 Depth = 1;
    int32 Rating = 0;
    FString ActionName;
};

struct FAlbionBgfSaveCardInput
{
    int32 Index = 0;
    FString Description;
    FString PortraitTexPath;
    bool bSelected = false;
};

/**
 * Runtime-driven host overrides layered onto an original Fable II .bgf screen
 * presentation (Pause root, Options, Items/Weapons, Clothing, Logbook, World Map,
 * Abilities, Title, Main Menu, Load Game) using only the loaded .bgf's own art
 * and .bft bitmap fonts.
 */
struct FAlbionBgfScreenOverrides
{
    bool bApplyRestState = false;
    bool bApplyWidescreen = true;
    bool bSuppressRawMenuButtons = false;
    bool bSuppressGamepadIconsOnPc = true;
    FString PcMeleePromptOverride;
    bool bHideLoadGamePage = false;
    bool bShowSaveCardsFan = false;
    bool bShowChooseCard = false;
    int32 ChooseCardChoice = 0; // 0=Neither, 1=Boy, 2=Girl (Engine_FrontEndCardChoice)
    bool bAppendToOutQuads = false;
    float LayerZBias = 0.0f;

    // Exact 16:9 widescreen spread (Engine_UiOwnedBook.ApplyWideSpread / Fable2UiTemplates.StateWideLayouts)
    TArray<FString> WideLeftSuffixes;
    TArray<FString> WideRightSuffixes;
    TArray<FString> WideGroundSuffixes;

    // Smoothly interpolated carousel scroll anchor (0.15s ANIMATE_TIME)
    bool bHasSmoothScroll = false;
    float SmoothSelectedIdx = 0.0f;

    // Clickable native book chrome hit-target flags
    bool bEmitBackButtonHit = false;
    bool bEmitPageFlipHits = false;
    bool bEmitOptionsActionHits = false;
    bool bEmitTitleStartHit = false;

    int32 ActiveSaveCardCursor = 0;
    TArray<FAlbionBgfSaveCardInput> SaveCards;

    // Trailing dotted-path overrides (e.g. "Options.Subtitles_pickbox.grp.text", "Page3.Contents.slider1.grp.pip")
    TMap<FString, FString> HostTexts;
    TMap<FString, bool> HostActive;
    TMap<FString, int32> HostSlides;
    TMap<FString, FVector3f> HostPositions;
    TMap<FString, float> HostOpacities; // 0..100
    TMap<FString, FString> HostTextures;

    // Live expandable menu list rendered with the screen's own ExpandableMenu.Buttons & MenuHighlight art
    bool bRenderExpandableMenu = false;
    bool bIsFrontEndMenu = false;
    bool bMenuHasFocus = true;
    int32 MenuSelectedVisibleIdx = 0;
    FString MenuHeaderText;
    TArray<FAlbionBgfMenuRowInput> MenuRows;

    // Interactive Options right-hand page hit-testing metadata
    int32 InteractiveOptionsPageIdx = -1; // 0=Game, 1=Controls, 2=Video, 3=Audio
    int32 InteractiveOptionsCursor = -1;
    TArray<FString> InteractiveOptionsRowPaths;
    TArray<bool> InteractiveOptionsRowIsSlider;

    // Optional bottom PC prompt strip rendered in authentic .bft bitmap font
    FString FooterPromptText;
    // 0..1 multiplier for the host PC prompt strip (it fades out a few seconds after a screen opens)
    float FooterOpacity = 1.0f;
    // abilitiesscreen.bgf: the authored `Stats` heading ("Targeted Spell Stats") is a placeholder that the stock page clears for
    // anything without stats; never draw it unless the guest or the host actually stated it.
    bool bBlankAuthoredStatsText = false;

    // Live SpellAssigning blade data (Abilities Page4)
    FAlbionBgfSpellAssignInput SpellAssign;

    // Live GUI registry bindings (TextName / SlideToggleName / SlideSetName / ImageName)
    // for registry-driven stock screens such as questcompletion.bgf (Screen 12) and queryscreen.bgf (Screen 10)
    TMap<uint32, FString> RegistryTexts;
    TMap<uint32, int32> RegistrySlides;
    TMap<uint32, uint32> RegistryImages;

    // Optional live 3D item preview UI material composited directly inside the screen's model_proxy / ModelHider ring
    UObject* PreviewMaterial = nullptr;
    FString PreviewAnchorSuffix;
    float PreviewHalfExtentCanvas = 105.0f;

    // Stock flow-measured text layout & scroll mask clipping (Engine_UiOwnedBook.cs:3484-3585, Fable2UiTemplates.cs:1070-1081):
    // e.g. pausemainmenu.bgf hangs MiniMap.Legend.Fixed directly below MiniMap.Legend.CurrentObjective's measured height
    // and clips MiniMap.Legend against Mask.
    FString FlowMeasuredSuffix;
    FString FlowBaseSuffix;
    TArray<FString> FlowMovedSuffixes;
    FString FlowTailAnchorSuffix;
    TArray<FString> FlowTailMovedSuffixes;
    FString ScrollContentSuffix;
    FString ScrollMaskSuffix;
    FString ScrollBottomTextSuffix;
    float ScrollOffset = 0.0f;
    bool bHideUnpairedLegendIcons = false;
};

class FAlbionBgfToldStore;

/**
 * Native Unreal Engine reader and renderer for Fable II's original Autodesk/Anark
 * Gameface presentations (.bgf + .fac + .bsg) loaded directly from locally installed
 * game BNK archives with zero recreated artwork.
 */
class FAlbionBgfPresentation
{
public:
    struct FAttribute
    {
        uint32 Id = 0;
        uint8 Type = 0; // 1/2=Int, 3=Float, 4=Bool, 5=String, 6=ElementRef
        uint32 RawValue = 0;

        float AsFloat() const
        {
            float F = 0.0f;
            FMemory::Memcpy(&F, &RawValue, sizeof(float));
            return F;
        }
        int32 AsInt() const { return static_cast<int32>(RawValue); }
        bool AsBool() const { return RawValue != 0u; }
    };

    struct FAnimKey
    {
        float Time = 0.0f;
        float Value = 0.0f;
        float C1T = 0.0f;
        float C1V = 0.0f;
        float C2T = 0.0f;
        float C2V = 0.0f;
    };

    struct FAnimation
    {
        int32 ElementOrdinal = -1;
        uint32 AttributeId = 0;
        bool bActiveOnLoad = false;
        bool bDynamic = false;
        TArray<FAnimKey> Keys;
    };

    struct FSlideEntry
    {
        int32 ElementOrdinal = -1;
        bool bActive = false;
        TArray<FAttribute> Commands;
        TArray<int32> ActivatedAnimations;
        TArray<int32> DeactivatedAnimations;
    };

    struct FSlide
    {
        FString Name;
        int32 OwnerElement = -1;
        uint8 Flags = 0;
        int32 StartTime = 0;
        int32 EndTime = 0;
        TArray<FSlideEntry> Entries;

        bool IsMaster() const
        {
            return Name.Equals(TEXT("Master Slide"), ESearchCase::IgnoreCase) ||
                   Name.Equals(TEXT("Master"), ESearchCase::IgnoreCase);
        }
    };

    struct FQuadInfo
    {
        bool bHasQuad = false;
        uint32 TextureHash = 0;
        FString TexturePath;
        float UMin = 0.0f, UMax = 1.0f;
        float VMin = 0.0f, VMax = 1.0f;
        float R = 1.0f, G = 1.0f, B = 1.0f;
        float TintAmount = 0.0f;
        int32 DetailMapMode = 0;
        int32 SecondaryTexture = 0;
    };

    struct FTextInfo
    {
        bool bHasText = false;
        FString TagOrLiteral;
        bool bIsEmptySentinel = false;
        int32 WrapMode = 0;
        int32 PointSize = 18;
        float BoxWidth = 0.0f;   // Virtual canvas units (fac * 960)
        float BoxHeight = 0.0f;  // Virtual canvas units (fac * 720)
        int32 HorzAlign = 1;
        int32 VertAlign = 1;
        int32 Style = 3;
        float R = 1.0f, G = 1.0f, B = 1.0f;
    };

    struct FNode
    {
        int32 Ordinal = -1;
        int32 ParentOrdinal = -1;
        uint32 NameHash = 0;
        uint32 ObjectId = 0;
        uint8 Type = 0; // 1=Node, 2=Camera, 3=Light, 4=Text, 5=Material, 6=Texture, 7=Component, 8=Behavior
        uint8 Flags = 0;
        FString Name;
        FString MeterName;
        FString SlideToggleName;
        FString SlideFaderName;
        FString SlideFader2Name;
        FString SlideSetName;
        FString TextName;
        FString ImageName;
        FString PrimDescName;
        FString MaskName;

        float PosX = 0.0f, PosY = 0.0f, PosZ = 0.0f;
        float RotX = 0.0f, RotY = 0.0f, RotZ = 0.0f;
        float ScaleX = 1.0f, ScaleY = 1.0f, ScaleZ = 1.0f;
        float PivotX = 0.0f, PivotY = 0.0f, PivotZ = 0.0f;
        float Opacity = 100.0f; // 0..100
        // Pure authored transform/opacity from .bgf/.bsg before ComputePreviewSlides
        float RawPosX = 0.0f, RawPosY = 0.0f, RawPosZ = 0.0f;
        float RawRotZ = 0.0f;
        float RawScaleX = 1.0f, RawScaleY = 1.0f;
        float RawOpacity = 100.0f;
        bool bVisible = true;
        bool bIsMask = false;
        int32 MaskOrdinal = -1;
        int32 TimeOffset = MIN_int32;
        int32 EndTime = MAX_int32;

        TArray<FAttribute> Attributes;
        TArray<int32> Children;
        FQuadInfo Quad;
        FTextInfo Text;

        bool IsComponent() const { return (Flags & 4u) != 0u; }
    };

    static uint32 SdbmHash(const char* Str);
    static uint32 AttributeId(const char* Name);

    /**
     * Clip a 2D textured quad in Gameface canvas space (Y up) against an optional axis-aligned
     * clip rectangle using exact Sutherland-Hodgman polygon clipping and emit to OutQuads.
     */
    static bool EmitClippedQuad(
        UTexture2D* Texture,
        const FVector2f CornersCanvas[4],
        const FVector2f UVs[4],
        const FLinearColor& Color,
        float SortZ,
        int32 DocOrder,
        float CanvasW,
        float CanvasH,
        bool bHasClipRect,
        const FVector4f& ClipRectCanvas,
        TArray<FAlbionBgfDrawQuad>& OutQuads);

    static bool EmitSolidQuad(
        const FVector2f CornersCanvas[4],
        const FLinearColor& Color,
        float SortZ,
        int32 DocOrder,
        float CanvasW,
        float CanvasH,
        bool bHasClipRect,
        const FVector4f& ClipRectCanvas,
        TArray<FAlbionBgfDrawQuad>& OutQuads);

    bool LoadFromBnk(const FAlbionBnkFileSystem& BnkFs, const FString& BaseNameOrPath = TEXT("hud"));
    bool IsLoaded() const { return bLoaded; }

    const FString& GetSourcePath() const { return SourceBgfPath; }
    uint32 GetRootNameHash() const { return Nodes.Num() > 0 ? Nodes[0].NameHash : 0u; }
    int32 GetElementCount() const { return Nodes.Num(); }
    int32 GetAnimationCount() const { return Animations.Num(); }
    int32 GetSlideCount() const { return Slides.Num(); }
    int32 GetQuadCount() const { return TotalQuads; }
    int32 GetTextCount() const { return TotalTexts; }
    int32 GetMaskCount() const { return MaskElements.Num(); }
    int32 GetResolvedTextureCount() const { return ResolvedTextures; }
    const TArray<FNode>& GetNodes() const { return Nodes; }

    int32 FindChildByHash(int32 ParentOrd, uint32 NameHash, int32 Rank = 0) const;
    int32 FindPathUnderLayer(const FString& DottedPath) const;
    int32 ClimbToComponent(int32 Ord) const;
    void FindNodesMatchingSuffix(const FString& DottedSuffix, TArray<int32>& OutOrdinals) const;
    const FString& GetNodePath(int32 Ord) const;

    /**
     * Evaluate the original Fable II in-game HUD widgets (PlayerHealth, ExpressionMeter with
     * clipped sweet-spot fill, TopBox with .bft text, Expression Wheel, TargetedQuery) using
     * authentic hud.bgf geometry/transforms/curves/masks and live guest runtime data.
     */
    void EvaluateHudSlice(
        const FAlbionBgfHudInputs& Inputs,
        float ViewportAspect,
        const FAlbionBnkFileSystem& BnkFs,
        const FAlbionBitmapFontLibrary* Fonts,
        const FAlbionBgfToldStore* ToldStore,
        const TFunctionRef<UTexture2D*(const FString&)>& ResolveTextureFn,
        const TFunctionRef<FString(const FString&)>& ResolveTextFn,
        TArray<FAlbionBgfDrawQuad>& OutQuads,
        FAlbionBgfHudEvalReport& OutReport) const;

    /**
     * Evaluate a full original Fable II Gameface screen presentation (Title, Main Menu, Pause,
     * Options, Items/Weapons, Clothing, Logbook, World Map, Abilities, Menu Cycler)
     * driven by live Told statements, Told texts, Told textures, .bft bitmap fonts, Mask clipping,
     * and optional runtime host overrides for headless-owned menu lists & detail pages.
     */
    void EvaluatePresentation(
        uint32 PresentationAddr,
        int32 FallbackSceneSlide,
        double NowSeconds,
        float ViewportAspect,
        const FAlbionBnkFileSystem& BnkFs,
        const FAlbionBitmapFontLibrary* Fonts,
        const FAlbionBgfToldStore* ToldStore,
        const TFunctionRef<UTexture2D*(const FString&)>& ResolveTextureFn,
        const TFunctionRef<FString(const FString&)>& ResolveTextFn,
        TArray<FAlbionBgfDrawQuad>& OutQuads,
        int32* OutTextQuads = nullptr,
        int32* OutToldApplied = nullptr,
        const FAlbionBgfScreenOverrides* Overrides = nullptr,
        TArray<FAlbionBgfHitRect>* OutHitRects = nullptr,
        FAlbionBgfScrollBounds* OutScrollBounds = nullptr) const;

private:
    struct FWidescreenOverride
    {
        int32 ParentOrdinal = -1;
        bool bHasX = false;
        float X = 0.0f;
        bool bHasY = false;
        float Y = 0.0f;
        bool bHasScaleX = false;
        float ScaleX = 1.0f;
    };

    bool ParseBgf(const TArray<uint8>& Bytes);
    bool ParseFac(const TArray<uint8>& Bytes, const FAlbionBnkFileSystem& BnkFs);
    bool ParseBsg(const TArray<uint8>& Bytes, TArray<struct FAlbionBsgNode>& OutBsgNodes) const;
    void ResolveMasks();
    void ComputePreviewSlides(TArray<bool>& OutActive, TArray<TMap<uint32, FAttribute>>& OutOverrides) const;
    void ComputeRestSlides(const TMap<int32, int32>& StatedSlides, const TMap<int32, bool>& SwitchedActives, TArray<int32>& OutSlides) const;
    static float EvalAnimationAt(const FAnimation& Anim, float TimeTicks);
    static FString PercentDecode(const FString& In);
    int32 FindNodeByNameUnderLayer(const FString& TargetName) const;
    int32 FindDescendantByName(int32 RootOrd, const FString& TargetName) const;
    int32 EmitSpellAssignWidget(
        int32 WidgetRootOrd,
        const float RootMat6[6],
        float RootZ,
        float CanvasW,
        float CanvasH,
        const FAlbionBgfSpellAssignInput& Input,
        const FAlbionBitmapFontLibrary* Fonts,
        const TFunctionRef<UTexture2D*(const FString&)>& ResolveTextureFn,
        TArray<FAlbionBgfDrawQuad>& OutQuads,
        int32& InOutTextQuads) const;

public:
    bool TryResolvePooledWorldIconTold(
        int32 PoolSlot,
        const FAlbionBgfToldStore* ToldStore,
        uint32 HudPresentationAddr,
        const FAlbionBnkFileSystem& BnkFs,
        FString& OutTitleRaw,
        FString& OutOpinionRaw,
        FString& OutTexPath) const;

    int32 FindSlideIndexByName(const FString& OwnerSuffix, const FString& SlideName) const;
    int32 FindMessageBoxTextSize(const FString& Body, const FAlbionBitmapFontLibrary& Fonts) const;

    FString FindFirstNonEmptyToldText(
        const FAlbionBgfToldStore* ToldStore,
        uint32 PresentationAddr,
        const TArray<FString>& Suffixes) const;

private:
    bool bLoaded = false;
    FString SourceBgfPath;
    int32 CanvasWidth = 960;
    int32 CanvasHeight = 720;
    int32 TotalQuads = 0;
    int32 TotalTexts = 0;
    int32 ResolvedTextures = 0;

    TArray<FString> Strings;
    TArray<FNode> Nodes;
    TArray<FString> CachedNodePaths;
    TArray<FWidescreenOverride> WidescreenOverrides;
    TArray<FAnimation> Animations;
    TArray<FSlide> Slides;
    TMap<int32, TArray<int32>> AnimsByElement;
    TMap<int32, TArray<int32>> SlideAnimsByOwner;
    TMap<int32, TArray<int32>> NonMasterSlidesByOwner;
    TMap<int32, int32> MasterSlideByOwner;
    TArray<int32> MaskElements;

    // Cached subtree root ordinals in hud.bgf
    int32 LayerOrdinal = -1;
    int32 PlayerHealthOrdinal = -1;
    int32 TopBoxOrdinal = -1;
    int32 ExpressionMeterOrdinal = -1;
    int32 WheelMenuOrdinal = -1;
    int32 SpellAssigningOrdinal = -1;
    int32 TargetedQueryOrdinal = -1;
    int32 HeroPipOrdinal = -1;
    int32 DpadOrdinal = -1;
    int32 ExperienceAmountsOrdinal = -1;
    int32 SpellChargingOrdinal = -1;
    int32 SubtitlesOrdinal = -1;
    int32 LookAtOrdinal = -1;
    // Pool indices 0..15 are WorldIcon1..16; index 16 is the stock hold-to-fill prompt (FillWorldIcon, HoldMeter).
    int32 WorldIconRootOrds[17] = { -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1 };
    int32 WorldIconTitleOrds[17] = { -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1 };
    int32 WorldIconOpinionOrds[17] = { -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1 };
    int32 WorldIconQuadOrds[17] = { -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1 };
};

/**
 * Reusable runtime store for guest Gameface Told statements (GotoSlide, Paused,
 * Attribute, Active, Texture) and Told texts, with headless element-ID resolution
 * matching Engine_UiSlideStatements & Engine_UiHeadlessElements.
 */
class FAlbionBgfToldStore
{
public:
    struct FToldSlide
    {
        int32 Slide = 0;
        uint64 Sequence = 0;
        bool bHasPaused = false;
        bool bPaused = false;
        uint64 PauseSequence = 0;
        double EnteredAtSec = 0.0;
    };

    struct FPresentationState
    {
        uint32 PresentationAddr = 0;
        uint32 RootHash = 0;
        uint32 Serial = 0;
        FString SourceFile;
        double FirstSeenSec = 0.0;
        TMap<int32, FToldSlide> SlidesByOrdinal;
        TMap<int32, TMap<uint32, uint32>> AttrsByOrdinal;
        TMap<int32, bool> ActiveByOrdinal;
        TMap<int32, FString> TextsByOrdinal;
        TMap<int32, uint32> TexturesByOrdinal;
    };

    void Reset();
    void Pump(const FAlbionHostBridge& Bridge, const FAlbionBnkFileSystem& BnkFs, double NowSeconds);

    TSharedPtr<FAlbionBgfPresentation> GetOrLoadPresentation(const FAlbionBnkFileSystem& BnkFs, const FString& NameOrPath);
    const FPresentationState* FindState(uint32 PresentationAddr) const { return States.Find(PresentationAddr); }
    const FPresentationState* FindStateByStem(const FString& Stem) const;
    uint32 FindPresentationAddrByStem(const FString& Stem) const;

    uint64 GetTotalStatements() const { return TotalStatements; }
    uint64 GetTotalTexts() const { return TotalTexts; }
    int32 GetTrackedPresentationCount() const { return States.Num(); }

private:
    struct FHeadlessEntry
    {
        uint32 ParentId = 0;
        uint32 NameHash = 0;
        int32 Rank = -1;
    };

    struct FHeadlessPresentation
    {
        uint32 Serial = 0;
        FString FilePath;
        TSharedPtr<FAlbionBgfPresentation> Doc;
        TArray<FHeadlessEntry> Made;
        TMap<uint64, int32> SameName;
        TMap<uint32, int32> Ordinals;
    };

    static FString NormalizeBgfPath(const FString& RawPath);
    FHeadlessPresentation* GetOrResolveHeadless(const FAlbionHostBridge& Bridge, const FAlbionBnkFileSystem& BnkFs, uint32 Presentation, uint32 Serial);
    bool EnsureMade(const FAlbionHostBridge& Bridge, uint32 Presentation, FHeadlessPresentation& Held, uint32 Id, FHeadlessEntry& OutEntry);
    int32 ResolveHeadlessOrdinal(const FAlbionHostBridge& Bridge, uint32 Presentation, FHeadlessPresentation& Held, uint32 Id, int32 Depth);
    bool ResolveKey(const FAlbionHostBridge& Bridge, const FAlbionBnkFileSystem& BnkFs, uint32 Presentation, uint32 RootOrSerial, uint32 OrdinalWord, bool bTimelineOwner, uint32& OutRootHash, uint32& OutSerial, FString& OutFile, int32& OutOrdinal);
    FPresentationState& GetOrResetState(uint32 Presentation, uint32 RootHash, uint32 Serial, const FString& FilePath, double NowSeconds);

    uint64 GlobalSequence = 0;
    uint64 TotalStatements = 0;
    uint64 TotalTexts = 0;
    TMap<FString, TSharedPtr<FAlbionBgfPresentation>> DocCache;
    TMap<uint32, FHeadlessPresentation> HeadlessByAddr;
    TMap<uint32, FPresentationState> States;
};
