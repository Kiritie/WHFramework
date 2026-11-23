#include "AI/AIRequestBudget.h"

bool FAIRequestBudget::CanReserve(int32 InCount, int32 InTokensPerRequest, int32 InMaxRequests, int64 InTokenBudget) const
{
	return CurrentReservation == 0 && InCount > 0 && InTokensPerRequest > 0 && InMaxRequests > 0 && InTokenBudget > 0 &&
		static_cast<int64>(RequestsSent) + InCount <= InMaxRequests &&
		ReservedOrSpentTokens + static_cast<int64>(InCount) * InTokensPerRequest <= InTokenBudget;
}

void FAIRequestBudget::Reserve(int32 InTokens)
{
	check(CurrentReservation == 0 && InTokens > 0);
	CurrentReservation = InTokens;
	ReservedOrSpentTokens += InTokens;
	++RequestsSent;
}

void FAIRequestBudget::CancelUnsent()
{
	check(CurrentReservation > 0 && RequestsSent > 0);
	ReservedOrSpentTokens -= CurrentReservation;
	CurrentReservation = 0;
	--RequestsSent;
}

void FAIRequestBudget::Complete(bool bInUsageKnown, int64 InOutputTokens)
{
	check(CurrentReservation > 0);
	if (bInUsageKnown && InOutputTokens >= 0)
	{
		ReservedOrSpentTokens += InOutputTokens - CurrentReservation;
	}
	CurrentReservation = 0;
}
