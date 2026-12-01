#include "Voxel/Geometry/VoxelSectionMesher.h"
#include "Voxel/Geometry/VoxelFaceVisibility.h"
#include "Voxel/Geometry/VoxelFaceMerger.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"

namespace
{
    thread_local bool CountSectionMesh = false;
    thread_local bool SectionCapacityValid = true;

}

bool FVoxelSectionMesher::IsKnownEmpty(const FVoxelSectionSnapshot& InSnapshot,
	const FVoxelRegistrySnapshot& InRegistry)
{
	if (InSnapshot.Blocks.Num() != InSnapshot.GridSide * InSnapshot.GridSide * InSnapshot.GridSide) return false;
	auto IsOpaqueCube = [&InRegistry](const uint32 Packed)
	{
		const FVoxelBlockState State = FVoxelBlockState::Unpack(Packed);
		const FVoxelRuntimeDefinition* Definition = InRegistry.Find(State.TypeId);
		return !State.IsAir() && Definition && Definition->Shape == EVoxelShapeKind::FullCube && Definition->bOccludes;
	};
	if (FVoxelBlockState::Unpack(InSnapshot.Blocks[0]).IsAir())
	{
		for (const uint32 Packed : InSnapshot.Blocks)
		{
			if (!FVoxelBlockState::Unpack(Packed).IsAir()) return false;
		}
		return true;
	}
	for (const uint32 Packed : InSnapshot.Blocks)
	{
		if (!IsOpaqueCube(Packed)) return false;
	}
	for (int32 Face = 0; Face < 6; ++Face)
	{
		if (!InSnapshot.Known[Face] || InSnapshot.Halo[Face].Num() != InSnapshot.GridSide * InSnapshot.GridSide) return false;
		for (const uint32 Packed : InSnapshot.Halo[Face])
		{
			if (!IsOpaqueCube(Packed)) return false;
		}
	}

	return true;
}

uint64 FVoxelMeshBuffers::Bytes()const
{return uint64(Vertices.Num())*sizeof(FVector)+Normals.Bytes()+uint64(Triangles.Num())*4+
    UV0.Bytes()+UV1.Bytes()+UV2.Bytes()+Colors.Bytes()+Tangents.Bytes();}
bool FVoxelMeshBuffers::CompactAttributes(const uint64 InWorkingBytes, const TAtomic<bool>* InCancel)
{
    return Normals.Compact(InWorkingBytes, InCancel) && UV0.Compact(InWorkingBytes, InCancel) &&
        UV1.Compact(InWorkingBytes, InCancel) && UV2.Compact(InWorkingBytes, InCancel) &&
        Colors.Compact(InWorkingBytes, InCancel) && Tangents.Compact(InWorkingBytes, InCancel);
}

bool FVoxelSectionMeshResult::CompactAttributes(const uint64 InWorkingBytes, const TAtomic<bool>* InCancel)
{
    check(bValidated);
    bool bComplete = true;
    for (auto& Batch : Batches)
    {
        if (!Batch.Mesh.CompactAttributes(InWorkingBytes, InCancel)) { bComplete = false; break; }
    }
    MeshDataBytes = 0;
    for (const auto& Batch : Batches) MeshDataBytes += Batch.Mesh.Bytes();
    return bComplete;
}

bool FVoxelSectionMeshResult::TryCompactAttributes(const TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
    const FVoxelGenerationConsumerKey& InConsumer, FString& OutError, const TAtomic<bool>* InCancel)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_MeshAttributeStorage);
    OutError.Reset();
    if (!bValidated || !ResourceLease || !ResourceLease->IsOwnedBy(InResources.Get()))
    {
        OutError = TEXT("Invalid mesh attribute storage owner or validation");
        return false;
    }
    if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
    uint64 ScratchBytes = 0;
    for (const auto& Batch : Batches)
    {
        const int32 Count = Batch.Mesh.Vertices.Num();
        if (Count < 64) continue;
        ScratchBytes = FMath::Max(ScratchBytes, VoxelBoundedAllocation::ArrayBytes<uint8>(Count) +
            VoxelBoundedAllocation::ArrayBytes<FProcMeshTangent>(FMath::Min(256, Count)));
    }
    if (!ScratchBytes) return true;
    FVoxelGenerationRequiredSourceScope OutputSource(&InResources.Get(), ResourceLease.Get());
    FVoxelGenerationRequiredCapacity Required;
    if (!FVoxelGenerationRequiredSourceScope::Collect(InResources.Get(), nullptr, Required, OutError)) return false;
    TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ScratchLease;
    const auto Admission = InResources->TryAcquire(InConsumer, EVoxelTerrainResourcePool::Working, ScratchBytes,
        ScratchLease, 0, Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
    if (Admission == EVoxelTerrainResourceAdmission::CapacityBlocked) return true;
    if (Admission != EVoxelTerrainResourceAdmission::Granted)
    {
        OutError = TEXT("Invalid mesh attribute storage scratch admission");
        return false;
    }
    const uint64 Before = AllocatedBytes();
    if (!CompactAttributes(ScratchLease->Bytes(), InCancel)) { OutError = TEXT("Canceled"); return false; }
    const uint64 After = AllocatedBytes();
    check(After <= Before);
#if !UE_BUILD_SHIPPING
    if (Before - After >= 1024 * 1024)
        UE_LOG(LogTemp, Display, TEXT("Voxel mesh attribute storage: vertices=%llu before=%llu after=%llu scratch=%llu"),
            VertexCount, Before, After, ScratchBytes);
#endif
    return true;
}

bool FVoxelMeshBuffers::Validate()const
{
    int32 N=Vertices.Num();if(N!=Normals.Num()||N!=UV0.Num()||N!=UV1.Num()||N!=UV2.Num()||N!=Colors.Num()||N!=Tangents.Num()||Triangles.Num()%3)return false;
    for(int32 I:Triangles)if(I<0||I>=N)return false;
    for(int32 I=0;I<N;++I)if(Vertices[I].ContainsNaN()||Normals[I].ContainsNaN()||!FMath::IsFinite(UV0[I].X)||!FMath::IsFinite(UV0[I].Y)||
        !FMath::IsFinite(UV1[I].X)||!FMath::IsFinite(UV1[I].Y)||!FMath::IsFinite(UV2[I].X)||!FMath::IsFinite(UV2[I].Y))return false;
    return true;
}
uint64 FVoxelMeshBuffers::AllocatedBytes() const
{
    return Vertices.GetAllocatedSize() + Normals.GetAllocatedSize() + Triangles.GetAllocatedSize() +
        UV0.GetAllocatedSize() + UV1.GetAllocatedSize() + UV2.GetAllocatedSize() +
        Colors.GetAllocatedSize() + Tangents.GetAllocatedSize();
}
uint64 FVoxelMeshBuffers::PlannedBytes() const
{
    using namespace VoxelBoundedAllocation;
    return 2 * ArrayBytes<FVector>(PlannedVertices) + 3 * ArrayBytes<FVector2D>(PlannedVertices) +
        ArrayBytes<FLinearColor>(PlannedVertices) + ArrayBytes<FProcMeshTangent>(PlannedVertices) +
        ArrayBytes<int32>(PlannedIndices);
}
void FVoxelMeshBuffers::ReservePlan(const FVoxelMeshBuffers& InPlan)
{
    PlannedVertices = InPlan.PlannedVertices;
    PlannedIndices = InPlan.PlannedIndices;
    Vertices.Reserve(PlannedVertices); Normals.Reserve(PlannedVertices);
    UV0.Reserve(PlannedVertices); UV1.Reserve(PlannedVertices); UV2.Reserve(PlannedVertices);
    Colors.Reserve(PlannedVertices); Tangents.Reserve(PlannedVertices); Triangles.Reserve(PlannedIndices);
}
uint64 FVoxelSectionMeshResult::Bytes()const{if(bValidated)return MeshDataBytes;uint64 N=0;for(const auto&B:Batches)N+=B.Mesh.Bytes();return N;}
uint64 FVoxelSectionMeshResult::AllocatedBytes() const
{
    uint64 Bytes = Batches.GetAllocatedSize() + WorldModelInstances.GetAllocatedSize();
    for (const auto& Batch : Batches) Bytes += Batch.Mesh.AllocatedBytes();
    return Bytes;
}
uint64 FVoxelSectionMeshResult::PlannedBytes() const
{
    uint64 Bytes = VoxelBoundedAllocation::ArrayBytes<FVoxelRenderBatch>(Batches.Num()) +
        VoxelBoundedAllocation::ArrayBytes<FVoxelWorldModelInstance>(WorldModelInstances.Num());
    for (const auto& Batch : Batches) Bytes += Batch.Mesh.PlannedBytes();
    return Bytes;
}
bool FVoxelSectionMeshResult::ValidateAndCache()
{
	LocalBounds = FBox(ForceInit);
	bValidated = false;
	VertexCount = TriangleCount = MeshDataBytes = 0;
	for (const auto& Batch : Batches)
	{
		if (!Batch.Mesh.Validate()) return false;
		VertexCount += Batch.Mesh.Vertices.Num();
		TriangleCount += Batch.Mesh.Triangles.Num() / 3;
		MeshDataBytes += Batch.Mesh.Bytes();
		for (const auto& Vertex : Batch.Mesh.Vertices) LocalBounds += Vertex;
	}
	bValidated = true;
	return true;
}
namespace
{
struct FFaceKey
{
    bool Visible=false;FVoxelRuntimeFaceRef Texture;EVoxelRenderGroup Group=EVoxelRenderGroup::Opaque;
    bool operator==(const FFaceKey&B)const{return Visible==B.Visible&&Texture==B.Texture&&Group==B.Group;}
};
FVector2D MakeFaceUV(
uint8 Face,
const FVector& Position,
double VerticalExtent)
{
	if(Face < 2)
	{
		return FVector2D(
			Position.Y,
			VerticalExtent - Position.Z
		);
	}

	if(Face < 4)
	{
		return FVector2D(
			Position.X,
			VerticalExtent - Position.Z
		);
	}

	return FVector2D(
		Position.X,
		Position.Y
	);
}
bool Visible(const FVoxelSectionSnapshot&S,const FVoxelRegistrySnapshot&R,const FVoxelShapeRegistry&H,
    FIntVector P,FVoxelBlockState A,uint8 Face,const FVoxelShapeQuad*Quad, bool bCoarseCustomAsCube)
{
    FVoxelBlockState B;
    if (!S.TrySample(P + VoxelCoord::Direction(Face), B))
    {
        return false;
    }
    const FVoxelRuntimeDefinition* Neighbor = B.IsAir() ? nullptr : R.Find(B.TypeId);
    if (bCoarseCustomAsCube && Neighbor && Neighbor->Shape == EVoxelShapeKind::Custom && Neighbor->bSolid && Neighbor->bOccludes)
        return false;
    return VoxelFaceVisibility::ShouldRender(R, H, A, B, Face, Quad);
}
void AppendQuad(FVoxelMeshBuffers&O,const FVector*P,const FVector2D*UV,const FVoxelRuntimeFaceRef&T,EVoxelRenderGroup G,const FVector&Cell,bool bPlantWind=false)
{
    if (!SectionCapacityValid) return;
    if (CountSectionMesh) { O.PlannedVertices += 4; O.PlannedIndices += 6; return; }
    if (O.PlannedVertices > 0)
    {
        if (O.Vertices.Num() + 4 > O.PlannedVertices || O.Triangles.Num() + 6 > O.PlannedIndices)
        { SectionCapacityValid = false; return; }
    }
    int32 N=O.Vertices.Num();FVector Normal=FVector::CrossProduct(P[1]-P[0],P[2]-P[0]).GetSafeNormal();FVector Tangent=(P[1]-P[0]).GetSafeNormal();
    for(int32 I=0;I<4;++I)
    {
        O.Vertices.Add(P[I]+Cell);O.Normals.Add(Normal);O.UV0.Add(UV[I]);O.UV1.Add(FVector2D(T.Layer,T.Frames));O.UV2.Add(FVector2D(T.FPS,0));
        const float Wind=bPlantWind&&G==EVoxelRenderGroup::Foliage?float(FMath::Clamp(P[I].Z,0.0,1.0)):0.f;
        O.Colors.Add(G==EVoxelRenderGroup::Opaque ? T.Tint :
            G==EVoxelRenderGroup::Foliage ? FLinearColor(T.Tint.R,T.Tint.G,T.Tint.B,Wind) : FLinearColor(Wind,0,1,1));
        O.Tangents.Add(FProcMeshTangent(Tangent,false));
    }
	O.Triangles.Append({N, N + 2, N + 1, N, N + 3, N + 2});}
}
uint64 FVoxelSectionMesher::FaceMaskBytes(const int32 InSide)
{
    return VoxelBoundedAllocation::ArrayBytes<FFaceKey>(int64(InSide) * InSide);
}
bool FVoxelSectionMesher::Build(const FVoxelSectionSnapshot&S,const FVoxelRegistrySnapshot&R,const FVoxelShapeRegistry&H,
    FVoxelSectionMeshResult&O,const TAtomic<bool>*Cancel, const double InTextureRepeatsPerCell,
    const FIntVector& InLocalCellOffset, const int32 InTextureGridSide,
    const bool bCountOnly, const FVoxelSectionMeshResult* InCapacityPlan, const double InCustomModelBlockSizeCm,
    const bool bCoarseCustomAsCube)
{
    TGuardValue<bool> CountGuard(CountSectionMesh, bCountOnly);
    TGuardValue<bool> CapacityGuard(SectionCapacityValid, true);
    const int32 Side = S.GridSide;
    if (S.Blocks.Num() != Side * Side * Side) return false;
    for (uint32 Packed : S.Blocks)
        if (!R.IsValid(FVoxelBlockState::Unpack(Packed))) return false;
    FVoxelSectionMeshResult T;
    T.Stamp.WorldEpoch = S.Stamp.Epoch;
    T.Stamp.Token = S.Stamp.Token;
    T.Stamp.Revision = S.Revision;
    T.Stamp.Section = S.Section;
    TMap<uint32,int32>Groups;int32 TotalVertices=0;
    FVoxelMeshBuffers RejectedBatch;
    if (bCountOnly)
    {
        const int32 MaximumBatches = int32(FMath::Min(int64(6) * Side * Side * Side, int64(12) * R.Definitions.Num()));
        T.Batches.Reserve(MaximumBatches);
        Groups.Reserve(MaximumBatches);
    }
    if (InCapacityPlan)
    {
        T.Batches.Reserve(InCapacityPlan->Batches.Num());
        Groups.Reserve(InCapacityPlan->Batches.Num());
        for (const auto& Planned : InCapacityPlan->Batches)
        {
            auto& Batch = T.Batches.AddDefaulted_GetRef();
            Batch.Group = Planned.Group; Batch.Bank = Planned.Bank; Batch.MaterialVariant = Planned.MaterialVariant;
            Batch.Mesh.ReservePlan(Planned.Mesh);
            Groups.Add((uint32(Batch.Group) << 16) | Batch.Bank, T.Batches.Num() - 1);
        }
    }
    auto Batch=[&](EVoxelRenderGroup G,uint16 Bank)->FVoxelMeshBuffers&
    {
        uint32 K=(uint32(G)<<16)|Bank;if(const int32*I=Groups.Find(K))return T.Batches[*I].Mesh;
        if (InCapacityPlan) { SectionCapacityValid = false; return RejectedBatch; }
        FVoxelRenderBatch B;B.Group=G;B.Bank=Bank;int32 I=T.Batches.Add(MoveTemp(B));Groups.Add(K,I);return T.Batches[I].Mesh;
    };
    // Count 不分配顶点；由调用方依据完整计划拆分 Piece，不能先用旧固定顶点阈值截断计数。
    auto OverBudget=[&](){return !bCountOnly && TotalVertices>262144;};
    TArray<FFaceKey> Mask;
    Mask.SetNum(Side * Side);
    for(uint8 F=0;F<6;++F)for(int32 Slice=0;Slice<Side;++Slice)
    {
        if(Cancel&&Cancel->Load())return false;
        for (FFaceKey& Key : Mask) Key.Visible = false;
        const int32 A=F/2,U=(A+1)%3,V=(A+2)%3;
        for(int32 Y=0;Y<Side;++Y)for(int32 X=0;X<Side;++X)
        {
            FIntVector P(0,0,0);P[A]=Slice;P[U]=X;P[V]=Y;FVoxelBlockState B=FVoxelBlockState::Unpack(S.Blocks[P.X + Side * (P.Y + Side * P.Z)]);
            if(B.IsAir())continue;const auto*D=R.Find(B.TypeId);
            const bool bCube = D->Shape == EVoxelShapeKind::FullCube ||
                (bCoarseCustomAsCube && D->Shape == EVoxelShapeKind::Custom && D->bSolid);
            if(!bCube ||
                !Visible(S,R,H,P,B,F,nullptr,bCoarseCustomAsCube))continue;
            FFaceKey&K=Mask[X+Side*Y];K.Visible=true;K.Group=D->RenderGroup;
            uint8 MF=FVoxelShapeRegistry::RotateFace(F,uint8((4-(B.State&3))&3));K.Texture=D->Face(B.State,MF);
        }
        for(int32 Y=0;Y<Side;++Y)for(int32 X=0;X<Side;)
        {
            const auto K=Mask[X+Side*Y];if(!K.Visible){++X;continue;}
            FIntRect Rectangle;
            if (!FVoxelFaceMerger::Grow(FIntPoint(X, Y), FIntPoint(Side),
                [&](const int32 CandidateX, const int32 CandidateY) { return Mask[CandidateX + Side * CandidateY] == K; }, Rectangle, Cancel)) return false;
            const int32 W = Rectangle.Width();
            const int32 Ht = Rectangle.Height();
        	FVector P[4];
        	FVector2D UV[4];
            const int32 XX[4]={X,X+W,X+W,X},YY[4]={Y,Y,Y+Ht,Y+Ht};
            for(int32 I=0;I<4;++I)
            {
	            P[I]=FVector::ZeroVector;P[I][A]=Slice+(F%2==0?1:0);P[I][U]=XX[I];P[I][V]=YY[I];
	            UV[I] = MakeFaceUV(F, P[I] + FVector(InLocalCellOffset), double(InTextureGridSide > 0 ? InTextureGridSide : Side));
            }
            for (FVector2D& Coordinate : UV)
            {
                Coordinate *= InTextureRepeatsPerCell;
            }
            if(F&1){Swap(P[1],P[3]);Swap(UV[1],UV[3]);}
            AppendQuad(Batch(K.Group, K.Texture.Bank), P, UV, K.Texture, K.Group, FVector::ZeroVector);
            TotalVertices += 4;
            if(OverBudget())return false;
            for(int32 DY=0;DY<Ht;++DY)for(int32 DX=0;DX<W;++DX)Mask[X+DX+Side*(Y+DY)].Visible=false;X+=W;
        }
    }
    Mask.Empty();
    for(int32 I=0;I<Side * Side * Side;++I)
    {
        if((I&63)==0&&Cancel&&Cancel->Load())return false;
        auto B=FVoxelBlockState::Unpack(S.Blocks[I]);if(B.IsAir())continue;const auto*D=R.Find(B.TypeId);
        // Coarse samples never carry authored model triangles. Solid custom samples
        // were emitted as coarse cubes above; non-solid decoration contributes no
        // coarse cube and must not enter the fine-model path either.
        if(D->Shape==EVoxelShapeKind::FullCube || (bCoarseCustomAsCube && D->Shape == EVoxelShapeKind::Custom))continue;
        if (D->Shape == EVoxelShapeKind::Custom)
        {
            if (D->WorldRenderMesh.IsNull()) return false;
            const FIntVector Cell(I % Side, (I / Side) % Side, I / (Side * Side));
            T.WorldModelInstances.Add({S.Section * VoxelBlock::Size + Cell, D->TypeId, 0});
            if (OverBudget()) return false;
            continue;
        }
        const auto*Shape=D->FindShape(H, B.State);if(!Shape)return false;
        FIntVector P=FIntVector(I % Side, (I / Side) % Side, I / (Side * Side));for(const auto&Q:Shape->Quads)
        {
            if(Q.bBoundary&&!Visible(S,R,H,P,B,Q.Face,&Q,bCoarseCustomAsCube))continue;
            const auto& Tex = D->Face(B.State,Q.MaterialFace);
            AppendQuad(Batch(D->RenderGroup,Tex.Bank), Q.Vertices, Q.UV, Tex, D->RenderGroup, FVector(P), false);
            TotalVertices += 4;
            if(OverBudget())return false;
        }
    }
    if (!SectionCapacityValid) return false;
    T.Batches.Sort([](const FVoxelRenderBatch&A,const FVoxelRenderBatch&B){return A.Group!=B.Group?uint8(A.Group)<uint8(B.Group):A.Bank<B.Bank;});
    for(const auto&B:T.Batches)if(!B.Mesh.Validate())return false;if (!T.ValidateAndCache()) return false; O=MoveTemp(T);return true;
}
