#pragma once

#include "CoreMinimal.h"
#include "ProceduralMeshComponent.h"
#include "PackedNormal.h"
#include "AlbionSkinnedMeshComponent.generated.h"

/** One CPU-skinned pose of a mesh section: positions plus packed tangent frames (TangentX, TangentZ per vertex). */
struct FAlbionSkinnedSectionPose
{
    TArray<FVector3f> Positions;
    TArray<FPackedNormal> Tangents; // 2 per vertex: TangentX, TangentZ (W holds the binormal sign)
};

using FAlbionSkinnedSectionPosePtr = TSharedPtr<const FAlbionSkinnedSectionPose, ESPMode::ThreadSafe>;

/**
 * Procedural mesh for guest entities whose vertices are skinned on the CPU.
 *
 * The stock procedural mesh proxy is dynamic-relevance: every frame it rebuilds a mesh batch and a primitive
 * uniform buffer per section, per view and per shadow cascade, and each vertex update re-uploads every vertex
 * stream. This component draws through cached static mesh draw commands (GPU Scene) and an update replaces only
 * the position and tangent streams in place, so the cached commands stay valid.
 *
 * Use UpdateSkinnedSection for vertex updates. Never call UpdateMeshSection or SetMeshSectionVisible on it:
 * the base class casts the scene proxy to its own proxy type.
 */
UCLASS()
class UAlbionSkinnedMeshComponent : public UProceduralMeshComponent
{
    GENERATED_BODY()

public:
    /** Replaces the positions and tangent frames of one section. The pose must match the section's vertex count. */
    void UpdateSkinnedSection(int32 SectionIndex, const FAlbionSkinnedSectionPosePtr& Pose);

    /** Forgets cached poses. Call after the sections are rebuilt. */
    void ResetSkinnedPoses() { LastPoses.Reset(); }

    /** Bounds cover any pose that stays within the bind-pose radius (plus a margin) around the origin. */
    void SetUsePoseSafeBounds(bool bEnable) { bPoseSafeBounds = bEnable; }

    virtual FPrimitiveSceneProxy* CreateSceneProxy() override;
    virtual FBoxSphereBounds CalcBounds(const FTransform& LocalToWorld) const override;

    /** Last pose per section, reapplied when the scene proxy is recreated. */
    TArray<FAlbionSkinnedSectionPosePtr> LastPoses;

private:
    bool bPoseSafeBounds = true;
};
