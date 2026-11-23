#pragma once

#include "CoreMinimal.h"
#include "UObject/PrimaryAssetId.h"
#include "UObject/SoftObjectPath.h"

enum class ESceneObjectSupportKind : uint8
{
	Voxel,
	SceneObject,
	World
};

struct WHFRAMEWORK_API FSceneObjectSupportContact
{
	ESceneObjectSupportKind Kind = ESceneObjectSupportKind::World;
	FIntVector VoxelCell = FIntVector::ZeroValue;
	FGuid ObjectId;
	FGuid PartId;
	FSoftObjectPath WorldComponent;
	bool bHasGeometry = false;
	FVector LocalPoint = FVector::ZeroVector;
	FVector LocalNormal = FVector::UpVector;
	bool operator==(const FSceneObjectSupportContact& InOther) const
	{
		return Kind == InOther.Kind && VoxelCell == InOther.VoxelCell && ObjectId == InOther.ObjectId &&
			PartId == InOther.PartId && WorldComponent == InOther.WorldComponent && bHasGeometry == InOther.bHasGeometry && LocalPoint == InOther.LocalPoint && LocalNormal == InOther.LocalNormal;
	}
};

/** Stable state for a scene object participating in an inventory transaction. */
struct WHFRAMEWORK_API FSceneObjectRecord
{
	FGuid Id;
	FSoftClassPath ActorClass;
	FPrimaryAssetId ObjectData;
	FTransform Transform = FTransform::Identity;
	bool bVoxelGrid = false;
	FIntVector VoxelAnchor = FIntVector::ZeroValue;
	TArray<FSceneObjectSupportContact> Supports;
	FGuid GetSupportObjectId() const;
	FGuid GetSupportPartId() const;
	bool HasSupportObject(const FGuid& InId) const;
	void SetSupportObject(const FGuid& InId, const FGuid& InPartId = FGuid());
	TArray<uint8> State;
	bool bLocked = false;
	bool bCollisionEnabled = true;
	bool bActive = false;
	bool bLightVisible = false;
	float MotionAlpha = 0.f;
};

struct WHFRAMEWORK_API FSceneObjectRecordCodec
{
	static constexpr int32 MaximumSupportContacts = 6144;
	static constexpr int32 MaximumRecordBytes = 1024 * 1024;
	static bool Encode(const FSceneObjectRecord& InRecord, TArray<uint8>& OutBytes, FString& OutError);
	static bool Decode(TConstArrayView<uint8> InBytes, FSceneObjectRecord& OutRecord, FString& OutError);
};
