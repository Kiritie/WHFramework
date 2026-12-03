#include "Asset/Creator/SAssetReferences.h"

#include "Asset/Authoring/SAssetAuthoringDetailsPanel.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "Asset/Creator/AssetCreator.h"
#include "Asset/Creator/AssetPublicationRecord.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Dom/JsonObject.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "Engine/Texture.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "DetailsViewArgs.h"
#include "IDetailsView.h"
#include "IDetailCustomization.h"
#include "IDetailGroup.h"
#include "IDetailPropertyRow.h"
#include "Materials/MaterialInterface.h"
#include "Misc/MessageDialog.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "Serialization/JsonSerializer.h"
#include "Styling/AppStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "AssetReferences"

namespace
{
	FString GetPublicationDisplayName(const FJsonObject& Entry)
	{
		const FString Name = Entry.GetStringField(TEXT("name"));
		return Name.IsEmpty() ? FSoftObjectPath(Entry.GetStringField(TEXT("target"))).GetAssetName() : Name;
	}

	TArray<TSoftObjectPtr<UObject>> GetPublishedOutputs(const UAssetPublicationRecord& Record)
	{
		TArray<TSoftObjectPtr<UObject>> Outputs;
		if (Record.bOwnershipKnown)
		{
			for (const TSoftObjectPtr<UObject>& Output : Record.Outputs)
			{
				if (Record.OwnedOutputs.Contains(Output) &&
					FAssetCreationPlan::CanOwnPublicationOutput(Output.ToSoftObjectPath(), Record.Request.Source))
				{
					Outputs.Add(Output);
				}
			}
		}
		return Outputs;
	}

	class FPublicationDetails final : public IDetailCustomization
	{
	public:
		virtual void CustomizeDetails(IDetailLayoutBuilder& Builder) override
		{
			TArray<TWeakObjectPtr<UObject>> Objects;
			Builder.GetObjectsBeingCustomized(Objects);
			const UAssetPublicationRecord* Record = Objects.Num() == 1 ? Cast<UAssetPublicationRecord>(Objects[0].Get()) : nullptr;
			if (!Record) return;
			TArray<FName> DefaultCategories;
			Builder.GetCategoryNames(DefaultCategories);
			for (FName Category : DefaultCategories) Builder.HideCategory(Category);

			const TSharedRef<IPropertyHandle> Request = Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UAssetPublicationRecord, Request));
			auto& Summary = Builder.EditCategory(TEXT("PublicationSummary"), LOCTEXT("SummaryCategory", "Publication"), ECategoryPriority::Important);
			Summary.AddProperty(Request->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAssetCreationRequest, Name)));
			Summary.AddProperty(Request->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAssetCreationRequest, PublicationId)));
			Summary.AddProperty(Request->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAssetCreationRequest, Template)))
				.DisplayName(LOCTEXT("CategoryField", "Category"));
			if (Record->Request.Build.IsValid())
			{
				auto& Build = Builder.EditCategory(TEXT("PublicationBuild"), LOCTEXT("BuildCategory", "Build"), ECategoryPriority::Important);
				Build.AddProperty(Request->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAssetCreationRequest, Build)));
			}

			auto& References = Builder.EditCategory(TEXT("PublicationReferences"), LOCTEXT("ReferencesCategory", "References"), ECategoryPriority::Important);
			AddReference(References.AddCustomRow(LOCTEXT("Target", "Published Asset")),
				Record->Request.Target, LOCTEXT("Target", "Published Asset"));
			AddOutputs(References, TEXT("PublishedOutputs"), LOCTEXT("PublishedOutputs", "Published Outputs"), GetPublishedOutputs(*Record));
		}

	private:
		static FText GetOutputType(const FAssetData& Asset)
		{
			if (!Asset.IsValid())
			{
				return LOCTEXT("GenericOutput", "Asset");
			}
			if (const UClass* Class = Asset.GetClass())
			{
				if (Class->IsChildOf(UMaterialInterface::StaticClass()))
				{
					return LOCTEXT("MaterialOutput", "Material");
				}
				if (Class->IsChildOf(UTexture::StaticClass()))
				{
					return LOCTEXT("TextureOutput", "Texture");
				}
				return Class->GetDisplayNameText();
			}
			return FText::FromString(FName::NameToDisplayString(Asset.AssetClassPath.GetAssetName().ToString(), false));
		}

		static void AddReference(FDetailWidgetRow& Row, const FSoftObjectPath& Path, FText Name = FText::GetEmpty())
		{
			IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
			const FSoftObjectPath Resolved = Registry.GetRedirectedObjectPath(Path);
			const FAssetData Asset = Registry.GetAssetByObjectPath(Resolved);
			const bool bAvailable = Asset.IsValid();
			if (Name.IsEmpty()) Name = GetOutputType(Asset);
			if (!bAvailable) Name = FText::Format(LOCTEXT("MissingReference", "{0} (Missing)"), Name);
			Row.FilterString(FText::FromString(Name.ToString() + TEXT(" ") + Resolved.ToString()))
				.NameContent()[SNew(STextBlock).Text(Name).Font(IDetailLayoutBuilder::GetDetailFont())]
				.ValueContent().HAlign(HAlign_Fill).MaxDesiredWidth(TOptional<float>())
				[SAssetAuthoringDetailsPanel::MakeAssetReferenceValue(Resolved, bAvailable)];
		}

		static void AddOutputs(IDetailCategoryBuilder& References, FName GroupName, FText Label,
			const TArray<TSoftObjectPtr<UObject>>& Outputs)
		{
			if (Outputs.IsEmpty()) return;
			IDetailGroup& Group = References.AddGroup(GroupName,
				FText::Format(LOCTEXT("OutputCount", "{0} [{1}]"), Label, FText::AsNumber(Outputs.Num())));
			for (const TSoftObjectPtr<UObject>& Output : Outputs)
			{
				AddReference(Group.AddWidgetRow(), Output.ToSoftObjectPath());
			}
		}
	};
}

TSharedRef<SWidget> SAssetReferences::CreateDockingLayout(const TSharedRef<SWidget>& Outliner, const TSharedRef<SWidget>& DetailPanel)
{
	const FName OutlinerTab(TEXT("PublicationOutliner"));
	const FName DetailsTab(TEXT("PublicationDetails"));
	DockOwner = SNew(SDockTab);
	DockManager = FGlobalTabmanager::Get()->NewTabManager(DockOwner.ToSharedRef());
	DockManager->SetCanDoDragOperation(false);
	const auto RegisterTab = [this](FName TabId, FText Label, TSharedRef<SWidget> Content)
	{
		DockManager->RegisterTabSpawner(TabId, FOnSpawnTab::CreateLambda([Label, Content](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).TabRole(ETabRole::PanelTab).Label(Label)
				.OnCanCloseTab(SDockTab::FCanCloseTab::CreateLambda([]() { return false; }))
				[Content];
		})).SetDisplayName(Label).SetMenuType(ETabSpawnerMenuType::Hidden);
	};
	RegisterTab(OutlinerTab, LOCTEXT("OutlinerTab", "Outliner"), Outliner);
	RegisterTab(DetailsTab, LOCTEXT("DetailsTab", "Details"), DetailPanel);
	const TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout(TEXT("AssetReferences_Layout"))
		->AddArea(FTabManager::NewPrimaryArea()->SetOrientation(Orient_Horizontal)
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.43f)->SetHideTabWell(true)->AddTab(OutlinerTab, ETabState::OpenedTab))
			->Split(FTabManager::NewStack()->SetSizeCoefficient(0.57f)->SetHideTabWell(true)->AddTab(DetailsTab, ETabState::OpenedTab)));
	return DockManager->RestoreFrom(Layout, nullptr).ToSharedRef();
}

void SAssetReferences::Construct(const FArguments& InArgs)
{
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	DetailsArgs.bAllowSearch = true;
	RecordDetails = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(DetailsArgs);
	RecordDetails->RegisterInstancedCustomPropertyLayout(UAssetPublicationRecord::StaticClass(),
		FOnGetDetailCustomizationInstance::CreateLambda([]() { return MakeShared<FPublicationDetails>(); }));
	const TSharedRef<SWidget> Outliner =
	SNew(SVerticalBox)
	+ SVerticalBox::Slot().AutoHeight().Padding(8)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)
		[SNew(SSearchBox).HintText(LOCTEXT("Search", "Search publications"))
			.OnTextChanged_Lambda([this](const FText& Text) { SearchText = Text.ToString(); Reload(false); })]
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SBox).WidthOverride(86.f)
			[
				SNew(SComboButton)
				.ButtonContent()[SNew(STextBlock).OverflowPolicy(ETextOverflowPolicy::Ellipsis).Text_Lambda([this]()
				{
					return TemplateFilter.IsNone() ? LOCTEXT("DefaultFilter", "All") : FText::FromName(TemplateFilter);
				})]
				.OnGetMenuContent_Lambda([this]()
				{
					FMenuBuilder Menu(true, nullptr);
					const auto AddCategory = [this, &Menu](FName Name, FText Label)
					{
						Menu.AddMenuEntry(Label, FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this, Name]()
						{
							TemplateFilter = Name;
							Reload(false);
						})));
					};
					AddCategory(NAME_None, LOCTEXT("DefaultFilter", "All"));
					for (FName Name : AvailableTemplates) AddCategory(Name, FText::FromName(Name));
					return Menu.MakeWidget();
				})
			]
		]
	]
	+ SVerticalBox::Slot().FillHeight(1)
	[SAssignNew(List, SListView<TSharedPtr<FJsonObject>>)
		.ListItemsSource(&Entries)
		.OnGenerateRow_Lambda([](TSharedPtr<FJsonObject> Entry, const TSharedRef<STableViewBase>& Owner)
		{
			const FString Template = Entry->GetStringField(TEXT("template"));
			const FString Target = Entry->GetStringField(TEXT("target"));
			const FString Label = GetPublicationDisplayName(*Entry);
			return SNew(STableRow<TSharedPtr<FJsonObject>>, Owner)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1).Padding(5, 3)
				[SNew(STextBlock).Text(FText::FromString(Label)).ToolTipText(FText::FromString(Target))]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8, 3)
				[SNew(STextBlock).Text(FText::Format(LOCTEXT("ListCategory", "[{0}]"), FText::FromString(Template)))]
			];
		})
		.OnSelectionChanged_Lambda([this](TSharedPtr<FJsonObject> Entry, ESelectInfo::Type) { Select(Entry); })];
	const TSharedRef<SWidget> DetailPanel =
	SNew(SVerticalBox)
	+ SVerticalBox::Slot().AutoHeight()
	[SAssignNew(Details, SVerticalBox)]
	+ SVerticalBox::Slot().FillHeight(1)
	[RecordDetails.ToSharedRef()];
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(8)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[SNew(STextBlock).Text(LOCTEXT("Title", "Asset References")).Font(FAppStyle::GetFontStyle("HeadingExtraSmall"))]
			+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0)
			[SNew(SButton).Text(LOCTEXT("NewPublication", "New Publication"))
				.OnClicked_Lambda([]()
				{
					FAssetCreationRequest Request;
					const TArray<FName> Templates = FAssetCreationPlan::GetTemplates();
					if (!Templates.IsEmpty()) Request.Template = Templates.Contains(TEXT("Raw")) ? FName(TEXT("Raw")) : Templates[0];
					if (const FAssetCreationTemplate* Template = FAssetCreationPlan::FindTemplate(Request.Template))
					{
						Request.Fields = Template->Defaults;
						Request.SourceParameters = Template->DefaultSourceParameters;
					}
					FAssetCreator::OpenWindow(&Request);
					return FReply::Handled();
				})
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[SNew(SButton).Text(LOCTEXT("Sync", "Sync Published Assets"))
				.OnClicked_Lambda([this]()
				{
					FString Error;
					if (!FAssetCreationPlan::SyncReferences(Error)) FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
					Reload();
					return FReply::Handled();
				})]
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[CreateDockingLayout(Outliner, DetailPanel)]
	];

	FString Error;
	if (!FAssetCreationPlan::SyncReferences(Error)) FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
	Reload();
}

void SAssetReferences::Reload(bool bRefreshRecords)
{
	FString PreviousId;
	if (Selected) Selected->TryGetStringField(TEXT("publicationId"), PreviousId);
	List->ClearSelection();
	Entries.Reset();
	if (bRefreshRecords)
	{
		StoredEntries.Reset();
		LoadError.Reset();
		FAssetCreationPlan::ReadPublicationReferences(StoredEntries, LoadError);
		AvailableTemplates.Reset();
		for (const TSharedPtr<FJsonValue>& Value : StoredEntries)
		{
			const FString Template = Value->AsObject()->GetStringField(TEXT("template"));
			if (!Template.IsEmpty()) AvailableTemplates.AddUnique(FName(*Template));
		}
		AvailableTemplates.Sort(FNameLexicalLess());
		StoredEntries.Sort([](const TSharedPtr<FJsonValue>& Left, const TSharedPtr<FJsonValue>& Right)
		{
			const FJsonObject& LeftEntry = *Left->AsObject();
			const FJsonObject& RightEntry = *Right->AsObject();
			const int32 CategoryOrder = LeftEntry.GetStringField(TEXT("template"))
				.Compare(RightEntry.GetStringField(TEXT("template")), ESearchCase::IgnoreCase);
			if (CategoryOrder != 0)
			{
				return CategoryOrder < 0;
			}
			const int32 NameOrder = GetPublicationDisplayName(LeftEntry)
				.Compare(GetPublicationDisplayName(RightEntry), ESearchCase::IgnoreCase);
			return NameOrder != 0 ? NameOrder < 0
				: LeftEntry.GetStringField(TEXT("target")) < RightEntry.GetStringField(TEXT("target"));
		});
	}
	TSharedPtr<FJsonObject> RestoreSelection;
	for (const TSharedPtr<FJsonValue>& Value : StoredEntries)
	{
		const TSharedPtr<FJsonObject> Entry = Value->AsObject();
		const FString Template = Entry->GetStringField(TEXT("template"));
		if (!TemplateFilter.IsNone() && FName(*Template) != TemplateFilter) continue;
		if (!SearchText.IsEmpty() && !Entry->GetStringField(TEXT("name")).Contains(SearchText) &&
			!Template.Contains(SearchText) && !Entry->GetStringField(TEXT("publicationId")).Contains(SearchText) &&
			!Entry->GetStringField(TEXT("target")).Contains(SearchText) && !Entry->GetStringField(TEXT("source")).Contains(SearchText) &&
			!Entry->GetStringField(TEXT("recordAsset")).Contains(SearchText)) continue;
		Entries.Add(Entry);
		if (Entry->GetStringField(TEXT("publicationId")) == PreviousId) RestoreSelection = Entry;
	}
	List->RequestListRefresh();
	if (RestoreSelection) List->SetSelection(RestoreSelection);
	else Select(nullptr);
}


void SAssetReferences::Select(const TSharedPtr<FJsonObject>& InEntry)
{
	Selected = InEntry;
	SelectedOwnedOutputs.Reset();
	Details->ClearChildren();
	FString RecordPath;
	if (Selected) Selected->TryGetStringField(TEXT("recordAsset"), RecordPath);
	UAssetPublicationRecord* RecordAsset = Selected ? Cast<UAssetPublicationRecord>(FSoftObjectPath(RecordPath).TryLoad()) : nullptr;
	RecordDetails->SetObject(RecordAsset);
	RecordDetails->SetVisibility(RecordAsset ? EVisibility::Visible : EVisibility::Collapsed);
	if (!Selected)
	{
		const FText Hint = !LoadError.IsEmpty() ? FText::FromString(LoadError)
			: Entries.IsEmpty() ? LOCTEXT("NoResults", "No matching publications.")
			: LOCTEXT("SelectPublication", "Select a publication to view its details.");
		Details->AddSlot().AutoHeight().Padding(12)[SNew(STextBlock).Text(Hint).AutoWrapText(true)];
		return;
	}
	const FString Target = Selected->GetStringField(TEXT("target"));
	bool bOwnershipKnown = false;
	Selected->TryGetBoolField(TEXT("ownershipKnown"), bOwnershipKnown);
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	const bool bTargetExists = Registry.GetAssetByObjectPath(FSoftObjectPath(Target)).IsValid();
	if (!bTargetExists)
	{
		Details->AddSlot().AutoHeight().Padding(8)
		[SNew(STextBlock).Text(LOCTEXT("MissingTarget", "The publication target is missing.")).AutoWrapText(true)];
	}
	if (RecordAsset)
	{
		int32 MissingOutputs = 0;
		for (const TSoftObjectPtr<UObject>& Output : GetPublishedOutputs(*RecordAsset))
		{
			if (!Registry.GetAssetByObjectPath(Registry.GetRedirectedObjectPath(Output.ToSoftObjectPath())).IsValid()) ++MissingOutputs;
		}
		if (MissingOutputs > 0)
		{
			Details->AddSlot().AutoHeight().Padding(8)
			[SNew(STextBlock).Text(FText::Format(LOCTEXT("MissingOutputs", "{0} published outputs are missing."), MissingOutputs))];
		}
	}
	Details->AddSlot().AutoHeight().Padding(8)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 6, 0)
		[SNew(SButton).Text(LOCTEXT("Republish", "Republish")).IsEnabled(bTargetExists)
			.OnClicked_Lambda([this, Target]()
			{
				FString Record;
				FJsonSerializer::Serialize(Selected.ToSharedRef(), TJsonWriterFactory<>::Create(&Record));
				FAssetCreationRequest Request;
				FString Error;
				if (FAssetCreationPlan::Parse(Record, Request, Error))
				{
					Request.Target = FSoftObjectPath(Target);
					FAssetCreator::OpenWindow(&Request, true);
				}
				else FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
				return FReply::Handled();
			})]
		+ SHorizontalBox::Slot().AutoWidth()
		[SNew(SButton).Text(LOCTEXT("Delete", "Delete Publication")).OnClicked(this, &SAssetReferences::DeleteSelected)]
	];
	if (bOwnershipKnown) return;
	Details->AddSlot().AutoHeight().Padding(8, 2)
	[SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("OwnershipUnknown", "Select the outputs owned by this publication, then save ownership."))];
	if (const TArray<TSharedPtr<FJsonValue>>* Outputs = nullptr; Selected->TryGetArrayField(TEXT("outputs"), Outputs))
	{
		Details->AddSlot().AutoHeight().Padding(8)
		[
			SNew(SBox).MaxDesiredHeight(160.f)
			[
				SNew(SScrollBox)
				+ SScrollBox::Slot()
				[
					BuildOutputOwnership(*Outputs)
				]
			]
		];
	}
	Details->AddSlot().AutoHeight().Padding(8)
	[SNew(SButton).Text(LOCTEXT("SaveOwnership", "Save Publication Ownership")).OnClicked(this, &SAssetReferences::SaveOwnership)];
}

TSharedRef<SWidget> SAssetReferences::BuildOutputOwnership(const TArray<TSharedPtr<FJsonValue>>& Outputs)
{
	TSharedRef<SVerticalBox> Rows = SNew(SVerticalBox);
	const FSoftObjectPath Source(Selected->GetStringField(TEXT("source")));
	for (const TSharedPtr<FJsonValue>& Value : Outputs)
	{
		FString Path;
		if (!Value->TryGetString(Path) || !FAssetCreationPlan::CanOwnPublicationOutput(FSoftObjectPath(Path), Source)) continue;
		Rows->AddSlot().AutoHeight()
		[SNew(SCheckBox)
			.OnCheckStateChanged_Lambda([this, Path](ECheckBoxState State)
			{
				if (State == ECheckBoxState::Checked) SelectedOwnedOutputs.Add(Path);
				else SelectedOwnedOutputs.Remove(Path);
			})
			[SNew(STextBlock).Text(FText::FromString(Path))]];
	}
	return Rows;
}


FReply SAssetReferences::SaveOwnership()
{
	FString PublicationId;
	Selected->TryGetStringField(TEXT("publicationId"), PublicationId);
	FGuid Id;
	FString Error;
	TArray<FString> Paths = SelectedOwnedOutputs.Array();
	Paths.Sort();
	if (!FGuid::Parse(PublicationId, Id) || !FAssetCreationPlan::SetPublicationOwnership(Id, Paths, Error))
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error.IsEmpty() ? TEXT("Invalid publication GUID.") : Error));
	}
	Reload();
	return FReply::Handled();
}

FReply SAssetReferences::DeleteSelected()
{
	FString PublicationId;
	Selected->TryGetStringField(TEXT("publicationId"), PublicationId);
	FGuid Id;
	TArray<FString> Paths;
	FString Error;
	if (!FGuid::Parse(PublicationId, Id) || !FAssetCreationPlan::DeletePublication(Id, false, Paths, Error))
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error.IsEmpty() ? TEXT("Invalid publication GUID.") : Error));
		return FReply::Handled();
	}
	if (FMessageDialog::Open(EAppMsgType::YesNo, FText::FromString(TEXT("Delete this publication and its owned outputs?\n\n") + FString::Join(Paths, TEXT("\n")))) != EAppReturnType::Yes)
	{
		return FReply::Handled();
	}
	if (!FAssetCreationPlan::DeletePublication(Id, true, Paths, Error))
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
	}
	Reload();
	return FReply::Handled();
}
#undef LOCTEXT_NAMESPACE
