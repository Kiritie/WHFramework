#pragma once

#include "AI/AIRequestSession.h"
#include "Async/Future.h"
#include "Framework/Commands/UIAction.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetPreviewDelegates.h"
#include "Widgets/SCompoundWidget.h"

class FVoxelAssetToolkit;
class IDetailsView;
class SWrapBox;
class UVoxelAssetAIOptions;

WHFRAMEWORKEDITOR_API TSharedPtr<SWidget> CreateVoxelAssetAIExtension(UVoxelAsset* InAsset, TWeakPtr<FVoxelAssetToolkit> InToolkit);

class WHFRAMEWORKEDITOR_API SVoxelAssetAI : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVoxelAssetAI)
	{
	}
		SLATE_ARGUMENT(UVoxelAsset*, Asset)
		SLATE_EVENT(FSimpleDelegate, OnSourceChanged)
		SLATE_EVENT(FOnVoxelCandidatePreview, OnPreviewCandidate)
		SLATE_EVENT(FCanExecuteAction, CanEditAsset)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SVoxelAssetAI() override;

private:
	FReply Generate();
	FReply OpenDesignGenerator(TWeakPtr<IDetailsView> InDetails, TWeakPtr<SWrapBox> InPreviews);
	void RefreshDesignPreviews(SWrapBox& InPreviews) const;
	FReply Cancel();
	FReply Apply();
	FReply Discard();
	bool CanEditSource() const;
	bool IsBusy() const;
	bool IsSourceCurrent() const;
	void Complete(const FAIRequestResult& InResponse);
	EActiveTimerReturnType PollValidation(double InTime, float InDelta);
	void ClearCandidate();

	struct FStageResult
	{
		FVoxelAssetData Data;
		FString Error;
		bool bValid = false;
	};

	TWeakObjectPtr<UVoxelAsset> Asset;
	TStrongObjectPtr<UVoxelAssetAIOptions> Options;
	TSharedPtr<FAIRequestSession, ESPMode::ThreadSafe> Session;
	FSimpleDelegate OnSourceChanged;
	FOnVoxelCandidatePreview OnPreviewCandidate;
	FCanExecuteAction CanEditAsset;

	FString PromptDraft;
	FText Status;
	FGuid SourceRevision;
	FString SourceFingerprint;
	FString GenerationPrompt;
	FString ServiceEndpoint;
	FString ResponseModel;
	FString ResponseId;
	TArray<FVoxelAssetEdit> ProposedEdits;
	TOptional<FVoxelAssetData> Candidate;
	TFuture<FStageResult> StageTask;
	TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> StageCancellation;
};
