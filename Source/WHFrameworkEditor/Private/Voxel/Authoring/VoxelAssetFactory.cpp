#include "Voxel/Authoring/VoxelAssetFactory.h"

#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Voxel/Authoring/VoxelAsset.h"

UVoxelAssetFactory::UVoxelAssetFactory(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SupportedClass = UVoxelAsset::StaticClass();
	ParentClass = UVoxelAsset::StaticClass();
	PickedClass = nullptr;
	ClassPickerTitle = NSLOCTEXT("VoxelAssetFactory", "PickClass", "Select Voxel Asset Class");
	bCreateNew = true;
	bEditAfterNew = true;
}

uint32 UVoxelAssetFactory::GetMenuCategories() const
{
	return FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().FindAdvancedAssetCategory(TEXT("WHFramework"));
}

FText UVoxelAssetFactory::GetDisplayName() const
{
	return SupportedClass ? SupportedClass->GetDisplayNameText() : UVoxelAsset::StaticClass()->GetDisplayNameText();
}

FString UVoxelAssetFactory::GetDefaultNewAssetName() const
{
	return TEXT("VA_NewVoxelAsset");
}

UObject* UVoxelAssetFactory::FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags InFlags, UObject* InContext, FFeedbackContext* InWarn)
{
	UClass* AssetClass = PickedClass ? PickedClass.Get() : InClass;
	if (!AssetClass || !AssetClass->IsChildOf(SupportedClass))
	{
		return nullptr;
	}
	if (!InName.ToString().StartsWith(TEXT("VA_"), ESearchCase::CaseSensitive))
	{
		UE_LOG(LogTemp, Error, TEXT("Voxel asset names must start with VA_: %s"), *InName.ToString());
		return nullptr;
	}
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(InParent, AssetClass, InName, InFlags | RF_Transactional);
	Asset->InitializeNewAsset();
	return Asset;
}
