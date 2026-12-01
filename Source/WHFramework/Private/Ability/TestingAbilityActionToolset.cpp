#include "Ability/TestingAbilityActionToolset.h"

#include "Ability/AbilityActionTypes.h"
#include "Ability/Components/AbilitySystemComponentBase.h"
#include "AbilitySystemBlueprintLibrary.h"
#include "Dom/JsonObject.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Testing/TestingPlayerContext.h"

FString UTestingAbilityActionToolset::GetPlayerAbilityActionResult(const FString& ActivationId, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
	FGuid Id;
	if (!FGuid::Parse(ActivationId, Id) || !Id.IsValid())
	{
		return FTestingPlayerContext::DescribeError(TEXT("A valid ability activation ID is required."));
	}
	APawn* Pawn = Controller->GetPawn();
	const UAbilitySystemComponentBase* Ability = Pawn ?
		Cast<UAbilitySystemComponentBase>(UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Pawn)) : nullptr;
	if (!Ability || Ability->GetAvatarActor() != Pawn)
	{
		return FTestingPlayerContext::DescribeError(TEXT("The player ability system is unavailable."));
	}
	const TSharedRef<FJsonObject> Result = FTestingPlayerContext::MakeSnapshot(*Controller);
	Result->SetStringField(TEXT("activationId"), ActivationId);
	FAbilityActionResult Action;
	if (Ability->GetActionResult(Id, Action))
	{
		Result->SetStringField(TEXT("state"), TEXT("finished"));
		Result->SetStringField(TEXT("outcome"), StaticEnum<EAbilityActionOutcome>()->GetNameStringByValue(static_cast<int64>(Action.Outcome)));
		Result->SetStringField(TEXT("reason"), Action.Reason.ToString());
		Result->SetStringField(TEXT("failureTags"), Action.FailureTags.ToStringSimple());
	}
	else if (Ability->IsActionActive(Id))
	{
		Result->SetStringField(TEXT("state"), TEXT("active"));
	}
	else if (Ability->GetPendingActionHandle(Id).IsValid())
	{
		Result->SetStringField(TEXT("state"), TEXT("pending"));
	}
	else
	{
		Result->SetStringField(TEXT("state"), TEXT("unavailable"));
	}
	return FTestingPlayerContext::Serialize(Result);
}
