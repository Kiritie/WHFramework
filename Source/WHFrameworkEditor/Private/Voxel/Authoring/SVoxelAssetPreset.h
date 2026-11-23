#pragma once

#include "CoreMinimal.h"
#include "EditorUndoClient.h"
#include "Framework/Commands/UIAction.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAssetPublication.h"
#include "Voxel/Authoring/VoxelAssetPreviewDelegates.h"
#include "Widgets/SCompoundWidget.h"
#include "SVoxelAssetPreset.generated.h"

class IDetailsView;
class UVoxelAsset;
class UVoxelAssetPreset;
class SVoxelPresetPartOptions;
struct FPropertyAndParent;

UCLASS()
class UVoxelAssetPresetOptions : public UObject
{
	GENERATED_BODY()

public:
	UFUNCTION()
	TArray<UClass*> GetPublicationAssetClasses() const;

	UPROPERTY(EditAnywhere, Category = "Preset")
	TSoftObjectPtr<UVoxelAssetPreset> Preset;

	UPROPERTY(EditAnywhere, Category = "Preset")
	TMap<FName, FLinearColor> Colors;

	UPROPERTY()
	FVoxelAssetPublicationSettings Publication;
};

class SVoxelAssetPreset : public SCompoundWidget, public FEditorUndoClient
{
public:
	SLATE_BEGIN_ARGS(SVoxelAssetPreset) {}
		SLATE_ARGUMENT(UVoxelAsset*, Asset)
		SLATE_EVENT(FSimpleDelegate, OnSourceChanged)
		SLATE_EVENT(FOnVoxelCandidatePreview, OnPreviewPreset)
		SLATE_EVENT(FCanExecuteAction, CanEditAsset)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SVoxelAssetPreset() override;
	virtual void PostUndo(bool bSuccess) override;
	virtual void PostRedo(bool bSuccess) override;

private:
	friend class FVoxelAssetPublicationUndoTest;
	friend class FVoxelAssetPresetCurrentOptionsTest;
	void HandleChanged(UObject* InObject, FPropertyChangedEvent& InEvent);
	void RefreshPresetOptions(bool bPreserveChoices);
	void RefreshBuildReferences();
	bool SynchronizeCurrentOptions();
	bool IsPropertyVisible(const FPropertyAndParent& InProperty) const;
	FReply Apply();
	FReply ApplyParameters();
	FReply CreatePreset();
	FReply Preview();
	FReply PreviewModel(bool bUseCurrentSource);
	FReply ClearPreview();
	FReply ApplyPublication();
	FReply ReloadPublication();
	FReply Publish();
	bool HasPendingPublication() const;
	bool CanEdit() const;

	TWeakObjectPtr<UVoxelAsset> Asset;
	TStrongObjectPtr<UVoxelAssetPresetOptions> Options;
	TSharedPtr<IDetailsView> Details;
	TSharedPtr<SVoxelPresetPartOptions> PartOptions;
	TSoftObjectPtr<UVoxelAssetPreset> SelectedPreset;
	TMap<FName, FLinearColor> SynchronizedColors;
	TMap<FName, FName> SynchronizedPartChoices;
	FGuid SynchronizedRevision;
	FOnVoxelCandidatePreview OnPreviewPreset;
	FCanExecuteAction CanEditAsset;
	bool bApplyToCurrentModel = false;
	FVoxelAssetPublicationSettings LoadedPublication;
	FSimpleDelegate OnSourceChanged;
	FDelegateHandle ChangedHandle;
	FText Status;
};
