#include "AlbionAssetExporter.h"
#include "AlbionAnimDecoder.h"
#include "AlbionAssetDecoders.h"
#include "AlbionBnkFileSystem.h"
#include "AlbionHostBridge.h"
#include "AlbionTexDecoder.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

THIRD_PARTY_INCLUDES_START
#include <zlib.h>
THIRD_PARTY_INCLUDES_END

namespace
{
    // -------------------------------------------------------------------------
    // Path sanitization & relative URI helpers
    // -------------------------------------------------------------------------
    FString SanitizeRelativeAssetPath(const FString& VirtualPath, const FString& NewExt)
    {
        FString P = FAlbionBnkFileSystem::NormalizeVirtualPath(VirtualPath);
        P.ReplaceInline(TEXT("\\"), TEXT("/"));
        while (P.StartsWith(TEXT("/"))) P.RightChopInline(1);

        // Replace any characters unsafe for Windows filenames
        FString Clean;
        Clean.Reserve(P.Len() + NewExt.Len());
        for (TCHAR C : P)
        {
            if (C == TEXT(':') || C == TEXT('*') || C == TEXT('?') || C == TEXT('"') ||
                C == TEXT('<') || C == TEXT('>') || C == TEXT('|'))
            {
                Clean.AppendChar(TEXT('_'));
            }
            else
            {
                Clean.AppendChar(C);
            }
        }

        const int32 DotIdx = Clean.Find(TEXT("."), ESearchCase::IgnoreCase, ESearchDir::FromEnd);
        const int32 SlashIdx = Clean.Find(TEXT("/"), ESearchCase::IgnoreCase, ESearchDir::FromEnd);
        if (DotIdx != INDEX_NONE && DotIdx > SlashIdx)
        {
            Clean = Clean.Left(DotIdx);
        }
        return Clean + NewExt;
    }

    FString ComputeRelativeUri(const FString& FromFileAbs, const FString& ToFileAbs)
    {
        FString FromDir = FPaths::GetPath(FromFileAbs);
        if (!FromDir.EndsWith(TEXT("/")) && !FromDir.EndsWith(TEXT("\\")))
        {
            FromDir += TEXT("/");
        }
        FString Rel = ToFileAbs;
        FPaths::MakePathRelativeTo(Rel, *FromDir);
        Rel.ReplaceInline(TEXT("\\"), TEXT("/"));
        Rel.ReplaceInline(TEXT(" "), TEXT("%20"));
        return Rel;
    }

    // -------------------------------------------------------------------------
    // Software BC1/BC3/BC4/BC5 -> RGBA8 decompression + PNG encoding via zlib
    // -------------------------------------------------------------------------
    void DecodeBc4Block(const uint8* Src, uint8 Out4x4[16])
    {
        const uint8 A0 = Src[0];
        const uint8 A1 = Src[1];
        uint8 Pal[8];
        Pal[0] = A0;
        Pal[1] = A1;
        if (A0 > A1)
        {
            Pal[2] = static_cast<uint8>((6 * A0 + 1 * A1 + 3) / 7);
            Pal[3] = static_cast<uint8>((5 * A0 + 2 * A1 + 3) / 7);
            Pal[4] = static_cast<uint8>((4 * A0 + 3 * A1 + 3) / 7);
            Pal[5] = static_cast<uint8>((3 * A0 + 4 * A1 + 3) / 7);
            Pal[6] = static_cast<uint8>((2 * A0 + 5 * A1 + 3) / 7);
            Pal[7] = static_cast<uint8>((1 * A0 + 6 * A1 + 3) / 7);
        }
        else
        {
            Pal[2] = static_cast<uint8>((4 * A0 + 1 * A1 + 2) / 5);
            Pal[3] = static_cast<uint8>((3 * A0 + 2 * A1 + 2) / 5);
            Pal[4] = static_cast<uint8>((2 * A0 + 3 * A1 + 2) / 5);
            Pal[5] = static_cast<uint8>((1 * A0 + 4 * A1 + 2) / 5);
            Pal[6] = 0;
            Pal[7] = 255;
        }

        uint64 Bits = 0;
        for (int32 i = 0; i < 6; ++i)
        {
            Bits |= static_cast<uint64>(Src[2 + i]) << (8 * i);
        }
        for (int32 i = 0; i < 16; ++i)
        {
            Out4x4[i] = Pal[(Bits >> (3 * i)) & 7u];
        }
    }

    void DecodeBc1ColorBlock4(const uint8* Src, uint8 OutRgb[16][3])
    {
        const uint16 C0 = static_cast<uint16>(Src[0]) | (static_cast<uint16>(Src[1]) << 8);
        const uint16 C1 = static_cast<uint16>(Src[2]) | (static_cast<uint16>(Src[3]) << 8);
        uint8 Pal[4][3];
        Pal[0][0] = static_cast<uint8>((((C0 >> 11) & 31) * 255 + 15) / 31);
        Pal[0][1] = static_cast<uint8>((((C0 >> 5) & 63) * 255 + 31) / 63);
        Pal[0][2] = static_cast<uint8>(((C0 & 31) * 255 + 15) / 31);
        Pal[1][0] = static_cast<uint8>((((C1 >> 11) & 31) * 255 + 15) / 31);
        Pal[1][1] = static_cast<uint8>((((C1 >> 5) & 63) * 255 + 31) / 63);
        Pal[1][2] = static_cast<uint8>(((C1 & 31) * 255 + 15) / 31);
        for (int32 c = 0; c < 3; ++c)
        {
            Pal[2][c] = static_cast<uint8>((2 * Pal[0][c] + Pal[1][c] + 1) / 3);
            Pal[3][c] = static_cast<uint8>((Pal[0][c] + 2 * Pal[1][c] + 1) / 3);
        }
        const uint32 Idx = static_cast<uint32>(Src[4]) |
            (static_cast<uint32>(Src[5]) << 8) |
            (static_cast<uint32>(Src[6]) << 16) |
            (static_cast<uint32>(Src[7]) << 24);
        for (int32 i = 0; i < 16; ++i)
        {
            const uint32 Code = (Idx >> (2 * i)) & 3u;
            OutRgb[i][0] = Pal[Code][0];
            OutRgb[i][1] = Pal[Code][1];
            OutRgb[i][2] = Pal[Code][2];
        }
    }

    bool DecodeTextureMip0ToRgba8(const FAlbionDecodedTexture& Tex, TArray<uint8>& OutRgba, FString& OutError)
    {
        if (Tex.Mips.Num() == 0 || Tex.Width <= 0 || Tex.Height <= 0)
        {
            OutError = TEXT("Texture has no mip 0 data");
            return false;
        }
        const FAlbionDecodedMip& M0 = Tex.Mips[0];
        const int32 W = M0.Width;
        const int32 H = M0.Height;
        if (W <= 0 || H <= 0 || M0.Bytes.Num() == 0)
        {
            OutError = TEXT("Empty mip 0");
            return false;
        }

        const int32 PixelCount = W * H;
        OutRgba.SetNumUninitialized(PixelCount * 4);

        if (Tex.Format == EAlbionTexFormat::BGRA8)
        {
            if (M0.Bytes.Num() < PixelCount * 4)
            {
                OutError = TEXT("BGRA8 mip truncated");
                return false;
            }
            const uint8* S = M0.Bytes.GetData();
            uint8* D = OutRgba.GetData();
            for (int32 i = 0; i < PixelCount; ++i)
            {
                D[i * 4 + 0] = S[i * 4 + 2];
                D[i * 4 + 1] = S[i * 4 + 1];
                D[i * 4 + 2] = S[i * 4 + 0];
                D[i * 4 + 3] = S[i * 4 + 3];
            }
            return true;
        }

        if (Tex.Format == EAlbionTexFormat::BC1)
        {
            TArray<uint8> Bgra;
            bool bTrans = false;
            FAlbionTexDecoder::DecodeBc1ToBgra8(M0.Bytes.GetData(), W, H, Bgra, bTrans);
            if (Bgra.Num() < PixelCount * 4)
            {
                OutError = TEXT("BC1 decode short");
                return false;
            }
            const uint8* S = Bgra.GetData();
            uint8* D = OutRgba.GetData();
            for (int32 i = 0; i < PixelCount; ++i)
            {
                D[i * 4 + 0] = S[i * 4 + 2];
                D[i * 4 + 1] = S[i * 4 + 1];
                D[i * 4 + 2] = S[i * 4 + 0];
                D[i * 4 + 3] = S[i * 4 + 3];
            }
            return true;
        }

        const int32 BW = FMath::Max(1, (W + 3) / 4);
        const int32 BH = FMath::Max(1, (H + 3) / 4);

        if (Tex.Format == EAlbionTexFormat::BC3)
        {
            if (M0.Bytes.Num() < BW * BH * 16)
            {
                OutError = TEXT("BC3 mip truncated");
                return false;
            }
            for (int32 by = 0; by < BH; ++by)
            {
                for (int32 bx = 0; bx < BW; ++bx)
                {
                    const uint8* Blk = M0.Bytes.GetData() + (by * BW + bx) * 16;
                    uint8 Alpha[16];
                    uint8 Rgb[16][3];
                    DecodeBc4Block(Blk, Alpha);
                    DecodeBc1ColorBlock4(Blk + 8, Rgb);
                    for (int32 py = 0; py < 4; ++py)
                    {
                        const int32 Y = by * 4 + py;
                        if (Y >= H) continue;
                        for (int32 px = 0; px < 4; ++px)
                        {
                            const int32 X = bx * 4 + px;
                            if (X >= W) continue;
                            const int32 Pi = py * 4 + px;
                            uint8* Dst = OutRgba.GetData() + (Y * W + X) * 4;
                            Dst[0] = Rgb[Pi][0];
                            Dst[1] = Rgb[Pi][1];
                            Dst[2] = Rgb[Pi][2];
                            Dst[3] = Alpha[Pi];
                        }
                    }
                }
            }
            return true;
        }

        if (Tex.Format == EAlbionTexFormat::BC4)
        {
            if (M0.Bytes.Num() < BW * BH * 8)
            {
                OutError = TEXT("BC4 mip truncated");
                return false;
            }
            for (int32 by = 0; by < BH; ++by)
            {
                for (int32 bx = 0; bx < BW; ++bx)
                {
                    const uint8* Blk = M0.Bytes.GetData() + (by * BW + bx) * 8;
                    uint8 Val[16];
                    DecodeBc4Block(Blk, Val);
                    for (int32 py = 0; py < 4; ++py)
                    {
                        const int32 Y = by * 4 + py;
                        if (Y >= H) continue;
                        for (int32 px = 0; px < 4; ++px)
                        {
                            const int32 X = bx * 4 + px;
                            if (X >= W) continue;
                            const uint8 V = Val[py * 4 + px];
                            uint8* Dst = OutRgba.GetData() + (Y * W + X) * 4;
                            Dst[0] = V;
                            Dst[1] = V;
                            Dst[2] = V;
                            Dst[3] = 255;
                        }
                    }
                }
            }
            return true;
        }

        if (Tex.Format == EAlbionTexFormat::BC5)
        {
            if (M0.Bytes.Num() < BW * BH * 16)
            {
                OutError = TEXT("BC5 mip truncated");
                return false;
            }
            for (int32 by = 0; by < BH; ++by)
            {
                for (int32 bx = 0; bx < BW; ++bx)
                {
                    const uint8* Blk = M0.Bytes.GetData() + (by * BW + bx) * 16;
                    uint8 ChX[16], ChY[16];
                    DecodeBc4Block(Blk, ChX);
                    DecodeBc4Block(Blk + 8, ChY);
                    for (int32 py = 0; py < 4; ++py)
                    {
                        const int32 Y = by * 4 + py;
                        if (Y >= H) continue;
                        for (int32 px = 0; px < 4; ++px)
                        {
                            const int32 X = bx * 4 + px;
                            if (X >= W) continue;
                            const int32 Pi = py * 4 + px;
                            const float NX = static_cast<float>(ChX[Pi]) * (2.0f / 255.0f) - 1.0f;
                            const float NY = static_cast<float>(ChY[Pi]) * (2.0f / 255.0f) - 1.0f;
                            const float NZ = FMath::Sqrt(FMath::Max(0.0f, 1.0f - NX * NX - NY * NY));
                            const uint8 BZ = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt((NZ * 0.5f + 0.5f) * 255.0f), 0, 255));
                            uint8* Dst = OutRgba.GetData() + (Y * W + X) * 4;
                            Dst[0] = ChX[Pi];
                            Dst[1] = ChY[Pi];
                            Dst[2] = BZ;
                            Dst[3] = 255;
                        }
                    }
                }
            }
            return true;
        }

        OutError = TEXT("Unsupported texture format");
        return false;
    }

    inline void AppendU32BE(TArray<uint8>& Buf, uint32 V)
    {
        Buf.Add(static_cast<uint8>((V >> 24) & 0xFF));
        Buf.Add(static_cast<uint8>((V >> 16) & 0xFF));
        Buf.Add(static_cast<uint8>((V >> 8) & 0xFF));
        Buf.Add(static_cast<uint8>(V & 0xFF));
    }

    void AppendPngChunk(TArray<uint8>& OutPng, const ANSICHAR Type[4], const uint8* Data, uint32 Len)
    {
        AppendU32BE(OutPng, Len);
        const int32 TypeStart = OutPng.Num();
        OutPng.Append(reinterpret_cast<const uint8*>(Type), 4);
        if (Len > 0 && Data)
        {
            OutPng.Append(Data, static_cast<int32>(Len));
        }
        const uLong Crc = crc32(0L, OutPng.GetData() + TypeStart, 4u + Len);
        AppendU32BE(OutPng, static_cast<uint32>(Crc));
    }

    bool WriteRgba8Png(const FString& FilePath, int32 Width, int32 Height, const TArray<uint8>& Rgba, FString& OutError)
    {
        if (Width <= 0 || Height <= 0 || Rgba.Num() < Width * Height * 4)
        {
            OutError = TEXT("Invalid RGBA buffer for PNG");
            return false;
        }

        const int32 RowBytes = Width * 4;
        TArray<uint8> RawScanlines;
        RawScanlines.SetNumUninitialized(Height * (1 + RowBytes));
        for (int32 y = 0; y < Height; ++y)
        {
            uint8* DstRow = RawScanlines.GetData() + y * (1 + RowBytes);
            DstRow[0] = 0; // Filter type 0 (None)
            FMemory::Memcpy(DstRow + 1, Rgba.GetData() + y * RowBytes, RowBytes);
        }

        uLongf CompLen = compressBound(static_cast<uLong>(RawScanlines.Num()));
        TArray<uint8> Comp;
        Comp.SetNumUninitialized(static_cast<int32>(CompLen));
        const int ZRes = compress2(
            Comp.GetData(), &CompLen,
            RawScanlines.GetData(), static_cast<uLong>(RawScanlines.Num()),
            Z_BEST_SPEED);
        if (ZRes != Z_OK)
        {
            OutError = FString::Printf(TEXT("zlib compress2 failed (%d)"), ZRes);
            return false;
        }
        Comp.SetNum(static_cast<int32>(CompLen), EAllowShrinking::No);

        TArray<uint8> Png;
        Png.Reserve(64 + Comp.Num());
        static const uint8 Sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        Png.Append(Sig, 8);

        TArray<uint8> Ihdr;
        Ihdr.Reserve(13);
        AppendU32BE(Ihdr, static_cast<uint32>(Width));
        AppendU32BE(Ihdr, static_cast<uint32>(Height));
        Ihdr.Add(8); // bit depth
        Ihdr.Add(6); // RGBA
        Ihdr.Add(0); // compression
        Ihdr.Add(0); // filter
        Ihdr.Add(0); // interlace
        AppendPngChunk(Png, "IHDR", Ihdr.GetData(), static_cast<uint32>(Ihdr.Num()));
        AppendPngChunk(Png, "IDAT", Comp.GetData(), static_cast<uint32>(Comp.Num()));
        AppendPngChunk(Png, "IEND", nullptr, 0u);

        IFileManager::Get().MakeDirectory(*FPaths::GetPath(FilePath), true);
        if (!FFileHelper::SaveArrayToFile(Png, *FilePath))
        {
            OutError = FString::Printf(TEXT("Failed to save PNG %s"), *FilePath);
            return false;
        }
        return true;
    }

    const TCHAR* TexFormatToString(EAlbionTexFormat Fmt)
    {
        switch (Fmt)
        {
            case EAlbionTexFormat::BC1:   return TEXT("BC1");
            case EAlbionTexFormat::BC3:   return TEXT("BC3");
            case EAlbionTexFormat::BC4:   return TEXT("BC4");
            case EAlbionTexFormat::BC5:   return TEXT("BC5");
            case EAlbionTexFormat::BGRA8: return TEXT("BGRA8");
            default:                      return TEXT("Unsupported");
        }
    }

    // -------------------------------------------------------------------------
    // Coordinate conversion: Unreal LH Z-up cm <-> glTF 2.0 RH Y-up meters
    // Exact inverse of UE 5.7 Interchange glTF import:
    //   UE(x, y, z) = glTF(x, z, y) * 100
    //   glTF(x, y, z) = UE(x, z, y) / 100 = Guest(x, z, -y)
    // -------------------------------------------------------------------------
    inline FVector3f UnrealPosToGltf(const FVector& P)
    {
        return FVector3f(
            static_cast<float>(P.X * 0.01),
            static_cast<float>(P.Z * 0.01),
            static_cast<float>(P.Y * 0.01));
    }

    inline FVector3f UnrealDirToGltf(const FVector& D)
    {
        FVector3f V(static_cast<float>(D.X), static_cast<float>(D.Z), static_cast<float>(D.Y));
        const float LenSq = V.SizeSquared();
        if (!FMath::IsFinite(LenSq) || LenSq <= 1e-12f)
        {
            return FVector3f(0.0f, 1.0f, 0.0f);
        }
        return V * FMath::InvSqrt(LenSq);
    }

    inline FQuat4f UnrealQuatToGltf(const FQuat& Q)
    {
        FQuat4f Out(
            static_cast<float>(-Q.X),
            static_cast<float>(-Q.Z),
            static_cast<float>(-Q.Y),
            static_cast<float>(Q.W));
        const float LenSq = Out.X * Out.X + Out.Y * Out.Y + Out.Z * Out.Z + Out.W * Out.W;
        if (!FMath::IsFinite(LenSq) || LenSq <= 1e-12f)
        {
            return FQuat4f::Identity;
        }
        const float Inv = FMath::InvSqrt(LenSq);
        return FQuat4f(Out.X * Inv, Out.Y * Inv, Out.Z * Inv, Out.W * Inv);
    }

    inline FVector3f UnrealScaleToGltf(const FVector& S)
    {
        auto SafeS = [](double V) -> float
        {
            return (FMath::IsFinite(V) && FMath::Abs(V) > 1e-4 && FMath::Abs(V) < 100.0) ? static_cast<float>(V) : 1.0f;
        };
        return FVector3f(SafeS(S.X), SafeS(S.Z), SafeS(S.Y));
    }

    inline FVector3f GuestPosToGltf(const FVector3f& P)
    {
        return FVector3f(P.X, P.Z, -P.Y);
    }

    inline FQuat4f GuestQuatToGltf(const FQuat4f& Q)
    {
        FQuat4f Out(Q.X, Q.Z, -Q.Y, Q.W);
        const float LenSq = Out.X * Out.X + Out.Y * Out.Y + Out.Z * Out.Z + Out.W * Out.W;
        if (!FMath::IsFinite(LenSq) || LenSq <= 1e-12f)
        {
            return FQuat4f::Identity;
        }
        const float Inv = FMath::InvSqrt(LenSq);
        return FQuat4f(Out.X * Inv, Out.Y * Inv, Out.Z * Inv, Out.W * Inv);
    }

    // -------------------------------------------------------------------------
    // Double-precision column-major 4x4 matrix for exact glTF inverseBindMatrices
    // -------------------------------------------------------------------------
    struct FMat4D
    {
        // Column-major: M[col * 4 + row]
        double M[16];

        static FMat4D Identity()
        {
            FMat4D R;
            FMemory::Memzero(R.M, sizeof(R.M));
            R.M[0] = R.M[5] = R.M[10] = R.M[15] = 1.0;
            return R;
        }

        static FMat4D FromTRS(const FVector3f& T, const FQuat4f& Q, const FVector3f& S)
        {
            const double x = Q.X, y = Q.Y, z = Q.Z, w = Q.W;
            const double xx = x * x, yy = y * y, zz = z * z;
            const double xy = x * y, xz = x * z, yz = y * z;
            const double wx = w * x, wy = w * y, wz = w * z;

            const double sx = S.X, sy = S.Y, sz = S.Z;

            FMat4D R;
            // Column 0
            R.M[0]  = (1.0 - 2.0 * (yy + zz)) * sx;
            R.M[1]  = (2.0 * (xy + wz)) * sx;
            R.M[2]  = (2.0 * (xz - wy)) * sx;
            R.M[3]  = 0.0;
            // Column 1
            R.M[4]  = (2.0 * (xy - wz)) * sy;
            R.M[5]  = (1.0 - 2.0 * (xx + zz)) * sy;
            R.M[6]  = (2.0 * (yz + wx)) * sy;
            R.M[7]  = 0.0;
            // Column 2
            R.M[8]  = (2.0 * (xz + wy)) * sz;
            R.M[9]  = (2.0 * (yz - wx)) * sz;
            R.M[10] = (1.0 - 2.0 * (xx + yy)) * sz;
            R.M[11] = 0.0;
            // Column 3
            R.M[12] = T.X;
            R.M[13] = T.Y;
            R.M[14] = T.Z;
            R.M[15] = 1.0;
            return R;
        }

        static FMat4D Multiply(const FMat4D& A, const FMat4D& B)
        {
            FMat4D R;
            for (int32 col = 0; col < 4; ++col)
            {
                for (int32 row = 0; row < 4; ++row)
                {
                    R.M[col * 4 + row] =
                        A.M[0 * 4 + row] * B.M[col * 4 + 0] +
                        A.M[1 * 4 + row] * B.M[col * 4 + 1] +
                        A.M[2 * 4 + row] * B.M[col * 4 + 2] +
                        A.M[3 * 4 + row] * B.M[col * 4 + 3];
                }
            }
            return R;
        }

        FMat4D AffineInverse() const
        {
            // Upper-left 3x3 A[row][col] = M[col*4 + row]
            const double a00 = M[0], a01 = M[4], a02 = M[8];
            const double a10 = M[1], a11 = M[5], a12 = M[9];
            const double a20 = M[2], a21 = M[6], a22 = M[10];

            const double c00 = a11 * a22 - a12 * a21;
            const double c01 = -(a10 * a22 - a12 * a20);
            const double c02 = a10 * a21 - a11 * a20;

            const double det = a00 * c00 + a01 * c01 + a02 * c02;
            if (!FMath::IsFinite(det) || FMath::Abs(det) < 1e-12)
            {
                return Identity();
            }
            const double invDet = 1.0 / det;

            const double c10 = -(a01 * a22 - a02 * a21);
            const double c11 = a00 * a22 - a02 * a20;
            const double c12 = -(a00 * a21 - a01 * a20);
            const double c20 = a01 * a12 - a02 * a11;
            const double c21 = -(a00 * a12 - a02 * a10);
            const double c22 = a00 * a11 - a01 * a10;

            FMat4D Inv;
            // Inverse 3x3 is adjugate / det = cofactor^T / det
            Inv.M[0]  = c00 * invDet; Inv.M[4]  = c10 * invDet; Inv.M[8]  = c20 * invDet; Inv.M[3]  = 0.0;
            Inv.M[1]  = c01 * invDet; Inv.M[5]  = c11 * invDet; Inv.M[9]  = c21 * invDet; Inv.M[7]  = 0.0;
            Inv.M[2]  = c02 * invDet; Inv.M[6]  = c12 * invDet; Inv.M[10] = c22 * invDet; Inv.M[11] = 0.0;

            const double tx = M[12], ty = M[13], tz = M[14];
            Inv.M[12] = -(Inv.M[0] * tx + Inv.M[4] * ty + Inv.M[8]  * tz);
            Inv.M[13] = -(Inv.M[1] * tx + Inv.M[5] * ty + Inv.M[9]  * tz);
            Inv.M[14] = -(Inv.M[2] * tx + Inv.M[6] * ty + Inv.M[10] * tz);
            Inv.M[15] = 1.0;
            return Inv;
        }

        void WriteFloat16(float Out[16]) const
        {
            for (int32 i = 0; i < 16; ++i)
            {
                Out[i] = static_cast<float>(M[i]);
            }
            Out[3] = 0.0f;
            Out[7] = 0.0f;
            Out[11] = 0.0f;
            Out[15] = 1.0f;
        }
    };

    // -------------------------------------------------------------------------
    // Minimal, strict glTF 2.0 .glb builder
    // -------------------------------------------------------------------------
    struct FGltfBuilder
    {
        TArray<uint8> BinData;
        TArray<TSharedPtr<FJsonValue>> BufferViews;
        TArray<TSharedPtr<FJsonValue>> Accessors;
        TArray<TSharedPtr<FJsonValue>> Nodes;
        TArray<TSharedPtr<FJsonValue>> Meshes;
        TArray<TSharedPtr<FJsonValue>> Skins;
        TArray<TSharedPtr<FJsonValue>> Animations;
        TArray<TSharedPtr<FJsonValue>> Materials;
        TArray<TSharedPtr<FJsonValue>> Textures;
        TArray<TSharedPtr<FJsonValue>> Images;
        TArray<int32> SceneRootNodes;
        TMap<FString, int32> ImageUriToTexIndex;

        int32 AddBufferView(const void* Data, int32 ByteLength, int32 Target = 0)
        {
            while ((BinData.Num() & 3) != 0) BinData.Add(0);
            const int32 ByteOffset = BinData.Num();
            if (ByteLength > 0 && Data)
            {
                BinData.Append(static_cast<const uint8*>(Data), ByteLength);
            }
            while ((BinData.Num() & 3) != 0) BinData.Add(0);

            TSharedRef<FJsonObject> Bv = MakeShared<FJsonObject>();
            Bv->SetNumberField(TEXT("buffer"), 0);
            Bv->SetNumberField(TEXT("byteOffset"), ByteOffset);
            Bv->SetNumberField(TEXT("byteLength"), ByteLength);
            if (Target != 0)
            {
                Bv->SetNumberField(TEXT("target"), Target);
            }
            const int32 Idx = BufferViews.Num();
            BufferViews.Add(MakeShared<FJsonValueObject>(Bv));
            return Idx;
        }

        int32 AddAccessor(
            int32 BufferViewIdx,
            int32 ComponentType,
            int32 Count,
            const TCHAR* Type,
            const TArray<double>* MinVals = nullptr,
            const TArray<double>* MaxVals = nullptr)
        {
            TSharedRef<FJsonObject> Acc = MakeShared<FJsonObject>();
            Acc->SetNumberField(TEXT("bufferView"), BufferViewIdx);
            Acc->SetNumberField(TEXT("componentType"), ComponentType);
            Acc->SetNumberField(TEXT("count"), Count);
            Acc->SetStringField(TEXT("type"), Type);
            if (MinVals && MinVals->Num() > 0)
            {
                TArray<TSharedPtr<FJsonValue>> Arr;
                for (double V : *MinVals) Arr.Add(MakeShared<FJsonValueNumber>(V));
                Acc->SetArrayField(TEXT("min"), Arr);
            }
            if (MaxVals && MaxVals->Num() > 0)
            {
                TArray<TSharedPtr<FJsonValue>> Arr;
                for (double V : *MaxVals) Arr.Add(MakeShared<FJsonValueNumber>(V));
                Acc->SetArrayField(TEXT("max"), Arr);
            }
            const int32 Idx = Accessors.Num();
            Accessors.Add(MakeShared<FJsonValueObject>(Acc));
            return Idx;
        }

        int32 GetOrAddTexture(const FString& RelativeUri)
        {
            if (RelativeUri.IsEmpty()) return INDEX_NONE;
            if (const int32* Found = ImageUriToTexIndex.Find(RelativeUri))
            {
                return *Found;
            }
            const int32 ImgIdx = Images.Num();
            TSharedRef<FJsonObject> Img = MakeShared<FJsonObject>();
            Img->SetStringField(TEXT("uri"), RelativeUri);
            Images.Add(MakeShared<FJsonValueObject>(Img));

            const int32 TexIdx = Textures.Num();
            TSharedRef<FJsonObject> Tex = MakeShared<FJsonObject>();
            Tex->SetNumberField(TEXT("sampler"), 0);
            Tex->SetNumberField(TEXT("source"), ImgIdx);
            Textures.Add(MakeShared<FJsonValueObject>(Tex));

            ImageUriToTexIndex.Add(RelativeUri, TexIdx);
            return TexIdx;
        }

        void BuildSkeletonNodes(
            const TArray<FAlbionBone>& Bones,
            TArray<int32>& OutBoneNodeIndices,
            TArray<FMat4D>& OutGlobalRest,
            int32& OutFirstRootNode)
        {
            const int32 BoneCount = Bones.Num();
            OutBoneNodeIndices.SetNum(BoneCount);
            OutGlobalRest.SetNum(BoneCount);
            OutFirstRootNode = INDEX_NONE;

            TArray<FVector3f> LocalT;
            TArray<FQuat4f> LocalR;
            TArray<FVector3f> LocalS;
            TArray<FMat4D> LocalMat;
            LocalT.SetNum(BoneCount);
            LocalR.SetNum(BoneCount);
            LocalS.SetNum(BoneCount);
            LocalMat.SetNum(BoneCount);

            TArray<TArray<int32>> ChildrenOf;
            ChildrenOf.SetNum(BoneCount);

            for (int32 i = 0; i < BoneCount; ++i)
            {
                LocalT[i] = UnrealPosToGltf(Bones[i].LocalRestUnreal.GetLocation());
                LocalR[i] = UnrealQuatToGltf(Bones[i].LocalRestUnreal.GetRotation());
                LocalS[i] = UnrealScaleToGltf(Bones[i].LocalRestUnreal.GetScale3D());
                LocalMat[i] = FMat4D::FromTRS(LocalT[i], LocalR[i], LocalS[i]);

                const int32 P = Bones[i].ParentId;
                if (P >= 0 && P < BoneCount && P != i)
                {
                    ChildrenOf[P].Add(i);
                }
            }

            TArray<uint8> Computed;
            Computed.Init(0, BoneCount);
            TFunction<void(int32, int32)> ComputeGlobal = [&](int32 Idx, int32 Depth)
            {
                if (Idx < 0 || Idx >= BoneCount || Computed[Idx] != 0 || Depth > 256) return;
                Computed[Idx] = 1;
                const int32 P = Bones[Idx].ParentId;
                if (P >= 0 && P < BoneCount && P != Idx)
                {
                    ComputeGlobal(P, Depth + 1);
                    OutGlobalRest[Idx] = FMat4D::Multiply(OutGlobalRest[P], LocalMat[Idx]);
                }
                else
                {
                    OutGlobalRest[Idx] = LocalMat[Idx];
                }
            };
            for (int32 i = 0; i < BoneCount; ++i) ComputeGlobal(i, 0);

            const int32 BaseNodeIdx = Nodes.Num();
            for (int32 i = 0; i < BoneCount; ++i)
            {
                OutBoneNodeIndices[i] = BaseNodeIdx + i;
            }

            for (int32 i = 0; i < BoneCount; ++i)
            {
                TSharedRef<FJsonObject> NodeObj = MakeShared<FJsonObject>();
                const FString BoneName = Bones[i].Name.IsEmpty()
                    ? FString::Printf(TEXT("bone_%d"), i)
                    : Bones[i].Name;
                NodeObj->SetStringField(TEXT("name"), BoneName);

                TArray<TSharedPtr<FJsonValue>> TArr;
                TArr.Add(MakeShared<FJsonValueNumber>(LocalT[i].X));
                TArr.Add(MakeShared<FJsonValueNumber>(LocalT[i].Y));
                TArr.Add(MakeShared<FJsonValueNumber>(LocalT[i].Z));
                NodeObj->SetArrayField(TEXT("translation"), TArr);

                TArray<TSharedPtr<FJsonValue>> RArr;
                RArr.Add(MakeShared<FJsonValueNumber>(LocalR[i].X));
                RArr.Add(MakeShared<FJsonValueNumber>(LocalR[i].Y));
                RArr.Add(MakeShared<FJsonValueNumber>(LocalR[i].Z));
                RArr.Add(MakeShared<FJsonValueNumber>(LocalR[i].W));
                NodeObj->SetArrayField(TEXT("rotation"), RArr);

                if (FMath::Abs(LocalS[i].X - 1.0f) > 1e-4f ||
                    FMath::Abs(LocalS[i].Y - 1.0f) > 1e-4f ||
                    FMath::Abs(LocalS[i].Z - 1.0f) > 1e-4f)
                {
                    TArray<TSharedPtr<FJsonValue>> SArr;
                    SArr.Add(MakeShared<FJsonValueNumber>(LocalS[i].X));
                    SArr.Add(MakeShared<FJsonValueNumber>(LocalS[i].Y));
                    SArr.Add(MakeShared<FJsonValueNumber>(LocalS[i].Z));
                    NodeObj->SetArrayField(TEXT("scale"), SArr);
                }

                if (ChildrenOf[i].Num() > 0)
                {
                    TArray<TSharedPtr<FJsonValue>> ChArr;
                    for (int32 ChildBone : ChildrenOf[i])
                    {
                        ChArr.Add(MakeShared<FJsonValueNumber>(OutBoneNodeIndices[ChildBone]));
                    }
                    NodeObj->SetArrayField(TEXT("children"), ChArr);
                }

                Nodes.Add(MakeShared<FJsonValueObject>(NodeObj));

                const int32 P = Bones[i].ParentId;
                if (P < 0 || P >= BoneCount || P == i)
                {
                    SceneRootNodes.Add(OutBoneNodeIndices[i]);
                    if (OutFirstRootNode == INDEX_NONE)
                    {
                        OutFirstRootNode = OutBoneNodeIndices[i];
                    }
                }
            }
        }

        bool SaveGlb(const FString& FilePath, FString& OutError)
        {
            TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();

            TSharedRef<FJsonObject> Asset = MakeShared<FJsonObject>();
            Asset->SetStringField(TEXT("version"), TEXT("2.0"));
            Asset->SetStringField(TEXT("generator"), TEXT("AlbionHost Fable II Asset Exporter"));
            Root->SetObjectField(TEXT("asset"), Asset);

            Root->SetNumberField(TEXT("scene"), 0);
            TSharedRef<FJsonObject> Scene0 = MakeShared<FJsonObject>();
            TArray<TSharedPtr<FJsonValue>> RootNodeVals;
            for (int32 N : SceneRootNodes) RootNodeVals.Add(MakeShared<FJsonValueNumber>(N));
            Scene0->SetArrayField(TEXT("nodes"), RootNodeVals);
            TArray<TSharedPtr<FJsonValue>> ScenesArr;
            ScenesArr.Add(MakeShared<FJsonValueObject>(Scene0));
            Root->SetArrayField(TEXT("scenes"), ScenesArr);

            if (Nodes.Num() > 0) Root->SetArrayField(TEXT("nodes"), Nodes);
            if (Meshes.Num() > 0) Root->SetArrayField(TEXT("meshes"), Meshes);
            if (Skins.Num() > 0) Root->SetArrayField(TEXT("skins"), Skins);
            if (Animations.Num() > 0) Root->SetArrayField(TEXT("animations"), Animations);
            if (Materials.Num() > 0) Root->SetArrayField(TEXT("materials"), Materials);
            if (Textures.Num() > 0)
            {
                TSharedRef<FJsonObject> Sampler0 = MakeShared<FJsonObject>();
                Sampler0->SetNumberField(TEXT("magFilter"), 9729); // LINEAR
                Sampler0->SetNumberField(TEXT("minFilter"), 9987); // LINEAR_MIPMAP_LINEAR
                Sampler0->SetNumberField(TEXT("wrapS"), 10497);    // REPEAT
                Sampler0->SetNumberField(TEXT("wrapT"), 10497);    // REPEAT
                TArray<TSharedPtr<FJsonValue>> SamplersArr;
                SamplersArr.Add(MakeShared<FJsonValueObject>(Sampler0));
                Root->SetArrayField(TEXT("samplers"), SamplersArr);
                Root->SetArrayField(TEXT("textures"), Textures);
                Root->SetArrayField(TEXT("images"), Images);
            }
            if (Accessors.Num() > 0) Root->SetArrayField(TEXT("accessors"), Accessors);
            if (BufferViews.Num() > 0) Root->SetArrayField(TEXT("bufferViews"), BufferViews);

            if (BinData.Num() > 0)
            {
                while ((BinData.Num() & 3) != 0) BinData.Add(0);
                TSharedRef<FJsonObject> Buf0 = MakeShared<FJsonObject>();
                Buf0->SetNumberField(TEXT("byteLength"), BinData.Num());
                TArray<TSharedPtr<FJsonValue>> BufArr;
                BufArr.Add(MakeShared<FJsonValueObject>(Buf0));
                Root->SetArrayField(TEXT("buffers"), BufArr);
            }

            FString JsonStr;
            TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
                TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&JsonStr);
            if (!FJsonSerializer::Serialize(Root, Writer))
            {
                OutError = TEXT("Failed to serialize glTF JSON");
                return false;
            }

            FTCHARToUTF8 Utf8(*JsonStr);
            TArray<uint8> JsonBytes;
            JsonBytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
            while ((JsonBytes.Num() & 3) != 0) JsonBytes.Add(0x20); // Space padding per GLB spec

            const uint32 TotalLen = 12u + 8u + static_cast<uint32>(JsonBytes.Num()) +
                (BinData.Num() > 0 ? (8u + static_cast<uint32>(BinData.Num())) : 0u);

            TArray<uint8> Glb;
            Glb.SetNumUninitialized(static_cast<int32>(TotalLen));
            uint8* P = Glb.GetData();

            auto WriteU32LE = [](uint8* Dst, uint32 V)
            {
                Dst[0] = static_cast<uint8>(V & 0xFF);
                Dst[1] = static_cast<uint8>((V >> 8) & 0xFF);
                Dst[2] = static_cast<uint8>((V >> 16) & 0xFF);
                Dst[3] = static_cast<uint8>((V >> 24) & 0xFF);
            };

            // GLB Header
            WriteU32LE(P + 0, 0x46546C67u); // "glTF"
            WriteU32LE(P + 4, 2u);          // version 2
            WriteU32LE(P + 8, TotalLen);
            int32 At = 12;

            // JSON Chunk
            WriteU32LE(P + At, static_cast<uint32>(JsonBytes.Num()));
            WriteU32LE(P + At + 4, 0x4E4F534Au); // "JSON"
            FMemory::Memcpy(P + At + 8, JsonBytes.GetData(), JsonBytes.Num());
            At += 8 + JsonBytes.Num();

            // BIN Chunk
            if (BinData.Num() > 0)
            {
                WriteU32LE(P + At, static_cast<uint32>(BinData.Num()));
                WriteU32LE(P + At + 4, 0x004E4942u); // "BIN\0"
                FMemory::Memcpy(P + At + 8, BinData.GetData(), BinData.Num());
            }

            IFileManager::Get().MakeDirectory(*FPaths::GetPath(FilePath), true);
            if (!FFileHelper::SaveArrayToFile(Glb, *FilePath))
            {
                OutError = FString::Printf(TEXT("Failed to save GLB %s"), *FilePath);
                return false;
            }
            return true;
        }
    };

    struct FExportedTextureRecord
    {
        FString SourcePath;
        uint32 SourceHash = 0;
        FString RelPngPath;
        FString AbsPngPath;
        int32 Width = 0;
        int32 Height = 0;
        EAlbionTexFormat Format = EAlbionTexFormat::Unsupported;
        bool bHasAlpha = false;
        bool bHasCutoutAlpha = false;
        bool bSucceeded = false;
        FString Error;
    };

    struct FExporterContext
    {
        const FAlbionBnkFileSystem& Fs;
        const FAlbionExportOptions& Opts;
        FAlbionExportSummary& Summary;
        TMap<FString, FExportedTextureRecord> TexCache;
        TArray<TSharedPtr<FJsonValue>> ManifestModels;
        TArray<TSharedPtr<FJsonValue>> ManifestAnimations;
        TArray<TSharedPtr<FJsonValue>> ManifestTextures;
        TArray<TSharedPtr<FJsonValue>> ManifestFailures;

        FExporterContext(
            const FAlbionBnkFileSystem& InFs,
            const FAlbionExportOptions& InOpts,
            FAlbionExportSummary& InSummary)
            : Fs(InFs), Opts(InOpts), Summary(InSummary) {}

        void RecordFailure(const TCHAR* AssetType, const FString& SourcePath, const FString& Reason)
        {
            const FString Key = FString::Printf(TEXT("%s: %s"), AssetType, *Reason);
            Summary.FailureReasonCounts.FindOrAdd(Key)++;

            TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
            Obj->SetStringField(TEXT("type"), AssetType);
            Obj->SetStringField(TEXT("sourcePath"), SourcePath);
            Obj->SetStringField(TEXT("reason"), Reason);
            ManifestFailures.Add(MakeShared<FJsonValueObject>(Obj));
        }

        const FExportedTextureRecord* ExportTextureIfNeeded(const FString& RawTexPath)
        {
            if (RawTexPath.IsEmpty()) return nullptr;
            FString Norm = FAlbionBnkFileSystem::NormalizeVirtualPath(RawTexPath);
            if (!Norm.EndsWith(TEXT(".tex")))
            {
                Norm += TEXT(".tex");
            }

            if (const FExportedTextureRecord* Existing = TexCache.Find(Norm))
            {
                return Existing->bSucceeded ? Existing : nullptr;
            }

            FExportedTextureRecord Rec;
            Rec.SourcePath = Norm;
            Rec.SourceHash = FAlbionBnkFileSystem::HashResourcePath(Norm);

            TArray<uint8> Bytes;
            if (!Fs.ReadFile(Norm, Bytes) || Bytes.Num() == 0)
            {
                Rec.Error = TEXT("Texture not found in banks");
                ++Summary.TexturesFailed;
                RecordFailure(TEXT("texture"), Norm, Rec.Error);
                TexCache.Add(Norm, Rec);
                return nullptr;
            }

            FAlbionDecodedTexture Dec;
            FString Err;
            if (!FAlbionTexDecoder::Decode(Bytes, Dec, Err))
            {
                Rec.Error = Err.IsEmpty() ? TEXT("Texture decode failed") : Err;
                ++Summary.TexturesFailed;
                RecordFailure(TEXT("texture"), Norm, Rec.Error);
                TexCache.Add(Norm, Rec);
                return nullptr;
            }

            TArray<uint8> Rgba;
            if (!DecodeTextureMip0ToRgba8(Dec, Rgba, Err))
            {
                Rec.Error = Err;
                ++Summary.TexturesFailed;
                RecordFailure(TEXT("texture"), Norm, Rec.Error);
                TexCache.Add(Norm, Rec);
                return nullptr;
            }

            const FString SubPng = SanitizeRelativeAssetPath(Norm, TEXT(".png"));
            Rec.RelPngPath = FString(TEXT("textures/")) + SubPng;
            Rec.AbsPngPath = FPaths::Combine(Opts.OutputDirectory, TEXT("textures"), SubPng);
            if (!WriteRgba8Png(Rec.AbsPngPath, Dec.Width, Dec.Height, Rgba, Err))
            {
                Rec.Error = Err;
                ++Summary.TexturesFailed;
                RecordFailure(TEXT("texture"), Norm, Rec.Error);
                TexCache.Add(Norm, Rec);
                return nullptr;
            }

            Rec.Width = Dec.Width;
            Rec.Height = Dec.Height;
            Rec.Format = Dec.Format;
            Rec.bHasAlpha = Dec.bHasAlpha;
            Rec.bHasCutoutAlpha = Dec.bHasCutoutAlpha;
            Rec.bSucceeded = true;
            ++Summary.TexturesExported;

            TSharedRef<FJsonObject> TexEntry = MakeShared<FJsonObject>();
            TexEntry->SetStringField(TEXT("sourcePath"), Rec.SourcePath);
            TexEntry->SetStringField(TEXT("sourceHash"), FString::Printf(TEXT("0x%08X"), Rec.SourceHash));
            TexEntry->SetStringField(TEXT("outputPath"), Rec.RelPngPath);
            TexEntry->SetNumberField(TEXT("width"), Rec.Width);
            TexEntry->SetNumberField(TEXT("height"), Rec.Height);
            TexEntry->SetStringField(TEXT("sourceFormat"), TexFormatToString(Rec.Format));
            TexEntry->SetBoolField(TEXT("hasAlpha"), Rec.bHasAlpha);
            TexEntry->SetBoolField(TEXT("hasCutoutAlpha"), Rec.bHasCutoutAlpha);
            ManifestTextures.Add(MakeShared<FJsonValueObject>(TexEntry));

            return &TexCache.Add(Norm, MoveTemp(Rec));
        }
    };

    bool ExportModelGlbAndSidecar(
        FExporterContext& Ctx,
        const FAlbionDecodedModel& Model,
        const FString& RigTag,
        int32 MatchedAnimCount,
        FString& OutError)
    {
        const FString SubGlb = SanitizeRelativeAssetPath(Model.VirtualPath, TEXT(".glb"));
        const FString RelGlbPath = FString(TEXT("models/")) + SubGlb;
        const FString AbsGlbPath = FPaths::Combine(Ctx.Opts.OutputDirectory, TEXT("models"), SubGlb);

        const FString SubSidecar = SanitizeRelativeAssetPath(Model.VirtualPath, TEXT(".materials.json"));
        const FString RelSidecarPath = FString(TEXT("materials/")) + SubSidecar;
        const FString AbsSidecarPath = FPaths::Combine(Ctx.Opts.OutputDirectory, TEXT("materials"), SubSidecar);

        FGltfBuilder Gltf;
        const bool bSkinnedModel = Model.bHasSkinnedSections && Model.Bones.Num() > 0;
        TArray<int32> BoneNodeIndices;
        TArray<FMat4D> GlobalRest;
        int32 FirstRootBoneNode = INDEX_NONE;

        if (bSkinnedModel)
        {
            Gltf.BuildSkeletonNodes(Model.Bones, BoneNodeIndices, GlobalRest, FirstRootBoneNode);

            TArray<float> InvBindFloats;
            InvBindFloats.SetNumUninitialized(Model.Bones.Num() * 16);
            for (int32 b = 0; b < Model.Bones.Num(); ++b)
            {
                const FMat4D Inv = GlobalRest[b].AffineInverse();
                Inv.WriteFloat16(InvBindFloats.GetData() + b * 16);
            }

            const int32 IbmBv = Gltf.AddBufferView(InvBindFloats.GetData(), InvBindFloats.Num() * sizeof(float), 0);
            const int32 IbmAcc = Gltf.AddAccessor(IbmBv, 5126, Model.Bones.Num(), TEXT("MAT4"));

            TSharedRef<FJsonObject> SkinObj = MakeShared<FJsonObject>();
            SkinObj->SetStringField(TEXT("name"), FAlbionAssetDecoders::GetPathStem(Model.VirtualPath) + TEXT("_Skin"));
            SkinObj->SetNumberField(TEXT("inverseBindMatrices"), IbmAcc);
            if (FirstRootBoneNode != INDEX_NONE)
            {
                SkinObj->SetNumberField(TEXT("skeleton"), FirstRootBoneNode);
            }
            TArray<TSharedPtr<FJsonValue>> JointsArr;
            for (int32 NodeIdx : BoneNodeIndices)
            {
                JointsArr.Add(MakeShared<FJsonValueNumber>(NodeIdx));
            }
            SkinObj->SetArrayField(TEXT("joints"), JointsArr);
            Gltf.Skins.Add(MakeShared<FJsonValueObject>(SkinObj));
        }

        TArray<TSharedPtr<FJsonValue>> Primitives;
        TArray<TSharedPtr<FJsonValue>> SidecarSections;
        int32 TotalVerts = 0;
        int32 TotalTris = 0;
        bool bAnyCloth = false;
        float MinWeightSum = FLT_MAX;
        float MaxWeightSum = 0.0f;

        for (int32 SecIdx = 0; SecIdx < Model.Sections.Num(); ++SecIdx)
        {
            const FAlbionMeshSection& Sec = Model.Sections[SecIdx];
            const int32 VCount = Sec.Vertices.Num();
            const int32 ICount = Sec.Triangles.Num();
            if (VCount == 0 || ICount < 3) continue;

            bAnyCloth = bAnyCloth || Sec.bHasCloth;

            // Export referenced textures
            const FExportedTextureRecord* DiffTex = Ctx.ExportTextureIfNeeded(Sec.DiffuseTexturePath);
            const FExportedTextureRecord* NormTex = Ctx.ExportTextureIfNeeded(Sec.NormalTexturePath);
            const FExportedTextureRecord* SpecTex = Ctx.ExportTextureIfNeeded(Sec.SpecularTexturePath);
            const FExportedTextureRecord* EmisTex = Ctx.ExportTextureIfNeeded(Sec.EmissiveTexturePath);

            const bool bCutout = DiffTex && DiffTex->bHasCutoutAlpha;
            const bool bBlend = DiffTex && DiffTex->bHasAlpha && !bCutout;
            const FString AlphaMode = bCutout ? TEXT("MASK") : (bBlend ? TEXT("BLEND") : TEXT("OPAQUE"));

            // Build glTF Material
            const int32 MatIndex = Gltf.Materials.Num();
            {
                TSharedRef<FJsonObject> MatObj = MakeShared<FJsonObject>();
                const FString MatName = Sec.MaterialName.IsEmpty()
                    ? FString::Printf(TEXT("material_%d"), SecIdx)
                    : Sec.MaterialName;
                MatObj->SetStringField(TEXT("name"), MatName);

                TSharedRef<FJsonObject> Pbr = MakeShared<FJsonObject>();
                Pbr->SetNumberField(TEXT("metallicFactor"), 0.0);
                Pbr->SetNumberField(TEXT("roughnessFactor"), 0.85);
                if (DiffTex)
                {
                    const int32 TexIdx = Gltf.GetOrAddTexture(ComputeRelativeUri(AbsGlbPath, DiffTex->AbsPngPath));
                    if (TexIdx != INDEX_NONE)
                    {
                        TSharedRef<FJsonObject> TexInfo = MakeShared<FJsonObject>();
                        TexInfo->SetNumberField(TEXT("index"), TexIdx);
                        Pbr->SetObjectField(TEXT("baseColorTexture"), TexInfo);
                    }
                }
                MatObj->SetObjectField(TEXT("pbrMetallicRoughness"), Pbr);

                if (NormTex)
                {
                    const int32 TexIdx = Gltf.GetOrAddTexture(ComputeRelativeUri(AbsGlbPath, NormTex->AbsPngPath));
                    if (TexIdx != INDEX_NONE)
                    {
                        TSharedRef<FJsonObject> TexInfo = MakeShared<FJsonObject>();
                        TexInfo->SetNumberField(TEXT("index"), TexIdx);
                        MatObj->SetObjectField(TEXT("normalTexture"), TexInfo);
                    }
                }
                if (EmisTex)
                {
                    const int32 TexIdx = Gltf.GetOrAddTexture(ComputeRelativeUri(AbsGlbPath, EmisTex->AbsPngPath));
                    if (TexIdx != INDEX_NONE)
                    {
                        TSharedRef<FJsonObject> TexInfo = MakeShared<FJsonObject>();
                        TexInfo->SetNumberField(TEXT("index"), TexIdx);
                        MatObj->SetObjectField(TEXT("emissiveTexture"), TexInfo);
                        const double EF = FMath::Clamp(static_cast<double>(Sec.EmissiveScale > 0.0f ? Sec.EmissiveScale : 1.0f), 0.0, 1.0);
                        TArray<TSharedPtr<FJsonValue>> EmArr;
                        EmArr.Add(MakeShared<FJsonValueNumber>(EF));
                        EmArr.Add(MakeShared<FJsonValueNumber>(EF));
                        EmArr.Add(MakeShared<FJsonValueNumber>(EF));
                        MatObj->SetArrayField(TEXT("emissiveFactor"), EmArr);
                    }
                }

                if (bCutout)
                {
                    MatObj->SetStringField(TEXT("alphaMode"), TEXT("MASK"));
                    MatObj->SetNumberField(TEXT("alphaCutoff"), 0.5);
                    MatObj->SetBoolField(TEXT("doubleSided"), true);
                }
                else if (bBlend)
                {
                    MatObj->SetStringField(TEXT("alphaMode"), TEXT("BLEND"));
                }

                Gltf.Materials.Add(MakeShared<FJsonValueObject>(MatObj));
            }

            // Record material sidecar section
            {
                TSharedRef<FJsonObject> SecJson = MakeShared<FJsonObject>();
                SecJson->SetNumberField(TEXT("sectionIndex"), SecIdx);
                SecJson->SetStringField(TEXT("materialName"), Sec.MaterialName);
                SecJson->SetStringField(TEXT("hideRegion"), Sec.HideRegion);
                SecJson->SetNumberField(TEXT("shaderType"), static_cast<double>(Sec.ShaderType));
                SecJson->SetBoolField(TEXT("isSkinned"), Sec.bIsSkinned);
                SecJson->SetBoolField(TEXT("hasCloth"), Sec.bHasCloth);
                SecJson->SetStringField(TEXT("diffuseSource"), Sec.DiffuseTexturePath);
                SecJson->SetStringField(TEXT("diffusePng"), DiffTex ? DiffTex->RelPngPath : FString());
                SecJson->SetStringField(TEXT("normalSource"), Sec.NormalTexturePath);
                SecJson->SetStringField(TEXT("normalPng"), NormTex ? NormTex->RelPngPath : FString());
                SecJson->SetStringField(TEXT("specularSource"), Sec.SpecularTexturePath);
                SecJson->SetStringField(TEXT("specularPng"), SpecTex ? SpecTex->RelPngPath : FString());
                SecJson->SetStringField(TEXT("emissiveSource"), Sec.EmissiveTexturePath);
                SecJson->SetStringField(TEXT("emissivePng"), EmisTex ? EmisTex->RelPngPath : FString());
                SecJson->SetNumberField(TEXT("emissiveScale"), static_cast<double>(Sec.EmissiveScale));
                SecJson->SetStringField(TEXT("alphaMode"), AlphaMode);
                SecJson->SetBoolField(TEXT("hasAlpha"), DiffTex ? DiffTex->bHasAlpha : false);
                SecJson->SetBoolField(TEXT("hasCutoutAlpha"), bCutout);
                SidecarSections.Add(MakeShared<FJsonValueObject>(SecJson));
            }

            // Positions & Normals & UVs
            TArray<float> PosData;
            TArray<float> NormData;
            TArray<float> UvData;
            PosData.SetNumUninitialized(VCount * 3);
            NormData.SetNumUninitialized(VCount * 3);
            UvData.SetNumUninitialized(VCount * 2);

            FVector3f MinP(FLT_MAX, FLT_MAX, FLT_MAX);
            FVector3f MaxP(-FLT_MAX, -FLT_MAX, -FLT_MAX);

            for (int32 v = 0; v < VCount; ++v)
            {
                const FVector3f P = UnrealPosToGltf(Sec.Vertices[v]);
                PosData[v * 3 + 0] = P.X;
                PosData[v * 3 + 1] = P.Y;
                PosData[v * 3 + 2] = P.Z;
                MinP.X = FMath::Min(MinP.X, P.X);
                MinP.Y = FMath::Min(MinP.Y, P.Y);
                MinP.Z = FMath::Min(MinP.Z, P.Z);
                MaxP.X = FMath::Max(MaxP.X, P.X);
                MaxP.Y = FMath::Max(MaxP.Y, P.Y);
                MaxP.Z = FMath::Max(MaxP.Z, P.Z);

                const FVector3f N = (v < Sec.Normals.Num())
                    ? UnrealDirToGltf(Sec.Normals[v])
                    : FVector3f(0.0f, 1.0f, 0.0f);
                NormData[v * 3 + 0] = N.X;
                NormData[v * 3 + 1] = N.Y;
                NormData[v * 3 + 2] = N.Z;

                const FVector2D UV = (v < Sec.UVs.Num()) ? Sec.UVs[v] : FVector2D::ZeroVector;
                UvData[v * 2 + 0] = FMath::IsFinite(UV.X) ? static_cast<float>(UV.X) : 0.0f;
                UvData[v * 2 + 1] = FMath::IsFinite(UV.Y) ? static_cast<float>(UV.Y) : 0.0f;
            }

            TArray<double> MinArr = { MinP.X, MinP.Y, MinP.Z };
            TArray<double> MaxArr = { MaxP.X, MaxP.Y, MaxP.Z };

            const int32 PosBv = Gltf.AddBufferView(PosData.GetData(), PosData.Num() * sizeof(float), 34962);
            const int32 PosAcc = Gltf.AddAccessor(PosBv, 5126, VCount, TEXT("VEC3"), &MinArr, &MaxArr);

            const int32 NormBv = Gltf.AddBufferView(NormData.GetData(), NormData.Num() * sizeof(float), 34962);
            const int32 NormAcc = Gltf.AddAccessor(NormBv, 5126, VCount, TEXT("VEC3"));

            const int32 UvBv = Gltf.AddBufferView(UvData.GetData(), UvData.Num() * sizeof(float), 34962);
            const int32 UvAcc = Gltf.AddAccessor(UvBv, 5126, VCount, TEXT("VEC2"));

            TSharedRef<FJsonObject> Attrs = MakeShared<FJsonObject>();
            Attrs->SetNumberField(TEXT("POSITION"), PosAcc);
            Attrs->SetNumberField(TEXT("NORMAL"), NormAcc);
            Attrs->SetNumberField(TEXT("TEXCOORD_0"), UvAcc);

            // Skinning JOINTS_0 + WEIGHTS_0 (all primitives of a skinned mesh must have JOINTS_0/WEIGHTS_0)
            if (bSkinnedModel)
            {
                const int32 MaxBone = Model.Bones.Num() - 1;
                TArray<uint16> JointsData;
                TArray<float> WeightsData;
                JointsData.SetNumUninitialized(VCount * 4);
                WeightsData.SetNumUninitialized(VCount * 4);

                const bool bHasPerVertSkin = Sec.bIsSkinned &&
                    Sec.BoneIndices.Num() == VCount &&
                    Sec.BoneWeights.Num() == VCount;

                for (int32 v = 0; v < VCount; ++v)
                {
                    uint16 J[4] = { 0, 0, 0, 0 };
                    float W[4] = { 1.0f, 0.0f, 0.0f, 0.0f };
                    if (bHasPerVertSkin)
                    {
                        const FIntVector4& Bi = Sec.BoneIndices[v];
                        const FVector4f& Bw = Sec.BoneWeights[v];
                        const int32 RawJ[4] = { Bi.X, Bi.Y, Bi.Z, Bi.W };
                        const float RawW[4] = { Bw.X, Bw.Y, Bw.Z, Bw.W };
                        float Sum = 0.0f;
                        for (int32 k = 0; k < 4; ++k)
                        {
                            const float ClampedW = (FMath::IsFinite(RawW[k]) && RawW[k] > 0.0f) ? RawW[k] : 0.0f;
                            if (ClampedW > 0.0f && RawJ[k] >= 0 && RawJ[k] <= MaxBone)
                            {
                                J[k] = static_cast<uint16>(RawJ[k]);
                                W[k] = ClampedW;
                                Sum += ClampedW;
                            }
                            else
                            {
                                J[k] = 0;
                                W[k] = 0.0f;
                            }
                        }
                        if (Sum > 1e-6f)
                        {
                            const float InvSum = 1.0f / Sum;
                            for (int32 k = 0; k < 4; ++k) W[k] *= InvSum;
                        }
                        else
                        {
                            J[0] = 0; J[1] = 0; J[2] = 0; J[3] = 0;
                            W[0] = 1.0f; W[1] = 0.0f; W[2] = 0.0f; W[3] = 0.0f;
                        }
                    }

                    const float CheckSum = W[0] + W[1] + W[2] + W[3];
                    MinWeightSum = FMath::Min(MinWeightSum, CheckSum);
                    MaxWeightSum = FMath::Max(MaxWeightSum, CheckSum);

                    for (int32 k = 0; k < 4; ++k)
                    {
                        JointsData[v * 4 + k] = J[k];
                        WeightsData[v * 4 + k] = W[k];
                    }
                }

                const int32 JntBv = Gltf.AddBufferView(JointsData.GetData(), JointsData.Num() * sizeof(uint16), 34962);
                const int32 JntAcc = Gltf.AddAccessor(JntBv, 5123, VCount, TEXT("VEC4")); // UNSIGNED_SHORT

                const int32 WgtBv = Gltf.AddBufferView(WeightsData.GetData(), WeightsData.Num() * sizeof(float), 34962);
                const int32 WgtAcc = Gltf.AddAccessor(WgtBv, 5126, VCount, TEXT("VEC4")); // FLOAT

                Attrs->SetNumberField(TEXT("JOINTS_0"), JntAcc);
                Attrs->SetNumberField(TEXT("WEIGHTS_0"), WgtAcc);
            }

            // Indices: swap winding back (I0, I2, I1) for RH glTF CCW
            const int32 ValidTriCount = ICount / 3;
            const int32 UseIdxCount = ValidTriCount * 3;
            int32 IdxAcc = INDEX_NONE;
            if (VCount < 65535)
            {
                TArray<uint16> Idx16;
                Idx16.SetNumUninitialized(UseIdxCount);
                for (int32 t = 0; t < ValidTriCount; ++t)
                {
                    Idx16[t * 3 + 0] = static_cast<uint16>(Sec.Triangles[t * 3 + 0]);
                    Idx16[t * 3 + 1] = static_cast<uint16>(Sec.Triangles[t * 3 + 2]);
                    Idx16[t * 3 + 2] = static_cast<uint16>(Sec.Triangles[t * 3 + 1]);
                }
                const int32 IdxBv = Gltf.AddBufferView(Idx16.GetData(), Idx16.Num() * sizeof(uint16), 34963);
                IdxAcc = Gltf.AddAccessor(IdxBv, 5123, UseIdxCount, TEXT("SCALAR"));
            }
            else
            {
                TArray<uint32> Idx32;
                Idx32.SetNumUninitialized(UseIdxCount);
                for (int32 t = 0; t < ValidTriCount; ++t)
                {
                    Idx32[t * 3 + 0] = static_cast<uint32>(Sec.Triangles[t * 3 + 0]);
                    Idx32[t * 3 + 1] = static_cast<uint32>(Sec.Triangles[t * 3 + 2]);
                    Idx32[t * 3 + 2] = static_cast<uint32>(Sec.Triangles[t * 3 + 1]);
                }
                const int32 IdxBv = Gltf.AddBufferView(Idx32.GetData(), Idx32.Num() * sizeof(uint32), 34963);
                IdxAcc = Gltf.AddAccessor(IdxBv, 5125, UseIdxCount, TEXT("SCALAR"));
            }

            TSharedRef<FJsonObject> Prim = MakeShared<FJsonObject>();
            Prim->SetObjectField(TEXT("attributes"), Attrs);
            Prim->SetNumberField(TEXT("indices"), IdxAcc);
            Prim->SetNumberField(TEXT("material"), MatIndex);
            Primitives.Add(MakeShared<FJsonValueObject>(Prim));

            TotalVerts += VCount;
            TotalTris += ValidTriCount;
        }

        if (Primitives.Num() == 0)
        {
            OutError = TEXT("Model produced zero valid geometry primitives");
            return false;
        }

        const FString ModelStem = FAlbionAssetDecoders::GetPathStem(Model.VirtualPath);
        TSharedRef<FJsonObject> MeshObj = MakeShared<FJsonObject>();
        MeshObj->SetStringField(TEXT("name"), ModelStem);
        MeshObj->SetArrayField(TEXT("primitives"), Primitives);
        Gltf.Meshes.Add(MakeShared<FJsonValueObject>(MeshObj));

        TSharedRef<FJsonObject> MeshNode = MakeShared<FJsonObject>();
        MeshNode->SetStringField(TEXT("name"), ModelStem);
        MeshNode->SetNumberField(TEXT("mesh"), 0);
        if (bSkinnedModel)
        {
            MeshNode->SetNumberField(TEXT("skin"), 0);
        }
        const int32 MeshNodeIdx = Gltf.Nodes.Num();
        Gltf.Nodes.Add(MakeShared<FJsonValueObject>(MeshNode));
        Gltf.SceneRootNodes.Add(MeshNodeIdx);

        if (!Gltf.SaveGlb(AbsGlbPath, OutError))
        {
            return false;
        }

        // Write material sidecar JSON
        {
            TSharedRef<FJsonObject> Sidecar = MakeShared<FJsonObject>();
            Sidecar->SetStringField(TEXT("sourceModel"), Model.VirtualPath);
            Sidecar->SetStringField(TEXT("glbPath"), RelGlbPath);
            Sidecar->SetArrayField(TEXT("sections"), SidecarSections);
            FString SidecarJson;
            TSharedRef<TJsonWriter<>> Sw = TJsonWriterFactory<>::Create(&SidecarJson);
            FJsonSerializer::Serialize(Sidecar, Sw);
            IFileManager::Get().MakeDirectory(*FPaths::GetPath(AbsSidecarPath), true);
            FFileHelper::SaveStringToFile(SidecarJson, *AbsSidecarPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
        }

        ++Ctx.Summary.ModelsExported;
        if (bSkinnedModel)
        {
            ++Ctx.Summary.SkinnedMeshesExported;
        }
        else
        {
            ++Ctx.Summary.StaticMeshesExported;
        }

        TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("sourcePath"), Model.VirtualPath);
        Entry->SetStringField(TEXT("sourceHash"), FString::Printf(TEXT("0x%08X"), FAlbionBnkFileSystem::HashResourcePath(Model.VirtualPath)));
        Entry->SetStringField(TEXT("outputPath"), RelGlbPath);
        Entry->SetStringField(TEXT("materialSidecarPath"), RelSidecarPath);
        Entry->SetStringField(TEXT("type"), bSkinnedModel ? TEXT("skinned_mesh") : TEXT("static_mesh"));
        Entry->SetNumberField(TEXT("sectionCount"), Primitives.Num());
        Entry->SetNumberField(TEXT("vertexCount"), TotalVerts);
        Entry->SetNumberField(TEXT("triangleCount"), TotalTris);
        Entry->SetNumberField(TEXT("boneCount"), Model.Bones.Num());
        Entry->SetBoolField(TEXT("hasCloth"), bAnyCloth);
        if (bSkinnedModel)
        {
            Entry->SetStringField(TEXT("animationRig"), RigTag);
            Entry->SetNumberField(TEXT("matchedAnimCount"), MatchedAnimCount);
            Entry->SetNumberField(TEXT("weightsMinSum"), MinWeightSum <= 2.0f ? static_cast<double>(MinWeightSum) : 0.0);
            Entry->SetNumberField(TEXT("weightsMaxSum"), static_cast<double>(MaxWeightSum));
        }
        Ctx.ManifestModels.Add(MakeShared<FJsonValueObject>(Entry));
        return true;
    }

    bool ExportAnimationGlb(
        FExporterContext& Ctx,
        const FAlbionAnimBank& AnimBank,
        const FAlbionAnimClip& Clip,
        const TArray<FAlbionBone>& TargetBones,
        const FString& TargetSkeletonModelPath,
        const FString& RigTag,
        const TArray<int32>& TrackToBone,
        int32 MatchedBoneCount,
        FString& OutError)
    {
        FAlbionDecodedAnimClip Decoded;
        if (!AnimBank.DecodeClipAllFrames(Clip, Decoded, OutError))
        {
            return false;
        }
        if (Decoded.FrameCount <= 0 || Decoded.BoneCount <= 0)
        {
            OutError = TEXT("Decoded animation has zero frames or bones");
            return false;
        }

        const FString RelGlbPath = FString::Printf(TEXT("animations/%s/%s.glb"), *RigTag, *Clip.Name);
        const FString AbsGlbPath = FPaths::Combine(Ctx.Opts.OutputDirectory, TEXT("animations"), RigTag, Clip.Name + TEXT(".glb"));

        FGltfBuilder Gltf;
        TArray<int32> BoneNodeIndices;
        TArray<FMat4D> GlobalRest;
        int32 FirstRoot = INDEX_NONE;
        Gltf.BuildSkeletonNodes(TargetBones, BoneNodeIndices, GlobalRest, FirstRoot);

        // Shared timestamps accessor (SCALAR FLOAT)
        const int32 FrameCount = Decoded.FrameCount;
        TArray<float> Times;
        Times.SetNumUninitialized(FrameCount);
        for (int32 f = 0; f < FrameCount; ++f)
        {
            Times[f] = static_cast<float>(f) / Decoded.Fps;
        }
        TArray<double> MinT = { Times[0] };
        TArray<double> MaxT = { Times[FrameCount - 1] };
        const int32 TimeBv = Gltf.AddBufferView(Times.GetData(), Times.Num() * sizeof(float), 0);
        const int32 TimeAcc = Gltf.AddAccessor(TimeBv, 5126, FrameCount, TEXT("SCALAR"), &MinT, &MaxT);

        TArray<TSharedPtr<FJsonValue>> Channels;
        TArray<TSharedPtr<FJsonValue>> Samplers;

        const int32 TrackLimit = FMath::Min(TrackToBone.Num(), Decoded.BoneCount);
        TSet<int32> UsedTargetNodes;

        for (int32 Track = 0; Track < TrackLimit; ++Track)
        {
            const int32 BoneIdx = TrackToBone[Track];
            if (BoneIdx < 0 || BoneIdx >= TargetBones.Num()) continue;
            const int32 NodeIdx = BoneNodeIndices[BoneIdx];
            if (UsedTargetNodes.Contains(NodeIdx)) continue;
            UsedTargetNodes.Add(NodeIdx);

            // Rotation channel (VEC4 FLOAT xyzw, normalized, hemisphere-continuous)
            TArray<float> RotData;
            RotData.SetNumUninitialized(FrameCount * 4);
            FQuat4f PrevQ = FQuat4f::Identity;
            for (int32 f = 0; f < FrameCount; ++f)
            {
                FQuat4f Q = GuestQuatToGltf(Decoded.Quats[f * Decoded.BoneCount + Track]);
                if (f > 0)
                {
                    const float Dot = PrevQ.X * Q.X + PrevQ.Y * Q.Y + PrevQ.Z * Q.Z + PrevQ.W * Q.W;
                    if (Dot < 0.0f)
                    {
                        Q.X = -Q.X; Q.Y = -Q.Y; Q.Z = -Q.Z; Q.W = -Q.W;
                    }
                }
                PrevQ = Q;
                RotData[f * 4 + 0] = Q.X;
                RotData[f * 4 + 1] = Q.Y;
                RotData[f * 4 + 2] = Q.Z;
                RotData[f * 4 + 3] = Q.W;
            }
            const int32 RotBv = Gltf.AddBufferView(RotData.GetData(), RotData.Num() * sizeof(float), 0);
            const int32 RotAcc = Gltf.AddAccessor(RotBv, 5126, FrameCount, TEXT("VEC4"));

            const int32 RotSamplerIdx = Samplers.Num();
            {
                TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
                S->SetNumberField(TEXT("input"), TimeAcc);
                S->SetStringField(TEXT("interpolation"), TEXT("LINEAR"));
                S->SetNumberField(TEXT("output"), RotAcc);
                Samplers.Add(MakeShared<FJsonValueObject>(S));

                TSharedRef<FJsonObject> Ch = MakeShared<FJsonObject>();
                Ch->SetNumberField(TEXT("sampler"), RotSamplerIdx);
                TSharedRef<FJsonObject> Target = MakeShared<FJsonObject>();
                Target->SetNumberField(TEXT("node"), NodeIdx);
                Target->SetStringField(TEXT("path"), TEXT("rotation"));
                Ch->SetObjectField(TEXT("target"), Target);
                Channels.Add(MakeShared<FJsonValueObject>(Ch));
            }

            // Translation channel for every non-root bone (Fable II sub_82208040 rule)
            if (TargetBones[BoneIdx].ParentId >= 0)
            {
                TArray<float> PosData;
                PosData.SetNumUninitialized(FrameCount * 3);
                for (int32 f = 0; f < FrameCount; ++f)
                {
                    const FVector3f P = GuestPosToGltf(Decoded.Trans[f * Decoded.BoneCount + Track]);
                    PosData[f * 3 + 0] = P.X;
                    PosData[f * 3 + 1] = P.Y;
                    PosData[f * 3 + 2] = P.Z;
                }
                const int32 PosBv = Gltf.AddBufferView(PosData.GetData(), PosData.Num() * sizeof(float), 0);
                const int32 PosAcc = Gltf.AddAccessor(PosBv, 5126, FrameCount, TEXT("VEC3"));

                const int32 PosSamplerIdx = Samplers.Num();
                TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
                S->SetNumberField(TEXT("input"), TimeAcc);
                S->SetStringField(TEXT("interpolation"), TEXT("LINEAR"));
                S->SetNumberField(TEXT("output"), PosAcc);
                Samplers.Add(MakeShared<FJsonValueObject>(S));

                TSharedRef<FJsonObject> Ch = MakeShared<FJsonObject>();
                Ch->SetNumberField(TEXT("sampler"), PosSamplerIdx);
                TSharedRef<FJsonObject> Target = MakeShared<FJsonObject>();
                Target->SetNumberField(TEXT("node"), NodeIdx);
                Target->SetStringField(TEXT("path"), TEXT("translation"));
                Ch->SetObjectField(TEXT("target"), Target);
                Channels.Add(MakeShared<FJsonValueObject>(Ch));
            }
        }

        if (Channels.Num() == 0)
        {
            OutError = TEXT("No animation channels mapped to target skeleton");
            return false;
        }

        TSharedRef<FJsonObject> AnimObj = MakeShared<FJsonObject>();
        AnimObj->SetStringField(TEXT("name"), Clip.Name);
        AnimObj->SetArrayField(TEXT("channels"), Channels);
        AnimObj->SetArrayField(TEXT("samplers"), Samplers);
        Gltf.Animations.Add(MakeShared<FJsonValueObject>(AnimObj));

        if (!Gltf.SaveGlb(AbsGlbPath, OutError))
        {
            return false;
        }

        ++Ctx.Summary.AnimationsExported;

        TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
        Entry->SetStringField(TEXT("clipKey0"), FString::Printf(TEXT("0x%08X"), Clip.Key0));
        Entry->SetStringField(TEXT("trackMapKey1"), FString::Printf(TEXT("0x%08X"), Clip.Key1));
        Entry->SetStringField(TEXT("name"), Clip.Name);
        Entry->SetStringField(TEXT("outputPath"), RelGlbPath);
        Entry->SetStringField(TEXT("animationRig"), RigTag);
        Entry->SetStringField(TEXT("targetSkeleton"), TargetSkeletonModelPath);
        Entry->SetNumberField(TEXT("boneCount"), Decoded.BoneCount);
        Entry->SetNumberField(TEXT("matchedBoneCount"), MatchedBoneCount);
        Entry->SetNumberField(TEXT("channelCount"), Channels.Num());
        Entry->SetNumberField(TEXT("frameCount"), FrameCount);
        Entry->SetNumberField(TEXT("fps"), static_cast<double>(Decoded.Fps));
        Entry->SetNumberField(TEXT("durationSeconds"), static_cast<double>(Decoded.DurationSeconds));
        Entry->SetNumberField(TEXT("eventCount"), Clip.Events.Num());
        Ctx.ManifestAnimations.Add(MakeShared<FJsonValueObject>(Entry));
        return true;
    }

    bool MatchesFilter(const FString& Path, const TArray<FString>& FilterTokens)
    {
        if (FilterTokens.Num() == 0) return true;
        for (const FString& Tok : FilterTokens)
        {
            if (Path.Contains(Tok, ESearchCase::IgnoreCase)) return true;
        }
        return false;
    }
}

bool FAlbionAssetExporter::ExportAll(
    const FAlbionBnkFileSystem& Fs,
    const FAlbionExportOptions& Options,
    FAlbionExportSummary& OutSummary)
{
    OutSummary = FAlbionExportSummary{};
    if (Options.OutputDirectory.IsEmpty())
    {
        UE_LOG(LogAlbionHost, Error, TEXT("[AssetExport] OutputDirectory is empty"));
        return false;
    }

    IFileManager::Get().MakeDirectory(*Options.OutputDirectory, true);

    TArray<FString> FilterTokens;
    if (!Options.FilterSubstring.IsEmpty())
    {
        FString NormalizedFilter = Options.FilterSubstring;
        NormalizedFilter.ReplaceInline(TEXT(";"), TEXT(","));
        NormalizedFilter.ReplaceInline(TEXT("|"), TEXT(","));
        TArray<FString> RawTokens;
        NormalizedFilter.ParseIntoArray(RawTokens, TEXT(","), true);
        for (FString& T : RawTokens)
        {
            T.TrimStartAndEndInline();
            if (!T.IsEmpty()) FilterTokens.Add(T);
        }
    }

    // Load Fable II animation bank
    FAlbionAnimBank AnimBank;
    FString AnimErr;
    const bool bAnimReady = AnimBank.LoadFromFileSystem(Fs, AnimErr);
    if (bAnimReady)
    {
        UE_LOG(LogAlbionHost, Display, TEXT("[AssetExport] Loaded AnimBank: %d clips, %d skeleton track maps"),
            AnimBank.GetClips().Num(), AnimBank.GetTrackMaps().Num());
    }
    else
    {
        UE_LOG(LogAlbionHost, Warning, TEXT("[AssetExport] AnimBank unavailable: %s"), *AnimErr);
    }

    // Group clips by TrackMapIndex for fast lookup
    TMap<int32, TArray<int32>> ClipsByTrackMap;
    if (bAnimReady)
    {
        const TArray<FAlbionAnimClip>& AllClips = AnimBank.GetClips();
        for (int32 ci = 0; ci < AllClips.Num(); ++ci)
        {
            if (AllClips[ci].TrackMapIndex != INDEX_NONE)
            {
                ClipsByTrackMap.FindOrAdd(AllClips[ci].TrackMapIndex).Add(ci);
            }
        }
    }

    TArray<FString> AllMdls;
    Fs.FindFiles(TEXT(""), TEXT(".mdl"), AllMdls);
    AllMdls.Sort();

    UE_LOG(LogAlbionHost, Display, TEXT("[AssetExport] Found %d .mdl entries in mounted banks (filter='%s', modelLimit=%d, animLimitPerRig=%d)"),
        AllMdls.Num(), *Options.FilterSubstring, Options.ModelLimit, Options.AnimLimitPerRig);

    FExporterContext Ctx(Fs, Options, OutSummary);

    // Track which animation rigs have already been exported so shared rigs aren't duplicated
    TSet<int32> ExportedTrackMaps;

    const int32 EffectiveAnimLimit = (Options.AnimLimitPerRig > 0)
        ? Options.AnimLimitPerRig
        : ((Options.ModelLimit > 0 || FilterTokens.Num() > 0) ? 5 : 0);

    int32 ModelsAttempted = 0;
    for (const FString& MdlPath : AllMdls)
    {
        if (!MatchesFilter(MdlPath, FilterTokens)) continue;
        if (Options.ModelLimit > 0 && OutSummary.ModelsExported >= Options.ModelLimit) break;

        ++ModelsAttempted;
        TArray<uint8> Bytes;
        if (!Fs.ReadFile(MdlPath, Bytes) || Bytes.Num() == 0)
        {
            ++OutSummary.ModelsFailed;
            Ctx.RecordFailure(TEXT("model"), MdlPath, TEXT("ReadFile failed"));
            continue;
        }

        FAlbionDecodedModel Model;
        FString Err;
        if (!FAlbionAssetDecoders::DecodeMdlModel(Bytes, MdlPath, Model, Err))
        {
            ++OutSummary.ModelsFailed;
            Ctx.RecordFailure(TEXT("model"), MdlPath, Err.IsEmpty() ? TEXT("DecodeMdlModel failed") : Err);
            continue;
        }

        // Match all compatible animation TrackMaps if skinned (body locomotion, combat, facial, etc.)
        struct FCompatibleTrackMap
        {
            int32 TrackMapIdx = INDEX_NONE;
            int32 MatchedBones = 0;
            int32 ClipCount = 0;
            TArray<int32> TrackToBone;
        };
        TArray<FCompatibleTrackMap> CompatibleMaps;
        FString RigTag;
        int32 TotalRigClipCount = 0;

        if (bAnimReady && Model.bHasSkinnedSections && Model.Bones.Num() > 0)
        {
            const TArray<FAlbionAnimTrackMap>& Maps = AnimBank.GetTrackMaps();
            for (int32 tmIdx = 0; tmIdx < Maps.Num(); ++tmIdx)
            {
                const TArray<int32>* ClipIndices = ClipsByTrackMap.Find(tmIdx);
                if (!ClipIndices || ClipIndices->Num() == 0) continue;

                TArray<int32> Mapping;
                int32 Matched = 0;
                FAlbionAnimBank::MapTracksToModel(Maps[tmIdx].Bones, Model.Bones, Mapping, Matched);

                const int32 TrackCount = Maps[tmIdx].Bones.Num();
                const int32 MinRequired = FMath::Min(3, TrackCount);
                if (Matched >= MinRequired && Matched * 10 >= TrackCount * 8)
                {
                    FCompatibleTrackMap Comp;
                    Comp.TrackMapIdx = tmIdx;
                    Comp.MatchedBones = Matched;
                    Comp.ClipCount = ClipIndices->Num();
                    Comp.TrackToBone = MoveTemp(Mapping);
                    TotalRigClipCount += Comp.ClipCount;
                    CompatibleMaps.Add(MoveTemp(Comp));
                }
            }

            // Prefer TrackMaps with the most clips (e.g. primary biped locomotion/idle rigs)
            CompatibleMaps.Sort([](const FCompatibleTrackMap& A, const FCompatibleTrackMap& B)
            {
                if (A.ClipCount != B.ClipCount) return A.ClipCount > B.ClipCount;
                return A.MatchedBones > B.MatchedBones;
            });

            if (CompatibleMaps.Num() > 0)
            {
                const uint32 Key1 = AnimBank.GetTrackMaps()[CompatibleMaps[0].TrackMapIdx].Key1;
                RigTag = FString::Printf(TEXT("rig_%08X"), Key1);
            }
        }

        if (!ExportModelGlbAndSidecar(Ctx, Model, RigTag, TotalRigClipCount, Err))
        {
            ++OutSummary.ModelsFailed;
            Ctx.RecordFailure(TEXT("model"), MdlPath, Err);
            continue;
        }

        if (OutSummary.ModelsExported <= 20 || (OutSummary.ModelsExported % 250) == 0)
        {
            UE_LOG(LogAlbionHost, Display, TEXT("[AssetExport] Exported model #%d: %s (skinned=%d bones=%d rig=%s compatibleRigs=%d clips=%d)"),
                OutSummary.ModelsExported, *MdlPath, Model.bHasSkinnedSections ? 1 : 0, Model.Bones.Num(),
                RigTag.IsEmpty() ? TEXT("none") : *RigTag, CompatibleMaps.Num(), TotalRigClipCount);
        }

        // Export animations across compatible skeleton track maps (deduplicated per TrackMap)
        int32 ExportedForModel = 0;
        for (const FCompatibleTrackMap& Comp : CompatibleMaps)
        {
            if (EffectiveAnimLimit > 0 && ExportedForModel >= EffectiveAnimLimit) break;
            if (ExportedTrackMaps.Contains(Comp.TrackMapIdx)) continue;
            ExportedTrackMaps.Add(Comp.TrackMapIdx);

            const uint32 MapKey1 = AnimBank.GetTrackMaps()[Comp.TrackMapIdx].Key1;
            const FString MapRigTag = FString::Printf(TEXT("rig_%08X"), MapKey1);
            const TArray<int32>& ClipIndices = ClipsByTrackMap[Comp.TrackMapIdx];
            const TArray<FAlbionAnimClip>& AllClips = AnimBank.GetClips();

            int32 ExportedForRig = 0;
            for (int32 ClipIdx : ClipIndices)
            {
                if (EffectiveAnimLimit > 0 && ExportedForModel >= EffectiveAnimLimit) break;
                const FAlbionAnimClip& Clip = AllClips[ClipIdx];
                if (Clip.TocFrameCount < 2u || Clip.Fps <= 0.0f) continue;

                FString AnimExportErr;
                if (ExportAnimationGlb(Ctx, AnimBank, Clip, Model.Bones, MdlPath, MapRigTag, Comp.TrackToBone, Comp.MatchedBones, AnimExportErr))
                {
                    ++ExportedForRig;
                    ++ExportedForModel;
                }
                else
                {
                    ++OutSummary.AnimationsFailed;
                    Ctx.RecordFailure(TEXT("animation"), Clip.Name, AnimExportErr);
                }
            }
            if (ExportedForRig > 0)
            {
                UE_LOG(LogAlbionHost, Display, TEXT("[AssetExport] Exported %d animation(s) for %s (target=%s, matchedBones=%d/%d)"),
                    ExportedForRig, *MapRigTag, *MdlPath, Comp.MatchedBones, Model.Bones.Num());
            }
        }
    }

    // Optional full texture export pass (when exporting the full install without filter/limit)
    if (Options.bExportAllTextures)
    {
        TArray<FString> AllTexs;
        Fs.FindFiles(TEXT(""), TEXT(".tex"), AllTexs);
        AllTexs.Sort();
        UE_LOG(LogAlbionHost, Display, TEXT("[AssetExport] Exporting all %d .tex entries..."), AllTexs.Num());
        for (const FString& TexPath : AllTexs)
        {
            if (!MatchesFilter(TexPath, FilterTokens)) continue;
            Ctx.ExportTextureIfNeeded(TexPath);
        }
    }

    // Write manifest.json
    TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
    {
        TSharedRef<FJsonObject> SumObj = MakeShared<FJsonObject>();
        SumObj->SetNumberField(TEXT("modelsExported"), OutSummary.ModelsExported);
        SumObj->SetNumberField(TEXT("staticMeshesExported"), OutSummary.StaticMeshesExported);
        SumObj->SetNumberField(TEXT("skinnedMeshesExported"), OutSummary.SkinnedMeshesExported);
        SumObj->SetNumberField(TEXT("modelsFailed"), OutSummary.ModelsFailed);
        SumObj->SetNumberField(TEXT("animationsExported"), OutSummary.AnimationsExported);
        SumObj->SetNumberField(TEXT("animationsFailed"), OutSummary.AnimationsFailed);
        SumObj->SetNumberField(TEXT("texturesExported"), OutSummary.TexturesExported);
        SumObj->SetNumberField(TEXT("texturesFailed"), OutSummary.TexturesFailed);
        SumObj->SetStringField(TEXT("filter"), Options.FilterSubstring);
        SumObj->SetNumberField(TEXT("modelLimit"), Options.ModelLimit);
        SumObj->SetNumberField(TEXT("animLimitPerRig"), EffectiveAnimLimit);

        TSharedRef<FJsonObject> FailReasons = MakeShared<FJsonObject>();
        for (const TPair<FString, int32>& Pair : OutSummary.FailureReasonCounts)
        {
            FailReasons->SetNumberField(Pair.Key, Pair.Value);
        }
        SumObj->SetObjectField(TEXT("failureReasons"), FailReasons);
        Manifest->SetObjectField(TEXT("summary"), SumObj);
    }
    Manifest->SetArrayField(TEXT("models"), Ctx.ManifestModels);
    Manifest->SetArrayField(TEXT("animations"), Ctx.ManifestAnimations);
    Manifest->SetArrayField(TEXT("textures"), Ctx.ManifestTextures);
    Manifest->SetArrayField(TEXT("failures"), Ctx.ManifestFailures);

    FString ManifestJson;
    TSharedRef<TJsonWriter<>> Mw = TJsonWriterFactory<>::Create(&ManifestJson);
    FJsonSerializer::Serialize(Manifest, Mw);
    const FString ManifestPath = FPaths::Combine(Options.OutputDirectory, TEXT("manifest.json"));
    FFileHelper::SaveStringToFile(ManifestJson, *ManifestPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);

    UE_LOG(LogAlbionHost, Display,
        TEXT("[AssetExport SUMMARY] models=%d (static=%d skinned=%d fail=%d) anims=%d (fail=%d) textures=%d (fail=%d) manifest=%s"),
        OutSummary.ModelsExported, OutSummary.StaticMeshesExported, OutSummary.SkinnedMeshesExported, OutSummary.ModelsFailed,
        OutSummary.AnimationsExported, OutSummary.AnimationsFailed,
        OutSummary.TexturesExported, OutSummary.TexturesFailed,
        *ManifestPath);

    return OutSummary.ModelsExported > 0 || OutSummary.TexturesExported > 0 || OutSummary.AnimationsExported > 0;
}
