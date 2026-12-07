#include "Voxel/Authoring/VoxelAssetFactory.h"

#include "Common/Asset/FrameworkAssetCategories.h"

#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Common/Asset/AssetTemplateDialog.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/MessageDialog.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelEditorSettings.h"

#define LOCTEXT_NAMESPACE "VoxelAssetFactory"

namespace
{
	constexpr TCHAR BlockoutPrefix[] = TEXT("BasicBlockout:");

	bool IsVoxelTemplateCategory(const FVoxelTemplateCategory& Category)
	{
		return !Category.Category.IsNone() && (Category.SourceClass.IsNull() ||
			Category.SourceClass.ToSoftObjectPath() == FSoftObjectPath(UVoxelAsset::StaticClass()));
	}

	void GetTemplates(const FAssetTemplateType&, TArray<FAssetTemplate>& Out, FName&)
	{
		auto& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry").Get();
		TSet<FSoftObjectPath> AddedTemplates;
		const auto AddTemplate = [&Registry, &Out, &AddedTemplates](const FAssetData& Asset, FName Category)
		{
			const FSoftObjectPath Path = Asset.GetSoftObjectPath();
			if (!Asset.IsValid() || AddedTemplates.Contains(Path))
			{
				return;
			}
			const UVoxelTemplate* SavedTemplate = Cast<UVoxelTemplate>(Asset.GetAsset());
			if (!SavedTemplate || SavedTemplate->TemplateAsset.IsNull() || SavedTemplate->GetOutermost()->IsDirty())
			{
				return;
			}
			const FAssetData Source = Registry.GetAssetByObjectPath(SavedTemplate->TemplateAsset.ToSoftObjectPath());
			const UClass* SourceClass = Source.GetClass();
			if (!SourceClass || !SourceClass->IsChildOf(UVoxelAsset::StaticClass()) ||
				(SavedTemplate->TemplateAsset.IsValid() && SavedTemplate->TemplateAsset->GetOutermost()->IsDirty()))
			{
				return;
			}
			AddedTemplates.Add(Path);
			const FName Group = Category.IsNone() ? SavedTemplate->TemplateCategory : Category;
			const FText Label = SavedTemplate->DisplayName.IsEmpty() ? FText::FromName(Asset.AssetName) : SavedTemplate->DisplayName;
			Out.Add({FName(*Path.ToString()), Group.IsNone() ? Label :
				FText::Format(LOCTEXT("CategorizedTemplate", "{0} / {1}"), FText::FromName(Group), Label),
				SavedTemplate->Description, SavedTemplate->TemplateAsset.ToSoftObjectPath()});
		};

		TSet<FName> Blockouts;
		for (const FVoxelTemplateCategory& Category : GetDefault<UVoxelEditorSettings>()->Categories)
		{
			if (!IsVoxelTemplateCategory(Category))
			{
				continue;
			}
			if (!Category.Blocks.IsEmpty() && !Blockouts.Contains(Category.Category))
			{
				Blockouts.Add(Category.Category);
				Out.Add({FName(*(FString(BlockoutPrefix) + Category.Category.ToString())),
					FText::Format(LOCTEXT("Basic", "Basic {0}"), FText::FromName(Category.Category)),
					LOCTEXT("Blocks", "Editable voxel meshes."), {}});
			}
			if (!Category.DefaultTemplate.IsNull())
			{
				AddTemplate(Registry.GetAssetByObjectPath(Category.DefaultTemplate.ToSoftObjectPath()), Category.Category);
			}
			for (const TSoftObjectPtr<UVoxelTemplate>& Alternative : Category.Alternatives)
			{
				AddTemplate(Registry.GetAssetByObjectPath(Alternative.ToSoftObjectPath()), Category.Category);
			}
		}

		TArray<FAssetData> SavedTemplates;
		Registry.GetAssetsByClass(UVoxelTemplate::StaticClass()->GetClassPathName(), SavedTemplates, true);
		SavedTemplates.Sort([](const FAssetData& A, const FAssetData& B) { return A.PackageName.LexicalLess(B.PackageName); });
		for (const FAssetData& Asset : SavedTemplates)
		{
			AddTemplate(Asset, NAME_None);
		}
	}

	bool PrepareTemplateData(const FAssetTemplate& Choice, FVoxelAssetData& OutData, FString& Error)
	{
		// Final package creation assigns the asset's persistent identity and paths.
		TStrongObjectPtr<UVoxelAsset> Draft(NewObject<UVoxelAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		Draft->InitializeNewAsset();
		FString Key = Choice.Key.ToString();
		if (Key.RemoveFromStart(BlockoutPrefix))
		{
			const FName CategoryName(*Key);
			const FVoxelTemplateCategory* Category = GetDefault<UVoxelEditorSettings>()->Categories.FindByPredicate(
				[CategoryName](const FVoxelTemplateCategory& Entry)
				{
					return Entry.Category == CategoryName && IsVoxelTemplateCategory(Entry) && !Entry.Blocks.IsEmpty();
				});
			if (!Category || Draft->Data.Palette.IsEmpty())
			{
				Error = TEXT("The selected blockout has no editable meshes or palette.");
				return false;
			}
			Draft->Data.Parts.Reset();
			for (const FVoxelTemplateBlock& Block : Category->Blocks)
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
		UVoxelTemplate* SavedTemplate = Cast<UVoxelTemplate>(FSoftObjectPath(Choice.Key.ToString()).TryLoad());
		if (!SavedTemplate || SavedTemplate->GetOutermost()->IsDirty())
		{
			Error = TEXT("Save the template before creating an asset from it.");
			return false;
		}
		TMap<FName, FLinearColor> Colors;
		for (const FVoxelTemplateColorParameter& Color : SavedTemplate->ColorParameters) Colors.Add(Color.Name, Color.DefaultColor);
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
	return NewObject<UVoxelTemplate>(Parent, Class, Name, Flags | RF_Transactional);
}

#undef LOCTEXT_NAMESPACE
