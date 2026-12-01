#pragma once

#include "Ability/AbilityInfoTypes.h"
#include "Ability/Actor/AbilityActorInterface.h"

#include "AbilityVitalityInterface.generated.h"

UINTERFACE()
class WHFRAMEWORK_API UAbilityVitalityInterface : public UAbilityActorInterface
{
	GENERATED_BODY()
};

class WHFRAMEWORK_API IAbilityVitalityInterface : public IAbilityActorInterface
{
	GENERATED_BODY()

public:
	virtual void Death(IAbilityVitalityInterface* InKiller) = 0;

	virtual void Kill(IAbilityVitalityInterface* InTarget) = 0;

	virtual void Revive(IAbilityVitalityInterface* InRescuer) = 0;

	virtual bool CanOfferRevive(const IAbilityVitalityInterface* InRescuer) const { return InRescuer && IsDead(); }

	virtual void Static() = 0;

	virtual void UnStatic() = 0;

	virtual void Interrupt(float InDuration = -1.f) = 0;

	virtual void UnInterrupt() = 0;

	virtual bool DoAction(const FGameplayTag& InActionTag) = 0;

	virtual bool StopAction(const FGameplayTag& InActionTag) = 0;


public:
	virtual float GetHealth() const = 0;

	virtual float GetMaxHealth() const = 0;

	virtual void ModifyHealth(float InDeltaValue) = 0;

public:
	virtual bool IsActive() const = 0;

	virtual bool IsDead(bool bCheckDying = true) const = 0;

	virtual bool IsDying() const = 0;

	virtual bool IsWalking(bool bReally = false) const = 0;

	virtual bool IsInterrupting() const = 0;

public:
	virtual FName GetRaceID() const = 0;

	virtual void SetRaceID(FName InRaceID) = 0;

	virtual FString GetHeadInfo() const = 0;

	virtual bool HasActionAbility(const FGameplayTag& InActionTag) const = 0;

	virtual FVitalityActionAbilityData GetActionAbility(const FGameplayTag& InActionTag) = 0;

	virtual TMap<FGameplayTag, FVitalityActionAbilityData> GetActionAbilities() const = 0;

public:
	virtual void HandleDamage(const FGameplayAttribute& DamageAttribute, float DamageValue, float DefendValue, bool bHasCrited, const FHitResult& HitResult, const FGameplayTagContainer& SourceTags, AActor* SourceActor) = 0;

	virtual void HandleRecovery(const FGameplayAttribute& RecoveryAttribute, float RecoveryValue, const FHitResult& HitResult, const FGameplayTagContainer& SourceTags, AActor* SourceActor) = 0;

	virtual void HandleInterrupt(const FGameplayAttribute& InterruptAttribute, float InterruptDuration, const FHitResult& HitResult, const FGameplayTagContainer& SourceTags, AActor* SourceActor) = 0;
};
