#pragma once

#include "CoreMinimal.h"

class FAlbionBnkFileSystem;

struct FAlbionExportOptions
{
    FString OutputDirectory;
    FString FilterSubstring;       // Optional; supports comma-separated substrings
    int32 ModelLimit = 0;          // 0 = unlimited
    int32 AnimLimitPerRig = 0;     // 0 = unlimited (defaults to 5 when ModelLimit > 0 unless set)
    bool bExportAllTextures = false; // If true, also export unreferenced .tex files in the banks
};

struct FAlbionExportSummary
{
    int32 ModelsExported = 0;
    int32 StaticMeshesExported = 0;
    int32 SkinnedMeshesExported = 0;
    int32 ModelsFailed = 0;
    int32 AnimationsExported = 0;
    int32 AnimationsFailed = 0;
    int32 TexturesExported = 0;
    int32 TexturesFailed = 0;
    TMap<FString, int32> FailureReasonCounts;
};

class FAlbionAssetExporter
{
public:
    static bool ExportAll(
        const FAlbionBnkFileSystem& Fs,
        const FAlbionExportOptions& Options,
        FAlbionExportSummary& OutSummary);
};
