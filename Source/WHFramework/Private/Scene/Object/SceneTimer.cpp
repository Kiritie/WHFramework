// Fill out your copyright notice in the Description page of Project Settings.

#include "Scene/Object/SceneTimer.h"
#include "Common/LifecycleTypes.h"
#include "Scene/SceneTimerTypes.h"

#include "Engine/World.h"
#include "Scene/SceneModuleTypes.h"

USceneTimer::USceneTimer()
{
	bAutoSave = true;
}

void USceneTimer::OnSpawn_Implementation(const FParameter& InParam)
{
	Super::OnSpawn_Implementation(InParam);
}

void USceneTimer::OnDespawn_Implementation(EObjectDespawnMode InMode)
{
	Super::OnDespawn_Implementation(InMode);
}

void USceneTimer::LoadData(const FParameter& InSaveData, EPhase InPhase)
{
	const auto& SaveData = InSaveData.GetRef<FSceneTimerSaveData>();

	SetDayLength(SaveData.DayLength);
	SetNightLength(SaveData.NightLength);
	if(SaveData.IsSaved())
	{
		SetDateTime(SaveData.DateTime);
	}
	else
	{
		SetCurrentTime(SaveData.TimeOfDay);
	}
}

FParameter USceneTimer::ToData()
{
	FSceneTimerSaveData SaveData;

	SaveData.DayLength = GetDayLength();
	SaveData.NightLength = GetNightLength();
	SaveData.TimeOfDay = GetCurrentTime();
	SaveData.DateTime = GetDateTime();

	return FParameter(MoveTemp(SaveData));
}

void USceneTimer::ResetTimerParams_Implementation() const
{
	ResetDateTime();
}

void USceneTimer::ResetDateTime_Implementation(float InNewTime) const
{
	const float NewTime = InNewTime == -1.f ? GetCurrentTime() : InNewTime;
	SetDateTime(FDateTime());
	SetCurrentTime(NewTime);
}
