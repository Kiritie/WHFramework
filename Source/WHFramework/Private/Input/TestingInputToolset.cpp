#include "Input/TestingInputToolset.h"

#include "Dom/JsonObject.h"
#include "Engine/LocalPlayer.h"
#include "GameFramework/PlayerController.h"
#include "Input/TestingPlayerInputSubsystem.h"
#include "Testing/TestingPlayerContext.h"

FString UTestingInputToolset::BeginPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	ULocalPlayer* Player = Controller ? Controller->GetLocalPlayer() : nullptr;
	UTestingPlayerInputSubsystem* Input = Player ? Player->GetSubsystem<UTestingPlayerInputSubsystem>() : nullptr;
	return Input ? Input->BeginPlayerInput(Action, Value, TimeoutSeconds) : FString();
}

FString UTestingInputToolset::StartPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	ULocalPlayer* Player = Controller->GetLocalPlayer();
	UTestingPlayerInputSubsystem* Input = Player ? Player->GetSubsystem<UTestingPlayerInputSubsystem>() : nullptr;
	if (!Input) return FTestingPlayerContext::DescribeError(TEXT("The input testing subsystem is unavailable."));
	FString Error;
	const FString Id = Input->BeginPlayerInput(Action, Value, TimeoutSeconds, &Error);
	if (Id.IsEmpty()) return FTestingPlayerContext::DescribeError(Error);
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
