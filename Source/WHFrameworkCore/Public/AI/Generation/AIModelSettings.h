#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "AIModelSettings.generated.h"

UENUM()
enum class EAIModelWorkload : uint8
{
	Language,
	Geometry,
	Image
};

USTRUCT()
struct WHFRAMEWORKCORE_API FAIModelProfile
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Model", meta = (DisplayName = "Profile ID"))
	FName Id;

	UPROPERTY(EditAnywhere, Category = "Model")
	EAIModelWorkload Workload = EAIModelWorkload::Language;

	UPROPERTY(EditAnywhere, Category = "Model")
	FName Provider;

	UPROPERTY(EditAnywhere, Category = "Model", meta = (ToolTip = "Request adapter. Leave blank to use the provider ID."))
	FName Protocol;

	UPROPERTY(EditAnywhere, Category = "Model")
	FString Model;

	UPROPERTY(EditAnywhere, Category = "Connection")
	FString Endpoint;

	UPROPERTY(EditAnywhere, Category = "Connection", meta = (DisplayName = "API Key Environment Variable"))
	FString KeyEnvironmentVariable;

#if WITH_EDITORONLY_DATA
	UPROPERTY(EditAnywhere, Transient, NonTransactional, Category = "Connection", meta = (DisplayName = "API Key", PasswordField = "true", ToolTip = "Enter a key to update the encrypted local credential for this environment variable name. The environment variable takes precedence when set."))
	FString LocalApiKeyInput;
#endif

	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "1", ClampMax = "3600"))
	float TimeoutSeconds = 180.0f;

	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "1"))
	int32 MaxInputBytes = 16 * 1024 * 1024;

	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "1"))
	int32 MaxResponseBytes = 4 * 1024 * 1024;

	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "256", ClampMax = "65536", EditCondition = "Workload == EAIModelWorkload::Language", EditConditionHides))
	int32 MaxOutputTokens = 16384;

	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0", ClampMax = "100", EditCondition = "Workload == EAIModelWorkload::Language", EditConditionHides))
	int32 MaxRequests = 0;

	UPROPERTY(EditAnywhere, Category = "Limits", meta = (ClampMin = "0", ClampMax = "1000000", EditCondition = "Workload == EAIModelWorkload::Language", EditConditionHides))
	int32 SessionOutputTokenBudget = 0;

	FName GetRequestAdapter() const { return Protocol.IsNone() ? Provider : Protocol; }
};

/** Project-wide AI model profiles. Credentials are local to the environment or Windows account. */
UCLASS(BlueprintType, Config = Game, DefaultConfig, meta = (DisplayName = "AI Model"))
class WHFRAMEWORKCORE_API UAIModelSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("WHFramework"); }
	virtual void PostInitProperties() override;
	virtual void PostReloadConfig(FProperty* PropertyThatWasLoaded) override;

#if WITH_EDITOR
	virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent) override;
#endif

	const FAIModelProfile* FindDefaultModel(EAIModelWorkload Workload) const;

	UPROPERTY(Config, EditAnywhere, Category = "Default Profiles", meta = (GetOptions = "GetLanguageProfiles"))
	FName LanguageModelProfile;

	UPROPERTY(Config, EditAnywhere, Category = "Default Profiles", meta = (GetOptions = "GetGeometryProfiles"))
	FName GeometryModelProfile;

	UPROPERTY(Config, EditAnywhere, Category = "Default Profiles", meta = (GetOptions = "GetImageProfiles"))
	FName ImageModelProfile;

	UPROPERTY(Config, EditAnywhere, Category = "Model Profiles", meta = (TitleProperty = "Id"))
	TArray<FAIModelProfile> ModelProfiles;

private:
	UFUNCTION()
	TArray<FString> GetLanguageProfiles() const;

	UFUNCTION()
	TArray<FString> GetGeometryProfiles() const;

	UFUNCTION()
	TArray<FString> GetImageProfiles() const;

	TArray<FString> GetProfileOptions(EAIModelWorkload Workload) const;
	void MigrateLegacyProfiles();

	UPROPERTY(Config)
	int32 ProfileSchemaVersion = 0;

	// Retain the original config keys so existing installations migrate on load.
	UPROPERTY(Config)
	FName Provider;
	UPROPERTY(Config)
	FString Endpoint;
	UPROPERTY(Config)
	FString Model;
	UPROPERTY(Config)
	FString KeyEnvironmentVariable;
	UPROPERTY(Config)
	float TimeoutSeconds = 180.0f;
	UPROPERTY(Config)
	int32 MaxInputBytes = 16 * 1024 * 1024;
	UPROPERTY(Config)
	int32 MaxResponseBytes = 4 * 1024 * 1024;
	UPROPERTY(Config)
	int32 MaxOutputTokens = 16384;
	UPROPERTY(Config)
	int32 MaxRequests = 0;
	UPROPERTY(Config)
	int32 SessionOutputTokenBudget = 0;
	UPROPERTY(Config)
	FString TripoKeyEnvironmentVariable = TEXT("TRIPO_API_KEY");
	UPROPERTY(Config)
	FString TripoGeometryModel = TEXT("v3.1-20260211");
};
