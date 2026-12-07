#include "AI/Generation/AIModelSettings.h"

#if WITH_EDITOR
#include "AI/Generation/AIModelCredential.h"
#include "Misc/MessageDialog.h"
#include "UObject/UnrealType.h"
#endif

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

#if WITH_EDITOR
void UAIModelSettings::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	bool bSaveFailed = false;
	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(FAIModelProfile, LocalApiKeyInput))
	{
		for (FAIModelProfile& Profile : ModelProfiles)
		{
			FString Credential = MoveTemp(Profile.LocalApiKeyInput);
			Profile.LocalApiKeyInput.Reset();
			Credential.TrimStartAndEndInline();
			if (!Credential.IsEmpty() && !UE::WHFramework::AI::SaveLocalModelCredential(Profile.KeyEnvironmentVariable, Credential))
			{
				bSaveFailed = true;
			}
		}
	}
	Super::PostEditChangeChainProperty(PropertyChangedEvent);
	if (bSaveFailed)
	{
		FMessageDialog::Open(EAppMsgType::Ok, NSLOCTEXT("AIModelSettings", "LocalCredentialSaveFailed",
			"The encrypted API key could not be saved. Set an API key environment variable name and enter the key on a single line. Local credential storage is available on Windows."));
	}
}
#endif

const FAIModelProfile* UAIModelSettings::FindDefaultModel(EAIModelWorkload Workload) const
{
	FName ProfileId;
	switch (Workload)
	{
	case EAIModelWorkload::Language:
		ProfileId = LanguageModelProfile;
		break;
	case EAIModelWorkload::Geometry:
		ProfileId = GeometryModelProfile;
		break;
	case EAIModelWorkload::Image:
		ProfileId = ImageModelProfile;
		break;
	}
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

TArray<FString> UAIModelSettings::GetImageProfiles() const
{
	return GetProfileOptions(EAIModelWorkload::Image);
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
