#include "Voxel/Authoring/VoxelAssetFactory.h"

#include "Common/Asset/FrameworkAssetCategories.h"

#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Asset/Authoring/AssetStartingTemplateDialog.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/MessageDialog.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelStartingTemplateSettings.h"

#define LOCTEXT_NAMESPACE "VoxelAssetFactory"

namespace
{
	const FVoxelStartingCategory* FindCategory(const FAssetStartingTemplateType& Type)
	{
		const auto& Categories = GetDefault<UVoxelStartingTemplateSettings>()->Categories;
		for (const UClass* Class = Type.AssetClass; Class; Class = Class->GetSuperClass())
		{
			for (const FVoxelStartingCategory& Entry : Categories)
			{
				if (Entry.Category == Type.Category && Entry.SourceClass.ToSoftObjectPath() == FSoftObjectPath(Class)) return &Entry;
			}
		}
		return nullptr;
	}

	void GetTemplates(const FAssetStartingTemplateType& Type, TArray<FAssetStartingTemplate>& Out, FName& DefaultKey)
	{
		const FVoxelStartingCategory* Category = FindCategory(Type);
		if (Category && !Category->Blocks.IsEmpty())
		{
			DefaultKey = TEXT("BasicBlockout");
			Out.Add({DefaultKey, FText::Format(LOCTEXT("Basic", "Basic {0}"), FText::FromName(Category->Category)),
				LOCTEXT("Blocks", "Editable voxel meshes."), {}});
		}
		auto& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry").Get();
		TArray<FAssetData> Presets;
		Registry.GetAssetsByClass(UVoxelAssetPreset::StaticClass()->GetClassPathName(), Presets, true);
		Presets.Sort([](const FAssetData& A, const FAssetData& B) { return A.PackageName.LexicalLess(B.PackageName); });
		for (const FAssetData& Asset : Presets)
		{
			const UVoxelAssetPreset* Preset = Cast<UVoxelAssetPreset>(Asset.GetAsset());
			if (!Preset || Preset->TemplateAsset.IsNull() || Preset->GetOutermost()->IsDirty()) continue;
			const FSoftObjectPath Path = Asset.GetSoftObjectPath();
			const bool bDefault = Category && Category->DefaultTemplate.ToSoftObjectPath() == Path;
			if (Category && !bDefault && Preset->StartingCategory != Type.Category &&
				!Category->Alternatives.ContainsByPredicate([&Path](const auto& Alt) { return Alt.ToSoftObjectPath() == Path; })) continue;
			const FAssetData Source = Registry.GetAssetByObjectPath(Preset->TemplateAsset.ToSoftObjectPath());
			const UClass* SourceClass = Source.GetClass();
			if (!SourceClass || !Type.AssetClass->IsChildOf(SourceClass) || (Preset->TemplateAsset.IsValid() && Preset->TemplateAsset->GetOutermost()->IsDirty())) continue;
			const FName Key(*Path.ToString());
			Out.Add({Key, Preset->DisplayName.IsEmpty() ? FText::FromName(Asset.AssetName) : Preset->DisplayName,
				Preset->Description, Preset->TemplateAsset.ToSoftObjectPath()});
			if (bDefault) DefaultKey = Key;
		}
	}

	bool PrepareStartingData(const FAssetStartingTemplateType& Type, const FAssetStartingTemplate& Choice, FVoxelAssetData& OutData, FString& Error)
	{
		// GetTransientPackage is /Engine/Transient. Its temporary identity and paths are replaced in FactoryCreateNew.
		TStrongObjectPtr<UVoxelAsset> Draft(NewObject<UVoxelAsset>(GetTransientPackage(), Type.AssetClass, NAME_None, RF_Transient));
		Draft->InitializeNewAsset();
		if (Choice.Key == TEXT("BasicBlockout"))
		{
			const FVoxelStartingCategory* Category = FindCategory(Type);
			if (!Category || Category->Blocks.IsEmpty() || Draft->Data.Palette.IsEmpty())
			{
				Error = TEXT("The selected blockout has no editable meshes or palette.");
				return false;
			}
			Draft->Data.Parts.Reset();
			for (const FVoxelStartingBlock& Block : Category->Blocks)
			{
				FVoxelAssetPart* Mesh = Draft->Data.Parts.FindByPredicate([&](const FVoxelAssetPart& Part) { return Part.Name == Block.Mesh; });
				if (!Mesh)
				{
					Mesh = &Draft->Data.Parts.AddDefaulted_GetRef();
					Mesh->Id = FGuid::NewGuid();
					Mesh->Name = Block.Mesh;
					Mesh->bVariableSizeVoxels = true;
				}
				FVoxelAssetCuboid& Cube = Mesh->Cuboids.AddDefaulted_GetRef();
				Cube.Palette = Draft->Data.Palette[0].Id;
				Cube.MinimumCm = Block.Minimum;
				Cube.SizeCm = Block.Size;
			}
			if (!FVoxelAssetEditing::Validate(Draft->Data, Error)) return false;
			OutData = MoveTemp(Draft->Data);
			return true;
		}
		UVoxelAssetPreset* Preset = Cast<UVoxelAssetPreset>(FSoftObjectPath(Choice.Key.ToString()).TryLoad());
		if (!Preset || Preset->GetOutermost()->IsDirty())
		{
			Error = TEXT("Save the starting template before creating an asset from it.");
			return false;
		}
		TMap<FName, FLinearColor> Colors;
		for (const FVoxelPresetColorParameter& Color : Preset->ColorParameters) Colors.Add(Color.Name, Color.DefaultColor);
		return FVoxelAssetEditing::BuildPresetCandidate(*Draft, *Preset, Colors, OutData, Error);
	}
}

bool UVoxelAssetFactory::ConfigureProperties()
{
	PickedClass = nullptr;
	StartingData = {};
	TArray<FAssetStartingTemplateType> SourceTypes;
	FAssetStartingTemplateDialog::GetSourceTypes(ParentClass, SourceTypes);
	TArray<FAssetStartingTemplateType> Types;
	for (const FAssetStartingTemplateType& Type : SourceTypes)
	{
		Types.Add(Type);
		TSet<FName> Seen;
		for (const FVoxelStartingCategory& Category : GetDefault<UVoxelStartingTemplateSettings>()->Categories)
		{
			const FAssetStartingTemplateType Variant{Type.AssetClass, Category.Category,
				FText::Format(LOCTEXT("TypedCategory", "{0} / {1}"), Type.Label, FText::FromName(Category.Category))};
			if (!Category.Category.IsNone() && !Seen.Contains(Category.Category) && FindCategory(Variant))
			{
				Seen.Add(Category.Category);
				Types.Add(Variant);
			}
		}
	}
	FAssetStartingTemplateType Type;
	FAssetStartingTemplate Template;
	if (!FAssetStartingTemplateDialog::Pick(LOCTEXT("CreateVoxel", "Create Voxel Asset"), Types, GetTemplates, Type, Template)) return false;
	if (!Template.Key.IsNone())
	{
		FString Error;
		if (!PrepareStartingData(Type, Template, StartingData, Error))
		{
			FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
			return false;
		}
	}
	PickedClass = Type.AssetClass;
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
	if (StartingData.Id.IsValid())
	{
		StartingData.Id = Asset->Data.Id;
		StartingData.Name = Asset->Data.Name;
		Asset->SetManagedPaths(StartingData);
		Asset->Data = MoveTemp(StartingData);
		StartingData = {};
	}
	return Asset;
}

UVoxelStartingTemplateFactory::UVoxelStartingTemplateFactory()
{
	SupportedClass = UVoxelAssetPreset::StaticClass();
	bCreateNew = true;
	bEditAfterNew = true;
}

uint32 UVoxelStartingTemplateFactory::GetMenuCategories() const
{
	return GetDefault<UVoxelAssetFactory>()->GetMenuCategories();
}

TArray<FAssetCategoryPath> UVoxelStartingTemplateFactory::GetAssetMenuPathsForCategory(FName InCategory) const
{
	return GetDefault<UVoxelAssetFactory>()->GetAssetMenuPathsForCategory(InCategory);
}

FString UVoxelStartingTemplateFactory::GetDefaultNewAssetName() const
{
	return TEXT("VP_NewStartingTemplate");
}

FText UVoxelStartingTemplateFactory::GetDisplayName() const
{
	return UVoxelAssetPreset::StaticClass()->GetDisplayNameText();
}

UObject* UVoxelStartingTemplateFactory::FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn)
{
	return NewObject<UVoxelAssetPreset>(Parent, Class, Name, Flags | RF_Transactional);
}

#undef LOCTEXT_NAMESPACE
