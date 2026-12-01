#pragma once

#include "Containers/Ticker.h"
#include "Subsystems/LocalPlayerSubsystem.h"
#include "TestingPlayerInputSubsystem.generated.h"

class APawn;
class APlayerController;
class UInputAction;

USTRUCT()
struct FTestingHeldInput
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	TObjectPtr<const UInputAction> Action;
	double Deadline = 0.0;
};

enum class ETestingInputStatus : uint8
{
	Unavailable,
	Held,
	Released,
	Expired,
	Cancelled
};

UCLASS()
class WHFRAMEWORK_API UTestingPlayerInputSubsystem : public ULocalPlayerSubsystem
{
	GENERATED_BODY()

public:
	virtual void Deinitialize() override;
	FString BeginPlayerInput(const UInputAction* Action, FVector Value, float TimeoutSeconds, FString* OutError = nullptr);
	bool RenewPlayerInput(const FString& SessionId, float TimeoutSeconds);
	bool EndPlayerInput(const FString& SessionId);
	ETestingInputStatus GetPlayerInputStatus(const FGuid& SessionId) const;
	void CancelPlayerInputs();

private:
	struct FFinishedInput
	{
		FGuid SessionId;
		ETestingInputStatus Status;
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<APlayerController> Controller;
	};

	bool IsInputContextCurrent() const;
	bool TickPlayerInput(float DeltaTime);
	void ReleasePlayerInputs();
	void StopPlayerInputAction(const UInputAction* Action) const;
	void RememberFinishedInput(const FGuid& SessionId, ETestingInputStatus Status);

	UPROPERTY(Transient)
	TMap<FGuid, FTestingHeldInput> HeldInputs;
	TArray<FFinishedInput> FinishedInputs;
	TWeakObjectPtr<APlayerController> HeldInputController;
	TWeakObjectPtr<APawn> HeldInputPawn;
	TWeakObjectPtr<UWorld> HeldInputWorld;
	FTSTicker::FDelegateHandle HeldInputTicker;
};
