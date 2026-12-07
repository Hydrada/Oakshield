#include "AlbionOverlayWidget.h"
#include "AlbionInputBindings.h"
#include "Engine/Texture2D.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Notifications/SProgressBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

/**
 * Renders original Fable II Gameface (.bgf + .fac + .bsg + .tex) HUD quads directly
 * through Slate's MakeCustomVerts with exact .fac atlas UV sub-rects, rotations,
 * pivots, and vertex colors/opacity — zero recreated artwork.
 */
class SAlbionBgfHudCanvas : public SLeafWidget
{
public:
    SLATE_BEGIN_ARGS(SAlbionBgfHudCanvas)
        : _bInteractive(false)
    {}
        SLATE_ARGUMENT(bool, bInteractive)
        SLATE_EVENT(FOnAlbionBgfHitAction, OnHitHovered)
        SLATE_EVENT(FOnAlbionBgfHitAction, OnHitClicked)
        SLATE_EVENT(FOnAlbionBgfWheelAction, OnMouseWheelAction)
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs)
    {
        bInteractive = InArgs._bInteractive;
        OnHitHovered = InArgs._OnHitHovered;
        OnHitClicked = InArgs._OnHitClicked;
        OnMouseWheelAction = InArgs._OnMouseWheelAction;
        SetVisibility(EVisibility::HitTestInvisible);
    }

    void SetQuads(const TArray<FAlbionBgfDrawQuad>& InQuads)
    {
        Quads = InQuads;
    }

    void SetHitRects(const TArray<FAlbionBgfHitRect>& InHits)
    {
        HitRects = InHits;
    }

    virtual FVector2D ComputeDesiredSize(float) const override
    {
        return FVector2D::ZeroVector;
    }

    virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
    {
        if (!bInteractive || HitRects.Num() == 0 || !OnHitHovered.IsBound()) return FReply::Unhandled();
        const FVector2D Size = MyGeometry.GetLocalSize();
        if (Size.X <= 1.0 || Size.Y <= 1.0) return FReply::Unhandled();
        const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
        const float NX = static_cast<float>(Local.X / Size.X);
        const float NY = static_cast<float>(Local.Y / Size.Y);
        for (int32 i = HitRects.Num() - 1; i >= 0; --i)
        {
            const FAlbionBgfHitRect& H = HitRects[i];
            if (NX >= H.MinX && NX <= H.MaxX && NY >= H.MinY && NY <= H.MaxY)
            {
                const float RelX = (H.MaxX > H.MinX) ? FMath::Clamp((NX - H.MinX) / (H.MaxX - H.MinX), 0.0f, 1.0f) : 0.5f;
                OnHitHovered.Execute(H, RelX);
                return FReply::Handled();
            }
        }
        return FReply::Unhandled();
    }

    virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
    {
        if (!bInteractive || HitRects.Num() == 0 || !OnHitClicked.IsBound()) return FReply::Unhandled();
        if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton) return FReply::Unhandled();
        const FVector2D Size = MyGeometry.GetLocalSize();
        if (Size.X <= 1.0 || Size.Y <= 1.0) return FReply::Unhandled();
        const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
        const float NX = static_cast<float>(Local.X / Size.X);
        const float NY = static_cast<float>(Local.Y / Size.Y);
        for (int32 i = HitRects.Num() - 1; i >= 0; --i)
        {
            const FAlbionBgfHitRect& H = HitRects[i];
            if (NX >= H.MinX && NX <= H.MaxX && NY >= H.MinY && NY <= H.MaxY)
            {
                const float RelX = (H.MaxX > H.MinX) ? FMath::Clamp((NX - H.MinX) / (H.MaxX - H.MinX), 0.0f, 1.0f) : 0.5f;
                OnHitClicked.Execute(H, RelX);
                return FReply::Handled();
            }
        }
        return FReply::Unhandled();
    }

    virtual FReply OnMouseWheel(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
    {
        if (!bInteractive || !OnMouseWheelAction.IsBound()) return FReply::Unhandled();
        const float Delta = MouseEvent.GetWheelDelta();
        const FVector2D Size = MyGeometry.GetLocalSize();
        if (Size.X <= 1.0 || Size.Y <= 1.0) return FReply::Unhandled();
        if (!FMath::IsNearlyZero(Delta))
        {
            const FVector2D Local = MyGeometry.AbsoluteToLocal(MouseEvent.GetScreenSpacePosition());
            OnMouseWheelAction.Execute(Delta, FVector2f(Local.X / Size.X, Local.Y / Size.Y));
            return FReply::Handled();
        }
        return FReply::Unhandled();
    }

    virtual int32 OnPaint(
        const FPaintArgs& Args,
        const FGeometry& AllottedGeometry,
        const FSlateRect& MyCullingRect,
        FSlateWindowElementList& OutDrawElements,
        int32 LayerId,
        const FWidgetStyle& InWidgetStyle,
        bool bParentEnabled) const override
    {
        if (Quads.Num() == 0 || !FSlateApplication::IsInitialized())
        {
            return LayerId;
        }

        FSlateRenderer* Renderer = FSlateApplication::Get().GetRenderer();
        if (!Renderer) return LayerId;

        const FVector2f LocalSize = FVector2f(AllottedGeometry.GetLocalSize());
        if (LocalSize.X <= 1.0f || LocalSize.Y <= 1.0f) return LayerId;

        const FSlateRenderTransform& RenderTf = AllottedGeometry.GetAccumulatedRenderTransform();
        const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("WhiteBrush");
        const FSlateResourceHandle WhiteHandle = WhiteBrush ? Renderer->GetResourceHandle(*WhiteBrush) : FSlateResourceHandle();
        TArray<FSlateVertex> Verts;
        TArray<SlateIndex> Indices;
        Verts.Reserve(8);
        Indices.Reserve(18);

        int32 CurLayer = LayerId;
        for (const FAlbionBgfDrawQuad& Q : Quads)
        {
            if (Q.Color.A <= 0.005f || Q.VertexCount < 3 || Q.VertexCount > 8) continue;

            FSlateResourceHandle Handle;
            if (Q.bSolidColor && !Q.Texture && !Q.MaterialResource)
            {
                Handle = WhiteHandle;
            }
            else if (Q.MaterialResource)
            {
                TSharedPtr<FSlateBrush>& MatBrush = MaterialBrushCache.FindOrAdd(Q.MaterialResource);
                if (!MatBrush.IsValid())
                {
                    MatBrush = MakeShared<FSlateBrush>();
                    MatBrush->DrawAs = ESlateBrushDrawType::Image;
                    MatBrush->Tiling = ESlateBrushTileType::NoTile;
                    MatBrush->SetResourceObject(Q.MaterialResource);
                    MatBrush->ImageSize = FVector2D(384.0, 384.0);
                }
                Handle = Renderer->GetResourceHandle(*MatBrush);
            }
            else if (Q.Texture)
            {
                TSharedPtr<FSlateBrush>& TexBrush = BrushCache.FindOrAdd(Q.Texture);
                if (!TexBrush.IsValid())
                {
                    TexBrush = MakeShared<FSlateBrush>();
                    TexBrush->DrawAs = ESlateBrushDrawType::Image;
                    TexBrush->Tiling = ESlateBrushTileType::NoTile;
                    TexBrush->SetResourceObject(Q.Texture);
                    TexBrush->ImageSize = FVector2D(Q.Texture->GetSizeX(), Q.Texture->GetSizeY());
                }
                Handle = Renderer->GetResourceHandle(*TexBrush);
            }
            // Solid-colour quads (keycap plates, rims) ride the renderer's default white texture; a proxy-less
            // WhiteBrush yields an invalid handle, which MakeCustomVerts accepts, so only textured quads need a valid one.
            if (!Handle.IsValid() && !(Q.bSolidColor && !Q.Texture && !Q.MaterialResource)) continue;

            const FColor VCol = Q.Color.ToFColor(true);
            Verts.SetNumUninitialized(Q.VertexCount, EAllowShrinking::No);
            for (int32 k = 0; k < Q.VertexCount; ++k)
            {
                const FVector2f LocalPos(Q.PolyNorm[k].X * LocalSize.X, Q.PolyNorm[k].Y * LocalSize.Y);
                Verts[k] = FSlateVertex::Make(RenderTf, LocalPos, Q.PolyUV[k], VCol);
            }
            Indices.Reset();
            for (int32 k = 1; k + 1 < Q.VertexCount; ++k)
            {
                Indices.Add(0);
                Indices.Add(static_cast<SlateIndex>(k));
                Indices.Add(static_cast<SlateIndex>(k + 1));
            }

            FSlateDrawElement::MakeCustomVerts(
                OutDrawElements,
                CurLayer,
                Handle,
                Verts,
                Indices,
                nullptr,
                0,
                0,
                ESlateDrawEffect::None);
            ++CurLayer;
        }
        return CurLayer;
    }

private:
    bool bInteractive = false;
    FOnAlbionBgfHitAction OnHitHovered;
    FOnAlbionBgfHitAction OnHitClicked;
    FOnAlbionBgfWheelAction OnMouseWheelAction;
    TArray<FAlbionBgfDrawQuad> Quads;
    TArray<FAlbionBgfHitRect> HitRects;
    mutable TMap<TWeakObjectPtr<UTexture2D>, TSharedPtr<FSlateBrush>> BrushCache;
    mutable TMap<TWeakObjectPtr<UObject>, TSharedPtr<FSlateBrush>> MaterialBrushCache;
};

namespace
{
    const TCHAR* GetPauseTabName(uint32 TabId)
    {
        switch (TabId)
        {
            case 2: return TEXT("Map & Regions");
            case 3: return TEXT("Abilities & XP");
            case 4: return TEXT("Items");
            case 5: return TEXT("Weapons");
            case 6: return TEXT("Clothing");
            case 7: return TEXT("Logbook");
            case 8: return TEXT("Options");
            default: return TEXT("Pause Menu");
        }
    }
}

void SAlbionOverlayWidget::Construct(const FArguments& InArgs)
{
    OnFrontEndAction = InArgs._OnFrontEndAction;
    OnPauseTabSelect = InArgs._OnPauseTabSelect;
    OnPauseRowHovered = InArgs._OnPauseRowHovered;
    OnPauseRowClicked = InArgs._OnPauseRowClicked;
    OnDisplayBoxAction = InArgs._OnDisplayBoxAction;
    OnOptionsPageAdjust = InArgs._OnOptionsPageAdjust;
    OnOptionsPageAction = InArgs._OnOptionsPageAction;
    OnBgfHitHovered = InArgs._OnBgfHitHovered;
    OnBgfHitClicked = InArgs._OnBgfHitClicked;
    OnBgfMouseWheel = InArgs._OnBgfMouseWheel;
    OnPauseBack = InArgs._OnPauseBack;
    OnPauseSave = InArgs._OnPauseSave;
    OnPauseResume = InArgs._OnPauseResume;
    OnCheatMenuOpen = InArgs._OnCheatMenuOpen;
    OnPressTitleStart = InArgs._OnPressTitleStart;
    OnSkipVideo = InArgs._OnSkipVideo;
    OnQuitRequested = InArgs._OnQuitRequested;

    VideoBrush.DrawAs = ESlateBrushDrawType::Image;
    VideoBrush.Tiling = ESlateBrushTileType::NoTile;
    LoadingArtBrush.DrawAs = ESlateBrushDrawType::Image;
    LoadingArtBrush.Tiling = ESlateBrushTileType::NoTile;

    // White-brush progress bar style so FillColorAndOpacity tints cleanly to crimson red
    HealthBarStyle = FCoreStyle::Get().GetWidgetStyle<FProgressBarStyle>("ProgressBar");
    ExpressionBarStyle = HealthBarStyle;
    if (const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("WhiteBrush"))
    {
        HealthBarStyle.BackgroundImage = *WhiteBrush;
        HealthBarStyle.BackgroundImage.TintColor = FSlateColor(FLinearColor(0.14f, 0.05f, 0.05f, 0.90f));
        HealthBarStyle.FillImage = *WhiteBrush;
        HealthBarStyle.FillImage.TintColor = FSlateColor(FLinearColor::White);

        ExpressionBarStyle.BackgroundImage = *WhiteBrush;
        ExpressionBarStyle.BackgroundImage.TintColor = FSlateColor(FLinearColor(0.10f, 0.09f, 0.06f, 0.90f));
        ExpressionBarStyle.FillImage = *WhiteBrush;
        ExpressionBarStyle.FillImage.TintColor = FSlateColor(FLinearColor(0.35f, 0.85f, 0.42f, 1.0f));
    }

    const FSlateFontInfo TitleFont = FCoreStyle::GetDefaultFontStyle("Bold", 28);
    const FSlateFontInfo SubFont   = FCoreStyle::GetDefaultFontStyle("Bold", 15);
    const FSlateFontInfo BodyFont  = FCoreStyle::GetDefaultFontStyle("Regular", 12);
    const FSlateFontInfo SmallFont = FCoreStyle::GetDefaultFontStyle("Regular", 10);

    const FLinearColor PanelBg(0.05f, 0.04f, 0.03f, 0.88f);
    const FLinearColor SubPanelBg(0.08f, 0.07f, 0.055f, 0.90f);
    const FLinearColor GoldAccent(0.94f, 0.80f, 0.42f, 1.0f);
    const FLinearColor CreamText(0.95f, 0.92f, 0.84f, 1.0f);
    const FLinearColor GreenAccent(0.60f, 0.92f, 0.62f, 1.0f);

    auto MakeMenuBtn = [&](const FString& Label, const FString& Action) -> TSharedRef<SWidget>
    {
        return SNew(SBox)
            .WidthOverride(280.0f)
            .HeightOverride(40.0f)
            .Padding(FMargin(0, 4))
            [
                SNew(SButton)
                .OnClicked(this, &SAlbionOverlayWidget::HandleActionClicked, Action)
                .HAlign(HAlign_Center)
                .VAlign(VAlign_Center)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(Label))
                    .Font(SubFont)
                    .ColorAndOpacity(CreamText)
                ]
            ];
    };

    TSharedRef<SHorizontalBox> PauseTabsRow = SNew(SHorizontalBox);
    struct FPauseTabDef { uint32 Id; const TCHAR* Label; };
    static const FPauseTabDef Tabs[] = {
        { 2, TEXT("Map") },
        { 3, TEXT("Abilities") },
        { 4, TEXT("Items") },
        { 5, TEXT("Weapons") },
        { 6, TEXT("Clothing") },
        { 7, TEXT("Logbook") },
        { 8, TEXT("Options") },
    };
    for (const FPauseTabDef& T : Tabs)
    {
        PauseTabsRow->AddSlot()
        .AutoWidth()
        .Padding(3, 0)
        [
            SNew(SButton)
            .IsEnabled(this, &SAlbionOverlayWidget::IsPauseTabEnabled, T.Id)
            .OnClicked(this, &SAlbionOverlayWidget::HandlePauseTabClicked, T.Id)
            [
                SNew(STextBlock)
                .Text(FText::FromString(T.Label))
                .Font(BodyFont)
                .ColorAndOpacity(this, &SAlbionOverlayWidget::GetPauseTabTextColor, T.Id)
            ]
        ];
    }

    ChildSlot
    [
        SNew(SOverlay)

        // 0. World-space projected runtime sprites/markers & Ranged Aim Reticule
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SAssignNew(WorldMarkersCanvas, SConstraintCanvas)
            .Visibility(this, &SAlbionOverlayWidget::GetWorldMarkersVisibility)
        ]

        // 0b. Original Fable II Gameface (.bgf + .fac + .bsg + .tex + .bft) in-game HUD canvas
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SAssignNew(BgfHudCanvas, SAlbionBgfHudCanvas)
            .Visibility(this, &SAlbionOverlayWidget::GetWorldMarkersVisibility)
        ]

        // 0c. Original Fable II Gameface full-screen presentations (Title, Main Menu, Pause Book, Options, Subscreens)
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SAssignNew(BgfScreenCanvas, SAlbionBgfHudCanvas)
            .bInteractive(true)
            .OnHitHovered(OnBgfHitHovered)
            .OnHitClicked(OnBgfHitClicked)
            .OnMouseWheelAction(OnBgfMouseWheel)
            .Visibility(this, &SAlbionOverlayWidget::GetBgfScreenVisibility)
        ]

        // 0d. Compact bottom-right utility strip while authentic Gameface Pause Book is open (keeps top cycler & book unobstructed)
        + SOverlay::Slot()
        .HAlign(HAlign_Right)
        .VAlign(VAlign_Bottom)
        .Padding(FMargin(0, 0, 12, 8))
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetBgfPauseUtilityVisibility)
            .BorderBackgroundColor(FLinearColor(0.04f, 0.03f, 0.025f, 0.65f))
            .Padding(FMargin(8, 4))
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
                [
                    SNew(SButton)
                    .OnClicked(this, &SAlbionOverlayWidget::HandlePauseBackClicked)
                    [
                        SNew(STextBlock)
                        .Text(this, &SAlbionOverlayWidget::GetPauseBackLabel)
                        .Font(SmallFont)
                        .ColorAndOpacity(CreamText)
                    ]
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
                [
                    SNew(SButton)
                    .Visibility(this, &SAlbionOverlayWidget::GetCheatButtonVisibility)
                    .OnClicked(this, &SAlbionOverlayWidget::HandleCheatMenuClicked)
                    [
                        SNew(STextBlock)
                        .Text(FText::FromString(TEXT("Cheat Menu")))
                        .Font(SmallFont)
                        .ColorAndOpacity(this, &SAlbionOverlayWidget::GetCheatButtonTextColor)
                    ]
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
                [
                    SNew(SButton)
                    .Visibility_Lambda([this]() -> EVisibility
                    {
                        const bool bSituational = (Snapshot.PauseScreenId == 21u || Snapshot.PauseScreenId == 22u || Snapshot.PauseScreenId == 28u);
                        return bSituational ? EVisibility::Collapsed : EVisibility::Visible;
                    })
                    .IsEnabled(this, &SAlbionOverlayWidget::IsSaveButtonEnabled)
                    .OnClicked(this, &SAlbionOverlayWidget::HandlePauseSaveClicked)
                    [
                        SNew(STextBlock)
                        .Text(FText::FromString(TEXT("Save Game")))
                        .Font(SmallFont)
                        .ColorAndOpacity(GreenAccent)
                    ]
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
                [
                    SNew(SButton)
                    .OnClicked(this, &SAlbionOverlayWidget::HandlePauseResumeClicked)
                    [
                        SNew(STextBlock)
                        .Text_Lambda([this]() -> FText
                        {
                            const bool bSituational = (Snapshot.PauseScreenId == 21u || Snapshot.PauseScreenId == 22u || Snapshot.PauseScreenId == 28u);
                            return FText::FromString(bSituational ? TEXT("Close") : TEXT("Resume"));
                        })
                        .Font(SmallFont)
                        .ColorAndOpacity(GoldAccent)
                    ]
                ]
            ]
        ]

        // 1. In-Game HUD (bottom-left vitals & HUD text feed)
        + SOverlay::Slot()
        .HAlign(HAlign_Left)
        .VAlign(VAlign_Bottom)
        .Padding(20)
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetInGameHudVisibility)
            .BorderBackgroundColor(PanelBg)
            .Padding(12)
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight()
                [
                    SNew(SBox).WidthOverride(260.0f).HeightOverride(14.0f)
                    .Visibility(this, &SAlbionOverlayWidget::GetSlateVitalsVisibility)
                    [
                        SNew(SProgressBar)
                        .Style(&HealthBarStyle)
                        .Percent(this, &SAlbionOverlayWidget::GetHealthPercent)
                        .FillColorAndOpacity(FLinearColor(0.78f, 0.14f, 0.14f, 1.0f))
                    ]
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)
                [
                    SNew(STextBlock)
                    .Visibility(this, &SAlbionOverlayWidget::GetSlateVitalsVisibility)
                    .Text(this, &SAlbionOverlayWidget::GetVitalsText)
                    .Font(BodyFont)
                    .ColorAndOpacity(GoldAccent)
                ]
                + SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 0)
                [
                    SNew(STextBlock)
                    .Text(this, &SAlbionOverlayWidget::GetHudFeedText)
                    .Font(SmallFont)
                    .ColorAndOpacity(CreamText)
                    .WrapTextAt(420.0f)
                ]
            ]
        ]

        // 1b. Runtime Guest TopBox Banner (quest objectives, tutorials, region prompts)
        + SOverlay::Slot()
        .HAlign(HAlign_Center)
        .VAlign(VAlign_Top)
        .Padding(FMargin(0, 56, 0, 0))
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetTopBoxVisibility)
            .BorderBackgroundColor(PanelBg)
            .Padding(FMargin(16, 10))
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
                [
                    SNew(STextBlock)
                    .Text(this, &SAlbionOverlayWidget::GetTopBoxTitleText)
                    .Font(SubFont)
                    .ColorAndOpacity(GoldAccent)
                ]
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 4, 0, 0)
                [
                    SNew(STextBlock)
                    .Text(this, &SAlbionOverlayWidget::GetTopBoxBodyText)
                    .Font(BodyFont)
                    .ColorAndOpacity(CreamText)
                    .WrapTextAt(560.0f)
                    .Justification(ETextJustify::Center)
                ]
            ]
        ]

        // 1c. Runtime Expression Timing Meter (bottom-center when active)
        + SOverlay::Slot()
        .HAlign(HAlign_Center)
        .VAlign(VAlign_Bottom)
        .Padding(FMargin(0, 0, 0, 32))
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetExpressionMeterVisibility)
            .BorderBackgroundColor(PanelBg)
            .Padding(FMargin(16, 10))
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 6)
                [
                    SNew(STextBlock)
                    .Text(this, &SAlbionOverlayWidget::GetExpressionHeaderText)
                    .Font(SmallFont)
                    .ColorAndOpacity(GoldAccent)
                ]
                + SVerticalBox::Slot().AutoHeight()
                [
                    SNew(SBox).WidthOverride(280.0f).HeightOverride(20.0f)
                    [
                        SAssignNew(ExpressionMeterCanvas, SConstraintCanvas)
                    ]
                ]
            ]
        ]

        // 1d. Runtime Quick Spell Wheel Readout (right-center when active)
        + SOverlay::Slot()
        .HAlign(HAlign_Right)
        .VAlign(VAlign_Center)
        .Padding(FMargin(0, 0, 20, 0))
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetSpellWheelVisibility)
            .BorderBackgroundColor(PanelBg)
            .Padding(12)
            [
                SNew(STextBlock)
                .Text(this, &SAlbionOverlayWidget::GetSpellWheelText)
                .Font(BodyFont)
                .ColorAndOpacity(GoldAccent)
            ]
        ]

        // 1e. Runtime Guest DisplayBox Modal Actions (bottom-center interactive confirm/cancel)
        + SOverlay::Slot()
        .HAlign(HAlign_Center)
        .VAlign(VAlign_Bottom)
        .Padding(FMargin(0, 0, 0, 96))
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetDisplayBoxVisibility)
            .BorderBackgroundColor(PanelBg)
            .Padding(FMargin(14, 10))
            [
                SNew(SHorizontalBox)
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 12, 0)
                [
                    SNew(STextBlock)
                    .Text(this, &SAlbionOverlayWidget::GetDisplayBoxPromptText)
                    .Font(BodyFont)
                    .ColorAndOpacity(GoldAccent)
                    .WrapTextAt(440.0f)
                ]
                + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0)
                [
                    SNew(SHorizontalBox)
                    .Visibility_Lambda([this]
                    {
                        return Snapshot.DisplayAdjusterValue.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
                    })
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        SNew(SButton)
                        .IsEnabled_Lambda([this] { return Snapshot.bDisplayAdjusterCanDecrease; })
                        .OnClicked(this, &SAlbionOverlayWidget::HandleDisplayBoxClicked, 29u)
                        [
                            SNew(STextBlock).Text(FText::FromString(TEXT("−"))).Font(BodyFont)
                        ]
                    ]
                    + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0)
                    [
                        SNew(STextBlock)
                        .Text_Lambda([this] { return FText::FromString(Snapshot.DisplayAdjusterValue); })
                        .Font(BodyFont)
                        .ColorAndOpacity(GoldAccent)
                    ]
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        SNew(SButton)
                        .IsEnabled_Lambda([this] { return Snapshot.bDisplayAdjusterCanIncrease; })
                        .OnClicked(this, &SAlbionOverlayWidget::HandleDisplayBoxClicked, 28u)
                        [
                            SNew(STextBlock).Text(FText::FromString(TEXT("+"))).Font(BodyFont)
                        ]
                    ]
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(4, 0)
                [
                    SNew(SButton)
                    .OnClicked(this, &SAlbionOverlayWidget::HandleDisplayBoxClicked, 46u)
                    [
                        SNew(STextBlock).Text(FText::FromString(FString::Printf(TEXT("Confirm %s"), FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ConfirmInteract_A, false)))).Font(BodyFont).ColorAndOpacity(GreenAccent)
                    ]
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(4, 0)
                [
                    SNew(SButton)
                    .Visibility_Lambda([this]
                    {
                        return Snapshot.DisplayAdjusterValue.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed;
                    })
                    .OnClicked(this, &SAlbionOverlayWidget::HandleDisplayBoxClicked, 36u)
                    [
                        SNew(STextBlock).Text(FText::FromString(TEXT("Dismiss"))).Font(BodyFont).ColorAndOpacity(CreamText)
                    ]
                ]
                + SHorizontalBox::Slot().AutoWidth().Padding(4, 0)
                [
                    SNew(SButton)
                    .OnClicked(this, &SAlbionOverlayWidget::HandleDisplayBoxClicked, 47u)
                    [
                        SNew(STextBlock).Text(FText::FromString(FString::Printf(TEXT("Cancel %s"), FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::MagicCancel_B, false)))).Font(BodyFont).ColorAndOpacity(CreamText)
                    ]
                ]
            ]
        ]

        // 2. Pause Menu bar + interactive scrollable guest subscreen panel
        + SOverlay::Slot()
        .HAlign(HAlign_Center)
        .VAlign(VAlign_Top)
        .Padding(FMargin(0, 56, 0, 0))
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetPauseBarVisibility)
            .BorderBackgroundColor(PanelBg)
            .Padding(14)
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 6)
                [
                    SNew(STextBlock)
                    .Text(this, &SAlbionOverlayWidget::GetPauseHeaderText)
                    .Font(SubFont)
                    .ColorAndOpacity(GoldAccent)
                ]
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 8)
                [
                    SNew(SHorizontalBox)
                    + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 8, 0)
                    [
                        SNew(SButton)
                        .OnClicked(this, &SAlbionOverlayWidget::HandlePauseBackClicked)
                        [
                            SNew(STextBlock)
                            .Text(this, &SAlbionOverlayWidget::GetPauseBackLabel)
                            .Font(BodyFont)
                            .ColorAndOpacity(CreamText)
                        ]
                    ]
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        PauseTabsRow
                    ]
                    + SHorizontalBox::Slot().AutoWidth().Padding(8, 0, 0, 0)
                    [
                        SNew(SButton)
                        .Visibility(this, &SAlbionOverlayWidget::GetCheatButtonVisibility)
                        .OnClicked(this, &SAlbionOverlayWidget::HandleCheatMenuClicked)
                        [
                            SNew(STextBlock)
                            .Text(FText::FromString(TEXT("Cheat Menu")))
                            .Font(BodyFont)
                            .ColorAndOpacity(this, &SAlbionOverlayWidget::GetCheatButtonTextColor)
                        ]
                    ]
                    + SHorizontalBox::Slot().AutoWidth().Padding(8, 0, 0, 0)
                    [
                        SNew(SButton)
                        .IsEnabled(this, &SAlbionOverlayWidget::IsSaveButtonEnabled)
                        .OnClicked(this, &SAlbionOverlayWidget::HandlePauseSaveClicked)
                        [
                            SNew(STextBlock)
                            .Text(FText::FromString(TEXT("Save Game")))
                            .Font(BodyFont)
                            .ColorAndOpacity(GreenAccent)
                        ]
                    ]
                    + SHorizontalBox::Slot().AutoWidth().Padding(4, 0, 0, 0)
                    [
                        SNew(SButton)
                        .OnClicked(this, &SAlbionOverlayWidget::HandlePauseResumeClicked)
                        [
                            SNew(STextBlock)
                            .Text(FText::FromString(TEXT("Resume")))
                            .Font(BodyFont)
                            .ColorAndOpacity(GoldAccent)
                        ]
                    ]
                ]
                + SVerticalBox::Slot().AutoHeight()
                [
                    SNew(SHorizontalBox)
                    // Left column: clickable/hoverable scrollable guest menu rows
                    + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 12, 0)
                    [
                        SNew(SBorder)
                        .BorderBackgroundColor(SubPanelBg)
                        .Padding(10)
                        [
                            SNew(SVerticalBox)
                            + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 6)
                            [
                                SNew(STextBlock)
                                .Text(this, &SAlbionOverlayWidget::GetPauseBreadcrumbText)
                                .Font(SmallFont)
                                .ColorAndOpacity(GoldAccent)
                            ]
                            + SVerticalBox::Slot().AutoHeight()
                            [
                                SNew(SBox)
                                .WidthOverride(360.0f)
                                .MaxDesiredHeight(360.0f)
                                [
                                    SAssignNew(PauseRowsScrollBox, SScrollBox)
                                ]
                            ]
                        ]
                    ]
                    // Right column: context-aware subscreen details + interactive Options sliders
                    + SHorizontalBox::Slot().AutoWidth()
                    [
                        SNew(SBorder)
                        .BorderBackgroundColor(SubPanelBg)
                        .Padding(10)
                        [
                            SNew(SBox)
                            .WidthOverride(380.0f)
                            [
                                SNew(SVerticalBox)
                                + SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 8)
                                [
                                    SAssignNew(OptionsControlsBox, SVerticalBox)
                                    .Visibility(this, &SAlbionOverlayWidget::GetOptionsControlsVisibility)
                                ]
                                + SVerticalBox::Slot().AutoHeight()
                                [
                                    SNew(STextBlock)
                                    .Text(this, &SAlbionOverlayWidget::GetPauseDetailText)
                                    .Font(SmallFont)
                                    .ColorAndOpacity(CreamText)
                                    .WrapTextAt(360.0f)
                                ]
                            ]
                        ]
                    ]
                ]
            ]
        ]

        // 3. Front-End Menu Overlay
        + SOverlay::Slot()
        .HAlign(HAlign_Center)
        .VAlign(VAlign_Center)
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetFrontEndVisibility)
            .BorderBackgroundColor(PanelBg)
            .Padding(28)
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 8)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(TEXT("OAKSHIELD")))
                    .Font(TitleFont)
                    .ColorAndOpacity(GoldAccent)
                ]
                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 0, 0, 16)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(TEXT("Unofficial Unreal Engine 5.7 front end for Fable 2: Return to Albion")))
                    .Font(BodyFont)
                    .ColorAndOpacity(CreamText)
                ]

                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
                [
                    SNew(SBox)
                    .Visibility(this, &SAlbionOverlayWidget::GetTitlePromptVisibility)
                    [
                        SNew(SButton)
                        .OnClicked(this, &SAlbionOverlayWidget::HandleTitleStartClicked)
                        .ContentPadding(FMargin(28, 12))
                        [
                            SNew(STextBlock)
                            .Text(FText::FromString(TEXT("Press Enter / Space / Click to Start")))
                            .Font(SubFont)
                            .ColorAndOpacity(GoldAccent)
                        ]
                    ]
                ]

                + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
                [
                    SNew(SVerticalBox)
                    .Visibility(this, &SAlbionOverlayWidget::GetMainMenuVisibility)
                    + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
                    [
                        MakeMenuBtn(TEXT("Load Game (Show Saves)"), TEXT("Load Game"))
                    ]
                    + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
                    [
                        MakeMenuBtn(TEXT("New Game (Boy)"), TEXT("New Game"))
                    ]
                    + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
                    [
                        MakeMenuBtn(TEXT("New Game (Girl)"), TEXT("New Game Female"))
                    ]
                    + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 6, 0, 2)
                    [
                        SAssignNew(SaveCardsBox, SVerticalBox)
                    ]
                    + SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0, 8, 0, 0)
                    [
                        SNew(SBox).WidthOverride(280.0f).HeightOverride(36.0f)
                        [
                            SNew(SButton)
                            .OnClicked(this, &SAlbionOverlayWidget::HandleQuitClicked)
                            .HAlign(HAlign_Center)
                            .VAlign(VAlign_Center)
                            [
                                SNew(STextBlock)
                                .Text(FText::FromString(TEXT("Exit Unreal Host")))
                                .Font(BodyFont)
                            ]
                        ]
                    ]
                ]
            ]
        ]

        // 3b. Guest Screen Fade Overlay (above HUD/FrontEnd, below Loading Screen & Bink Video)
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetScreenFadeVisibility)
            .BorderImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
            .BorderBackgroundColor(this, &SAlbionOverlayWidget::GetScreenFadeColor)
        ]

        + SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
        [
            SNew(SBorder)
            .Visibility_Lambda([this]
            {
                return Snapshot.TravelDestinationLabels.IsEmpty() || Snapshot.bLoadingScreen
                    ? EVisibility::Collapsed : EVisibility::Visible;
            })
            .BorderBackgroundColor(FLinearColor(0.10f, 0.065f, 0.035f, 0.97f))
            .Padding(18.0f)
            [
                SNew(SBox).MinDesiredWidth(300.0f).MaxDesiredHeight(440.0f)
                [
                    SNew(SVerticalBox)
                    + SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 10.0f)
                    [
                        SNew(STextBlock)
                        .Text_Lambda([this]
                        {
                            return Snapshot.TravelDestinationTitle.IsEmpty()
                                ? FText::FromString(TEXT("Choose a destination"))
                                : FText::FromString(Snapshot.TravelDestinationTitle);
                        })
                        .Font(SubFont)
                        .ColorAndOpacity(GoldAccent)
                    ]
                    + SVerticalBox::Slot().FillHeight(1.0f)
                    [
                        SNew(SScrollBox)
                        + SScrollBox::Slot()
                        [
                            SAssignNew(TravelDestinationsBox, SVerticalBox)
                        ]
                    ]
                ]
            ]
        ]

        // 4. Loading Screen Overlay (with runtime-decoded BNK loading art when available, fading smoothly with guest Loading.Fade)
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetLoadingVisibility)
            .BorderBackgroundColor_Lambda([this]() -> FSlateColor
            {
                const float A = FMath::Clamp(Snapshot.Loading.Fade, 0.0f, 1.0f);
                return FSlateColor(FLinearColor(0.0f, 0.0f, 0.0f, A));
            })
            .ColorAndOpacity_Lambda([this]() -> FLinearColor
            {
                const float A = FMath::Clamp(Snapshot.Loading.Fade, 0.0f, 1.0f);
                return FLinearColor(1.0f, 1.0f, 1.0f, A);
            })
            [
                SAssignNew(LoadingCanvas, SAlbionBgfHudCanvas)
            ]
        ]

        // 5. Fullscreen Bink Video Layer
        + SOverlay::Slot()
        .HAlign(HAlign_Fill)
        .VAlign(VAlign_Fill)
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetVideoVisibility)
            .BorderBackgroundColor(FLinearColor::Black)
            [
                SNew(SOverlay)
                + SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
                [
                    SNew(SImage).Image(this, &SAlbionOverlayWidget::GetVideoBrush)
                ]
                + SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Bottom).Padding(20)
                [
                    SNew(SButton)
                    .OnClicked(this, &SAlbionOverlayWidget::HandleSkipVideoClicked)
                    [
                        SNew(STextBlock)
                        .Text(this, &SAlbionOverlayWidget::GetVideoCaptionText)
                        .Font(BodyFont)
                        .ColorAndOpacity(GoldAccent)
                    ]
                ]
            ]
        ]

        // 6. Top-left Telemetry & Isolated Save Root Bar (opt-in only via F9 or -AlbionShowTelemetry; hidden in stock presentation)
        + SOverlay::Slot()
        .HAlign(HAlign_Left)
        .VAlign(VAlign_Top)
        .Padding(12)
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetTelemetryVisibility)
            .BorderBackgroundColor(FLinearColor(0.02f, 0.02f, 0.02f, 0.68f))
            .Padding(FMargin(10, 6))
            [
                SNew(SVerticalBox)
                + SVerticalBox::Slot().AutoHeight()
                [
                    SNew(STextBlock)
                    .Text(this, &SAlbionOverlayWidget::GetHeaderTelemetryText)
                    .Font(SmallFont)
                    .ColorAndOpacity(CreamText)
                ]
                + SVerticalBox::Slot().AutoHeight()
                [
                    SNew(STextBlock)
                    .Text(this, &SAlbionOverlayWidget::GetSaveRootText)
                    .Font(SmallFont)
                    .ColorAndOpacity(FLinearColor(0.58f, 0.88f, 0.58f, 1.0f))
                ]
            ]
        ]

        // 7. Controls Help Panel
        + SOverlay::Slot()
        .HAlign(HAlign_Right)
        .VAlign(VAlign_Top)
        .Padding(12)
        [
            SNew(SBorder)
            .Visibility(this, &SAlbionOverlayWidget::GetHelpVisibility)
            .BorderBackgroundColor(PanelBg)
            .Padding(12)
            [
                SNew(STextBlock)
                .Font(SmallFont)
                .ColorAndOpacity(CreamText)
                .Text(FText::FromString(FAlbionInputBindings::BuildControlsHelpText()))
            ]
        ]
    ];
}

void SAlbionOverlayWidget::UpdateSnapshot(const FAlbionUiSnapshot& InSnapshot)
{
    const bool bTravelLabelsChanged = Snapshot.TravelDestinationLabels != InSnapshot.TravelDestinationLabels;
    Snapshot = InSnapshot;
    if (bTravelLabelsChanged && TravelDestinationsBox.IsValid())
    {
        TravelDestinationsBox->ClearChildren();
        for (int32 Index = 0; Index < Snapshot.TravelDestinationLabels.Num(); ++Index)
        {
            TravelDestinationsBox->AddSlot().AutoHeight().Padding(0.0f, 2.0f)
            [
                SNew(SButton)
                .IsEnabled_Lambda([this, Index]
                {
                    return Index < 32 && (Snapshot.MenuBox.EnabledMask & (1u << Index)) != 0u;
                })
                .OnClicked_Lambda([this, Index]
                {
                    OnFrontEndAction.ExecuteIfBound(FString::Printf(TEXT("MenuBoxSelect:%d"), Index));
                    return HandleActionClicked(FString::Printf(TEXT("MenuBoxAnswer:%d"), Index + 1));
                })
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(Snapshot.TravelDestinationLabels[Index]))
                    .Font(FCoreStyle::GetDefaultFontStyle("Regular", 16))
                    .ColorAndOpacity_Lambda([this, Index]() -> FSlateColor
                    {
                        return Snapshot.MenuBox.Selected == Index ? FLinearColor(1.0f, 0.82f, 0.41f) : FLinearColor::White;
                    })
                ]
            ];
        }
    }
    if (Snapshot.VideoTexture)
    {
        VideoBrush.SetResourceObject(Snapshot.VideoTexture);
        VideoBrush.ImageSize = FVector2D(Snapshot.VideoTexture->GetSizeX(), Snapshot.VideoTexture->GetSizeY());
    }
    else
    {
        VideoBrush.SetResourceObject(nullptr);
    }

    if (Snapshot.LoadingArtTexture)
    {
        LoadingArtBrush.SetResourceObject(Snapshot.LoadingArtTexture);
        LoadingArtBrush.ImageSize = FVector2D(Snapshot.LoadingArtTexture->GetSizeX(), Snapshot.LoadingArtTexture->GetSizeY());
    }
    else
    {
        LoadingArtBrush.SetResourceObject(nullptr);
    }

    if (BgfHudCanvas.IsValid())
    {
        BgfHudCanvas->SetQuads(Snapshot.BgfHudQuads);
    }
    if (LoadingCanvas.IsValid())
    {
        LoadingCanvas->SetQuads(Snapshot.bLoadingScreen ? Snapshot.LoadingQuads : TArray<FAlbionBgfDrawQuad>());
    }
    if (BgfScreenCanvas.IsValid())
    {
        BgfScreenCanvas->SetQuads(Snapshot.BgfScreenQuads);
        BgfScreenCanvas->SetHitRects(Snapshot.BgfScreenHitRects);
    }

    // Rebuild projected world-space markers & ranged aim reticule canvas when active positions/content change
    if (WorldMarkersCanvas.IsValid())
    {
        const bool bShowWorldLayer = Snapshot.bInGame && !Snapshot.bPauseMenuOpen && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo;
        FString WSig;
        if (bShowWorldLayer)
        {
            WSig = FString::Printf(TEXT("R:%d:%d:%d:%d:%u:%p|M:%d|"),
                Snapshot.bReticuleActive ? 1 : 0,
                FMath::RoundToInt(Snapshot.ReticuleNormX * 400.0f),
                FMath::RoundToInt(Snapshot.ReticuleNormY * 400.0f),
                FMath::RoundToInt(Snapshot.ReticuleProgress * 40.0f),
                Snapshot.ReticuleMode,
                Snapshot.ReticulePetalTexture,
                Snapshot.WorldMarkers.Num());
            for (const FAlbionProjectedWorldMarker& M : Snapshot.WorldMarkers)
            {
                WSig += FString::Printf(TEXT("%d,%d,%d,%s,%s,%p,%d;"),
                    FMath::RoundToInt(M.NormX * 320.0f),
                    FMath::RoundToInt(M.NormY * 320.0f),
                    M.bPooled ? 1 : 0,
                    *M.Title,
                    *M.Opinion,
                    M.IconTexture,
                    FMath::RoundToInt(M.HoldProgress * 50.0f));
            }
        }

        if (WSig != LastWorldMarkersSig)
        {
            LastWorldMarkersSig = WSig;
            WorldMarkersCanvas->ClearChildren();
            MarkerBrushes.Reset();

            if (bShowWorldLayer)
            {
                const FSlateFontInfo MarkerTitleFont = FCoreStyle::GetDefaultFontStyle("Bold", 10);
                const FSlateFontInfo MarkerSubFont   = FCoreStyle::GetDefaultFontStyle("Regular", 9);
                const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("WhiteBrush");

                for (const FAlbionProjectedWorldMarker& M : Snapshot.WorldMarkers)
                {
                    // When authentic hud.bgf is rendering FillWorldIcon natively (HoldMeter ring + PC keycap + .bft title),
                    // skip the duplicate synthetic Slate box for the hold prompt.
                    if (M.HoldProgress >= 0.0f && Snapshot.bBgfHudReady)
                    {
                        continue;
                    }
                    TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
                    if (M.IconTexture)
                    {
                        TSharedPtr<FSlateBrush> Brush = MakeShared<FSlateBrush>();
                        Brush->DrawAs = ESlateBrushDrawType::Image;
                        Brush->SetResourceObject(M.IconTexture);
                        // World-icon art is 64x64 with wide transparent padding; draw near native size
                        // scaled by the guest's own tween so the glyph itself reads at ~20-35 px.
                        const float IconPx = FMath::Clamp(64.0f * M.Scale, 40.0f, 96.0f);
                        Brush->ImageSize = FVector2D(IconPx, IconPx);
                        MarkerBrushes.Add(Brush);
                        Box->AddSlot().AutoHeight().HAlign(HAlign_Center)
                        [
                            SNew(SImage)
                            .Image(Brush.Get())
                            .ColorAndOpacity(FLinearColor(M.Color.R, M.Color.G, M.Color.B, FMath::Clamp(M.Color.A, 0.45f, 1.0f)))
                        ];
                    }
                    if (!M.Title.IsEmpty())
                    {
                        const FLinearColor PillBg = M.bPooled
                            ? FLinearColor(0.14f, 0.11f, 0.04f, 0.88f)
                            : FLinearColor(0.03f, 0.03f, 0.03f, 0.72f * FMath::Clamp(M.Color.A, 0.4f, 1.0f));
                        const FLinearColor PillFg = M.bPooled
                            ? FLinearColor(0.98f, 0.88f, 0.48f, 1.0f)
                            : FLinearColor(M.Color.R, M.Color.G, M.Color.B, FMath::Clamp(M.Color.A, 0.45f, 1.0f));
                        Box->AddSlot().AutoHeight().HAlign(HAlign_Center)
                        [
                            SNew(SBorder)
                            .BorderBackgroundColor(PillBg)
                            .Padding(M.bPooled ? FMargin(8, 3) : FMargin(5, 1))
                            [
                                SNew(STextBlock)
                                .Text(FText::FromString(M.Title))
                                .Font(MarkerTitleFont)
                                .ColorAndOpacity(PillFg)
                            ]
                        ];
                    }
                    if (M.HoldProgress >= 0.0f && WhiteBrush)
                    {
                        // Stock hold prompt ring, drawn as a fill bar under the key label (host layout; the guest only states the fraction).
                        const float Frac = FMath::Clamp(M.HoldProgress, 0.0f, 1.0f);
                        Box->AddSlot().AutoHeight().HAlign(HAlign_Center).Padding(0, 3, 0, 0)
                        [
                            SNew(SBox).WidthOverride(96.0f).HeightOverride(6.0f)
                            [
                                SNew(SOverlay)
                                + SOverlay::Slot()
                                [ SNew(SImage).Image(WhiteBrush).ColorAndOpacity(FLinearColor(0.03f, 0.03f, 0.03f, 0.80f)) ]
                                + SOverlay::Slot().HAlign(HAlign_Left)
                                [
                                    SNew(SBox).WidthOverride(FMath::Max(1.0f, 96.0f * Frac)).HeightOverride(6.0f)
                                    [ SNew(SImage).Image(WhiteBrush).ColorAndOpacity(FLinearColor(0.98f, 0.82f, 0.30f, 1.0f)) ]
                                ]
                            ]
                        ];
                    }
                    if (!M.Opinion.IsEmpty())
                    {
                        Box->AddSlot().AutoHeight().HAlign(HAlign_Center)
                        [
                            SNew(SBorder)
                            .BorderBackgroundColor(FLinearColor(0.03f, 0.03f, 0.03f, 0.55f * FMath::Clamp(M.Color.A, 0.4f, 1.0f)))
                            .Padding(FMargin(4, 1))
                            [
                                SNew(STextBlock)
                                .Text(FText::FromString(M.Opinion))
                                .Font(MarkerSubFont)
                                .ColorAndOpacity(FLinearColor(0.96f, 0.89f, 0.64f, FMath::Clamp(M.Color.A, 0.45f, 1.0f)))
                            ]
                        ];
                    }

                    WorldMarkersCanvas->AddSlot()
                    .Anchors(FAnchors(M.NormX, M.NormY))
                    .Alignment(FVector2D(0.5f, 0.5f))
                    .AutoSize(true)
                    [
                        Box
                    ];
                }

                if (Snapshot.bReticuleActive && WhiteBrush)
                {
                    // Fable 2 sub_82179778: 4 petals contracting from outer radius toward aim point as lock builds (0..1)
                    const float Prog = FMath::Clamp(Snapshot.ReticuleProgress, 0.0f, 1.0f);
                    const float Span = FMath::Lerp(58.0f, 22.0f, Prog);
                    const FLinearColor RetCol(
                        FMath::Clamp(Snapshot.ReticuleColor.R, 0.25f, 1.0f),
                        FMath::Clamp(Snapshot.ReticuleColor.G, 0.25f, 1.0f),
                        FMath::Clamp(Snapshot.ReticuleColor.B, 0.25f, 1.0f),
                        FMath::Clamp(Snapshot.ReticuleColor.A, 0.65f, 1.0f));

                    TSharedPtr<FSlateBrush> PetalBrush;
                    if (Snapshot.ReticulePetalTexture)
                    {
                        PetalBrush = MakeShared<FSlateBrush>();
                        PetalBrush->DrawAs = ESlateBrushDrawType::Image;
                        PetalBrush->SetResourceObject(Snapshot.ReticulePetalTexture);
                        PetalBrush->ImageSize = FVector2D(18.0f, 18.0f);
                        MarkerBrushes.Add(PetalBrush);
                    }

                    WorldMarkersCanvas->AddSlot()
                    .Anchors(FAnchors(Snapshot.ReticuleNormX, Snapshot.ReticuleNormY))
                    .Alignment(FVector2D(0.5f, 0.5f))
                    .AutoSize(true)
                    [
                        SNew(SBox)
                        .WidthOverride(Span)
                        .HeightOverride(Span)
                        [
                            SNew(SOverlay)
                            + SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Top)
                            [
                                SNew(SBox).WidthOverride(14.0f).HeightOverride(3.0f)
                                [ SNew(SImage).Image(WhiteBrush).ColorAndOpacity(RetCol) ]
                            ]
                            + SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Bottom)
                            [
                                SNew(SBox).WidthOverride(14.0f).HeightOverride(3.0f)
                                [ SNew(SImage).Image(WhiteBrush).ColorAndOpacity(RetCol) ]
                            ]
                            + SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Center)
                            [
                                SNew(SBox).WidthOverride(3.0f).HeightOverride(14.0f)
                                [ SNew(SImage).Image(WhiteBrush).ColorAndOpacity(RetCol) ]
                            ]
                            + SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Center)
                            [
                                SNew(SBox).WidthOverride(3.0f).HeightOverride(14.0f)
                                [ SNew(SImage).Image(WhiteBrush).ColorAndOpacity(RetCol) ]
                            ]
                            + SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
                            [
                                PetalBrush.IsValid()
                                    ? StaticCastSharedRef<SWidget>(SNew(SImage).Image(PetalBrush.Get()).ColorAndOpacity(RetCol))
                                    : StaticCastSharedRef<SWidget>(SNew(SBox).WidthOverride(5.0f).HeightOverride(5.0f)
                                        [ SNew(SImage).Image(WhiteBrush).ColorAndOpacity(RetCol) ])
                            ]
                        ]
                    ];
                }
            }
        }
    }

    // Rebuild Expression Timing Meter canvas (track + sweet-spot band + moving pip needle)
    if (ExpressionMeterCanvas.IsValid())
    {
        const bool bShowExpr = Snapshot.bInGame && !Snapshot.bPauseMenuOpen && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo && Snapshot.bExpressionMeterUp;
        const FString ESig = bShowExpr
            ? FString::Printf(TEXT("1|%d|%d|%d|%d|%d"),
                Snapshot.bExpressionPipRunning ? 1 : 0,
                FMath::RoundToInt(Snapshot.ExpressionPipPos * 200.0f),
                FMath::RoundToInt(Snapshot.ExpressionFillPos * 200.0f),
                FMath::RoundToInt(Snapshot.ExpressionFillSize * 200.0f),
                Snapshot.ExpressionBand)
            : TEXT("0");
        if (ESig != LastExpressionMeterSig)
        {
            LastExpressionMeterSig = ESig;
            ExpressionMeterCanvas->ClearChildren();
            if (bShowExpr)
            {
                if (const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("WhiteBrush"))
                {
                    // Full dark track
                    ExpressionMeterCanvas->AddSlot()
                    .Anchors(FAnchors(0.0f, 0.15f, 1.0f, 0.85f))
                    .Offset(FMargin(0.0f))
                    [
                        SNew(SImage)
                        .Image(WhiteBrush)
                        .ColorAndOpacity(FLinearColor(0.12f, 0.11f, 0.09f, 0.95f))
                    ];

                    // Sweet spot zone (guest ExpressionFillPos +/- ExpressionFillSize*0.5; default center band if size unset)
                    const float FillWidth = (Snapshot.ExpressionFillSize > 0.01f)
                        ? FMath::Clamp(Snapshot.ExpressionFillSize, 0.04f, 0.95f)
                        : 0.22f;
                    const float FillCenter = (Snapshot.ExpressionFillSize > 0.01f)
                        ? FMath::Clamp(Snapshot.ExpressionFillPos, 0.0f, 1.0f)
                        : 0.50f;
                    const float ZoneMin = FMath::Clamp(FillCenter - FillWidth * 0.5f, 0.0f, 1.0f);
                    const float ZoneMax = FMath::Clamp(FillCenter + FillWidth * 0.5f, 0.0f, 1.0f);
                    const FLinearColor BandCol = (Snapshot.ExpressionBand == 2)
                        ? FLinearColor(0.88f, 0.22f, 0.18f, 0.92f)
                        : (Snapshot.ExpressionBand == 1)
                            ? FLinearColor(0.95f, 0.78f, 0.20f, 0.92f)
                            : FLinearColor(0.24f, 0.82f, 0.34f, 0.92f);

                    ExpressionMeterCanvas->AddSlot()
                    .Anchors(FAnchors(ZoneMin, 0.18f, ZoneMax, 0.82f))
                    .Offset(FMargin(0.0f))
                    [
                        SNew(SImage)
                        .Image(WhiteBrush)
                        .ColorAndOpacity(BandCol)
                    ];

                    // Moving Pip cursor (0..1)
                    const float PipNorm = FMath::Clamp(Snapshot.ExpressionPipPos, 0.0f, 1.0f);
                    const bool bInSweetSpot = (PipNorm >= ZoneMin && PipNorm <= ZoneMax);
                    const FLinearColor PipCol = bInSweetSpot
                        ? FLinearColor(1.0f, 0.96f, 0.62f, 1.0f)
                        : FLinearColor(0.98f, 0.98f, 0.98f, 1.0f);
                    ExpressionMeterCanvas->AddSlot()
                    .Anchors(FAnchors(PipNorm, 0.5f))
                    .Alignment(FVector2D(0.5f, 0.5f))
                    .AutoSize(true)
                    [
                        SNew(SBox).WidthOverride(6.0f).HeightOverride(20.0f)
                        [
                            SNew(SImage)
                            .Image(WhiteBrush)
                            .ColorAndOpacity(PipCol)
                        ]
                    ];
                }
            }
        }
    }

    // Rebuild interactive Options Sliders & Pickboxes controls when on Pause Tab 8 (Options)
    if (OptionsControlsBox.IsValid())
    {
        const bool bShowOpts = Snapshot.bPauseMenuOpen && !Snapshot.bCheatMenuOpen && Snapshot.PauseTab == 8u;
        FString OptSig = TEXT("off");
        if (bShowOpts)
        {
            const float LiveGamma  = (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 2 && Snapshot.OptionsPage.Values.IsValidIndex(0))
                ? Snapshot.OptionsPage.Values[0] : Snapshot.OptionsSliders.Gamma;
            const float LiveSfx    = (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 3 && Snapshot.OptionsPage.Values.IsValidIndex(0))
                ? Snapshot.OptionsPage.Values[0] : Snapshot.OptionsSliders.Sfx;
            const float LiveMusic  = (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 3 && Snapshot.OptionsPage.Values.IsValidIndex(1))
                ? Snapshot.OptionsPage.Values[1] : Snapshot.OptionsSliders.Music;
            const float LiveSpeech = (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 3 && Snapshot.OptionsPage.Values.IsValidIndex(2))
                ? Snapshot.OptionsPage.Values[2] : Snapshot.OptionsSliders.Speech;
            const int32 LiveSpk    = (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 3 && Snapshot.OptionsPage.Indices.IsValidIndex(3))
                ? Snapshot.OptionsPage.Indices[3] : Snapshot.OptionsSliders.Speaker;
            const int32 Cursor     = Snapshot.bOptionsPageOpen ? Snapshot.OptionsPage.Cursor : -1;

            OptSig = FString::Printf(TEXT("on|%d|%d|%d|%d|%d|%d|%d|%d|%d"),
                Snapshot.bOptionsPageOpen ? 1 : 0,
                Snapshot.ActiveOptionsPage,
                Cursor,
                Snapshot.OptionsSliders.bValid ? 1 : 0,
                FMath::RoundToInt(LiveGamma * 100.0f),
                FMath::RoundToInt(LiveSfx * 100.0f),
                FMath::RoundToInt(LiveMusic * 100.0f),
                FMath::RoundToInt(LiveSpeech * 100.0f),
                LiveSpk);
            if (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 0)
            {
                for (int32 idx : Snapshot.OptionsPage.Indices) OptSig += FString::Printf(TEXT(":%d"), idx);
            }
            else if (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 1 && Snapshot.OptionsPage.Indices.IsValidIndex(0))
            {
                OptSig += FString::Printf(TEXT(":c%d"), Snapshot.OptionsPage.Indices[0]);
            }

            if (OptSig != LastOptionsControlsSig)
            {
                LastOptionsControlsSig = OptSig;
                OptionsControlsBox->ClearChildren();

                const FSlateFontInfo HdrFont  = FCoreStyle::GetDefaultFontStyle("Bold", 11);
                const FSlateFontInfo RowFont  = FCoreStyle::GetDefaultFontStyle("Regular", 10);
                const FSlateFontInfo SelFont  = FCoreStyle::GetDefaultFontStyle("Bold", 10);
                const FLinearColor GoldCol(0.96f, 0.82f, 0.38f, 1.0f);
                const FLinearColor CreamCol(0.94f, 0.91f, 0.85f, 1.0f);
                const FLinearColor GreenCol(0.55f, 0.92f, 0.58f, 1.0f);

                const TCHAR* PageName = (Snapshot.ActiveOptionsPage == 0) ? TEXT("Game Page")
                    : (Snapshot.ActiveOptionsPage == 1) ? TEXT("Controls Page")
                    : (Snapshot.ActiveOptionsPage == 2) ? TEXT("Video Page")
                    : (Snapshot.ActiveOptionsPage == 3) ? TEXT("Audio Page")
                    : TEXT("Committed Sliders");

                OptionsControlsBox->AddSlot().AutoHeight().Padding(0, 0, 0, 4)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(FString::Printf(TEXT("INTERACTIVE OPTIONS (%s%s)"),
                        PageName, Snapshot.bOptionsPageOpen ? TEXT(" - LIVE") : TEXT(""))))
                    .Font(HdrFont)
                    .ColorAndOpacity(GoldCol)
                ];

                auto AddSliderRow = [&](const TCHAR* Label, int32 PageIdx, int32 RowIdx, float Val)
                {
                    const bool bActiveRow = Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == PageIdx && Cursor == RowIdx;
                    const float Clamped = FMath::Clamp(Val, 0.0f, 1.0f);
                    OptionsControlsBox->AddSlot().AutoHeight().Padding(0, 2)
                    [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                        [
                            SNew(SBox).WidthOverride(74.0f)
                            [
                                SNew(STextBlock)
                                .Text(FText::FromString(FString::Printf(TEXT("%s%s"), bActiveRow ? TEXT("> ") : TEXT("  "), Label)))
                                .Font(bActiveRow ? SelFont : RowFont)
                                .ColorAndOpacity(bActiveRow ? GoldCol : CreamCol)
                            ]
                        ]
                        + SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
                        [
                            SNew(SButton)
                            .ContentPadding(FMargin(6, 1))
                            .OnClicked(this, &SAlbionOverlayWidget::HandleOptionsAdjustClicked, PageIdx, RowIdx, -1)
                            [ SNew(STextBlock).Text(FText::FromString(TEXT("-"))).Font(SelFont).ColorAndOpacity(CreamCol) ]
                        ]
                        + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).Padding(4, 0)
                        [
                            SNew(SBox).HeightOverride(12.0f)
                            [
                                // Bar plus 20 transparent click segments: clicking segment k sets the value to
                                // (k+1)/20 by sending the matching number of guest +/- steps (guest step = 0.05).
                                SNew(SOverlay)
                                + SOverlay::Slot()
                                [
                                    SNew(SProgressBar)
                                    .Style(&ExpressionBarStyle)
                                    .Percent(Clamped)
                                    .FillColorAndOpacity(bActiveRow ? GoldCol : FLinearColor(0.58f, 0.78f, 0.94f, 1.0f))
                                ]
                                + SOverlay::Slot()
                                [
                                    MakeOptionsClickStrip(PageIdx, RowIdx, Clamped)
                                ]
                            ]
                        ]
                        + SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
                        [
                            SNew(SButton)
                            .ContentPadding(FMargin(6, 1))
                            .OnClicked(this, &SAlbionOverlayWidget::HandleOptionsAdjustClicked, PageIdx, RowIdx, 1)
                            [ SNew(STextBlock).Text(FText::FromString(TEXT("+"))).Font(SelFont).ColorAndOpacity(CreamCol) ]
                        ]
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0, 0, 0)
                        [
                            SNew(SBox).WidthOverride(38.0f)
                            [
                                SNew(STextBlock)
                                .Text(FText::FromString(FString::Printf(TEXT("%3d%%"), FMath::RoundToInt(Clamped * 100.0f))))
                                .Font(RowFont)
                                .ColorAndOpacity(GoldCol)
                            ]
                        ]
                    ];
                };

                auto AddPickboxRow = [&](const TCHAR* Label, int32 PageIdx, int32 RowIdx, const FString& ChoiceText)
                {
                    const bool bActiveRow = Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == PageIdx && Cursor == RowIdx;
                    OptionsControlsBox->AddSlot().AutoHeight().Padding(0, 2)
                    [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
                        [
                            SNew(SBox).WidthOverride(112.0f)
                            [
                                SNew(STextBlock)
                                .Text(FText::FromString(FString::Printf(TEXT("%s%s"), bActiveRow ? TEXT("> ") : TEXT("  "), Label)))
                                .Font(bActiveRow ? SelFont : RowFont)
                                .ColorAndOpacity(bActiveRow ? GoldCol : CreamCol)
                            ]
                        ]
                        + SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
                        [
                            SNew(SButton)
                            .ContentPadding(FMargin(5, 1))
                            .OnClicked(this, &SAlbionOverlayWidget::HandleOptionsAdjustClicked, PageIdx, RowIdx, -1)
                            [ SNew(STextBlock).Text(FText::FromString(TEXT("<"))).Font(SelFont).ColorAndOpacity(CreamCol) ]
                        ]
                        + SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center).HAlign(HAlign_Center).Padding(4, 0)
                        [
                            SNew(STextBlock).Text(FText::FromString(ChoiceText)).Font(RowFont).ColorAndOpacity(GoldCol)
                        ]
                        + SHorizontalBox::Slot().AutoWidth().Padding(2, 0)
                        [
                            SNew(SButton)
                            .ContentPadding(FMargin(5, 1))
                            .OnClicked(this, &SAlbionOverlayWidget::HandleOptionsAdjustClicked, PageIdx, RowIdx, 1)
                            [ SNew(STextBlock).Text(FText::FromString(TEXT(">"))).Font(SelFont).ColorAndOpacity(CreamCol) ]
                        ]
                    ];
                };

                static const TCHAR* SpeakerNames[3] = { TEXT("TV"), TEXT("Hi-Fi"), TEXT("Surround") };
                const FString SpkStr = (LiveSpk >= 0 && LiveSpk < 3) ? SpeakerNames[LiveSpk] : FString::Printf(TEXT("#%d"), LiveSpk);

                if (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 0)
                {
                    static const TCHAR* CrumbNames[5] = { TEXT("Off"), TEXT("Low"), TEXT("Medium"), TEXT("High"), TEXT("Very High") };
                    static const TCHAR* OrbNames[3]   = { TEXT("Off"), TEXT("Friends"), TEXT("All") };
                    auto IdxAt = [&](int32 r) { return Snapshot.OptionsPage.Indices.IsValidIndex(r) ? Snapshot.OptionsPage.Indices[r] : -1; };
                    AddPickboxRow(TEXT("Subtitles"), 0, 0, IdxAt(0) != 0 ? TEXT("On") : TEXT("Off"));
                    const int32 Cr = IdxAt(1);
                    AddPickboxRow(TEXT("Breadcrumb"), 0, 1, (Cr >= 0 && Cr < 5) ? CrumbNames[Cr] : TEXT("-"));
                    AddPickboxRow(TEXT("Tutorials"), 0, 2, IdxAt(2) != 0 ? TEXT("On") : TEXT("Off"));
                    const int32 Ob = IdxAt(3);
                    AddPickboxRow(TEXT("Orbs"), 0, 3, (Ob >= 0 && Ob < 3) ? OrbNames[Ob] : TEXT("-"));
                    AddPickboxRow(TEXT("Auto-Join"), 0, 4, IdxAt(4) != 0 ? TEXT("On") : TEXT("Off"));
                }
                else if (Snapshot.bOptionsPageOpen && Snapshot.ActiveOptionsPage == 1)
                {
                    const int32 Inv = Snapshot.OptionsPage.Indices.IsValidIndex(0) ? Snapshot.OptionsPage.Indices[0] : (Snapshot.GameOptions.bInvertCamera ? 1 : 0);
                    AddPickboxRow(TEXT("Invert Cam"), 1, 0, Inv != 0 ? TEXT("On") : TEXT("Off"));
                }
                else
                {
                    AddSliderRow(TEXT("Gamma"),  2, 0, LiveGamma);
                    AddSliderRow(TEXT("SFX"),    3, 0, LiveSfx);
                    AddSliderRow(TEXT("Music"),  3, 1, LiveMusic);
                    AddSliderRow(TEXT("Speech"), 3, 2, LiveSpeech);
                    AddPickboxRow(TEXT("Speaker"), 3, 3, SpkStr);
                }

                if (Snapshot.bOptionsPageOpen)
                {
                    OptionsControlsBox->AddSlot().AutoHeight().Padding(0, 6, 0, 0)
                    [
                        SNew(SHorizontalBox)
                        + SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
                        [
                            SNew(SButton)
                            .ContentPadding(FMargin(10, 3))
                            .OnClicked(this, &SAlbionOverlayWidget::HandleOptionsActionClicked, 36u)
                            [ SNew(STextBlock).Text(FText::FromString(TEXT("Apply (A)"))).Font(SelFont).ColorAndOpacity(GreenCol) ]
                        ]
                        + SHorizontalBox::Slot().AutoWidth()
                        [
                            SNew(SButton)
                            .ContentPadding(FMargin(10, 3))
                            .OnClicked(this, &SAlbionOverlayWidget::HandleOptionsActionClicked, 37u)
                            [ SNew(STextBlock).Text(FText::FromString(TEXT("Revert (B)"))).Font(RowFont).ColorAndOpacity(CreamCol) ]
                        ]
                    ];
                }
            }
        }
        else if (LastOptionsControlsSig != OptSig)
        {
            LastOptionsControlsSig = OptSig;
            OptionsControlsBox->ClearChildren();
        }
    }

    if (SaveCardsBox.IsValid() && Snapshot.SaveCards.Num() != LastSaveCardCount)
    {
        LastSaveCardCount = Snapshot.SaveCards.Num();
        SaveCardsBox->ClearChildren();
        for (const FAlbionSaveCard& Card : Snapshot.SaveCards)
        {
            const FString Label = FString::Printf(TEXT("Load Save #%d: %s"), Card.Index + 1, *Card.Description);
            const FString Action = FString::Printf(TEXT("LoadSave:%d"), Card.Index);
            SaveCardsBox->AddSlot()
            .AutoHeight()
            .HAlign(HAlign_Center)
            .Padding(0, 3)
            [
                SNew(SBox).WidthOverride(280.0f).HeightOverride(36.0f)
                [
                    SNew(SButton)
                    .OnClicked(this, &SAlbionOverlayWidget::HandleActionClicked, Action)
                    .HAlign(HAlign_Center)
                    .VAlign(VAlign_Center)
                    [
                        SNew(STextBlock)
                        .Text(FText::FromString(Label))
                        .Font(FCoreStyle::GetDefaultFontStyle("Regular", 11))
                    ]
                ]
            ];
        }
    }

    // Rebuild interactive Pause subscreen guest menu rows when hierarchy/selection changes
    if (PauseRowsScrollBox.IsValid() && Snapshot.bPauseMenuOpen)
    {
        FString Sig = FString::Printf(TEXT("%d|%u|%u|%s|%d|"),
            Snapshot.bCheatMenuOpen ? 1 : 0, Snapshot.PauseTab, Snapshot.PauseScreenId, *Snapshot.PauseBreadcrumb, Snapshot.VisiblePauseRows.Num());
        for (const FAlbionVisiblePauseRow& R : Snapshot.VisiblePauseRows)
        {
            Sig += FString::Printf(TEXT("%d:%d:%d:%s;"),
                R.RawRowIndex, R.bIsSelected ? 1 : 0, R.bIsFolder ? 1 : 0, *R.Label);
        }

        if (Sig != LastPauseRowsSig)
        {
            LastPauseRowsSig = Sig;
            PauseRowsScrollBox->ClearChildren();

            const FSlateFontInfo RowFont = FCoreStyle::GetDefaultFontStyle("Regular", 11);
            const FSlateFontInfo SelFont = FCoreStyle::GetDefaultFontStyle("Bold", 11);
            const FLinearColor GoldAccent(0.98f, 0.82f, 0.36f, 1.0f);
            const FLinearColor CreamText(0.93f, 0.91f, 0.85f, 1.0f);
            const FLinearColor DimText(0.60f, 0.58f, 0.54f, 1.0f);
            const FLinearColor SelBg(0.28f, 0.22f, 0.10f, 0.92f);
            const FLinearColor NormalBg(0.11f, 0.10f, 0.08f, 0.72f);

            if (Snapshot.VisiblePauseRows.Num() == 0)
            {
                PauseRowsScrollBox->AddSlot().Padding(2)
                [
                    SNew(STextBlock)
                    .Text(FText::FromString(Snapshot.bCheatMenuOpen
                        ? TEXT("Loading F2MOD Cheat Menu rows from guest Lua...")
                        : FString::Printf(
                            TEXT("Guest Screen #%u (%s)\nClick tabs above, Save Game, or <- Back."),
                            Snapshot.PauseScreenId, GetPauseTabName(Snapshot.PauseTab))))
                    .Font(RowFont)
                    .ColorAndOpacity(DimText)
                ];
            }
            else
            {
                if (Snapshot.PauseFolderDepth > 0)
                {
                    PauseRowsScrollBox->AddSlot().Padding(0, 1)
                    [
                        SNew(SButton)
                        .ButtonColorAndOpacity(FLinearColor(0.18f, 0.14f, 0.09f, 0.85f))
                        .OnClicked(this, &SAlbionOverlayWidget::HandlePauseBackClicked)
                        .ContentPadding(FMargin(8, 3))
                        [
                            SNew(STextBlock)
                            .Text(FText::FromString(TEXT("<- .. (Up a Folder)")))
                            .Font(RowFont)
                            .ColorAndOpacity(GoldAccent)
                        ]
                    ];
                }

                for (const FAlbionVisiblePauseRow& R : Snapshot.VisiblePauseRows)
                {
                    FString Prefix = R.bIsSelected ? TEXT("> ") : TEXT("  ");
                    FString Suffix = R.bIsFolder ? TEXT("  >") : TEXT("");
                    const FString Display = Prefix + R.Label + Suffix;

                    PauseRowsScrollBox->AddSlot().Padding(0, 1)
                    [
                        SNew(SButton)
                        .IsEnabled(R.bIsEnabled)
                        .ButtonColorAndOpacity(R.bIsSelected ? SelBg : NormalBg)
                        .ContentPadding(FMargin(8, 3))
                        .OnHovered(this, &SAlbionOverlayWidget::HandlePauseRowHovered, R.RawRowIndex)
                        .OnClicked(this, &SAlbionOverlayWidget::HandlePauseRowClicked, R.RawRowIndex)
                        [
                            SNew(STextBlock)
                            .Text(FText::FromString(Display))
                            .Font(R.bIsSelected ? SelFont : RowFont)
                            .ColorAndOpacity(R.bIsSelected ? GoldAccent : (R.bIsEnabled ? CreamText : DimText))
                        ]
                    ];
                }
            }
        }
    }
}

EVisibility SAlbionOverlayWidget::GetVideoVisibility() const
{
    return (Snapshot.bPlayingVideo && Snapshot.VideoTexture != nullptr) ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetScreenFadeVisibility() const
{
    return (Snapshot.bScreenFadeCovering && Snapshot.ScreenFadeColor.A > 0.01f && !Snapshot.bPlayingVideo)
        ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetWorldMarkersVisibility() const
{
    return (Snapshot.bInGame && !Snapshot.bPauseMenuOpen && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo && !Snapshot.bBgfDisplayBoxActive)
        ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetBgfScreenVisibility() const
{
    const bool bShowFrontEnd = Snapshot.bFrontEndUp && !Snapshot.bInGame && !Snapshot.bPlayingVideo && Snapshot.bBgfFrontEndActive;
    const bool bShowPause = Snapshot.bInGame && Snapshot.bPauseMenuOpen && !Snapshot.bPlayingVideo && Snapshot.bBgfPauseActive;
    const bool bShowDisplayBox = Snapshot.bInGame && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo && Snapshot.bBgfDisplayBoxActive;
    if (!bShowFrontEnd && !bShowPause && !bShowDisplayBox)
    {
        return EVisibility::Collapsed;
    }
    return Snapshot.BgfScreenHitRects.Num() > 0
        ? EVisibility::Visible
        : EVisibility::HitTestInvisible;
}

EVisibility SAlbionOverlayWidget::GetTopBoxVisibility() const
{
    return (Snapshot.bInGame && !Snapshot.bPauseMenuOpen && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo &&
            !Snapshot.bBgfDisplayBoxActive &&
            Snapshot.bTopBoxPresent && !Snapshot.bBgfTopBoxActive &&
            (!Snapshot.TopBoxTitle.IsEmpty() || !Snapshot.TopBoxBody.IsEmpty()))
        ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetExpressionMeterVisibility() const
{
    // Hide the synthetic rectangle meter when original hud.bgf is rendering the stock curved ExpressionMeter.
    return (Snapshot.bInGame && !Snapshot.bPauseMenuOpen && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo && !Snapshot.bBgfDisplayBoxActive && Snapshot.bExpressionMeterUp && !Snapshot.bBgfHudActive)
        ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetSpellWheelVisibility() const
{
    // Hide the synthetic Slate box whenever authentic hud.bgf SpellAssigning is rendering.
    if (Snapshot.bBgfSpellAssignActive)
    {
        return EVisibility::Collapsed;
    }
    return (Snapshot.bInGame && !Snapshot.bPauseMenuOpen && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo && Snapshot.bSpellWheelOpen && !Snapshot.SpellWheelSummary.IsEmpty())
        ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetDisplayBoxVisibility() const
{
    if (Snapshot.bBgfDisplayBoxActive)
    {
        return EVisibility::Collapsed;
    }
    return (Snapshot.bInGame && !Snapshot.bPauseMenuOpen && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo && Snapshot.bDisplayBoxOpen)
        ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetLoadingArtVisibility() const
{
    return (Snapshot.LoadingArtTexture != nullptr) ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetFrontEndVisibility() const
{
    // When authentic Gameface FrontEnd presentations (frontendstartupscreen / frontendmainmenu)
    // are rendering, hide the synthetic Slate FrontEnd panel completely.
    if (Snapshot.bBgfFrontEndActive)
    {
        return EVisibility::Collapsed;
    }
    return (Snapshot.bFrontEndUp && !Snapshot.bInGame && !Snapshot.bPlayingVideo) ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetTitlePromptVisibility() const
{
    return EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetMainMenuVisibility() const
{
    return Snapshot.bFrontEndUp ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetLoadingVisibility() const
{
    return (Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo) ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetInGameHudVisibility() const
{
    // Hide the synthetic bottom-left HP bar whenever Pause is open, a BGF DisplayBox is active, or original hud.bgf is active.
    if (!(Snapshot.bInGame && !Snapshot.bPauseMenuOpen && !Snapshot.bLoadingScreen && !Snapshot.bPlayingVideo && !Snapshot.bBgfHudActive && !Snapshot.bBgfDisplayBoxActive))
    {
        return EVisibility::Collapsed;
    }
    // Stock hud.bgf is authoritative: the stock HUD hides the health orb at full health and shows nothing else
    // outside banners, so an empty BGF frame must not fall back to the diagnostic Slate status bar. Only F2MOD
    // toasts (Refii.notice) remain, since they have no stock presentation.
    if (Snapshot.bBgfHudReady && Snapshot.ModNoticeActiveHud.IsEmpty())
    {
        return EVisibility::Collapsed;
    }
    return EVisibility::HitTestInvisible;
}

EVisibility SAlbionOverlayWidget::GetSlateVitalsVisibility() const
{
    return Snapshot.bBgfHudReady ? EVisibility::Collapsed : EVisibility::Visible;
}

EVisibility SAlbionOverlayWidget::GetPauseBarVisibility() const
{
    // The book renders the active rows, including Cheat Menu rows.
    if (Snapshot.bBgfPauseActive)
    {
        return EVisibility::Collapsed;
    }
    return (Snapshot.bInGame && Snapshot.bPauseMenuOpen && !Snapshot.bPlayingVideo) ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetBgfPauseUtilityVisibility() const
{
    // Stock Fable II Gameface books carry their own native Back button, Save row, Resume key, and
    // native Pause Root Cheat Menu entry; do not bleed a synthetic bottom-right Slate strip onto them.
    return EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetOptionsControlsVisibility() const
{
    return (Snapshot.bPauseMenuOpen && !Snapshot.bCheatMenuOpen && Snapshot.PauseTab == 8u) ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetCheatButtonVisibility() const
{
    const bool bSituational = (Snapshot.PauseScreenId == 5u || Snapshot.PauseScreenId == 10u ||
                               Snapshot.PauseScreenId == 11u || Snapshot.PauseScreenId == 12u ||
                               Snapshot.PauseScreenId == 21u || Snapshot.PauseScreenId == 22u ||
                               Snapshot.PauseScreenId == 28u);
    return (Snapshot.bHasCheatMenu && !bSituational) ? EVisibility::Visible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetHelpVisibility() const
{
    return Snapshot.bShowHelp ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
}

EVisibility SAlbionOverlayWidget::GetTelemetryVisibility() const
{
    return Snapshot.bShowTelemetry ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
}

const FSlateBrush* SAlbionOverlayWidget::GetVideoBrush() const
{
    return &VideoBrush;
}

const FSlateBrush* SAlbionOverlayWidget::GetLoadingArtBrush() const
{
    return &LoadingArtBrush;
}

FSlateColor SAlbionOverlayWidget::GetScreenFadeColor() const
{
    return FSlateColor(Snapshot.ScreenFadeColor);
}

FText SAlbionOverlayWidget::GetTopBoxTitleText() const
{
    return FText::FromString(Snapshot.TopBoxTitle);
}

FText SAlbionOverlayWidget::GetTopBoxBodyText() const
{
    FString Text = Snapshot.TopBoxBody;
    if (!Snapshot.TopBoxPrompts.IsEmpty())
    {
        if (!Text.IsEmpty()) Text += TEXT("\n");
        Text += Snapshot.TopBoxPrompts;
    }
    return FText::FromString(Text);
}

FText SAlbionOverlayWidget::GetDisplayBoxPromptText() const
{
    const bool bHasRealTitle = !Snapshot.DisplayBoxTitle.IsEmpty() &&
        !Snapshot.DisplayBoxTitle.Equals(TEXT("Unnamed"), ESearchCase::IgnoreCase);
    if (bHasRealTitle && !Snapshot.DisplayBoxBody.IsEmpty())
    {
        return FText::FromString(FString::Printf(TEXT("%s: %s"), *Snapshot.DisplayBoxTitle, *Snapshot.DisplayBoxBody));
    }
    if (!Snapshot.DisplayBoxBody.IsEmpty())
    {
        return FText::FromString(Snapshot.DisplayBoxBody);
    }
    if (bHasRealTitle)
    {
        return FText::FromString(Snapshot.DisplayBoxTitle);
    }
    return FText::FromString(TEXT("Guest Dialog Prompt:"));
}

FText SAlbionOverlayWidget::GetExpressionHeaderText() const
{
    const int32 PipPct = FMath::RoundToInt(FMath::Clamp(Snapshot.ExpressionPipPos, 0.0f, 1.0f) * 100.0f);
    if (Snapshot.ExpressionFillSize > 0.01f)
    {
        const int32 MinPct = FMath::RoundToInt(FMath::Clamp(Snapshot.ExpressionFillPos - Snapshot.ExpressionFillSize * 0.5f, 0.0f, 1.0f) * 100.0f);
        const int32 MaxPct = FMath::RoundToInt(FMath::Clamp(Snapshot.ExpressionFillPos + Snapshot.ExpressionFillSize * 0.5f, 0.0f, 1.0f) * 100.0f);
        return FText::FromString(FString::Printf(TEXT("EXPRESSION TIMING  |  Pip %d%%  |  Target %d%%-%d%%"), PipPct, MinPct, MaxPct));
    }
    return FText::FromString(FString::Printf(TEXT("EXPRESSION TIMING  |  Pip %d%%"), PipPct));
}

FText SAlbionOverlayWidget::GetSpellWheelText() const
{
    return FText::FromString(Snapshot.SpellWheelSummary);
}

TOptional<float> SAlbionOverlayWidget::GetExpressionPipPercent() const
{
    return FMath::Clamp(Snapshot.ExpressionPipPos, 0.0f, 1.0f);
}

FText SAlbionOverlayWidget::GetHeaderTelemetryText() const
{
    return FText::FromString(FString::Printf(
        TEXT("UE5.7 Fable II | %.0f FPS | Tick %u | %s (%s) | Ents %d (%d) | Terr %d (LMP %d) | Wtr %d | Props %d | Lts %d | Ptx %d | Audio %llu (rms %.3f)"),
        Snapshot.Fps,
        Snapshot.SimTick,
        Snapshot.LevelName.IsEmpty() ? (Snapshot.bFrontEndUp ? TEXT("FrontEnd") : TEXT("Booting")) : *Snapshot.LevelName,
        Snapshot.ScenarioName.IsEmpty() ? TEXT("-") : *Snapshot.ScenarioName,
        Snapshot.EntityCount,
        Snapshot.RenderedEntities,
        Snapshot.TerrainChunks,
        Snapshot.TerrainLightmaps,
        Snapshot.WaterBodies,
        Snapshot.PropMeshes,
        Snapshot.LocalLights,
        Snapshot.ParticleQuads,
        Snapshot.AudioFramesPulled,
        Snapshot.AudioRms));
}

FText SAlbionOverlayWidget::GetSaveRootText() const
{
    return FText::FromString(FString::Printf(
        TEXT("Isolated Save Root: %s  [Press H for Controls]"),
        Snapshot.VerifiedSaveRoot.IsEmpty() ? TEXT("verifying...") : *Snapshot.VerifiedSaveRoot));
}

FText SAlbionOverlayWidget::GetLoadingTitleText() const
{
    return FText::FromString(Snapshot.LevelName.IsEmpty()
        ? TEXT("Loading Albion...")
        : FString::Printf(TEXT("Loading %s..."), *Snapshot.LevelName));
}

FText SAlbionOverlayWidget::GetLoadingDetailText() const
{
    return FText::FromString(FString::Printf(
        TEXT("Scenario: %s | Art: %s | Fade: %.0f%%"),
        Snapshot.ScenarioName.IsEmpty() ? TEXT("starting") : *Snapshot.ScenarioName,
        Snapshot.LoadingArtName.IsEmpty() ? TEXT("-") : *Snapshot.LoadingArtName,
        FMath::Clamp(Snapshot.Loading.Fade * 100.0f, 0.0f, 100.0f)));
}

FText SAlbionOverlayWidget::GetVitalsText() const
{
    if (Snapshot.Vitals.Hero == 0)
    {
        return FText::FromString(TEXT("Hero initializing..."));
    }
    return FText::FromString(FString::Printf(
        TEXT("HP %.0f/%.0f | Gold %d | Renown %d | Morality %.0f | Purity %.0f"),
        Snapshot.Vitals.Health,
        FMath::Max(1.0f, Snapshot.Vitals.MaxHealth),
        Snapshot.Vitals.Gold,
        Snapshot.Vitals.Renown,
        Snapshot.Vitals.Morality,
        Snapshot.Vitals.Purity));
}

FText SAlbionOverlayWidget::GetHudFeedText() const
{
    TArray<FString> Lines;
    if (!Snapshot.ModNoticeActiveHud.IsEmpty())
    {
        Lines.Add(TEXT("[Mod] ") + Snapshot.ModNoticeActiveHud);
    }
    if (!Snapshot.bBgfHudReady)
    {
        if (Snapshot.bTargetedQueryPresent && !Snapshot.TargetedSummary.IsEmpty())
        {
            Lines.Add(Snapshot.TargetedSummary);
        }
        Lines.Append(Snapshot.HudTextLines);
    }
    if (Lines.Num() == 0) return FText::GetEmpty();
    return FText::FromString(FString::Join(Lines, TEXT("\n")));
}

FText SAlbionOverlayWidget::GetVideoCaptionText() const
{
    return FText::FromString(TEXT("Skip [Space]"));
}

FText SAlbionOverlayWidget::GetPauseHeaderText() const
{
    if (Snapshot.bCheatMenuOpen)
    {
        return FText::FromString(FString::Printf(
            TEXT("PAUSED  —  F2MOD %s  |  Esc: Back | Tab: Resume"),
            Snapshot.CheatMenuTitle.IsEmpty() ? TEXT("Cheat Menu") : *Snapshot.CheatMenuTitle));
    }
    return FText::FromString(FString::Printf(
        TEXT("PAUSED  —  %s (Tab %u, Screen %u)  |  Esc: Back | Tab: Resume"),
        GetPauseTabName(Snapshot.PauseTab), Snapshot.PauseTab, Snapshot.PauseScreenId));
}

FText SAlbionOverlayWidget::GetPauseBreadcrumbText() const
{
    return FText::FromString(Snapshot.PauseBreadcrumb.IsEmpty()
        ? TEXT("Root (Click a row to open/select)")
        : FString::Printf(TEXT("Path: %s (%d items)"), *Snapshot.PauseBreadcrumb, Snapshot.VisiblePauseRows.Num()));
}

FText SAlbionOverlayWidget::GetPauseBackLabel() const
{
    return FText::FromString(Snapshot.PauseFolderDepth > 0 ? TEXT("<- Up") : TEXT("<- Back"));
}

FText SAlbionOverlayWidget::GetPauseDetailText() const
{
    FString Out;
    if (!Snapshot.SaveStatusText.IsEmpty())
    {
        Out += FString::Printf(TEXT("[SAVE] %s\n\n"), *Snapshot.SaveStatusText);
    }
    if (Snapshot.bCheatMenuOpen)
    {
        const FAlbionHeroVitals& V = Snapshot.Vitals;
        Out += TEXT("F2MOD CHEAT MENU (Supported Refii API)\n");
        if (!Snapshot.ModNoticeText.IsEmpty())
        {
            Out += FString::Printf(TEXT("[NOTICE] %s\n"), *Snapshot.ModNoticeText);
        }
        Out += TEXT("\n");
        Out += FString::Printf(TEXT("Hero HP: %.0f / %.0f | Gold: %d\nRenown: %d | Morality: %.0f | Purity: %.0f\n"),
            V.Health, FMath::Max(1.0f, V.MaxHealth), V.Gold, V.Renown, V.Morality, V.Purity);
        Out += FString::Printf(TEXT("XP Avail: Gen %.0f | Str %.0f | Skl %.0f | Will %.0f\n"),
            V.ExperienceAvailable[0], V.ExperienceAvailable[1], V.ExperienceAvailable[2], V.ExperienceAvailable[3]);
        Out += FString::Printf(TEXT("Visible Entries: %d | Stack Depth: %d\n"),
            Snapshot.VisiblePauseRows.Num(), Snapshot.PauseFolderDepth);
        Out += TEXT("Click categories/pages to browse catalog, or click any row to run CheatMenu Lua.");
        return FText::FromString(Out);
    }
    if (Snapshot.PauseTab == 2) // Map
    {
        Out += FString::Printf(TEXT("CURRENT REGION: %s (%s)\n"),
            Snapshot.LevelName.IsEmpty() ? TEXT("-") : *Snapshot.LevelName,
            Snapshot.ScenarioName.IsEmpty() ? TEXT("-") : *Snapshot.ScenarioName);
        if (Snapshot.bHasWorldMapRegion)
        {
            const FAlbionWorldMapRegion& R = Snapshot.WorldMapRegion;
            Out += FString::Printf(TEXT("World Map [%u/%u]: %s (%d stars)\nDistance: %s | Travel: %s\n"),
                R.Index + 1, R.Count, *R.Name, R.Stars, *R.Distance, *R.Travel);
            if (!R.Owned.IsEmpty() || !R.Chests.IsEmpty() || !R.SilverKeys.IsEmpty())
            {
                Out += FString::Printf(TEXT("Owned: %s | Chests: %s | Keys: %s\nGargoyles: %s | Dig: %s | Dive: %s\n"),
                    *R.Owned, *R.Chests, *R.SilverKeys, *R.Gargoyles, *R.Digspots, *R.Divespots);
            }
        }
        Out += FString::Printf(TEXT("Active Quest/Map Markers: %d\n"), Snapshot.MapMarkers.Num());
        for (int32 i = 0; i < FMath::Min(Snapshot.MapMarkers.Num(), 5); ++i)
        {
            const FAlbionMapMarker& M = Snapshot.MapMarkers[i];
            Out += FString::Printf(TEXT("  - %s @ (%.1f, %.1f, %.1f)\n"),
                *M.Kind, M.GuestPos.X, M.GuestPos.Y, M.GuestPos.Z);
        }
    }
    else if (Snapshot.PauseTab == 3) // Abilities
    {
        const FAlbionHeroVitals& V = Snapshot.Vitals;
        Out += TEXT("HERO EXPERIENCE POOLS (Available / Earned)\n");
        Out += FString::Printf(TEXT("  General:  %.0f / %.0f\n"), V.ExperienceAvailable[0], V.ExperienceEarned[0]);
        Out += FString::Printf(TEXT("  Strength: %.0f / %.0f\n"), V.ExperienceAvailable[1], V.ExperienceEarned[1]);
        Out += FString::Printf(TEXT("  Skill:    %.0f / %.0f\n"), V.ExperienceAvailable[2], V.ExperienceEarned[2]);
        Out += FString::Printf(TEXT("  Will:     %.0f / %.0f\n\n"), V.ExperienceAvailable[3], V.ExperienceEarned[3]);
        Out += FString::Printf(TEXT("Morphs: Str %.0f%% | Skl %.0f%% | Will %.0f%%\n"),
            V.Strength * 100.0f, V.Skill * 100.0f, V.Will * 100.0f);
        Out += FString::Printf(TEXT("Abilities [1..6]: %d, %d, %d, %d, %d, %d\n"),
            V.AbilityLevels[1], V.AbilityLevels[2], V.AbilityLevels[3],
            V.AbilityLevels[4], V.AbilityLevels[5], V.AbilityLevels[6]);
    }
    else if (Snapshot.PauseTab == 8) // Options
    {
        Out += TEXT("GUEST OPTIONS & AUDIO\n");
        if (Snapshot.OptionsSliders.bValid)
        {
            Out += FString::Printf(TEXT("  Gamma:  %.0f%%\n  SFX:    %.0f%%\n  Music:  %.0f%%\n  Speech: %.0f%%\n"),
                Snapshot.OptionsSliders.Gamma * 100.0f,
                Snapshot.OptionsSliders.Sfx * 100.0f,
                Snapshot.OptionsSliders.Music * 100.0f,
                Snapshot.OptionsSliders.Speech * 100.0f);
        }
        else
        {
            Out += TEXT("  Sliders synced when Options submenu active.\n");
        }
        if (Snapshot.bHasSubtitles)
        {
            Out += FString::Printf(TEXT("  Subtitles: %s\n"), Snapshot.bSubtitlesEnabled ? TEXT("ON") : TEXT("OFF"));
        }
        Out += FString::Printf(TEXT("\nISOLATED SAVE STATE\n  Signed-In: %s | Saves: %d / %d\n"),
            Snapshot.SaveState.bSignedIn ? TEXT("Yes") : TEXT("No"),
            Snapshot.SaveState.Count, Snapshot.SaveState.Limit);
    }
    else // Pause Root, Items, Weapons, Clothing, Logbook
    {
        const FAlbionHeroVitals& V = Snapshot.Vitals;
        Out += FString::Printf(TEXT("%s\n\n"), GetPauseTabName(Snapshot.PauseTab));
        Out += FString::Printf(TEXT("Hero HP: %.0f / %.0f | Gold: %d\nRenown: %d | Morality: %.0f | Purity: %.0f\n"),
            V.Health, FMath::Max(1.0f, V.MaxHealth), V.Gold, V.Renown, V.Morality, V.Purity);
        Out += FString::Printf(TEXT("XP Avail: Gen %.0f | Str %.0f | Skl %.0f | Will %.0f\n"),
            V.ExperienceAvailable[0], V.ExperienceAvailable[1], V.ExperienceAvailable[2], V.ExperienceAvailable[3]);
        Out += FString::Printf(TEXT("Menu: %d visible / %d total rows (depth=%d, scr=%u)\n"),
            Snapshot.VisiblePauseRows.Num(),
            Snapshot.MenuRows.Num(),
            Snapshot.PauseFolderDepth,
            Snapshot.MenuScreenId);
        Out += FString::Printf(TEXT("Isolated Save: Signed-In=%s (%d/%d)\n"),
            Snapshot.SaveState.bSignedIn ? TEXT("Yes") : TEXT("No"),
            Snapshot.SaveState.Count, Snapshot.SaveState.Limit);
    }
    return FText::FromString(Out);
}

FSlateColor SAlbionOverlayWidget::GetPauseTabTextColor(uint32 TabIndex) const
{
    if (!Snapshot.bCheatMenuOpen && Snapshot.PauseTab == TabIndex)
    {
        return FSlateColor(FLinearColor(0.98f, 0.82f, 0.35f, 1.0f));
    }
    if (!IsPauseTabEnabled(TabIndex))
    {
        return FSlateColor(FLinearColor(0.45f, 0.45f, 0.45f, 1.0f));
    }
    return FSlateColor(FLinearColor(0.92f, 0.90f, 0.84f, 1.0f));
}

FSlateColor SAlbionOverlayWidget::GetCheatButtonTextColor() const
{
    return Snapshot.bCheatMenuOpen
        ? FSlateColor(FLinearColor(0.98f, 0.82f, 0.35f, 1.0f))
        : FSlateColor(FLinearColor(0.68f, 0.92f, 1.0f, 1.0f));
}

bool SAlbionOverlayWidget::IsPauseTabEnabled(uint32 TabIndex) const
{
    if (TabIndex >= 32u) return true;
    return (Snapshot.PauseTabsMask & (1u << TabIndex)) != 0u;
}

bool SAlbionOverlayWidget::IsSaveButtonEnabled() const
{
    return Snapshot.bInGame && Snapshot.bPauseMenuOpen && Snapshot.bCanTriggerSave;
}

TOptional<float> SAlbionOverlayWidget::GetHealthPercent() const
{
    if (Snapshot.Vitals.Hero == 0 || Snapshot.Vitals.MaxHealth <= 0.0f) return 1.0f;
    return FMath::Clamp(Snapshot.Vitals.Health / Snapshot.Vitals.MaxHealth, 0.0f, 1.0f);
}

FReply SAlbionOverlayWidget::HandleTitleStartClicked()
{
    OnPressTitleStart.ExecuteIfBound();
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandleActionClicked(FString ActionName)
{
    OnFrontEndAction.ExecuteIfBound(ActionName);
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandlePauseTabClicked(uint32 TabIndex)
{
    OnPauseTabSelect.ExecuteIfBound(TabIndex);
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandlePauseRowClicked(int32 RawRowIndex)
{
    OnPauseRowClicked.ExecuteIfBound(RawRowIndex);
    return FReply::Handled();
}

void SAlbionOverlayWidget::HandlePauseRowHovered(int32 RawRowIndex)
{
    OnPauseRowHovered.ExecuteIfBound(RawRowIndex);
}

FReply SAlbionOverlayWidget::HandleDisplayBoxClicked(uint32 ActionCode)
{
    OnDisplayBoxAction.ExecuteIfBound(ActionCode);
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandleOptionsAdjustClicked(int32 PageIdx, int32 RowIdx, int32 Delta)
{
    OnOptionsPageAdjust.ExecuteIfBound(PageIdx, RowIdx, Delta);
    return FReply::Handled();
}

TSharedRef<SWidget> SAlbionOverlayWidget::MakeOptionsClickStrip(int32 PageIdx, int32 RowIdx, float CurrentValue)
{
    constexpr int32 Segments = 20;      // guest slider step is 0.05
    TSharedRef<SHorizontalBox> Strip = SNew(SHorizontalBox);
    const int32 CurrentStep = FMath::RoundToInt(FMath::Clamp(CurrentValue, 0.0f, 1.0f) * Segments);
    for (int32 Seg = 0; Seg < Segments; ++Seg)
    {
        const int32 Delta = (Seg + 1) - CurrentStep;
        Strip->AddSlot().FillWidth(1.0f)
        [
            SNew(SButton)
            .ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
            .ContentPadding(FMargin(0))
            .OnClicked(this, &SAlbionOverlayWidget::HandleOptionsAdjustClicked, PageIdx, RowIdx, Delta)
        ];
    }
    return Strip;
}

FReply SAlbionOverlayWidget::HandleOptionsActionClicked(uint32 ActionCode)
{
    OnOptionsPageAction.ExecuteIfBound(ActionCode);
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandlePauseBackClicked()
{
    OnPauseBack.ExecuteIfBound();
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandlePauseSaveClicked()
{
    OnPauseSave.ExecuteIfBound();
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandlePauseResumeClicked()
{
    OnPauseResume.ExecuteIfBound();
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandleCheatMenuClicked()
{
    OnCheatMenuOpen.ExecuteIfBound();
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandleSkipVideoClicked()
{
    OnSkipVideo.ExecuteIfBound();
    return FReply::Handled();
}

FReply SAlbionOverlayWidget::HandleQuitClicked()
{
    OnQuitRequested.ExecuteIfBound();
    return FReply::Handled();
}
