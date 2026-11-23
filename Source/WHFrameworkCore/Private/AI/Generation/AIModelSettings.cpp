#include "AI/Generation/AIModelSettings.h"

#include "AI/AIManager.h"

TArray<FString> UAIModelSettings::GetProviders() const
{
	TArray<FString> Result;
	if (const FAIManager* Manager = FAIManager::GetPtr())
	{
		for (const FName Name : Manager->GetProviders())
		{
			Result.Add(Name.ToString());
		}
	}
	// Preserve a configured extension while its module is not currently loaded.
	if (!Provider.IsNone())
	{
		Result.AddUnique(Provider.ToString());
	}
	return Result;
}
