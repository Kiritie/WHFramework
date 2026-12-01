#include "Ability/Inventory/InventoryTestingObservation.h"

#include "Ability/Inventory/InventorySnapshotTypes.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

TSharedRef<FJsonObject> FInventoryTestingObservation::Capture(const FInventorySnapshot& Snapshot)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("inventoryId"), Snapshot.InventoryId.ToString());
	Result->SetStringField(TEXT("revision"), LexToString(Snapshot.Revision));
	TArray<TSharedPtr<FJsonValue>> Slots;
	Slots.Reserve(Snapshot.Slots.Num());
	for (const FInventorySlotState& Slot : Snapshot.Slots)
	{
		const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("group"), Slot.Key.Group.ToString());
		Row->SetNumberField(TEXT("index"), Slot.Key.Index);
		Row->SetStringField(TEXT("itemId"), Slot.Item.ItemId.ToString());
		Row->SetNumberField(TEXT("count"), Slot.Item.Count);
		Row->SetNumberField(TEXT("level"), Slot.Item.Level);
		Row->SetStringField(TEXT("instanceId"), Slot.Item.InstanceId.ToString());
		Row->SetBoolField(TEXT("favorite"), Slot.bFavorite);
		Row->SetBoolField(TEXT("locked"), Slot.bLocked);
		Row->SetBoolField(TEXT("bound"), Slot.Item.GetBoundOwner().IsValid());
		Slots.Add(MakeShared<FJsonValueObject>(Row));
	}
	Result->SetArrayField(TEXT("slots"), Slots);
	return Result;
}
