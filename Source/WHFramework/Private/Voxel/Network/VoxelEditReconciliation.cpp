#include "VoxelEditReconciliation.h"
#include "Voxel/Network/VoxelNetworkCodec.h"

bool UVoxelEditReconciliation::CanSubmit(const FVoxelEditIntent& InIntent, const FGuid& InWorld, const FGuid& InOwnerInventory, bool& OutAlreadySent) const
{
	OutAlreadySent = false;
	if (!InWorld.IsValid() || !InOwnerInventory.IsValid()) return false;
	const FPending* Existing = Pending.FindByPredicate([&](const FPending& Entry) { return Entry.Intent.OperationId == InIntent.OperationId; });
	if (!Existing) return Pending.Num() < 128;
	if (Existing->WorldId != InWorld || Existing->InventoryId != InOwnerInventory) return false;
	FVoxelEditIntent Copy = InIntent;
	Copy.RequestId = Existing->Intent.RequestId;
	TArray<uint8> Previous, Current;
	OutAlreadySent = FVoxelNetworkCodec::EncodeIntent(Existing->Intent, Previous) && FVoxelNetworkCodec::EncodeIntent(Copy, Current) && Previous == Current;
	return OutAlreadySent;
}

void UVoxelEditReconciliation::Submitted(const FVoxelEditIntent& InIntent, const FGuid& InWorld, const FGuid& InOwnerInventory, const FGuid& InSession)
{
	FPending& Entry = Pending.AddDefaulted_GetRef();
	Entry.Intent = InIntent;
	Entry.WorldId = InWorld;
	Entry.InventoryId = InOwnerInventory;
	Entry.Session = InSession;
	Entry.LastRequest = InIntent.RequestId;
	Entry.Delay = 4.0;
	Entry.NextCheck = FPlatformTime::Seconds() + Entry.Delay;
}

bool UVoxelEditReconciliation::Receive(const FVoxelEditReply& InReply, const FGuid& InSession, const double InNow)
{
	const int32 Index = Pending.IndexOfByPredicate([&](const FPending& Entry)
	{
		return Entry.Intent.OperationId == InReply.OperationId && Entry.Session == InSession && Entry.LastRequest == InReply.RequestId;
	});
	if (Index == INDEX_NONE) return false;
	FPending& Entry = Pending[Index];
	if (InReply.Code == EVoxelEditCode::ConfirmationPending)
	{
		Entry.NextCheck = InNow + Entry.Delay;
	}
	else Pending.RemoveAtSwap(Index, EAllowShrinking::No);
	return true;
}

UVoxelEditReconciliation::FPending* UVoxelEditReconciliation::FindDue(const FGuid& InWorld, const FGuid& InOwnerInventory,
	const FGuid& InSession, const double InNow)
{
	if (!InWorld.IsValid() || !InOwnerInventory.IsValid() || !InSession.IsValid()) return nullptr;
	return Pending.FindByPredicate([&](const FPending& Entry)
	{
		return Entry.WorldId == InWorld && Entry.InventoryId == InOwnerInventory && (Entry.Session != InSession || InNow >= Entry.NextCheck);
	});
}
