#include "Asset/Creator/SAssetCreator.h"

#include "Asset/Creator/AssetCreationField.h"
#include "Asset/Creator/SAssetReferences.h"

#include "Asset/Creator/AssetCreator.h"
#include "Common/Asset/AssetBuild.h"
#include "Engine/DataAsset.h"
#include "DesktopPlatformModule.h"
#include "IDesktopPlatform.h"
#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "AssetRegistry/AssetData.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "PropertyCustomizationHelpers.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/AppStyle.h"

#define LOCTEXT_NAMESPACE "AssetCreator"

namespace AssetCreatorWindow
{
	FString GetPresetDirectory()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::ProjectConfigDir() / TEXT("AssetCreator/Presets"));
	}

	enum class EPage : int32
	{
		Creator,
		References,
	};

	TWeakPtr<SWindow> Window;
	TWeakPtr<SWidgetSwitcher> Pages;
	TWeakPtr<SAssetCreator> Creator;
	TWeakPtr<SAssetReferences> References;

	void EnsureWindow()
	{
		if (Window.IsValid()) return;

		const TSharedRef<SAssetCreator> Form = SNew(SAssetCreator);
		const TSharedRef<SWidgetSwitcher> Content = SNew(SWidgetSwitcher);
		Content->AddSlot()[Form];
		const TSharedRef<SWindow> NewWindow = SNew(SWindow)
			.Title(LOCTEXT("Title", "Asset Creator"))
			.ClientSize(FVector2D(1000.0, 720.0))
			.IsTopmostWindow(false)
			[Content];
		Window = NewWindow;
		Pages = Content;
		Creator = Form;
		FSlateApplication::Get().AddWindow(NewWindow);
	}
}

void FAssetCreator::CloseWindows()
{
	if (!FSlateApplication::IsInitialized()) return;
	if (const TSharedPtr<SWindow> Window = AssetCreatorWindow::Window.Pin())
	{
		if (const TSharedPtr<SAssetCreator> Creator = AssetCreatorWindow::Creator.Pin())
		{
			Creator->CloseIconGenerator();
		}
		Window->RequestDestroyWindow();
	}
	AssetCreatorWindow::Window.Reset();
	AssetCreatorWindow::Pages.Reset();
	AssetCreatorWindow::Creator.Reset();
	AssetCreatorWindow::References.Reset();
}

void FAssetCreator::OpenWindow(const FAssetCreationRequest* InRequest, bool bInRepublish)
{
	using namespace AssetCreatorWindow;
	EnsureWindow();
	if (InRequest) Creator.Pin()->SetRequest(*InRequest, bInRepublish);
	Pages.Pin()->SetActiveWidgetIndex(static_cast<int32>(EPage::Creator));
	Window.Pin()->BringToFront();
}

void FAssetCreator::ShowReferences()
{
	using namespace AssetCreatorWindow;
	EnsureWindow();
	const TSharedPtr<SWidgetSwitcher> Content = Pages.Pin();
	if (const TSharedPtr<SAssetReferences> Panel = References.Pin())
	{
		Panel->Reload();
	}
	else
	{
		const TSharedRef<SAssetReferences> NewPanel = SNew(SAssetReferences);
		References = NewPanel;
		Content->AddSlot()[NewPanel];
	}
	Content->SetActiveWidgetIndex(static_cast<int32>(EPage::References));
}

void FAssetCreator::RefreshReferences()
{
	using namespace AssetCreatorWindow;
	const TSharedPtr<SWidgetSwitcher> Content = Pages.Pin();
	if (!Content || Content->GetActiveWidgetIndex() != static_cast<int32>(EPage::References)) return;
	if (const TSharedPtr<SAssetReferences> Panel = References.Pin()) Panel->Reload();
}


void SAssetCreator::Construct(const FArguments& InArgs)
{
	ChildSlot
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot().Padding(12)
		[
			SAssignNew(Form, SVerticalBox)
			.IsEnabled_Lambda([this] { return !IconGeneratorWindow.IsValid(); })
		]
	];
	const TArray<FName> Names = FAssetCreationPlan::GetTemplates();
	if (!Names.IsEmpty()) Request.Template = Names.Contains(TEXT("Raw")) ? FName(TEXT("Raw")) : Names[0];
	Rebuild();
}

void SAssetCreator::SetRequest(const FAssetCreationRequest& InRequest, bool bInRepublish)
{
	CloseIconGenerator();
	Request = InRequest;
	bRepublish = bInRepublish;
	Request.RequestId.Invalidate();
	if (!bRepublish)
	{
		Request.Target.Reset();
		Request.PublicationId.Invalidate();
	}
	InvalidatePlan();
	Rebuild();
}

void SAssetCreator::InvalidatePlan()
{
	Plan.Reset();
	Report = FText::GetEmpty();
	if (Results) Results->ClearChildren();
}

void SAssetCreator::Rebuild()
{
	Form->ClearChildren();
	FieldOwners.Reset();
	FieldDrafts.Reset();
	SourceSettingsViews.Reset();
	const FAssetCreationTemplate* PresetTemplate = FAssetCreationPlan::FindTemplate(Request.Template);
	Form->AddSlot().AutoHeight().Padding(0, 0, 0, 12)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1)
		[SNew(STextBlock).Text(LOCTEXT("Title", "Asset Creator")).Font(FAppStyle::GetFontStyle("HeadingExtraSmall"))]
		+ SHorizontalBox::Slot().AutoWidth()
		[SNew(SButton).Text(LOCTEXT("OpenReferences", "Asset References"))
			.OnClicked_Lambda([]() { FAssetCreator::ShowReferences(); return FReply::Handled(); })]
		+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0)
		[SNew(SButton).Text(LOCTEXT("ImportPreset", "Import Preset")).OnClicked(this, &SAssetCreator::ImportPreset)]
		+ SHorizontalBox::Slot().AutoWidth()
		[SNew(SButton).Text(LOCTEXT("ExportPreset", "Export Preset")).OnClicked(this, &SAssetCreator::ExportPreset, false)]
		+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0, 0, 0)
		[
			SNew(SButton).Text(LOCTEXT("ExportCrossSourcePreset", "Export Cross-Source Preset"))
			.Visibility(PresetTemplate && PresetTemplate->ExportCrossSourcePreset ? EVisibility::Visible : EVisibility::Collapsed)
			.OnClicked(this, &SAssetCreator::ExportPreset, true)
		]
	];
	if (bRepublish)
	{
		Form->AddSlot().AutoHeight().Padding(0, 0, 0, 8)
		[SNew(STextBlock).Text(Request.PublicationId.IsValid()
			? FText::Format(LOCTEXT("Republishing", "Republishing  •  {0}"), FText::FromString(Request.PublicationId.ToString()))
			: LOCTEXT("UpdatePublication", "Update publication"))];
	}
	auto Row = [this](FText Label, TSharedRef<SWidget> Widget)
	{
		Form->AddSlot().AutoHeight().Padding(0, 2)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(0.35f).VAlign(VAlign_Center)
			[SNew(STextBlock).Text(Label)]
			+ SHorizontalBox::Slot().FillWidth(0.65f)
			[Widget]
		];
	};
	if (bRepublish)
	{
		Row(LOCTEXT("Template", "Template"), SNew(STextBlock).Text(FText::FromName(Request.Template)));
	}
	else
	{
		Row(LOCTEXT("Template", "Template"), SNew(SComboButton)
		.ButtonContent()[SNew(STextBlock).Text(FText::FromName(Request.Template))]
		.OnGetMenuContent_Lambda([this]()
		{
			FMenuBuilder Menu(true, nullptr);
			for (FName Name : FAssetCreationPlan::GetTemplates())
			{
				Menu.AddMenuEntry(FText::FromName(Name), FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this, Name]()
				{
					FAssetCreationRequest NewRequest;
					NewRequest.Template = Name;
					if (const FAssetCreationTemplate* Selected = FAssetCreationPlan::FindTemplate(Name))
					{
						NewRequest.Fields = Selected->Defaults;
						NewRequest.SourceParameters = Selected->DefaultSourceParameters;
					}
					SetRequest(NewRequest);
				})));
			}
			return Menu.MakeWidget();
		}));
	}
	const FAssetCreationTemplate* Template = FAssetCreationPlan::FindTemplate(Request.Template);
	if (!Template) return;
	if (bRepublish)
	{
		Row(LOCTEXT("Existing", "Update target"), SNew(STextBlock).Text(FText::FromString(Request.Target.ToString())));
	}
	if (bRepublish)
	{
		Row(LOCTEXT("Name", "Asset name"), SNew(SEditableTextBox).IsEnabled(false).Text(FText::FromString(Request.Name)));
		Row(LOCTEXT("Relative", "Relative Path"), SNew(SEditableTextBox).IsEnabled(false).Text(FText::FromString(Request.RelativePath)));
	}
	else
	{
		Row(LOCTEXT("Name", "Asset name"), SNew(SEditableTextBox)
			.Text(FText::FromString(Request.Name))
			.OnTextChanged_Lambda([this](const FText& Text) { Request.Name = Text.ToString(); InvalidatePlan(); }));
		Row(LOCTEXT("Relative", "Relative Path"), SNew(SEditableTextBox)
			.Text(FText::FromString(Request.RelativePath))
			.HintText(FText::FromString(Template->Root))
			.OnTextChanged_Lambda([this](const FText& Text) { Request.RelativePath = Text.ToString(); InvalidatePlan(); }));
	}
	if (bRepublish)
	{
		Row(LOCTEXT("Source", "Source asset"), SNew(STextBlock).Text(FText::FromString(Request.Source.ToString())));
	}
	else
	{
		UClass* PrimaryClass = Template->SourceClass;
		UClass* AlternateClass = Template->AlternateSourceClass;
		const auto IsUnsupportedSource = [PrimaryClass, AlternateClass](const FAssetData& Entry)
		{
			return PrimaryClass && !Entry.IsInstanceOf(PrimaryClass) && (!AlternateClass || !Entry.IsInstanceOf(AlternateClass));
		};
		Row(LOCTEXT("Source", "Source asset"), SNew(SObjectPropertyEntryBox)
		.AllowedClass(PrimaryClass && !AlternateClass ? PrimaryClass : UObject::StaticClass())
		.OnShouldFilterAsset_Lambda(IsUnsupportedSource)
		.ObjectPath_Lambda([this]() { return Request.Source.ToString(); })
		.OnObjectChanged_Lambda([this, IsUnsupportedSource](const FAssetData& Entry)
		{
			if (Entry.IsValid() && IsUnsupportedSource(Entry))
			{
				return;
			}
			Request.Source = Entry.IsValid() ? Entry.GetSoftObjectPath() : FSoftObjectPath();
			Request.Build.Invalidate();
			Request.SourceParameters = FAssetCreationPlan::FindTemplate(Request.Template)->DefaultSourceParameters;
			FAssetCreationRequest Stored;
			if (FAssetCreationPlan::ReadSourceRequest(Request.Source, Request.Template, Stored))
			{
				Request.SourceParameters = Stored.SourceParameters;
				Request.Name = Stored.Name;
				Request.RelativePath = Stored.RelativePath;
			}
			for (auto It = Request.Slots.CreateIterator(); It; ++It)
			{
				if (It.Value().Source.IsNull()) It.RemoveCurrent();
			}
			InvalidatePlan();
			Rebuild();
		}));
	}
	if (!Request.Source.IsNull() && Template->bUsesBuild)
	{
		Row(LOCTEXT("SourceBuild", "Build"), SNew(SButton)
			.Text(Request.Build.IsValid() ? FText::Format(LOCTEXT("SelectedBuild", "{0}  •  Select latest"), FText::FromString(Request.Build.ToString())) : LOCTEXT("LatestBuild", "Latest saved build"))
			.OnClicked_Lambda([this, Template]()
			{
				Request.Build.Invalidate();
				if (UObject* Source = Request.Source.TryLoad())
				{
					for (auto& Pair : Request.Slots)
					{
						FAssetCreationSlot& Slot = Pair.Value;
						if (!Slot.Source.IsNull() && Slot.Source != Request.Source) continue;
						Slot.Build.Invalidate();
						Slot.SourceHash.Reset();
						const TArray<FName>* Kinds = Template->ProductSlots.Find(Pair.Key);
						if (!Kinds || Slot.Product.IsNull()) continue;
						const TArray<FVoxelAssetProduct> Products = FAssetCreationPlan::GetSlotProducts(*Source, *Kinds);
						if (Products.Num() == 1) Slot.Product = Products[0].Asset;
					}
				}
				InvalidatePlan();
				Rebuild();
				return FReply::Handled();
			}));
	}
	if (!Template->SourceSettingsTypes.IsEmpty() && !Request.Source.IsNull()) AddSourceSettings(*Template);
	for (const auto& Slot : Template->ProductSlots)
	{
		if (!IsAssetField(Slot.Key) || !Template->Fields.Contains(Slot.Key)) AddSlot(Slot.Key, Slot.Value);
	}
	AddDefinitionFields(*Template);
	Form->AddSlot().AutoHeight().Padding(0, 8)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(LOCTEXT("Preview", "Preview")).OnClicked(this, &SAssetCreator::Preview)]
		+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0)[SNew(SButton).Text(LOCTEXT("Apply", "Apply"))
			.IsEnabled_Lambda([this]() { return Plan.IsSet(); }).OnClicked(this, &SAssetCreator::Execute)]
	];
	Form->AddSlot().AutoHeight()[SAssignNew(Results, SVerticalBox)];
	Form->AddSlot().AutoHeight()[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]() { return Report; })];
}

FReply SAssetCreator::ExportPreset(bool bCrossSource)
{
	const FAssetCreationTemplate* Template = FAssetCreationPlan::FindTemplate(Request.Template);
	if (!Template)
	{
		Report = LOCTEXT("PresetSelectTemplate", "Select a publication template before exporting a preset.");
		return FReply::Handled();
	}
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	TArray<FString> Files;
	const FString PresetDirectory = AssetCreatorWindow::GetPresetDirectory();
	if (!IFileManager::Get().MakeDirectory(*PresetDirectory, true))
	{
		Report = FText::Format(LOCTEXT("PresetDirectoryFailed", "Could not create the preset directory: {0}"), FText::FromString(PresetDirectory));
		return FReply::Handled();
	}
	if (!Desktop || !Desktop->SaveFileDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		LOCTEXT("ExportPresetTitle", "Export publication preset").ToString(), PresetDirectory,
		bCrossSource ? TEXT("CrossSourcePreset.json") : TEXT("PublicationPreset.json"),
		TEXT("Publication preset (*.json)|*.json"), 0, Files) || Files.IsEmpty()) return FReply::Handled();
	FAssetCreationRequest PresetRequest = Request;
	for (const auto& Entry : FieldDrafts)
	{
		if (!Request.Fields.Contains(Entry.Key) && (bRepublish || Template->ProductSlots.Contains(Entry.Key)))
		{
			continue;
		}
		UObject* Draft = Entry.Value.Get();
		AssetCreation::FCreationField Field;
		if (Draft && Field.Find(*Draft, Entry.Key))
		{
			PresetRequest.Fields.Add(Entry.Key, Field.Read(*Draft));
		}
	}
	FString Error;
	if (!FAssetCreationPlan::ExportPreset(PresetRequest, Files[0], Error, bCrossSource))
		Report = FText::FromString(Error);
	else Report = LOCTEXT("PresetSaved", "Publication preset exported.");
	return FReply::Handled();
}

FReply SAssetCreator::ImportPreset()
{
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	TArray<FString> Files;
	const FString PresetDirectory = AssetCreatorWindow::GetPresetDirectory();
	if (!IFileManager::Get().MakeDirectory(*PresetDirectory, true))
	{
		Report = FText::Format(LOCTEXT("PresetDirectoryFailed", "Could not create the preset directory: {0}"), FText::FromString(PresetDirectory));
		return FReply::Handled();
	}
	if (!Desktop || !Desktop->OpenFileDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		LOCTEXT("ImportPresetTitle", "Import publication preset").ToString(), PresetDirectory, FString(),
		TEXT("Publication preset (*.json)|*.json"), 0, Files) || Files.IsEmpty()) return FReply::Handled();
	FString Error;
	if (!FAssetCreationPlan::ImportPreset(Request, Files[0], Error))
	{
		Report = FText::FromString(Error);
		return FReply::Handled();
	}
	InvalidatePlan();
	Rebuild();
	Report = LOCTEXT("PresetLoaded", "Preset imported. Preview the publication before applying it.");
	return FReply::Handled();
}

FReply SAssetCreator::Preview()
{
	if (!Request.RequestId.IsValid()) Request.RequestId = FGuid::NewGuid();
	FAssetCreationPlan Candidate;
	FString Error;
	Plan.Reset();
	if (FAssetCreationPlan::Preview(Request, Candidate, Error))
	{
		ShowPreview(Candidate);
		Report = FText::GetEmpty();
		Plan = MoveTemp(Candidate);
	}
	else
	{
		ShowPreview(Candidate);
		Report = FText::FromString(Error);
		if (Request.Target.IsNull() && Error.StartsWith(TEXT("Create target name conflicts with an existing asset:")))
		{
			FMessageDialog::Open(EAppMsgType::Ok, Report);
		}
	}
	return FReply::Handled();
}

FReply SAssetCreator::Execute()
{
	if (Plan)
	{
		Request.PublicationId = Plan->Request.PublicationId;
		FString Result;
		if (Plan->Execute(Result))
		{
			if (bRepublish) Request.Target = FSoftObjectPath(Plan->Package + TEXT(".") + FPackageName::GetLongPackageAssetName(Plan->Package));
			Request.Build = Plan->Request.Build;
			Request.PublicationId = Plan->Request.PublicationId;
			Request.Slots = Plan->Request.Slots;
			Request.RequestId.Invalidate();
			if (!bRepublish)
			{
				Request.PublicationId.Invalidate();
			}
		}
		Plan.Reset();
		Report = FText::FromString(Result);
		Rebuild();
	}
	return FReply::Handled();
}

#undef LOCTEXT_NAMESPACE

