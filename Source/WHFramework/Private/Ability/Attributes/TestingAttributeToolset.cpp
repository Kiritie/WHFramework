#include "Ability/Attributes/TestingAttributeToolset.h"

#include "Ability/Attributes/AttributeSetBase.h"
#include "Ability/Attributes/TestingAttributeObservation.h"
#include "Ability/Attributes/VitalityAttributeSetBase.h"
#include "Ability/Vitality/AbilityVitalityInterface.h"
#include "AbilitySystemBlueprintLibrary.h"
#include "AbilitySystemComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Character.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Testing/TestingPlayerContext.h"

FString UTestingAttributeToolset::GetPlayerAttributes(const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	if (!Controller)
	{
		return FTestingPlayerContext::DescribeInvalidContext();
	}
	APawn* Pawn = Controller->GetPawn();
	const UAbilitySystemComponent* Ability = Pawn ? UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Pawn) : nullptr;
	if (!Ability)
	{
		return FTestingPlayerContext::DescribeError(TEXT("Player ability system is not available."));
	}
	TArray<TSharedPtr<FJsonValue>> AttributeSets;
	for (UAttributeSet* Spawned : Ability->GetSpawnedAttributes())
	{
		if (UAttributeSetBase* Attributes = Cast<UAttributeSetBase>(Spawned))
		{
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("class"), Attributes->GetClass()->GetPathName());
			Row->SetObjectField(TEXT("attributes"), FTestingAttributeObservation::Capture(*Attributes));
			AttributeSets.Add(MakeShared<FJsonValueObject>(Row));
		}
	}
	const TSharedRef<FJsonObject> Result = FTestingPlayerContext::MakeSnapshot(*Controller);
	Result->SetStringField(TEXT("player"), Pawn->GetPathName());
	Result->SetArrayField(TEXT("attributeSets"), AttributeSets);
	return FTestingPlayerContext::Serialize(Result);
}

FString UTestingAttributeToolset::SetCharacterAttribute(const FString& ActorPath, FName AttributeName, float Value, bool bAdd, const FString& PlayerContext)
{
	APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
	APawn* Player = Controller ? Controller->GetPawn() : nullptr;
	UWorld* World = Controller ? Controller->GetWorld() : nullptr;
	if (!Player || !World || World->WorldType != EWorldType::PIE || World->GetNetMode() != NM_Standalone || !FMath::IsFinite(Value))
	{
		return FTestingPlayerContext::DescribeError(TEXT("Attribute changes require a local standalone PIE player and a finite value."));
	}
	ACharacter* Target = ActorPath.IsEmpty() ? Cast<ACharacter>(Player) : nullptr;
	if (!ActorPath.IsEmpty())
	{
		for (TActorIterator<ACharacter> It(World); It; ++It)
		{
			if (It->GetPathName() == ActorPath)
			{
				Target = *It;
				break;
			}
		}
	}
	if (!IsValid(Target) || !Target->HasAuthority() || FVector::DistSquared(Target->GetActorLocation(), Player->GetActorLocation()) > FMath::Square(3000.f))
	{
		return FTestingPlayerContext::DescribeError(TEXT("Target must be an authoritative character within 3000 units of the player."));
	}
	UAbilitySystemComponent* Ability = UAbilitySystemBlueprintLibrary::GetAbilitySystemComponent(Target);
	FGameplayAttribute Selected;
	int32 Matches = 0;
	if (Ability)
	{
		for (UAttributeSet* Spawned : Ability->GetSpawnedAttributes())
		{
			if (const UAttributeSetBase* Attributes = Cast<UAttributeSetBase>(Spawned))
			{
				for (const FGameplayAttribute& Attribute : Attributes->GetAllAttributes())
				{
					if (FName(*Attribute.GetName()) == AttributeName)
					{
						Selected = Attribute;
						++Matches;
					}
				}
			}
		}
	}
	if (Matches != 1)
	{
		return FTestingPlayerContext::DescribeError(TEXT("Attribute was not found or its name is ambiguous."));
	}
	const float Before = Ability->GetNumericAttribute(Selected);
	const float BaseBefore = Ability->GetNumericAttributeBase(Selected);
	const FString TargetPath = Target->GetPathName();
	const TWeakObjectPtr<UAbilitySystemComponent> WeakAbility = Ability;
	if (Selected == UVitalityAttributeSetBase::GetHealthAttribute())
	{
		IAbilityVitalityInterface* Vitality = Cast<IAbilityVitalityInterface>(Target);
		if (!Vitality || Vitality->IsDead()) return FTestingPlayerContext::DescribeError(TEXT("A living vitality target is required to change health."));
		const float Desired = FMath::Clamp(bAdd ? Before + Value : Value, 0.f, Vitality->GetMaxHealth());
		const float Delta = Desired - Before;
		if (Delta < 0.f) Vitality->HandleDamage(UVitalityAttributeSetBase::GetRealDamageAttribute(), -Delta, 0.f, false, FHitResult(), FGameplayTagContainer(), Target);
		else if (Delta > 0.f) Vitality->HandleRecovery(UVitalityAttributeSetBase::GetHealthRecoveryAttribute(), Delta, FHitResult(), FGameplayTagContainer(), Target);
	}
	else
	{
		const float Desired = bAdd ? BaseBefore + Value : Value;
		if (!FMath::IsFinite(Desired)) return FTestingPlayerContext::DescribeError(TEXT("The resulting attribute value is not finite."));
		Ability->SetNumericAttributeBase(Selected, Desired);
	}
	if (!WeakAbility.IsValid()) return FTestingPlayerContext::DescribeError(TEXT("The target ability system was destroyed during the attribute change."));
	const TSharedRef<FJsonObject> Result = FTestingPlayerContext::MakeSnapshot(*Controller);
	Result->SetStringField(TEXT("target"), TargetPath);
	Result->SetStringField(TEXT("attribute"), AttributeName.ToString());
	Result->SetNumberField(TEXT("before"), Before);
	Result->SetNumberField(TEXT("after"), Ability->GetNumericAttribute(Selected));
	Result->SetNumberField(TEXT("baseBefore"), BaseBefore);
	Result->SetNumberField(TEXT("baseAfter"), Ability->GetNumericAttributeBase(Selected));
	return FTestingPlayerContext::Serialize(Result);
}
