#include "Input/TestingInputToolset.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/LocalPlayer.h"
#include "EnhancedActionKeyMapping.h"
#include "EnhancedInputSubsystems.h"
#include "EnhancedPlayerInput.h"
#include "GameFramework/PlayerController.h"
#include "Input/TestingPlayerInputSubsystem.h"
#include "InputAction.h"
#include "InputCoreTypes.h"
#include "Testing/TestingPlayerContext.h"

FString UTestingInputToolset::GetPlayerInputBindings(const FString& Key, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	const ULocalPlayer* Player = Controller->GetLocalPlayer();
	const UEnhancedInputLocalPlayerSubsystem* Input = Player ? Player->GetSubsystem<UEnhancedInputLocalPlayerSubsystem>() : nullptr;
	const UEnhancedPlayerInput* PlayerInput = Input ? Input->GetPlayerInput() : nullptr;
	if (!PlayerInput) return FTestingPlayerContext::DescribeError(TEXT("Enhanced player input is unavailable."));

	const FString KeyFilter = Key.TrimStartAndEnd();
	TArray<TSharedPtr<FJsonValue>> Bindings;
	TMap<FKey, TSet<const UInputAction*>> MappedActions;
	for (const FEnhancedActionKeyMapping& Mapping : PlayerInput->GetEnhancedActionMappingsView())
	{
		const UInputAction* Action = Mapping.Action;
		const FKey EffectiveKey = Mapping.Key.GetVirtualKey();
		if (!Action || !EffectiveKey.IsValid()) continue;

		const FString KeyName = EffectiveKey.ToString();
		const FString KeyLabel = EffectiveKey.GetDisplayName().ToString();
		if (!KeyFilter.IsEmpty() && !KeyName.Equals(KeyFilter, ESearchCase::IgnoreCase) &&
			!KeyLabel.Equals(KeyFilter, ESearchCase::IgnoreCase) &&
			!(EffectiveKey == EKeys::SpaceBar && KeyFilter.Equals(TEXT("Space"), ESearchCase::IgnoreCase)))
		{
			continue;
		}

		bool bAlreadyListed = false;
		MappedActions.FindOrAdd(EffectiveKey).Add(Action, &bAlreadyListed);
		if (bAlreadyListed) continue;

		const TSharedRef<FJsonObject> Binding = MakeShared<FJsonObject>();
		Binding->SetStringField(TEXT("key"), KeyName);
		Binding->SetStringField(TEXT("keyLabel"), KeyLabel);
		Binding->SetStringField(TEXT("action"), Action->GetPathName());
		Binding->SetStringField(TEXT("valueType"), StaticEnum<EInputActionValueType>()->GetNameStringByValue(static_cast<int64>(Action->ValueType)));
		Bindings.Add(MakeShared<FJsonValueObject>(Binding));
	}

	const TSharedRef<FJsonObject> Result = FTestingPlayerContext::MakeSnapshot(*Controller);
	Result->SetArrayField(TEXT("bindings"), Bindings);
	return FTestingPlayerContext::Serialize(Result);
}

FString UTestingInputToolset::BeginPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds, const FString& PlayerContext)
{
	return SubmitPlayerInput(Action, Value, TimeoutSeconds, PlayerContext, false);
}

FString UTestingInputToolset::StartPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds, const FString& PlayerContext)
{
	return SubmitPlayerInput(Action, Value, TimeoutSeconds, PlayerContext, true);
}

FString UTestingInputToolset::SubmitPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds, const FString& PlayerContext, bool bReturnJsonOnSuccess)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	ULocalPlayer* Player = Controller->GetLocalPlayer();
	UTestingPlayerInputSubsystem* Input = Player ? Player->GetSubsystem<UTestingPlayerInputSubsystem>() : nullptr;
	if (!Input) return FTestingPlayerContext::DescribeError(TEXT("The input testing subsystem is unavailable."));
	FString Error;
	const FString Id = Input->BeginPlayerInput(Action, Value, TimeoutSeconds, &Error);
	if (Id.IsEmpty()) return FTestingPlayerContext::DescribeError(Error);
	if (!bReturnJsonOnSuccess) return Id;
	const TSharedRef<FJsonObject> Result = FTestingPlayerContext::MakeSnapshot(*Controller);
	Result->SetBoolField(TEXT("accepted"), true);
	Result->SetStringField(TEXT("sessionId"), Id);
	return FTestingPlayerContext::Serialize(Result);
}

bool UTestingInputToolset::RenewPlayerInput(const FString& SessionId, float TimeoutSeconds, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	ULocalPlayer* Player = Controller ? Controller->GetLocalPlayer() : nullptr;
	UTestingPlayerInputSubsystem* Input = Player ? Player->GetSubsystem<UTestingPlayerInputSubsystem>() : nullptr;
	return Input && Input->RenewPlayerInput(SessionId, TimeoutSeconds);
}

bool UTestingInputToolset::EndPlayerInput(const FString& SessionId, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	ULocalPlayer* Player = Controller ? Controller->GetLocalPlayer() : nullptr;
	UTestingPlayerInputSubsystem* Input = Player ? Player->GetSubsystem<UTestingPlayerInputSubsystem>() : nullptr;
	return Input && Input->EndPlayerInput(SessionId);
}

FString UTestingInputToolset::GetPlayerInputStatus(const FString& SessionId, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller)
	{
		return FTestingPlayerContext::DescribeInvalidContext();
	}
	FGuid Id;
	ULocalPlayer* Player = Controller->GetLocalPlayer();
	const UTestingPlayerInputSubsystem* Input = Player ? Player->GetSubsystem<UTestingPlayerInputSubsystem>() : nullptr;
	if (!Input || !FGuid::Parse(SessionId, Id) || !Id.IsValid())
	{
		return FTestingPlayerContext::DescribeError(TEXT("An active local player and valid input session ID are required."));
	}
	const TCHAR* Status = TEXT("unavailable");
	switch (Input->GetPlayerInputStatus(Id))
	{
	case ETestingInputStatus::Held: Status = TEXT("held"); break;
	case ETestingInputStatus::Released: Status = TEXT("released"); break;
	case ETestingInputStatus::Expired: Status = TEXT("expired"); break;
	case ETestingInputStatus::Cancelled: Status = TEXT("cancelled"); break;
	case ETestingInputStatus::Unavailable: break;
	}
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TEXT("sessionId"), SessionId);
	Result->SetStringField(TEXT("status"), Status);
	return FTestingPlayerContext::Serialize(Result);
}
