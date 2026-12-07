#pragma once

#include "CoreMinimal.h"
#include "AlbionAssetDecoders.h"

class FAlbionBnkFileSystem;

/**
 * Fable II Animation Bank Format Documentation
 * ============================================
 * Fable II stores its animation library in two files inside the mounted .bnk archives:
 *
 * 1. Table of Contents: `data/fable2_anims.animation_toc` (big-endian)
 *    - Magic: "AnimBank" (8 ASCII bytes)
 *    - Major (u32 = 1), Minor (u32 = 5)
 *    - RecordCount (u32), SpecialCount (u32), StringCount (u32)
 *    - StringTable: StringCount null-terminated UTF-8 strings
 *    - ClipRecords[RecordCount]:
 *        - Key0 (u32): clip identifier / hash
 *        - Key1 (u32): skeleton track-map identifier
 *        - DataOffset (u32): byte offset into `fable2_anims.animation_data`
 *        - TocFrameCount (u32): frame count
 *        - Fps (f32): playback sample rate (typically 30.0)
 *        - EventCount (u32)
 *        - Events[EventCount]: Time (f32), NameStrIdx (u32), ParamStrIdx (u32)
 *    - TrackMaps[SpecialCount]:
 *        - Header[8] (8x u32); Header[6] is the TrackMapKey matched against Clip.Key1
 *        - ArgCount (u32): number of skeleton tracks
 *        - Bones[ArgCount]: NameStrIdx (u32), ParentIdx (u32, 0xFFFFFFFF = root)
 *
 * 2. Packed Clip Data: `data/fable2_anims.animation_data` (big-endian)
 *    - File header starts with Magic 0xCEA5EBED (u32), Version 7 (u32).
 *    - Each clip span at Clip.DataOffset starts with a 24-byte ClipHeader:
 *        - +0x00: Magic (u32 = 0xCEA5EBED)
 *        - +0x04: Version (u32 = 7)
 *        - +0x08: Reserved (u32)
 *        - +0x0C: TrackCount / BoneCount (u32)
 *        - +0x10: FrameCount (u32)
 *        - +0x14: BoneIndexBits (u32)
 *    - Followed by BoneOffsets[BoneCount] (u32 bit offsets into the packed body).
 *    - PackedBody starts at offset 24 + BoneCount * 4. Bits are read LSB-first from
 *      big-endian 32-bit words.
 *    - Each bone begins with: 8-bit header, 2-bit extra channel count (countSel),
 *      then 7 transform channels: [Qx, Qy, Qz, Qw, Tx, Ty, Tz] (guest RH Z-up meters).
 *      Channels 0..3 use 16-bit unit quantization [-1, +1]; channels 4..6 use 24-bit
 *      world quantization [-256, +256].
 *    - Each channel starts with a 2-bit mode:
 *        - 0: constant 0.0
 *        - 1: constant 1.0
 *        - 2: constant quantized value (16-bit or 24-bit)
 *        - 3: piecewise cubic Bezier curve segments with a 32-frame page table
 *             (firstValue, 12-bit scale * 1e-5, 4-bit indexBits, 5-bit valueBits,
 *             segmentCount, initialValueInt, pageTable, segments[17 + valueBits]).
 */

struct FAlbionAnimEvent
{
    float Time = 0.0f;
    FString Name;
    FString Param;
};

struct FAlbionAnimTrackBone
{
    FString Name;
    int32 Parent = -1;
};

struct FAlbionAnimClip
{
    uint32 Key0 = 0;
    uint32 Key1 = 0;
    uint32 DataOffset = 0;
    uint32 DataSizeBytes = 0;
    uint32 TocFrameCount = 0;
    float Fps = 30.0f;
    FString Name;
    int32 TrackMapIndex = INDEX_NONE;
    TArray<FAlbionAnimEvent> Events;

    float GetDurationSeconds() const
    {
        if (Fps <= 0.0f || TocFrameCount == 0) return 0.0f;
        return static_cast<float>(FMath::Max<uint32>(TocFrameCount - 1u, 1u)) / Fps;
    }
};

struct FAlbionAnimTrackMap
{
    uint32 Key1 = 0;
    TArray<FAlbionAnimTrackBone> Bones;
};

struct FAlbionDecodedAnimClip
{
    uint32 Key0 = 0;
    uint32 Key1 = 0;
    FString Name;
    int32 BoneCount = 0;
    int32 FrameCount = 0;
    float Fps = 30.0f;
    float DurationSeconds = 0.0f;
    // Per-frame, per-bone in Fable II Guest RH Z-up meters:
    // Quats[Frame * BoneCount + Bone] = FQuat4f(qx, qy, qz, qw)
    // Trans[Frame * BoneCount + Bone] = FVector3f(tx, ty, tz)
    TArray<FQuat4f> Quats;
    TArray<FVector3f> Trans;
};

class FAlbionAnimBank
{
public:
    static constexpr uint32 ExpectedDataMagic = 0xCEA5EBEDu;
    static constexpr uint32 ExpectedDataVersion = 7u;
    static constexpr int32 MaxDecodedFrames = 4096;

    bool LoadFromFileSystem(const FAlbionBnkFileSystem& Fs, FString& OutError);
    void Reset();

    bool IsLoaded() const { return bLoaded; }
    const TArray<FAlbionAnimClip>& GetClips() const { return Clips; }
    const TArray<FAlbionAnimTrackMap>& GetTrackMaps() const { return TrackMaps; }
    const FAlbionAnimTrackMap* GetTrackMapForClip(const FAlbionAnimClip& Clip) const;

    bool DecodeClipAllFrames(const FAlbionAnimClip& Clip, FAlbionDecodedAnimClip& OutDecoded, FString& OutError) const;

    static FString NormalizeBoneName(const FString& Name);
    static FString StripShadowPrefix(const FString& NormalizedName);
    static void MapTracksToModel(
        const TArray<FAlbionAnimTrackBone>& TrackMap,
        const TArray<FAlbionBone>& ModelBones,
        TArray<int32>& OutTrackToBone,
        int32& OutMatchedCount);

private:
    bool ParseToc(const TArray<uint8>& Bytes, FString& OutError);

    bool bLoaded = false;
    TArray<uint8> DataBlob;
    TArray<FAlbionAnimClip> Clips;
    TArray<FAlbionAnimTrackMap> TrackMaps;
    TMap<uint32, int32> TrackMapByKey1;
};
