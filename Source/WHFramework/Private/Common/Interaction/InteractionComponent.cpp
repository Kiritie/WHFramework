// Fill out your copyright notice in the Description page of Project Settings.


#include "Common/Interaction/InteractionComponent.h"
#include "Common/InteractionTypes.h"

#include "Common/Interaction/InteractionAgentInterface.h"
#include "Common/Interaction/InteractionOptionBase.h"
#include "Common/Interaction/InteractionActionExecution.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "Misc/ScopeExit.h"

UInteractionComponent::UInteractionComponent(const FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer)
{
	PrimaryComponentTick.bCanEverTick = false;
	
	UPrimitiveComponent::SetCollisionProfileName(TEXT("Interaction"));
	InitBoxExtent(FVector(100.f, 100.f, 100.f));
	OnComponentBeginOverlap.AddDynamic(this, &UInteractionComponent::OnBeginOverlap);
	OnComponentEndOverlap.AddDynamic(this, &UInteractionComponent::OnEndOverlap);
}

void UInteractionComponent::BeginPlay()
{
	Super::BeginPlay();
}

void UInteractionComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	bEndingPlay = true;
	CancelInteractions();
	TArray<TWeakObjectPtr<UObject>> RemainingOwners;
	InteractionOwners.GetKeys(RemainingOwners);
	for (const TWeakObjectPtr<UObject>& Owner : RemainingOwners)
	{
		if (Owner.IsValid()) EndInteraction(Owner.Get());
	}
	IInteractionAgentInterface* Agent = GetInteractionAgent();
	if (Agent)
	{
		if (IInteractionAgentInterface* Other = Agent->GetInteractingAgent(); Other && Other != Agent) Other->GetInteractionComponent()->CancelInteractionsFor(GetOwner());
		const auto Targets = Agent->GetOverlappingAgents();
		for (IInteractionAgentInterface* Target : Targets) OnAgentLeave(Target);
		Agent->SetInteractingAgent(nullptr, true);
	}
	InteractionOwners.Reset();
	SetSelectedTarget(nullptr);
	Super::EndPlay(EndPlayReason);
}

void UInteractionComponent::OnBeginOverlap(UPrimitiveComponent* OverlappedComponent, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex, bool bFromSweep, const FHitResult& SweepResult)
{
	if(!GetInteractionAgent() || GetInteractionAgent()->GetInteractAgentType() == EInteractAgentType::None || OtherActor == GetOwner()) return;

	if(IInteractionAgentInterface* OtherInteractionAgent = Cast<IInteractionAgentInterface>(OtherActor))
	{
		OnAgentEnter(OtherInteractionAgent, GetInteractionAgent()->GetInteractAgentType() == EInteractAgentType::Passivity);
	}
}

void UInteractionComponent::OnEndOverlap(UPrimitiveComponent* OverlappedComponent, AActor* OtherActor, UPrimitiveComponent* OtherComp, int32 OtherBodyIndex)
{
	if(!GetInteractionAgent() || GetInteractionAgent()->GetInteractAgentType() == EInteractAgentType::None || OtherActor == GetOwner()) return;
	if (IsOverlappingActor(OtherActor)) return;

	if(IInteractionAgentInterface* OtherInteractionAgent = Cast<IInteractionAgentInterface>(OtherActor))
	{
		OnAgentLeave(OtherInteractionAgent, GetInteractionAgent()->GetInteractAgentType() == EInteractAgentType::Passivity);
	}
}

bool UInteractionComponent::OnAgentEnter(IInteractionAgentInterface* InInteractionAgent, bool bPassive)
{
	if(!GetInteractionAgent()->IsInteractable(InInteractionAgent) || GetInteractionAgent()->GetOverlappingAgents().Contains(InInteractionAgent)) return false;
	
	GetInteractionAgent()->GetOverlappingAgents().Add(InInteractionAgent);
	GetInteractionAgent()->OnEnterInteractionRange(InInteractionAgent);
	InInteractionAgent->GetInteractionComponent()->OnAgentEnter(GetInteractionAgent(), !bPassive);
	RefreshTargets();
	return true;
}

bool UInteractionComponent::OnAgentLeave(IInteractionAgentInterface* InInteractionAgent, bool bPassive)
{
	if(!GetInteractionAgent()->GetOverlappingAgents().Contains(InInteractionAgent)) return false;

	GetInteractionAgent()->GetOverlappingAgents().Remove(InInteractionAgent);
	GetInteractionAgent()->OnLeaveInteractionRange(InInteractionAgent);
	InInteractionAgent->GetInteractionComponent()->OnAgentLeave(GetInteractionAgent(), !bPassive);
	RefreshTargets();
	return true;
}

TArray<AActor*> UInteractionComponent::GetAvailableTargets() const
{
	TArray<AActor*> Targets;
	IInteractionAgentInterface* Agent = GetInteractionAgent();
	if (!Agent || !IsInteractable() || bEndingPlay) return Targets;
	for (IInteractionAgentInterface* Target : Agent->GetOverlappingAgents())
	{
		AActor* Actor = Cast<AActor>(Target);
		if (!IsValid(Actor) || !Agent->IsInteractable(Target)) continue;
		if (UInteractionComponent* Component = Target->GetInteractionComponent(); Component &&
			Component->CanBeginInteraction(GetOwner()) && !Component->GetOptions(GetOwner()).IsEmpty()) Targets.Add(Actor);
	}
	return Targets;
}

bool UInteractionComponent::NextTarget()
{
	if (GetInteractionAgent()->GetInteractingAgent()) return false;
	const TArray<AActor*> Targets = GetAvailableTargets();
	if (Targets.Num() < 2) return false;
	const int32 Index = Targets.IndexOfByKey(GetSelectedTarget());
	SetSelectedTarget(Targets[(Index + 1) % Targets.Num()]);
	return true;
}

void UInteractionComponent::SetSelectedTarget(AActor* InTarget)
{
	if (SelectedTarget == InTarget) return;
	SelectedTarget = InTarget;
	GetInteractionAgent()->OnInteractionTargetChanged(InTarget);
}

void UInteractionComponent::RefreshTargets()
{
	if (bEndingPlay) return;
	if (bAutoSelectTarget && !GetInteractionAgent()->GetInteractingAgent())
	{
		const auto Targets = GetAvailableTargets();
		if (!Targets.Contains(GetSelectedTarget())) SetSelectedTarget(Targets.IsEmpty() ? nullptr : Targets[0]);
	}
	OnTargetsChanged.Broadcast();
}

void UInteractionComponent::NotifyAvailabilityChanged()
{
	RefreshTargets();
	const auto Agents = GetInteractionAgent()->GetOverlappingAgents();
	for (IInteractionAgentInterface* Agent : Agents) Agent->GetInteractionComponent()->RefreshTargets();
}

bool UInteractionComponent::BeginInteraction(AActor* InInteractor, UObject* InOwner)
{
	IInteractionAgentInterface* Agent = Cast<IInteractionAgentInterface>(InInteractor);
	IInteractionAgentInterface* Target = GetInteractionAgent();
	if (!IsValid(InOwner) || !CanBeginInteraction(InInteractor)) return false;
	if (const TWeakObjectPtr<AActor>* Existing = InteractionOwners.Find(InOwner); Existing && Existing->Get() != InInteractor) return false;
	InteractionOwners.Add(InOwner, InInteractor);
	if (bAllowConcurrentInteractions && Agent != Target)
	{
		if (!Agent->InteractingAgent)
		{
			Agent->InteractingAgent = Target;
			Agent->OnEnterInteract(Target);
			Target->OnEnterInteract(Agent);
		}
	}
	else if (!Target->GetInteractingAgent()) Target->SetInteractingAgent(Agent);
	NotifyAvailabilityChanged();
	return true;
}

bool UInteractionComponent::CanBeginInteraction(AActor* InInteractor) const
{
	IInteractionAgentInterface* Agent = Cast<IInteractionAgentInterface>(InInteractor);
	IInteractionAgentInterface* Target = GetInteractionAgent();
	return IsValid(InInteractor) && Agent && Target && IsInteractable() && !bEndingPlay && !bCancelling &&
		Agent->GetInteractionComponent()->IsInteractable() && !Agent->GetInteractionComponent()->bEndingPlay && !Agent->GetInteractionComponent()->bCancelling &&
		(!Agent->GetInteractingAgent() || Agent->GetInteractingAgent() == Target) &&
		(!Target->GetInteractingAgent() || Target->GetInteractingAgent() == Agent) &&
		(Agent != Target || InteractionOwners.IsEmpty() || HasInteractionFor(InInteractor));
}

bool UInteractionComponent::HasInteractionFor(const AActor* InInteractor) const
{
	if (!IsValid(InInteractor)) return false;
	for (const auto& Owner : InteractionOwners)
	{
		if (Owner.Key.IsValid() && Owner.Value.Get() == InInteractor) return true;
	}
	return false;
}

void UInteractionComponent::EndInteraction(UObject* InOwner)
{
	const TWeakObjectPtr<AActor>* Participant = InteractionOwners.Find(InOwner);
	if (!Participant) return;
	const TWeakObjectPtr<AActor> PreviousParticipant = *Participant;
	InteractionOwners.Remove(InOwner);
	if (bAllowConcurrentInteractions && PreviousParticipant.Get() != GetOwner())
	{
		AActor* ParticipantActor = PreviousParticipant.Get();
		if (ParticipantActor && !HasInteractionFor(ParticipantActor))
		{
			IInteractionAgentInterface* ParticipantAgent = Cast<IInteractionAgentInterface>(ParticipantActor);
			IInteractionAgentInterface* Target = GetInteractionAgent();
			if (ParticipantAgent && ParticipantAgent != Target && ParticipantAgent->InteractingAgent == Target)
			{
				ParticipantAgent->InteractingAgent = nullptr;
				ParticipantAgent->OnLeaveInteract(Target);
				Target->OnLeaveInteract(ParticipantAgent);
				ParticipantAgent->GetInteractionComponent()->RefreshTargets();
			}
		}
		NotifyAvailabilityChanged();
		return;
	}
	if (!InteractionOwners.IsEmpty()) return;
	IInteractionAgentInterface* Agent = GetInteractionAgent()->GetInteractingAgent();
	GetInteractionAgent()->SetInteractingAgent(nullptr, true);
	if (Agent) Agent->GetInteractionComponent()->RefreshTargets();
	NotifyAvailabilityChanged();
}

bool UInteractionComponent::IsInteractable() const
{
	return GetGenerateOverlapEvents();
}

void UInteractionComponent::SetInteractable(bool bValue)
{
	SetGenerateOverlapEvents(bValue);
	if (!HasBegunPlay()) return;
	if (!bValue)
	{
		IInteractionAgentInterface* Other = GetInteractionAgent()->GetInteractingAgent();
		CancelInteractions();
		if (Other && Other != GetInteractionAgent()) Other->GetInteractionComponent()->CancelInteractionsFor(GetOwner());
	}
	NotifyAvailabilityChanged();
}

IInteractionAgentInterface* UInteractionComponent::GetInteractionAgent() const
{
	return Cast<IInteractionAgentInterface>(GetOwner());
}

FInteractionContext UInteractionComponent::MakeInteractionContext(AActor* InInteractor) const
{
	FInteractionContext Context;
	Context.Interactor = InInteractor;
	Context.Target = GetOwner();
	Context.Player = Cast<APlayerController>(InInteractor);
	if (APawn* Pawn = Cast<APawn>(InInteractor)) Context.Player = Cast<APlayerController>(Pawn->GetController());
	return Context;
}

TArray<FInteractionOptionView> UInteractionComponent::GetOptions(AActor* InInteractor) const
{
	TArray<FInteractionOptionView> Views;
	if (!IsValid(InInteractor) || !IsValid(GetOwner()) || !IsInteractable() || bEndingPlay) return Views;
	const FInteractionContext Context = MakeInteractionContext(InInteractor);
	TSet<FGameplayTag> IDs;
	for (const UInteractionOptionBase* Option : Options)
	{
		if (!Option || !Option->OptionTag.IsValid() || IDs.Contains(Option->OptionTag)) continue;
		if (!Option->IsVisible(Context)) continue;
		IDs.Add(Option->OptionTag);
		FInteractionOptionView View;
		View.Option = const_cast<UInteractionOptionBase*>(Option);
		View.OptionTag = Option->OptionTag;
		View.DisplayName = Option->GetDisplayName(Context);
		View.Priority = Option->Priority;
		View.bEnabled = Option->IsEnabled(Context, View.DisabledReason);
		Views.Add(View);
	}
	Views.StableSort([](const FInteractionOptionView& A, const FInteractionOptionView& B) { return A.Priority > B.Priority; });
	return Views;
}

bool UInteractionComponent::ExecuteOption(AActor* InInteractor, FGameplayTag InOptionTag, FText& OutReason)
{
	const TSet<FGameplayTag>* Executing = ExecutingOptions.Find(InInteractor);
	if (!InInteractor || (Executing && Executing->Contains(InOptionTag)) || GetRunningAction(InOptionTag, InInteractor) || !IsInteractable() || bEndingPlay) return false;
	IInteractionAgentInterface* InteractorAgent = Cast<IInteractionAgentInterface>(InInteractor);
	IInteractionAgentInterface* TargetAgent = GetInteractionAgent();
	if (!InteractorAgent || !TargetAgent || (InteractorAgent != TargetAgent && !TargetAgent->IsOverlapping(InteractorAgent) &&
		TargetAgent->GetInteractingAgent() != InteractorAgent && !HasInteractionFor(InInteractor)))
	{
		OutReason = NSLOCTEXT("Interaction", "OutOfRange", "目标已离开交互范围。");
		return false;
	}
	const auto Views = GetOptions(InInteractor);
	const FInteractionOptionView* View = Views.FindByPredicate([InOptionTag](const FInteractionOptionView& Item) { return Item.OptionTag == InOptionTag; });
	if (!View || !View->bEnabled)
	{
		OutReason = View ? View->DisabledReason : NSLOCTEXT("Interaction", "Unavailable", "选项已不可用。");
		return false;
	}
	return ExecuteOptionObject(InInteractor, View->Option, OutReason);
}

bool UInteractionComponent::ExecuteOptionObject(AActor* InInteractor, const UInteractionOptionBase* InOption, FText& OutReason)
{
	const FGameplayTag OptionTag = InOption ? InOption->OptionTag : FGameplayTag();
	const TSet<FGameplayTag>* Executing = ExecutingOptions.Find(InInteractor);
	if (!InInteractor || !InOption || !OptionTag.IsValid() || (Executing && Executing->Contains(OptionTag)) || GetRunningAction(OptionTag, InInteractor) || !IsInteractable() || bEndingPlay) return false;
	IInteractionAgentInterface* InteractorAgent = Cast<IInteractionAgentInterface>(InInteractor);
	IInteractionAgentInterface* TargetAgent = GetInteractionAgent();
	if (!InteractorAgent || !TargetAgent || (InteractorAgent != TargetAgent && !TargetAgent->IsOverlapping(InteractorAgent) &&
		TargetAgent->GetInteractingAgent() != InteractorAgent && !HasInteractionFor(InInteractor)))
	{
		OutReason = NSLOCTEXT("Interaction", "OutOfRange", "目标已离开交互范围。");
		return false;
	}

	const FInteractionContext Context = MakeInteractionContext(InInteractor);
	TSet<FGameplayTag> VisibleTags;
	const UInteractionOptionBase* ValidatedOption = nullptr;
	for(const UInteractionOptionBase* Option : Options)
	{
		if(!Option || !Option->OptionTag.IsValid() || !Option->IsVisible(Context) || VisibleTags.Contains(Option->OptionTag)) continue;
		VisibleTags.Add(Option->OptionTag);
		if(Option == InOption)
		{
			ValidatedOption = Option;
			break;
		}
	}
	if(!ValidatedOption)
	{
		OutReason = NSLOCTEXT("Interaction", "Unavailable", "选项已不可用。");
		return false;
	}
	if(!ValidatedOption->IsEnabled(Context, OutReason)) return false;

	bool bSucceeded = false;
	ExecutingOptions.FindOrAdd(InInteractor).Add(OptionTag);
	ON_SCOPE_EXIT
	{
		if (TSet<FGameplayTag>* Active = ExecutingOptions.Find(InInteractor))
		{
			Active->Remove(OptionTag);
			if (Active->IsEmpty()) ExecutingOptions.Remove(InInteractor);
		}
	};
	TArray<UInteractionActionExecution*> Started;
	bSucceeded = true;
	for (UInteractionActionBase* Action : ValidatedOption->Actions)
	{
		if (!Action)
		{
			bSucceeded = false;
			break;
		}
		UInteractionActionExecution* Execution = NewObject<UInteractionActionExecution>(this);
		ActiveActions.Add(Execution);
		Started.Add(Execution);
		if (!Execution->Start(Action, Context, OptionTag, OutReason))
		{
			bSucceeded = false;
			break;
		}
	}
	if (!bSucceeded) for (UInteractionActionExecution* Execution : Started) Execution->Cancel();
	NotifyOptionsChanged();
	return bSucceeded;
}

UInteractionActionExecution* UInteractionComponent::GetRunningAction(FGameplayTag InOptionTag, const AActor* InInteractor) const
{
	for (UInteractionActionExecution* Execution : ActiveActions)
	{
		if (Execution->GetOptionTag() == InOptionTag && Execution->GetState() == EInteractionActionState::Running &&
			(!InInteractor || Execution->GetContext().Interactor == InInteractor)) return Execution;
	}
	return nullptr;
}

void UInteractionComponent::OnActionEnded(UInteractionActionExecution* InExecution)
{
	ActiveActions.Remove(InExecution);
	EndInteraction(InExecution);
	OnOptionsChanged.Broadcast();
}

void UInteractionComponent::CancelInteractions()
{
	if (bCancelling) return;
	TGuardValue<bool> Guard(bCancelling, true);
	const auto Actions = ActiveActions;
	for (UInteractionActionExecution* Execution : Actions) Execution->Cancel();
	OnInteractionCancelled.Broadcast();
}

void UInteractionComponent::CancelInteractionsFor(AActor* InInteractor)
{
	if (!InInteractor || bCancelling) return;
	if (!bAllowConcurrentInteractions)
	{
		if (HasInteractionFor(InInteractor) || GetInteractionAgent()->GetInteractingAgent() == Cast<IInteractionAgentInterface>(InInteractor))
		{
			CancelInteractions();
		}
		return;
	}
	TGuardValue<bool> Guard(bCancelling, true);
	const auto Actions = ActiveActions;
	for (UInteractionActionExecution* Execution : Actions)
	{
		if (Execution && Execution->GetContext().Interactor == InInteractor) Execution->Cancel();
	}
	OnInteractionParticipantCancelled.Broadcast(InInteractor);
}

void UInteractionComponent::FinishActions(FGameplayTag InOptionTag, const AActor* InInteractor)
{
	const auto Actions = ActiveActions;
	for (UInteractionActionExecution* Execution : Actions)
	{
		if (Execution->GetOptionTag() == InOptionTag && (!InInteractor || Execution->GetContext().Interactor == InInteractor))
		{
			Execution->Finish();
		}
	}
}

void UInteractionComponent::NotifyOptionsChanged()
{
	OnOptionsChanged.Broadcast();
	NotifyAvailabilityChanged();
}
