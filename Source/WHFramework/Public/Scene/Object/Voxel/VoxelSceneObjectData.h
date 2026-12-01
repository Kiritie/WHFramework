#pragma once

#include "CoreMinimal.h"
#include "Scene/Object/SceneObjectData.h"
#include "VoxelSceneObjectData.generated.h"

struct FSceneObjectRecord;
struct FVoxelBlockState;
struct FSceneObjectCandidateSupport;
struct FVoxelPrefabObject;

UENUM(BlueprintType)
enum class EVoxelSceneObjectSupportMode : uint8
{
	None = 0,
	AnyFloor,
	EveryFloorCell,
	BackWall,
	Ceiling,
	FloorAndBackWall
};

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelSceneObjectPart
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FIntVector Offset = FIntVector::ZeroValue;

	UPROPERTY(EditAnywhere)
	bool bNeedsFloor = false;
};

UCLASS(BlueprintType)
class WHFRAMEWORK_API UVoxelSceneObjectData : public USceneObjectData
{
	GENERATED_BODY()

public:
	UVoxelSceneObjectData();

	/** Map a grid anchor and quarter-turn orientation to the object's world transform. */
	bool TryGetPlacementTransform(const FIntVector& InAnchor, uint8 InYaw, double InBlockSize, bool bInFloorAnchor, FTransform& OutTransform) const;
	bool UsesFloorAnchor() const;
	/** Restore extension-owned state when an object is instantiated from a prefab. */
	virtual bool RestorePrefabState(UWorld& InWorld, const FVoxelPrefabObject& InSource,
		const TMap<FGuid, FGuid>& InObjectIds, FSceneObjectRecord& InOutRecord, FString& OutError) const;
	virtual bool GetPlacementFootprint(TConstArrayView<uint8> InState, TArray<FVoxelSceneObjectPart>& OutFootprint,
		bool& bOutWorldTree) const;
	virtual bool GetPlacementGridBounds(TConstArrayView<uint8> InState, FBox& OutBounds) const;
	virtual bool CollectWorldTreeSupports(const UWorld& InWorld, FSceneObjectRecord& InOutRecord,
		const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)>* InReadBlock, FString& OutError,
		TConstArrayView<FSceneObjectCandidateSupport> InCandidates, const TSet<FGuid>* InReplacedActors) const;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelSceneObjectPart> Footprint;

	UPROPERTY(EditAnywhere)
	FIntVector Dimensions = FIntVector(1, 1, 1);

	UPROPERTY(EditAnywhere)
	EVoxelSceneObjectSupportMode SupportMode = EVoxelSceneObjectSupportMode::None;

	UPROPERTY(EditAnywhere)
	FIntVector BackSupportDirection = FIntVector(0, -1, 0);

	UPROPERTY(EditAnywhere)
	bool bSwitch = false;

};
