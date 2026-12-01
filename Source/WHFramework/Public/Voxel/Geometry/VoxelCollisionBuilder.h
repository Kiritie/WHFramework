#pragma once

#include "CoreMinimal.h"
#include "Voxel/Chunks/VoxelSectionSnapshot.h"
#include "Voxel/Collision/VoxelCollisionGroup.h"
#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"

struct FVoxelFineShardGeometry;

struct WHFRAMEWORK_API FVoxelSectionCollisionResult
{
	TSharedPtr<FVoxelTerrainWorkReceipt, ESPMode::ThreadSafe> WorkReceipt;
	FVoxelTaskStamp Stamp;
	TArray<FVector3f> Vertices;
	TArray<int32> Triangles;
	FBox LocalBounds = FBox(ForceInit);
	uint8 UnknownHaloMask = 0;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
	TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe> FineGeometry;
	const FVoxelSectionCollisionResult* FineBlockingGeometry = nullptr;
	int32 FineVertexCount = 0;
	int32 FineIndexCount = 0;
	int32 FineSideCells = VoxelBlock::Size;
	uint8 FineNonemptyAtoms = 0;
	uint8 GroupUnknownHaloMasks[VoxelCollisionGroup::MemberCount] = {};

	bool BindFineGeometry(TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe> InGeometry,
		const FIntVector& InSection, int32 InSideCells = VoxelBlock::Size);
	int32 GetVertexCount() const { return FineGeometry ? FineVertexCount : Vertices.Num(); }
	int32 GetIndexCount() const { return FineGeometry ? FineIndexCount : Triangles.Num(); }

	uint64 Bytes() const
	{
		return VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionCollisionResult>() +
			Vertices.GetAllocatedSize() + Triangles.GetAllocatedSize();
	}
	bool IsEmpty() const { return GetIndexCount() == 0; }
};

class WHFRAMEWORK_API FVoxelCollisionBuilder
{
public:
	static constexpr int32 MaximumQuads = 262144;
	static uint64 MaximumOutputBytes();
	static bool Build(
		const FVoxelSectionSnapshot& InSnapshot,
		const FVoxelRegistrySnapshot& InRegistry,
		const FVoxelShapeRegistry& InShapes,
		FVoxelSectionCollisionResult& OutResult,
		const TAtomic<bool>* InCancel = nullptr,
		double InBlockSizeCm = 0.0,
		const TFunctionRef<bool(uint64)>* InReserveOutput = nullptr);
	static bool BuildGroup(TConstArrayView<FVoxelSectionSnapshot> InSnapshots,
		const FVoxelRegistrySnapshot& InRegistry, const FVoxelShapeRegistry& InShapes,
		FVoxelSectionCollisionResult& OutResult, const TAtomic<bool>& InCancel, double InBlockSizeCm);

private:
	static bool VisitQuads(
		const FVoxelSectionSnapshot& InSnapshot,
		const FVoxelRegistrySnapshot& InRegistry,
		const FVoxelShapeRegistry& InShapes,
		TFunctionRef<bool(const FVector*)> InVisit,
		const TAtomic<bool>* InCancel);
	static bool VisitCustomTriangles(
		const FVoxelSectionSnapshot& InSnapshot,
		const FVoxelRegistrySnapshot& InRegistry,
		double InBlockSizeCm,
		TFunctionRef<bool(const FVector*)> InVisit,
		const TAtomic<bool>* InCancel);
};
