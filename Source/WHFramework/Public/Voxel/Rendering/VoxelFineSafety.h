#pragma once

#include "CoreMinimal.h"
#include "Voxel/Streaming/VoxelInterestRuntime.h"
#include "Voxel/Rendering/VoxelTerrainRenderer.h"
#include "Voxel/Collision/VoxelCollisionPresenter.h"
#include "Voxel/Runtime/VoxelChangeHierarchy.h"

// 从同一组不可变回执根按需读取；工作线程不读取 UObject。
class WHFRAMEWORK_API FVoxelFineFeedbackCapture
{
public:
	FVoxelFineFeedbackCapture(TSharedRef<const FVoxelInterestSet, ESPMode::ThreadSafe> InInterest,
		TSharedPtr<const IVoxelTerrainPresentedSnapshot, ESPMode::ThreadSafe> InVisual,
		TSharedPtr<const FVoxelCollisionCoverageSnapshot, ESPMode::ThreadSafe> InPhysics,
		const FVoxelChangeHierarchy& InHierarchy, const FVoxelWorldManifest& InManifest,
		uint64 InShapeRevision, uint64 InRootSerial,
		TSharedRef<FVoxelFineResidencyFeedback, ESPMode::ThreadSafe> InFeedback);
	FVoxelFineSectionCoverage ReadSection(const FIntVector& InSection) const;
	FVoxelFineShardReadiness ReadShard(const FVoxelFineShardKey& InShard) const;
	TSharedRef<const FVoxelFineResidencyFeedback, ESPMode::ThreadSafe> GetFeedback() const;
	uint64 GetRenderSerial() const;
	uint64 GetPhysicsSerial() const;
	const FVoxelChangeHierarchySnapshot& GetVersions() const { return Hierarchy; }

private:
	FVoxelFineSectionCoverage BuildSectionCoverage(const FIntVector& InSection) const;
	TSharedRef<const FVoxelInterestSet, ESPMode::ThreadSafe> Interest;
	TSharedPtr<const IVoxelTerrainPresentedSnapshot, ESPMode::ThreadSafe> Visual;
	TSharedPtr<const FVoxelCollisionCoverageSnapshot, ESPMode::ThreadSafe> Physics;
	FVoxelChangeHierarchySnapshot Hierarchy;
	FVoxelWorldManifest Manifest;
	uint64 ShapeRevision = 0;
	TSharedRef<FVoxelFineResidencyFeedback, ESPMode::ThreadSafe> Feedback;
};
