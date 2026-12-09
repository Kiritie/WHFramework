#include "Common/Asset/AssetTemplateDialog.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Editor.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetTemplateDialog"

void FAssetTemplateDialog::GetSavedTemplates(UClass* TemplateClass, TArray<FAssetTemplate>& Out,
	TFunctionRef<bool(const UObject&, FText&, FText&)> ReadTemplate)
{
	TArray<FAssetData> Assets;
	FAssetRegistryModule::GetRegistry().GetAssetsByClass(TemplateClass->GetClassPathName(), Assets, true);
	Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.PackageName.LexicalLess(B.PackageName); });
	for (const FAssetData& Asset : Assets)
	{
		const UObject* Object = Asset.GetAsset();
		FText Label;
		FText Description;
		if (Object && !Object->GetOutermost()->IsDirty() && ReadTemplate(*Object, Label, Description))
		{
			if (Label.IsEmpty())
			{
				Label = FText::FromName(Asset.AssetName);
			}
			const FSoftObjectPath Path = Asset.GetSoftObjectPath();
			Out.Add({FName(*Path.ToString()), MoveTemp(Label), MoveTemp(Description), Path});
		}
	}
	Out.StableSort([](const FAssetTemplate& A, const FAssetTemplate& B) { return A.Label.CompareTo(B.Label) < 0; });
}

FString FAssetTemplateDialog::GetTemplateFolder(const UObject& Source, const TCHAR* Category)
{
	const FString Mount = FPackageName::GetPackageMountPoint(Source.GetOutermost()->GetName()).ToString();
	return FString(TEXT("/")) + Mount / TEXT("DataAssets/Template") / Category;
}

void FAssetTemplateDialog::GetSourceTypes(UClass* Base, TArray<FAssetTemplateType>& Out)
{
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry").Get();
	TSet<FTopLevelAssetPath> Paths;
	Registry.GetDerivedClassNames({Base->GetClassPathName()}, {}, Paths);
	Paths.Add(Base->GetClassPathName());
	for (const FTopLevelAssetPath& Path : Paths)
	{
		UClass* Class = Cast<UClass>(FSoftObjectPath(Path).TryLoad());
		if (Class && Class->IsChildOf(Base) && !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists | CLASS_HideDropDown))
		{
			Out.Add({Class, NAME_None, Class->GetDisplayNameText()});
		}
	}
	Out.StableSort([Base](const FAssetTemplateType& A, const FAssetTemplateType& B)
	{
		if (A.AssetClass == Base || B.AssetClass == Base) return A.AssetClass == Base && B.AssetClass != Base;
		return A.Label.CompareTo(B.Label) < 0;
	});
}

bool FAssetTemplateDialog::Pick(const FText& Title, const TArray<FAssetTemplateType>& Types,
	TFunctionRef<void(const FAssetTemplateType&, TArray<FAssetTemplate>&, FName&)> GetTemplates,
	FAssetTemplateType& OutType, FAssetTemplate& OutTemplate)
{
	if (!GEditor || Types.IsEmpty()) return false;
	using FType = TSharedPtr<FAssetTemplateType>;
	using FTemplate = TSharedPtr<FAssetTemplate>;
	TArray<FType> TypeItems;
	TArray<TStrongObjectPtr<UClass>> Classes;
	for (const FAssetTemplateType& Type : Types)
	{
		Classes.Emplace(Type.AssetClass);
		TypeItems.Add(MakeShared<FAssetTemplateType>(Type));
	}
	FType SelectedType = TypeItems[0];
	TArray<FTemplate> TemplateItems;
	FTemplate SelectedTemplate;
	TSharedPtr<SComboBox<FTemplate>> TemplateBox;
	auto UpdateTemplates = [&]()
	{
		TArray<FAssetTemplate> Templates;
		FName DefaultKey;
		GetTemplates(*SelectedType, Templates, DefaultKey);
		TemplateItems.Reset();
		SelectedTemplate = MakeShared<FAssetTemplate>();
		SelectedTemplate->Label = LOCTEXT("Empty", "Empty");
		TemplateItems.Add(SelectedTemplate);
		for (const FAssetTemplate& Template : Templates)
		{
			const FTemplate Item = MakeShared<FAssetTemplate>(Template);
			TemplateItems.Add(Item);
			if (Template.Key == DefaultKey) SelectedTemplate = Item;
		}
		if (TemplateBox)
		{
			TemplateBox->RefreshOptions();
			TemplateBox->SetSelectedItem(SelectedTemplate);
		}
	};
	UpdateTemplates();
	bool bAccepted = false;
	const TSharedRef<SWindow> Window = SNew(SWindow).Title(Title).SizingRule(ESizingRule::Autosized)
		.SupportsMinimize(false).SupportsMaximize(false);
	const EVisibility TypeVisibility = TypeItems.Num() > 1 ? EVisibility::Visible : EVisibility::Collapsed;
	Window->SetContent(SNew(SBox).WidthOverride(480).Padding(16)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Visibility(TypeVisibility).Text(LOCTEXT("Type", "Asset Type"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 12)
		[
			SNew(SComboBox<FType>).Visibility(TypeVisibility).OptionsSource(&TypeItems).InitiallySelectedItem(SelectedType)
			.OnGenerateWidget_Lambda([](FType Item) { return SNew(STextBlock).Text(Item->Label); })
			.OnSelectionChanged_Lambda([&](FType Item, ESelectInfo::Type) { if (Item) { SelectedType = Item; UpdateTemplates(); } })
			[SNew(STextBlock).Text_Lambda([&] { return SelectedType->Label; })]
		]
		+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("Template", "Template"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)
		[
			SAssignNew(TemplateBox, SComboBox<FTemplate>).OptionsSource(&TemplateItems).InitiallySelectedItem(SelectedTemplate)
			.OnGenerateWidget_Lambda([](FTemplate Item) { return SNew(STextBlock).Text(Item->Label); })
			.OnSelectionChanged_Lambda([&](FTemplate Item, ESelectInfo::Type) { if (Item) SelectedTemplate = Item; })
			[SNew(STextBlock).Text_Lambda([&] { return SelectedTemplate->Label; })]
		]
		+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).AutoWrapText(true).Text_Lambda([&] { return SelectedTemplate->Description; })]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4)[SNew(STextBlock).AutoWrapText(true)
			.Text_Lambda([&] { return FText::FromString(SelectedTemplate->Source.ToString()); })]
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(0, 12, 0, 0)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[SNew(SButton).Text(LOCTEXT("Create", "Create"))
				.OnClicked_Lambda([&] { bAccepted = true; Window->RequestDestroyWindow(); return FReply::Handled(); })]
			+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(LOCTEXT("Cancel", "Cancel"))
				.OnClicked_Lambda([&] { Window->RequestDestroyWindow(); return FReply::Handled(); })]
		]
	]);
	GEditor->EditorAddModalWindow(Window);
	if (bAccepted)
	{
		OutType = *SelectedType;
		OutTemplate = *SelectedTemplate;
	}
	Window->SetContent(SNullWidget::NullWidget);
	return bAccepted;
}

#undef LOCTEXT_NAMESPACE
