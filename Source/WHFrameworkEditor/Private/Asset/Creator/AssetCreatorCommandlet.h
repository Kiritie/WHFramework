#pragma once

#include "Commandlets/Commandlet.h"
#include "AssetCreatorCommandlet.generated.h"

UCLASS()
class UAssetCreatorCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UAssetCreatorCommandlet();
	virtual int32 Main(const FString& InParameters) override;
};

