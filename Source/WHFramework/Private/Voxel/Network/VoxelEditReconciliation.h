#pragma once

#include "Subsystems/LocalPlayerSubsystem.h"
#include "Voxel/Interaction/VoxelEditTypes.h"
#include "VoxelEditReconciliation.generated.h"

// Local-player lifetime covers disconnects and controller replacement. The server journal owns committed edits.
UCLASS()
class UVoxelEditReconciliation : public ULocalPlayerSubsystem
{
	GENERATED_BODY()

public:
	struct FPending
	{
		FVoxelEditIntent Intent;
		FGuid WorldId;
		FGuid InventoryId;
		FGuid Session;
		uint64 LastRequest = 0;
		double NextCheck = MAX_dbl;
		double Delay = 1.0;
	};

	bool CanSubmit(const FVoxelEditIntent& InIntent, const FGuid& InWorld, const FGuid& InOwnerInventory, bool& OutAlreadySent) const;
	void Submitted(const FVoxelEditIntent& InIntent, const FGuid& InWorld, const FGuid& InOwnerInventory, const FGuid& InSession);
	bool Receive(const FVoxelEditReply& InReply, const FGuid& InSession, double InNow);
	FPending* FindDue(const FGuid& InWorld, const FGuid& InOwnerInventory, const FGuid& InSession, double InNow);
	bool HasPending() const { return !Pending.IsEmpty(); }

private:
	TArray<FPending> Pending;
};
