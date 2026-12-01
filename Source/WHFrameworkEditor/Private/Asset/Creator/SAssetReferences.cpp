#include "Asset/Creator/SAssetReferences.h"

#include "Asset/Creator/AssetCreationPlan.h"
#include "Asset/Creator/AssetCreator.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Misc/FileHelper.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Serialization/JsonSerializer.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "AssetReferences"

void SAssetReferences::Construct(const FArguments& InArgs)
{
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(8)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).Padding(0, 0, 6, 0)
			[SNew(SSearchBox).HintText(LOCTEXT("Search", "Search assets or templates"))
				.OnTextChanged_Lambda([this](const FText& Text) { SearchText = Text.ToString(); Reload(); })]
			+ SHorizontalBox::Slot().AutoWidth()
			[SNew(SComboButton)
				.ButtonContent()[SNew(STextBlock).Text_Lambda([this]() { return TemplateFilter.IsNone() ? LOCTEXT("All", "All") : FText::FromName(TemplateFilter); })]
				.OnGetMenuContent_Lambda([this]()
				{
					FMenuBuilder Menu(true, nullptr);
					Menu.AddMenuEntry(LOCTEXT("AllTemplates", "All"), FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this]() { TemplateFilter = NAME_None; Reload(); })));
					for (FName Name : AvailableTemplates)
					{
						Menu.AddMenuEntry(FText::FromName(Name), FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([this, Name]() { TemplateFilter = Name; Reload(); })));
					}
					return Menu.MakeWidget();
				})]
			+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0)
			[SNew(SButton).Text(LOCTEXT("Refresh", "Refresh"))
				.OnClicked_Lambda([this]() { Reload(); return FReply::Handled(); })]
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
		[
			SNew(SSplitter)
			+ SSplitter::Slot().Value(0.3f)
			[SAssignNew(List, SListView<TSharedPtr<FJsonObject>>)
				.ListItemsSource(&Entries)
				.OnGenerateRow_Lambda([](TSharedPtr<FJsonObject> Entry, const TSharedRef<STableViewBase>& Owner)
				{
					FString Name;
					FString Template;
					FString Target;
					Entry->TryGetStringField(TEXT("name"), Name);
					Entry->TryGetStringField(TEXT("template"), Template);
					Entry->TryGetStringField(TEXT("target"), Target);
					return SNew(STableRow<TSharedPtr<FJsonObject>>, Owner)
					[SNew(STextBlock).Text(FText::FromString((Name.IsEmpty() ? Target : Name) + TEXT("  [") + Template + TEXT("]")))];
				})
				.OnSelectionChanged_Lambda([this](TSharedPtr<FJsonObject> Entry, ESelectInfo::Type) { if (Entry) Select(Entry); })]
			+ SSplitter::Slot().Value(0.7f)
			[SNew(SScrollBox) + SScrollBox::Slot()[SAssignNew(Details, SVerticalBox)]]
		]
	];
	FString Error;
	if (!FAssetCreationPlan::SyncReferences(Error)) FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
	Reload();
}

void SAssetReferences::Reload()
{
	FString PreviousId;
	if (Selected) Selected->TryGetStringField(TEXT("publicationId"), PreviousId);
	Entries.Reset();
	AvailableTemplates = FAssetCreationPlan::GetTemplates();
	List->RequestListRefresh();
	Details->ClearChildren();
	Selected.Reset();
	FString Text;
	TArray<TSharedPtr<FJsonValue>> StoredEntries;
	const FString Path = FPaths::ProjectConfigDir() / TEXT("AssetReferences.json");
	if (!FFileHelper::LoadFileToString(Text, *Path))
	{
		Details->AddSlot().AutoHeight().Padding(8)[SNew(STextBlock).Text(LOCTEXT("Empty", "No publication records yet."))];
		return;
	}
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), StoredEntries))
	{
		Details->AddSlot().AutoHeight().Padding(8)[SNew(STextBlock).Text(LOCTEXT("Invalid", "Cannot read AssetReferences.json."))];
		return;
	}
	for (const TSharedPtr<FJsonValue>& Value : StoredEntries)
	{
		const TSharedPtr<FJsonObject> Entry = Value.IsValid() ? Value->AsObject() : nullptr;
		FString Template;
		if (Entry && Entry->TryGetStringField(TEXT("template"), Template) && !Template.IsEmpty())
		{
			AvailableTemplates.AddUnique(FName(*Template));
		}
	}
	AvailableTemplates.Sort(FNameLexicalLess());
	StoredEntries.Sort([](const TSharedPtr<FJsonValue>& Left, const TSharedPtr<FJsonValue>& Right)
	{
		const TSharedPtr<FJsonObject> LeftObject = Left.IsValid() ? Left->AsObject() : nullptr;
		const TSharedPtr<FJsonObject> RightObject = Right.IsValid() ? Right->AsObject() : nullptr;
		FString LeftTemplate;
		FString RightTemplate;
		FString LeftName;
		FString RightName;
		if (LeftObject)
		{
			LeftObject->TryGetStringField(TEXT("template"), LeftTemplate);
			LeftObject->TryGetStringField(TEXT("name"), LeftName);
		}
		if (RightObject)
		{
			RightObject->TryGetStringField(TEXT("template"), RightTemplate);
			RightObject->TryGetStringField(TEXT("name"), RightName);
		}
		return LeftTemplate == RightTemplate ? LeftName < RightName : LeftTemplate < RightTemplate;
	});
	for (const TSharedPtr<FJsonValue>& Value : StoredEntries)
	{
		const TSharedPtr<FJsonObject> Entry = Value.IsValid() ? Value->AsObject() : nullptr;
		FString Target;
		if (!Entry || !Entry->TryGetStringField(TEXT("target"), Target)) continue;
		FString Template;
		Entry->TryGetStringField(TEXT("template"), Template);
		if (!TemplateFilter.IsNone() && FName(*Template) != TemplateFilter) continue;
		FString Name;
		Entry->TryGetStringField(TEXT("name"), Name);
		if (!SearchText.IsEmpty() && !Name.Contains(SearchText) && !Template.Contains(SearchText)) continue;
		Entries.Add(Entry);
		FString Id;
		if (!PreviousId.IsEmpty() && Entry->TryGetStringField(TEXT("publicationId"), Id) && Id == PreviousId)
		{
			List->SetSelection(Entry);
		}
	}
}

void SAssetReferences::Select(const TSharedPtr<FJsonObject>& InEntry)
{
	Selected = InEntry;
	SelectedOwnedOutputs.Reset();
	Details->ClearChildren();
	FString Target;
	Selected->TryGetStringField(TEXT("target"), Target);
	FString PublicationId;
	Selected->TryGetStringField(TEXT("publicationId"), PublicationId);
	bool bOwnershipKnown = false;
	Selected->TryGetBoolField(TEXT("ownershipKnown"), bOwnershipKnown);
	Details->AddSlot().AutoHeight().Padding(8)
	[
		SNew(STextBlock).Text(FText::FromString(Target)).Font(FAppStyle::GetFontStyle("HeadingExtraSmall"))
	];
	Details->AddSlot().AutoHeight().Padding(8, 0)
	[
		SNew(STextBlock).Text(FText::FromString(TEXT("GUID: ") + PublicationId))
	];
	if (!bOwnershipKnown)
	{
		Details->AddSlot().AutoHeight().Padding(8, 2)
		[SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("OwnershipUnknown", "This older publication has no recorded ownership. Select only outputs belonging to this publication; leave shared assets unselected, then save ownership."))];
	}
	Details->AddSlot().AutoHeight().Padding(8)
	[
		SNew(SButton).Text(LOCTEXT("Republish", "Republish"))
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
			else
			{
				FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
			}
			return FReply::Handled();
		})
	];
	Details->AddSlot().AutoHeight().Padding(8)
	[
		SNew(SButton).Text(LOCTEXT("Delete", "Delete Publication"))
		.OnClicked(this, &SAssetReferences::DeleteSelected)
	];
	FString Parameters;
	TSharedRef<FJsonObject> ParameterObject = MakeShared<FJsonObject>();
	for (const TCHAR* Key : {TEXT("name"), TEXT("relativePath"), TEXT("template"), TEXT("source"), TEXT("sourceParameters"), TEXT("fields"), TEXT("slots"), TEXT("build")})
	{
		if (const TSharedPtr<FJsonValue>* Value = Selected->Values.Find(Key)) ParameterObject->SetField(Key, *Value);
	}
	FJsonSerializer::Serialize(ParameterObject, TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Parameters));
	Details->AddSlot().AutoHeight().Padding(8)[SNew(STextBlock).Text(LOCTEXT("Parameters", "Publication parameters"))];
	Details->AddSlot().AutoHeight().Padding(8)
	[
		SNew(STextBlock).Text(FText::FromString(Parameters)).AutoWrapText(true)
	];
	const TArray<TSharedPtr<FJsonValue>>* Outputs = nullptr;
	if (!Selected->TryGetArrayField(TEXT("outputs"), Outputs)) return;
	TSet<FString> OwnedPaths;
	const TArray<TSharedPtr<FJsonValue>>* Owned = nullptr;
	if (Selected->TryGetArrayField(TEXT("ownedOutputs"), Owned))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Owned)
		{
			FString Path;
			if (Value->TryGetString(Path)) OwnedPaths.Add(Path);
		}
	}
	Details->AddSlot().AutoHeight().Padding(8)[SNew(STextBlock).Text(LOCTEXT("Outputs", "Published outputs"))];
	TSet<FString> CurrentPaths;
	for (const TSharedPtr<FJsonValue>& Value : *Outputs)
	{
		FString Path;
		if (!Value->TryGetString(Path)) continue;
		CurrentPaths.Add(Path);
		if (!bOwnershipKnown)
		{
			Details->AddSlot().AutoHeight().Padding(8, 2)
			[SNew(SCheckBox)
				.OnCheckStateChanged_Lambda([this, Path](ECheckBoxState State)
				{
					if (State == ECheckBoxState::Checked) SelectedOwnedOutputs.Add(Path);
					else SelectedOwnedOutputs.Remove(Path);
				})
				[SNew(STextBlock).Text(FText::FromString(Path))]];
			continue;
		}
		Details->AddSlot().AutoHeight().Padding(8, 2)
		[
			SNew(SButton).Text(FText::FromString(Path + (OwnedPaths.Contains(Path) ? TEXT("  [Owned]") : TEXT(""))))
			.OnClicked_Lambda([Path]()
			{
				if (UObject* Asset = FSoftObjectPath(Path).TryLoad()) GEditor->SyncBrowserToObjects(TArray<UObject*>{Asset});
				return FReply::Handled();
			})
		];
	}
	if (!bOwnershipKnown)
	{
		Details->AddSlot().AutoHeight().Padding(8)
		[SNew(SButton).Text(LOCTEXT("SaveOwnership", "Save Publication Ownership")).OnClicked(this, &SAssetReferences::SaveOwnership)];
	}
	for (const FString& Path : OwnedPaths)
	{
		if (CurrentPaths.Contains(Path)) continue;
		Details->AddSlot().AutoHeight().Padding(8, 2)
		[
			SNew(SButton).Text(FText::FromString(Path + TEXT("  [Retained]")))
			.OnClicked_Lambda([Path]()
			{
				if (UObject* Asset = FSoftObjectPath(Path).TryLoad()) GEditor->SyncBrowserToObjects(TArray<UObject*>{Asset});
				return FReply::Handled();
			})
		];
	}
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
