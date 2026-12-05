// Fill out your copyright notice in the Description page of Project Settings.


#include "Video/VideoModule.h"
#include "WHFrameworkCoreMacros.h"
#include "Common/LifecycleTypes.h"

#include "IMediaControls.h"
#include "IMediaPlayer.h"
#include "MediaHelpers.h"
#include "MediaPlayer.h"
#include "MediaPlayerFacade.h"
#include "Asset/AssetModuleStatics.h"
#include "Asset/AssetMappingTypes.h"
#include "Common/CommonModuleStatics.h"
#include "GameFramework/GameUserSettings.h"
#include "HAL/IConsoleManager.h"
#include "Engine/World.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Net/UnrealNetwork.h"
#include "SaveGame/SaveGameModuleStatics.h"
#include "Video/VideoModuleNetworkComponent.h"
#include "Video/MediaPlayer/MediaPlayerBase.h"

IMPLEMENTATION_MODULE(UVideoModule)

// Sets default values
UVideoModule::UVideoModule()
{
	ModuleName = FName("VideoModule");
	ModuleDisplayName = FText::FromString(TEXT("Video Module"));


	ModuleNetworkComponent = UVideoModuleNetworkComponent::StaticClass();

	MediaPlayers = TArray<AMediaPlayerBase*>();

	WindowMode = EWindowModeN::Fullscreen;
	WindowResolution = FIntPoint::ZeroValue;
	bEnableVSync = false;
	bEnableDynamicResolution = false;
	
	GlobalVideoQuality = EVideoQuality::Epic;
	ViewDistanceQuality = EVideoQuality::Epic;
	ShadowQuality = EVideoQuality::Epic;
	GlobalIlluminationQuality = EVideoQuality::Epic;
	ReflectionQuality = EVideoQuality::Epic;
	AntiAliasingQuality = EVideoQuality::Epic;
	TextureQuality = EVideoQuality::Epic;
	VisualEffectQuality = EVideoQuality::Epic;
	PostProcessingQuality = EVideoQuality::Epic;
	FoliageQuality = EVideoQuality::Epic;
	ShadingQuality = EVideoQuality::Epic;
	AmbientOcclusionQuality = EVideoQuality::Epic;
}

UVideoModule::~UVideoModule()
{
}

#if WITH_EDITOR
void UVideoModule::OnGenerate()
{
	Super::OnGenerate();
}

void UVideoModule::OnDestroy()
{
	Super::OnDestroy();

}
#endif

void UVideoModule::OnInitialize()
{
	Super::OnInitialize();
	
	for(auto Iter : MediaPlayers)
	{
		if(Iter && !MediaPlayerMap.Contains(Iter->GetNameP()))
		{
			MediaPlayerMap.Add(Iter->GetNameP(), Iter);
		}
	}

	UAssetModuleStatics::AddStaticObject(this, FName("EVideoQuality"), FStaticObject(UEnum::StaticClass(), TEXT("/Script/WHFramework.EVideoQuality")));
}

void UVideoModule::OnPreparatory(EPhase InPhase)
{
	Super::OnPreparatory(InPhase);

	if(PHASEC(InPhase, EPhase::Final))
	{
		SetWindowMode(WindowMode, false);
		SetWindowResolution(WindowResolution, false);
		SetEnableVSync(bEnableVSync, false);
		SetEnableDynamicResolution(bEnableDynamicResolution, false);
		SetGlobalVideoQuality(GlobalVideoQuality, false);
		SetViewDistanceQuality(ViewDistanceQuality, false);
		SetShadowQuality(ShadowQuality, false);
		SetGlobalIlluminationQuality(GlobalIlluminationQuality, false);
		SetReflectionQuality(ReflectionQuality, false);
		SetAntiAliasingQuality(AntiAliasingQuality, false);
		SetTextureQuality(TextureQuality, false);
		SetVisualEffectQuality(VisualEffectQuality, false);
		SetPostProcessingQuality(PostProcessingQuality, false);
		SetFoliageQuality(FoliageQuality, false);
		SetShadingQuality(ShadingQuality, false);
		SetAmbientOcclusionQuality(AmbientOcclusionQuality, false);

		ApplyVideoSettings();
	}
}

void UVideoModule::OnRefresh(float DeltaSeconds, bool bInEditor)
{
	Super::OnRefresh(DeltaSeconds, bInEditor);
}

void UVideoModule::OnPause()
{
	Super::OnPause();
}

void UVideoModule::OnUnPause()
{
	Super::OnUnPause();
}

void UVideoModule::OnTermination(EPhase InPhase)
{
	Super::OnTermination(InPhase);
}

void UVideoModule::LoadData(const FParameter& InSaveData, EPhase InPhase)
{
	const auto& SaveData = InSaveData.GetRef<FVideoModuleSaveData>();

	if(SaveData.IsSaved())
	{
		SetWindowMode(SaveData.WindowMode, false);
		SetWindowResolution(SaveData.WindowResolution, false);
		SetEnableVSync(SaveData.bEnableVSync, false);
		SetEnableDynamicResolution(SaveData.bEnableDynamicResolution, false);
		SetGlobalVideoQuality(SaveData.GlobalVideoQuality, false);
		SetViewDistanceQuality(SaveData.ViewDistanceQuality, false);
		SetShadowQuality(SaveData.ShadowQuality, false);
		SetGlobalIlluminationQuality(SaveData.GlobalIlluminationQuality, false);
		SetReflectionQuality(SaveData.ReflectionQuality, false);
		SetAntiAliasingQuality(SaveData.AntiAliasingQuality, false);
		SetTextureQuality(SaveData.TextureQuality, false);
		SetVisualEffectQuality(SaveData.VisualEffectQuality, false);
		SetPostProcessingQuality(SaveData.PostProcessingQuality, false);
		SetFoliageQuality(SaveData.FoliageQuality, false);
		SetShadingQuality(SaveData.ShadingQuality, false);
		SetAmbientOcclusionQuality(SaveData.AmbientOcclusionQuality, false);

		ApplyVideoSettings();
	}
}

void UVideoModule::UnloadData(EPhase InPhase)
{
	Super::UnloadData(InPhase);
}

FParameter UVideoModule::ToData()
{
	FVideoModuleSaveData SaveData;
	
	SaveData.WindowMode = GetWindowMode();
	SaveData.WindowResolution = GetWindowResolution();
	SaveData.bEnableVSync = IsEnableVSync();
	SaveData.bEnableDynamicResolution = IsEnableDynamicResolution();
	SaveData.GlobalVideoQuality = GetGlobalVideoQuality();
	SaveData.ViewDistanceQuality = GetViewDistanceQuality();
	SaveData.ShadowQuality = GetShadowQuality();
	SaveData.GlobalIlluminationQuality = GetGlobalIlluminationQuality();
	SaveData.ReflectionQuality = GetReflectionQuality();
	SaveData.AntiAliasingQuality = GetAntiAliasingQuality();
	SaveData.TextureQuality = GetTextureQuality();
	SaveData.VisualEffectQuality = GetVisualEffectQuality();
	SaveData.PostProcessingQuality = GetPostProcessingQuality();
	SaveData.FoliageQuality = GetFoliageQuality();
	SaveData.ShadingQuality = GetShadingQuality();
	SaveData.AmbientOcclusionQuality = GetAmbientOcclusionQuality();

	return FParameter(MoveTemp(SaveData));
}

void UVideoModule::Load_Implementation()
{
	Super::Load_Implementation();

	SetGlobalVideoQuality(GlobalVideoQuality, true);
}

FString UVideoModule::GetModuleDebugMessage()
{
	FString DebugMessage;
	for(auto Iter : MediaPlayerMap)
	{
		DebugMessage.Appendf(TEXT("%s-%s(%s)\n"), *Iter.Key.ToString(), *Iter.Value->GetMovieName().ToString(), *MediaUtils::StateToString(Iter.Value->GetMediaPlayer()->GetPlayerFacade()->GetPlayer() ? Iter.Value->GetMediaPlayer()->GetPlayerFacade()->GetPlayer()->GetControls().GetState() : EMediaState::Stopped));
	}
	DebugMessage.RemoveFromEnd(TEXT("\n"));
	if(!DebugMessage.IsEmpty())
	{
		return DebugMessage;
	}
	return Super::GetModuleDebugMessage();
}

void UVideoModule::AddMediaPlayerToList(AMediaPlayerBase* InMediaPlayer)
{
	if(!MediaPlayers.Contains(InMediaPlayer))
	{
		MediaPlayers.Add(InMediaPlayer);
	}
	if(!MediaPlayerMap.Contains(InMediaPlayer->GetNameP()))
	{
		MediaPlayerMap.Add(InMediaPlayer->GetNameP(), InMediaPlayer);
	}
}

void UVideoModule::RemoveMediaPlayerFromList(AMediaPlayerBase* InMediaPlayer)
{
	if(MediaPlayers.Contains(InMediaPlayer))
	{
		MediaPlayers.Remove(InMediaPlayer);
	}
	if(MediaPlayerMap.Contains(InMediaPlayer->GetNameP()))
	{
		MediaPlayerMap.Remove(InMediaPlayer->GetNameP());
	}
}

void UVideoModule::RemoveMediaPlayerFromListByName(const FName InName)
{
	RemoveMediaPlayerFromList(GetMediaPlayerByName(InName));
}

AMediaPlayerBase* UVideoModule::GetMediaPlayerByName(const FName InName) const
{
	if(MediaPlayerMap.Contains(InName))
	{
		return MediaPlayerMap[InName];
	}
	return nullptr;
}

void UVideoModule::PlayMovieForMediaPlayer(const FName InName, const FName InMovieName, bool bMulticast, APlayerController* InController)
{
	if(AMediaPlayerBase* MediaPlayer = GetMediaPlayerByName(InName))
	{
		MediaPlayer->PlayMovie(InMovieName, bMulticast, InController);
	}
}

void UVideoModule::PlayMovieForMediaPlayerWithDelegate(const FName InName, const FName InMovieName, const FOnMoviePlayFinishedSingleDelegate& InOnPlayFinished, bool bMulticast, APlayerController* InController)
{
	if(AMediaPlayerBase* MediaPlayer = GetMediaPlayerByName(InName))
	{
		MediaPlayer->PlayMovieWithDelegate(InMovieName, InOnPlayFinished, bMulticast, InController);
	}
}

void UVideoModule::PauseMovieForMediaPlayer(const FName InName, bool bMulticast, APlayerController* InController)
{
	if(AMediaPlayerBase* MediaPlayer = GetMediaPlayerByName(InName))
	{
		MediaPlayer->PauseMovie(bMulticast, InController);
	}
}

void UVideoModule::SeekMovieForMediaPlayer(const FName InName, const FTimespan& InTimespan, bool bMulticast, APlayerController* InController)
{
	if(AMediaPlayerBase* MediaPlayer = GetMediaPlayerByName(InName))
	{
		MediaPlayer->SeekMovie(InTimespan, bMulticast, InController);
	}
}

void UVideoModule::StopMovieForMediaPlayer(const FName InName, bool bSkip, bool bMulticast, APlayerController* InController)
{
	if(AMediaPlayerBase* MediaPlayer = GetMediaPlayerByName(InName))
	{
		MediaPlayer->StopMovie(bSkip, bMulticast, InController);
	}
}

void UVideoModule::ApplyVideoSettings()
{
	if ((GetWorld() && GetWorld()->IsPlayInEditor()) ||
		FParse::Param(FCommandLine::Get(), TEXT("PreserveGameWindowLayout")))
	{
		GetGameUserSettings()->ApplyNonResolutionSettings();
		ApplyAmbientOcclusionSettings();
		return;
	}
	GetGameUserSettings()->ApplySettings(true);
	ApplyAmbientOcclusionSettings();
}

#if WITH_EDITOR
void UVideoModule::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	const FProperty* Property = PropertyChangedEvent.MemberProperty;

	if(Property && PropertyChangedEvent.ChangeType != EPropertyChangeType::Interactive)
	{
		const FName PropertyName = Property->GetFName();

		bool bApplySetting = GetWorld() && GetWorld()->IsGameWorld();
		
		if(PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UVideoModule, bEnableVSync) ||
			PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UVideoModule, bEnableDynamicResolution))
		{
			bApplySetting = true;
		}
		else if(PropertyName.ToString().EndsWith(TEXT("Quality")))
		{
			const EVideoQuality Quality = *Property->ContainerPtrToValuePtr<EVideoQuality>(this);
			if(PropertyName == GET_MEMBER_NAME_STRING_CHECKED(UVideoModule, GlobalVideoQuality))
			{
				if(Quality != EVideoQuality::Custom)
				{
					ViewDistanceQuality = Quality;
					ShadowQuality = Quality;
					GlobalIlluminationQuality = Quality;
					ReflectionQuality = Quality;
					AntiAliasingQuality = Quality;
					TextureQuality = Quality;
					VisualEffectQuality = Quality;
					PostProcessingQuality = Quality;
					FoliageQuality = Quality;
					ShadingQuality = Quality;
					AmbientOcclusionQuality = Quality;
				}
			}
			else if(Quality != GlobalVideoQuality)
			{
				GlobalVideoQuality = EVideoQuality::Custom;
			}
			bApplySetting = true;
		}
		if(bApplySetting)
		{
			ApplyVideoSettings();
		}
	}
}
#endif

void UVideoModule::SetWindowMode(EWindowModeN InMode, bool bApply)
{
	WindowMode = InMode;
	if(GetWorld() && GetWorld()->IsPlayInEditor()) return;
	GetGameUserSettings()->SetFullscreenMode((EWindowMode::Type)InMode);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetWindowResolution(FIntPoint InResolution, bool bApply)
{
	WindowResolution = InResolution;
	if(GetWorld() && GetWorld()->IsPlayInEditor()) return;
	GetGameUserSettings()->SetScreenResolution(InResolution == FIntPoint::ZeroValue ? GetDesktopResolution() : InResolution);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

FIntPoint UVideoModule::GetDesktopResolution() const
{
	return GetGameUserSettings()->GetDesktopResolution();
}

void UVideoModule::SetEnableVSync(bool bInValue, bool bApply)
{
	bEnableVSync = bInValue;
	GetGameUserSettings()->SetVSyncEnabled(bInValue);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetEnableDynamicResolution(bool bInValue, bool bApply)
{
	bEnableDynamicResolution = bInValue;
	GetGameUserSettings()->SetDynamicResolutionEnabled(bInValue);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetGlobalVideoQuality(EVideoQuality InQuality, bool bApply)
{
	GlobalVideoQuality = InQuality;
	if(InQuality != EVideoQuality::Custom)
	{
		SetViewDistanceQuality(InQuality, false);
		SetShadowQuality(InQuality, false);
		SetGlobalIlluminationQuality(InQuality, false);
		SetReflectionQuality(InQuality, false);
		SetAntiAliasingQuality(InQuality, false);
		SetTextureQuality(InQuality, false);
		SetVisualEffectQuality(InQuality, false);
		SetPostProcessingQuality(InQuality, false);
		SetFoliageQuality(InQuality, false);
		SetShadingQuality(InQuality, false);
		SetAmbientOcclusionQuality(InQuality, false);
		if(bApply) ApplyVideoSettings();
	}
}

void UVideoModule::SetViewDistanceQuality(EVideoQuality InQuality, bool bApply)
{
	ViewDistanceQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetViewDistanceQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetShadowQuality(EVideoQuality InQuality, bool bApply)
{
	ShadowQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetShadowQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetGlobalIlluminationQuality(EVideoQuality InQuality, bool bApply)
{
	GlobalIlluminationQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetGlobalIlluminationQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetReflectionQuality(EVideoQuality InQuality, bool bApply)
{
	ReflectionQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetReflectionQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetAntiAliasingQuality(EVideoQuality InQuality, bool bApply)
{
	AntiAliasingQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetAntiAliasingQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetTextureQuality(EVideoQuality InQuality, bool bApply)
{
	TextureQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetTextureQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetVisualEffectQuality(EVideoQuality InQuality, bool bApply)
{
	VisualEffectQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetVisualEffectQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetPostProcessingQuality(EVideoQuality InQuality, bool bApply)
{
	PostProcessingQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetPostProcessingQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetFoliageQuality(EVideoQuality InQuality, bool bApply)
{
	FoliageQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetFoliageQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

void UVideoModule::SetShadingQuality(EVideoQuality InQuality, bool bApply)
{
	ShadingQuality = InQuality;
	if(InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	GetGameUserSettings()->SetShadingQuality((int32)InQuality);
	if(bApply) GetGameUserSettings()->ApplySettings(false);
}

UGameUserSettings* UVideoModule::GetGameUserSettings() const
{
	return GEngine->GetGameUserSettings();
}

void UVideoModule::SetAmbientOcclusionQuality(EVideoQuality InQuality, bool bApply)
{
	if (InQuality > EVideoQuality::Cinematic) return;
	AmbientOcclusionQuality = InQuality;
	if (InQuality != GlobalVideoQuality) GlobalVideoQuality = EVideoQuality::Custom;
	if (bApply) ApplyVideoSettings();
}

void UVideoModule::ApplyAmbientOcclusionSettings()
{
	const int32 Quality = FMath::Clamp(static_cast<int32>(AmbientOcclusionQuality), 0, 4);
	const float MaxQuality[] = {0.f, 60.f, 100.f, 100.f, 100.f};
	const float MipFactor[] = {1.f, 1.f, 0.6f, 0.4f, 0.4f};
	const float RadiusScale[] = {1.2f, 1.5f, 1.5f, 1.f, 1.f};
	auto SetVariable = [](const TCHAR* Name, float Value)
	{
		if (IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name))
		{
			Variable->Set(Value, ECVF_SetByGameSetting);
		}
	};
	SetVariable(TEXT("r.AmbientOcclusionLevels"), Quality == 0 ? 0.f : -1.f);
	SetVariable(TEXT("r.AmbientOcclusionMaxQuality"), MaxQuality[Quality]);
	SetVariable(TEXT("r.AmbientOcclusionMipLevelFactor"), MipFactor[Quality]);
	SetVariable(TEXT("r.AmbientOcclusionRadiusScale"), RadiusScale[Quality]);
	SetVariable(TEXT("r.GTAO.NumAngles"), Quality == 4 ? 4.f : 2.f);
}

void UVideoModule::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(UVideoModule, MediaPlayers);
}
