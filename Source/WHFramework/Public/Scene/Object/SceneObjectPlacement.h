#pragma once

#include "CoreMinimal.h"
#include "CollisionQueryParams.h"
#include "UObject/SoftObjectPath.h"

class UWorld;
class UVoxelModule;
struct FVoxelResolvedShape;
struct FVoxelBlockState;
struct FVoxelCustomSourceResults;
enum class EVoxelCustomSourceQuery : uint8;
using FVoxelCustomSourceGather = TFunctionRef<EVoxelCustomSourceQuery(const FBox&, FVoxelCustomSourceResults&, FString&)>;

enum class ESceneObjectPlacementOverlap : uint8
{
	Invalid,
	NeedsData,
	Clear,
	Overlap
};

struct WHFRAMEWORK_API FSceneObjectSurfaceSource
{
	bool bVoxelTerrain = false;
	FIntVector VoxelCell = FIntVector::ZeroValue;
	FSoftObjectPath WorldComponent;
};

/** Spatial checks shared by scene-object placement strategies. */
struct WHFRAMEWORK_API FSceneObjectPlacement
{
	static bool TraceSurface(const AActor& InSource, const FVector& InStart, const FVector& InDirection, double InDistance,
		const FBox& InLocalBounds, float InYaw, bool bInFloorAnchor, FTransform& OutTransform, FVector& OutPoint, FVector& OutNormal, double& OutGridSize, FIntVector& OutGridAnchor, FGuid* OutSupportObjectId = nullptr, FGuid* OutSupportPartId = nullptr, FSceneObjectSurfaceSource* OutSource = nullptr);
	static bool FromSurface(const FBox& InLocalBounds, const FVector& InPoint, const FVector& InNormal, float InYaw, FTransform& OutTransform);
	static ESceneObjectPlacementOverlap QueryTerrain(const UVoxelModule& InVoxels, const FBox& InLocalBounds, const FTransform& InTransform);
	static ESceneObjectPlacementOverlap QueryTerrainWithBlockReader(const UVoxelModule& InVoxels, const FBox& InLocalBounds,
		const FTransform& InTransform, TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> InReadBlock,
		const FVoxelCustomSourceGather* InGatherCustom = nullptr, FString* OutError = nullptr);
	static ESceneObjectPlacementOverlap QueryVoxelShape(const FVoxelResolvedShape& InShape, const FIntVector& InCell, double InBlockSize,
		const FBox& InLocalBounds, const FTransform& InTransform);
	static ESceneObjectPlacementOverlap QueryActors(const UWorld& InWorld, const FBox& InLocalBounds, const FTransform& InTransform,
		const FCollisionObjectQueryParams& InObjects, double InInset = 0.1,
		const FCollisionQueryParams& InQuery = FCollisionQueryParams::DefaultQueryParam, bool bInIgnoreVoxelTerrain = false);
	static ESceneObjectPlacementOverlap QueryBoxes(const FBox& InFirstBounds, const FTransform& InFirstTransform,
		const FBox& InSecondBounds, const FTransform& InSecondTransform, double InInset = 0.1);
	/** Find a collision-free capsule resting on ordinary world geometry. */
	static bool FindStandLocation(const UWorld& InWorld, const FVector& InDesired, float InRadius, float InHalfHeight,
		float InSearchDistance, float InStep, const FCollisionQueryParams& InQuery, FVector& OutLocation);
};
