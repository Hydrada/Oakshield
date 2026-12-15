#pragma once

#include "CoreMinimal.h"
#include "ProceduralMeshComponent.h"

struct FAlbionHeightfield
{
    int32 Width = 0;
    int32 Height = 0;
    float OriginX = 0.0f;  // Guest meters
    float OriginY = 0.0f;  // Guest meters
    float Spacing = 0.5f;  // Guest meters
    float MinHeight = 0.0f;
    float MaxHeight = 0.0f;
    TArray<float> Values;  // Width * Height, meters

    float SampleHeightMeters(float GX, float GY) const
    {
        if (Width < 2 || Height < 2 || Values.Num() < Width * Height) return 0.0f;
        const float FX = FMath::Clamp((GX - OriginX) / Spacing, 0.0f, static_cast<float>(Width - 1));
        const float FY = FMath::Clamp((GY - OriginY) / Spacing, 0.0f, static_cast<float>(Height - 1));
        const int32 X0 = FMath::Clamp(FMath::FloorToInt(FX), 0, Width - 1);
        const int32 Y0 = FMath::Clamp(FMath::FloorToInt(FY), 0, Height - 1);
        const int32 X1 = FMath::Min(X0 + 1, Width - 1);
        const int32 Y1 = FMath::Min(Y0 + 1, Height - 1);
        const float TX = FX - X0;
        const float TY = FY - Y0;
        const float H00 = Values[Y0 * Width + X0];
        const float H10 = Values[Y0 * Width + X1];
        const float H01 = Values[Y1 * Width + X0];
        const float H11 = Values[Y1 * Width + X1];
        return FMath::Lerp(FMath::Lerp(H00, H10, TX), FMath::Lerp(H01, H11, TX), TY);
    }
};

struct FAlbionEhfLodMaterial
{
    FString BaseDiffuse;
    FString BaseNormal;
    FString DetailDiffuse;
    FString DetailNormal;
    float BaseTileScale = 0.125f;
    float DetailTileScale = 0.125f;
    float DetailIntensity = 1.0f;
    uint32 MaterialFlags = 0;
};

struct FAlbionEhfPaintResource
{
    int32 Width = 0;
    int32 Height = 0;
    uint32 PixelFormat = 0;
    TArray<uint8> Data; // Decoded R8 [0..255] for pf99
};

struct FAlbionEhfChunkLayer
{
    uint32 MaterialIndex = 0;
    uint32 NameIndex = 0;
    float TileU = 0.0f;
    float TileV = 0.0f;
    uint8 TextureIndex[4] = {};
    uint8 Blend[4] = {};
};

struct FAlbionEhfChunk
{
    float Origin[3] = {};
    float Extent[3] = {};
    TArray<FAlbionEhfChunkLayer> Layers;
};

struct FAlbionEhfSplatData
{
    int32 ChunkWidth = 0;
    int32 ChunkHeight = 0;
    float WorldOriginX = 0.0f;
    float WorldOriginY = 0.0f;
    float WorldExtentX = 0.0f;
    float WorldExtentY = 0.0f;
    float CliffOffset = 0.0f;
    float CliffScale = 0.0f;
    TArray<FAlbionEhfLodMaterial> Lods;
    TArray<FAlbionEhfPaintResource> PaintResources;
    TArray<FAlbionEhfChunk> Chunks;
    int32 WeightWidth = 0;
    int32 WeightHeight = 0;
    int32 PlaneCount = 0;
    TArray<uint8> PlaneWeights; // PlaneCount * WeightWidth * WeightHeight, quantized [0..255]
};

struct FAlbionChunkSplatBake
{
    int32 MaterialIndices[4] = { 0, 0, 0, 0 };
    bool bIsDetailLayer[4] = { false, false, false, false };
    int32 ActiveLayers = 0;
    int32 TextureSize = 0;
    TArray<uint8> BgraWeightPixels; // BGRA8: B=L2, G=L1, R=L0, A=L3 (for PF_B8G8R8A8 -> RGBA shader sample!)
};

struct FAlbionWaterTile
{
    float CentreX = 0.0f;
    float CentreY = 0.0f; // Guest Y (Godot Z)
    float ExtentX = 0.0f;
    float ExtentY = 0.0f;
    int32 CellsX = 0;
    int32 CellsY = 0;
    TArray<uint8> Mask; // CellsX * CellsY, nonzero = water
};

struct FAlbionWaterBody
{
    float BaseHeight = 0.0f;
    FLinearColor SurfaceColor = FLinearColor(0.18f, 0.34f, 0.40f, 1.0f);
    FLinearColor DeepColor = FLinearColor(0.05f, 0.14f, 0.18f, 1.0f);
    float NormalScale0 = 0.09f;
    float NormalScale1 = 0.14f;
    float NormalStrength = 0.45f;
    FString NormalMapPath;
    FString SecondaryMapPath;
    TArray<FAlbionWaterTile> Tiles;
};

struct FAlbionWaterScene
{
    uint32 Version = 0;
    TArray<FAlbionWaterBody> Bodies;
};

struct FAlbionBone
{
    FString Name;
    int32 ParentId = -1;
    FTransform LocalRestUnreal = FTransform::Identity; // Unreal LH Z-up cm
    float LocalRestLengthMeters = 0.0f;
};

struct FAlbionMeshSection
{
    FString HideRegion;
    FString MaterialName;
    FString DiffuseTexturePath;
    FString NormalTexturePath;
    FString SpecularTexturePath;
    FString EmissiveTexturePath;
    float EmissiveScale = 0.0f;
    uint32 ShaderType = 0;
    bool bIsSkinned = false;
    bool bHasCloth = false;
    TArray<FVector> Vertices;       // Unreal LH Z-up cm (bind pose)
    TArray<int32> Triangles;        // Unreal LH front-face winding (Cross(E1,E2) = -Normal)
    TArray<FVector> Normals;        // Unreal LH Z-up (bind pose)
    TArray<FProcMeshTangent> Tangents;
    TArray<FVector2D> UVs;
    TArray<FColor> VertexColors;
    TArray<FIntVector4> BoneIndices;
    TArray<FVector4f> BoneWeights;
    TArray<float> ClothFreedom;     // Per-vertex [0..1] cloth sway weight (0=pinned top, 1=free hem)
};

struct FAlbionTerrainLightmap
{
    uint64 Key = 0;
    uint32 SamplesX = 0;
    uint32 SamplesY = 0;
    TArray<uint8> Blob; // Raw .tex blob decoded via FAlbionTexDecoder
};

struct FAlbionLightmapContainer
{
    uint32 Version = 0;
    uint32 BuiltChangelist = 0;
    TMap<uint64, FAlbionTerrainLightmap> TerrainLightmaps;
};

struct FAlbionDecodedModel
{
    FString VirtualPath;
    TArray<FAlbionBone> Bones;
    TArray<FTransform> GlobalRestUnreal;
    TArray<FTransform> InvBindUnreal;
    TArray<FAlbionMeshSection> Sections;
    bool bHasSkinnedSections = false;
    bool bIsStub = false;
    // The guest's render class from the .mdl header (byte 77 == 2: TreeMesh with _LOD1/_shadow models).
    bool bIsTreeMesh = false;
};

struct FAlbionLevelPropInstance
{
    FVector PositionUnreal = FVector::ZeroVector;
    FQuat RotationUnreal = FQuat::Identity;
    FVector Scale = FVector::OneVector;
    // Sun shadow casting stated per placement: bit 0 near cascade, bit 1 far cascade (sub_82AA3C78).
    uint8 CastBits = 3;
    // Stated distances (guest metres): [13] draw D, [16] shadow S, [17] tree LOD L (type-2 placements only).
    float DrawDistance = 0.0f;
    float ShadowDistance = 0.0f;
    float LodDistance = 0.0f;
    float NearDrawDistance = 0.0f; // [18]: not drawn while the camera is closer than this (guest near fade)
};

struct FAlbionLevelPropBlock
{
    FString ModelPath;
    // A TreeMesh's cast-only shadow model and distance LOD model (type-2 block header paths 1 and 2).
    FString ShadowModelPath;
    FString LodModelPath;
    bool bIsFoliage = false;
    // Type-21 foliage block: stated hard cull distance D (guest metres) and fade fraction (sub_82B202C0).
    float FoliageDrawDistance = 0.0f;
    float FoliageFadeFraction = 0.0f;
    TArray<FAlbionLevelPropInstance> Instances;
};

struct FAlbionDecodedLevelFile
{
    uint32 Version = 0;
    uint32 EntryCount = 0;
    uint32 StoppedAtType = 0;
    TArray<FString> HeightfieldPaths;
    TMap<FString, uint64> HeightfieldLightmapKeys;
    TArray<FString> WaterPaths;
    TArray<FString> MistPaths;
    TArray<FAlbionLevelPropBlock> PropBlocks;
    int32 FoliageV11Instances = 0;
};

struct FAlbionScenarioManifest
{
    TArray<FString> GhfPaths;
    TArray<FString> EngineLevelPaths;
    TArray<FString> GdbPaths;
    TArray<FString> SavePaths;
};

class FAlbionAssetDecoders
{
public:
    static bool ParseScenarioManifest(const TArray<uint8>& RawBytes, FAlbionScenarioManifest& OutManifest);
    static FString GetPathStem(const FString& Path);

    static bool DecodeGhfHeightfield(const TArray<uint8>& RawBytes, FAlbionHeightfield& OutField, FString& OutError);
    static bool DecodeEhfHeightfield(const TArray<uint8>& RawBytes, FAlbionHeightfield& OutField, FString& OutError);
    static bool ExtractEhfBaseDiffuse(const TArray<uint8>& RawBytes, FString& OutDiffusePath, float& OutTileScale);
    static bool DecodeEhfSplatData(const TArray<uint8>& RawBytes, FAlbionEhfSplatData& OutSplat, FString& OutError);
    static bool BakeChunkSplatWeights(
        const FAlbionEhfSplatData& Splat,
        const FAlbionHeightfield& Field,
        int32 StartX, int32 EndX,
        int32 StartY, int32 EndY,
        FAlbionChunkSplatBake& OutBake);

    static void BuildTerrainChunkMesh(
        const FAlbionHeightfield& Field,
        int32 StartX, int32 EndX,
        int32 StartY, int32 EndY,
        FAlbionMeshSection& OutSection,
        float UvTileWorldMeters = 0.0f,
        bool bChunkLocalUv0 = false);

    static bool DecodeWaterFile(const TArray<uint8>& RawBytes, FAlbionWaterScene& OutScene, FString& OutError);
    static bool BuildWaterBodyMeshAndMask(
        const FAlbionWaterBody& Body,
        const TArray<FAlbionHeightfield>& GroundFields,
        FAlbionMeshSection& OutSection,
        int32& OutMaskWidth,
        int32& OutMaskHeight,
        TArray<uint8>& OutMaskBgra);

    static bool DecodeMdlModel(
        const TArray<uint8>& Data,
        const FString& VirtualPath,
        FAlbionDecodedModel& OutModel,
        FString& OutError);

    static bool DecodeEngineLevelFile(
        const TArray<uint8>& Data,
        FAlbionDecodedLevelFile& OutLevel,
        FString& OutError);

    static bool DecodeLmpFile(
        const TArray<uint8>& RawBytes,
        FAlbionLightmapContainer& OutContainer,
        FString& OutError);

    static void ComputeSectionTangents(FAlbionMeshSection& Section);

    static void UntileXbox360(
        const uint8* Tiled, int32 TiledLen,
        int32 WidthBlocks, int32 HeightBlocks, int32 BlockBytes,
        TArray<uint8>& OutLinear);

    static float HalfToFloat(uint16 H);
};
