#include "Voxel/Authoring/VoxelAssetToolkit.h"

#include "Voxel/Authoring/SVoxelAnimationTimeline.h"
#include "Voxel/Authoring/SVoxelAssetGeometryTools.h"

#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "Animation/Authoring/AnimationAuthoring.h"
#include "AssetRegistry/AssetData.h"
#include "Async/Async.h"
#include "Editor.h"
#include "FileHelpers.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/PlatformApplicationMisc.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailPropertyRow.h"
#include "IDetailsView.h"
#include "IPropertyTypeCustomization.h"
#include "JsonObjectConverter.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"
#include "Modules/ModuleManager.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorDelegates.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "UObject/StructOnScope.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/SVoxelAssetViewport.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetCommands.h"
#include "VoxelAssetBuildCommit.h"
#include "VoxelAssetBuildFileBackup.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "ThumbnailRendering/ThumbnailManager.h"

#define LOCTEXT_NAMESPACE "VoxelAssetToolkit"

namespace VoxelAssetToolkitTabs
{
	const FName Objects(TEXT("VoxelAsset.Objects"));
	const FName Viewport(TEXT("VoxelAsset.Viewport"));
	const FName Operation(TEXT("VoxelAsset.Operation"));
	const FName Timeline(TEXT("VoxelAsset.Timeline"));
	const FName Output(TEXT("VoxelAsset.Output"));
	const FName Extension(TEXT("VoxelAsset.Extension"));
	const FName AI(TEXT("VoxelAsset.AI"));
}

namespace
{
	class FVoxelAssetPartDetails final : public IPropertyTypeCustomization
	{
	public:
		FVoxelAssetPartDetails(TFunction<bool(FName)> InIsVisible, TFunction<TOptional<EVoxelAssetRenderMode>()> InGetMode,
			TDelegate<void(EVoxelAssetRenderMode)> InApplyMode)
			: IsVisible(MoveTemp(InIsVisible)), GetMode(MoveTemp(InGetMode)), ApplyMode(MoveTemp(InApplyMode))
		{
		}

		void CustomizeHeader(TSharedRef<IPropertyHandle> InPart, FDetailWidgetRow& OutHeader, IPropertyTypeCustomizationUtils& InUtils) override
		{
			OutHeader.NameContent()[InPart->CreatePropertyNameWidget()];
		}

		void CustomizeChildren(TSharedRef<IPropertyHandle> InPart, IDetailChildrenBuilder& OutChildren, IPropertyTypeCustomizationUtils& InUtils) override
		{
			if (const TOptional<EVoxelAssetRenderMode> Mode = GetMode(); Mode.IsSet())
			{
				const TSharedRef<FStructOnScope> Settings = MakeShared<FStructOnScope>(FVoxelAssetPartRenderDetails::StaticStruct());
				FVoxelAssetPartRenderDetails* Values = reinterpret_cast<FVoxelAssetPartRenderDetails*>(Settings->GetStructMemory());
				Values->RenderMode = Mode.GetValue();
				if (IDetailPropertyRow* Row = OutChildren.AddExternalStructureProperty(Settings, GET_MEMBER_NAME_CHECKED(FVoxelAssetPartRenderDetails, RenderMode)))
				{
					Row->GetPropertyHandle()->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda([Settings, Values, Apply = ApplyMode]
					{
						Apply.ExecuteIfBound(Values->RenderMode);
					}));
				}
			}
			uint32 Count = 0;
			InPart->GetNumChildren(Count);
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				const TSharedPtr<IPropertyHandle> Field = InPart->GetChildHandle(Index);
				if (Field && Field->IsValidHandle() && IsVisible(Field->GetProperty()->GetFName()))
				{
					OutChildren.AddProperty(Field.ToSharedRef());
				}
			}
		}

	private:
		TFunction<bool(FName)> IsVisible;
		TFunction<TOptional<EVoxelAssetRenderMode>()> GetMode;
		TDelegate<void(EVoxelAssetRenderMode)> ApplyMode;
	};
}

struct FVoxelAssetEditTask
{
	TAtomic<bool> bCancelled = false;
	TAtomic<bool> bDone = false;
	TFuture<void> Future;
	FGuid Revision;
	FVoxelAssetData Candidate;
	FText Label;
	TFunction<void()> OnCommitted;
	FString Error;
	bool bSuccess = false;
};

FVoxelAssetToolkit::FVoxelAssetToolkit()
{
}

FVoxelAssetToolkit::~FVoxelAssetToolkit()
{
	FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
	CancelEdits();
	if (EditTask)
	{
		EditTask->Future.Wait();
	}
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(ObjectChangedHandle);
	if (Details)
	{
		Details->OnFinishedChangingProperties().Remove(DetailsChangedHandle);
	}
	if (GEditor)
	{
		GEditor->UnregisterForUndo(this);
	}
}

void FVoxelAssetToolkit::Init(EToolkitMode::Type InMode, const TSharedPtr<IToolkitHost>& InHost, UVoxelAsset* InAsset, TSharedPtr<SWidget> InExtensionWidget, TSharedPtr<SWidget> InAIWidget)
{
	Asset = InAsset;
	RecoveryRevision = Asset->Revision;
	ExtensionWidget = InExtensionWidget;
	AIWidget = InAIWidget;
	Operation = NewObject<UVoxelAssetOperation>(GetTransientPackage(), NAME_None, RF_Transient);
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.bAllowSearch = true;
	DetailsArgs.bHideSelectionTip = true;
	Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(DetailsArgs);
	Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateSP(this, &FVoxelAssetToolkit::IsOperationPropertyVisible));
	Details->SetIsPropertyEditingEnabledDelegate(FIsPropertyEditingEnabled::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Details->RegisterInstancedCustomPropertyTypeLayout(FVoxelAssetPart::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateSPLambda(this, [this]
		{
			return MakeShared<FVoxelAssetPartDetails>([this](FName InName) { return IsPartFieldVisible(InName); },
				[this]() -> TOptional<EVoxelAssetRenderMode>
				{
					if (Asset->RenderMode != EVoxelAssetRenderMode::LowPoly || Operation->Edit.Type != EVoxelAssetEdit::SetPart ||
						Operation->Edit.Part.Id != SelectedPart || !FindPart())
					{
						return {};
					}
					return Asset->PixelRenderParts.Contains(SelectedPart) ? EVoxelAssetRenderMode::Pixel : EVoxelAssetRenderMode::LowPoly;
				}, TDelegate<void(EVoxelAssetRenderMode)>::CreateSP(this, &FVoxelAssetToolkit::ApplyPartRenderMode));
		}));
	Details->SetObject(Operation);
	DetailsChangedHandle = Details->OnFinishedChangingProperties().AddSP(this, &FVoxelAssetToolkit::FinishOperationParameters);
	GEditor->RegisterForUndo(this);
	ObjectChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddSP(this, &FVoxelAssetToolkit::HandleObjectChanged);
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &FVoxelAssetToolkit::Tick));
	BindCommands();
	RebuildTree();
	const TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout(TEXT("VoxelAssetEditor_Workspace_v3"))
		->AddArea(FTabManager::NewPrimaryArea()->SetOrientation(Orient_Vertical)
			->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Horizontal)
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.20f)->AddTab(VoxelAssetToolkitTabs::Objects, ETabState::OpenedTab)->SetHideTabWell(false))
				->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)->SetSizeCoefficient(0.55f)
					->Split(FTabManager::NewStack()->SetSizeCoefficient(0.68f)->AddTab(VoxelAssetToolkitTabs::Viewport, ETabState::OpenedTab)->SetHideTabWell(true))
					->Split(FTabManager::NewStack()->SetSizeCoefficient(0.32f)
						->AddTab(VoxelAssetToolkitTabs::Timeline, ETabState::OpenedTab)
						->AddTab(VoxelAssetToolkitTabs::Output, ETabState::OpenedTab)
						->SetForegroundTab(VoxelAssetToolkitTabs::Timeline)))
				->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)->SetSizeCoefficient(0.25f)
					->Split(FTabManager::NewStack()->SetSizeCoefficient(0.55f)
						->AddTab(VoxelAssetToolkitTabs::Extension, InExtensionWidget.IsValid() ? ETabState::OpenedTab : ETabState::ClosedTab)
						->AddTab(VoxelAssetToolkitTabs::AI, ETabState::OpenedTab)
						->SetForegroundTab(InExtensionWidget.IsValid() ? VoxelAssetToolkitTabs::Extension : VoxelAssetToolkitTabs::AI))
					->Split(FTabManager::NewStack()->SetSizeCoefficient(0.45f)
						->AddTab(VoxelAssetToolkitTabs::Operation, ETabState::OpenedTab)))));
	InitAssetEditor(InMode, InHost, TEXT("VoxelAssetEditor"), Layout, true, true, Asset);
	TSharedRef<FExtender> ToolbarExtension = MakeShared<FExtender>();
	ToolbarExtension->AddToolBarExtension(TEXT("Asset"), EExtensionHook::After, GetToolkitCommands(), FToolBarExtensionDelegate::CreateSP(this, &FVoxelAssetToolkit::ExtendToolbar));
	AddToolbarExtender(ToolbarExtension);
	Refresh();
	Report(LOCTEXT("EditorReady", "Ready. Left-click to draw, Ctrl-click to select, and press Esc to cancel a stroke. Changes in Details are applied explicitly."));
	RegenerateMenusAndToolbars();
}

FName FVoxelAssetToolkit::GetToolkitFName() const
{
	return TEXT("VoxelAssetEditor");
}

FText FVoxelAssetToolkit::GetBaseToolkitName() const
{
	return LOCTEXT("Title", "Voxel Asset Editor");
}

FString FVoxelAssetToolkit::GetWorldCentricTabPrefix() const
{
	return TEXT("Voxel Asset");
}

FLinearColor FVoxelAssetToolkit::GetWorldCentricTabColorScale() const
{
	return FLinearColor(0.12f, 0.42f, 0.70f);
}

void FVoxelAssetToolkit::RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	WorkspaceMenuCategory = InTabManager->AddLocalWorkspaceMenuCategory(LOCTEXT("Workspace", "Voxel Asset"));
	FAssetEditorToolkit::RegisterTabSpawners(InTabManager);
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Objects, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnObjects)).SetDisplayName(LOCTEXT("Objects", "Hierarchy")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Viewport, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnViewport)).SetDisplayName(LOCTEXT("Viewport", "Viewport")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Operation, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnOperation)).SetDisplayName(LOCTEXT("Operation", "Details")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Timeline, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnTimeline)).SetDisplayName(LOCTEXT("Timeline", "Animation")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Output, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnOutput)).SetDisplayName(LOCTEXT("Output", "Output")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Extension, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnExtension)).SetDisplayName(LOCTEXT("Extension", "Asset")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::AI, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnAI)).SetDisplayName(LOCTEXT("AI", "AI")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
}

void FVoxelAssetToolkit::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	for (const FName Tab : {VoxelAssetToolkitTabs::Objects, VoxelAssetToolkitTabs::Viewport, VoxelAssetToolkitTabs::Operation, VoxelAssetToolkitTabs::Timeline, VoxelAssetToolkitTabs::Output, VoxelAssetToolkitTabs::Extension, VoxelAssetToolkitTabs::AI})
	{
		InTabManager->UnregisterTabSpawner(Tab);
	}
	FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);
}

void FVoxelAssetToolkit::AddReferencedObjects(FReferenceCollector& InCollector)
{
	InCollector.AddReferencedObject(Asset);
	InCollector.AddReferencedObject(Operation);
	InCollector.AddReferencedObject(SkeletonImport);
	InCollector.AddReferencedObject(SequenceImport);
}

FString FVoxelAssetToolkit::GetReferencerName() const
{
	return TEXT("FVoxelAssetToolkit");
}

UVoxelAsset* FVoxelAssetToolkit::GetAsset() const
{
	return Asset;
}

const FVoxelAssetData& FVoxelAssetToolkit::GetDisplayedData() const
{
	if (BoneWidgetCandidate.IsSet())
	{
		return BoneWidgetCandidate.GetValue();
	}
	if (StrokeCandidate.IsSet())
	{
		return StrokeCandidate.GetValue();
	}
	return Candidate.IsSet() ? Candidate.GetValue() : Asset->Data;
}

FGuid FVoxelAssetToolkit::GetSelectedPart() const
{
	return SelectedPart;
}

FGuid FVoxelAssetToolkit::GetSelectedClip() const
{
	return SelectedClip;
}

const TArray<FIntVector>& FVoxelAssetToolkit::GetSelection() const
{
	return Selection;
}

void FVoxelAssetToolkit::BindCommands()
{
	const FVoxelAssetCommands& Commands = FVoxelAssetCommands::Get();
	const TSharedRef<FUICommandList> Bindings = GetToolkitCommands();
	auto BindTool = [this, Bindings](const TSharedPtr<FUICommandInfo>& InCommand, EVoxelAssetTool InTool)
	{
		Bindings->MapAction(InCommand, FExecuteAction::CreateSPLambda(this, [this, InTool]
		{
			EndStroke(true);
			EndBoneWidget(true);
			Tool = InTool;
			bPlaying = false;
			bAnimationPreview = false;
			if (ViewportWidget)
			{
				ViewportWidget->SetPose(FGuid(), 0.0);
			}
		}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify), FIsActionChecked::CreateSPLambda(this, [this, InTool] { return Tool == InTool; }));
	};
	BindTool(Commands.Select, EVoxelAssetTool::Select);
	BindTool(Commands.Add, EVoxelAssetTool::Add);
	BindTool(Commands.Erase, EVoxelAssetTool::Erase);
	BindTool(Commands.Paint, EVoxelAssetTool::Paint);
	BindTool(Commands.Fill, EVoxelAssetTool::Fill);
	BindTool(Commands.Box, EVoxelAssetTool::Box);
	BindTool(Commands.Line, EVoxelAssetTool::Line);
	Bindings->MapAction(Commands.NewPart, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreatePart), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.NewBone, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreateBone), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.NewClip, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreateClip), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.SetKey, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::SetKey), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.DeleteKey, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::RemoveKey), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.Connected, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::SelectConnected), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanEditPart));
	Bindings->MapAction(Commands.Extrude, FExecuteAction::CreateSPLambda(this, [this] { PrepareOperation(EVoxelAssetEdit::ExtrudeCells); }), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanEditPart));
	Bindings->MapAction(Commands.Mirror, FExecuteAction::CreateSPLambda(this, [this] { PrepareOperation(EVoxelAssetEdit::MirrorCells); }), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanEditPart));
	Bindings->MapAction(Commands.Validate, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::Validate));
	Bindings->MapAction(Commands.Bake, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::Build), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.Play, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::TogglePlayback), FCanExecuteAction::CreateSPLambda(this, [this] { return !bStroke && !bBoneWidget && FindClip() != nullptr; }), FIsActionChecked::CreateSPLambda(this, [this] { return bPlaying; }));
	Bindings->MapAction(Commands.Grid, FExecuteAction::CreateSPLambda(this, [this]
	{
		bShowGrid = !bShowGrid;
		ViewportWidget->RequestRedraw();
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bShowGrid; }));
	Bindings->MapAction(Commands.Skeleton, FExecuteAction::CreateSPLambda(this, [this]
	{
		bShowSkeleton = !bShowSkeleton;
		ViewportWidget->RequestRedraw();
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bShowSkeleton; }));
	Bindings->MapAction(Commands.Collision, FExecuteAction::CreateSPLambda(this, [this]
	{
		bShowCollision = !bShowCollision;
		ViewportWidget->RequestRedraw();
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bShowCollision; }));
	Bindings->MapAction(Commands.Focus, FExecuteAction::CreateSPLambda(this, [this] { ViewportWidget->FocusContent(); }));
	Bindings->MapAction(FGenericCommands::Get().Delete, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::DeleteSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(FGenericCommands::Get().Duplicate, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::DuplicateSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(FGenericCommands::Get().Copy, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CopySelection));
	Bindings->MapAction(FGenericCommands::Get().Paste, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::PasteSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(FGenericCommands::Get().Undo, FExecuteAction::CreateSPLambda(this, [this]
	{
		EndStroke(true);
		EndBoneWidget(true);
		GEditor->UndoTransaction();
	}));
	Bindings->MapAction(FGenericCommands::Get().Redo, FExecuteAction::CreateSPLambda(this, [this]
	{
		EndStroke(true);
		EndBoneWidget(true);
		GEditor->RedoTransaction();
	}));
}

void FVoxelAssetToolkit::ExtendToolbar(FToolBarBuilder& InBuilder)
{
	const FVoxelAssetCommands& Commands = FVoxelAssetCommands::Get();
	InBuilder.BeginSection(TEXT("Modeling"));
	for (const TSharedPtr<FUICommandInfo>& Command : {Commands.Select, Commands.Add, Commands.Erase, Commands.Paint, Commands.Fill, Commands.Box, Commands.Line})
	{
		InBuilder.AddToolBarButton(Command);
	}
	InBuilder.EndSection();
	InBuilder.BeginSection(TEXT("Content"));
	InBuilder.AddToolBarButton(Commands.NewPart);
	InBuilder.AddToolBarButton(Commands.NewBone);
	InBuilder.AddToolBarButton(Commands.NewClip);
	InBuilder.AddToolBarButton(Commands.Validate);
	InBuilder.AddToolBarButton(Commands.Bake);
	InBuilder.AddToolBarButton(FUIAction(FExecuteAction::CreateSPLambda(this, [this]
	{
		FString Result;
		FVoxelAssetEditing::ExecuteManagedRelocation(*Asset, Result);
		Report(FText::FromString(Result));
		Refresh();
	}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)), NAME_None, LOCTEXT("RelocateManaged", "Relocate Outputs"), LOCTEXT("RelocateManagedTip", "Move managed voxel outputs to this asset's content mount, or resume an interrupted relocation."));
	InBuilder.AddToolBarButton(FUIAction(FExecuteAction::CreateSPLambda(this, [this]
	{
		SVoxelAssetGeometryTools::Open(*Asset, FSimpleDelegate::CreateSP(this, &FVoxelAssetToolkit::Refresh));
	}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)), NAME_None, LOCTEXT("GeometryTools", "Geometry & LOD"), LOCTEXT("GeometryToolsTip", "Inspect disconnected geometry, compare candidates and configure static mesh LODs."));
	InBuilder.EndSection();
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnObjects(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SSearchBox).OnTextChanged_Lambda([this](const FText& InText)
			{
				Search = InText.ToString();
				RebuildTree();
			})
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[
			SAssignNew(Tree, STreeView<TSharedPtr<FVoxelAssetTreeItem>>).TreeItemsSource(&Roots)
			.OnGenerateRow_Lambda([this](TSharedPtr<FVoxelAssetTreeItem> InItem, const TSharedRef<STableViewBase>& InOwner)
			{
				return SNew(STableRow<TSharedPtr<FVoxelAssetTreeItem>>, InOwner)
				[
					SNew(STextBlock).Text(InItem->bLocked ? FText::Format(LOCTEXT("LockedName", "🔒 {0}"), InItem->Label) : InItem->Label)
				];
			})
			.OnGetChildren_Lambda([](TSharedPtr<FVoxelAssetTreeItem> InItem, TArray<TSharedPtr<FVoxelAssetTreeItem>>& OutChildren) { OutChildren = InItem->Children; })
			.OnSelectionChanged(this, &FVoxelAssetToolkit::SelectItem)
			.OnContextMenuOpening(this, &FVoxelAssetToolkit::BuildObjectMenu)
		]
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnViewport(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]
			{
				const FVoxelAssetPart* Part = FindPart();
				return FText::FromString(FString::Printf(TEXT("%s | Cell %.3g cm | %d selected | %s | %s"), Part ? *Part->Name.ToString() : TEXT("No part selected"), Part ? Part->CellSizeCm : 0.0, Selection.Num(), bAnimationPreview ? TEXT("Animation Preview") : TEXT("Reference Pose"), Candidate.IsSet() ? TEXT("Preview") : TEXT("Source")));
			})
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[
			SAssignNew(ViewportWidget, SVoxelAssetViewport).Toolkit(StaticCastSharedRef<FVoxelAssetToolkit>(AsShared()))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([this] { return bSoloSelectedPart ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
			{
				EndStroke(true);
				bSoloSelectedPart = State == ECheckBoxState::Checked;
				ViewportWidget->SetData(GetDisplayedData(), Asset->RenderMode, Asset->PixelRenderParts);
			})
			[SNew(STextBlock).Text(LOCTEXT("SoloSelectedPart", "Show selected part only"))]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(STextBlock).Text_Lambda([this] { return FText::FromString(ViewportWidget->GetStatus()); })
		]
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnOperation(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(LOCTEXT("WeightBrush", "Weight Brush"))
				.IsEnabled_Lambda([this] { return CanEditPart() && SelectedBone.IsValid(); })
				.OnClicked_Lambda([this]
				{
					EndBoneWidget(true);
					Tool = EVoxelAssetTool::Weight;
					bPlaying = false;
					bAnimationPreview = false;
					bShowWeights = true;
					ViewportWidget->SetPose(FGuid(), 0.0);
					ViewportWidget->RefreshWeights();
					return FReply::Handled();
				})]
			+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[SNew(SCheckBox)
				.IsChecked_Lambda([this] { return bShowWeights ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState InState)
				{
					bShowWeights = InState == ECheckBoxState::Checked;
					ViewportWidget->RefreshWeights();
				})
				[SNew(STextBlock).Text(LOCTEXT("WeightHeat", "Show Weights"))]]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth()[SNew(STextBlock).Text(LOCTEXT("WeightTarget", "Weight"))]
			+ SHorizontalBox::Slot().FillWidth(1).Padding(4, 0)[SNew(SNumericEntryBox<float>).MinValue(0.0f).MaxValue(1.0f)
				.Value_Lambda([this] { return TOptional<float>(WeightTarget); }).OnValueChanged_Lambda([this](float InValue) { WeightTarget = FMath::Clamp(InValue, 0.0f, 1.0f); })]
			+ SHorizontalBox::Slot().AutoWidth()[SNew(STextBlock).Text(LOCTEXT("WeightStrength", "Strength"))]
			+ SHorizontalBox::Slot().FillWidth(1).Padding(4, 0)[SNew(SNumericEntryBox<float>).MinValue(0.0f).MaxValue(1.0f)
				.Value_Lambda([this] { return TOptional<float>(WeightStrength); }).OnValueChanged_Lambda([this](float InValue) { WeightStrength = FMath::Clamp(InValue, 0.0f, 1.0f); })]
		]

		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("OperationHelp", "Select an item in the hierarchy, then choose an operation. Unlock items from their context menu before editing."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Brush", "Brush Radius"))]
			+ SHorizontalBox::Slot().FillWidth(1).Padding(4, 0)
			[
				SNew(SNumericEntryBox<int32>).MinValue(0).MaxValue(16).Value_Lambda([this] { return TOptional<int32>(BrushRadius); })
				.OnValueChanged_Lambda([this](int32 InValue) { BrushRadius = InValue; })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Plane", "Draw Plane: Axis / Cell"))]
			+ SHorizontalBox::Slot().FillWidth(0.35f).Padding(4, 0)
			[
				SNew(SNumericEntryBox<int32>).MinValue(0).MaxValue(2).Value_Lambda([this] { return TOptional<int32>(PlaneAxis); })
				.OnValueChanged_Lambda([this](int32 InValue) { PlaneAxis = InValue; })
			]
			+ SHorizontalBox::Slot().FillWidth(0.65f)
			[
				SNew(SNumericEntryBox<int32>).MinValue(-FVoxelAssetLimits().MaxCoordinate).MaxValue(FVoxelAssetLimits().MaxCoordinate)
				.Value_Lambda([this] { return TOptional<int32>(PlaneCoordinate); })
				.OnValueChanged_Lambda([this](int32 InValue) { PlaneCoordinate = FMath::Clamp(InValue, -FVoxelAssetLimits().MaxCoordinate, FVoxelAssetLimits().MaxCoordinate); })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SAssignNew(PalettePicker, SComboBox<TSharedPtr<FVoxelAssetTreeItem>>).OptionsSource(&PaletteOptions)
			.OnGenerateWidget_Lambda([](TSharedPtr<FVoxelAssetTreeItem> InItem) { return SNew(STextBlock).Text(InItem->Label); })
			.OnSelectionChanged_Lambda([this](TSharedPtr<FVoxelAssetTreeItem> InItem, ESelectInfo::Type)
			{
				if (InItem)
				{
					SelectedPalette = InItem->Id;
				}
			})
			[
				SNew(STextBlock).Text_Lambda([this]
				{
					const FVoxelAssetPalette* Palette = Asset->Data.Palette.FindByPredicate([this](const FVoxelAssetPalette& InValue) { return InValue.Id == SelectedPalette; });
					return Palette ? FText::FromName(Palette->Name) : LOCTEXT("ChoosePalette", "Select Palette");
				})
			]
		]
		+ SVerticalBox::Slot().FillHeight(1)[Details.ToSharedRef()]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SComboButton)
			.Visibility_Lambda([this] { return Operation->Edit.Type == EVoxelAssetEdit::AutoBind ? EVisibility::Visible : EVisibility::Collapsed; })
			.IsEnabled(this, &FVoxelAssetToolkit::CanModify)
			.OnGetMenuContent(this, &FVoxelAssetToolkit::BuildAutoBindBoneMenu)
			.ButtonContent()
			[
				SNew(STextBlock).Text_Lambda([this]
				{
					const int32 Count = Operation->Edit.InfluenceBones.Num();
					return Count == 0 ? LOCTEXT("AutoBindAllBones", "Influence Bones: All") :
						FText::Format(LOCTEXT("AutoBindBoneCount", "Influence Bones: {0} selected"), FText::AsNumber(Count));
				})
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SButton).Text(LOCTEXT("Apply", "Apply")).IsEnabled(this, &FVoxelAssetToolkit::CanModify).OnClicked(this, &FVoxelAssetToolkit::ApplyOperation)
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SButton).Text(LOCTEXT("CancelEdit", "Cancel Operation")).IsEnabled_Lambda([this] { return EditTask.IsValid(); })
			.OnClicked_Lambda([this]
			{
				CancelEdits();
				return FReply::Handled();
			})
		]
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnTimeline(const FSpawnTabArgs& InArgs)
{
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox);
	TSharedRef<SHorizontalBox> Playback = SNew(SHorizontalBox);
	Playback->AddSlot().FillWidth(0.45f).Padding(4)
	[
		SAssignNew(ClipPicker, SComboBox<TSharedPtr<FVoxelAssetTreeItem>>).OptionsSource(&ClipOptions)
		.OnGenerateWidget_Lambda([](TSharedPtr<FVoxelAssetTreeItem> InItem) { return SNew(STextBlock).Text(InItem->Label); })
		.OnSelectionChanged_Lambda([this](TSharedPtr<FVoxelAssetTreeItem> InItem, ESelectInfo::Type)
		{
			if (InItem)
			{
				SelectedClip = InItem->Id;
				SetFrame(0.0);
				UpdateTimelineSummary();
			}
		})
		[SNew(STextBlock).Text_Lambda([this]
		{
			const FAnimationAuthoringClip* Clip = FindClip();
			return Clip ? FText::FromName(Clip->Name) : LOCTEXT("ChooseClip", "Select Animation");
		})]
	];
	Playback->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("PlayButton", "Play / Pause")).OnClicked_Lambda([this]
	{
		TogglePlayback();
		return FReply::Handled();
	})];
	Playback->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("PreviousFrame", "Previous")).OnClicked_Lambda([this]
	{
		bPlaying = false;
		SetFrame(CurrentFrame - 1.0);
		return FReply::Handled();
	})];
	Playback->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("NextFrame", "Next")).OnClicked_Lambda([this]
	{
		bPlaying = false;
		SetFrame(CurrentFrame + 1.0);
		return FReply::Handled();
	})];
	Playback->AddSlot().FillWidth(0.2f).Padding(4)
	[
		SNew(SNumericEntryBox<double>).MinValue(0.0).Value_Lambda([this] { return TOptional<double>(CurrentFrame); })
		.OnValueCommitted_Lambda([this](double InValue, ETextCommit::Type)
		{
			bPlaying = false;
			SetFrame(InValue);
		})
	];
	Playback->AddSlot().AutoWidth().Padding(4)
	[
		SNew(SButton).Text(LOCTEXT("EditKeyPose", "Edit Pose"))
		.OnClicked_Lambda([this]
		{
			bPlaying = false;
			PrepareOperation(EVoxelAssetEdit::SetKey);
			if (const TSharedPtr<FTabManager> Manager = GetAssociatedTabManager())
			{
				Manager->TryInvokeTab(VoxelAssetToolkitTabs::Operation);
			}
			return FReply::Handled();
		})
	];
	Playback->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("KeyButton", "Set Key")).OnClicked_Lambda([this]
	{
		SetKey();
		return FReply::Handled();
	})];
	Playback->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("RemoveKeyButton", "Delete Key")).OnClicked_Lambda([this]
	{
		RemoveKey();
		return FReply::Handled();
	})];
	Body->AddSlot().AutoHeight()[SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[Playback]];
	Body->AddSlot().AutoHeight().Padding(8, 4)
	[
		SNew(SSlider).Value_Lambda([this]
		{
			const FAnimationAuthoringClip* Clip = FindClip();
			return Clip ? static_cast<float>(CurrentFrame / FMath::Max(Clip->NumFrames, 1)) : 0.0f;
		})
		.OnValueChanged_Lambda([this](float InValue)
		{
			if (const FAnimationAuthoringClip* Clip = FindClip())
			{
				bPlaying = false;
				SetFrame(InValue * Clip->NumFrames);
			}
		})
	];
	Body->AddSlot().AutoHeight().Padding(8, 4)
	[
		SNew(STextBlock).AutoWrapText(true).Text_Lambda([this] { return TimelineSummary; })
	];
	TSharedRef<SHorizontalBox> KeyRange = SNew(SHorizontalBox);
	KeyRange->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)[SNew(STextBlock).Text(LOCTEXT("KeyRange", "Key Range: Start / End / Offset"))];
	auto AddRangeValue = [&KeyRange](TAttribute<TOptional<int32>> InValue, SNumericEntryBox<int32>::FOnValueCommitted InChanged)
	{
		KeyRange->AddSlot().FillWidth(0.15f).Padding(4)[SNew(SNumericEntryBox<int32>).Value(InValue).OnValueCommitted(InChanged)];
	};
	AddRangeValue(TAttribute<TOptional<int32>>::CreateLambda([this] { return TOptional<int32>(KeyFirst); }), SNumericEntryBox<int32>::FOnValueCommitted::CreateLambda([this](int32 InValue, ETextCommit::Type) { KeyFirst = InValue; }));
	AddRangeValue(TAttribute<TOptional<int32>>::CreateLambda([this] { return TOptional<int32>(KeyLast); }), SNumericEntryBox<int32>::FOnValueCommitted::CreateLambda([this](int32 InValue, ETextCommit::Type) { KeyLast = InValue; }));
	AddRangeValue(TAttribute<TOptional<int32>>::CreateLambda([this] { return TOptional<int32>(KeyOffset); }), SNumericEntryBox<int32>::FOnValueCommitted::CreateLambda([this](int32 InValue, ETextCommit::Type) { KeyOffset = InValue; }));
	KeyRange->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("MoveKeys", "Move Keys")).OnClicked_Lambda([this]
	{
		MoveKeys(false);
		return FReply::Handled();
	})];
	KeyRange->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("CopyKeys", "Copy Keys")).OnClicked_Lambda([this]
	{
		MoveKeys(true);
		return FReply::Handled();
	})];
	KeyRange->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("SavePose", "Save Pose")).OnClicked_Lambda([this]
	{
		SavePose();
		return FReply::Handled();
	})];
	Body->AddSlot().AutoHeight()[SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[KeyRange]];
	TSharedRef<SHorizontalBox> Imports = SNew(SHorizontalBox);
	Imports->AddSlot().FillWidth(0.3f).Padding(4)
	[
		SNew(SObjectPropertyEntryBox).AllowedClass(USkeleton::StaticClass())
		.ObjectPath_Lambda([this] { return GetPathNameSafe(SkeletonImport); })
		.OnObjectChanged_Lambda([this](const FAssetData& InAssetData) { SkeletonImport = Cast<USkeleton>(InAssetData.GetAsset()); })
	];
	Imports->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("ImportSkeleton", "Import Skeleton")).OnClicked_Lambda([this]
	{
		ImportSkeleton();
		return FReply::Handled();
	})];
	Imports->AddSlot().FillWidth(0.3f).Padding(4)
	[
		SNew(SObjectPropertyEntryBox).AllowedClass(UAnimSequence::StaticClass())
		.ObjectPath_Lambda([this] { return GetPathNameSafe(SequenceImport); })
		.OnObjectChanged_Lambda([this](const FAssetData& InAssetData) { SequenceImport = Cast<UAnimSequence>(InAssetData.GetAsset()); })
	];
	Imports->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("ImportSequence", "Import Animation")).OnClicked_Lambda([this]
	{
		ImportSequence();
		return FReply::Handled();
	})];
	Body->AddSlot().AutoHeight()[SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[Imports]];
	Body->AddSlot().AutoHeight().Padding(4)
	[
		SNew(SVoxelAnimationTimeline)
		.ReadClip([this]() -> TOptional<FAnimationAuthoringClip>
		{
			const FAnimationAuthoringClip* Clip = FindClip();
			return Clip ? TOptional<FAnimationAuthoringClip>(*Clip) : TOptional<FAnimationAuthoringClip>();
		})
		.ReadBone([this] { return SelectedBone; })
		.ReadReference([this]
		{
			const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
			return Bone ? Bone->LocalTransform : FTransform::Identity;
		})
		.ReadRevision([this] { return Asset->Revision; })
		.CommitClip([this](const FAnimationAuthoringClip& InClip, const FGuid& InRevision)
		{
			if (!CanModify() || InRevision != Asset->Revision)
			{
				Report(LOCTEXT("TimelineConflict", "The source changed or another edit is pending. The timeline edit was not applied."));
				return false;
			}
			FVoxelAssetEdit Edit;
			Edit.Type = EVoxelAssetEdit::SetClip;
			Edit.Clip = InClip;
			return ApplyEdits({Edit}, LOCTEXT("TimelineEdit", "Edit Animation Layers and Curves"));
		})
		.Scrub([this](double InFrame)
		{
			bPlaying = false;
			SetFrame(InFrame);
		})
	];
	return SNew(SDockTab)[SNew(SScrollBox) + SScrollBox::Slot()[Body]];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnOutput(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SAssignNew(JsonPath, SEditableTextBox).Text(FText::FromString(FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Voxels") / Asset->Data.Id.ToString(EGuidFormats::Digits) / (Asset->Data.Id.ToString(EGuidFormats::Digits) + TEXT(".json")))))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[SNew(SCheckBox)
				.IsChecked_Lambda([this] { return bCompressSnapshotExport ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bCompressSnapshotExport = State == ECheckBoxState::Checked; })
				[SNew(STextBlock).Text(LOCTEXT("CompressSnapshot", "Compress"))]]
			+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[SNew(SButton).Text(LOCTEXT("ExportJson", "Export snapshot")).OnClicked_Lambda([this]
			{
				ExportJson();
				return FReply::Handled();
			})]
			+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[SNew(SButton).Text(LOCTEXT("ImportJson", "Import snapshot")).OnClicked_Lambda([this]
			{
				ImportJson();
				return FReply::Handled();
			})]
			+ SHorizontalBox::Slot().AutoWidth().Padding(4, 0)[SNew(SButton).Text(LOCTEXT("Recovery", "Restore Backup")).OnClicked_Lambda([this]
			{
				RestoreRecovery();
				return FReply::Handled();
			})]
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[
			SNew(SScrollBox) + SScrollBox::Slot().Padding(8)[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this] { return OutputText; })]
		]
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnExtension(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		ExtensionWidget.IsValid() ? ExtensionWidget.ToSharedRef() : StaticCastSharedRef<SWidget>(SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("NoProjectExtension", "No project extension is available for this asset.")))
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnAI(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		AIWidget.IsValid() ? AIWidget.ToSharedRef() : StaticCastSharedRef<SWidget>(SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("NoAIExtension", "AI tools are not available for this asset.")))
	];
}

TSharedPtr<SWidget> FVoxelAssetToolkit::BuildObjectMenu()
{
	FMenuBuilder Menu(true, GetToolkitCommands());
	const FVoxelAssetCommands& Commands = FVoxelAssetCommands::Get();
	Menu.AddMenuEntry(Commands.NewPart);
	Menu.AddMenuEntry(Commands.NewBone);
	Menu.AddMenuEntry(Commands.NewClip);
	Menu.AddSeparator();
	Menu.AddMenuEntry(FGenericCommands::Get().Copy);
	Menu.AddMenuEntry(FGenericCommands::Get().Paste);
	Menu.AddMenuEntry(FGenericCommands::Get().Duplicate);
	Menu.AddMenuEntry(FGenericCommands::Get().Delete);
	Menu.AddMenuEntry(Commands.Connected);
	Menu.AddMenuEntry(Commands.Mirror);
	Menu.AddMenuEntry(Commands.Extrude);
	Menu.AddMenuEntry(LOCTEXT("Lock", "Toggle Lock"), LOCTEXT("LockHelp", "Change the lock state of the selected item."), FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ToggleLock), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
	Menu.AddSeparator();
	auto AddOperation = [this, &Menu](EVoxelAssetEdit InType, const FText& InText)
	{
		Menu.AddMenuEntry(InText, FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateSPLambda(this, [this, InType] { PrepareOperation(InType); })));
	};
	AddOperation(EVoxelAssetEdit::SetPalette, LOCTEXT("EditPalette", "Edit Palette / Material"));
	AddOperation(EVoxelAssetEdit::PackPartCuboids, LOCTEXT("PackPartCuboids", "Merge Part Voxels"));
	AddOperation(EVoxelAssetEdit::AddCuboid, LOCTEXT("AddCuboid", "Add Variable-Size Voxel"));
	AddOperation(EVoxelAssetEdit::ReplaceCuboid, LOCTEXT("ReplaceCuboid", "Edit Variable-Size Voxel"));
	AddOperation(EVoxelAssetEdit::EraseCuboidRegion, LOCTEXT("EraseCuboidRegion", "Carve Voxel Region"));
	AddOperation(EVoxelAssetEdit::PaintCuboidRegion, LOCTEXT("PaintCuboidRegion", "Paint Voxel Region"));
	AddOperation(EVoxelAssetEdit::BindCuboidRegion, LOCTEXT("BindCuboidRegion", "Bind Voxel Region"));
	AddOperation(EVoxelAssetEdit::SetSocket, LOCTEXT("EditSocket", "Edit Socket"));
	AddOperation(EVoxelAssetEdit::SetCollision, LOCTEXT("EditCollision", "Edit Collision"));
	AddOperation(EVoxelAssetEdit::SetReference, LOCTEXT("EditReference", "Edit Reference Image"));
	AddOperation(EVoxelAssetEdit::BindCells, LOCTEXT("BindCells", "Edit Selection Weights"));
	AddOperation(EVoxelAssetEdit::AutoBind, LOCTEXT("AutoBind", "Auto Bind Part"));
	AddOperation(EVoxelAssetEdit::SetContact, LOCTEXT("SetContact", "Edit Contact Constraint"));
	AddOperation(EVoxelAssetEdit::SetMarker, LOCTEXT("SetMarker", "Edit Marker"));
	AddOperation(EVoxelAssetEdit::ApplyPose, LOCTEXT("ApplyPose", "Apply Pose"));
	AddOperation(EVoxelAssetEdit::SetPaths, LOCTEXT("SetPaths", "Configure Output Paths"));
	return Menu.MakeWidget();
}

void FVoxelAssetToolkit::ApplyPartRenderMode(EVoxelAssetRenderMode InMode)
{
	const FGuid Part = Operation->Edit.Part.Id;
	const bool bPixel = InMode == EVoxelAssetRenderMode::Pixel;
	if (!CanModify() || Asset->RenderMode != EVoxelAssetRenderMode::LowPoly || OperationRevision != Asset->Revision ||
		Operation->Edit.Type != EVoxelAssetEdit::SetPart || Part != SelectedPart || !FindPart() ||
		Asset->PixelRenderParts.Contains(Part) == bPixel)
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("ChangePartRenderMode", "Change Voxel Part Render Mode"));
	FProperty* Property = FindFProperty<FProperty>(UVoxelAsset::StaticClass(), GET_MEMBER_NAME_CHECKED(UVoxelAsset, PixelRenderParts));
	check(Property);
	Asset->Modify();
	Asset->PreEditChange(Property);
	if (bPixel)
	{
		Asset->PixelRenderParts.Add(Part);
	}
	else
	{
		Asset->PixelRenderParts.Remove(Part);
	}
	FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
	Asset->MarkPackageDirty();
	Asset->PostEditChangeProperty(Event);
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildAutoBindBoneMenu()
{
	FMenuBuilder Menu(false, nullptr);
	Menu.AddMenuEntry(LOCTEXT("AutoBindSelectAll", "Select All"),
		LOCTEXT("AutoBindSelectAllHelp", "Allow every bone to influence the selected cells."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSPLambda(this, [this] { Operation->Edit.InfluenceBones.Reset(); })));
	Menu.AddSeparator();
	TArray<const FAnimationAuthoringBone*> Bones;
	for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones) Bones.Add(&Bone);
	Bones.Sort([](const FAnimationAuthoringBone& Left, const FAnimationAuthoringBone& Right)
	{
		return Left.Name.LexicalLess(Right.Name);
	});
	for (const FAnimationAuthoringBone* Bone : Bones)
	{
		const FGuid Id = Bone->Id;
		Menu.AddMenuEntry(FText::FromName(Bone->Name), FText(), FSlateIcon(), FUIAction(
			FExecuteAction::CreateSPLambda(this, [this, Id]
			{
				TArray<FGuid>& Selected = Operation->Edit.InfluenceBones;
				if (Selected.IsEmpty())
				{
					for (const FAnimationAuthoringBone& Entry : Asset->Data.Bones) Selected.Add(Entry.Id);
				}
				if (Selected.Contains(Id)) Selected.Remove(Id);
				else Selected.Add(Id);
				if (Selected.Num() == Asset->Data.Bones.Num()) Selected.Reset();
			}),
			FCanExecuteAction::CreateSPLambda(this, [this, Id]
			{
				const TArray<FGuid>& Selected = Operation->Edit.InfluenceBones;
				return CanModify() && (Selected.IsEmpty() ? Asset->Data.Bones.Num() > 1 : Selected.Num() > 1 || !Selected.Contains(Id));
			}),
			FIsActionChecked::CreateSPLambda(this, [this, Id]
			{
				return Operation->Edit.InfluenceBones.IsEmpty() || Operation->Edit.InfluenceBones.Contains(Id);
			})), NAME_None, EUserInterfaceActionType::ToggleButton);
	}
	return SNew(SBox).MaxDesiredHeight(400.f)
	[
		SNew(SScrollBox) + SScrollBox::Slot()[Menu.MakeWidget()]
	];
}

void FVoxelAssetToolkit::RebuildTree()
{
	auto ExpansionKey = [](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
	{
		return InItem->Kind == EVoxelAssetTreeKind::None
			? InItem->Label.ToString()
			: FString::Printf(TEXT("%d:%s"), static_cast<int32>(InItem->Kind), *InItem->Id.ToString(EGuidFormats::Digits));
	};
	if (Tree && bTreeExpansionInitialized && !bTreeWasSearching)
	{
		ExpandedTreeItems.Reset();
		TFunction<void(const TSharedPtr<FVoxelAssetTreeItem>&)> Capture = [this, &Capture, &ExpansionKey](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
		{
			if (Tree->IsItemExpanded(InItem))
			{
				ExpandedTreeItems.Add(ExpansionKey(InItem));
			}
			for (const TSharedPtr<FVoxelAssetTreeItem>& Child : InItem->Children)
			{
				Capture(Child);
			}
		};
		for (const TSharedPtr<FVoxelAssetTreeItem>& Root : Roots)
		{
			Capture(Root);
		}
	}
	Roots.Reset();
	ClipOptions.Reset();
	PaletteOptions.Reset();
	auto Group = [this](const FText& InLabel)
	{
		TSharedPtr<FVoxelAssetTreeItem> Item = MakeShared<FVoxelAssetTreeItem>();
		Item->Label = InLabel;
		Roots.Add(Item);
		return Item;
	};
	auto Add = [this](const TSharedPtr<FVoxelAssetTreeItem>& InParent, EVoxelAssetTreeKind InKind, const FGuid& InId, FName InName, bool bInLocked)
	{
		TSharedPtr<FVoxelAssetTreeItem> Item = MakeShared<FVoxelAssetTreeItem>();
		Item->Kind = InKind;
		Item->Id = InId;
		Item->Label = FText::FromName(InName);
		Item->bLocked = bInLocked;
		if (Search.IsEmpty() || InName.ToString().Contains(Search))
		{
			InParent->Children.Add(Item);
		}
		return Item;
	};
	const TSharedPtr<FVoxelAssetTreeItem> Parts = Group(LOCTEXT("Parts", "Parts"));
	TMap<FGuid, TSharedPtr<FVoxelAssetTreeItem>> PartItems;
	for (const FVoxelAssetPart& Part : Asset->Data.Parts)
	{
		PartItems.Add(Part.Id, Add(Parts, EVoxelAssetTreeKind::Part, Part.Id, Part.Name, Part.bLocked));
	}
	if (Search.IsEmpty())
	{
		for (const FVoxelAssetPart& Part : Asset->Data.Parts)
		{
			if (const TSharedPtr<FVoxelAssetTreeItem>* Parent = PartItems.Find(Part.Parent))
			{
				Parts->Children.Remove(PartItems[Part.Id]);
				(*Parent)->Children.Add(PartItems[Part.Id]);
			}
		}
	}
	const TSharedPtr<FVoxelAssetTreeItem> Bones = Group(LOCTEXT("Bones", "Bones"));
	TMap<FGuid, TSharedPtr<FVoxelAssetTreeItem>> BoneItems;
	for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones)
	{
		BoneItems.Add(Bone.Id, Add(Bones, EVoxelAssetTreeKind::Bone, Bone.Id, Bone.Name, Bone.bLocked));
	}
	if (Search.IsEmpty())
	{
		for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones)
		{
			if (const TSharedPtr<FVoxelAssetTreeItem>* Parent = BoneItems.Find(Bone.Parent))
			{
				Bones->Children.Remove(BoneItems[Bone.Id]);
				(*Parent)->Children.Add(BoneItems[Bone.Id]);
			}
		}
	}
	const TSharedPtr<FVoxelAssetTreeItem> Clips = Group(LOCTEXT("Clips", "Animations"));
	const FVoxelAssetData& Displayed = GetDisplayedData();
	for (const FAnimationAuthoringClip& Clip : Displayed.Clips)
	{
		ClipOptions.Add(Add(Clips, EVoxelAssetTreeKind::Clip, Clip.Id, Clip.Name, Clip.bLocked));
	}
	const TSharedPtr<FVoxelAssetTreeItem> Palette = Group(LOCTEXT("Palette", "Palette"));
	for (const FVoxelAssetPalette& Entry : Asset->Data.Palette)
	{
		PaletteOptions.Add(Add(Palette, EVoxelAssetTreeKind::Palette, Entry.Id, Entry.Name, Entry.bLocked));
	}
	const TSharedPtr<FVoxelAssetTreeItem> Sockets = Group(LOCTEXT("Sockets", "Sockets"));
	for (const FVoxelAssetSocket& Socket : Asset->Data.Sockets)
	{
		Add(Sockets, EVoxelAssetTreeKind::Socket, Socket.Id, Socket.Name, Socket.bLocked);
	}
	const TSharedPtr<FVoxelAssetTreeItem> Collision = Group(LOCTEXT("Collision", "Collision"));
	for (const FVoxelAssetCollision& Shape : Asset->Data.Collision)
	{
		Add(Collision, EVoxelAssetTreeKind::Collision, Shape.Id, Shape.Name, Shape.bLocked);
	}
	const TSharedPtr<FVoxelAssetTreeItem> References = Group(LOCTEXT("References", "Reference Images"));
	for (const FVoxelAssetReference& Reference : Asset->Data.References)
	{
		Add(References, EVoxelAssetTreeKind::Reference, Reference.Id, FName(*Reference.Texture.GetAssetName()), false);
	}
	const TSharedPtr<FVoxelAssetTreeItem> Poses = Group(LOCTEXT("Poses", "Poses"));
	for (const FVoxelAssetPose& Pose : Asset->Data.Poses)
	{
		Add(Poses, EVoxelAssetTreeKind::Pose, Pose.Id, Pose.Name, false);
	}
	if (SelectedKind == EVoxelAssetTreeKind::Part && PartItems.Contains(SelectedId))
	{
		SelectedPart = SelectedId;
	}
	if (SelectedKind == EVoxelAssetTreeKind::Bone && BoneItems.Contains(SelectedId))
	{
		SelectedBone = SelectedId;
	}
	if (SelectedKind == EVoxelAssetTreeKind::Clip && Displayed.Clips.ContainsByPredicate([this](const FAnimationAuthoringClip& InClip) { return InClip.Id == SelectedId; }))
	{
		SelectedClip = SelectedId;
	}
	if (SelectedKind == EVoxelAssetTreeKind::Palette && Asset->Data.Palette.ContainsByPredicate([this](const FVoxelAssetPalette& InPalette) { return InPalette.Id == SelectedId; }))
	{
		SelectedPalette = SelectedId;
	}
	if (!PartItems.Contains(SelectedPart))
	{
		SelectedPart = Asset->Data.Parts.IsEmpty() ? FGuid() : Asset->Data.Parts[0].Id;
		Selection.Reset();
	}
	if (!Asset->Data.Palette.ContainsByPredicate([this](const FVoxelAssetPalette& InPalette) { return InPalette.Id == SelectedPalette; }))
	{
		SelectedPalette = Asset->Data.Palette.IsEmpty() ? FGuid() : Asset->Data.Palette[0].Id;
	}
	if (!BoneItems.Contains(SelectedBone))
	{
		SelectedBone = Asset->Data.Bones.IsEmpty() ? FGuid() : Asset->Data.Bones[0].Id;
	}
	if (!Displayed.Clips.ContainsByPredicate([this](const FAnimationAuthoringClip& InClip) { return InClip.Id == SelectedClip; }))
	{
		SelectedClip = Displayed.Clips.IsEmpty() ? FGuid() : Displayed.Clips[0].Id;
	}
	if (ClipPicker)
	{
		ClipPicker->RefreshOptions();
	}
	if (PalettePicker)
	{
		PalettePicker->RefreshOptions();
	}
	if (Tree)
	{
		Tree->RequestTreeRefresh();
		TFunction<void(const TSharedPtr<FVoxelAssetTreeItem>&)> Expand = [this, &Expand, &ExpansionKey](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
		{
			const bool bExpand = !Search.IsEmpty() || ExpandedTreeItems.Contains(ExpansionKey(InItem)) ||
				(!bTreeExpansionInitialized && InItem->Kind == EVoxelAssetTreeKind::None);
			Tree->SetItemExpansion(InItem, bExpand);
			if (InItem->Kind == SelectedKind && InItem->Id == SelectedId)
			{
				Tree->SetSelection(InItem, ESelectInfo::Direct);
			}
			for (const TSharedPtr<FVoxelAssetTreeItem>& Child : InItem->Children)
			{
				Expand(Child);
			}
		};
		for (const TSharedPtr<FVoxelAssetTreeItem>& Root : Roots)
		{
			Expand(Root);
		}
		bTreeExpansionInitialized = true;
		bTreeWasSearching = !Search.IsEmpty();
	}
}

void FVoxelAssetToolkit::RememberSelection()
{
	PreferredSelection = Selection;
	PreferredSelectionPart = SelectedPart;
}

void FVoxelAssetToolkit::SelectItem(TSharedPtr<FVoxelAssetTreeItem> InItem, ESelectInfo::Type InSelectInfo)
{
	if (!InItem || InSelectInfo == ESelectInfo::Direct)
	{
		return;
	}
	EndStroke(true);
	EndBoneWidget(true);
	SelectedKind = InItem->Kind;
	SelectedId = InItem->Id;
	switch (SelectedKind)
	{
	case EVoxelAssetTreeKind::Part:
		SelectedPart = SelectedId;
		Selection.Reset();
		RememberSelection();
		PrepareOperation(EVoxelAssetEdit::SetPart);
		break;
	case EVoxelAssetTreeKind::Bone:
		SelectedBone = SelectedId;
		ViewportWidget->RefreshWeights();
		PrepareOperation(EVoxelAssetEdit::SetBone);
		UpdatePoseParameters();
		break;
	case EVoxelAssetTreeKind::Clip:
		SelectedClip = SelectedId;
		PrepareOperation(EVoxelAssetEdit::SetClip);
		SetFrame(0.0);
		break;
	case EVoxelAssetTreeKind::Palette:
		SelectedPalette = SelectedId;
		PrepareOperation(EVoxelAssetEdit::SetPalette);
		break;
	case EVoxelAssetTreeKind::Socket:
		PrepareOperation(EVoxelAssetEdit::SetSocket);
		break;
	case EVoxelAssetTreeKind::Collision:
		PrepareOperation(EVoxelAssetEdit::SetCollision);
		break;
	case EVoxelAssetTreeKind::Reference:
		PrepareOperation(EVoxelAssetEdit::SetReference);
		break;
	case EVoxelAssetTreeKind::Pose:
		PrepareOperation(EVoxelAssetEdit::ApplyPose);
		break;
	default:
		break;
	}
	if (ViewportWidget)
	{
		if (bSoloSelectedPart && SelectedKind == EVoxelAssetTreeKind::Part)
		{
			ViewportWidget->SetData(GetDisplayedData(), Asset->RenderMode, Asset->PixelRenderParts);
		}
		ViewportWidget->RequestRedraw();
	}
}

void FVoxelAssetToolkit::PrepareOperation(EVoxelAssetEdit InType)
{
	if (Operation && Operation->Edit.Type == EVoxelAssetEdit::SetKey && InType != EVoxelAssetEdit::SetKey && ViewportWidget)
	{
		ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
	}
	FVoxelAssetEdit Edit;
	Edit.Type = InType;
	Edit.Target = SelectedPart;
	Edit.Secondary = SelectedPalette;
	Edit.Cuboid.Palette = SelectedPalette;
	Edit.Selection = Selection;
	Edit.Frame = FMath::RoundToInt(CurrentFrame);
	Edit.Key.Frame = Edit.Frame;
	Edit.Part.Id = FGuid::NewGuid();
	Edit.Part.Name = FName(*FString::Printf(TEXT("Part_%s"), *Edit.Part.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Palette.Id = FGuid::NewGuid();
	Edit.Palette.Name = FName(*FString::Printf(TEXT("Color_%s"), *Edit.Palette.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Bone.Id = FGuid::NewGuid();
	Edit.Bone.Name = FName(*FString::Printf(TEXT("Bone_%s"), *Edit.Bone.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Bone.Parent = SelectedBone;
	Edit.Clip.Id = FGuid::NewGuid();
	Edit.Clip.Name = FName(*FString::Printf(TEXT("Motion_%s"), *Edit.Clip.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Contact.Id = FGuid::NewGuid();
	Edit.Contact.Bone = SelectedBone;
	Edit.Contact.StartFrame = Edit.Frame;
	Edit.Marker.Id = FGuid::NewGuid();
	Edit.Marker.Name = TEXT("Footstep");
	Edit.Marker.Frame = Edit.Frame;
	Edit.Socket.Id = FGuid::NewGuid();
	Edit.Socket.Name = FName(*FString::Printf(TEXT("Socket_%s"), *Edit.Socket.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Socket.Part = SelectedPart;
	Edit.Collision.Id = FGuid::NewGuid();
	int32 CollisionIndex = 1;
	do
	{
		Edit.Collision.Name = FName(*FString::Printf(TEXT("Collision_%02d"), CollisionIndex++));
	}
	while (Asset->Data.Collision.ContainsByPredicate([&Edit](const FVoxelAssetCollision& Shape)
	{
		return Shape.Name == Edit.Collision.Name;
	}));
	Edit.Collision.Part = SelectedPart;
	Edit.Reference.Id = FGuid::NewGuid();
	Edit.Pose.Id = FGuid::NewGuid();
	Edit.Pose.Name = FName(*FString::Printf(TEXT("Pose_%s"), *Edit.Pose.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Paths = Asset->Data.Paths;
	Edit.Skeleton = Asset->Data.Skeleton;
	if (const FVoxelAssetPart* Part = FindPart())
	{
		Edit.Cuboid.SizeCm = FVector(Part->CellSizeCm);
		if (!Selection.IsEmpty()) Edit.Cuboid.MinimumCm = FVector(Selection[0]) * Part->CellSizeCm;
		if (InType == EVoxelAssetEdit::ReplaceCuboid && Selection.Num() == 1)
		{
			const FVector GridMin = FVector(Selection[0]) * Part->CellSizeCm;
			const FVector GridMax = GridMin + FVector(Part->CellSizeCm);
			const FVoxelAssetCuboid* SelectedVoxel = nullptr;
			for (const FVoxelAssetCuboid& Voxel : Part->Cuboids)
			{
				const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
				if (GridMin.X < End.X && GridMax.X > Voxel.MinimumCm.X && GridMin.Y < End.Y && GridMax.Y > Voxel.MinimumCm.Y && GridMin.Z < End.Z && GridMax.Z > Voxel.MinimumCm.Z)
				{
					if (SelectedVoxel) { SelectedVoxel = nullptr; break; }
					SelectedVoxel = &Voxel;
				}
			}
			if (!SelectedVoxel)
			{
				Report(LOCTEXT("SelectOneCuboid", "Select a grid cell intersecting exactly one variable-size voxel."));
				return;
			}
			Edit.Cuboid = *SelectedVoxel;
			Edit.OriginalCuboidMinimumCm = SelectedVoxel->MinimumCm;
		}
		else if (InType == EVoxelAssetEdit::ReplaceCuboid)
		{
			Report(LOCTEXT("SelectOneCuboidCell", "Select one grid cell to edit its variable-size voxel."));
			return;
		}
		if (InType == EVoxelAssetEdit::SetPart)
		{
			Edit.Part = *Part;
		}
		else if (InType == EVoxelAssetEdit::ResamplePart)
		{
			Edit.Part.CellSizeCm = Part->CellSizeCm;
		}
		if (!Selection.IsEmpty())
		{
			Edit.Minimum = Selection[0];
			Edit.Maximum = Selection[0];
			for (const FIntVector& Cell : Selection)
			{
				Edit.Minimum.X = FMath::Min(Edit.Minimum.X, Cell.X);
				Edit.Minimum.Y = FMath::Min(Edit.Minimum.Y, Cell.Y);
				Edit.Minimum.Z = FMath::Min(Edit.Minimum.Z, Cell.Z);
				Edit.Maximum.X = FMath::Max(Edit.Maximum.X, Cell.X);
				Edit.Maximum.Y = FMath::Max(Edit.Maximum.Y, Cell.Y);
				Edit.Maximum.Z = FMath::Max(Edit.Maximum.Z, Cell.Z);
			}
		}
	}
	else if (InType == EVoxelAssetEdit::ReplaceCuboid)
	{
		Report(LOCTEXT("SelectCuboidPart", "Select the part containing the variable-size voxel first."));
		return;
	}
	if (const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; }))
	{
		if (InType == EVoxelAssetEdit::SetBone)
		{
			Edit.Bone = *Bone;
		}
		Edit.Key.LocalTransform = Bone->LocalTransform;
		FVoxelAssetWeight Weight;
		Weight.Bone = Bone->Id;
		Edit.Weights.Add(Weight);
	}
	if (const FAnimationAuthoringClip* Clip = Asset->Data.Clips.FindByPredicate([this](const FAnimationAuthoringClip& InClip)
	{
		return InClip.Id == SelectedClip;
	}))
	{
		if (InType == EVoxelAssetEdit::SetClip)
		{
			Edit.Clip = *Clip;
		}
		Edit.Contact.EndFrame = Clip->NumFrames;
		if (InType == EVoxelAssetEdit::RetimeClip)
		{
			Edit.Count = Clip->NumFrames;
		}
	}
	if (const FVoxelAssetPalette* Palette = Asset->Data.Palette.FindByPredicate([this](const FVoxelAssetPalette& InPalette) { return InPalette.Id == SelectedPalette; }))
	{
		Edit.Palette = *Palette;
	}
	switch (InType)
	{
	case EVoxelAssetEdit::SetBone:
	case EVoxelAssetEdit::RemoveBone:
		Edit.Target = SelectedBone;
		break;
	case EVoxelAssetEdit::SetPalette:
	case EVoxelAssetEdit::RemovePalette:
		Edit.Target = SelectedPalette;
		break;
	case EVoxelAssetEdit::SetClip:
	case EVoxelAssetEdit::RemoveClip:
	case EVoxelAssetEdit::SetKey:
	case EVoxelAssetEdit::RemoveKey:
	case EVoxelAssetEdit::RetimeClip:
	case EVoxelAssetEdit::MoveKeys:
	case EVoxelAssetEdit::CopyKeys:
	case EVoxelAssetEdit::MirrorPose:
	case EVoxelAssetEdit::SetContact:
	case EVoxelAssetEdit::RemoveContact:
	case EVoxelAssetEdit::SetMarker:
	case EVoxelAssetEdit::RemoveMarker:
		Edit.Target = SelectedClip;
		Edit.Secondary = SelectedBone;
		break;
	case EVoxelAssetEdit::ApplyPose:
		Edit.Target = SelectedClip;
		Edit.Secondary = SelectedKind == EVoxelAssetTreeKind::Pose ? SelectedId : FGuid();
		break;
	case EVoxelAssetEdit::SetSocket:
	case EVoxelAssetEdit::RemoveSocket:
		if (SelectedKind == EVoxelAssetTreeKind::Socket)
		{
			if (const FVoxelAssetSocket* Value = Asset->Data.Sockets.FindByPredicate([this](const FVoxelAssetSocket& InValue) { return InValue.Id == SelectedId; }))
			{
				Edit.Socket = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	case EVoxelAssetEdit::SetCollision:
	case EVoxelAssetEdit::RemoveCollision:
		if (SelectedKind == EVoxelAssetTreeKind::Collision)
		{
			if (const FVoxelAssetCollision* Value = Asset->Data.Collision.FindByPredicate([this](const FVoxelAssetCollision& InValue) { return InValue.Id == SelectedId; }))
			{
				Edit.Collision = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	case EVoxelAssetEdit::SetReference:
	case EVoxelAssetEdit::RemoveReference:
		if (SelectedKind == EVoxelAssetTreeKind::Reference)
		{
			if (const FVoxelAssetReference* Value = Asset->Data.References.FindByPredicate([this](const FVoxelAssetReference& InValue) { return InValue.Id == SelectedId; }))
			{
				Edit.Reference = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	case EVoxelAssetEdit::SetPose:
	case EVoxelAssetEdit::RemovePose:
		if (SelectedKind == EVoxelAssetTreeKind::Pose)
		{
			if (const FVoxelAssetPose* Value = Asset->Data.Poses.FindByPredicate([this](const FVoxelAssetPose& InValue) { return InValue.Id == SelectedId; }))
			{
				Edit.Pose = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	default:
		break;
	}
	Operation->Edit = MoveTemp(Edit);
	OperationRevision = Asset->Revision;
	if (InType == EVoxelAssetEdit::SetKey)
	{
		UpdatePoseParameters();
	}
	Details->ForceRefresh();
	if (!bRefreshing)
	{
		UpdateTimelineSummary();
	}
}

bool FVoxelAssetToolkit::IsPartFieldVisible(FName InName) const
{
	const bool bCellSize = InName == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, CellSizeCm);
	if (Operation->Edit.Type == EVoxelAssetEdit::ResamplePart)
	{
		return bCellSize;
	}
	if (bCellSize)
	{
		const FVoxelAssetPart* Part = FindPart();
		return !Part || Part->Cells.IsEmpty();
	}
	return InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Cells) && InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Cuboids);
}

bool FVoxelAssetToolkit::IsOperationPropertyVisible(const FPropertyAndParent& InProperty) const
{
	auto IsHiddenCollection = [this](const FProperty& InField)
	{
		return (InField.GetOwnerStruct() == FVoxelAssetPart::StaticStruct() && !IsPartFieldVisible(InField.GetFName())) ||
			(Operation->Edit.Type == EVoxelAssetEdit::SetClip && InField.GetOwnerStruct() == FAnimationAuthoringClip::StaticStruct() &&
			InField.GetFName() == GET_MEMBER_NAME_CHECKED(FAnimationAuthoringClip, Tracks));
	};
	if (IsHiddenCollection(InProperty.Property))
	{
		return false;
	}
	const FProperty* Field = InProperty.Property.GetOwnerStruct() == FVoxelAssetEdit::StaticStruct() ? &InProperty.Property : nullptr;
	for (const FProperty* Parent : InProperty.ParentProperties)
	{
		if (IsHiddenCollection(*Parent))
		{
			return false;
		}
		if (Parent->GetOwnerStruct() == FVoxelAssetEdit::StaticStruct())
		{
			Field = Parent;
		}
	}
	if (!Field || Field->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetEdit, Type))
	{
		return true;
	}
	const FName Name = Field->GetFName();
	switch (Operation->Edit.Type)
	{
	case EVoxelAssetEdit::SetPart:
		return Name == TEXT("Part");
	case EVoxelAssetEdit::SetPartLock:
		return Name == TEXT("Target") || Name == TEXT("bValue");
	case EVoxelAssetEdit::PackPartCuboids:
		return Name == TEXT("Target");
	case EVoxelAssetEdit::AddCuboid:
	case EVoxelAssetEdit::EraseCuboidRegion:
	case EVoxelAssetEdit::PaintCuboidRegion:
	case EVoxelAssetEdit::BindCuboidRegion:
		return Name == TEXT("Target") || Name == TEXT("Cuboid");
	case EVoxelAssetEdit::ReplaceCuboid:
		return Name == TEXT("Target") || Name == TEXT("OriginalCuboidMinimumCm") || Name == TEXT("Cuboid");
	case EVoxelAssetEdit::FillBox:
	case EVoxelAssetEdit::DrawLine:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Minimum") || Name == TEXT("Maximum") || Name == TEXT("Weights") || (Operation->Edit.Type == EVoxelAssetEdit::DrawLine && Name == TEXT("Count"));
	case EVoxelAssetEdit::EraseBox:
		return Name == TEXT("Target") || Name == TEXT("Minimum") || Name == TEXT("Maximum");
	case EVoxelAssetEdit::PaintBox:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Minimum") || Name == TEXT("Maximum");
	case EVoxelAssetEdit::SetCells:
		return Name == TEXT("Target") || Name == TEXT("Cells");
	case EVoxelAssetEdit::EraseCells:
		return Name == TEXT("Target") || Name == TEXT("Selection");
	case EVoxelAssetEdit::FloodPaint:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Minimum");
	case EVoxelAssetEdit::ResamplePart:
		return Name == TEXT("Target") || Name == TEXT("bValue") || (Name == TEXT("Part") && (&InProperty.Property == Field || InProperty.Property.GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, CellSizeCm)));
	case EVoxelAssetEdit::TransformCells:
	case EVoxelAssetEdit::CopyCells:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Transform") || Name == TEXT("bValue") || (Operation->Edit.Type == EVoxelAssetEdit::CopyCells && Name == TEXT("Count"));
	case EVoxelAssetEdit::ExtrudeCells:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Minimum") || Name == TEXT("Count") || Name == TEXT("bValue");
	case EVoxelAssetEdit::MirrorCells:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Axis") || Name == TEXT("bValue");
	case EVoxelAssetEdit::SetPalette:
		return Name == TEXT("Palette");
	case EVoxelAssetEdit::SetBone:
		return Name == TEXT("Bone");
	case EVoxelAssetEdit::BindCells:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Weights");
	case EVoxelAssetEdit::AutoBind:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Count");
	case EVoxelAssetEdit::SetClip:
		return Name == TEXT("Clip");
	case EVoxelAssetEdit::SetKey:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Key");
	case EVoxelAssetEdit::RemoveKey:
	case EVoxelAssetEdit::ApplyPose:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Frame");
	case EVoxelAssetEdit::RetimeClip:
		return Name == TEXT("Target") || Name == TEXT("Count");
	case EVoxelAssetEdit::MoveKeys:
	case EVoxelAssetEdit::CopyKeys:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Minimum") || Name == TEXT("Maximum") || Name == TEXT("Count");
	case EVoxelAssetEdit::MirrorPose:
		return Name == TEXT("Target") || Name == TEXT("BonePairs") || Name == TEXT("Frame");
	case EVoxelAssetEdit::SetContact:
		return Name == TEXT("Target") || Name == TEXT("Contact");
	case EVoxelAssetEdit::SetMarker:
		return Name == TEXT("Target") || Name == TEXT("Marker");
	case EVoxelAssetEdit::RemoveContact:
	case EVoxelAssetEdit::RemoveMarker:
		return Name == TEXT("Target") || Name == TEXT("Secondary");
	case EVoxelAssetEdit::SetSocket:
		return Name == TEXT("Socket");
	case EVoxelAssetEdit::SetCollision:
		return Name == TEXT("Collision");
	case EVoxelAssetEdit::SetReference:
		return Name == TEXT("Reference");
	case EVoxelAssetEdit::SetPose:
		return Name == TEXT("Pose");
	case EVoxelAssetEdit::SetPaths:
		return Name == TEXT("Paths");
	case EVoxelAssetEdit::SetSkeleton:
		return Name == TEXT("Skeleton");
	case EVoxelAssetEdit::RemovePart:
	case EVoxelAssetEdit::RemovePalette:
	case EVoxelAssetEdit::RemoveBone:
	case EVoxelAssetEdit::RemoveClip:
	case EVoxelAssetEdit::RemoveSocket:
	case EVoxelAssetEdit::RemoveCollision:
	case EVoxelAssetEdit::RemoveReference:
	case EVoxelAssetEdit::RemovePose:
		return Name == TEXT("Target");
	default:
		return false;
	}
}

void FVoxelAssetToolkit::FinishOperationParameters(const FPropertyChangedEvent& InEvent)
{
	if (InEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetEdit, Type))
	{
		PrepareOperation(Operation->Edit.Type);
		return;
	}
	if (Operation->Edit.Type == EVoxelAssetEdit::SetKey && CanModify() && ViewportWidget && ViewportWidget->IsReady())
	{
		const FAnimationAuthoringClip* SourceClip = Asset->Data.Clips.FindByPredicate([this](const FAnimationAuthoringClip& InClip)
		{
			return InClip.Id == Operation->Edit.Target;
		});
		if (SourceClip)
		{
			FAnimationAuthoringClip Preview = *SourceClip;
			FString Error;
			if (FAnimationAuthoring::SetKey(Preview, Operation->Edit.Secondary, Operation->Edit.Key, Error))
			{
				bPlaying = false;
				bAnimationPreview = true;
				CurrentFrame = Operation->Edit.Key.Frame;
				ViewportWidget->PreviewClip(Preview, CurrentFrame);
			}
			else
			{
				Report(Error);
			}
		}
	}
}

FReply FVoxelAssetToolkit::ApplyOperation()
{
	ApplyEdits({Operation->Edit}, LOCTEXT("ApplyTransaction", "Edit Voxel Asset"));
	return FReply::Handled();
}

bool FVoxelAssetToolkit::ApplyEdits(const TArray<FVoxelAssetEdit>& InEdits, const FText& InLabel, bool bInAllowUnlock, TFunction<void()> InOnCommitted)
{
	if (!CanModify())
	{
		Report(LOCTEXT("FinishCurrentOperation", "Finish the current stroke, background edit or candidate preview first."));
		return false;
	}
	int64 CellCount = 0;
	for (const FVoxelAssetPart& Part : Asset->Data.Parts)
	{
		CellCount += int64(Part.Cells.Num()) + Part.Cuboids.Num();
	}
	const bool bLargeOperation = CellCount >= 10000 || InEdits.ContainsByPredicate([](const FVoxelAssetEdit& InEdit)
	{
		const FVector Extent = FVector(InEdit.Maximum) - FVector(InEdit.Minimum) + FVector::OneVector;
		return InEdit.Type == EVoxelAssetEdit::AutoBind || InEdit.Type == EVoxelAssetEdit::ResamplePart || InEdit.Cells.Num() >= 10000 || Extent.X * Extent.Y * Extent.Z >= 10000.0;
	});
	if (bLargeOperation)
	{
		EditTask = MakeShared<FVoxelAssetEditTask, ESPMode::ThreadSafe>();
		EditTask->Revision = Asset->Revision;
		EditTask->Label = InLabel;
		EditTask->OnCommitted = MoveTemp(InOnCommitted);
		const TSharedPtr<FVoxelAssetEditTask, ESPMode::ThreadSafe> Task = EditTask;
		FVoxelAssetData FrozenData = Asset->Data;
		TArray<FVoxelAssetEdit> FrozenEdits = InEdits;
		Task->Future = Async(EAsyncExecution::ThreadPool, [Task, FrozenData = MoveTemp(FrozenData), FrozenEdits = MoveTemp(FrozenEdits), bInAllowUnlock]() mutable
		{
			Task->bSuccess = FVoxelAssetEditing::Stage(FrozenData, FrozenEdits, Task->Candidate, Task->Error, bInAllowUnlock, &Task->bCancelled);
			Task->bDone.Store(true);
		});
		Report(LOCTEXT("BackgroundEditStarted", "Computing the edit in the background. Press Esc to cancel."));
		return true;
	}
	FVoxelAssetData Result;
	FString Error;
	if (!FVoxelAssetEditing::Stage(Asset->Data, InEdits, Result, Error, bInAllowUnlock))
	{
		Report(Error);
		return false;
	}
	bool bCommitted = false;
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		bCommitted = FVoxelAssetEditing::Commit(*Asset, Asset->Revision, Result, InLabel, Error);
	}
	if (!bCommitted)
	{
		Report(Error);
		return false;
	}
	if (InOnCommitted)
	{
		InOnCommitted();
	}
	Refresh();
	Report(InLabel.ToString());
	SaveRecovery();
	return true;
}

void FVoxelAssetToolkit::PollEdits()
{
	if (!EditTask || !EditTask->bDone.Load())
	{
		return;
	}
	const TSharedPtr<FVoxelAssetEditTask, ESPMode::ThreadSafe> Completed = EditTask;
	Completed->Future.Wait();
	EditTask.Reset();
	if (Completed->bCancelled.Load())
	{
		OperationRevision.Invalidate();
		Refresh();
		Report(LOCTEXT("BackgroundEditCancelled", "Edit cancelled. The source was not changed."));
		return;
	}
	if (!Completed->bSuccess)
	{
		OperationRevision.Invalidate();
		Refresh();
		Report(Completed->Error);
		return;
	}
	FString Error;
	bool bCommitted = false;
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		bCommitted = FVoxelAssetEditing::Commit(*Asset, Completed->Revision, Completed->Candidate, Completed->Label, Error);
	}
	if (!bCommitted)
	{
		Report(Error);
		return;
	}
	if (Completed->OnCommitted)
	{
		Completed->OnCommitted();
	}
	Refresh();
	Report(Completed->Label.ToString());
	SaveRecovery();
}

void FVoxelAssetToolkit::CancelEdits()
{
	if (EditTask)
	{
		EditTask->bCancelled.Store(true);
	}
}

bool FVoxelAssetToolkit::Tick(float InDeltaSeconds)
{
	PollEdits();
	return true;
}

void FVoxelAssetToolkit::CreatePart()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetPart;
	Edit.Part.Id = FGuid::NewGuid();
	Edit.Part.Name = FName(*FString::Printf(TEXT("Part_%s"), *Edit.Part.Id.ToString(EGuidFormats::Digits).Left(8)));
	ApplyEdits({Edit}, LOCTEXT("CreatePart", "Create Part"), false, [this, Id = Edit.Part.Id]()
	{
		SelectedPart = Id;
		SelectedKind = EVoxelAssetTreeKind::Part;
		SelectedId = SelectedPart;
		Selection.Reset();
		RememberSelection();
		PrepareOperation(EVoxelAssetEdit::SetPart);
	});
}

void FVoxelAssetToolkit::CreateBone()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetBone;
	Edit.Bone.Id = FGuid::NewGuid();
	Edit.Bone.Parent = SelectedBone;
	Edit.Bone.Name = Asset->Data.Bones.IsEmpty() ? FName(TEXT("root")) : FName(*FString::Printf(TEXT("bone_%s"), *Edit.Bone.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Bone.LocalTransform.SetTranslation(Asset->Data.Bones.IsEmpty() ? FVector::ZeroVector : FVector(0.0, 0.0, 10.0));
	ApplyEdits({Edit}, LOCTEXT("CreateBone", "Create Bone"), false, [this, Id = Edit.Bone.Id]()
	{
		SelectedBone = Id;
		SelectedKind = EVoxelAssetTreeKind::Bone;
		SelectedId = SelectedBone;
		PrepareOperation(EVoxelAssetEdit::SetBone);
	});
}

void FVoxelAssetToolkit::CreateClip()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetClip;
	Edit.Clip.Id = FGuid::NewGuid();
	Edit.Clip.Name = FName(*FString::Printf(TEXT("Motion_%s"), *Edit.Clip.Id.ToString(EGuidFormats::Digits).Left(8)));
	for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones)
	{
		FAnimationAuthoringTrack Track;
		Track.Bone = Bone.Id;
		FAnimationAuthoringKey Start;
		Start.LocalTransform = Bone.LocalTransform;
		Track.Keys.Add(Start);
		FAnimationAuthoringKey End = Start;
		End.Frame = Edit.Clip.NumFrames;
		Track.Keys.Add(End);
		Edit.Clip.Tracks.Add(Track);
	}
	ApplyEdits({Edit}, LOCTEXT("CreateClip", "Create Animation"), false, [this, Id = Edit.Clip.Id]()
	{
		SelectedClip = Id;
		SelectedKind = EVoxelAssetTreeKind::Clip;
		SelectedId = SelectedClip;
		PrepareOperation(EVoxelAssetEdit::SetClip);
		SetFrame(0.0);
	});
}

void FVoxelAssetToolkit::DeleteSelection()
{
	FVoxelAssetEdit Edit;
	Edit.Target = SelectedId;
	switch (SelectedKind)
	{
	case EVoxelAssetTreeKind::Part:
		Edit.Target = SelectedPart;
		if (!Selection.IsEmpty())
		{
			const FVoxelAssetPart* Part = FindPart();
			if (Part && (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty()))
			{
				if (Selection.Num() > FVoxelAssetLimits().MaxOperations)
				{
					Report(LOCTEXT("DeleteCuboidSelectionBudget", "The selection exceeds the voxel region operation limit."));
					return;
				}
				TArray<FVoxelAssetEdit> Regions;
				for (const FIntVector& Position : Selection)
				{
					FVoxelAssetEdit& Region = Regions.AddDefaulted_GetRef();
					Region.Type = EVoxelAssetEdit::EraseCuboidRegion;
					Region.Target = SelectedPart;
					Region.Cuboid.MinimumCm = FVector(Position) * Part->CellSizeCm;
					Region.Cuboid.SizeCm = FVector(Part->CellSizeCm);
				}
				ApplyEdits(Regions, LOCTEXT("DeleteCuboidSelection", "Delete Voxel Selection"));
				return;
			}
		}
		Edit.Type = Selection.IsEmpty() ? EVoxelAssetEdit::RemovePart : EVoxelAssetEdit::EraseCells;
		Edit.Selection = Selection;
		break;
	case EVoxelAssetTreeKind::Bone:
		Edit.Type = EVoxelAssetEdit::RemoveBone;
		break;
	case EVoxelAssetTreeKind::Clip:
		Edit.Type = EVoxelAssetEdit::RemoveClip;
		break;
	case EVoxelAssetTreeKind::Palette:
		Edit.Type = EVoxelAssetEdit::RemovePalette;
		break;
	case EVoxelAssetTreeKind::Socket:
		Edit.Type = EVoxelAssetEdit::RemoveSocket;
		break;
	case EVoxelAssetTreeKind::Collision:
		Edit.Type = EVoxelAssetEdit::RemoveCollision;
		break;
	case EVoxelAssetTreeKind::Reference:
		Edit.Type = EVoxelAssetEdit::RemoveReference;
		break;
	case EVoxelAssetTreeKind::Pose:
		Edit.Type = EVoxelAssetEdit::RemovePose;
		break;
	default:
		Report(LOCTEXT("ChooseDeletion", "Select an item to delete."));
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("RemoveContent", "Delete Selection"));
}

void FVoxelAssetToolkit::DuplicateSelection()
{
	FVoxelAssetEdit Edit;
	if (SelectedKind == EVoxelAssetTreeKind::Clip && FindClip())
	{
		Edit.Type = EVoxelAssetEdit::SetClip;
		Edit.Clip = *FindClip();
		Edit.Clip.Id = FGuid::NewGuid();
		Edit.Clip.Name = FName(*(Edit.Clip.Name.ToString() + TEXT("_") + Edit.Clip.Id.ToString(EGuidFormats::Digits).Left(8)));
		Edit.Clip.bLocked = false;
		for (FAnimationAuthoringContact& Contact : Edit.Clip.Contacts)
		{
			Contact.Id = FGuid::NewGuid();
		}
		for (FAnimationAuthoringMarker& Marker : Edit.Clip.Markers)
		{
			Marker.Id = FGuid::NewGuid();
		}
	}
	else if (const FVoxelAssetPart* Part = FindPart())
	{
		if (!Selection.IsEmpty() && !Part->Cuboids.IsEmpty())
		{
			Report(LOCTEXT("DuplicateCuboidSelectionUnsupported", "Duplicating a voxel grid selection is not available for variable-size voxels yet."));
			return;
		}
		Edit.Type = EVoxelAssetEdit::SetPart;
		Edit.Part = *Part;
		Edit.Part.Id = FGuid::NewGuid();
		Edit.Part.Name = FName(*(Part->Name.ToString() + TEXT("_") + Edit.Part.Id.ToString(EGuidFormats::Digits).Left(8)));
		Edit.Part.bLocked = false;
		if (!Selection.IsEmpty())
		{
			TSet<FIntVector> Selected;
			for (const FIntVector& Position : Selection)
			{
				Selected.Add(Position);
			}
			Edit.Part.Cells.RemoveAll([&Selected](const FVoxelAssetCell& InCell) { return !Selected.Contains(InCell.Position); });
		}
	}
	else
	{
		Report(LOCTEXT("DuplicateSupportedTypes", "Duplicate supports parts, cells and animations. Use Details to create other items."));
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("Duplicate", "Duplicate"));
}

void FVoxelAssetToolkit::CopySelection()
{
	const FVoxelAssetPart* Part = FindPart();
	if (!Part)
	{
		Report(LOCTEXT("ChoosePartOrCells", "Select a part or cells first."));
		return;
	}
	if (!Part->Cuboids.IsEmpty())
	{
		Report(LOCTEXT("CopyCuboidsUnsupported", "Copying variable-size voxel selections is not available yet."));
		return;
	}
	FVoxelAssetEdit Copy;
	Copy.Type = EVoxelAssetEdit::SetCells;
	TSet<FIntVector> Selected;
	for (const FIntVector& Position : Selection)
	{
		Selected.Add(Position);
	}
	for (const FVoxelAssetCell& Cell : Part->Cells)
	{
		if (Selected.IsEmpty() || Selected.Contains(Cell.Position))
		{
			Copy.Cells.Add(Cell);
		}
	}
	FString Json;
	if (FJsonObjectConverter::UStructToJsonObjectString(Copy, Json))
	{
		FPlatformApplicationMisc::ClipboardCopy(*Json);
		FString RoundTrip;
		FPlatformApplicationMisc::ClipboardPaste(RoundTrip);
		Report(RoundTrip == Json ? LOCTEXT("CellsCopied", "Cells copied. Pasting between sources requires compatible palette and bone references.") : LOCTEXT("ClipboardUnavailable", "The system clipboard is unavailable. The source was not changed."));
	}
}

void FVoxelAssetToolkit::PasteSelection()
{
	FString Json;
	FPlatformApplicationMisc::ClipboardPaste(Json);
	FVoxelAssetEdit Paste;
	if (Json.IsEmpty() || Json.Len() > 8 * 1024 * 1024 || !FJsonObjectConverter::JsonObjectStringToUStruct(Json, &Paste, 0, 0) || Paste.Type != EVoxelAssetEdit::SetCells)
	{
		Report(LOCTEXT("InvalidClipboard", "The clipboard does not contain valid voxel cells."));
		return;
	}
	Paste.Target = SelectedPart;
	ApplyEdits({Paste}, LOCTEXT("PasteCells", "Paste Cells"));
}

void FVoxelAssetToolkit::ToggleLock()
{
	FVoxelAssetEdit Edit;
	switch (SelectedKind)
	{
	case EVoxelAssetTreeKind::Part:
		if (const FVoxelAssetPart* Part = FindPart())
		{
			Edit.Type = EVoxelAssetEdit::SetPartLock;
			Edit.Target = Part->Id;
			Edit.bValue = !Part->bLocked;
		}
		break;
	case EVoxelAssetTreeKind::Bone:
		PrepareOperation(EVoxelAssetEdit::SetBone);
		Edit = Operation->Edit;
		Edit.Bone.bLocked = !Edit.Bone.bLocked;
		break;
	case EVoxelAssetTreeKind::Clip:
		PrepareOperation(EVoxelAssetEdit::SetClip);
		Edit = Operation->Edit;
		Edit.Clip.bLocked = !Edit.Clip.bLocked;
		break;
	case EVoxelAssetTreeKind::Palette:
		PrepareOperation(EVoxelAssetEdit::SetPalette);
		Edit = Operation->Edit;
		Edit.Palette.bLocked = !Edit.Palette.bLocked;
		break;
	case EVoxelAssetTreeKind::Socket:
		PrepareOperation(EVoxelAssetEdit::SetSocket);
		Edit = Operation->Edit;
		Edit.Socket.bLocked = !Edit.Socket.bLocked;
		break;
	case EVoxelAssetTreeKind::Collision:
		PrepareOperation(EVoxelAssetEdit::SetCollision);
		Edit = Operation->Edit;
		Edit.Collision.bLocked = !Edit.Collision.bLocked;
		break;
	default:
		Report(LOCTEXT("NoLockField", "The selected item has no lock state."));
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("ToggleLock", "Toggle Lock"), true);
}

void FVoxelAssetToolkit::SelectConnected()
{
	const FVoxelAssetPart* Part = FindPart();
	if (!Part || Selection.IsEmpty())
	{
		Report(LOCTEXT("ChooseConnectedSeed", "Select a cell in the viewport first."));
		return;
	}
	FString Error;
	TArray<FIntVector> Connected;
	if (FVoxelAssetEditing::SelectConnected(*Part, Selection[0], Connected, Error))
	{
		Selection = MoveTemp(Connected);
		RememberSelection();
		Operation->Edit.Selection = Selection;
		Details->ForceRefresh();
		ViewportWidget->RequestRedraw();
	}
	else
	{
		Report(Error);
	}
}

void FVoxelAssetToolkit::SetKey()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetKey;
	Edit.Target = SelectedClip;
	Edit.Secondary = SelectedBone;
	Edit.Key = Operation->Edit.Key;
	Edit.Key.Frame = FMath::RoundToInt(CurrentFrame);
	ApplyEdits({Edit}, LOCTEXT("SetKey", "Set Animation Key"));
}

void FVoxelAssetToolkit::RemoveKey()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::RemoveKey;
	Edit.Target = SelectedClip;
	Edit.Secondary = SelectedBone;
	Edit.Frame = FMath::RoundToInt(CurrentFrame);
	ApplyEdits({Edit}, LOCTEXT("RemoveKey", "Delete Animation Key"));
}

void FVoxelAssetToolkit::MoveKeys(bool bInCopy)
{
	FVoxelAssetEdit Edit;
	Edit.Type = bInCopy ? EVoxelAssetEdit::CopyKeys : EVoxelAssetEdit::MoveKeys;
	Edit.Target = SelectedClip;
	Edit.Secondary = SelectedBone;
	Edit.Minimum.X = KeyFirst;
	Edit.Maximum.X = KeyLast;
	Edit.Count = KeyOffset;
	ApplyEdits({Edit}, bInCopy ? LOCTEXT("CopyKeysTransaction", "Copy Keys") : LOCTEXT("MoveKeysTransaction", "Move Keys"));
}

void FVoxelAssetToolkit::SavePose()
{
	if (!CanModify())
	{
		return;
	}
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	FString Error;
	if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, FindClip(), CurrentFrame, Local, Component, Error))
	{
		Report(Error);
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetPose;
	Edit.Pose.Id = FGuid::NewGuid();
	Edit.Pose.Name = FName(*FString::Printf(TEXT("Pose_%s"), *Edit.Pose.Id.ToString(EGuidFormats::Digits).Left(8)));
	for (int32 BoneIndex = 0; BoneIndex < Asset->Data.Bones.Num(); ++BoneIndex)
	{
		FAnimationAuthoringTrack Track;
		Track.Bone = Asset->Data.Bones[BoneIndex].Id;
		FAnimationAuthoringKey Key;
		Key.LocalTransform = Local[BoneIndex];
		Track.Keys.Add(Key);
		Edit.Pose.Tracks.Add(Track);
	}
	ApplyEdits({Edit}, LOCTEXT("SavePoseTransaction", "Save Pose"));
}

void FVoxelAssetToolkit::SetFrame(double InFrame)
{
	bAnimationPreview = true;
	const FAnimationAuthoringClip* Clip = FindClip();
	CurrentFrame = Clip ? FMath::Clamp(InFrame, 0.0, static_cast<double>(Clip->NumFrames)) : 0.0;
	if (ViewportWidget)
	{
		ViewportWidget->SetPose(SelectedClip, CurrentFrame);
	}
	if (!bPlaying)
	{
		UpdatePoseParameters();
	}
}

void FVoxelAssetToolkit::AdvancePreview(float InDeltaSeconds)
{
	PollEdits();
	const FAnimationAuthoringClip* Clip = FindClip();
	if (!bPlaying || !Clip)
	{
		return;
	}
	const double EndFrame = Clip->bUsePlaybackRange ? Clip->PlaybackEndFrame : Clip->NumFrames;
	const double RequestedFrame = CurrentFrame + static_cast<double>(InDeltaSeconds) * Clip->FrameRate;
	const double NextFrame = FAnimationAuthoring::MapPlaybackFrame(*Clip, RequestedFrame);
	if (!Clip->bLoop && RequestedFrame >= EndFrame)
	{
		bPlaying = false;
	}
	SetFrame(NextFrame);
}

void FVoxelAssetToolkit::TogglePlayback()
{
	if (FindClip() && !bStroke && !bBoneWidget)
	{
		bPlaying = !bPlaying;
		const FAnimationAuthoringClip* Clip = FindClip();
		if (bPlaying && Clip)
		{
			const double StartFrame = Clip->bUsePlaybackRange ? Clip->PlaybackStartFrame : 0;
			const double EndFrame = Clip->bUsePlaybackRange ? Clip->PlaybackEndFrame : Clip->NumFrames;
			if (CurrentFrame < StartFrame || CurrentFrame >= EndFrame)
			{
				SetFrame(StartFrame);
			}
		}
		if (!bPlaying)
		{
			UpdatePoseParameters();
		}
	}
}

void FVoxelAssetToolkit::UpdatePoseParameters()
{
	if (!Operation || !SelectedBone.IsValid() || Candidate.IsSet())
	{
		return;
	}
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	FString Error;
	const int32 BoneIndex = Asset->Data.Bones.IndexOfByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
	if (BoneIndex != INDEX_NONE && FAnimationAuthoring::Evaluate(Asset->Data.Bones, FindClip(), CurrentFrame, Local, Component, Error))
	{
		Operation->Edit.Key.Frame = FMath::RoundToInt(CurrentFrame);
		Operation->Edit.Key.LocalTransform = Local[BoneIndex];
		Operation->Edit.Frame = Operation->Edit.Key.Frame;
		Details->ForceRefresh();
	}
}

void FVoxelAssetToolkit::UpdateTimelineSummary()
{
	const FAnimationAuthoringClip* Clip = FindClip();
	if (!Clip)
	{
		TimelineSummary = LOCTEXT("CreateAnimationHelp", "Create a skeleton and animation, then select a bone. Edit its pose and set a key to save it.");
		return;
	}
	FString Keys;
	int32 KeyCount = 0;
	if (const FAnimationAuthoringTrack* Track = Clip->Tracks.FindByPredicate([this](const FAnimationAuthoringTrack& InTrack)
	{
		return InTrack.Bone == SelectedBone;
	}))
	{
		KeyCount = Track->Keys.Num();
		for (int32 KeyIndex = 0; KeyIndex < FMath::Min(KeyCount, 128); ++KeyIndex)
		{
			Keys += FString::Printf(TEXT("%d "), Track->Keys[KeyIndex].Frame);
		}
		if (KeyCount > 128)
		{
			Keys += TEXT("…");
		}
	}
	FNumberFormattingOptions Seconds;
	Seconds.MinimumFractionalDigits = 2;
	Seconds.MaximumFractionalDigits = 2;
	TimelineSummary = FText::Format(LOCTEXT("TimelineSummary", "{0} fps · frames 0–{1} · {2} s · {3} | {4} bone keys (up to 128 shown): {5}"),
		FText::AsNumber(Clip->FrameRate), FText::AsNumber(Clip->NumFrames), FText::AsNumber(double(Clip->NumFrames) / Clip->FrameRate, &Seconds),
		Clip->bRootMotion ? LOCTEXT("RootMotion", "Root Motion") : LOCTEXT("InPlaceMotion", "In Place"), FText::AsNumber(KeyCount), FText::FromString(Keys));
}

void FVoxelAssetToolkit::Validate()
{
	FString Error;
	const bool bValid = FVoxelAssetEditing::Validate(Asset->Data, Error) && FVoxelAssetEditing::ValidateManagedPaths(*Asset, Error);
	Report(bValid ? LOCTEXT("SourceValidated", "Source validation passed.") : FText::FromString(Error));
}

void FVoxelAssetToolkit::Build()
{
	if (!CanModify())
	{
		return;
	}
	FString PathError;
	if (!FVoxelAssetEditing::ValidateManagedPaths(*Asset, PathError) || !FVoxelAssetEditing::ValidateUniqueIdentity(*Asset, PathError))
	{
		Report(FText::FromString(PathError));
		return;
	}
	if (!FVoxelAssetBuildFileBackup::CheckNoPending(*Asset, PathError))
	{
		Report(FText::FromString(PathError));
		return;
	}
	// The product transaction saves its source manifest with the updated
	// packages. Save pending source edits first so rollback has an unambiguous
	// on-disk starting point.
	if (Asset->GetOutermost()->IsDirty())
	{
		SaveAsset_Execute();
		if (Asset->GetOutermost()->IsDirty())
		{
			Report(LOCTEXT("BuildSourceSaveRequired", "The source could not be saved; build was not started."));
			return;
		}
	}
	TGuardValue<bool> Guard(bBuilding, true);
	const FGuid Revision = Asset->Revision;
	const FString Hash = FVoxelAssetBaker::SourceFingerprint(*Asset);
	FScopedSlowTask Progress(1.0f, LOCTEXT("BuildProgress", "Building Voxel Assets"));
	Progress.MakeDialog(true);
	FVoxelAssetBuild BuildResult;
	FString Error;
	if (!FVoxelAssetBaker::Build(Asset->Data, Hash, FGuid::NewGuid(), [&Progress] { return Progress.ShouldCancel(); },
		BuildResult, Error, Asset->RenderMode, Asset->PixelRenderParts))
	{
		Report(FText::Format(LOCTEXT("BuildIncomplete", "Build did not complete: {0}"), FText::FromString(Error)));
		for (const FVoxelAssetProduct& Product : BuildResult.Products)
		{
			Report(FText::Format(LOCTEXT("BuildPartialProduct", "Created product: {0}"), FText::FromString(Product.Asset.ToString())));
		}
		return;
	}
	if (Revision != Asset->Revision || Hash != FVoxelAssetBaker::SourceFingerprint(*Asset))
	{
		Report(LOCTEXT("BuildSourceChanged", "Products were saved, but the source changed during the build. Rebuild before publishing."));
		for (const FVoxelAssetProduct& Product : BuildResult.Products)
		{
			Report(Product.Asset.ToString());
		}
		return;
	}
	if (!FVoxelAssetBaker::ValidateProducts(BuildResult, Error, Asset))
	{
		Report(FText::Format(LOCTEXT("BuildProductsInvalid", "The saved build products failed validation; the previous build record was retained: {0}"), FText::FromString(Error)));
		return;
	}
	FVoxelAssetBuild Committed;
	if (!FVoxelAssetBuildCommit::Execute(*Asset, BuildResult, [&Progress] { return Progress.ShouldCancel(); }, Committed, Error))
	{
		Report(FText::Format(LOCTEXT("BuildCommitFailed", "Build products could not be committed: {0}"), FText::FromString(Error)));
		return;
	}
	FString CleanupWarning;
	if (!FVoxelAssetBuildCommit::CleanupStaged(*Asset, BuildResult, Committed, CleanupWarning))
	{
		Report(FText::FromString(CleanupWarning));
	}
	if (!FVoxelAssetBuildCommit::CleanupRetired(*Asset, CleanupWarning))
	{
		Report(FText::FromString(CleanupWarning));
	}
	SaveRecovery();
	Report(LOCTEXT("BuildCompleted", "Products and source build manifest saved."));
	for (const FString& Warning : Asset->LastBuild.Warnings)
	{
		Report(Warning);
	}
}

void FVoxelAssetToolkit::SaveAsset_Execute()
{
	if (bBuilding)
	{
		Report(LOCTEXT("BuildPendingSave", "Build is still running; save was not performed."));
		return;
	}
	EndStroke(false);
	EndBoneWidget(true);
	if (EditTask)
	{
		Report(LOCTEXT("EditPendingSave", "Background edit is still running; save was not performed."));
		return;
	}
	FString Error;
	if (!FVoxelAssetEditing::Validate(Asset->Data, Error))
	{
		Report(Error);
		return;
	}
	const bool bBuildMatchesSource = Asset->LastBuild.SourceHash == FVoxelAssetBaker::SourceFingerprint(*Asset);
	bool bProductsSaved = !Asset->LastBuild.Products.IsEmpty();
	if (bProductsSaved && !bBuildMatchesSource)
	{
		Report(LOCTEXT("BuildNeedsRefresh", "The source changed; rebuild before publishing."));
	}
	// 新构建在源包保存前尚未提交；校验产物时使用候选清单，不能提前更改资产的持久状态。
	FVoxelAssetBuild CandidateBuild = Asset->LastBuild;
	CandidateBuild.bSaved = true;
	if (bProductsSaved && !FVoxelAssetBaker::ValidateProducts(CandidateBuild, Error, Asset))
	{
		bProductsSaved = false;
		Report(Error);
	}
	for (const FVoxelAssetProduct& Product : Asset->LastBuild.Products)
	{
		UObject* Object = Product.Asset.ResolveObject();
		if (!Object)
		{
			Object = Product.Asset.TryLoad();
		}
		if (!Object)
		{
			bProductsSaved = false;
			Report(FText::Format(LOCTEXT("MissingBuildProduct", "A build product is missing: {0}"), FText::FromString(Product.Asset.ToString())));
			continue;
		}
		if (Object->GetOutermost()->IsDirty())
		{
			bProductsSaved = false;
			Report(FText::Format(LOCTEXT("DirtyBuildProduct", "A product or referenced asset has unsaved changes. Resolve them and rebuild: {0}"), FText::FromString(Product.Asset.ToString())));
		}
	}
	TArray<UPackage*> Failed;
	const bool bPreviouslySaved = Asset->LastBuild.bSaved;
	Asset->LastBuild.bSaved = bProductsSaved;
	Asset->MarkPackageDirty();
	TArray<UPackage*> SourcePackages = {Asset->GetOutermost()};
	if (FEditorFileUtils::PromptForCheckoutAndSave(SourcePackages, true, false, &Failed, false, false) == FEditorFileUtils::PR_Success)
	{
		Report(bProductsSaved && bBuildMatchesSource ? LOCTEXT("SourceAndBuildSaved", "Source and build manifest saved.") : LOCTEXT("SourceSavedOnly", "Source saved; rebuild before publishing."));
		if (bRecoveryWritten)
		{
			SaveRecovery();
		}
	}
	else
	{
		Asset->LastBuild.bSaved = bPreviouslySaved;
		Asset->MarkPackageDirty();
		Report(LOCTEXT("SourceSaveIncomplete", "Source save failed or was cancelled. You can continue editing and retry."));
	}
}

void FVoxelAssetToolkit::SaveAssetAs_Execute()
{
	EndStroke(false);
	EndBoneWidget(true);
	if (!CanModify())
	{
		Report(LOCTEXT("SaveAsPending", "Finish the background edit or close the candidate preview before saving a copy."));
		return;
	}
	FString Error;
	if (!FVoxelAssetEditing::Validate(Asset->Data, Error))
	{
		Report(Error);
		return;
	}
	FAssetEditorToolkit::SaveAssetAs_Execute();
}

bool FVoxelAssetToolkit::CanSaveAsset() const
{
	return Asset && !bBuilding && !EditTask;
}

bool FVoxelAssetToolkit::CanSaveAssetAs() const
{
	return CanModify();
}

bool FVoxelAssetToolkit::IsSaveAssetAsVisible() const
{
	return true;
}

void FVoxelAssetToolkit::ImportSkeleton()
{
	if (!SkeletonImport || !CanModify())
	{
		Report(LOCTEXT("ChooseImportSkeleton", "Select a Skeleton asset to import."));
		return;
	}
	if (!Asset->Data.Bones.IsEmpty())
	{
		Report(LOCTEXT("ImportNeedsEmptySkeleton", "Skeleton import requires an empty source skeleton. Edit existing bones and dependencies individually."));
		return;
	}
	TArray<FAnimationAuthoringBone> Bones;
	FString Error;
	if (!FVoxelAssetBaker::ImportSkeleton(*SkeletonImport, Bones, Error))
	{
		Report(Error);
		return;
	}
	TArray<FVoxelAssetEdit> Edits;
	for (const FAnimationAuthoringBone& Bone : Bones)
	{
		FVoxelAssetEdit Edit;
		Edit.Type = EVoxelAssetEdit::SetBone;
		Edit.Bone = Bone;
		Edits.Add(Edit);
	}
	FVoxelAssetEdit SkeletonEdit;
	SkeletonEdit.Type = EVoxelAssetEdit::SetSkeleton;
	SkeletonEdit.Skeleton = SkeletonImport;
	Edits.Add(SkeletonEdit);
	ApplyEdits(Edits, LOCTEXT("ImportSkeletonTransaction", "Import Skeleton"));
}

void FVoxelAssetToolkit::ImportSequence()
{
	if (!SequenceImport || !CanModify())
	{
		Report(LOCTEXT("ChooseImportSequence", "Select an animation to import as an editable copy."));
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetClip;
	FString Error;
	if (!FVoxelAssetBaker::ImportSequence(*SequenceImport, Asset->Data.Bones, Edit.Clip, Error))
	{
		Report(Error);
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("ImportAnimationTransaction", "Import Animation"));
}

void FVoxelAssetToolkit::ExportJson()
{
	FString Error;
	FString Filename = JsonPath->GetText().ToString();
	const FString Extension = bCompressSnapshotExport ? TEXT("vxsnap") : TEXT("json");
	if (FPaths::GetExtension(Filename).Equals(TEXT("json"), ESearchCase::IgnoreCase) || FPaths::GetExtension(Filename).Equals(TEXT("vxsnap"), ESearchCase::IgnoreCase) || FPaths::GetExtension(Filename).IsEmpty())
	{
		Filename = FPaths::SetExtension(Filename, Extension);
		JsonPath->SetText(FText::FromString(Filename));
	}
	Report(FVoxelAssetEditing::ExportJson(*Asset, Filename, Error, bCompressSnapshotExport) ? LOCTEXT("SourceJsonExported", "Source snapshot exported, including geometry, skeleton, animations and generation history.") : FText::FromString(Error));
}

void FVoxelAssetToolkit::ImportJson()
{
	if (!CanModify())
	{
		return;
	}
	FString Error;
	bool bImported = false;
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		bImported = FVoxelAssetEditing::ImportJson(*Asset, JsonPath->GetText().ToString(), Error);
	}
	if (bImported)
	{
		Refresh();
		Report(LOCTEXT("SourceJsonImported", "Source JSON imported. This operation can be undone."));
		if (RecoveryRevision != Asset->Revision)
		{
			SaveRecovery();
		}
	}
	else
	{
		Report(Error);
	}
}

void FVoxelAssetToolkit::RestoreRecovery()
{
	if (!CanModify())
	{
		return;
	}
	FString Error;
	bool bRestored = false;
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		bRestored = FVoxelAssetEditing::LoadRecovery(*Asset, Error);
	}
	if (bRestored)
	{
		Refresh();
		Report(LOCTEXT("AuthoringRecoveryRestored", "Authoring data, generation history and compatible extension settings restored."));
		SaveRecovery();
	}
	else
	{
		Report(Error);
	}
}

void FVoxelAssetToolkit::Refresh()
{
	if (!Asset || bRefreshing)
	{
		return;
	}
	TGuardValue<bool> Guard(bRefreshing, true);
	if (Candidate.IsSet() && CandidateSourceRevision != Asset->Revision)
	{
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
	}
	RebuildTree();
	Selection = PreferredSelectionPart == SelectedPart ? PreferredSelection : TArray<FIntVector>();
	if (const FVoxelAssetPart* Part = FindPart())
	{
		TSet<FIntVector> Existing;
		for (const FVoxelAssetCell& Cell : Part->Cells)
		{
			Existing.Add(Cell.Position);
		}
		Selection.RemoveAll([&Existing, Part](const FIntVector& InCell)
		{
			if (Existing.Contains(InCell)) return false;
			const FVector Minimum = FVector(InCell) * Part->CellSizeCm;
			const FVector Maximum = Minimum + FVector(Part->CellSizeCm);
			return !Part->Cuboids.ContainsByPredicate([&](const FVoxelAssetCuboid& Voxel)
			{
				const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
				return Minimum.X < End.X && Maximum.X > Voxel.MinimumCm.X && Minimum.Y < End.Y && Maximum.Y > Voxel.MinimumCm.Y &&
					Minimum.Z < End.Z && Maximum.Z > Voxel.MinimumCm.Z;
			});
		});
	}
	if (OperationRevision != Asset->Revision)
	{
		PrepareOperation(Operation->Edit.Type);
	}
	UpdateTimelineSummary();
	if (ViewportWidget)
	{
		ViewportWidget->SetData(GetDisplayedData(), Asset->RenderMode, Asset->PixelRenderParts);
		ViewportWidget->RefreshWeights();
		ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
	}
}

void FVoxelAssetToolkit::SaveRecovery()
{
	FString Error;
	if (FVoxelAssetEditing::SaveRecovery(*Asset, Error))
	{
		RecoveryRevision = Asset->Revision;
		bRecoveryWritten = true;
	}
	else
	{
		Report(FText::Format(LOCTEXT("RecoveryWriteFailed", "Could not write the recovery snapshot: {0}"), FText::FromString(Error)));
	}
}

void FVoxelAssetToolkit::SourceChanged()
{
	Refresh();
	if (Asset && RecoveryRevision != Asset->Revision)
	{
		SaveRecovery();
	}
}

void FVoxelAssetToolkit::PreviewCandidate(const FVoxelAssetData& InCandidate, FName InOwner)
{
	if (!Asset) return;
	EndStroke(true);
	EndBoneWidget(true);
	FString Error;
	if (!FVoxelAssetEditing::Validate(InCandidate, Error))
	{
		Report(Error);
		return;
	}
	Candidate = InCandidate;
	CandidateOwner = InOwner;
	CandidateSourceRevision = Asset->Revision;
	bPlaying = false;
	Refresh();
}

void FVoxelAssetToolkit::ClearCandidate()
{
	if (Candidate.IsSet())
	{
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
		OperationRevision.Invalidate();
		Refresh();
	}
}

void FVoxelAssetToolkit::ClearCandidateIfOwnedBy(FName InOwner)
{
	if (!InOwner.IsNone() && Candidate.IsSet() && CandidateOwner == InOwner)
	{
		ClearCandidate();
	}
}

void FVoxelAssetToolkit::PostUndo(bool bInSuccess)
{
	if (bInSuccess)
	{
		CancelEdits();
		EndStroke(true);
		EndBoneWidget(true);
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
		bPlaying = false;
		SourceChanged();
		if (Asset) UThumbnailManager::Get().GetOnThumbnailDirtied().Broadcast(FSoftObjectPath(Asset.Get()));
	}
}

void FVoxelAssetToolkit::PostRedo(bool bInSuccess)
{
	PostUndo(bInSuccess);
}

void FVoxelAssetToolkit::HandleObjectChanged(UObject* InObject, FPropertyChangedEvent& InEvent)
{
	if (InObject == Asset && !bRefreshing)
	{
		EndStroke(true);
		EndBoneWidget(true);
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
		Refresh();
	}
}

void FVoxelAssetToolkit::Report(const FString& InMessage)
{
	Output += InMessage + TEXT("\n");
	if (Output.Len() > 60000)
	{
		Output.RightInline(40000);
	}
	OutputText = FText::FromString(Output);
}

void FVoxelAssetToolkit::Report(const FText& InMessage)
{
	Report(InMessage.ToString());
}

bool FVoxelAssetToolkit::CanTransformBone() const
{
	if (!Asset || bStroke || bBuilding || Candidate.IsSet() || EditTask || bPlaying)
	{
		return false;
	}
	const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
	const FAnimationAuthoringClip* Clip = FindClip();
	// 多层/接触约束的合成结果不可反写基础键；请在曲线面板编辑其源层。
	return Bone && !Bone->bLocked && Tool == EVoxelAssetTool::Select && (!bAnimationPreview || (Clip && !Clip->bLocked && Clip->Layers.IsEmpty() && Clip->Contacts.IsEmpty()));
}

bool FVoxelAssetToolkit::GetBoneWidgetTransform(FTransform& OutTransform) const
{
	if (!CanTransformBone())
	{
		return false;
	}
	if (bBoneWidget)
	{
		OutTransform = BoneWidgetTransform;
		return true;
	}
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	FString Error;
	const int32 BoneIndex = Asset->Data.Bones.IndexOfByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
	if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, bAnimationPreview ? FindClip() : nullptr, CurrentFrame, Local, Component, Error))
	{
		return false;
	}
	OutTransform = Component[BoneIndex];
	return true;
}

bool FVoxelAssetToolkit::ApplyBoneWidgetDelta(const FVector& InDrag, const FRotator& InRotation, const FVector& InScale)
{
	if (!CanTransformBone())
	{
		EndBoneWidget(true);
		return false;
	}
	if (!bBoneWidget)
	{
		if (bAnimationPreview)
		{
			SetFrame(FMath::RoundToDouble(CurrentFrame));
		}
		TArray<FTransform> Local;
		TArray<FTransform> Component;
		FString Error;
		const int32 BoneIndex = Asset->Data.Bones.IndexOfByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
		const FAnimationAuthoringClip* Clip = bAnimationPreview ? FindClip() : nullptr;
		if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, Clip, CurrentFrame, Local, Component, Error))
		{
			Report(Error);
			return false;
		}
		BoneWidgetBone = SelectedBone;
		BoneWidgetClip = Clip ? Clip->Id : FGuid();
		BoneWidgetRevision = Asset->Revision;
		BoneWidgetTransform = Component[BoneIndex];
		const FAnimationAuthoringBone& Bone = Asset->Data.Bones[BoneIndex];
		const int32 ParentIndex = Asset->Data.Bones.IndexOfByPredicate([&Bone](const FAnimationAuthoringBone& InBone) { return InBone.Id == Bone.Parent; });
		BoneWidgetParent = ParentIndex == INDEX_NONE ? FTransform::Identity : Component[ParentIndex];
		BoneWidgetEdit = FVoxelAssetEdit();
		BoneWidgetEdit.Type = Clip ? EVoxelAssetEdit::SetKey : EVoxelAssetEdit::SetBone;
		BoneWidgetEdit.Target = BoneWidgetClip;
		BoneWidgetEdit.Secondary = SelectedBone;
		BoneWidgetEdit.Bone = Bone;
		BoneWidgetEdit.Key.Frame = FMath::RoundToInt(CurrentFrame);
		if (Clip)
		{
			const FAnimationAuthoringTrack* Track = Clip->Tracks.FindByPredicate([this](const FAnimationAuthoringTrack& InTrack) { return InTrack.Bone == SelectedBone; });
			const FAnimationAuthoringKey* Existing = Track ? Track->Keys.FindByPredicate([this](const FAnimationAuthoringKey& InKey) { return InKey.Frame == BoneWidgetEdit.Key.Frame; }) : nullptr;
			if (Existing)
			{
				BoneWidgetEdit.Key = *Existing;
			}
		}
		BoneWidgetEdit.Key.LocalTransform = Local[BoneIndex];
		bBoneWidget = true;
	}
	if (Asset->Revision != BoneWidgetRevision || SelectedBone != BoneWidgetBone || (bAnimationPreview && SelectedClip != BoneWidgetClip))
	{
		EndBoneWidget(true);
		return false;
	}
	FTransform NextTransform = BoneWidgetTransform;
	NextTransform.AddToTranslation(InDrag);
	NextTransform.SetRotation((InRotation.Quaternion() * NextTransform.GetRotation()).GetNormalized());
	NextTransform.SetScale3D((NextTransform.GetScale3D() + InScale).ComponentMax(FVector(0.001)));
	const FTransform LocalTransform = NextTransform.GetRelativeTransform(BoneWidgetParent);
	if (BoneWidgetEdit.Type == EVoxelAssetEdit::SetKey)
	{
		BoneWidgetEdit.Key.LocalTransform = LocalTransform;
	}
	else
	{
		BoneWidgetEdit.Bone.LocalTransform = LocalTransform;
	}
	FVoxelAssetData Preview;
	FString Error;
	if (!FVoxelAssetEditing::Stage(Asset->Data, {BoneWidgetEdit}, Preview, Error))
	{
		Report(Error);
		return false;
	}
	BoneWidgetTransform = NextTransform;
	BoneWidgetCandidate = MoveTemp(Preview);
	ViewportWidget->SetData(BoneWidgetCandidate.GetValue(), Asset->RenderMode, Asset->PixelRenderParts);
	ViewportWidget->SetPose(BoneWidgetClip, CurrentFrame);
	return true;
}

void FVoxelAssetToolkit::EndBoneWidget(bool bInCancel)
{
	if (!bBoneWidget)
	{
		return;
	}
	bBoneWidget = false;
	if (!bInCancel && BoneWidgetCandidate.IsSet())
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		FString Error;
		if (!FVoxelAssetEditing::Commit(*Asset, BoneWidgetRevision, BoneWidgetCandidate.GetValue(), LOCTEXT("BoneWidgetTransaction", "Manipulate Bone"), Error))
		{
			Report(Error);
		}
		else
		{
			SaveRecovery();
		}
	}
	BoneWidgetCandidate.Reset();
	Refresh();
}

bool FVoxelAssetToolkit::CanModify() const
{
	return Asset && !bStroke && !bBoneWidget && !bBuilding && !Candidate.IsSet() && !EditTask;
}

bool FVoxelAssetToolkit::CanEditSettings() const
{
	return Asset && !bStroke && !bBoneWidget && !bBuilding && !EditTask;
}

bool FVoxelAssetToolkit::CanEditPart() const
{
	const FVoxelAssetPart* Part = FindPart();
	return CanModify() && Part && !Part->bLocked;
}

const FVoxelAssetPart* FVoxelAssetToolkit::FindPart() const
{
	return Asset ? Asset->Data.Parts.FindByPredicate([this](const FVoxelAssetPart& InPart) { return InPart.Id == SelectedPart; }) : nullptr;
}

const FAnimationAuthoringClip* FVoxelAssetToolkit::FindClip() const
{
	return Asset ? GetDisplayedData().Clips.FindByPredicate([this](const FAnimationAuthoringClip& InClip) { return InClip.Id == SelectedClip; }) : nullptr;
}

bool FVoxelAssetToolkit::ResolveCell(const FVector& InOrigin, const FVector& InDirection, FIntVector& OutCell, FIntVector& OutNormal, FGuid& OutPart) const
{
	if (ViewportWidget->Raycast(InOrigin, InDirection, OutPart, OutCell, OutNormal))
	{
		return true;
	}
	const FVoxelAssetPart* Part = FindPart();
	if (!Part)
	{
		return false;
	}
	FTransform Transform;
	if (!ViewportWidget->GetPartTransform(SelectedPart, Transform))
	{
		return false;
	}
	const FVector LocalOrigin = Transform.InverseTransformPosition(InOrigin);
	const FVector LocalDirection = Transform.InverseTransformVector(InDirection);
	if (FMath::IsNearlyZero(LocalDirection[PlaneAxis]))
	{
		return false;
	}
	const double Distance = (PlaneCoordinate * Part->CellSizeCm - LocalOrigin[PlaneAxis]) / LocalDirection[PlaneAxis];
	if (Distance < 0.0)
	{
		return false;
	}
	const FVector Position = (LocalOrigin + LocalDirection * Distance) / Part->CellSizeCm;
	if (Position.ContainsNaN() || Position.GetAbsMax() > FVoxelAssetLimits().MaxCoordinate + 0.999)
	{
		return false;
	}
	OutCell = FIntVector(FMath::FloorToInt(Position.X), FMath::FloorToInt(Position.Y), FMath::FloorToInt(Position.Z));
	OutCell[PlaneAxis] = PlaneCoordinate;
	OutNormal = FIntVector::ZeroValue;
	OutPart = SelectedPart;
	return true;
}

void FVoxelAssetToolkit::BeginStroke(const FVector& InOrigin, const FVector& InDirection, bool bInBoxSelect)
{
	if (!CanModify() || !ViewportWidget->IsReady())
	{
		return;
	}
	bPlaying = false;
	if (Tool == EVoxelAssetTool::Select && bShowSkeleton && !bInBoxSelect)
	{
		const FGuid Bone = ViewportWidget->PickBone(InOrigin, InDirection);
		if (Bone.IsValid())
		{
			SelectedBone = Bone;
			SelectedKind = EVoxelAssetTreeKind::Bone;
			SelectedId = Bone;
			PrepareOperation(SelectedClip.IsValid() ? EVoxelAssetEdit::SetKey : EVoxelAssetEdit::SetBone);
			ViewportWidget->RefreshWeights();
			return;
		}
	}
	if (bAnimationPreview)
	{
		Report(LOCTEXT("AnimationPreviewModeling", "Animation preview is active. Select a modeling tool to edit voxels in the reference pose."));
		return;
	}
	FGuid PartId;
	FIntVector Cell;
	FIntVector Normal;
	if (!ResolveCell(InOrigin, InDirection, Cell, Normal, PartId))
	{
		return;
	}
	if (SelectedPart != PartId)
	{
		SelectedPart = PartId;
		Selection.Reset();
		RememberSelection();
	}
	SelectedKind = EVoxelAssetTreeKind::Part;
	SelectedId = SelectedPart;
	const FVoxelAssetPart* Part = FindPart();
	if (!Part)
	{
		return;
	}
	if (Tool == EVoxelAssetTool::Select && !bInBoxSelect)
	{
		Selection = {Cell};
		RememberSelection();
		PrepareOperation(EVoxelAssetEdit::SetPart);
		ViewportWidget->RequestRedraw();
		return;
	}
	if (Tool == EVoxelAssetTool::Weight)
	{
		const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
		if (!Bone || Bone->bLocked)
		{
			Report(LOCTEXT("WeightBoneLocked", "Select an unlocked bone before painting weights."));
			return;
		}
	}
	if (Part->bLocked && !bInBoxSelect)
	{
		Report(LOCTEXT("PartLocked", "The part is locked. Unlock it before editing."));
		return;
	}
	bStroke = true;
	bBoxSelect = bInBoxSelect;
	bStrokeValid = false;
	StrokeRevision = Asset->Revision;
	StrokeCells.Reset();
	StrokeWeightFalloff.Reset();
	StrokeSourceCells.Reset();
	for (const FVoxelAssetCell& SourceCell : Part->Cells)
	{
		StrokeSourceCells.Add(SourceCell.Position, SourceCell);
	}
	StrokeEdits.Reset();
	StrokeCandidate.Reset();
	StrokeStart = Cell + ((Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Box || Tool == EVoxelAssetTool::Line) && !bBoxSelect ? Normal : FIntVector::ZeroValue);
	StrokeEnd = StrokeStart;
	if (!bBoxSelect)
	{
		AppendBrush(StrokeStart);
		StageStroke();
	}
	ViewportWidget->RequestRedraw();
}

void FVoxelAssetToolkit::ContinueStroke(const FVector& InOrigin, const FVector& InDirection)
{
	if (!bStroke || Asset->Revision != StrokeRevision)
	{
		EndStroke(true);
		return;
	}
	FGuid PartId;
	FIntVector Cell;
	FIntVector Normal;
	if (!ResolveCell(InOrigin, InDirection, Cell, Normal, PartId) || PartId != SelectedPart)
	{
		return;
	}
	Cell += (Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Box || Tool == EVoxelAssetTool::Line) && !bBoxSelect ? Normal : FIntVector::ZeroValue;
	if (Cell == StrokeEnd)
	{
		return;
	}
	const FIntVector Previous = StrokeEnd;
	StrokeEnd = Cell;
	if (!bBoxSelect && Tool != EVoxelAssetTool::Box && Tool != EVoxelAssetTool::Line && Tool != EVoxelAssetTool::Fill)
	{
		const FIntVector Delta = Cell - Previous;
		const int32 Steps = FMath::Max3(FMath::Abs(Delta.X), FMath::Abs(Delta.Y), FMath::Abs(Delta.Z));
		if (Steps > 8192)
		{
			Report(LOCTEXT("StrokeSpanExceeded", "The stroke exceeds the permitted span. Finish it before continuing."));
			EndStroke(true);
			return;
		}
		for (int32 Step = 1; Step <= Steps; ++Step)
		{
			const FVector Position = FMath::Lerp(FVector(Previous), FVector(Cell), static_cast<double>(Step) / FMath::Max(Steps, 1));
			AppendBrush(FIntVector(FMath::RoundToInt(Position.X), FMath::RoundToInt(Position.Y), FMath::RoundToInt(Position.Z)));
		}
	}
	if (!bBoxSelect)
	{
		StageStroke();
	}
	ViewportWidget->RequestRedraw();
}

void FVoxelAssetToolkit::AppendBrush(const FIntVector& InCell)
{
	for (int32 OffsetZ = -BrushRadius; OffsetZ <= BrushRadius; ++OffsetZ)
	{
		for (int32 OffsetY = -BrushRadius; OffsetY <= BrushRadius; ++OffsetY)
		{
			for (int32 OffsetX = -BrushRadius; OffsetX <= BrushRadius; ++OffsetX)
			{
				const FIntVector Position = InCell + FIntVector(OffsetX, OffsetY, OffsetZ);
				if (Tool == EVoxelAssetTool::Weight)
				{
					const double Distance = FVector(OffsetX, OffsetY, OffsetZ).Size();
					if (Distance > BrushRadius + 0.5) { continue; }
					float& Falloff = StrokeWeightFalloff.FindOrAdd(Position);
					Falloff = FMath::Max(Falloff, static_cast<float>(1.0 - Distance / (BrushRadius + 1.0)));
				}
				StrokeCells.Add(Position);
			}
		}
	}
}

void FVoxelAssetToolkit::StageStroke(bool bInFinal)
{
	const FVoxelAssetPart* Part = FindPart();
	if (!Part || StrokeCells.Num() > FVoxelAssetLimits().MaxCells)
	{
		bStrokeValid = false;
		Report(LOCTEXT("StrokeBudgetExceeded", "The stroke exceeds the cell limit. Cancel it and use a smaller area."));
		return;
	}
	if (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty())
	{
		if (Tool != EVoxelAssetTool::Add && Tool != EVoxelAssetTool::Erase && Tool != EVoxelAssetTool::Paint)
		{
			bStrokeValid = false;
			Report(LOCTEXT("CuboidBrushUnsupported", "Use the voxel region operations for this tool until variable-size brush support is available."));
			return;
		}
		if (StrokeCells.Num() > FVoxelAssetLimits().MaxOperations)
		{
			bStrokeValid = false;
			Report(LOCTEXT("CuboidBrushBudget", "The variable-size voxel stroke exceeds the operation limit."));
			return;
		}
		StrokeEdits.Reset();
		for (const FIntVector& Position : StrokeCells)
		{
			const FVector Minimum = FVector(Position) * Part->CellSizeCm;
			const FVector Maximum = Minimum + FVector(Part->CellSizeCm);
			if (Tool == EVoxelAssetTool::Add && Part->Cuboids.ContainsByPredicate([&](const FVoxelAssetCuboid& Voxel)
			{
				const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
				return Minimum.X < End.X && Maximum.X > Voxel.MinimumCm.X && Minimum.Y < End.Y && Maximum.Y > Voxel.MinimumCm.Y && Minimum.Z < End.Z && Maximum.Z > Voxel.MinimumCm.Z;
			})) continue;
			FVoxelAssetEdit& Region = StrokeEdits.AddDefaulted_GetRef();
			Region.Type = Tool == EVoxelAssetTool::Add ? EVoxelAssetEdit::AddCuboid : Tool == EVoxelAssetTool::Erase ? EVoxelAssetEdit::EraseCuboidRegion : EVoxelAssetEdit::PaintCuboidRegion;
			Region.Target = SelectedPart;
			Region.Cuboid.MinimumCm = Minimum;
			Region.Cuboid.SizeCm = FVector(Part->CellSizeCm);
			Region.Cuboid.Palette = SelectedPalette;
			if (Tool == EVoxelAssetTool::Add && SelectedBone.IsValid())
			{
				FVoxelAssetWeight& Weight = Region.Cuboid.Weights.AddDefaulted_GetRef();
				Weight.Bone = SelectedBone;
			}
		}
		if (StrokeEdits.IsEmpty()) { bStrokeValid = false; return; }
		FVoxelAssetData Preview;
		FString Error;
		bStrokeValid = FVoxelAssetEditing::Stage(Asset->Data, StrokeEdits, Preview, Error);
		if (bStrokeValid)
		{
			StrokeCandidate = MoveTemp(Preview);
			ViewportWidget->SetData(StrokeCandidate.GetValue(), Asset->RenderMode, Asset->PixelRenderParts);
		}
		else Report(FText::FromString(Error));
		return;
	}
	int64 CellCount = 0;
	for (const FVoxelAssetPart& SourcePart : Asset->Data.Parts)
	{
		CellCount += SourcePart.Cells.Num();
	}
	if (!bInFinal && (CellCount >= 10000 || StrokeCells.Num() >= 10000))
	{
		bStrokeValid = true;
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Target = SelectedPart;
	Edit.Secondary = SelectedPalette;
	Edit.Minimum = FIntVector(FMath::Min(StrokeStart.X, StrokeEnd.X), FMath::Min(StrokeStart.Y, StrokeEnd.Y), FMath::Min(StrokeStart.Z, StrokeEnd.Z));
	Edit.Maximum = FIntVector(FMath::Max(StrokeStart.X, StrokeEnd.X), FMath::Max(StrokeStart.Y, StrokeEnd.Y), FMath::Max(StrokeStart.Z, StrokeEnd.Z));
	if (SelectedBone.IsValid())
	{
		FVoxelAssetWeight Weight;
		Weight.Bone = SelectedBone;
		Edit.Weights.Add(Weight);
	}
	if (Tool == EVoxelAssetTool::Box)
	{
		Edit.Type = EVoxelAssetEdit::FillBox;
	}
	else if (Tool == EVoxelAssetTool::Line)
	{
		Edit.Type = EVoxelAssetEdit::DrawLine;
		Edit.Minimum = StrokeStart;
		Edit.Maximum = StrokeEnd;
	}
	else if (Tool == EVoxelAssetTool::Fill)
	{
		Edit.Type = EVoxelAssetEdit::FloodPaint;
		Edit.Minimum = StrokeStart;
	}
	else if (Tool == EVoxelAssetTool::Erase)
	{
		Edit.Type = EVoxelAssetEdit::EraseCells;
		Edit.Selection = StrokeCells.Array();
	}
	else
	{
		Edit.Type = EVoxelAssetEdit::SetCells;
		for (const FIntVector& Position : StrokeCells)
		{
			const FVoxelAssetCell* Previous = StrokeSourceCells.Find(Position);
			if ((Tool == EVoxelAssetTool::Paint || Tool == EVoxelAssetTool::Weight) && !Previous)
			{
				continue;
			}
			if (Tool == EVoxelAssetTool::Add && Previous)
			{
				continue;
			}
			FVoxelAssetCell Cell;
			if (Previous)
			{
				Cell = *Previous;
			}
			else
			{
				Cell.Position = Position;
				Cell.Weights = Edit.Weights;
			}
			if (Tool == EVoxelAssetTool::Weight)
			{
				// A stroke interpolates from its frozen source, not repeatedly from a preview.
				const bool bHasLockedInfluence = Cell.Weights.ContainsByPredicate([this](const FVoxelAssetWeight& InWeight)
				{
					const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([&InWeight](const FAnimationAuthoringBone& InBone) { return InBone.Id == InWeight.Bone; });
					return Bone && Bone->bLocked;
				});
				if (bHasLockedInfluence)
				{
					continue;
				}
				float OldWeight = 0.0f;
				for (const FVoxelAssetWeight& Weight : Cell.Weights)
				{
					if (Weight.Bone == SelectedBone)
					{
						OldWeight += Weight.Weight;
					}
				}
				const float NewWeight = FMath::Lerp(OldWeight, WeightTarget, WeightStrength * StrokeWeightFalloff.FindRef(Position));
				Cell.Weights.RemoveAll([this](const FVoxelAssetWeight& InWeight) { return InWeight.Bone == SelectedBone; });
				Cell.Weights.Sort([](const FVoxelAssetWeight& Left, const FVoxelAssetWeight& Right)
				{
					return Left.Weight == Right.Weight ? Left.Bone.ToString() < Right.Bone.ToString() : Left.Weight > Right.Weight;
				});
				if (Cell.Weights.Num() > 3)
				{
					Cell.Weights.SetNum(3);
				}
				float OtherTotal = 0.0f;
				for (const FVoxelAssetWeight& Weight : Cell.Weights)
				{
					OtherTotal += Weight.Weight;
				}
				if (OtherTotal <= UE_SMALL_NUMBER)
				{
					// No second influence exists to receive removed weight. Preserve a valid binding.
					Cell.Weights.Reset();
					FVoxelAssetWeight Weight;
					Weight.Bone = SelectedBone;
					Weight.Weight = 1.0f;
					Cell.Weights.Add(Weight);
				}
				else
				{
					for (FVoxelAssetWeight& Weight : Cell.Weights)
					{
						Weight.Weight *= (1.0f - NewWeight) / OtherTotal;
					}
					Cell.Weights.RemoveAll([](const FVoxelAssetWeight& InWeight) { return InWeight.Weight <= UE_SMALL_NUMBER; });
					if (NewWeight > UE_SMALL_NUMBER)
					{
						FVoxelAssetWeight Weight;
						Weight.Bone = SelectedBone;
						Weight.Weight = NewWeight;
						Cell.Weights.Add(Weight);
					}
				}
			}
			else
			{
				Cell.Palette = SelectedPalette;
			}
			Edit.Cells.Add(Cell);
		}
	}
	StrokeEdits = {MoveTemp(Edit)};
	const FVector BoxSize = FVector(StrokeEdits[0].Maximum) - FVector(StrokeEdits[0].Minimum) + FVector::OneVector;
	if (CellCount >= 10000 || StrokeCells.Num() >= 10000 || FMath::Abs(BoxSize.X * BoxSize.Y * BoxSize.Z) >= 10000.0)
	{
		// 大范围笔划仅画编辑边界，松开后通过后台 Stage 计算完整候选。
		StrokeCandidate.Reset();
		bStrokeValid = true;
		return;
	}
	FVoxelAssetData Preview;
	FString Error;
	bStrokeValid = FVoxelAssetEditing::Stage(Asset->Data, StrokeEdits, Preview, Error);
	if (bStrokeValid)
	{
		StrokeCandidate = MoveTemp(Preview);
		ViewportWidget->SetData(StrokeCandidate.GetValue(), Asset->RenderMode, Asset->PixelRenderParts);
	}
	else
	{
		StrokeCandidate.Reset();
		Report(Error);
	}
}

void FVoxelAssetToolkit::EndStroke(bool bInCancel)
{
	if (!bStroke)
	{
		return;
	}
	if (!bInCancel && !bBoxSelect && Asset && Asset->Revision == StrokeRevision)
	{
		StageStroke(true);
	}
	bStroke = false;
	const bool bRevisionMatches = Asset && Asset->Revision == StrokeRevision;
	if (!bInCancel && bRevisionMatches && bBoxSelect)
	{
		Selection.Reset();
		if (const FVoxelAssetPart* Part = FindPart())
		{
			const FIntVector Minimum(FMath::Min(StrokeStart.X, StrokeEnd.X), FMath::Min(StrokeStart.Y, StrokeEnd.Y), FMath::Min(StrokeStart.Z, StrokeEnd.Z));
			const FIntVector Maximum(FMath::Max(StrokeStart.X, StrokeEnd.X), FMath::Max(StrokeStart.Y, StrokeEnd.Y), FMath::Max(StrokeStart.Z, StrokeEnd.Z));
			for (const FVoxelAssetCell& Cell : Part->Cells)
			{
				if (Cell.Position.X >= Minimum.X && Cell.Position.Y >= Minimum.Y && Cell.Position.Z >= Minimum.Z && Cell.Position.X <= Maximum.X && Cell.Position.Y <= Maximum.Y && Cell.Position.Z <= Maximum.Z)
				{
					Selection.Add(Cell.Position);
				}
			}
			if (!Part->Cuboids.IsEmpty())
			{
				const FIntVector Span = Maximum - Minimum + FIntVector(1);
				const double Volume = double(Span.X) * Span.Y * Span.Z;
				if (Volume > FVoxelAssetLimits().MaxCells)
				{
					Report(LOCTEXT("CuboidSelectionBudget", "The selected region exceeds the editing grid selection limit."));
				}
				else
				{
					TSet<FIntVector> Occupied;
					for (const FVoxelAssetCuboid& Voxel : Part->Cuboids)
					{
						const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
						FIntVector First, Last;
						for (int32 Axis = 0; Axis < 3; ++Axis)
						{
							First[Axis] = FMath::Max(Minimum[Axis], FMath::FloorToInt(Voxel.MinimumCm[Axis] / Part->CellSizeCm));
							Last[Axis] = FMath::Min(Maximum[Axis], FMath::CeilToInt(End[Axis] / Part->CellSizeCm) - 1);
						}
						for (int32 X = First.X; X <= Last.X; ++X)
							for (int32 Y = First.Y; Y <= Last.Y; ++Y)
								for (int32 Z = First.Z; Z <= Last.Z; ++Z)
								{
									const FVector CellMin = FVector(X, Y, Z) * Part->CellSizeCm;
									const FVector CellMax = CellMin + FVector(Part->CellSizeCm);
									if (CellMin.X < End.X && CellMax.X > Voxel.MinimumCm.X && CellMin.Y < End.Y && CellMax.Y > Voxel.MinimumCm.Y && CellMin.Z < End.Z && CellMax.Z > Voxel.MinimumCm.Z)
										Occupied.Add(FIntVector(X, Y, Z));
								}
					}
					Selection = Occupied.Array();
					Selection.Sort([](const FIntVector& A, const FIntVector& B)
					{
						return A.X != B.X ? A.X < B.X : A.Y != B.Y ? A.Y < B.Y : A.Z < B.Z;
					});
				}
			}
		}
		RememberSelection();
		Operation->Edit.Selection = Selection;
		Details->ForceRefresh();
	}
	else if (!bInCancel && bRevisionMatches && bStrokeValid)
	{
		if (StrokeCandidate.IsSet())
		{
			FString Error;
			bool bCommitted = false;
			{
				TGuardValue<bool> Guard(bRefreshing, true);
				bCommitted = FVoxelAssetEditing::Commit(*Asset, StrokeRevision, StrokeCandidate.GetValue(), LOCTEXT("BrushStroke", "Voxel Stroke"), Error);
			}
			if (!bCommitted)
			{
				Report(Error);
			}
			else
			{
				SaveRecovery();
			}
		}
		else
		{
			ApplyEdits(StrokeEdits, LOCTEXT("BrushStroke", "Voxel Stroke"));
		}
	}
	else if (!bInCancel && !bRevisionMatches)
	{
		Report(LOCTEXT("StrokeSourceChanged", "The source changed; the stroke was discarded."));
	}
	StrokeCandidate.Reset();
	StrokeEdits.Reset();
	StrokeCells.Reset();
	StrokeWeightFalloff.Reset();
	StrokeSourceCells.Reset();
	bStrokeValid = false;
	bBoxSelect = false;
	if (ViewportWidget && Asset)
	{
		ViewportWidget->SetData(GetDisplayedData(), Asset->RenderMode, Asset->PixelRenderParts);
		ViewportWidget->RefreshWeights();
		ViewportWidget->RequestRedraw();
	}
	RebuildTree();
}

#undef LOCTEXT_NAMESPACE

