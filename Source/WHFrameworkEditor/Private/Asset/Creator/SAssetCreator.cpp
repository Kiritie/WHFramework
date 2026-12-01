#include "Asset/Creator/SAssetCreator.h"
#include "Asset/Creator/SAssetReferences.h"

#include "Asset/Creator/AssetCreator.h"
#include "Asset/Creator/AssetCreationField.h"
#include "Engine/DataAsset.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "AssetRegistry/AssetData.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "PropertyCustomizationHelpers.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/AppStyle.h"

#define LOCTEXT_NAMESPACE "AssetCreator"

namespace AssetCreatorWindow
{
	const FName TabId(TEXT("AssetCreator"));
	const FName ReferencesTabId(TEXT("AssetReferences"));
	TWeakPtr<SAssetCreator> Panel;
	TWeakPtr<SAssetReferences> ReferencesPanel;
}

void FAssetCreator::RegisterWindow()
{
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(AssetCreatorWindow::ReferencesTabId,
		FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			TSharedRef<SAssetReferences> Content = SNew(SAssetReferences);
			AssetCreatorWindow::ReferencesPanel = Content;
			return SNew(SDockTab).TabRole(ETabRole::NomadTab)[Content];
		})).SetDisplayName(LOCTEXT("ReferencesTitle", "Asset References")).SetMenuType(ETabSpawnerMenuType::Hidden);
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(AssetCreatorWindow::TabId,
		FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			TSharedRef<SAssetCreator> Content = SNew(SAssetCreator);
			AssetCreatorWindow::Panel = Content;
			return SNew(SDockTab).TabRole(ETabRole::NomadTab)[Content];
		})).SetDisplayName(LOCTEXT("Title", "Asset Creator")).SetMenuType(ETabSpawnerMenuType::Hidden);
}

void FAssetCreator::UnregisterWindow()
{
	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(AssetCreatorWindow::ReferencesTabId);
	FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(AssetCreatorWindow::TabId);
	AssetCreatorWindow::Panel.Reset();
	AssetCreatorWindow::ReferencesPanel.Reset();
}

void FAssetCreator::OpenWindow(const FAssetCreationRequest* InRequest, bool bInRepublish)
{
	FGlobalTabmanager::Get()->TryInvokeTab(AssetCreatorWindow::TabId);
	if (InRequest)
	{
		if (TSharedPtr<SAssetCreator> Panel = AssetCreatorWindow::Panel.Pin())
		{
			Panel->SetRequest(*InRequest, bInRepublish);
		}
	}
}

void FAssetCreator::OpenReferencesWindow()
{
	FGlobalTabmanager::Get()->TryInvokeTab(AssetCreatorWindow::ReferencesTabId);
}

void FAssetCreator::RefreshReferencesWindow()
{
	if (TSharedPtr<SAssetReferences> Panel = AssetCreatorWindow::ReferencesPanel.Pin()) Panel->Reload();
}

void SAssetCreator::Construct(const FArguments& InArgs)
{
	ChildSlot
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot().Padding(12)
		[
			SAssignNew(Form, SVerticalBox)
		]
	];
	const TArray<FName> Names = FAssetCreationPlan::GetTemplates();
	if (!Names.IsEmpty()) Request.Template = Names.Contains(TEXT("Raw")) ? FName(TEXT("Raw")) : Names[0];
	Rebuild();
}

void SAssetCreator::SetRequest(const FAssetCreationRequest& InRequest, bool bInRepublish)
{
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
	SourceSettingsView.Reset();
	Form->AddSlot().AutoHeight().Padding(0, 0, 0, 12)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1)
		[SNew(STextBlock).Text(LOCTEXT("Title", "Asset Creator")).Font(FAppStyle::GetFontStyle("HeadingExtraSmall"))]
		+ SHorizontalBox::Slot().AutoWidth()
		[SNew(SButton).Text(LOCTEXT("OpenReferences", "Asset References"))
			.OnClicked_Lambda([]() { FGlobalTabmanager::Get()->TryInvokeTab(AssetCreatorWindow::ReferencesTabId); return FReply::Handled(); })]
	];
	if (bRepublish)
	{
		Form->AddSlot().AutoHeight().Padding(0, 0, 0, 8)
		[SNew(STextBlock).Text(FText::Format(LOCTEXT("Republishing", "Republishing  •  {0}"), FText::FromString(Request.PublicationId.ToString())))];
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
	if (!bRepublish)
	{
		Row(LOCTEXT("NewTemplate", "Save current fields as template"),
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1)
		[
			SNew(SEditableTextBox)
			.HintText(LOCTEXT("TemplateNameHint", "New template name"))
			.Text_Lambda([this]() { return FText::FromString(NewTemplateName); })
			.OnTextChanged_Lambda([this](const FText& Text) { NewTemplateName = Text.ToString(); })
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0, 0, 0)
		[
			SNew(SButton).Text(LOCTEXT("SaveTemplate", "Save template"))
			.OnClicked_Lambda([this]()
			{
				FString Error;
				const FString Name = NewTemplateName.TrimStartAndEnd();
				FAssetCreationRequest TemplateRequest = Request;
				for (const auto& Entry : FieldDrafts)
				{
					UObject* Draft = Entry.Value.Get();
					AssetCreation::FCreationField Field;
					if (Draft && Field.Find(*Draft, Entry.Key))
					{
						TemplateRequest.Fields.Add(Entry.Key, Field.Read(*Draft));
					}
				}
				if (Name.IsEmpty() || !FAssetCreationPlan::SaveTemplate(FName(*Name), TemplateRequest, Error))
				{
					Report = FText::FromString(Error.IsEmpty() ? TEXT("Enter a template name.") : Error);
					return FReply::Handled();
				}
				NewTemplateName.Reset();
				FAssetCreationRequest NewRequest;
				NewRequest.Template = FName(*Name);
				NewRequest.Fields = FAssetCreationPlan::FindTemplate(NewRequest.Template)->Defaults;
				NewRequest.SourceParameters = FAssetCreationPlan::FindTemplate(NewRequest.Template)->DefaultSourceParameters;
				SetRequest(NewRequest);
				Report = LOCTEXT("TemplateSaved", "Template saved in project configuration.");
				return FReply::Handled();
			})
		]);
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
		Row(LOCTEXT("Source", "Source asset"), SNew(SObjectPropertyEntryBox)
		.AllowedClass(Template->SourceClass ? Template->SourceClass : UObject::StaticClass())
		.ObjectPath_Lambda([this]() { return Request.Source.ToString(); })
		.OnObjectChanged_Lambda([this](const FAssetData& Entry)
		{
			Request.Source = Entry.IsValid() ? Entry.GetSoftObjectPath() : FSoftObjectPath();
			Request.Build.Invalidate();
			Request.SourceParameters = FAssetCreationPlan::FindTemplate(Request.Template)->DefaultSourceParameters;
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
			.OnClicked_Lambda([this]()
			{
				Request.Build.Invalidate();
				InvalidatePlan();
				Rebuild();
				return FReply::Handled();
			}));
	}
	if (Template->SourceDefaults && !Request.Source.IsNull()) AddSourceSettings(*Template);
	for (const auto& Slot : Template->ProductSlots) AddSlot(Slot.Key, Slot.Value);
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

