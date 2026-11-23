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
};
