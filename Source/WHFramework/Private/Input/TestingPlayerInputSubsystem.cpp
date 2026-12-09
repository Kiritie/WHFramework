#include "Input/TestingPlayerInputSubsystem.h"

#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformTime.h"
#include "InputAction.h"

void UTestingPlayerInputSubsystem::Deinitialize()
{
	ReleasePlayerInputs();
	FinishedInputs.Reset();
	Super::Deinitialize();
}

FString UTestingPlayerInputSubsystem::BeginPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds, FString* OutError)
{
	const auto Reject = [OutError](const TCHAR* Error)
	{
		if (OutError) *OutError = Error;
		return FString();
	};
	if (!FMath::IsFinite(TimeoutSeconds) || TimeoutSeconds <= 0.f || TimeoutSeconds > 2.f)
	{
		return Reject(TEXT("The input timeout must be greater than zero and at most two seconds."));
	}
	APlayerController* Controller = GetLocalPlayer()->GetPlayerController(GetWorld());
	APawn* Pawn = Controller ? Controller->GetPawn() : nullptr;
	UEnhancedInputLocalPlayerSubsystem* Input = GetLocalPlayer()->GetSubsystem<UEnhancedInputLocalPlayerSubsystem>();
	if (!Pawn || !Input) return Reject(TEXT("The possessed pawn or Enhanced Input subsystem is unavailable."));
	if (!Action || Value.ContainsNaN() || Value.IsNearlyZero())
	{
		return Reject(TEXT("A valid action and finite, nonzero input value are required."));
	}
	if (!HeldInputs.IsEmpty() && !IsInputContextCurrent())
	{
		ReleasePlayerInputs();
	}
	for (const auto& Entry : HeldInputs)
	{
		if (Entry.Value.Action == Action) return Reject(TEXT("This action is already held. Renew or release its existing input session."));
	}
	HeldInputController = Controller;
	HeldInputPawn = Pawn;
	HeldInputWorld = Controller->GetWorld();
	const FGuid SessionId = FGuid::NewGuid();
	FTestingHeldInput& Held = HeldInputs.Add(SessionId);
	Held.Action = Action;
	Held.Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	Input->StartContinuousInputInjectionForAction(Action, FInputActionValue(Value), {}, {});
	if (!HeldInputTicker.IsValid())
	{
		HeldInputTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UTestingPlayerInputSubsystem::TickPlayerInput));
	}
	return SessionId.ToString();
}

bool UTestingPlayerInputSubsystem::RenewPlayerInput(const FString& SessionId, float TimeoutSeconds)
{
	FGuid Session;
	FTestingHeldInput* Held = FGuid::Parse(SessionId, Session) ? HeldInputs.Find(Session) : nullptr;
	if (!Held ||
		!FMath::IsFinite(TimeoutSeconds) || TimeoutSeconds <= 0.f || TimeoutSeconds > 2.f ||
		FPlatformTime::Seconds() >= Held->Deadline || !IsInputContextCurrent())
	{
		return false;
	}
	Held->Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	return true;
}

bool UTestingPlayerInputSubsystem::EndPlayerInput(const FString& SessionId)
{
	FGuid Session;
	FTestingHeldInput Held;
	if (!FGuid::Parse(SessionId, Session) || !HeldInputs.RemoveAndCopyValue(Session, Held)) return false;
	StopPlayerInputAction(Held.Action);
	ETestingInputStatus Status = ETestingInputStatus::Released;
	if (!IsInputContextCurrent()) Status = ETestingInputStatus::Cancelled;
	else if (FPlatformTime::Seconds() >= Held.Deadline) Status = ETestingInputStatus::Expired;
	RememberFinishedInput(Session, Status);
	if (HeldInputs.IsEmpty()) ReleasePlayerInputs();
	return true;
}

ETestingInputStatus UTestingPlayerInputSubsystem::GetPlayerInputStatus(const FGuid& SessionId) const
{
	UWorld* World = GetWorld();
	const APlayerController* Controller = GetLocalPlayer()->GetPlayerController(World);
	if (const FTestingHeldInput* Held = HeldInputs.Find(SessionId);
		Held && World == HeldInputWorld.Get() && Controller == HeldInputController.Get())
	{
		if (!IsInputContextCurrent()) return ETestingInputStatus::Cancelled;
		return FPlatformTime::Seconds() < Held->Deadline ? ETestingInputStatus::Held : ETestingInputStatus::Expired;
	}
	for (const FFinishedInput& Finished : FinishedInputs)
	{
		if (Finished.SessionId == SessionId && Finished.World.Get() == World && Finished.Controller.Get() == Controller)
		{
			return Finished.Status;
		}
	}
	return ETestingInputStatus::Unavailable;
}

void UTestingPlayerInputSubsystem::CancelPlayerInputs()
{
	ReleasePlayerInputs();
}

bool UTestingPlayerInputSubsystem::IsInputContextCurrent() const
{
	UWorld* World = GetWorld();
	const APlayerController* Controller = GetLocalPlayer()->GetPlayerController(World);
	return World && World == HeldInputWorld.Get() && Controller && Controller == HeldInputController.Get() &&
		HeldInputPawn.IsValid() && Controller->GetPawn() == HeldInputPawn.Get();
}

bool UTestingPlayerInputSubsystem::TickPlayerInput(float)
{
	if (IsInputContextCurrent())
	{
		const double Now = FPlatformTime::Seconds();
		for (auto It = HeldInputs.CreateIterator(); It; ++It)
		{
			if (Now < It.Value().Deadline) continue;
			StopPlayerInputAction(It.Value().Action);
			RememberFinishedInput(It.Key(), ETestingInputStatus::Expired);
			It.RemoveCurrent();
		}
		if (!HeldInputs.IsEmpty()) return true;
	}
	HeldInputTicker.Reset();
	ReleasePlayerInputs();
	return false;
}

void UTestingPlayerInputSubsystem::StopPlayerInputAction(const UInputAction* Action) const
{
	if (UEnhancedInputLocalPlayerSubsystem* Input = GetLocalPlayer()->GetSubsystem<UEnhancedInputLocalPlayerSubsystem>())
	{
		Input->StopContinuousInputInjectionForAction(Action);
	}
}

void UTestingPlayerInputSubsystem::ReleasePlayerInputs()
{
	if (HeldInputTicker.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(HeldInputTicker);
		HeldInputTicker.Reset();
	}
	for (const auto& Entry : HeldInputs)
	{
		StopPlayerInputAction(Entry.Value.Action);
		RememberFinishedInput(Entry.Key, ETestingInputStatus::Cancelled);
	}
	HeldInputs.Reset();
	HeldInputController.Reset();
	HeldInputPawn.Reset();
	HeldInputWorld.Reset();
}

void UTestingPlayerInputSubsystem::RememberFinishedInput(const FGuid& SessionId, ETestingInputStatus Status)
{
	constexpr int32 MaxFinishedInputs = 32;
	if (FinishedInputs.Num() == MaxFinishedInputs)
	{
		FinishedInputs.RemoveAt(0, EAllowShrinking::No);
	}
	FinishedInputs.Add({SessionId, Status, HeldInputWorld, HeldInputController});
}
