// Fill out your copyright notice in the Description page of Project Settings.

#include "Scene/Object/SceneWeather.h"
#include "Common/LifecycleTypes.h"
#include "Scene/SceneWeatherTypes.h"

#include "Scene/SceneModuleTypes.h"

USceneWeather::USceneWeather()
{
	bAutoSave = true;
}

void USceneWeather::OnSpawn_Implementation(const FParameter& InParam)
{
	Super::OnSpawn_Implementation(InParam);
}

void USceneWeather::OnDespawn_Implementation(EObjectDespawnMode InMode)
{
	Super::OnDespawn_Implementation(InMode);
}

void USceneWeather::LoadData(const FParameter& InSaveData, EPhase InPhase)
{
	const auto& SaveData = InSaveData.GetRef<FSceneWeatherSaveData>();

	SetWeatherSeed(SaveData.WeatherSeed);
	if(!SaveData.WeatherParams.IsEmpty())
	{
		SetWeatherParams(SaveData.WeatherParams);
	}
	else
	{
		ResetWeatherParams();
	}
}

FParameter USceneWeather::ToData()
{
	FSceneWeatherSaveData SaveData;

	SaveData.WeatherSeed = GetWeatherSeed();
	SaveData.WeatherParams = GetWeatherParams();

	return FParameter(MoveTemp(SaveData));
}
