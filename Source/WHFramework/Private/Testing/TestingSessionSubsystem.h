#pragma once

#include "Containers/Ticker.h"
#include "Subsystems/LocalPlayerSubsystem.h"
#include "TestingSessionSubsystem.generated.h"

class APlayerController;
class APawn;
class FJsonObject;

/** 每个本地玩家的游玩记录随当前世界和受控角色存续。 */
UCLASS()
class UTestingSessionSubsystem : public ULocalPlayerSubsystem
{
	GENERATED_BODY()

public:
	virtual void Deinitialize() override;
	TSharedRef<FJsonObject> Begin(APlayerController& Controller, const FString& Goal);
	TSharedRef<FJsonObject> Append(APlayerController& Controller, const FGuid& Id, const FString& Kind, const FString& Operation, const FString& DetailsJson);
	TSharedRef<FJsonObject> CaptureFrame(APlayerController& Controller, const FGuid& Id, const FString& Reason, bool bIncludeSlateOverlay);
	TSharedRef<FJsonObject> End(APlayerController& Controller, const FGuid& Id, const FString& Outcome);

private:
	TSharedRef<FJsonObject> MakeResult(bool bSuccess, const FString& Error = FString()) const;
	TSharedRef<FJsonObject> MakeExpiredSessionResult() const;
	bool Matches(const APlayerController& Controller, const FGuid& Id) const;
	bool Write(const FString& Kind, const FString& Operation, const TSharedRef<FJsonObject>& Details) const;
	bool Close(const FString& Outcome);
	bool Tick(float);

	FGuid SessionId;
	FString Directory;
	FString WorldPath;
	FString PawnPath;
	TWeakObjectPtr<APlayerController> SessionController;
	TWeakObjectPtr<APawn> SessionPawn;
	TWeakObjectPtr<UWorld> SessionWorld;
	FTSTicker::FDelegateHandle Ticker;
};
