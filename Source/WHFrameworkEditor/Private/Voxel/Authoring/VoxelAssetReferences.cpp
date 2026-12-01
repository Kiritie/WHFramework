#include "Voxel/Authoring/VoxelAssetReferences.h"

#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "IDetailCustomization.h"
#include "IDetailGroup.h"
#include "IDetailsView.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VoxelAssetReferences"

FText FVoxelAssetReferences::GetProductName(const FVoxelAssetData& Data, const FVoxelAssetProduct& Product)
{
	const auto Matches = [&Product](const auto& Entry) { return Entry.Id == Product.Source; };
	if (const auto* Part = Data.Parts.FindByPredicate(Matches)) return FText::FromName(Part->Name);
	if (const auto* Material = Data.Palette.FindByPredicate(Matches)) return FText::FromName(Material->Name);
	if (const auto* Clip = Data.Clips.FindByPredicate(Matches)) return FText::FromName(Clip->Name);
	return FText::FromName(Data.Name);
}

namespace
{
	class FVoxelAssetDetailsCustomization : public IDetailCustomization
	{
	public:
		FVoxelAssetDetailsCustomization(UVoxelAsset* InAsset, UStruct* InOptionsClass) : Asset(InAsset), OptionsClass(InOptionsClass) {}

		virtual void CustomizeDetails(IDetailLayoutBuilder& Builder) override
		{
			UVoxelAsset* Source = Asset.Get();
			if (!Source) return;
			IDetailCategoryBuilder& Settings = Builder.EditCategory(TEXT("Asset"), LOCTEXT("Asset", "Asset"), ECategoryPriority::Important);
			if (FindFProperty<FProperty>(OptionsClass.Get(), TEXT("AssetName")))
			{
				Settings.AddProperty(Builder.GetProperty(TEXT("AssetName")));
			}
			Settings.AddExternalObjectProperty({Source}, GET_MEMBER_NAME_CHECKED(UVoxelAsset, ThumbnailFraming));
			IDetailGroup& Category = Settings.AddGroup(TEXT("References"), LOCTEXT("References", "References"));
			Category.SetDisplayMode(EDetailGroupDisplayMode::Category);
			const FVoxelAssetBuild& Build = Source->LastBuild;
			if (!Build.bSaved || !Build.Id.IsValid() || Build.SourceId != Source->Data.Id)
			{
				Category.AddWidgetRow().WholeRowContent()
					[SNew(STextBlock).Text(LOCTEXT("BuildRequired", "Build the current source to view its products."))];
				return;
			}
			if (Build.SourceHash != FVoxelAssetBaker::SourceFingerprint(*Source))
			{
				Category.AddWidgetRow().WholeRowContent()
					[SNew(STextBlock).Text(LOCTEXT("BuildOutOfDate", "Showing the last build. Build again to update these references."))];
			}
			TMap<FName, TArray<const FVoxelAssetProduct*>> Groups;
			for (const FVoxelAssetProduct& Product : Build.Products)
			{
				if (!Source->Data.Bones.IsEmpty() && Product.Kind == TEXT("PartMesh"))
				{
					continue;
				}
				Groups.FindOrAdd(Product.Kind).Add(&Product);
			}
			TArray<FName> Kinds;
			Groups.GetKeys(Kinds);
			Kinds.Sort(FNameLexicalLess());
			const FName SkeletonKind(TEXT("Skeleton"));
			const FName MeshKind(TEXT("SkeletalMesh"));
			if (Kinds.Contains(SkeletonKind) && Kinds.Remove(MeshKind) > 0)
			{
				Kinds.Insert(MeshKind, Kinds.IndexOfByKey(SkeletonKind) + 1);
			}
			for (const FName Kind : Kinds)
			{
				const TArray<const FVoxelAssetProduct*>& Products = Groups.FindChecked(Kind);
				const bool bArray = Products.Num() > 1 || Kind == TEXT("PartMesh") || Kind == TEXT("Material") || Kind == TEXT("Animation");
				const FText Type = (Kind == TEXT("CombinedStaticMesh") || Kind == TEXT("StaticMesh")) ? LOCTEXT("CombinedMesh", "Combined Mesh") :
					FText::FromString(FName::NameToDisplayString(Kind.ToString(), false));
				IDetailGroup* Array = bArray ? &Category.AddGroup(Kind, FText::Format(LOCTEXT("Array", "{0} [{1}]"), Type, FText::AsNumber(Products.Num()))) : nullptr;
				int32 Index = 0;
				for (const FVoxelAssetProduct* Product : Products)
				{
					const FSoftObjectPath Path = Product->Asset;
					FDetailWidgetRow& Row = Array ? Array->AddWidgetRow() : Category.AddWidgetRow();
					const FText Label = Array ? FText::Format(LOCTEXT("Index", "[{0}] {1}"), FText::AsNumber(Index++), FVoxelAssetReferences::GetProductName(Source->Data, *Product)) : Type;
					Row.NameContent()[SNew(STextBlock).Text(Label)];
					Row.ValueContent().MinDesiredWidth(200)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().FillWidth(1)
						[SNew(SButton).HAlign(HAlign_Left).Text(FText::FromString(Path.GetAssetName())).ToolTipText(FText::FromString(Path.ToString()))
							.OnClicked_Lambda([Path]()
							{
								if (UObject* Object = Path.TryLoad()) GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Object);
								return FReply::Handled();
							})]
						+ SHorizontalBox::Slot().AutoWidth()
						[SNew(SButton).Text(LOCTEXT("Browse", "Browse")).ToolTipText(LOCTEXT("BrowseHint", "Locate in Content Browser"))
							.OnClicked_Lambda([Path]()
							{
								if (UObject* Object = Path.TryLoad()) GEditor->SyncBrowserToObjects(TArray<UObject*>{Object});
								return FReply::Handled();
							})]
					];
				}
			}
		}

	private:
		TWeakObjectPtr<UVoxelAsset> Asset;
		TWeakObjectPtr<UStruct> OptionsClass;
	};
}

void FVoxelAssetReferences::Register(IDetailsView& Details, UStruct* OptionsClass, UVoxelAsset* Asset)
{
	Details.RegisterInstancedCustomPropertyLayout(OptionsClass, FOnGetDetailCustomizationInstance::CreateLambda([Source = TWeakObjectPtr<UVoxelAsset>(Asset), Options = TWeakObjectPtr<UStruct>(OptionsClass)]()
	{
		return MakeShared<FVoxelAssetDetailsCustomization>(Source.Get(), Options.Get());
	}));
}

#undef LOCTEXT_NAMESPACE
