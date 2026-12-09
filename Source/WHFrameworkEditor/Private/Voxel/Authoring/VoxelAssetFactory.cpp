#include "Voxel/Authoring/VoxelAssetFactory.h"

#include "Common/Asset/FrameworkAssetCategories.h"

#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Common/Asset/AssetTemplateDialog.h"
#include "Misc/MessageDialog.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelTemplate.h"

#define LOCTEXT_NAMESPACE "VoxelAssetFactory"

namespace
{
	void GetTemplates(const FAssetTemplateType&, TArray<FAssetTemplate>& Out, FName&)
	{
		FAssetTemplateDialog::GetSavedTemplates(UVoxelTemplate::StaticClass(), Out,
			[](const UObject& Object, FText& Label, FText& Description)
		{
			const UVoxelTemplate& Template = *CastChecked<UVoxelTemplate>(&Object);
			if (!Template.Data.Id.IsValid())
			{
				return false;
			}
			Label = Template.DisplayName;
			Description = Template.Description;
			return true;
		});
	}

	bool PrepareTemplateData(const FAssetTemplate& Choice, FVoxelAssetData& OutData, FString& Error)
	{
		UVoxelTemplate* SavedTemplate = Cast<UVoxelTemplate>(Choice.Source.TryLoad());
		if (!SavedTemplate || SavedTemplate->GetOutermost()->IsDirty())
		{
			Error = TEXT("Save the template before creating an asset from it.");
			return false;
		}

		// Final package creation assigns the asset's persistent identity and paths.
		TStrongObjectPtr<UVoxelAsset> Draft(NewObject<UVoxelAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		Draft->InitializeNewAsset();
		TMap<FName, FLinearColor> Colors;
		for (const FVoxelTemplateColorParameter& Color : SavedTemplate->ColorParameters)
		{
			Colors.Add(Color.Name, Color.DefaultColor);
		}
		return FVoxelAssetEditing::BuildTemplateCandidate(*Draft, *SavedTemplate, Colors, OutData, Error);
	}
}

bool UVoxelAssetFactory::ConfigureProperties()
{
	PickedClass = nullptr;
	TemplateData = {};
	const TArray<FAssetTemplateType> Types{{UVoxelAsset::StaticClass(), NAME_None, UVoxelAsset::StaticClass()->GetDisplayNameText()}};
	FAssetTemplateType Type;
	FAssetTemplate Template;
	if (!FAssetTemplateDialog::Pick(LOCTEXT("CreateVoxel", "Create Voxel Asset"), Types, GetTemplates, Type, Template))
	{
		return false;
	}
	if (!Template.Key.IsNone())
	{
		FString Error;
		if (!PrepareTemplateData(Template, TemplateData, Error))
		{
			FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
			return false;
		}
	}
	PickedClass = UVoxelAsset::StaticClass();
	return true;
}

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

TArray<FAssetCategoryPath> UVoxelAssetFactory::GetAssetMenuPathsForCategory(FName InCategory) const
{
	if (InCategory == TEXT("WHFramework"))
	{
		return {FrameworkAssetCategories::Path(FrameworkAssetCategories::Voxel())};
	}
	return Super::GetAssetMenuPathsForCategory(InCategory);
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
	if (TemplateData.Id.IsValid())
	{
		TemplateData.Id = Asset->Data.Id;
		TemplateData.Name = Asset->Data.Name;
		Asset->SetManagedPaths(TemplateData);
		Asset->Data = MoveTemp(TemplateData);
		TemplateData = {};
	}
	return Asset;
}

UVoxelTemplateFactory::UVoxelTemplateFactory()
{
	SupportedClass = UVoxelTemplate::StaticClass();
	bCreateNew = true;
	bEditAfterNew = true;
}

uint32 UVoxelTemplateFactory::GetMenuCategories() const
{
	return GetDefault<UVoxelAssetFactory>()->GetMenuCategories();
}

TArray<FAssetCategoryPath> UVoxelTemplateFactory::GetAssetMenuPathsForCategory(FName InCategory) const
{
	return GetDefault<UVoxelAssetFactory>()->GetAssetMenuPathsForCategory(InCategory);
}

FString UVoxelTemplateFactory::GetDefaultNewAssetName() const
{
	return TEXT("VT_NewTemplate");
}

FText UVoxelTemplateFactory::GetDisplayName() const
{
	return UVoxelTemplate::StaticClass()->GetDisplayNameText();
}

UObject* UVoxelTemplateFactory::FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn)
{
	FString DisplayName = Name.ToString();
	if (!DisplayName.RemoveFromStart(TEXT("VT_"), ESearchCase::CaseSensitive))
	{
		UE_LOG(LogTemp, Error, TEXT("Voxel template names must start with VT_: %s"), *Name.ToString());
		return nullptr;
	}
	UVoxelTemplate* Template = NewObject<UVoxelTemplate>(Parent, Class, Name, Flags | RF_Transactional);
	Template->InitializeNewAsset();
	Template->DisplayName = FText::FromString(MoveTemp(DisplayName));
	return Template;
}

#undef LOCTEXT_NAMESPACE
