#pragma once

#include "CoreMinimal.h"
#include "Async/Future.h"
#include "Containers/Ticker.h"
#include "EditorUndoClient.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "UObject/GCObject.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Widgets/Views/STreeView.h"

class IDetailsView;
class IStructureDetailsView;
class FStructOnScope;
class FToolBarBuilder;
class SEditableTextBox;
class SAssetAnimationTimelinePanel;
class SAssetSourceImagePreview;
class SAssetAuthoringDetailsPanel;
class SVoxelAssetViewport;
class UVoxelAsset;
class UAnimSequence;
class USkeleton;
struct FVoxelAssetEditTask;
struct FPropertyAndParent;
template<typename OptionType> class SComboBox;

enum class EVoxelAssetTool : uint8
{
	None = 0,
	Select,
	Add,
	Erase,
	Paint,
	Fill,
	Box,
	Line,
	Weight
};

enum class EVoxelAssetTreeKind : uint8
{
	None = 0,
	Part,
	Bone,
	Clip,
	Palette,
	Socket,
	RuntimeIK,
	Collision,
	Reference,
	Pose
};

struct FVoxelAssetTreeItem
{
	EVoxelAssetTreeKind Kind = EVoxelAssetTreeKind::None;
	EVoxelAssetTreeKind GroupKind = EVoxelAssetTreeKind::None;
	FGuid Id;
	FText Label;
	bool bLocked = false;
	TWeakPtr<class SInlineEditableTextBlock> RenameEditor;
	TArray<TSharedPtr<FVoxelAssetTreeItem>> Children;
};

class WHFRAMEWORKEDITOR_API FVoxelAssetToolkit final : public FAssetEditorToolkit, public FEditorUndoClient, public FGCObject
{
public:
	FVoxelAssetToolkit();
	virtual ~FVoxelAssetToolkit() override;

	void Init(EToolkitMode::Type InMode, const TSharedPtr<IToolkitHost>& InHost, UVoxelAsset* InAsset, TSharedPtr<SWidget> InAIWidget = nullptr);
	void Refresh(bool bInRefreshViewport = true, bool bInRefreshTree = true);
	void SourceChanged();
	void PreviewCandidate(const FVoxelAssetData& InCandidate, FName InOwner = NAME_None);
	void ClearCandidate();
	void ClearCandidateIfOwnedBy(FName InOwner);
	UVoxelAsset* GetAsset() const;
	const FVoxelAssetData& GetDisplayedData() const;
	FGuid GetSelectedPart() const;
	FGuid GetSelectedClip() const;
	const TArray<FIntVector>& GetSelection() const;
	bool CanModify() const;
	/** Settings may be edited while a candidate is displayed. */
	bool CanEditSettings() const;
	bool ApplyEdits(const TArray<FVoxelAssetEdit>& InEdits, const FText& InLabel, bool bInAllowUnlock = false,
		TFunction<void()> InOnCommitted = {}, TOptional<FVoxelAssetPresentationEdit> InPresentation = {}, bool bInRefreshTree = true);

	virtual FName GetToolkitFName() const override;
	virtual FText GetBaseToolkitName() const override;
	virtual FString GetWorldCentricTabPrefix() const override;
	virtual FLinearColor GetWorldCentricTabColorScale() const override;
	virtual void RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager) override;
	virtual void UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager) override;
	virtual void SaveAsset_Execute() override;
	virtual void SaveAssetAs_Execute() override;
	virtual bool CanSaveAsset() const override;
	virtual bool CanSaveAssetAs() const override;
	virtual bool IsSaveAssetAsVisible() const override;
	virtual void PostUndo(bool bInSuccess) override;
	virtual void PostRedo(bool bInSuccess) override;
	virtual bool MatchesContext(const FTransactionContext& InContext,
		const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjects) const override;
	virtual void AddReferencedObjects(FReferenceCollector& InCollector) override;
	virtual FString GetReferencerName() const override;

private:
	friend class SVoxelAssetViewport;
	friend class FVoxelAssetViewportClient;
	friend class UVoxelAssetEditorToolset;
	friend class FVoxelAssetRecoveryToolkitQueueTest;

	void BindCommands();
	void ExtendToolbar(FToolBarBuilder& InBuilder);
	TSharedRef<SDockTab> SpawnObjects(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnViewport(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnWorld(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnOperation(const FSpawnTabArgs& InArgs);
	TSharedRef<SWidget> BuildModelingSettings();
	TSharedRef<SWidget> BuildWeightBrushSettings();
	TSharedRef<SDockTab> SpawnTimeline(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnOutput(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnExtension(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnAI(const FSpawnTabArgs& InArgs);
	bool ReparentTreeItem(const TSharedPtr<FVoxelAssetTreeItem>& InSource, const TSharedPtr<FVoxelAssetTreeItem>& InTarget);
	TSharedPtr<SWidget> BuildObjectMenu(const FVoxelAssetTreeItem& InItem);
	bool RenameTreeItem(EVoxelAssetTreeKind Kind, FGuid Id, FName Name, FText& Error, bool bCommit);
	void ApplyPartVoxelMode(bool bInVariable, FGuid InPart);
	TSharedRef<SWidget> BuildAutoBindBoneMenu();
	void RebuildTree();
	void RememberSelection();
	void SelectItem(TSharedPtr<FVoxelAssetTreeItem> InItem, ESelectInfo::Type InSelectInfo);
	void SelectAnimationBone(FGuid InBone, double InFrame, FGuid InLayer = FGuid());
	void PrepareOperation(EVoxelAssetEdit InType);
	TSharedRef<SDockTab> SpawnToolOperation(const FSpawnTabArgs& InArgs);
	void CreateSelectionDetails();
	bool PrepareSelectionOperation(EVoxelAssetEdit Type);
	void RefreshSelectionDetails();
	void CommitSelectionDetails(const FPropertyChangedEvent& Event);
	bool CanEditSelectionDetails() const;
	bool IsPartFieldVisible(FName InName) const;
	bool IsOperationPropertyVisible(const FPropertyAndParent& InProperty) const;
	bool IsEditingDetailsProperty() const;
	FReply ApplyOperation();
	void CreatePart();
	void CreateBone();
	void CreateClip();
	void DeleteSelection();
	void DuplicateSelection();
	void CopySelection();
	void PasteSelection();
	bool CanCopyPartSelection() const;
	bool CanPastePartSelection() const;
	bool CanDuplicateSelection() const;
	void SelectConnected();
	void SetKey();
	void RemoveKey();
	bool CanEditAnimationTrack() const;
	bool CanSetAnimationKey() const;
	bool CanRemoveAnimationKey() const;
	void SavePose();
	void CapturePose(const FGuid& InPose);
	void ToggleUsedPose(FGuid Id);
	void ImportPoseFromAnimation(FGuid Id);
	void ClearAnimationPreview();
	void SetFrame(double InFrame);
	void AdvancePreview(float InDeltaSeconds);
	bool CanControlPlayback() const;
	void TogglePlayback();
	void Validate();
	void Build();
	void CleanUpBuildOutputs();
	void ImportSkeleton();
	void ImportSequence();
	UObject* ChooseTransferAsset(UClass& Type, const FText& Title);
	TSharedRef<SWidget> BuildTransferMenu();
	void ImportTransfer();
	void ImportReferenceImage(FGuid InReference);
	void ExportTransfer(bool bInWholeAsset);
	FString GetTransferDirectory() const;
	void Report(const FString& InMessage);
	void Report(const FText& InMessage);
	void SaveRecovery();
	void PollRecovery(bool bInFlush = false);
	bool CanEditPart() const;
	const FVoxelAssetPart* FindPart() const;
	const FAnimationAuthoringClip* FindClip() const;
	void UpdatePoseParameters();
	void UpdateTimelineSummary();
	bool CanTransformBone() const;
	bool GetBoneWidgetTransform(FTransform& OutTransform) const;
	bool ApplyBoneWidgetDelta(const FVector& InDrag, const FRotator& InRotation, const FVector& InScale);
	void EndBoneWidget(bool bInCancel);
	void BeginStroke(const FVector& InOrigin, const FVector& InDirection, bool bInBoxSelect);
	void ContinueStroke(const FVector& InOrigin, const FVector& InDirection);
	void EndStroke(bool bInCancel);
	bool ResolveCell(const FVector& InOrigin, const FVector& InDirection, FIntVector& OutCell, FIntVector& OutNormal, FGuid& OutPart) const;
	FVector GetBrushVoxelSize() const;
	void AppendBrush(const FIntVector& InCell);
	void StageStroke(bool bInFinal = false);
	void HandleObjectChanged(UObject* InObject, FPropertyChangedEvent& InEvent);
	void PollEdits();
	void CancelEdits();
	bool Tick(float InDeltaSeconds);

private:
	TObjectPtr<UVoxelAsset> Asset = nullptr;
	TObjectPtr<UVoxelAssetOperation> Operation = nullptr;
	TSharedPtr<IDetailsView> Details;
	TSharedPtr<IStructureDetailsView> SelectionDetails;
	TSharedPtr<SAssetSourceImagePreview> SelectionPreview;
	TSharedPtr<SAssetAuthoringDetailsPanel> SelectionPanel;
	void RefreshSelectionPreview();
	TSharedPtr<FStructOnScope> SelectionProjection;
	FGuid SelectionDetailsRevision;
	FGuid SelectionDetailsId;
	EVoxelAssetTreeKind SelectionDetailsKind = EVoxelAssetTreeKind::None;
	bool bApplyingSelectionDetails = false;
	bool bSelectionDetailsRefreshPending = false;
	bool bSelectionDetailsLocked = false;
	TSharedPtr<SVoxelAssetViewport> ViewportWidget;
	TSharedPtr<STreeView<TSharedPtr<FVoxelAssetTreeItem>>> Tree;
	TSharedPtr<SComboBox<TSharedPtr<FVoxelAssetTreeItem>>> PalettePicker;
	TSharedPtr<IDetailsView> AssetDetails;
	FGuid AssetDetailsRevision;
	FGuid AssetDetailsBuild;
	bool bAssetDetailsBuildSaved = false;
	TSharedPtr<SWidget> AIWidget;
	TSharedPtr<SAssetAnimationTimelinePanel> AnimationTimeline;
	FGuid AnimationKeyLayer;
	FString LastTransferDirectory;
	TArray<TSharedPtr<FVoxelAssetTreeItem>> Roots;
	EVoxelAssetTreeKind HierarchyFilter = EVoxelAssetTreeKind::None;
	TSet<FString> ExpandedTreeItems;
	bool bTreeWasSearching = false;
	TArray<TSharedPtr<FVoxelAssetTreeItem>> PaletteOptions;
	TArray<FIntVector> Selection;
	TArray<FIntVector> PreferredSelection;
	FGuid PreferredSelectionPart;
	TOptional<FVoxelAssetData> Candidate;
	FName CandidateOwner;
	FGuid CandidateSourceRevision;
	EVoxelAssetTreeKind SelectedKind = EVoxelAssetTreeKind::None;
	EVoxelAssetTreeKind SelectedGroupKind = EVoxelAssetTreeKind::None;
	FGuid SelectedId;
	FGuid SelectedPart;
	FGuid SelectedBone;
	FGuid UsedPose;
	TWeakPtr<class SWindow> PoseFramePicker;
	FGuid SelectedClip;
	FGuid SelectedPalette;
	EVoxelAssetTool Tool = EVoxelAssetTool::Select;
	FVector BrushVoxelSize = FVector::OneVector;
	bool bVariableSizeBrush = false;
	int32 BrushRadius = 0;
	int32 WeightBrushRadius = 0;
	float WeightTarget = 1.0f;
	float WeightStrength = 0.25f;
	bool bShowWeights = false;
	float PlaybackRate = 1.0f;
	bool bBoneWidget = false;
	FGuid BoneWidgetRevision;
	FGuid BoneWidgetBone;
	FGuid BoneWidgetClip;
	FTransform BoneWidgetTransform;
	FTransform BoneWidgetParent;
	FVoxelAssetEdit BoneWidgetEdit;
	TMap<FIntVector, float> StrokeWeightFalloff;
	int32 PlaneAxis = 2;
	int32 PlaneCoordinate = 0;
	double CurrentFrame = 0.0;
	bool bPlaying = false;
	bool bBuilding = false;
	bool bAnimationPreview = false;
	bool bRefreshing = false;
	mutable bool bUndoRedoSocketEdit = false;
	bool bShowGrid = false;
	bool bShowSkeleton = false;
	bool bShowCollision = false;
	bool bSoloSelectedPart = false;
	bool bStroke = false;
	bool bBoxSelect = false;
	bool bStrokeValid = false;
	FGuid StrokeRevision;
	FGuid OperationRevision;
	FGuid RecoveryRevision;
	bool bRecoveryWritten = false;
	bool bRecoveryPending = false;
	double RecoveryRequestedAt = 0.0;
	TFuture<FString> RecoveryWrite;
	FIntVector StrokeStart = FIntVector::ZeroValue;
	FIntVector StrokeEnd = FIntVector::ZeroValue;
	TSet<FIntVector> StrokeCells;
	TMap<FIntVector, FVoxelAssetCell> StrokeSourceCells;
	TArray<FVoxelAssetEdit> StrokeEdits;
	TOptional<FVoxelAssetData> StrokeCandidate;
	FString Search;
	FString Output;
	FText OutputText;
	FText TimelineSummary;
	FDelegateHandle ObjectChangedHandle;
	FTSTicker::FDelegateHandle TickHandle;
	TSharedPtr<FVoxelAssetEditTask, ESPMode::ThreadSafe> EditTask;
};

WHFRAMEWORKEDITOR_API void RegisterVoxelAssetEditor();
WHFRAMEWORKEDITOR_API void UnregisterVoxelAssetEditor();
