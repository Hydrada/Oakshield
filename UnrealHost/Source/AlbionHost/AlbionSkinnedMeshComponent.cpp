#include "AlbionSkinnedMeshComponent.h"

#include "DynamicMeshBuilder.h"
#include "Engine/Engine.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"
#include "PrimitiveSceneProxy.h"
#include "PrimitiveViewRelevance.h"
#include "RenderUtils.h"
#include "SceneInterface.h"
#include "StaticMeshResources.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AlbionSkinnedMeshComponent)

DECLARE_STATS_GROUP(TEXT("AlbionSkinnedMesh"), STATGROUP_AlbionSkinnedMesh, STATCAT_Advanced);
DECLARE_CYCLE_STAT(TEXT("Skinned section upload RT"), STAT_AlbionSkinnedUploadRT, STATGROUP_AlbionSkinnedMesh);

namespace
{
struct FAlbionSkinnedProxySection
{
    UMaterialInterface* Material = nullptr;
    FStaticMeshVertexBuffers VertexBuffers;
    FDynamicMeshIndexBuffer32 IndexBuffer;
    FLocalVertexFactory VertexFactory;
    int32 NumVertices = 0;
    bool bVisible = true;

    explicit FAlbionSkinnedProxySection(ERHIFeatureLevel::Type FeatureLevel)
        : VertexFactory(FeatureLevel, "FAlbionSkinnedProxySection")
    {
    }
};

class FAlbionSkinnedMeshSceneProxy final : public FPrimitiveSceneProxy
{
public:
    SIZE_T GetTypeHash() const override
    {
        static size_t UniquePointer;
        return reinterpret_cast<size_t>(&UniquePointer);
    }

    explicit FAlbionSkinnedMeshSceneProxy(UAlbionSkinnedMeshComponent* Component)
        : FPrimitiveSceneProxy(Component)
        , MaterialRelevance(Component->GetMaterialRelevance(GetScene().GetShaderPlatform()))
    {
        // FLocalVertexFactory reads per-primitive data from GPU Scene, so static draws need no uniform buffer per view.
        EnableGPUSceneSupportFlags();

        const int32 NumSections = Component->GetNumSections();
        Sections.SetNumZeroed(NumSections);
        TArray<FDynamicMeshVertex> Vertices;
        for (int32 SectionIdx = 0; SectionIdx < NumSections; ++SectionIdx)
        {
            FProcMeshSection* Src = Component->GetProcMeshSection(SectionIdx);
            if (!Src || Src->ProcIndexBuffer.Num() == 0 || Src->ProcVertexBuffer.Num() == 0) continue;

            FAlbionSkinnedProxySection* Section = new FAlbionSkinnedProxySection(GetScene().GetFeatureLevel());
            const int32 NumVerts = Src->ProcVertexBuffer.Num();
            const FAlbionSkinnedSectionPosePtr Pose = Component->LastPoses.IsValidIndex(SectionIdx) ? Component->LastPoses[SectionIdx] : nullptr;
            const bool bUsePose = Pose.IsValid() && Pose->Positions.Num() == NumVerts && Pose->Tangents.Num() == NumVerts * 2;

            Vertices.SetNumUninitialized(NumVerts);
            for (int32 v = 0; v < NumVerts; ++v)
            {
                const FProcMeshVertex& PV = Src->ProcVertexBuffer[v];
                FDynamicMeshVertex& DV = Vertices[v];
                DV.Position = bUsePose ? Pose->Positions[v] : FVector3f(PV.Position);
                DV.Color = PV.Color;
                DV.TextureCoordinate[0] = FVector2f(PV.UV0);
                DV.TextureCoordinate[1] = FVector2f(PV.UV1);
                DV.TextureCoordinate[2] = FVector2f(PV.UV2);
                DV.TextureCoordinate[3] = FVector2f(PV.UV3);
                if (bUsePose)
                {
                    DV.TangentX = Pose->Tangents[v * 2];
                    DV.TangentZ = Pose->Tangents[v * 2 + 1];
                }
                else
                {
                    DV.TangentX = FVector3f(PV.Tangent.TangentX);
                    DV.TangentZ = FVector3f(PV.Normal);
                    DV.TangentZ.Vector.W = PV.Tangent.bFlipTangentY ? -127 : 127;
                }
            }

            Section->IndexBuffer.Indices = Src->ProcIndexBuffer;
            Section->VertexBuffers.InitFromDynamicVertex(&Section->VertexFactory, Vertices, 4);
            Section->NumVertices = NumVerts;
            Section->bVisible = Src->bSectionVisible;

            BeginInitResource(&Section->VertexBuffers.PositionVertexBuffer);
            BeginInitResource(&Section->VertexBuffers.StaticMeshVertexBuffer);
            BeginInitResource(&Section->VertexBuffers.ColorVertexBuffer);
            BeginInitResource(&Section->IndexBuffer);
            BeginInitResource(&Section->VertexFactory);

            Section->Material = Component->GetMaterial(SectionIdx);
            if (!Section->Material)
            {
                Section->Material = UMaterial::GetDefaultMaterial(MD_Surface);
            }
            Sections[SectionIdx] = Section;
        }
    }

    virtual ~FAlbionSkinnedMeshSceneProxy() override
    {
        for (FAlbionSkinnedProxySection* Section : Sections)
        {
            if (!Section) continue;
            Section->VertexBuffers.PositionVertexBuffer.ReleaseResource();
            Section->VertexBuffers.StaticMeshVertexBuffer.ReleaseResource();
            Section->VertexBuffers.ColorVertexBuffer.ReleaseResource();
            Section->IndexBuffer.ReleaseResource();
            Section->VertexFactory.ReleaseResource();
            delete Section;
        }
    }

    void UpdateSection_RenderThread(FRHICommandListBase& RHICmdList, int32 SectionIdx, const FAlbionSkinnedSectionPose& Pose)
    {
        SCOPE_CYCLE_COUNTER(STAT_AlbionSkinnedUploadRT);
        if (!Sections.IsValidIndex(SectionIdx) || !Sections[SectionIdx]) return;
        FAlbionSkinnedProxySection& Section = *Sections[SectionIdx];
        const int32 N = Section.NumVertices;
        if (Pose.Positions.Num() != N || Pose.Tangents.Num() != N * 2) return;

        FPositionVertexBuffer& PB = Section.VertexBuffers.PositionVertexBuffer;
        if (PB.VertexBufferRHI.IsValid() && PB.GetStride() == sizeof(FVector3f))
        {
            const uint32 Size = static_cast<uint32>(N) * sizeof(FVector3f);
            void* Dst = RHICmdList.LockBuffer(PB.VertexBufferRHI, 0, Size, RLM_WriteOnly);
            FMemory::Memcpy(Dst, Pose.Positions.GetData(), Size);
            RHICmdList.UnlockBuffer(PB.VertexBufferRHI);
        }

        FStaticMeshVertexBuffer& SB = Section.VertexBuffers.StaticMeshVertexBuffer;
        const uint32 TanSize = static_cast<uint32>(N) * 2u * sizeof(FPackedNormal);
        if (!SB.GetUseHighPrecisionTangentBasis() && SB.GetTangentSize() == TanSize && SB.TangentsVertexBuffer.VertexBufferRHI.IsValid())
        {
            void* Dst = RHICmdList.LockBuffer(SB.TangentsVertexBuffer.VertexBufferRHI, 0, TanSize, RLM_WriteOnly);
            FMemory::Memcpy(Dst, Pose.Tangents.GetData(), TanSize);
            RHICmdList.UnlockBuffer(SB.TangentsVertexBuffer.VertexBufferRHI);
        }
    }

    virtual void DrawStaticElements(FStaticPrimitiveDrawInterface* PDI) override
    {
        for (int32 SectionIdx = 0; SectionIdx < Sections.Num(); ++SectionIdx)
        {
            const FAlbionSkinnedProxySection* Section = Sections[SectionIdx];
            if (!Section || !Section->bVisible) continue;

            FMeshBatch Mesh;
            Mesh.VertexFactory = &Section->VertexFactory;
            Mesh.MaterialRenderProxy = Section->Material->GetRenderProxy();
            Mesh.ReverseCulling = IsLocalToWorldDeterminantNegative();
            Mesh.Type = PT_TriangleList;
            Mesh.DepthPriorityGroup = SDPG_World;
            Mesh.LODIndex = 0;
            Mesh.SegmentIndex = static_cast<uint8>(FMath::Min(SectionIdx, 255));
            Mesh.CastShadow = true;
            Mesh.bCanApplyViewModeOverrides = false;

            FMeshBatchElement& Element = Mesh.Elements[0];
            Element.IndexBuffer = &Section->IndexBuffer;
            Element.FirstIndex = 0;
            Element.NumPrimitives = Section->IndexBuffer.Indices.Num() / 3;
            Element.MinVertexIndex = 0;
            Element.MaxVertexIndex = Section->NumVertices - 1;
            PDI->DrawMesh(Mesh, FLT_MAX);
        }
    }

    virtual FPrimitiveViewRelevance GetViewRelevance(const FSceneView* View) const override
    {
        FPrimitiveViewRelevance Result;
        Result.bDrawRelevance = IsShown(View);
        Result.bShadowRelevance = IsShadowCast(View);
        Result.bStaticRelevance = true;
        Result.bDynamicRelevance = false;
        Result.bRenderInMainPass = ShouldRenderInMainPass();
        Result.bUsesLightingChannels = GetLightingChannelMask() != GetDefaultLightingChannelMask();
        Result.bRenderCustomDepth = ShouldRenderCustomDepth();
        Result.bTranslucentSelfShadow = bCastVolumetricTranslucentShadow;
        MaterialRelevance.SetPrimitiveViewRelevance(Result);
        Result.bVelocityRelevance = DrawsVelocity() && Result.bOpaque && Result.bRenderInMainPass;
        return Result;
    }

    virtual bool CanBeOccluded() const override { return !MaterialRelevance.bDisableDepthTest; }
    virtual uint32 GetMemoryFootprint() const override { return sizeof(*this) + GetAllocatedSize(); }

private:
    TArray<FAlbionSkinnedProxySection*> Sections;
    FMaterialRelevance MaterialRelevance;
};
} // namespace

void UAlbionSkinnedMeshComponent::UpdateSkinnedSection(int32 SectionIndex, const FAlbionSkinnedSectionPosePtr& Pose)
{
    if (SectionIndex < 0 || !Pose.IsValid()) return;
    if (LastPoses.Num() <= SectionIndex) LastPoses.SetNum(SectionIndex + 1);
    LastPoses[SectionIndex] = Pose;

    if (SceneProxy && !IsRenderStateDirty())
    {
        FAlbionSkinnedMeshSceneProxy* Proxy = static_cast<FAlbionSkinnedMeshSceneProxy*>(SceneProxy);
        ENQUEUE_RENDER_COMMAND(AlbionSkinnedSectionUpdate)(
            [Proxy, SectionIndex, Pose](FRHICommandListImmediate& RHICmdList)
            {
                Proxy->UpdateSection_RenderThread(RHICmdList, SectionIndex, *Pose);
            });
    }
}

FPrimitiveSceneProxy* UAlbionSkinnedMeshComponent::CreateSceneProxy()
{
    return GetNumSections() > 0 ? new FAlbionSkinnedMeshSceneProxy(this) : nullptr;
}

FBoxSphereBounds UAlbionSkinnedMeshComponent::CalcBounds(const FTransform& LocalToWorld) const
{
    const FBoxSphereBounds Local = Super::CalcBounds(FTransform::Identity);
    if (!bPoseSafeBounds)
    {
        return Local.TransformBy(LocalToWorld);
    }
    // Skinned updates no longer refresh the bounds, so cover any pose reachable by rotating the bind pose about
    // the entity origin (a standing rig can lie down, swing a weapon or reach overhead), plus a margin.
    const FBox Box = Local.GetBox();
    const double R = FMath::Max(Box.Min.GetAbsMax(), Box.Max.GetAbsMax()) + 75.0;
    return FBoxSphereBounds(FBox(FVector(-R), FVector(R))).TransformBy(LocalToWorld);
}
