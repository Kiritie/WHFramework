#pragma once

#include "CoreMinimal.h"

/** Session accounting shared by editor and runtime generation callers. */
class WHFRAMEWORKCORE_API FAIRequestBudget
{
public:
	bool CanReserve(int32 InCount, int32 InTokensPerRequest, int32 InMaxRequests, int64 InTokenBudget) const;
	void Reserve(int32 InTokens);
	void CancelUnsent();
	void Complete(bool bInUsageKnown, int64 InOutputTokens);

	int32 GetRequestsSent() const { return RequestsSent; }
	int64 GetReservedOrSpentTokens() const { return ReservedOrSpentTokens; }

private:
	int32 RequestsSent = 0;
	int32 CurrentReservation = 0;
	int64 ReservedOrSpentTokens = 0;
};
