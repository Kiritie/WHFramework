#pragma once

#include "Ability/Inventory/InventorySnapshotTypes.h"
#include "CoreMinimal.h"
#include "Voxel/Runtime/VoxelBlockState.h"
#include "Voxel/Save/VoxelDeltaTypes.h"

enum class EVoxelEditAction : uint8
{
    None,
    BreakBegin,
    BreakPulse,
    BreakCancel,
    Place,
    Use
};

enum class EVoxelEditCode : uint8
{
    None,
    Accepted,
    Pending,
    Rejected,
    NeedsData,
    Busy,
    Stale,
    InventoryFull,
    ConfirmationPending
};

struct WHFRAMEWORK_API FVoxelEditIntent
{
    uint64 RequestId = 0;
    FGuid OperationId = FGuid::NewGuid();
    FGuid InventoryStoreId;
    EVoxelEditAction Action = EVoxelEditAction::Use;
    FVector Origin = FVector::ZeroVector;
    FVector Direction = FVector::ForwardVector;
    FIntVector ExpectedTarget = FIntVector::ZeroValue;
    FIntVector ExpectedPlacementAnchor = FIntVector::ZeroValue;
    FPrimaryAssetId ExpectedItemID;
    FGuid ExpectedInventoryId;
    FInventorySlotKey InventorySlot;
    uint64 ExpectedInventoryRevision = 0;
    uint32 ExpectedInventoryGeneration = 1;
    uint64 ExpectedRevision = 0;
	uint8 PlacementYaw = 0;
    bool bConfirmOnly = false;

	bool HasSamePlacementSource(const FVoxelEditIntent& InOther) const
	{
		return ExpectedItemID == InOther.ExpectedItemID && InventorySlot == InOther.InventorySlot &&
			ExpectedInventoryId == InOther.ExpectedInventoryId && ExpectedInventoryGeneration == InOther.ExpectedInventoryGeneration &&
			InventoryStoreId == InOther.InventoryStoreId;
	}
};

struct WHFRAMEWORK_API FVoxelEditReply
{
    uint64 RequestId = 0;
    EVoxelEditCode Code = EVoxelEditCode::Rejected;
    FString Reason;
    FGuid OperationId;
};

struct WHFRAMEWORK_API FVoxelInteractionPlan
{
    bool bNeedsData = false;
    EVoxelEditAction Action = EVoxelEditAction::None;
    uint64 RequestId = 0;
    FGuid EventId;
    TArray<uint8> RequestFingerprint;
    FGuid ObjectId;
    FIntVector ObjectAnchor = FIntVector::ZeroValue;
    FName ObjectAction;
    FPrimaryAssetId ObjectDefinition;
    FGuid InteractionInventoryId;
    FInventorySlotState InteractionItem;
    TArray<FVoxelCellEdit> Cells;
    TArray<FVoxelEntityEdit> Entities;
    int32 Cost = 0;
    FPrimaryAssetId DropID;
    int32 DropCount = 0;
};
