#pragma once

#include "CoreMinimal.h"
#include "AI/AIRequest.h"
#include "UObject/Object.h"
#include "AIModelRequestOptions.generated.h"

/** Shared service and session limits; feature-specific context belongs to the caller. */
UCLASS(Abstract)
class WHFRAMEWORKCORE_API UAIModelRequestOptions : public UObject
{
	GENERATED_BODY()

public:
	UAIModelRequestOptions();
	virtual void PostInitProperties() override;
	void LoadModelDefaults();

	UPROPERTY(EditAnywhere, Category = "Service", meta = (GetOptions = "GetProviders"))
	FName Provider;

	UFUNCTION()
	TArray<FString> GetProviders() const;

	FAIRequestSettings GetRequestSettings() const;
	UPROPERTY(EditAnywhere, Category = "Service")
	FString Endpoint;

	UPROPERTY(EditAnywhere, Category = "Service")
	FString Model;

	UPROPERTY(EditAnywhere, Category = "Service")
	FString KeyEnvironmentVariable;

	UPROPERTY(EditAnywhere, Category = "Service", meta = (ClampMin = "1", ClampMax = "3600"))
	float TimeoutSeconds = 180.0f;

	UPROPERTY(EditAnywhere, Category = "Service", meta = (ClampMin = "1"))
	int32 MaxInputBytes = 16 * 1024 * 1024;

	UPROPERTY(EditAnywhere, Category = "Service", meta = (ClampMin = "1"))
	int32 MaxResponseBytes = 4 * 1024 * 1024;

	UPROPERTY(EditAnywhere, Category = "Generation", meta = (ClampMin = "256", ClampMax = "65536"))
	int32 MaxOutputTokens = 16384;

	UPROPERTY(EditAnywhere, Category = "Generation", meta = (ClampMin = "0", ClampMax = "100"))
	int32 MaxRequests = 0;

	UPROPERTY(EditAnywhere, Category = "Generation", meta = (ClampMin = "0", ClampMax = "1000000"))
	int32 SessionOutputTokenBudget = 0;

	UPROPERTY(EditAnywhere, Category = "Generation")
	TArray<FString> VariantPrompts;
};
