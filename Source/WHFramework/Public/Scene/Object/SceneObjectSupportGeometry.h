#pragma once

#include "CoreMinimal.h"
#include "Scene/Object/SceneObjectPlacement.h"
#include "Scene/Object/SceneObjectData.h"
#include "UObject/SoftObjectPath.h"

class UVoxelModule;
class UWorld;
class AActor;
class FVoxelTerrainResourceLease;
class UVoxelSceneObjectData;
struct FSceneObjectRecord;
struct FVoxelBlockState;

enum class ESceneObjectSupportQuery : uint8
{
	Ready,
	NeedsData,
	Invalid
};

struct WHFRAMEWORK_API FSceneObjectTerrainContactGeometry
{
	FIntVector Cell = FIntVector::ZeroValue;
	FVector Normal = FVector::UpVector;
	TArray<FVector2D> Points;
};

struct WHFRAMEWORK_API FSceneObjectTerrainContactResults
{
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	TArray<FSceneObjectTerrainContactGeometry> Contacts;
};

struct WHFRAMEWORK_API FSceneObjectActorContactGeometry
{
	FGuid ObjectId;
	FGuid PartId;
	FSoftObjectPath WorldComponent;
	FVector Normal = FVector::UpVector;
	TArray<FVector2D> Points;
};

struct WHFRAMEWORK_API FSceneObjectActorContactResults
{
	TArray<FSceneObjectActorContactGeometry> Contacts;
};

struct WHFRAMEWORK_API FSceneObjectCandidateSupport
{
	FGuid ObjectId;
	FSceneObjectCollisionBox Box;
	const USceneObjectData* Definition = nullptr;
};

/** Planar contact polygons in the support face's own two-dimensional coordinates. */
struct WHFRAMEWORK_API FSceneObjectSupportGeometry
{
	static ESceneObjectSupportQuery CollectPlacement(const UWorld& InWorld, const UVoxelSceneObjectData& InData,
		FSceneObjectRecord& InOutRecord, const AActor* InIgnoredActor,
		const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)>* InReadBlock,
		const FVoxelCustomSourceGather* InGatherCustom, FString& OutError,
		TConstArrayView<FSceneObjectCandidateSupport> InCandidates = {}, const TSet<FGuid>* InReplacedActors = nullptr);
	static ESceneObjectSupportQuery CollectTerrainFace(const UVoxelModule& InVoxels, const FBox& InBounds,
		const FTransform& InTransform, int32 InAxis, bool bInMaximum, double InTolerance,
		TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> InReadBlock,
		FSceneObjectTerrainContactResults& OutResults, const FVoxelCustomSourceGather* InGatherCustom = nullptr,
		FString* OutError = nullptr);
	static ESceneObjectSupportQuery CollectActorFace(const UWorld& InWorld, const FBox& InBounds,
		const FTransform& InTransform, int32 InAxis, bool bInMaximum, double InTolerance,
		const AActor* InIgnoredActor, FSceneObjectActorContactResults& OutResults, FString* OutError = nullptr,
		const TSet<FGuid>* InReplacedActors = nullptr);
	/** Clip a coplanar collision surface to one face of an oriented collision box. */
	static TArray<FVector2D> ClipFace(TConstArrayView<FVector> InSurface, const FBox& InBounds,
		const FTransform& InTransform, int32 InAxis, bool bInMaximum, double InTolerance);
	/** Return a clipped point or segment where a non-coplanar surface meets a box face. */
	static TArray<FVector2D> IntersectFace(TConstArrayView<FVector> InSurface, const FBox& InBounds,
		const FTransform& InTransform, int32 InAxis, bool bInMaximum, double InTolerance);
	static void ClipBoxFaces(const FBox& InSupportBounds, const FTransform& InSupportTransform,
		const FBox& InBounds, const FTransform& InTransform, int32 InAxis, bool bInMaximum,
		double InTolerance, TArray<TArray<FVector2D>>& OutPolygons);
	static TArray<FVector2D> ClipToRectangle(TConstArrayView<FVector2D> InPolygon, const FBox2D& InRectangle);
	static bool TouchesRectangle(TConstArrayView<FVector2D> InPoints, const FBox2D& InRectangle);
	static bool UnionArea(TConstArrayView<TArray<FVector2D>> InPolygons, double& OutArea, FString& OutError,
		uint64 InWorkspaceBytes = 8 * 1024 * 1024);
};
