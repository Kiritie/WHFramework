#include "Voxel/Authoring/SVoxelAssetAI.h"

#include "AI/AIManager.h"

#include "AssetToolsModule.h"
#include "Async/Async.h"
#include "Editor.h"
#include "FileHelpers.h"
#include "IAssetTools.h"
#include "IDetailsView.h"
#include "ISettingsModule.h"
#include "PropertyEditorDelegates.h"
#include "Misc/PackageName.h"
#include "PropertyEditorModule.h"
#include "Modules/ModuleManager.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Styling/CoreStyle.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "VoxelAssetAI"

TSharedPtr<SWidget> CreateVoxelAssetAIExtension(UVoxelAsset* InAsset, TWeakPtr<FVoxelAssetToolkit> InToolkit)
{
	return SNew(SVoxelAssetAI)
		.Asset(InAsset)
		.OnSourceChanged(FSimpleDelegate::CreateLambda([InToolkit]()
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Editor = InToolkit.Pin()) { Editor->SourceChanged(); }
		}))
		.OnPreviewCandidate(FOnVoxelCandidatePreview::CreateLambda([InToolkit](const FVoxelAssetData* Candidate)
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Editor = InToolkit.Pin())
			{
				if (Candidate) { Editor->PreviewCandidate(*Candidate, TEXT("AI")); }
				else { Editor->ClearCandidateIfOwnedBy(TEXT("AI")); }
			}
		}))
		.CanEditAsset(FCanExecuteAction::CreateLambda([InToolkit]()
		{
			const TSharedPtr<FVoxelAssetToolkit> Editor = InToolkit.Pin();
			return Editor.IsValid() && Editor->CanEditSettings();
		}))
		.OnGetSelection(FOnVoxelSelectionSnapshot::CreateLambda([InToolkit](FGuid& Part, TArray<FIntVector>& Selection)
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Editor = InToolkit.Pin())
			{
				if (Editor->GetSelectedPart().IsValid() && !Editor->GetSelection().IsEmpty() && Editor->GetSelection().Num() <= FVoxelAssetAIContract::MaxSelectionCells)
				{
					Part = Editor->GetSelectedPart();
					Selection = Editor->GetSelection();
					return true;
				}
			}
			return false;
		}));
}

void SVoxelAssetAI::Construct(const FArguments& InArgs)
{
	Asset = InArgs._Asset;
	OnSourceChanged = InArgs._OnSourceChanged;
	OnPreviewCandidate = InArgs._OnPreviewCandidate;
	OnGetSelection = InArgs._OnGetSelection;
	CanEditAsset = InArgs._CanEditAsset;
	Options.Reset(NewObject<UVoxelAssetAIOptions>(GetTransientPackage(), NAME_None, RF_Transient));
	Request.Reset();
	Session = MakeShared<FAIRequestSession, ESPMode::ThreadSafe>();
	FDetailsViewArgs DetailArgs;
	DetailArgs.bAllowSearch = false;
	DetailArgs.bHideSelectionTip = true;
	Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(DetailArgs);
	Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& Row)
	{
		return Row.Property.GetOwnerStruct() != UAIModelRequestOptions::StaticClass()
			|| Row.Property.GetFName() == GET_MEMBER_NAME_CHECKED(UAIModelRequestOptions, VariantPrompts);
	}));
	Details->SetObject(Options.Get());
	Details->OnFinishedChangingProperties().AddSP(this, &SVoxelAssetAI::SettingsChanged);
	RefreshScopeChoices();
	Status = LOCTEXT("Initial", "Configure the shared AI service and budgets in project settings, describe a change, then preview the request.");
	ChildSlot
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot()
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SButton).Text(LOCTEXT("OpenAISettings", "Open AI project settings"))
				.OnClicked_Lambda([]
				{
					FModuleManager::LoadModuleChecked<ISettingsModule>(TEXT("Settings")).ShowViewer(TEXT("Project"), TEXT("WHFramework"), TEXT("AIModelSettings"));
					return FReply::Handled();
				})
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SExpandableArea)
				.InitiallyCollapsed(true)
				.HeaderContent()[SNew(STextBlock).Text(LOCTEXT("Settings", "Request-specific options"))]
				.BodyContent()[SNew(SBox).IsEnabled_Lambda([this]() { return !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })[Details.ToSharedRef()]]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SAssignNew(ScopePicker, SComboBox<TSharedPtr<FVoxelAssetAIScopeChoice>>)
				.OptionsSource(&ScopeChoices)
				.OnComboBoxOpening(this, &SVoxelAssetAI::RefreshScopeChoices)
				.OnSelectionChanged(this, &SVoxelAssetAI::SelectScope)
				.OnGenerateWidget_Lambda([](TSharedPtr<FVoxelAssetAIScopeChoice> Choice)
				{
					return SNew(STextBlock).Text(FText::FromString(Choice->Label));
				})
				.IsEnabled_Lambda([this]() { return !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })
				[SNew(STextBlock).Text(this, &SVoxelAssetAI::GetScopeLabel)]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SButton).Text(LOCTEXT("UseSelection", "Use Voxel Selection"))
				.OnClicked(this, &SVoxelAssetAI::UseSelectionScope)
				.IsEnabled_Lambda([this]() { return OnGetSelection.IsBound() && !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("ScopeHint", "Choose a scope above. Part and Bone include children; palette changes affect all consumers. Variant prompts are appended to the base description, each against the same source snapshot. They do not accumulate edits. Output-token limits exclude input charges and are local to this editor window."))
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SBox).HeightOverride(130)
				[
					SNew(SMultiLineEditableTextBox)
					.HintText(LOCTEXT("PromptHint", "Describe the model or local change…"))
					.OnTextChanged_Lambda([this](const FText& Text)
					{
						Prompt = Text.ToString();
						InvalidateRequestPreview();
					})
					.IsEnabled_Lambda([this]() { return !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0f, 4.0f))
				+ SWrapBox::Slot()[SNew(SButton).Text(LOCTEXT("PreviewRequest", "Preview requests")).OnClicked(this, &SVoxelAssetAI::PreviewRequest).IsEnabled_Lambda([this]() { return CanEditSource() && !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })]
				+ SWrapBox::Slot()[SNew(SButton).Text(LOCTEXT("Send", "Generate reviewed batch")).OnClicked(this, &SVoxelAssetAI::SendRequest).IsEnabled_Lambda([this]() { return CanEditSource() && bPreviewReady && bReviewed && !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })]
				+ SWrapBox::Slot()[SNew(SButton).Text(LOCTEXT("Cancel", "Cancel remaining requests")).OnClicked(this, &SVoxelAssetAI::CancelRequest).IsEnabled_Lambda([this]() { return bQueueRunning || (Session.IsValid() && Session->IsRunning()); })]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([this]() { return bReviewed ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bReviewed = bPreviewReady && State == ECheckBoxState::Checked; })
				.IsEnabled_Lambda([this]() { return bPreviewReady && !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })
				[SNew(STextBlock).WrapTextAt(300.0f).Text(LOCTEXT("Reviewed", "I reviewed every batch entry, its endpoint, source data and reference images, and the request and output-token limits. Send these images and data to this endpoint and generate serially."))]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SBox).HeightOverride(150)
				[
					SAssignNew(VariantList, SListView<TSharedPtr<FVoxelAssetAIVariant>>)
					.ListItemsSource(&Variants)
					.OnGenerateRow(this, &SVoxelAssetAI::GenerateVariantRow)
					.OnSelectionChanged(this, &SVoxelAssetAI::SelectVariant)
					.SelectionMode(ESelectionMode::Single)
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SExpandableArea)
				.InitiallyCollapsed(true)
				.HeaderContent()[SNew(STextBlock).Text(LOCTEXT("Payload", "Selected request payload (credentials omitted)"))]
				.BodyContent()[SNew(SBox).HeightOverride(180)[SNew(SMultiLineEditableTextBox).IsReadOnly(true).Text_Lambda([this]() { return FText::FromString(RequestPreview); })]]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(STextBlock).AutoWrapText(true).Text(this, &SVoxelAssetAI::GetStatus)
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SButton).Text(LOCTEXT("Retry", "Retry selected request"))
				.OnClicked(this, &SVoxelAssetAI::RetrySelected)
				.IsEnabled_Lambda([this]()
				{
					return CanEditSource() && bBatchAuthorized && !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()) && SelectedVariant.IsValid()
						&& (SelectedVariant->State == EVoxelAssetAIVariantState::Failed || SelectedVariant->State == EVoxelAssetAIVariantState::Cancelled);
				})
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]() { return FText::FromString(CandidateSummary); })
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SBox).HeightOverride(160)
				[
					SAssignNew(GroupList, SListView<TSharedPtr<FVoxelAssetAIGroup>>)
					.ListItemsSource(&Groups)
					.OnGenerateRow(this, &SVoxelAssetAI::GenerateGroupRow)
					.SelectionMode(ESelectionMode::None)
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0f, 4.0f))
				+ SWrapBox::Slot()[SNew(SButton).Text(LOCTEXT("PreviewCandidate", "Preview selected groups")).OnClicked(this, &SVoxelAssetAI::PreviewCandidate).IsEnabled_Lambda([this]() { return bCandidateValid && OnPreviewCandidate.IsBound() && CanEditSource(); })]
				+ SWrapBox::Slot()[SNew(SButton).Text(LOCTEXT("Accept", "Accept selected groups")).OnClicked(this, &SVoxelAssetAI::AcceptCandidate).IsEnabled_Lambda([this]() { return bCandidateValid && CanEditSource() && !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })]
				+ SWrapBox::Slot()[SNew(SButton).Text(LOCTEXT("Copy", "Save as source copy")).OnClicked(this, &SVoxelAssetAI::SaveCandidateCopy).IsEnabled_Lambda([this]() { return bCandidateValid && !bQueueRunning && (!Session.IsValid() || !Session->IsRunning()); })]
				+ SWrapBox::Slot()[SNew(SButton).Text(LOCTEXT("Discard", "Discard selected proposal")).OnClicked(this, &SVoxelAssetAI::DiscardCandidate).IsEnabled_Lambda([this]() { return SelectedVariant.IsValid() && SelectedVariant != ActiveVariant; })]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SBox).HeightOverride(180)[SNew(SMultiLineEditableTextBox).IsReadOnly(true).Text_Lambda([this]() { return FText::FromString(Differences); })]
			]
		]
	];
}

SVoxelAssetAI::~SVoxelAssetAI()
{
	bQueueRunning = false;
	if (StageCancellation.IsValid())
	{
		StageCancellation->Store(true);
	}
	if (StageTask.IsValid())
	{
		StageTask.Wait();
	}
	OnPreviewCandidate.Unbind();
	OnGetSelection.Unbind();
	OnSourceChanged.Unbind();
	Session.Reset();
	Request.Reset();
}

void SVoxelAssetAI::InvalidateRequestPreview()
{
	bPreviewReady = false;
	bReviewed = false;
	bBatchAuthorized = false;
}

void SVoxelAssetAI::SettingsChanged(const FPropertyChangedEvent& InEvent)
{
	InvalidateRequestPreview();
}

FReply SVoxelAssetAI::UseSelectionScope()
{
	if (const UVoxelAsset* Source = Asset.Get(); Source && Source->GetRenderMode() == EVoxelAssetRenderMode::LowPoly)
	{
		Status = LOCTEXT("LowPolySelectionUnsupported", "Grid selection is only available in Pixel mode; choose a part scope instead.");
		return FReply::Handled();
	}
	FGuid Part;
	TArray<FIntVector> Selection;
	if (!OnGetSelection.IsBound() || !OnGetSelection.Execute(Part, Selection) || !Part.IsValid()
		|| Selection.IsEmpty() || Selection.Num() > FVoxelAssetAIContract::MaxSelectionCells)
	{
		Status = LOCTEXT("InvalidSelection", "Select 1–8,192 cells in one source part, then use the current voxel selection.");
		return FReply::Handled();
	}
	TSet<FIntVector> Unique;
	for (const FIntVector& Coordinate : Selection)
	{
		Unique.Add(Coordinate);
	}
	Options->Selection = Unique.Array();
	Options->Selection.Sort([](const FIntVector& Left, const FIntVector& Right)
	{
		if (Left.X != Right.X)
		{
			return Left.X < Right.X;
		}
		if (Left.Y != Right.Y)
		{
			return Left.Y < Right.Y;
		}
		return Left.Z < Right.Z;
	});
	Options->Scope = EVoxelAssetAIScope::Selection;
	Options->ScopeId = Part;
	Details->ForceRefresh();
	InvalidateRequestPreview();
	Status = LOCTEXT("SelectionCaptured", "Captured the exact source cell coordinates. Preview freezes these coordinates for every candidate; later viewport selection changes do not expand the allowed scope.");
	return FReply::Handled();
}

void SVoxelAssetAI::RefreshScopeChoices()
{
	ScopeChoices.Reset();
	auto Add = [this](EVoxelAssetAIScope Scope, const FGuid& Id, const FString& Label)
	{
		const TSharedRef<FVoxelAssetAIScopeChoice> Choice = MakeShared<FVoxelAssetAIScopeChoice>();
		Choice->Scope = Scope;
		Choice->Id = Id;
		Choice->Label = Label;
		ScopeChoices.Add(Choice);
	};
	Add(EVoxelAssetAIScope::Content, FGuid(), LOCTEXT("ContentScope", "All unlocked content").ToString());
	if (const UVoxelAsset* Content = Asset.Get())
	{
		for (const FVoxelAssetPart& Part : Content->Data.Parts)
		{
			Add(EVoxelAssetAIScope::Part, Part.Id, TEXT("Part / ") + Part.Name.ToString() + TEXT(" / ") + Part.Id.ToString(EGuidFormats::Digits).Left(8));
		}
		for (const FAnimationAuthoringClip& Clip : Content->Data.Clips)
		{
			Add(EVoxelAssetAIScope::Clip, Clip.Id, TEXT("Clip / ") + Clip.Name.ToString() + TEXT(" / ") + Clip.Id.ToString(EGuidFormats::Digits).Left(8));
		}
		for (const FAnimationAuthoringBone& Bone : Content->Data.Bones)
		{
			Add(EVoxelAssetAIScope::Bone, Bone.Id, TEXT("Bone / ") + Bone.Name.ToString() + TEXT(" / ") + Bone.Id.ToString(EGuidFormats::Digits).Left(8));
		}
		for (const FVoxelAssetPalette& Palette : Content->Data.Palette)
		{
			Add(EVoxelAssetAIScope::Palette, Palette.Id, TEXT("Palette / ") + Palette.Name.ToString() + TEXT(" / ") + Palette.Id.ToString(EGuidFormats::Digits).Left(8));
		}
	}
	if (ScopePicker.IsValid())
	{
		ScopePicker->RefreshOptions();
	}
}

void SVoxelAssetAI::SelectScope(TSharedPtr<FVoxelAssetAIScopeChoice> InChoice, ESelectInfo::Type InSelectInfo)
{
	if (InChoice.IsValid())
	{
		Options->Scope = InChoice->Scope;
		Options->ScopeId = InChoice->Id;
		Details->ForceRefresh();
		InvalidateRequestPreview();
	}
}

FText SVoxelAssetAI::GetScopeLabel() const
{
	if (Options->Scope == EVoxelAssetAIScope::Selection)
	{
		return FText::Format(LOCTEXT("SelectionScope", "Exact cell selection: {0} cells / part {1}"), FText::AsNumber(Options->Selection.Num()), FText::FromString(Options->ScopeId.ToString(EGuidFormats::Digits).Left(8)));
	}
	for (const TSharedPtr<FVoxelAssetAIScopeChoice>& Choice : ScopeChoices)
	{
		if (Choice->Scope == Options->Scope && Choice->Id == Options->ScopeId)
		{
			return FText::FromString(Choice->Label);
		}
	}
	return LOCTEXT("ChooseScope", "Choose the allowed content scope");
}

bool SVoxelAssetAI::IsSourceCurrent() const
{
	const UVoxelAsset* Content = Asset.Get();
	return Content && Content->Revision == FrozenRevision
		&& FVoxelAssetEditing::Fingerprint(Content->Data) == FVoxelAssetEditing::Fingerprint(FrozenData);
}

bool SVoxelAssetAI::CanEditSource() const
{
	return Asset.IsValid() && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor &&
		(!CanEditAsset.IsBound() || CanEditAsset.Execute());
}

bool SVoxelAssetAI::CheckBudget(int32 InRequestCount, FText& OutError) const
{
	if (!Session->CanReserve(InRequestCount, FrozenSettings.MaxOutputTokens, FrozenMaxRequests, FrozenOutputTokenBudget))
	{
		OutError = LOCTEXT("BudgetLimit", "This batch exceeds the explicitly configured session request or output-token budget. Unknown usage remains reserved. Reduce the batch or preview new limits.");
		return false;
	}
	return true;
}

FReply SVoxelAssetAI::PreviewRequest()
{
	UVoxelAsset* Content = Asset.Get();
	if (!Content || !CanEditSource() || bQueueRunning || (Session.IsValid() && Session->IsRunning()))
	{
		Status = LOCTEXT("AssetGone", "The source is unavailable or another request is still running.");
		return FReply::Handled();
	}
	Options->LoadModelDefaults();
	if (Options->MaxRequests < 1 || Options->MaxRequests > 100 || Options->SessionOutputTokenBudget < 1 || Options->SessionOutputTokenBudget > 1000000)
	{
		Status = LOCTEXT("SetBudgets", "Set Max Requests and Session Output Token Budget explicitly before generating. These limits are not a monetary estimate.");
		return FReply::Handled();
	}
	if (Options->VariantPrompts.Num() > 16 || Prompt.Len() > 16384)
	{
		Status = LOCTEXT("PromptLimit", "Use at most 16 variant prompts and a base description of at most 16,384 characters.");
		return FReply::Handled();
	}
	FAIManager* Manager = FAIManager::GetPtr();
	TSharedPtr<IAIRequest> PreviewProvider = Manager ? Manager->CreateRequest(Options->Provider) : nullptr;
	if (!PreviewProvider.IsValid())
	{
		Status = LOCTEXT("ProviderUnavailable", "Choose a registered AI provider before generating.");
		return FReply::Handled();
	}
	FString Error;
	FAIRequestInput BaseInput;
	if (!FVoxelAssetAIContract::BuildInput(*Content, *Options, Prompt, BaseInput, Error))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	const FAIRequestSettings Settings = Options->GetRequestSettings();
	TArray<TSharedPtr<FVoxelAssetAIVariant>> NewVariants;
	const int32 Count = FMath::Max(1, Options->VariantPrompts.Num());
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const TSharedRef<FVoxelAssetAIVariant> Variant = MakeShared<FVoxelAssetAIVariant>();
		Variant->Input = BaseInput;
		Variant->Label = FString::Printf(TEXT("%d / %d"), Index + 1, Count);
		if (!Options->VariantPrompts.IsEmpty())
		{
			const FString Description = Options->VariantPrompts[Index].TrimStartAndEnd();
			if (Description.IsEmpty() || Description.Len() > 4096)
			{
				Status = LOCTEXT("VariantLimit", "Each variant prompt must contain between 1 and 4,096 characters.");
				return FReply::Handled();
			}
			Variant->Label += TEXT(": ") + Description.Left(72);
			Variant->Input.Prompt += TEXT("\n\nVariant-specific instruction:\n") + Description;
		}
		FString Payload;
		FText PayloadError;
		if (!PreviewProvider->BuildRequestPayload(Settings, Variant->Input, Payload, PayloadError))
		{
			Status = PayloadError;
			return FReply::Handled();
		}
		Variant->Status = LOCTEXT("AwaitingReview", "Request preview only; no service call has been made.");
		NewVariants.Add(Variant);
	}
	Request = MoveTemp(PreviewProvider);
	ClearCandidateView();
	SelectedVariant.Reset();
	Variants = MoveTemp(NewVariants);
	FrozenRevision = Content->Revision;
	FrozenData = Content->Data;
	FrozenHistory = Content->History;
	FrozenTemplate.Reset(DuplicateObject<UVoxelAsset>(Content, GetTransientPackage()));
	for (const FName PropertyName : Content->GetRecoveryProperties())
	{
		if (FProperty* Property = Content->GetClass()->FindPropertyByName(PropertyName))
		{
			Property->CopyCompleteValue_InContainer(FrozenTemplate.Get(), Content);
		}
	}
	FrozenTemplate->Data = FrozenData;
	FrozenTemplate->Revision = FrozenRevision;
	FrozenTemplate->History = FrozenHistory;
	FrozenSettings = Settings;
	FrozenProvider = Options->Provider;
	FrozenScope = Options->Scope;
	FrozenScopeId = Options->ScopeId;
	FrozenSelection = FrozenScope == EVoxelAssetAIScope::Selection ? Options->Selection : TArray<FIntVector>();
	FrozenMaxRequests = Options->MaxRequests;
	FrozenOutputTokenBudget = Options->SessionOutputTokenBudget;
	bBatchAuthorized = false;
	bPreviewReady = true;
	bReviewed = false;
	VariantList->RequestListRefresh();
	VariantList->SetSelection(Variants[0]);
	Status = LOCTEXT("ReviewReady", "Select each batch entry to review its exact request. Generating the batch will request independent candidates serially.");
	return FReply::Handled();
}

FReply SVoxelAssetAI::SendRequest()
{
	if (!CanEditSource() || !bReviewed || !bPreviewReady || bQueueRunning || !Request.IsValid() || Session->IsRunning())
	{
		return FReply::Handled();
	}
	if (!IsSourceCurrent())
	{
		InvalidateRequestPreview();
		Status = LOCTEXT("PreviewStale", "The source changed after request preview. Preview the current source again.");
		return FReply::Handled();
	}
	if (!CheckBudget(Variants.Num(), Status))
	{
		return FReply::Handled();
	}
	for (const TSharedPtr<FVoxelAssetAIVariant>& Variant : Variants)
	{
		Variant->State = EVoxelAssetAIVariantState::Pending;
		Variant->Status = LOCTEXT("Pending", "Queued against the frozen source; no request has started yet.");
	}
	bBatchAuthorized = true;
	bPreviewReady = false;
	bReviewed = false;
	bQueueRunning = true;
	StartNextVariant();
	return FReply::Handled();
}

FReply SVoxelAssetAI::RetrySelected()
{
	if (!CanEditSource() || !bBatchAuthorized || bQueueRunning || !Request.IsValid() || Session->IsRunning() || !SelectedVariant.IsValid()
		|| (SelectedVariant->State != EVoxelAssetAIVariantState::Failed && SelectedVariant->State != EVoxelAssetAIVariantState::Cancelled))
	{
		return FReply::Handled();
	}
	if (!IsSourceCurrent())
	{
		Status = LOCTEXT("RetryStale", "The source or its locks changed. Preview a new batch before retrying.");
		return FReply::Handled();
	}
	if (!CheckBudget(1, Status))
	{
		return FReply::Handled();
	}
	SelectedVariant->Groups.Reset();
	SelectedVariant->Summary.Reset();
	SelectedVariant->Response = FAIRequestResult();
	SelectedVariant->State = EVoxelAssetAIVariantState::Pending;
	ClearCandidateView();
	bQueueRunning = true;
	StartNextVariant();
	return FReply::Handled();
}

void SVoxelAssetAI::StopPending(const FText& InReason)
{
	bQueueRunning = false;
	for (const TSharedPtr<FVoxelAssetAIVariant>& Variant : Variants)
	{
		if (Variant->State == EVoxelAssetAIVariantState::Pending)
		{
			Variant->State = EVoxelAssetAIVariantState::Cancelled;
			Variant->Status = InReason;
		}
	}
	VariantList->RequestListRefresh();
}

void SVoxelAssetAI::StartNextVariant()
{
	if (!bQueueRunning || !Request.IsValid() || Session->IsRunning())
	{
		return;
	}
	TSharedPtr<FVoxelAssetAIVariant> Next;
	for (const TSharedPtr<FVoxelAssetAIVariant>& Variant : Variants)
	{
		if (Variant->State == EVoxelAssetAIVariantState::Pending)
		{
			Next = Variant;
			break;
		}
	}
	if (!Next.IsValid())
	{
		bQueueRunning = false;
		return;
	}
	if (!CanEditSource())
	{
		Status = LOCTEXT("QueueEditing", "An editor operation is in progress. Unsent variants were cancelled; preview a new batch after it finishes.");
		StopPending(Status);
		return;
	}
	if (!IsSourceCurrent())
	{
		Status = LOCTEXT("QueueStale", "The source changed. Unsent variants were cancelled; existing results remain available for review or saving as separate sources.");
		StopPending(Status);
		return;
	}
	if (!CheckBudget(1, Status))
	{
		StopPending(Status);
		return;
	}
	ActiveVariant = Next;
	ActiveVariant->State = EVoxelAssetAIVariantState::Generating;
	ActiveVariant->Status = LOCTEXT("Requesting", "Generating a proposal against the frozen source…");
	FText Error;
	const TWeakPtr<SVoxelAssetAI> WeakThis = SharedThis(this);
	if (!Session->Start(FrozenProvider, FrozenSettings, ActiveVariant->Input, FrozenMaxRequests, FrozenOutputTokenBudget, [WeakThis](const FAIRequestResult& Response)
	{
		if (const TSharedPtr<SVoxelAssetAI> Panel = WeakThis.Pin())
		{
			Panel->Complete(Response);
		}
	}, Error))
	{
		ActiveVariant->State = EVoxelAssetAIVariantState::Failed;
		ActiveVariant->Status = Error;
		ActiveVariant.Reset();
		Status = Error;
		StopPending(LOCTEXT("QueueNotStarted", "The batch stopped after a request could not start. No automatic retry was made."));
		return;
	}
	if (ActiveVariant.IsValid())
	{
		Status = ActiveVariant->Status;
	}
	VariantList->RequestListRefresh();
}

FReply SVoxelAssetAI::CancelRequest()
{
	StopPending(LOCTEXT("UnsentCancelled", "Cancelled before sending; this variant has not incurred a request."));
	if (Session.IsValid()) Session->Cancel();
	if (ActiveVariant.IsValid())
	{
		ActiveVariant->State = EVoxelAssetAIVariantState::Cancelled;
		ActiveVariant->Status = LOCTEXT("ActiveCancelled", "Cancelled; unknown output usage remains reserved.");
		Status = ActiveVariant->Status;
		ActiveVariant.Reset();
		VariantList->RequestListRefresh();
	}
	return FReply::Handled();
}

void SVoxelAssetAI::Complete(const FAIRequestResult& InResponse)
{
	if (!ActiveVariant.IsValid())
	{
		return;
	}
	const TSharedPtr<FVoxelAssetAIVariant> Completed = ActiveVariant;
	ActiveVariant.Reset();
	Completed->Response = InResponse;
	Completed->Status = InResponse.Message;
	if (InResponse.Status == EAIRequestStatus::Ready)
	{
		FString Error;
		if (FVoxelAssetAIContract::Parse(InResponse.ArgumentsJson, Completed->Groups, Completed->Summary, Error))
		{
			Completed->State = EVoxelAssetAIVariantState::Ready;
		}
		else
		{
			Completed->Groups.Reset();
			Completed->State = EVoxelAssetAIVariantState::Failed;
			Completed->Status = FText::FromString(Error);
		}
	}
	else
	{
		Completed->State = InResponse.Status == EAIRequestStatus::Cancelled ? EVoxelAssetAIVariantState::Cancelled : EVoxelAssetAIVariantState::Failed;
	}
	if (Completed->State != EVoxelAssetAIVariantState::Ready)
	{
		StopPending(LOCTEXT("QueueFailure", "The batch stopped after a failed or cancelled request. Inspect Retry-After and retry a selected request explicitly if desired."));
	}
	if (SelectedVariant == Completed)
	{
		ShowSelectedVariant();
	}
	VariantList->RequestListRefresh();
	StartNextVariant();
}

void SVoxelAssetAI::SelectVariant(TSharedPtr<FVoxelAssetAIVariant> InVariant, ESelectInfo::Type InSelectInfo)
{
	SelectedVariant = InVariant;
	ShowSelectedVariant();
}

void SVoxelAssetAI::ShowSelectedVariant()
{
	ClearCandidateView();
	if (!SelectedVariant.IsValid())
	{
		RequestPreview.Reset();
		return;
	}
	FString Payload;
	FText Error;
	if (Request.IsValid() && Request->BuildRequestPayload(FrozenSettings, SelectedVariant->Input, Payload, Error))
	{
		RequestPreview = FString::Printf(TEXT("Endpoint: %s\nBatch size: %d\nMaximum session requests: %d\nSession output-token budget: %d\nRequest max_output_tokens: %d\n\n%s\n\n%s"),
			*FrozenSettings.Endpoint, Variants.Num(), FrozenMaxRequests, FrozenOutputTokenBudget, FrozenSettings.MaxOutputTokens, *SelectedVariant->Label, *Payload);
		for (const FAIRequestImage& Image : SelectedVariant->Input.Images)
		{
			RequestPreview += FString::Printf(TEXT("\nReference image to transmit: %s (%s, %d bytes)"), *Image.DisplayName, *Image.MimeType, Image.Bytes.Num());
		}
	}
	else
	{
		RequestPreview = Error.ToString();
	}
	Status = SelectedVariant->Status;
	LastResponse = SelectedVariant->Response;
	CandidateSummary = SelectedVariant->Summary;
	if (SelectedVariant->State == EVoxelAssetAIVariantState::Ready)
	{
		Groups = SelectedVariant->Groups;
		GroupList->RequestListRefresh();
		RebuildCandidate();
	}
}

void SVoxelAssetAI::ClearCandidateView()
{
	StageEpoch = FGuid::NewGuid();
	bRestageRequested = false;
	if (StageCancellation.IsValid())
	{
		StageCancellation->Store(true);
	}
	if (bShowingCandidate)
	{
		OnPreviewCandidate.ExecuteIfBound(nullptr);
		bShowingCandidate = false;
	}
	Groups.Reset();
	SelectedEdits.Reset();
	bCandidateValid = false;
	CandidateSummary.Reset();
	Differences.Reset();
	if (GroupList.IsValid())
	{
		GroupList->RequestListRefresh();
	}
}

void SVoxelAssetAI::RebuildCandidate()
{
	bCandidateValid = false;
	SelectedEdits.Reset();
	for (const TSharedPtr<FVoxelAssetAIGroup>& Group : Groups)
	{
		if (Group->bSelected)
		{
			SelectedEdits.Append(Group->Edits);
		}
	}
	StageEpoch = FGuid::NewGuid();
	if (StageCancellation.IsValid())
	{
		StageCancellation->Store(true);
	}
	if (bShowingCandidate)
	{
		OnPreviewCandidate.ExecuteIfBound(nullptr);
		bShowingCandidate = false;
	}
	if (SelectedEdits.IsEmpty())
	{
		bRestageRequested = false;
		Differences.Reset();
		Status = LOCTEXT("NoGroups", "Select at least one proposal group.");
		return;
	}
	FVoxelAssetAIContract::PreserveProtectedFields(FrozenData, SelectedEdits);
	if (bValidating)
	{
		bRestageRequested = true;
		Status = LOCTEXT("Restaging", "Updating the selected candidate groups…");
		return;
	}
	StartValidation();
}

void SVoxelAssetAI::StartValidation()
{
	bRestageRequested = false;
	bValidating = true;
	StageCancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
	const TSharedRef<TAtomic<bool>, ESPMode::ThreadSafe> Cancellation = StageCancellation.ToSharedRef();
	const FGuid Epoch = StageEpoch;
	const EVoxelAssetAIScope Scope = FrozenScope;
	const FGuid ScopeId = FrozenScopeId;
	const EVoxelAssetRenderMode Mode = Asset.IsValid() ? Asset->GetRenderMode() : EVoxelAssetRenderMode::Pixel;
	// 后台只读取值快照，不访问源 UObject、选区控件或 HttpRequest。
	StageTask = Async(EAsyncExecution::ThreadPool, [Source = FrozenData, Edits = SelectedEdits, Scope, ScopeId, Selection = FrozenSelection, Epoch, Cancellation, Mode]()
	{
		FStageResult Result;
		Result.Epoch = Epoch;
		Result.bValid = !Edits.ContainsByPredicate([Mode](const FVoxelAssetEdit& Edit) { return !FVoxelAssetEditing::SupportsEdit(Mode, Edit.Type); });
		if (!Result.bValid)
		{
			Result.Error = TEXT("An operation is unavailable in this asset's creation mode.");
		}
		else
		{
			Result.bValid = FVoxelAssetEditing::Stage(Source, Edits, Result.Data, Result.Error, false, &Cancellation.Get()) &&
				FVoxelAssetEditing::ValidateForMode(Result.Data, Mode, Result.Error, &Cancellation.Get());
		}
		if (Result.bValid && !Cancellation->Load())
		{
			Result.bValid = FVoxelAssetAIContract::CheckScope(Source, Result.Data, Scope, ScopeId, Result.Error, Selection);
		}
		if (Result.bValid && !Cancellation->Load())
		{
			Result.Differences = FVoxelAssetAIContract::DescribeChanges(Source, Result.Data);
			Result.bValid = !Result.Differences.IsEmpty();
		}
		if (Cancellation->Load())
		{
			Result.bValid = false;
			Result.Error = TEXT("Candidate validation cancelled");
		}
		return Result;
	});
	Status = LOCTEXT("Validating", "Validating candidate geometry, references, locks, and selected scope…");
	RegisterActiveTimer(0.05f, FWidgetActiveTimerDelegate::CreateSP(this, &SVoxelAssetAI::PollValidation));
}

EActiveTimerReturnType SVoxelAssetAI::PollValidation(double InTime, float InDelta)
{
	if (!StageTask.IsValid() || !StageTask.IsReady())
	{
		return bValidating ? EActiveTimerReturnType::Continue : EActiveTimerReturnType::Stop;
	}
	FStageResult Result = StageTask.Get();
	bValidating = false;
	StageCancellation.Reset();
	if (Result.Epoch == StageEpoch)
	{
		bCandidateValid = Result.bValid;
		Candidate = MoveTemp(Result.Data);
		Differences = MoveTemp(Result.Differences);
		Status = bCandidateValid ? LOCTEXT("Validated", "Selected groups passed source validation. Review the candidate appearance before accepting; dependent groups must remain selected together.") : FText::Format(LOCTEXT("ValidationFailed", "Selected groups cannot be accepted: {0}"), FText::FromString(Result.Error));
	}
	if (bRestageRequested && !SelectedEdits.IsEmpty())
	{
		StartValidation();
	}
	return EActiveTimerReturnType::Stop;
}

FReply SVoxelAssetAI::PreviewCandidate()
{
	if (!bCandidateValid || !OnPreviewCandidate.IsBound() || !CanEditSource()) return FReply::Handled();
	if (!IsSourceCurrent())
	{
		Status = LOCTEXT("PreviewConflict", "The source changed. Generate a new proposal or save this candidate as a separate source.");
		return FReply::Handled();
	}
	OnPreviewCandidate.Execute(&Candidate);
	bShowingCandidate = true;
	return FReply::Handled();
}

FVoxelAssetGenerationRecord SVoxelAssetAI::MakeRecord(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter) const
{
	FVoxelAssetGenerationRecord Record;
	Record.Id = FGuid::NewGuid();
	Record.ProtocolVersion = 1;
	Record.ToolVersion = TEXT("VoxelAssetAI/1");
	Record.ServiceEndpoint = FrozenSettings.Endpoint;
	Record.Scope = FName(*StaticEnum<EVoxelAssetAIScope>()->GetNameStringByValue(static_cast<int64>(FrozenScope)));
	Record.ScopeId = FrozenScopeId;
	Record.Selection = FrozenSelection;
	Record.Prompt = SelectedVariant->Input.Prompt;
	Record.Model = SelectedVariant->Response.Model;
	Record.RequestId = SelectedVariant->Response.ResponseId;
	Record.InputHash = FVoxelAssetEditing::Fingerprint(InBefore);
	Record.OutputHash = FVoxelAssetEditing::Fingerprint(InAfter);
	Record.OperationsJson = FVoxelAssetAIContract::SerializeEdits(SelectedEdits);
	Record.AcceptedAt = FDateTime::UtcNow();
	return Record;
}

FReply SVoxelAssetAI::AcceptCandidate()
{
	UVoxelAsset* Content = Asset.Get();
	if (!Content || !CanEditSource() || !bCandidateValid || !SelectedVariant.IsValid() || bQueueRunning || (Session.IsValid() && Session->IsRunning()))
	{
		return FReply::Handled();
	}
	if (!IsSourceCurrent())
	{
		Status = LOCTEXT("Conflict", "The source or its locks changed. This proposal cannot be applied to it. Generate from the current source or save the candidate as a separate source.");
		return FReply::Handled();
	}
	FString Error;
	if (!FVoxelAssetAIContract::CheckScope(FrozenData, Candidate, FrozenScope, FrozenScopeId, Error, FrozenSelection))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	const FVoxelAssetGenerationRecord Record = MakeRecord(FrozenData, Candidate);
	if (!FVoxelAssetEditing::Commit(*Content, FrozenRevision, Candidate, LOCTEXT("AcceptTransaction", "Accept voxel content proposal"), Error, &Record))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	SelectedVariant->State = EVoxelAssetAIVariantState::Accepted;
	SelectedVariant->Status = LOCTEXT("AcceptedVariant", "Accepted into the source. Other candidates retain their original revision and can be saved as separate sources.");
	ClearCandidateView();
	VariantList->RequestListRefresh();
	OnSourceChanged.ExecuteIfBound();
	Status = LOCTEXT("Accepted", "The selected groups were accepted as one undoable edit. Save the source, then build and verify its game assets.");
	return FReply::Handled();
}

FReply SVoxelAssetAI::SaveCandidateCopy()
{
	if (!bCandidateValid || !SelectedVariant.IsValid() || bQueueRunning || (Session.IsValid() && Session->IsRunning()))
	{
		return FReply::Handled();
	}
	FString Error;
	if (!FVoxelAssetAIContract::CheckScope(FrozenData, Candidate, FrozenScope, FrozenScopeId, Error, FrozenSelection))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	// 快照保留派生类型的恢复字段；复制时由该类型的 PostDuplicate 处理业务目标。
	const UVoxelAsset* Source = Asset.Get();
	if (!FrozenTemplate.IsValid())
	{
		Status = LOCTEXT("MissingFrozenTemplate", "The frozen source snapshot is unavailable.");
		return FReply::Handled();
	}
	const FString Directory = Source ? FPackageName::GetLongPackagePath(Source->GetOutermost()->GetName()) : TEXT("/Game");
	const FString Name = FrozenData.Name.ToString() + TEXT("_Variant");
	UVoxelAsset* Copy = Cast<UVoxelAsset>(FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().DuplicateAssetWithDialog(Name, Directory, FrozenTemplate.Get()));
	if (!Copy)
	{
		Status = LOCTEXT("CopyCancelled", "No source copy was created.");
		return FReply::Handled();
	}
	Copy->ClearFlags(RF_Transient);
	Copy->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
	// PostDuplicate 为独立源重新分配 Id/Revision/Name 并清除 LastBuild；局部 GUID 在源内保持引用一致。
	FVoxelAssetData CopyCandidate = Candidate;
	CopyCandidate.Id = Copy->Data.Id;
	CopyCandidate.Name = Copy->Data.Name;
	CopyCandidate.Paths = Copy->Data.Paths;
	const FVoxelAssetGenerationRecord Record = MakeRecord(FrozenData, CopyCandidate);
	if (!FVoxelAssetEditing::Commit(*Copy, Copy->Revision, CopyCandidate, LOCTEXT("CopyTransaction", "Accept voxel proposal into copied source"), Error, &Record))
	{
		Status = FText::Format(LOCTEXT("CopyApplyFailed", "A copy of the frozen source was created at {0}, but the proposal could not be applied: {1}"), FText::FromString(Copy->GetPathName()), FText::FromString(Error));
		return FReply::Handled();
	}
	const TArray<UPackage*> Packages = {Copy->GetOutermost()};
	const FEditorFileUtils::EPromptReturnCode Saved = FEditorFileUtils::PromptForCheckoutAndSave(Packages, false, false);
	if (GEditor)
	{
		GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Copy);
	}
	Status = Saved == FEditorFileUtils::PR_Success
		? FText::Format(LOCTEXT("CopySaved", "Saved independent source {0}. Build its outputs from this new source; no existing game definition was replaced."), FText::FromString(Copy->GetPathName()))
		: FText::Format(LOCTEXT("CopyUnsaved", "Created {0}, but saving did not complete. The new source remains open and dirty."), FText::FromString(Copy->GetPathName()));
	return FReply::Handled();
}

FReply SVoxelAssetAI::DiscardCandidate()
{
	if (SelectedVariant.IsValid() && SelectedVariant != ActiveVariant)
	{
		SelectedVariant->Groups.Reset();
		SelectedVariant->Summary.Reset();
		SelectedVariant->Response.ArgumentsJson.Reset();
		SelectedVariant->State = EVoxelAssetAIVariantState::Discarded;
		SelectedVariant->Status = LOCTEXT("Discarded", "This proposal was discarded without changing the source.");
		ClearCandidateView();
		VariantList->RequestListRefresh();
		Status = SelectedVariant->Status;
	}
	return FReply::Handled();
}

TSharedRef<ITableRow> SVoxelAssetAI::GenerateVariantRow(TSharedPtr<FVoxelAssetAIVariant> InVariant, const TSharedRef<STableViewBase>& InOwner)
{
	return SNew(STableRow<TSharedPtr<FVoxelAssetAIVariant>>, InOwner)
	[
		SNew(STextBlock).AutoWrapText(true).Text_Lambda([InVariant]()
		{
			FText State;
			switch (InVariant->State)
			{
				case EVoxelAssetAIVariantState::Pending:
				{
					State = LOCTEXT("VariantPending", "Queued");
					break;
				}
				case EVoxelAssetAIVariantState::Generating:
				{
					State = LOCTEXT("VariantGenerating", "Generating");
					break;
				}
				case EVoxelAssetAIVariantState::Ready:
				{
					State = LOCTEXT("VariantReady", "Review");
					break;
				}
				case EVoxelAssetAIVariantState::Failed:
				{
					State = LOCTEXT("VariantFailed", "Failed");
					break;
				}
				case EVoxelAssetAIVariantState::Cancelled:
				{
					State = LOCTEXT("VariantCancelled", "Cancelled");
					break;
				}
				case EVoxelAssetAIVariantState::Accepted:
				{
					State = LOCTEXT("VariantAccepted", "Accepted");
					break;
				}
				case EVoxelAssetAIVariantState::Discarded:
				{
					State = LOCTEXT("VariantDiscarded", "Discarded");
					break;
				}
				default:
				{
					State = LOCTEXT("VariantPreview", "Preview");
					break;
				}
			}
			return FText::Format(LOCTEXT("VariantLabel", "{0} — {1}"), FText::FromString(InVariant->Label), State);
		})
	];
}

TSharedRef<ITableRow> SVoxelAssetAI::GenerateGroupRow(TSharedPtr<FVoxelAssetAIGroup> InGroup, const TSharedRef<STableViewBase>& InOwner)
{
	return SNew(STableRow<TSharedPtr<FVoxelAssetAIGroup>>, InOwner)
	[
		SNew(SCheckBox)
		.IsChecked_Lambda([InGroup]() { return InGroup->bSelected ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
		.OnCheckStateChanged_Lambda([this, InGroup](ECheckBoxState State)
		{
			InGroup->bSelected = State == ECheckBoxState::Checked;
			RebuildCandidate();
		})
		[SNew(STextBlock).AutoWrapText(true).Text(FText::FromString(InGroup->Summary))]
	];
}

FText SVoxelAssetAI::GetStatus() const
{
	FString Usage = LastResponse.bUsageKnown ? FString::Printf(TEXT("Selected request: input %lld / output %lld / total %lld"), LastResponse.InputTokens, LastResponse.OutputTokens, LastResponse.TotalTokens) : TEXT("Selected request usage unknown");
	if (!LastResponse.ServerRequestId.IsEmpty())
	{
		Usage += TEXT("\nRequest: ") + LastResponse.ServerRequestId;
	}
	if (!LastResponse.RetryAfter.IsEmpty())
	{
		Usage += TEXT("\nRetry-After: ") + LastResponse.RetryAfter;
	}
	return FText::Format(LOCTEXT("Status", "{0}\nSession requests: {1}; output tokens spent or reserved: {2}\n{3}"), Status, FText::AsNumber(Session->GetRequestsSent()), FText::AsNumber(Session->GetReservedOrSpentTokens()), FText::FromString(Usage));
}

#undef LOCTEXT_NAMESPACE
