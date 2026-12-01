// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "Common/InteractionTypes.h"
#include "Common/CommonTypes.h"
#include "Components/BoxComponent.h"
#include "InteractionComponent.generated.h"

class IInteractionAgentInterface;
class UInteractionOptionBase;
class UInteractionActionExecution;
/**
 * 
 */
UCLASS(ClassGroup="Collision", editinlinenew, meta=(DisplayName="Interaction", BlueprintSpawnableComponent))
class WHFRAMEWORK_API UInteractionComponent : public UBoxComponent
{
	GENERATED_BODY()

public:
	UInteractionComponent(const FObjectInitializer& ObjectInitializer);

protected:
	// Called when the game starts or when spawned
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	UFUNCTION()
	virtual void OnBeginOverlap(UPrimitiveComponent* OverlappedComponent, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult);

	UFUNCTION()
	virtual void OnEndOverlap(UPrimitiveComponent* OverlappedComponent, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex);

public:
	virtual bool OnAgentEnter(IInteractionAgentInterface* InInteractionAgent, bool bPassive = false);

	virtual bool OnAgentLeave(IInteractionAgentInterface* InInteractionAgent, bool bPassive = false);

public:
	UFUNCTION(BlueprintPure)
	TArray<AActor*> GetAvailableTargets() const;

	UFUNCTION(BlueprintCallable)
	bool NextTarget();

	UFUNCTION(BlueprintPure)
	AActor* GetSelectedTarget() const { return SelectedTarget.Get(); }

	UFUNCTION(BlueprintCallable)
	void SetSelectedTarget(AActor* InTarget);

	UPROPERTY(EditAnywhere)
	bool bAutoSelectTarget = false;

	// 默认保持独占；仅具备按参与者清理能力的目标可启用共享。
	UPROPERTY(EditAnywhere)
	bool bAllowConcurrentInteractions = false;

	bool BeginInteraction(AActor* InInteractor, UObject* InOwner);
	bool CanBeginInteraction(AActor* InInteractor) const;
	bool HasInteractionFor(const AActor* InInteractor) const;
	void EndInteraction(UObject* InOwner);
	void RefreshTargets();
	void OnActionEnded(UInteractionActionExecution* InExecution);
	void CancelInteractions();
	void CancelInteractionsFor(AActor* InInteractor);
	void FinishActions(FGameplayTag InOptionTag, const AActor* InInteractor = nullptr);
	UInteractionActionExecution* GetRunningAction(FGameplayTag InOptionTag, const AActor* InInteractor = nullptr) const;

	UPROPERTY(BlueprintAssignable)
	FOnInteractionTargetsChanged OnTargetsChanged;

	UPROPERTY(BlueprintAssignable)
	FOnInteractionCancelled OnInteractionCancelled;

	UPROPERTY(BlueprintAssignable)
	FOnInteractionParticipantCancelled OnInteractionParticipantCancelled;

	UFUNCTION(BlueprintPure)
	TArray<FInteractionOptionView> GetOptions(AActor* InInteractor) const;

	UFUNCTION(BlueprintCallable)
	bool ExecuteOption(AActor* InInteractor, FGameplayTag InOptionTag, FText& OutReason);

	bool ExecuteOptionObject(AActor* InInteractor, const UInteractionOptionBase* InOption, FText& OutReason);

	UFUNCTION(BlueprintCallable)
	void NotifyOptionsChanged();

	UPROPERTY(EditAnywhere, Instanced, BlueprintReadOnly)
	TArray<UInteractionOptionBase*> Options;

	UPROPERTY(BlueprintAssignable)
	FOnInteractionOptionsChanged OnOptionsChanged;

protected:
	TMap<TWeakObjectPtr<AActor>, TSet<FGameplayTag>> ExecutingOptions;
	// 交互所有者可能属于同一个参与者的多个动作；记录参与者以便按会话结束。
	TMap<TWeakObjectPtr<UObject>, TWeakObjectPtr<AActor>> InteractionOwners;
	UPROPERTY(Transient)
	TArray<UInteractionActionExecution*> ActiveActions;
	bool bEndingPlay = false;
	bool bCancelling = false;
	TWeakObjectPtr<AActor> SelectedTarget;
	void NotifyAvailabilityChanged();
	FInteractionContext MakeInteractionContext(AActor* InInteractor) const;

public:
	virtual bool IsInteractable() const;
	
	virtual void SetInteractable(bool bValue);

	virtual IInteractionAgentInterface* GetInteractionAgent() const;
};
