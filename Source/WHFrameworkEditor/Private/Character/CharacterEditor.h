#pragma once

#include "Toolkits/AssetEditorToolkit.h"
#include "EditorUndoClient.h"
#include "UObject/StrongObjectPtr.h"

class UCharacterAsset;
class UStaticMesh;
class FAssetSkinWeightStroke;
class FPrimitiveDrawInterface;
class SCharacterGenerationPanel;
class SCharacterOutliner;
class SCharacterViewport;
class SAssetAnimationTimelinePanel;
class SAssetAuthoringDetailsPanel;
class SAssetSourceImagePreview;
class FToolBarBuilder;
class IDetailsView;
class IStructureDetailsView;
class FStructOnScope;
struct FAnimationAuthoringClip;
struct FAnimationAuthoringKey;
struct FAnimationAuthoringRig;
struct FCharacterGenerationSettings;
struct FCharacterSourceBone;
struct FCharacterPreparedImport;
struct FAssetSourceTexture;
struct FCharacterOutlinerItemKey;
struct FCharacterOutlinerItemState;
struct FVoxelAssetSocket;
struct FAssetViewportTransform;
enum class ECharacterOutlinerAttachment : uint8;

enum class ECharacterAuthoringMode : uint8
{
	None,
	Select,
	Weights
};

class FCharacterEditor : public FAssetEditorToolkit, public FEditorUndoClient
{
public:
	FCharacterEditor();
	virtual ~FCharacterEditor() override;
	void Open(UCharacterAsset& InSource, EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& Host);
	bool RefreshAfterModelImport(const FString& Report);
	void RefreshAfterAnimationImport(const FString& Filename, const FString& Report, bool bSelectImportedClip);

	virtual FName GetToolkitFName() const override { return TEXT("CharacterEditor"); }
	virtual FText GetBaseToolkitName() const override;
	virtual FString GetWorldCentricTabPrefix() const override { return TEXT("Character"); }
	virtual FLinearColor GetWorldCentricTabColorScale() const override { return FLinearColor(0.34f, 0.52f, 0.7f); }
	virtual void RegisterTabSpawners(const TSharedRef<FTabManager>& Manager) override;
	virtual void UnregisterTabSpawners(const TSharedRef<FTabManager>& Manager) override;
	virtual void PostUndo(bool bSuccess) override;
	void RefreshSourceMaterialImage(FGuid MaterialId, bool bBaseColorChanged);
	void RefreshAfterMaterialImport() { Refresh(); }
	void RefreshSourceMeshMaterial();
	virtual void PostRedo(bool bSuccess) override;
	virtual bool MatchesContext(const FTransactionContext& InContext,
		const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjects) const override;

private:
	TSharedRef<SDockTab> SpawnTab(FName Tab);
	void ExtendToolbar(FToolBarBuilder& Builder);
	void OpenGeometryTools();
	TSharedRef<SWidget> MakeTransferMenu();
	bool CanExportBuiltProduct(bool bAnimation) const;
	void ExportBuiltProduct(bool bAnimation);
	bool CanExportSelectedImage() const;
	void ExportSelectedImage();
	TSharedRef<SWidget> MakeModeMenu();
	TSharedRef<SWidget> MakeModeTools();
	TSharedRef<SWidget> MakeDetails();
	TSharedRef<SWidget> MakeSelectionDetails();
	void RefreshSelectionDetails();
	TSharedPtr<FStructOnScope> ReadObjectDetails() const;
	void ApplyObjectDetails();
	bool CanEditObjectDetails() const;
	void RegisterObjectReferencePicker(IDetailsView& Details);
	bool CanEditObjectReference(FName Property, FGuid Owner) const;
	bool SetObjectReference(FName Property, FGuid Owner, FGuid Reference);
	void SelectRigAttachment(ECharacterOutlinerAttachment Kind, FGuid Id);
	void AddRigAttachment(ECharacterOutlinerAttachment Kind);
	void RemoveRigAttachment(ECharacterOutlinerAttachment Kind, FGuid Id);
	TSharedPtr<FStructOnScope> ReadRigAttachmentDetails() const;
	FName ReadRigAttachmentName() const;
	void ApplyRigAttachmentDetails();
	void RefreshUsedPose();
	void ToggleUsedPose(FGuid Id);
	void ImportPoseFromAnimation(FGuid Id);
	FGuid UsedPose;
	TWeakPtr<class SWindow> PoseFramePicker;
	FText GetSelectionHeading() const;
	FText GetViewportSummary() const;
	TSharedRef<SWidget> MakeTimelinePanel();
	void RefreshSourcePanels();
	void RefreshBuildReferences(bool bReuseSavedStatus = false);
	void AddReferenceImage();
	void RemoveReferenceImage(int32 Index);
	void SelectImage(bool bReferenceImage, int32 Index);
	void SelectMaterial(int32 Index);
	const FAssetSourceTexture* GetSelectedImage() const;
	FCharacterOutlinerItemState ReadOutlinerItemState(const FCharacterOutlinerItemKey& Item) const;
	void SetOutlinerItemVisibility(const FCharacterOutlinerItemKey& Item, bool bVisible);
	bool RenameOutlinerItem(const FCharacterOutlinerItemKey& Item, FName Name, FText& Error, bool bCommit);
	void CommitObjectEdit(const FText& Description, TFunction<void(UCharacterAsset&)> Apply, TFunction<void(UCharacterAsset&)> Revert);
	bool IsRigAttachmentLocked(ECharacterOutlinerAttachment Kind, FGuid Id) const;
	void RefreshImagePreview();
	void RefreshMaterialPreview(const TSet<int32>& Slots);
	void SelectMeshObject(FGuid Id);
	void SelectMeshPart(FGuid Id);
	void RefreshPartVisibility();
	void SelectMeshUnderCursor(const FVector& Origin, const FVector& Direction);
	bool SelectBoneUnderCursor(const FVector& Origin, const FVector& Direction);
	void SelectBone(FName Name);
	bool Refresh(FString* OutPreviewError = nullptr);
	void OpenSourceImport(bool bAnimation);
	void TransferSourcePackage(bool bImport);
	void Import(const FString& Filename);
	bool CanGenerateModel() const;
	bool PreviewGeneratedModel(const FString& Filename, const FCharacterGenerationSettings& Settings, FString& OutError);
	bool ApplyGeneratedModel(FString& OutError);
	void DiscardGeneratedModel();
	void ImportAnimation(FString Filename);
	void OpenAnimationImport();
	void Build();
	void CleanUpBuildOutputs();
	void Validate();
	void CreateAnimation();
	void RemoveAnimation(FGuid Id);
	bool CanCreateAnimation() const;
	void EditAnimationKey(bool bRemove);
	bool ReadAnimationKey(FAnimationAuthoringKey& Key) const;
	void OpenAnimationKeyDetails();
	void OnAnimationDetailsEdited();
	TSharedPtr<FStructOnScope> ReadClipDetails() const;
	bool ApplyClipDetails();
	void AutoBindUnweightedVertices();
	void SelectAnimation(FGuid Clip, bool bReload = false);
	void SelectAnimationInOutliner(FGuid Clip);
	const FAnimationAuthoringClip* GetActiveAnimation() const;
	const FCharacterSourceBone* GetSelectedBone() const;
	double GetAnimationFrame() const;
	void AdvanceAnimation(float DeltaSeconds);
	void ScrubAnimation(double Frame);
	bool CommitAnimation(const FAnimationAuthoringClip& Clip, const FGuid& Revision, const FText& Description);
	void LoadAnimationPreview(double Frame, bool bPlay);
	bool ApplyPreviewPose(const FAnimationAuthoringClip& Clip, double Frame);
	void SetAuthoringMode(ECharacterAuthoringMode InMode);
	FText GetAuthoringModeLabel() const;
	bool BeginViewportInteraction(const FVector& Origin, const FVector& Direction, bool bErase);
	void ContinueViewportInteraction(const FVector& Origin, const FVector& Direction);
	void EndViewportInteraction(bool bCancel);
	TOptional<FTransform> GetViewportSocketTransform(const FVoxelAssetSocket& Socket) const;
	TOptional<FAssetViewportTransform> ReadViewportTransform() const;
	void CommitViewportTransform(FGuid Id, const FTransform& Local);
	void DrawViewportOverlay(FPrimitiveDrawInterface& Draw) const;
	void RefreshViewportWeights();
	void UpdateReferencePose();
	void AddBone();
	bool CanAddBone() const;
	UCharacterAsset* Source = nullptr;
	mutable bool bUndoRedoSocketEdit = false;
	TSharedPtr<SCharacterViewport> Viewport;
	TSharedPtr<SCharacterGenerationPanel> GenerationPanel;
	TUniquePtr<FCharacterPreparedImport> GeneratedImport;
	TStrongObjectPtr<UStaticMesh> GeneratedPreviewMesh;
	TSharedPtr<SCharacterOutliner> Outliner;
	TSharedPtr<SAssetAnimationTimelinePanel> TimelinePanel;
	TWeakPtr<IDetailsView> AssetDetails;
	TSharedPtr<class FAssetBuildReferenceStatus> BuildReferenceStatus;
	bool bInitializing = false;
	FDelegateHandle SourcePackageDirtyHandle;
	TSharedPtr<IStructureDetailsView> SelectionDetails;
	TWeakPtr<SAssetAuthoringDetailsPanel> SelectionDetailsPanel;
	TSharedPtr<SAssetSourceImagePreview> ImagePreview;
	int32 SelectedImageIndex = INDEX_NONE;
	int32 SelectedMaterialIndex = INDEX_NONE;
	bool bSelectedImageIsReference = false;
	TSharedPtr<FStructOnScope> AnimationDetailsData;
	TSharedPtr<FStructOnScope> RigAttachmentDetailsData;
	TSharedPtr<FStructOnScope> ObjectDetailsData;
	ECharacterOutlinerAttachment SelectedAttachmentKind{};
	FGuid SelectedAttachment;
	bool bApplyingAnimationDetails = false;
	bool bEditingAnimationKey = false;
	FGuid ActiveAnimation;
	FGuid AnimationLayer;
	FGuid AnimationRevision = FGuid::NewGuid();
	FGuid SelectedMeshPart;
	bool bSoloSelectedPart = false;
	FName SelectedMeshPartName;
	FBox SelectedMeshBounds{ForceInit};
	int32 SelectedMeshFaces = 0;
	TUniquePtr<FAssetSkinWeightStroke> WeightStroke;
	TArray<FTransform> ReferencePose;
	TArray<TPair<FVector, FLinearColor>> ViewportWeights;
	ECharacterAuthoringMode AuthoringMode = ECharacterAuthoringMode::Select;
	double PreviewFrame = 0.0;
	TUniquePtr<FAnimationAuthoringRig> PreviewRig;
	TArray<FTransform> PreviewLocalPose;
	TArray<FTransform> PreviewComponentPose;
	float PlaybackRate = 1.0f;
	bool bPlayingAnimation = false;
	float WeightRadius = 5.0f;
	float WeightStrength = 0.35f;
	FName SelectedBone;
	FText Status;
};
