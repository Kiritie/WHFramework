#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "AIModelSettings.generated.h"

/** Project defaults only; API credentials themselves are never stored here. */
UCLASS(BlueprintType, Config = Game, DefaultConfig, meta = (DisplayName = "AI"))
class WHFRAMEWORKCORE_API UAIModelSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override
	{
		return TEXT("WHFramework");
	}

	UPROPERTY(Config, EditAnywhere, Category = "Service", meta = (GetOptions = "GetProviders"))
	FName Provider;

	UFUNCTION()
	TArray<FString> GetProviders() const;

	UPROPERTY(Config, EditAnywhere, Category = "Service")
	FString Endpoint;

	UPROPERTY(Config, EditAnywhere, Category = "Service")
	FString Model;

	UPROPERTY(Config, EditAnywhere, Category = "Service")
	FString KeyEnvironmentVariable;

	UPROPERTY(Config, EditAnywhere, Category = "Service", meta = (ClampMin = "1", ClampMax = "3600"))
	float TimeoutSeconds = 180.0f;

	UPROPERTY(Config, EditAnywhere, Category = "Service", meta = (ClampMin = "1"))
	int32 MaxInputBytes = 16 * 1024 * 1024;

	UPROPERTY(Config, EditAnywhere, Category = "Service", meta = (ClampMin = "1"))
	int32 MaxResponseBytes = 4 * 1024 * 1024;

	UPROPERTY(Config, EditAnywhere, Category = "Generation", meta = (ClampMin = "256", ClampMax = "65536"))
	int32 MaxOutputTokens = 16384;

	UPROPERTY(Config, EditAnywhere, Category = "Generation", meta = (ClampMin = "0", ClampMax = "100"))
	int32 MaxRequests = 0;

	UPROPERTY(Config, EditAnywhere, Category = "Generation", meta = (ClampMin = "0", ClampMax = "1000000"))
	int32 SessionOutputTokenBudget = 0;
};
