#include "Voxel/Authoring/SVoxelAssetAI.h"

#include "Common/Asset/AssetDesignImages.h"
#include "Common/Asset/SAssetAuthoringAIPanel.h"
#include "Asset/ImageGenerator/SImageGenerator.h"
#include "Async/Async.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "IDetailsView.h"
#include "Misc/Paths.h"
#include "Misc/TransactionObjectEvent.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "Voxel/Authoring/VoxelAssetAIContract.h"
#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VoxelAssetAI"

namespace DesignImages = UE::WHFramework::AssetDesignImages;

TSharedPtr<SWidget> CreateVoxelAssetAIExtension(UVoxelAsset* InAsset, TWeakPtr<FVoxelAssetToolkit> InToolkit)
{
	return SNew(SVoxelAssetAI)
		.Asset(InAsset)
		.OnSourceChanged(FSimpleDelegate::CreateLambda([InToolkit]()
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Editor = InToolkit.Pin())
			{
				Editor->SourceChanged();
			}
		}))
		.OnPreviewCandidate(FOnVoxelCandidatePreview::CreateLambda([InToolkit](const FVoxelAssetData* InCandidate)
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Editor = InToolkit.Pin())
			{
				if (InCandidate)
				{
					Editor->PreviewCandidate(*InCandidate, TEXT("AI"));
				}
				else
				{
					Editor->ClearCandidateIfOwnedBy(TEXT("AI"));
				}
			}
		}))
		.CanEditAsset(FCanExecuteAction::CreateLambda([InToolkit]()
		{
			const TSharedPtr<FVoxelAssetToolkit> Editor = InToolkit.Pin();
			return Editor.IsValid() && Editor->CanEditSettings();
		}));
}

void SVoxelAssetAI::Construct(const FArguments& InArgs)
{
	Asset = InArgs._Asset;
	OnSourceChanged = InArgs._OnSourceChanged;
	OnPreviewCandidate = InArgs._OnPreviewCandidate;
	CanEditAsset = InArgs._CanEditAsset;
	if (const UVoxelAsset* Source = Asset.Get())
	{
		PromptDraft = Source->AISettings.Prompt.TrimStartAndEnd();
	}
	Options.Reset(NewObject<UVoxelAssetAIOptions>(GetTransientPackage(), NAME_None, RF_Transient));
	Session = MakeShared<FAIRequestSession, ESPMode::ThreadSafe>();

	FDetailsViewArgs DetailsArgs;
	DetailsArgs.bAllowSearch = false;
	DetailsArgs.bHideSelectionTip = true;
	DetailsArgs.bShowHeaders = false;
	DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	const TSharedRef<IDetailsView> Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(DetailsArgs);
	Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& InRow)
	{
		const FProperty& RootProperty = InRow.ParentProperties.IsEmpty() ? InRow.Property : *InRow.ParentProperties.Last();
		return RootProperty.GetFName() == GET_MEMBER_NAME_CHECKED(UVoxelAsset, AISettings);
	}));
	Details->SetObject(Asset.Get());
	Details->SetRootExpansionStates(true, false);
	const TSharedRef<SWrapBox> DesignPreviews = SNew(SWrapBox).UseAllottedSize(true);
	RefreshDesignPreviews(*DesignPreviews);
	Details->OnFinishedChangingProperties().AddSPLambda(this, [this, WeakPreviews = TWeakPtr<SWrapBox>(DesignPreviews)](const FPropertyChangedEvent&)
	{
		if (const TSharedPtr<SWrapBox> Previews = WeakPreviews.Pin()) RefreshDesignPreviews(*Previews);
	});
	FCoreUObjectDelegates::OnObjectTransacted.AddSPLambda(this, [this, WeakPreviews = TWeakPtr<SWrapBox>(DesignPreviews)](UObject* InObject, const FTransactionObjectEvent& InEvent)
	{
		if (InObject == Asset.Get() && InEvent.GetEventType() == ETransactionObjectEventType::UndoRedo)
		{
			PromptDraft = Asset->AISettings.Prompt.TrimStartAndEnd();
			if (const TSharedPtr<SWrapBox> Previews = WeakPreviews.Pin()) RefreshDesignPreviews(*Previews);
		}
	});

	const TSharedRef<SWrapBox> Actions = SAssetAuthoringAIPanel::MakeActions();
	Actions->AddSlot()
	[
		SNew(SButton)
		.Text(LOCTEXT("Generate", "Generate"))
		.ToolTipText(LOCTEXT("GenerateTooltip", "Send this description and the editable source data to the AI model configured in Project Settings."))
		.OnClicked(this, &SVoxelAssetAI::Generate)
		.Visibility_Lambda([this]() { return IsBusy() || Candidate.IsSet() ? EVisibility::Collapsed : EVisibility::Visible; })
		.IsEnabled_Lambda([this]() { return CanEditSource() && !PromptDraft.IsEmpty(); })
	];
	Actions->AddSlot()
	[
		SNew(SButton)
		.Text(LOCTEXT("Cancel", "Cancel"))
		.OnClicked(this, &SVoxelAssetAI::Cancel)
		.Visibility_Lambda([this]() { return IsBusy() ? EVisibility::Visible : EVisibility::Collapsed; })
	];
	Actions->AddSlot()
	[
		SNew(SButton)
		.Text(LOCTEXT("Apply", "Apply Changes"))
		.OnClicked(this, &SVoxelAssetAI::Apply)
		.Visibility_Lambda([this]() { return Candidate.IsSet() ? EVisibility::Visible : EVisibility::Collapsed; })
		.IsEnabled(this, &SVoxelAssetAI::CanEditSource)
	];
	Actions->AddSlot()
	[
		SNew(SButton)
		.Text(LOCTEXT("Discard", "Discard"))
		.OnClicked(this, &SVoxelAssetAI::Discard)
		.Visibility_Lambda([this]() { return Candidate.IsSet() ? EVisibility::Visible : EVisibility::Collapsed; })
	];

	ChildSlot
	[
		SNew(SAssetAuthoringAIPanel)
		.Options()
		[
			SAssetAuthoringAIPanel::MakeDesignSection(
				SNew(SVerticalBox)
				.IsEnabled_Lambda([this]() { return CanEditSource() && !IsBusy() && !Candidate.IsSet(); })
				+ SVerticalBox::Slot().AutoHeight()[Details]
				+ SVerticalBox::Slot().AutoHeight()[DesignPreviews]
				+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Left).Padding(4)
				[
					SNew(SButton)
					.Text(LOCTEXT("GenerateDesignImages", "Generate Images…"))
					.ToolTipText(LOCTEXT("GenerateDesignHelp", "Generate design images in front, left, right, back order."))
					.OnClicked(this, &SVoxelAssetAI::OpenDesignGenerator, TWeakPtr<IDetailsView>(Details), TWeakPtr<SWrapBox>(DesignPreviews))
				]
			)
		]
		.Prompt()
		[
			SNew(SMultiLineEditableTextBox)
			.HintText(LOCTEXT("PromptHint", "Describe the model or the change you want to make…"))
			.AutoWrapText(true)
			.OnTextChanged_Lambda([this](const FText& InText)
			{
				PromptDraft = InText.ToString().TrimStartAndEnd();
			})
			.Text_Lambda([this]()
			{
				const UVoxelAsset* Source = Asset.Get();
				return Source ? FText::FromString(Source->AISettings.Prompt) : FText::GetEmpty();
			})
			.OnTextCommitted_Lambda([this](const FText& InText, ETextCommit::Type InCommit)
			{
				UVoxelAsset* Source = Asset.Get();
				if (Source && CanEditSource() && !IsBusy() && !Candidate.IsSet() && InCommit != ETextCommit::OnCleared)
				{
					const FString NewPrompt = InText.ToString();
					if (NewPrompt != Source->AISettings.Prompt)
					{
						const FScopedTransaction Transaction(LOCTEXT("EditAIPrompt", "Edit Voxel AI Description"));
						Source->Modify();
						Source->AISettings.Prompt = NewPrompt;
					}
				}
			})
			.IsReadOnly_Lambda([this]() { return !CanEditSource() || IsBusy() || Candidate.IsSet(); })
		]
		.Actions()[Actions]
		.AfterActions()
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(STextBlock)
				.AutoWrapText(true)
				.Text_Lambda([this]()
				{
					return Status.IsEmpty()
						? LOCTEXT("Description", "Generate or edit voxels from a description. Review the preview before applying changes.")
						: Status;
				})
			]
		]
	];
}

void SVoxelAssetAI::RefreshDesignPreviews(SWrapBox& InPreviews) const
{
	InPreviews.ClearChildren();
	const UVoxelAsset* Source = Asset.Get();
	if (!Source) return;
	for (const auto& Direction : DesignImages::Directions<FVoxelAssetAISettings>)
	{
		SAssetAuthoringAIPanel::AddReferencePreview(InPreviews, (Source->AISettings.*Direction.Path).FilePath, Direction.Label);
	}
}

FReply SVoxelAssetAI::OpenDesignGenerator(TWeakPtr<IDetailsView> InDetails, TWeakPtr<SWrapBox> InPreviews)
{
	const UVoxelAsset* Source = Asset.Get();
	if (!Source || !CanEditSource() || IsBusy() || Candidate.IsSet()) return FReply::Handled();
	const TArray<FString> OriginalPaths = DesignImages::GetPaths(Source->AISettings);
	const TWeakPtr<SVoxelAssetAI> WeakPanel = SharedThis(this);
	FImageGeneratorOptions ImageOptions;
	ImageOptions.Size = FIntPoint(512, 512);
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir() / TEXT("Assets/Textures/Reference") / Source->GetName());
	const TSharedRef<SWindow> Window = SImageGenerator::MakeWindow(SImageGenerator::FArguments()
		.Prompt(Source->AISettings.Prompt)
		.Name(Source->GetName() + TEXT("_Design"))
		.Directory(Directory)
		.Options(ImageOptions)
		.Mode(EImageGeneratorMode::Sheet)
		.OutputCount(UE_ARRAY_COUNT(DesignImages::Directions<FVoxelAssetAISettings>))
		.MaxOutputs(UE_ARRAY_COUNT(DesignImages::Directions<FVoxelAssetAISettings>))
		.Descriptions(DesignImages::OutputDescriptions)
		.FixedOutputs(true)
		.OnGeneratedImages(FOnGeneratedImages::CreateLambda([WeakPanel, InDetails, InPreviews, OriginalPaths](const TArray<FString>& InFiles)
		{
			const TSharedPtr<SVoxelAssetAI> Panel = WeakPanel.Pin();
			UVoxelAsset* AssetToUpdate = Panel ? Panel->Asset.Get() : nullptr;
			if (!AssetToUpdate) return;
			if (!Panel->CanEditSource() || Panel->IsBusy() || Panel->Candidate.IsSet() ||
				DesignImages::GetPaths(AssetToUpdate->AISettings) != OriginalPaths)
			{
				Panel->Status = LOCTEXT("ReferenceSelectionChanged", "The images were saved, but the AI input changed. Choose the saved PNGs to use them.");
				return;
			}
			{
				const FScopedTransaction Transaction(LOCTEXT("SetDesignImages", "Set Voxel Design Images"));
				AssetToUpdate->Modify();
				DesignImages::SetGeneratedPaths(AssetToUpdate->AISettings, InFiles);
			}
			if (const TSharedPtr<IDetailsView> Details = InDetails.Pin()) Details->ForceRefresh();
			if (const TSharedPtr<SWrapBox> Previews = InPreviews.Pin()) Panel->RefreshDesignPreviews(*Previews);
			Panel->Status = FText::Format(LOCTEXT("DesignImagesReady", "Assigned {0} design images."), InFiles.Num());
		})));

	FSlateApplication& Slate = FSlateApplication::Get();
	if (const TSharedPtr<SWindow> Parent = Slate.FindWidgetWindow(SharedThis(this)))
	{
		Slate.AddWindowAsNativeChild(Window, Parent.ToSharedRef());
	}
	else
	{
		Slate.AddWindow(Window);
	}
	return FReply::Handled();
}

SVoxelAssetAI::~SVoxelAssetAI()
{
	Session.Reset();
	if (StageTask.IsValid())
	{
		StageCancellation->Store(true);
		StageTask.Wait();
	}
}

bool SVoxelAssetAI::CanEditSource() const
{
	return Asset.IsValid() && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor &&
		(!CanEditAsset.IsBound() || CanEditAsset.Execute());
}

bool SVoxelAssetAI::IsBusy() const
{
	return Session->IsRunning() || StageTask.IsValid();
}

bool SVoxelAssetAI::IsSourceCurrent() const
{
	const UVoxelAsset* Content = Asset.Get();
	return Content && Content->Revision == SourceRevision &&
		FVoxelAssetEditing::Fingerprint(Content->Data) == SourceFingerprint;
}

FReply SVoxelAssetAI::Generate()
{
	const UVoxelAsset* Content = Asset.Get();
	if (!Content || !CanEditSource() || IsBusy() || Candidate.IsSet())
	{
		return FReply::Handled();
	}
	const FString Prompt = Content->AISettings.Prompt.TrimStartAndEnd();
	if (Prompt.IsEmpty())
	{
		Status = LOCTEXT("MissingPrompt", "Enter a description before generating.");
		return FReply::Handled();
	}
	if (Prompt.Len() > 16384)
	{
		Status = LOCTEXT("PromptLimit", "Use up to 16,384 characters in the description.");
		return FReply::Handled();
	}

	Options->LoadModelDefaults();
	const FAIRequestSettings Settings = Options->GetRequestSettings();
	FString Error;
	FAIRequestInput Input;
	if (!FVoxelAssetAIContract::BuildInput(*Content, *Options, Prompt, Input, Error))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}

	SourceRevision = Content->Revision;
	SourceFingerprint = FVoxelAssetEditing::Fingerprint(Content->Data);
	GenerationPrompt = Prompt;
	ServiceEndpoint = Settings.Endpoint;

	const TWeakPtr<SVoxelAssetAI> WeakThis = SharedThis(this);
	if (Session->Start(Options->Provider, Settings, Input, Options->MaxRequests, Options->SessionOutputTokenBudget,
		[WeakThis](const FAIRequestResult& InResponse)
		{
			if (const TSharedPtr<SVoxelAssetAI> Panel = WeakThis.Pin())
			{
				Panel->Complete(InResponse);
			}
		}, Status))
	{
		Status = LOCTEXT("Generating", "Generating a preview…");
	}
	return FReply::Handled();
}

FReply SVoxelAssetAI::Cancel()
{
	Session->Cancel();
	if (StageCancellation.IsValid())
	{
		StageCancellation->Store(true);
	}
	Status = LOCTEXT("Cancelled", "Cancelled.");
	return FReply::Handled();
}

void SVoxelAssetAI::Complete(const FAIRequestResult& InResponse)
{
	if (InResponse.Status != EAIRequestStatus::Ready)
	{
		Status = InResponse.RetryAfter.IsEmpty()
			? InResponse.Message
			: FText::Format(LOCTEXT("RetryAfter", "{0}\nRetry after: {1}"), InResponse.Message, FText::FromString(InResponse.RetryAfter));
		return;
	}
	if (!CanEditSource() || !IsSourceCurrent())
	{
		Status = LOCTEXT("SourceChanged", "The source changed or cannot be edited. Generate again when the source is ready.");
		return;
	}

	TArray<TSharedPtr<FVoxelAssetAIGroup>> Groups;
	FString Summary;
	FString Error;
	if (!FVoxelAssetAIContract::Parse(InResponse.ArgumentsJson, Groups, Summary, Error))
	{
		Status = FText::FromString(Error);
		return;
	}

	const UVoxelAsset* Content = Asset.Get();
	ProposedEdits.Reset();
	for (const TSharedPtr<FVoxelAssetAIGroup>& Group : Groups)
	{
		ProposedEdits.Append(Group->Edits);
	}
	FVoxelAssetAIContract::PreserveProtectedFields(Content->Data, ProposedEdits);
	ResponseModel = InResponse.Model;
	ResponseId = InResponse.ResponseId;

	StageCancellation = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
	StageTask = Async(EAsyncExecution::ThreadPool, [Source = Content->Data, Edits = ProposedEdits, Cancellation = StageCancellation.ToSharedRef()]()
	{
		FStageResult Result;
		Result.bValid = FVoxelAssetEditing::Stage(Source, Edits, Result.Data, Result.Error, false, &Cancellation.Get()) &&
			!Cancellation->Load() && FVoxelAssetAIContract::CheckScope(Source, Result.Data, EVoxelAssetAIScope::Content, FGuid(), Result.Error);
		if (Result.bValid && FVoxelAssetAIContract::DescribeChanges(Source, Result.Data).IsEmpty())
		{
			Result.bValid = false;
			Result.Error = LOCTEXT("NoChanges", "The model proposed no changes.").ToString();
		}
		return Result;
	});
	Status = LOCTEXT("Validating", "Checking the result…");
	RegisterActiveTimer(0.05f, FWidgetActiveTimerDelegate::CreateSP(this, &SVoxelAssetAI::PollValidation));
}

EActiveTimerReturnType SVoxelAssetAI::PollValidation(double InTime, float InDelta)
{
	if (!StageTask.IsReady())
	{
		return EActiveTimerReturnType::Continue;
	}
	const bool bCancelled = StageCancellation->Load();
	FStageResult Result = StageTask.Consume();
	StageCancellation.Reset();
	if (bCancelled)
	{
		ProposedEdits.Reset();
		return EActiveTimerReturnType::Stop;
	}
	if (!Result.bValid)
	{
		Status = FText::FromString(Result.Error);
		ProposedEdits.Reset();
		return EActiveTimerReturnType::Stop;
	}
	if (!CanEditSource() || !IsSourceCurrent())
	{
		Status = LOCTEXT("PreviewStale", "The source changed or cannot be edited. Generate again when the source is ready.");
		ProposedEdits.Reset();
		return EActiveTimerReturnType::Stop;
	}

	Candidate.Emplace(MoveTemp(Result.Data));
	OnPreviewCandidate.ExecuteIfBound(&Candidate.GetValue());
	Status = FText::GetEmpty();
	return EActiveTimerReturnType::Stop;
}

FReply SVoxelAssetAI::Apply()
{
	UVoxelAsset* Content = Asset.Get();
	if (!Content || !Candidate.IsSet() || !CanEditSource())
	{
		return FReply::Handled();
	}
	if (!IsSourceCurrent())
	{
		ClearCandidate();
		Status = LOCTEXT("ApplyStale", "The source changed since this preview was made. Generate a new preview.");
		return FReply::Handled();
	}

	FVoxelAssetGenerationRecord Record;
	Record.Id = FGuid::NewGuid();
	Record.ProtocolVersion = 1;
	Record.ToolVersion = TEXT("VoxelAssetAI/1");
	Record.ServiceEndpoint = ServiceEndpoint;
	Record.Scope = TEXT("Content");
	Record.Prompt = GenerationPrompt;
	Record.Model = ResponseModel;
	Record.RequestId = ResponseId;
	Record.InputHash = SourceFingerprint;
	Record.OutputHash = FVoxelAssetEditing::Fingerprint(Candidate.GetValue());
	Record.OperationsJson = FVoxelAssetAIContract::SerializeEdits(ProposedEdits);
	Record.AcceptedAt = FDateTime::UtcNow();

	FString Error;
	if (!FVoxelAssetEditing::Commit(*Content, SourceRevision, Candidate.GetValue(), LOCTEXT("ApplyTransaction", "Apply AI voxel edits"), Error, &Record))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	ClearCandidate();
	OnSourceChanged.ExecuteIfBound();
	Status = LOCTEXT("Applied", "Changes applied. Save the asset to keep them.");
	return FReply::Handled();
}

FReply SVoxelAssetAI::Discard()
{
	ClearCandidate();
	Status = FText::GetEmpty();
	return FReply::Handled();
}

void SVoxelAssetAI::ClearCandidate()
{
	OnPreviewCandidate.ExecuteIfBound(nullptr);
	Candidate.Reset();
	ProposedEdits.Reset();
}

#undef LOCTEXT_NAMESPACE
