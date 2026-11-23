#pragma once

#include "CoreMinimal.h"
#include "Parameter/ParameterModuleTypes.h"

#include "SceneWeatherTypes.generated.h"

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FSceneWeatherSaveData : public FSaveData
{
	GENERATED_BODY()

public:
	FORCEINLINE FSceneWeatherSaveData()
	{
		WeatherSeed = 0;
		WeatherParams = TArray<FParameter>();
	}

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite)
	float WeatherSeed;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly)
	TArray<FParameter> WeatherParams;
};
