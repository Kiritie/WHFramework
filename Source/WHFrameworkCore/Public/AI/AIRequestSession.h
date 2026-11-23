#pragma once

#include "AI/AIRequest.h"
#include "AI/AIRequestBudget.h"

/** One active request at a time, with cumulative session budget. All public calls use the game thread. */
class WHFRAMEWORKCORE_API FAIRequestSession : public TSharedFromThis<FAIRequestSession, ESPMode::ThreadSafe>
{
public:
	~FAIRequestSession();

	bool Start(FName InProvider, const FAIRequestSettings& InSettings, const FAIRequestInput& InInput,
		int32 InMaxRequests, int64 InTokenBudget, TFunction<void(const FAIRequestResult&)> InOnComplete, FText& OutError);
	/** Cancels locally, consumes the reservation conservatively, and suppresses the completion callback. */
	void Cancel();
	bool IsRunning() const { return ActiveGeneration.IsValid(); }
	bool CanReserve(int32 InCount, int32 InMaxOutputTokens, int32 InMaxRequests, int64 InTokenBudget) const
	{
		return Budget.CanReserve(InCount, InMaxOutputTokens, InMaxRequests, InTokenBudget);
	}
	int32 GetRequestsSent() const { return Budget.GetRequestsSent(); }
	int64 GetReservedOrSpentTokens() const { return Budget.GetReservedOrSpentTokens(); }

private:
	friend class FAIRequestSessionCancellationTest;
	void Complete(const FGuid& InGeneration, const FAIRequestResult& InResult);

	TSharedPtr<IAIRequest> Request;
	TFunction<void(const FAIRequestResult&)> OnComplete;
	FAIRequestBudget Budget;
	FGuid ActiveGeneration;
};
