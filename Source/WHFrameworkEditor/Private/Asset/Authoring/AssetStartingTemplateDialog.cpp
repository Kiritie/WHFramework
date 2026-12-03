#include "Asset/Authoring/AssetStartingTemplateDialog.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Editor.h"
#include "Modules/ModuleManager.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetStartingTemplateDialog"

void FAssetStartingTemplateDialog::GetSourceTypes(UClass* Base, TArray<FAssetStartingTemplateType>& Out)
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
	Out.StableSort([Base](const FAssetStartingTemplateType& A, const FAssetStartingTemplateType& B)
	{
		if (A.AssetClass == Base || B.AssetClass == Base) return A.AssetClass == Base && B.AssetClass != Base;
		return A.Label.CompareTo(B.Label) < 0;
	});
}

bool FAssetStartingTemplateDialog::Pick(const FText& Title, const TArray<FAssetStartingTemplateType>& Types,
	TFunctionRef<void(const FAssetStartingTemplateType&, TArray<FAssetStartingTemplate>&, FName&)> GetTemplates,
	FAssetStartingTemplateType& OutType, FAssetStartingTemplate& OutTemplate)
{
	if (!GEditor || Types.IsEmpty()) return false;
	using FType = TSharedPtr<FAssetStartingTemplateType>;
	using FTemplate = TSharedPtr<FAssetStartingTemplate>;
	TArray<FType> TypeItems;
	TArray<TStrongObjectPtr<UClass>> Classes;
	for (const FAssetStartingTemplateType& Type : Types)
	{
		Classes.Emplace(Type.AssetClass);
		TypeItems.Add(MakeShared<FAssetStartingTemplateType>(Type));
	}
	FType SelectedType = TypeItems[0];
	TArray<FTemplate> TemplateItems;
	FTemplate SelectedTemplate;
	TSharedPtr<SComboBox<FTemplate>> TemplateBox;
	auto UpdateTemplates = [&]()
	{
		TArray<FAssetStartingTemplate> Templates;
		FName DefaultKey;
		GetTemplates(*SelectedType, Templates, DefaultKey);
		TemplateItems.Reset();
		SelectedTemplate = MakeShared<FAssetStartingTemplate>();
		SelectedTemplate->Label = LOCTEXT("Empty", "Empty");
		TemplateItems.Add(SelectedTemplate);
		for (const FAssetStartingTemplate& Template : Templates)
		{
			const FTemplate Item = MakeShared<FAssetStartingTemplate>(Template);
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
	Window->SetContent(SNew(SBox).WidthOverride(480).Padding(16)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("Type", "Asset Type"))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 4, 0, 12)
		[
			SNew(SComboBox<FType>).OptionsSource(&TypeItems).InitiallySelectedItem(SelectedType)
			.OnGenerateWidget_Lambda([](FType Item) { return SNew(STextBlock).Text(Item->Label); })
			.OnSelectionChanged_Lambda([&](FType Item, ESelectInfo::Type) { if (Item) { SelectedType = Item; UpdateTemplates(); } })
			[SNew(STextBlock).Text_Lambda([&] { return SelectedType->Label; })]
		]
		+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("Template", "Starting Template"))]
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
