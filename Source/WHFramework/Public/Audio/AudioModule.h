// Fill out your copyright notice in the Description page of Project Settings.

#pragma once


#include "Common/LifecycleTypes.h"
#include "Common/LanguageTypes.h"
#include "Main/MainModuleAccess.h"
#include "Audio/AudioModuleTypes.h"
#include "Main/Base/ModuleBase.h"
#include "SaveGame/Base/SaveDataAgentInterface.h"

#include "AudioModule.generated.h"

class UAudioComponent;
class USoundClass;
UCLASS()
class WHFRAMEWORK_API UAudioModule : public UModuleBase
{
	GENERATED_BODY()
	friend class UAudioModuleNetworkComponent;
		
	GENERATED_MODULE(UAudioModule)

public:	
	// ParamSets default values for this actor's properties
	UAudioModule();

	~UAudioModule();

	//////////////////////////////////////////////////////////////////////////
	/// ModuleBase
public:
#if WITH_EDITOR
	virtual void OnGenerate() override;

	virtual void OnDestroy() override;
#endif

	virtual void OnInitialize() override;

	virtual void OnPreparatory(EPhase InPhase) override;

	virtual void OnRefresh(float DeltaSeconds, bool bInEditor) override;

	virtual void OnPause() override;

	virtual void OnUnPause() override;
	
	virtual void OnTermination(EPhase InPhase) override;

protected:
	virtual void LoadData(const FParameter& InSaveData, EPhase InPhase) override;

	virtual void UnloadData(EPhase InPhase) override;

	virtual FParameter ToData() override;

public:
	virtual FString GetModuleDebugMessage() override;

	////////////////////////////////////////////////////
	// GlobalSettings
protected:
	UPROPERTY(EditAnywhere, Category = "GlobalSettings")
	TArray<FLanguageType> LanguageTypes;

	UPROPERTY(EditAnywhere, Category = "GlobalSettings")
	int32 LanguageType;

public:
	UFUNCTION(BlueprintPure)
	TArray<FLanguageType> GetLanguageTypes() const { return LanguageTypes; }

	UFUNCTION(BlueprintCallable)
	void SetLanguageTypes(const TArray<FLanguageType>& InLanguageTypes) { LanguageTypes = InLanguageTypes; }

	UFUNCTION(BlueprintPure)
	int32 GetLanguageType() const { return LanguageType; }

	UFUNCTION(BlueprintCallable)
	void SetLanguageType(int32 InLanguageType) { LanguageType = InLanguageType; }

	//////////////////////////////////////////////////////////////////////////
	/// Sound
public:
	UFUNCTION(BlueprintCallable)
	virtual FNetworkDispatchResult PlaySound2D(USoundBase* InSound, float InVolume = 1.0f, bool bMulticast = false, APlayerController* InController = nullptr);
	virtual FNetworkDispatchResult MultiPlaySound2D(USoundBase* InSound, float InVolume = 1.0f);

	UFUNCTION(BlueprintCallable)
	virtual FNetworkDispatchResult PlaySoundAtLocation(USoundBase* InSound, FVector InLocation, float InVolume = 1.0f, bool bMulticast = false, APlayerController* InController = nullptr);
	virtual FNetworkDispatchResult MultiPlaySoundAtLocation(USoundBase* InSound, FVector InLocation, float InVolume = 1.0f);

	//////////////////////////////////////////////////////////////////////////
	/// SingleSound
protected:
	UPROPERTY(EditAnywhere, Category = "Network")
	TArray<TSoftObjectPtr<USoundBase>> ClientMulticastAllowedSounds;

	UPROPERTY()
	TMap<FSingleSoundHandle, FSingleSoundInfo> SingleSoundInfos;
	TMap<FSingleSoundHandle, FOnSoundPlayFinishDelegate> PendingSoundDelegates;
	
	int32 LocalSoundHandle = 0;
	int32 NetworkSoundHandle = 0;
	
public:
	virtual bool CanRequestNetworkSound(const APlayerController* InController, const USoundBase* InSound) const;
	bool IsAudioClosing() const { return bAudioClosing || !IsBusinessAdmissionOpen(); }
	UFUNCTION(BlueprintPure)
	virtual FSingleSoundInfo GetSingleSoundInfo(const FSingleSoundHandle& InHandle, APlayerController* InController = nullptr) const;
	UFUNCTION(BlueprintPure)
	EAudioNetworkSoundState GetSingleSoundRequestState(const FSingleSoundHandle& InHandle, APlayerController* InController) const;
	UFUNCTION(BlueprintPure)
	FNetworkDispatchResult GetSingleSoundDispatchResult(const FSingleSoundHandle& InHandle, APlayerController* InController) const;
	void BindSingleSoundCompletion(const FSingleSoundHandle& InHandle, const FOnSoundPlayFinishDelegate& InDelegate);
	FSingleSoundHandle AllocateNetworkSoundHandle();
	bool HasSingleSound(const FSingleSoundHandle& InHandle) const { return SingleSoundInfos.Contains(InHandle); }
	void CancelSingleSoundCompletion(const FSingleSoundHandle& InHandle) { PendingSoundDelegates.Remove(InHandle); }
	
public:
	UFUNCTION(BlueprintCallable)
	virtual FSoundPlaybackResult PlaySingleSound2D(USoundBase* InSound, float InVolume = 1.0f, bool bMulticast = false, APlayerController* InController = nullptr);
	UFUNCTION(BlueprintCallable)
	virtual FSoundPlaybackResult PlaySingleSound2DWithDelegate(USoundBase* InSound, const FOnSoundPlayFinishDelegate& InOnSoundPlayFinish, float InVolume = 1.0f, bool bMulticast = false, APlayerController* InController = nullptr);
	virtual FNetworkDispatchResult MultiPlaySingleSound2D(const FSingleSoundHandle& InHandle, USoundBase* InSound, float InVolume = 1.0f);

	UFUNCTION(BlueprintCallable)
	virtual FSoundPlaybackResult PlaySingleSoundAtLocation(USoundBase* InSound, FVector InLocation, float InVolume = 1.0f, bool bMulticast = false, APlayerController* InController = nullptr);
	UFUNCTION(BlueprintCallable)
	virtual FSoundPlaybackResult PlaySingleSoundAtLocationWithDelegate(USoundBase* InSound, const FOnSoundPlayFinishDelegate& InOnSoundPlayFinish, FVector InLocation, float InVolume = 1.0f, bool bMulticast = false, APlayerController* InController = nullptr);
	virtual FNetworkDispatchResult MultiPlaySingleSoundAtLocation(const FSingleSoundHandle& InHandle, USoundBase* InSound, FVector InLocation, float InVolume = 1.0f);

	UFUNCTION(BlueprintCallable)
	virtual FNetworkDispatchResult StopSingleSound(const FSingleSoundHandle& InHandle, bool bMulticast = false, APlayerController* InController = nullptr);
	virtual FNetworkDispatchResult MultiStopSingleSound(const FSingleSoundHandle& InHandle);

	UFUNCTION(BlueprintCallable)
	virtual FNetworkDispatchResult SetSingleSoundPaused(const FSingleSoundHandle& InHandle, bool bPaused, bool bMulticast = false, APlayerController* InController = nullptr);
	virtual FNetworkDispatchResult MultiSetSingleSoundPaused(const FSingleSoundHandle& InHandle, bool bPaused);

protected:
	virtual UAudioComponent* PlaySingleSound2DImpl(const FSingleSoundHandle& InHandle, USoundBase* InSound, float InVolume = 1.0f);

	virtual UAudioComponent* PlaySingleSoundAtLocationImpl(const FSingleSoundHandle& InHandle, USoundBase* InSound, FVector InLocation, float InVolume = 1.0f);

	virtual void StopSingleSoundImpl(const FSingleSoundHandle& InHandle);

	virtual void SetSingleSoundPausedImpl(const FSingleSoundHandle& InHandle, bool bPaused);

	//////////////////////////////////////////////////////////////////////////
	/// GlobalSound
protected:
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "GlobalSound")
	USoundMix* GlobalSoundMix;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "GlobalSound")
	USoundClass* GlobalSoundClass;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "GlobalSound")
	FSoundParams GlobalSoundParams;

public:
	UFUNCTION(BlueprintPure)
	virtual float GetGlobalSoundVolume() const { return GlobalSoundParams.Volume; }

	UFUNCTION(BlueprintCallable)
	virtual void SetGlobalSoundVolume(float InVolume = 1.f, float InFadeInTime = 1.0f)
	{
		GlobalSoundParams.Volume = InVolume;
		SetSoundParams(GlobalSoundMix, GlobalSoundClass, GlobalSoundParams, InFadeInTime);
	}

	UFUNCTION(BlueprintPure)
	virtual float GetGlobalSoundPitch() const { return GlobalSoundParams.Pitch; }

	UFUNCTION(BlueprintCallable)
	virtual void SetGlobalSoundPitch(float InPitch = 1.f, float InFadeInTime = 1.0f)
	{
		GlobalSoundParams.Pitch = InPitch;
		SetSoundParams(GlobalSoundMix, GlobalSoundClass, GlobalSoundParams, InFadeInTime);
	}

	//////////////////////////////////////////////////////////////////////////
	/// BackgroundSound
protected:
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "BackgroundSound")
	USoundMix* BackgroundSoundMix;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "BackgroundSound")
	USoundClass* BackgroundSoundClass;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "BackgroundSound")
	FSoundParams BackgroundSoundParams;

public:
	UFUNCTION(BlueprintPure)
	virtual float GetBackgroundSoundVolume() const { return BackgroundSoundParams.Volume; }

	UFUNCTION(BlueprintCallable)
	virtual void SetBackgroundSoundVolume(float InVolume = 1.f, float InFadeInTime = 1.0f)
	{
		BackgroundSoundParams.Volume = InVolume;
		SetSoundParams(BackgroundSoundMix, BackgroundSoundClass, BackgroundSoundParams, InFadeInTime);
	}

	UFUNCTION(BlueprintPure)
	virtual float GetBackgroundSoundPitch() const { return BackgroundSoundParams.Pitch; }

	UFUNCTION(BlueprintCallable)
	virtual void SetBackgroundSoundPitch(float InPitch = 1.f, float InFadeInTime = 1.0f)
	{
		BackgroundSoundParams.Pitch = InPitch;
		SetSoundParams(BackgroundSoundMix, BackgroundSoundClass, BackgroundSoundParams, InFadeInTime);
	}

	//////////////////////////////////////////////////////////////////////////
	/// EnvironmentSound
protected:
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "EnvironmentSound")
	USoundMix* EnvironmentSoundMix;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "EnvironmentSound")
	USoundClass* EnvironmentSoundClass;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "EnvironmentSound")
	FSoundParams EnvironmentSoundParams;

public:
	UFUNCTION(BlueprintPure)
	virtual float GetEnvironmentSoundVolume() const { return EnvironmentSoundParams.Volume; }

	UFUNCTION(BlueprintCallable)
	virtual void SetEnvironmentSoundVolume(float InVolume = 1.f, float InFadeInTime = 1.0f)
	{
		EnvironmentSoundParams.Volume = InVolume;
		SetSoundParams(EnvironmentSoundMix, EnvironmentSoundClass, EnvironmentSoundParams, InFadeInTime);
	}

	UFUNCTION(BlueprintPure)
	virtual float GetEnvironmentSoundPitch() const { return EnvironmentSoundParams.Pitch; }

	UFUNCTION(BlueprintCallable)
	virtual void SetEnvironmentSoundPitch(float InPitch = 1.f, float InFadeInTime = 1.0f)
	{
		EnvironmentSoundParams.Pitch = InPitch;
		SetSoundParams(EnvironmentSoundMix, EnvironmentSoundClass, EnvironmentSoundParams, InFadeInTime);
	}

	//////////////////////////////////////////////////////////////////////////
	/// EffectSound
protected:
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "EffectSound")
	USoundMix* EffectSoundMix;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "EffectSound")
	USoundClass* EffectSoundClass;
	
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "EffectSound")
	FSoundParams EffectSoundParams;

public:
	UFUNCTION(BlueprintPure)
	virtual float GetEffectSoundVolume() const { return EffectSoundParams.Volume; }

	UFUNCTION(BlueprintCallable)
	virtual void SetEffectSoundVolume(float InVolume = 1.f, float InFadeInTime = 1.0f)
	{
		EffectSoundParams.Volume = InVolume;
		SetSoundParams(EffectSoundMix, EffectSoundClass, EffectSoundParams, InFadeInTime);
	}

	UFUNCTION(BlueprintPure)
	virtual float GetEffectSoundPitch() const { return EffectSoundParams.Pitch; }

	UFUNCTION(BlueprintCallable)
	virtual void SetEffectSoundPitch(float InPitch = 1.f, float InFadeInTime = 1.0f)
	{
		EffectSoundParams.Pitch = InPitch;
		SetSoundParams(EffectSoundMix, EffectSoundClass, EffectSoundParams, InFadeInTime);
	}

protected:
	virtual void SetSoundParams(USoundMix* InSoundMix, USoundClass* InSoundClass, const FSoundParams& InParams, float InFadeInTime = 1.0f);
	bool bAudioClosing = false;

	//////////////////////////////////////////////////////////////////////////
	/// Network
public:
	virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
};
