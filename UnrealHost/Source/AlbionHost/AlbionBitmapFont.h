#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

class UTexture2D;
struct FAlbionBgfDrawQuad;

enum class EAlbionFontBucket : uint8
{
    Small = 0,
    Normal = 1,
    Large = 2
};

struct FAlbionBitmapGlyph
{
    float U0 = 0.0f, V0 = 0.0f, U1 = 0.0f, V1 = 0.0f;
    int16 LeftBearing = 0;
    int16 DrawWidthMinusOne = 0;
    int16 PostAdvance = 0;

    int32 DrawWidth() const { return static_cast<int32>(DrawWidthMinusOne) + 1; }
    int32 Advance() const { return static_cast<int32>(LeftBearing) + static_cast<int32>(PostAdvance); }
};

/**
 * Native reader for Fable II's original .bft bitmap fonts
 * (data/language/<culture>/fonts/gui_{small,normal,large}.bft) loaded directly
 * from the locally installed game directory with zero copied or recreated font assets.
 */
struct FAlbionBitmapFont
{
    int32 LineHeight = 16;
    int32 CellHeight = 16;
    int32 AverageCharWidth = 8;
    int32 AtlasWidth = 0;
    int32 AtlasHeight = 0;
    uint32 WeightHint = 0;
    bool bTexelUvs = true;
    TArray<FAlbionBitmapGlyph> Glyphs;
    TArray<uint16> CharMap;
    TStrongObjectPtr<UTexture2D> AtlasTexture;

    static constexpr int32 FallbackGlyphIndex = 126;

    bool IsValid() const { return Glyphs.Num() > 0 && AtlasTexture.IsValid() && AtlasWidth > 0 && AtlasHeight > 0; }
    const FAlbionBitmapGlyph& GetGlyph(int32 Codepoint) const;
    void GetGlyphUvRect(const FAlbionBitmapGlyph& G, float& OutU0, float& OutV0, float& OutU1, float& OutV1) const;
};

struct FAlbionBgfTextParams
{
    FString Text;
    int32 PointSize = 18;
    int32 HorzAlign = 1; // 0=Left, 1=Center, 2=Right
    int32 VertAlign = 1; // 0=Top, 1=Middle, 2=Bottom
    int32 WrapMode = 0;  // 1=Wrap to BoxWidth, 0=Single line
    float BoxWidth = 0.0f;  // Virtual canvas units (already * 960)
    float BoxHeight = 0.0f; // Virtual canvas units (already * 720)
    FLinearColor Color = FLinearColor::White;
    float Opacity01 = 1.0f;
    float SortZ = 0.0f;
    int32 DocOrder = 0;
    bool bDropShadow = false;
};

/**
 * Loads Fable II's three GUI bitmap font buckets (Small / Normal / Large) from
 * the local game installation and lays out authentic Fable II Gameface text +
 * inline controller/coin/opinion icon markup into textured draw quads.
 */
class FAlbionBitmapFontLibrary
{
public:
    bool LoadFromGameDataRoot(const FString& GameDataRoot, const FString& Culture = TEXT("en-uk"));
    bool IsLoaded() const { return bLoaded; }
    const FString& GetSourceDirectory() const { return SourceDirectory; }
    int32 GetLoadedBucketCount() const;

    static void SelectBucketAndScale(int32 PointSize, EAlbionFontBucket& OutBucket, float& OutScale);
    const FAlbionBitmapFont* GetFontForSize(int32 PointSize, float& OutScale) const;

    /**
     * Measure laid-out text in virtual Gameface canvas units (width, height, line count).
     */
    void MeasureText(
        const FAlbionBgfTextParams& Params,
        float& OutWidth,
        float& OutHeight,
        int32& OutLines) const;

    /**
     * Emit authentic .bft glyph quads and inline markup icon quads transformed by
     * LocalToCanvas (2D affine transform: [M00 M01 Tx; M10 M11 Ty] in Y-up canvas space)
     * and optionally clipped against ClipRectCanvas (MinX, MinY, MaxX, MaxY).
     */
    void EmitTextQuads(
        const FAlbionBgfTextParams& Params,
        const float LocalToCanvas[6],
        float CanvasW,
        float CanvasH,
        bool bHasClipRect,
        const FVector4f& ClipRectCanvas,
        const TFunctionRef<UTexture2D*(const FString&)>& ResolveTextureFn,
        TArray<FAlbionBgfDrawQuad>& OutQuads) const;

    /**
     * Emit a dark-plated PC keycap badge (matching Engine_UiKeyGlyphs.Styles.cs PlateFill/PlateRim/Lettering)
     * centered at (CenterX, CenterY) in Gameface canvas space using original .bft bitmap font lettering.
     */
    void EmitKeycapBadge(
        const FString& RawKeyLabel,
        float CenterX,
        float CenterY,
        int32 PointSize,
        float Opacity01,
        float SortZ,
        int32 DocOrder,
        float CanvasW,
        float CanvasH,
        bool bHasClipRect,
        const FVector4f& ClipRectCanvas,
        const TFunctionRef<UTexture2D*(const FString&)>& ResolveTextureFn,
        TArray<FAlbionBgfDrawQuad>& OutQuads) const;

private:
    static bool ParseBftFile(const TArray<uint8>& Bytes, FAlbionBitmapFont& OutFont, FString& OutError);
    static void DecodeBc4ToWhiteCoverageBgra8(const uint8* Bc4Blocks, int32 Width, int32 Height, TArray<uint8>& OutBgra);
    static UTexture2D* CreateAtlasTexture(int32 Width, int32 Height, const TArray<uint8>& Bgra);

    bool bLoaded = false;
    FString SourceDirectory;
    FAlbionBitmapFont Fonts[3];
};
