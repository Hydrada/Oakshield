#include "AlbionAnimDecoder.h"
#include "AlbionBnkFileSystem.h"

namespace
{
    inline uint32 ReadU32BEAt(const uint8* Data, int32 Offset)
    {
        return (static_cast<uint32>(Data[Offset]) << 24) |
               (static_cast<uint32>(Data[Offset + 1]) << 16) |
               (static_cast<uint32>(Data[Offset + 2]) << 8) |
               static_cast<uint32>(Data[Offset + 3]);
    }

    struct FAnimByteReader
    {
        const uint8* Data = nullptr;
        int32 Size = 0;
        int32 Pos = 0;
        bool bOk = true;

        FAnimByteReader(const uint8* InData, int32 InSize)
            : Data(InData), Size(InSize), bOk(InData != nullptr && InSize > 0) {}

        bool Need(int32 Count)
        {
            if (!bOk || Count < 0 || Pos + Count > Size)
            {
                bOk = false;
                return false;
            }
            return true;
        }

        uint32 U32()
        {
            if (!Need(4)) return 0u;
            const uint32 V = ReadU32BEAt(Data, Pos);
            Pos += 4;
            return V;
        }

        float F32()
        {
            const uint32 Bits = U32();
            float Out = 0.0f;
            FMemory::Memcpy(&Out, &Bits, sizeof(float));
            return Out;
        }

        FString CStr()
        {
            if (!bOk) return FString();
            const int32 Start = Pos;
            while (Pos < Size && Data[Pos] != 0)
            {
                ++Pos;
            }
            if (Pos >= Size)
            {
                bOk = false;
                return FString();
            }
            const int32 Len = Pos - Start;
            ++Pos;
            if (Len <= 0) return FString();
            FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Data + Start), Len);
            return FString(Conv.Length(), Conv.Get());
        }

        bool Match(const ANSICHAR* Magic, int32 Len)
        {
            if (!Need(Len)) return false;
            if (FMemory::Memcmp(Data + Pos, Magic, Len) != 0)
            {
                return false;
            }
            Pos += Len;
            return true;
        }
    };

    struct FAnimBitReader
    {
        const uint8* Data = nullptr;
        int32 Size = 0;
        uint32 CursorBits = 0;

        void SeekBits(uint32 BitOffset) { CursorBits = BitOffset; }

        uint32 Read(uint32 N)
        {
            if (!Data || N == 0 || N > 32) return 0u;

            const uint32 BitPos = CursorBits & 0x1Fu;
            const int32 WordOff = static_cast<int32>(CursorBits >> 5) * 4;
            if (WordOff + 4 > Size)
            {
                CursorBits += N;
                return 0u;
            }

            const uint32 Lo = ReadU32BEAt(Data, WordOff);
            uint32 OutValue = 0u;
            if (BitPos + N > 32u)
            {
                if (WordOff + 8 > Size)
                {
                    CursorBits += N;
                    return 0u;
                }
                const uint32 Hi = ReadU32BEAt(Data, WordOff + 4);
                OutValue = (Hi << (32u - BitPos)) | (Lo >> BitPos);
            }
            else
            {
                OutValue = Lo >> BitPos;
            }

            if (N < 32u)
            {
                OutValue &= (1u << N) - 1u;
            }
            CursorBits += N;
            return OutValue;
        }
    };

    inline float DequantUnit16(uint32 Raw)
    {
        constexpr float Q16Scale = 2.0f / 65535.0f;
        return static_cast<float>(Raw & 0xFFFFu) * Q16Scale - 1.0f;
    }

    inline float DequantUnitBits(uint32 Raw, uint32 Bits)
    {
        if (Bits == 0u) return 0.0f;
        if (Bits >= 31u) Bits = 30u;
        const float MaxRaw = static_cast<float>((1u << Bits) - 1u);
        return static_cast<float>(Raw) * (2.0f / MaxRaw) - 1.0f;
    }

    inline float DequantWorldBits(uint32 Raw, uint32 Bits)
    {
        if (Bits == 0u) return 0.0f;
        if (Bits >= 31u) Bits = 30u;
        const float MaxRaw = static_cast<float>((1u << Bits) - 1u);
        return static_cast<float>(Raw) * (512.0f / MaxRaw) - 256.0f;
    }

    inline float DequantWorld24(uint32 Raw)
    {
        return DequantWorldBits(Raw & 0xFFFFFFu, 24u);
    }

    inline float Mode3CurveFactor(uint32 CurveIndex, uint32 Step, uint32 Run)
    {
        if (Run == 0u) return 0.0f;
        const float T = static_cast<float>(Step) / static_cast<float>(Run);
        const float U = 1.0f - T;
        const float B1 = 3.0f * U * U * T;
        const float B2 = 3.0f * U * T * T;
        const float B3 = T * T * T;

        float C1 = 1.0f / 3.0f;
        float C2 = 2.0f / 3.0f;
        if (CurveIndex != 0u)
        {
            uint32 Pair = CurveIndex - 1u;
            constexpr uint32 LinearPair = 32u * 64u + 32u;
            if (Pair >= LinearPair)
            {
                ++Pair;
            }
            const uint32 A = Pair / 64u;
            const uint32 B = Pair & 63u;
            const float X = static_cast<float>(A) * 0.03125f - 1.0f;
            const float Y = static_cast<float>(B) * 0.03125f - 1.0f;
            C1 = FMath::Abs(X) * X * 4.0f + (1.0f / 3.0f);
            C2 = FMath::Abs(Y) * Y * 4.0f + (2.0f / 3.0f);
        }
        return B1 * C1 + B2 * C2 + B3;
    }

    struct FClipHeaderInternal
    {
        uint32 Magic = 0;
        uint32 Version = 0;
        uint32 BoneCount = 0;
        uint32 FrameCount = 0;
        uint32 BoneIndexBits = 0;
        int32 PackedBodyOffset = 0;
        TArray<uint32> BoneOffsets;
    };

    inline bool DecodeChannelAllFrames(
        const FClipHeaderInternal& Header,
        FAnimBitReader& Reader,
        uint32 BoneIdx,
        uint32 ChannelIdx,
        int32 OutFrameCount,
        TArray<float>& OutChannelFrames)
    {
        const uint32 Mode = Reader.Read(2u);
        const bool bUseWorld = (ChannelIdx >= 4u && ChannelIdx < 7u);
        const bool bWrite = (BoneIdx != MAX_uint32 && ChannelIdx < 7u);

        auto FillConst = [&](float Val)
        {
            if (!bWrite) return;
            for (int32 f = 0; f < OutFrameCount; ++f)
            {
                OutChannelFrames[f] = Val;
            }
        };

        switch (Mode)
        {
            case 0u:
                FillConst(0.0f);
                return true;
            case 1u:
                FillConst(1.0f);
                return true;
            case 2u:
            {
                const uint32 Raw = Reader.Read(bUseWorld ? 24u : 16u);
                FillConst(bUseWorld ? DequantWorld24(Raw) : DequantUnit16(Raw));
                return true;
            }
            case 3u:
            {
                const uint32 Start = Reader.CursorBits;
                const uint32 FirstBits = bUseWorld ? 24u : 16u;
                const uint32 FirstRaw = Reader.Read(FirstBits);
                const float FirstValue = bUseWorld
                    ? DequantWorldBits(FirstRaw, FirstBits)
                    : DequantUnitBits(FirstRaw, FirstBits);

                const uint32 Mid = Start + FirstBits;
                Reader.SeekBits(Mid);
                const uint32 ScaleRaw = Reader.Read(12u);
                const float ValueScale = static_cast<float>(ScaleRaw) * 0.00001f;
                const uint32 Packed = Reader.Read(9u);
                const uint32 IndexBits = Packed & 0xFu;
                const uint32 ValueBits = Packed >> 4;

                uint32 SegmentCount = 0u;
                const uint32 IndexPos = Mid + 21u;
                Reader.SeekBits(IndexPos);
                if (IndexBits != 0u)
                {
                    SegmentCount = Reader.Read(IndexBits);
                }
                const uint32 InitialValueInt = (ValueBits != 0u) ? Reader.Read(ValueBits) : 0u;

                const uint32 FramePageCount = (Header.FrameCount > 1u) ? ((Header.FrameCount - 1u) >> 5) : 0u;
                const uint32 PageTablePos = IndexPos + IndexBits + ValueBits;
                const uint32 SegmentPos = PageTablePos + (IndexBits + Header.BoneIndexBits) * FramePageCount;
                const uint32 FinalPos = SegmentCount * (ValueBits + 17u) + SegmentPos;

                if ((FinalPos + 7u) / 8u > static_cast<uint32>(Reader.Size))
                {
                    return false;
                }

                if (bWrite)
                {
                    auto ValueFromInt = [&](uint32 V) -> float
                    {
                        return FirstValue + ValueScale * static_cast<float>(V);
                    };

                    TArray<uint8> Written;
                    Written.Init(0, OutFrameCount);
                    int32 WrittenCount = 0;

                    uint32 PrevFrame = 0u;
                    uint32 PrevValueInt = InitialValueInt;
                    uint32 CursorBits = SegmentPos;
                    FAnimBitReader Scan = Reader;

                    for (uint32 Seg = 0u; Seg < SegmentCount && CursorBits + 17u <= FinalPos; ++Seg)
                    {
                        Scan.SeekBits(CursorBits);
                        const uint32 PackedSeg = Scan.Read(17u);
                        CursorBits += 17u;
                        const uint32 Run = (PackedSeg & 0x1Fu) + 1u;
                        const uint32 CurveIndex = PackedSeg >> 5;
                        const uint32 TargetValueInt = (ValueBits != 0u) ? Scan.Read(ValueBits) : 0u;
                        CursorBits += ValueBits;

                        const uint32 NextFrame = PrevFrame + Run;
                        const float PrevValue = ValueFromInt(PrevValueInt);
                        const float NextValue = ValueFromInt(TargetValueInt);

                        const uint32 FStart = FMath::Min<uint32>(PrevFrame, static_cast<uint32>(OutFrameCount));
                        const uint32 FEnd = FMath::Min<uint32>(NextFrame + 1u, static_cast<uint32>(OutFrameCount));
                        for (uint32 f = FStart; f < FEnd; ++f)
                        {
                            const float T = Mode3CurveFactor(CurveIndex, f - PrevFrame, Run);
                            OutChannelFrames[static_cast<int32>(f)] = PrevValue + (NextValue - PrevValue) * T;
                            if (Written[static_cast<int32>(f)] == 0)
                            {
                                Written[static_cast<int32>(f)] = 1;
                                ++WrittenCount;
                            }
                        }

                        PrevFrame = NextFrame;
                        PrevValueInt = TargetValueInt;
                        if (PrevFrame >= static_cast<uint32>(OutFrameCount))
                        {
                            break;
                        }
                    }

                    const float TailVal = ValueFromInt(PrevValueInt);
                    if (WrittenCount == 0)
                    {
                        FillConst(TailVal);
                    }
                    else if (WrittenCount < OutFrameCount)
                    {
                        for (int32 f = 0; f < OutFrameCount; ++f)
                        {
                            if (Written[f] == 0)
                            {
                                OutChannelFrames[f] = TailVal;
                            }
                        }
                    }
                }

                Reader.SeekBits(FinalPos);
                return true;
            }
            default:
                return false;
        }
    }
}

void FAlbionAnimBank::Reset()
{
    bLoaded = false;
    DataBlob.Reset();
    Clips.Reset();
    TrackMaps.Reset();
    TrackMapByKey1.Reset();
}

bool FAlbionAnimBank::LoadFromFileSystem(const FAlbionBnkFileSystem& Fs, FString& OutError)
{
    Reset();

    auto ReadExactOrByExt = [&](const FString& ExactPath, const FString& Ext, TArray<uint8>& OutBytes, FString& OutResolvedPath) -> bool
    {
        if (Fs.ReadFile(ExactPath, OutBytes) && OutBytes.Num() > 0)
        {
            OutResolvedPath = ExactPath;
            return true;
        }
        TArray<FString> Matches;
        Fs.FindFiles(TEXT(""), Ext, Matches);
        for (const FString& Path : Matches)
        {
            if (Fs.ReadFile(Path, OutBytes) && OutBytes.Num() > 0)
            {
                OutResolvedPath = Path;
                return true;
            }
        }
        return false;
    };

    TArray<uint8> TocBytes;
    FString TocPath;
    if (!ReadExactOrByExt(TEXT("data/fable2_anims.animation_toc"), TEXT(".animation_toc"), TocBytes, TocPath))
    {
        OutError = TEXT("Could not locate .animation_toc in mounted banks");
        return false;
    }

    if (!ParseToc(TocBytes, OutError))
    {
        return false;
    }

    FString DataPath;
    if (!ReadExactOrByExt(TEXT("data/fable2_anims.animation_data"), TEXT(".animation_data"), DataBlob, DataPath))
    {
        OutError = TEXT("Could not locate .animation_data in mounted banks");
        Reset();
        return false;
    }

    if (DataBlob.Num() < 0x1C)
    {
        OutError = TEXT("animation_data blob too short");
        Reset();
        return false;
    }

    const uint32 Magic = ReadU32BEAt(DataBlob.GetData(), 0);
    const uint32 Version = ReadU32BEAt(DataBlob.GetData(), 4);
    if (Magic != ExpectedDataMagic || Version != ExpectedDataVersion)
    {
        OutError = FString::Printf(TEXT("Unsupported animation_data magic=0x%08X version=%u"), Magic, Version);
        Reset();
        return false;
    }

    bLoaded = true;
    return true;
}

bool FAlbionAnimBank::ParseToc(const TArray<uint8>& Bytes, FString& OutError)
{
    FAnimByteReader R(Bytes.GetData(), Bytes.Num());
    if (!R.Match("AnimBank", 8))
    {
        OutError = TEXT("Invalid AnimBank magic");
        return false;
    }

    const uint32 Major = R.U32();
    const uint32 Minor = R.U32();
    const uint32 RecordCount = R.U32();
    const uint32 SpecialCount = R.U32();
    const uint32 StringCount = R.U32();

    if (!R.bOk)
    {
        OutError = TEXT("Truncated AnimBank TOC header");
        return false;
    }
    if (Major != 1u || Minor != 5u)
    {
        OutError = FString::Printf(TEXT("Unsupported AnimBank TOC version %u.%u"), Major, Minor);
        return false;
    }
    if (StringCount > (1u << 22) || RecordCount > (1u << 20) || SpecialCount > (1u << 18))
    {
        OutError = TEXT("AnimBank TOC counts out of bounds");
        return false;
    }

    TArray<FString> Strings;
    Strings.Reserve(static_cast<int32>(StringCount));
    for (uint32 i = 0u; i < StringCount; ++i)
    {
        Strings.Add(R.CStr());
        if (!R.bOk)
        {
            OutError = FString::Printf(TEXT("AnimBank string table truncated at %u"), i);
            return false;
        }
    }

    auto LookupStr = [&](uint32 Idx) -> FString
    {
        return (Idx == 0xFFFFFFFFu || Idx >= static_cast<uint32>(Strings.Num())) ? FString() : Strings[static_cast<int32>(Idx)];
    };

    Clips.Reserve(static_cast<int32>(RecordCount));
    for (uint32 i = 0u; i < RecordCount; ++i)
    {
        FAlbionAnimClip Clip;
        Clip.Key0 = R.U32();
        Clip.Key1 = R.U32();
        Clip.DataOffset = R.U32();
        Clip.TocFrameCount = R.U32();
        Clip.Fps = R.F32();
        const uint32 EventCount = R.U32();
        if (!R.bOk || EventCount > 4096u)
        {
            OutError = FString::Printf(TEXT("AnimBank clip record truncated at %u"), i);
            return false;
        }

        Clip.Events.Reserve(static_cast<int32>(EventCount));
        for (uint32 e = 0u; e < EventCount; ++e)
        {
            FAlbionAnimEvent Ev;
            Ev.Time = R.F32();
            Ev.Name = LookupStr(R.U32());
            Ev.Param = LookupStr(R.U32());
            Clip.Events.Add(MoveTemp(Ev));
        }
        if (!R.bOk)
        {
            OutError = FString::Printf(TEXT("AnimBank clip events truncated at %u"), i);
            return false;
        }

        Clip.Name = FString::Printf(TEXT("anim_%08X"), Clip.Key0);
        Clips.Add(MoveTemp(Clip));
    }

    // Assign DataSizeBytes by sorting clip offsets
    TArray<int32> Order;
    Order.Reserve(Clips.Num());
    for (int32 i = 0; i < Clips.Num(); ++i) Order.Add(i);
    Order.Sort([&](int32 A, int32 B) { return Clips[A].DataOffset < Clips[B].DataOffset; });

    for (int32 i = 0; i < Order.Num(); ++i)
    {
        FAlbionAnimClip& C = Clips[Order[i]];
        if (i + 1 < Order.Num())
        {
            const uint32 NextOff = Clips[Order[i + 1]].DataOffset;
            C.DataSizeBytes = (NextOff > C.DataOffset) ? (NextOff - C.DataOffset) : 0u;
        }
        else
        {
            C.DataSizeBytes = 0u;
        }
    }

    // Parse skeleton track maps
    TrackMaps.Reserve(static_cast<int32>(SpecialCount));
    for (uint32 i = 0u; i < SpecialCount; ++i)
    {
        uint32 Hdr[8] = {};
        for (int32 h = 0; h < 8; ++h) Hdr[h] = R.U32();
        if (!R.bOk) break;

        const uint32 ArgCount = R.U32();
        if (!R.bOk || ArgCount > 4096u) break;

        FAlbionAnimTrackMap Map;
        Map.Key1 = Hdr[6];
        Map.Bones.Reserve(static_cast<int32>(ArgCount));
        for (uint32 a = 0u; a < ArgCount; ++a)
        {
            const uint32 NameIdx = R.U32();
            const uint32 ParentIdx = R.U32();
            FAlbionAnimTrackBone Bone;
            Bone.Name = LookupStr(NameIdx);
            Bone.Parent = (ParentIdx == 0xFFFFFFFFu) ? -1 : static_cast<int32>(ParentIdx);
            Map.Bones.Add(MoveTemp(Bone));
        }
        if (!R.bOk) break;

        const int32 MapIdx = TrackMaps.Add(MoveTemp(Map));
        TrackMapByKey1.Add(Hdr[6], MapIdx);
    }

    for (FAlbionAnimClip& C : Clips)
    {
        if (const int32* Found = TrackMapByKey1.Find(C.Key1))
        {
            C.TrackMapIndex = *Found;
        }
    }

    return Clips.Num() > 0;
}

const FAlbionAnimTrackMap* FAlbionAnimBank::GetTrackMapForClip(const FAlbionAnimClip& Clip) const
{
    return TrackMaps.IsValidIndex(Clip.TrackMapIndex) ? &TrackMaps[Clip.TrackMapIndex] : nullptr;
}

bool FAlbionAnimBank::DecodeClipAllFrames(
    const FAlbionAnimClip& Clip,
    FAlbionDecodedAnimClip& OutDecoded,
    FString& OutError) const
{
    OutDecoded = FAlbionDecodedAnimClip{};
    if (!bLoaded || DataBlob.Num() == 0)
    {
        OutError = TEXT("AnimBank not loaded");
        return false;
    }
    if (Clip.Fps <= 0.0f || !FMath::IsFinite(Clip.Fps))
    {
        OutError = TEXT("Invalid clip FPS");
        return false;
    }
    if (Clip.DataOffset >= static_cast<uint32>(DataBlob.Num()))
    {
        OutError = TEXT("Clip DataOffset out of range");
        return false;
    }

    const int32 Offset = static_cast<int32>(Clip.DataOffset);
    const int32 Remaining = DataBlob.Num() - Offset;
    const int32 Length = (Clip.DataSizeBytes != 0u)
        ? static_cast<int32>(FMath::Min<uint32>(Clip.DataSizeBytes, static_cast<uint32>(Remaining)))
        : Remaining;
    if (Length < 0x1C)
    {
        OutError = TEXT("Clip span too short");
        return false;
    }

    const uint8* Span = DataBlob.GetData() + Offset;
    FClipHeaderInternal Hdr;
    Hdr.Magic = ReadU32BEAt(Span, 0x00);
    Hdr.Version = ReadU32BEAt(Span, 0x04);
    Hdr.BoneCount = ReadU32BEAt(Span, 0x0C);
    Hdr.FrameCount = ReadU32BEAt(Span, 0x10);
    Hdr.BoneIndexBits = ReadU32BEAt(Span, 0x14);

    if (Hdr.Magic != ExpectedDataMagic || Hdr.Version != ExpectedDataVersion)
    {
        OutError = FString::Printf(TEXT("Clip header bad magic=0x%08X version=%u"), Hdr.Magic, Hdr.Version);
        return false;
    }
    if (Hdr.BoneCount == 0u || Hdr.BoneCount > 4096u || Hdr.FrameCount == 0u || Hdr.FrameCount > 65536u)
    {
        OutError = FString::Printf(TEXT("Clip counts out of range bones=%u frames=%u"), Hdr.BoneCount, Hdr.FrameCount);
        return false;
    }

    constexpr int32 DirOffset = 24;
    const int64 DirEnd = DirOffset + static_cast<int64>(Hdr.BoneCount) * 4;
    if (DirEnd > Length)
    {
        OutError = TEXT("Clip bone directory out of bounds");
        return false;
    }

    Hdr.PackedBodyOffset = static_cast<int32>(DirEnd);
    Hdr.BoneOffsets.SetNumUninitialized(static_cast<int32>(Hdr.BoneCount));
    for (uint32 b = 0u; b < Hdr.BoneCount; ++b)
    {
        Hdr.BoneOffsets[static_cast<int32>(b)] = ReadU32BEAt(Span, DirOffset + static_cast<int32>(b) * 4);
    }

    const int32 OutFrames = static_cast<int32>(FMath::Min<uint32>(Hdr.FrameCount, static_cast<uint32>(MaxDecodedFrames)));
    const int32 BoneCount = static_cast<int32>(Hdr.BoneCount);

    OutDecoded.Key0 = Clip.Key0;
    OutDecoded.Key1 = Clip.Key1;
    OutDecoded.Name = Clip.Name;
    OutDecoded.BoneCount = BoneCount;
    OutDecoded.FrameCount = OutFrames;
    OutDecoded.Fps = Clip.Fps;
    OutDecoded.DurationSeconds = (OutFrames > 1) ? (static_cast<float>(OutFrames - 1) / Clip.Fps) : (1.0f / Clip.Fps);
    OutDecoded.Quats.Init(FQuat4f::Identity, OutFrames * BoneCount);
    OutDecoded.Trans.Init(FVector3f::ZeroVector, OutFrames * BoneCount);

    FAnimBitReader Reader;
    Reader.Data = Span + Hdr.PackedBodyOffset;
    Reader.Size = Length - Hdr.PackedBodyOffset;

    TArray<float> Channels[7];
    for (int32 c = 0; c < 7; ++c)
    {
        Channels[c].SetNumZeroed(OutFrames);
    }

    for (uint32 b = 0u; b < Hdr.BoneCount; ++b)
    {
        Reader.SeekBits(Hdr.BoneOffsets[static_cast<int32>(b)]);
        Reader.Read(8u);
        const uint32 ExtraCount = Reader.Read(2u);

        // Default identity quaternion (w = 1)
        for (int32 c = 0; c < 7; ++c)
        {
            const float DefaultVal = (c == 3) ? 1.0f : 0.0f;
            for (int32 f = 0; f < OutFrames; ++f) Channels[c][f] = DefaultVal;
        }

        bool bAborted = false;
        for (uint32 ch = 0u; ch < 7u && !bAborted; ++ch)
        {
            if (!DecodeChannelAllFrames(Hdr, Reader, b, ch, OutFrames, Channels[ch]))
            {
                bAborted = true;
            }
        }
        for (uint32 e = 0u; e < ExtraCount && !bAborted; ++e)
        {
            if (!DecodeChannelAllFrames(Hdr, Reader, MAX_uint32, MAX_uint32, OutFrames, Channels[0]))
            {
                bAborted = true;
            }
        }

        for (int32 f = 0; f < OutFrames; ++f)
        {
            float Qx = Channels[0][f];
            float Qy = Channels[1][f];
            float Qz = Channels[2][f];
            float Qw = Channels[3][f];
            const float LenSq = Qx * Qx + Qy * Qy + Qz * Qz + Qw * Qw;
            if (!FMath::IsFinite(LenSq) || LenSq <= 1e-12f)
            {
                Qx = 0.0f; Qy = 0.0f; Qz = 0.0f; Qw = 1.0f;
            }
            else
            {
                const float InvLen = FMath::InvSqrt(LenSq);
                Qx *= InvLen; Qy *= InvLen; Qz *= InvLen; Qw *= InvLen;
            }

            const float Tx = FMath::IsFinite(Channels[4][f]) ? Channels[4][f] : 0.0f;
            const float Ty = FMath::IsFinite(Channels[5][f]) ? Channels[5][f] : 0.0f;
            const float Tz = FMath::IsFinite(Channels[6][f]) ? Channels[6][f] : 0.0f;

            const int32 Idx = f * BoneCount + static_cast<int32>(b);
            OutDecoded.Quats[Idx] = FQuat4f(Qx, Qy, Qz, Qw);
            OutDecoded.Trans[Idx] = FVector3f(Tx, Ty, Tz);
        }
    }

    return true;
}

FString FAlbionAnimBank::NormalizeBoneName(const FString& Name)
{
    if (Name.IsEmpty()) return FString();
    FString Out;
    Out.Reserve(Name.Len());
    for (TCHAR C : Name)
    {
        if (C == TEXT(' ') || C == TEXT('-') || C == TEXT('.'))
        {
            Out.AppendChar(TEXT('_'));
        }
        else
        {
            Out.AppendChar(FChar::ToLower(C));
        }
    }
    while (Out.StartsWith(TEXT("_"))) Out.RightChopInline(1);
    while (Out.EndsWith(TEXT("_"))) Out.LeftChopInline(1);
    return Out;
}

FString FAlbionAnimBank::StripShadowPrefix(const FString& NormalizedName)
{
    if (NormalizedName.StartsWith(TEXT("shadow_")) && NormalizedName.Len() > 7)
    {
        return NormalizedName.RightChop(7);
    }
    return NormalizedName;
}

void FAlbionAnimBank::MapTracksToModel(
    const TArray<FAlbionAnimTrackBone>& TrackMap,
    const TArray<FAlbionBone>& ModelBones,
    TArray<int32>& OutTrackToBone,
    int32& OutMatchedCount)
{
    OutTrackToBone.Init(INDEX_NONE, TrackMap.Num());
    OutMatchedCount = 0;
    if (TrackMap.Num() == 0 || ModelBones.Num() == 0) return;

    TMap<FString, TArray<int32>> Candidates;
    auto AddCandidate = [&](const FString& Key, int32 BoneIdx)
    {
        if (Key.IsEmpty()) return;
        TArray<int32>& List = Candidates.FindOrAdd(Key);
        List.AddUnique(BoneIdx);
    };

    for (int32 i = 0; i < ModelBones.Num(); ++i)
    {
        const FString Raw = NormalizeBoneName(ModelBones[i].Name);
        const FString Bare = StripShadowPrefix(Raw);
        AddCandidate(Raw, i);
        AddCandidate(Bare, i);
        AddCandidate(TEXT("shadow_") + Bare, i);
    }

    auto AlreadyUsed = [&](int32 CurrentTrack, int32 CandidateBone) -> bool
    {
        for (int32 i = 0; i < OutTrackToBone.Num(); ++i)
        {
            if (i != CurrentTrack && OutTrackToBone[i] == CandidateBone) return true;
        }
        return false;
    };

    auto FirstRoot = [&](int32 CurrentTrack) -> int32
    {
        for (int32 i = 0; i < ModelBones.Num(); ++i)
        {
            if (ModelBones[i].ParentId < 0 && !AlreadyUsed(CurrentTrack, i)) return i;
        }
        for (int32 i = 0; i < ModelBones.Num(); ++i)
        {
            if (ModelBones[i].ParentId < 0) return i;
        }
        return INDEX_NONE;
    };

    for (int32 Track = 0; Track < TrackMap.Num(); ++Track)
    {
        const FAlbionAnimTrackBone& TB = TrackMap[Track];
        const FString Norm = NormalizeBoneName(TB.Name);
        if (Norm.IsEmpty() || Norm == TEXT("locator"))
        {
            if (TB.Parent < 0)
            {
                const int32 Root = FirstRoot(Track);
                if (Root != INDEX_NONE)
                {
                    OutTrackToBone[Track] = Root;
                    ++OutMatchedCount;
                }
            }
            continue;
        }

        TArray<int32> Options;
        auto AppendOpts = [&](const FString& Key)
        {
            if (const TArray<int32>* Found = Candidates.Find(Key))
            {
                for (int32 Idx : *Found) Options.AddUnique(Idx);
            }
        };
        AppendOpts(Norm);
        const FString Bare = StripShadowPrefix(Norm);
        AppendOpts(Bare);
        AppendOpts(TEXT("shadow_") + Bare);

        if (Options.Num() == 0) continue;
        if (Options.Num() == 1)
        {
            OutTrackToBone[Track] = Options[0];
            ++OutMatchedCount;
            continue;
        }

        int32 ExpectedParent = -2;
        if (TB.Parent < 0)
        {
            ExpectedParent = -1;
        }
        else if (TB.Parent < OutTrackToBone.Num() && OutTrackToBone[TB.Parent] != INDEX_NONE)
        {
            ExpectedParent = OutTrackToBone[TB.Parent];
        }

        int32 Chosen = INDEX_NONE;
        for (int32 Opt : Options)
        {
            if (ExpectedParent != -2 && ModelBones[Opt].ParentId == ExpectedParent && !AlreadyUsed(Track, Opt))
            {
                Chosen = Opt;
                break;
            }
        }
        if (Chosen == INDEX_NONE)
        {
            for (int32 Opt : Options)
            {
                if (!AlreadyUsed(Track, Opt))
                {
                    Chosen = Opt;
                    break;
                }
            }
        }
        if (Chosen == INDEX_NONE) Chosen = Options[0];

        OutTrackToBone[Track] = Chosen;
        ++OutMatchedCount;
    }
}
