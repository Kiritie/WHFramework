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
	const FAIModelProfile* Configured = GetDefault<UAIModelSettings>()->FindDefaultModel(EAIModelWorkload::Language);
	const FAIModelProfile EmptyProfile;
	const FAIModelProfile& Profile = Configured ? *Configured : EmptyProfile;
	Provider = Profile.GetRequestAdapter();
	Endpoint = Profile.Endpoint;
	Model = Profile.Model;
	KeyEnvironmentVariable = Profile.KeyEnvironmentVariable;
	TimeoutSeconds = Profile.TimeoutSeconds;
	MaxInputBytes = Profile.MaxInputBytes;
	MaxResponseBytes = Profile.MaxResponseBytes;
	MaxOutputTokens = Profile.MaxOutputTokens;
	MaxRequests = Profile.MaxRequests;
	SessionOutputTokenBudget = Profile.SessionOutputTokenBudget;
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
	if (!Provider.IsNone())
	{
		Result.AddUnique(Provider.ToString());
	}
	return Result;
}
