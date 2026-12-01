#include "Animation/TestingAnimationToolset.h"

#include "Animation/TestingAnimationObservation.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Testing/TestingPlayerContext.h"

FString UTestingAnimationToolset::GetPlayerAnimationSnapshot(const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	APawn* Pawn = Controller->GetPawn();
	if (!Pawn) return FTestingPlayerContext::DescribeError(TEXT("The local player has no possessed pawn."));
	const TSharedRef<FJsonObject> Result = FTestingPlayerContext::MakeSnapshot(*Controller);
	TInlineComponentArray<USkeletalMeshComponent*> MeshComponents(Pawn);
	TArray<TSharedPtr<FJsonValue>> Meshes;
	for (USkeletalMeshComponent* Mesh : MeshComponents)
	{
		const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("mesh"), Mesh->GetPathName());
		Row->SetArrayField(TEXT("animationInstances"), FTestingAnimationObservation::Capture(Mesh));
		Meshes.Add(MakeShared<FJsonValueObject>(Row));
	}
	Result->SetArrayField(TEXT("meshes"), Meshes);
	return FTestingPlayerContext::Serialize(Result);
}
