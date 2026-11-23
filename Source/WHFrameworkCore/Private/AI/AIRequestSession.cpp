#include "AI/AIRequestSession.h"

#include "AI/AIManager.h"
#include "Async/Async.h"

FAIRequestSession::~FAIRequestSession()
{
	Cancel();
}

bool FAIRequestSession::Start(FName InProvider, const FAIRequestSettings& InSettings, const FAIRequestInput& InInput,
	int32 InMaxRequests, int64 InTokenBudget, TFunction<void(const FAIRequestResult&)> InOnComplete, FText& OutError)
{
	check(IsInGameThread());
	if (IsRunning())
	{
		OutError = FText::FromString(TEXT("An AI request is already in progress."));
		return false;
	}
	if (InProvider.IsNone())
	{
		OutError = FText::FromString(TEXT("Choose an AI provider in the service settings."));
		return false;
	}
	if (InSettings.MaxOutputTokens <= 0 || InMaxRequests <= 0 || InTokenBudget <= 0)
	{
		OutError = FText::FromString(TEXT("Set a positive output token limit, request limit, and session token budget."));
		return false;
	}
	if (Budget.GetRequestsSent() >= InMaxRequests)
	{
		OutError = FText::FromString(TEXT("The session request limit has been reached."));
		return false;
	}
	if (!Budget.CanReserve(1, InSettings.MaxOutputTokens, InMaxRequests, InTokenBudget))
	{
		OutError = FText::FromString(TEXT("The remaining session token budget is smaller than the output token limit."));
		return false;
	}
	FAIManager* Manager = FAIManager::GetPtr();
	TSharedPtr<IAIRequest> NextRequest = Manager ? Manager->CreateRequest(InProvider) : nullptr;
	if (!NextRequest)
	{
		OutError = FText::FromString(TEXT("The selected AI provider is not registered."));
		return false;
	}
	FString Payload;
	if (!NextRequest->BuildRequestPayload(InSettings, InInput, Payload, OutError)) return false;
	const TSharedRef<FAIRequestSession, ESPMode::ThreadSafe> KeepAlive = AsShared();
	Request = MoveTemp(NextRequest);
	OnComplete = MoveTemp(InOnComplete);
	Budget.Reserve(InSettings.MaxOutputTokens);
	ActiveGeneration = FGuid::NewGuid();
	const FGuid Generation = ActiveGeneration;
	const TWeakPtr<FAIRequestSession, ESPMode::ThreadSafe> WeakThis = KeepAlive;
	const TSharedPtr<IAIRequest> StartingRequest = Request;
	if (!StartingRequest->Start(InSettings, InInput, [WeakThis, Generation](const FAIRequestResult& Result)
	{
		auto Deliver = [WeakThis, Generation, Result]()
		{
			if (const TSharedPtr<FAIRequestSession, ESPMode::ThreadSafe> Session = WeakThis.Pin()) Session->Complete(Generation, Result);
		};
		// Always defer, so a synchronous provider callback cannot destroy its own request while Start is on the stack.
		AsyncTask(ENamedThreads::GameThread, MoveTemp(Deliver));
	}, OutError))
	{
		if (ActiveGeneration == Generation)
		{
			ActiveGeneration.Invalidate();
			Budget.CancelUnsent();
			OnComplete = nullptr;
			Request.Reset();
		}
		return false;
	}
	return true;
}

void FAIRequestSession::Cancel()
{
	check(IsInGameThread());
	if (!ActiveGeneration.IsValid()) return;
	ActiveGeneration.Invalidate();
	Budget.Complete(false, -1);
	OnComplete = nullptr;
	TSharedPtr<IAIRequest> Cancelled = MoveTemp(Request);
	if (Cancelled) Cancelled->Cancel();
}

void FAIRequestSession::Complete(const FGuid& InGeneration, const FAIRequestResult& InResult)
{
	check(IsInGameThread());
	if (!ActiveGeneration.IsValid() || ActiveGeneration != InGeneration) return;
	ActiveGeneration.Invalidate();
	Budget.Complete(InResult.bUsageKnown, InResult.OutputTokens);
	const FAIRequestResult Result = InResult;
	TFunction<void(const FAIRequestResult&)> Completion = MoveTemp(OnComplete);
	Request.Reset();
	if (Completion) Completion(Result);
}
