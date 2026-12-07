#include "AlbionBitmapFont.h"
#include "AlbionAssetDecoders.h"
#include "AlbionBgfPresentation.h"
#include "AlbionHostBridge.h"
#include "AlbionInputBindings.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "TextureResource.h"

namespace
{
    inline uint32 ReadU32BE(const uint8* P)
    {
        return (static_cast<uint32>(P[0]) << 24) |
               (static_cast<uint32>(P[1]) << 16) |
               (static_cast<uint32>(P[2]) << 8)  |
               static_cast<uint32>(P[3]);
    }

    inline uint16 ReadU16BE(const uint8* P)
    {
        return static_cast<uint16>((static_cast<uint16>(P[0]) << 8) | P[1]);
    }

    inline int16 ReadI16BE(const uint8* P)
    {
        return static_cast<int16>(ReadU16BE(P));
    }

    inline float ReadF32BE(const uint8* P)
    {
        const uint32 Bits = ReadU32BE(P);
        float V = 0.0f;
        FMemory::Memcpy(&V, &Bits, sizeof(float));
        return V;
    }

    inline void SwapWords16(uint8* Data, int32 Len)
    {
        for (int32 i = 0; i + 1 < Len; i += 2)
        {
            const uint8 T = Data[i];
            Data[i] = Data[i + 1];
            Data[i + 1] = T;
        }
    }

    enum class EMarkupKind : uint8
    {
        Colour,
        LineBreak,
        Icon
    };

    struct FMarkupTag
    {
        const TCHAR* Name;
        int32 Code;
        EMarkupKind Kind;
        const TCHAR* TexturePath;
        FLinearColor Color;
        bool bDoubleWidth;
    };

    // Exact Fable II TU1 46-tag inline markup vocabulary (Engine_UiTextMarkup.cs)
    static const FMarkupTag GFable2Tags[] =
    {
        { TEXT("b"),              1,  EMarkupKind::Colour,    TEXT(""),                                                       FLinearColor(0.75f, 0.0f, 0.0f, 1.0f), false },
        { TEXT("s1"),             2,  EMarkupKind::Colour,    TEXT(""),                                                       FLinearColor(0.75f, 0.0f, 0.0f, 1.0f), false },
        { TEXT("s2"),             3,  EMarkupKind::Colour,    TEXT(""),                                                       FLinearColor(0.0f, 0.39f, 0.0f, 1.0f), false },
        { TEXT("s3"),             4,  EMarkupKind::Colour,    TEXT(""),                                                       FLinearColor(0.4f, 0.4f, 1.0f, 1.0f),  false },
        { TEXT("s4"),             5,  EMarkupKind::Colour,    TEXT(""),                                                       FLinearColor(1.0f, 0.88f, 0.5f, 1.0f), false },
        { TEXT("a_img"),          6,  EMarkupKind::Icon,      TEXT("art/gui/controller/icon_button_a.tex"),                   FLinearColor::White, false },
        { TEXT("b_img"),          7,  EMarkupKind::Icon,      TEXT("art/gui/controller/icon_button_b.tex"),                   FLinearColor::White, false },
        { TEXT("x_img"),          8,  EMarkupKind::Icon,      TEXT("art/gui/controller/icon_button_x.tex"),                   FLinearColor::White, false },
        { TEXT("y_img"),          9,  EMarkupKind::Icon,      TEXT("art/gui/controller/icon_button_y.tex"),                   FLinearColor::White, false },
        { TEXT("gold_img"),       10, EMarkupKind::Icon,      TEXT("art/gui/controller/icon_gold_coin.tex"),                  FLinearColor::White, false },
        { TEXT("br"),             11, EMarkupKind::LineBreak, TEXT(""),                                                       FLinearColor::White, false },
        { TEXT("start.img"),      13, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/start.tex"),                     FLinearColor::White, false },
        { TEXT("back.img"),       14, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/back.tex"),                      FLinearColor::White, false },
        { TEXT("dpad.img"),       15, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/dpad.tex"),                      FLinearColor::White, false },
        { TEXT("left.img"),       16, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/left.tex"),                      FLinearColor::White, false },
        { TEXT("leftbutton.img"), 17, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/leftbutton.tex"),                FLinearColor::White, false },
        { TEXT("leftdown.img"),   18, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/leftdown.tex"),                  FLinearColor::White, false },
        { TEXT("leftleft.img"),   19, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/leftleft.tex"),                  FLinearColor::White, false },
        { TEXT("leftright.img"),  20, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/leftright.tex"),                 FLinearColor::White, false },
        { TEXT("lefttrigger.img"),21, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/lefttrigger.tex"),               FLinearColor::White, false },
        { TEXT("leftup.img"),     22, EMarkupKind::Icon,      TEXT("art/gui/controller/leftup.tex"),                          FLinearColor::White, false },
        { TEXT("right.img"),      23, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/right.tex"),                     FLinearColor::White, false },
        { TEXT("rightbutton.img"),24, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/rightbutton.tex"),               FLinearColor::White, false },
        { TEXT("rightdown.img"),  25, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/rightdown.tex"),                 FLinearColor::White, false },
        { TEXT("rightleft.img"),  26, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/rightleft.tex"),                 FLinearColor::White, false },
        { TEXT("rightright.img"), 27, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/rightright.tex"),                FLinearColor::White, false },
        { TEXT("righttrigger.img"),28,EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/righttrigger.tex"),              FLinearColor::White, false },
        { TEXT("rightup.img"),    29, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/rightup.tex"),                   FLinearColor::White, false },
        { TEXT("star-1.img"),     30, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/star-1.tex"),                    FLinearColor::White, true },
        { TEXT("star-2.img"),     31, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/star-2.tex"),                    FLinearColor::White, true },
        { TEXT("star-3.img"),     32, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/star-3.tex"),                    FLinearColor::White, true },
        { TEXT("star-4.img"),     33, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/star-4.tex"),                    FLinearColor::White, true },
        { TEXT("star-5.img"),     34, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/star-5.tex"),                    FLinearColor::White, true },
        { TEXT("good_img"),       35, EMarkupKind::Icon,      TEXT("art/gui/wheelicons/splashopinions/opinion_morality.tex"), FLinearColor::White, false },
        { TEXT("evil_img"),       36, EMarkupKind::Icon,      TEXT("art/gui/wheelicons/splashopinions/opinion_evil.tex"),     FLinearColor::White, false },
        { TEXT("hate_img"),       37, EMarkupKind::Icon,      TEXT("art/gui/wheelicons/splashopinions/opinion_hate.tex"),     FLinearColor::White, false },
        { TEXT("fear_img"),       38, EMarkupKind::Icon,      TEXT("art/gui/wheelicons/splashopinions/opinion_fear.tex"),     FLinearColor::White, false },
        { TEXT("ugly_img"),       39, EMarkupKind::Icon,      TEXT("art/gui/wheelicons/splashopinions/opinion_ugly.tex"),     FLinearColor::White, false },
        { TEXT("love_img"),       40, EMarkupKind::Icon,      TEXT("art/gui/wheelicons/splashopinions/opinion_love.tex"),     FLinearColor::White, false },
        { TEXT("funny_img"),      41, EMarkupKind::Icon,      TEXT("art/gui/wheelicons/splashopinions/opinion_ridiculousness.tex"), FLinearColor::White, false },
        { TEXT("attractive_img"), 42, EMarkupKind::Icon,      TEXT("art/gui/wheelicons/splashopinions/opinion_attractiveness.tex"), FLinearColor::White, false },
        { TEXT("bullet.img"),     43, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/bullet.tex"),                    FLinearColor::White, false },
        { TEXT("motif.img"),      44, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/motif.tex"),                     FLinearColor::White, false },
        { TEXT("exclamation.img"),45, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/exclamation.tex"),               FLinearColor::White, false },
        { TEXT("e.img"),          46, EMarkupKind::Icon,      TEXT("art/gui/controller/24x24/extendable.tex"),                FLinearColor::White, false },
    };

    const FMarkupTag* FindTag(const FString& Name)
    {
        for (const FMarkupTag& T : GFable2Tags)
        {
            if (Name.Equals(T.Name, ESearchCase::IgnoreCase))
            {
                return &T;
            }
        }
        return nullptr;
    }

    inline bool IsBreakSpace(TCHAR C)
    {
        return C == TEXT(' ') || C == TEXT('\t') || C == TEXT('\r') || C == static_cast<TCHAR>(0x3000);
    }

    struct FLayoutCell
    {
        TCHAR Char = 0;
        const FMarkupTag* Icon = nullptr;
        bool bHasColorOverride = false;
        FLinearColor ColorOverride = FLinearColor::White;
        bool bForceOpaque = false;
        float Advance = 0.0f;
        int32 KeycapGroup = 0;
        bool bKeycapStart = false;
        bool bKeycapEnd = false;
    };

    struct FLayoutLine
    {
        TArray<FLayoutCell> Cells;
        float Width = 0.0f;
    };

    void ParseParagraphs(const FString& RawText, const FAlbionBitmapFont& Font, TArray<TArray<FLayoutCell>>& OutParagraphs)
    {
        OutParagraphs.Reset();
        if (RawText.IsEmpty()) return;

        FString Normalized = RawText;
        Normalized.ReplaceInline(TEXT("\r\n"), TEXT("<br>"));
        Normalized.ReplaceInline(TEXT("\n"), TEXT("<br>"));

        TArray<FLayoutCell> CurPara;
        TArray<TPair<FString, FLinearColor>> ColorStack;
        TArray<bool> OpaqueStack;

        const float IconSide = static_cast<float>(Font.LineHeight + 1);
        const int32 Len = Normalized.Len();
        int32 NextKeycapGroup = 1;
        int32 i = 0;
        while (i < Len)
        {
            const TCHAR Ch = Normalized[i];
            if (Ch == TEXT('<'))
            {
                const int32 Close = Normalized.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, i + 1);
                if (Close != INDEX_NONE)
                {
                    const FString Inner = Normalized.Mid(i + 1, Close - i - 1);
                    if (Inner.StartsWith(TEXT("/")))
                    {
                        if (ColorStack.Num() > 0)
                        {
                            ColorStack.Pop(EAllowShrinking::No);
                            OpaqueStack.Pop(EAllowShrinking::No);
                        }
                    }
                    else if (const FMarkupTag* Tag = FindTag(Inner))
                    {
                        if (Tag->Kind == EMarkupKind::LineBreak)
                        {
                            OutParagraphs.Add(MoveTemp(CurPara));
                            CurPara.Reset();
                        }
                        else if (Tag->Kind == EMarkupKind::Colour)
                        {
                            ColorStack.Emplace(Inner, Tag->Color);
                            OpaqueStack.Add(Tag->Code == 1);
                        }
                        else if (Tag->Kind == EMarkupKind::Icon)
                        {
                            // Default PC keyboard/mouse mode: resolve controller button tags
                            // directly from FAlbionInputBindings instead of showing Xbox button icons.
                            // Non-controller icons (gold coin, stars, opinion icons, extendable) stay original .tex art.
                            FString PcKeyLabel;
                            if (!FAlbionInputBindings::IsGamepadActive() &&
                                FAlbionInputBindings::ResolveControllerTag(Inner, PcKeyLabel, false))
                            {
                                // Strip outer square brackets when drawing inside a dark keycap plate (Engine_UiKeyGlyphs.Styles.cs)
                                FString KeyInner = PcKeyLabel.TrimStartAndEnd();
                                if (KeyInner.StartsWith(TEXT("[")) && KeyInner.EndsWith(TEXT("]")) && KeyInner.Len() > 2)
                                {
                                    KeyInner = KeyInner.Mid(1, KeyInner.Len() - 2);
                                }
                                static const FLinearColor KeycapLettering(0.97f, 0.94f, 0.86f, 1.0f);
                                const int32 GrpId = NextKeycapGroup++;
                                for (int32 ci = 0; ci < KeyInner.Len(); ++ci)
                                {
                                    FLayoutCell KeyCell;
                                    KeyCell.Char = KeyInner[ci];
                                    KeyCell.bHasColorOverride = true;
                                    KeyCell.ColorOverride = KeycapLettering;
                                    KeyCell.bForceOpaque = false;
                                    KeyCell.KeycapGroup = GrpId;
                                    KeyCell.bKeycapStart = (ci == 0);
                                    KeyCell.bKeycapEnd = (ci == KeyInner.Len() - 1);
                                    float Adv = static_cast<float>(Font.GetGlyph(static_cast<int32>(KeyCell.Char)).Advance());
                                    if (KeyCell.bKeycapStart) Adv += 5.0f;
                                    if (KeyCell.bKeycapEnd) Adv += 5.0f;
                                    KeyCell.Advance = Adv;
                                    CurPara.Add(KeyCell);
                                }
                            }
                            else
                            {
                                FLayoutCell Cell;
                                Cell.Icon = Tag;
                                Cell.Advance = Tag->bDoubleWidth ? (2.0f * IconSide) : IconSide;
                                CurPara.Add(Cell);
                            }
                        }
                    }
                    i = Close + 1;
                    continue;
                }
            }

            if (Ch != TEXT('\r'))
            {
                FLayoutCell Cell;
                Cell.Char = Ch;
                if (ColorStack.Num() > 0)
                {
                    Cell.bHasColorOverride = true;
                    Cell.ColorOverride = ColorStack.Last().Value;
                    Cell.bForceOpaque = OpaqueStack.Last();
                }
                Cell.Advance = static_cast<float>(Font.GetGlyph(static_cast<int32>(Ch)).Advance());
                CurPara.Add(Cell);
            }
            ++i;
        }
        OutParagraphs.Add(MoveTemp(CurPara));
    }

    void WrapParagraphs(const TArray<TArray<FLayoutCell>>& Paragraphs, float WrapWidth, TArray<FLayoutLine>& OutLines)
    {
        OutLines.Reset();
        for (const TArray<FLayoutCell>& Para : Paragraphs)
        {
            if (Para.Num() == 0)
            {
                OutLines.AddDefaulted();
                continue;
            }
            if (WrapWidth <= 1.0f)
            {
                FLayoutLine Line;
                Line.Cells = Para;
                for (const FLayoutCell& C : Para) Line.Width += C.Advance;
                OutLines.Add(MoveTemp(Line));
                continue;
            }

            int32 Start = 0;
            const int32 N = Para.Num();
            while (Start < N)
            {
                float Width = 0.0f;
                int32 LastBreak = -1;
                float WidthAtBreak = 0.0f;
                int32 End = Start;
                while (End < N)
                {
                    const FLayoutCell& C = Para[End];
                    if (End > Start && (Width + C.Advance) > WrapWidth)
                    {
                        break;
                    }
                    Width += C.Advance;
                    if (!C.Icon && IsBreakSpace(C.Char))
                    {
                        LastBreak = End;
                        WidthAtBreak = Width;
                    }
                    ++End;
                }

                FLayoutLine Line;
                if (End < N && LastBreak >= Start)
                {
                    int32 TrimEnd = LastBreak;
                    float TrimW = WidthAtBreak - Para[LastBreak].Advance;
                    while (TrimEnd > Start && !Para[TrimEnd - 1].Icon && IsBreakSpace(Para[TrimEnd - 1].Char))
                    {
                        TrimW -= Para[TrimEnd - 1].Advance;
                        --TrimEnd;
                    }
                    for (int32 k = Start; k < TrimEnd; ++k) Line.Cells.Add(Para[k]);
                    Line.Width = FMath::Max(0.0f, TrimW);
                    Start = LastBreak + 1;
                    while (Start < N && !Para[Start].Icon && IsBreakSpace(Para[Start].Char)) ++Start;
                }
                else
                {
                    if (End == Start) End = Start + 1;
                    for (int32 k = Start; k < End; ++k) Line.Cells.Add(Para[k]);
                    Line.Width = Width;
                    Start = End;
                }
                OutLines.Add(MoveTemp(Line));
            }
        }
    }
}

const FAlbionBitmapGlyph& FAlbionBitmapFont::GetGlyph(int32 Codepoint) const
{
    int32 Index = FMath::Clamp(FallbackGlyphIndex, 0, FMath::Max(0, Glyphs.Num() - 1));
    if (Codepoint >= 0 && Codepoint < CharMap.Num())
    {
        const int32 Mapped = static_cast<int32>(CharMap[Codepoint]);
        if (Mapped >= 0 && Mapped < Glyphs.Num())
        {
            Index = Mapped;
        }
    }
    return Glyphs[Index];
}

void FAlbionBitmapFont::GetGlyphUvRect(const FAlbionBitmapGlyph& G, float& OutU0, float& OutV0, float& OutU1, float& OutV1) const
{
    const float W = FMath::Max(1.0f, static_cast<float>(AtlasWidth));
    const float H = FMath::Max(1.0f, static_cast<float>(AtlasHeight));
    if (!bTexelUvs)
    {
        OutU0 = G.U0;
        OutV0 = G.V0;
        OutU1 = G.U1;
        OutV1 = G.V1;
        return;
    }
    const float Tx = FMath::RoundToFloat(G.U0 * (W - 1.0f));
    const float Ty = FMath::RoundToFloat(G.V0 * (H - 1.0f));
    OutU0 = Tx / W;
    OutV0 = Ty / H;
    OutU1 = (Tx + static_cast<float>(G.DrawWidth())) / W;
    OutV1 = (Ty + static_cast<float>(LineHeight + 1)) / H;
}

void FAlbionBitmapFontLibrary::DecodeBc4ToWhiteCoverageBgra8(const uint8* Bc4Blocks, int32 Width, int32 Height, TArray<uint8>& OutBgra)
{
    OutBgra.SetNumUninitialized(Width * Height * 4);
    const int32 BW = FMath::Max(1, (Width + 3) / 4);
    const int32 BH = FMath::Max(1, (Height + 3) / 4);

    for (int32 by = 0; by < BH; ++by)
    {
        for (int32 bx = 0; bx < BW; ++bx)
        {
            const uint8* Blk = Bc4Blocks + (by * BW + bx) * 8;
            const uint8 A0 = Blk[0];
            const uint8 A1 = Blk[1];
            uint8 Lut[8];
            Lut[0] = A0;
            Lut[1] = A1;
            if (A0 > A1)
            {
                Lut[2] = static_cast<uint8>((6 * A0 + 1 * A1 + 3) / 7);
                Lut[3] = static_cast<uint8>((5 * A0 + 2 * A1 + 3) / 7);
                Lut[4] = static_cast<uint8>((4 * A0 + 3 * A1 + 3) / 7);
                Lut[5] = static_cast<uint8>((3 * A0 + 4 * A1 + 3) / 7);
                Lut[6] = static_cast<uint8>((2 * A0 + 5 * A1 + 3) / 7);
                Lut[7] = static_cast<uint8>((1 * A0 + 6 * A1 + 3) / 7);
            }
            else
            {
                Lut[2] = static_cast<uint8>((4 * A0 + 1 * A1 + 2) / 5);
                Lut[3] = static_cast<uint8>((3 * A0 + 2 * A1 + 2) / 5);
                Lut[4] = static_cast<uint8>((2 * A0 + 3 * A1 + 2) / 5);
                Lut[5] = static_cast<uint8>((1 * A0 + 4 * A1 + 2) / 5);
                Lut[6] = 0;
                Lut[7] = 255;
            }

            uint64 Bits = 0;
            for (int32 b = 0; b < 6; ++b)
            {
                Bits |= static_cast<uint64>(Blk[2 + b]) << (b * 8);
            }

            for (int32 py = 0; py < 4; ++py)
            {
                const int32 Y = by * 4 + py;
                if (Y >= Height) continue;
                for (int32 px = 0; px < 4; ++px)
                {
                    const int32 X = bx * 4 + px;
                    if (X >= Width) continue;
                    const uint32 Code = static_cast<uint32>((Bits >> ((py * 4 + px) * 3)) & 7ULL);
                    uint8* Dst = OutBgra.GetData() + (Y * Width + X) * 4;
                    Dst[0] = 255;
                    Dst[1] = 255;
                    Dst[2] = 255;
                    Dst[3] = Lut[Code];
                }
            }
        }
    }
}

UTexture2D* FAlbionBitmapFontLibrary::CreateAtlasTexture(int32 Width, int32 Height, const TArray<uint8>& Bgra)
{
    if (Width <= 0 || Height <= 0 || Bgra.Num() < Width * Height * 4) return nullptr;
    UTexture2D* Tex = UTexture2D::CreateTransient(Width, Height, PF_B8G8R8A8);
    if (!Tex) return nullptr;
    Tex->SRGB = false;
    Tex->Filter = TF_Bilinear;
    Tex->AddressX = TA_Clamp;
    Tex->AddressY = TA_Clamp;
    Tex->NeverStream = true;

    FTexturePlatformData* Plat = Tex->GetPlatformData();
    if (!Plat || Plat->Mips.Num() == 0) return nullptr;
    void* Dest = Plat->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
    if (Dest)
    {
        FMemory::Memcpy(Dest, Bgra.GetData(), Width * Height * 4);
        Plat->Mips[0].BulkData.Unlock();
    }
    Tex->UpdateResource();
    return Tex;
}

bool FAlbionBitmapFontLibrary::ParseBftFile(const TArray<uint8>& Bytes, FAlbionBitmapFont& OutFont, FString& OutError)
{
    OutFont = FAlbionBitmapFont{};
    if (Bytes.Num() < 25 + 4 + 88)
    {
        OutError = TEXT("bft file too small");
        return false;
    }

    const uint8* D = Bytes.GetData();
    const int32 Size = Bytes.Num();
    int32 P = 0;

    const uint32 Version = ReadU32BE(D + P); P += 4;
    if (Version != 1u)
    {
        OutError = FString::Printf(TEXT("unsupported bft version %u"), Version);
        return false;
    }

    OutFont.LineHeight = static_cast<int32>(ReadU32BE(D + P)); P += 4;
    OutFont.WeightHint = ReadU32BE(D + P); P += 4;
    P += 1; // flag byte
    OutFont.CellHeight = static_cast<int32>(ReadU32BE(D + P)); P += 4;
    OutFont.AverageCharWidth = static_cast<int32>(ReadU32BE(D + P)); P += 4;
    const int32 GlyphCount = static_cast<int32>(ReadU32BE(D + P)); P += 4;

    if (GlyphCount <= 0 || GlyphCount > 65536 || P + GlyphCount * 22 + 4 > Size)
    {
        OutError = FString::Printf(TEXT("invalid glyph count %d"), GlyphCount);
        return false;
    }

    OutFont.Glyphs.SetNumUninitialized(GlyphCount);
    for (int32 i = 0; i < GlyphCount; ++i)
    {
        FAlbionBitmapGlyph& G = OutFont.Glyphs[i];
        G.U0 = ReadF32BE(D + P); P += 4;
        G.V0 = ReadF32BE(D + P); P += 4;
        G.U1 = ReadF32BE(D + P); P += 4;
        G.V1 = ReadF32BE(D + P); P += 4;
        G.LeftBearing = ReadI16BE(D + P); P += 2;
        G.DrawWidthMinusOne = ReadI16BE(D + P); P += 2;
        G.PostAdvance = ReadI16BE(D + P); P += 2;
    }

    const int32 CharMapCount = static_cast<int32>(ReadU32BE(D + P)); P += 4;
    if (CharMapCount < 0 || CharMapCount > 131072 || P + CharMapCount * 2 + 88 > Size)
    {
        OutError = FString::Printf(TEXT("invalid charmap count %d"), CharMapCount);
        return false;
    }

    OutFont.CharMap.SetNumUninitialized(CharMapCount);
    for (int32 i = 0; i < CharMapCount; ++i)
    {
        OutFont.CharMap[i] = ReadU16BE(D + P);
        P += 2;
    }

    const uint32 TexMagic = ReadU32BE(D + P);
    if (TexMagic != 0xFFFFFFFEu)
    {
        OutError = FString::Printf(TEXT("unexpected embedded tex magic 0x%08X"), TexMagic);
        return false;
    }

    OutFont.AtlasWidth = static_cast<int32>(ReadU32BE(D + P + 0x10));
    OutFont.AtlasHeight = static_cast<int32>(ReadU32BE(D + P + 0x14));
    OutFont.bTexelUvs = true;
    P += 88;

    const int32 ExpectedBytes = (OutFont.AtlasWidth * OutFont.AtlasHeight) / 2;
    const int32 ActualBytes = Size - P;
    if (OutFont.AtlasWidth <= 0 || OutFont.AtlasHeight <= 0 || ActualBytes < ExpectedBytes)
    {
        OutError = FString::Printf(TEXT("atlas payload mismatch (%d < %d for %dx%d)"),
            ActualBytes, ExpectedBytes, OutFont.AtlasWidth, OutFont.AtlasHeight);
        return false;
    }

    TArray<uint8> Swapped;
    Swapped.SetNumUninitialized(ExpectedBytes);
    FMemory::Memcpy(Swapped.GetData(), D + P, ExpectedBytes);
    SwapWords16(Swapped.GetData(), ExpectedBytes);

    TArray<uint8> Untiled;
    const int32 WidthBlocks = (OutFont.AtlasWidth + 3) / 4;
    const int32 HeightBlocks = (OutFont.AtlasHeight + 3) / 4;
    FAlbionAssetDecoders::UntileXbox360(Swapped.GetData(), Swapped.Num(), WidthBlocks, HeightBlocks, 8, Untiled);

    TArray<uint8> Bgra;
    DecodeBc4ToWhiteCoverageBgra8(Untiled.GetData(), OutFont.AtlasWidth, OutFont.AtlasHeight, Bgra);

    UTexture2D* Tex = CreateAtlasTexture(OutFont.AtlasWidth, OutFont.AtlasHeight, Bgra);
    if (!Tex)
    {
        OutError = TEXT("failed to create UTexture2D for bft atlas");
        return false;
    }
    OutFont.AtlasTexture.Reset(Tex);
    return true;
}

bool FAlbionBitmapFontLibrary::LoadFromGameDataRoot(const FString& GameDataRoot, const FString& Culture)
{
    bLoaded = false;
    SourceDirectory.Reset();
    for (int32 i = 0; i < 3; ++i) Fonts[i] = FAlbionBitmapFont{};

    TArray<FString> Candidates;
    const FString Roots[2] = { GameDataRoot, FPaths::Combine(GameDataRoot, TEXT("data")) };
    const FString Cultures[2] = { Culture, TEXT("en-uk") };
    for (const FString& C : Cultures)
    {
        if (C.IsEmpty()) continue;
        for (const FString& R : Roots)
        {
            const FString Dir = FPaths::Combine(R, TEXT("language"), C, TEXT("fonts"));
            if (FPaths::DirectoryExists(Dir))
            {
                Candidates.AddUnique(Dir);
            }
        }
    }

    if (Candidates.Num() == 0)
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[BgfFont] No Fable II fonts directory found under '%s'"), *GameDataRoot);
        return false;
    }

    SourceDirectory = Candidates[0];
    static const TCHAR* FileNames[3] = { TEXT("gui_small.bft"), TEXT("gui_normal.bft"), TEXT("gui_large.bft") };

    int32 LoadedCount = 0;
    for (int32 b = 0; b < 3; ++b)
    {
        const FString FullPath = FPaths::Combine(SourceDirectory, FileNames[b]);
        TArray<uint8> Bytes;
        if (!FFileHelper::LoadFileToArray(Bytes, *FullPath))
        {
            UE_LOG(LogAlbionHost, Warning, TEXT("[BgfFont] Failed to read '%s'"), *FullPath);
            continue;
        }
        FString Err;
        if (ParseBftFile(Bytes, Fonts[b], Err))
        {
            ++LoadedCount;
            UE_LOG(LogAlbionHost, Display, TEXT("[BgfFont] Loaded '%s' | glyphs=%d lineH=%d atlas=%dx%d"),
                FileNames[b], Fonts[b].Glyphs.Num(), Fonts[b].LineHeight, Fonts[b].AtlasWidth, Fonts[b].AtlasHeight);
        }
        else
        {
            UE_LOG(LogAlbionHost, Warning, TEXT("[BgfFont] Failed to parse '%s': %s"), *FullPath, *Err);
        }
    }

    bLoaded = (LoadedCount > 0);
    return bLoaded;
}

int32 FAlbionBitmapFontLibrary::GetLoadedBucketCount() const
{
    int32 C = 0;
    for (int32 i = 0; i < 3; ++i)
    {
        if (Fonts[i].IsValid()) ++C;
    }
    return C;
}

void FAlbionBitmapFontLibrary::SelectBucketAndScale(int32 PointSize, EAlbionFontBucket& OutBucket, float& OutScale)
{
    const int32 Sz = FMath::Max(6, PointSize);
    if (Sz < 18)
    {
        OutBucket = EAlbionFontBucket::Small;
        OutScale = static_cast<float>(Sz) / 18.0f;
    }
    else if (Sz == 18)
    {
        OutBucket = EAlbionFontBucket::Normal;
        OutScale = 1.0f;
    }
    else
    {
        OutBucket = EAlbionFontBucket::Large;
        OutScale = (Sz > 24) ? (static_cast<float>(Sz) / 24.0f) : 1.0f;
    }
}

const FAlbionBitmapFont* FAlbionBitmapFontLibrary::GetFontForSize(int32 PointSize, float& OutScale) const
{
    EAlbionFontBucket Bucket = EAlbionFontBucket::Normal;
    SelectBucketAndScale(PointSize, Bucket, OutScale);
    if (Fonts[static_cast<int32>(Bucket)].IsValid())
    {
        return &Fonts[static_cast<int32>(Bucket)];
    }
    static const int32 FallbackOrder[3] = { 1, 0, 2 };
    for (int32 idx : FallbackOrder)
    {
        if (Fonts[idx].IsValid()) return &Fonts[idx];
    }
    return nullptr;
}

void FAlbionBitmapFontLibrary::MeasureText(
    const FAlbionBgfTextParams& Params,
    float& OutWidth,
    float& OutHeight,
    int32& OutLines) const
{
    OutWidth = 0.0f;
    OutHeight = 0.0f;
    OutLines = 0;
    if (!bLoaded || Params.Text.IsEmpty()) return;

    float Scale = 1.0f;
    const FAlbionBitmapFont* Font = GetFontForSize(Params.PointSize, Scale);
    if (!Font) return;

    TArray<TArray<FLayoutCell>> Paragraphs;
    ParseParagraphs(Params.Text, *Font, Paragraphs);
    if (Paragraphs.Num() == 0) return;

    const float WrapW = (Params.WrapMode == 1 && Params.BoxWidth > 1.0f)
        ? (Params.BoxWidth / FMath::Max(Scale, 1e-4f))
        : 0.0f;
    TArray<FLayoutLine> Lines;
    WrapParagraphs(Paragraphs, WrapW, Lines);
    if (Lines.Num() == 0) return;

    float MaxW = 0.0f;
    for (const FLayoutLine& L : Lines)
    {
        MaxW = FMath::Max(MaxW, L.Width);
    }
    OutLines = Lines.Num();
    OutWidth = MaxW * Scale;
    OutHeight = static_cast<float>(Lines.Num() * (Font->LineHeight + 1)) * Scale;
}

void FAlbionBitmapFontLibrary::EmitTextQuads(
    const FAlbionBgfTextParams& Params,
    const float LocalToCanvas[6],
    float CanvasW,
    float CanvasH,
    bool bHasClipRect,
    const FVector4f& ClipRectCanvas,
    const TFunctionRef<UTexture2D*(const FString&)>& ResolveTextureFn,
    TArray<FAlbionBgfDrawQuad>& OutQuads) const
{
    if (!bLoaded || Params.Text.IsEmpty() || Params.Opacity01 <= 0.01f) return;

    float Scale = 1.0f;
    const FAlbionBitmapFont* Font = GetFontForSize(Params.PointSize, Scale);
    if (!Font || !Font->IsValid()) return;

    TArray<TArray<FLayoutCell>> Paragraphs;
    ParseParagraphs(Params.Text, *Font, Paragraphs);
    if (Paragraphs.Num() == 0) return;

    const float WrapW = (Params.WrapMode == 1 && Params.BoxWidth > 1.0f)
        ? (Params.BoxWidth / FMath::Max(Scale, 1e-4f))
        : 0.0f;
    TArray<FLayoutLine> Lines;
    WrapParagraphs(Paragraphs, WrapW, Lines);
    if (Lines.Num() == 0) return;

    const float LineAdvance = static_cast<float>(Font->LineHeight + 1);
    const float QuadHeight = static_cast<float>(Font->LineHeight + 1);
    float MeasuredWidth = 0.0f;
    for (const FLayoutLine& L : Lines)
    {
        MeasuredWidth = FMath::Max(MeasuredWidth, L.Width);
    }
    const float MeasuredHeight = static_cast<float>(Lines.Num()) * QuadHeight;

    const float BlockLeft = (Params.HorzAlign == 0) ? 0.0f
        : ((Params.HorzAlign == 2) ? -MeasuredWidth : (-MeasuredWidth * 0.5f));
    const float BlockTop = (Params.VertAlign == 0) ? 0.0f
        : ((Params.VertAlign == 2) ? MeasuredHeight : (MeasuredHeight * 0.5f));

    auto Xform = [&](float X, float Y) -> FVector2f
    {
        return FVector2f(
            LocalToCanvas[0] * X + LocalToCanvas[1] * Y + LocalToCanvas[2],
            LocalToCanvas[3] * X + LocalToCanvas[4] * Y + LocalToCanvas[5]);
    };

    UTexture2D* AtlasTex = Font->AtlasTexture.Get();
    int32 SubOrder = 0;

    for (int32 li = 0; li < Lines.Num(); ++li)
    {
        const FLayoutLine& Line = Lines[li];
        float PenX = (Params.HorzAlign == 0) ? BlockLeft
            : ((Params.HorzAlign == 2) ? (BlockLeft + (MeasuredWidth - Line.Width))
                : (BlockLeft + (MeasuredWidth - Line.Width) * 0.5f));
        const float LineTop = BlockTop - static_cast<float>(li) * LineAdvance;

        for (int32 ci = 0; ci < Line.Cells.Num(); ++ci)
        {
            const FLayoutCell& Cell = Line.Cells[ci];
            if (Cell.Icon)
            {
                const float IconW = (Cell.Icon->bDoubleWidth ? 2.0f * QuadHeight : QuadHeight) * Scale;
                const float IconH = QuadHeight * Scale;
                const float Lx = PenX * Scale;
                const float Ty = LineTop * Scale;
                if (UTexture2D* IconTex = ResolveTextureFn(FString(Cell.Icon->TexturePath)))
                {
                    FVector2f C[4] = {
                        Xform(Lx,         Ty),
                        Xform(Lx,         Ty - IconH),
                        Xform(Lx + IconW, Ty - IconH),
                        Xform(Lx + IconW, Ty)
                    };
                    FVector2f UV[4] = {
                        FVector2f(0.0f, 0.0f),
                        FVector2f(0.0f, 1.0f),
                        FVector2f(1.0f, 1.0f),
                        FVector2f(1.0f, 0.0f)
                    };
                    FAlbionBgfPresentation::EmitClippedQuad(
                        IconTex, C, UV,
                        FLinearColor(1.0f, 1.0f, 1.0f, Params.Opacity01),
                        Params.SortZ - 0.01f,
                        Params.DocOrder * 1024 + (++SubOrder),
                        CanvasW, CanvasH,
                        bHasClipRect, ClipRectCanvas,
                        OutQuads);
                }
                PenX += Cell.Advance;
                continue;
            }

            // Emit crisp dark keycap backing plate + bronze/cream rim behind inline PC keycap runs
            if (Cell.KeycapGroup > 0 && Cell.bKeycapStart)
            {
                float RunW = 0.0f;
                for (int32 k = ci; k < Line.Cells.Num() && Line.Cells[k].KeycapGroup == Cell.KeycapGroup; ++k)
                {
                    RunW += Line.Cells[k].Advance;
                }
                const float PLx = (PenX + 1.0f) * Scale;
                const float PRx = (PenX + RunW - 1.0f) * Scale;
                const float PTy = (LineTop + 1.5f) * Scale;
                const float PBy = (LineTop - QuadHeight - 1.5f) * Scale;
                const FVector2f RimC[4] = { Xform(PLx, PTy), Xform(PLx, PBy), Xform(PRx, PBy), Xform(PRx, PTy) };
                FAlbionBgfPresentation::EmitSolidQuad(
                    RimC, FLinearColor(0.85f, 0.80f, 0.68f, 0.96f * Params.Opacity01),
                    Params.SortZ + 0.03f, Params.DocOrder * 1024 + (++SubOrder),
                    CanvasW, CanvasH, bHasClipRect, ClipRectCanvas, OutQuads);
                const float InPad = 1.5f * Scale;
                const FVector2f FillC[4] = {
                    Xform(PLx + InPad, PTy - InPad), Xform(PLx + InPad, PBy + InPad),
                    Xform(PRx - InPad, PBy + InPad), Xform(PRx - InPad, PTy - InPad)
                };
                FAlbionBgfPresentation::EmitSolidQuad(
                    FillC, FLinearColor(0.10f, 0.09f, 0.07f, 0.94f * Params.Opacity01),
                    Params.SortZ + 0.02f, Params.DocOrder * 1024 + (++SubOrder),
                    CanvasW, CanvasH, bHasClipRect, ClipRectCanvas, OutQuads);
                PenX += 5.0f;
            }

            const FAlbionBitmapGlyph& G = Font->GetGlyph(static_cast<int32>(Cell.Char));
            const float GlyphLeft = PenX + static_cast<float>(G.LeftBearing);
            PenX = GlyphLeft + static_cast<float>(G.PostAdvance);
            if (Cell.KeycapGroup > 0 && Cell.bKeycapEnd)
            {
                PenX += 5.0f;
            }
            const int32 DrawW = G.DrawWidth();
            if (DrawW <= 0) continue;

            float U0, V0, U1, V1;
            Font->GetGlyphUvRect(G, U0, V0, U1, V1);

            const float Lx = GlyphLeft * Scale;
            const float Rx = (GlyphLeft + static_cast<float>(DrawW)) * Scale;
            const float Ty = LineTop * Scale;
            const float By = (LineTop - QuadHeight) * Scale;

            FVector2f C[4] = {
                Xform(Lx, Ty),
                Xform(Lx, By),
                Xform(Rx, By),
                Xform(Rx, Ty)
            };
            FVector2f UV[4] = {
                FVector2f(U0, V0),
                FVector2f(U0, V1),
                FVector2f(U1, V1),
                FVector2f(U1, V0)
            };

            FLinearColor Col = Params.Color;
            Col.A = Params.Opacity01;
            if (Cell.bHasColorOverride)
            {
                if (Cell.KeycapGroup > 0)
                {
                    Col.R = Cell.ColorOverride.R;
                    Col.G = Cell.ColorOverride.G;
                    Col.B = Cell.ColorOverride.B;
                }
                else
                {
                    Col.R *= Cell.ColorOverride.R;
                    Col.G *= Cell.ColorOverride.G;
                    Col.B *= Cell.ColorOverride.B;
                }
                if (Cell.bForceOpaque) Col.A = 1.0f;
            }

            if (Params.bDropShadow && Cell.KeycapGroup == 0)
            {
                const FVector2f ShC[4] = {
                    Xform(Lx + 1.5f, Ty - 1.5f),
                    Xform(Lx + 1.5f, By - 1.5f),
                    Xform(Rx + 1.5f, By - 1.5f),
                    Xform(Rx + 1.5f, Ty - 1.5f)
                };
                FAlbionBgfPresentation::EmitClippedQuad(
                    AtlasTex, ShC, UV,
                    FLinearColor(0.04f, 0.03f, 0.02f, 0.80f * Col.A),
                    Params.SortZ + 0.015f,
                    Params.DocOrder * 1024 + (++SubOrder),
                    CanvasW, CanvasH,
                    bHasClipRect, ClipRectCanvas,
                    OutQuads);
            }

            FAlbionBgfPresentation::EmitClippedQuad(
                AtlasTex, C, UV, Col,
                Params.SortZ,
                Params.DocOrder * 1024 + (++SubOrder),
                CanvasW, CanvasH,
                bHasClipRect, ClipRectCanvas,
                OutQuads);
        }
    }
}

void FAlbionBitmapFontLibrary::EmitKeycapBadge(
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
    TArray<FAlbionBgfDrawQuad>& OutQuads) const
{
    if (!bLoaded || RawKeyLabel.IsEmpty() || Opacity01 <= 0.01f) return;

    FString Clean = RawKeyLabel.TrimStartAndEnd();
    if (Clean.StartsWith(TEXT("[")) && Clean.EndsWith(TEXT("]")) && Clean.Len() > 2)
    {
        Clean = Clean.Mid(1, Clean.Len() - 2);
    }

    FAlbionBgfTextParams TP;
    TP.Text = Clean;
    TP.PointSize = (Clean.Len() > 3) ? FMath::Min(PointSize, 13) : PointSize;
    TP.HorzAlign = 1;
    TP.VertAlign = 1;
    TP.Color = FLinearColor(0.96f, 0.93f, 0.86f, 1.0f);
    TP.Opacity01 = Opacity01;
    TP.SortZ = SortZ - 0.02f;
    TP.DocOrder = DocOrder + 2;

    float TW = 0.0f, TH = 0.0f;
    int32 TL = 0;
    MeasureText(TP, TW, TH, TL);
    const float HalfW = FMath::Max(12.5f, TW * 0.5f + 7.0f);
    const float HalfH = FMath::Max(11.5f, TH * 0.5f + 3.5f);

    // Subtle drop shadow + bronze/cream rim + dark obsidian keycap fill (Engine_UiKeyGlyphs.Styles.cs)
    const FVector2f RimC[4] = {
        FVector2f(CenterX - HalfW, CenterY + HalfH),
        FVector2f(CenterX - HalfW, CenterY - HalfH),
        FVector2f(CenterX + HalfW, CenterY - HalfH),
        FVector2f(CenterX + HalfW, CenterY + HalfH)
    };
    FAlbionBgfPresentation::EmitSolidQuad(
        RimC, FLinearColor(0.85f, 0.80f, 0.68f, 0.96f * Opacity01),
        SortZ + 0.02f, DocOrder * 1024,
        CanvasW, CanvasH, bHasClipRect, ClipRectCanvas, OutQuads);

    constexpr float Rim = 1.6f;
    const FVector2f FillC[4] = {
        FVector2f(CenterX - HalfW + Rim, CenterY + HalfH - Rim),
        FVector2f(CenterX - HalfW + Rim, CenterY - HalfH + Rim),
        FVector2f(CenterX + HalfW - Rim, CenterY - HalfH + Rim),
        FVector2f(CenterX + HalfW - Rim, CenterY + HalfH - Rim)
    };
    FAlbionBgfPresentation::EmitSolidQuad(
        FillC, FLinearColor(0.10f, 0.09f, 0.07f, 0.94f * Opacity01),
        SortZ + 0.01f, DocOrder * 1024 + 1,
        CanvasW, CanvasH, bHasClipRect, ClipRectCanvas, OutQuads);

    const float M6[6] = { 1.0f, 0.0f, CenterX, 0.0f, 1.0f, CenterY };
    EmitTextQuads(TP, M6, CanvasW, CanvasH, bHasClipRect, ClipRectCanvas, ResolveTextureFn, OutQuads);
}
