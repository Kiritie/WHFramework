#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "EditorUndoClient.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "UObject/GCObject.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Widgets/Views/STreeView.h"

class IDetailsView;
class FToolBarBuilder;
class SEditableTextBox;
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
	Collision,
	Reference,
	Pose
};

struct FVoxelAssetTreeItem
{
	EVoxelAssetTreeKind Kind = EVoxelAssetTreeKind::None;
	FGuid Id;
	FText Label;
	bool bLocked = false;
	TArray<TSharedPtr<FVoxelAssetTreeItem>> Children;
};

class WHFRAMEWORKEDITOR_API FVoxelAssetToolkit final : public FAssetEditorToolkit, public FEditorUndoClient, public FGCObject
{
public:
	FVoxelAssetToolkit();
	virtual ~FVoxelAssetToolkit() override;

	void Init(EToolkitMode::Type InMode, const TSharedPtr<IToolkitHost>& InHost, UVoxelAsset* InAsset, TSharedPtr<SWidget> InExtensionWidget = nullptr, TSharedPtr<SWidget> InAIWidget = nullptr);
	void Refresh();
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
	/** Settings and preset application may operate while a candidate is displayed. */
	bool CanEditSettings() const;
	bool ApplyEdits(const TArray<FVoxelAssetEdit>& InEdits, const FText& InLabel, bool bInAllowUnlock = false, TFunction<void()> InOnCommitted = {});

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
	virtual void AddReferencedObjects(FReferenceCollector& InCollector) override;
	virtual FString GetReferencerName() const override;

private:
	friend class SVoxelAssetViewport;
	friend class FVoxelAssetViewportClient;
	friend class UVoxelAssetEditorToolset;

	void BindCommands();
	void ExtendToolbar(FToolBarBuilder& InBuilder);
	TSharedRef<SDockTab> SpawnObjects(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnViewport(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnOperation(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnTimeline(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnOutput(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnExtension(const FSpawnTabArgs& InArgs);
	TSharedRef<SDockTab> SpawnAI(const FSpawnTabArgs& InArgs);
	TSharedPtr<SWidget> BuildObjectMenu();
	void ApplyPartRenderMode(EVoxelAssetRenderMode InMode);
	TSharedRef<SWidget> BuildAutoBindBoneMenu();
	void RebuildTree();
	void RememberSelection();
	void SelectItem(TSharedPtr<FVoxelAssetTreeItem> InItem, ESelectInfo::Type InSelectInfo);
	void PrepareOperation(EVoxelAssetEdit InType);
	bool IsPartFieldVisible(FName InName) const;
	bool IsOperationPropertyVisible(const FPropertyAndParent& InProperty) const;
	void FinishOperationParameters(const FPropertyChangedEvent& InEvent);
	FReply ApplyOperation();
	void CreatePart();
	void CreateBone();
	void CreateClip();
	void DeleteSelection();
	void DuplicateSelection();
	void CopySelection();
	void PasteSelection();
	void ToggleLock();
	void SelectConnected();
	void SetKey();
	void RemoveKey();
	void MoveKeys(bool bInCopy);
	void SavePose();
	void SetFrame(double InFrame);
	void AdvancePreview(float InDeltaSeconds);
	void TogglePlayback();
	void Validate();
	void Build();
	void ImportSkeleton();
	void ImportSequence();
	void ExportJson();
	void ImportJson();
	void RestoreRecovery();
	void Report(const FString& InMessage);
	void Report(const FText& InMessage);
	void SaveRecovery();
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
	void AppendBrush(const FIntVector& InCell);
	void StageStroke(bool bInFinal = false);
	void HandleObjectChanged(UObject* InObject, FPropertyChangedEvent& InEvent);
	void PollEdits();
	void CancelEdits();
	bool Tick(float InDeltaSeconds);

private:
	TObjectPtr<UVoxelAsset> Asset = nullptr;
	TObjectPtr<UVoxelAssetOperation> Operation = nullptr;
	TObjectPtr<USkeleton> SkeletonImport = nullptr;
	TObjectPtr<UAnimSequence> SequenceImport = nullptr;
	TSharedPtr<IDetailsView> Details;
	TSharedPtr<SVoxelAssetViewport> ViewportWidget;
	TSharedPtr<STreeView<TSharedPtr<FVoxelAssetTreeItem>>> Tree;
	TSharedPtr<SComboBox<TSharedPtr<FVoxelAssetTreeItem>>> ClipPicker;
	TSharedPtr<SComboBox<TSharedPtr<FVoxelAssetTreeItem>>> PalettePicker;
	TSharedPtr<SWidget> ExtensionWidget;
	TSharedPtr<SWidget> AIWidget;
	TSharedPtr<SEditableTextBox> JsonPath;
	bool bCompressSnapshotExport = false;
	TArray<TSharedPtr<FVoxelAssetTreeItem>> Roots;
	TSet<FString> ExpandedTreeItems;
	bool bTreeExpansionInitialized = false;
	bool bTreeWasSearching = false;
	TArray<TSharedPtr<FVoxelAssetTreeItem>> ClipOptions;
	TArray<TSharedPtr<FVoxelAssetTreeItem>> PaletteOptions;
	TArray<FIntVector> Selection;
	TArray<FIntVector> PreferredSelection;
	FGuid PreferredSelectionPart;
	TOptional<FVoxelAssetData> Candidate;
	FName CandidateOwner;
	FGuid CandidateSourceRevision;
	EVoxelAssetTreeKind SelectedKind = EVoxelAssetTreeKind::None;
	FGuid SelectedId;
	FGuid SelectedPart;
	FGuid SelectedBone;
	FGuid SelectedClip;
	FGuid SelectedPalette;
	EVoxelAssetTool Tool = EVoxelAssetTool::Select;
	int32 BrushRadius = 0;
	float WeightTarget = 1.0f;
	float WeightStrength = 0.25f;
	bool bShowWeights = false;
	bool bBoneWidget = false;
	FGuid BoneWidgetRevision;
	FGuid BoneWidgetBone;
	FGuid BoneWidgetClip;
	FTransform BoneWidgetTransform;
	FTransform BoneWidgetParent;
	FVoxelAssetEdit BoneWidgetEdit;
	TOptional<FVoxelAssetData> BoneWidgetCandidate;
	TMap<FIntVector, float> StrokeWeightFalloff;
	int32 PlaneAxis = 2;
	int32 PlaneCoordinate = 0;
	int32 KeyFirst = 0;
	int32 KeyLast = 0;
	int32 KeyOffset = 1;
	double CurrentFrame = 0.0;
	bool bPlaying = false;
	bool bBuilding = false;
	bool bAnimationPreview = false;
	bool bRefreshing = false;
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
	FDelegateHandle DetailsChangedHandle;
	FTSTicker::FDelegateHandle TickHandle;
	TSharedPtr<FVoxelAssetEditTask, ESPMode::ThreadSafe> EditTask;
};

WHFRAMEWORKEDITOR_API void RegisterVoxelAssetEditor();
WHFRAMEWORKEDITOR_API void UnregisterVoxelAssetEditor();
