// Copyright Epic Games, Inc. All Rights Reserved.

#include "Asset/AssetManagerBase.h"

#include "Debug/DebugModuleTypes.h"
#include "Engine/StreamableManager.h"
#include "Interfaces/IPluginManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Scene/Object/SceneObjectData.h"

UAssetManagerBase::UAssetManagerBase()
{
	PrimaryAssetMap = TMap<FPrimaryAssetType, FPrimaryAssets>();
}

UAssetManagerBase& UAssetManagerBase::Get()
{
	UAssetManagerBase* Instance = GEngine ? Cast<UAssetManagerBase>(GEngine->AssetManager) : nullptr;
	checkf(Instance, TEXT("Invalid AssetManager in DefaultEngine.ini, must be AssetManagerBase"));
	return *Instance;
}

void UAssetManagerBase::StartInitialLoading()
{
	Super::StartInitialLoading();

	const FPrimaryAssetType SceneObjectType(TEXT("SceneObject"));
	FPrimaryAssetTypeInfo ExistingType;
	const bool bHasConfiguredType = GetPrimaryAssetTypeInfo(SceneObjectType, ExistingType);
	if (bHasConfiguredType && (ExistingType.AssetBaseClassLoaded != USceneObjectData::StaticClass() ||
		ExistingType.bHasBlueprintClasses || ExistingType.bIsEditorOnly))
	{
		UE_LOG(LogTemp, Error, TEXT("SceneObject primary asset type has incompatible scan settings."));
		return;
	}
	TArray<FString> Paths{TEXT("/Game")};
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
	{
		Paths.AddUnique(Plugin->GetMountedAssetPath());
	}
	ScanPathsForPrimaryAssets(SceneObjectType, Paths, USceneObjectData::StaticClass(), false, false, false);
	if (!bHasConfiguredType)
	{
		FPrimaryAssetRules Rules;
		Rules.CookRule = EPrimaryAssetCookRule::AlwaysCook;
		SetPrimaryAssetTypeRules(SceneObjectType, Rules);
	}
}

void UAssetManagerBase::ReleaseRuntimeData()
{
	for(auto& Iter1 : PrimaryAssetMap)
	{
		for(auto& Iter2 : Iter1.Value.Assets)
		{
			Iter2.Value->OnReset();
		}
	}
	PrimaryAssetMap.Empty();
}

TSharedPtr<FStreamableHandle> UAssetManagerBase::LoadPrimaryAsset(const FPrimaryAssetId& AssetToLoad, const TArray<FName>& LoadBundles, FStreamableDelegate DelegateToCall, TAsyncLoadPriority Priority, UE::FSourceLocation Location)
{
	return Super::LoadPrimaryAsset(AssetToLoad, LoadBundles, DelegateToCall, Priority, Location);
}

UPrimaryAssetBase* UAssetManagerBase::LoadPrimaryAsset(const FPrimaryAssetId& InPrimaryAssetId, bool bEnsured)
{
	UPrimaryAssetBase* LoadedAsset = nullptr;

	if(InPrimaryAssetId.IsValid())
	{
		FPrimaryAssets& PrimaryAssets = PrimaryAssetMap.FindOrAdd(InPrimaryAssetId.PrimaryAssetType);

		if(!PrimaryAssets.Assets.Contains(InPrimaryAssetId))
		{
			const FSoftObjectPath AssetPath = GetPrimaryAssetPath(InPrimaryAssetId);
			LoadedAsset = Cast<UPrimaryAssetBase>(AssetPath.TryLoad());
			if(LoadedAsset)
			{
				LoadedAsset->OnInitialize();
				PrimaryAssets.Assets.Add(InPrimaryAssetId, LoadedAsset);
			}
		}
		else
		{
			LoadedAsset = PrimaryAssets.Assets[InPrimaryAssetId];
		}
	}

	ensureEditorMsgf(!bEnsured || LoadedAsset, FString::Printf(TEXT("Failed to load asset for identifier %s!"), *InPrimaryAssetId.ToString()), EDC_Asset, EDV_Error);
	return LoadedAsset;
}

TSharedPtr<FStreamableHandle> UAssetManagerBase::LoadPrimaryAssets(const TArray<FPrimaryAssetId>& AssetsToLoad, const TArray<FName>& LoadBundles, FStreamableDelegate DelegateToCall, TAsyncLoadPriority Priority, UE::FSourceLocation Location)
{
	return Super::LoadPrimaryAssets(AssetsToLoad, LoadBundles, DelegateToCall, Priority, Location);
}

TArray<UPrimaryAssetBase*> UAssetManagerBase::LoadPrimaryAssets(FPrimaryAssetType InPrimaryAssetType, bool bEnsured)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(WH_LoadPrimaryAssets);
	TArray<UPrimaryAssetBase*> LoadedAssets;

	TArray<FPrimaryAssetId> AssetIds;
	GetPrimaryAssetIdList(InPrimaryAssetType, AssetIds);

	TArray<FSoftObjectPath> UnloadedPaths;
	if (IsInGameThread())
	{
		UnloadedPaths.Reserve(AssetIds.Num());
		const FPrimaryAssets* RuntimeAssets = PrimaryAssetMap.Find(InPrimaryAssetType);
		for (const FPrimaryAssetId& AssetId : AssetIds)
		{
			if (RuntimeAssets && RuntimeAssets->Assets.Contains(AssetId)) continue;
			const FSoftObjectPath Path = GetPrimaryAssetPath(AssetId);
			if (Path.IsValid() && !Path.ResolveObject()) UnloadedPaths.AddUnique(Path);
		}
	}
	// Keep the batch resident while each asset takes the existing initialization path in ID order.
	const TSharedPtr<FStreamableHandle> BatchHandle = UnloadedPaths.Num() > 1
		? GetStreamableManager().RequestSyncLoad(MoveTemp(UnloadedPaths), false, TEXT("WHFramework.PrimaryAssets"))
		: nullptr;
	LoadedAssets.Reserve(AssetIds.Num());
	for (const FPrimaryAssetId& AssetId : AssetIds)
	{
		if (UPrimaryAssetBase* Asset = LoadPrimaryAsset(AssetId, bEnsured))
		{
			LoadedAssets.Add(Asset);
		}
	}
	
	ensureEditorMsgf(!bEnsured || !LoadedAssets.IsEmpty(), FString::Printf(TEXT("Failed to load assets for identifier %s!"), *InPrimaryAssetType.ToString()), EDC_Asset, EDV_Error);
	return LoadedAssets;
}
