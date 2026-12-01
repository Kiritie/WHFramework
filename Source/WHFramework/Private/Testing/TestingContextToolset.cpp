#include "Testing/TestingContextToolset.h"

#include "Testing/TestingPlayerContext.h"
#include "Testing/TestingSessionSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "GameFramework/PlayerController.h"

namespace
{
	template <typename F>
	FString WithPlayerSession(const FString& PlayerContext, F&& Operation)
	{
		APlayerController* Controller = FTestingPlayerContext::ResolveController(PlayerContext);
		if (!Controller) return FTestingPlayerContext::DescribeInvalidContext();
		ULocalPlayer* Player = Controller->GetLocalPlayer();
		UTestingSessionSubsystem* Session = Player ? Player->GetSubsystem<UTestingSessionSubsystem>() : nullptr;
		return Session ? FTestingPlayerContext::Serialize(Operation(*Session, *Controller)) :
			FTestingPlayerContext::DescribeError(TEXT("The local player testing session is unavailable."));
	}
}

FString UTestingContextToolset::ListPlayerContexts()
{
	return FTestingPlayerContext::Serialize(FTestingPlayerContext::DescribePlayers());
}

FString UTestingContextToolset::BeginPlayerTestingSession(const FString& Goal, const FString& PlayerContext)
{
	return WithPlayerSession(PlayerContext, [&](UTestingSessionSubsystem& Session, APlayerController& Controller)
	{
		return Session.Begin(Controller, Goal);
	});
}

FString UTestingContextToolset::AppendPlayerTestingEvidence(const FString& SessionId, const FString& Kind, const FString& Operation, const FString& DetailsJson, const FString& PlayerContext)
{
	FGuid Id;
	if (!FGuid::Parse(SessionId, Id)) return FTestingPlayerContext::DescribeError(TEXT("Invalid testing session ID."));
	return WithPlayerSession(PlayerContext, [&](UTestingSessionSubsystem& Session, APlayerController& Controller)
	{
		return Session.Append(Controller, Id, Kind, Operation, DetailsJson);
	});
}

FString UTestingContextToolset::CapturePlayerTestingFrame(const FString& SessionId, const FString& Reason, bool bIncludeSlateOverlay, const FString& PlayerContext)
{
	FGuid Id;
	if (!FGuid::Parse(SessionId, Id)) return FTestingPlayerContext::DescribeError(TEXT("Invalid testing session ID."));
	return WithPlayerSession(PlayerContext, [&](UTestingSessionSubsystem& Session, APlayerController& Controller)
	{
		return Session.CaptureFrame(Controller, Id, Reason, bIncludeSlateOverlay);
	});
}

FString UTestingContextToolset::EndPlayerTestingSession(const FString& SessionId, const FString& Outcome, const FString& PlayerContext)
{
	FGuid Id;
	if (!FGuid::Parse(SessionId, Id)) return FTestingPlayerContext::DescribeError(TEXT("Invalid testing session ID."));
	return WithPlayerSession(PlayerContext, [&](UTestingSessionSubsystem& Session, APlayerController& Controller)
	{
		return Session.End(Controller, Id, Outcome);
	});
}
