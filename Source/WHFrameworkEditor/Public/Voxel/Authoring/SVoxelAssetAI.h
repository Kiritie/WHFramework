#pragma once

#include "AI/AIRequestSession.h"

#include "Widgets/SCompoundWidget.h"
#include "Framework/Commands/UIAction.h"
#include "Types/SlateEnums.h"
#include "Async/Future.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAssetAIContract.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetPreviewDelegates.h"

class IDetailsView;
class STableViewBase;
class ITableRow;
class FVoxelAssetToolkit;
template<class ItemType> class SListView;
template<class OptionType> class SComboBox;

DECLARE_DELEGATE_RetVal_TwoParams(bool, FOnVoxelSelectionSnapshot, FGuid&, TArray<FIntVector>&);

WHFRAMEWORKEDITOR_API TSharedPtr<SWidget> CreateVoxelAssetAIExtension(UVoxelAsset* InAsset, TWeakPtr<FVoxelAssetToolkit> InToolkit);

enum class EVoxelAssetAIVariantState : uint8
{
	None = 0,
	Pending,
	Generating,
	Ready,
	Failed,
	Cancelled,
	Accepted,
	Discarded
};

struct FVoxelAssetAIVariant
{
	FGuid Id = FGuid::NewGuid();
	FString Label;
	FAIRequestInput Input;
	FAIRequestResult Response;
	TArray<TSharedPtr<FVoxelAssetAIGroup>> Groups;
	FString Summary;
	FText Status;
	EVoxelAssetAIVariantState State = EVoxelAssetAIVariantState::None;
};

struct FVoxelAssetAIScopeChoice
{
	EVoxelAssetAIScope Scope = EVoxelAssetAIScope::None;
	FGuid Id;
	FString Label;
};

class WHFRAMEWORKEDITOR_API SVoxelAssetAI : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVoxelAssetAI)
	{
	}
		SLATE_ARGUMENT(UVoxelAsset*, Asset)
		SLATE_EVENT(FSimpleDelegate, OnSourceChanged)
		SLATE_EVENT(FOnVoxelCandidatePreview, OnPreviewCandidate)
		SLATE_EVENT(FOnVoxelSelectionSnapshot, OnGetSelection)
		SLATE_EVENT(FCanExecuteAction, CanEditAsset)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SVoxelAssetAI() override;

private:
	FReply PreviewRequest();
	FReply UseSelectionScope();
	FReply SendRequest();
	FReply RetrySelected();
	FReply CancelRequest();
	FReply PreviewCandidate();
	FReply AcceptCandidate();
	FReply SaveCandidateCopy();
	FReply DiscardCandidate();
	void StartNextVariant();
	void StopPending(const FText& InReason);
	bool CheckBudget(int32 InRequestCount, FText& OutError) const;
	bool IsSourceCurrent() const;
	bool CanEditSource() const;
	void Complete(const FAIRequestResult& InResponse);
	void SelectVariant(TSharedPtr<FVoxelAssetAIVariant> InVariant, ESelectInfo::Type InSelectInfo);
	void ShowSelectedVariant();
	void ClearCandidateView();
	void RebuildCandidate();
	void StartValidation();
	EActiveTimerReturnType PollValidation(double InTime, float InDelta);
	void InvalidateRequestPreview();
	void SettingsChanged(const FPropertyChangedEvent& InEvent);
	void RefreshScopeChoices();
	void SelectScope(TSharedPtr<FVoxelAssetAIScopeChoice> InChoice, ESelectInfo::Type InSelectInfo);
	FText GetScopeLabel() const;
	FVoxelAssetGenerationRecord MakeRecord(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter) const;
	TSharedRef<ITableRow> GenerateVariantRow(TSharedPtr<FVoxelAssetAIVariant> InVariant, const TSharedRef<STableViewBase>& InOwner);
	TSharedRef<ITableRow> GenerateGroupRow(TSharedPtr<FVoxelAssetAIGroup> InGroup, const TSharedRef<STableViewBase>& InOwner);
	FText GetStatus() const;

	struct FStageResult
	{
		FGuid Epoch;
		FVoxelAssetData Data;
		FString Error;
		FString Differences;
		bool bValid = false;
	};

	TWeakObjectPtr<UVoxelAsset> Asset;
	TStrongObjectPtr<UVoxelAssetAIOptions> Options;
	TSharedPtr<IDetailsView> Details;
	TSharedPtr<IAIRequest> Request;
	TSharedPtr<FAIRequestSession, ESPMode::ThreadSafe> Session;
	TArray<TSharedPtr<FVoxelAssetAIScopeChoice>> ScopeChoices;
	TSharedPtr<SComboBox<TSharedPtr<FVoxelAssetAIScopeChoice>>> ScopePicker;
	TSharedPtr<SListView<TSharedPtr<FVoxelAssetAIVariant>>> VariantList;
	TArray<TSharedPtr<FVoxelAssetAIVariant>> Variants;
	TSharedPtr<FVoxelAssetAIVariant> ActiveVariant;
	TSharedPtr<FVoxelAssetAIVariant> SelectedVariant;
	TSharedPtr<SListView<TSharedPtr<FVoxelAssetAIGroup>>> GroupList;
	TArray<TSharedPtr<FVoxelAssetAIGroup>> Groups;
	FSimpleDelegate OnSourceChanged;
	FOnVoxelCandidatePreview OnPreviewCandidate;
	FOnVoxelSelectionSnapshot OnGetSelection;
	FCanExecuteAction CanEditAsset;

	FString Prompt;
	FString RequestPreview;
	FString CandidateSummary;
	FString Differences;
	FText Status;
	bool bReviewed = false;
	bool bPreviewReady = false;
	bool bBatchAuthorized = false;
	bool bQueueRunning = false;
	bool bCandidateValid = false;
	bool bShowingCandidate = false;
	bool bValidating = false;
	bool bRestageRequested = false;
	FGuid StageEpoch;
	TFuture<FStageResult> StageTask;
	TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> StageCancellation;

	FGuid FrozenRevision;
	FVoxelAssetData FrozenData;
	TArray<FVoxelAssetGenerationRecord> FrozenHistory;
	TStrongObjectPtr<UVoxelAsset> FrozenTemplate;
	FVoxelAssetData Candidate;
	TArray<FVoxelAssetEdit> SelectedEdits;
	FAIRequestSettings FrozenSettings;
	EVoxelAssetAIScope FrozenScope = EVoxelAssetAIScope::None;
	FGuid FrozenScopeId;
	TArray<FIntVector> FrozenSelection;
	int32 FrozenMaxRequests = 0;
	int32 FrozenOutputTokenBudget = 0;
	FAIRequestResult LastResponse;
	FName FrozenProvider;
};
