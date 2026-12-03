#include "AI/Generation/AIModelSettings.h"

void UAIModelSettings::PostInitProperties()
{
	Super::PostInitProperties();
	MigrateLegacyProfiles();
}

void UAIModelSettings::PostReloadConfig(FProperty* PropertyThatWasReloaded)
{
	Super::PostReloadConfig(PropertyThatWasReloaded);
	MigrateLegacyProfiles();
}

const FAIModelProfile* UAIModelSettings::FindDefaultModel(EAIModelWorkload Workload) const
{
	const FName ProfileId = Workload == EAIModelWorkload::Language ? LanguageModelProfile : GeometryModelProfile;
	if (ProfileId.IsNone())
	{
		return nullptr;
	}
	const FAIModelProfile* Match = nullptr;
	for (const FAIModelProfile& Profile : ModelProfiles)
	{
		if (Profile.Workload == Workload && Profile.Id == ProfileId)
		{
			if (Match)
			{
				return nullptr;
			}
			Match = &Profile;
		}
	}
	return Match;
}

TArray<FString> UAIModelSettings::GetProfileOptions(EAIModelWorkload Workload) const
{
	TArray<FString> Options{TEXT("None")};
	for (const FAIModelProfile& Profile : ModelProfiles)
	{
		if (!Profile.Id.IsNone() && Profile.Workload == Workload)
		{
			Options.AddUnique(Profile.Id.ToString());
		}
	}
	return Options;
}

TArray<FString> UAIModelSettings::GetLanguageProfiles() const
{
	return GetProfileOptions(EAIModelWorkload::Language);
}

TArray<FString> UAIModelSettings::GetGeometryProfiles() const
{
	return GetProfileOptions(EAIModelWorkload::Geometry);
}

void UAIModelSettings::MigrateLegacyProfiles()
{
	if (ProfileSchemaVersion != 0)
	{
		return;
	}
	ProfileSchemaVersion = 1;
	if (!ModelProfiles.IsEmpty())
	{
		return;
	}
	FAIModelProfile& Language = ModelProfiles.AddDefaulted_GetRef();
	Language.Id = TEXT("Language");
	Language.Provider = Provider;
	Language.Model = Model;
	Language.Endpoint = Endpoint;
	Language.KeyEnvironmentVariable = KeyEnvironmentVariable;
	Language.TimeoutSeconds = TimeoutSeconds;
	Language.MaxInputBytes = MaxInputBytes;
	Language.MaxResponseBytes = MaxResponseBytes;
	Language.MaxOutputTokens = MaxOutputTokens;
	Language.MaxRequests = MaxRequests;
	Language.SessionOutputTokenBudget = SessionOutputTokenBudget;
	LanguageModelProfile = Language.Id;

	if (!TripoGeometryModel.IsEmpty() || !TripoKeyEnvironmentVariable.IsEmpty())
	{
		FAIModelProfile& Geometry = ModelProfiles.AddDefaulted_GetRef();
		Geometry.Id = TEXT("Tripo");
		Geometry.Workload = EAIModelWorkload::Geometry;
		Geometry.Provider = TEXT("Tripo");
		Geometry.Model = TripoGeometryModel;
		Geometry.Endpoint = TEXT("https://openapi.tripo3d.ai/v3");
		Geometry.KeyEnvironmentVariable = TripoKeyEnvironmentVariable;
		Geometry.TimeoutSeconds = 60.0f;
		GeometryModelProfile = Geometry.Id;
	}
}
