#include "Testing/TestingPlayerContext.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/ObjectKey.h"

TArray<APlayerController*> FTestingPlayerContext::GetLocalControllers()
{
	TArray<APlayerController*> Players;
	if (!GEngine)
	{
		return Players;
	}
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		if (Context.WorldType != EWorldType::PIE && Context.WorldType != EWorldType::Game)
		{
			continue;
		}
		UWorld* World = Context.World();
		const UGameInstance* Instance = World ? World->GetGameInstance() : nullptr;
		if (!Instance)
		{
			continue;
		}
		for (ULocalPlayer* Player : Instance->GetLocalPlayers())
		{
			APlayerController* Controller = Player ? Player->GetPlayerController(World) : nullptr;
			if (Controller && Controller->GetWorld() == World && Controller->IsLocalController())
			{
				Players.AddUnique(Controller);
			}
		}
	}
	return Players;
}

FString FTestingPlayerContext::MakeContextId(const APlayerController& Controller)
{
	FObjectKey ControllerKey(&Controller);
	FObjectKey WorldKey(Controller.GetWorld());
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	Writer << WorldKey << ControllerKey;
	return BytesToHex(Bytes.GetData(), Bytes.Num());
}

TSharedRef<FJsonObject> FTestingPlayerContext::DescribePlayers()
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	TArray<TSharedPtr<FJsonValue>> Candidates;
	for (const APlayerController* Controller : GetLocalControllers())
	{
		const TSharedRef<FJsonObject> Candidate = MakeShared<FJsonObject>();
		Candidate->SetStringField(TEXT("playerContext"), MakeContextId(*Controller));
		Candidate->SetStringField(TEXT("world"), Controller->GetWorld()->GetPathName());
		Candidate->SetStringField(TEXT("controller"), Controller->GetPathName());
		Candidates.Add(MakeShared<FJsonValueObject>(Candidate));
	}
	Result->SetArrayField(TEXT("players"), Candidates);
	return Result;
}

APlayerController* FTestingPlayerContext::ResolveController(const FString& PlayerContext)
{
	const TArray<APlayerController*> Players = GetLocalControllers();
	if (PlayerContext.IsEmpty())
	{
		return Players.Num() == 1 ? Players[0] : nullptr;
	}
	for (APlayerController* Controller : Players)
	{
		if (MakeContextId(*Controller) == PlayerContext)
		{
			return Controller;
		}
	}
	return nullptr;
}

FString FTestingPlayerContext::DescribeInvalidContext()
{
	const TSharedRef<FJsonObject> Result = DescribePlayers();
	Result->SetBoolField(TEXT("success"), false);
	Result->SetStringField(TEXT("error"), TEXT("Select a current player context from the available players."));
	return Serialize(Result);
}

FString FTestingPlayerContext::DescribeError(const FString& Error)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), false);
	Result->SetStringField(TEXT("error"), Error);
	return Serialize(Result);
}

TSharedRef<FJsonObject> FTestingPlayerContext::MakeSnapshot(const APlayerController& Controller)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), true);
	SetSnapshotContext(Controller, *Result);
	return Result;
}

void FTestingPlayerContext::SetSnapshotContext(const APlayerController& Controller, FJsonObject& Result)
{
	Result.SetStringField(TEXT("playerContext"), MakeContextId(Controller));
	Result.SetStringField(TEXT("controller"), Controller.GetPathName());
	Result.SetStringField(TEXT("world"), Controller.GetWorld()->GetPathName());
	Result.SetNumberField(TEXT("worldSeconds"), Controller.GetWorld()->GetTimeSeconds());
	if (const APawn* Pawn = Controller.GetPawn()) Result.SetStringField(TEXT("pawn"), Pawn->GetPathName());
}

FString FTestingPlayerContext::Serialize(const TSharedRef<FJsonObject>& Result)
{
	FString Json;
	FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json));
	return Json;
}
