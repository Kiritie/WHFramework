#include "Task/TestingTaskToolset.h"

#include "Testing/TestingPlayerContext.h"
#include "Dom/JsonObject.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Scene/Actor/SceneActorInterface.h"
#include "Task/TestingTaskObservation.h"

FString UTestingTaskToolset::GetPlayerTaskSnapshot(const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller)
	{
		return FTestingPlayerContext::DescribeInvalidContext();
	}
	const APawn* Pawn = Controller->GetPawn();
	const FGuid PlayerId = Pawn && Pawn->Implements<USceneActorInterface>() ? ISceneActorInterface::Execute_GetActorID(Pawn) : FGuid();
	const TSharedRef<FJsonObject> Result = FTestingTaskObservation::Capture(*Controller->GetWorld(), PlayerId);
	FTestingPlayerContext::SetSnapshotContext(*Controller, *Result);
	if (Pawn)
	{
		Result->SetStringField(TEXT("player"), Pawn->GetPathName());
	}
	return FTestingPlayerContext::Serialize(Result);
}
