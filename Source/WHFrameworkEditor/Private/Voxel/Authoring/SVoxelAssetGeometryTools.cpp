#include "Voxel/Authoring/SVoxelAssetGeometryTools.h"

#include "Async/Async.h"
#include "Framework/Application/SlateApplication.h"
#include "IDetailsView.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "PropertyEditorDelegates.h"
#include "Voxel/Authoring/SVoxelAssetViewport.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetGeometryTools.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VoxelAssetGeometryTools"

struct FVoxelAssetGeometryTask
{
	TAtomic<bool> bDone = false;
	TFuture<void> Future;
	FVoxelAssetData Source;
	FVoxelAssetData Candidate;
	FGuid Revision;
	FGuid Part;
	int32 MaximumCells = 8;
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
		for (const FVoxelAssetPart& Part : Source->Data.Parts)
		{
			PartChoices.Add(MakeShared<FGuid>(Part.Id));
		}
		if (!Source->Data.Parts.IsEmpty())
		{
			Options->Part = Source->Data.Parts[0].Id;
		}
	}
	FDetailsViewArgs Args;
	Args.bHideSelectionTip = true;
	TSharedRef<IDetailsView> Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(Args);
	if (Asset.IsValid() && Asset->GetRenderMode() == EVoxelAssetRenderMode::LowPoly)
	{
		Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& InProperty)
		{
			const FName Name = InProperty.Property.GetFName();
			return Name != GET_MEMBER_NAME_CHECKED(UVoxelAssetGeometryOptions, Part) &&
				Name != GET_MEMBER_NAME_CHECKED(UVoxelAssetGeometryOptions, MaximumIslandCells);
		}));
		Details->SetObject(Options.Get());
		ChildSlot
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().FillHeight(1)
			[
				SNew(SSplitter)
				+ SSplitter::Slot().Value(0.35f)[Details]
				+ SSplitter::Slot().Value(0.65f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("SourceLOD0", "Source (LOD 0)"))]
					+ SVerticalBox::Slot().FillHeight(1)[SAssignNew(Before, SVoxelAssetViewport)]
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[SNew(SButton).Text(LOCTEXT("LOD", "Apply LOD Settings")).OnClicked(this, &SVoxelAssetGeometryTools::ApplyLOD)]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this] { return Status; })]
		];
		Status = LOCTEXT("LowPolyLODInitial", "Optional static LODs are generated on the next build. LOD0 uses the imported surface.");
		Refresh();
		return;
	}
	Details->SetObject(Options.Get());
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SComboBox<TSharedPtr<FGuid>>)
			.OptionsSource(&PartChoices)
			.OnGenerateWidget_Lambda([this](TSharedPtr<FGuid> InPart)
			{
				const FVoxelAssetPart* Part = Asset.IsValid() && InPart ? Asset->Data.Parts.FindByPredicate([&InPart](const FVoxelAssetPart& InEntry) { return InEntry.Id == *InPart; }) : nullptr;
				return SNew(STextBlock).Text(Part ? FText::FromName(Part->Name) : LOCTEXT("MissingPart", "Missing Part"));
			})
			.OnSelectionChanged_Lambda([this](TSharedPtr<FGuid> InPart, ESelectInfo::Type InSelectInfo)
			{
				if (InPart)
				{
					Options->Part = *InPart;
				}
			})
			[
				SNew(STextBlock).Text_Lambda([this]()
				{
					const FVoxelAssetPart* Part = Asset.IsValid() ? Asset->Data.Parts.FindByPredicate([this](const FVoxelAssetPart& InEntry) { return InEntry.Id == Options->Part; }) : nullptr;
					return Part ? FText::FromName(Part->Name) : LOCTEXT("ChoosePart", "Select Part");
				})
			]
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[
			SNew(SSplitter)
			+ SSplitter::Slot().Value(0.3f)[Details]
			+ SSplitter::Slot().Value(0.35f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("Before", "Source"))]
				+ SVerticalBox::Slot().FillHeight(1)[SAssignNew(Before, SVoxelAssetViewport)]
			]
			+ SSplitter::Slot().Value(0.35f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("After", "Candidate"))]
				+ SVerticalBox::Slot().FillHeight(1)[SAssignNew(After, SVoxelAssetViewport)]
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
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
			[SNew(SButton).Text(LOCTEXT("LOD", "Apply LOD Settings")).IsEnabled_Lambda([this]() { return !Task; }).OnClicked(this, &SVoxelAssetGeometryTools::ApplyLOD)]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]() { return Status; })]
	];
	Status = LOCTEXT("Initial", "Analyze the selected part before creating a cleanup candidate. Its largest connected component is retained. Static LODs are generated on the next build.");
	Refresh();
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
		Before->SetData(Source->Data, Source->GetRenderMode());
		if (After)
		{
			After->SetData(Candidate.IsSet() ? Candidate.GetValue() : Source->Data, Source->GetRenderMode());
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
	Task->Part = Options->Part;
	Task->MaximumCells = Options->MaximumIslandCells;
	Task->bRepair = bInRepair;
	const TSharedRef<FVoxelAssetGeometryTask, ESPMode::ThreadSafe> Work = Task.ToSharedRef();
	Work->Future = Async(EAsyncExecution::ThreadPool, [Work]()
	{
		Work->bSuccess = FVoxelAssetGeometryTools::Analyze(Work->Source, Work->Report, Work->Error);
		if (Work->bSuccess && Work->bRepair)
		{
			Work->bSuccess = FVoxelAssetGeometryTools::StageIslandRemoval(Work->Source, Work->Part, Work->MaximumCells, Work->Candidate, Work->Removed, Work->Error);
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
		Status = FText::FromString(Task->Report.Summary);
		if (Task->bRepair)
		{
			Candidate = MoveTemp(Task->Candidate);
			CandidateRevision = Task->Revision;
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
	if (!FVoxelAssetEditing::Commit(*Asset.Get(), CandidateRevision, Candidate.GetValue(), LOCTEXT("RepairTransaction", "Clean Up Part Geometry"), Error))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	Candidate.Reset();
	OptionsRevision = Asset->Revision;
	Status = FVoxelAssetEditing::SaveRecovery(*Asset.Get(), Error) ? LOCTEXT("Applied", "Cleanup applied. Rebuild affected products and save the source.") : FText::FromString(Error);
	OnSourceChanged.ExecuteIfBound();
	Refresh();
	return FReply::Handled();
}

FReply SVoxelAssetGeometryTools::ApplyLOD()
{
	if (!Asset.IsValid() || Task)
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
		Status = LOCTEXT("Discarded", "Candidate discarded. The source was not changed.");
	}
	return FReply::Handled();
}

void SVoxelAssetGeometryTools::Open(UVoxelAsset& InAsset, FSimpleDelegate InOnSourceChanged)
{
	const bool bLowPoly = InAsset.GetRenderMode() == EVoxelAssetRenderMode::LowPoly;
	TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(LOCTEXT("Title", "Geometry & LOD"))
		.ClientSize(bLowPoly ? FVector2D(1000, 700) : FVector2D(1300, 760));
	Window->SetContent(SNew(SVoxelAssetGeometryTools).Asset(&InAsset).OnSourceChanged(InOnSourceChanged));
	FSlateApplication::Get().AddWindow(Window);
}

#undef LOCTEXT_NAMESPACE
