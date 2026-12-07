#include "AlbionBgfPresentation.h"
#include "AlbionInputBindings.h"
#include "AlbionBitmapFont.h"
#include "AlbionBnkFileSystem.h"
#include "AlbionHostBridge.h"
#include "AlbionModHost.h"
#include "Engine/Texture2D.h"
#include "Misc/Paths.h"

struct FAlbionBsgNode
{
    int32 ParentIndex = -1;
    uint32 ObjectId = 0;
    uint8 NodeType = 0;
    float PosX = 0.0f, PosY = 0.0f, PosZ = 0.0f;
    float RotX = 0.0f, RotY = 0.0f, RotZ = 0.0f;
    float ScaleX = 1.0f, ScaleY = 1.0f, ScaleZ = 1.0f;
    float PivotX = 0.0f, PivotY = 0.0f, PivotZ = 0.0f;
    float Opacity = 1.0f;
};

namespace
{
    constexpr uint32 kBgfAttrMask = 0x07FFFFFFu;
    constexpr uint32 kHeadlessOrdinalFlag = 0x80000000u;

    struct FBgfReader
    {
        const uint8* Data = nullptr;
        int32 Size = 0;
        int32 Pos = 0;
        bool bBigEndian = false;

        bool Has(int32 N) const { return Pos >= 0 && N >= 0 && (Pos + N) <= Size; }

        uint8 U8()
        {
            if (!Has(1)) return 0;
            return Data[Pos++];
        }
        uint16 U16()
        {
            if (!Has(2)) return 0;
            uint16 V = 0;
            if (bBigEndian)
            {
                V = (static_cast<uint16>(Data[Pos]) << 8) | static_cast<uint16>(Data[Pos + 1]);
            }
            else
            {
                V = static_cast<uint16>(Data[Pos]) | (static_cast<uint16>(Data[Pos + 1]) << 8);
            }
            Pos += 2;
            return V;
        }
        uint32 U32()
        {
            if (!Has(4)) return 0;
            uint32 V = 0;
            if (bBigEndian)
            {
                V = (static_cast<uint32>(Data[Pos]) << 24) |
                    (static_cast<uint32>(Data[Pos + 1]) << 16) |
                    (static_cast<uint32>(Data[Pos + 2]) << 8) |
                    static_cast<uint32>(Data[Pos + 3]);
            }
            else
            {
                V = static_cast<uint32>(Data[Pos]) |
                    (static_cast<uint32>(Data[Pos + 1]) << 8) |
                    (static_cast<uint32>(Data[Pos + 2]) << 16) |
                    (static_cast<uint32>(Data[Pos + 3]) << 24);
            }
            Pos += 4;
            return V;
        }
        float F32()
        {
            const uint32 Bits = U32();
            float F = 0.0f;
            FMemory::Memcpy(&F, &Bits, sizeof(float));
            return F;
        }
        float TimeF32()
        {
            return static_cast<float>(U32());
        }
        FAlbionBgfPresentation::FAttribute ReadAttr()
        {
            const uint32 Packed = U32();
            const uint32 Value = U32();
            FAlbionBgfPresentation::FAttribute A;
            A.Id = Packed & kBgfAttrMask;
            A.Type = static_cast<uint8>((Packed >> 27) & 7u);
            A.RawValue = Value;
            return A;
        }
    };

    uint32 ReadU32At(const uint8* D, int32 Off, bool bBE)
    {
        if (bBE)
        {
            return (static_cast<uint32>(D[Off]) << 24) |
                   (static_cast<uint32>(D[Off + 1]) << 16) |
                   (static_cast<uint32>(D[Off + 2]) << 8) |
                   static_cast<uint32>(D[Off + 3]);
        }
        return static_cast<uint32>(D[Off]) |
               (static_cast<uint32>(D[Off + 1]) << 8) |
               (static_cast<uint32>(D[Off + 2]) << 16) |
               (static_cast<uint32>(D[Off + 3]) << 24);
    }

    float ReadF32At(const uint8* D, int32 Off, bool bBE)
    {
        const uint32 Bits = ReadU32At(D, Off, bBE);
        float F = 0.0f;
        FMemory::Memcpy(&F, &Bits, sizeof(float));
        return F;
    }

    bool IsSpatialElement(uint8 ElemType)
    {
        return ElemType == 1 || ElemType == 2 || ElemType == 3 || ElemType == 4 || ElemType == 7;
    }

    bool TryGetAttr(const TArray<FAlbionBgfPresentation::FAttribute>& Attrs, uint32 Id, FAlbionBgfPresentation::FAttribute& Out)
    {
        for (const FAlbionBgfPresentation::FAttribute& A : Attrs)
        {
            if (A.Id == Id)
            {
                Out = A;
                return true;
            }
        }
        return false;
    }

    // 2D affine matrix in Gameface canvas space (X right, Y up):
    // [ M00 M01 Tx ]
    // [ M10 M11 Ty ]
    struct FBgfMat2D
    {
        float M00 = 1.0f, M01 = 0.0f, Tx = 0.0f;
        float M10 = 0.0f, M11 = 1.0f, Ty = 0.0f;

        static FBgfMat2D FromNode(float PosX, float PosY, float RotZRad, float ScaleX, float ScaleY, float PivotX, float PivotY)
        {
            const float C = FMath::Cos(RotZRad);
            const float S = FMath::Sin(RotZRad);
            const float A00 = C * ScaleX;
            const float A01 = -S * ScaleY;
            const float A10 = S * ScaleX;
            const float A11 = C * ScaleY;
            FBgfMat2D M;
            M.M00 = A00;
            M.M01 = A01;
            M.M10 = A10;
            M.M11 = A11;
            M.Tx = PosX - (A00 * PivotX + A01 * PivotY);
            M.Ty = PosY - (A10 * PivotX + A11 * PivotY);
            return M;
        }

        FBgfMat2D Multiply(const FBgfMat2D& Rhs) const
        {
            FBgfMat2D Out;
            Out.M00 = M00 * Rhs.M00 + M01 * Rhs.M10;
            Out.M01 = M00 * Rhs.M01 + M01 * Rhs.M11;
            Out.Tx  = M00 * Rhs.Tx  + M01 * Rhs.Ty + Tx;
            Out.M10 = M10 * Rhs.M00 + M11 * Rhs.M10;
            Out.M11 = M10 * Rhs.M01 + M11 * Rhs.M11;
            Out.Ty  = M10 * Rhs.Tx  + M11 * Rhs.Ty + Ty;
            return Out;
        }

        FVector2f TransformPoint(float X, float Y) const
        {
            return FVector2f(M00 * X + M01 * Y + Tx, M10 * X + M11 * Y + Ty);
        }

        void ToArray6(float Out[6]) const
        {
            Out[0] = M00; Out[1] = M01; Out[2] = Tx;
            Out[3] = M10; Out[4] = M11; Out[5] = Ty;
        }
    };

    struct FClipVert
    {
        FVector2f Pos;
        FVector2f UV;
    };

    // Clip convex polygon against one half-plane using Sutherland-Hodgman.
    // Plane 0: X >= Bound, Plane 1: X <= Bound, Plane 2: Y >= Bound, Plane 3: Y <= Bound.
    template <int32 Capacity>
    int32 ClipPolyPlane(const FClipVert* InVerts, int32 InCount, FClipVert (&OutVerts)[Capacity], int32 PlaneKind, float Bound)
    {
        if (InCount < 3) return 0;
        auto EvalDist = [PlaneKind, Bound](const FVector2f& P) -> float
        {
            switch (PlaneKind)
            {
                case 0: return P.X - Bound;
                case 1: return Bound - P.X;
                case 2: return P.Y - Bound;
                default: return Bound - P.Y;
            }
        };

        int32 OutCount = 0;
        FClipVert Prev = InVerts[InCount - 1];
        float PrevD = EvalDist(Prev.Pos);
        for (int32 i = 0; i < InCount; ++i)
        {
            const FClipVert& Cur = InVerts[i];
            const float CurD = EvalDist(Cur.Pos);
            const bool bPrevIn = (PrevD >= -1e-4f);
            const bool bCurIn = (CurD >= -1e-4f);

            if (bPrevIn != bCurIn && OutCount < Capacity)
            {
                const float Denom = PrevD - CurD;
                const float T = (FMath::Abs(Denom) > 1e-6f) ? FMath::Clamp(PrevD / Denom, 0.0f, 1.0f) : 0.0f;
                FClipVert Inter;
                Inter.Pos = FMath::Lerp(Prev.Pos, Cur.Pos, T);
                Inter.UV = FMath::Lerp(Prev.UV, Cur.UV, T);
                OutVerts[OutCount++] = Inter;
            }
            if (bCurIn && OutCount < Capacity)
            {
                OutVerts[OutCount++] = Cur;
            }
            Prev = Cur;
            PrevD = CurD;
        }
        return OutCount;
    }

    // The charge layers are rectangular atlas quads. Clip them to the pip so
    // scrubbing the authored fill width cannot paint outside the round badge.
    bool EmitSpellChargeFill(FAlbionBgfDrawQuad Draw, const FVector2f (&Corners)[4],
        const FVector2f (&UVs)[4], const FVector2f& Center, float Radius, float CanvasW, float CanvasH,
        bool bHasClipRect, const FVector4f& ClipRect, TArray<FAlbionBgfDrawQuad>& OutQuads)
    {
        const FVector2f U = Corners[3] - Corners[0];
        const FVector2f V = Corners[1] - Corners[0];
        const float Area = FVector2f::CrossProduct(U, V);
        if (FMath::Abs(Area) <= UE_SMALL_NUMBER || Radius <= 0.0f) return false;

        constexpr int32 Sides = 20;
        FClipVert A[Sides + 8]{};
        FClipVert B[Sides + 8]{};
        static const TStaticArray<FVector2f, Sides> Circle = []
        {
            TStaticArray<FVector2f, Sides> Directions;
            for (int32 I = 0; I < Sides; ++I)
            {
                const float Angle = -2.0f * UE_PI * I / Sides;
                Directions[I] = FVector2f(FMath::Cos(Angle), FMath::Sin(Angle));
            }
            return Directions;
        }();
        for (int32 I = 0; I < Sides; ++I)
        {
            const FVector2f D = Center + Circle[I] * Radius - Corners[0];
            A[I].Pos = FVector2f(FVector2f::CrossProduct(D, V), FVector2f::CrossProduct(U, D)) / Area;
        }

        int32 Count = ClipPolyPlane(A, Sides, B, 0, 0.0f);
        Count = ClipPolyPlane(B, Count, A, 1, 1.0f);
        Count = ClipPolyPlane(A, Count, B, 2, 0.0f);
        Count = ClipPolyPlane(B, Count, A, 3, 1.0f);
        for (int32 I = 0; I < Count; ++I)
        {
            const FVector2f P = A[I].Pos;
            A[I].Pos = Corners[0] + P.X * U + P.Y * V;
            A[I].UV = UVs[0] + P.X * (UVs[3] - UVs[0]) + P.Y * (UVs[1] - UVs[0]);
        }
        if (bHasClipRect)
        {
            Count = ClipPolyPlane(A, Count, B, 0, ClipRect.X);
            Count = ClipPolyPlane(B, Count, A, 1, ClipRect.Z);
            Count = ClipPolyPlane(A, Count, B, 2, ClipRect.Y);
            Count = ClipPolyPlane(B, Count, A, 3, ClipRect.W);
        }

        // Slate's existing polygon payload fits eight vertices. Split the fan
        // at shared edges without overlapping triangles or changing the UVs.
        constexpr int32 FanSpan = UE_ARRAY_COUNT(Draw.PolyNorm) - 2;
        for (int32 First = 1; First + 1 < Count; First += FanSpan)
        {
            Draw.VertexCount = FMath::Min(Count - First + 1, FanSpan + 2);
            for (int32 I = 0; I < Draw.VertexCount; ++I)
            {
                const FClipVert& Vertex = A[I == 0 ? 0 : First + I - 1];
                Draw.PolyNorm[I] = FVector2f(0.5f + Vertex.Pos.X / CanvasW, 0.5f - Vertex.Pos.Y / CanvasH);
                Draw.PolyUV[I] = Vertex.UV;
            }
            OutQuads.Add(Draw);
        }
        return Count >= 3;
    }

    struct FMeterTrackOverride
    {
        bool bPosX = false; float PosX = 0.0f;
        bool bPosY = false; float PosY = 0.0f;
        bool bRotZ = false; float RotZ = 0.0f;
        bool bScaleX = false; float ScaleX = 1.0f;
        bool bScaleY = false; float ScaleY = 1.0f;
        bool bOpacity = false; float Opacity = 100.0f;
        bool bScaleU = false; float ScaleU = 1.0f;
        bool bScaleV = false; float ScaleV = 1.0f;
        bool bPosU = false; float PosU = 0.0f;
        bool bPosV = false; float PosV = 0.0f;
    };

    float ComputeSlideClockMs(double ElapsedMs, int32 DurationMs, uint8 Flags)
    {
        if (ElapsedMs <= 0.0) return 0.0f;
        if (DurationMs <= 0) return static_cast<float>(FMath::Min(ElapsedMs, 1e9));
        const int32 Passes = Flags & 3;
        const bool bPingPong = (Flags & 8) != 0;
        double Raw = ElapsedMs;
        if (Passes != 0)
        {
            const double MaxMs = static_cast<double>(Passes) * static_cast<double>(DurationMs);
            if (Raw >= MaxMs)
            {
                if (bPingPong && (Passes % 2 == 0)) return 0.0f;
                return static_cast<float>(DurationMs);
            }
        }
        const int64 Cycle = static_cast<int64>(Raw / static_cast<double>(DurationMs));
        const double Rem = FMath::Fmod(Raw, static_cast<double>(DurationMs));
        if (bPingPong && ((Cycle & 1LL) != 0LL))
        {
            return static_cast<float>(static_cast<double>(DurationMs) - Rem);
        }
        return static_cast<float>(Rem);
    }

    int32 HexVal(TCHAR C)
    {
        if (C >= TEXT('0') && C <= TEXT('9')) return C - TEXT('0');
        if (C >= TEXT('a') && C <= TEXT('f')) return 10 + (C - TEXT('a'));
        if (C >= TEXT('A') && C <= TEXT('F')) return 10 + (C - TEXT('A'));
        return -1;
    }
}

uint32 FAlbionBgfPresentation::SdbmHash(const char* Str)
{
    uint32 H = 0;
    int32 N = 0;
    if (Str)
    {
        while (Str[N] != '\0')
        {
            if (N >= 100) return H;
            const int8 SignedByte = static_cast<int8>(Str[N]);
            H = H * 65599u + static_cast<uint32>(static_cast<int32>(SignedByte));
            ++N;
        }
    }
    return H * 65599u;
}

uint32 FAlbionBgfPresentation::AttributeId(const char* Name)
{
    return SdbmHash(Name) & kBgfAttrMask;
}

FString FAlbionBgfPresentation::PercentDecode(const FString& In)
{
    int32 Pct = INDEX_NONE;
    if (!In.FindChar(TEXT('%'), Pct)) return In;

    TArray<uint8> Bytes;
    Bytes.Reserve(In.Len());
    const int32 Len = In.Len();
    for (int32 i = 0; i < Len; ++i)
    {
        if (In[i] == TEXT('%') && i + 2 < Len)
        {
            const int32 Hi = HexVal(In[i + 1]);
            const int32 Lo = HexVal(In[i + 2]);
            if (Hi >= 0 && Lo >= 0)
            {
                Bytes.Add(static_cast<uint8>((Hi << 4) | Lo));
                i += 2;
                continue;
            }
        }
        Bytes.Add(static_cast<uint8>(In[i] & 0xFF));
    }
    if (Bytes.Num() == 0) return FString();
    FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
    return FString(Conv.Length(), Conv.Get());
}

bool FAlbionBgfPresentation::EmitClippedQuad(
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
    TArray<FAlbionBgfDrawQuad>& OutQuads)
{
    if (!Texture || Color.A <= 0.005f || CanvasW <= 1.0f || CanvasH <= 1.0f) return false;

    FClipVert BufA[8];
    FClipVert BufB[8];
    int32 Count = 4;
    for (int32 k = 0; k < 4; ++k)
    {
        BufA[k].Pos = CornersCanvas[k];
        BufA[k].UV = UVs[k];
    }

    if (bHasClipRect)
    {
        Count = ClipPolyPlane(BufA, Count, BufB, 0, ClipRectCanvas.X); // X >= MinX
        Count = ClipPolyPlane(BufB, Count, BufA, 1, ClipRectCanvas.Z); // X <= MaxX
        Count = ClipPolyPlane(BufA, Count, BufB, 2, ClipRectCanvas.Y); // Y >= MinY
        Count = ClipPolyPlane(BufB, Count, BufA, 3, ClipRectCanvas.W); // Y <= MaxY
        if (Count < 3) return false;
    }

    FAlbionBgfDrawQuad DQ;
    DQ.Texture = Texture;
    DQ.VertexCount = FMath::Clamp(Count, 3, 8);
    for (int32 k = 0; k < DQ.VertexCount; ++k)
    {
        DQ.PolyNorm[k] = FVector2f(
            0.5f + (BufA[k].Pos.X / CanvasW),
            0.5f - (BufA[k].Pos.Y / CanvasH));
        DQ.PolyUV[k] = BufA[k].UV;
    }
    DQ.Color = Color;
    DQ.SortZ = SortZ;
    DQ.DocOrder = DocOrder;
    OutQuads.Add(DQ);
    return true;
}

bool FAlbionBgfPresentation::EmitSolidQuad(
    const FVector2f CornersCanvas[4],
    const FLinearColor& Color,
    float SortZ,
    int32 DocOrder,
    float CanvasW,
    float CanvasH,
    bool bHasClipRect,
    const FVector4f& ClipRectCanvas,
    TArray<FAlbionBgfDrawQuad>& OutQuads)
{
    if (Color.A <= 0.005f || CanvasW <= 1.0f || CanvasH <= 1.0f) return false;

    FClipVert BufA[8];
    FClipVert BufB[8];
    int32 Count = 4;
    static const FVector2f SolidUV[4] = {
        FVector2f(0.0f, 0.0f), FVector2f(0.0f, 1.0f), FVector2f(1.0f, 1.0f), FVector2f(1.0f, 0.0f)
    };
    for (int32 k = 0; k < 4; ++k)
    {
        BufA[k].Pos = CornersCanvas[k];
        BufA[k].UV = SolidUV[k];
    }

    if (bHasClipRect)
    {
        Count = ClipPolyPlane(BufA, Count, BufB, 0, ClipRectCanvas.X);
        Count = ClipPolyPlane(BufB, Count, BufA, 1, ClipRectCanvas.Z);
        Count = ClipPolyPlane(BufA, Count, BufB, 2, ClipRectCanvas.Y);
        Count = ClipPolyPlane(BufB, Count, BufA, 3, ClipRectCanvas.W);
        if (Count < 3) return false;
    }

    FAlbionBgfDrawQuad DQ;
    DQ.Texture = nullptr;
    DQ.MaterialResource = nullptr;
    DQ.bSolidColor = true;
    DQ.VertexCount = FMath::Clamp(Count, 3, 8);
    for (int32 k = 0; k < DQ.VertexCount; ++k)
    {
        DQ.PolyNorm[k] = FVector2f(
            0.5f + (BufA[k].Pos.X / CanvasW),
            0.5f - (BufA[k].Pos.Y / CanvasH));
        DQ.PolyUV[k] = BufA[k].UV;
    }
    DQ.Color = Color;
    DQ.SortZ = SortZ;
    DQ.DocOrder = DocOrder;
    OutQuads.Add(DQ);
    return true;
}

bool FAlbionBgfPresentation::ParseBgf(const TArray<uint8>& Bytes)
{
    if (Bytes.Num() < 0x24) return false;
    if (FMemory::Memcmp(Bytes.GetData() + 6, "AnarkBGF", 8) != 0) return false;

    FBgfReader R;
    R.Data = Bytes.GetData();
    R.Size = Bytes.Num();
    R.bBigEndian = (Bytes[0] == 1);

    R.Pos = 14;
    const uint32 Version = R.U32();
    if (Version != 3u) return false;

    R.Pos = 22;
    CanvasWidth = static_cast<int32>(R.U16());
    CanvasHeight = static_cast<int32>(R.U16());
    R.Pos = 0x20;

    // 1. Memory section
    const int32 MemSize = static_cast<int32>(R.U32());
    const int32 MemEnd = R.Pos + MemSize;
    if (MemSize < 19 * 4 || MemEnd > R.Size) return false;
    uint32 MemCounts[19] = {};
    for (int32 i = 0; i < 19; ++i) MemCounts[i] = R.U32();
    R.Pos = MemEnd;

    const int32 ElementCount = static_cast<int32>(MemCounts[0] + MemCounts[1]);
    const int32 StringCount = static_cast<int32>(MemCounts[6]);
    const int32 SlideCount = static_cast<int32>(MemCounts[14]);
    if (ElementCount <= 0 || ElementCount > 65536 || StringCount < 0 || StringCount > 65536) return false;

    // 2. String section
    const int32 StrSize = static_cast<int32>(R.U32());
    const int32 StrEnd = R.Pos + StrSize;
    if (StrEnd > R.Size) return false;
    Strings.SetNum(StringCount);
    for (int32 i = 0; i < StringCount; ++i)
    {
        const int32 Len = static_cast<int32>(R.U32());
        if (Len < 0 || !R.Has(Len)) return false;
        if (Len > 0)
        {
            FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(R.Data + R.Pos), Len);
            Strings[i] = FString(Conv.Length(), Conv.Get());
            R.Pos += Len;
        }
    }
    R.Pos = StrEnd;

    // 3. Element section
    const int32 ElemSize = static_cast<int32>(R.U32());
    const int32 ElemEnd = R.Pos + ElemSize;
    if (ElemEnd > R.Size) return false;
    Nodes.SetNum(ElementCount);
    for (int32 i = 0; i < ElementCount; ++i)
    {
        FNode& N = Nodes[i];
        N.Ordinal = i;
        N.NameHash = R.U32();
        N.ParentOrdinal = static_cast<int32>(R.U32());
        N.ObjectId = R.U32();
        N.Type = R.U8();
        N.Flags = R.U8();
        if ((N.Flags & 4u) != 0u)
        {
            (void)R.U8();
            (void)R.U32();
        }
        const int32 AttrCount = static_cast<int32>(R.U32());
        if (AttrCount < 0 || AttrCount > 2048 || !R.Has(AttrCount * 8)) return false;
        N.Attributes.SetNumUninitialized(AttrCount);
        for (int32 a = 0; a < AttrCount; ++a)
        {
            N.Attributes[a] = R.ReadAttr();
        }
    }
    R.Pos = ElemEnd;

    // 4. Contract section
    const int32 ConSize = static_cast<int32>(R.U32());
    if (R.Pos + ConSize > R.Size) return false;
    R.Pos += ConSize;

    // 5. Animation section
    const int32 AnimSize = static_cast<int32>(R.U32());
    const int32 AnimEnd = R.Pos + AnimSize;
    if (AnimEnd > R.Size) return false;
    Animations.Reset();
    AnimsByElement.Reset();
    if (AnimSize > 0)
    {
        int32 SolvedRecords = -1;
        for (int32 i = 0; i < 19 && SolvedRecords < 0; ++i)
        {
            for (int32 j = 0; j < 19; ++j)
            {
                const int64 A = static_cast<int64>(MemCounts[i]);
                const int64 K = static_cast<int64>(MemCounts[j]);
                if (A > 0 && (12LL * A + 24LL * K) == static_cast<int64>(AnimSize))
                {
                    SolvedRecords = static_cast<int32>(A);
                    break;
                }
            }
        }
        if (SolvedRecords > 0 && SolvedRecords < 32768)
        {
            TArray<FAnimation> Parsed;
            Parsed.SetNum(SolvedRecords);
            bool bValid = true;
            for (int32 i = 0; i < SolvedRecords; ++i)
            {
                if (R.Pos + 12 > AnimEnd) { bValid = false; break; }
                FAnimation& Anim = Parsed[i];
                Anim.ElementOrdinal = static_cast<int32>(R.U32());
                Anim.AttributeId = R.U32();
                Anim.bActiveOnLoad = (R.U8() == 1);
                Anim.bDynamic = (R.U8() == 1);
                const int32 KeyCount = static_cast<int32>(R.U16());
                if (R.Pos + 24 * KeyCount > AnimEnd) { bValid = false; break; }
                Anim.Keys.SetNumUninitialized(KeyCount);
                for (int32 k = 0; k < KeyCount; ++k)
                {
                    FAnimKey& Key = Anim.Keys[k];
                    Key.Time = R.TimeF32();
                    Key.Value = R.F32();
                    Key.C1T = R.TimeF32();
                    Key.C1V = R.F32();
                    Key.C2T = R.TimeF32();
                    Key.C2V = R.F32();
                }
            }
            if (bValid && R.Pos == AnimEnd)
            {
                Animations = MoveTemp(Parsed);
                for (int32 i = 0; i < Animations.Num(); ++i)
                {
                    AnimsByElement.FindOrAdd(Animations[i].ElementOrdinal).Add(i);
                }
            }
        }
    }
    R.Pos = AnimEnd;

    // 6-7. Logic & Params sections
    const int32 LogicSize = static_cast<int32>(R.U32());
    if (R.Pos + LogicSize > R.Size) return false;
    R.Pos += LogicSize;
    const int32 ParamsSize = static_cast<int32>(R.U32());
    if (R.Pos + ParamsSize > R.Size) return false;
    R.Pos += ParamsSize;

    // 8. Slide section
    const int32 SlideSize = static_cast<int32>(R.U32());
    const int32 SlideEnd = R.Pos + SlideSize;
    if (SlideEnd > R.Size || SlideCount < 0 || SlideCount > 4096) return false;
    Slides.SetNum(SlideCount);
    SlideAnimsByOwner.Reset();
    NonMasterSlidesByOwner.Reset();
    MasterSlideByOwner.Reset();
    for (int32 i = 0; i < SlideCount; ++i)
    {
        if (R.Pos + 33 > SlideEnd) return false;
        FSlide& S = Slides[i];
        ANSICHAR NameBuf[17] = {};
        FMemory::Memcpy(NameBuf, R.Data + R.Pos, 16);
        R.Pos += 16;
        S.Name = ANSI_TO_TCHAR(NameBuf);
        S.OwnerElement = static_cast<int32>(R.U32());
        S.Flags = R.U8();
        S.StartTime = static_cast<int32>(R.U32());
        S.EndTime = static_cast<int32>(R.U32());
        const int32 EntryCount = static_cast<int32>(R.U32());
        if (EntryCount < 0 || EntryCount > 8192) return false;
        S.Entries.SetNum(EntryCount);
        TArray<int32>& OwnerAnims = SlideAnimsByOwner.FindOrAdd(S.OwnerElement);
        for (int32 j = 0; j < EntryCount; ++j)
        {
            FSlideEntry& E = S.Entries[j];
            E.ElementOrdinal = static_cast<int32>(R.U32());
            E.bActive = (R.U8() != 0);
            const int32 CmdCount = static_cast<int32>(R.U32());
            if (CmdCount < 0 || !R.Has(CmdCount * 8)) return false;
            E.Commands.SetNumUninitialized(CmdCount);
            for (int32 c = 0; c < CmdCount; ++c)
            {
                E.Commands[c] = R.ReadAttr();
            }
            const int32 EvtCount = static_cast<int32>(R.U32());
            if (EvtCount < 0 || !R.Has(EvtCount * 4)) return false;
            for (int32 ev = 0; ev < EvtCount; ++ev)
            {
                const uint16 Flag = R.U16();
                const uint16 Index = R.U16();
                if ((Flag >> 8) == 0)
                {
                    if ((Flag & 0xFF) != 0)
                    {
                        E.ActivatedAnimations.Add(static_cast<int32>(Index));
                        OwnerAnims.AddUnique(static_cast<int32>(Index));
                    }
                    else
                    {
                        E.DeactivatedAnimations.Add(static_cast<int32>(Index));
                    }
                }
            }
        }
        if (S.IsMaster())
        {
            if (!MasterSlideByOwner.Contains(S.OwnerElement))
            {
                MasterSlideByOwner.Add(S.OwnerElement, i);
            }
        }
        else
        {
            NonMasterSlidesByOwner.FindOrAdd(S.OwnerElement).Add(i);
        }
    }
    return true;
}

bool FAlbionBgfPresentation::ParseBsg(const TArray<uint8>& Bytes, TArray<FAlbionBsgNode>& OutBsgNodes) const
{
    OutBsgNodes.Reset();
    if (Bytes.Num() < 0x28) return false;
    const bool bBE = (Bytes[0] == 1);
    const bool bMagicFwd = FMemory::Memcmp(Bytes.GetData() + 8, "AnarkBGF", 8) == 0;
    const bool bMagicRev = FMemory::Memcmp(Bytes.GetData() + 8, "FGBkranA", 8) == 0;
    if (!bMagicFwd && !bMagicRev) return false;

    const uint32 Version = ReadU32At(Bytes.GetData(), 0x10, bBE);
    if (Version != 2u) return false;

    int32 P = 0x20;
    const int32 MemSize = static_cast<int32>(ReadU32At(Bytes.GetData(), P, bBE)); P += 4;
    if (P + MemSize > Bytes.Num() || MemSize < 8) return false;
    const int32 NodeCount = static_cast<int32>(ReadU32At(Bytes.GetData(), P, bBE));
    P += MemSize;
    if (P + 4 > Bytes.Num()) return false;
    const int32 SgSize = static_cast<int32>(ReadU32At(Bytes.GetData(), P, bBE)); P += 4;
    if (NodeCount <= 0 || SgSize != NodeCount * 96 || P + SgSize > Bytes.Num()) return false;

    OutBsgNodes.SetNum(NodeCount);
    for (int32 i = 0; i < NodeCount; ++i)
    {
        const int32 B = P + i * 96;
        FAlbionBsgNode& N = OutBsgNodes[i];
        N.ParentIndex = static_cast<int32>(ReadU32At(Bytes.GetData(), B + 0, bBE));
        N.ObjectId = ReadU32At(Bytes.GetData(), B + 4, bBE);
        N.NodeType = Bytes[B + 8];
        N.PosX = ReadF32At(Bytes.GetData(), B + 12, bBE);
        N.PosY = ReadF32At(Bytes.GetData(), B + 16, bBE);
        N.PosZ = ReadF32At(Bytes.GetData(), B + 20, bBE);
        N.RotX = ReadF32At(Bytes.GetData(), B + 24, bBE);
        N.RotY = ReadF32At(Bytes.GetData(), B + 28, bBE);
        N.RotZ = ReadF32At(Bytes.GetData(), B + 32, bBE);
        N.ScaleX = ReadF32At(Bytes.GetData(), B + 36, bBE);
        N.ScaleY = ReadF32At(Bytes.GetData(), B + 40, bBE);
        N.ScaleZ = ReadF32At(Bytes.GetData(), B + 44, bBE);
        N.PivotX = ReadF32At(Bytes.GetData(), B + 48, bBE);
        N.PivotY = ReadF32At(Bytes.GetData(), B + 52, bBE);
        N.PivotZ = ReadF32At(Bytes.GetData(), B + 56, bBE);
        N.Opacity = ReadF32At(Bytes.GetData(), B + 84, bBE);
    }
    return true;
}

bool FAlbionBgfPresentation::ParseFac(const TArray<uint8>& Bytes, const FAlbionBnkFileSystem& BnkFs)
{
    if (Bytes.Num() == 0) return false;
    FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
    FString Text(Conv.Length(), Conv.Get());
    Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
    Text.ReplaceInline(TEXT("\r"), TEXT("\n"));

    TMap<uint32, int32> ObjIdToOrdinal;
    ObjIdToOrdinal.Reserve(Nodes.Num());
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        ObjIdToOrdinal.FindOrAdd(Nodes[i].ObjectId) = i;
    }

    auto ParseRgb = [](const FString& S, float& R, float& G, float& B)
    {
        TArray<FString> Parts;
        S.ParseIntoArray(Parts, TEXT(","), true);
        if (Parts.Num() >= 3)
        {
            R = FCString::Atof(*Parts[0]);
            G = FCString::Atof(*Parts[1]);
            B = FCString::Atof(*Parts[2]);
            return;
        }
        TArray<FString> Ws;
        S.ParseIntoArrayWS(Ws);
        if (Ws.Num() >= 3)
        {
            R = FCString::Atof(*Ws[0]);
            G = FCString::Atof(*Ws[1]);
            B = FCString::Atof(*Ws[2]);
        }
    };

    TArray<FString> Lines;
    Text.ParseIntoArray(Lines, TEXT("\n"), false);
    TArray<FString> Rec;
    auto FlushRecord = [&]()
    {
        if (Rec.Num() >= 15 && Rec[0] == TEXT("UV"))
        {
            const uint32 StableId = static_cast<uint32>(FCString::Atoi64(*Rec[1]));
            if (const int32* OrdPtr = ObjIdToOrdinal.Find(StableId))
            {
                FQuadInfo& Q = Nodes[*OrdPtr].Quad;
                Q.bHasQuad = true;
                Q.TextureHash = static_cast<uint32>(FCString::Atoi64(*Rec[5]));
                const float Du = FCString::Atof(*Rec[6]);
                const float Dv = FCString::Atof(*Rec[7]);
                const float U0 = FCString::Atof(*Rec[8]);
                const float V0 = FCString::Atof(*Rec[9]);
                Q.UMin = U0;
                Q.UMax = U0 + Du;
                Q.VMin = 1.0f - V0 - Dv;
                Q.VMax = 1.0f - V0;
                Q.DetailMapMode = FCString::Atoi(*Rec[10]);
                Q.SecondaryTexture = FCString::Atoi(*Rec[11]);
                Q.TintAmount = FCString::Atof(*Rec[13]);
                ParseRgb(Rec[14], Q.R, Q.G, Q.B);
                ++TotalQuads;
                if (Q.TextureHash != 0u && BnkFs.ResolveHash(Q.TextureHash, Q.TexturePath))
                {
                    ++ResolvedTextures;
                }
            }
        }
        else if (Rec.Num() >= 11 && Rec[0] == TEXT("TEXT"))
        {
            const uint32 StableId = static_cast<uint32>(FCString::Atoi64(*Rec[1]));
            if (const int32* OrdPtr = ObjIdToOrdinal.Find(StableId))
            {
                FTextInfo& T = Nodes[*OrdPtr].Text;
                T.bHasText = true;
                T.TagOrLiteral = PercentDecode(Rec[2]);
                T.bIsEmptySentinel = (T.TagOrLiteral == TEXT("-"));
                T.WrapMode = FCString::Atoi(*Rec[3]);
                T.PointSize = FCString::Atoi(*Rec[4]);
                T.BoxWidth = FCString::Atof(*Rec[5]) * 960.0f;
                T.BoxHeight = FCString::Atof(*Rec[6]) * 720.0f;
                T.HorzAlign = FCString::Atoi(*Rec[7]);
                T.VertAlign = FCString::Atoi(*Rec[8]);
                T.Style = FCString::Atoi(*Rec[9]);
                ParseRgb(Rec[10], T.R, T.G, T.B);
                ++TotalTexts;
            }
        }
        Rec.Reset();
    };

    for (const FString& Line : Lines)
    {
        if (Line.IsEmpty())
        {
            FlushRecord();
        }
        else
        {
            Rec.Add(Line);
        }
    }
    if (Rec.Num() > 0) FlushRecord();
    return (TotalQuads > 0 || TotalTexts > 0);
}

void FAlbionBgfPresentation::ResolveMasks()
{
    MaskElements.Reset();
    TMap<FString, int32> ByName;
    ByName.Reserve(Nodes.Num());
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        Nodes[i].MaskOrdinal = -1;
        if (Nodes[i].bIsMask)
        {
            MaskElements.Add(i);
        }
        ByName.Add(Nodes[i].Name, i);
    }
    if (MaskElements.Num() == 0) return;

    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        for (int32 Walk = i; Nodes.IsValidIndex(Walk); Walk = Nodes[Walk].ParentOrdinal)
        {
            const FString& Path = Nodes[Walk].MaskName;
            if (Path.IsEmpty()) continue;
            int32 DotIdx = INDEX_NONE;
            FString Leaf = Path;
            if (Path.FindLastChar(TEXT('.'), DotIdx))
            {
                Leaf = Path.Mid(DotIdx + 1);
            }
            if (const int32* MaskOrd = ByName.Find(Leaf))
            {
                Nodes[i].MaskOrdinal = *MaskOrd;
            }
            break;
        }
    }
}

void FAlbionBgfPresentation::ComputePreviewSlides(TArray<bool>& OutActive, TArray<TMap<uint32, FAttribute>>& OutOverrides) const
{
    OutActive.SetNum(Nodes.Num());
    OutOverrides.SetNum(Nodes.Num());
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        OutActive[i] = (Nodes[i].Flags & 1u) != 0u;
    }

    const uint32 OpacityId = AttributeId("opacity");
    const uint32 PosXId = AttributeId("position.x");
    const uint32 PosYId = AttributeId("position.y");

    TArray<int32> OwnerOrder;
    TMap<int32, TArray<int32>> SlidesByOwner;
    for (int32 i = 0; i < Slides.Num(); ++i)
    {
        const int32 Owner = Slides[i].OwnerElement;
        if (!SlidesByOwner.Contains(Owner)) OwnerOrder.Add(Owner);
        SlidesByOwner.FindOrAdd(Owner).Add(i);
    }

    auto ApplySlide = [&](const FSlide& S)
    {
        for (const FSlideEntry& E : S.Entries)
        {
            if (E.ElementOrdinal < 0 || E.ElementOrdinal >= Nodes.Num()) continue;
            OutActive[E.ElementOrdinal] = E.bActive;
            for (const FAttribute& Cmd : E.Commands)
            {
                OutOverrides[E.ElementOrdinal].Add(Cmd.Id, Cmd);
            }
            for (int32 AnimIdx : E.ActivatedAnimations)
            {
                if (AnimIdx < 0 || AnimIdx >= Animations.Num()) continue;
                const FAnimation& Tr = Animations[AnimIdx];
                if (Tr.Keys.Num() == 0 || Tr.ElementOrdinal < 0 || Tr.ElementOrdinal >= Nodes.Num()) continue;
                FAttribute EndAttr;
                EndAttr.Id = Tr.AttributeId;
                EndAttr.Type = 3;
                const float EndVal = Tr.Keys.Last().Value;
                FMemory::Memcpy(&EndAttr.RawValue, &EndVal, sizeof(float));
                OutOverrides[Tr.ElementOrdinal].Add(Tr.AttributeId, EndAttr);
            }
        }
    };

    for (int32 Owner : OwnerOrder)
    {
        const TArray<int32>& List = SlidesByOwner[Owner];
        int32 MasterIdx = -1;
        int32 BestIdx = -1;
        int32 BestHidden = MAX_int32;
        float BestDisp = MAX_flt;

        for (int32 SIdx : List)
        {
            const FSlide& S = Slides[SIdx];
            if (S.IsMaster())
            {
                if (MasterIdx < 0) MasterIdx = SIdx;
                continue;
            }
            int32 Hidden = 0;
            float Disp = 0.0f;
            for (const FSlideEntry& E : S.Entries)
            {
                if (!E.bActive) continue;
                TMap<uint32, float> Pose;
                for (const FAttribute& A : E.Commands)
                {
                    if (A.Type == 3) Pose.Add(A.Id, A.AsFloat());
                }
                for (int32 AIdx : E.ActivatedAnimations)
                {
                    if (AIdx >= 0 && AIdx < Animations.Num() && Animations[AIdx].Keys.Num() > 0 && Animations[AIdx].ElementOrdinal == E.ElementOrdinal)
                    {
                        Pose.Add(Animations[AIdx].AttributeId, Animations[AIdx].Keys.Last().Value);
                    }
                }
                for (const auto& KV : Pose)
                {
                    if (KV.Key == OpacityId && KV.Value <= 0.0f) ++Hidden;
                    else if (KV.Key == PosXId || KV.Key == PosYId) Disp += FMath::Abs(KV.Value);
                }
            }
            if (Hidden < BestHidden || (Hidden == BestHidden && Disp < BestDisp))
            {
                BestHidden = Hidden;
                BestDisp = Disp;
                BestIdx = SIdx;
            }
        }
        if (MasterIdx >= 0) ApplySlide(Slides[MasterIdx]);
        if (BestIdx >= 0) ApplySlide(Slides[BestIdx]);
    }
}

int32 FAlbionBgfPresentation::FindNodeByNameUnderLayer(const FString& TargetName) const
{
    auto CountSubtreeQuads = [&](int32 RootIdx) -> int32
    {
        int32 Count = 0;
        TArray<int32> Stack;
        Stack.Add(RootIdx);
        while (Stack.Num() > 0)
        {
            const int32 Cur = Stack.Pop(EAllowShrinking::No);
            if (!Nodes.IsValidIndex(Cur)) continue;
            if (Nodes[Cur].Quad.bHasQuad || Nodes[Cur].Text.bHasText) ++Count;
            for (int32 C : Nodes[Cur].Children) Stack.Add(C);
        }
        return Count;
    };

    int32 BestIdx = -1;
    int32 BestQuads = -1;
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        if (Nodes[i].Name.Equals(TargetName, ESearchCase::IgnoreCase))
        {
            const int32 Q = CountSubtreeQuads(i);
            if (Q > BestQuads)
            {
                BestQuads = Q;
                BestIdx = i;
            }
        }
    }
    return BestIdx;
}

int32 FAlbionBgfPresentation::FindChildByHash(int32 ParentOrd, uint32 NameHash, int32 Rank) const
{
    if (!Nodes.IsValidIndex(ParentOrd)) return -1;
    int32 Seen = 0;
    for (int32 ChildOrd : Nodes[ParentOrd].Children)
    {
        if (Nodes[ChildOrd].NameHash == NameHash)
        {
            if (Seen == Rank) return ChildOrd;
            ++Seen;
        }
    }
    return -1;
}

int32 FAlbionBgfPresentation::FindPathUnderLayer(const FString& DottedPath) const
{
    if (Nodes.Num() == 0) return -1;
    int32 Cur = FindChildByHash(0, SdbmHash("Layer"), 0);
    if (Cur < 0) Cur = LayerOrdinal;
    if (Cur < 0) return -1;
    TArray<FString> Steps;
    DottedPath.ParseIntoArray(Steps, TEXT("."), true);
    for (const FString& Step : Steps)
    {
        FTCHARToUTF8 Utf8(*Step);
        Cur = FindChildByHash(Cur, SdbmHash(Utf8.Get()), 0);
        if (Cur < 0) return -1;
    }
    return Cur;
}

int32 FAlbionBgfPresentation::ClimbToComponent(int32 Ord) const
{
    int32 Cur = Ord;
    while (Nodes.IsValidIndex(Cur) && !Nodes[Cur].IsComponent())
    {
        Cur = Nodes[Cur].ParentOrdinal;
    }
    return Nodes.IsValidIndex(Cur) ? Cur : -1;
}

const FString& FAlbionBgfPresentation::GetNodePath(int32 Ord) const
{
    static const FString Empty;
    return CachedNodePaths.IsValidIndex(Ord) ? CachedNodePaths[Ord] : Empty;
}

void FAlbionBgfPresentation::FindNodesMatchingSuffix(const FString& DottedSuffix, TArray<int32>& OutOrdinals) const
{
    OutOrdinals.Reset();
    if (DottedSuffix.IsEmpty() || CachedNodePaths.Num() != Nodes.Num()) return;
    const FString Target = DottedSuffix.ToLower();
    const FString DottedTarget = TEXT(".") + Target;
    for (int32 i = 0; i < CachedNodePaths.Num(); ++i)
    {
        const FString& P = CachedNodePaths[i];
        if (P.Equals(Target, ESearchCase::CaseSensitive) || P.EndsWith(DottedTarget, ESearchCase::CaseSensitive))
        {
            OutOrdinals.Add(i);
        }
    }
}

void FAlbionBgfPresentation::ComputeRestSlides(
    const TMap<int32, int32>& StatedSlides,
    const TMap<int32, bool>& SwitchedActives,
    TArray<int32>& OutSlides) const
{
    const int32 Count = Nodes.Num();
    OutSlides.SetNumZeroed(Count);
    if (Count == 0) return;

    // Exact Engine_UiRestState.cs parents-first rule:
    // 1. A component switched off by an ancestor's chosen slide stays on master (0).
    // 2. Otherwise it rests on slide 1, or slide 2 when slide 1 is named "PlayIntro".
    // 3. Explicit host-stated slides and host active switches override defaults.
    TArray<int8> Said; // -1 = unset, 0 = off, 1 = on
    Said.Init(-1, Count);

    for (int32 i = 0; i < Count; ++i)
    {
        if (const bool* Sw = SwitchedActives.Find(i))
        {
            Said[i] = *Sw ? 1 : 0;
        }

        const TArray<int32>* Mine = NonMasterSlidesByOwner.Find(i);
        if (!Mine || Mine->Num() == 0) continue;

        const bool bOff = (Said[i] == 0);
        int32 Chosen = 0;
        if (const int32* Stated = StatedSlides.Find(i))
        {
            Chosen = *Stated;
        }
        else if (!bOff)
        {
            const bool bFirstIsIntro = (Mine->Num() > 1) &&
                (Slides[(*Mine)[0]].Name.Equals(TEXT("PlayIntro"), ESearchCase::CaseSensitive) ||
                 Slides[(*Mine)[0]].Name.Equals(TEXT("HidePages"), ESearchCase::IgnoreCase));
            Chosen = bFirstIsIntro ? 2 : 1;
        }

        OutSlides[i] = Chosen;
        if (Chosen <= 0 || Chosen > Mine->Num()) continue;

        const FSlide& S = Slides[(*Mine)[Chosen - 1]];
        for (const FSlideEntry& E : S.Entries)
        {
            if (E.ElementOrdinal > i && E.ElementOrdinal < Count)
            {
                Said[E.ElementOrdinal] = E.bActive ? 1 : 0;
            }
        }
    }
}

bool FAlbionBgfPresentation::LoadFromBnk(const FAlbionBnkFileSystem& BnkFs, const FString& BaseNameOrPath)
{
    bLoaded = false;
    TotalQuads = 0;
    TotalTexts = 0;
    ResolvedTextures = 0;
    Strings.Reset();
    Nodes.Reset();
    CachedNodePaths.Reset();
    WidescreenOverrides.Reset();
    Animations.Reset();
    Slides.Reset();
    AnimsByElement.Reset();
    SlideAnimsByOwner.Reset();
    NonMasterSlidesByOwner.Reset();
    MasterSlideByOwner.Reset();
    MaskElements.Reset();

    FString ChosenBgf;
    TArray<uint8> BgfBytes;
    const FString Cleaned = BaseNameOrPath.Replace(TEXT("\\"), TEXT("/"));
    if (Cleaned.EndsWith(TEXT(".bgf"), ESearchCase::IgnoreCase) && BnkFs.ReadFile(Cleaned, BgfBytes))
    {
        ChosenBgf = Cleaned;
    }
    else
    {
        const FString Stem = FPaths::GetBaseFilename(Cleaned);
        TArray<FString> Candidates;
        BnkFs.FindFiles(Stem, TEXT(".bgf"), Candidates);
        for (const FString& Path : Candidates)
        {
            if (FPaths::GetBaseFilename(Path).Equals(Stem, ESearchCase::IgnoreCase))
            {
                ChosenBgf = Path;
                break;
            }
        }
        if (ChosenBgf.IsEmpty() && Candidates.Num() > 0)
        {
            ChosenBgf = Candidates[0];
        }
        if (!ChosenBgf.IsEmpty())
        {
            BnkFs.ReadFile(ChosenBgf, BgfBytes);
        }
    }

    if (ChosenBgf.IsEmpty() || BgfBytes.Num() == 0 || !ParseBgf(BgfBytes))
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[BgfHud] Failed to load/parse '%s' (%d bytes)"), *BaseNameOrPath, BgfBytes.Num());
        return false;
    }
    SourceBgfPath = ChosenBgf;

    TArray<FAlbionBsgNode> BsgNodes;
    const FString BsgPath = FPaths::ChangeExtension(ChosenBgf, TEXT(".bsg"));
    TArray<uint8> BsgBytes;
    if (BnkFs.ReadFile(BsgPath, BsgBytes))
    {
        ParseBsg(BsgBytes, BsgNodes);
    }

    TArray<bool> SlideActive;
    TArray<TMap<uint32, FAttribute>> SlideOverrides;
    ComputePreviewSlides(SlideActive, SlideOverrides);

    const uint32 IdName = AttributeId("name");
    const uint32 IdPosX = AttributeId("position.x");
    const uint32 IdPosY = AttributeId("position.y");
    const uint32 IdPosZ = AttributeId("position.z");
    const uint32 IdRotX = AttributeId("rotation.x");
    const uint32 IdRotY = AttributeId("rotation.y");
    const uint32 IdRotZ = AttributeId("rotation.z");
    const uint32 IdScaleX = AttributeId("scale.x");
    const uint32 IdScaleY = AttributeId("scale.y");
    const uint32 IdScaleZ = AttributeId("scale.z");
    const uint32 IdPivotX = AttributeId("pivot.x");
    const uint32 IdPivotY = AttributeId("pivot.y");
    const uint32 IdPivotZ = AttributeId("pivot.z");
    const uint32 IdOpacity = AttributeId("opacity");
    const uint32 IdMask = AttributeId("Mask");
    const uint32 IdMaskName = AttributeId("MaskName");
    const uint32 IdMeterName = AttributeId("MeterName");
    const uint32 IdSlideToggle = AttributeId("SlideToggleName");
    const uint32 IdSlideFader = AttributeId("SlideFaderName");
    const uint32 IdSlideFader2 = AttributeId("SlideFader2Name");
    const uint32 IdSlideSet = AttributeId("SlideSetName");
    const uint32 IdTextName = AttributeId("TextName");
    const uint32 IdImageName = AttributeId("ImageName");
    const uint32 IdPrimDesc = AttributeId("PrimDescName");
    const uint32 IdTimeOffset = AttributeId("timeoffset");
    const uint32 IdEndTime = AttributeId("endtime");

    auto ReadStrAttr = [&](const FNode& N, uint32 AttrId) -> FString
    {
        FAttribute A;
        if (TryGetAttr(N.Attributes, AttrId, A) && A.Type == 5)
        {
            const int32 Idx = A.AsInt();
            if (Strings.IsValidIndex(Idx)) return Strings[Idx];
        }
        return FString();
    };

    auto ReadFloatAttr = [&](int32 Ord, uint32 AttrId, float Fallback) -> float
    {
        if (const FAttribute* Ov = SlideOverrides[Ord].Find(AttrId))
        {
            if (Ov->Type == 3) return Ov->AsFloat();
        }
        FAttribute A;
        if (TryGetAttr(Nodes[Ord].Attributes, AttrId, A) && A.Type == 3)
        {
            return A.AsFloat();
        }
        return Fallback;
    };

    int32 SpatialIdx = 0;
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        FNode& N = Nodes[i];
        N.Name = ReadStrAttr(N, IdName);
        if (N.Name.IsEmpty())
        {
            N.Name = FString::Printf(TEXT("Elem_%d"), i);
        }
        N.MeterName = ReadStrAttr(N, IdMeterName);
        N.SlideToggleName = ReadStrAttr(N, IdSlideToggle);
        N.SlideFaderName = ReadStrAttr(N, IdSlideFader);
        N.SlideFader2Name = ReadStrAttr(N, IdSlideFader2);
        N.SlideSetName = ReadStrAttr(N, IdSlideSet);
        N.TextName = ReadStrAttr(N, IdTextName);
        N.ImageName = ReadStrAttr(N, IdImageName);
        N.PrimDescName = ReadStrAttr(N, IdPrimDesc);
        N.MaskName = ReadStrAttr(N, IdMaskName);

        FAttribute A;
        if (TryGetAttr(N.Attributes, IdMask, A) && A.Type == 4 && A.AsBool())
        {
            N.bIsMask = true;
        }
        if (TryGetAttr(N.Attributes, IdTimeOffset, A)) N.TimeOffset = A.AsInt();
        if (TryGetAttr(N.Attributes, IdEndTime, A)) N.EndTime = A.AsInt();

        const FAlbionBsgNode* B = nullptr;
        if (IsSpatialElement(N.Type))
        {
            if (BsgNodes.IsValidIndex(SpatialIdx)) B = &BsgNodes[SpatialIdx];
            ++SpatialIdx;
        }

        auto ReadRawFloatAttr = [&](int32 Ord, uint32 AttrId, float Fallback) -> float
        {
            FAttribute Attr;
            if (TryGetAttr(Nodes[Ord].Attributes, AttrId, Attr) && Attr.Type == 3)
            {
                return Attr.AsFloat();
            }
            return Fallback;
        };

        N.RawPosX = ReadRawFloatAttr(i, IdPosX, B ? B->PosX : 0.0f);
        N.RawPosY = ReadRawFloatAttr(i, IdPosY, B ? B->PosY : 0.0f);
        N.RawPosZ = ReadRawFloatAttr(i, IdPosZ, B ? B->PosZ : 0.0f);
        N.RawRotZ = ReadRawFloatAttr(i, IdRotZ, B ? B->RotZ : 0.0f);
        N.RawScaleX = ReadRawFloatAttr(i, IdScaleX, B ? B->ScaleX : 1.0f);
        N.RawScaleY = ReadRawFloatAttr(i, IdScaleY, B ? B->ScaleY : 1.0f);
        N.RawOpacity = ReadRawFloatAttr(i, IdOpacity, B ? (B->Opacity * 100.0f) : 100.0f);

        N.PosX = ReadFloatAttr(i, IdPosX, B ? B->PosX : 0.0f);
        N.PosY = ReadFloatAttr(i, IdPosY, B ? B->PosY : 0.0f);
        N.PosZ = ReadFloatAttr(i, IdPosZ, B ? B->PosZ : 0.0f);
        N.RotX = ReadFloatAttr(i, IdRotX, B ? B->RotX : 0.0f);
        N.RotY = ReadFloatAttr(i, IdRotY, B ? B->RotY : 0.0f);
        N.RotZ = ReadFloatAttr(i, IdRotZ, B ? B->RotZ : 0.0f);
        N.ScaleX = ReadFloatAttr(i, IdScaleX, B ? B->ScaleX : 1.0f);
        N.ScaleY = ReadFloatAttr(i, IdScaleY, B ? B->ScaleY : 1.0f);
        N.ScaleZ = ReadFloatAttr(i, IdScaleZ, B ? B->ScaleZ : 1.0f);
        N.PivotX = ReadFloatAttr(i, IdPivotX, B ? B->PivotX : 0.0f);
        N.PivotY = ReadFloatAttr(i, IdPivotY, B ? B->PivotY : 0.0f);
        N.PivotZ = ReadFloatAttr(i, IdPivotZ, B ? B->PivotZ : 0.0f);
        N.Opacity = ReadFloatAttr(i, IdOpacity, B ? (B->Opacity * 100.0f) : 100.0f);
        N.bVisible = SlideActive.IsValidIndex(i) ? SlideActive[i] : true;

        if (N.ParentOrdinal >= 0 && N.ParentOrdinal < Nodes.Num())
        {
            Nodes[N.ParentOrdinal].Children.Add(i);
        }
    }

    const FString FacPath = FPaths::ChangeExtension(ChosenBgf, TEXT(".fac"));
    TArray<uint8> FacBytes;
    if (BnkFs.ReadFile(FacPath, FacBytes))
    {
        ParseFac(FacBytes, BnkFs);
    }

    ResolveMasks();

    // Build lowercase dotted paths for trailing-segment lookups (Engine_UiOwnedBook path matching)
    CachedNodePaths.SetNum(Nodes.Num());
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        const FString LowName = Nodes[i].Name.ToLower();
        const int32 Par = Nodes[i].ParentOrdinal;
        if (Par >= 0 && Par < i && !CachedNodePaths[Par].IsEmpty())
        {
            CachedNodePaths[i] = CachedNodePaths[Par] + TEXT(".") + LowName;
        }
        else
        {
            CachedNodePaths[i] = LowName;
        }
    }

    // Parse WidescreenAdapter overrides (Engine_UiWidescreen.cs: widescreenXPos / widescreenYPos / WidescreenXWidth)
    {
        const uint32 IdWideX = AttributeId("widescreenXPos");
        const uint32 IdWideY = AttributeId("widescreenYPos");
        const uint32 IdWideW = AttributeId("WidescreenXWidth");
        auto ReadWideAttr = [](const FNode& Node, uint32 AttrId, bool& bOutHas, float& OutVal)
        {
            bOutHas = false;
            OutVal = 0.0f;
            FAttribute Attr;
            if (!TryGetAttr(Node.Attributes, AttrId, Attr)) return;
            float V = 0.0f;
            if (Attr.Type == 3) V = Attr.AsFloat();
            else if (Attr.Type == 1 || Attr.Type == 2) V = static_cast<float>(Attr.AsInt());
            else return;
            if (FMath::IsFinite(V) && !FMath::IsNearlyZero(V))
            {
                bOutHas = true;
                OutVal = V;
            }
        };
        for (int32 i = 0; i < Nodes.Num(); ++i)
        {
            if (Nodes[i].ParentOrdinal < 0 || Nodes[i].ParentOrdinal >= Nodes.Num()) continue;
            FWidescreenOverride Ov;
            Ov.ParentOrdinal = Nodes[i].ParentOrdinal;
            ReadWideAttr(Nodes[i], IdWideX, Ov.bHasX, Ov.X);
            ReadWideAttr(Nodes[i], IdWideY, Ov.bHasY, Ov.Y);
            ReadWideAttr(Nodes[i], IdWideW, Ov.bHasScaleX, Ov.ScaleX);
            if (Ov.bHasX || Ov.bHasY || Ov.bHasScaleX)
            {
                WidescreenOverrides.Add(Ov);
            }
        }
    }

    LayerOrdinal = FindNodeByNameUnderLayer(TEXT("Layer"));
    PlayerHealthOrdinal = FindNodeByNameUnderLayer(TEXT("PlayerHealth"));
    TopBoxOrdinal = FindNodeByNameUnderLayer(TEXT("TopBox"));
    ExpressionMeterOrdinal = FindNodeByNameUnderLayer(TEXT("ExpressionMeter"));
    WheelMenuOrdinal = FindNodeByNameUnderLayer(TEXT("wheelmenu"));
    SpellAssigningOrdinal = FindNodeByNameUnderLayer(TEXT("SpellAssigning"));
    if (SpellAssigningOrdinal < 0)
    {
        for (int32 i = 0; i < Nodes.Num(); ++i)
        {
            if (Nodes[i].Name.Equals(TEXT("SpellAssigning"), ESearchCase::IgnoreCase))
            {
                SpellAssigningOrdinal = i;
                break;
            }
        }
    }
    TargetedQueryOrdinal = FindNodeByNameUnderLayer(TEXT("TargetedQuery"));
    DpadOrdinal = FindNodeByNameUnderLayer(TEXT("dpad"));
    ExperienceAmountsOrdinal = FindNodeByNameUnderLayer(TEXT("ExperienceAmounts"));
    SpellChargingOrdinal = FindNodeByNameUnderLayer(TEXT("SpellCharging"));
    SubtitlesOrdinal = FindNodeByNameUnderLayer(TEXT("Subtitles"));
    LookAtOrdinal = FindNodeByNameUnderLayer(TEXT("LookAt"));
    for (int32 slot = 0; slot < 17; ++slot)
    {
        WorldIconRootOrds[slot] = -1;
        WorldIconTitleOrds[slot] = -1;
        WorldIconOpinionOrds[slot] = -1;
        WorldIconQuadOrds[slot] = -1;
        const int32 RootW = FindNodeByNameUnderLayer(slot == 16 ? FString(TEXT("FillWorldIcon")) : FString::Printf(TEXT("WorldIcon%d"), slot + 1));
        if (RootW >= 0)
        {
            WorldIconRootOrds[slot] = RootW;
            WorldIconTitleOrds[slot] = FindDescendantByName(RootW, TEXT("Title"));
            WorldIconOpinionOrds[slot] = FindDescendantByName(RootW, TEXT("Opinion"));
            // First quad-bearing descendant under WorldIconN (the hold prompt's ring is drawn by the host, not as one quad)
            TArray<int32> Stack;
            if (slot != 16)
            {
                Stack.Add(RootW);
            }
            while (Stack.Num() > 0)
            {
                const int32 Cur = Stack.Pop();
                if (Nodes[Cur].Quad.bHasQuad)
                {
                    WorldIconQuadOrds[slot] = Cur;
                    break;
                }
                for (int32 j = Nodes[Cur].Children.Num() - 1; j >= 0; --j) Stack.Add(Nodes[Cur].Children[j]);
            }
        }
    }
    HeroPipOrdinal = -1;
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        if (Nodes[i].PrimDescName.Equals(TEXT("HeroPip"), ESearchCase::IgnoreCase) ||
            Nodes[i].Name.Equals(TEXT("white_pip"), ESearchCase::IgnoreCase))
        {
            HeroPipOrdinal = i;
            break;
        }
    }

    bLoaded = (TotalQuads > 0 || TotalTexts > 0);
    UE_LOG(LogAlbionHost, Display,
        TEXT("[BgfHud] Loaded '%s' | canvas=%dx%d elems=%d bsg=%d anims=%d slides=%d quads=%d texts=%d masks=%d texResolved=%d | roots(Layer=%d Health=%d TopBox=%d Expr=%d Wheel=%d TQ=%d Pip=%d)"),
        *SourceBgfPath, CanvasWidth, CanvasHeight, Nodes.Num(), BsgNodes.Num(), Animations.Num(), Slides.Num(),
        TotalQuads, TotalTexts, MaskElements.Num(), ResolvedTextures,
        LayerOrdinal, PlayerHealthOrdinal, TopBoxOrdinal, ExpressionMeterOrdinal, WheelMenuOrdinal, TargetedQueryOrdinal, HeroPipOrdinal);
    return bLoaded;
}

float FAlbionBgfPresentation::EvalAnimationAt(const FAnimation& Anim, float TimeTicks)
{
    if (Anim.Keys.Num() == 0) return 0.0f;
    if (Anim.Keys.Num() == 1 || TimeTicks <= Anim.Keys[0].Time) return Anim.Keys[0].Value;
    if (TimeTicks >= Anim.Keys.Last().Time) return Anim.Keys.Last().Value;

    for (int32 k = 0; k + 1 < Anim.Keys.Num(); ++k)
    {
        const FAnimKey& A = Anim.Keys[k];
        const FAnimKey& B = Anim.Keys[k + 1];
        if (TimeTicks >= A.Time && TimeTicks <= B.Time)
        {
            const float Span = B.Time - A.Time;
            if (Span <= 1e-4f) return B.Value;
            const float U = FMath::Clamp((TimeTicks - A.Time) / Span, 0.0f, 1.0f);
            return FMath::Lerp(A.Value, B.Value, U);
        }
    }
    return Anim.Keys.Last().Value;
}

int32 FAlbionBgfPresentation::FindDescendantByName(int32 RootOrd, const FString& TargetName) const
{
    if (!Nodes.IsValidIndex(RootOrd)) return -1;
    TArray<int32> Queue;
    Queue.Add(RootOrd);
    for (int32 qi = 0; qi < Queue.Num(); ++qi)
    {
        const int32 Cur = Queue[qi];
        for (int32 Ch : Nodes[Cur].Children)
        {
            if (Nodes[Ch].Name.Equals(TargetName, ESearchCase::IgnoreCase))
            {
                return Ch;
            }
            Queue.Add(Ch);
        }
    }
    return -1;
}

bool FAlbionBgfPresentation::TryResolvePooledWorldIconTold(
    int32 PoolSlot,
    const FAlbionBgfToldStore* ToldStore,
    uint32 HudPresentationAddr,
    const FAlbionBnkFileSystem& BnkFs,
    FString& OutTitleRaw,
    FString& OutOpinionRaw,
    FString& OutTexPath) const
{
    OutTitleRaw.Reset();
    OutOpinionRaw.Reset();
    OutTexPath.Reset();
    if (!bLoaded || !ToldStore || PoolSlot < 0 || PoolSlot >= 17) return false;
    const FAlbionBgfToldStore::FPresentationState* HudTold =
        (HudPresentationAddr != 0u) ? ToldStore->FindState(HudPresentationAddr) : ToldStore->FindStateByStem(TEXT("hud"));
    if (!HudTold) return false;

    bool bAny = false;
    const int32 TitleOrd = WorldIconTitleOrds[PoolSlot];
    if (TitleOrd >= 0)
    {
        if (const FString* T = HudTold->TextsByOrdinal.Find(TitleOrd))
        {
            OutTitleRaw = *T;
            if (!OutTitleRaw.IsEmpty()) bAny = true;
        }
    }
    const int32 OpOrd = WorldIconOpinionOrds[PoolSlot];
    if (OpOrd >= 0)
    {
        if (const FString* O = HudTold->TextsByOrdinal.Find(OpOrd))
        {
            OutOpinionRaw = *O;
            if (!OutOpinionRaw.IsEmpty()) bAny = true;
        }
    }
    const int32 QuadOrd = WorldIconQuadOrds[PoolSlot];
    if (QuadOrd >= 0)
    {
        if (const uint32* TH = HudTold->TexturesByOrdinal.Find(QuadOrd))
        {
            if (*TH != 0u && BnkFs.ResolveHash(*TH, OutTexPath) && !OutTexPath.IsEmpty())
            {
                bAny = true;
            }
        }
    }
    return bAny;
}

int32 FAlbionBgfPresentation::EmitSpellAssignWidget(
    int32 WidgetRootOrd,
    const float RootMat6[6],
    float RootZ,
    float CanvasW,
    float CanvasH,
    const FAlbionBgfSpellAssignInput& Input,
    const FAlbionBitmapFontLibrary* Fonts,
    const TFunctionRef<UTexture2D*(const FString&)>& ResolveTextureFn,
    TArray<FAlbionBgfDrawQuad>& OutQuads,
    int32& InOutTextQuads) const
{
    if (!Input.bActive || !Nodes.IsValidIndex(WidgetRootOrd)) return 0;

    static const TCHAR* kWillIcons[8] = {
        TEXT("will_shock"),
        TEXT("will_blast"),
        TEXT("icon_will_time_control"),
        TEXT("will_sword_of_damocles"),
        TEXT("will_vortex"),
        TEXT("will_chaos"),
        TEXT("will_force_push"),
        TEXT("will_dead_rising")
    };
    auto WillTexPath = [](int32 Will) -> FString
    {
        if (Will < 0 || Will >= 8) return FString();
        return FString::Printf(TEXT("art/gui/wheelicons/abilities/%s.tex"), kWillIcons[Will]);
    };

    FBgfMat2D RootMat;
    RootMat.M00 = RootMat6[0]; RootMat.M01 = RootMat6[1]; RootMat.Tx = RootMat6[2];
    RootMat.M10 = RootMat6[3]; RootMat.M11 = RootMat6[4]; RootMat.Ty = RootMat6[5];

    const int32 StartQuads = OutQuads.Num();
    const int32 GroupOrd = FindDescendantByName(WidgetRootOrd, TEXT("Group"));
    const int32 ContainerOrd = (GroupOrd >= 0) ? GroupOrd : WidgetRootOrd;
    const FBgfMat2D GroupMat = (GroupOrd >= 0)
        ? RootMat.Multiply(FBgfMat2D::FromNode(Nodes[GroupOrd].RawPosX, Nodes[GroupOrd].RawPosY, Nodes[GroupOrd].RawRotZ,
            Nodes[GroupOrd].RawScaleX, Nodes[GroupOrd].RawScaleY, Nodes[GroupOrd].PivotX, Nodes[GroupOrd].PivotY))
        : RootMat;

    auto EmitQuadNode = [&](int32 Ord, const FBgfMat2D& WM, float WZ, float Op01, const FString& OverrideTex, int32 DocBase)
    {
        const FNode& N = Nodes[Ord];
        if (!N.Quad.bHasQuad || Op01 <= 0.01f) return;
        const bool bCustom = !OverrideTex.IsEmpty();
        const FString& TexPath = bCustom ? OverrideTex : N.Quad.TexturePath;
        if (TexPath.IsEmpty()) return;
        UTexture2D* Tex = ResolveTextureFn(TexPath);
        if (!Tex) return;
        const FVector2f Corners[4] = {
            WM.TransformPoint(-50.0f, +50.0f), WM.TransformPoint(-50.0f, -50.0f),
            WM.TransformPoint(+50.0f, -50.0f), WM.TransformPoint(+50.0f, +50.0f)
        };
        const float TW = FMath::Max(1.0f, static_cast<float>(Tex->GetSizeX()));
        const float TH = FMath::Max(1.0f, static_cast<float>(Tex->GetSizeY()));
        float UMin = bCustom ? 0.0f : N.Quad.UMin;
        float UMax = bCustom ? 1.0f : N.Quad.UMax;
        float VMin = bCustom ? 0.0f : N.Quad.VMin;
        float VMax = bCustom ? 1.0f : N.Quad.VMax;
        if (FMath::Abs(UMax - UMin) > 1.0f / TW) { const float S = FMath::Sign(UMax - UMin) * (0.5f / TW); UMin += S; UMax -= S; }
        if (FMath::Abs(VMax - VMin) > 1.0f / TH) { const float S = FMath::Sign(VMax - VMin) * (0.5f / TH); VMin += S; VMax -= S; }
        const FVector2f UVs[4] = { FVector2f(UMin, VMin), FVector2f(UMin, VMax), FVector2f(UMax, VMax), FVector2f(UMax, VMin) };
        const float TA = FMath::Clamp(N.Quad.TintAmount, 0.0f, 1.0f);
        const FLinearColor Col(
            1.0f - (1.0f - N.Quad.R) * TA,
            1.0f - (1.0f - N.Quad.G) * TA,
            1.0f - (1.0f - N.Quad.B) * TA,
            Op01);
        EmitClippedQuad(Tex, Corners, UVs, Col, WZ, DocBase + Ord, CanvasW, CanvasH, false, FVector4f::Zero(), OutQuads);
    };

    const int32 ActiveRow = FMath::Clamp(Input.ActiveRow, 0, 4);
    const int32 ActiveRowCount = FMath::Clamp(Input.OfferedCount[ActiveRow], 0, 8);
    const int32 ActiveCell = (ActiveRowCount > 0) ? FMath::Clamp(Input.ActiveCell, 0, ActiveRowCount - 1) : 0;

    // 1. Five tier rows: Spell1 (y = -160) .. Spell5 (y = +160) per Engine_UiSpellAssign.cs
    for (int32 slot = 0; slot < 5; ++slot)
    {
        const int32 SlotOrd = FindDescendantByName(ContainerOrd, FString::Printf(TEXT("Spell%d"), slot + 1));
        if (SlotOrd < 0) continue;

        const bool bLive = (slot <= Input.MaxAssignableRow);
        const int32 Cnt = bLive ? FMath::Clamp(Input.OfferedCount[slot], 0, 8) : 0;
        int32 Will = -1;
        if (bLive)
        {
            Will = (Input.Assigned[slot] >= 0 && Input.Assigned[slot] < 8)
                ? Input.Assigned[slot]
                : (Cnt > 0 ? Input.OfferedWills[slot][0] : -1);
        }
        const FString SlotWillTex = WillTexPath(Will);

        TFunction<void(int32, const FBgfMat2D&, float, float, int32)> WalkSlot =
            [&](int32 Ord, const FBgfMat2D& PM, float POp, float PZ, int32 SegIdx)
        {
            const FNode& N = Nodes[Ord];
            if (N.bIsMask || N.Type == 2 || N.Type == 3 || N.Type == 8) return;
            if (N.Type == 5 || N.Type == 6)
            {
                for (int32 Ch : N.Children) WalkSlot(Ch, PM, POp, PZ, SegIdx);
                return;
            }

            int32 CurSeg = SegIdx;
            float LocalOp = (Ord == SlotOrd) ? 100.0f : FMath::Max(N.RawOpacity, 0.0f);
            float SX = N.RawScaleX;
            float SY = N.RawScaleY;
            float PX = N.RawPosX;
            float PY = N.RawPosY;
            FString OvTex;

            if (Ord == SlotOrd)
            {
                PY = -160.0f + 80.0f * static_cast<float>(slot);
            }
            else if (N.Name.Equals(TEXT("Center"), ESearchCase::IgnoreCase))
            {
                LocalOp = 100.0f;
            }
            else if (N.Name.Equals(TEXT("Surround"), ESearchCase::IgnoreCase))
            {
                if (Cnt <= 0) return;
                LocalOp = 100.0f;
            }
            else if (N.Name.StartsWith(TEXT("Segment"), ESearchCase::IgnoreCase) && N.Name.Len() == 8)
            {
                const int32 S = N.Name[7] - TEXT('0');
                if (S >= 0 && S < 8) { CurSeg = S; LocalOp = 100.0f; }
            }
            else if (CurSeg >= 0 && N.Name.Equals(TEXT("on"), ESearchCase::IgnoreCase))
            {
                if (CurSeg >= Cnt) return;
                LocalOp = 100.0f;
            }
            else if (CurSeg >= 0 && N.Name.Equals(TEXT("off"), ESearchCase::IgnoreCase))
            {
                if (CurSeg < Cnt) return;
                LocalOp = 100.0f;
            }
            else if (N.Name.Equals(TEXT("charging"), ESearchCase::IgnoreCase))
            {
                if (!bLive) return;
                SX = 0.6f;
                LocalOp = 100.0f;
            }
            else if (N.Name.Equals(TEXT("Icon"), ESearchCase::IgnoreCase))
            {
                if (SlotWillTex.IsEmpty()) return;
                OvTex = SlotWillTex;
                LocalOp = 100.0f;
            }
            else if ((N.Flags & 1u) == 0u && LocalOp <= 0.0f)
            {
                return;
            }

            const float Op01 = POp * FMath::Clamp(LocalOp * 0.01f, 0.0f, 1.0f);
            if (Op01 <= 0.01f) return;

            const FBgfMat2D WM = PM.Multiply(FBgfMat2D::FromNode(PX, PY, N.RawRotZ, SX, SY, N.PivotX, N.PivotY));
            const float WZ = PZ + N.RawPosZ;
            EmitQuadNode(Ord, WM, WZ, Op01, OvTex, 860000 + slot * 512);
            for (int32 Ch : N.Children) WalkSlot(Ch, WM, Op01, WZ, CurSeg);
        };
        WalkSlot(SlotOrd, GroupMat, 1.0f, RootZ, -1);
    }

    // 2. Carousel Adjuster over ActiveRow (HL1 at x=-80, HR1 at x=+80; HL2/HC/HR2 hidden)
    const int32 AdjOrd = FindDescendantByName(ContainerOrd, TEXT("Adjuster"));
    if (AdjOrd >= 0 && ActiveRowCount > 0)
    {
        const int32 PrevWill = (ActiveCell - 1 >= 0 && ActiveCell - 1 < ActiveRowCount) ? Input.OfferedWills[ActiveRow][ActiveCell - 1] : -1;
        const int32 NextWill = (ActiveCell + 1 >= 0 && ActiveCell + 1 < ActiveRowCount) ? Input.OfferedWills[ActiveRow][ActiveCell + 1] : -1;
        const FString PrevTex = WillTexPath(PrevWill);
        const FString NextTex = WillTexPath(NextWill);

        TFunction<void(int32, const FBgfMat2D&, float, float, int32)> WalkAdj =
            [&](int32 Ord, const FBgfMat2D& PM, float POp, float PZ, int32 CellSide)
        {
            const FNode& N = Nodes[Ord];
            if (N.bIsMask || N.Type == 2 || N.Type == 3 || N.Type == 8) return;
            if (N.Type == 5 || N.Type == 6)
            {
                for (int32 Ch : N.Children) WalkAdj(Ch, PM, POp, PZ, CellSide);
                return;
            }

            if (N.Name.Equals(TEXT("HL2"), ESearchCase::IgnoreCase) ||
                N.Name.Equals(TEXT("HC"), ESearchCase::IgnoreCase) ||
                N.Name.Equals(TEXT("HR2"), ESearchCase::IgnoreCase))
            {
                return;
            }

            int32 CurSide = CellSide;
            float PX = N.RawPosX;
            float PY = N.RawPosY;
            float LocalOp = (Ord == AdjOrd) ? 100.0f : FMath::Max(N.RawOpacity, 0.0f);
            FString OvTex;

            if (Ord == AdjOrd)
            {
                PY = -160.0f + 80.0f * static_cast<float>(ActiveRow);
            }
            else if (N.Name.Equals(TEXT("Adjuster"), ESearchCase::IgnoreCase) ||
                     N.Name.Equals(TEXT("select"), ESearchCase::IgnoreCase))
            {
                LocalOp = 100.0f;
            }
            else if (N.Name.Equals(TEXT("HL1"), ESearchCase::IgnoreCase))
            {
                if (PrevTex.IsEmpty()) return;
                CurSide = -1;
                PX = -80.0f;
                LocalOp = 100.0f;
            }
            else if (N.Name.Equals(TEXT("HR1"), ESearchCase::IgnoreCase))
            {
                if (NextTex.IsEmpty()) return;
                CurSide = 1;
                PX = 80.0f;
                LocalOp = 100.0f;
            }
            else if (CurSide != 0)
            {
                LocalOp = 100.0f;
                if (N.Name.Equals(TEXT("Icon"), ESearchCase::IgnoreCase))
                {
                    OvTex = (CurSide < 0) ? PrevTex : NextTex;
                }
            }

            const float Op01 = POp * FMath::Clamp(LocalOp * 0.01f, 0.0f, 1.0f);
            if (Op01 <= 0.01f) return;

            const FBgfMat2D WM = PM.Multiply(FBgfMat2D::FromNode(PX, PY, N.RawRotZ, N.RawScaleX, N.RawScaleY, N.PivotX, N.PivotY));
            const float WZ = PZ + N.RawPosZ - 1.5f;
            EmitQuadNode(Ord, WM, WZ, Op01, OvTex, 870000);
            for (int32 Ch : N.Children) WalkAdj(Ch, WM, Op01, WZ, CurSide);
        };
        WalkAdj(AdjOrd, GroupMat, 1.0f, RootZ - 2.0f, 0);
    }

    // 3. Localized active will name + optional PC hint centered under the blade (Engine_UiSpellAssign.cs:284)
    if (Fonts && Fonts->IsLoaded())
    {
        if (!Input.ActiveSpellName.IsEmpty())
        {
            const FVector2f LabelPt = RootMat.TransformPoint(0.0f, -222.0f);
            FAlbionBgfTextParams LP;
            LP.Text = Input.ActiveSpellName;
            LP.PointSize = 22;
            LP.HorzAlign = 1;
            LP.VertAlign = 1;
            LP.Color = FLinearColor(0.98f, 0.88f, 0.48f, 1.0f);
            LP.Opacity01 = 1.0f;
            LP.SortZ = RootZ - 6.0f;
            LP.DocOrder = 875000;
            const float M6[6] = { 1.0f, 0.0f, LabelPt.X, 0.0f, 1.0f, LabelPt.Y };
            const int32 Before = OutQuads.Num();
            Fonts->EmitTextQuads(LP, M6, CanvasW, CanvasH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
            InOutTextQuads += (OutQuads.Num() - Before);
        }
        if (!Input.PromptHint.IsEmpty())
        {
            const FVector2f HintPt = RootMat.TransformPoint(0.0f, -252.0f);
            FAlbionBgfTextParams HP;
            HP.Text = Input.PromptHint;
            HP.PointSize = 15;
            HP.HorzAlign = 1;
            HP.VertAlign = 1;
            HP.Color = FLinearColor(0.94f, 0.90f, 0.78f, 0.95f);
            HP.Opacity01 = 1.0f;
            HP.SortZ = RootZ - 6.5f;
            HP.DocOrder = 875100;
            const float M6[6] = { 1.0f, 0.0f, HintPt.X, 0.0f, 1.0f, HintPt.Y };
            const int32 Before = OutQuads.Num();
            Fonts->EmitTextQuads(HP, M6, CanvasW, CanvasH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
            InOutTextQuads += (OutQuads.Num() - Before);
        }
    }

    return OutQuads.Num() - StartQuads;
}

void FAlbionBgfPresentation::EvaluateHudSlice(
    const FAlbionBgfHudInputs& Inputs,
    float ViewportAspect,
    const FAlbionBnkFileSystem& BnkFs,
    const FAlbionBitmapFontLibrary* Fonts,
    const FAlbionBgfToldStore* ToldStore,
    const TFunctionRef<UTexture2D*(const FString&)>& ResolveTextureFn,
    const TFunctionRef<FString(const FString&)>& ResolveTextFn,
    TArray<FAlbionBgfDrawQuad>& OutQuads,
    FAlbionBgfHudEvalReport& OutReport) const
{
    OutQuads.Reset();
    OutReport = FAlbionBgfHudEvalReport{};
    if (!bLoaded || !Inputs.bInGame) return;

    const float SafeAspect = (FMath::IsFinite(ViewportAspect) && ViewportAspect > 0.25f) ? ViewportAspect : (16.0f / 9.0f);
    const float CanvasH = 720.0f;
    const float CanvasW = CanvasH * SafeAspect; // 1280 at 16:9

    const uint32 IdPosX = AttributeId("position.x");
    const uint32 IdPosY = AttributeId("position.y");
    const uint32 IdRotZ = AttributeId("rotation.z");
    const uint32 IdScaleX = AttributeId("scale.x");
    const uint32 IdScaleY = AttributeId("scale.y");
    const uint32 IdOpacity = AttributeId("opacity");
    const uint32 IdScaleU = AttributeId("scaleu");
    const uint32 IdScaleV = AttributeId("scalev");
    const uint32 IdPosU = AttributeId("positionu");
    const uint32 IdPosV = AttributeId("positionv");

    const FAlbionBgfToldStore::FPresentationState* HudTold = nullptr;
    if (ToldStore)
    {
        if (Inputs.HudPresentationAddr != 0u)
        {
            HudTold = ToldStore->FindState(Inputs.HudPresentationAddr);
        }
        if (!HudTold)
        {
            HudTold = ToldStore->FindStateByStem(TEXT("hud"));
        }
    }

    auto ResolveMeterPct = [&](const FString& MeterName, float& OutPct) -> bool
    {
        if (MeterName.IsEmpty()) return false;
        if (MeterName.Equals(TEXT("PlayerHealth"), ESearchCase::IgnoreCase))
        {
            OutPct = FMath::Clamp(Inputs.HealthPercent, 0.0f, 100.0f);
            return true;
        }
        if (MeterName.Equals(TEXT("PlayerHealthMax"), ESearchCase::IgnoreCase))
        {
            OutPct = FMath::Clamp(Inputs.HealthMaxPercent, 0.0f, 100.0f);
            return true;
        }
        if (MeterName.Equals(TEXT("ExpressionFillPos"), ESearchCase::IgnoreCase))
        {
            OutPct = FMath::Clamp(Inputs.ExpressionFillPos, 0.0f, 100.0f);
            return true;
        }
        if (MeterName.Equals(TEXT("ExpressionFillSize"), ESearchCase::IgnoreCase))
        {
            OutPct = FMath::Clamp(Inputs.ExpressionFillSize, 0.0f, 100.0f);
            return true;
        }
        if (MeterName.Equals(TEXT("TargetedQueryOpinion"), ESearchCase::IgnoreCase))
        {
            OutPct = FMath::Clamp(Inputs.TargetedOpinionPct, 0.0f, 100.0f);
            return true;
        }
        // Guest meter registry uses exact-case FNV-1 (Engine_UiBindings.cs:200)
        const uint32 ExactH = FAlbionModHost::Fnv1Exact(MeterName);
        if (const float* Found = Inputs.GuestHudMeters.Find(ExactH))
        {
            OutPct = FMath::Clamp(*Found, 0.0f, 100.0f);
            return true;
        }
        return false;
    };

    // Build per-subtree slide-owned animation overrides so parent & child meters (e.g.
    // ExpressionFillPos -> fill size rot.z AND ExpressionFillSize -> barleft/barright scale.y & scalev)
    // each scrub ONLY the tracks owned by their own timeline (matching Engine_UiTimeline.Tracks).
    auto EvaluateSubtreeMeterTracks = [&](int32 RootOrd, bool bAllowTopBoxY, TMap<int32, FMeterTrackOverride>& OutOverrides)
    {
        OutOverrides.Reset();
        if (!Nodes.IsValidIndex(RootOrd)) return;

        TArray<int32> Stack;
        Stack.Add(RootOrd);
        while (Stack.Num() > 0)
        {
            const int32 Ord = Stack.Pop(EAllowShrinking::No);
            const FNode& N = Nodes[Ord];
            for (int32 C : N.Children) Stack.Add(C);

            if (N.MeterName.IsEmpty()) continue;
            if (!bAllowTopBoxY && N.MeterName.Equals(TEXT("TopBoxY"), ESearchCase::IgnoreCase)) continue;
            if (N.MeterName.Equals(TEXT("TopBoxX"), ESearchCase::IgnoreCase)) continue;

            float Pct = 0.0f;
            if (!ResolveMeterPct(N.MeterName, Pct)) continue;

            const float Ticks = FMath::Clamp(Pct, 0.0f, 100.0f) * 10.0f;
            const TArray<int32>* OwnedAnims = SlideAnimsByOwner.Find(Ord);

            auto ApplyTrack = [&](int32 AIdx)
            {
                if (!Animations.IsValidIndex(AIdx)) return;
                const FAnimation& Tr = Animations[AIdx];
                if (Tr.Keys.Num() == 0 || !Nodes.IsValidIndex(Tr.ElementOrdinal)) return;

                const float Val = EvalAnimationAt(Tr, Ticks);
                // UV tracks target Material/Texture child elements; lift them to their owning visual node
                int32 TargetOrd = Tr.ElementOrdinal;
                if (Tr.AttributeId == IdScaleU || Tr.AttributeId == IdScaleV || Tr.AttributeId == IdPosU || Tr.AttributeId == IdPosV)
                {
                    while (Nodes.IsValidIndex(TargetOrd) && (Nodes[TargetOrd].Type == 5 || Nodes[TargetOrd].Type == 6))
                    {
                        TargetOrd = Nodes[TargetOrd].ParentOrdinal;
                    }
                    if (!Nodes.IsValidIndex(TargetOrd)) return;
                }

                FMeterTrackOverride& Ov = OutOverrides.FindOrAdd(TargetOrd);
                if (Tr.AttributeId == IdPosX)        { Ov.bPosX = true; Ov.PosX = Val; }
                else if (Tr.AttributeId == IdPosY)   { Ov.bPosY = true; Ov.PosY = Val; }
                else if (Tr.AttributeId == IdRotZ)   { Ov.bRotZ = true; Ov.RotZ = Val; }
                else if (Tr.AttributeId == IdScaleX) { Ov.bScaleX = true; Ov.ScaleX = Val; }
                else if (Tr.AttributeId == IdScaleY) { Ov.bScaleY = true; Ov.ScaleY = Val; }
                else if (Tr.AttributeId == IdOpacity){ Ov.bOpacity = true; Ov.Opacity = Val; }
                else if (Tr.AttributeId == IdScaleU) { Ov.bScaleU = true; Ov.ScaleU = Val; }
                else if (Tr.AttributeId == IdScaleV) { Ov.bScaleV = true; Ov.ScaleV = Val; }
                else if (Tr.AttributeId == IdPosU)   { Ov.bPosU = true; Ov.PosU = Val; }
                else if (Tr.AttributeId == IdPosV)   { Ov.bPosV = true; Ov.PosV = Val; }
            };

            if (OwnedAnims && OwnedAnims->Num() > 0)
            {
                for (int32 AIdx : *OwnedAnims)
                {
                    ApplyTrack(AIdx);
                }
            }
            else
            {
                // Engine_UiTimeline.Tracks: when a meter owns no slide animation entries (e.g. PlayerHealth / HoldMeter),
                // its ActiveOnLoad tracks targeting descendants in its subtree are scrubbed directly by the meter value!
                TArray<int32> SubStack;
                SubStack.Add(Ord);
                while (SubStack.Num() > 0)
                {
                    const int32 SubOrd = SubStack.Pop(EAllowShrinking::No);
                    if (const TArray<int32>* ElemAnims = AnimsByElement.Find(SubOrd))
                    {
                        for (int32 AIdx : *ElemAnims)
                        {
                            if (Animations.IsValidIndex(AIdx) && Animations[AIdx].bActiveOnLoad)
                            {
                                ApplyTrack(AIdx);
                            }
                        }
                    }
                    for (int32 ChildOrd : Nodes[SubOrd].Children)
                    {
                        // Do not cross into a nested meter's own subtree
                        if (ChildOrd != Ord && Nodes[ChildOrd].MeterName.IsEmpty())
                        {
                            SubStack.Add(ChildOrd);
                        }
                    }
                }
            }
        }
    };

    // Compute live mask rects inside a subtree rooted at RootOrd with RootMat
    auto ComputeSubtreeMaskRects = [&](
        int32 RootOrd,
        const FBgfMat2D& RootMat,
        const TMap<int32, FMeterTrackOverride>& TrackOvs,
        TMap<int32, FVector4f>& OutMaskRects)
    {
        OutMaskRects.Reset();
        if (!Nodes.IsValidIndex(RootOrd) || MaskElements.Num() == 0) return;

        TFunction<void(int32, const FBgfMat2D&)> WalkMask = [&](int32 Ord, const FBgfMat2D& ParentMat)
        {
            const FNode& N = Nodes[Ord];
            const bool bIsRoot = (Ord == RootOrd);
            float PX = bIsRoot ? 0.0f : N.PosX;
            float PY = bIsRoot ? 0.0f : N.PosY;
            float RZ = N.RotZ;
            float SX = N.ScaleX;
            float SY = N.ScaleY;
            if (const FMeterTrackOverride* Ov = TrackOvs.Find(Ord))
            {
                if (Ov->bPosX && !bIsRoot) PX = Ov->PosX;
                if (Ov->bPosY && !bIsRoot) PY = Ov->PosY;
                if (Ov->bRotZ) RZ = Ov->RotZ;
                if (Ov->bScaleX) SX = Ov->ScaleX;
                if (Ov->bScaleY) SY = Ov->ScaleY;
            }
            const FBgfMat2D WorldMat = ParentMat.Multiply(FBgfMat2D::FromNode(PX, PY, RZ, SX, SY, N.PivotX, N.PivotY));
            if (N.bIsMask)
            {
                const FVector2f C0 = WorldMat.TransformPoint(-50.0f, +50.0f);
                const FVector2f C1 = WorldMat.TransformPoint(-50.0f, -50.0f);
                const FVector2f C2 = WorldMat.TransformPoint(+50.0f, -50.0f);
                const FVector2f C3 = WorldMat.TransformPoint(+50.0f, +50.0f);
                const float MinX = FMath::Min(FMath::Min(C0.X, C1.X), FMath::Min(C2.X, C3.X));
                const float MaxX = FMath::Max(FMath::Max(C0.X, C1.X), FMath::Max(C2.X, C3.X));
                const float MinY = FMath::Min(FMath::Min(C0.Y, C1.Y), FMath::Min(C2.Y, C3.Y));
                const float MaxY = FMath::Max(FMath::Max(C0.Y, C1.Y), FMath::Max(C2.Y, C3.Y));
                OutMaskRects.Add(Ord, FVector4f(MinX, MinY, MaxX, MaxY));
            }
            for (int32 C : N.Children) WalkMask(C, WorldMat);
        };
        WalkMask(RootOrd, RootMat);
    };

    enum class ESubtreeMode : uint8 { Generic, ExpressionMeter, WheelMenu, TargetedQuery, SpellCharge };

    // Map wheel item overrides by ordinal when WheelMenu is active
    TMap<int32, FString> WheelTitleByOrd;
    TMap<int32, uint32> WheelTexByOrd;
    TSet<int32> WheelOccupiedSlotOrds;
    TSet<int32> WheelSelectedSlotOrds;
    if (Inputs.bWheelOpen && WheelMenuOrdinal >= 0)
    {
        for (const FAlbionWheelItemData& Item : Inputs.WheelItems)
        {
            const bool bIsSub = Item.RingPath.Contains(TEXT("submenu"), ESearchCase::IgnoreCase);
            if (bIsSub != Inputs.bWheelSubmenu) continue;
            const FString SlotPath = FString::Printf(TEXT("%s%d"), *Item.RingPath, Item.Slot);
            const int32 SlotOrd = FindPathUnderLayer(SlotPath);
            if (SlotOrd >= 0)
            {
                WheelOccupiedSlotOrds.Add(SlotOrd);
                const int32 TitleOrd = FindChildByHash(SlotOrd, SdbmHash("Title"), 0);
                const int32 IconOrd = FindChildByHash(SlotOrd, SdbmHash("expressions"), 0);
                if (TitleOrd >= 0) WheelTitleByOrd.Add(TitleOrd, Item.Title);
                if (IconOrd >= 0 && Item.TextureHash != 0u) WheelTexByOrd.Add(IconOrd, Item.TextureHash);
                if (Item.Slot == Inputs.WheelSelectedSlot) WheelSelectedSlotOrds.Add(SlotOrd);
            }
        }
    }

    auto EmitSubtree = [&](int32 RootOrd, const FBgfMat2D& RootMat, bool bForceVisibleRoot, ESubtreeMode Mode, float BaseZ = 0.0f) -> int32
    {
        if (!Nodes.IsValidIndex(RootOrd)) return 0;

        TMap<int32, FMeterTrackOverride> TrackOvs;
        const bool bHealthSubtree = RootOrd == PlayerHealthOrdinal;
        EvaluateSubtreeMeterTracks(RootOrd, Inputs.bTopBoxPresent && !bHealthSubtree, TrackOvs);

        TMap<int32, bool> ChargeActive;
        TMap<int32, TMap<uint32, float>> ChargeAttrs;
        const bool bCharge = Mode == ESubtreeMode::SpellCharge;
        if (bCharge)
        {
            auto ApplySlide = [&](const FSlide& Slide, float Time, bool bSettle)
            {
                for (const FSlideEntry& Entry : Slide.Entries)
                {
                    ChargeActive.Add(Entry.ElementOrdinal, Entry.bActive);
                    for (const FAttribute& Attr : Entry.Commands)
                    {
                        if (Attr.Type != 3) continue;
                        float Value;
                        FMemory::Memcpy(&Value, &Attr.RawValue, sizeof(Value));
                        if (FMath::IsFinite(Value)) ChargeAttrs.FindOrAdd(Entry.ElementOrdinal).Add(Attr.Id, Value);
                    }
                    for (int32 Index : Entry.ActivatedAnimations)
                    {
                        if (!Animations.IsValidIndex(Index)) continue;
                        const FAnimation& Track = Animations[Index];
                        if (Track.Keys.IsEmpty()) continue;
                        const float Value = bSettle ? Track.Keys.Last().Value : EvalAnimationAt(Track, Time);
                        ChargeAttrs.FindOrAdd(Track.ElementOrdinal).Add(Track.AttributeId, Value);
                    }
                }
            };
            // Walk parents first so the tier slide can override the group's initial state.
            TArray<int32> Pending{RootOrd};
            while (!Pending.IsEmpty())
            {
                const int32 Ord = Pending.Pop(EAllowShrinking::No);
                const FNode& N = Nodes[Ord];
                for (int32 Child : N.Children) Pending.Add(Child);
                if (const int32* Master = MasterSlideByOwner.Find(Ord))
                {
                    ApplySlide(Slides[*Master], 0.0f, true);
                }
                const auto* ToldSlide = HudTold ? HudTold->SlidesByOrdinal.Find(Ord) : nullptr;
                const FString& Binding = N.SlideSetName.IsEmpty() ? N.SlideFaderName : N.SlideSetName;
                const int32 RegistrySlide = Binding.IsEmpty() ? 0 : Inputs.RegistrySlides.FindRef(FAlbionModHost::Fnv1Exact(Binding));
                const int32 Number = ToldSlide ? ToldSlide->Slide : RegistrySlide;
                const auto* Owned = NonMasterSlidesByOwner.Find(Ord);
                if (Owned && Owned->IsValidIndex(Number - 1))
                {
                    const FSlide& Slide = Slides[(*Owned)[Number - 1]];
                    const int32 Duration = FMath::Max(0, Slide.EndTime - Slide.StartTime);
                    const bool bPaused = ToldSlide && ToldSlide->bHasPaused ? ToldSlide->bPaused : (Slide.Flags & 4u) != 0;
                    const double Elapsed = ToldSlide && !bPaused ? (Inputs.NowSeconds - ToldSlide->EnteredAtSec) * 1000.0 : 0.0;
                    ApplySlide(Slide, ComputeSlideClockMs(Elapsed, Duration, Slide.Flags), !ToldSlide || Duration == 0);
                }
            }
        }

        TMap<int32, FVector4f> MaskRects;
        ComputeSubtreeMaskRects(RootOrd, RootMat, TrackOvs, MaskRects);

        // For ExpressionMeter, also compute the curved groove clip rect from expressionmeterleft/right
        // if hud.bgf has no explicit Mask element under ExpressionMeter.
        bool bHasExprGrooveClip = false;
        FVector4f ExprGrooveClip(0.0f, 0.0f, 0.0f, 0.0f);
        if (Mode == ESubtreeMode::ExpressionMeter)
        {
            float MinX = MAX_flt, MaxX = -MAX_flt, MinY = MAX_flt, MaxY = -MAX_flt;
            TFunction<void(int32, const FBgfMat2D&)> FindGroove = [&](int32 Ord, const FBgfMat2D& PM)
            {
                const FNode& N = Nodes[Ord];
                const bool bIsR = (Ord == RootOrd);
                const FBgfMat2D WM = PM.Multiply(FBgfMat2D::FromNode(
                    bIsR ? 0.0f : N.PosX, bIsR ? 0.0f : N.PosY, N.RotZ, N.ScaleX, N.ScaleY, N.PivotX, N.PivotY));
                if (N.Name.Equals(TEXT("expressionmeterleft"), ESearchCase::IgnoreCase) ||
                    N.Name.Equals(TEXT("expressionmeterright"), ESearchCase::IgnoreCase))
                {
                    const FVector2f C[4] = {
                        WM.TransformPoint(-50.0f, +50.0f), WM.TransformPoint(-50.0f, -50.0f),
                        WM.TransformPoint(+50.0f, -50.0f), WM.TransformPoint(+50.0f, +50.0f)
                    };
                    for (int32 k = 0; k < 4; ++k)
                    {
                        MinX = FMath::Min(MinX, C[k].X); MaxX = FMath::Max(MaxX, C[k].X);
                        MinY = FMath::Min(MinY, C[k].Y); MaxY = FMath::Max(MaxY, C[k].Y);
                    }
                    bHasExprGrooveClip = true;
                }
                for (int32 Ch : N.Children) FindGroove(Ch, WM);
            };
            FindGroove(RootOrd, RootMat);
            if (bHasExprGrooveClip)
            {
                ExprGrooveClip = FVector4f(MinX, MinY, MaxX, MaxY);
            }
        }

        const int32 StartCount = OutQuads.Num();

        // ActiveSlotState: 0 = outside wheel slot, 1 = empty wheel slot, 2 = occupied wheel slot
        TFunction<void(int32, const FBgfMat2D&, float, float, bool, int32, bool)> Walk =
            [&](int32 Ord, const FBgfMat2D& ParentMat, float ParentOpacity01, float ParentZ, bool bInSelectedWheelSlot, int32 WheelSlotState, bool bInMovingLight)
        {
            const FNode& N = Nodes[Ord];
            if (N.bIsMask) return;
            const bool bIsRoot = (Ord == RootOrd);

            int32 CurSlotState = WheelSlotState;
            bool bCurMovingLight = bInMovingLight;
            const bool bSelSlot = bInSelectedWheelSlot || WheelSelectedSlotOrds.Contains(Ord);

            if (Mode == ESubtreeMode::ExpressionMeter)
            {
                if (N.Name.Equals(TEXT("black_pip"), ESearchCase::IgnoreCase) ||
                    N.Name.Equals(TEXT("blackwhite_pip"), ESearchCase::IgnoreCase))
                {
                    return;
                }
                // Hide barleft/barright when sweet spot width is zero
                if (Inputs.ExpressionFillSize <= 0.01f &&
                    (N.Name.Equals(TEXT("barleft"), ESearchCase::IgnoreCase) ||
                     N.Name.Equals(TEXT("barright"), ESearchCase::IgnoreCase)))
                {
                    return;
                }
            }
            else if (Mode == ESubtreeMode::WheelMenu)
            {
                // Show only the active ring (menu vs submenu)
                if (Inputs.bWheelSubmenu && N.Name.Equals(TEXT("menu"), ESearchCase::IgnoreCase)) return;
                if (!Inputs.bWheelSubmenu && N.Name.Equals(TEXT("submenu"), ESearchCase::IgnoreCase)) return;

                if (CurSlotState == 0 && N.Name.Len() == 5 && N.Name.StartsWith(TEXT("item"), ESearchCase::IgnoreCase) &&
                    FChar::IsDigit(N.Name[4]))
                {
                    CurSlotState = WheelOccupiedSlotOrds.Contains(Ord) ? 2 : 1;
                }
                else if (CurSlotState != 0)
                {
                    // Occupied slots show their real icon/title (never the 'empty' placeholder);
                    // empty slots show only the soft backing + 'empty' art.
                    if (N.Name.Equals(TEXT("empty"), ESearchCase::IgnoreCase))
                    {
                        if (CurSlotState == 2) return;
                    }
                    else if (CurSlotState == 1 && !N.Name.Equals(TEXT("round_soft_bg"), ESearchCase::IgnoreCase))
                    {
                        return;
                    }

                    // Only the actively highlighted wheel slot renders the 'selected' pointer & highlight ring.
                    if (N.Name.Equals(TEXT("selected"), ESearchCase::IgnoreCase) && !bSelSlot)
                    {
                        return;
                    }

                    // Suggested / locked badges stay hidden unless live guest Told activates them.
                    if (N.Name.Equals(TEXT("suggested"), ESearchCase::IgnoreCase) ||
                        N.Name.Equals(TEXT("locked"), ESearchCase::IgnoreCase))
                    {
                        const bool* ToldAct = HudTold ? HudTold->ActiveByOrdinal.Find(Ord) : nullptr;
                        if (!ToldAct || !(*ToldAct)) return;
                    }

                    if (N.Name.Equals(TEXT("MovingLight"), ESearchCase::IgnoreCase))
                    {
                        bCurMovingLight = true;
                    }
                    else if (bCurMovingLight && N.Name.StartsWith(TEXT("movinglight"), ESearchCase::IgnoreCase))
                    {
                        // hud.bgf stacks 6 white additive glow frames (movinglight..movinglight6) under MovingLight.
                        // Emit only the single time-cycled frame (placed behind the icon below) so it never turns the slot solid white.
                        const int32 ActiveFrame = static_cast<int32>(FMath::FloorToDouble(Inputs.NowSeconds * 8.0)) % 6;
                        int32 FrameIdx = 0;
                        if (N.Name.Len() > 11 && FChar::IsDigit(N.Name[11]))
                        {
                            FrameIdx = FMath::Clamp(FCString::Atoi(*N.Name.Mid(11)) - 1, 0, 5);
                        }
                        if (FrameIdx != ActiveFrame) return;
                    }
                }
            }
            else if (Mode == ESubtreeMode::TargetedQuery)
            {
                // Only show the active opinion face pair (1=Love, 2=Fear, 3=Ugly)
                if (Inputs.TargetedSlideSet == 1 && (N.Name.Contains(TEXT("Fear"), ESearchCase::IgnoreCase) || N.Name.Contains(TEXT("Ugly"), ESearchCase::IgnoreCase))) return;
                if (Inputs.TargetedSlideSet == 2 && (N.Name.Contains(TEXT("Love"), ESearchCase::IgnoreCase) && !N.Name.Equals(TEXT("LoveSlider"), ESearchCase::IgnoreCase) || N.Name.Contains(TEXT("Ugly"), ESearchCase::IgnoreCase))) return;
                if (Inputs.TargetedSlideSet == 3 && (N.Name.Contains(TEXT("Love"), ESearchCase::IgnoreCase) && !N.Name.Equals(TEXT("LoveSlider"), ESearchCase::IgnoreCase) || N.Name.Contains(TEXT("Fear"), ESearchCase::IgnoreCase))) return;
                if (!Inputs.bTargetedGift && N.SlideToggleName.Equals(TEXT("TargetedGift"), ESearchCase::IgnoreCase)) return;
                if (!Inputs.bTargetedButton && N.SlideToggleName.Equals(TEXT("TargetedQueryButton"), ESearchCase::IgnoreCase)) return;
                if (N.SlideToggleName.Equals(TEXT("TargetedDivorce"), ESearchCase::IgnoreCase) ||
                    N.SlideToggleName.Equals(TEXT("TargetedMarry"), ESearchCase::IgnoreCase)) return;
            }

            const bool* ChargeNodeActive = ChargeActive.Find(Ord);
            if (bCharge && HudTold)
            {
                if (const bool* LiveActive = HudTold->ActiveByOrdinal.Find(Ord)) ChargeNodeActive = LiveActive;
            }
            if (ChargeNodeActive && !*ChargeNodeActive) return;
            if (!ChargeNodeActive && !bForceVisibleRoot && !(bCharge ? (N.Flags & 1u) != 0u : N.bVisible))
            {
                if (!HudTold) return;
                const bool* ToldAct = HudTold->ActiveByOrdinal.Find(Ord);
                if (!ToldAct || !(*ToldAct)) return;
            }

            float PX = bIsRoot ? 0.0f : N.PosX;
            float PY = bIsRoot ? 0.0f : N.PosY;
            float PZ = bIsRoot ? 0.0f : N.PosZ;
            float RZ = N.RotZ;
            float SX = N.ScaleX;
            float SY = N.ScaleY;
            // In WheelMenu, preserve authored leaf quad opacities (e.g. 0% hidden badges, 18.9% soft backing)
            // and only force container groups to 100% so hidden overlays don't flood over slot icons.
            float Op = N.Opacity;
            if (bCharge)
            {
                if (!bIsRoot) { PX = N.RawPosX; PY = N.RawPosY; }
                RZ = N.RawRotZ;
                SX = N.RawScaleX;
                SY = N.RawScaleY;
                Op = N.RawOpacity;
                if (const auto* Values = ChargeAttrs.Find(Ord))
                {
                    auto ReadValue = [&](uint32 Id, float& Out)
                    {
                        if (const float* Value = Values->Find(Id)) Out = *Value;
                    };
                    if (!bIsRoot) { ReadValue(IdPosX, PX); ReadValue(IdPosY, PY); }
                    ReadValue(IdRotZ, RZ);
                    ReadValue(IdScaleX, SX);
                    ReadValue(IdScaleY, SY);
                    ReadValue(IdOpacity, Op);
                }
            }
            if (bForceVisibleRoot)
            {
                if (Mode == ESubtreeMode::WheelMenu)
                {
                    if (!N.Quad.bHasQuad) Op = 100.0f;
                }
                else if (!N.Quad.bHasQuad || N.Opacity <= 0.01f)
                {
                    Op = 100.0f;
                }
            }
            if (Mode == ESubtreeMode::WheelMenu && bCurMovingLight)
            {
                if (N.Name.Equals(TEXT("MovingLight"), ESearchCase::IgnoreCase))
                {
                    // Place the selection glow behind 'expressions' (pz=-1.0) and in front of 'round_soft_bg' (pz=+7.0)
                    PZ = 2.5f;
                }
                else if (N.Quad.bHasQuad)
                {
                    Op = 32.0f;
                }
            }

            bool bHasLiveScaleV = false;
            float LiveScaleV = 1.0f;
            float UvScaleU = 1.0f;
            float UvPosU = 0.0f, UvPosV = 0.0f;

            // Apply live Told attribute overrides first, then apply meter-scrubbed tracks on top so live
            // meter values (PlayerHealth bar scale.x, ExpressionFillSize, HoldMeter) are never stomped by stale Told transforms.
            if (HudTold)
            {
                if (const TMap<uint32, uint32>* Attrs = HudTold->AttrsByOrdinal.Find(Ord))
                {
                    auto ReadToldF = [&](uint32 Id, float& OutVal)
                    {
                        if (const uint32* Raw = Attrs->Find(Id))
                        {
                            float F = 0.0f;
                            FMemory::Memcpy(&F, Raw, sizeof(float));
                            if (FMath::IsFinite(F)) OutVal = F;
                        }
                    };
                    if (!bIsRoot) { ReadToldF(IdPosX, PX); ReadToldF(IdPosY, PY); }
                    ReadToldF(IdRotZ, RZ);
                    ReadToldF(IdScaleX, SX);
                    ReadToldF(IdScaleY, SY);
                    ReadToldF(IdOpacity, Op);
                }
            }

            if (const FMeterTrackOverride* Ov = TrackOvs.Find(Ord))
            {
                if (Ov->bPosX && !bIsRoot) PX = Ov->PosX;
                if (Ov->bPosY && !bIsRoot && !bHealthSubtree) PY = Ov->PosY;
                if (Ov->bRotZ) RZ = Ov->RotZ;
                if (Ov->bScaleX) SX = Ov->ScaleX;
                if (Ov->bScaleY) SY = Ov->ScaleY;
                if (Ov->bOpacity) Op = Ov->Opacity;
                if (Ov->bScaleU) UvScaleU = Ov->ScaleU;
                if (Ov->bScaleV) { bHasLiveScaleV = true; LiveScaleV = Ov->ScaleV; }
                if (Ov->bPosU) UvPosU = Ov->PosU;
                if (Ov->bPosV) UvPosV = Ov->PosV;
            }

            const bool bChargingFill = bCharge && N.Name.Equals(TEXT("charging"), ESearchCase::IgnoreCase);
            const bool bSpellFill = bChargingFill || (bCharge && N.Name.Equals(TEXT("charged"), ESearchCase::IgnoreCase));
            if (bChargingFill)
            {
                // These fills use slide commands for the empty and full widths, not
                // a scale track. Scrub the authored width using the owning tier's meter.
                for (int32 Owner = N.ParentOrdinal; Nodes.IsValidIndex(Owner); Owner = Nodes[Owner].ParentOrdinal)
                {
                    const FString& Meter = Nodes[Owner].MeterName;
                    if (Meter.IsEmpty()) continue;
                    float Percent = 0.0f;
                    if (ResolveMeterPct(Meter, Percent)) SX = N.RawScaleX * (Percent * 0.01f);
                    break;
                }
            }

            if (bHealthSubtree && !bIsRoot)
            {
                PY = N.RawPosY;
            }

            // hud.bgf authors the health widget's `BarMax` (meter PlayerHealthMax / CoopHealthMax) as the dim capacity track at
            // opacity 25 behind the bright fill (Engine_UiLiveValues.cs); neither Told attributes nor meter scrubs may lift it,
            // otherwise the missing health reads as a second full red bar.
            if (N.Name.Equals(TEXT("BarMax"), ESearchCase::IgnoreCase) && N.MeterName.EndsWith(TEXT("HealthMax"), ESearchCase::IgnoreCase))
            {
                Op = N.RawOpacity;
            }

            if (Mode == ESubtreeMode::ExpressionMeter && Ord == HeroPipOrdinal)
            {
                if (!Inputs.bExpressionPipRunning) return;
                const float Deg = (Inputs.ExpressionPipPos * 1.3f) - 65.0f;
                const float Rad = FMath::DegreesToRadians(Deg);
                PX = N.PosX + FMath::Sin(Rad) * 160.0f;
                PY = N.PosY + FMath::Cos(Rad) * 160.0f;
                PZ = N.PosZ - 6.0f;
                Op = 100.0f;
            }
            else if (Mode == ESubtreeMode::ExpressionMeter &&
                     (N.Name.Equals(TEXT("barleft"), ESearchCase::IgnoreCase) ||
                      N.Name.Equals(TEXT("barright"), ESearchCase::IgnoreCase)))
            {
                PZ = N.PosZ - 2.0f;
                Op = 100.0f;
            }

            const float Op01 = ParentOpacity01 * FMath::Clamp(Op * 0.01f, 0.0f, 1.0f);
            if (Op01 <= 0.01f && Mode != ESubtreeMode::ExpressionMeter) return;

            const FBgfMat2D LocalMat = FBgfMat2D::FromNode(PX, PY, RZ, SX, SY, N.PivotX, N.PivotY);
            const FBgfMat2D WorldMat = ParentMat.Multiply(LocalMat);
            const float WorldZ = ParentZ + PZ;

            // Resolve clip rect from MaskByOrdinal or ExpressionMeter groove clip
            bool bHasClip = false;
            FVector4f ClipRect(0.0f, 0.0f, 0.0f, 0.0f);
            if (N.MaskOrdinal >= 0)
            {
                if (const FVector4f* MR = MaskRects.Find(N.MaskOrdinal))
                {
                    bHasClip = true;
                    ClipRect = *MR;
                }
            }
            if (!bHasClip && bHasExprGrooveClip && Mode == ESubtreeMode::ExpressionMeter &&
                (N.Name.Equals(TEXT("barleft"), ESearchCase::IgnoreCase) ||
                 N.Name.Equals(TEXT("barright"), ESearchCase::IgnoreCase)))
            {
                bHasClip = true;
                ClipRect = ExprGrooveClip;
            }

            // Emit textured quad (checking wheel/told texture overrides first)
            if (N.Quad.bHasQuad && Op01 > 0.01f && FMath::Abs(SX) > 1e-4f && FMath::Abs(SY) > 1e-4f)
            {
                FString TexPath = N.Quad.TexturePath;
                bool bFullTexOverride = false;
                if (const uint32* WheelH = WheelTexByOrd.Find(Ord))
                {
                    FString Resolved;
                    if (BnkFs.ResolveHash(*WheelH, Resolved))
                    {
                        TexPath = Resolved;
                        bFullTexOverride = true;
                    }
                }
                else if (HudTold)
                {
                    if (const uint32* ToldH = HudTold->TexturesByOrdinal.Find(Ord))
                    {
                        FString Resolved;
                        if (*ToldH != 0u && BnkFs.ResolveHash(*ToldH, Resolved))
                        {
                            TexPath = Resolved;
                            bFullTexOverride = true;
                        }
                    }
                }

                if (!TexPath.IsEmpty())
                {
                    if (UTexture2D* Tex = ResolveTextureFn(TexPath))
                    {
                        const FVector2f Corners[4] = {
                            WorldMat.TransformPoint(-50.0f, +50.0f),
                            WorldMat.TransformPoint(-50.0f, -50.0f),
                            WorldMat.TransformPoint(+50.0f, -50.0f),
                            WorldMat.TransformPoint(+50.0f, +50.0f)
                        };

                        const float TexW = FMath::Max(1.0f, static_cast<float>(Tex->GetSizeX()));
                        const float TexH = FMath::Max(1.0f, static_cast<float>(Tex->GetSizeY()));
                        const float HalfU = 0.5f / TexW;
                        const float HalfV = 0.5f / TexH;

                        float UMin = bFullTexOverride ? 0.0f : N.Quad.UMin;
                        float UMax = bFullTexOverride ? 1.0f : N.Quad.UMax;
                        float VMin = bFullTexOverride ? 0.0f : N.Quad.VMin;
                        float VMax = bFullTexOverride ? 1.0f : N.Quad.VMax;
                        if (FMath::Abs(UMax - UMin) > 2.0f * HalfU)
                        {
                            const float Step = FMath::Sign(UMax - UMin) * HalfU;
                            UMin += Step;
                            UMax -= Step;
                        }
                        if (FMath::Abs(VMax - VMin) > 2.0f * HalfV)
                        {
                            const float Step = FMath::Sign(VMax - VMin) * HalfV;
                            VMin += Step;
                            VMax -= Step;
                        }

                        float U0 = UMin + UvPosU * (UMax - UMin);
                        float U1 = U0 + (UMax - UMin) * UvScaleU;
                        float V0 = VMin + UvPosV * (VMax - VMin);
                        float V1 = VMax;
                        if (bHasLiveScaleV)
                        {
                            // Exact Engine_UiTimeline.SetUvScaleV: hold far edge (VMax) fixed,
                            // grow V upward by extent - 1/TexH into the expression arc art!
                            const float Span = FMath::Max(LiveScaleV - (1.0f / TexH), 0.0f);
                            V0 = VMax - Span;
                            V1 = VMax;
                        }

                        const FVector2f UVs[4] = {
                            FVector2f(U0, V0),
                            FVector2f(U0, V1),
                            FVector2f(U1, V1),
                            FVector2f(U1, V0)
                        };

                        const float TA = FMath::Clamp(N.Quad.TintAmount, 0.0f, 1.0f);
                        float R = 1.0f - (1.0f - N.Quad.R) * TA;
                        float G = 1.0f - (1.0f - N.Quad.G) * TA;
                        float B = 1.0f - (1.0f - N.Quad.B) * TA;

                        if (Mode == ESubtreeMode::ExpressionMeter &&
                            (N.Name.Equals(TEXT("barleft"), ESearchCase::IgnoreCase) ||
                             N.Name.Equals(TEXT("barright"), ESearchCase::IgnoreCase)))
                        {
                            // Exact stock band colors (sub_823D1C50 / Engine_HudView.cs:1787)
                            if (Inputs.ExpressionBand == 0) { R = 0.22f; G = 0.94f; B = 0.30f; }
                            else if (Inputs.ExpressionBand == 1) { R = 0.98f; G = 0.84f; B = 0.18f; }
                            else { R = 0.96f; G = 0.20f; B = 0.18f; }
                            OutReport.bDrewExpressionFill = true;
                        }
                        else if (Mode == ESubtreeMode::WheelMenu && bCurMovingLight)
                        {
                            R = 1.0f; G = 0.88f; B = 0.50f;
                        }
                        else if (Mode == ESubtreeMode::WheelMenu && bSelSlot)
                        {
                            R = FMath::Min(1.0f, R * 1.15f);
                            G = FMath::Min(1.0f, G * 1.10f);
                            B = FMath::Min(1.0f, B * 0.95f);
                        }

                        // PC keyboard/mouse mode: the wheel legend's Xbox button glyph art is replaced by the bound key label (see text below).
                        bool bPcGlyphSwap = false;
                        if (Mode == ESubtreeMode::WheelMenu && !FAlbionInputBindings::IsGamepadActive())
                        {
                            // Any art quad living under the wheel's "Buttons" legend node is an Xbox glyph.
                            int32 Up = N.ParentOrdinal;
                            for (int32 Depth = 0; Depth < 5 && Nodes.IsValidIndex(Up); ++Depth, Up = Nodes[Up].ParentOrdinal)
                            {
                                if (Nodes[Up].Name.Equals(TEXT("Buttons"), ESearchCase::IgnoreCase)) { bPcGlyphSwap = true; break; }
                            }
                        }
                        if (bSpellFill)
                        {
                            const FVector2f Center = ParentMat.TransformPoint(0.0f, 0.0f);
                            const float HalfWidth = FMath::Max(0.0f, FMath::Abs(N.RawScaleX) * 50.0f - 2.0f);
                            const float Radius = (ParentMat.TransformPoint(HalfWidth, 0.0f) - Center).Size();
                            FAlbionBgfDrawQuad Draw;
                            Draw.Texture = Tex;
                            Draw.Color = FLinearColor(R, G, B, Op01);
                            Draw.SortZ = WorldZ;
                            Draw.DocOrder = Ord * 1024;
                            if (EmitSpellChargeFill(Draw, Corners, UVs, Center, Radius, CanvasW, CanvasH,
                                bHasClip, ClipRect, OutQuads))
                            {
                                ++OutReport.ClippedQuads;
                            }
                        }
                        else if (!bPcGlyphSwap && EmitClippedQuad(Tex, Corners, UVs, FLinearColor(R, G, B, Op01),
                            WorldZ, Ord * 1024, CanvasW, CanvasH, bHasClip, ClipRect, OutQuads))
                        {
                            if (bHasClip) ++OutReport.ClippedQuads;
                        }
                    }
                }
            }

            // Emit original .bft bitmap font text for TEXT nodes
            if (N.Text.bHasText && Fonts && Fonts->IsLoaded() && Op01 > 0.01f)
            {
                FString DisplayText;
                if (const FString* WheelT = WheelTitleByOrd.Find(Ord))
                {
                    DisplayText = *WheelT;
                }
                else if (Mode == ESubtreeMode::TargetedQuery && N.TextName.Equals(TEXT("TargetedQueryTitle"), ESearchCase::IgnoreCase))
                {
                    DisplayText = Inputs.TargetedTitleRaw;
                }
                else if (!N.TextName.IsEmpty())
                {
                    if (const FString* GuestT = Inputs.GuestHudTexts.Find(FAlbionModHost::Fnv1Exact(N.TextName)))
                    {
                        DisplayText = *GuestT;
                    }
                }
                if (DisplayText.IsEmpty() && HudTold)
                {
                    if (const FString* ToldT = HudTold->TextsByOrdinal.Find(Ord))
                    {
                        DisplayText = *ToldT;
                    }
                }
                // An empty wheel slot (guest item with no label) must stay blank: the authored default tag on a slot Title
                // (e.g. QUICK_FLIRTY) is developer placeholder text, not stock output.
                if (DisplayText.IsEmpty() && !N.Text.bIsEmptySentinel && !N.Text.TagOrLiteral.IsEmpty() &&
                    !(Mode == ESubtreeMode::WheelMenu && N.Name.Equals(TEXT("Title"), ESearchCase::IgnoreCase)) &&
                    !N.Text.TagOrLiteral.Equals(TEXT("Text"), ESearchCase::IgnoreCase))
                {
                    DisplayText = ResolveTextFn(N.Text.TagOrLiteral);
                }

                if (!DisplayText.IsEmpty() && Mode == ESubtreeMode::WheelMenu && !FAlbionInputBindings::IsGamepadActive() &&
                    Nodes.IsValidIndex(N.ParentOrdinal) && Nodes[N.ParentOrdinal].Name.Equals(TEXT("Buttons"), ESearchCase::IgnoreCase))
                {
                    // Wheel legend: "Back" (B / C key) and "Hold to Extend" (A / E key) show the live PC key instead of the pad glyph.
                    const bool bIsBack = N.Name.Equals(TEXT("Back"), ESearchCase::IgnoreCase) || DisplayText.TrimStartAndEnd().Equals(TEXT("Back"), ESearchCase::IgnoreCase);
                    DisplayText += TEXT("  ") + FString(FAlbionInputBindings::GetActionPromptLabel(
                        bIsBack ? EAlbionInputAction::MagicCancel_B : EAlbionInputAction::ConfirmInteract_A, false));
                }
                if (!DisplayText.IsEmpty())
                {
                    FAlbionBgfTextParams TP;
                    TP.Text = DisplayText;
                    TP.PointSize = (N.Text.PointSize > 0) ? N.Text.PointSize : 18;
                    TP.HorzAlign = N.Text.HorzAlign;
                    TP.VertAlign = N.Text.VertAlign;
                    TP.WrapMode = N.Text.WrapMode;
                    TP.BoxWidth = N.Text.BoxWidth;
                    TP.BoxHeight = N.Text.BoxHeight;
                    TP.Color = FLinearColor(N.Text.R, N.Text.G, N.Text.B, 1.0f);
                    if (Mode == ESubtreeMode::WheelMenu && bSelSlot)
                    {
                        TP.Color = FLinearColor(1.0f, 0.88f, 0.45f, 1.0f);
                    }
                    TP.Opacity01 = Op01;
                    TP.SortZ = WorldZ - 0.5f;
                    TP.DocOrder = Ord;

                    float M6[6];
                    WorldMat.ToArray6(M6);
                    const int32 BeforeT = OutQuads.Num();
                    Fonts->EmitTextQuads(TP, M6, CanvasW, CanvasH, bHasClip, ClipRect, ResolveTextureFn, OutQuads);
                    OutReport.TextQuads += (OutQuads.Num() - BeforeT);
                }
            }

            for (int32 ChildOrd : N.Children)
            {
                Walk(ChildOrd, WorldMat, Op01, WorldZ, bSelSlot, CurSlotState, bCurMovingLight);
            }
        };

        Walk(RootOrd, RootMat, 1.0f, BaseZ, false, 0, false);
        return OutQuads.Num() - StartCount;
    };

    // 1. Original PlayerHealth widget from hud.bgf anchored to the upper left
    // Stock Fable II auto-hides the health bar when at full health and idle; show when damaged or recently changed.
    if (PlayerHealthOrdinal >= 0 && Inputs.bShowHealthBar)
    {
        const float AnchorX = (-0.5f * CanvasW) + 69.0f;
        const float AnchorY = (0.5f * CanvasH) - 65.0f;
        const FBgfMat2D HealthRoot = FBgfMat2D::FromNode(AnchorX, AnchorY, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f);
        if (EmitSubtree(PlayerHealthOrdinal, HealthRoot, true, ESubtreeMode::Generic, 0.0f) > 0)
        {
            OutReport.bDrewHealth = true;
        }
    }

    // 2. Original ExpressionMeter widget from hud.bgf (curved track + clipped sweet-spot fill + live HeroPip)
    if (Inputs.bExpressionMeterUp && ExpressionMeterOrdinal >= 0)
    {
        const FNode& EM = Nodes[ExpressionMeterOrdinal];
        const FBgfMat2D ExprRoot = FBgfMat2D::FromNode(EM.PosX, EM.PosY, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f);
        if (EmitSubtree(ExpressionMeterOrdinal, ExprRoot, true, ESubtreeMode::ExpressionMeter, -10.0f) > 0)
        {
            OutReport.bDrewExpressionMeter = true;
        }
    }

    // 3. Original TopBox widget from hud.bgf + authentic Fable II .bft bitmap font text & inline icons
    if (Inputs.bTopBoxPresent && Fonts && Fonts->IsLoaded() &&
        (!Inputs.TopBoxTitleRaw.IsEmpty() || !Inputs.TopBoxBodyRaw.IsEmpty()))
    {
        FString BodyWithPrompts = Inputs.TopBoxBodyRaw;
        if (Inputs.bTopBoxShowA || Inputs.bTopBoxShowY)
        {
            FString Prompts;
            if (Inputs.bTopBoxShowA) Prompts += Inputs.bTopBoxHoldA ? TEXT("Hold <a_img>") : TEXT("<a_img>");
            if (Inputs.bTopBoxShowY)
            {
                if (!Prompts.IsEmpty()) Prompts += TEXT("   ");
                Prompts += Inputs.bTopBoxHoldY ? TEXT("Hold <y_img>") : TEXT("<y_img>");
            }
            if (!BodyWithPrompts.IsEmpty()) BodyWithPrompts += TEXT("\n");
            BodyWithPrompts += Prompts;
        }
        if (!FAlbionInputBindings::IsGamepadActive())
        {
            BodyWithPrompts.ReplaceInline(TEXT("<a_img>"), TEXT("[Tab]"), ESearchCase::IgnoreCase);
            BodyWithPrompts.ReplaceInline(TEXT("<y_img>"), TEXT("[E]"), ESearchCase::IgnoreCase);
        }

        const float MaxWrapW = FMath::Min(CanvasW * 0.72f, 920.0f);
        float TitleW = 0.0f, TitleH = 0.0f;
        int32 TitleLines = 0;
        if (!Inputs.TopBoxTitleRaw.IsEmpty())
        {
            FAlbionBgfTextParams TP;
            TP.Text = Inputs.TopBoxTitleRaw;
            TP.PointSize = 22;
            TP.WrapMode = 1;
            TP.BoxWidth = MaxWrapW;
            Fonts->MeasureText(TP, TitleW, TitleH, TitleLines);
        }

        float BodyW = 0.0f, BodyH = 0.0f;
        int32 BodyLines = 0;
        if (!BodyWithPrompts.IsEmpty())
        {
            FAlbionBgfTextParams BP;
            BP.Text = BodyWithPrompts;
            BP.PointSize = 18;
            BP.WrapMode = 1;
            BP.BoxWidth = MaxWrapW;
            Fonts->MeasureText(BP, BodyW, BodyH, BodyLines);
        }

        const float ContentW = FMath::Max(TitleW, BodyW);
        const float ContentH = TitleH + ((TitleH > 0.0f && BodyH > 0.0f) ? 6.0f : 0.0f) + BodyH;
        const float BoxW = FMath::Clamp(ContentW + 64.0f, 360.0f, CanvasW * 0.84f);
        const float BoxH = FMath::Clamp(ContentH + 26.0f, 44.0f, 220.0f);
        const float CenterY = (0.5f * CanvasH) - 44.0f - (BoxH * 0.5f);

        // Use the original hud.bgf TopBox Bar quad texture (hud.tex dark blur slab) — zero recreated art!
        UTexture2D* TopBoxTex = nullptr;
        FVector2f TopBoxUVs[4] = {
            FVector2f(0.0f, 0.0f), FVector2f(0.0f, 1.0f), FVector2f(1.0f, 1.0f), FVector2f(1.0f, 0.0f)
        };
        FLinearColor SlabCol(0.04f, 0.035f, 0.03f, 0.80f);
        if (TopBoxOrdinal >= 0)
        {
            TArray<int32> Stack;
            Stack.Add(TopBoxOrdinal);
            while (Stack.Num() > 0 && !TopBoxTex)
            {
                const int32 Cur = Stack.Pop(EAllowShrinking::No);
                const FNode& CN = Nodes[Cur];
                if (CN.Quad.bHasQuad && !CN.Quad.TexturePath.IsEmpty() &&
                    (CN.Name.Equals(TEXT("Bar"), ESearchCase::IgnoreCase) || CN.Quad.TexturePath.Contains(TEXT("hud"), ESearchCase::IgnoreCase)))
                {
                    if (UTexture2D* T = ResolveTextureFn(CN.Quad.TexturePath))
                    {
                        TopBoxTex = T;
                        const float TW = FMath::Max(1.0f, static_cast<float>(T->GetSizeX()));
                        const float TH = FMath::Max(1.0f, static_cast<float>(T->GetSizeY()));
                        const float U0 = CN.Quad.UMin + 0.5f / TW;
                        const float U1 = CN.Quad.UMax - 0.5f / TW;
                        const float V0 = CN.Quad.VMin + 0.5f / TH;
                        const float V1 = CN.Quad.VMax - 0.5f / TH;
                        TopBoxUVs[0] = FVector2f(U0, V0);
                        TopBoxUVs[1] = FVector2f(U0, V1);
                        TopBoxUVs[2] = FVector2f(U1, V1);
                        TopBoxUVs[3] = FVector2f(U1, V0);
                        const float TA = FMath::Clamp(CN.Quad.TintAmount, 0.0f, 1.0f);
                        SlabCol = FLinearColor(
                            1.0f - (1.0f - CN.Quad.R) * TA,
                            1.0f - (1.0f - CN.Quad.G) * TA,
                            1.0f - (1.0f - CN.Quad.B) * TA,
                            0.78f);
                    }
                }
                for (int32 Ch : CN.Children) Stack.Add(Ch);
            }
        }

        if (TopBoxTex)
        {
            const FVector2f BoxCorners[4] = {
                FVector2f(-BoxW * 0.5f, CenterY + BoxH * 0.5f),
                FVector2f(-BoxW * 0.5f, CenterY - BoxH * 0.5f),
                FVector2f(+BoxW * 0.5f, CenterY - BoxH * 0.5f),
                FVector2f(+BoxW * 0.5f, CenterY + BoxH * 0.5f)
            };
            EmitClippedQuad(TopBoxTex, BoxCorners, TopBoxUVs, SlabCol, -18.0f, 200000,
                CanvasW, CanvasH, false, FVector4f::Zero(), OutQuads);
            // Subtle warm parchment-gold trim lines at top & bottom of the TopBox slab
            const float TrimW = BoxW * 0.44f;
            const FVector2f TopLine[4] = {
                FVector2f(-TrimW, CenterY + BoxH * 0.5f), FVector2f(-TrimW, CenterY + BoxH * 0.5f - 1.5f),
                FVector2f(+TrimW, CenterY + BoxH * 0.5f - 1.5f), FVector2f(+TrimW, CenterY + BoxH * 0.5f)
            };
            const FVector2f BotLine[4] = {
                FVector2f(-TrimW, CenterY - BoxH * 0.5f + 1.5f), FVector2f(-TrimW, CenterY - BoxH * 0.5f),
                FVector2f(+TrimW, CenterY - BoxH * 0.5f), FVector2f(+TrimW, CenterY - BoxH * 0.5f + 1.5f)
            };
            const FLinearColor TrimCol(0.76f, 0.64f, 0.36f, 0.52f);
            EmitSolidQuad(TopLine, TrimCol, -18.2f, 200001, CanvasW, CanvasH, false, FVector4f::Zero(), OutQuads);
            EmitSolidQuad(BotLine, TrimCol, -18.2f, 200002, CanvasW, CanvasH, false, FVector4f::Zero(), OutQuads);
        }

        float CurTopY = CenterY + (ContentH * 0.5f);
        const int32 BeforeTopText = OutQuads.Num();
        if (!Inputs.TopBoxTitleRaw.IsEmpty())
        {
            FAlbionBgfTextParams TP;
            TP.Text = Inputs.TopBoxTitleRaw;
            TP.PointSize = 22;
            TP.HorzAlign = 1;
            TP.VertAlign = 0; // Top edge at CurTopY
            TP.WrapMode = 1;
            TP.BoxWidth = MaxWrapW;
            TP.Color = FLinearColor(0.97f, 0.85f, 0.48f, 1.0f);
            TP.Opacity01 = 1.0f;
            TP.SortZ = -19.0f;
            TP.DocOrder = 2001;
            TP.bDropShadow = true;
            const float M6[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, CurTopY };
            Fonts->EmitTextQuads(TP, M6, CanvasW, CanvasH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
            CurTopY -= (TitleH + 6.0f);
        }
        if (!BodyWithPrompts.IsEmpty())
        {
            FAlbionBgfTextParams BP;
            BP.Text = BodyWithPrompts;
            BP.PointSize = 18;
            BP.HorzAlign = 1;
            BP.VertAlign = 0;
            BP.WrapMode = 1;
            BP.BoxWidth = MaxWrapW;
            BP.Color = FLinearColor(0.96f, 0.93f, 0.86f, 1.0f);
            BP.Opacity01 = 1.0f;
            BP.SortZ = -19.5f;
            BP.DocOrder = 2002;
            BP.bDropShadow = true;
            const float M6[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, CurTopY };
            Fonts->EmitTextQuads(BP, M6, CanvasW, CanvasH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
        }
        const int32 EmittedTopText = OutQuads.Num() - BeforeTopText;
        OutReport.TextQuads += EmittedTopText;
        OutReport.bDrewTopBox = (EmittedTopText > 0);
    }

    // 4. Original Expression Wheel (wheelmenu) when QuickWheel is open
    if (Inputs.bWheelOpen && WheelMenuOrdinal >= 0)
    {
        const FNode& WM = Nodes[WheelMenuOrdinal];
        const FBgfMat2D WheelRoot = FBgfMat2D::FromNode(WM.PosX, WM.PosY, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f);
        if (EmitSubtree(WheelMenuOrdinal, WheelRoot, true, ESubtreeMode::WheelMenu, -25.0f) > 0)
        {
            OutReport.bDrewWheel = true;
        }
    }

    // 4b. Original Quick Spell Wheel (SpellAssigning in hud.bgf) when Ctrl/RT is held
    if (Inputs.SpellAssign.bActive && SpellAssigningOrdinal >= 0)
    {
        const FNode& SA = Nodes[SpellAssigningOrdinal];
        const float ScaleX = (FMath::Abs(SA.RawScaleX) > 0.1f) ? SA.RawScaleX : 0.8f;
        const float ScaleY = (FMath::Abs(SA.RawScaleY) > 0.1f) ? SA.RawScaleY : 0.8f;
        const float AnchorX = (FMath::Abs(SA.RawPosX) > 10.0f && FMath::Abs(SA.RawPosX) < CanvasW * 0.45f)
            ? SA.RawPosX : (CanvasW * 0.24f);
        const float AnchorY = (FMath::Abs(SA.RawPosY) < CanvasH * 0.35f) ? SA.RawPosY : 10.0f;
        const float M6[6] = { ScaleX, 0.0f, AnchorX, 0.0f, ScaleY, AnchorY };
        if (EmitSpellAssignWidget(SpellAssigningOrdinal, M6, -26.0f, CanvasW, CanvasH,
                Inputs.SpellAssign, Fonts, ResolveTextureFn, OutQuads, OutReport.TextQuads) > 0)
        {
            OutReport.bDrewSpellAssign = true;
        }
    }

    // 5. Original TargetedQuery citizen readout when targeting an NPC
    if (Inputs.bTargetedQueryPresent && TargetedQueryOrdinal >= 0)
    {
        const float AnchorY = (0.5f * CanvasH) - 110.0f;
        const FBgfMat2D TQRoot = FBgfMat2D::FromNode(0.0f, AnchorY, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f);
        if (EmitSubtree(TargetedQueryOrdinal, TQRoot, true, ESubtreeMode::TargetedQuery, -15.0f) > 0)
        {
            OutReport.bDrewTargetedQuery = true;
        }
    }

    // 6. Native hud.bgf FillWorldIcon (HoldMeter ring + PC keycap + .bft title; Engine_HudWorldIcons.cs:596-649)
    if (Inputs.bHoldPromptActive && WorldIconRootOrds[16] >= 0 && Fonts && Fonts->IsLoaded())
    {
        const float HX = (Inputs.HoldPromptNormX - 0.5f) * CanvasW;
        const float HY = (0.5f - Inputs.HoldPromptNormY) * CanvasH;
        const FBgfMat2D RingRoot = FBgfMat2D::FromNode(HX, HY + 18.0f, 0.0f, 0.85f, 0.85f, 0.0f, 0.0f);
        const int32 HoldRoot = WorldIconRootOrds[16];
        const int32 MeterChild = FindDescendantByName(HoldRoot, TEXT("HoldMeter"));
        const int32 WidgetOrd = (MeterChild >= 0) ? MeterChild : HoldRoot;
        EmitSubtree(WidgetOrd, RingRoot, true, ESubtreeMode::Generic, -22.0f);

        const FString HoldKey = TEXT("[Tab]");
        if (!FAlbionInputBindings::IsGamepadActive())
        {
            Fonts->EmitKeycapBadge(HoldKey, HX, HY + 18.0f, 15, 1.0f, -24.0f, 2300, CanvasW, CanvasH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
        }
        const FString CleanTitle = Inputs.HoldPromptTitleRaw.TrimStartAndEnd();
        const FString FullTitle = CleanTitle.IsEmpty()
            ? FString::Printf(TEXT("Hold %s"), *HoldKey)
            : FString::Printf(TEXT("Hold  %s"), *CleanTitle);
        FAlbionBgfTextParams HTP;
        HTP.Text = FullTitle;
        HTP.PointSize = 18;
        HTP.HorzAlign = 1;
        HTP.VertAlign = 1;
        HTP.Color = FLinearColor(1.0f, 0.92f, 0.52f, 1.0f);
        HTP.Opacity01 = 1.0f;
        HTP.SortZ = -24.5f;
        HTP.DocOrder = 2310;
        HTP.bDropShadow = true;
        const float M6[6] = { 1.0f, 0.0f, HX, 0.0f, 1.0f, HY - 14.0f };
        const int32 BeforeHT = OutQuads.Num();
        Fonts->EmitTextQuads(HTP, M6, CanvasW, CanvasH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
        OutReport.TextQuads += (OutQuads.Num() - BeforeHT);
    }

    // 7. Additional stock hud.bgf widgets when guest runtime state activates them:
    //    D-Pad quick slots (dpad), ExperienceAmounts, SpellCharging, LookAt, and Subtitles.
    if (HudTold)
    {
        auto IsToldNodeLit = [&](int32 Ord) -> bool
        {
            if (Ord < 0) return false;
            if (const bool* Act = HudTold->ActiveByOrdinal.Find(Ord))
            {
                return *Act;
            }
            if (const FAlbionBgfToldStore::FToldSlide* Sl = HudTold->SlidesByOrdinal.Find(Ord))
            {
                return Sl->Slide >= 2;
            }
            return false;
        };
        if (DpadOrdinal >= 0)
        {
            static const uint32 DpadHashes[4] = {
                FAlbionModHost::Fnv1Exact(TEXT("DPadUp")),
                FAlbionModHost::Fnv1Exact(TEXT("DPadDown")),
                FAlbionModHost::Fnv1Exact(TEXT("DPadLeft")),
                FAlbionModHost::Fnv1Exact(TEXT("DPadRight"))
            };
            bool bAnyDpad = IsToldNodeLit(DpadOrdinal);
            for (int32 di = 0; di < 4 && !bAnyDpad; ++di)
            {
                if (const int32* S = Inputs.RegistrySlides.Find(DpadHashes[di]))
                {
                    if (*S >= 2) bAnyDpad = true;
                }
            }
            if (bAnyDpad)
            {
                const float DX = (-0.5f * CanvasW) + 128.0f;
                const float DY = (-0.5f * CanvasH) + 112.0f;
                EmitSubtree(DpadOrdinal, FBgfMat2D::FromNode(DX, DY, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f), false, ESubtreeMode::Generic, -8.0f);
            }
        }
        if (ExperienceAmountsOrdinal >= 0 && IsToldNodeLit(ExperienceAmountsOrdinal))
        {
            const float EX = (-0.5f * CanvasW) + 115.0f;
            const float EY = (0.5f * CanvasH) - 130.0f - (Inputs.bTopBoxPresent ? 90.0f : 0.0f);
            EmitSubtree(ExperienceAmountsOrdinal, FBgfMat2D::FromNode(EX, EY, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f), false, ESubtreeMode::Generic, -9.0f);
        }
        if (SpellChargingOrdinal >= 0)
        {
            const FNode& Charge = Nodes[SpellChargingOrdinal];
            const int32 Fader = Inputs.RegistrySlides.FindRef(FAlbionModHost::Fnv1Exact(TEXT("PlayerSpellCharger")));
            if (Fader >= 2 || IsToldNodeLit(SpellChargingOrdinal))
            {
                // Match the original widescreen HUD inset observed in the Xbox
                // 360 combat screenshot, in the 720-unit canvas coordinate system.
                constexpr float SpellMeterInset = 152.0f;
                const float X = SpellMeterInset - CanvasW * 0.5f;
                EmitSubtree(SpellChargingOrdinal, FBgfMat2D::FromNode(X, Charge.RawPosY, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f),
                    false, ESubtreeMode::SpellCharge, -9.5f);
            }
        }
        if (LookAtOrdinal >= 0 && IsToldNodeLit(LookAtOrdinal))
        {
            const float LX = (0.5f * CanvasW) - 140.0f;
            const float LY = (-0.5f * CanvasH) + 110.0f;
            EmitSubtree(LookAtOrdinal, FBgfMat2D::FromNode(LX, LY, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f), false, ESubtreeMode::Generic, -11.0f);
        }
        if (Inputs.bSubtitlesEnabled && SubtitlesOrdinal >= 0 && Fonts && Fonts->IsLoaded())
        {
            const int32 SubTxtOrd = FindDescendantByName(SubtitlesOrdinal, TEXT("Text"));
            FString SubText;
            if (SubTxtOrd >= 0)
            {
                if (const FString* TT = HudTold->TextsByOrdinal.Find(SubTxtOrd))
                {
                    SubText = *TT;
                }
                if (SubText.IsEmpty() && !Nodes[SubTxtOrd].TextName.IsEmpty())
                {
                    if (const FString* GT = Inputs.GuestHudTexts.Find(FAlbionModHost::Fnv1Exact(Nodes[SubTxtOrd].TextName)))
                    {
                        SubText = *GT;
                    }
                }
            }
            if (!SubText.IsEmpty() && !SubText.Equals(TEXT("Text"), ESearchCase::CaseSensitive))
            {
                FAlbionBgfTextParams SP;
                SP.Text = SubText;
                SP.PointSize = 18;
                SP.HorzAlign = 1;
                SP.VertAlign = 2;
                SP.WrapMode = 1;
                SP.BoxWidth = FMath::Min(CanvasW * 0.72f, 880.0f);
                SP.Color = FLinearColor(0.97f, 0.95f, 0.90f, 1.0f);
                SP.Opacity01 = 1.0f;
                SP.SortZ = -21.0f;
                SP.DocOrder = 2400;
                SP.bDropShadow = true;
                const float M6[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, (-0.5f * CanvasH) + 46.0f };
                const int32 BeforeST = OutQuads.Num();
                Fonts->EmitTextQuads(SP, M6, CanvasW, CanvasH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
                OutReport.TextQuads += (OutQuads.Num() - BeforeST);
            }
        }
    }

    OutQuads.Sort([](const FAlbionBgfDrawQuad& A, const FAlbionBgfDrawQuad& B)
    {
        if (!FMath::IsNearlyEqual(A.SortZ, B.SortZ, 0.05f))
        {
            return A.SortZ > B.SortZ;
        }
        return A.DocOrder < B.DocOrder;
    });
}

void FAlbionBgfPresentation::EvaluatePresentation(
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
    int32* OutTextQuads,
    int32* OutToldApplied,
    const FAlbionBgfScreenOverrides* Overrides,
    TArray<FAlbionBgfHitRect>* OutHitRects,
    FAlbionBgfScrollBounds* OutScrollBounds) const
{
    const bool bAppend = Overrides && Overrides->bAppendToOutQuads;
    const float LayerZBias = Overrides ? Overrides->LayerZBias : 0.0f;
    if (!bAppend)
    {
        OutQuads.Reset();
        if (OutHitRects) OutHitRects->Reset();
    }
    if (OutTextQuads) *OutTextQuads = 0;
    if (OutToldApplied) *OutToldApplied = 0;
    if (OutScrollBounds) *OutScrollBounds = {};
    if (!bLoaded || Nodes.Num() == 0) return;

    const float SafeAspect = (FMath::IsFinite(ViewportAspect) && ViewportAspect > 0.25f) ? ViewportAspect : (16.0f / 9.0f);
    const bool bIsWidescreen = (SafeAspect >= 1.55f);
    // Match Engine_UiSceneBuilder.cs:1343 (visible half-width = 633 at 16:9 -> 1266x712 virtual canvas)
    // so 16:9 widescreen leather book covers and full-bleed backdrops meet the viewport edges flush with zero edge leak!
    const float RawCanvasH = (CanvasHeight > 0) ? static_cast<float>(CanvasHeight) : 720.0f;
    const float BaseH = (bIsWidescreen && FMath::IsNearlyEqual(RawCanvasH, 720.0f, 1.0f)) ? 712.0f : RawCanvasH;
    const float BaseW = BaseH * SafeAspect;
    const float UltrawideShift = FMath::Max(0.0f, (BaseW - 1266.0f) * 0.5f);
    const float GroundWiden43 = FMath::Max(1.0f, BaseW / 960.0f);

    const uint32 IdPosX = AttributeId("position.x");
    const uint32 IdPosY = AttributeId("position.y");
    const uint32 IdPosZ = AttributeId("position.z");
    const uint32 IdRotZ = AttributeId("rotation.z");
    const uint32 IdScaleX = AttributeId("scale.x");
    const uint32 IdScaleY = AttributeId("scale.y");
    const uint32 IdOpacity = AttributeId("opacity");

    const FAlbionBgfToldStore::FPresentationState* Told = nullptr;
    if (ToldStore && PresentationAddr != 0u)
    {
        Told = ToldStore->FindState(PresentationAddr);
    }

    // Resolve host trailing-path overrides to element ordinals once per evaluation
    TMap<int32, FString> HostTextsByOrd;
    TMap<int32, bool> HostActiveByOrd;
    TMap<int32, int32> HostSlidesByOrd;
    TMap<int32, FVector3f> HostPosByOrd;
    TMap<int32, float> HostOpacityByOrd;
    TMap<int32, FString> HostTexByOrd;
    TMap<int32, int32> OptHitRowByOrd;
    TSet<int32> PreviewAnchorOrds;
    TSet<int32> WideLeftOrds;
    TSet<int32> WideRightOrds;
    TSet<int32> WideGroundOrds;
    if (Overrides)
    {
        auto ResolveKeyOrds = [&](const FString& Key, TArray<int32>& OutMatches)
        {
            OutMatches.Reset();
            if (Key.StartsWith(TEXT("#")))
            {
                const int32 Ord = FCString::Atoi(*Key.Mid(1));
                if (Nodes.IsValidIndex(Ord))
                {
                    OutMatches.Add(Ord);
                }
                return;
            }
            FindNodesMatchingSuffix(Key, OutMatches);
        };

        // Pre-populate registry slide bindings (SlideToggleName / SlideSetName / SlideFaderName / SlideFader2Name)
        // before explicit HostSlides so explicit host overrides still win if both are set.
        if (Overrides->RegistrySlides.Num() > 0)
        {
            for (int32 i = 0; i < Nodes.Num(); ++i)
            {
                const FNode& N = Nodes[i];
                const FString* BindName = nullptr;
                if (!N.SlideToggleName.IsEmpty())      BindName = &N.SlideToggleName;
                else if (!N.SlideSetName.IsEmpty())    BindName = &N.SlideSetName;
                else if (!N.SlideFaderName.IsEmpty())  BindName = &N.SlideFaderName;
                else if (!N.SlideFader2Name.IsEmpty()) BindName = &N.SlideFader2Name;
                if (BindName)
                {
                    const uint32 H = FAlbionModHost::Fnv1Exact(*BindName);
                    if (const int32* RegSlide = Overrides->RegistrySlides.Find(H))
                    {
                        if (*RegSlide > 0)
                        {
                            HostSlidesByOrd.Add(i, *RegSlide);
                        }
                    }
                }
            }
        }

        TArray<int32> Matches;
        for (const TPair<FString, FString>& KV : Overrides->HostTexts)
        {
            ResolveKeyOrds(KV.Key, Matches);
            for (int32 O : Matches) HostTextsByOrd.Add(O, KV.Value);
        }
        for (const TPair<FString, bool>& KV : Overrides->HostActive)
        {
            ResolveKeyOrds(KV.Key, Matches);
            for (int32 O : Matches) HostActiveByOrd.Add(O, KV.Value);
        }
        for (const TPair<FString, int32>& KV : Overrides->HostSlides)
        {
            ResolveKeyOrds(KV.Key, Matches);
            for (int32 O : Matches) HostSlidesByOrd.Add(O, KV.Value);
        }
        for (const TPair<FString, FVector3f>& KV : Overrides->HostPositions)
        {
            ResolveKeyOrds(KV.Key, Matches);
            for (int32 O : Matches) HostPosByOrd.Add(O, KV.Value);
        }
        for (const TPair<FString, float>& KV : Overrides->HostOpacities)
        {
            ResolveKeyOrds(KV.Key, Matches);
            for (int32 O : Matches) HostOpacityByOrd.Add(O, KV.Value);
        }
        for (const TPair<FString, FString>& KV : Overrides->HostTextures)
        {
            ResolveKeyOrds(KV.Key, Matches);
            for (int32 O : Matches) HostTexByOrd.Add(O, KV.Value);
        }
        if (Overrides->InteractiveOptionsPageIdx >= 0)
        {
            for (int32 r = 0; r < Overrides->InteractiveOptionsRowPaths.Num(); ++r)
            {
                FindNodesMatchingSuffix(Overrides->InteractiveOptionsRowPaths[r], Matches);
                for (int32 O : Matches) OptHitRowByOrd.Add(O, r);
            }
        }
        if (Overrides->PreviewMaterial != nullptr && !Overrides->PreviewAnchorSuffix.IsEmpty())
        {
            FindNodesMatchingSuffix(Overrides->PreviewAnchorSuffix, Matches);
            for (int32 O : Matches) PreviewAnchorOrds.Add(O);
        }
        for (const FString& S : Overrides->WideLeftSuffixes)
        {
            FindNodesMatchingSuffix(S, Matches);
            for (int32 O : Matches) WideLeftOrds.Add(O);
        }
        for (const FString& S : Overrides->WideRightSuffixes)
        {
            FindNodesMatchingSuffix(S, Matches);
            for (int32 O : Matches) WideRightOrds.Add(O);
        }
        for (const FString& S : Overrides->WideGroundSuffixes)
        {
            FindNodesMatchingSuffix(S, Matches);
            for (int32 O : Matches) WideGroundOrds.Add(O);
        }
    }

    // Start from file preview baseline (or clean rest-state baseline when bApplyRestState is set)
    const bool bUseRestState = (Overrides && Overrides->bApplyRestState);
    TArray<bool> LiveActive;
    LiveActive.SetNum(Nodes.Num());
    TArray<TMap<uint32, FAttribute>> LiveOverrides;
    LiveOverrides.SetNum(Nodes.Num());
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        LiveActive[i] = bUseRestState ? ((Nodes[i].Flags & 1u) != 0u) : Nodes[i].bVisible;
    }

    int32 ToldCount = 0;
    auto ApplySlideAtTime = [&](const FSlide& S, float SlideTimeMs, bool bUseTrackEnd)
    {
        for (const FSlideEntry& E : S.Entries)
        {
            if (!Nodes.IsValidIndex(E.ElementOrdinal)) continue;
            LiveActive[E.ElementOrdinal] = E.bActive;
            for (const FAttribute& Cmd : E.Commands)
            {
                LiveOverrides[E.ElementOrdinal].Add(Cmd.Id, Cmd);
            }
            for (int32 AnimIdx : E.ActivatedAnimations)
            {
                if (!Animations.IsValidIndex(AnimIdx)) continue;
                const FAnimation& Tr = Animations[AnimIdx];
                if (Tr.Keys.Num() == 0 || !Nodes.IsValidIndex(Tr.ElementOrdinal)) continue;
                FAttribute ValAttr;
                ValAttr.Id = Tr.AttributeId;
                ValAttr.Type = 3;
                // Engine_BgfDocument.cs:909-923: resting pose of a slide is always the track's LAST key
                const float V = bUseTrackEnd ? Tr.Keys.Last().Value : EvalAnimationAt(Tr, SlideTimeMs);
                FMemory::Memcpy(&ValAttr.RawValue, &V, sizeof(float));
                LiveOverrides[Tr.ElementOrdinal].Add(Tr.AttributeId, ValAttr);
            }
        }
    };

    // Apply Engine_UiRestState settled book slides first when requested (parents-first, PlayIntro -> On)
    if (bUseRestState)
    {
        TArray<int32> RestSlides;
        ComputeRestSlides(HostSlidesByOrd, HostActiveByOrd, RestSlides);
        for (int32 Owner = 0; Owner < Nodes.Num(); ++Owner)
        {
            if (const int32* MasterIdx = MasterSlideByOwner.Find(Owner))
            {
                ApplySlideAtTime(Slides[*MasterIdx], 0.0f, true);
            }
            const int32 Chosen = RestSlides[Owner];
            if (Chosen > 0)
            {
                if (const TArray<int32>* Owned = NonMasterSlidesByOwner.Find(Owner))
                {
                    const int32 Clamped = FMath::Clamp(Chosen, 1, Owned->Num());
                    const FSlide& S = Slides[(*Owned)[Clamped - 1]];
                    ApplySlideAtTime(S, 0.0f, true);
                }
            }
        }
    }
    else if (FallbackSceneSlide > 0 && (!Told || !Told->SlidesByOrdinal.Contains(0)))
    {
        if (const int32* MasterIdx = MasterSlideByOwner.Find(0))
        {
            ApplySlideAtTime(Slides[*MasterIdx], 0.0f, true);
        }
        if (const TArray<int32>* Owned = NonMasterSlidesByOwner.Find(0))
        {
            const int32 Clamped = FMath::Clamp(FallbackSceneSlide, 1, Owned->Num());
            const FSlide& S = Slides[(*Owned)[Clamped - 1]];
            ApplySlideAtTime(S, 0.0f, true);
        }
    }

    // Apply live Told slide/active entries ONLY for non-rest-state presentations
    // (Engine_UiOwnedBook.cs SetRest(): restFromFile books stand on rest slides + host channels + Told textures/texts only)
    if (Told && !bUseRestState)
    {
        for (const TPair<int32, FAlbionBgfToldStore::FToldSlide>& KV : Told->SlidesByOrdinal)
        {
            const int32 Owner = KV.Key;
            if (HostSlidesByOrd.Contains(Owner)) continue;
            const FAlbionBgfToldStore::FToldSlide& TS = KV.Value;
            if (TS.Slide <= 0) continue;
            if (const int32* MasterIdx = MasterSlideByOwner.Find(Owner))
            {
                ApplySlideAtTime(Slides[*MasterIdx], 0.0f, true);
            }
            if (const TArray<int32>* Owned = NonMasterSlidesByOwner.Find(Owner))
            {
                const int32 Clamped = FMath::Clamp(TS.Slide, 1, Owned->Num());
                const FSlide& S = Slides[(*Owned)[Clamped - 1]];
                const int32 Dur = FMath::Max(0, S.EndTime - S.StartTime);
                const bool bPaused = TS.bHasPaused ? TS.bPaused : ((S.Flags & 4u) != 0u);
                const double ElapsedMs = bPaused ? 0.0 : FMath::Max(0.0, (NowSeconds - TS.EnteredAtSec) * 1000.0);
                const float SlideT = ComputeSlideClockMs(ElapsedMs, Dur, S.Flags);
                ApplySlideAtTime(S, SlideT, Dur <= 0);
                ++ToldCount;
            }
        }
        for (const TPair<int32, bool>& KV : Told->ActiveByOrdinal)
        {
            if (HostActiveByOrd.Contains(KV.Key)) continue;
            if (LiveActive.IsValidIndex(KV.Key))
            {
                LiveActive[KV.Key] = KV.Value;
                ++ToldCount;
            }
        }
    }

    // Re-apply explicit HostSlides and HostActive last so host-owned pages/widgets are authoritative
    for (const TPair<int32, int32>& KV : HostSlidesByOrd)
    {
        const int32 Owner = KV.Key;
        const int32 SlideNum = KV.Value;
        if (const int32* MasterIdx = MasterSlideByOwner.Find(Owner))
        {
            ApplySlideAtTime(Slides[*MasterIdx], 0.0f, true);
        }
        if (SlideNum > 0)
        {
            if (const TArray<int32>* Owned = NonMasterSlidesByOwner.Find(Owner))
            {
                const int32 Clamped = FMath::Clamp(SlideNum, 1, Owned->Num());
                const FSlide& S = Slides[(*Owned)[Clamped - 1]];
                ApplySlideAtTime(S, 0.0f, true);
            }
        }
    }
    for (const TPair<int32, bool>& KV : HostActiveByOrd)
    {
        if (LiveActive.IsValidIndex(KV.Key))
        {
            LiveActive[KV.Key] = KV.Value;
        }
    }

    // Build widescreen override lookup by ParentOrdinal
    TMap<int32, FWidescreenOverride> WideMap;
    if (bIsWidescreen && (!Overrides || Overrides->bApplyWidescreen))
    {
        for (const FWidescreenOverride& W : WidescreenOverrides)
        {
            WideMap.Add(W.ParentOrdinal, W);
        }
    }

    const bool bIsTitleScreen = SourceBgfPath.Contains(TEXT("frontendstartupscreen"), ESearchCase::IgnoreCase);
    const bool bIsScrollBg = SourceBgfPath.Contains(TEXT("scrollingbackground"), ESearchCase::IgnoreCase);
    const double TitleElapsed = (Told && Told->FirstSeenSec > 0.0) ? FMath::Max(0.0, NowSeconds - Told->FirstSeenSec) : 1.0;

    // Shared display-text resolver for FlowMeasured layout, unpaired legend icon suppression, and Pass 2 emission
    auto ResolveNodeDisplayText = [&](int32 Ord, bool& OutUsedTold) -> FString
    {
        OutUsedTold = false;
        if (!Nodes.IsValidIndex(Ord) || !Nodes[Ord].Text.bHasText) return FString();
        const FNode& N = Nodes[Ord];
        FString DisplayText;
        bool bHostOverrodeText = false;
        if (const FString* HT = HostTextsByOrd.Find(Ord))
        {
            DisplayText = *HT;
            bHostOverrodeText = true;
        }
        if (!bHostOverrodeText && Overrides && !N.TextName.IsEmpty() && Overrides->RegistryTexts.Num() > 0)
        {
            const uint32 TxtKey = FAlbionModHost::Fnv1Exact(N.TextName);
            if (const FString* RT = Overrides->RegistryTexts.Find(TxtKey))
            {
                DisplayText = *RT;
                bHostOverrodeText = true;
            }
        }
        if (!bHostOverrodeText && Told)
        {
            if (const FString* TT = Told->TextsByOrdinal.Find(Ord))
            {
                DisplayText = *TT;
                OutUsedTold = true;
            }
        }
        if (!bHostOverrodeText && DisplayText.IsEmpty() && !N.Text.bIsEmptySentinel && !N.Text.TagOrLiteral.IsEmpty())
        {
            DisplayText = ResolveTextFn(N.Text.TagOrLiteral);
            if ((DisplayText.Equals(N.Text.TagOrLiteral, ESearchCase::IgnoreCase) &&
                (DisplayText.Contains(TEXT("_EXAMPLE_"), ESearchCase::IgnoreCase) ||
                 DisplayText.Equals(TEXT("DEFAULT_TEXT_ID"), ESearchCase::IgnoreCase) ||
                 DisplayText.Equals(TEXT("Text"), ESearchCase::CaseSensitive) ||
                 DisplayText.Equals(TEXT("NO_DATA"), ESearchCase::CaseSensitive) ||
                 (DisplayText.Equals(TEXT("Effect"), ESearchCase::CaseSensitive) && N.Name.StartsWith(TEXT("Effect"), ESearchCase::CaseSensitive)) ||
                 DisplayText.StartsWith(TEXT("GUI_"), ESearchCase::CaseSensitive) ||
                 DisplayText.StartsWith(TEXT("TEXT_"), ESearchCase::CaseSensitive))))
            {
                DisplayText.Reset();
            }
            if (Overrides && Overrides->bBlankAuthoredStatsText && N.Name.Equals(TEXT("Stats"), ESearchCase::CaseSensitive))
            {
                DisplayText.Reset();
            }
        }
        return DisplayText;
    };

    // Hide unpaired legend icons (e.g. pausemainmenu.bgf KeyImage4..13 when paired KeyName has empty text or is inactive)
    if (Overrides && Overrides->bHideUnpairedLegendIcons)
    {
        TMap<int32, bool> KeyNameHasText;
        for (int32 i = 0; i < Nodes.Num(); ++i)
        {
            if (Nodes[i].Name.StartsWith(TEXT("KeyName"), ESearchCase::IgnoreCase))
            {
                const int32 Idx = FCString::Atoi(*Nodes[i].Name.Mid(7));
                if (Idx > 0)
                {
                    bool bDummy = false;
                    const FString T = LiveActive[i] ? ResolveNodeDisplayText(i, bDummy) : FString();
                    KeyNameHasText.Add(Idx, !T.TrimStartAndEnd().IsEmpty());
                }
            }
        }
        for (int32 i = 0; i < Nodes.Num(); ++i)
        {
            if (Nodes[i].Name.StartsWith(TEXT("KeyImage"), ESearchCase::IgnoreCase))
            {
                const int32 Idx = FCString::Atoi(*Nodes[i].Name.Mid(8));
                if (Idx > 0)
                {
                    const bool* bHas = KeyNameHasText.Find(Idx);
                    if (!bHas || !(*bHas))
                    {
                        LiveActive[i] = false;
                    }
                }
            }
        }
    }

    TMap<int32, float> FlowYDeltaByOrd;

    auto EvalNodeTransform = [&](int32 Ord, float& PX, float& PY, float& PZ, float& RZ, float& SX, float& SY, float& Op)
    {
        const FNode& N = Nodes[Ord];
        if (bUseRestState)
        {
            PX = N.RawPosX; PY = N.RawPosY; PZ = N.RawPosZ;
            RZ = N.RawRotZ; SX = N.RawScaleX; SY = N.RawScaleY;
            Op = N.RawOpacity;
        }
        else
        {
            PX = N.PosX; PY = N.PosY; PZ = N.PosZ;
            RZ = N.RotZ; SX = N.ScaleX; SY = N.ScaleY;
            Op = N.Opacity;
        }

        auto ReadOv = [&](uint32 Id, float& OutVal)
        {
            if (const FAttribute* A = LiveOverrides[Ord].Find(Id))
            {
                if (A->Type == 3 && FMath::IsFinite(A->AsFloat())) OutVal = A->AsFloat();
            }
            if (Told && !bUseRestState)
            {
                if (const TMap<uint32, uint32>* Attrs = Told->AttrsByOrdinal.Find(Ord))
                {
                    if (const uint32* Raw = Attrs->Find(Id))
                    {
                        float F = 0.0f;
                        FMemory::Memcpy(&F, Raw, sizeof(float));
                        if (FMath::IsFinite(F)) OutVal = F;
                    }
                }
            }
        };
        ReadOv(IdPosX, PX);
        ReadOv(IdPosY, PY);
        ReadOv(IdPosZ, PZ);
        ReadOv(IdRotZ, RZ);
        ReadOv(IdScaleX, SX);
        ReadOv(IdScaleY, SY);
        ReadOv(IdOpacity, Op);

        // Apply WidescreenAdapter overrides after guest transforms (Engine_UiWidescreen.cs)
        if (const FWidescreenOverride* W = WideMap.Find(Ord))
        {
            if (W->bHasX) PX = W->X;
            if (W->bHasY) PY = W->Y;
            if (W->bHasScaleX) SX = W->ScaleX;
        }

        // Exact Engine_UiOwnedBook.ApplyWideSpread:
        // - WideGround (e.g. WorldMap_Spring_* tiles authored for 960x720) scales uniformly to fill 16:9+ with zero black edge void
        // - Scrolling panorama on scrollingbackground.bgf scales uniformly to cover full height/width and glides smoothly
        // - Ultrawide (>16:9) spreads WideLeft/WideRight outward cleanly
        if (bIsWidescreen)
        {
            if (WideGroundOrds.Contains(Ord))
            {
                SX *= GroundWiden43;
                SY *= GroundWiden43;
                PX *= GroundWiden43;
                PY *= GroundWiden43;
            }
            else if (bIsScrollBg && N.Name.Equals(TEXT("Scrolling"), ESearchCase::IgnoreCase))
            {
                const float ScrollScale = FMath::Max(1.04f, BaseW / FMath::Max(1.0f, static_cast<float>(CanvasWidth)));
                SX *= ScrollScale;
                SY *= ScrollScale;
                // Gentle stock FrontEnd Albion panorama drift (wraps cleanly over authored 3453-unit tile)
                const float PanOffset = FMath::Fmod(static_cast<float>(NowSeconds) * 16.0f, 960.0f);
                PX -= PanOffset * 0.25f;
            }
            else if (CanvasWidth <= 960 &&
                (N.Name.Equals(TEXT("BackgroundTint"), ESearchCase::IgnoreCase) ||
                 N.Name.StartsWith(TEXT("background_"), ESearchCase::IgnoreCase)))
            {
                const float Ratio = BaseW / FMath::Max(1.0f, static_cast<float>(CanvasWidth));
                if (Ratio > 1.05f && FMath::Abs(SX) < 12.0f)
                {
                    SX *= Ratio;
                }
            }
            if (UltrawideShift > 0.5f)
            {
                if (WideLeftOrds.Contains(Ord))  PX -= UltrawideShift;
                if (WideRightOrds.Contains(Ord)) PX += UltrawideShift;
            }
        }

        // Host position & opacity overrides win last (slider pips, meter pips, suppressed plates)
        if (const FVector3f* HP = HostPosByOrd.Find(Ord))
        {
            if (FMath::IsFinite(HP->X)) PX = HP->X;
            if (FMath::IsFinite(HP->Y)) PY = HP->Y;
            if (FMath::IsFinite(HP->Z)) PZ = HP->Z;
        }
        if (const float* FlowDY = FlowYDeltaByOrd.Find(Ord))
        {
            PY += *FlowDY;
        }
        if (const float* HO = HostOpacityByOrd.Find(Ord))
        {
            Op = *HO;
        }

        // Engine_FrontEndTitle.cs: fade out the 'White' flash plate on frontendstartupscreen.bgf over 0.6s
        if (bIsTitleScreen && N.Name.Equals(TEXT("White"), ESearchCase::IgnoreCase))
        {
            const float Alpha = FMath::Clamp(1.0f - static_cast<float>(TitleElapsed / 0.6), 0.0f, 1.0f);
            Op = Alpha * 100.0f;
        }
    };

    // Stock flow-measured layout (Engine_UiOwnedBook.cs:3484-3537, 0x826a2050..0x826a20b0):
    // hangs FlowBase / FlowMoved (e.g. MiniMap.Legend.Fixed) cleanly below FlowMeasured (CurrentObjective)
    // using the exact .bft measured text height so objective text never overlaps minimap legend rows.
    if (Overrides && !Overrides->FlowMeasuredSuffix.IsEmpty() && !Overrides->FlowBaseSuffix.IsEmpty() && Fonts && Fonts->IsLoaded())
    {
        TArray<int32> MeasMatches, BaseMatches;
        FindNodesMatchingSuffix(Overrides->FlowMeasuredSuffix, MeasMatches);
        FindNodesMatchingSuffix(Overrides->FlowBaseSuffix, BaseMatches);
        if (MeasMatches.Num() > 0 && BaseMatches.Num() > 0)
        {
            const int32 MeasOrd = MeasMatches[0];
            const int32 BaseOrd = BaseMatches[0];
            bool bDummyTold = false;
            const FString MeasText = (LiveActive[MeasOrd] ? ResolveNodeDisplayText(MeasOrd, bDummyTold) : FString()).TrimStartAndEnd();
            if (!MeasText.IsEmpty())
            {
                const FNode& MN = Nodes[MeasOrd];
                FAlbionBgfTextParams MTP;
                MTP.Text = MeasText;
                MTP.PointSize = (MN.Text.PointSize > 0) ? MN.Text.PointSize : 18;
                MTP.HorzAlign = MN.Text.HorzAlign;
                MTP.VertAlign = MN.Text.VertAlign;
                MTP.WrapMode = MN.Text.WrapMode;
                MTP.BoxWidth = MN.Text.BoxWidth;
                MTP.BoxHeight = MN.Text.BoxHeight;
                float MeasW = 0.0f, MeasH = 0.0f;
                int32 MeasLines = 0;
                Fonts->MeasureText(MTP, MeasW, MeasH, MeasLines);
                if (MeasH > 1.0f)
                {
                    float MPX, MPY, MPZ, MRZ, MSX, MSY, MOp;
                    EvalNodeTransform(MeasOrd, MPX, MPY, MPZ, MRZ, MSX, MSY, MOp);
                    const float MeasLocalBottom = (MN.Text.VertAlign == 0) ? -MeasH
                        : ((MN.Text.VertAlign == 2) ? 0.0f : (-MeasH * 0.5f));
                    const float MeasBottomInParent = MPY + MeasLocalBottom * FMath::Abs(MSY);

                    float BPX, BPY, BPZ, BRZ, BSX, BSY, BOp;
                    EvalNodeTransform(BaseOrd, BPX, BPY, BPZ, BRZ, BSX, BSY, BOp);

                    float FirstBlockTopInParent = BPY;
                    bool bFoundBlockTop = false;
                    TFunction<void(int32, float, float)> FindBlockTop = [&](int32 SubOrd, float AccY, float AccScaleY)
                    {
                        if (!Nodes.IsValidIndex(SubOrd) || !LiveActive[SubOrd]) return;
                        const FNode& SN = Nodes[SubOrd];
                        float SPX, SPY, SPZ, SRZ, SSX, SSY, SOp;
                        EvalNodeTransform(SubOrd, SPX, SPY, SPZ, SRZ, SSX, SSY, SOp);
                        const float CurY = (SubOrd == BaseOrd) ? BPY : (AccY + SPY * AccScaleY);
                        const float CurSY = (SubOrd == BaseOrd) ? FMath::Abs(BSY) : (AccScaleY * FMath::Abs(SSY));
                        if (SN.Text.bHasText)
                        {
                            bool bDT = false;
                            const FString ST = ResolveNodeDisplayText(SubOrd, bDT).TrimStartAndEnd();
                            if (!ST.IsEmpty())
                            {
                                FAlbionBgfTextParams STP;
                                STP.Text = ST;
                                STP.PointSize = (SN.Text.PointSize > 0) ? SN.Text.PointSize : 18;
                                STP.HorzAlign = SN.Text.HorzAlign;
                                STP.VertAlign = SN.Text.VertAlign;
                                STP.WrapMode = SN.Text.WrapMode;
                                STP.BoxWidth = SN.Text.BoxWidth;
                                STP.BoxHeight = SN.Text.BoxHeight;
                                float SW = 0.0f, SH = 0.0f;
                                int32 SL = 0;
                                Fonts->MeasureText(STP, SW, SH, SL);
                                const float LocalTop = (SN.Text.VertAlign == 0) ? 0.0f
                                    : ((SN.Text.VertAlign == 2) ? SH : (SH * 0.5f));
                                const float TopY = CurY + LocalTop * CurSY;
                                if (!bFoundBlockTop || TopY > FirstBlockTopInParent)
                                {
                                    FirstBlockTopInParent = TopY;
                                    bFoundBlockTop = true;
                                }
                            }
                        }
                        for (int32 Ch : SN.Children)
                        {
                            FindBlockTop(Ch, CurY, CurSY);
                        }
                    };
                    const bool bFlowBlock = Overrides->FlowMovedSuffixes.Num() == 1 &&
                        Overrides->FlowMovedSuffixes[0] == Overrides->FlowBaseSuffix;
                    if (bFlowBlock) FindBlockTop(BaseOrd, 0.0f, 1.0f);
                    constexpr float FlowPadY = 4.0f;
                    const float DesiredTopY = MeasBottomInParent - FlowPadY;
                    const float DeltaY = bFlowBlock ? DesiredTopY - FirstBlockTopInParent
                        : MPY - MeasH * FMath::Abs(MSY) - BPY;
                    static FString LastLoggedFlow;
                    const FString FlowSig = FString::Printf(TEXT("%s|%s|%.1f"), *SourceBgfPath, *MeasText.Left(40), DeltaY);
                    if (FlowSig != LastLoggedFlow)
                    {
                        LastLoggedFlow = FlowSig;
                        UE_LOG(LogAlbionHost, Display,
                            TEXT("[BgfFlow] '%s' meas='%s' (lines=%d h=%.1f y=%.1f va=%d bot=%.1f) baseY=%.1f firstTop=%.1f -> deltaY=%.1f"),
                            *SourceBgfPath, *MeasText.Left(60), MeasLines, MeasH, MPY, MN.Text.VertAlign,
                            MeasBottomInParent, BPY, FirstBlockTopInParent, DeltaY);
                    }
                    if (bFlowBlock ? DeltaY < -0.5f : FMath::Abs(DeltaY) > 0.5f)
                    {
                        for (const FString& MoveSuf : Overrides->FlowMovedSuffixes)
                        {
                            TArray<int32> MoveMatches;
                            FindNodesMatchingSuffix(MoveSuf, MoveMatches);
                            for (int32 MOrd : MoveMatches)
                            {
                                FlowYDeltaByOrd.Add(MOrd, DeltaY);
                            }
                        }
                    }
                }
            }
        }
    }

    if (Overrides && !Overrides->FlowTailAnchorSuffix.IsEmpty())
    {
        TArray<int32> Anchors;
        FindNodesMatchingSuffix(Overrides->FlowTailAnchorSuffix, Anchors);
        if (!Anchors.IsEmpty())
        {
            const int32 Anchor = Anchors[0];
            float PX, PY, PZ, RZ, SX, SY, Op;
            EvalNodeTransform(Anchor, PX, PY, PZ, RZ, SX, SY, Op);
            const float TailY = PY - (LiveActive[Anchor] ? 30.0f : 0.0f);
            for (const FString& Suffix : Overrides->FlowTailMovedSuffixes)
            {
                TArray<int32> Matches;
                FindNodesMatchingSuffix(Suffix, Matches);
                for (const int32 Ord : Matches)
                {
                    EvalNodeTransform(Ord, PX, PY, PZ, RZ, SX, SY, Op);
                    FlowYDeltaByOrd.FindOrAdd(Ord) += TailY - PY;
                }
            }
        }
    }

    // Locate ExpandableMenu.Buttons, MenuHighlight, and loadgame subtrees when overrides need them
    int32 ButtonsGroupOrd = -1;
    int32 MenuHighlightOrd = -1;
    int32 LoadGameOrd = -1;
    int32 FirstButtonTemplateOrd = -1;
    if (Overrides && (Overrides->bSuppressRawMenuButtons || Overrides->bRenderExpandableMenu))
    {
        TArray<int32> Matches;
        FindNodesMatchingSuffix(TEXT("ExpandableMenu.Buttons"), Matches);
        if (Matches.Num() > 0) ButtonsGroupOrd = Matches[0];
        FindNodesMatchingSuffix(TEXT("MenuHighlight"), Matches);
        if (Matches.Num() > 0) MenuHighlightOrd = Matches[0];
        if (ButtonsGroupOrd >= 0)
        {
            for (int32 Ch : Nodes[ButtonsGroupOrd].Children)
            {
                if (Nodes[Ch].IsComponent() || Nodes[Ch].Children.Num() > 0)
                {
                    FirstButtonTemplateOrd = Ch;
                    break;
                }
            }
        }
    }
    if (Overrides && (Overrides->bHideLoadGamePage || Overrides->bShowSaveCardsFan))
    {
        TArray<int32> Matches;
        FindNodesMatchingSuffix(TEXT("Layer.loadgame"), Matches);
        if (Matches.Num() == 0) FindNodesMatchingSuffix(TEXT("loadgame"), Matches);
        if (Matches.Num() > 0) LoadGameOrd = Matches[0];
    }

    // Helper: detect authored Xbox controller icon quads on PC (including 'abyx' atlas & cursor orb)
    const bool bPcIconMode = (!Overrides || Overrides->bSuppressGamepadIconsOnPc) && !FAlbionInputBindings::IsGamepadActive();
    const TCHAR* PcMeleePrompt = Overrides && !Overrides->PcMeleePromptOverride.IsEmpty()
        ? *Overrides->PcMeleePromptOverride
        : FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::Melee_X, false);
    auto TryGetPcIconReplacement = [&](const FString& TexPath, const FString& NodeName, float UMin, float UMax, float VMin, float VMax, FString& OutPcLabel) -> bool
    {
        if (!bPcIconMode) return false;
        const FString LowTex = TexPath.ToLower();
        const FString LowName = NodeName.ToLower();

        // Fable II shared 'abyx' controller button atlas (Engine_UiKeyGlyphs.cs: upper half 4 columns = A, B, Y, X)
        if (LowTex.Contains(TEXT("abyx")) && VMin < 0.48f)
        {
            const float UMid = 0.5f * (UMin + UMax);
            if (UMid < 0.25f) { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ConfirmInteract_A, false); return true; }
            if (UMid < 0.50f) { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::MagicCancel_B, false); return true; }
            if (UMid < 0.75f) { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RangedAim_Y, false); return true; }
            OutPcLabel = PcMeleePrompt;
            return true;
        }

        // Fable II art/gui/controller/* texture paths (Engine_UiKeyGlyphs.cs:616-649), including Anim* variants
        FString NormTex = LowTex;
        NormTex.ReplaceInline(TEXT("\\"), TEXT("/"));
        const int32 CtrlIdx = NormTex.Find(TEXT("art/gui/controller/"));
        if (CtrlIdx != INDEX_NONE)
        {
            FString Base = FPaths::GetBaseFilename(NormTex.Mid(CtrlIdx + 19));
            if (Base.StartsWith(TEXT("anim")))
            {
                Base.RightChopInline(4);
            }
            if (Base.Equals(TEXT("icon_button_a")))  { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ConfirmInteract_A, false); return true; }
            if (Base.Equals(TEXT("icon_button_b")))  { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::MagicCancel_B, false); return true; }
            if (Base.Equals(TEXT("icon_button_x")))  { OutPcLabel = PcMeleePrompt; return true; }
            if (Base.Equals(TEXT("icon_button_y")))  { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RangedAim_Y, false); return true; }
            if (Base.Equals(TEXT("icon_button_lt")) || Base.Equals(TEXT("lefttrigger")))  { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::LeftTrigger_LT, false); return true; }
            if (Base.Equals(TEXT("righttrigger")))   { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RightTrigger_RT, false); return true; }
            if (Base.Equals(TEXT("leftbutton")))     { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::LeftBumper_LB, false); return true; }
            if (Base.Equals(TEXT("rightbutton")))    { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RightBumper_RB, false); return true; }
            if (Base.Equals(TEXT("start")))          { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::Pause_Start, false); return true; }
            if (Base.Equals(TEXT("back")))           { OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ExpressionWheel_Back, false); return true; }
            if (Base.Equals(TEXT("dpad")))           { OutPcLabel = TEXT("[Arrows]"); return true; }
            if (Base.Equals(TEXT("left")) || Base.Equals(TEXT("leftleft")) || Base.Equals(TEXT("leftright")))
            {
                OutPcLabel = TEXT("[A/D]");
                return true;
            }
            if (Base.Equals(TEXT("leftup")) || Base.Equals(TEXT("leftdown")))
            {
                OutPcLabel = TEXT("[W/S]");
                return true;
            }
            if (Base.Equals(TEXT("right")) || Base.Equals(TEXT("rightup")) || Base.Equals(TEXT("rightdown")))
            {
                OutPcLabel = TEXT("[W/S]");
                return true;
            }
            if (Base.Equals(TEXT("rightleft")) || Base.Equals(TEXT("rightright")))
            {
                OutPcLabel = TEXT("[A/D]");
                return true;
            }
        }

        auto HasAny = [&](const TCHAR* A, const TCHAR* B = nullptr)
        {
            if (LowTex.Contains(A) || LowName.Equals(A)) return true;
            if (B && (LowTex.Contains(B) || LowName.Contains(B))) return true;
            return false;
        };
        if (HasAny(TEXT("button_a"), TEXT("a_button")) || LowTex.Contains(TEXT("xbox_a")) || LowName.Equals(TEXT("abuttonicon")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ConfirmInteract_A, false);
            return true;
        }
        if (HasAny(TEXT("button_b"), TEXT("b_button")) || LowTex.Contains(TEXT("xbox_b")) || LowName.Equals(TEXT("bbuttonicon")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::MagicCancel_B, false);
            return true;
        }
        if (HasAny(TEXT("button_x"), TEXT("x_button")) || LowTex.Contains(TEXT("xbox_x")))
        {
            OutPcLabel = PcMeleePrompt;
            return true;
        }
        if (HasAny(TEXT("button_y"), TEXT("y_button")) || LowTex.Contains(TEXT("xbox_y")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RangedAim_Y, false);
            return true;
        }
        if (HasAny(TEXT("button_lb"), TEXT("lb_button")) || LowTex.Contains(TEXT("leftbumper")) || LowTex.Contains(TEXT("left_bumper")) || LowTex.Contains(TEXT("lbumper")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::LeftBumper_LB, false);
            return true;
        }
        if (HasAny(TEXT("button_rb"), TEXT("rb_button")) || LowTex.Contains(TEXT("rightbumper")) || LowTex.Contains(TEXT("right_bumper")) || LowTex.Contains(TEXT("rbumper")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RightBumper_RB, false);
            return true;
        }
        if (HasAny(TEXT("button_lt"), TEXT("lt_button")) || LowTex.Contains(TEXT("lefttrigger")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::LeftTrigger_LT, false);
            return true;
        }
        if (HasAny(TEXT("button_rt"), TEXT("rt_button")) || LowTex.Contains(TEXT("righttrigger")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::RightTrigger_RT, false);
            return true;
        }
        if (HasAny(TEXT("button_start"), TEXT("start_button")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::Pause_Start, false);
            return true;
        }
        if (HasAny(TEXT("button_back"), TEXT("back_button")))
        {
            OutPcLabel = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ExpressionWheel_Back, false);
            return true;
        }
        return false;
    };

    // Pass 1: compute mask clip rects & capture key anchor world transforms
    TMap<int32, FVector4f> MaskRects;
    TArray<int32> ScrollBottomNodes;
    if (Overrides && !Overrides->ScrollBottomTextSuffix.IsEmpty())
    {
        FindNodesMatchingSuffix(Overrides->ScrollBottomTextSuffix, ScrollBottomNodes);
    }
    float ScrollBottomY = TNumericLimits<float>::Max();
    FBgfMat2D ButtonsAnchorMat;
    float ButtonsAnchorZ = -5.0f;
    bool bHaveButtonsAnchor = false;
    FBgfMat2D HighlightAnchorMat;
    float HighlightAnchorZ = -6.0f;
    bool bHaveHighlightAnchor = false;
    FBgfMat2D LoadGameAnchorMat;
    float LoadGameAnchorZ = -20.0f;
    bool bHaveLoadGameAnchor = false;
    FBgfMat2D SpellAssignAnchorMat;
    float SpellAssignAnchorZ = -20.0f;
    bool bHaveSpellAssignAnchor = false;

    {
        TFunction<void(int32, const FBgfMat2D&, float)> WalkM = [&](int32 Ord, const FBgfMat2D& PM, float PZAcc)
        {
            const FNode& N = Nodes[Ord];
            float PX, PY, PZ, RZ, SX, SY, Op;
            EvalNodeTransform(Ord, PX, PY, PZ, RZ, SX, SY, Op);
            const FBgfMat2D WM = PM.Multiply(FBgfMat2D::FromNode(PX, PY, RZ, SX, SY, N.PivotX, N.PivotY));
            const float WZ = PZAcc + PZ;
            if (ScrollBottomNodes.Contains(Ord))
            {
                const float LineHeight = FMath::Max(1.0f, static_cast<float>(N.Text.PointSize));
                ScrollBottomY = FMath::Min(ScrollBottomY, WM.TransformPoint(0.0f, -LineHeight).Y);
            }
            if (Ord == ButtonsGroupOrd) { ButtonsAnchorMat = WM; ButtonsAnchorZ = WZ; bHaveButtonsAnchor = true; }
            if (Ord == MenuHighlightOrd) { HighlightAnchorMat = WM; HighlightAnchorZ = WZ; bHaveHighlightAnchor = true; }
            if (Ord == LoadGameOrd) { LoadGameAnchorMat = WM; LoadGameAnchorZ = WZ; bHaveLoadGameAnchor = true; }
            if (Ord == SpellAssigningOrdinal && SpellAssigningOrdinal >= 0) { SpellAssignAnchorMat = WM; SpellAssignAnchorZ = WZ; bHaveSpellAssignAnchor = true; }
            if (N.bIsMask)
            {
                const FVector2f C[4] = {
                    WM.TransformPoint(-50.0f, +50.0f), WM.TransformPoint(-50.0f, -50.0f),
                    WM.TransformPoint(+50.0f, -50.0f), WM.TransformPoint(+50.0f, +50.0f)
                };
                MaskRects.Add(Ord, FVector4f(
                    FMath::Min(FMath::Min(C[0].X, C[1].X), FMath::Min(C[2].X, C[3].X)),
                    FMath::Min(FMath::Min(C[0].Y, C[1].Y), FMath::Min(C[2].Y, C[3].Y)),
                    FMath::Max(FMath::Max(C[0].X, C[1].X), FMath::Max(C[2].X, C[3].X)),
                    FMath::Max(FMath::Max(C[0].Y, C[1].Y), FMath::Max(C[2].Y, C[3].Y))));
            }
            for (int32 Ch : N.Children) WalkM(Ch, WM, WZ);
        };
        for (int32 i = 0; i < Nodes.Num(); ++i)
        {
            if (Nodes[i].ParentOrdinal < 0) WalkM(i, FBgfMat2D{}, LayerZBias);
        }
    }

    // Optional scroll-content mask binding (e.g. pausemainmenu.bgf MiniMap.Legend clipped by Mask)
    TSet<int32> ScrollContentOrds;
    int32 ScrollMaskOrd = -1;
    float PageScrollOffset = 0.0f;
    if (Overrides && !Overrides->ScrollContentSuffix.IsEmpty() && !Overrides->ScrollMaskSuffix.IsEmpty())
    {
        TArray<int32> ScMatches, SmMatches;
        FindNodesMatchingSuffix(Overrides->ScrollContentSuffix, ScMatches);
        for (int32 O : ScMatches) ScrollContentOrds.Add(O);
        FindNodesMatchingSuffix(Overrides->ScrollMaskSuffix, SmMatches);
        for (int32 O : SmMatches)
        {
            if (MaskRects.Contains(O))
            {
                ScrollMaskOrd = O;
                break;
            }
        }
        if (ScrollMaskOrd >= 0 && ScrollBottomY < TNumericLimits<float>::Max() &&
            ScMatches.ContainsByPredicate([&](int32 Ord) { return LiveActive[Ord]; }))
        {
            const FVector4f& Mask = MaskRects.FindChecked(ScrollMaskOrd);
            constexpr float BottomPadding = 16.0f;
            const float MaxOffset = FMath::Max(0.0f, Mask.Y - ScrollBottomY + BottomPadding);
            PageScrollOffset = FMath::Clamp(Overrides->ScrollOffset, 0.0f, MaxOffset);
            if (OutScrollBounds)
            {
                OutScrollBounds->MaxOffset = MaxOffset;
                OutScrollBounds->Viewport = FBox2f(
                    FVector2f(0.5f + Mask.X / BaseW, 0.5f - Mask.W / BaseH),
                    FVector2f(0.5f + Mask.Z / BaseW, 0.5f - Mask.Y / BaseH));
            }
        }
    }

    // Track per-options-row screen bounds during Pass 2 for interactive mouse hit-testing
    TMap<int32, FVector4f> OptRowNormBounds;

    // Pass 2: walk active tree and emit quads + .bft text
    int32 EmittedTextQuads = 0;
    TFunction<void(int32, const FBgfMat2D&, float, float, int32, bool, const FVector4f&)> Walk =
        [&](int32 Ord, const FBgfMat2D& ParentMat, float ParentOp01, float ParentZ, int32 ActiveOptHitRow,
            bool bParentClip, const FVector4f& ParentClipRect)
    {
        const FNode& N = Nodes[Ord];
        if (N.bIsMask) return;
        if (Overrides && Overrides->bSuppressRawMenuButtons && (Ord == ButtonsGroupOrd || Ord == MenuHighlightOrd)) return;
        if (Overrides && (Overrides->bHideLoadGamePage || Overrides->bShowSaveCardsFan) && Ord == LoadGameOrd) return;
        if (Overrides && Overrides->SpellAssign.bActive && SpellAssigningOrdinal >= 0 && Ord == SpellAssigningOrdinal) return;
        if (!LiveActive[Ord]) return;
        if (N.Type == 2 || N.Type == 3 || N.Type == 8) return; // Camera/Light/Behavior

        if (const int32* HitR = OptHitRowByOrd.Find(Ord))
        {
            ActiveOptHitRow = *HitR;
        }

        // Passthrough Material/Texture containers that hold geometry children (Engine_UiSceneBuilder.cs:427)
        if (N.Type == 5 || N.Type == 6)
        {
            for (int32 Ch : N.Children) Walk(Ch, ParentMat, ParentOp01, ParentZ, ActiveOptHitRow, bParentClip, ParentClipRect);
            return;
        }

        float PX, PY, PZ, RZ, SX, SY, Op;
        EvalNodeTransform(Ord, PX, PY, PZ, RZ, SX, SY, Op);
        const float Op01 = ParentOp01 * FMath::Clamp(Op * 0.01f, 0.0f, 1.0f);
        if (Op01 <= 0.01f) return;

        FBgfMat2D WorldMat = ParentMat.Multiply(FBgfMat2D::FromNode(PX, PY, RZ, SX, SY, N.PivotX, N.PivotY));
        if (ScrollContentOrds.Contains(Ord)) WorldMat.Ty += PageScrollOffset;
        const float WorldZ = ParentZ + PZ;

        bool bHasClip = bParentClip;
        FVector4f ClipRect = ParentClipRect;
        auto IntersectClip = [&](const FVector4f& MR)
        {
            if (!bHasClip)
            {
                bHasClip = true;
                ClipRect = MR;
            }
            else
            {
                ClipRect.X = FMath::Max(ClipRect.X, MR.X);
                ClipRect.Y = FMath::Max(ClipRect.Y, MR.Y);
                ClipRect.Z = FMath::Min(ClipRect.Z, MR.Z);
                ClipRect.W = FMath::Min(ClipRect.W, MR.W);
            }
        };
        if (N.MaskOrdinal >= 0)
        {
            if (const FVector4f* MR = MaskRects.Find(N.MaskOrdinal))
            {
                IntersectClip(*MR);
            }
        }
        if (ScrollMaskOrd >= 0 && ScrollContentOrds.Contains(Ord))
        {
            if (const FVector4f* MR = MaskRects.Find(ScrollMaskOrd))
            {
                IntersectClip(*MR);
            }
        }

        if (N.Quad.bHasQuad && FMath::Abs(SX) > 1e-4f && FMath::Abs(SY) > 1e-4f)
        {
            FString TexPath = N.Quad.TexturePath;
            bool bCustomTex = false;
            if (const FString* HT = HostTexByOrd.Find(Ord))
            {
                if (!HT->IsEmpty())
                {
                    TexPath = *HT;
                    bCustomTex = true;
                }
            }
            else if (Overrides && !N.ImageName.IsEmpty() && Overrides->RegistryImages.Num() > 0)
            {
                const uint32 ImgKey = FAlbionModHost::Fnv1Exact(N.ImageName);
                if (const uint32* TH = Overrides->RegistryImages.Find(ImgKey))
                {
                    FString Resolved;
                    if (*TH != 0u && BnkFs.ResolveHash(*TH, Resolved))
                    {
                        TexPath = Resolved;
                        bCustomTex = true;
                    }
                }
            }
            if (!bCustomTex && Told)
            {
                if (const uint32* TH = Told->TexturesByOrdinal.Find(Ord))
                {
                    FString Resolved;
                    if (*TH != 0u && BnkFs.ResolveHash(*TH, Resolved))
                    {
                        TexPath = Resolved;
                        bCustomTex = true;
                        ++ToldCount;
                    }
                }
            }

            FString PcReplacement;
            if (!TexPath.IsEmpty() && TryGetPcIconReplacement(TexPath, N.Name, N.Quad.UMin, N.Quad.UMax, N.Quad.VMin, N.Quad.VMax, PcReplacement))
            {
                if (Fonts && Fonts->IsLoaded() && !PcReplacement.IsEmpty())
                {
                    const FVector2f Center = WorldMat.TransformPoint(0.0f, 0.0f);
                    const int32 PtSz = (PcReplacement.Len() > 3) ? 13 : 15;
                    const int32 Before = OutQuads.Num();
                    Fonts->EmitKeycapBadge(
                        PcReplacement, Center.X, Center.Y, PtSz, Op01, WorldZ - 0.5f, Ord,
                        BaseW, BaseH, bHasClip, ClipRect, ResolveTextureFn, OutQuads);
                    EmittedTextQuads += (OutQuads.Num() - Before);
                }
            }
            else if (!TexPath.IsEmpty())
            {
                if (UTexture2D* Tex = ResolveTextureFn(TexPath))
                {
                    const FVector2f Corners[4] = {
                        WorldMat.TransformPoint(-50.0f, +50.0f),
                        WorldMat.TransformPoint(-50.0f, -50.0f),
                        WorldMat.TransformPoint(+50.0f, -50.0f),
                        WorldMat.TransformPoint(+50.0f, +50.0f)
                    };
                    if (ActiveOptHitRow >= 0)
                    {
                        float MinNX = 1.0f, MinNY = 1.0f, MaxNX = 0.0f, MaxNY = 0.0f;
                        for (int32 c = 0; c < 4; ++c)
                        {
                            const float NX = 0.5f + (Corners[c].X / BaseW);
                            const float NY = 0.5f - (Corners[c].Y / BaseH);
                            MinNX = FMath::Min(MinNX, NX); MinNY = FMath::Min(MinNY, NY);
                            MaxNX = FMath::Max(MaxNX, NX); MaxNY = FMath::Max(MaxNY, NY);
                        }
                        if (FVector4f* B = OptRowNormBounds.Find(ActiveOptHitRow))
                        {
                            B->X = FMath::Min(B->X, MinNX); B->Y = FMath::Min(B->Y, MinNY);
                            B->Z = FMath::Max(B->Z, MaxNX); B->W = FMath::Max(B->W, MaxNY);
                        }
                        else
                        {
                            OptRowNormBounds.Add(ActiveOptHitRow, FVector4f(MinNX, MinNY, MaxNX, MaxNY));
                        }
                    }

                    const float TW = FMath::Max(1.0f, static_cast<float>(Tex->GetSizeX()));
                    const float TH = FMath::Max(1.0f, static_cast<float>(Tex->GetSizeY()));
                    float UMin = bCustomTex ? 0.0f : N.Quad.UMin;
                    float UMax = bCustomTex ? 1.0f : N.Quad.UMax;
                    if (bCustomTex && N.Quad.UMin > N.Quad.UMax) { Swap(UMin, UMax); }
                    float VMin = bCustomTex ? 0.0f : N.Quad.VMin;
                    float VMax = bCustomTex ? 1.0f : N.Quad.VMax;
                    if (FMath::Abs(UMax - UMin) > 1.0f / TW)
                    {
                        const float S = FMath::Sign(UMax - UMin) * (0.5f / TW);
                        UMin += S; UMax -= S;
                    }
                    if (FMath::Abs(VMax - VMin) > 1.0f / TH)
                    {
                        const float S = FMath::Sign(VMax - VMin) * (0.5f / TH);
                        VMin += S; VMax -= S;
                    }
                    const FVector2f UVs[4] = {
                        FVector2f(UMin, VMin), FVector2f(UMin, VMax),
                        FVector2f(UMax, VMax), FVector2f(UMax, VMin)
                    };
                    const float TA = FMath::Clamp(N.Quad.TintAmount, 0.0f, 1.0f);
                    float CR = 1.0f - (1.0f - N.Quad.R) * TA;
                    float CG = 1.0f - (1.0f - N.Quad.G) * TA;
                    float CB = 1.0f - (1.0f - N.Quad.B) * TA;
                    // Detail-mapped quads (mode 4) store an alpha mask in primary diffuse and pull RGB from the detail map
                    if (N.Quad.DetailMapMode == 4)
                    {
                        if (N.Quad.SecondaryTexture == 1)
                        {
                            CR *= 0.42f; CG *= 0.14f; CB *= 0.10f;
                        }
                        else if (N.Quad.SecondaryTexture == 3)
                        {
                            CR *= 0.24f; CG *= 0.20f; CB *= 0.15f;
                        }
                        else
                        {
                            CR *= 0.36f; CG *= 0.27f; CB *= 0.19f;
                        }
                    }
                    const FLinearColor Col(CR, CG, CB, Op01);
                    EmitClippedQuad(Tex, Corners, UVs, Col, WorldZ, Ord * 1024, BaseW, BaseH, bHasClip, ClipRect, OutQuads);
                }
            }
        }

        if (N.Text.bHasText && Fonts && Fonts->IsLoaded())
        {
            FString DisplayText;
            bool bHostOverrodeText = false;
            if (const FString* HT = HostTextsByOrd.Find(Ord))
            {
                DisplayText = *HT;
                bHostOverrodeText = true;
            }
            if (!bHostOverrodeText && Overrides && !N.TextName.IsEmpty() && Overrides->RegistryTexts.Num() > 0)
            {
                const uint32 TxtKey = FAlbionModHost::Fnv1Exact(N.TextName);
                if (const FString* RT = Overrides->RegistryTexts.Find(TxtKey))
                {
                    DisplayText = *RT;
                    bHostOverrodeText = true;
                }
            }
            if (!bHostOverrodeText && Told)
            {
                if (const FString* TT = Told->TextsByOrdinal.Find(Ord))
                {
                    DisplayText = *TT;
                    ++ToldCount;
                }
            }
            if (!bHostOverrodeText && DisplayText.IsEmpty() && !N.Text.bIsEmptySentinel && !N.Text.TagOrLiteral.IsEmpty())
            {
                DisplayText = ResolveTextFn(N.Text.TagOrLiteral);
                // Suppress unresolved authoring placeholder tags (e.g. ABILITY_EXAMPLE_NAME, DEFAULT_TEXT_ID, GUI_SCREEN_*, literal "Text")
                if ((DisplayText.Equals(N.Text.TagOrLiteral, ESearchCase::IgnoreCase) &&
                    (DisplayText.Contains(TEXT("_EXAMPLE_"), ESearchCase::IgnoreCase) ||
                     DisplayText.Equals(TEXT("DEFAULT_TEXT_ID"), ESearchCase::IgnoreCase) ||
                     DisplayText.Equals(TEXT("Text"), ESearchCase::CaseSensitive) ||
                     DisplayText.Equals(TEXT("NO_DATA"), ESearchCase::CaseSensitive) ||
                     (DisplayText.Equals(TEXT("Effect"), ESearchCase::CaseSensitive) && N.Name.StartsWith(TEXT("Effect"), ESearchCase::CaseSensitive)) ||
                 DisplayText.Equals(TEXT("NO_DATA"), ESearchCase::CaseSensitive) ||
                 (DisplayText.Equals(TEXT("Effect"), ESearchCase::CaseSensitive) && N.Name.StartsWith(TEXT("Effect"), ESearchCase::CaseSensitive)) ||
                     DisplayText.StartsWith(TEXT("GUI_"), ESearchCase::CaseSensitive) ||
                     DisplayText.StartsWith(TEXT("TEXT_"), ESearchCase::CaseSensitive))))
                {
                    DisplayText.Reset();
                }
                if (Overrides && Overrides->bBlankAuthoredStatsText && N.Name.Equals(TEXT("Stats"), ESearchCase::CaseSensitive))
                {
                    DisplayText.Reset();
                }
            }
            if (DisplayText.Contains(TEXT("fdggdf dfg"), ESearchCase::IgnoreCase) &&
                SourceBgfPath.EndsWith(TEXT("/coopscreen.bgf"), ESearchCase::IgnoreCase))
            {
                DisplayText.Reset();
            }
            if (!DisplayText.IsEmpty())
            {
                FAlbionBgfTextParams TP;
                TP.Text = DisplayText;
                TP.PointSize = (N.Text.PointSize > 0) ? N.Text.PointSize : 18;
                TP.HorzAlign = N.Text.HorzAlign;
                TP.VertAlign = N.Text.VertAlign;
                TP.WrapMode = N.Text.WrapMode;
                TP.BoxWidth = N.Text.BoxWidth;
                TP.BoxHeight = N.Text.BoxHeight;
                TP.Color = FLinearColor(N.Text.R, N.Text.G, N.Text.B, 1.0f);
                TP.Opacity01 = Op01;
                TP.SortZ = WorldZ - 0.5f;
                TP.DocOrder = Ord;
                TP.bDropShadow = bIsTitleScreen;
                float M6[6];
                WorldMat.ToArray6(M6);
                const int32 Before = OutQuads.Num();
                Fonts->EmitTextQuads(TP, M6, BaseW, BaseH, bHasClip, ClipRect, ResolveTextureFn, OutQuads);
                EmittedTextQuads += (OutQuads.Num() - Before);
            }
        }

        // Live 3D item preview render-target quad composited right at the screen's model_proxy / ModelHider anchor
        if (Overrides && Overrides->PreviewMaterial != nullptr && PreviewAnchorOrds.Contains(Ord))
        {
            const float HalfExt = FMath::Clamp(Overrides->PreviewHalfExtentCanvas, 40.0f, 220.0f);
            const FVector2f Center = WorldMat.TransformPoint(0.0f, 0.0f);
            const FVector2f Corners[4] = {
                FVector2f(Center.X - HalfExt, Center.Y + HalfExt),
                FVector2f(Center.X - HalfExt, Center.Y - HalfExt),
                FVector2f(Center.X + HalfExt, Center.Y - HalfExt),
                FVector2f(Center.X + HalfExt, Center.Y + HalfExt)
            };
            FAlbionBgfDrawQuad PQ;
            PQ.MaterialResource = Overrides->PreviewMaterial;
            PQ.VertexCount = 4;
            for (int32 c = 0; c < 4; ++c)
            {
                PQ.PolyNorm[c] = FVector2f(0.5f + (Corners[c].X / BaseW), 0.5f - (Corners[c].Y / BaseH));
            }
            PQ.PolyUV[0] = FVector2f(0.0f, 0.0f);
            PQ.PolyUV[1] = FVector2f(0.0f, 1.0f);
            PQ.PolyUV[2] = FVector2f(1.0f, 1.0f);
            PQ.PolyUV[3] = FVector2f(1.0f, 0.0f);
            PQ.Color = FLinearColor(1.0f, 1.0f, 1.0f, Op01);
            PQ.SortZ = WorldZ - 3.5f;
            PQ.DocOrder = Ord * 1024 + 512;
            OutQuads.Add(PQ);
        }

        for (int32 Ch : N.Children)
        {
            Walk(Ch, WorldMat, Op01, WorldZ, ActiveOptHitRow, bHasClip, ClipRect);
        }
    };

    const int32 QuadsBeforeWalk = OutQuads.Num();
    for (int32 i = 0; i < Nodes.Num(); ++i)
    {
        if (Nodes[i].ParentOrdinal < 0)
        {
            Walk(i, FBgfMat2D{}, 1.0f, LayerZBias, -1, false, FVector4f::Zero());
        }
    }
    const int32 TreeQuadsEmitted = OutQuads.Num() - QuadsBeforeWalk;

    // One-time diagnostic per .bgf file to verify rest-state tree emission and root/layer visibility
    {
        static TSet<FString> LoggedStems;
        if (!LoggedStems.Contains(SourceBgfPath))
        {
            LoggedStems.Add(SourceBgfPath);
            FString TopSummary;
            const int32 RootCheck = (LayerOrdinal >= 0) ? LayerOrdinal : 0;
            if (Nodes.IsValidIndex(RootCheck))
            {
                float RPX, RPY, RPZ, RRZ, RSX, RSY, ROp;
                EvalNodeTransform(RootCheck, RPX, RPY, RPZ, RRZ, RSX, RSY, ROp);
                TopSummary += FString::Printf(TEXT("root[%d:'%s' flg=%u act=%d op=%.0f sc=(%.2f,%.2f)] "),
                    RootCheck, *Nodes[RootCheck].Name, Nodes[RootCheck].Flags, LiveActive[RootCheck] ? 1 : 0, ROp, RSX, RSY);
                for (int32 Ch : Nodes[RootCheck].Children)
                {
                    float CPX, CPY, CPZ, CRZ, CSX, CSY, COp;
                    EvalNodeTransform(Ch, CPX, CPY, CPZ, CRZ, CSX, CSY, COp);
                    TopSummary += FString::Printf(TEXT("[%d:'%s' t=%u act=%d op=%.0f pos=(%.0f,%.0f) sc=(%.2f,%.2f)] "),
                        Ch, *Nodes[Ch].Name, Nodes[Ch].Type, LiveActive[Ch] ? 1 : 0, COp, CPX, CPY, CSX, CSY);
                    if (TopSummary.Len() > 480) break;
                }
            }
            UE_LOG(LogAlbionHost, Display, TEXT("[BgfDiag] '%s' rest=%d treeQuads=%d (totalQuads=%d) root0Act=%d(flg=%u) | %s"),
                *SourceBgfPath, bUseRestState ? 1 : 0, TreeQuadsEmitted, TotalQuads,
                Nodes.Num() > 0 ? (LiveActive[0] ? 1 : 0) : -1, Nodes.Num() > 0 ? Nodes[0].Flags : 0u, *TopSummary);
        }
    }

    // Helper: draw an authored template subtree from this .bgf at a custom transform (for ExpandableMenu rows & SaveCards)
    // Preserves each descendant's authored RawOpacity & visibility unless explicitly overridden,
    // and supports optional border tinting per Engine_UiMenuConstants / Engine_FrontEndMenuView.
    struct FSubtreeNodeOut
    {
        bool bForceShow = false;
        bool bOverrideTint = false;
        float TintAmount = 0.0f;
        FLinearColor TintColor = FLinearColor::White;
        FString OverrideTex;
        FString OverrideText;
    };
    auto DrawSubtreeAt = [&](
        int32 SubRootOrd,
        const FBgfMat2D& RootMat,
        float RootOp01,
        float RootZ,
        int32 BaseDocOrder,
        const TFunctionRef<bool(int32, FSubtreeNodeOut&)>& FilterNodeFn,
        FVector4f* OutNormBounds)
    {
        if (!Nodes.IsValidIndex(SubRootOrd)) return;
        TFunction<void(int32, const FBgfMat2D&, float, float, bool, float, const FLinearColor&)> WalkSub =
            [&](int32 Ord, const FBgfMat2D& PM, float POp, float PZAcc, bool bInTint, float InTintAmt, const FLinearColor& InTintCol)
        {
            const FNode& N = Nodes[Ord];
            if (N.bIsMask || N.Type == 2 || N.Type == 3 || N.Type == 8) return;
            FSubtreeNodeOut FOut;
            if (!FilterNodeFn(Ord, FOut)) return;

            const bool bCurTint = FOut.bOverrideTint ? true : bInTint;
            const float CurTintAmt = FOut.bOverrideTint ? FOut.TintAmount : InTintAmt;
            const FLinearColor CurTintCol = FOut.bOverrideTint ? FOut.TintColor : InTintCol;

            if (N.Type == 5 || N.Type == 6)
            {
                for (int32 Ch : N.Children) WalkSub(Ch, PM, POp, PZAcc, bCurTint, CurTintAmt, CurTintCol);
                return;
            }

            // Respect authored element active flag & RawOpacity unless caller explicitly overrides the group
            if (!FOut.bForceShow && (Ord != SubRootOrd) && ((N.Flags & 1u) == 0u)) return;
            const float LocalOp = FOut.bForceShow ? 100.0f : FMath::Max(N.RawOpacity, 0.0f);
            const float Op01 = POp * FMath::Clamp(LocalOp * 0.01f, 0.0f, 1.0f);
            if (Op01 <= 0.01f) return;

            const FBgfMat2D WM = (Ord == SubRootOrd)
                ? PM
                : PM.Multiply(FBgfMat2D::FromNode(N.RawPosX, N.RawPosY, N.RawRotZ, N.RawScaleX, N.RawScaleY, N.PivotX, N.PivotY));
            const float WZ = (Ord == SubRootOrd) ? PZAcc : (PZAcc + N.RawPosZ);

            if (N.Quad.bHasQuad)
            {
                FString ToldTexPath;
                if (FOut.OverrideTex.IsEmpty() && Told)
                {
                    if (const uint32* TH = Told->TexturesByOrdinal.Find(Ord))
                    {
                        if (*TH != 0u)
                        {
                            BnkFs.ResolveHash(*TH, ToldTexPath);
                        }
                    }
                }
                const bool bCustom = !FOut.OverrideTex.IsEmpty() || !ToldTexPath.IsEmpty();
                const FString& TexPath = !FOut.OverrideTex.IsEmpty()
                    ? FOut.OverrideTex
                    : (!ToldTexPath.IsEmpty() ? ToldTexPath : N.Quad.TexturePath);
                FString DummyPcIcon;
                if (!TexPath.IsEmpty() && !TryGetPcIconReplacement(TexPath, N.Name, N.Quad.UMin, N.Quad.UMax, N.Quad.VMin, N.Quad.VMax, DummyPcIcon))
                {
                    if (UTexture2D* Tex = ResolveTextureFn(TexPath))
                    {
                        const FVector2f Corners[4] = {
                            WM.TransformPoint(-50.0f, +50.0f), WM.TransformPoint(-50.0f, -50.0f),
                            WM.TransformPoint(+50.0f, -50.0f), WM.TransformPoint(+50.0f, +50.0f)
                        };
                        if (OutNormBounds)
                        {
                            for (int32 c = 0; c < 4; ++c)
                            {
                                const float NX = 0.5f + (Corners[c].X / BaseW);
                                const float NY = 0.5f - (Corners[c].Y / BaseH);
                                OutNormBounds->X = FMath::Min(OutNormBounds->X, NX);
                                OutNormBounds->Y = FMath::Min(OutNormBounds->Y, NY);
                                OutNormBounds->Z = FMath::Max(OutNormBounds->Z, NX);
                                OutNormBounds->W = FMath::Max(OutNormBounds->W, NY);
                            }
                        }
                        const float TW = FMath::Max(1.0f, static_cast<float>(Tex->GetSizeX()));
                        const float TH = FMath::Max(1.0f, static_cast<float>(Tex->GetSizeY()));
                        float UMin = bCustom ? 0.0f : N.Quad.UMin;
                        float UMax = bCustom ? 1.0f : N.Quad.UMax;
                        float VMin = bCustom ? 0.0f : N.Quad.VMin;
                        float VMax = bCustom ? 1.0f : N.Quad.VMax;
                        if (FMath::Abs(UMax - UMin) > 1.0f / TW) { const float S = FMath::Sign(UMax - UMin) * (0.5f / TW); UMin += S; UMax -= S; }
                        if (FMath::Abs(VMax - VMin) > 1.0f / TH) { const float S = FMath::Sign(VMax - VMin) * (0.5f / TH); VMin += S; VMax -= S; }
                        const FVector2f UVs[4] = { FVector2f(UMin, VMin), FVector2f(UMin, VMax), FVector2f(UMax, VMax), FVector2f(UMax, VMin) };
                        const float TA = FMath::Clamp(bCurTint ? CurTintAmt : N.Quad.TintAmount, 0.0f, 1.0f);
                        const float TR = bCurTint ? CurTintCol.R : N.Quad.R;
                        const float TG = bCurTint ? CurTintCol.G : N.Quad.G;
                        const float TB = bCurTint ? CurTintCol.B : N.Quad.B;
                        float CR = 1.0f - (1.0f - TR) * TA;
                        float CG = 1.0f - (1.0f - TG) * TA;
                        float CB = 1.0f - (1.0f - TB) * TA;
                        // Detail-mapped quads (mode 4) carry an alpha mask in primary diffuse and RGB in detail map
                        if (N.Quad.DetailMapMode == 4 && !bCurTint)
                        {
                            CR *= 0.36f; CG *= 0.25f; CB *= 0.17f;
                        }
                        const FLinearColor Col(CR, CG, CB, Op01);
                        EmitClippedQuad(Tex, Corners, UVs, Col, WZ, BaseDocOrder + Ord, BaseW, BaseH, false, FVector4f::Zero(), OutQuads);
                    }
                }
            }

            if (N.Text.bHasText && Fonts && Fonts->IsLoaded() && !FOut.OverrideText.IsEmpty())
            {
                FAlbionBgfTextParams TP;
                TP.Text = FOut.OverrideText;
                TP.PointSize = (N.Text.PointSize > 0) ? N.Text.PointSize : 18;
                TP.HorzAlign = N.Text.HorzAlign;
                TP.VertAlign = N.Text.VertAlign;
                TP.WrapMode = N.Text.WrapMode;
                TP.BoxWidth = N.Text.BoxWidth;
                TP.BoxHeight = N.Text.BoxHeight;
                TP.Color = FLinearColor(N.Text.R, N.Text.G, N.Text.B, 1.0f);
                TP.Opacity01 = Op01;
                TP.SortZ = WZ - 0.5f;
                TP.DocOrder = BaseDocOrder + Ord;
                float M6[6];
                WM.ToArray6(M6);
                const int32 Before = OutQuads.Num();
                Fonts->EmitTextQuads(TP, M6, BaseW, BaseH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
                EmittedTextQuads += (OutQuads.Num() - Before);
            }

            for (int32 Ch : N.Children) WalkSub(Ch, WM, Op01, WZ, bCurTint, CurTintAmt, CurTintCol);
        };
        WalkSub(SubRootOrd, RootMat, RootOp01, RootZ, false, 0.0f, FLinearColor::White);
    };

    // Pass 3: Native Gameface ExpandableMenu rows using this .bgf's own Buttons template & MenuHighlight art!
    if (Overrides && Overrides->bRenderExpandableMenu && Overrides->MenuRows.Num() > 0)
    {
        // Exact Fable II g_MenuPositionSlots & g_MenuOpacityScaleSlots (Engine_UiMenuConstants.cs)
        struct FSlotDef { float X; float Y; float Scale; float Opacity; };
        static const FSlotDef kMenuSlots[12] = {
            {  0.0f,   85.0f, 0.65f,   0.0f },
            { 22.0f,   69.0f, 0.75f,  50.0f },
            { 42.0f,   15.0f, 0.85f,  75.0f },
            { 56.0f,  -45.0f, 1.00f, 100.0f }, // HIGHLIGHT_INDEX (slot 4, 0-based 3)
            { 56.0f, -106.0f, 1.00f, 100.0f },
            { 56.0f, -164.0f, 1.00f, 100.0f },
            { 56.0f, -222.0f, 1.00f, 100.0f },
            { 56.0f, -280.0f, 1.00f, 100.0f },
            { 50.0f, -338.0f, 1.00f, 100.0f },
            { 42.0f, -396.0f, 0.85f,  75.0f },
            { 22.0f, -454.0f, 0.75f,  50.0f },
            {  0.0f, -475.0f, 0.65f,   0.0f },
        };

        FVector2f AnchorPt = bHaveButtonsAnchor ? ButtonsAnchorMat.TransformPoint(0.0f, 0.0f) : FVector2f(-337.0f - UltrawideShift, 212.0f);
        // Clamp settled anchor cleanly inside left menu column so rows never clip off-left or drift behind the screen title pill
        if (AnchorPt.X < (-385.0f - UltrawideShift) || AnchorPt.X > -120.0f) AnchorPt.X = -337.0f - UltrawideShift;
        if (AnchorPt.Y > 224.0f || AnchorPt.Y < 168.0f) AnchorPt.Y = 212.0f;

        const float MenuBaseZ = LayerZBias - 25.0f;
        const float FocusMul = Overrides->bMenuHasFocus ? 1.0f : 0.42f;
        const int32 NumMenuRows = Overrides->MenuRows.Num();
        const int32 SelVis = FMath::Clamp(Overrides->MenuSelectedVisibleIdx, 0, NumMenuRows - 1);
        const float SmoothSel = Overrides->bHasSmoothScroll
            ? FMath::Clamp(Overrides->SmoothSelectedIdx, 0.0f, static_cast<float>(FMath::Max(0, NumMenuRows - 1)))
            : static_cast<float>(SelVis);
        const float BaseScrollF = (NumMenuRows <= 6) ? 0.0f : FMath::Max(0.0f, SmoothSel - 2.0f);

        auto SampleMenuSlot = [&](float SlotF, float& OutX, float& OutY, float& OutScale, float& OutOp)
        {
            const float Clamped = FMath::Clamp(SlotF, 0.0f, 11.0f);
            const int32 S0 = FMath::Clamp(FMath::FloorToInt(Clamped), 0, 11);
            const int32 S1 = FMath::Clamp(S0 + 1, 0, 11);
            const float T = Clamped - static_cast<float>(S0);
            OutX = FMath::Lerp(kMenuSlots[S0].X, kMenuSlots[S1].X, T);
            OutY = FMath::Lerp(kMenuSlots[S0].Y, kMenuSlots[S1].Y, T);
            OutScale = FMath::Lerp(kMenuSlots[S0].Scale, kMenuSlots[S1].Scale, T);
            OutOp = FMath::Lerp(kMenuSlots[S0].Opacity, kMenuSlots[S1].Opacity, T);
        };

        // Compute active selected row position so MenuHighlight + PC [E] keycap tracks the active row smoothly!
        float SelSlotX = kMenuSlots[3].X, SelSlotY = kMenuSlots[3].Y, SelSlotScale = 1.0f, SelSlotOp = 100.0f;
        SampleMenuSlot(3.0f + (SmoothSel - BaseScrollF), SelSlotX, SelSlotY, SelSlotScale, SelSlotOp);
        const FAlbionBgfMenuRowInput& ActiveRow = Overrides->MenuRows[SelVis];
        const float SelTabOff = -65.0f - 5.0f * static_cast<float>(FMath::Max(0, ActiveRow.Depth - 1)) + (ActiveRow.bIsHeading ? 0.0f : 24.0f);
        const float SelRowX = AnchorPt.X + SelSlotX + SelTabOff;
        const float SelRowY = AnchorPt.Y + SelSlotY;

        // Draw authentic MenuHighlight cursor badge at the selected row (gamepad shows Xbox A orb; PC shows authentic highlight + crisp [E] keycap plate)
        if (Overrides->bMenuHasFocus)
        {
            if (MenuHighlightOrd >= 0 && !bPcIconMode)
            {
                const FBgfMat2D HiliteMat = FBgfMat2D::FromNode(SelRowX - 78.0f, SelRowY, 0.0f, 0.85f, 0.85f, 0.0f, 0.0f);
                DrawSubtreeAt(
                    MenuHighlightOrd,
                    HiliteMat,
                    0.95f,
                    MenuBaseZ - 3.0f,
                    800000,
                    [&](int32 NodeOrd, FSubtreeNodeOut& FOut) -> bool
                    {
                        if (NodeOrd == MenuHighlightOrd) FOut.bForceShow = true;
                        return true;
                    },
                    nullptr);
            }
            else if (bPcIconMode && Fonts && Fonts->IsLoaded())
            {
                const FString KeyA = FAlbionInputBindings::GetActionPromptLabel(EAlbionInputAction::ConfirmInteract_A, false);
                Fonts->EmitKeycapBadge(
                    KeyA, SelRowX - 74.0f, SelRowY, 15, 0.98f,
                    MenuBaseZ - 4.0f, 805000, BaseW, BaseH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
            }
        }

        // One-time dump of FirstButtonTemplateOrd child names for exact template hygiene
        if (FirstButtonTemplateOrd >= 0)
        {
            static bool bLoggedBtnTemplate = false;
            if (!bLoggedBtnTemplate)
            {
                bLoggedBtnTemplate = true;
                FString Kids;
                TArray<int32> Stack;
                Stack.Add(FirstButtonTemplateOrd);
                int32 Visited = 0;
                while (Stack.Num() > 0 && Visited < 48)
                {
                    const int32 Cur = Stack.Pop();
                    ++Visited;
                    const FNode& CN = Nodes[Cur];
                    if (CN.Quad.bHasQuad || CN.Children.Num() > 0)
                    {
                        Kids += FString::Printf(TEXT("[%s(q=%d,dm=%d,st=%d,op=%.0f,tex=%s)] "),
                            *CN.Name, CN.Quad.bHasQuad ? 1 : 0, CN.Quad.DetailMapMode, CN.Quad.SecondaryTexture,
                            CN.RawOpacity, *FPaths::GetBaseFilename(CN.Quad.TexturePath));
                    }
                    for (int32 j = CN.Children.Num() - 1; j >= 0; --j) Stack.Add(CN.Children[j]);
                }
                UE_LOG(LogAlbionHost, Display, TEXT("[BgfDiag] ButtonTemplate('%s'): %s"), *Nodes[FirstButtonTemplateOrd].Name, *Kids.Left(900));
            }
        }

        // Optional nested-folder breadcrumb above the curved list (skip redundant "Root"/"Pause"/"FABLE II" so top chrome stays clean)
        if (Fonts && Fonts->IsLoaded() && !Overrides->MenuHeaderText.IsEmpty() &&
            !Overrides->MenuHeaderText.Equals(TEXT("Root"), ESearchCase::IgnoreCase) &&
            !Overrides->MenuHeaderText.Equals(TEXT("Pause"), ESearchCase::IgnoreCase) &&
            !Overrides->MenuHeaderText.Equals(TEXT("FABLE II"), ESearchCase::IgnoreCase))
        {
            FAlbionBgfTextParams HP;
            HP.Text = Overrides->MenuHeaderText;
            HP.PointSize = 17;
            HP.HorzAlign = 0;
            HP.VertAlign = 1;
            HP.Color = FLinearColor(1.0f, 0.88f, 0.50f, 1.0f);
            HP.Opacity01 = FocusMul;
            HP.SortZ = MenuBaseZ - 3.0f;
            HP.DocOrder = 810000;
            HP.bDropShadow = true;
            const float M6[6] = { 1.0f, 0.0f, AnchorPt.X - 50.0f, 0.0f, 1.0f, AnchorPt.Y + 62.0f };
            const int32 Before = OutQuads.Num();
            Fonts->EmitTextQuads(HP, M6, BaseW, BaseH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
            EmittedTextQuads += (OutQuads.Num() - Before);
        }

        for (int32 i = 0; i < NumMenuRows; ++i)
        {
            const float SlotF = 3.0f + (static_cast<float>(i) - BaseScrollF);
            if (SlotF < 1.85f || SlotF > 8.15f) continue;
            float SlotX = 0.0f, SlotY = 0.0f, SlotScale = 1.0f, SlotOp = 100.0f;
            SampleMenuSlot(SlotF, SlotX, SlotY, SlotScale, SlotOp);
            if (SlotOp <= 1.0f) continue;

            const FAlbionBgfMenuRowInput& Row = Overrides->MenuRows[i];
            const bool bRowSelected = (i == SelVis) && Overrides->bMenuHasFocus;
            const float TabOff = -65.0f - 5.0f * static_cast<float>(FMath::Max(0, Row.Depth - 1)) + (Row.bIsHeading ? 0.0f : 24.0f);
            const float RowScale = FMath::Max(0.45f, SlotScale + (Row.bIsHeading ? 0.025f : -0.075f) + (bRowSelected ? 0.035f : 0.0f));
            const float RowOp01 = FMath::Clamp((SlotOp * 0.01f) * FocusMul * (Row.bIsEnabled ? 1.0f : 0.45f), 0.0f, 1.0f);
            const float RowX = AnchorPt.X + SlotX + TabOff + (bRowSelected ? 6.0f : 0.0f);
            const float RowY = AnchorPt.Y + SlotY;
            const float RowZ = MenuBaseZ - (bRowSelected ? 2.2f : 0.0f);

            FVector4f Bounds(1.0f, 1.0f, 0.0f, 0.0f);
            if (FirstButtonTemplateOrd >= 0)
            {
                const FBgfMat2D RowMat = FBgfMat2D::FromNode(RowX, RowY, 0.0f, RowScale, RowScale, 0.0f, 0.0f);
                DrawSubtreeAt(
                    FirstButtonTemplateOrd,
                    RowMat,
                    RowOp01,
                    RowZ,
                    820000 + i * 256,
                    [&](int32 NodeOrd, FSubtreeNodeOut& FOut) -> bool
                    {
                        const FString& NN = Nodes[NodeOrd].Name;
                        if (NodeOrd == FirstButtonTemplateOrd ||
                            NN.Equals(TEXT("Frame"), ESearchCase::IgnoreCase) ||
                            NN.Equals(TEXT("Tab"), ESearchCase::IgnoreCase))
                        {
                            FOut.bForceShow = true;
                            return true;
                        }
                        if (NN.Equals(TEXT("InnerRed"), ESearchCase::IgnoreCase))
                        {
                            if (!Row.bIsHeading) return false;
                            FOut.bForceShow = true;
                            // Rich Fable II crimson leather interior (clearly lifted warm glow on active row)
                            FOut.bOverrideTint = true;
                            FOut.TintAmount = 0.88f;
                            FOut.TintColor = bRowSelected
                                ? FLinearColor(0.68f, 0.22f, 0.12f, 1.0f)
                                : FLinearColor(0.32f, 0.09f, 0.07f, 1.0f);
                            return true;
                        }
                        if (NN.Equals(TEXT("InnerBrown"), ESearchCase::IgnoreCase))
                        {
                            if (Row.bIsHeading) return false;
                            FOut.bForceShow = true;
                            FOut.bOverrideTint = true;
                            FOut.TintAmount = 0.88f;
                            FOut.TintColor = bRowSelected
                                ? FLinearColor(0.54f, 0.34f, 0.16f, 1.0f)
                                : FLinearColor(0.22f, 0.14f, 0.09f, 1.0f);
                            return true;
                        }
                        // Highlight active row border in warm burnished gold; unselected submenu rows use stock dark tint
                        if (NN.Equals(TEXT("LeftBorder"), ESearchCase::IgnoreCase) ||
                            NN.Equals(TEXT("BarBorder"), ESearchCase::IgnoreCase) ||
                            NN.Equals(TEXT("RightBorder"), ESearchCase::IgnoreCase))
                        {
                            FOut.bOverrideTint = true;
                            if (bRowSelected)
                            {
                                FOut.TintAmount = 0.65f;
                                FOut.TintColor = FLinearColor(1.0f, 0.86f, 0.44f, 1.0f);
                            }
                            else
                            {
                                FOut.TintAmount = 0.0f;
                                FOut.TintColor = FLinearColor::White;
                            }
                        }
                        else if (!Row.bIsHeading &&
                            (NN.Equals(TEXT("left"), ESearchCase::IgnoreCase) ||
                             NN.Equals(TEXT("bar"), ESearchCase::IgnoreCase) ||
                             NN.Equals(TEXT("right"), ESearchCase::IgnoreCase)))
                        {
                            FOut.bOverrideTint = true;
                            if (bRowSelected)
                            {
                                FOut.TintAmount = 0.55f;
                                FOut.TintColor = FLinearColor(1.0f, 0.84f, 0.42f, 1.0f);
                            }
                            else
                            {
                                FOut.TintAmount = 0.9f;
                                FOut.TintColor = FLinearColor(30.0f / 255.0f, 30.0f / 255.0f, 30.0f / 255.0f, 1.0f);
                            }
                        }
                        // Suppress text/stars/rating/highlight/Xbox-A/icon/lock slots owned by host text & bindings
                        if (NN.Equals(TEXT("Stars"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Star"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Rating"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Pip"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Dot"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Orb"), ESearchCase::IgnoreCase) ||
                            NN.Equals(TEXT("Title"), ESearchCase::IgnoreCase) ||
                            NN.Equals(TEXT("Icon"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Highlight"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("AButton"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Button_A"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Lock"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Keyhole"), ESearchCase::IgnoreCase) ||
                            NN.Contains(TEXT("Exclamation"), ESearchCase::IgnoreCase))
                        {
                            return false;
                        }
                        return true;
                    },
                    &Bounds);
            }

            // Emit crisp Fable II .bft row text (preserves authentic <exclamation.img> icon!)
            if (Fonts && Fonts->IsLoaded())
            {
                FString LabelText = Row.Label;
                if (Row.bIsFolder && !LabelText.EndsWith(TEXT(">")))
                {
                    LabelText += TEXT("  >");
                }
                FAlbionBgfTextParams RP;
                RP.Text = LabelText;
                RP.PointSize = bRowSelected ? 19 : 18;
                RP.HorzAlign = 0;
                RP.VertAlign = 1;
                RP.Color = bRowSelected
                    ? FLinearColor(1.0f, 0.98f, 0.84f, 1.0f)
                    : (Row.bIsEnabled ? FLinearColor(0.95f, 0.82f, 0.48f, 1.0f) : FLinearColor(0.55f, 0.52f, 0.45f, 1.0f));
                RP.Opacity01 = RowOp01;
                RP.SortZ = RowZ - 0.8f;
                RP.DocOrder = 850000 + i * 64;
                RP.bDropShadow = true;
                const float LabelLocalX = Row.bIsHeading ? -30.0f : -54.0f;
                const float M6[6] = { RowScale, 0.0f, RowX + LabelLocalX * RowScale, 0.0f, RowScale, RowY };
                const int32 Before = OutQuads.Num();
                Fonts->EmitTextQuads(RP, M6, BaseW, BaseH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
                EmittedTextQuads += (OutQuads.Num() - Before);
            }

            if (OutHitRects)
            {
                FAlbionBgfHitRect HR;
                HR.Kind = Overrides->bIsFrontEndMenu ? EAlbionBgfHitKind::FrontEndAction : EAlbionBgfHitKind::MenuRow;
                HR.Index = Row.RawRowIndex;
                HR.Extra = i;
                HR.ActionName = Row.ActionName;
                if (Bounds.Z > Bounds.X && Bounds.W > Bounds.Y)
                {
                    HR.MinX = Bounds.X; HR.MinY = Bounds.Y; HR.MaxX = Bounds.Z; HR.MaxY = Bounds.W;
                }
                else
                {
                    const float CX = 0.5f + ((RowX + 80.0f) / BaseW);
                    const float CY = 0.5f - (RowY / BaseH);
                    HR.MinX = CX - 0.16f; HR.MaxX = CX + 0.16f;
                    HR.MinY = CY - 0.036f; HR.MaxY = CY + 0.036f;
                }
                OutHitRects->Add(HR);
            }
        }
    }

    // Pass 3b: Live SpellAssigning blade inside Abilities Page4 (using screen's own SpellAssigning art & icons)
    if (Overrides && Overrides->SpellAssign.bActive && SpellAssigningOrdinal >= 0)
    {
        float M6[6];
        if (bHaveSpellAssignAnchor)
        {
            SpellAssignAnchorMat.ToArray6(M6);
        }
        else
        {
            M6[0] = 0.85f; M6[1] = 0.0f; M6[2] = 175.0f;
            M6[3] = 0.0f;  M6[4] = 0.85f; M6[5] = 0.0f;
        }
        if (M6[2] < -100.0f || M6[2] > 420.0f) M6[2] = 180.0f;
        if (FMath::Abs(M6[0]) < 0.1f) { M6[0] = 0.85f; M6[4] = 0.85f; }
        EmitSpellAssignWidget(
            SpellAssigningOrdinal,
            M6,
            LayerZBias - 28.0f,
            BaseW,
            BaseH,
            Overrides->SpellAssign,
            Fonts,
            ResolveTextureFn,
            OutQuads,
            EmittedTextQuads);
    }

    // Pass 4: Native Gameface Load Game 6-card fan from frontendmainmenu.bgf (Engine_FrontEndSaveCards.cs)
    if (Overrides && Overrides->bShowSaveCardsFan && Overrides->SaveCards.Num() > 0 && LoadGameOrd >= 0)
    {
        struct FCardPose { float X, Y, Z, RollZ; };
        static const FCardPose kFan[6] = {
            { -335.0f,   0.0f,  -10.0f,  0.4538f },
            { -200.0f,  38.0f,  -20.0f,  0.2094f },
            { -100.0f,  55.0f,  -40.0f,  0.0698f },
            {    0.0f,  52.0f,  -60.0f, -0.0698f },
            {  100.0f,  38.0f,  -80.0f, -0.2094f },
            {  200.0f,  -5.0f, -100.0f, -0.4538f },
        };
        static const FVector2f kLift[6] = {
            {  25.0f, 199.0f }, {   0.0f, 173.0f }, { -45.0f, 134.0f },
            { -34.0f, 118.0f }, {   0.0f, 136.0f }, {   0.0f, 170.0f }
        };

        const FVector2f PagePt = bHaveLoadGameAnchor ? LoadGameAnchorMat.TransformPoint(0.0f, 0.0f) : FVector2f(0.0f, 0.0f);
        const float FanBaseZ = LayerZBias - 60.0f;
        const int32 NumCards = FMath::Min(Overrides->SaveCards.Num(), 6);
        const int32 SelCard = FMath::Clamp(Overrides->ActiveSaveCardCursor, 0, NumCards - 1);
        const int32 BaseSlot = (6 - NumCards) / 2;
        const float FullMid = (kFan[0].X + kFan[5].X) * 0.5f;
        const float ShownMid = (kFan[BaseSlot].X + kFan[BaseSlot + NumCards - 1].X) * 0.5f;
        const float CentreOffX = FullMid - ShownMid;

        // Draw loadgame Background tint cleanly over dimmed menu
        TArray<int32> BgMatches;
        FindNodesMatchingSuffix(TEXT("loadgame.Background"), BgMatches);
        if (BgMatches.Num() > 0)
        {
            const FBgfMat2D BgMat = FBgfMat2D::FromNode(PagePt.X, PagePt.Y, 0.0f, 16.0f, 9.0f, 0.0f, 0.0f);
            DrawSubtreeAt(BgMatches[0], BgMat, 0.72f, FanBaseZ + 20.0f, 900000,
                [&](int32 NodeOrd, FSubtreeNodeOut& FOut) { if (NodeOrd == BgMatches[0]) FOut.bForceShow = true; return true; }, nullptr);
        }

        for (int32 c = 0; c < NumCards; ++c)
        {
            const int32 Slot = FMath::Clamp(BaseSlot + c, 0, 5);
            const FString CardSuffix = FString::Printf(TEXT("loadgame.Group.Card%d"), Slot + 1);
            TArray<int32> CardMatches;
            FindNodesMatchingSuffix(CardSuffix, CardMatches);
            if (CardMatches.Num() == 0)
            {
                FindNodesMatchingSuffix(FString::Printf(TEXT("Card%d"), Slot + 1), CardMatches);
            }
            if (CardMatches.Num() == 0) continue;

            const bool bSel = (c == SelCard);
            const float CX = PagePt.X + 44.0f + CentreOffX + kFan[Slot].X + (bSel ? 0.0f : kLift[Slot].X * 0.20f);
            const float CY = PagePt.Y - 3.0f + kFan[Slot].Y + (bSel ? 65.0f : -20.0f);
            const float CZ = bSel ? (FanBaseZ - 30.0f) : (FanBaseZ + kFan[Slot].Z * 0.1f);
            const float Scale = bSel ? 0.78f : 0.65f;
            const float Roll = bSel ? 0.0f : kFan[Slot].RollZ;
            const FAlbionBgfSaveCardInput& CardData = Overrides->SaveCards[c];

            FVector4f CardBounds(1.0f, 1.0f, 0.0f, 0.0f);
            const FBgfMat2D CardMat = FBgfMat2D::FromNode(CX, CY, Roll, Scale, Scale, 0.0f, 0.0f);
            const int32 CardRootOrd = CardMatches[0];
            DrawSubtreeAt(
                CardRootOrd,
                CardMat,
                bSel ? 1.0f : 0.85f,
                CZ,
                910000 + c * 512,
                [&](int32 NodeOrd, FSubtreeNodeOut& FOut) -> bool
                {
                    if (NodeOrd == CardRootOrd) FOut.bForceShow = true;
                    if (!CardData.PortraitTexPath.IsEmpty() &&
                        Nodes[NodeOrd].Name.Equals(TEXT("screenshot"), ESearchCase::IgnoreCase))
                    {
                        FOut.bForceShow = true;
                        FOut.OverrideTex = CardData.PortraitTexPath;
                    }
                    return true;
                },
                &CardBounds);

            if (OutHitRects && CardBounds.Z > CardBounds.X && CardBounds.W > CardBounds.Y)
            {
                FAlbionBgfHitRect HR;
                HR.Kind = EAlbionBgfHitKind::SaveCard;
                HR.Index = CardData.Index;
                HR.Extra = c;
                HR.ActionName = FString::Printf(TEXT("LoadSave:%d"), CardData.Index);
                HR.MinX = CardBounds.X; HR.MinY = CardBounds.Y; HR.MaxX = CardBounds.Z; HR.MaxY = CardBounds.W;
                OutHitRects->Add(HR);
            }
        }

        // Draw selected save card description using authentic .bft bitmap font
        if (Fonts && Fonts->IsLoaded())
        {
            const FAlbionBgfSaveCardInput& ActiveCard = Overrides->SaveCards[SelCard];
            const FString Desc = FString::Printf(TEXT("Save #%d: %s"), ActiveCard.Index + 1, *ActiveCard.Description);
            FAlbionBgfTextParams DP;
            DP.Text = Desc;
            DP.PointSize = 20;
            DP.HorzAlign = 1;
            DP.VertAlign = 1;
            DP.WrapMode = 1;
            DP.BoxWidth = 540.0f;
            DP.BoxHeight = 96.0f;
            DP.Color = FLinearColor(1.0f, 0.94f, 0.72f, 1.0f);
            DP.Opacity01 = 1.0f;
            DP.SortZ = FanBaseZ - 35.0f;
            DP.DocOrder = 950000;
            DP.bDropShadow = true;
            const float M6[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, -245.0f };
            const int32 Before = OutQuads.Num();
            Fonts->EmitTextQuads(DP, M6, BaseW, BaseH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
            EmittedTextQuads += (OutQuads.Num() - Before);
        }
    }

    // Pass 4b: Native Gameface Boy/Girl Gender Choice Cards from frontendmainmenu.bgf (Engine_FrontEndCardChoice.cs)
    if (Overrides && Overrides->bShowChooseCard)
    {
        TArray<int32> BgM, BoyM, GirlM;
        FindNodesMatchingSuffix(TEXT("choosecard.Background"), BgM);
        FindNodesMatchingSuffix(TEXT("choosecard.Boy"), BoyM);
        FindNodesMatchingSuffix(TEXT("choosecard.Girl"), GirlM);
        const float CardBaseZ = LayerZBias - 65.0f;
        if (BgM.Num() > 0)
        {
            const FBgfMat2D BgMat = FBgfMat2D::FromNode(0.0f, 0.0f, 0.0f, 16.0f, 9.0f, 0.0f, 0.0f);
            DrawSubtreeAt(BgM[0], BgMat, 0.70f, CardBaseZ + 20.0f, 905000,
                [&](int32 NodeOrd, FSubtreeNodeOut& FOut) { if (NodeOrd == BgM[0]) FOut.bForceShow = true; return true; }, nullptr);
        }

        // Exact Engine_FrontEndCardChoice.Poses[Choice] (0=Neither, 1=Boy, 2=Girl)
        struct FGenderPose { float X, Y, Roll, Scale; };
        static const FGenderPose kPoses[3][2] = {
            { { -168.0f, 10.0f,  0.1745f, 0.78f }, { 139.0f, 10.0f, -0.1222f, 0.78f } },
            { { -148.0f, 22.0f,  0.1745f, 0.98f }, { 139.0f,  0.0f, -0.1222f, 0.74f } },
            { { -168.0f,  0.0f,  0.1745f, 0.74f }, { 108.0f, 22.0f, -0.1745f, 0.98f } }
        };
        const int32 Choice = FMath::Clamp(Overrides->ChooseCardChoice, 0, 2);
        const int32 CardOrds[2] = { BoyM.Num() > 0 ? BoyM[0] : -1, GirlM.Num() > 0 ? GirlM[0] : -1 };
        const TCHAR* CardActions[2] = { TEXT("New Game"), TEXT("New Game Female") };
        for (int32 side = 0; side < 2; ++side)
        {
            if (CardOrds[side] < 0) continue;
            const FGenderPose& P = kPoses[Choice][side];
            const bool bRaised = (Choice == (side + 1));
            FVector4f CardBounds(1.0f, 1.0f, 0.0f, 0.0f);
            const FBgfMat2D CMat = FBgfMat2D::FromNode(P.X, P.Y, P.Roll, P.Scale, P.Scale, 0.0f, 0.0f);
            DrawSubtreeAt(
                CardOrds[side], CMat, bRaised ? 1.0f : 0.82f,
                bRaised ? (CardBaseZ - 25.0f) : (CardBaseZ - 5.0f),
                915000 + side * 512,
                [&](int32 NodeOrd, FSubtreeNodeOut& FOut) -> bool
                {
                    if (NodeOrd == CardOrds[side]) FOut.bForceShow = true;
                    return true;
                },
                &CardBounds);
            if (OutHitRects && CardBounds.Z > CardBounds.X && CardBounds.W > CardBounds.Y)
            {
                FAlbionBgfHitRect HR;
                HR.Kind = EAlbionBgfHitKind::GenderCard;
                HR.Index = side + 1;
                HR.ActionName = CardActions[side];
                HR.MinX = CardBounds.X; HR.MinY = CardBounds.Y; HR.MaxX = CardBounds.Z; HR.MaxY = CardBounds.W;
                OutHitRects->Add(HR);
            }
        }
        if (Fonts && Fonts->IsLoaded())
        {
            const FString Prompt = (Choice == 0)
                ? TEXT("Choose Your Hero   [A]/[D] Select Boy or Girl")
                : (Choice == 1 ? TEXT("Boy   <a_img> Begin   <b_img> Back") : TEXT("Girl   <a_img> Begin   <b_img> Back"));
            FAlbionBgfTextParams CP;
            CP.Text = Prompt;
            CP.PointSize = 20;
            CP.HorzAlign = 1;
            CP.VertAlign = 1;
            CP.Color = FLinearColor(1.0f, 0.94f, 0.72f, 1.0f);
            CP.Opacity01 = 1.0f;
            CP.SortZ = CardBaseZ - 35.0f;
            CP.DocOrder = 955000;
            CP.bDropShadow = true;
            const float M6[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, -255.0f };
            const int32 Before = OutQuads.Num();
            Fonts->EmitTextQuads(CP, M6, BaseW, BaseH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
            EmittedTextQuads += (OutQuads.Num() - Before);
        }
    }

    // Emit recorded Options interactive slider/pickbox hit rects + native book chrome hit targets
    if (Overrides && OutHitRects)
    {
        if (Overrides->InteractiveOptionsPageIdx >= 0)
        {
            for (const TPair<int32, FVector4f>& KV : OptRowNormBounds)
            {
                const int32 RowIdx = KV.Key;
                const bool bIsSlider = Overrides->InteractiveOptionsRowIsSlider.IsValidIndex(RowIdx) &&
                                       Overrides->InteractiveOptionsRowIsSlider[RowIdx];
                FAlbionBgfHitRect HR;
                HR.Kind = bIsSlider ? EAlbionBgfHitKind::OptionsSlider : EAlbionBgfHitKind::OptionsRow;
                HR.Index = RowIdx;
                HR.Extra = Overrides->InteractiveOptionsPageIdx;
                HR.MinX = KV.Value.X; HR.MinY = KV.Value.Y; HR.MaxX = KV.Value.Z; HR.MaxY = KV.Value.W;
                OutHitRects->Add(HR);
            }
        }
        if (Overrides->bEmitBackButtonHit)
        {
            // Native bottom-left "[C] Back" pill on ExpandableMenu
            FAlbionBgfHitRect BackHR;
            BackHR.Kind = EAlbionBgfHitKind::PauseBack;
            BackHR.MinX = 0.15f; BackHR.MaxX = 0.34f;
            BackHR.MinY = 0.81f; BackHR.MaxY = 0.91f;
            OutHitRects->Add(BackHR);
        }
        if (Overrides->bEmitPageFlipHits)
        {
            // Native bottom-right "< 1 / 2 >" page-flip arrows
            FAlbionBgfHitRect PrevHR;
            PrevHR.Kind = EAlbionBgfHitKind::BookPageFlip;
            PrevHR.Index = -1;
            PrevHR.MinX = 0.56f; PrevHR.MaxX = 0.65f;
            PrevHR.MinY = 0.84f; PrevHR.MaxY = 0.93f;
            OutHitRects->Add(PrevHR);

            FAlbionBgfHitRect NextHR;
            NextHR.Kind = EAlbionBgfHitKind::BookPageFlip;
            NextHR.Index = 1;
            NextHR.MinX = 0.65f; NextHR.MaxX = 0.74f;
            NextHR.MinY = 0.84f; NextHR.MaxY = 0.93f;
            OutHitRects->Add(NextHR);
        }
        if (Overrides->bEmitOptionsActionHits)
        {
            // Native Options right-page "Cancel [C]" (left) and "Accept [E]" (right)
            FAlbionBgfHitRect CancelHR;
            CancelHR.Kind = EAlbionBgfHitKind::OptionsAction;
            CancelHR.Index = 37;
            CancelHR.MinX = 0.50f; CancelHR.MaxX = 0.64f;
            CancelHR.MinY = 0.82f; CancelHR.MaxY = 0.92f;
            OutHitRects->Add(CancelHR);

            FAlbionBgfHitRect AcceptHR;
            AcceptHR.Kind = EAlbionBgfHitKind::OptionsAction;
            AcceptHR.Index = 36;
            AcceptHR.MinX = 0.66f; AcceptHR.MaxX = 0.82f;
            AcceptHR.MinY = 0.82f; AcceptHR.MaxY = 0.92f;
            OutHitRects->Add(AcceptHR);
        }
        if (Overrides->bEmitTitleStartHit)
        {
            FAlbionBgfHitRect TitleHR;
            TitleHR.Kind = EAlbionBgfHitKind::TitleStart;
            TitleHR.MinX = 0.0f; TitleHR.MaxX = 1.0f;
            TitleHR.MinY = 0.0f; TitleHR.MaxY = 1.0f;
            OutHitRects->Add(TitleHR);
        }
    }

    // Optional authentic .bft footer PC prompt strip (never overlaps book content)
    if (Overrides && !Overrides->FooterPromptText.IsEmpty() && Overrides->FooterOpacity > 0.01f && Fonts && Fonts->IsLoaded())
    {
        FAlbionBgfTextParams FP;
        FP.Text = Overrides->FooterPromptText;
        FP.PointSize = 15;
        FP.HorzAlign = 1;
        FP.VertAlign = 1;
        FP.Color = FLinearColor(0.96f, 0.89f, 0.68f, 1.0f);
        FP.Opacity01 = 0.96f * FMath::Clamp(Overrides->FooterOpacity, 0.0f, 1.0f);
        FP.bDropShadow = true; // stays legible over the bright winter painting
        FP.SortZ = LayerZBias - 90.0f;
        FP.DocOrder = 990000;
        const float M6[6] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, -334.0f };
        const int32 Before = OutQuads.Num();
        Fonts->EmitTextQuads(FP, M6, BaseW, BaseH, false, FVector4f::Zero(), ResolveTextureFn, OutQuads);
        EmittedTextQuads += (OutQuads.Num() - Before);
    }

    OutQuads.Sort([](const FAlbionBgfDrawQuad& A, const FAlbionBgfDrawQuad& B)
    {
        if (!FMath::IsNearlyEqual(A.SortZ, B.SortZ, 0.05f))
        {
            return A.SortZ > B.SortZ;
        }
        return A.DocOrder < B.DocOrder;
    });

    if (OutTextQuads) *OutTextQuads = EmittedTextQuads;
    if (OutToldApplied) *OutToldApplied = ToldCount;
}

// ============================= FAlbionBgfToldStore =============================

void FAlbionBgfToldStore::Reset()
{
    GlobalSequence = 0;
    TotalStatements = 0;
    TotalTexts = 0;
    HeadlessByAddr.Reset();
    States.Reset();
}

FString FAlbionBgfToldStore::NormalizeBgfPath(const FString& RawPath)
{
    FString S = RawPath;
    S.ReplaceInline(TEXT("\\"), TEXT("/"));
    int32 Colon = INDEX_NONE;
    if (S.FindChar(TEXT(':'), Colon) && Colon > 0)
    {
        int32 Slash = INDEX_NONE;
        if (!S.FindChar(TEXT('/'), Slash) || Colon < Slash)
        {
            S = S.Mid(Colon + 1);
            while (S.StartsWith(TEXT("/"))) S.RightChopInline(1);
        }
    }
    if (S.StartsWith(TEXT("data/"), ESearchCase::IgnoreCase))
    {
        S.RightChopInline(5);
    }
    return S.ToLower();
}

TSharedPtr<FAlbionBgfPresentation> FAlbionBgfToldStore::GetOrLoadPresentation(
    const FAlbionBnkFileSystem& BnkFs, const FString& NameOrPath)
{
    const FString Key = NormalizeBgfPath(NameOrPath);
    if (Key.IsEmpty()) return nullptr;
    if (TSharedPtr<FAlbionBgfPresentation>* Found = DocCache.Find(Key))
    {
        return *Found;
    }
    const FString ReqStem = FPaths::GetBaseFilename(Key).ToLower();
    if (!ReqStem.IsEmpty())
    {
        if (TSharedPtr<FAlbionBgfPresentation>* FoundByStem = DocCache.Find(ReqStem))
        {
            DocCache.Add(Key, *FoundByStem);
            return *FoundByStem;
        }
    }

    TSharedPtr<FAlbionBgfPresentation> Doc = MakeShared<FAlbionBgfPresentation>();
    if (!Doc->LoadFromBnk(BnkFs, Key))
    {
        DocCache.Add(Key, nullptr);
        return nullptr;
    }
    DocCache.Add(Key, Doc);
    const FString StemKey = FPaths::GetBaseFilename(Doc->GetSourcePath()).ToLower();
    if (!StemKey.IsEmpty() && !DocCache.Contains(StemKey))
    {
        DocCache.Add(StemKey, Doc);
    }
    return Doc;
}

FAlbionBgfToldStore::FHeadlessPresentation* FAlbionBgfToldStore::GetOrResolveHeadless(
    const FAlbionHostBridge& Bridge, const FAlbionBnkFileSystem& BnkFs, uint32 Presentation, uint32 Serial)
{
    if (FHeadlessPresentation* Existing = HeadlessByAddr.Find(Presentation))
    {
        if (Existing->Serial == Serial)
        {
            return Existing;
        }
    }

    FString RawFile;
    if (!Bridge.TryGetToldHeadlessFile(Presentation, Serial, RawFile))
    {
        return nullptr;
    }

    FHeadlessPresentation NewHeld;
    NewHeld.Serial = Serial;
    NewHeld.FilePath = NormalizeBgfPath(RawFile);
    NewHeld.Doc = GetOrLoadPresentation(BnkFs, NewHeld.FilePath);
    UE_LOG(LogAlbionHost, Display, TEXT("[BgfTold] Bound headless pres 0x%08X serial=%u -> '%s' (loaded=%d)"),
        Presentation, Serial, *NewHeld.FilePath, NewHeld.Doc.IsValid() ? 1 : 0);
    return &HeadlessByAddr.Add(Presentation, MoveTemp(NewHeld));
}

bool FAlbionBgfToldStore::EnsureMade(
    const FAlbionHostBridge& Bridge, uint32 Presentation, FHeadlessPresentation& Held, uint32 Id, FHeadlessEntry& OutEntry)
{
    constexpr uint32 MaxIds = 1u << 18;
    while (static_cast<uint32>(Held.Made.Num()) < Id && static_cast<uint32>(Held.Made.Num()) < MaxIds)
    {
        const uint32 NextId = static_cast<uint32>(Held.Made.Num()) + 1u;
        uint32 ParentId = 0u, NameHash = 0u;
        FHeadlessEntry Entry;
        if (Bridge.TryGetToldHeadlessElement(Presentation, Held.Serial, NextId, ParentId, NameHash))
        {
            const uint64 PairKey = (static_cast<uint64>(ParentId) << 32) | static_cast<uint64>(NameHash);
            int32& CountRef = Held.SameName.FindOrAdd(PairKey);
            Entry.ParentId = ParentId;
            Entry.NameHash = NameHash;
            Entry.Rank = CountRef++;
        }
        Held.Made.Add(Entry);
    }

    if (Id == 0u || Id > static_cast<uint32>(Held.Made.Num())) return false;
    OutEntry = Held.Made[static_cast<int32>(Id - 1u)];
    return OutEntry.Rank >= 0;
}

int32 FAlbionBgfToldStore::ResolveHeadlessOrdinal(
    const FAlbionHostBridge& Bridge, uint32 Presentation, FHeadlessPresentation& Held, uint32 Id, int32 Depth)
{
    if (Id == 0u) return 0;
    if (const int32* Known = Held.Ordinals.Find(Id)) return *Known;
    if (Depth > 256 || !Held.Doc.IsValid()) return -1;

    FHeadlessEntry Entry;
    if (!EnsureMade(Bridge, Presentation, Held, Id, Entry)) return -1;

    const int32 ParentOrd = ResolveHeadlessOrdinal(Bridge, Presentation, Held, Entry.ParentId, Depth + 1);
    int32 Found = -1;
    if (ParentOrd >= 0)
    {
        if (Entry.ParentId == 0u && Held.Doc->GetRootNameHash() == Entry.NameHash)
        {
            Found = 0;
        }
        else
        {
            Found = Held.Doc->FindChildByHash(ParentOrd, Entry.NameHash, Entry.Rank);
        }
    }
    if (Found >= 0)
    {
        Held.Ordinals.Add(Id, Found);
    }
    return Found;
}

bool FAlbionBgfToldStore::ResolveKey(
    const FAlbionHostBridge& Bridge,
    const FAlbionBnkFileSystem& BnkFs,
    uint32 Presentation,
    uint32 RootOrSerial,
    uint32 OrdinalWord,
    bool bTimelineOwner,
    uint32& OutRootHash,
    uint32& OutSerial,
    FString& OutFile,
    int32& OutOrdinal)
{
    OutRootHash = 0u;
    OutSerial = 0u;
    OutFile.Reset();
    OutOrdinal = -1;

    if ((OrdinalWord & kHeadlessOrdinalFlag) == 0u)
    {
        OutRootHash = RootOrSerial;
        OutOrdinal = static_cast<int32>(OrdinalWord);
        return OutOrdinal >= 0;
    }

    FHeadlessPresentation* Held = GetOrResolveHeadless(Bridge, BnkFs, Presentation, RootOrSerial);
    if (!Held || !Held->Doc.IsValid() || Held->Doc->GetElementCount() == 0)
    {
        return false;
    }

    const uint32 Id = OrdinalWord & ~kHeadlessOrdinalFlag;
    int32 Found = ResolveHeadlessOrdinal(Bridge, Presentation, *Held, Id, 0);
    if (Found >= 0 && bTimelineOwner)
    {
        Found = Held->Doc->ClimbToComponent(Found);
    }
    if (Found < 0) return false;

    OutRootHash = Held->Doc->GetRootNameHash();
    OutSerial = RootOrSerial;
    OutFile = Held->FilePath;
    OutOrdinal = Found;
    return true;
}

FAlbionBgfToldStore::FPresentationState& FAlbionBgfToldStore::GetOrResetState(
    uint32 Presentation, uint32 RootHash, uint32 Serial, const FString& FilePath, double NowSeconds)
{
    FPresentationState* Existing = States.Find(Presentation);
    if (!Existing || Existing->RootHash != RootHash || (Serial != 0u && Existing->Serial != 0u && Existing->Serial != Serial))
    {
        FPresentationState Fresh;
        Fresh.PresentationAddr = Presentation;
        Fresh.RootHash = RootHash;
        Fresh.Serial = Serial;
        Fresh.SourceFile = FilePath;
        Fresh.FirstSeenSec = NowSeconds;
        return States.Add(Presentation, MoveTemp(Fresh));
    }
    if (Serial != 0u) Existing->Serial = Serial;
    if (Existing->SourceFile.IsEmpty() && !FilePath.IsEmpty()) Existing->SourceFile = FilePath;
    return *Existing;
}

void FAlbionBgfToldStore::Pump(const FAlbionHostBridge& Bridge, const FAlbionBnkFileSystem& BnkFs, double NowSeconds)
{
    if (!Bridge.IsGuestUp() || !BnkFs.IsMounted()) return;

    TArray<FAlbionToldStatement> Stmts;
    if (Bridge.TakeToldStatements(Stmts) > 0u)
    {
        TotalStatements += static_cast<uint64>(Stmts.Num());
        for (const FAlbionToldStatement& S : Stmts)
        {
            uint32 RootHash = 0u, Serial = 0u;
            FString FilePath;
            int32 Ord = -1;
            const bool bTimelineOwner = (S.Kind == 1u || S.Kind == 2u);
            if (!ResolveKey(Bridge, BnkFs, S.Presentation, S.RootOrSerial, S.OrdinalWord, bTimelineOwner,
                RootHash, Serial, FilePath, Ord))
            {
                continue;
            }
            FPresentationState& St = GetOrResetState(S.Presentation, RootHash, Serial, FilePath, NowSeconds);
            const uint64 Seq = ++GlobalSequence;
            switch (S.Kind)
            {
                case 1u: // GotoSlide
                {
                    FToldSlide& TS = St.SlidesByOrdinal.FindOrAdd(Ord);
                    if (TS.Slide != static_cast<int32>(S.A) || TS.Sequence == 0u)
                    {
                        TS.EnteredAtSec = NowSeconds;
                    }
                    TS.Slide = static_cast<int32>(S.A);
                    TS.Sequence = Seq;
                    break;
                }
                case 2u: // Paused
                {
                    FToldSlide& TS = St.SlidesByOrdinal.FindOrAdd(Ord);
                    TS.bHasPaused = true;
                    TS.bPaused = (S.A != 0u);
                    TS.PauseSequence = Seq;
                    break;
                }
                case 3u: // Attribute write
                {
                    St.AttrsByOrdinal.FindOrAdd(Ord).Add(S.A, S.B);
                    break;
                }
                case 4u: // Active
                {
                    St.ActiveByOrdinal.Add(Ord, S.A != 0u);
                    break;
                }
                case 5u: // Texture
                {
                    St.TexturesByOrdinal.Add(Ord, S.A);
                    break;
                }
                default:
                    break;
            }
        }
    }

    TArray<FAlbionToldText> Texts;
    if (Bridge.TakeToldTexts(Texts) > 0u)
    {
        TotalTexts += static_cast<uint64>(Texts.Num());
        for (const FAlbionToldText& T : Texts)
        {
            uint32 RootHash = 0u, Serial = 0u;
            FString FilePath;
            int32 Ord = -1;
            if (!ResolveKey(Bridge, BnkFs, T.Presentation, T.RootOrSerial, T.OrdinalWord, false,
                RootHash, Serial, FilePath, Ord))
            {
                continue;
            }
            FPresentationState& St = GetOrResetState(T.Presentation, RootHash, Serial, FilePath, NowSeconds);
            St.TextsByOrdinal.Add(Ord, T.Text);
        }
    }
}

const FAlbionBgfToldStore::FPresentationState* FAlbionBgfToldStore::FindStateByStem(const FString& Stem) const
{
    for (const TPair<uint32, FPresentationState>& KV : States)
    {
        if (FPaths::GetBaseFilename(KV.Value.SourceFile).Equals(Stem, ESearchCase::IgnoreCase))
        {
            return &KV.Value;
        }
    }
    return nullptr;
}

uint32 FAlbionBgfToldStore::FindPresentationAddrByStem(const FString& Stem) const
{
    if (const FPresentationState* St = FindStateByStem(Stem))
    {
        return St->PresentationAddr;
    }
    return 0u;
}

int32 FAlbionBgfPresentation::FindSlideIndexByName(const FString& OwnerSuffix, const FString& SlideName) const
{
    if (!bLoaded || OwnerSuffix.IsEmpty() || SlideName.IsEmpty()) return 0;
    TArray<int32> Owners;
    FindNodesMatchingSuffix(OwnerSuffix, Owners);
    for (int32 Owner : Owners)
    {
        if (const TArray<int32>* Owned = NonMasterSlidesByOwner.Find(Owner))
        {
            for (int32 i = 0; i < Owned->Num(); ++i)
            {
                const int32 SlideIdx = (*Owned)[i];
                if (Slides.IsValidIndex(SlideIdx) && Slides[SlideIdx].Name.Equals(SlideName, ESearchCase::IgnoreCase))
                {
                    return i + 1;
                }
            }
        }
    }
    return 0;
}

int32 FAlbionBgfPresentation::FindMessageBoxTextSize(const FString& Body, const FAlbionBitmapFontLibrary& Fonts) const
{
    constexpr int32 LastSize = 6;
    if (!Fonts.IsLoaded())
    {
        const int32 Length = Body.Len();
        return Length <= 40 ? 1 : Length <= 90 ? 2 : Length <= 160 ? 3 :
            Length <= 260 ? 4 : Length <= 400 ? 5 : LastSize;
    }

    for (int32 Size = 1; Size <= LastSize; ++Size)
    {
        TArray<int32> Matches;
        FindNodesMatchingSuffix(FString::Printf(TEXT("MessageBox.MessageText%d"), Size), Matches);
        if (Matches.IsEmpty()) continue;

        const FTextInfo& Text = Nodes[Matches[0]].Text;
        if (!Text.bHasText || Text.BoxHeight <= 0.0f) continue;

        FAlbionBgfTextParams Params;
        Params.Text = Body;
        Params.PointSize = Text.PointSize > 0 ? Text.PointSize : 18;
        Params.WrapMode = Text.WrapMode;
        Params.BoxWidth = Text.BoxWidth;
        Params.BoxHeight = Text.BoxHeight;

        float Width = 0.0f;
        float Height = 0.0f;
        int32 LineCount = 0;
        Fonts.MeasureText(Params, Width, Height, LineCount);
        if (Height <= Text.BoxHeight) return Size;
    }
    return LastSize;
}

FString FAlbionBgfPresentation::FindFirstNonEmptyToldText(
    const FAlbionBgfToldStore* ToldStore,
    uint32 PresentationAddr,
    const TArray<FString>& Suffixes) const
{
    if (!bLoaded || !ToldStore || PresentationAddr == 0u) return FString();
    const FAlbionBgfToldStore::FPresentationState* Told = ToldStore->FindState(PresentationAddr);
    if (!Told) return FString();
    TArray<int32> Matches;
    for (const FString& Suf : Suffixes)
    {
        FindNodesMatchingSuffix(Suf, Matches);
        for (int32 Ord : Matches)
        {
            if (const FString* Txt = Told->TextsByOrdinal.Find(Ord))
            {
                if (!Txt->TrimStartAndEnd().IsEmpty())
                {
                    return *Txt;
                }
            }
        }
    }
    return FString();
}
