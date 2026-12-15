#include "AlbionAssetDecoders.h"
#include "AlbionBnkFileSystem.h"
#include "AlbionHostBridge.h"

namespace
{
    struct FBigEndianReader
    {
        const uint8* Data = nullptr;
        int32 Size = 0;
        int32 Pos = 0;

        FBigEndianReader(const uint8* InData, int32 InSize)
            : Data(InData), Size(InSize), Pos(0) {}

        bool Need(int32 N) const { return N >= 0 && Pos + N <= Size; }
        bool Skip(int32 N) { if (!Need(N)) return false; Pos += N; return true; }

        bool U8(uint8& Out)
        {
            if (!Need(1)) return false;
            Out = Data[Pos++];
            return true;
        }

        bool U16(uint16& Out)
        {
            if (!Need(2)) return false;
            Out = (static_cast<uint16>(Data[Pos]) << 8) | Data[Pos + 1];
            Pos += 2;
            return true;
        }

        bool U32(uint32& Out)
        {
            if (!Need(4)) return false;
            Out = (static_cast<uint32>(Data[Pos]) << 24) |
                  (static_cast<uint32>(Data[Pos + 1]) << 16) |
                  (static_cast<uint32>(Data[Pos + 2]) << 8) |
                  static_cast<uint32>(Data[Pos + 3]);
            Pos += 4;
            return true;
        }

        bool U64(uint64& Out)
        {
            uint32 Hi = 0, Lo = 0;
            if (!U32(Hi) || !U32(Lo)) return false;
            Out = (static_cast<uint64>(Hi) << 32) | Lo;
            return true;
        }

        bool F32(float& Out)
        {
            uint32 Raw = 0;
            if (!U32(Raw)) return false;
            FMemory::Memcpy(&Out, &Raw, sizeof(float));
            return true;
        }

        bool Strz(FString& Out, int32 MaxLen = 8192)
        {
            const int32 Limit = FMath::Min(Size, Pos + MaxLen);
            int32 End = Pos;
            while (End < Limit && Data[End] != 0) ++End;
            if (End >= Size || Data[End] != 0) return false;
            FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Data + Pos), End - Pos);
            Out = FString(Conv.Length(), Conv.Get());
            Pos = End + 1;
            return true;
        }
    };

    uint32 ReadU32BEAt(const uint8* Data, int32 At)
    {
        return (static_cast<uint32>(Data[At]) << 24) |
               (static_cast<uint32>(Data[At + 1]) << 16) |
               (static_cast<uint32>(Data[At + 2]) << 8) |
               static_cast<uint32>(Data[At + 3]);
    }

    float ReadF32BEAt(const uint8* Data, int32 At)
    {
        const uint32 Raw = ReadU32BEAt(Data, At);
        float F = 0.0f;
        FMemory::Memcpy(&F, &Raw, sizeof(float));
        return F;
    }

    FVector DecodeNormal11_11_10(uint32 Packed)
    {
        int32 Ix = static_cast<int32>(Packed & 0x7FFu);
        if (Ix & 0x400) Ix -= 0x800;
        int32 Iy = static_cast<int32>((Packed >> 11) & 0x7FFu);
        if (Iy & 0x400) Iy -= 0x800;
        int32 Iz = static_cast<int32>((Packed >> 22) & 0x3FFu);
        if (Iz & 0x200) Iz -= 0x400;
        FVector N(Ix / 1023.0f, Iy / 1023.0f, Iz / 511.0f);
        return N.GetSafeNormal(1e-6f, FVector::UpVector);
    }

    void BuildTrianglesFromStrip(const uint16* Strip, int32 StripLen, TArray<uint32>& OutIndices)
    {
        OutIndices.Reset();
        if (StripLen < 3) return;
        OutIndices.Reserve((StripLen - 2) * 3);

        constexpr uint16 Restart = 0xFFFF;
        bool bWind = false;
        uint16 A = Strip[0];
        uint16 B = Strip[1];

        for (int32 i = 2; i < StripLen; ++i)
        {
            const uint16 C = Strip[i];
            if (A == Restart || B == Restart || C == Restart)
            {
                int32 j = i + 1;
                while (j < StripLen && Strip[j] == Restart) ++j;
                if (j + 1 < StripLen)
                {
                    A = Strip[j];
                    B = Strip[j + 1];
                    i = j + 1;
                    bWind = false;
                    continue;
                }
                break;
            }
            if (A != B && B != C && C != A)
            {
                OutIndices.Add(bWind ? B : A);
                OutIndices.Add(bWind ? A : B);
                OutIndices.Add(C);
            }
            A = B;
            B = C;
            bWind = !bWind;
        }
    }

    int32 TiledBlockIndex(int32 X, int32 Y, int32 AlignedWidthBlocks, int32 Log2BlockBytes)
    {
        const int32 Macro = ((X >> 5) + (Y >> 5) * (AlignedWidthBlocks >> 5)) << (Log2BlockBytes + 7);
        const int32 Micro = ((X & 7) + ((Y & 0xE) << 2)) << Log2BlockBytes;
        const int32 Offset = Macro + ((Micro & ~0xF) << 1) + (Micro & 0xF) + ((Y & 1) << 4);
        const int32 Address =
            ((Offset & ~0x1FF) << 3)
            + ((Y & 16) << 7)
            + ((Offset & 0x1C0) << 2)
            + ((((Y & 8) >> 2) + (X >> 3)) & 3) * 64
            + (Offset & 0x3F);
        return Address >> Log2BlockBytes;
    }

    uint32 EhfTiledX(uint32 BlockOffset, uint32 WidthBlocks, uint32 TexelPitch)
    {
        const uint32 AlignedWidth = (WidthBlocks + 31u) & ~31u;
        const uint32 LogBpp = (TexelPitch >> 2) + ((TexelPitch >> 1) >> (TexelPitch >> 2));
        const uint32 OffByte = BlockOffset << LogBpp;
        const uint32 OffTile = ((OffByte & ~0xFFFu) >> 3) + ((OffByte & 0x700u) >> 2) + (OffByte & 0x3Fu);
        const uint32 OffMacro = OffTile >> (7u + LogBpp);
        const uint32 MacroX = (OffMacro % FMath::Max(1u, AlignedWidth >> 5)) << 2;
        const uint32 Tile = (((OffTile >> (5u + LogBpp)) & 2u) + (OffByte >> 6)) & 3u;
        const uint32 Macro = (MacroX + Tile) << 3;
        const uint32 Micro = ((((OffTile >> 1) & ~0xFu) + (OffTile & 0xFu)) & ((TexelPitch << 3) - 1u)) >> LogBpp;
        return Macro + Micro;
    }

    uint32 EhfTiledY(uint32 BlockOffset, uint32 WidthBlocks, uint32 TexelPitch)
    {
        const uint32 AlignedWidth = (WidthBlocks + 31u) & ~31u;
        const uint32 LogBpp = (TexelPitch >> 2) + ((TexelPitch >> 1) >> (TexelPitch >> 2));
        const uint32 OffByte = BlockOffset << LogBpp;
        const uint32 OffTile = ((OffByte & ~0xFFFu) >> 3) + ((OffByte & 0x700u) >> 2) + (OffByte & 0x3Fu);
        const uint32 OffMacro = OffTile >> (7u + LogBpp);
        const uint32 MacroY = (OffMacro / FMath::Max(1u, AlignedWidth >> 5)) << 2;
        const uint32 Tile = ((OffTile >> (6u + LogBpp)) & 1u) + ((OffByte & 0x800u) >> 10);
        const uint32 Macro = (MacroY + Tile) << 3;
        const uint32 Micro = (((OffTile & (((TexelPitch << 6) - 1u) & ~0x1Fu)) + ((OffTile & 0xFu) << 1)) >> (3u + LogBpp)) & ~1u;
        return Macro + Micro + ((OffTile & 0x10u) >> 4);
    }

    bool TryEhfBlobEnd(const TArray<uint8>& Data, int32 Start, int64 Limit, int64& OutNext)
    {
        OutNext = 0;
        if (Start + 0x60 > Limit || ReadU32BEAt(Data.GetData(), Start) != 0xFFFFFFFEu)
        {
            return false;
        }
        const uint32 PixelFormat = ReadU32BEAt(Data.GetData(), Start + 0x18);
        const uint32 MetaSize = ReadU32BEAt(Data.GetData(), Start + 0x20);
        if (MetaSize > 0x200 || Start + static_cast<int64>(MetaSize) + 8 > Limit)
        {
            return false;
        }
        if (PixelFormat == 98u)
        {
            const int64 W = ReadU32BEAt(Data.GetData(), Start + 0x10);
            const int64 H = ReadU32BEAt(Data.GetData(), Start + 0x14);
            OutNext = Start + static_cast<int64>(MetaSize) + (W * H * 2);
        }
        else
        {
            const int64 CompLen = ReadU32BEAt(Data.GetData(), Start + static_cast<int32>(MetaSize) + 4);
            OutNext = Start + static_cast<int64>(MetaSize) + 8 + CompLen;
        }
        return OutNext <= Limit && OutNext > Start;
    }

    bool TryDecodePf99SplatMap(
        const TArray<uint8>& Data,
        int32 Offset,
        int32 Available,
        TArray<uint8>& OutIndices,
        int32& OutWidth,
        int32& OutHeight)
    {
        OutIndices.Reset();
        OutWidth = 0;
        OutHeight = 0;

        if (Offset < 0 || Available < 0x60 || Offset + 0x60 > Data.Num()) return false;
        const uint8* D = Data.GetData();
        if (ReadU32BEAt(D, Offset) != 0xFFFFFFFEu) return false;

        const uint32 W = ReadU32BEAt(D, Offset + 0x10);
        const uint32 H = ReadU32BEAt(D, Offset + 0x14);
        const uint32 PF = ReadU32BEAt(D, Offset + 0x18);
        const uint32 MetaSize = ReadU32BEAt(D, Offset + 0x20);
        if (PF != 99u || W == 0u || H == 0u || W > 16384u || H > 16384u) return false;

        const int64 TableAt = static_cast<int64>(Offset) + MetaSize;
        if (TableAt + 8 > Data.Num()) return false;

        const uint32 RawSize = ReadU32BEAt(D, static_cast<int32>(TableAt));
        const uint32 CompSize = ReadU32BEAt(D, static_cast<int32>(TableAt) + 4);
        const int64 ZlibAt = TableAt + 8;
        if (ZlibAt + 2 > Data.Num() || D[ZlibAt] != 0x78 || RawSize == 0u || RawSize > 64u * 1024u * 1024u)
        {
            return false;
        }

        const int32 CompAvail = static_cast<int32>(FMath::Min<int64>(CompSize, Data.Num() - ZlibAt));
        TArray<uint8> Raw;
        Raw.SetNumUninitialized(static_cast<int32>(RawSize));
        if (!FAlbionBnkArchive::InflateIntoFixed(D + ZlibAt, CompAvail, Raw.GetData(), static_cast<int32>(RawSize)))
        {
            return false;
        }

        const uint32 BlocksWide = (W + 3u) / 4u;
        const uint32 BlocksHigh = (H + 3u) / 4u;
        const uint32 PaddedWide = (BlocksWide + 31u) & ~31u;
        const uint32 PaddedHigh = (BlocksHigh + 31u) & ~31u;
        const int64 Expected = static_cast<int64>(PaddedWide) * PaddedHigh * 8;
        if (Raw.Num() < Expected) return false;

        TArray<uint8> Linear;
        Linear.SetNumZeroed(static_cast<int32>(BlocksWide * BlocksHigh * 8u));
        const uint32 TotalBlocks = PaddedWide * PaddedHigh;
        for (uint32 Off = 0; Off < TotalBlocks; ++Off)
        {
            const uint32 BX = EhfTiledX(Off, PaddedWide, 8u);
            const uint32 BY = EhfTiledY(Off, PaddedWide, 8u);
            if (BX >= BlocksWide || BY >= BlocksHigh) continue;
            const int64 From = static_cast<int64>(Off) * 8;
            if (From + 8 > Raw.Num()) continue;
            FMemory::Memcpy(Linear.GetData() + ((BY * BlocksWide) + BX) * 8u, Raw.GetData() + From, 8);
        }

        // Xbox 360 16-bit endian swap
        for (int32 i = 0; i + 1 < Linear.Num(); i += 2)
        {
            Swap(Linear[i], Linear[i + 1]);
        }

        OutIndices.SetNumZeroed(static_cast<int32>(W * H));
        for (uint32 BY = 0; BY < BlocksHigh; ++BY)
        {
            for (uint32 BX = 0; BX < BlocksWide; ++BX)
            {
                const int64 Block = (static_cast<int64>(BY) * BlocksWide + BX) * 8;
                for (int32 PY = 0; PY < 4; ++PY)
                {
                    const uint32 YY = BY * 4u + static_cast<uint32>(PY);
                    if (YY >= H) break;
                    const uint16 Row = static_cast<uint16>(Linear[Block + PY * 2]) |
                                       (static_cast<uint16>(Linear[Block + PY * 2 + 1]) << 8);
                    for (int32 PX = 0; PX < 4; ++PX)
                    {
                        const uint32 XX = BX * 4u + static_cast<uint32>(PX);
                        if (XX >= W) continue;
                        OutIndices[static_cast<int32>(YY * W + XX)] = static_cast<uint8>(((Row >> (4 * PX)) & 0xFu) * 17u);
                    }
                }
            }
        }

        OutWidth = static_cast<int32>(W);
        OutHeight = static_cast<int32>(H);
        return true;
    }

    bool IsFoliageVirtualPath(const FString& Path)
    {
        FString Norm = Path;
        Norm.ReplaceInline(TEXT("\\"), TEXT("/"));
        Norm.ToLowerInline();
        return Norm.Contains(TEXT("/foliage/")) || Norm.StartsWith(TEXT("foliage/"));
    }

    // Fallback decoder for instanced foliage / Ex52 != 0 / ground plant models
    // matching Engine_MdlData.cs::TryParseHeader + Engine_MdlFoliage.cs
    bool TryDecodeFoliageMdlFallback(
        const TArray<uint8>& Data,
        const FString& VirtualPath,
        FAlbionDecodedModel& OutModel)
    {
        FBigEndianReader R(Data.GetData(), Data.Num());
        if (Data.Num() >= 104 && FMemory::Memcmp(Data.GetData(), "MeshFile", 8) == 0)
        {
            R.Pos = 104;
        }
        else
        {
            R.Pos = 0;
        }
        if (R.Pos >= R.Size) return false;

        if (!R.Skip(32)) return false;
        uint32 BoneCount = 0;
        if (!R.U32(BoneCount) || BoneCount > 100000u) return false;
        for (uint32 i = 0; i < BoneCount; ++i)
        {
            FString BoneName;
            uint32 Parent = 0;
            if (!R.Strz(BoneName) || !R.U32(Parent)) return false;
        }
        uint32 TfCount = 0;
        if (!R.U32(TfCount) || TfCount > 65535u) return false;
        if (!R.Skip(static_cast<int32>(TfCount * 44))) return false;
        if (!R.Skip(40)) return false;

        uint32 MeshCount = 0;
        if (!R.U32(MeshCount) || MeshCount == 0u || MeshCount > 64u) return false;
        if (!R.Skip(20)) return false; // 2*4 + 12

        // Optional tag block (exact port of Engine_MdlData.ReadOptionalTagBlock)
        bool bHasTreeTag = false;
        {
            const int32 SavePos = R.Pos;
            uint8 TagCount = 0;
            bool bValidTag = false;
            if (R.U8(TagCount) && TagCount < 32u)
            {
                bValidTag = true;
                for (uint8 t = 0; t < TagCount; ++t)
                {
                    FString Tag;
                    uint8 B = 0;
                    if (!R.Strz(Tag, 64) || Tag.IsEmpty() || Tag.Len() > 32 || !R.U8(B))
                    {
                        bValidTag = false;
                        break;
                    }
                    if (Tag.Contains(TEXT("tree"), ESearchCase::IgnoreCase))
                    {
                        bHasTreeTag = true;
                    }
                }
            }
            if (!bValidTag)
            {
                R.Pos = SavePos;
                bHasTreeTag = false;
            }
        }

        if (!R.Skip(20)) return false; // 5*4
        uint32 Unk6 = 0;
        if (!R.U32(Unk6) || Unk6 > 65535u) return false;
        if (!R.Skip(static_cast<int32>(Unk6 * 4))) return false;

        uint32 HideCount = 0;
        if (!R.U32(HideCount) || HideCount > 100000u) return false;
        for (uint32 i = 0; i < HideCount; ++i)
        {
            FString Hr;
            if (!R.Strz(Hr)) return false;
        }

        struct FFolMat
        {
            FString Name;
            FString Diffuse;
            FString Specular;
            FString Normal;
            FString Emissive;
            float EmissiveScale = 0.0f;
        };
        TArray<FFolMat> Mats;
        for (uint32 mi = 0; mi < MeshCount; ++mi)
        {
            uint32 Sel = 0;
            FString MeshName;
            if (!R.U32(Sel) || !R.Strz(MeshName)) return false;
            float SpecMin = 0.0f, SpecRange = 0.0f, SelfIllumScale = 0.0f;
            if (!R.F32(SpecMin) || !R.F32(SpecRange) || !R.Skip(21) || !R.F32(SelfIllumScale) || !R.Skip(12))
            {
                return false;
            }
            uint32 MatCount = 0;
            if (!R.U32(MatCount) || MatCount > 65535u) return false;
            FFolMat FM;
            FM.Name = MeshName;
            FM.EmissiveScale = (FMath::IsFinite(SelfIllumScale) && SelfIllumScale > 0.0f && SelfIllumScale < 50.0f) ? SelfIllumScale : 0.0f;
            for (uint32 j = 0; j < MatCount; ++j)
            {
                FString Diff, Spec, Norm, Env, SelfI;
                if (!R.Strz(Diff) || !R.Strz(Spec) || !R.Strz(Norm) || !R.Strz(Env) || !R.Strz(SelfI)) return false;
                if (j == 0)
                {
                    FM.Diffuse = Diff;
                    FM.Specular = Spec;
                    FM.Normal = Norm;
                    FM.Emissive = SelfI;
                }

                // Exact port of Engine_MdlData.SkipMaterialTail
                bool bUsedScan = false;
                if (bHasTreeTag && j + 1 == MatCount)
                {
                    const int32 EndSearch = FMath::Min(R.Size, R.Pos + 1024);
                    if (mi + 1 < MeshCount)
                    {
                        for (int32 p = R.Pos; p + 4 < EndSearch; ++p)
                        {
                            if (Data[p] == 0 && Data[p + 1] == 0 && Data[p + 2] == 0 && Data[p + 3] == 0x01)
                            {
                                const uint8 Next = Data[p + 4];
                                if ((Next >= 'A' && Next <= 'Z') || (Next >= 'a' && Next <= 'z'))
                                {
                                    R.Pos = p;
                                    bUsedScan = true;
                                    break;
                                }
                            }
                        }
                    }
                    else
                    {
                        for (int32 p = R.Pos; p + 7 <= EndSearch; ++p)
                        {
                            if (Data[p + 2] == 0x01 && Data[p + 3] == 0 && Data[p + 4] == 0 &&
                                Data[p + 5] == 0 && Data[p + 6] == 0)
                            {
                                R.Pos = p;
                                bUsedScan = true;
                                break;
                            }
                        }
                    }
                }
                if (!bUsedScan)
                {
                    if (!R.Skip(12)) return false;
                    const int32 Keep = R.Pos;
                    uint8 Peek = 0;
                    if (R.U8(Peek) && Peek != 0x01)
                    {
                        R.Pos = Keep;
                    }
                }
            }
            Mats.Add(MoveTemp(FM));
        }

        // Engine_MdlFoliage.ParseBuffers
        bool bHasClassTag = false;
        if (R.Pos < R.Size)
        {
            const uint8 B0 = Data[R.Pos];
            if ((B0 >= 'A' && B0 <= 'Z') || (B0 >= 'a' && B0 <= 'z'))
            {
                const int32 Save = R.Pos;
                FString Tag;
                if (R.Strz(Tag, 64) && !Tag.IsEmpty() && R.Skip(3))
                {
                    bHasClassTag = true;
                }
                else
                {
                    R.Pos = Save;
                }
            }
        }
        uint16 Skip16 = 0;
        if (!R.U16(Skip16)) return false;

        // Check TreeFoliage vs GroundBuffers
        bool bIsTree = false;
        {
            const int32 Save = R.Pos;
            uint8 P0 = 0;
            uint32 Check = 0;
            if (R.U8(P0) && P0 == 0x01 && R.U32(Check) && Check == 0u)
            {
                bIsTree = true;
            }
            R.Pos = Save;
        }

        struct FFolBuf
        {
            uint32 MeshIdx = 0;
            uint32 VtxCount = 0;
            uint32 IdxCount = 0;
            int32 VtxOff = 0;
            int32 IdxOff = 0;
            int32 Stride = 0;
        };
        TArray<FFolBuf> Bufs;

        if (bIsTree)
        {
            uint8 Skip8 = 0;
            if (!R.U8(Skip8)) return false;
            for (uint32 mi = 0; mi < MeshCount; ++mi)
            {
                uint32 D0 = 0, D1 = 0, IdxC = 0, VtxC = 0;
                if (!R.U32(D0) || !R.U32(D1) || !R.U32(IdxC) || !R.U32(VtxC)) break;
                if (VtxC == 0 || VtxC > 100000u || IdxC < 3 || IdxC > 100000u) break;
                FFolBuf B;
                B.MeshIdx = mi;
                B.VtxCount = VtxC;
                B.IdxCount = IdxC;
                B.Stride = 36;
                B.VtxOff = R.Pos;
                if (!R.Skip(static_cast<int32>(VtxC * 36))) break;
                B.IdxOff = R.Pos;
                if (!R.Skip(static_cast<int32>(IdxC * 2))) break;
                if (!R.Skip(static_cast<int32>(VtxC * 16))) break;
                if (mi + 1 < MeshCount) R.Skip(2);
                Bufs.Add(B);
            }
        }
        else
        {
            for (uint32 mi = 0; mi < MeshCount; ++mi)
            {
                uint32 D0 = 0, D1 = 0, IdxC = 0, VtxC = 0;
                if (!R.U32(D0) || !R.U32(D1) || !R.U32(IdxC) || !R.U32(VtxC)) break;
                if (VtxC == 0 || VtxC > 200000u || IdxC < 3 || IdxC > 200000u) break;

                const bool bFits48 = static_cast<int64>(R.Pos) + static_cast<int64>(VtxC) * 48 + static_cast<int64>(IdxC) * 2 <= R.Size;
                int32 Stride = 0;
                int32 VOff = 0, IOff = 0;

                if (bFits48 && !bHasClassTag)
                {
                    VOff = R.Pos;
                    if (!R.Skip(static_cast<int32>(VtxC * 48))) break;
                    IOff = R.Pos;
                    if (!R.Skip(static_cast<int32>(IdxC * 2))) break;
                    Stride = 48;
                }
                else if (bHasClassTag)
                {
                    const int32 Save = R.Pos;
                    uint32 SubC = 0;
                    if (R.Skip(40) && R.U32(SubC) && SubC > 0 && SubC <= 64u &&
                        static_cast<int64>(R.Pos) + static_cast<int64>(SubC) * 41 + static_cast<int64>(VtxC) * 20 + static_cast<int64>(IdxC) * 2 <= R.Size)
                    {
                        if (R.Skip(static_cast<int32>(SubC * 41)))
                        {
                            VOff = R.Pos;
                            if (R.Skip(static_cast<int32>(VtxC * 20)))
                            {
                                IOff = R.Pos;
                                if (R.Skip(static_cast<int32>(IdxC * 2)))
                                {
                                    Stride = 20;
                                }
                            }
                        }
                    }
                    if (Stride == 0)
                    {
                        R.Pos = Save;
                        if (bFits48)
                        {
                            VOff = R.Pos;
                            if (!R.Skip(static_cast<int32>(VtxC * 48))) break;
                            IOff = R.Pos;
                            if (!R.Skip(static_cast<int32>(IdxC * 2))) break;
                            Stride = 48;
                        }
                    }
                }
                if (Stride == 0) break;

                Bufs.Add({ mi, VtxC, IdxC, VOff, IOff, Stride });
                if (!bHasClassTag && mi + 1 < MeshCount && !R.Skip(2)) break;
            }
        }

        const uint8* Raw = Data.GetData();
        for (const FFolBuf& B : Bufs)
        {
            if (B.VtxCount == 0 || B.IdxCount < 3) continue;
            if (B.VtxOff + static_cast<int64>(B.VtxCount) * B.Stride > Data.Num() ||
                B.IdxOff + static_cast<int64>(B.IdxCount) * 2 > Data.Num()) continue;

            TArray<uint16> RawIdx;
            RawIdx.SetNumUninitialized(B.IdxCount);
            bool bHasRestart = false;
            for (uint32 i = 0; i < B.IdxCount; ++i)
            {
                const int32 Off = B.IdxOff + static_cast<int32>(i * 2);
                RawIdx[i] = (static_cast<uint16>(Raw[Off]) << 8) | Raw[Off + 1];
                if (RawIdx[i] == 0xFFFFu) bHasRestart = true;
            }

            TArray<uint32> Tris;
            if (bHasRestart)
            {
                BuildTrianglesFromStrip(RawIdx.GetData(), RawIdx.Num(), Tris);
            }
            else
            {
                const int32 UseLen = RawIdx.Num() - (RawIdx.Num() % 3);
                Tris.Reserve(UseLen);
                for (int32 i = 0; i < UseLen; ++i) Tris.Add(RawIdx[i]);
            }
            if (Tris.Num() < 3) continue;

            FAlbionMeshSection Sec;
            if (Mats.IsValidIndex(static_cast<int32>(B.MeshIdx)))
            {
                const FFolMat& FM = Mats[B.MeshIdx];
                Sec.MaterialName = FM.Name;
                Sec.DiffuseTexturePath = FM.Diffuse;
                Sec.SpecularTexturePath = FM.Specular;
                Sec.NormalTexturePath = FM.Normal;
                Sec.EmissiveTexturePath = FM.Emissive;
                Sec.EmissiveScale = FM.EmissiveScale;
            }

            Sec.Vertices.SetNumUninitialized(B.VtxCount);
            Sec.Normals.SetNumUninitialized(B.VtxCount);
            Sec.UVs.SetNumUninitialized(B.VtxCount);
            Sec.VertexColors.Init(FColor(255, 255, 255, 255), B.VtxCount);
            TArray<bool> Valid;
            Valid.SetNumUninitialized(B.VtxCount);

            for (uint32 v = 0; v < B.VtxCount; ++v)
            {
                const uint8* P = Raw + B.VtxOff + v * B.Stride;
                float GX = 0, GY = 0, GZ = 0, UU = 0, UV = 0;
                FVector GN = FVector::UpVector;
                if (B.Stride == 48)
                {
                    GX = ReadF32BEAt(P, 0);
                    GY = ReadF32BEAt(P, 4);
                    GZ = ReadF32BEAt(P, 8);
                    GN = FVector(ReadF32BEAt(P, 12), ReadF32BEAt(P, 16), ReadF32BEAt(P, 20)).GetSafeNormal(1e-6f, FVector::UpVector);
                    UU = ReadF32BEAt(P, 24);
                    UV = ReadF32BEAt(P, 28);
                }
                else
                {
                    GX = FAlbionAssetDecoders::HalfToFloat((static_cast<uint16>(P[0]) << 8) | P[1]);
                    GY = FAlbionAssetDecoders::HalfToFloat((static_cast<uint16>(P[2]) << 8) | P[3]);
                    GZ = FAlbionAssetDecoders::HalfToFloat((static_cast<uint16>(P[4]) << 8) | P[5]);
                    GN = DecodeNormal11_11_10(ReadU32BEAt(P, 8));
                    UU = FAlbionAssetDecoders::HalfToFloat((static_cast<uint16>(P[12]) << 8) | P[13]);
                    UV = FAlbionAssetDecoders::HalfToFloat((static_cast<uint16>(P[14]) << 8) | P[15]);
                }

                const bool bOk = FMath::IsFinite(GX) && FMath::IsFinite(GY) && FMath::IsFinite(GZ) &&
                                 FMath::Abs(GX) < 1e4f && FMath::Abs(GY) < 1e4f && FMath::Abs(GZ) < 1e4f;
                Valid[v] = bOk;
                Sec.Vertices[v] = bOk ? FVector(GX * 100.0f, -GY * 100.0f, GZ * 100.0f) : FVector::ZeroVector;
                Sec.Normals[v] = FVector(GN.X, -GN.Y, GN.Z);
                Sec.UVs[v] = FVector2D(FMath::IsFinite(UU) ? UU : 0.0f, FMath::IsFinite(UV) ? UV : 0.0f);
            }

            Sec.Triangles.Reserve(Tris.Num());
            for (int32 k = 0; k + 2 < Tris.Num(); k += 3)
            {
                const uint32 A = Tris[k], C1 = Tris[k + 1], C2 = Tris[k + 2];
                if (A >= B.VtxCount || C1 >= B.VtxCount || C2 >= B.VtxCount) continue;
                if (!Valid[A] || !Valid[C1] || !Valid[C2]) continue;
                Sec.Triangles.Add(static_cast<int32>(A));
                Sec.Triangles.Add(static_cast<int32>(C2));
                Sec.Triangles.Add(static_cast<int32>(C1));
            }

            if (Sec.Triangles.Num() >= 3)
            {
                FAlbionAssetDecoders::ComputeSectionTangents(Sec);
                OutModel.Sections.Add(MoveTemp(Sec));
            }
        }

        return OutModel.Sections.Num() > 0;
    }
}

float FAlbionAssetDecoders::HalfToFloat(uint16 H)
{
    const uint32 Sign = static_cast<uint32>(H & 0x8000u) << 16;
    const uint32 Exp = (H >> 10) & 0x1Fu;
    const uint32 Mant = H & 0x3FFu;
    uint32 Bits = 0;
    if (Exp == 0)
    {
        if (Mant == 0)
        {
            Bits = Sign;
        }
        else
        {
            uint32 E = 127 - 14;
            uint32 M = Mant;
            while ((M & 0x400u) == 0)
            {
                M <<= 1;
                --E;
            }
            M &= 0x3FFu;
            Bits = Sign | (E << 23) | (M << 13);
        }
    }
    else if (Exp == 31)
    {
        Bits = Sign | (0xFFu << 23) | (Mant << 13);
    }
    else
    {
        Bits = Sign | ((Exp + (127 - 15)) << 23) | (Mant << 13);
    }
    float Out = 0.0f;
    FMemory::Memcpy(&Out, &Bits, sizeof(float));
    return Out;
}

void FAlbionAssetDecoders::UntileXbox360(
    const uint8* Tiled, int32 TiledLen,
    int32 WidthBlocks, int32 HeightBlocks, int32 BlockBytes,
    TArray<uint8>& OutLinear)
{
    OutLinear.Reset();
    if (!Tiled || WidthBlocks <= 0 || HeightBlocks <= 0) return;

    int32 Log2BB = 0;
    switch (BlockBytes)
    {
        case 1: Log2BB = 0; break;
        case 2: Log2BB = 1; break;
        case 4: Log2BB = 2; break;
        case 8: Log2BB = 3; break;
        case 16: Log2BB = 4; break;
        default: return;
    }

    const int32 AlignedWidth = (WidthBlocks + 31) & ~31;
    OutLinear.SetNumZeroed(WidthBlocks * HeightBlocks * BlockBytes);

    for (int32 y = 0; y < HeightBlocks; ++y)
    {
        for (int32 x = 0; x < WidthBlocks; ++x)
        {
            const int32 Src = TiledBlockIndex(x, y, AlignedWidth, Log2BB) * BlockBytes;
            const int32 Dst = (y * WidthBlocks + x) * BlockBytes;
            if (Src >= 0 && Src + BlockBytes <= TiledLen)
            {
                FMemory::Memcpy(OutLinear.GetData() + Dst, Tiled + Src, BlockBytes);
            }
        }
    }
}

void FAlbionAssetDecoders::ComputeSectionTangents(FAlbionMeshSection& Section)
{
    const int32 NumVerts = Section.Vertices.Num();
    if (NumVerts <= 0 || Section.Normals.Num() != NumVerts || Section.UVs.Num() != NumVerts)
    {
        return;
    }

    TArray<FVector> Tan1;
    TArray<FVector> Tan2;
    Tan1.Init(FVector::ZeroVector, NumVerts);
    Tan2.Init(FVector::ZeroVector, NumVerts);

    for (int32 t = 0; t + 2 < Section.Triangles.Num(); t += 3)
    {
        const int32 I0 = Section.Triangles[t];
        const int32 I1 = Section.Triangles[t + 1];
        const int32 I2 = Section.Triangles[t + 2];
        if (I0 < 0 || I0 >= NumVerts || I1 < 0 || I1 >= NumVerts || I2 < 0 || I2 >= NumVerts) continue;

        const FVector& P0 = Section.Vertices[I0];
        const FVector& P1 = Section.Vertices[I1];
        const FVector& P2 = Section.Vertices[I2];
        const FVector2D& W0 = Section.UVs[I0];
        const FVector2D& W1 = Section.UVs[I1];
        const FVector2D& W2 = Section.UVs[I2];

        const FVector E1 = P1 - P0;
        const FVector E2 = P2 - P0;
        const double S1 = W1.X - W0.X;
        const double S2 = W2.X - W0.X;
        const double T1 = W1.Y - W0.Y;
        const double T2 = W2.Y - W0.Y;

        const double Det = S1 * T2 - S2 * T1;
        if (FMath::Abs(Det) < 1e-8) continue;

        const double InvDet = 1.0 / Det;
        const FVector SDir = (E1 * T2 - E2 * T1) * InvDet;
        const FVector TDir = (E2 * S1 - E1 * S2) * InvDet;
        if (SDir.ContainsNaN() || TDir.ContainsNaN()) continue;

        Tan1[I0] += SDir; Tan1[I1] += SDir; Tan1[I2] += SDir;
        Tan2[I0] += TDir; Tan2[I1] += TDir; Tan2[I2] += TDir;
    }

    Section.Tangents.SetNumUninitialized(NumVerts);
    for (int32 i = 0; i < NumVerts; ++i)
    {
        const FVector& N = Section.Normals[i];
        FVector T = Tan1[i] - N * FVector::DotProduct(N, Tan1[i]);
        if (T.SizeSquared() < 1e-8)
        {
            const FVector Fallback = (FMath::Abs(N.X) < 0.9) ? FVector(1.0, 0.0, 0.0) : FVector(0.0, 1.0, 0.0);
            T = (Fallback - N * FVector::DotProduct(N, Fallback)).GetSafeNormal(1e-6, FVector(1.0, 0.0, 0.0));
            Section.Tangents[i] = FProcMeshTangent(T, false);
        }
        else
        {
            T.Normalize();
            const bool bFlipY = FVector::DotProduct(FVector::CrossProduct(N, T), Tan2[i]) < 0.0;
            Section.Tangents[i] = FProcMeshTangent(T, bFlipY);
        }
    }
}

bool FAlbionAssetDecoders::DecodeGhfHeightfield(const TArray<uint8>& RawBytes, FAlbionHeightfield& OutField, FString& OutError)
{
    TArray<uint8> Inflated;
    const TArray<uint8>* Source = &RawBytes;
    if (RawBytes.Num() >= 2 && RawBytes[0] == 0x1F && RawBytes[1] == 0x8B)
    {
        if (!FAlbionBnkArchive::InflateAuto(RawBytes.GetData(), RawBytes.Num(), Inflated, RawBytes.Num() * 4))
        {
            OutError = TEXT("Failed to gunzip .ghf heightfield");
            return false;
        }
        Source = &Inflated;
    }

    static constexpr int32 HeaderSize = 0x14;
    static constexpr int32 CellStride = 14;
    if (Source->Num() < HeaderSize)
    {
        OutError = TEXT(".ghf too small for header");
        return false;
    }

    const uint8* D = Source->GetData();
    const float OriginX = ReadF32BEAt(D, 0x00);
    const float OriginY = ReadF32BEAt(D, 0x04);
    const uint32 W = ReadU32BEAt(D, 0x0C);
    const uint32 H = ReadU32BEAt(D, 0x10);

    if (!FMath::IsFinite(OriginX) || !FMath::IsFinite(OriginY) || W < 2 || H < 2 || W > 8192 || H > 8192)
    {
        OutError = FString::Printf(TEXT("Invalid .ghf header %ux%u origin=(%.1f,%.1f)"), W, H, OriginX, OriginY);
        return false;
    }

    const int64 Cells = static_cast<int64>(W) * static_cast<int64>(H);
    const int64 Needed = HeaderSize + Cells * CellStride;
    if (Source->Num() < Needed)
    {
        OutError = TEXT(".ghf truncated");
        return false;
    }

    OutField.Width = static_cast<int32>(W);
    OutField.Height = static_cast<int32>(H);
    OutField.OriginX = OriginX;
    OutField.OriginY = OriginY;
    OutField.Spacing = 0.5f;
    OutField.Values.SetNumUninitialized(static_cast<int32>(Cells));

    float MinH = FLT_MAX;
    float MaxH = -FLT_MAX;
    for (int64 i = 0; i < Cells; ++i)
    {
        const float Val = ReadF32BEAt(D, static_cast<int32>(HeaderSize + i * CellStride));
        const float SafeVal = FMath::IsFinite(Val) ? Val : 0.0f;
        OutField.Values[static_cast<int32>(i)] = SafeVal;
        MinH = FMath::Min(MinH, SafeVal);
        MaxH = FMath::Max(MaxH, SafeVal);
    }
    OutField.MinHeight = MinH;
    OutField.MaxHeight = MaxH;
    return true;
}

bool FAlbionAssetDecoders::DecodeEhfHeightfield(const TArray<uint8>& RawBytes, FAlbionHeightfield& OutField, FString& OutError)
{
    static const ANSICHAR Magic[] = "HeightFieldGraphicsFile";
    constexpr int32 MagicLen = 23;
    if (RawBytes.Num() < 63 || FMemory::Memcmp(RawBytes.GetData(), Magic, MagicLen) != 0)
    {
        OutError = TEXT("Not a HeightFieldGraphicsFile");
        return false;
    }

    const uint8* D = RawBytes.GetData();
    const float OriginX = ReadF32BEAt(D, 27);
    const float OriginY = ReadF32BEAt(D, 31);
    const uint32 SamplesX = ReadU32BEAt(D, 35);
    const uint32 SamplesY = ReadU32BEAt(D, 39);
    const float Spacing = ReadF32BEAt(D, 43);
    const int64 BodyOffset = ReadU32BEAt(D, 55);
    const int64 BodyEnd = BodyOffset + ReadU32BEAt(D, 59);

    if (SamplesX < 2 || SamplesY < 2 || SamplesX > 4097 || SamplesY > 4097 ||
        !(Spacing > 0.0f) || BodyEnd > RawBytes.Num())
    {
        OutError = TEXT("Invalid .ehf header");
        return false;
    }

    int64 NormalsAt = 0, ScaleAt = 0;
    if (!TryEhfBlobEnd(RawBytes, static_cast<int32>(BodyOffset), BodyEnd, NormalsAt) ||
        !TryEhfBlobEnd(RawBytes, static_cast<int32>(NormalsAt), BodyEnd, ScaleAt) ||
        ScaleAt + 4 > BodyEnd)
    {
        OutError = TEXT("Could not walk .ehf leading textures");
        return false;
    }

    const uint32 Width = ReadU32BEAt(D, static_cast<int32>(BodyOffset) + 0x10);
    const uint32 Height = ReadU32BEAt(D, static_cast<int32>(BodyOffset) + 0x14);
    const uint32 PixelFormat = ReadU32BEAt(D, static_cast<int32>(BodyOffset) + 0x18);
    const uint32 MetaSize = ReadU32BEAt(D, static_cast<int32>(BodyOffset) + 0x20);
    const int64 TableAt = BodyOffset + MetaSize;
    const float Scale = ReadF32BEAt(D, static_cast<int32>(ScaleAt));

    if (Width != SamplesX || Height != SamplesY || PixelFormat == 98u || !FMath::IsFinite(Scale))
    {
        OutError = TEXT("Unsupported .ehf height texture format");
        return false;
    }

    const uint32 RawSize = ReadU32BEAt(D, static_cast<int32>(TableAt));
    const uint32 CompSize = ReadU32BEAt(D, static_cast<int32>(TableAt) + 4);
    const int64 ZlibAt = TableAt + 8;
    if (ZlibAt + CompSize > BodyEnd || RawSize == 0 || RawSize > 64u * 1024u * 1024u)
    {
        OutError = TEXT(".ehf height payload out of range");
        return false;
    }

    TArray<uint8> Raw;
    Raw.SetNumUninitialized(RawSize);
    if (!FAlbionBnkArchive::InflateIntoFixed(D + ZlibAt, static_cast<int32>(CompSize), Raw.GetData(), static_cast<int32>(RawSize)))
    {
        OutError = TEXT("Failed to inflate .ehf heights");
        return false;
    }

    TArray<uint8> Linear;
    UntileXbox360(Raw.GetData(), Raw.Num(), static_cast<int32>(Width), static_cast<int32>(Height), 2, Linear);
    if (Linear.Num() < static_cast<int64>(Width) * Height * 2)
    {
        OutError = TEXT(".ehf untile short");
        return false;
    }

    OutField.Width = static_cast<int32>(Width);
    OutField.Height = static_cast<int32>(Height);
    OutField.OriginX = OriginX;
    OutField.OriginY = OriginY;
    OutField.Spacing = Spacing;
    OutField.Values.SetNumUninitialized(static_cast<int32>(Width * Height));

    const float PerStep = Scale / 65535.0f;
    float MinH = FLT_MAX, MaxH = -FLT_MAX;
    for (int32 i = 0; i < OutField.Values.Num(); ++i)
    {
        const uint16 Sample = (static_cast<uint16>(Linear[i * 2]) << 8) | Linear[i * 2 + 1];
        const float Val = Sample * PerStep;
        OutField.Values[i] = Val;
        MinH = FMath::Min(MinH, Val);
        MaxH = FMath::Max(MaxH, Val);
    }
    OutField.MinHeight = MinH;
    OutField.MaxHeight = MaxH;
    return true;
}

bool FAlbionAssetDecoders::DecodeEhfSplatData(const TArray<uint8>& RawBytes, FAlbionEhfSplatData& OutSplat, FString& OutError)
{
    OutSplat = FAlbionEhfSplatData{};
    static const ANSICHAR Magic[] = "HeightFieldGraphicsFile";
    constexpr int32 MagicLen = 23;
    if (RawBytes.Num() < 63 || FMemory::Memcmp(RawBytes.GetData(), Magic, MagicLen) != 0)
    {
        OutError = TEXT("Not an .ehf file");
        return false;
    }

    const uint8* D = RawBytes.GetData();
    const int64 BodyOffset = ReadU32BEAt(D, 55);
    const int64 BodyEnd = BodyOffset + ReadU32BEAt(D, 59);
    if (BodyOffset < 63 || BodyEnd > RawBytes.Num() || BodyEnd > INT32_MAX)
    {
        OutError = TEXT("Invalid .ehf body bounds");
        return false;
    }

    int64 NormalsAt = 0, AfterLeading = 0;
    if (!TryEhfBlobEnd(RawBytes, static_cast<int32>(BodyOffset), BodyEnd, NormalsAt) ||
        !TryEhfBlobEnd(RawBytes, static_cast<int32>(NormalsAt), BodyEnd, AfterLeading))
    {
        OutError = TEXT("Failed skipping leading .ehf blobs");
        return false;
    }

    FBigEndianReader R(D, static_cast<int32>(BodyEnd));
    R.Pos = static_cast<int32>(AfterLeading);

    float HeightScale = 0.0f;
    if (!R.F32(HeightScale)) { OutError = TEXT("ehf height scale"); return false; }

    // 850A0 HeightGrids
    uint32 GridCount = 0;
    if (!R.U32(GridCount) || GridCount > 10000u) { OutError = TEXT("ehf grid count"); return false; }
    for (uint32 k = 0; k < GridCount; ++k)
    {
        float F0 = 0.0f, F1 = 0.0f;
        uint32 SubW = 0, SubH = 0;
        if (!R.F32(F0) || !R.F32(F1) || !R.U32(SubW) || !R.U32(SubH) || SubW > 1024u || SubH > 1024u)
        {
            OutError = TEXT("ehf grid header");
            return false;
        }
        const int64 SkipBytes = static_cast<int64>(SubW) * SubH * 160 + 24;
        if (SkipBytes > INT32_MAX || !R.Skip(static_cast<int32>(SkipBytes)))
        {
            OutError = TEXT("ehf grid skip");
            return false;
        }
    }

    // 860E8 background table
    float BgFloat = 0.0f;
    uint32 BgCount = 0;
    if (!R.F32(BgFloat) || !R.U32(BgCount) || BgCount > 10000u || !R.Skip(static_cast<int32>(BgCount * 18u)))
    {
        OutError = TEXT("ehf bg table");
        return false;
    }

    // WeightMasks (sequence of 0xFFFFFFFE texture blobs)
    while (R.Pos + 4 <= R.Size && ReadU32BEAt(D, R.Pos) == 0xFFFFFFFEu)
    {
        int64 NextPos = 0;
        if (!TryEhfBlobEnd(RawBytes, R.Pos, BodyEnd, NextPos)) { OutError = TEXT("ehf weight mask blob"); return false; }
        R.Pos = static_cast<int32>(NextPos);
    }

    // LOD Material Palette
    uint32 LodCount = 0;
    if (!R.U32(LodCount) || LodCount == 0u || LodCount > 200u) { OutError = TEXT("ehf lod count"); return false; }
    OutSplat.Lods.Reserve(LodCount);
    for (uint32 k = 0; k < LodCount; ++k)
    {
        FString S0, S1, S2, S3, S4, S5;
        float BaseScale = 0.0f, BaseIntensity = 1.0f, DetailScale = 0.0f, DetailIntensity = 1.0f, Trailing = 0.0f;
        uint32 MatFlags = 0;
        if (!R.Strz(S0) || !R.Strz(S1) || !R.Strz(S2) ||
            !R.F32(BaseScale) || !R.U32(MatFlags) || !R.F32(BaseIntensity) ||
            !R.Strz(S3) || !R.Strz(S4) || !R.Strz(S5) ||
            !R.F32(DetailScale) || !R.F32(DetailIntensity) || !R.F32(Trailing))
        {
            OutError = TEXT("ehf lod entry");
            return false;
        }
        FAlbionEhfLodMaterial Mat;
        Mat.BaseDiffuse = S0;
        Mat.BaseNormal = S1;
        Mat.DetailDiffuse = S3;
        Mat.DetailNormal = S4;
        Mat.BaseTileScale = (FMath::IsFinite(BaseScale) && BaseScale > 0.001f && BaseScale < 16.0f) ? BaseScale : 0.125f;
        Mat.DetailTileScale = (FMath::IsFinite(DetailScale) && DetailScale > 0.001f && DetailScale < 16.0f) ? DetailScale : Mat.BaseTileScale;
        Mat.DetailIntensity = (FMath::IsFinite(DetailIntensity) && DetailIntensity > 0.0f && DetailIntensity < 16.0f) ? DetailIntensity : 1.0f;
        Mat.MaterialFlags = MatFlags;
        OutSplat.Lods.Add(MoveTemp(Mat));
    }

    // 85DB0 PaintResources (pf99 splat maps)
    uint32 PaintCount = 0;
    if (!R.U32(PaintCount) || PaintCount > 32u) { OutError = TEXT("ehf paint count"); return false; }
    OutSplat.PaintResources.Reserve(PaintCount);
    int32 LastValidPaintIdx = INDEX_NONE;
    for (uint32 k = 0; k < PaintCount; ++k)
    {
        if (!R.Need(0x60)) { OutError = TEXT("ehf paint blob header"); return false; }
        FAlbionEhfPaintResource Res;
        Res.Width = static_cast<int32>(ReadU32BEAt(D, R.Pos + 0x10));
        Res.Height = static_cast<int32>(ReadU32BEAt(D, R.Pos + 0x14));
        Res.PixelFormat = ReadU32BEAt(D, R.Pos + 0x18);

        if (Res.PixelFormat == 99u)
        {
            TArray<uint8> Decoded;
            int32 DW = 0, DH = 0;
            if (TryDecodePf99SplatMap(RawBytes, R.Pos, static_cast<int32>(BodyEnd) - R.Pos, Decoded, DW, DH))
            {
                Res.Width = DW;
                Res.Height = DH;
                Res.Data = MoveTemp(Decoded);
                LastValidPaintIdx = OutSplat.PaintResources.Num();
            }
        }
        OutSplat.PaintResources.Add(MoveTemp(Res));

        int64 NextPos = 0;
        if (!TryEhfBlobEnd(RawBytes, R.Pos, BodyEnd, NextPos)) { OutError = TEXT("ehf paint blob skip"); return false; }
        R.Pos = static_cast<int32>(NextPos);
    }

    // Chunk grid
    uint32 CW = 0, CH = 0;
    if (!R.U32(CW) || !R.U32(CH) || CW == 0u || CH == 0u || CW > 256u || CH > 256u)
    {
        OutError = TEXT("ehf chunk grid dims");
        return false;
    }
    OutSplat.ChunkWidth = static_cast<int32>(CW);
    OutSplat.ChunkHeight = static_cast<int32>(CH);
    const int32 TotalChunks = OutSplat.ChunkWidth * OutSplat.ChunkHeight;
    OutSplat.Chunks.Reserve(TotalChunks);

    for (int32 ci = 0; ci < TotalChunks; ++ci)
    {
        FAlbionEhfChunk Chunk;
        for (int32 c = 0; c < 3; ++c) if (!R.F32(Chunk.Origin[c])) { OutError = TEXT("ehf chunk origin"); return false; }
        for (int32 c = 0; c < 3; ++c) if (!R.F32(Chunk.Extent[c])) { OutError = TEXT("ehf chunk extent"); return false; }
        uint32 LayerCount = 0;
        if (!R.U32(LayerCount) || LayerCount > 32u) { OutError = TEXT("ehf chunk layer count"); return false; }
        Chunk.Layers.Reserve(LayerCount);
        for (uint32 li = 0; li < LayerCount; ++li)
        {
            FAlbionEhfChunkLayer Layer;
            if (!R.U32(Layer.MaterialIndex) || !R.U32(Layer.NameIndex) || !R.F32(Layer.TileU) || !R.F32(Layer.TileV))
            {
                OutError = TEXT("ehf chunk layer header");
                return false;
            }
            for (int32 i = 0; i < 4; ++i)
            {
                if (!R.U8(Layer.TextureIndex[i]) || !R.U8(Layer.Blend[i]))
                {
                    OutError = TEXT("ehf chunk layer blend");
                    return false;
                }
            }
            Chunk.Layers.Add(Layer);
        }
        OutSplat.Chunks.Add(MoveTemp(Chunk));
    }

    if (OutSplat.Chunks.Num() == 0 || LastValidPaintIdx == INDEX_NONE)
    {
        OutError = TEXT("ehf missing chunks or pf99 paint resource");
        return false;
    }

    float MinX = OutSplat.Chunks[0].Origin[0];
    float MinY = OutSplat.Chunks[0].Origin[1];
    float MaxX = OutSplat.Chunks[0].Extent[0];
    float MaxY = OutSplat.Chunks[0].Extent[1];
    for (const FAlbionEhfChunk& C : OutSplat.Chunks)
    {
        MinX = FMath::Min(MinX, C.Origin[0]);
        MinY = FMath::Min(MinY, C.Origin[1]);
        MaxX = FMath::Max(MaxX, C.Extent[0]);
        MaxY = FMath::Max(MaxY, C.Extent[1]);
    }
    OutSplat.WorldOriginX = MinX;
    OutSplat.WorldOriginY = MinY;
    OutSplat.WorldExtentX = FMath::Max(1.0f, MaxX - MinX);
    OutSplat.WorldExtentY = FMath::Max(1.0f, MaxY - MinY);

    // Bake per-material weight planes matching Engine_EhfSplat.BakeWeights (WeightPerChunk = 16 for compact memory + fast bake)
    constexpr int32 WeightPerChunk = 16;
    const int32 Planes = FMath::Clamp(OutSplat.Lods.Num(), 1, 32);
    const int32 WW = OutSplat.ChunkWidth * WeightPerChunk + 1;
    const int32 WH = OutSplat.ChunkHeight * WeightPerChunk + 1;
    const int64 Area = static_cast<int64>(WW) * WH;

    TArray<float> WeightsF;
    WeightsF.Init(0.0f, static_cast<int32>(Planes * Area));

    const int32 ChunkCount = FMath::Min(OutSplat.Chunks.Num(), OutSplat.ChunkWidth * OutSplat.ChunkHeight);
    for (int32 ci = 0; ci < ChunkCount; ++ci)
    {
        const FAlbionEhfChunk& Chunk = OutSplat.Chunks[ci];
        const int32 CX = ci / OutSplat.ChunkHeight;
        const int32 CY = ci % OutSplat.ChunkHeight;
        const int32 LayerCount = FMath::Min(Chunk.Layers.Num(), 16);

        for (int32 li = 0; li < LayerCount; ++li)
        {
            const FAlbionEhfChunkLayer& Layer = Chunk.Layers[li];
            const int32 Mat = FMath::Clamp(static_cast<int32>(Layer.MaterialIndex), 0, Planes - 1);

            const FAlbionEhfPaintResource* Res = nullptr;
            if (OutSplat.PaintResources.IsValidIndex(static_cast<int32>(Layer.NameIndex)) &&
                OutSplat.PaintResources[Layer.NameIndex].Data.Num() > 0)
            {
                Res = &OutSplat.PaintResources[Layer.NameIndex];
            }
            else if (OutSplat.PaintResources.IsValidIndex(LastValidPaintIdx))
            {
                Res = &OutSplat.PaintResources[LastValidPaintIdx];
            }
            if (!Res || Res->Width <= 0 || Res->Height <= 0 || Res->Data.Num() < Res->Width * Res->Height)
            {
                continue;
            }

            const int32 OrigX = FMath::Clamp(FMath::FloorToInt(Layer.TileU * Res->Width), 0, Res->Width - 1);
            const int32 OrigY = FMath::Clamp(FMath::FloorToInt(Layer.TileV * Res->Height), 0, Res->Height - 1);

            for (int32 py = 0; py <= WeightPerChunk; ++py)
            {
                const int32 SY = FMath::Clamp(OrigY + py * 2, 0, Res->Height - 1);
                const int32 GY = CY * WeightPerChunk + py;
                if (GY < 0 || GY >= WH) continue;

                for (int32 px = 0; px <= WeightPerChunk; ++px)
                {
                    const int32 SX = FMath::Clamp(OrigX + px * 2, 0, Res->Width - 1);
                    const int32 GX = CX * WeightPerChunk + px;
                    if (GX < 0 || GX >= WW) continue;

                    const float RawW = Res->Data[SY * Res->Width + SX] / 255.0f;
                    const float Cov = FMath::Max((RawW - (1.0f / 15.0f)) * (15.0f / 14.0f), 0.0f);
                    if (Cov > 0.0001f)
                    {
                        WeightsF[static_cast<int32>(Mat * Area + GY * WW + GX)] += Cov;
                    }
                }
            }
        }
    }

    OutSplat.WeightWidth = WW;
    OutSplat.WeightHeight = WH;
    OutSplat.PlaneCount = Planes;
    OutSplat.PlaneWeights.SetNumZeroed(static_cast<int32>(Planes * Area));

    for (int64 p = 0; p < Area; ++p)
    {
        float Sum = 0.0f;
        for (int32 m = 0; m < Planes; ++m)
        {
            Sum += WeightsF[static_cast<int32>(m * Area + p)];
        }
        if (Sum > 1e-4f)
        {
            const float Inv = 255.0f / Sum;
            for (int32 m = 0; m < Planes; ++m)
            {
                const int32 Q = FMath::Clamp(FMath::RoundToInt(WeightsF[static_cast<int32>(m * Area + p)] * Inv), 0, 255);
                OutSplat.PlaneWeights[static_cast<int32>(m * Area + p)] = static_cast<uint8>(Q);
            }
        }
        else
        {
            OutSplat.PlaneWeights[static_cast<int32>(p)] = 255u; // Fallback to material 0
        }
    }

    return true;
}

bool FAlbionAssetDecoders::BakeChunkSplatWeights(
    const FAlbionEhfSplatData& Splat,
    const FAlbionHeightfield& Field,
    int32 StartX, int32 EndX,
    int32 StartY, int32 EndY,
    FAlbionChunkSplatBake& OutBake)
{
    OutBake = FAlbionChunkSplatBake{};
    if (Splat.PlaneCount <= 0 || Splat.WeightWidth < 2 || Splat.WeightHeight < 2 || Splat.Lods.Num() == 0)
    {
        return false;
    }

    constexpr int32 TexSize = 65;
    OutBake.TextureSize = TexSize;

    const int64 Area = static_cast<int64>(Splat.WeightWidth) * Splat.WeightHeight;
    const float GX0 = Field.OriginX + StartX * Field.Spacing;
    const float GX1 = Field.OriginX + EndX * Field.Spacing;
    const float GY0 = Field.OriginY + StartY * Field.Spacing;
    const float GY1 = Field.OriginY + EndY * Field.Spacing;

    auto SamplePlaneWeight = [&](int32 Plane, float GX, float GY) -> float
    {
        const float U = FMath::Clamp((GX - Splat.WorldOriginX) / Splat.WorldExtentX, 0.0f, 1.0f) * (Splat.WeightWidth - 1);
        const float V = FMath::Clamp((GY - Splat.WorldOriginY) / Splat.WorldExtentY, 0.0f, 1.0f) * (Splat.WeightHeight - 1);
        const int32 X0 = FMath::Clamp(FMath::FloorToInt(U), 0, Splat.WeightWidth - 1);
        const int32 Y0 = FMath::Clamp(FMath::FloorToInt(V), 0, Splat.WeightHeight - 1);
        const int32 X1 = FMath::Min(X0 + 1, Splat.WeightWidth - 1);
        const int32 Y1 = FMath::Min(Y0 + 1, Splat.WeightHeight - 1);
        const float TX = U - X0;
        const float TY = V - Y0;
        const int64 Base = Plane * Area;
        const float W00 = Splat.PlaneWeights[static_cast<int32>(Base + Y0 * Splat.WeightWidth + X0)] / 255.0f;
        const float W10 = Splat.PlaneWeights[static_cast<int32>(Base + Y0 * Splat.WeightWidth + X1)] / 255.0f;
        const float W01 = Splat.PlaneWeights[static_cast<int32>(Base + Y1 * Splat.WeightWidth + X0)] / 255.0f;
        const float W11 = Splat.PlaneWeights[static_cast<int32>(Base + Y1 * Splat.WeightWidth + X1)] / 255.0f;
        return FMath::Lerp(FMath::Lerp(W00, W10, TX), FMath::Lerp(W01, W11, TX), TY);
    };

    // 1. Measure dominant materials across this terrain chunk (17x17 probe)
    TArray<TPair<float, int32>> MatTotals;
    MatTotals.SetNum(Splat.PlaneCount);
    for (int32 m = 0; m < Splat.PlaneCount; ++m)
    {
        MatTotals[m] = TPair<float, int32>(0.0f, m);
    }

    float MaxSlopeInChunk = 0.0f;
    for (int32 py = 0; py <= 16; ++py)
    {
        const float FY = py / 16.0f;
        const float GY = FMath::Lerp(GY0, GY1, FY);
        for (int32 px = 0; px <= 16; ++px)
        {
            const float FX = px / 16.0f;
            const float GX = FMath::Lerp(GX0, GX1, FX);
            for (int32 m = 0; m < Splat.PlaneCount; ++m)
            {
                MatTotals[m].Key += SamplePlaneWeight(m, GX, GY);
            }
            const float HL = Field.SampleHeightMeters(GX - Field.Spacing, GY);
            const float HR = Field.SampleHeightMeters(GX + Field.Spacing, GY);
            const float HD = Field.SampleHeightMeters(GX, GY - Field.Spacing);
            const float HU = Field.SampleHeightMeters(GX, GY + Field.Spacing);
            const FVector N = FVector(HL - HR, -(HD - HU), 2.0f * Field.Spacing).GetSafeNormal(1e-6f, FVector::UpVector);
            MaxSlopeInChunk = FMath::Max(MaxSlopeInChunk, 1.0f - static_cast<float>(FMath::Clamp(N.Z, 0.0, 1.0)));
        }
    }

    MatTotals.Sort([](const TPair<float, int32>& A, const TPair<float, int32>& B) { return A.Key > B.Key; });

    int32 ChosenCount = 0;
    for (int32 i = 0; i < MatTotals.Num() && ChosenCount < 4; ++i)
    {
        if (i == 0 || MatTotals[i].Key > 0.25f)
        {
            OutBake.MaterialIndices[ChosenCount] = MatTotals[i].Value;
            OutBake.bIsDetailLayer[ChosenCount] = false;
            ++ChosenCount;
        }
    }
    if (ChosenCount == 0)
    {
        OutBake.MaterialIndices[0] = 0;
        OutBake.bIsDetailLayer[0] = false;
        ChosenCount = 1;
    }

    // If this chunk has cliffs/steep slopes and the dominant material has a DetailDiffuse (cliff rock),
    // dedicate a splat channel to cliff rock so steep slopes render rock instead of stretched grass!
    int32 CliffSlot = INDEX_NONE;
    const int32 DomMat = OutBake.MaterialIndices[0];
    if (MaxSlopeInChunk > 0.24f && Splat.Lods.IsValidIndex(DomMat) && !Splat.Lods[DomMat].DetailDiffuse.IsEmpty())
    {
        CliffSlot = (ChosenCount < 4) ? ChosenCount++ : 3;
        OutBake.MaterialIndices[CliffSlot] = DomMat;
        OutBake.bIsDetailLayer[CliffSlot] = true;
    }

    // Pad unused slots with MaterialIndices[0] (weights stay 0)
    for (int32 s = ChosenCount; s < 4; ++s)
    {
        OutBake.MaterialIndices[s] = OutBake.MaterialIndices[0];
        OutBake.bIsDetailLayer[s] = false;
    }
    OutBake.ActiveLayers = ChosenCount;

    // 2. Bake 65x65 BGRA8 weight map (PF_B8G8R8A8 memory layout: [B=L2, G=L1, R=L0, A=L3])
    OutBake.BgraWeightPixels.SetNumUninitialized(TexSize * TexSize * 4);
    for (int32 y = 0; y < TexSize; ++y)
    {
        const float FY = static_cast<float>(y) / (TexSize - 1);
        const float GY = FMath::Lerp(GY0, GY1, FY);
        for (int32 x = 0; x < TexSize; ++x)
        {
            const float FX = static_cast<float>(x) / (TexSize - 1);
            const float GX = FMath::Lerp(GX0, GX1, FX);

            float W[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            float Sum = 0.0f;
            for (int32 s = 0; s < ChosenCount; ++s)
            {
                if (s == CliffSlot) continue;
                W[s] = SamplePlaneWeight(OutBake.MaterialIndices[s], GX, GY);
                Sum += W[s];
            }
            if (Sum <= 1e-4f)
            {
                W[0] = 1.0f;
                Sum = 1.0f;
            }
            for (int32 s = 0; s < 4; ++s) W[s] /= Sum;

            if (CliffSlot != INDEX_NONE)
            {
                const float HL = Field.SampleHeightMeters(GX - Field.Spacing, GY);
                const float HR = Field.SampleHeightMeters(GX + Field.Spacing, GY);
                const float HD = Field.SampleHeightMeters(GX, GY - Field.Spacing);
                const float HU = Field.SampleHeightMeters(GX, GY + Field.Spacing);
                const FVector N = FVector(HL - HR, -(HD - HU), 2.0f * Field.Spacing).GetSafeNormal(1e-6f, FVector::UpVector);
                const float Slope = 1.0f - static_cast<float>(FMath::Clamp(N.Z, 0.0, 1.0));
                const float CliffAlpha = FMath::SmoothStep(0.22f, 0.52f, Slope);
                for (int32 s = 0; s < 4; ++s)
                {
                    if (s != CliffSlot) W[s] *= (1.0f - CliffAlpha);
                }
                W[CliffSlot] = CliffAlpha;
            }

            int32 Q0 = FMath::Clamp(FMath::RoundToInt(W[0] * 255.0f), 0, 255);
            int32 Q1 = FMath::Clamp(FMath::RoundToInt(W[1] * 255.0f), 0, 255);
            int32 Q2 = FMath::Clamp(FMath::RoundToInt(W[2] * 255.0f), 0, 255);
            int32 Q3 = FMath::Clamp(FMath::RoundToInt(W[3] * 255.0f), 0, 255);
            const int32 QSum = Q0 + Q1 + Q2 + Q3;
            if (QSum != 255)
            {
                Q0 = FMath::Clamp(Q0 + (255 - QSum), 0, 255);
            }

            const int32 At = (y * TexSize + x) * 4;
            OutBake.BgraWeightPixels[At + 0] = static_cast<uint8>(Q2); // B -> Layer2
            OutBake.BgraWeightPixels[At + 1] = static_cast<uint8>(Q1); // G -> Layer1
            OutBake.BgraWeightPixels[At + 2] = static_cast<uint8>(Q0); // R -> Layer0
            OutBake.BgraWeightPixels[At + 3] = static_cast<uint8>(Q3); // A -> Layer3
        }
    }
    return true;
}

bool FAlbionAssetDecoders::ExtractEhfBaseDiffuse(const TArray<uint8>& RawBytes, FString& OutDiffusePath, float& OutTileScale)
{
    OutDiffusePath.Reset();
    OutTileScale = 0.0f;

    static const ANSICHAR Magic[] = "HeightFieldGraphicsFile";
    constexpr int32 MagicLen = 23;
    if (RawBytes.Num() < 63 || FMemory::Memcmp(RawBytes.GetData(), Magic, MagicLen) != 0)
    {
        return false;
    }

    const uint8* D = RawBytes.GetData();
    const int64 BodyOffset = ReadU32BEAt(D, 55);
    const int64 BodyEnd = BodyOffset + ReadU32BEAt(D, 59);
    if (BodyOffset < 63 || BodyEnd > RawBytes.Num() || BodyEnd > INT32_MAX)
    {
        return false;
    }

    int64 NormalsAt = 0, AfterLeading = 0;
    if (!TryEhfBlobEnd(RawBytes, static_cast<int32>(BodyOffset), BodyEnd, NormalsAt) ||
        !TryEhfBlobEnd(RawBytes, static_cast<int32>(NormalsAt), BodyEnd, AfterLeading))
    {
        return false;
    }

    FBigEndianReader R(D, static_cast<int32>(BodyEnd));
    R.Pos = static_cast<int32>(AfterLeading);

    float HeightScale = 0.0f;
    if (!R.F32(HeightScale)) return false;

    uint32 GridCount = 0;
    if (!R.U32(GridCount) || GridCount > 10000u) return false;
    for (uint32 k = 0; k < GridCount; ++k)
    {
        float F0 = 0.0f, F1 = 0.0f;
        uint32 SubW = 0, SubH = 0;
        if (!R.F32(F0) || !R.F32(F1) || !R.U32(SubW) || !R.U32(SubH) || SubW > 1024u || SubH > 1024u)
        {
            return false;
        }
        const int64 GridBytes = static_cast<int64>(SubW) * SubH * 160 + 24;
        if (GridBytes > INT32_MAX || !R.Skip(static_cast<int32>(GridBytes)))
        {
            return false;
        }
    }

    float BgFloat = 0.0f;
    uint32 BgCount = 0;
    if (!R.F32(BgFloat) || !R.U32(BgCount) || BgCount > 10000u) return false;
    if (!R.Skip(static_cast<int32>(BgCount * 18u))) return false;

    while (R.Pos + 4 <= R.Size && ReadU32BEAt(D, R.Pos) == 0xFFFFFFFEu)
    {
        int64 NextPos = 0;
        if (!TryEhfBlobEnd(RawBytes, R.Pos, BodyEnd, NextPos)) return false;
        R.Pos = static_cast<int32>(NextPos);
    }

    uint32 LodCount = 0;
    if (!R.U32(LodCount) || LodCount == 0u || LodCount > 200u) return false;
    for (uint32 k = 0; k < LodCount; ++k)
    {
        FString S0, S1, S2, S3, S4, S5;
        float BaseScale = 0.0f, BaseIntensity = 0.0f, DetailScale = 0.0f, DetailIntensity = 0.0f, Trailing = 0.0f;
        uint32 MatFlags = 0;
        if (!R.Strz(S0) || !R.Strz(S1) || !R.Strz(S2) ||
            !R.F32(BaseScale) || !R.U32(MatFlags) || !R.F32(BaseIntensity) ||
            !R.Strz(S3) || !R.Strz(S4) || !R.Strz(S5) ||
            !R.F32(DetailScale) || !R.F32(DetailIntensity) || !R.F32(Trailing))
        {
            return !OutDiffusePath.IsEmpty();
        }
        if (OutDiffusePath.IsEmpty() && !S0.IsEmpty())
        {
            OutDiffusePath = S0;
            OutTileScale = BaseScale;
            return true;
        }
    }

    return !OutDiffusePath.IsEmpty();
}

void FAlbionAssetDecoders::BuildTerrainChunkMesh(
    const FAlbionHeightfield& Field,
    int32 StartX, int32 EndX,
    int32 StartY, int32 EndY,
    FAlbionMeshSection& OutSection,
    float UvTileWorldMeters,
    bool bChunkLocalUv0)
{
    OutSection = FAlbionMeshSection{};
    const int32 W = Field.Width;
    const int32 H = Field.Height;
    StartX = FMath::Clamp(StartX, 0, W - 1);
    EndX = FMath::Clamp(EndX, StartX + 1, W - 1);
    StartY = FMath::Clamp(StartY, 0, H - 1);
    EndY = FMath::Clamp(EndY, StartY + 1, H - 1);

    const int32 CW = EndX - StartX + 1;
    const int32 CH = EndY - StartY + 1;
    const int32 NumVerts = CW * CH;
    const int32 NumTris = (CW - 1) * (CH - 1) * 2;

    OutSection.Vertices.SetNumUninitialized(NumVerts);
    OutSection.Normals.SetNumUninitialized(NumVerts);
    OutSection.Tangents.SetNumUninitialized(NumVerts);
    OutSection.UVs.SetNumUninitialized(NumVerts);
    OutSection.VertexColors.SetNumUninitialized(NumVerts);
    OutSection.Triangles.SetNumUninitialized(NumTris * 3);

    auto SampleH = [&](int32 X, int32 Y) -> float
    {
        X = FMath::Clamp(X, 0, W - 1);
        Y = FMath::Clamp(Y, 0, H - 1);
        return Field.Values[Y * W + X];
    };

    const float HeightSpan = FMath::Max(1.0f, Field.MaxHeight - Field.MinHeight);
    const bool bTextured = bChunkLocalUv0 || (UvTileWorldMeters > 0.01f);

    int32 VIdx = 0;
    for (int32 y = StartY; y <= EndY; ++y)
    {
        for (int32 x = StartX; x <= EndX; ++x)
        {
            const float GX = Field.OriginX + x * Field.Spacing;
            const float GY = Field.OriginY + y * Field.Spacing;
            const float GZ = SampleH(x, y);

            // Convert Guest (RH, Z-up, meters) -> Unreal (LH, Z-up, cm): (X, -Y, Z) * 100
            OutSection.Vertices[VIdx] = FVector(GX * 100.0f, -GY * 100.0f, GZ * 100.0f);

            const float HL = SampleH(x - 1, y);
            const float HR = SampleH(x + 1, y);
            const float HD = SampleH(x, y - 1);
            const float HU = SampleH(x, y + 1);
            // Guest normal: (HL - HR, HD - HU, 2 * Spacing); under Y -> -Y:
            FVector N(HL - HR, -(HD - HU), 2.0f * Field.Spacing);
            N = N.GetSafeNormal(1e-6f, FVector::UpVector);
            OutSection.Normals[VIdx] = N;

            // Orthogonalized +X tangent for terrain normal mapping
            FVector Tan = (FVector(1.0, 0.0, 0.0) - N * N.X).GetSafeNormal(1e-6f, FVector(1.0, 0.0, 0.0));
            OutSection.Tangents[VIdx] = FProcMeshTangent(Tan, false);

            const float Slope = 1.0f - FMath::Clamp(static_cast<float>(N.Z), 0.0f, 1.0f);
            if (bChunkLocalUv0)
            {
                OutSection.UVs[VIdx] = FVector2D(
                    static_cast<float>(x - StartX) / FMath::Max(1, CW - 1),
                    static_cast<float>(y - StartY) / FMath::Max(1, CH - 1));
                const float Shade = FMath::Lerp(0.95f, 0.78f, FMath::Clamp(Slope * 1.8f, 0.0f, 1.0f));
                const uint8 C = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Shade * 255.0f), 0, 255));
                OutSection.VertexColors[VIdx] = FColor(C, C, C, 255);
            }
            else if (bTextured)
            {
                OutSection.UVs[VIdx] = FVector2D(GX / UvTileWorldMeters, GY / UvTileWorldMeters);
                const float Shade = FMath::Lerp(0.92f, 0.72f, FMath::Clamp(Slope * 2.0f, 0.0f, 1.0f));
                const uint8 C = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Shade * 255.0f), 0, 255));
                OutSection.VertexColors[VIdx] = FColor(C, C, C, 255);
            }
            else
            {
                OutSection.UVs[VIdx] = FVector2D(
                    static_cast<float>(x) / FMath::Max(1, W - 1),
                    static_cast<float>(y) / FMath::Max(1, H - 1));
                const float HFrac = FMath::Clamp((GZ - Field.MinHeight) / HeightSpan, 0.0f, 1.0f);
                FLinearColor Earth(0.26f, 0.25f, 0.20f);
                FLinearColor Cobble(0.32f, 0.30f, 0.27f);
                FLinearColor Rock(0.36f, 0.35f, 0.33f);
                FLinearColor Col = FMath::Lerp(Earth, Cobble, FMath::Clamp(Slope * 2.2f + HFrac * 0.25f, 0.0f, 1.0f));
                Col = FMath::Lerp(Col, Rock, FMath::Clamp((Slope - 0.30f) * 3.0f, 0.0f, 1.0f));
                OutSection.VertexColors[VIdx] = Col.ToFColor(true);
            }
            ++VIdx;
        }
    }

    // UE5 Left-Handed front-face winding (verified against KismetProceduralMeshLibrary::CreateGridMeshWelded):
    // Front-facing triangles have Cross(V1 - V0, V2 - V0) = -Normal.
    // Here V10 - V00 = (+dx, 0) and V01 - V00 = (0, -dy), so Cross(+X, -Y) = -Z (front-face pointing +Z!).
    int32 TIdx = 0;
    for (int32 y = 0; y < CH - 1; ++y)
    {
        for (int32 x = 0; x < CW - 1; ++x)
        {
            const int32 I00 = y * CW + x;
            const int32 I10 = I00 + 1;
            const int32 I01 = I00 + CW;
            const int32 I11 = I01 + 1;

            OutSection.Triangles[TIdx++] = I00;
            OutSection.Triangles[TIdx++] = I10;
            OutSection.Triangles[TIdx++] = I01;

            OutSection.Triangles[TIdx++] = I10;
            OutSection.Triangles[TIdx++] = I11;
            OutSection.Triangles[TIdx++] = I01;
        }
    }
}

bool FAlbionAssetDecoders::DecodeWaterFile(const TArray<uint8>& RawBytes, FAlbionWaterScene& OutScene, FString& OutError)
{
    OutScene = FAlbionWaterScene{};
    if (RawBytes.Num() < 8)
    {
        OutError = TEXT("Water file too small");
        return false;
    }

    FBigEndianReader R(RawBytes.GetData(), RawBytes.Num());
    uint32 Version = 0, BodyCount = 0;
    if (!R.U32(Version) || (Version != 2u && Version != 3u) || !R.U32(BodyCount) || BodyCount > 256u)
    {
        OutError = TEXT("Unsupported .water header");
        return false;
    }
    OutScene.Version = Version;
    if (BodyCount == 0u) return true;

    const int64 TableEnd = 8 + static_cast<int64>(BodyCount) * 4;
    if (TableEnd > RawBytes.Num())
    {
        OutError = TEXT(".water offset table truncated");
        return false;
    }

    TArray<uint32> Offsets;
    Offsets.SetNumUninitialized(BodyCount);
    for (uint32 k = 0; k < BodyCount; ++k)
    {
        if (!R.U32(Offsets[k]) || Offsets[k] < TableEnd || Offsets[k] >= static_cast<uint32>(RawBytes.Num()))
        {
            OutError = TEXT(".water body offset out of range");
            return false;
        }
    }

    static constexpr uint32 WaterMarker = 0x00000FECu;
    static const int32 V3Slots[25] = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9,
        18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 34, 35, 36
    };

    for (uint32 k = 0; k < BodyCount; ++k)
    {
        FBigEndianReader BR(RawBytes.GetData(), RawBytes.Num());
        BR.Pos = static_cast<int32>(Offsets[k]);
        uint32 Marker = 0;
        float ParamA = 0.0f, BaseHeight = 0.0f;
        if (!BR.U32(Marker) || Marker != WaterMarker || !BR.F32(ParamA) || !BR.F32(BaseHeight))
        {
            continue;
        }

        float Params[37];
        for (int32 p = 0; p < 37; ++p) Params[p] = NAN;
        bool bParamsOk = true;
        if (Version == 2u)
        {
            for (int32 p = 0; p < 37; ++p)
            {
                if (!BR.F32(Params[p])) { bParamsOk = false; break; }
            }
        }
        else
        {
            for (int32 p = 0; p < 25; ++p)
            {
                if (!BR.F32(Params[V3Slots[p]])) { bParamsOk = false; break; }
            }
        }
        if (!bParamsOk) continue;

        FAlbionWaterBody Body;
        Body.BaseHeight = FMath::IsFinite(BaseHeight) ? BaseHeight : 0.0f;
        auto GetP = [&](int32 Idx, float Fallback) -> float
        {
            return (Idx >= 0 && Idx < 37 && FMath::IsFinite(Params[Idx])) ? Params[Idx] : Fallback;
        };
        Body.SurfaceColor = FLinearColor(
            FMath::Clamp(GetP(18, 0.18f), 0.02f, 1.0f),
            FMath::Clamp(GetP(19, 0.34f), 0.02f, 1.0f),
            FMath::Clamp(GetP(20, 0.40f), 0.02f, 1.0f),
            1.0f);
        Body.DeepColor = FLinearColor(
            FMath::Clamp(GetP(21, 0.05f), 0.01f, 1.0f),
            FMath::Clamp(GetP(22, 0.14f), 0.01f, 1.0f),
            FMath::Clamp(GetP(23, 0.18f), 0.01f, 1.0f),
            1.0f);
        Body.NormalScale0 = FMath::Clamp(FMath::Abs(GetP(6, 0.09f)), 0.01f, 2.0f);
        Body.NormalScale1 = FMath::Clamp(FMath::Abs(GetP(8, 0.14f)), 0.01f, 2.0f);
        Body.NormalStrength = FMath::Clamp(FMath::Abs(GetP(24, 0.45f)), 0.05f, 1.5f);

        if (!BR.Strz(Body.NormalMapPath) || !BR.Strz(Body.SecondaryMapPath)) continue;

        uint32 PatchCount = 0;
        if (!BR.U32(PatchCount) || PatchCount > 4096u) continue;
        bool bBodyOk = true;
        for (uint32 pi = 0; pi < PatchCount; ++pi)
        {
            float CX = 0, CY = 0, EX = 0, EY = 0, CellsXF = 0, CellsYF = 0;
            if (!BR.U32(Marker) || Marker != WaterMarker ||
                !BR.F32(CX) || !BR.F32(CY) || !BR.F32(EX) || !BR.F32(EY) || !BR.F32(CellsXF) || !BR.F32(CellsYF) ||
                !(CellsXF >= 1.0f) || !(CellsYF >= 1.0f) || CellsXF > 1024.0f || CellsYF > 1024.0f)
            {
                bBodyOk = false;
                break;
            }
            uint32 AuxCount = 0;
            if (!BR.U32(AuxCount) || AuxCount > 64u || !BR.Skip(static_cast<int32>(AuxCount * 4)))
            {
                bBodyOk = false;
                break;
            }
            uint32 MaskCount = 0;
            const int32 CellsX = static_cast<int32>(CellsXF);
            const int32 CellsY = static_cast<int32>(CellsYF);
            if (!BR.U32(MaskCount) || MaskCount != static_cast<uint32>(CellsX * CellsY) || !BR.Need(static_cast<int32>(MaskCount)))
            {
                bBodyOk = false;
                break;
            }
            FAlbionWaterTile Tile;
            Tile.CentreX = CX;
            Tile.CentreY = CY;
            Tile.ExtentX = FMath::Abs(EX);
            Tile.ExtentY = FMath::Abs(EY);
            Tile.CellsX = CellsX;
            Tile.CellsY = CellsY;
            Tile.Mask.SetNumUninitialized(static_cast<int32>(MaskCount));
            FMemory::Memcpy(Tile.Mask.GetData(), RawBytes.GetData() + BR.Pos, MaskCount);
            BR.Pos += static_cast<int32>(MaskCount);

            if (!BR.U32(Marker) || Marker != WaterMarker)
            {
                bBodyOk = false;
                break;
            }
            Body.Tiles.Add(MoveTemp(Tile));
        }

        if (bBodyOk && Body.Tiles.Num() > 0)
        {
            OutScene.Bodies.Add(MoveTemp(Body));
        }
    }

    return true;
}

bool FAlbionAssetDecoders::BuildWaterBodyMeshAndMask(
    const FAlbionWaterBody& Body,
    const TArray<FAlbionHeightfield>& GroundFields,
    FAlbionMeshSection& OutSection,
    int32& OutMaskWidth,
    int32& OutMaskHeight,
    TArray<uint8>& OutMaskBgra)
{
    OutSection = FAlbionMeshSection{};
    OutMaskWidth = 0;
    OutMaskHeight = 0;
    OutMaskBgra.Reset();

    if (Body.Tiles.Num() == 0) return false;

    float MinX = FLT_MAX, MinY = FLT_MAX, MaxX = -FLT_MAX, MaxY = -FLT_MAX;
    float FinestCell = FLT_MAX;
    for (const FAlbionWaterTile& T : Body.Tiles)
    {
        if (T.CellsX <= 0 || T.CellsY <= 0 || T.ExtentX <= 1e-3f || T.ExtentY <= 1e-3f) continue;
        MinX = FMath::Min(MinX, T.CentreX - T.ExtentX * 0.5f);
        MaxX = FMath::Max(MaxX, T.CentreX + T.ExtentX * 0.5f);
        MinY = FMath::Min(MinY, T.CentreY - T.ExtentY * 0.5f);
        MaxY = FMath::Max(MaxY, T.CentreY + T.ExtentY * 0.5f);
        FinestCell = FMath::Min(FinestCell, FMath::Min(T.ExtentX / T.CellsX, T.ExtentY / T.CellsY));
    }
    if (!FMath::IsFinite(MinX) || !FMath::IsFinite(FinestCell) || FinestCell <= 1e-4f) return false;

    const float SizeX = FMath::Max(MaxX - MinX, FinestCell);
    const float SizeY = FMath::Max(MaxY - MinY, FinestCell);

    // Build shoreline mask (Engine_WaterMask.cs: 1.0 = land, 0.0 = water, 3-pass 13-tap diamond blur)
    const int32 MaskW = FMath::Clamp(FMath::CeilToInt(SizeX / FinestCell), 4, 512);
    const int32 MaskH = FMath::Clamp(FMath::CeilToInt(SizeY / FinestCell), 4, 512);
    TArray<float> MaskTexels;
    MaskTexels.Init(1.0f, MaskW * MaskH);

    int32 ActiveWaterCells = 0;
    int32 AboveGroundChecks = 0;
    int32 AboveGroundHits = 0;

    for (const FAlbionWaterTile& T : Body.Tiles)
    {
        if (T.CellsX <= 0 || T.CellsY <= 0 || T.Mask.Num() < T.CellsX * T.CellsY) continue;
        const float TileMinX = T.CentreX - T.ExtentX * 0.5f;
        const float TileMinY = T.CentreY - T.ExtentY * 0.5f;
        const float CellX = T.ExtentX / T.CellsX;
        const float CellY = T.ExtentY / T.CellsY;

        for (int32 row = 0; row < T.CellsY; ++row)
        {
            for (int32 col = 0; col < T.CellsX; ++col)
            {
                const bool bWater = T.Mask[row * T.CellsX + col] != 0;
                const float Val = bWater ? 0.0f : 1.0f;
                const float WX0 = TileMinX + col * CellX;
                const float WY0 = TileMinY + row * CellY;

                if (bWater)
                {
                    ++ActiveWaterCells;
                    if (GroundFields.Num() > 0 && ((row + col) & 3) == 0)
                    {
                        const float SampleX = WX0 + CellX * 0.5f;
                        const float SampleY = WY0 + CellY * 0.5f;
                        for (const FAlbionHeightfield& GF : GroundFields)
                        {
                            const float MaxFX = GF.OriginX + (GF.Width - 1) * GF.Spacing;
                            const float MaxFY = GF.OriginY + (GF.Height - 1) * GF.Spacing;
                            if (SampleX >= GF.OriginX && SampleX <= MaxFX && SampleY >= GF.OriginY && SampleY <= MaxFY)
                            {
                                ++AboveGroundChecks;
                                if (Body.BaseHeight + 0.5f >= GF.SampleHeightMeters(SampleX, SampleY))
                                {
                                    ++AboveGroundHits;
                                }
                                break;
                            }
                        }
                    }
                }

                const int32 X0 = FMath::Clamp(FMath::FloorToInt((WX0 - MinX) / SizeX * MaskW), 0, MaskW - 1);
                const int32 Y0 = FMath::Clamp(FMath::FloorToInt((WY0 - MinY) / SizeY * MaskH), 0, MaskH - 1);
                const int32 X1 = FMath::Clamp(FMath::Max(FMath::CeilToInt((WX0 + CellX - MinX) / SizeX * MaskW), X0 + 1), 1, MaskW);
                const int32 Y1 = FMath::Clamp(FMath::Max(FMath::CeilToInt((WY0 + CellY - MinY) / SizeY * MaskH), Y0 + 1), 1, MaskH);
                for (int32 y = Y0; y < Y1; ++y)
                {
                    for (int32 x = X0; x < X1; ++x)
                    {
                        MaskTexels[y * MaskW + x] = Val;
                    }
                }
            }
        }
    }

    if (ActiveWaterCells == 0) return false;
    // Skip subterranean bodies completely buried underneath playable terrain
    if (AboveGroundChecks >= 8 && AboveGroundHits == 0) return false;

    // 3-pass 13-tap diamond Gaussian blur (Engine_WaterMask.cs: BlurPasses=3, Sigma=MaskW*0.078125)
    const float Sigma = FMath::Max(MaskW * 0.078125f, 1e-3f);
    const float TwoSigmaSq = 2.0f * Sigma * Sigma;
    struct FTap { int32 Dx, Dy; float W; };
    TArray<FTap> Taps;
    float TapSum = 0.0f;
    for (int32 dy = -2; dy <= 2; ++dy)
    {
        for (int32 dx = -2; dx <= 2; ++dx)
        {
            if (FMath::Abs(dx) + FMath::Abs(dy) > 2) continue;
            const float W = FMath::Exp(-static_cast<float>(dx * dx + dy * dy) / TwoSigmaSq);
            Taps.Add({ dx, dy, W });
            TapSum += W;
        }
    }
    const float InvTap = (TapSum > 1e-8f) ? (1.0f / TapSum) : 1.0f;
    TArray<float> BlurBuf;
    BlurBuf.SetNumUninitialized(MaskW * MaskH);
    for (int32 Pass = 0; Pass < 3; ++Pass)
    {
        for (int32 y = 0; y < MaskH; ++y)
        {
            for (int32 x = 0; x < MaskW; ++x)
            {
                float Sum = 0.0f;
                for (const FTap& Tap : Taps)
                {
                    const int32 SX = FMath::Clamp(x + Tap.Dx, 0, MaskW - 1);
                    const int32 SY = FMath::Clamp(y + Tap.Dy, 0, MaskH - 1);
                    Sum += MaskTexels[SY * MaskW + SX] * Tap.W;
                }
                BlurBuf[y * MaskW + x] = Sum * InvTap;
            }
        }
        Swap(MaskTexels, BlurBuf);
    }

    // Invert into water coverage [0..255] (255 = water, 0 = land) for M_AlbionWater Opacity
    OutMaskWidth = MaskW;
    OutMaskHeight = MaskH;
    OutMaskBgra.SetNumUninitialized(MaskW * MaskH * 4);
    for (int32 i = 0; i < MaskW * MaskH; ++i)
    {
        const float Cov = FMath::Clamp(1.0f - MaskTexels[i], 0.0f, 1.0f);
        const uint8 B = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Cov * 255.0f), 0, 255));
        OutMaskBgra[i * 4 + 0] = B;
        OutMaskBgra[i * 4 + 1] = B;
        OutMaskBgra[i * 4 + 2] = B;
        OutMaskBgra[i * 4 + 3] = 255u;
    }

    // Emit water surface geometry (active cells + 3-cell shore apron for smooth fade)
    const float HUE = Body.BaseHeight * 100.0f;
    constexpr int32 Apron = 3;
    for (const FAlbionWaterTile& T : Body.Tiles)
    {
        if (T.CellsX <= 0 || T.CellsY <= 0 || T.Mask.Num() < T.CellsX * T.CellsY) continue;
        const int32 CX = T.CellsX;
        const int32 CY = T.CellsY;
        const float X0 = T.CentreX - T.ExtentX * 0.5f;
        const float Y0 = T.CentreY - T.ExtentY * 0.5f;

        TArray<int32> Remap;
        Remap.Init(-1, (CX + 1) * (CY + 1));

        auto EmitVert = [&](int32 VX, int32 VY) -> int32
        {
            const int32 GridIdx = VY * (CX + 1) + VX;
            if (Remap[GridIdx] >= 0) return Remap[GridIdx];
            const float GX = X0 + T.ExtentX * (static_cast<float>(VX) / CX);
            const float GY = Y0 + T.ExtentY * (static_cast<float>(VY) / CY);
            const int32 OutIdx = OutSection.Vertices.Num();
            Remap[GridIdx] = OutIdx;
            OutSection.Vertices.Add(FVector(GX * 100.0f, -GY * 100.0f, HUE));
            OutSection.Normals.Add(FVector(0.0, 0.0, 1.0));
            OutSection.Tangents.Add(FProcMeshTangent(FVector(1.0, 0.0, 0.0), false));
            OutSection.UVs.Add(FVector2D((GX - MinX) / SizeX, (GY - MinY) / SizeY));
            OutSection.VertexColors.Add(FColor(255, 255, 255, 255));
            return OutIdx;
        };

        for (int32 my = 0; my < CY; ++my)
        {
            for (int32 mx = 0; mx < CX; ++mx)
            {
                bool bNearWater = false;
                const int32 AY0 = FMath::Max(0, my - Apron);
                const int32 AY1 = FMath::Min(CY - 1, my + Apron);
                const int32 AX0 = FMath::Max(0, mx - Apron);
                const int32 AX1 = FMath::Min(CX - 1, mx + Apron);
                for (int32 ay = AY0; ay <= AY1 && !bNearWater; ++ay)
                {
                    for (int32 ax = AX0; ax <= AX1; ++ax)
                    {
                        if (T.Mask[ay * CX + ax] != 0) { bNearWater = true; break; }
                    }
                }
                if (!bNearWater) continue;

                const int32 V00 = EmitVert(mx, my);
                const int32 V10 = EmitVert(mx + 1, my);
                const int32 V01 = EmitVert(mx, my + 1);
                const int32 V11 = EmitVert(mx + 1, my + 1);

                // UE5 LH upward (+Z) front-face winding
                OutSection.Triangles.Add(V00);
                OutSection.Triangles.Add(V10);
                OutSection.Triangles.Add(V01);

                OutSection.Triangles.Add(V10);
                OutSection.Triangles.Add(V11);
                OutSection.Triangles.Add(V01);
            }
        }
    }

    return OutSection.Triangles.Num() >= 3;
}

bool FAlbionAssetDecoders::DecodeMdlModel(
    const TArray<uint8>& Data,
    const FString& VirtualPath,
    FAlbionDecodedModel& OutModel,
    FString& OutError)
{
    OutModel = FAlbionDecodedModel{};
    OutModel.VirtualPath = VirtualPath;
    OutModel.bIsTreeMesh = Data.Num() > 78 && Data[77] == 2u;

    constexpr int32 BodyStart = 104;
    if (Data.Num() < BodyStart)
    {
        OutError = TEXT("MDL too small");
        return false;
    }

    if (FMemory::Memcmp(Data.GetData(), "MeshFile", 8) != 0 &&
        FMemory::Memcmp(Data.GetData(), "DefMeshF", 8) != 0)
    {
        OutError = TEXT("Unsupported MDL magic");
        return false;
    }

    FBigEndianReader R(Data.GetData(), Data.Num());
    R.Pos = 8;
    uint32 Version = 0, HdrSize = 0;
    if (!R.U32(Version) || Version < 33 || Version > 36 || !R.U32(HdrSize) || 16 + HdrSize != BodyStart)
    {
        OutError = TEXT("Unsupported MDL header/version");
        return false;
    }

    R.Pos = 0x38;
    uint32 LodCount = 0;
    if (!R.U32(LodCount) || LodCount < 1 || LodCount > 3)
    {
        OutError = TEXT("Invalid MDL LOD count");
        return false;
    }

    uint32 LodSizes[3] = {};
    int64 TotalLodBytes = 0;
    for (uint32 i = 0; i < LodCount; ++i)
    {
        if (!R.U32(LodSizes[i])) return false;
        TotalLodBytes += LodSizes[i];
    }

    if (BodyStart + TotalLodBytes > Data.Num())
    {
        OutModel.bIsStub = true;
        OutError = TEXT("Header-only MDL stub");
        return false;
    }

    if (LodSizes[0] == 0)
    {
        OutError = TEXT("Empty LOD 0");
        return false;
    }

    // Parse LOD 0 only for fast runtime rendering
    R.Pos = BodyStart;
    if (!R.Skip(32)) return false;

    uint32 BoneCount = 0;
    if (!R.U32(BoneCount) || BoneCount > 100000u) return false;
    OutModel.Bones.SetNum(static_cast<int32>(BoneCount));
    for (uint32 i = 0; i < BoneCount; ++i)
    {
        FString BoneName;
        uint32 ParentId = 0;
        if (!R.Strz(BoneName) || !R.U32(ParentId)) return false;
        OutModel.Bones[i].Name = MoveTemp(BoneName);
        OutModel.Bones[i].ParentId = (ParentId == 0xFFFFFFFFu || ParentId >= BoneCount || ParentId == i)
            ? -1 : static_cast<int32>(ParentId);
    }

    uint32 BoneTfCount = 0;
    if (!R.U32(BoneTfCount) || BoneTfCount > 100000u) return false;
    const int32 TfStart = R.Pos;
    if (!R.Skip(static_cast<int32>(BoneTfCount * 44))) return false;
    {
        const uint32 ReadCount = FMath::Min(BoneCount, BoneTfCount);
        const uint8* Base = Data.GetData() + TfStart;
        for (uint32 i = 0; i < ReadCount; ++i)
        {
            const uint8* B = Base + i * 44;
            const float Qx = ReadF32BEAt(B, 0);
            const float Qy = ReadF32BEAt(B, 4);
            const float Qz = ReadF32BEAt(B, 8);
            const float Qw = ReadF32BEAt(B, 12);
            const float Tx = ReadF32BEAt(B, 16);
            const float Ty = ReadF32BEAt(B, 20);
            const float Tz = ReadF32BEAt(B, 24);
            const float SxRaw = ReadF32BEAt(B, 28);
            const float SyRaw = ReadF32BEAt(B, 32);
            const float SzRaw = ReadF32BEAt(B, 36);

            auto SafeS = [](float V) -> float
            {
                return (FMath::IsFinite(V) && FMath::Abs(V) > 1e-4f && FMath::Abs(V) < 100.0f) ? V : 1.0f;
            };
            const FQuat QGuest(Qx, Qy, Qz, Qw);
            const FQuat QUnreal = FAlbionHostBridge::GuestQuatToUnreal(QGuest);
            const FVector TGuest(
                FMath::IsFinite(Tx) ? Tx : 0.0f,
                FMath::IsFinite(Ty) ? Ty : 0.0f,
                FMath::IsFinite(Tz) ? Tz : 0.0f);
            const FVector TUnreal = FAlbionHostBridge::GuestPosToUnreal(TGuest);
            OutModel.Bones[i].LocalRestUnreal = FTransform(QUnreal, TUnreal, FVector(SafeS(SxRaw), SafeS(SyRaw), SafeS(SzRaw)));
            OutModel.Bones[i].LocalRestLengthMeters = TGuest.Size();
        }
    }

    if (BoneCount > 0)
    {
        OutModel.GlobalRestUnreal.Init(FTransform::Identity, static_cast<int32>(BoneCount));
        OutModel.InvBindUnreal.Init(FTransform::Identity, static_cast<int32>(BoneCount));
        TArray<uint8> Computed;
        Computed.Init(0, static_cast<int32>(BoneCount));
        TFunction<void(int32, int32)> ComputeGlobalRest = [&](int32 Idx, int32 Depth)
        {
            if (Idx < 0 || Idx >= static_cast<int32>(BoneCount) || Computed[Idx] != 0 || Depth > 256) return;
            Computed[Idx] = 1;
            const int32 P = OutModel.Bones[Idx].ParentId;
            if (P >= 0 && P < static_cast<int32>(BoneCount) && P != Idx)
            {
                ComputeGlobalRest(P, Depth + 1);
                OutModel.GlobalRestUnreal[Idx] = OutModel.Bones[Idx].LocalRestUnreal * OutModel.GlobalRestUnreal[P];
            }
            else
            {
                OutModel.GlobalRestUnreal[Idx] = OutModel.Bones[Idx].LocalRestUnreal;
            }
            OutModel.InvBindUnreal[Idx] = OutModel.GlobalRestUnreal[Idx].Inverse();
        };
        for (int32 i = 0; i < static_cast<int32>(BoneCount); ++i)
        {
            ComputeGlobalRest(i, 0);
        }
    }
    if (!R.Skip(40)) return false;

    uint32 MeshCount = 0, RigidCount = 0, SkinnedCount = 0, Ex52 = 0, Ex240 = 0;
    if (!R.U32(MeshCount) || !R.U32(RigidCount) || !R.U32(SkinnedCount) ||
        !R.U32(Ex52) || !R.U32(Ex240))
    {
        return false;
    }
    if (Ex52 != 0 || MeshCount > 100000u || RigidCount > 100000u || SkinnedCount > 100000u)
    {
        // Instanced foliage / ground vegetation models use Ex52 != 0 -> decode via Engine_MdlFoliage fallback!
        if (TryDecodeFoliageMdlFallback(Data, VirtualPath, OutModel))
        {
            return true;
        }
        OutError = TEXT("Unsupported instanced or corrupt MDL counts");
        return false;
    }

    uint8 SecFlag = 0;
    if (!R.U8(SecFlag)) return false;

    uint32 TagCount = 0;
    if (!R.U32(TagCount) || TagCount > 100000u) return false;
    for (uint32 t = 0; t < TagCount; ++t)
    {
        FString Tag;
        if (!R.Strz(Tag) || !R.Skip(1)) return false;
    }

    uint32 ShDesc[5] = {};
    for (int32 i = 0; i < 5; ++i) if (!R.U32(ShDesc[i])) return false;
    const uint32 Sh4 = ShDesc[4];
    if (Sh4 > 16u) return false;

    uint32 ProbeFloats = 0;
    if (!R.U32(ProbeFloats) || ProbeFloats > 1000000u) return false;
    if (!R.Skip(static_cast<int32>(ProbeFloats * 4))) return false;

    uint32 HideRegionCount = 0;
    if (!R.U32(HideRegionCount) || HideRegionCount > 1000000u) return false;
    TArray<FString> HideRegions;
    for (uint32 i = 0; i < HideRegionCount; ++i)
    {
        FString Hr;
        if (!R.Strz(Hr)) return false;
        HideRegions.Add(MoveTemp(Hr));
    }

    struct FMdlMatRec
    {
        FString Diffuse;
        FString Specular;
        FString Normal;
        FString Emissive;
        float EmissiveScale = 0.0f;
        uint32 ShaderType = 0;
    };
    struct FMdlHeaderMat
    {
        FString Name;
        uint32 ShaderType = 0;
        TArray<FMdlMatRec> Materials;
    };
    TArray<FMdlHeaderMat> MeshHeaders;
    MeshHeaders.Reserve(MeshCount);

    for (uint32 m = 0; m < MeshCount; ++m)
    {
        FMdlHeaderMat Hdr;
        uint32 Sel = 0;
        if (!R.U32(Sel)) return false;
        Hdr.ShaderType = Sel;
        if (Sel == 2)
        {
            if (!R.Skip(68)) return false;
            MeshHeaders.Add(MoveTemp(Hdr));
            continue;
        }
        if (!R.Strz(Hdr.Name)) return false;

        // 45-byte scalar block (Engine_MdlData.cs): +0/+4 spec power min/range, +29 self-illum scale
        float SpecMin = 0.0f, SpecRange = 0.0f, SelfIllumScale = 0.0f;
        if (!R.F32(SpecMin) || !R.F32(SpecRange) || !R.Skip(21) || !R.F32(SelfIllumScale) || !R.Skip(12))
        {
            return false;
        }
        const float SafeEmissiveScale = (FMath::IsFinite(SelfIllumScale) && SelfIllumScale > 0.001f && SelfIllumScale < 50.0f)
            ? SelfIllumScale : 0.0f;

        uint32 MatCount = 0;
        if (!R.U32(MatCount) || MatCount > 100000u) return false;
        for (uint32 j = 0; j < MatCount; ++j)
        {
            FMdlMatRec Mat;
            Mat.ShaderType = Sel;
            Mat.EmissiveScale = SafeEmissiveScale;
            FString EnvMap, Dummy;
            if (!R.Strz(Mat.Diffuse) || !R.Strz(Mat.Specular) || !R.Strz(Mat.Normal) ||
                !R.Strz(EnvMap) || !R.Strz(Mat.Emissive))
            {
                return false;
            }
            for (int32 k = 0; k < 4; ++k) if (!R.Strz(Dummy)) return false;
            if (!R.Skip(8)) return false;
            Hdr.Materials.Add(MoveTemp(Mat));
        }
        MeshHeaders.Add(MoveTemp(Hdr));
    }

    struct FSubMeshRec
    {
        uint32 MatIdx = 0;
        uint8 PrimType = 0;
        uint32 FaceCount = 0;
        uint32 StartIdx = 0;
        uint32 RegionIndex = MAX_uint32;
    };

    auto ReadSubMeshes = [&](uint32 Count, TArray<FSubMeshRec>& OutSubs) -> bool
    {
        for (uint32 s = 0; s < Count; ++s)
        {
            uint32 Marker = 0, MatIdx = 0, FaceCount = 0, StartIdx = 0;
            uint8 PrimType = 0;
            if (!R.U32(Marker) || !R.U32(MatIdx) || !R.U8(PrimType) ||
                !R.U32(FaceCount) || !R.U32(StartIdx) || !R.Skip(24))
            {
                return false;
            }
            OutSubs.Add({ MatIdx, PrimType, FaceCount, StartIdx, Marker });
        }
        return true;
    };

    auto SkipClothBlock = [&]() -> bool
    {
        uint32 U16v = 0, IdxC = 0, Nv = 0, SimB = 0, SimE = 0, TriC = 0, EdgeC = 0;
        if (!R.U32(U16v) || !R.U32(IdxC) || !R.U32(Nv) || !R.U32(SimB)) return false;
        if (Version >= 36 && !R.U32(SimE)) return false;
        if (!R.U32(TriC) || !R.U32(EdgeC)) return false;
        uint32 BVtx = 0, BPerV = 0;
        if (!R.U32(BVtx) || !R.U32(BPerV)) return false;
        if (!R.Skip(static_cast<int32>(BVtx * BPerV + BVtx * 16))) return false;
        uint32 NS = 0, NP = 0, NC = 0, NB = 0, NW = 0;
        if (!R.U32(NS) || !R.U32(NP) || !R.U32(NC) || !R.U32(NB) || !R.U32(NW)) return false;
        if (!R.Skip(26)) return false;
        if (!R.Skip(static_cast<int32>(Nv * (12 + 8 + 4 + 16 + 4) + IdxC * 2 + EdgeC * 20 + Nv))) return false;
        const int64 TailBytes = static_cast<int64>(NS) * 32 + static_cast<int64>(NP) * 52 +
                                static_cast<int64>(NC) * 56 + static_cast<int64>(NB) * 148 +
                                static_cast<int64>(NW) * 8 + static_cast<int64>(Nv) * 16 * Sh4;
        if (TailBytes > INT32_MAX || !R.Skip(static_cast<int32>(TailBytes))) return false;
        return true;
    };

    struct FPartRec
    {
        int32 Kind = 0; // 0=rigid(20), 1=skinned(28), 2=tree(36)
        uint32 MeshIdx = 0;
        uint32 VtxCount = 0;
        uint32 IdxCount = 0;
        int32 VtxOff = 0;
        int32 IdxOff = 0;
        bool bHasCloth = false;
        TArray<FSubMeshRec> SubMeshes;
    };
    TArray<FPartRec> Parts;

    for (uint32 i = 0; i < RigidCount; ++i)
    {
        FString Name;
        uint8 Dummy8 = 0;
        uint32 PartIdx = 0, MeshIdx = 0, Dummy32 = 0, IdxCount = 0, VtxCount = 0;
        if (!R.Strz(Name) || !R.U8(Dummy8) ||
            !R.U32(PartIdx) || !R.U32(MeshIdx) || !R.U32(Dummy32) ||
            !R.U32(IdxCount) || !R.U32(VtxCount) || !R.Skip(40))
        {
            break;
        }
        uint32 SubC = 0;
        if (!R.U32(SubC) || SubC > 100000u) break;
        FPartRec Rec;
        Rec.Kind = 0;
        Rec.MeshIdx = MeshIdx;
        Rec.VtxCount = VtxCount;
        Rec.IdxCount = IdxCount;
        if (!ReadSubMeshes(SubC, Rec.SubMeshes)) break;
        Rec.VtxOff = R.Pos;
        if (!R.Skip(static_cast<int32>(VtxCount * 20))) break;
        Rec.IdxOff = R.Pos;
        if (!R.Skip(static_cast<int32>(IdxCount * 2))) break;
        if (!R.Skip(static_cast<int32>(VtxCount * 16 * Sh4))) break;
        uint32 Ext1 = 0;
        if (!R.U32(Ext1)) break;
        if (Ext1 == 1) { Rec.bHasCloth = true; if (!SkipClothBlock()) break; }
        else if (Ext1 != 0) break;
        Parts.Add(MoveTemp(Rec));
    }

    for (uint32 i = 0; i < SkinnedCount; ++i)
    {
        if (R.Pos < R.Size && Data[R.Pos] == 0x01) ++R.Pos;
        uint32 D0 = 0, MeshIdx = 0, D2 = 0, IdxCount = 0, VtxCount = 0, SubC = 0;
        if (!R.U32(D0) || !R.U32(MeshIdx) || !R.U32(D2) ||
            !R.U32(IdxCount) || !R.U32(VtxCount) || !R.U32(SubC) || SubC > 100000u)
        {
            break;
        }
        FPartRec Rec;
        Rec.Kind = 1;
        Rec.MeshIdx = MeshIdx;
        Rec.VtxCount = VtxCount;
        Rec.IdxCount = IdxCount;
        if (!ReadSubMeshes(SubC, Rec.SubMeshes)) break;
        Rec.VtxOff = R.Pos;
        if (!R.Skip(static_cast<int32>(VtxCount * 28))) break;
        Rec.IdxOff = R.Pos;
        if (!R.Skip(static_cast<int32>(IdxCount * 2))) break;
        if (!R.Skip(static_cast<int32>(VtxCount * 16 * Sh4))) break;
        uint32 Ext1 = 0;
        if (!R.U32(Ext1)) break;
        if (Ext1 == 1) { Rec.bHasCloth = true; if (!SkipClothBlock()) break; }
        else if (Ext1 != 0) break;
        uint32 Ext2 = 0;
        if (!R.U32(Ext2)) break;
        if (Ext2 == 1)
        {
            uint32 BM = 0, FM = 0, FC = 0;
            if (!R.U32(BM) || !R.U32(FM) || !R.U32(FC) || !R.Skip(static_cast<int32>(FC * 20))) break;
        }
        else if (Ext2 != 0) break;
        Parts.Add(MoveTemp(Rec));
    }

    for (uint32 i = 0; i < Ex240; ++i)
    {
        uint8 B0 = 0, B1 = 0;
        uint32 MatIdx = 0, D0 = 0, IdxCount = 0, VtxCount = 0;
        if (!R.U8(B0) || !R.U8(B1) || !R.U32(MatIdx) || !R.U32(D0) ||
            !R.U32(IdxCount) || !R.U32(VtxCount))
        {
            break;
        }
        FPartRec Rec;
        Rec.Kind = 2;
        Rec.MeshIdx = MatIdx;
        Rec.VtxCount = VtxCount;
        Rec.IdxCount = IdxCount;
        Rec.VtxOff = R.Pos;
        if (!R.Skip(static_cast<int32>(VtxCount * 36))) break;
        Rec.IdxOff = R.Pos;
        if (!R.Skip(static_cast<int32>(IdxCount * 2))) break;
        if (!R.Skip(static_cast<int32>(VtxCount * 16 * Sh4))) break;
        Parts.Add(MoveTemp(Rec));
    }

    // Decode each part into per-submesh Unreal LH Z-up cm FAlbionMeshSections
    const uint8* Raw = Data.GetData();
    for (const FPartRec& Part : Parts)
    {
        if (Part.VtxCount == 0 || Part.IdxCount < 3) continue;
        const int32 Stride = (Part.Kind == 1) ? 28 : (Part.Kind == 2 ? 36 : 20);
        const int32 UvOff = (Part.Kind == 1) ? 20 : 12;

        if (Part.VtxOff + static_cast<int64>(Part.VtxCount) * Stride > Data.Num() ||
            Part.IdxOff + static_cast<int64>(Part.IdxCount) * 2 > Data.Num())
        {
            continue;
        }

        const bool bPartSkinned = (Part.Kind == 1 && OutModel.Bones.Num() > 0);
        TArray<FVector> PartVerts;
        TArray<FVector> PartNormals;
        TArray<FVector2D> PartUVs;
        TArray<bool> VertValid;
        TArray<FIntVector4> PartBoneIndices;
        TArray<FVector4f> PartBoneWeights;
        PartVerts.SetNumUninitialized(Part.VtxCount);
        PartNormals.SetNumUninitialized(Part.VtxCount);
        PartUVs.SetNumUninitialized(Part.VtxCount);
        VertValid.SetNumUninitialized(Part.VtxCount);
        if (bPartSkinned)
        {
            PartBoneIndices.SetNumUninitialized(Part.VtxCount);
            PartBoneWeights.SetNumUninitialized(Part.VtxCount);
        }

        const int32 ModelBoneCount = OutModel.Bones.Num();
        for (uint32 v = 0; v < Part.VtxCount; ++v)
        {
            const uint8* P = Raw + Part.VtxOff + v * Stride;
            const float GX = HalfToFloat((static_cast<uint16>(P[0]) << 8) | P[1]);
            const float GY = HalfToFloat((static_cast<uint16>(P[2]) << 8) | P[3]);
            const float GZ = HalfToFloat((static_cast<uint16>(P[4]) << 8) | P[5]);

            const bool bOk = FMath::IsFinite(GX) && FMath::IsFinite(GY) && FMath::IsFinite(GZ) &&
                             FMath::Abs(GX) < 1e5f && FMath::Abs(GY) < 1e5f && FMath::Abs(GZ) < 1e5f;
            VertValid[v] = bOk;
            PartVerts[v] = bOk ? FVector(GX * 100.0f, -GY * 100.0f, GZ * 100.0f) : FVector::ZeroVector;

            const FVector GN = DecodeNormal11_11_10(ReadU32BEAt(P, 8));
            PartNormals[v] = FVector(GN.X, -GN.Y, GN.Z);

            if (bPartSkinned)
            {
                int32 Ids[4] = { 0, 0, 0, 0 };
                float Wts[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                float SumW = 0.0f;
                for (int32 k = 0; k < 4; ++k)
                {
                    const uint8 RawId = P[12 + k];
                    const uint8 RawW = P[16 + k];
                    if (RawId != 255u && static_cast<int32>(RawId) < ModelBoneCount && RawW > 0u)
                    {
                        Ids[k] = static_cast<int32>(RawId);
                        Wts[k] = static_cast<float>(RawW) / 255.0f;
                        SumW += Wts[k];
                    }
                }
                if (SumW > 1e-5f)
                {
                    const float InvSum = 1.0f / SumW;
                    PartBoneIndices[v] = FIntVector4(Ids[0], Ids[1], Ids[2], Ids[3]);
                    PartBoneWeights[v] = FVector4f(Wts[0] * InvSum, Wts[1] * InvSum, Wts[2] * InvSum, Wts[3] * InvSum);
                }
                else
                {
                    PartBoneIndices[v] = FIntVector4(0, 0, 0, 0);
                    PartBoneWeights[v] = FVector4f(1.0f, 0.0f, 0.0f, 0.0f);
                }
            }

            const uint8* U = P + UvOff;
            const float UU = HalfToFloat((static_cast<uint16>(U[0]) << 8) | U[1]);
            const float UV = HalfToFloat((static_cast<uint16>(U[2]) << 8) | U[3]);
            PartUVs[v] = FVector2D(FMath::IsFinite(UU) ? UU : 0.0f, FMath::IsFinite(UV) ? UV : 0.0f);
        }

        TArray<uint16> RawIndices;
        RawIndices.SetNumUninitialized(Part.IdxCount);
        for (uint32 i = 0; i < Part.IdxCount; ++i)
        {
            const int32 Off = Part.IdxOff + static_cast<int32>(i * 2);
            RawIndices[i] = (static_cast<uint16>(Raw[Off]) << 8) | Raw[Off + 1];
        }

        TArray<uint32> TriList;
        TArray<int32> Remap;
        Remap.Init(-1, static_cast<int32>(Part.VtxCount));

        auto EmitSubMeshSection = [&](int32 Start, int32 Len, uint32 FaceCount, uint8 PrimType, bool bForceList, uint32 MatIdx, uint32 RegionIndex)
        {
            if (Start < 0 || Len < 3 || Start + Len > RawIndices.Num()) return;

            bool bHasRestart = false;
            for (int32 k = 0; k < Len; ++k)
            {
                if (RawIndices[Start + k] == 0xFFFFu) { bHasRestart = true; break; }
            }

            bool bIsList = bForceList;
            if (!bForceList)
            {
                if (PrimType == 0)
                {
                    bIsList = (FaceCount > 0 && static_cast<uint32>(Len) >= FaceCount * 3u);
                }
                else if (!bHasRestart && FaceCount == 1u && Len == 3)
                {
                    bIsList = true;
                }
            }

            TriList.Reset();
            if (bIsList)
            {
                int32 UseLen = Len;
                if (FaceCount > 0 && static_cast<int32>(FaceCount * 3u) < UseLen)
                {
                    UseLen = static_cast<int32>(FaceCount * 3u);
                }
                UseLen -= (UseLen % 3);
                TriList.Reserve(UseLen);
                for (int32 k = 0; k < UseLen; ++k)
                {
                    TriList.Add(RawIndices[Start + k]);
                }
            }
            else
            {
                BuildTrianglesFromStrip(RawIndices.GetData() + Start, Len, TriList);
                if (FaceCount > 0 && TriList.Num() > static_cast<int32>(FaceCount * 3u))
                {
                    TriList.SetNum(static_cast<int32>(FaceCount * 3u), EAllowShrinking::No);
                }
            }

            if (TriList.Num() < 3) return;

            FAlbionMeshSection Sec;
            if (RegionIndex < static_cast<uint32>(HideRegions.Num()))
            {
                Sec.HideRegion = HideRegions[RegionIndex];
            }
            if (MeshHeaders.IsValidIndex(static_cast<int32>(Part.MeshIdx)))
            {
                const FMdlHeaderMat& Hdr = MeshHeaders[Part.MeshIdx];
                Sec.MaterialName = Hdr.Name;
                Sec.ShaderType = Hdr.ShaderType;
                if (Hdr.Materials.Num() > 0)
                {
                    const int32 UseMat = Hdr.Materials.IsValidIndex(static_cast<int32>(MatIdx)) ? static_cast<int32>(MatIdx) : 0;
                    Sec.DiffuseTexturePath  = Hdr.Materials[UseMat].Diffuse;
                    Sec.SpecularTexturePath = Hdr.Materials[UseMat].Specular;
                    Sec.NormalTexturePath   = Hdr.Materials[UseMat].Normal;
                    Sec.EmissiveTexturePath = Hdr.Materials[UseMat].Emissive;
                    Sec.EmissiveScale       = Hdr.Materials[UseMat].EmissiveScale;
                    Sec.ShaderType          = Hdr.Materials[UseMat].ShaderType;
                }
            }

            FColor VertTint(255, 255, 255, 255);
            if (Sec.DiffuseTexturePath.IsEmpty())
            {
                const uint32 TintHash = FAlbionBnkFileSystem::Fnv1Hash(VirtualPath + Sec.MaterialName);
                VertTint = FColor(
                    static_cast<uint8>(155 + (TintHash & 0x2F)),
                    static_cast<uint8>(148 + ((TintHash >> 8) & 0x2F)),
                    static_cast<uint8>(138 + ((TintHash >> 16) & 0x2F)),
                    255);
            }

            TArray<uint32> UsedOrder;
            Sec.Triangles.Reserve(TriList.Num());

            for (int32 k = 0; k + 2 < TriList.Num(); k += 3)
            {
                const uint32 A = TriList[k];
                const uint32 B = TriList[k + 1];
                const uint32 C = TriList[k + 2];
                if (A >= Part.VtxCount || B >= Part.VtxCount || C >= Part.VtxCount) continue;
                if (!VertValid[A] || !VertValid[B] || !VertValid[C]) continue;

                auto MapV = [&](uint32 OldIdx) -> int32
                {
                    int32& M = Remap[static_cast<int32>(OldIdx)];
                    if (M < 0)
                    {
                        M = UsedOrder.Num();
                        UsedOrder.Add(OldIdx);
                    }
                    return M;
                };

                const int32 NA = MapV(A);
                const int32 NB = MapV(B);
                const int32 NC = MapV(C);
                // Swap winding for Y reflection
                Sec.Triangles.Add(NA);
                Sec.Triangles.Add(NC);
                Sec.Triangles.Add(NB);
            }

            if (Sec.Triangles.Num() >= 3 && UsedOrder.Num() > 0)
            {
                Sec.bIsSkinned = bPartSkinned;
                Sec.bHasCloth = Part.bHasCloth;
                Sec.Vertices.SetNumUninitialized(UsedOrder.Num());
                Sec.Normals.SetNumUninitialized(UsedOrder.Num());
                Sec.UVs.SetNumUninitialized(UsedOrder.Num());
                Sec.VertexColors.SetNumUninitialized(UsedOrder.Num());
                if (bPartSkinned)
                {
                    Sec.BoneIndices.SetNumUninitialized(UsedOrder.Num());
                    Sec.BoneWeights.SetNumUninitialized(UsedOrder.Num());
                    OutModel.bHasSkinnedSections = true;
                }
                double MinZ = 1e9, MaxZ = -1e9;
                for (int32 u = 0; u < UsedOrder.Num(); ++u)
                {
                    const uint32 Src = UsedOrder[u];
                    Sec.Vertices[u] = PartVerts[Src];
                    Sec.Normals[u] = PartNormals[Src];
                    Sec.UVs[u] = PartUVs[Src];
                    Sec.VertexColors[u] = VertTint;
                    if (bPartSkinned)
                    {
                        Sec.BoneIndices[u] = PartBoneIndices[Src];
                        Sec.BoneWeights[u] = PartBoneWeights[Src];
                    }
                    if (Sec.bHasCloth)
                    {
                        MinZ = FMath::Min(MinZ, Sec.Vertices[u].Z);
                        MaxZ = FMath::Max(MaxZ, Sec.Vertices[u].Z);
                    }
                }
                if (Sec.bHasCloth)
                {
                    const double SpanZ = FMath::Max(10.0, MaxZ - MinZ);
                    Sec.ClothFreedom.SetNumUninitialized(UsedOrder.Num());
                    for (int32 u = 0; u < UsedOrder.Num(); ++u)
                    {
                        // Upper edge (MaxZ) is pinned (0.0); lower hem/tail (MinZ) sways freely (up to 1.0)
                        const double T = FMath::Clamp((MaxZ - Sec.Vertices[u].Z) / SpanZ, 0.0, 1.0);
                        Sec.ClothFreedom[u] = static_cast<float>(T * T);
                    }
                }
                ComputeSectionTangents(Sec);
                OutModel.Sections.Add(MoveTemp(Sec));
            }

            for (uint32 Src : UsedOrder)
            {
                Remap[static_cast<int32>(Src)] = -1;
            }
        };

        if (Part.Kind == 2 || Part.SubMeshes.Num() == 0)
        {
            const bool bHasRestart = RawIndices.Contains(static_cast<uint16>(0xFFFF));
            EmitSubMeshSection(0, RawIndices.Num(), 0u, 0u, (Part.Kind == 2) || !bHasRestart, 0u, MAX_uint32);
        }
        else
        {
            for (int32 si = 0; si < Part.SubMeshes.Num(); ++si)
            {
                const FSubMeshRec& Sub = Part.SubMeshes[si];
                const int32 Start = static_cast<int32>(Sub.StartIdx);
                const int32 End = (si + 1 < Part.SubMeshes.Num())
                    ? static_cast<int32>(Part.SubMeshes[si + 1].StartIdx)
                    : RawIndices.Num();
                EmitSubMeshSection(Start, End - Start, Sub.FaceCount, Sub.PrimType, false, Sub.MatIdx, Sub.RegionIndex);
            }
        }
    }

    if (OutModel.Sections.Num() == 0)
    {
        if (IsFoliageVirtualPath(VirtualPath) && TryDecodeFoliageMdlFallback(Data, VirtualPath, OutModel))
        {
            return true;
        }
        OutError = TEXT("MDL contained no decodable geometry sections");
        return false;
    }
    return true;
}

FString FAlbionAssetDecoders::GetPathStem(const FString& Path)
{
    FString Norm = Path;
    Norm.ReplaceInline(TEXT("\\"), TEXT("/"));
    int32 SlashIdx = INDEX_NONE;
    FString Leaf = Norm.FindLastChar(TEXT('/'), SlashIdx) ? Norm.Mid(SlashIdx + 1) : Norm;
    int32 DotIdx = INDEX_NONE;
    if (Leaf.FindLastChar(TEXT('.'), DotIdx))
    {
        Leaf = Leaf.Left(DotIdx);
    }
    return Leaf.ToLower();
}

bool FAlbionAssetDecoders::ParseScenarioManifest(const TArray<uint8>& RawBytes, FAlbionScenarioManifest& OutManifest)
{
    OutManifest = FAlbionScenarioManifest{};
    if (RawBytes.Num() == 0) return false;

    FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(RawBytes.GetData()), RawBytes.Num());
    const FString Text(Conv.Length(), Conv.Get());
    TArray<FString> Lines;
    Text.ParseIntoArrayLines(Lines, true);

    for (FString Line : Lines)
    {
        Line.TrimStartAndEndInline();
        if (Line.IsEmpty()) continue;
        Line = FAlbionBnkFileSystem::NormalizeVirtualPath(Line);
        if (Line.StartsWith(TEXT("data/")))
        {
            Line.RightChopInline(5);
        }
        if (Line.EndsWith(TEXT(".ghf")))
        {
            OutManifest.GhfPaths.AddUnique(Line);
        }
        else if (Line.EndsWith(TEXT(".engine_level")))
        {
            OutManifest.EngineLevelPaths.AddUnique(Line);
        }
        else if (Line.EndsWith(TEXT(".gdb")))
        {
            OutManifest.GdbPaths.AddUnique(Line);
        }
        else if (Line.EndsWith(TEXT(".save")))
        {
            OutManifest.SavePaths.AddUnique(Line);
        }
    }
    return OutManifest.GhfPaths.Num() > 0 || OutManifest.EngineLevelPaths.Num() > 0;
}

bool FAlbionAssetDecoders::DecodeEngineLevelFile(
    const TArray<uint8>& Data,
    FAlbionDecodedLevelFile& OutLevel,
    FString& OutError)
{
    OutLevel = FAlbionDecodedLevelFile{};
    static const ANSICHAR Magic[] = "LevelGraphicsFile";
    constexpr int32 MagicLen = 17;
    if (Data.Num() < MagicLen + 8 || FMemory::Memcmp(Data.GetData(), Magic, MagicLen) != 0)
    {
        OutError = TEXT("Not a LevelGraphicsFile");
        return false;
    }

    FBigEndianReader R(Data.GetData(), Data.Num());
    R.Pos = MagicLen;
    uint32 Version = 0, EntryCount = 0;
    if (!R.U32(Version) || Version < 11 || Version > 12 || !R.U32(EntryCount) || EntryCount > (1u << 20))
    {
        OutError = TEXT("Unsupported LevelGraphicsFile version/count");
        return false;
    }
    OutLevel.Version = Version;
    OutLevel.EntryCount = EntryCount;

    for (uint32 e = 0; e < EntryCount; ++e)
    {
        uint32 Type = 0;
        if (!R.U32(Type)) break;

        if (Type == 2)
        {
            FString Paths[4];
            for (int32 p = 0; p < 4; ++p)
            {
                if (!R.Strz(Paths[p])) return true;
            }
            uint32 InstCount = 0;
            if (!R.U32(InstCount) || InstCount > 100000u) return true;

            FAlbionLevelPropBlock Block;
            Block.ModelPath = Paths[0];
            Block.ShadowModelPath = Paths[1];
            Block.LodModelPath = Paths[2];
            Block.bIsFoliage = false;
            Block.Instances.Reserve(InstCount);

            for (uint32 i = 0; i < InstCount; ++i)
            {
                uint8 F0 = 0, F1 = 0, F2 = 0;
                uint64 Hash = 0;
                if (!R.U8(F0) || !R.U8(F1) || !R.U8(F2) || !R.U64(Hash)) return true;
                float V[20] = {};
                for (int32 k = 0; k < 20; ++k) if (!R.F32(V[k])) return true;

                if (!FMath::IsFinite(V[0]) || !FMath::IsFinite(V[1]) || !FMath::IsFinite(V[2]))
                {
                    continue;
                }

                FVector UpG(V[3], V[4], V[5]);
                FVector FwdG(V[6], V[7], V[8]);
                if (FwdG.ContainsNaN() || FwdG.SizeSquared() < 1e-8) FwdG = FVector(0.0, 1.0, 0.0);
                else FwdG.Normalize();
                if (UpG.ContainsNaN() || UpG.SizeSquared() < 1e-8) UpG = FVector(0.0, 0.0, 1.0);
                else UpG.Normalize();

                FVector RightG = FVector::CrossProduct(FwdG, UpG);
                if (RightG.SizeSquared() < 1e-8)
                {
                    const FVector FallbackUp = (FMath::Abs(FwdG.Z) < 0.9) ? FVector(0.0, 0.0, 1.0) : FVector(1.0, 0.0, 0.0);
                    RightG = FVector::CrossProduct(FwdG, FallbackUp);
                }
                RightG.Normalize();
                UpG = FVector::CrossProduct(RightG, FwdG).GetSafeNormal(1e-6, FVector::UpVector);

                const FVector RowX(RightG.X, -RightG.Y, RightG.Z);
                const FVector RowY(-FwdG.X, FwdG.Y, -FwdG.Z);
                const FVector RowZ(UpG.X, -UpG.Y, UpG.Z);
                FMatrix RotMat(RowX, RowY, RowZ, FVector::ZeroVector);

                const float UniformScale = (FMath::IsFinite(V[12]) && V[12] > 0.0001f && V[12] < 100.0f) ? V[12] : 1.0f;

                FAlbionLevelPropInstance Inst;
                Inst.PositionUnreal = FAlbionHostBridge::GuestPosToUnreal(FVector(V[0], V[1], V[2]));
                Inst.RotationUnreal = FQuat(RotMat).GetNormalized();
                Inst.Scale = FVector(UniformScale);
                // Flag byte 0 == 0 states "no cast" (0x40); byte 1 != 0 states "no distant cast" (0x80).
                Inst.CastBits = static_cast<uint8>((F0 != 0 ? 1u : 0u) | ((F0 != 0 && F1 == 0) ? 2u : 0u));
                Inst.DrawDistance = FMath::IsFinite(V[13]) ? V[13] : 0.0f;
                Inst.ShadowDistance = FMath::IsFinite(V[16]) ? V[16] : 0.0f;
                Inst.LodDistance = FMath::IsFinite(V[17]) ? V[17] : 0.0f;
                Inst.NearDrawDistance = FMath::IsFinite(V[18]) ? V[18] : 0.0f;
                Block.Instances.Add(Inst);
            }
            if (!Block.ModelPath.IsEmpty() && Block.Instances.Num() > 0)
            {
                OutLevel.PropBlocks.Add(MoveTemp(Block));
            }
        }
        else if (Type == 4 || Type == 5 || Type == 32)
        {
            FString AssetPath;
            if (!R.Strz(AssetPath)) return true;
            if (Type == 4)
            {
                uint64 LmKey = 0;
                if (!R.U64(LmKey)) return true;
                if (!AssetPath.IsEmpty())
                {
                    OutLevel.HeightfieldPaths.Add(AssetPath);
                    OutLevel.HeightfieldLightmapKeys.Add(GetPathStem(AssetPath), LmKey);
                }
            }
            else if (Type == 5 && !AssetPath.IsEmpty())
            {
                OutLevel.WaterPaths.AddUnique(AssetPath);
            }
            else if (Type == 32 && !AssetPath.IsEmpty())
            {
                OutLevel.MistPaths.AddUnique(AssetPath);
            }
        }
        else if (Type == 21)
        {
            FString ModelPath, LodPath;
            uint64 BlockHash = 0;
            uint8 Casts = 0, NoDist = 0;
            uint32 Loop1Count = 0;
            if (!R.Strz(ModelPath) || !R.Strz(LodPath) || !R.U64(BlockHash) ||
                !R.U8(Casts) || !R.U8(NoDist) || !R.U32(Loop1Count) || Loop1Count > 100000u)
            {
                return true;
            }
            // Seven floats (sub_82B202C0): [4] is the draw distance D, [5] the fade fraction; then 40 more bytes.
            float FolHeader[7] = {};
            for (int32 f = 0; f < 7; ++f) if (!R.F32(FolHeader[f])) return true;
            if (!R.Skip(40)) return true;

            FAlbionLevelPropBlock Block;
            Block.ModelPath = ModelPath;
            Block.bIsFoliage = true;
            Block.FoliageDrawDistance = FMath::IsFinite(FolHeader[4]) ? FolHeader[4] : 0.0f;
            Block.FoliageFadeFraction = FMath::IsFinite(FolHeader[5]) ? FMath::Clamp(FolHeader[5], 0.0f, 1.0f) : 0.0f;
            Block.Instances.Reserve(Loop1Count);

            for (uint32 k = 0; k < Loop1Count; ++k)
            {
                if (Version == 11)
                {
                    // 4x4 row-vector matrix (rows = local axes, row 3 = position), one float, 16 more bytes (Fable 2).
                    float M[16] = {};
                    for (int32 j = 0; j < 16; ++j) if (!R.F32(M[j])) return true;
                    if (!R.Skip(4 + 16)) return true;
                    FVector AX(M[0], M[1], M[2]), AY(M[4], M[5], M[6]), AZ(M[8], M[9], M[10]);
                    const double SX = AX.Size(), SY = AY.Size(), SZ = AZ.Size();
                    if (!FMath::IsFinite(M[12]) || !FMath::IsFinite(M[13]) || !FMath::IsFinite(M[14])) continue;
                    AX = SX > 1e-6 ? AX / SX : FVector(1, 0, 0);
                    AY = SY > 1e-6 ? AY / SY : FVector(0, 1, 0);
                    AZ = SZ > 1e-6 ? AZ / SZ : FVector(0, 0, 1);
                    FAlbionLevelPropInstance Inst;
                    Inst.PositionUnreal = FAlbionHostBridge::GuestPosToUnreal(FVector(M[12], M[13], M[14]));
                    const FQuat GQ(FMatrix(AX, AY, AZ, FVector::ZeroVector));
                    Inst.RotationUnreal = FAlbionHostBridge::GuestQuatToUnreal(GQ.GetNormalized());
                    Inst.Scale = FVector(SX > 1e-6 ? SX : 1.0, SY > 1e-6 ? SY : 1.0, SZ > 1e-6 ? SZ : 1.0);
                    Block.Instances.Add(Inst);
                    ++OutLevel.FoliageV11Instances;
                }
                else
                {
                    float PX = 0, PY = 0, PZ = 0;
                    uint16 HQX = 0, HQY = 0, HQZ = 0, HQW = 0, HS = 0;
                    if (!R.F32(PX) || !R.F32(PY) || !R.F32(PZ) ||
                        !R.U16(HQX) || !R.U16(HQY) || !R.U16(HQZ) || !R.U16(HQW) || !R.U16(HS))
                    {
                        return true;
                    }
                    FAlbionLevelPropInstance Inst;
                    Inst.PositionUnreal = FAlbionHostBridge::GuestPosToUnreal(FVector(PX, PY, PZ));
                    const FQuat GQ(HalfToFloat(HQX), HalfToFloat(HQY), HalfToFloat(HQZ), HalfToFloat(HQW));
                    Inst.RotationUnreal = FAlbionHostBridge::GuestQuatToUnreal(GQ);
                    const float S = HalfToFloat(HS);
                    const float SafeS = (FMath::IsFinite(S) && S > 0.01f) ? S : 1.0f;
                    Inst.Scale = FVector(SafeS);
                    Block.Instances.Add(Inst);
                }
            }

            uint32 ClusterCount = 0;
            if (!R.U32(ClusterCount) || ClusterCount > 100000u) return true;
            if (!R.Skip(static_cast<int32>(ClusterCount * 32))) return true;

            if (!Block.ModelPath.IsEmpty() && Block.Instances.Num() > 0)
            {
                OutLevel.PropBlocks.Add(MoveTemp(Block));
            }
        }
        else
        {
            OutLevel.StoppedAtType = Type;
            break;
        }
    }

    return true;
}

bool FAlbionAssetDecoders::DecodeLmpFile(
    const TArray<uint8>& RawBytes,
    FAlbionLightmapContainer& OutContainer,
    FString& OutError)
{
    OutContainer = FAlbionLightmapContainer{};
    if (RawBytes.Num() < 16)
    {
        OutError = TEXT("LMP too small");
        return false;
    }

    TArray<uint8> Unpacked;
    const TArray<uint8>* Source = &RawBytes;
    if (RawBytes[0] == 0x1F && RawBytes[1] == 0x8B)
    {
        if (!FAlbionBnkArchive::InflateAuto(RawBytes.GetData(), RawBytes.Num(), Unpacked, RawBytes.Num() * 4))
        {
            OutError = TEXT("Failed to gunzip LMP file");
            return false;
        }
        Source = &Unpacked;
    }

    static const ANSICHAR Magic[] = "LightmapFile";
    constexpr int32 MagicLen = 12;
    if (Source->Num() < MagicLen + 8 || FMemory::Memcmp(Source->GetData(), Magic, MagicLen) != 0)
    {
        OutError = TEXT("LMP magic mismatch (expected LightmapFile)");
        return false;
    }

    FBigEndianReader R(Source->GetData(), Source->Num());
    R.Pos = MagicLen;

    uint32 Version = 0;
    if (!R.U32(Version) || Version < 10u || Version > 12u)
    {
        OutError = FString::Printf(TEXT("Unsupported LMP version %u"), Version);
        return false;
    }
    OutContainer.Version = Version;
    if (Version >= 12u)
    {
        if (!R.U32(OutContainer.BuiltChangelist))
        {
            OutError = TEXT("Truncated LMP changelist");
            return false;
        }
    }

    uint32 TerrainCount = 0;
    if (!R.U32(TerrainCount) || TerrainCount > 256u)
    {
        OutError = TEXT("Invalid LMP terrain lightmap count");
        return false;
    }

    for (uint32 i = 0; i < TerrainCount; ++i)
    {
        uint64 Key = 0;
        uint32 SX = 0, SY = 0, BlobSize = 0;
        if (!R.U64(Key) || !R.U32(SX) || !R.U32(SY) || !R.U32(BlobSize) || !R.Need(static_cast<int32>(BlobSize)))
        {
            OutError = FString::Printf(TEXT("Truncated terrain lightmap %u"), i);
            return false;
        }
        FAlbionTerrainLightmap Lm;
        Lm.Key = Key;
        Lm.SamplesX = SX;
        Lm.SamplesY = SY;
        Lm.Blob.SetNumUninitialized(static_cast<int32>(BlobSize));
        FMemory::Memcpy(Lm.Blob.GetData(), Source->GetData() + R.Pos, BlobSize);
        R.Pos += static_cast<int32>(BlobSize);
        OutContainer.TerrainLightmaps.Add(Key, MoveTemp(Lm));
    }

    return OutContainer.TerrainLightmaps.Num() > 0;
}
