#include "Voxel/Authoring/SVoxelAssetGeometryTools.h"

#include "Async/Async.h"
#include "Asset/Authoring/AssetAuthoringPreviewScene.h"
#include "Asset/Authoring/SAssetAuthoringDetailsPanel.h"
#include "Asset/Authoring/AssetAuthoringToolPanels.h"
#include "Asset/Authoring/SAssetMeshLODViewport.h"
#include "AssetCompilingManager.h"
#include "Editor.h"
#include "IDetailsView.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Voxel/Authoring/SVoxelAssetViewport.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetGeometryTools.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "VoxelAssetGeometryTools"

struct FVoxelAssetGeometryTask
{
	TAtomic<bool> bDone = false;
	TFuture<void> Future;
	FVoxelAssetData Source;
	FVoxelAssetData Candidate;
	FGuid Revision;
	int32 MaximumCells = 8;
	int32 ExpectedInstances = 1;
	int32 TriangleBudget = 0;
	int32 SectionBudget = 0;
	int32 Removed = 0;
	bool bRepair = false;
	bool bSuccess = false;
	FVoxelAssetGeometryReport Report;
	FString Error;
};

void SVoxelAssetGeometryTools::Construct(const FArguments& InArgs)
{
	Asset = InArgs._Asset;
	OnSourceChanged = InArgs._OnSourceChanged;
	Options.Reset(NewObject<UVoxelAssetGeometryOptions>(GetTransientPackage(), NAME_None, RF_Transient));
	if (const UVoxelAsset* Source = Asset.Get())
	{
		Options->LOD = Source->Data.LOD;
		OptionsRevision = Source->Revision;
	}
	const TSharedRef<IDetailsView> Details = SAssetAuthoringDetailsPanel::CreateLODSettingsView(*Options);
	ChildSlot
	[
		SNew(SAssetAuthoringGeometryPanel)
		.Options(Details)
		.Source(AssetAuthoringPreviewScene::MakeViewportPanel(
			SAssignNew(Before, SVoxelAssetViewport),
			TAttribute<FText>::CreateLambda([this] { return SourceSummary; })))
		.Comparison(
			SAssignNew(Comparison, SWidgetSwitcher)
			+ SWidgetSwitcher::Slot()[SAssignNew(BuiltPreview, SAssetMeshLODComparison)]
			+ SWidgetSwitcher::Slot()[SAssignNew(After, SVoxelAssetViewport)]
		)
		.Actions(
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[SNew(SButton).Text(LOCTEXT("Analyze", "Analyze")).OnClicked(this, &SVoxelAssetGeometryTools::Analyze, false)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[SNew(SButton).Text(LOCTEXT("Repair", "Create Cleanup Candidate")).OnClicked(this, &SVoxelAssetGeometryTools::Analyze, true)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[SNew(SButton).Text(LOCTEXT("Accept", "Accept")).IsEnabled_Lambda([this]() { return Candidate.IsSet() && !Task; }).OnClicked(this, &SVoxelAssetGeometryTools::Accept)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[SNew(SButton).Text(LOCTEXT("Discard", "Discard")).OnClicked(this, &SVoxelAssetGeometryTools::Discard)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[SNew(SButton).Text(LOCTEXT("DraftLODs", "Preview Draft LODs"))
				.IsEnabled_Lambda([this] { return Asset.IsValid() && !Task; }).OnClicked(this, &SVoxelAssetGeometryTools::PreviewDraftLODs)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[SNew(SButton).Text(LOCTEXT("InspectLODs", "Inspect Built LODs"))
				.IsEnabled_Lambda([this] { return GetBuiltMeshPath().IsValid(); }).OnClicked(this, &SVoxelAssetGeometryTools::InspectBuiltLODs)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[SNew(SButton).Text(LOCTEXT("OpenBuiltMesh", "Open Built Mesh"))
				.IsEnabled_Lambda([this] { return GEditor && GetBuiltMeshPath().IsValid(); }).OnClicked(this, &SVoxelAssetGeometryTools::OpenBuiltMesh)]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[SNew(SButton).Text(LOCTEXT("LOD", "Apply LOD Settings"))
				.IsEnabled_Lambda([this] { return Asset.IsValid() && !Task && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor; })
				.OnClicked(this, &SVoxelAssetGeometryTools::ApplyLOD)]
		)
		.Status_Lambda([this] { return Status; })
	];
	Before->LinkLODComparisonCamera(BuiltPreview->GetViewport());
	Status = LOCTEXT("Initial", "Build the asset to inspect its LODs. Analyze or create a cleanup candidate for the entire source.");
	Refresh();
	if (GetBuiltMeshPath().IsValid()) InspectBuiltLODs();
}

SVoxelAssetGeometryTools::~SVoxelAssetGeometryTools()
{
	// 工作只持有冻结值数据，不回调 Widget/UObject；关闭窗口后可自然结束。
	Task.Reset();
}

void SVoxelAssetGeometryTools::Refresh()
{
	if (const UVoxelAsset* Source = Asset.Get(); Source && Before)
	{
		Before->SetData(Source->Data);
		if (After)
		{
			After->SetData(Candidate.IsSet() ? Candidate.GetValue() : Source->Data);
		}
	}
}

FReply SVoxelAssetGeometryTools::Analyze(bool bInRepair)
{
	const UVoxelAsset* Source = Asset.Get();
	if (!Source || Task)
	{
		return FReply::Handled();
	}
	Candidate.Reset();
	Task = MakeShared<FVoxelAssetGeometryTask, ESPMode::ThreadSafe>();
	Task->Source = Source->Data;
	Task->Revision = Source->Revision;
	Task->MaximumCells = Options->MaximumIslandCells;
	Task->bRepair = bInRepair;
	const TSharedRef<FVoxelAssetGeometryTask, ESPMode::ThreadSafe> Work = Task.ToSharedRef();
	const FVoxelAssetLOD& DraftLOD = Options->LOD;
	Task->ExpectedInstances = DraftLOD.ExpectedInstances;
	Task->TriangleBudget = DraftLOD.TriangleBudget;
	Task->SectionBudget = DraftLOD.SectionBudget;
	Work->Future = Async(EAsyncExecution::ThreadPool, [Work]()
	{
		FVoxelAssetData& Source = Work->Source;
		FVoxelAssetLOD& LOD = Source.LOD;
		const FVoxelAssetLOD Original = LOD;
		LOD.ExpectedInstances = Work->ExpectedInstances;
		LOD.TriangleBudget = Work->TriangleBudget;
		LOD.SectionBudget = Work->SectionBudget;
		Work->bSuccess = FVoxelAssetGeometryTools::Analyze(Source, Work->Report, Work->Error);
		LOD = Original;
		if (Work->bSuccess && Work->bRepair)
		{
			Work->bSuccess = FVoxelAssetGeometryTools::StageIslandRemoval(Work->Source, FGuid(), Work->MaximumCells, Work->Candidate, Work->Removed, Work->Error);
		}
		Work->bDone.Store(true);
	});
	Status = LOCTEXT("Working", "Analyzing a source snapshot. The asset has not changed.");
	return FReply::Handled();
}

void SVoxelAssetGeometryTools::Tick(const FGeometry& InGeometry, double InTime, float InDeltaTime)
{
	SCompoundWidget::Tick(InGeometry, InTime, InDeltaTime);
	if (!Task || !Task->bDone.Load() || !Task->Future.IsReady())
	{
		return;
	}
	if (!Asset.IsValid() || Asset->Revision != Task->Revision)
	{
		Status = LOCTEXT("Stale", "The source changed. The result was discarded; analyze again.");
	}
	else if (!Task->bSuccess)
	{
		Status = FText::FromString(Task->Error);
	}
	else
	{
		const FVoxelAssetGeometryReport& Report = Task->Report;
		SourceSummary = FText::Format(LOCTEXT("SourceStats", "{0} triangles  ·  {1} vertices"),
			FText::AsNumber(Report.Triangles), FText::AsNumber(Report.Vertices));
		Status = FText::FromString(Report.Summary);
		if (Task->bRepair)
		{
			Candidate = MoveTemp(Task->Candidate);
			CandidateRevision = Task->Revision;
			Comparison->SetActiveWidgetIndex(1);
			Status = FText::FromString(Task->Report.Summary + FString::Printf(TEXT("\nCandidate removes %d cells. Review the preview before accepting; the source has not changed."), Task->Removed));
		}
	}
	Task.Reset();
	Refresh();
}

FReply SVoxelAssetGeometryTools::Accept()
{
	if (!Asset.IsValid() || Task || !Candidate.IsSet())
	{
		return FReply::Handled();
	}
	FString Error;
	if (!FVoxelAssetEditing::Commit(*Asset.Get(), CandidateRevision, Candidate.GetValue(), LOCTEXT("RepairTransaction", "Clean Up Mesh Geometry"), Error))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	Candidate.Reset();
	Comparison->SetActiveWidgetIndex(0);
	OptionsRevision = Asset->Revision;
	Status = FVoxelAssetEditing::SaveRecovery(*Asset.Get(), Error) ? LOCTEXT("Applied", "Cleanup applied. Rebuild affected products and save the source.") : FText::FromString(Error);
	OnSourceChanged.ExecuteIfBound();
	Refresh();
	return FReply::Handled();
}

FReply SVoxelAssetGeometryTools::ApplyLOD()
{
	if (!Asset.IsValid() || Task || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return FReply::Handled();
	}
	if (Asset->Revision != OptionsRevision)
	{
		Status = LOCTEXT("StaleOptions", "The source changed elsewhere. Reopen this window before editing LOD settings.");
		return FReply::Handled();
	}
	FString Error;
	if (!FVoxelAssetGeometryTools::ValidateLOD(Options->LOD, Error))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	FVoxelAssetData Updated = Asset->Data;
	Updated.LOD = Options->LOD;
	if (!FVoxelAssetEditing::Commit(*Asset.Get(), Asset->Revision, Updated, LOCTEXT("LODTransaction", "Edit Voxel LOD Settings"), Error))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	Candidate.Reset();
	Comparison->SetActiveWidgetIndex(0);
	OptionsRevision = Asset->Revision;
	Status = FVoxelAssetEditing::SaveRecovery(*Asset.Get(), Error) ? LOCTEXT("LODApplied", "LOD settings applied to the source. Rebuild to generate products.") : FText::FromString(Error);
	OnSourceChanged.ExecuteIfBound();
	Refresh();
	return FReply::Handled();
}

FReply SVoxelAssetGeometryTools::Discard()
{
	if (!Task)
	{
		Candidate.Reset();
		Refresh();
		Comparison->SetActiveWidgetIndex(0);
		Status = LOCTEXT("Discarded", "Candidate discarded. The source was not changed.");
	}
	return FReply::Handled();
}

FSoftObjectPath SVoxelAssetGeometryTools::GetBuiltMeshPath() const
{
	const UVoxelAsset* Source = Asset.Get();
	if (!Source || !Source->LastBuild.IsSavedFor(Source->Data.Id))
	{
		return {};
	}
	const FVoxelAssetBuild& Build = Source->LastBuild;
	const FVoxelAssetProduct* Product = Build.FindProduct(Source->Data.Id, TEXT("SkeletalMesh"));
	if (!Product)
	{
		Product = Build.FindProduct(Source->Data.Id, TEXT("CombinedStaticMesh"));
	}
	if (!Product)
	{
		Product = Build.FindProduct(Source->Data.Id, TEXT("StaticMesh"));
	}
	return Product ? Product->Asset : FSoftObjectPath();
}

FReply SVoxelAssetGeometryTools::InspectBuiltLODs()
{
	UObject* Product = GetBuiltMeshPath().TryLoad();
	if (Product)
	{
		const TArray<UObject*> MeshObjects{Product};
		FAssetCompilingManager::Get().FinishCompilationForObjects(MeshObjects);
	}
	if (!BuiltPreview->SetMesh(Product, LOCTEXT("LastBuild", "Last Build"), BuiltPreview->GetLevel(), false))
	{
		Status = LOCTEXT("MissingBuiltLOD", "The saved mesh has no readable render LODs.");
		return FReply::Handled();
	}
	Comparison->SetActiveWidgetIndex(0);
	Status = LOCTEXT("Inspecting", "Showing the current source and the last saved build of the whole asset.");
	return FReply::Handled();
}

FReply SVoxelAssetGeometryTools::PreviewDraftLODs()
{
	if (!Asset.IsValid() || Task) return FReply::Handled();
	FVoxelAssetData Draft = Asset->Data;
	Draft.LOD = Options->LOD;
	FString Error;
	UObject* Mesh = FVoxelAssetBaker::CreateLODPreview(Draft, Error);
	if (Mesh && BuiltPreview->SetMesh(Mesh, LOCTEXT("Draft", "Draft"), FMath::Max(1, BuiltPreview->GetLevel()), false))
	{
		Comparison->SetActiveWidgetIndex(0);
		Status = LOCTEXT("WholePreview", "Previewing draft LODs for the whole asset.");
	}
	else
	{
		Status = Error.IsEmpty() ? LOCTEXT("DraftFailed", "Could not create the draft LODs.") : FText::FromString(Error);
	}
	return FReply::Handled();
}

FReply SVoxelAssetGeometryTools::OpenBuiltMesh()
{
	UObject* Mesh = GetBuiltMeshPath().TryLoad();
	UAssetEditorSubsystem* Editors = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	if (Mesh && Editors) Editors->OpenEditorForAsset(Mesh);
	return FReply::Handled();
}

void SVoxelAssetGeometryTools::Open(UVoxelAsset& InAsset, FSimpleDelegate InOnSourceChanged)
{
	SAssetAuthoringGeometryPanel::Open(SNew(SVoxelAssetGeometryTools).Asset(&InAsset).OnSourceChanged(InOnSourceChanged));
}

#undef LOCTEXT_NAMESPACE
