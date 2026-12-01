#include "AI/Generation/AIModelRequestOptions.h"

#include "AI/AIManager.h"
#include "AI/Generation/AIModelSettings.h"

UAIModelRequestOptions::UAIModelRequestOptions()
{

}

void UAIModelRequestOptions::PostInitProperties()
{
	Super::PostInitProperties();
	if (HasAnyFlags(RF_ClassDefaultObject)) return;
	LoadModelDefaults();
}

void UAIModelRequestOptions::LoadModelDefaults()
{
	const UAIModelSettings* Defaults = GetDefault<UAIModelSettings>();
	Provider = Defaults->Provider;
	Endpoint = Defaults->Endpoint;
	Model = Defaults->Model;
	KeyEnvironmentVariable = Defaults->KeyEnvironmentVariable;
	TimeoutSeconds = Defaults->TimeoutSeconds;
	MaxInputBytes = Defaults->MaxInputBytes;
	MaxResponseBytes = Defaults->MaxResponseBytes;
	MaxOutputTokens = Defaults->MaxOutputTokens;
	MaxRequests = Defaults->MaxRequests;
	SessionOutputTokenBudget = Defaults->SessionOutputTokenBudget;
}

FAIRequestSettings UAIModelRequestOptions::GetRequestSettings() const
{
	FAIRequestSettings Settings;
	Settings.Endpoint = Endpoint;
	Settings.Model = Model;
	Settings.KeyEnvironmentVariable = KeyEnvironmentVariable;
	Settings.TimeoutSeconds = TimeoutSeconds;
	Settings.MaxInputBytes = MaxInputBytes;
	Settings.MaxResponseBytes = MaxResponseBytes;
	Settings.MaxOutputTokens = MaxOutputTokens;
	return Settings;
}

TArray<FString> UAIModelRequestOptions::GetProviders() const
{
	TArray<FString> Result;
	if (const FAIManager* Manager = FAIManager::GetPtr())
	{
		for (FName Name : Manager->GetProviders())
		{
			Result.Add(Name.ToString());
		}
	}
	return Result;
}
