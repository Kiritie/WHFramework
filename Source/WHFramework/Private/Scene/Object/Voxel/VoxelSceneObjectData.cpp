#include "Scene/Object/Voxel/VoxelSceneObjectData.h"
#include "Voxel/VoxelModuleTypes.h"

UVoxelSceneObjectData::UVoxelSceneObjectData()
{
}

bool UVoxelSceneObjectData::TryGetPlacementTransform(const FIntVector& InAnchor, uint8 InYaw, double InBlockSize, bool bInFloorAnchor, FTransform& OutTransform) const
{
	if (InYaw > 3 || !FMath::IsFinite(InBlockSize) || InBlockSize <= 0.0)
	{
		return false;
	}
	if (bInFloorAnchor && !LocalBounds.IsValid) return false;
	FVector Location = (FVector(InAnchor) + FVector(0.5)) * InBlockSize;
	if (bInFloorAnchor) Location.Z = double(InAnchor.Z) * InBlockSize - LocalBounds.Min.Z;
	OutTransform = FTransform(FRotator(0.0, InYaw * 90.0, 0.0), Location);
	return true;
}

bool UVoxelSceneObjectData::UsesFloorAnchor() const
{
	return SupportMode == EVoxelSceneObjectSupportMode::AnyFloor || SupportMode == EVoxelSceneObjectSupportMode::EveryFloorCell ||
		SupportMode == EVoxelSceneObjectSupportMode::FloorAndBackWall;
}

bool UVoxelSceneObjectData::RestorePrefabState(UWorld& InWorld, const FVoxelPrefabObject& InSource,
	const TMap<FGuid, FGuid>& InObjectIds, FSceneObjectRecord& InOutRecord, FString& OutError) const
{
	if (!InSource.State.IsEmpty())
	{
		OutError = TEXT("Prefab object state requires a restore implementation");
		return false;
	}
	return true;
}

bool UVoxelSceneObjectData::GetPlacementFootprint(TConstArrayView<uint8> InState,
	TArray<FVoxelSceneObjectPart>& OutFootprint, bool& bOutWorldTree) const
{
	OutFootprint = Footprint;
	bOutWorldTree = false;
	return true;
}

bool UVoxelSceneObjectData::CollectWorldTreeSupports(const UWorld& InWorld, FSceneObjectRecord& InOutRecord,
	const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)>* InReadBlock, FString& OutError,
	TConstArrayView<FSceneObjectCandidateSupport> InCandidates, const TSet<FGuid>* InReplacedActors) const
{
	OutError = TEXT("SceneObject.WorldTreeSupportUnavailable");
	return false;
}

bool UVoxelSceneObjectData::GetPlacementGridBounds(TConstArrayView<uint8> InState, FBox& OutBounds) const
{
	OutBounds = LocalBounds;
	return OutBounds.IsValid != 0;
}
