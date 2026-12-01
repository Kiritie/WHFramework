#pragma once

#include "CoreMinimal.h"
#include "Ability/Item/AbilityItemDataBase.h"
#include "Scene/Object/SceneObjectPlacement.h"
#include "SceneObjectData.generated.h"

class UStaticMesh;
class UMaterialInterface;
class UInteractionOptionBase;

enum class ESceneObjectCollisionParts : uint8
{
	None,
	All,
	Moving,
	Stationary
};

struct WHFRAMEWORK_API FSceneObjectCollisionBox
{
	FBox Bounds;
	FTransform Transform;
	int32 PartIndex = INDEX_NONE;
	FGuid PartId;
};

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FSceneObjectVisualPart
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	FGuid Id;

	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<UStaticMesh> Mesh;

	UPROPERTY(EditAnywhere)
	FVector ClosedOffset = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FVector OpenOffset = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	FRotator OpenRotation = FRotator::ZeroRotator;

	UPROPERTY(EditAnywhere)
	FRotator ClosedRotation = FRotator::ZeroRotator;

	UPROPERTY(EditAnywhere)
	FVector Scale = FVector::OneVector;
};

/** Identifies a socket on one published visual part. */
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FSceneObjectSocketReference
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	FGuid PartId;

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	FName SocketName;
};

/** A semantic interaction target mapped to a socket on a published part. */
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FSceneObjectInteractionSocket
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	FName Name;

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	FSceneObjectSocketReference Socket;
};

/** Shared scene-object template; its local bounds do not depend on a voxel grid. */
UCLASS(BlueprintType)
class WHFRAMEWORK_API USceneObjectData : public UAbilityItemDataBase
{
	GENERATED_BODY()

public:
	USceneObjectData();

	UPROPERTY(EditAnywhere, BlueprintReadOnly)
	TArray<FAbilityItem> Prices;

	virtual EAbilityItemType GetItemType() const override;

	/** Resolve a scene-object identity, reusing an already configured matching asset when available. */
	static USceneObjectData* ResolveAsset(const FPrimaryAssetId& InAssetId, USceneObjectData* InExisting = nullptr);
	const FSceneObjectVisualPart* FindVisualPartById(const FGuid& InId) const;
	const FSceneObjectInteractionSocket* FindInteractionSocket(FName InName) const;
	virtual bool GetPreviewVisualParts(TArray<FSceneObjectVisualPart>& OutParts) const;
	bool GetSocketTransform(const FSceneObjectSocketReference& InSocket, const FTransform& InTransform, float InAlpha, FTransform& OutTransform) const;
	bool GetInteractionSocketTransform(FName InName, const FTransform& InTransform, float InAlpha, FTransform& OutTransform) const;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Scene Object")
	FText DisplayName;

	/** Calculate the shared world-space footprint for a proposed instance transform. */
	UFUNCTION(BlueprintPure, Category = "Scene Object")
	FBox GetWorldBounds(const FTransform& InstanceTransform) const;

	/** Query the configured local footprint at a proposed world transform. */
	ESceneObjectPlacementOverlap QueryPlacement(const UWorld& InWorld, const FTransform& InTransform,
		const FCollisionObjectQueryParams& InObjects, const FCollisionQueryParams& InQuery = FCollisionQueryParams::DefaultQueryParam,
		float InAlpha = 0.f, bool bInRequireVoxelTerrain = false, TConstArrayView<uint8> InState = {}) const;
	ESceneObjectPlacementOverlap QueryPlacementWithBlockReader(const UWorld& InWorld, const FTransform& InTransform,
		const FCollisionObjectQueryParams& InObjects, const FCollisionQueryParams& InQuery, float InAlpha,
		TConstArrayView<uint8> InState, TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> InReadBlock,
		const FVoxelCustomSourceGather* InGatherCustom = nullptr, FString* OutError = nullptr) const;

	virtual bool GetPlacementCollisionBoxes(const FTransform& InTransform, float InAlpha,
		TConstArrayView<uint8> InState, TArray<FSceneObjectCollisionBox>& OutBoxes) const;
	virtual bool HasPlacementCollisionChanged(TConstArrayView<uint8> InPrevious, TConstArrayView<uint8> InNext) const;
	static bool AppendMeshCollisionBoxes(const TSoftObjectPtr<UStaticMesh>& InMesh, const FTransform& InMeshTransform,
		const FTransform& InTransform, int32 InPartIndex, TArray<FSceneObjectCollisionBox>& OutBoxes, const FGuid& InPartId = FGuid());

	/** Collect authored collision boxes at the given position along the part transition. */
	bool GetCollisionBoxes(const FTransform& InTransform, float InAlpha, TArray<FSceneObjectCollisionBox>& OutBoxes,
		ESceneObjectCollisionParts InParts = ESceneObjectCollisionParts::All) const;

	/** Check only moving-part collision at a position along its transition. */
	ESceneObjectPlacementOverlap QueryMovingParts(const UWorld& InWorld, const FTransform& InTransform, float InAlpha,
		const FCollisionObjectQueryParams& InObjects, const FCollisionQueryParams& InQuery,
		bool bInRequireVoxelTerrain) const;

	UPROPERTY(EditAnywhere)
	FBox LocalBounds = FBox(FVector(-50.0), FVector(50.0));

	/** Local interaction volume; when unset, the object bounds are used. */
	UPROPERTY(EditAnywhere, Category = "Interaction")
	FBox InteractionBounds = FBox(ForceInit);

	UPROPERTY(EditAnywhere, Category = "Interaction")
	bool bAllowConcurrentInteractions = false;

	UPROPERTY(EditAnywhere)
	TArray<FSceneObjectVisualPart> VisualParts;

	UPROPERTY(EditAnywhere, Category = "Interaction")
	TArray<FSceneObjectInteractionSocket> InteractionSockets;

	UPROPERTY(EditAnywhere)
	TArray<TSoftObjectPtr<UMaterialInterface>> MaterialOverrides;

	UPROPERTY(EditAnywhere)
	float TransitionSeconds = 0.35f;

	UPROPERTY(EditAnywhere)
	FName UseAction;

	UPROPERTY(EditAnywhere)
	TArray<FName> Capabilities;

	UPROPERTY(EditAnywhere, Instanced, Category = "Interaction")
	TArray<TObjectPtr<UInteractionOptionBase>> InteractionOptions;

	UPROPERTY(EditAnywhere, meta = (ClampMin = "0"))
	float LightRadius = 1600.f;

	UPROPERTY(EditAnywhere)
	FLinearColor LightColor = FLinearColor(1.f, .65f, .25f);

	UPROPERTY(EditAnywhere, meta = (ClampMin = "0"))
	float LightIntensity = 0.f;
};
