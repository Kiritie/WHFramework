#include "Ability/Inventory/TestingInventoryToolset.h"

#include "Testing/TestingPlayerContext.h"
#include "Ability/Inventory/InventoryClientReceiptLedger.h"
#include "Ability/Inventory/InventoryNetworkComponent.h"
#include "Ability/Inventory/InventoryTestingObservation.h"
#include "Ability/Inventory/Widget/WidgetAbilityInventorySlotBase.h"
#include "Blueprint/UserWidget.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Widget/TestingWidgetObservation.h"

FString UTestingInventoryToolset::GetPlayerInventorySnapshot(const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller)
	{
		return FTestingPlayerContext::DescribeInvalidContext();
	}
	const UInventoryNetworkComponent* Network = Controller->FindComponentByClass<UInventoryNetworkComponent>();
	const FInventorySnapshot* Snapshot = Network ? Network->FindView(Network->GetOwnerInventoryId()) : nullptr;
	if (!Snapshot)
	{
		return FTestingPlayerContext::DescribeError(TEXT("Player inventory view is not ready."));
	}
	const TSharedRef<FJsonObject> Result = FInventoryTestingObservation::Capture(*Snapshot);
	Result->SetBoolField(TEXT("success"), true);
	FTestingPlayerContext::SetSnapshotContext(*Controller, *Result);
	Result->SetStringField(TEXT("player"), Controller->GetPathName());
	Result->SetStringField(TEXT("world"), Controller->GetWorld()->GetPathName());
	Result->SetNumberField(TEXT("worldSeconds"), Controller->GetWorld()->GetTimeSeconds());
	return FTestingPlayerContext::Serialize(Result);
}

FString UTestingInventoryToolset::GetPlayerInventoryOperations(const FString& AfterRequestId, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	uint64 After = 0;
	if (!LexTryParseString(After, *AfterRequestId) || AfterRequestId != LexToString(After))
	{
		return FTestingPlayerContext::DescribeError(TEXT("A nonnegative inventory request ID is required."));
	}
	const UInventoryNetworkComponent* Network = Controller->FindComponentByClass<UInventoryNetworkComponent>();
	if (!Network || !Network->GetConnectionId().IsValid())
	{
		return FTestingPlayerContext::DescribeError(TEXT("The player inventory connection is unavailable."));
	}
	const FGuid Connection = Network->GetConnectionId();
	const TSharedRef<FJsonObject> Reply = FTestingPlayerContext::MakeSnapshot(*Controller);
	Reply->SetStringField(TEXT("connectionId"), Connection.ToString());
	TMap<uint64, TSharedPtr<FJsonValue>> Operations;
	const auto MakeOperation = [&Operations](uint64 Id, FName Action)
	{
		const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("requestId"), LexToString(Id));
		Row->SetStringField(TEXT("action"), Action.ToString());
		Operations.Add(Id, MakeShared<FJsonValueObject>(Row));
		return Row;
	};
	for (const FInventoryClientRequest& Request : Network->GetPendingRequests())
	{
		if (Request.ConnectionId != Connection || Request.RequestId <= After) continue;
		MakeOperation(Request.RequestId, Request.DomainAction)->SetStringField(TEXT("state"), TEXT("pending"));
	}
	if (const auto Ledger = Network->GetRequestReceiptLedger())
	{
		for (const FInventoryClientRequestReceipt& Receipt : Ledger->GetReceipts())
		{
			const FInventoryCommandResult& Command = Receipt.Result;
			if (Receipt.ConnectionId != Connection || Command.RequestId <= After) continue;
			const TSharedRef<FJsonObject> Row = MakeOperation(Command.RequestId, Receipt.DomainAction);
			Row->SetStringField(TEXT("state"), Command.Code == EInventoryResultCode::ConfirmationPending ? TEXT("confirmation_pending") : TEXT("finished"));
			Row->SetStringField(TEXT("result"), StaticEnum<EInventoryResultCode>()->GetNameStringByValue(static_cast<int64>(Command.Code)));
			Row->SetStringField(TEXT("transactionId"), Command.TransactionId.IsValid() ? Command.TransactionId.ToString() : FString());
			Row->SetBoolField(TEXT("applied"), Command.IsSuccess());
			Row->SetStringField(TEXT("acceptedCount"), LexToString(Command.AcceptedCount));
			Row->SetStringField(TEXT("remainingCount"), LexToString(Command.RemainingCount));
		}
	}
	Operations.KeySort([](uint64 A, uint64 B) { return A < B; });
	TArray<TSharedPtr<FJsonValue>> Rows;
	Operations.GenerateValueArray(Rows);
	Reply->SetArrayField(TEXT("operations"), Rows);
	return FTestingPlayerContext::Serialize(Reply);
}

FString UTestingInventoryToolset::GetPlayerInventoryControls(const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	const UInventoryNetworkComponent* Network = Controller->FindComponentByClass<UInventoryNetworkComponent>();
	if (!Network) return FTestingPlayerContext::DescribeError(TEXT("The player inventory connection is unavailable."));
	const TSharedRef<FJsonObject> Result = FTestingPlayerContext::MakeSnapshot(*Controller);
	TArray<UUserWidget*> Screens;
	FTestingWidgetObservation::CollectPlayerScreens(*Controller, Screens);
	TArray<TSharedPtr<FJsonValue>> Rows;
	TSet<const UWidget*> ObservedControls;
	for (const UUserWidget* Screen : Screens)
	{
		if (!FTestingWidgetObservation::IsControlAvailable(Screen)) continue;
		TArray<UWidget*> Widgets;
		FTestingWidgetObservation::CollectWidgets(Screen->WidgetTree, Widgets);
		for (const UWidget* Widget : Widgets)
		{
			const UWidgetAbilityInventorySlotBase* Slot = Cast<UWidgetAbilityInventorySlotBase>(Widget);
			if (!Slot || ObservedControls.Contains(Slot)) continue;
			const FGuid InventoryId = Slot->GetInventoryId();
			const FInventorySlotKey Key = Slot->GetSlotKey();
			const FInventorySnapshot* Inventory = Network->FindView(InventoryId);
			if (!Inventory || !Key.Group.IsValid() || Key.Index < 0) continue;
			ObservedControls.Add(Slot);
			const FGeometry& Geometry = Slot->GetCachedGeometry();
			const bool bAvailable = FTestingWidgetObservation::IsControlAvailable(Slot);
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("path"), Slot->GetPathName());
			Row->SetStringField(TEXT("inventoryId"), InventoryId.ToString());
			Row->SetStringField(TEXT("revision"), LexToString(Inventory->Revision));
			Row->SetStringField(TEXT("group"), Key.Group.ToString());
			Row->SetNumberField(TEXT("index"), Key.Index);
			Row->SetBoolField(TEXT("available"), bAvailable);
			Row->SetBoolField(TEXT("hasLayout"), !Geometry.GetAbsoluteSize().IsNearlyZero());
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
	}
	Result->SetArrayField(TEXT("controls"), Rows);
	return FTestingPlayerContext::Serialize(Result);
}
