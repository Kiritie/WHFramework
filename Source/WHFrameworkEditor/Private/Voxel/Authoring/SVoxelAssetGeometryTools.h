#pragma once

#include "Widgets/SCompoundWidget.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "SVoxelAssetGeometryTools.generated.h"

class UVoxelAsset;
class SVoxelAssetViewport;
class SAssetMeshLODComparison;
class SWidgetSwitcher;
struct FVoxelAssetGeometryTask;

UCLASS()
class UVoxelAssetGeometryOptions : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Cleanup", meta = (ClampMin = "1", ClampMax = "500000"))
	int32 MaximumIslandCells = 8;

	UPROPERTY(EditAnywhere, Category = "LOD")
	FVoxelAssetLOD LOD;
};

class SVoxelAssetGeometryTools final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVoxelAssetGeometryTools) {}
		SLATE_ARGUMENT(UVoxelAsset*, Asset)
		SLATE_EVENT(FSimpleDelegate, OnSourceChanged)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SVoxelAssetGeometryTools() override;
	virtual void Tick(const FGeometry& InGeometry, double InTime, float InDeltaTime) override;
	static void Open(UVoxelAsset& InAsset, FSimpleDelegate InOnSourceChanged);

private:
	FReply Analyze(bool bInRepair);
	FReply Accept();
	FReply ApplyLOD();
	FReply Discard();
	FReply InspectBuiltLODs();
	FReply PreviewDraftLODs();
	FReply OpenBuiltMesh();
	FSoftObjectPath GetBuiltMeshPath() const;
	void Refresh();

	TWeakObjectPtr<UVoxelAsset> Asset;
	TStrongObjectPtr<UVoxelAssetGeometryOptions> Options;
	TSharedPtr<SVoxelAssetViewport> Before;
	TSharedPtr<SVoxelAssetViewport> After;
	TSharedPtr<SAssetMeshLODComparison> BuiltPreview;
	TSharedPtr<SWidgetSwitcher> Comparison;
	TSharedPtr<FVoxelAssetGeometryTask, ESPMode::ThreadSafe> Task;
	TOptional<FVoxelAssetData> Candidate;
	FGuid CandidateRevision;
	FGuid OptionsRevision;
	FSimpleDelegate OnSourceChanged;
	FText Status;
	FText SourceSummary;
};
