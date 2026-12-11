#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Common/Asset/AssetRigAttachments.h"
#include "Common/Asset/AssetMeshMaterialEdits.h"
#include "Misc/ITransaction.h"

#include "Voxel/Authoring/VoxelAssetReferences.h"
#include "Voxel/Authoring/VoxelAssetSelectionDetails.h"
#include "Common/Asset/AssetAuthoringToolbar.h"
#include "Common/Asset/AssetWeightBrush.h"
#include "Common/Asset/AssetAuthoringPreviewScene.h"
#include "Common/Asset/AssetSocketModelPreview.h"
#include "Common/Asset/AssetTransformDetails.h"
#include "Common/Asset/AssetPoseImport.h"
#include "Common/Asset/AssetAuthoringWorkspace.h"
#include "Common/Asset/AssetSourceTextureEditor.h"
#include "Common/Asset/SAssetSourceImagePreview.h"
#include "HAL/PlatformTime.h"

#include "Common/Asset/SAssetAnimationTimelinePanel.h"
#include "Common/Asset/SAssetAuthoringOutliner.h"
#include "Common/Asset/SAssetAuthoringDetailsPanel.h"
#include "Voxel/Authoring/SVoxelAssetGeometryTools.h"
#include "Common/Asset/AssetAuthoringToolPanels.h"

#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "Common/Animation/AnimationAuthoring.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Async/Async.h"
#include "Editor.h"
#include "DesktopPlatformModule.h"
#include "IDesktopPlatform.h"
#include "FileHelpers.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Notifications/NotificationManager.h"
#include "DragAndDrop/DecoratedDragDropOp.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/FileManager.h"
#include "Framework/Application/SlateApplication.h"
#include "IStructureDetailsView.h"
#include "IDetailsView.h"
#include "JsonObjectConverter.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorDelegates.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/SVoxelAssetViewport.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelTemplate.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetCommands.h"
#include "VoxelAssetBuildCommit.h"
#include "Common/Asset/AssetBuildFileBackup.h"
#include "WHFrameworkEditorStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "ThumbnailRendering/ThumbnailManager.h"

#define LOCTEXT_NAMESPACE "VoxelAssetToolkit"

namespace VoxelAssetToolkitTabs
{
	const FName Objects(TEXT("VoxelAsset.Objects"));
	const FName Viewport(TEXT("VoxelAsset.Viewport"));
	const FName World(TEXT("VoxelAsset.World"));
	const FName Operation(TEXT("VoxelAsset.Operation"));
	const FName Command(TEXT("VoxelAsset.Command"));
	const FName Timeline(TEXT("VoxelAsset.Timeline"));
	const FName Output(TEXT("VoxelAsset.Output"));
	const FName Extension(TEXT("VoxelAsset.Extension"));
	const FName AI(TEXT("VoxelAsset.AI"));
}

namespace
{
	class FVoxelHierarchyDrag final : public FDecoratedDragDropOp
	{
	public:
		DRAG_DROP_OPERATOR_TYPE(FVoxelHierarchyDrag, FDecoratedDragDropOp)
		TSharedPtr<FVoxelAssetTreeItem> Item;

		static TSharedRef<FVoxelHierarchyDrag> New(const TSharedPtr<FVoxelAssetTreeItem>& InItem)
		{
			TSharedRef<FVoxelHierarchyDrag> Operation = MakeShared<FVoxelHierarchyDrag>();
			Operation->Item = InItem;
			Operation->DefaultHoverText = InItem->Label;
			Operation->Construct();
			return Operation;
		}
	};

	FText VoxelModeLabel(bool bInVariable)
	{
		return bInVariable ? LOCTEXT("VariableVoxelMode", "Variable Size") : LOCTEXT("FixedVoxelMode", "Fixed Grid");
	}

	TSharedRef<SWidget> MakeVoxelModeSelector(TAttribute<bool> InVariable, TDelegate<void(bool)> InApply)
	{
		const FText Fixed = VoxelModeLabel(false);
		const FText Cuboids = VoxelModeLabel(true);
		return SNew(SComboButton)
			.ButtonContent()
			[
				SNew(STextBlock).Text_Lambda([InVariable, Fixed, Cuboids] { return InVariable.Get() ? Cuboids : Fixed; })
			]
			.OnGetMenuContent_Lambda([InApply, Fixed, Cuboids]
			{
				FMenuBuilder Menu(true, nullptr, nullptr, /*bInCloseSelfOnly=*/true);
				Menu.AddMenuEntry(Fixed, FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([InApply]
				{
					InApply.ExecuteIfBound(false);
				})));
				Menu.AddMenuEntry(Cuboids, FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([InApply]
				{
					InApply.ExecuteIfBound(true);
				})));
				return Menu.MakeWidget();
			});
	}


}

namespace
{
	enum class EVoxelPreviewUpdate : uint8
	{
		None = 0,
		Geometry = 1,
		Animation = 2,
		References = 4,
		Collision = 8,
		Materials = 16
	};
	ENUM_CLASS_FLAGS(EVoxelPreviewUpdate);

	EVoxelPreviewUpdate GetPreviewUpdate(const FVoxelAssetData& Data, const FVoxelAssetEdit& Edit)
	{
		switch (Edit.Type)
		{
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
		case EVoxelAssetEdit::SetPose:
		case EVoxelAssetEdit::RemovePose:
			return EVoxelPreviewUpdate::Animation;
		case EVoxelAssetEdit::SetReference:
		case EVoxelAssetEdit::RemoveReference:
			return EVoxelPreviewUpdate::References;
		case EVoxelAssetEdit::SetCollision:
		case EVoxelAssetEdit::RemoveCollision:
			return EVoxelPreviewUpdate::Collision;
		case EVoxelAssetEdit::SetPalette:
		{
			const FVoxelAssetPalette* Previous = Data.Palette.FindByPredicate([&Edit](const FVoxelAssetPalette& Entry)
			{
				return Entry.Id == Edit.Target;
			});
			// Surface controls face culling. Color is also stored in the mesh vertex stream.
			return Previous && (Previous->Surface != Edit.Palette.Surface || Previous->Color != Edit.Palette.Color)
				? EVoxelPreviewUpdate::Geometry : EVoxelPreviewUpdate::Materials;
		}
		case EVoxelAssetEdit::SetRuntimeIKChain:
		case EVoxelAssetEdit::RemoveRuntimeIKChain:
		case EVoxelAssetEdit::SetRuntimeIKChains:
		case EVoxelAssetEdit::SetPartLock:
		case EVoxelAssetEdit::SetMarker:
		case EVoxelAssetEdit::RemoveMarker:
			return EVoxelPreviewUpdate::None;
		default:
			return EVoxelPreviewUpdate::Geometry;
		}
	}

	void RefreshEditPreview(SVoxelAssetViewport& Viewport, const FVoxelAssetData& Data, EVoxelPreviewUpdate Update)
	{
		Viewport.SyncAuthoringPreview(Data, EnumHasAnyFlags(Update, EVoxelPreviewUpdate::Animation),
			EnumHasAnyFlags(Update, EVoxelPreviewUpdate::References), EnumHasAnyFlags(Update, EVoxelPreviewUpdate::Collision),
			EnumHasAnyFlags(Update, EVoxelPreviewUpdate::Materials));
	}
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
	EVoxelPreviewUpdate PreviewUpdate = EVoxelPreviewUpdate::Geometry;
	bool bRefreshTree = true;
	bool bRestoreBonePreview = false;
	TOptional<FVoxelAssetPresentationEdit> Presentation;
};

FVoxelAssetToolkit::FVoxelAssetToolkit()
{
}

FVoxelAssetToolkit::~FVoxelAssetToolkit()
{
	AssetPoseImport::CloseFramePicker(PoseFramePicker);
	FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
	PollRecovery(true);
	CancelEdits();
	if (EditTask)
	{
		EditTask->Future.Wait();
	}
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(ObjectChangedHandle);
	if (GEditor)
	{
		GEditor->UnregisterForUndo(this);
	}
}

void FVoxelAssetToolkit::Init(EToolkitMode::Type InMode, const TSharedPtr<IToolkitHost>& InHost, UVoxelAsset* InAsset, TSharedPtr<SWidget> InAIWidget)
{
	Asset = InAsset;
	RecoveryRevision = Asset->Revision;
	AIWidget = InAIWidget;
	Operation = NewObject<UVoxelAssetOperation>(GetTransientPackage(), NAME_None, RF_Transient);
	Details = SAssetAuthoringDetailsPanel::CreateDetailsView();
	Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateSP(this, &FVoxelAssetToolkit::IsOperationPropertyVisible));
	Details->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly::CreateSPLambda(this, [this](const FPropertyAndParent& P)
	{
		return !SAssetAuthoringDetailsPanel::IsGuidProperty(P.Property) &&
			(!CanModify() || SAssetAuthoringDetailsPanel::IsIdentityProperty(P));
	}));
	CreateSelectionDetails();
	GEditor->RegisterForUndo(this);
	ObjectChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddSP(this, &FVoxelAssetToolkit::HandleObjectChanged);
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &FVoxelAssetToolkit::Tick));
	BindCommands();
	SAssignNew(ViewportWidget, SVoxelAssetViewport).Toolkit(StaticCastSharedRef<FVoxelAssetToolkit>(AsShared()));
	ViewportWidget->GetSocketModels().BindSockets(*Asset, Asset->Data.Sockets);
	AssetTransformDetails::Register(*SelectionDetails->GetDetailsView(), [Weak = TWeakPtr<SVoxelAssetViewport>(ViewportWidget)]
	{
		const TSharedPtr<SVoxelAssetViewport> Viewport = Weak.Pin();
		return Viewport ? Viewport->ReadTransformParent() : FTransform::Identity;
	});
	ViewportWidget->GetSocketModels().RegisterDetails(*SelectionDetails->GetDetailsView(), FVoxelSelectedSocketDetails::StaticStruct(),
		TAttribute<FGuid>::CreateLambda([this]
	{
		return SelectedKind == EVoxelAssetTreeKind::Socket && SelectionProjection.IsValid() ? SelectedId : FGuid();
	}), TAttribute<bool>::CreateLambda([this]
	{
		return GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor &&
			SelectedKind == EVoxelAssetTreeKind::Socket && CanEditSelectionDetails();
	}));
	const FAssetAuthoringWorkspaceTabs Tabs{
		VoxelAssetToolkitTabs::Objects, VoxelAssetToolkitTabs::Viewport, VoxelAssetToolkitTabs::Timeline,
		VoxelAssetToolkitTabs::Output, VoxelAssetToolkitTabs::Extension, VoxelAssetToolkitTabs::AI,
		VoxelAssetToolkitTabs::Operation, VoxelAssetToolkitTabs::World
	};
	const auto Layout = MakeAssetAuthoringWorkspace(TEXT("VoxelAssetEditor_Workspace_v9"), Tabs,
		true, AIWidget.IsValid());
	InitAssetEditor(InMode, InHost, TEXT("VoxelAssetEditor"), Layout, true, true, Asset);
	TSharedRef<FExtender> ToolbarExtension = MakeShared<FExtender>();
	ToolbarExtension->AddToolBarExtension(TEXT("Asset"), EExtensionHook::After, GetToolkitCommands(), FToolBarExtensionDelegate::CreateSP(this, &FVoxelAssetToolkit::ExtendToolbar));
	AddToolbarExtender(ToolbarExtension);
	Refresh();
	Report(LOCTEXT("EditorReady", "Ready. Left-click to draw, Ctrl-click to select, and press Esc to cancel a stroke. Object properties are applied when edited."));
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
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Objects, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnObjects)).SetDisplayName(LOCTEXT("Objects", "Outliner")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Viewport, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnViewport)).SetDisplayName(LOCTEXT("Viewport", "Viewport")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::World, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnWorld)).SetDisplayName(LOCTEXT("World", "World")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Operation, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnOperation)).SetDisplayName(LOCTEXT("Operation", "Details")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Command, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnToolOperation)).SetDisplayName(LOCTEXT("ToolOperation", "Operation")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Timeline, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnTimeline)).SetDisplayName(LOCTEXT("Timeline", "Animation")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Output, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnOutput)).SetDisplayName(LOCTEXT("Output", "Log")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Extension, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnExtension)).SetDisplayName(LOCTEXT("Extension", "Asset")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	if (AIWidget.IsValid())
	{
		InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::AI, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnAI)).SetDisplayName(LOCTEXT("AI", "AI")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	}
}

void FVoxelAssetToolkit::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	for (const FName Tab : {VoxelAssetToolkitTabs::Objects, VoxelAssetToolkitTabs::Viewport, VoxelAssetToolkitTabs::Operation,
		VoxelAssetToolkitTabs::Timeline, VoxelAssetToolkitTabs::Output, VoxelAssetToolkitTabs::Extension, VoxelAssetToolkitTabs::AI,
		VoxelAssetToolkitTabs::World, VoxelAssetToolkitTabs::Command})
	{
		InTabManager->UnregisterTabSpawner(Tab);
	}
	FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);
}

void FVoxelAssetToolkit::AddReferencedObjects(FReferenceCollector& InCollector)
{
	InCollector.AddReferencedObject(Asset);
	InCollector.AddReferencedObject(Operation);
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
			const bool bRefreshWeightView = (Tool == EVoxelAssetTool::Weight) != (InTool == EVoxelAssetTool::Weight);
			Tool = InTool;
			bPlaying = false;
			bAnimationPreview = false;
			if (ViewportWidget)
			{
				ViewportWidget->SetPose(FGuid(), 0.0);
				if (bRefreshWeightView)
				{
					ViewportWidget->RefreshWeights();
				}
			}
		}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify),
			FIsActionChecked::CreateSPLambda(this, [this, InTool] { return Tool == InTool; }));
	};
	BindTool(Commands.Select, EVoxelAssetTool::Select);
	BindTool(Commands.Add, EVoxelAssetTool::Add);
	BindTool(Commands.Erase, EVoxelAssetTool::Erase);
	BindTool(Commands.Paint, EVoxelAssetTool::Paint);
	BindTool(Commands.Fill, EVoxelAssetTool::Fill);
	BindTool(Commands.Box, EVoxelAssetTool::Box);
	BindTool(Commands.Line, EVoxelAssetTool::Line);
	BindTool(Commands.Weight, EVoxelAssetTool::Weight);
	Bindings->MapAction(Commands.NewPart, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreatePart), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.NewBone, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreateBone), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.NewClip, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreateClip), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.SetKey, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::SetKey), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanSetAnimationKey));
	Bindings->MapAction(Commands.DeleteKey, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::RemoveKey), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanRemoveAnimationKey));
	Bindings->MapAction(Commands.Connected, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::SelectConnected), FCanExecuteAction::CreateSPLambda(this, [this] { return CanEditPart(); }));
	Bindings->MapAction(Commands.Extrude, FExecuteAction::CreateSPLambda(this, [this] { PrepareOperation(EVoxelAssetEdit::ExtrudeCells); }), FCanExecuteAction::CreateSPLambda(this, [this] { return CanEditPart(); }));
	Bindings->MapAction(Commands.Mirror, FExecuteAction::CreateSPLambda(this, [this] { PrepareOperation(EVoxelAssetEdit::MirrorCells); }), FCanExecuteAction::CreateSPLambda(this, [this] { return CanEditPart(); }));
	Bindings->MapAction(Commands.Validate, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::Validate));
	Bindings->MapAction(Commands.Bake, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::Build), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.Play, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::TogglePlayback), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanControlPlayback), FIsActionChecked::CreateSPLambda(this, [this] { return bPlaying; }));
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
	Bindings->MapAction(Commands.SoloSelectedPart, FExecuteAction::CreateSPLambda(this, [this]
	{
		EndStroke(true);
		bSoloSelectedPart = !bSoloSelectedPart;
		if (ViewportWidget)
		{
			ViewportWidget->SetData(GetDisplayedData());
		}
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bSoloSelectedPart; }));
	Bindings->MapAction(Commands.ShowWeights, FExecuteAction::CreateSPLambda(this, [this]
	{
		bShowWeights = !bShowWeights;
		ViewportWidget->RefreshWeights();
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bShowWeights; }));
	Bindings->MapAction(Commands.Focus, FExecuteAction::CreateSPLambda(this, [this] { ViewportWidget->FocusContent(); }));
	Bindings->MapAction(FGenericCommands::Get().Delete, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::DeleteSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(FGenericCommands::Get().Duplicate, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::DuplicateSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanDuplicateSelection));
	Bindings->MapAction(FGenericCommands::Get().Copy, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CopySelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanCopyPartSelection));
	Bindings->MapAction(FGenericCommands::Get().Paste, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::PasteSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanPastePartSelection));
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
	using namespace AssetAuthoringToolbar;
	AssetAuthoringToolbar::Build(InBuilder, [this, &Commands](FToolBarBuilder& InBuilder, ESection Section)
	{
		switch (Section)
		{
		case ESection::Tools:
			AddToolModeMenu(InBuilder, FUIAction(), FOnGetContent::CreateSPLambda(this, [this]()
			{
				const FVoxelAssetCommands& ToolCommands = FVoxelAssetCommands::Get();
				return MakeToolModeMenu(GetToolkitCommands(), LOCTEXT("VoxelTools", "Voxel Tools"),
					[&ToolCommands](FMenuBuilder& Menu, const FSlateIcon& NoIcon)
					{
						for (const TSharedPtr<FUICommandInfo>& Command : {ToolCommands.Select, ToolCommands.Add, ToolCommands.Erase,
							ToolCommands.Paint, ToolCommands.Fill, ToolCommands.Box, ToolCommands.Line, ToolCommands.Weight})
						{
							Menu.AddMenuEntry(Command, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
						}
					});
			}), TAttribute<FText>::CreateLambda([this]
			{
				const FVoxelAssetCommands& ToolCommands = FVoxelAssetCommands::Get();
				switch (Tool)
				{
				case EVoxelAssetTool::Select: return ToolCommands.Select->GetLabel();
				case EVoxelAssetTool::Add: return ToolCommands.Add->GetLabel();
				case EVoxelAssetTool::Erase: return ToolCommands.Erase->GetLabel();
				case EVoxelAssetTool::Paint: return ToolCommands.Paint->GetLabel();
				case EVoxelAssetTool::Fill: return ToolCommands.Fill->GetLabel();
				case EVoxelAssetTool::Box: return ToolCommands.Box->GetLabel();
				case EVoxelAssetTool::Line: return ToolCommands.Line->GetLabel();
				case EVoxelAssetTool::Weight: return ToolCommands.Weight->GetLabel();
				default: return LOCTEXT("ModelingModes", "Voxel Modes");
				}
			}), TAttribute<FSlateIcon>::CreateLambda([this]
			{
				const FName Style = FAppStyle::GetAppStyleSetName();
				switch (Tool)
				{
				case EVoxelAssetTool::Erase: return FSlateIcon(Style, "FoliageEditMode.Erase");
				case EVoxelAssetTool::Fill: return FSlateIcon(Style, "FoliageEditMode.SetPaintBucket");
				case EVoxelAssetTool::Box: return FSlateIcon(Style, "EditorViewport.ScaleMode");
				case EVoxelAssetTool::Line: return FSlateIcon(Style, "EditorViewport.TranslateMode");
				case EVoxelAssetTool::Add:
				case EVoxelAssetTool::Weight:
				case EVoxelAssetTool::Paint: return FSlateIcon(Style, "FoliageEditMode.SetPaint");
				default: return FSlateIcon(Style, "EditorViewport.SelectMode");
				}
			}));
			AddToolSettingsMenu(InBuilder, FCanExecuteAction::CreateSPLambda(this, [this]
			{
				return Tool != EVoxelAssetTool::Select;
			}), FOnGetContent::CreateSP(this, &FVoxelAssetToolkit::BuildModelingSettings));
			InBuilder.AddToolBarButton(FUIAction(FExecuteAction::CreateSPLambda(this, [this]
			{
				SVoxelAssetGeometryTools::Open(*Asset, FSimpleDelegate::CreateSP(this, &FVoxelAssetToolkit::Refresh, true, true));
			}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)), NAME_None,
				LOCTEXT("GeometryTools", "Geometry & LOD"),
				LOCTEXT("GeometryToolsTip", "Inspect disconnected geometry, compare candidates and configure static mesh LODs."),
				FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Geometry"));
			break;
		case ESection::Transfer:
			InBuilder.AddComboButton(FUIAction(), FOnGetContent::CreateSP(this, &FVoxelAssetToolkit::BuildTransferMenu),
				LOCTEXT("Transfer", "Transfer"), LOCTEXT("TransferTip", "Import or export source packages and import UE skeletons or animations."),
				FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Import"));
			break;
		case ESection::Preview:
			AssetAuthoringToolbar::AddCaptureMenu(InBuilder, FOnGetContent::CreateSPLambda(this, [this]() -> TSharedRef<SWidget>
			{
				return ViewportWidget ? ViewportWidget->BuildCaptureMenu() : SNullWidget::NullWidget;
			}));
			break;
		case ESection::Build:
			InBuilder.AddToolBarButton(Commands.Validate, NAME_None, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Validate"));
			if (!Asset->IsA<UVoxelTemplate>())
			{
				InBuilder.AddToolBarButton(Commands.Bake, NAME_None, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Build"));
				AddCleanupButton(InBuilder, FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CleanUpBuildOutputs),
					FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
			}
			break;
		}
	});
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnObjects(const FSpawnTabArgs& InArgs)
{
	using FItemPtr = TSharedPtr<FVoxelAssetTreeItem>;
	const TSharedRef<SAssetAuthoringOutlinerTree<FItemPtr>> Hierarchy = SNew(SAssetAuthoringOutlinerTree<FItemPtr>)
		.TreeItemsSource(&Roots)
		.SelectionMode(ESelectionMode::SingleToggle)
		.ClearSelectionOnClick(true)
		.OnGenerateRow_Lambda([this](FItemPtr InItem, const TSharedRef<STableViewBase>& InOwner)
		{
			const bool bGroup = InItem->Kind == EVoxelAssetTreeKind::None;
			const EVoxelAssetTreeKind Kind = bGroup ? InItem->GroupKind : InItem->Kind;
			EAssetOutlinerIcon Icon = EAssetOutlinerIcon::None;
			switch (Kind)
			{
			case EVoxelAssetTreeKind::Part: Icon = EAssetOutlinerIcon::Mesh; break;
			case EVoxelAssetTreeKind::Bone: Icon = EAssetOutlinerIcon::Bone; break;
			case EVoxelAssetTreeKind::Clip: Icon = EAssetOutlinerIcon::Animation; break;
			case EVoxelAssetTreeKind::Palette: Icon = EAssetOutlinerIcon::Material; break;
			case EVoxelAssetTreeKind::Socket: Icon = EAssetOutlinerIcon::Socket; break;
			case EVoxelAssetTreeKind::Collision: Icon = EAssetOutlinerIcon::Collision; break;
			case EVoxelAssetTreeKind::Reference: Icon = EAssetOutlinerIcon::Image; break;
			case EVoxelAssetTreeKind::Pose: Icon = EAssetOutlinerIcon::Pose; break;
			default: break;
			}
			const FSlateBrush* Brush = Kind == EVoxelAssetTreeKind::RuntimeIK
				? FWHFrameworkEditorStyle::Get().GetBrush("VoxelAsset.IK") : SAssetAuthoringOutliner::GetIcon(Icon);
			const FVoxelAssetData& Data = GetDisplayedData();
			const FVoxelAssetPart* Part = InItem->Kind == EVoxelAssetTreeKind::Part
				? Data.Parts.FindByPredicate([&](const FVoxelAssetPart& Entry) { return Entry.Id == InItem->Id; }) : nullptr;
			const FVoxelAssetReference* Reference = InItem->Kind == EVoxelAssetTreeKind::Reference
				? Data.References.FindByPredicate([&](const FVoxelAssetReference& Entry) { return Entry.Id == InItem->Id; }) : nullptr;
			const bool bVisible = Part ? Part->bVisible : Reference && Reference->bVisible;
			TSharedPtr<SInlineEditableTextBlock> EditableLabel;
			if (!bGroup && !InItem->bLocked)
			{
				const TWeakPtr<FVoxelAssetToolkit> Weak = SharedThis(this);
				EditableLabel = SAssetAuthoringOutliner::MakeRenameEditor(InItem->Label,
					TAttribute<bool>::CreateLambda([Weak]
					{
						const auto Toolkit = Weak.Pin();
						return !Toolkit || !Toolkit->CanModify();
					}),
					[Weak, Kind, Id = InItem->Id](FName Name, FText& Error, bool bCommit)
					{
						const auto Toolkit = Weak.Pin();
						return Toolkit && Toolkit->RenameTreeItem(Kind, Id, Name, Error, bCommit);
					});
				InItem->RenameEditor = EditableLabel;
			}
			const TSharedRef<SWidget> Actions = SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.Visibility(Part || Reference ? EVisibility::Visible : EVisibility::Collapsed)
					.IsEnabled_Lambda([this, InItem] { return CanModify() && !InItem->bLocked; })
					.ToolTipText(bVisible ? LOCTEXT("HideTreeItem", "Hide") : LOCTEXT("ShowTreeItem", "Show"))
					.OnClicked_Lambda([this, InItem]
					{
						FVoxelAssetEdit Edit;
						const FVoxelAssetData& Current = GetDisplayedData();
						if (InItem->Kind == EVoxelAssetTreeKind::Part)
						{
							const FVoxelAssetPart* Source = Current.Parts.FindByPredicate([&](const FVoxelAssetPart& Entry) { return Entry.Id == InItem->Id; });
							const FText Label = LOCTEXT("TogglePartVisibility", "Toggle Mesh Visibility");
							bool bChanged = false;
							if (Source && CanModify())
							{
								TGuardValue<bool> Guard(bRefreshing, true);
								bChanged = FVoxelAssetEditing::SetPartVisibility(*Asset, Source->Id, !Source->bVisible, Label);
							}
							if (bChanged)
							{
								Refresh();
								Report(Label.ToString());
								SaveRecovery();
							}
							return FReply::Handled();
						}
						else
						{
							const FVoxelAssetReference* Source = Current.References.FindByPredicate([&](const FVoxelAssetReference& Entry) { return Entry.Id == InItem->Id; });
							if (!Source) return FReply::Handled();
							Edit.Type = EVoxelAssetEdit::SetReference;
							Edit.Reference = *Source;
							Edit.Reference.bVisible = !Source->bVisible;
						}
						ApplyEdits({Edit}, LOCTEXT("ToggleTreeVisibility", "Toggle Visibility"));
						return FReply::Handled();
					})
					[SNew(SImage).Image(FAppStyle::GetBrush(bVisible ? "Level.VisibleIcon16x" : "Level.NotVisibleIcon16x"))]
				];
			return SNew(SAssetAuthoringOutlinerRow<FItemPtr>, InOwner, bGroup)
			.OnDragDetected_Lambda([this, InItem](const FGeometry&, const FPointerEvent& Event)
			{
				return Event.IsMouseButtonDown(EKeys::LeftMouseButton) && CanModify() && !InItem->bLocked &&
					(InItem->Kind == EVoxelAssetTreeKind::Part || InItem->Kind == EVoxelAssetTreeKind::Bone)
					? FReply::Handled().BeginDragDrop(FVoxelHierarchyDrag::New(InItem)) : FReply::Unhandled();
			})
			.OnCanAcceptDrop_Lambda([](const FDragDropEvent& Event, EItemDropZone, TSharedPtr<FVoxelAssetTreeItem> Target) -> TOptional<EItemDropZone>
			{
				const TSharedPtr<FVoxelHierarchyDrag> Drag = Event.GetOperationAs<FVoxelHierarchyDrag>();
				return Drag && Drag->Item != Target && (Drag->Item->Kind == Target->Kind || Drag->Item->Kind == Target->GroupKind) && !Target->bLocked
					? TOptional<EItemDropZone>(EItemDropZone::OntoItem) : TOptional<EItemDropZone>();
			})
			.OnAcceptDrop_Lambda([this](const FDragDropEvent& Event, EItemDropZone, TSharedPtr<FVoxelAssetTreeItem> Target)
			{
				const TSharedPtr<FVoxelHierarchyDrag> Drag = Event.GetOperationAs<FVoxelHierarchyDrag>();
				return Drag && ReparentTreeItem(Drag->Item, Target) ? FReply::Handled() : FReply::Unhandled();
			})
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1)
				[SAssetAuthoringOutliner::MakeRowContent(Brush, InItem->Label, bGroup, FText::GetEmpty(), Actions, EditableLabel)]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					InItem->Kind == EVoxelAssetTreeKind::Bone && Asset
						? MakeAssetBoneDragHandle(*Asset, InItem->Id, InItem->Label) : SNullWidget::NullWidget
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0)
				[
					SNew(STextBlock).Text(LOCTEXT("PoseInUse", "In Use"))
					.Visibility_Lambda([this, InItem]
					{
						return InItem->Kind == EVoxelAssetTreeKind::Pose && UsedPose == InItem->Id ? EVisibility::Visible : EVisibility::Collapsed;
					})
				]
			];
		})
		.OnGetChildren_Lambda([](FItemPtr InItem, TArray<FItemPtr>& OutChildren) { OutChildren = InItem->Children; })
		.OnSelectionChanged(this, &FVoxelAssetToolkit::SelectItem);
	Tree = Hierarchy;
	Hierarchy->BuildMenu = [this](FItemPtr Item) { return BuildObjectMenu(*Item); };
	const TArray<FAssetOutlinerFilter> Filters = {
		{0, LOCTEXT("FilterAll", "All types")},
		{static_cast<int32>(EVoxelAssetTreeKind::Part), LOCTEXT("FilterParts", "Meshes")},
		{static_cast<int32>(EVoxelAssetTreeKind::Bone), LOCTEXT("FilterBones", "Bones")},
		{static_cast<int32>(EVoxelAssetTreeKind::Clip), LOCTEXT("FilterClips", "Animations")},
		{static_cast<int32>(EVoxelAssetTreeKind::Palette), LOCTEXT("FilterPalette", "Palette")},
		{static_cast<int32>(EVoxelAssetTreeKind::Socket), LOCTEXT("FilterSockets", "Sockets")},
		{static_cast<int32>(EVoxelAssetTreeKind::Collision), LOCTEXT("FilterCollision", "Collision")},
		{static_cast<int32>(EVoxelAssetTreeKind::RuntimeIK), LOCTEXT("FilterRuntimeIK", "IKs")},
		{static_cast<int32>(EVoxelAssetTreeKind::Reference), LOCTEXT("FilterReferences", "Images")},
		{static_cast<int32>(EVoxelAssetTreeKind::Pose), LOCTEXT("FilterPoses", "Poses")}
	};
	return SNew(SDockTab)
	[
		SNew(SAssetAuthoringOutliner).Tree(Hierarchy).Filters(Filters)
			.Search_Lambda([this] { return FText::FromString(Search); })
			.Filter_Lambda([this] { return static_cast<int32>(HierarchyFilter); })
			.OnSearchChanged_Lambda([this](const FText& Text)
			{
				const FString NextSearch = Text.ToString();
				if (Search != NextSearch)
				{
					Search = NextSearch;
					RebuildTree();
				}
			})
			.OnFilterChanged([this](int32 Type)
			{
				HierarchyFilter = static_cast<EVoxelAssetTreeKind>(Type);
				RebuildTree();
			})
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnViewport(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		AssetAuthoringPreviewScene::MakeViewportPanel(ViewportWidget.ToSharedRef(), TAttribute<FText>::CreateLambda([this]
		{
			const FVoxelAssetPart* Part = FindPart();
			FString Brush;
			if (Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Line)
			{
				const FVector Size = GetBrushVoxelSize();
				Brush = bVariableSizeBrush
					? FText::Format(LOCTEXT("VariableBrushSize", "Brush: Variable Size · {0} × {1} × {2} cm"),
						FText::AsNumber(Size.X), FText::AsNumber(Size.Y), FText::AsNumber(Size.Z)).ToString()
					: LOCTEXT("FixedBrushSize", "Brush: Fixed Grid").ToString();
				if (Part)
				{
					Brush += FText::Format(LOCTEXT("PartModeInViewport", " | Mesh: {0}"),
						VoxelModeLabel(Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty())).ToString();
				}
				Brush = TEXT("\n") + Brush;
			}
			return FText::FromString(FString::Printf(TEXT("%d selected | %s | %s%s\n%s"), Selection.Num(),
				UsedPose.IsValid() ? TEXT("Pose Preview") : bAnimationPreview ? TEXT("Animation Preview") : TEXT("Reference Pose"), Candidate.IsSet() ? TEXT("Preview") : TEXT("Source"),
				*Brush,
				ViewportWidget ? *ViewportWidget->GetStatus() : TEXT("")));
		}))
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnWorld(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)[ViewportWidget->MakeWorldSettings()];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnToolOperation(const FSpawnTabArgs& InArgs)
{
	Details->SetObject(Operation);
	const TSharedRef<SWidget> Footer = SNew(SVerticalBox)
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
		SNew(SButton).Text(LOCTEXT("RunOperation", "Run Operation"))
			.Visibility_Lambda([this]
			{
				return Operation->Edit.Type != EVoxelAssetEdit::None && !IsEditingDetailsProperty()
					? EVisibility::Visible : EVisibility::Collapsed;
			})
			.IsEnabled_Lambda([this]
			{
				switch (Operation->Edit.Type)
				{
				case EVoxelAssetEdit::SetKey: return CanSetAnimationKey();
				case EVoxelAssetEdit::RemoveKey: return CanRemoveAnimationKey();
				case EVoxelAssetEdit::AutoBind: return CanModify();
				default: return CanModify();
				}
			})
			.OnClicked(this, &FVoxelAssetToolkit::ApplyOperation)
	];

	return SNew(SDockTab)
	[
		SNew(SAssetAuthoringDetailsPanel)
		.Body(SNew(SBox).Visibility_Lambda([this]
		{
			return Operation->Edit.Type != EVoxelAssetEdit::None && !IsEditingDetailsProperty() ? EVisibility::Visible : EVisibility::Collapsed;
		})[Details.ToSharedRef()])
		.Footer(Footer)
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnOperation(const FSpawnTabArgs& InArgs)
{
	const TSharedRef<SDockTab> Tab = SNew(SDockTab)
	[
		SAssignNew(SelectionPanel, SAssetAuthoringDetailsPanel)
		.Heading_Lambda([this]
		{
			const FVoxelAssetData& Data = GetDisplayedData();
			auto Describe = [this](const auto& Items, const FText& Type)
			{
				const auto* Item = Items.FindByPredicate([this](const auto& Value) { return Value.Id == SelectedId; });
				return Item ? FText::Format(LOCTEXT("SelectionHeading", "{0} · {1}"), Type, FText::FromName(Item->Name))
					: LOCTEXT("SelectObjectHeading", "Select an object in the Outliner to view its details.");
			};
			switch (SelectedKind)
			{
			case EVoxelAssetTreeKind::Part:
				if (const FVoxelAssetPart* Mesh = Data.Parts.FindByPredicate([this](const FVoxelAssetPart& Value) { return Value.Id == SelectedId; }))
				{
					const TOptional<int32> Count = ViewportWidget->GetDisplayedTriangleCount(SelectedId);
					return Count.IsSet() ? FText::Format(LOCTEXT("MeshTriangles", "Mesh · {0} · {1} triangles"),
						FText::FromName(Mesh->Name), FText::AsNumber(Count.GetValue())) :
						FText::Format(LOCTEXT("MeshUpdating", "Mesh · {0}"), FText::FromName(Mesh->Name));
				}
				break;
			case EVoxelAssetTreeKind::Bone: return Describe(Data.Bones, LOCTEXT("DetailBone", "Bone"));
			case EVoxelAssetTreeKind::Clip: return Describe(Data.Clips, LOCTEXT("DetailAnimation", "Animation"));
			case EVoxelAssetTreeKind::Palette: return Describe(Data.Palette, LOCTEXT("DetailPalette", "Palette"));
			case EVoxelAssetTreeKind::Socket: return Describe(Data.Sockets, LOCTEXT("DetailSocket", "Socket"));
			case EVoxelAssetTreeKind::RuntimeIK:
				if (const FVoxelAssetIKChain* Chain = Data.RuntimeIKChains.FindByPredicate([this](const FVoxelAssetIKChain& Entry) { return Entry.Id == SelectedId; }))
					return FText::Format(LOCTEXT("DetailRuntimeIK", "IK · {0}"), FText::FromName(Chain->Goal));
				return LOCTEXT("DetailRuntimeIKEmpty", "IK");
			case EVoxelAssetTreeKind::Collision: return Describe(Data.Collision, LOCTEXT("DetailCollision", "Collision"));
			case EVoxelAssetTreeKind::Pose: return Describe(Data.Poses, LOCTEXT("DetailPose", "Pose"));
			case EVoxelAssetTreeKind::Reference:
				if (const FVoxelAssetReference* Reference = Data.References.FindByPredicate([this](const FVoxelAssetReference& Value) { return Value.Id == SelectedId; }))
				{
					const FName ImageName = Reference->GetName();
					return FText::Format(LOCTEXT("DetailReference", "Reference Image · {0}"), FText::FromName(ImageName));
				}
				break;
			default: break;
			}
			return LOCTEXT("SelectObjectHeading", "Select an object in the Outliner to view its details.");
		})
		.Preview(SAssignNew(SelectionPreview, SAssetSourceImagePreview))
		.Body(
			SNew(SBox).Visibility_Lambda([this] { return SelectionProjection.IsValid() ? EVisibility::Visible : EVisibility::Collapsed; })
			[
				SelectionDetails->GetWidget().ToSharedRef()
			])
	];
	RefreshSelectionPreview();
	return Tab;
}

void FVoxelAssetToolkit::RefreshSelectionPreview()
{
	if (!SelectionPanel || !SelectionPreview) return;
	const FVoxelAssetData& Data = GetDisplayedData();
	if (SelectedKind == EVoxelAssetTreeKind::Reference)
	{
		const FVoxelAssetReference* Image = Data.References.FindByPredicate([this](const auto& Entry) { return Entry.Id == SelectedId; });
		if (Image)
		{
			const FAssetSourceTexture* Embedded = Image->EmbeddedTexture.HasPixels() ? &Image->EmbeddedTexture : nullptr;
			SelectionPreview->SetImage(Embedded, {}, {}, Embedded ? nullptr : Image->Texture.LoadSynchronous());
			SelectionPanel->SetPreviewVisible(true);
			return;
		}
	}
	else if (SelectedKind == EVoxelAssetTreeKind::Palette)
	{
		const FVoxelAssetPalette* Palette = Data.Palette.FindByPredicate([this](const auto& Entry) { return Entry.Id == SelectedId; });
		if (Palette)
		{
			SelectionPreview->SetImage(nullptr, Palette->Color, Palette->Material.ToSoftObjectPath());
			SelectionPanel->SetPreviewVisible(true);
			return;
		}
	}
	SelectionPanel->SetPreviewVisible(false);
	SelectionPreview->SetImage(nullptr);
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildModelingSettings()
{
	if (Tool == EVoxelAssetTool::Weight)
	{
		return BuildWeightBrushSettings();
	}
	const bool bDrawsVoxels = Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Line;
	const bool bBrush = Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Erase ||
		Tool == EVoxelAssetTool::Paint;
	const bool bPalette = Tool != EVoxelAssetTool::Erase;
	const TSharedRef<SHorizontalBox> Dimensions = SNew(SHorizontalBox);
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const FText Label = Axis == 0 ? LOCTEXT("VoxelLength", "X") : Axis == 1 ? LOCTEXT("VoxelWidth", "Y") : LOCTEXT("VoxelHeight", "Z");
		Dimensions->AddSlot().FillWidth(1).Padding(2)
		[
			SNew(SNumericEntryBox<double>).AllowSpin(true).MinValue(0.125).MaxValue(1000.0).MinSliderValue(0.125).MaxSliderValue(25.0)
				.Label()[SNew(STextBlock).Text(Label)]
				.Value_Lambda([this, Axis]() -> TOptional<double> { return GetBrushVoxelSize()[Axis]; })
				.OnValueChanged_Lambda([this, Axis](double Value) { BrushVoxelSize[Axis] = Value; })
				.OnValueCommitted_Lambda([this, Axis](double Value, ETextCommit::Type) { BrushVoxelSize[Axis] = Value; })
		];
	}

	return SNew(SBox).WidthOverride(380)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox).Visibility(bDrawsVoxels ? EVisibility::Visible : EVisibility::Collapsed)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[
				SNew(STextBlock).Text(LOCTEXT("BrushVoxelMode", "Brush Mode"))
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				MakeVoxelModeSelector(TAttribute<bool>::CreateLambda([this] { return bVariableSizeBrush; }),
					TDelegate<void(bool)>::CreateSPLambda(this, [this](bool bVariable)
					{
						if (CanEditSettings())
						{
							bVariableSizeBrush = bVariable;
							ViewportWidget->RequestRedraw();
						}
					}))
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SVerticalBox).Visibility_Lambda([this, bDrawsVoxels]
			{
				return bDrawsVoxels && bVariableSizeBrush ? EVisibility::Visible : EVisibility::Collapsed;
			})
			+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("VoxelDimensions", "New voxel dimensions (cm)"))]
			+ SVerticalBox::Slot().AutoHeight()[Dimensions]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(STextBlock)
			.Visibility_Lambda([this, bDrawsVoxels]
			{
				return bDrawsVoxels && !bVariableSizeBrush ? EVisibility::Visible : EVisibility::Collapsed;
			})
			.Text(LOCTEXT("FixedVoxelToolSize", "Fixed Grid uses the target mesh's cell size."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox).Visibility(bBrush ? EVisibility::Visible : EVisibility::Collapsed)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Brush", "Brush Radius"))]
			+ SHorizontalBox::Slot().FillWidth(1).Padding(4, 0)
			[
				SNew(SNumericEntryBox<int32>).AllowSpin(true).MinValue(0).MaxValue(16).MinSliderValue(0).MaxSliderValue(16).Value_Lambda([this] { return TOptional<int32>(BrushRadius); })
				.OnValueChanged_Lambda([this](int32 InValue) { BrushRadius = InValue; })
				.OnValueCommitted_Lambda([this](int32 InValue, ETextCommit::Type) { BrushRadius = InValue; })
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
			SNew(SHorizontalBox).Visibility(bPalette ? EVisibility::Visible : EVisibility::Collapsed)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[SNew(STextBlock).Text(LOCTEXT("ToolPaletteLabel", "Palette"))]
			+ SHorizontalBox::Slot().FillWidth(1)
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
		]
	];
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildWeightBrushSettings()
{
	const TSharedRef<SVerticalBox> Settings = SNew(SVerticalBox);
	auto AddWeightSetting = [&Settings](const FText& Label, float& Setting)
	{
		Settings->AddSlot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)[SNew(STextBlock).Text(Label)]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SNumericEntryBox<float>).AllowSpin(true).MinValue(0).MaxValue(1).MinSliderValue(0).MaxSliderValue(1)
					.Value_Lambda([&Setting] { return TOptional<float>(Setting); })
					.OnValueChanged_Lambda([&Setting](float Value) { Setting = Value; })
					.OnValueCommitted_Lambda([&Setting](float Value, ETextCommit::Type) { Setting = Value; })
			]
		];
	};
	AddWeightSetting(LOCTEXT("WeightTarget", "Target Weight"), WeightTarget);
	AddWeightSetting(LOCTEXT("WeightStrength", "Strength"), WeightStrength);
	Settings->AddSlot().AutoHeight().Padding(4)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
		[SNew(STextBlock).Text(LOCTEXT("WeightBrushRadius", "Radius (cells)"))]
		+ SHorizontalBox::Slot().FillWidth(1)
		[
			SNew(SNumericEntryBox<int32>).AllowSpin(true).MinValue(0).MaxValue(16).MinSliderValue(0).MaxSliderValue(16)
				.Value_Lambda([this] { return TOptional<int32>(WeightBrushRadius); })
				.OnValueChanged_Lambda([this](int32 Value) { WeightBrushRadius = Value; })
				.OnValueCommitted_Lambda([this](int32 Value, ETextCommit::Type) { WeightBrushRadius = Value; })
		]
	];
	return SNew(SBox).WidthOverride(240)[Settings];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnTimeline(const FSpawnTabArgs& InArgs)
{
	FAssetAnimationTimelineBindings Timeline;
	Timeline.ReadClip = [this] { return FindClip(); };
	Timeline.ReadBones = [this](TArray<FAnimationAuthoringBone>& Bones) { Bones = GetDisplayedData().Bones; };
	Timeline.ReadBone = [this] { return SelectedBone; };
	Timeline.ReadFrame = [this] { return CurrentFrame; };
	Timeline.ReadLayer = [this] { return AnimationKeyLayer; };
	Timeline.ReadRevision = [this] { return Asset->Revision; };
	Timeline.SelectBone = [this](FGuid Bone, double Frame, FGuid Layer) { SelectAnimationBone(Bone, Frame, Layer); };
	Timeline.SelectLayer = [this](FGuid Layer) { AnimationKeyLayer = Layer; };
	Timeline.Scrub = [this](double Frame)
	{
		bPlaying = false;
		SetFrame(Frame);
	};
	Timeline.IsPlaying = [this] { return bPlaying; };
	Timeline.CanControlPlayback = [this] { return CanControlPlayback(); };
	Timeline.TogglePlayback = [this] { TogglePlayback(); };
	Timeline.ReadPlaybackRate = [this] { return PlaybackRate; };
	Timeline.SetPlaybackRate = [this](float Rate) { PlaybackRate = Rate; };
	Timeline.CanEditClip = [this]
	{
		const FAnimationAuthoringClip* Clip = FindClip();
		return Clip && !Clip->bLocked && CanModify();
	};
	Timeline.CanEditTrack = [this] { return CanEditAnimationTrack(); };
	Timeline.CommitClip = [this](const FAnimationAuthoringClip& Clip, const FGuid& Revision, const FText& Transaction)
	{
		if (!CanModify() || Revision != Asset->Revision)
		{
			Report(LOCTEXT("TimelineConflict", "The source changed or another edit is pending. The timeline edit was not applied."));
			return false;
		}
		FVoxelAssetEdit Edit;
		Edit.Type = EVoxelAssetEdit::SetClip;
		Edit.Clip = Clip;
		return ApplyEdits({Edit}, Transaction);
	};
	Timeline.ReportError = [this](const FString& Error) { Report(Error); };
	Timeline.CanSetKey = [this] { return CanSetAnimationKey(); };
	Timeline.CanRemoveKey = [this] { return CanRemoveAnimationKey(); };
	Timeline.EditPose = [this]
	{
		bPlaying = false;
		PrepareOperation(EVoxelAssetEdit::SetKey);
		if (const TSharedPtr<FTabManager> Manager = GetAssociatedTabManager())
		{
			Manager->TryInvokeTab(VoxelAssetToolkitTabs::Operation);
		}
	};
	Timeline.SetKey = [this] { SetKey(); };
	Timeline.RemoveKey = [this] { RemoveKey(); };
	Timeline.SavePose = [this] { SavePose(); };
	return SNew(SDockTab)[SAssignNew(AnimationTimeline, SAssetAnimationTimelinePanel).Bindings(MoveTemp(Timeline))];
}

void FVoxelAssetToolkit::SelectAnimationBone(FGuid InBone, double InFrame, FGuid InLayer)
{
	if (!FindClip() || !GetDisplayedData().Bones.ContainsByPredicate([InBone](const FAnimationAuthoringBone& Bone) { return Bone.Id == InBone; }))
	{
		return;
	}
	EndBoneWidget(true);
	bPlaying = false;
	SelectedBone = InBone;
	AnimationKeyLayer = InLayer;
	SelectedKind = EVoxelAssetTreeKind::Bone;
	SelectedId = InBone;
	PrepareOperation(InLayer.IsValid() ? EVoxelAssetEdit::SetBone : EVoxelAssetEdit::SetKey);
	SetFrame(InFrame);
	UpdateTimelineSummary();
	if (ViewportWidget)
	{
		ViewportWidget->RefreshWeights();
		ViewportWidget->RequestRedraw();
	}
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnOutput(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot().FillHeight(1)
		[
			SNew(SMultiLineEditableTextBox).IsReadOnly(true).AutoWrapText(true)
			.Text_Lambda([this] { return OutputText; })
		]
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnExtension(const FSpawnTabArgs& InArgs)
{
	AssetDetails = SAssetAuthoringDetailsPanel::CreateDetailsView();
	FVoxelAssetReferences::Register(*AssetDetails, Asset.Get(), TDelegate<bool()>::CreateSP(this, &FVoxelAssetToolkit::CanEditSettings),
		TDelegate<void(const FText&)>::CreateSPLambda(this, [this](const FText& Error)
		{
			if (!Error.IsEmpty())
			{
				Report(Error);
				AssetDetails->RequestForceRefresh();
			}
			else
			{
				SaveRecovery();
				Refresh(false);
			}
		}));
	AssetDetails->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly::CreateSPLambda(this, [this](const FPropertyAndParent& Entry)
	{
		return !SAssetAuthoringDetailsPanel::IsGuidProperty(Entry.Property) && !CanEditSettings();
	}));
	AssetDetailsRevision = Asset->Revision;
	AssetDetailsBuild = Asset->LastBuild.Id;
	bAssetDetailsBuildSaved = Asset->LastBuild.bSaved;
	AssetDetails->SetObject(Asset.Get());
	return SNew(SDockTab)[SNew(SAssetAuthoringDetailsPanel).Body(AssetDetails)];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnAI(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		AIWidget.IsValid() ? AIWidget.ToSharedRef() : StaticCastSharedRef<SWidget>(SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("NoAIExtension", "AI tools are not available for this asset.")))
	];
}

bool FVoxelAssetToolkit::RenameTreeItem(EVoxelAssetTreeKind Kind, FGuid Id, FName Name, FText& Error, bool bCommit)
{
	if (!CanModify() || Name.IsNone())
	{
		Error = LOCTEXT("CannotRename", "This item cannot be renamed.");
		return false;
	}
	if (Kind == EVoxelAssetTreeKind::Part)
	{
		const FGuid PreviousRevision = Asset->Revision;
		const FText Label = LOCTEXT("RenameMesh", "Rename Mesh");
		{
			TGuardValue<bool> Guard(bRefreshing, true);
			if (!FVoxelAssetEditing::RenameMesh(*Asset, Id, Name, bCommit, Label, Error)) return false;
		}
		if (Asset->Revision != PreviousRevision)
		{
			Refresh(false);
			Report(Label);
			SaveRecovery();
		}
		return true;
	}
	FVoxelAssetEdit Edit;
	Edit.Target = Id;
	TOptional<FVoxelAssetPresentationEdit> Presentation;
	const auto Rename = [&Edit, &Presentation, Id, Name, &Error, bCommit](const auto& Entries, auto Member, auto& Candidate, EVoxelAssetEdit Type)
	{
		const auto* Entry = Entries.FindByPredicate([Id](const auto& Value) { return Value.Id == Id; });
		if (!Entry) return false;
		if constexpr (requires { Entry->bLocked; })
		{
			if (Entry->bLocked) return false;
		}
		if (Entries.ContainsByPredicate([Id, Name, Member](const auto& Value) { return Value.Id != Id && Value.*Member == Name; }))
		{
			Error = LOCTEXT("DuplicateName", "Choose a unique name for this type of item.");
			return false;
		}
		if (bCommit && Entry->*Member != Name)
		{
			Edit.Type = Type;
			Candidate = *Entry;
			Candidate.*Member = Name;
			using EntryType = std::remove_reference_t<decltype(Candidate)>;
			const FProperty* NameProperty = FindFProperty<FProperty>(EntryType::StaticStruct(), TEXT("Name"));
			if (NameProperty && FVoxelAssetEditing::IsPresentationProperty(Type, *NameProperty))
			{
				Presentation.Emplace(FVoxelAssetPresentationEdit{Type, Id, TEXT("Name")});
			}
		}
		return true;
	};
	const FVoxelAssetData& Data = Asset->Data;
	bool bValid = false;
	switch (Kind)
	{
	case EVoxelAssetTreeKind::Bone:
		bValid = Rename(Data.Bones, &FAnimationAuthoringBone::Name, Edit.Bone, EVoxelAssetEdit::SetBone);
		break;
	case EVoxelAssetTreeKind::Clip:
		bValid = Rename(Data.Clips, &FAnimationAuthoringClip::Name, Edit.Clip, EVoxelAssetEdit::SetClip);
		break;
	case EVoxelAssetTreeKind::Palette:
		bValid = Rename(Data.Palette, &FVoxelAssetPalette::Name, Edit.Palette, EVoxelAssetEdit::SetPalette);
		break;
	case EVoxelAssetTreeKind::Socket:
		bValid = Rename(Data.Sockets, &FVoxelAssetSocket::Name, Edit.Socket, EVoxelAssetEdit::SetSocket);
		break;
	case EVoxelAssetTreeKind::RuntimeIK:
		bValid = Rename(Data.RuntimeIKChains, &FVoxelAssetIKChain::Goal, Edit.RuntimeIKChain, EVoxelAssetEdit::SetRuntimeIKChain);
		break;
	case EVoxelAssetTreeKind::Collision:
		bValid = Rename(Data.Collision, &FVoxelAssetCollision::Name, Edit.Collision, EVoxelAssetEdit::SetCollision);
		break;
	case EVoxelAssetTreeKind::Reference:
		bValid = Rename(Data.References, &FVoxelAssetReference::Name, Edit.Reference, EVoxelAssetEdit::SetReference);
		break;
	case EVoxelAssetTreeKind::Pose:
		bValid = Rename(Data.Poses, &FVoxelAssetPose::Name, Edit.Pose, EVoxelAssetEdit::SetPose);
		break;
	default:
		break;
	}
	if (!bValid && Error.IsEmpty()) Error = LOCTEXT("CannotRename", "This item cannot be renamed.");
	if (!bValid || !bCommit || Edit.Type == EVoxelAssetEdit::None) return bValid;
	return ApplyEdits({MoveTemp(Edit)}, LOCTEXT("RenameItem", "Rename Voxel Item"), false, {}, Presentation);
}

TSharedPtr<SWidget> FVoxelAssetToolkit::BuildObjectMenu(const FVoxelAssetTreeItem& InItem)
{
	FMenuBuilder Menu(true, GetToolkitCommands());
	SAssetAuthoringOutliner::AddRenameAction(Menu, InItem.RenameEditor);
	const FVoxelAssetCommands& Commands = FVoxelAssetCommands::Get();
	const FGenericCommands& Generic = FGenericCommands::Get();
	const FSlateIcon NoIcon(FCoreStyle::Get().GetStyleSetName(), "NoBrush");
	auto Edit = [this, &Menu](EVoxelAssetEdit Type, FText Label)
	{
		Menu.AddMenuEntry(Label, FText(), FSlateIcon(), FUIAction(
			FExecuteAction::CreateSPLambda(this, [this, Type] { PrepareOperation(Type); })));
	};
	if (InItem.Kind == EVoxelAssetTreeKind::None)
	{
		switch (InItem.GroupKind)
		{
		case EVoxelAssetTreeKind::Part: Menu.AddMenuEntry(Commands.NewPart, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon); break;
		case EVoxelAssetTreeKind::Bone:
			Menu.AddMenuEntry(Commands.NewBone, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			break;
		case EVoxelAssetTreeKind::RuntimeIK:
			Menu.AddMenuEntry(LOCTEXT("NewRuntimeIK", "New IK"), FText(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this]
				{
					FVoxelAssetEdit Change;
					Change.Type = EVoxelAssetEdit::SetRuntimeIKChain;
					int32 Index = 1;
					FName Goal;
					do
					{
						Goal = FName(*FString::Printf(TEXT("IK%d"), Index++));
					}
					while (Asset->Data.RuntimeIKChains.ContainsByPredicate([Goal](const FVoxelAssetIKChain& Chain) { return Chain.Goal == Goal; }));
					FVoxelAssetIKChain& Chain = Change.RuntimeIKChain;
					Chain.Id = FGuid::NewGuid();
					Chain.Goal = Goal;
					Chain.Solver = EVoxelRuntimeIKSolver::BoneTransform;
					Chain.EndBone = Asset->Data.Bones[0].Id;
					const FGuid Id = Chain.Id;
					ApplyEdits({Change}, LOCTEXT("NewRuntimeIKTransaction", "New IK"), false,
						[this, Id] { SelectedKind = EVoxelAssetTreeKind::RuntimeIK; SelectedId = Id; });
				}), FCanExecuteAction::CreateSPLambda(this, [this] { return CanModify() && !Asset->Data.Bones.IsEmpty(); })));
			break;
		case EVoxelAssetTreeKind::Clip: Menu.AddMenuEntry(Commands.NewClip, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon); break;
		case EVoxelAssetTreeKind::Palette:
			Menu.AddMenuEntry(LOCTEXT("NewPalette", "New Palette"), FText(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this]
				{
					FVoxelAssetEdit Change;
					Change.Type = EVoxelAssetEdit::SetPalette;
					Change.Palette.Id = FGuid::NewGuid();
					Change.Palette.Name = FName(*FString::Printf(TEXT("Palette_%s"), *Change.Palette.Id.ToString(EGuidFormats::Digits).Left(8)));
					const FGuid Id = Change.Palette.Id;
					ApplyEdits({Change}, LOCTEXT("NewPaletteTransaction", "New Palette"), false,
						[this, Id] { SelectedKind = EVoxelAssetTreeKind::Palette; SelectedId = Id; SelectedPalette = Id; });
				}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
			break;
		case EVoxelAssetTreeKind::Socket:
		case EVoxelAssetTreeKind::Collision:
		{
			const bool bSocket = InItem.GroupKind == EVoxelAssetTreeKind::Socket;
			const FText Label = bSocket ? LOCTEXT("NewSocket", "New Socket") : LOCTEXT("NewCollision", "New Collision");
			Menu.AddMenuEntry(Label, FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateSPLambda(this, [this, bSocket, Label]
			{
				const FGuid Id = FGuid::NewGuid();
				FVoxelAssetEdit Change;
				Change.Type = bSocket ? EVoxelAssetEdit::SetSocket : EVoxelAssetEdit::SetCollision;
				auto Init = [this, Id](auto& Value, const auto& Existing, const TCHAR* Prefix)
				{
					Value.Id = Id;
					Value.Part = SelectedPart;
					int32 Index = 0;
					do { Value.Name = FName(*FString::Printf(TEXT("%s_%02d"), Prefix, ++Index)); }
					while (Existing.ContainsByPredicate([&Value](const auto& Entry) { return Entry.Name == Value.Name; }));
				};
				if (bSocket) Init(Change.Socket, Asset->Data.Sockets, TEXT("Socket"));
				else Init(Change.Collision, Asset->Data.Collision, TEXT("Collision"));
				ApplyEdits({Change}, Label, false, [this, bSocket, Id, Type = Change.Type]
				{
					SelectedKind = bSocket ? EVoxelAssetTreeKind::Socket : EVoxelAssetTreeKind::Collision;
					SelectedId = Id;
					PrepareOperation(Type);
				});
			}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
			break;
		}
		case EVoxelAssetTreeKind::Reference:
			Menu.AddMenuEntry(LOCTEXT("ImportReferenceImage", "Import Image…"), FText(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ImportReferenceImage, FGuid()),
					FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
			Edit(EVoxelAssetEdit::SetReference, LOCTEXT("NewReference", "Add Texture Asset"));
			break;
		case EVoxelAssetTreeKind::Pose:
			Menu.AddMenuEntry(LOCTEXT("NewPoseFromOutliner", "New Pose"), FText(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::SavePose), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
			break;
		default: return nullptr;
		}
		return Menu.MakeWidget();
	}

	switch (InItem.Kind)
	{
	case EVoxelAssetTreeKind::Part:
		if (const FVoxelAssetPart* Part = FindPart(); Part && Part->Cuboids.IsEmpty() && !Part->bVariableSizeVoxels)
		{
			Menu.AddMenuEntry(Generic.Copy, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Menu.AddMenuEntry(Generic.Paste, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Edit(EVoxelAssetEdit::PackPartCuboids, LOCTEXT("PackPartCuboids", "Merge Mesh Voxels"));
		}
		Menu.AddMenuEntry(Generic.Duplicate, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		Edit(EVoxelAssetEdit::AddCuboid, LOCTEXT("AddCuboid", "Add Variable-Size Voxel"));
		Menu.AddMenuEntry(LOCTEXT("AutoBind", "Auto Bind Mesh"),
			FText(),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateSPLambda(this, [this] { PrepareOperation(EVoxelAssetEdit::AutoBind); }),
				FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
		break;
	case EVoxelAssetTreeKind::Bone:
		Menu.AddMenuEntry(Commands.NewBone, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		break;
	case EVoxelAssetTreeKind::Clip:
		Menu.AddMenuEntry(Generic.Duplicate, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		Edit(EVoxelAssetEdit::SetContact, LOCTEXT("AddContactConstraint", "Add Contact Constraint"));
		Edit(EVoxelAssetEdit::SetMarker, LOCTEXT("AddAnimationMarker", "Add Marker"));
		break;
	case EVoxelAssetTreeKind::Palette:
	case EVoxelAssetTreeKind::Socket:
	case EVoxelAssetTreeKind::Collision:
		break;
	case EVoxelAssetTreeKind::Reference:
		if (InItem.bLocked)
		{
			return nullptr;
		}
		Menu.AddMenuEntry(LOCTEXT("ReplaceReferenceImage", "Replace with Image File…"), FText(), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ImportReferenceImage, InItem.Id),
				FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
		break;
	case EVoxelAssetTreeKind::RuntimeIK:
		if (!InItem.bLocked)
		{
			Menu.AddMenuEntry(Generic.Delete, NAME_None, LOCTEXT("RemoveRuntimeIKChain", "Remove IK"), TAttribute<FText>(), NoIcon);
		}
		return Menu.MakeWidget();
	case EVoxelAssetTreeKind::Pose:
		AssetPoseImport::AddMenuEntries(Menu, UsedPose == InItem.Id, CanModify() && !InItem.bLocked,
			FSimpleDelegate::CreateSP(this, &FVoxelAssetToolkit::ToggleUsedPose, InItem.Id),
			FSimpleDelegate::CreateSP(this, &FVoxelAssetToolkit::ImportPoseFromAnimation, InItem.Id));
		Menu.AddMenuEntry(LOCTEXT("UpdatePoseFromCurrent", "Update to Current Pose"), FText(), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSPLambda(this, [this, Id = InItem.Id] { CapturePose(Id); }), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
		if (FindClip())
		{
			Edit(EVoxelAssetEdit::ApplyPose, LOCTEXT("ApplyPose", "Apply Pose"));
		}
		break;
	default: return nullptr;
	}
	if (!InItem.bLocked)
	{
		Menu.AddMenuEntry(Generic.Delete, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
	}
	return Menu.MakeWidget();
}

void FVoxelAssetToolkit::ApplyPartVoxelMode(bool bInVariable, FGuid InPart)
{
	const FVoxelAssetPart* Part = FindPart();
	if (!Part || Part->Id != InPart || (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty()) == bInVariable)
	{
		return;
	}

	FVoxelAssetEdit Edit;
	Edit.Type = bInVariable ? EVoxelAssetEdit::PackPartCuboids : EVoxelAssetEdit::UnpackPartCuboids;
	Edit.Target = Part->Id;
	if (!ApplyEdits({Edit}, LOCTEXT("ChangePartVoxelMode", "Change Mesh Voxel Mode")))
	{
		SelectionDetailsRevision.Invalidate();
		RefreshSelectionDetails();
	}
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

bool FVoxelAssetToolkit::ReparentTreeItem(const TSharedPtr<FVoxelAssetTreeItem>& InSource, const TSharedPtr<FVoxelAssetTreeItem>& InTarget)
{
	if (!CanModify() || !InSource || !InTarget || InSource->bLocked || InTarget->bLocked ||
		(InSource->Kind != InTarget->Kind && InSource->Kind != InTarget->GroupKind) || InSource->Id == InTarget->Id)
	{
		return false;
	}
	FVoxelAssetEdit Edit;
	FString Error;
	if (InSource->Kind == EVoxelAssetTreeKind::Part)
	{
		const FVoxelAssetPart* Source = Asset->Data.Parts.FindByPredicate([&](const FVoxelAssetPart& Part) { return Part.Id == InSource->Id; });
		const FVoxelAssetPart* Parent = Asset->Data.Parts.FindByPredicate([&](const FVoxelAssetPart& Part) { return Part.Id == InTarget->Id; });
		if (!Source || (!Parent && InTarget->Kind != EVoxelAssetTreeKind::None) || Source->Parent == InTarget->Id) return false;
		for (const FVoxelAssetPart* Ancestor = Parent; Ancestor; )
		{
			if (Ancestor->Id == Source->Id) return false;
			const FGuid Next = Ancestor->Parent;
			Ancestor = Asset->Data.Parts.FindByPredicate([Next](const FVoxelAssetPart& Part) { return Part.Id == Next; });
		}
		TMap<FGuid, FTransform> Transforms;
		if (!FVoxelAssetMesh::PartTransforms(Asset->Data, Transforms, Error)) { Report(Error); return false; }
		Edit.Type = EVoxelAssetEdit::SetPart;
		Edit.Part = *Source;
		Edit.Part.Parent = InTarget->Id;
		Edit.Part.LocalTransform = Parent ? Transforms.FindChecked(Source->Id).GetRelativeTransform(Transforms.FindChecked(Parent->Id)) : Transforms.FindChecked(Source->Id);
	}
	else if (InSource->Kind == EVoxelAssetTreeKind::Bone)
	{
		if (!Asset->Data.Clips.IsEmpty())
		{
			Report(LOCTEXT("ReparentAnimatedBone", "Reparenting bones with existing animations is unavailable because it would change animation poses."));
			return false;
		}
		const int32 SourceIndex = Asset->Data.Bones.IndexOfByPredicate([&](const FAnimationAuthoringBone& Bone) { return Bone.Id == InSource->Id; });
		const int32 ParentIndex = Asset->Data.Bones.IndexOfByPredicate([&](const FAnimationAuthoringBone& Bone) { return Bone.Id == InTarget->Id; });
		if (SourceIndex == INDEX_NONE || (ParentIndex == INDEX_NONE && InTarget->Kind != EVoxelAssetTreeKind::None) || Asset->Data.Bones[SourceIndex].Parent == InTarget->Id) return false;
		for (FGuid ParentId = InTarget->Id; ParentId.IsValid(); )
		{
			if (ParentId == InSource->Id) return false;
			const FAnimationAuthoringBone* Parent = Asset->Data.Bones.FindByPredicate([ParentId](const FAnimationAuthoringBone& Bone) { return Bone.Id == ParentId; });
			ParentId = Parent ? Parent->Parent : FGuid();
		}
		TArray<FTransform> Local;
		TArray<FTransform> Component;
		if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, nullptr, 0.0, Local, Component, Error)) { Report(Error); return false; }
		Edit.Type = EVoxelAssetEdit::SetBone;
		Edit.Bone = Asset->Data.Bones[SourceIndex];
		Edit.Bone.Parent = InTarget->Id;
		Edit.Bone.LocalTransform = ParentIndex == INDEX_NONE ? Component[SourceIndex] : Component[SourceIndex].GetRelativeTransform(Component[ParentIndex]);
	}
	else return false;
	return ApplyEdits({Edit}, LOCTEXT("ReparentHierarchy", "Reparent hierarchy item"));
}

void FVoxelAssetToolkit::RebuildTree()
{
	auto ExpansionKey = [](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
	{
		return InItem->Kind == EVoxelAssetTreeKind::None
			? InItem->Label.ToString()
			: FString::Printf(TEXT("%d:%s"), static_cast<int32>(InItem->Kind), *InItem->Id.ToString(EGuidFormats::Digits));
	};
	if (Tree && !bTreeWasSearching)
	{
		SAssetAuthoringOutliner::VisitBranches(Roots, [this, &ExpansionKey](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
		{
			if (Tree->IsItemExpanded(InItem))
			{
				ExpandedTreeItems.Add(ExpansionKey(InItem));
			}
			else
			{
				ExpandedTreeItems.Remove(ExpansionKey(InItem));
			}
		});
	}
	Roots.Reset();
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
		InParent->Children.Add(Item);
		return Item;
	};
	const TSharedPtr<FVoxelAssetTreeItem> Parts = Group(LOCTEXT("Parts", "Meshes"));
	TMap<FGuid, TSharedPtr<FVoxelAssetTreeItem>> PartItems;
	for (const FVoxelAssetPart& Part : Asset->Data.Parts)
	{
		PartItems.Add(Part.Id, Add(Parts, EVoxelAssetTreeKind::Part, Part.Id, Part.Name, Part.bLocked));
	}
	for (const FVoxelAssetPart& Part : Asset->Data.Parts)
	{
		if (const TSharedPtr<FVoxelAssetTreeItem>* Parent = PartItems.Find(Part.Parent))
		{
			Parts->Children.Remove(PartItems[Part.Id]);
			(*Parent)->Children.Add(PartItems[Part.Id]);
		}
	}
	const TSharedPtr<FVoxelAssetTreeItem> Bones = Group(LOCTEXT("Bones", "Bones"));
	TMap<FGuid, TSharedPtr<FVoxelAssetTreeItem>> BoneItems;
	for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones)
	{
		BoneItems.Add(Bone.Id, Add(Bones, EVoxelAssetTreeKind::Bone, Bone.Id, Bone.Name, Bone.bLocked));
	}
	for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones)
	{
		if (const TSharedPtr<FVoxelAssetTreeItem>* Parent = BoneItems.Find(Bone.Parent))
		{
			Bones->Children.Remove(BoneItems[Bone.Id]);
			(*Parent)->Children.Add(BoneItems[Bone.Id]);
		}
	}
	const TSharedPtr<FVoxelAssetTreeItem> Clips = Group(LOCTEXT("Clips", "Animations"));
	const FVoxelAssetData& Displayed = GetDisplayedData();
	for (const FAnimationAuthoringClip& Clip : Displayed.Clips)
	{
		Add(Clips, EVoxelAssetTreeKind::Clip, Clip.Id, Clip.Name, Clip.bLocked);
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
	const TSharedPtr<FVoxelAssetTreeItem> RuntimeIK = Group(LOCTEXT("RuntimeIK", "IKs"));
	for (const FVoxelAssetIKChain& Chain : Asset->Data.RuntimeIKChains)
	{
		Add(RuntimeIK, EVoxelAssetTreeKind::RuntimeIK, Chain.Id, Chain.Goal, Chain.bLocked);
	}
	const TSharedPtr<FVoxelAssetTreeItem> Collision = Group(LOCTEXT("Collision", "Collision"));
	for (const FVoxelAssetCollision& Shape : Asset->Data.Collision)
	{
		Add(Collision, EVoxelAssetTreeKind::Collision, Shape.Id, Shape.Name, Shape.bLocked);
	}
	const TSharedPtr<FVoxelAssetTreeItem> References = Group(LOCTEXT("References", "Images"));
	for (const FVoxelAssetReference& Reference : Asset->Data.References)
	{
		Add(References, EVoxelAssetTreeKind::Reference, Reference.Id, Reference.GetName(), false);
	}
	const TSharedPtr<FVoxelAssetTreeItem> Poses = Group(LOCTEXT("Poses", "Poses"));
	for (const FVoxelAssetPose& Pose : Asset->Data.Poses)
	{
		Add(Poses, EVoxelAssetTreeKind::Pose, Pose.Id, Pose.Name, false);
	}
	Parts->GroupKind = EVoxelAssetTreeKind::Part;
	Bones->GroupKind = EVoxelAssetTreeKind::Bone;
	Palette->GroupKind = EVoxelAssetTreeKind::Palette;
	Poses->GroupKind = EVoxelAssetTreeKind::Pose;
	Clips->GroupKind = EVoxelAssetTreeKind::Clip;
	Sockets->GroupKind = EVoxelAssetTreeKind::Socket;
	RuntimeIK->GroupKind = EVoxelAssetTreeKind::RuntimeIK;
	Collision->GroupKind = EVoxelAssetTreeKind::Collision;
	References->GroupKind = EVoxelAssetTreeKind::Reference;
	SAssetAuthoringOutliner::FilterBranches(Roots, Search, static_cast<int32>(HierarchyFilter),
		[](const TSharedPtr<FVoxelAssetTreeItem>& Item) { return static_cast<int32>(Item->GroupKind); },
		[](const TSharedPtr<FVoxelAssetTreeItem>& Item) { return Item->Id; });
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
	if (SelectedClip.IsValid() && !Displayed.Clips.ContainsByPredicate([this](const FAnimationAuthoringClip& InClip) { return InClip.Id == SelectedClip; }))
	{
		ClearAnimationPreview();
	}
	if (PalettePicker)
	{
		PalettePicker->RefreshOptions();
	}
	if (Tree)
	{
		Tree->RequestTreeRefresh();
		const bool bRestoreObjectSelection = SelectedKind != EVoxelAssetTreeKind::None && SelectedId.IsValid();
		const bool bRestoreGroupSelection = SelectedKind == EVoxelAssetTreeKind::None && SelectedGroupKind != EVoxelAssetTreeKind::None;
		TSharedPtr<FVoxelAssetTreeItem> SelectedItem;
		SAssetAuthoringOutliner::VisitBranches(Roots, [&](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
		{
			const bool bExpand = !Search.IsEmpty() || ExpandedTreeItems.Contains(ExpansionKey(InItem));
			Tree->SetItemExpansion(InItem, bExpand);
			if ((bRestoreObjectSelection && InItem->Kind == SelectedKind && InItem->Id == SelectedId)
				|| (bRestoreGroupSelection && InItem->Kind == EVoxelAssetTreeKind::None && InItem->GroupKind == SelectedGroupKind))
			{
				SelectedItem = InItem;
			}
		});
		if (SelectedItem)
		{
			Tree->SetSelection(SelectedItem, ESelectInfo::Direct);
		}
		else
		{
			Tree->ClearSelection();
		}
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
	if (InSelectInfo == ESelectInfo::Direct)
	{
		return;
	}
	EndStroke(true);
	EndBoneWidget(true);
	const bool bClearingPoseSelection = !InItem && SelectedKind == EVoxelAssetTreeKind::Pose;
	SelectedKind = InItem ? InItem->Kind : EVoxelAssetTreeKind::None;
	SelectedGroupKind = InItem ? InItem->GroupKind : EVoxelAssetTreeKind::None;
	AnimationKeyLayer.Invalidate();
	SelectedId = InItem ? InItem->Id : FGuid();
	if (!bClearingPoseSelection && SelectedKind != EVoxelAssetTreeKind::Clip && SelectedKind != EVoxelAssetTreeKind::Pose &&
		!(InItem && InItem->GroupKind == EVoxelAssetTreeKind::Pose))
	{
		ClearAnimationPreview();
	}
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
		bPlaying = false;
		SelectedClip = SelectedId;
		PrepareOperation(EVoxelAssetEdit::SetClip);
		SetFrame(0.0);
		if (const TSharedPtr<FTabManager> Manager = GetAssociatedTabManager())
		{
			Manager->TryInvokeTab(VoxelAssetToolkitTabs::Timeline);
		}
		break;
	case EVoxelAssetTreeKind::Palette:
		SelectedPalette = SelectedId;
		PrepareOperation(EVoxelAssetEdit::SetPalette);
		break;
	case EVoxelAssetTreeKind::Socket:
		PrepareOperation(EVoxelAssetEdit::SetSocket);
		break;
	case EVoxelAssetTreeKind::RuntimeIK:
		PrepareOperation(EVoxelAssetEdit::SetRuntimeIKChain);
		break;
	case EVoxelAssetTreeKind::Collision:
		PrepareOperation(EVoxelAssetEdit::SetCollision);
		break;
	case EVoxelAssetTreeKind::Reference:
		PrepareOperation(EVoxelAssetEdit::SetReference);
		break;
	case EVoxelAssetTreeKind::Pose:
		PrepareOperation(EVoxelAssetEdit::SetPose);
		break;
	default:
		PrepareOperation(EVoxelAssetEdit::None);
		break;
	}
	UpdateTimelineSummary();
	if (ViewportWidget)
	{
		if (bSoloSelectedPart && SelectedKind == EVoxelAssetTreeKind::Part)
		{
			ViewportWidget->SetData(GetDisplayedData());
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
	if (PrepareSelectionOperation(InType)) return;
	FVoxelAssetEdit Edit;
	Edit.Type = InType;
	Edit.Target = SelectedPart;
	Edit.Secondary = SelectedPalette;
	Edit.Cuboid.Palette = SelectedPalette;
	Edit.Selection = Selection;
	Edit.Frame = FMath::RoundToInt(CurrentFrame);
	Edit.Key.Frame = Edit.Frame;
	Edit.Part.Id = FGuid::NewGuid();
	Edit.Part.Name = FName(*FString::Printf(TEXT("Mesh_%s"), *Edit.Part.Id.ToString(EGuidFormats::Digits).Left(8)));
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
			Edit.Part.Id = Part->Id;
			Edit.Part.Parent = Part->Parent;
			Edit.Part.Name = Part->Name;
			Edit.Part.LocalTransform = Part->LocalTransform;
			Edit.Part.PivotCm = Part->PivotCm;
			Edit.Part.CellSizeCm = Part->CellSizeCm;
			Edit.Part.bVisible = Part->bVisible;
			Edit.Part.bSeparateMesh = Part->bSeparateMesh;
			Edit.Part.bSmoothWeights = Part->bSmoothWeights;
			Edit.Part.bLocked = Part->bLocked;
			Edit.Part.bVariableSizeVoxels = Part->bVariableSizeVoxels;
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
		Report(LOCTEXT("SelectCuboidPart", "Select the mesh containing the variable-size voxel first."));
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
			Edit.Clip.Id = Clip->Id;
			Edit.Clip.Name = Clip->Name;
			Edit.Clip.FrameRate = Clip->FrameRate;
			Edit.Clip.NumFrames = Clip->NumFrames;
			Edit.Clip.bLoop = Clip->bLoop;
			Edit.Clip.bRootMotion = Clip->bRootMotion;
			Edit.Clip.bIncludeInBuild = Clip->bIncludeInBuild;
			Edit.Clip.bLocked = Clip->bLocked;
			Edit.Clip.Layers.Reserve(Clip->Layers.Num());
			for (const FAnimationAuthoringLayer& Layer : Clip->Layers)
			{
				FAnimationAuthoringLayer& Metadata = Edit.Clip.Layers.AddDefaulted_GetRef();
				Metadata.Id = Layer.Id;
				Metadata.Name = Layer.Name;
				Metadata.Blend = Layer.Blend;
				Metadata.Weight = Layer.Weight;
				Metadata.bMuted = Layer.bMuted;
				Metadata.bSolo = Layer.bSolo;
				Metadata.bLocked = Layer.bLocked;
				Metadata.BoneMask = Layer.BoneMask;
			}
			Edit.Clip.bUsePlaybackRange = Clip->bUsePlaybackRange;
			Edit.Clip.PlaybackStartFrame = Clip->PlaybackStartFrame;
			Edit.Clip.PlaybackEndFrame = Clip->PlaybackEndFrame;
			Edit.Clip.Contacts = Clip->Contacts;
			Edit.Clip.Markers = Clip->Markers;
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
	case EVoxelAssetEdit::SetRuntimeIKChain:
		if (SelectedKind == EVoxelAssetTreeKind::RuntimeIK)
		{
			if (const FVoxelAssetIKChain* Value = Asset->Data.RuntimeIKChains.FindByPredicate([this](const FVoxelAssetIKChain& Entry) { return Entry.Id == SelectedId; }))
			{
				Edit.RuntimeIKChain = *Value;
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
	RefreshSelectionDetails();
	if (InType != EVoxelAssetEdit::None && !IsEditingDetailsProperty())
	{
		if (!bRefreshing)
		{
			if (const TSharedPtr<FTabManager> Manager = GetAssociatedTabManager()) Manager->TryInvokeTab(VoxelAssetToolkitTabs::Command);
		}
		Details->ForceRefresh();
	}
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
		return !Part || (!Part->bVariableSizeVoxels && Part->Cuboids.IsEmpty() && Part->Cells.IsEmpty());
	}
	return InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, PolygonSurface) &&
		InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Cells) && InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Cuboids) &&
		InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bVisible) && InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bLocked);
}

bool FVoxelAssetToolkit::IsOperationPropertyVisible(const FPropertyAndParent& InProperty) const
{
	auto IsHiddenCollection = [this](const FProperty& InField)
	{
		const FName Name = InField.GetFName();
		const UStruct* Owner = InField.GetOwnerStruct();
		return (Owner == FVoxelAssetPart::StaticStruct() && !IsPartFieldVisible(Name)) ||
			(Owner == FVoxelAssetReference::StaticStruct() && Name == GET_MEMBER_NAME_CHECKED(FVoxelAssetReference, bVisible)) ||
			(Name == TEXT("bLocked") && (Owner == FAnimationAuthoringBone::StaticStruct() || Owner == FAnimationAuthoringClip::StaticStruct() ||
				Owner == FVoxelAssetSocket::StaticStruct() || Owner == FVoxelAssetCollision::StaticStruct() || Owner == FVoxelAssetPalette::StaticStruct())) ||
			(Operation->Edit.Type == EVoxelAssetEdit::SetClip && Name == TEXT("Tracks") &&
				(Owner == FAnimationAuthoringClip::StaticStruct() || Owner == FAnimationAuthoringLayer::StaticStruct()));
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
	if (!Field)
	{
		return true;
	}
	if (Field->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetEdit, Type)) return false;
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
		return (Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Count"));
	case EVoxelAssetEdit::SetClip:
		return Name == TEXT("Clip");
	case EVoxelAssetEdit::SetKey:
		return Name == TEXT("Key");
	case EVoxelAssetEdit::RemoveKey:
		return false;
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
	case EVoxelAssetEdit::SetRuntimeIKChain:
		return Name == TEXT("RuntimeIKChain");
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

bool FVoxelAssetToolkit::IsEditingDetailsProperty() const
{
	const FVoxelAssetEdit& Edit = Operation->Edit;
	if (Edit.Type == EVoxelAssetEdit::SetKey) return true;
	if (!SelectedId.IsValid() || Edit.Target != SelectedId) return false;
	switch (Edit.Type)
	{
	case EVoxelAssetEdit::SetPart: return SelectedKind == EVoxelAssetTreeKind::Part;
	case EVoxelAssetEdit::SetBone: return SelectedKind == EVoxelAssetTreeKind::Bone;
	case EVoxelAssetEdit::SetClip: return SelectedKind == EVoxelAssetTreeKind::Clip;
	case EVoxelAssetEdit::SetPalette: return SelectedKind == EVoxelAssetTreeKind::Palette;
	case EVoxelAssetEdit::SetSocket: return SelectedKind == EVoxelAssetTreeKind::Socket;
	case EVoxelAssetEdit::SetCollision: return SelectedKind == EVoxelAssetTreeKind::Collision;
	case EVoxelAssetEdit::SetReference: return SelectedKind == EVoxelAssetTreeKind::Reference;
	case EVoxelAssetEdit::SetPose: return SelectedKind == EVoxelAssetTreeKind::Pose;
	case EVoxelAssetEdit::SetRuntimeIKChain: return SelectedKind == EVoxelAssetTreeKind::RuntimeIK;
	default: return false;
	}
}

FReply FVoxelAssetToolkit::ApplyOperation()
{
	switch (Operation->Edit.Type)
	{
	case EVoxelAssetEdit::SetKey: SetKey(); break;
	case EVoxelAssetEdit::RemoveKey: RemoveKey(); break;
	default: ApplyEdits({Operation->Edit}, LOCTEXT("ApplyTransaction", "Edit Voxel Asset")); break;
	}
	return FReply::Handled();
}

bool FVoxelAssetToolkit::ApplyEdits(const TArray<FVoxelAssetEdit>& InEdits, const FText& InLabel, bool bInAllowUnlock,
	TFunction<void()> InOnCommitted, TOptional<FVoxelAssetPresentationEdit> InPresentation, bool bInRefreshTree)
{
	EVoxelPreviewUpdate PreviewUpdate = EVoxelPreviewUpdate::None;
	if (InPresentation)
	{
		if (InPresentation->Field == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bVisible))
		{
			PreviewUpdate = EVoxelPreviewUpdate::Geometry;
		}
	}
	else
	{
		for (const FVoxelAssetEdit& Edit : InEdits)
		{
			PreviewUpdate |= GetPreviewUpdate(Asset->Data, Edit);
		}
	}
	if (!CanModify())
	{
		Report(LOCTEXT("FinishCurrentOperation", "Finish the current stroke, background edit or candidate preview first."));
		return false;
	}
	int64 SourceElementCount = 0;
	for (const FVoxelAssetPart& Part : Asset->Data.Parts)
	{
		SourceElementCount += int64(Part.Cells.Num()) + Part.Cuboids.Num();
	}
	const bool bLargeOperation = SourceElementCount >= 10000 || InEdits.ContainsByPredicate([](const FVoxelAssetEdit& InEdit)
	{
		const FVector Extent = FVector(InEdit.Maximum) - FVector(InEdit.Minimum) + FVector::OneVector;
		return InEdit.Type == EVoxelAssetEdit::AutoBind || InEdit.Type == EVoxelAssetEdit::ResamplePart || InEdit.Cells.Num() >= 10000 || Extent.X * Extent.Y * Extent.Z >= 10000.0;
	});
	if (bLargeOperation)
	{
		EditTask = MakeShared<FVoxelAssetEditTask, ESPMode::ThreadSafe>();
		EditTask->Revision = Asset->Revision;
		EditTask->Label = InLabel;
		EditTask->PreviewUpdate = PreviewUpdate;
		EditTask->bRefreshTree = bInRefreshTree;
		EditTask->Presentation = InPresentation;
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
		bCommitted = InPresentation
			? FVoxelAssetEditing::CommitStagedPresentation(*Asset, Asset->Revision, Result, *InPresentation, InLabel, Error)
			: FVoxelAssetEditing::Commit(*Asset, Asset->Revision, Result, InLabel, Error);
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
	const bool bGeometry = EnumHasAnyFlags(PreviewUpdate, EVoxelPreviewUpdate::Geometry);
	Refresh(bGeometry, bInRefreshTree);
	if (ViewportWidget && !bGeometry)
	{
		RefreshEditPreview(*ViewportWidget, Asset->Data, PreviewUpdate);
	}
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
		Refresh(false);
		if (ViewportWidget && Completed->bRestoreBonePreview)
		{
			ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
		}
		Report(LOCTEXT("BackgroundEditCancelled", "Edit cancelled. The source was not changed."));
		return;
	}
	if (!Completed->bSuccess)
	{
		OperationRevision.Invalidate();
		Refresh(false);
		if (ViewportWidget && Completed->bRestoreBonePreview)
		{
			ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
		}
		Report(Completed->Error);
		return;
	}
	FString Error;
	bool bCommitted = false;
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		bCommitted = Completed->Presentation
			? FVoxelAssetEditing::CommitStagedPresentation(*Asset, Completed->Revision, Completed->Candidate, *Completed->Presentation, Completed->Label, Error)
			: FVoxelAssetEditing::Commit(*Asset, Completed->Revision, Completed->Candidate, Completed->Label, Error);
	}
	if (!bCommitted)
	{
		if (ViewportWidget && Completed->bRestoreBonePreview)
		{
			ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
		}
		Report(Error);
		return;
	}
	if (Completed->OnCommitted)
	{
		Completed->OnCommitted();
	}
	const bool bGeometry = EnumHasAnyFlags(Completed->PreviewUpdate, EVoxelPreviewUpdate::Geometry);
	Refresh(bGeometry, Completed->bRefreshTree);
	if (ViewportWidget && !bGeometry)
	{
		RefreshEditPreview(*ViewportWidget, Asset->Data, Completed->PreviewUpdate);
	}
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
	PollRecovery();
	return true;
}

void FVoxelAssetToolkit::CreatePart()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetPart;
	Edit.Part.Id = FGuid::NewGuid();
	Edit.Part.Name = FName(*FString::Printf(TEXT("Mesh_%s"), *Edit.Part.Id.ToString(EGuidFormats::Digits).Left(8)));
	ApplyEdits({Edit}, LOCTEXT("CreatePart", "Create Mesh"), false, [this, Id = Edit.Part.Id]()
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
	Edit.Clip = FAnimationAuthoring::MakeReferenceClip(Asset->Data.Bones);
	ApplyEdits({Edit}, LOCTEXT("CreateClip", "Create Animation"), false, [this, Id = Edit.Clip.Id]()
	{
		SelectedClip = Id;
		SelectedKind = EVoxelAssetTreeKind::Clip;
		SelectedId = SelectedClip;
		PrepareOperation(EVoxelAssetEdit::SetClip);
		SetFrame(0.0);
		if (const TSharedPtr<FTabManager> Manager = GetAssociatedTabManager())
		{
			Manager->TryInvokeTab(VoxelAssetToolkitTabs::Timeline);
		}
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
	case EVoxelAssetTreeKind::RuntimeIK:
		Edit.Type = EVoxelAssetEdit::RemoveRuntimeIKChain;
		ApplyEdits({Edit}, LOCTEXT("RemoveRuntimeIKChainTransaction", "Remove Runtime IK Chain"), false,
			[this]
			{
				SelectedKind = EVoxelAssetTreeKind::None;
				SelectedGroupKind = EVoxelAssetTreeKind::None;
				SelectedId.Invalidate();
			});
		return;
	default:
		Report(LOCTEXT("ChooseDeletion", "Select an item to delete."));
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("RemoveContent", "Delete Selection"));
}

bool FVoxelAssetToolkit::CanCopyPartSelection() const
{
	const FVoxelAssetPart* Part = SelectedKind == EVoxelAssetTreeKind::Part && SelectedId == SelectedPart ? FindPart() : nullptr;
	return Part && !Part->bVariableSizeVoxels && Part->Cuboids.IsEmpty();
}

bool FVoxelAssetToolkit::CanPastePartSelection() const
{
	return CanCopyPartSelection() && CanEditPart();
}

bool FVoxelAssetToolkit::CanDuplicateSelection() const
{
	if (!CanModify())
	{
		return false;
	}
	if (SelectedKind == EVoxelAssetTreeKind::Clip)
	{
		return SelectedId == SelectedClip && FindClip();
	}
	const FVoxelAssetPart* Part = SelectedKind == EVoxelAssetTreeKind::Part && SelectedId == SelectedPart ? FindPart() : nullptr;
	return Part && (Selection.IsEmpty() || CanCopyPartSelection());
}

void FVoxelAssetToolkit::DuplicateSelection()
{
	if (!CanDuplicateSelection())
	{
		return;
	}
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
		Report(LOCTEXT("DuplicateSupportedTypes", "Duplicate supports meshes, cells and animations. Use Details to create other items."));
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("Duplicate", "Duplicate"));
}

void FVoxelAssetToolkit::CopySelection()
{
	if (!CanCopyPartSelection())
	{
		return;
	}
	const FVoxelAssetPart* Part = FindPart();
	if (!Part)
	{
		Report(LOCTEXT("ChoosePartOrCells", "Select a mesh or cells first."));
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
	if (!CanPastePartSelection())
	{
		return;
	}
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
		if (!IsEditingDetailsProperty())
		{
			Operation->Edit.Selection = Selection;
			Details->ForceRefresh();
		}
		ViewportWidget->RequestRedraw();
	}
	else
	{
		Report(Error);
	}
}

bool FVoxelAssetToolkit::CanEditAnimationTrack() const
{
	const FAnimationAuthoringClip* Clip = FindClip();
	if (!CanModify() || bPlaying || !Clip || Clip->bLocked || !Asset->Data.Bones.ContainsByPredicate(
		[this](const FAnimationAuthoringBone& Bone) { return Bone.Id == SelectedBone && !Bone.bLocked; }))
	{
		return false;
	}
	return !AnimationKeyLayer.IsValid() || Clip->Layers.ContainsByPredicate([this](const FAnimationAuthoringLayer& Layer)
	{
		return Layer.Id == AnimationKeyLayer && !Layer.bLocked && (Layer.BoneMask.IsEmpty() || Layer.BoneMask.Contains(SelectedBone));
	});
}

bool FVoxelAssetToolkit::CanSetAnimationKey() const
{
	return CanEditAnimationTrack() && !AnimationKeyLayer.IsValid() && FindClip()->Layers.IsEmpty() && FindClip()->Contacts.IsEmpty();
}

bool FVoxelAssetToolkit::CanRemoveAnimationKey() const
{
	if (!CanEditAnimationTrack())
	{
		return false;
	}
	const FAnimationAuthoringClip* Clip = FindClip();
	const TArray<FAnimationAuthoringTrack>* Tracks = &Clip->Tracks;
	if (AnimationKeyLayer.IsValid())
	{
		const FAnimationAuthoringLayer* Layer = Clip->Layers.FindByPredicate(
			[this](const FAnimationAuthoringLayer& Item) { return Item.Id == AnimationKeyLayer; });
		if (!Layer || Layer->bLocked)
		{
			return false;
		}
		Tracks = &Layer->Tracks;
	}
	const FAnimationAuthoringTrack* Track = Tracks->FindByPredicate(
		[this](const FAnimationAuthoringTrack& Item) { return Item.Bone == SelectedBone; });
	const int32 Frame = FMath::RoundToInt(CurrentFrame);
	return Track && Track->Keys.ContainsByPredicate([Frame](const FAnimationAuthoringKey& Key) { return Key.Frame == Frame; });
}

void FVoxelAssetToolkit::SetKey()
{
	if (!CanSetAnimationKey())
	{
		return;
	}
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
	if (!CanRemoveAnimationKey())
	{
		return;
	}
	FVoxelAssetEdit Edit;
	if (AnimationKeyLayer.IsValid())
	{
		Edit.Type = EVoxelAssetEdit::SetClip;
		Edit.Clip = *FindClip();
		FString Error;
		if (FAnimationAuthoring::RemoveLayerKey(Edit.Clip, AnimationKeyLayer, SelectedBone, FMath::RoundToInt(CurrentFrame), Error))
		{
			ApplyEdits({Edit}, LOCTEXT("RemoveLayerKey", "Delete Animation Layer Key"));
		}
		else
		{
			Report(Error);
		}
		return;
	}
	Edit.Type = EVoxelAssetEdit::RemoveKey;
	Edit.Target = SelectedClip;
	Edit.Secondary = SelectedBone;
	Edit.Frame = FMath::RoundToInt(CurrentFrame);
	ApplyEdits({Edit}, LOCTEXT("RemoveKey", "Delete Animation Key"));
}

void FVoxelAssetToolkit::SavePose()
{
	CapturePose(FGuid());
}

void FVoxelAssetToolkit::ToggleUsedPose(FGuid Id)
{
	UsedPose = UsedPose == Id ? FGuid() : Id;
	ClearAnimationPreview();
	ViewportWidget->SetPose(FGuid(), 0.0);
}

void FVoxelAssetToolkit::ImportPoseFromAnimation(FGuid Id)
{
	if (!CanModify())
	{
		return;
	}
	const FVoxelAssetPose* Existing = Asset->Data.Poses.FindByPredicate([Id](const FVoxelAssetPose& Pose) { return Pose.Id == Id; });
	if (!Existing)
	{
		return;
	}
	const FGuid Revision = Asset->Revision;
	const FGuid BuildId = Asset->LastBuild.Id;
	const bool bWasPlaying = bPlaying;
	const TWeakPtr<FVoxelAssetToolkit> Weak = SharedThis(this);
	AssetPoseImport::OpenFramePicker(PoseFramePicker, *Asset, Asset->LastBuild, Asset->Data.Id, Asset->Data.Bones, *Existing,
		[Weak](const FVoxelAssetPose& Sample)
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Editor = Weak.Pin())
			{
				Editor->bPlaying = false;
				Editor->ViewportWidget->PreviewClip(AssetPoseImport::MakePreviewClip(Sample), 0.0);
			}
		},
		[Weak, bWasPlaying]
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Editor = Weak.Pin())
			{
				Editor->bPlaying = bWasPlaying;
				Editor->ViewportWidget->SetPose(Editor->bAnimationPreview ? Editor->SelectedClip : FGuid(),
					Editor->bAnimationPreview ? Editor->CurrentFrame : 0.0);
			}
		},
		[Weak, Id, Revision, BuildId](FVoxelAssetPose Sample)
		{
			const TSharedPtr<FVoxelAssetToolkit> Editor = Weak.Pin();
			if (!Editor || !Editor->CanModify() || Revision != Editor->Asset->Revision || BuildId != Editor->Asset->LastBuild.Id)
			{
				return false;
			}
			FVoxelAssetEdit Edit;
			Edit.Type = EVoxelAssetEdit::SetPose;
			Edit.Target = Id;
			Edit.Pose = MoveTemp(Sample);
			return Editor->ApplyEdits({Edit}, LOCTEXT("ImportPose", "Import Pose from UE Animation"));
		});
}

void FVoxelAssetToolkit::CapturePose(const FGuid& InPose)
{
	if (!CanModify())
	{
		return;
	}
	const FVoxelAssetPose* Current = Asset->Data.Poses.FindByPredicate([this](const FVoxelAssetPose& Pose) { return Pose.Id == UsedPose; });
	const FAnimationAuthoringClip UsedClip = Current ? AssetPoseImport::MakePreviewClip(*Current) : FAnimationAuthoringClip();
	const FAnimationAuthoringClip* Clip = Current ? &UsedClip : InPose.IsValid() ? FindClip() : nullptr;
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	FString Error;
	if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, Clip, Current || !InPose.IsValid() ? 0.0 : CurrentFrame, Local, Component, Error))
	{
		Report(Error);
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetPose;
	if (InPose.IsValid())
	{
		const FVoxelAssetPose* Existing = Asset->Data.Poses.FindByPredicate([InPose](const FVoxelAssetPose& Pose) { return Pose.Id == InPose; });
		if (!Existing) return;
		Edit.Pose = *Existing;
		Edit.Pose.Tracks.Reset();
	}
	else
	{
		Edit.Pose.Id = FGuid::NewGuid();
		Edit.Pose.Name = FName(*FString::Printf(TEXT("Pose_%s"), *Edit.Pose.Id.ToString(EGuidFormats::Digits).Left(8)));
	}
	for (int32 BoneIndex = 0; BoneIndex < Asset->Data.Bones.Num(); ++BoneIndex)
	{
		FAnimationAuthoringTrack Track;
		Track.Bone = Asset->Data.Bones[BoneIndex].Id;
		FAnimationAuthoringKey Key;
		Key.LocalTransform = Local[BoneIndex];
		Track.Keys.Add(Key);
		Edit.Pose.Tracks.Add(Track);
	}
	ApplyEdits({Edit}, InPose.IsValid() ? LOCTEXT("UpdatePoseTransaction", "Update Pose") : LOCTEXT("NewPoseTransaction", "New Pose"));
}

void FVoxelAssetToolkit::ClearAnimationPreview()
{
	if (!SelectedClip.IsValid() && !bAnimationPreview)
	{
		return;
	}
	SelectedClip.Invalidate();
	AnimationKeyLayer.Invalidate();
	bPlaying = false;
	bAnimationPreview = false;
	CurrentFrame = 0.0;
	if (ViewportWidget)
	{
		ViewportWidget->SetPose(FGuid(), 0.0);
	}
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
	if (GEditor && GEditor->PlayWorld)
	{
		bPlaying = false;
		return;
	}
	const FAnimationAuthoringClip* Clip = FindClip();
	if (!bPlaying || !Clip)
	{
		return;
	}
	SetFrame(FAnimationAuthoring::AdvancePlayback(*Clip, CurrentFrame, InDeltaSeconds, PlaybackRate, bPlaying));
}

bool FVoxelAssetToolkit::CanControlPlayback() const
{
	return !UsedPose.IsValid() && GEditor && !GEditor->PlayWorld && !bStroke && !bBoneWidget && FindClip() != nullptr;
}

void FVoxelAssetToolkit::TogglePlayback()
{
	if (CanControlPlayback())
	{
		bPlaying = !bPlaying;
		const FAnimationAuthoringClip* Clip = FindClip();
		if (bPlaying && Clip)
		{
			const double StartFrame = FAnimationAuthoring::GetPlaybackStartFrame(*Clip, CurrentFrame);
			if (CurrentFrame != StartFrame)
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
		const int32 Frame = FMath::RoundToInt(CurrentFrame);
		const FAnimationAuthoringClip* Clip = FindClip();
		const FAnimationAuthoringTrack* Track = Clip ? Clip->Tracks.FindByPredicate(
			[this](const FAnimationAuthoringTrack& Value) { return Value.Bone == SelectedBone; }) : nullptr;
		const FAnimationAuthoringKey* Key = Track ? Track->Keys.FindByPredicate(
			[Frame](const FAnimationAuthoringKey& Value) { return Value.Frame == Frame; }) : nullptr;
		Operation->Edit.Key = Key ? *Key : FAnimationAuthoringKey();
		Operation->Edit.Key.Frame = Frame;
		Operation->Edit.Key.LocalTransform = Local[BoneIndex];
		Operation->Edit.Frame = Operation->Edit.Key.Frame;
		if (Operation->Edit.Type == EVoxelAssetEdit::SetKey) RefreshSelectionDetails();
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
	if (!CanModify() || Asset->IsA<UVoxelTemplate>())
	{
		return;
	}
	FString PathError;
	if (!FVoxelAssetEditing::ValidateManagedPaths(*Asset, PathError) || !FVoxelAssetEditing::ValidateUniqueIdentity(*Asset, PathError))
	{
		Report(FText::FromString(PathError));
		return;
	}
	if (!FAssetBuildFileBackup::CheckNoPending(*Asset, PathError))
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
		BuildResult, Error, Asset->ThumbnailFraming))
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
	if (!FVoxelAssetBuildCommit::CleanupBuildOutputs(*Asset, CleanupWarning))
	{
		Report(FText::FromString(CleanupWarning));
	}
	SaveRecovery();
	if (AssetDetails) AssetDetails->RequestForceRefresh();
	Report(LOCTEXT("BuildCompleted", "Products and source build manifest saved."));
	for (const FString& Warning : Asset->LastBuild.Warnings)
	{
		Report(Warning);
	}
}

void FVoxelAssetToolkit::CleanUpBuildOutputs()
{
	FString Warning;
	const bool bSuccess = FVoxelAssetBuildCommit::CleanupBuildOutputs(*Asset, Warning);
	Report(AssetAuthoringToolbar::CleanupResult(bSuccess, Warning));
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
		if (bRecoveryWritten || bRecoveryPending || RecoveryWrite.IsValid())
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
	if (AssetDetails) AssetDetails->RequestForceRefresh();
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

UObject* FVoxelAssetToolkit::ChooseTransferAsset(UClass& Type, const FText& Title)
{
	if (!CanModify()) return nullptr;
	const FGuid Revision = Asset->Revision;
	const FString Filename = AssetAuthoringTransfer::ChooseImportFile(Title, FPaths::ProjectContentDir(),
		TEXT("Unreal Asset (*.uasset)|*.uasset"));
	if (Filename.IsEmpty() || !CanModify() || Revision != Asset->Revision) return nullptr;
	FString PackageName;
	if (!FPackageName::TryConvertFilenameToLongPackageName(Filename, PackageName) ||
		!FPackageName::DoesPackageExist(PackageName))
	{
		Report(LOCTEXT("InvalidTransferAssetPackage", "Select an Unreal asset from this project's mounted Content folders."));
		return nullptr;
	}
	TArray<FAssetData> PackageAssets;
	FAssetRegistryModule::GetRegistry().GetAssetsByPackageName(FName(*PackageName), PackageAssets);
	const FAssetData* Entry = PackageAssets.FindByPredicate([&Type](const FAssetData& Candidate)
	{
		return Candidate.AssetClassPath == Type.GetClassPathName();
	});
	UObject* Object = Entry ? Entry->GetAsset() : nullptr;
	if (!Object)
	{
		Report(FText::Format(LOCTEXT("WrongTransferAssetClass", "The selected file does not contain a {0} asset."), Type.GetDisplayNameText()));
	}
	return Object;
}

void FVoxelAssetToolkit::ImportSkeleton()
{
	if (!CanModify()) return;
	if (!Asset->Data.Bones.IsEmpty())
	{
		Report(LOCTEXT("ImportNeedsEmptySkeleton", "Skeleton import requires an empty source skeleton. Edit existing bones and dependencies individually."));
		return;
	}
	USkeleton* Skeleton = Cast<USkeleton>(ChooseTransferAsset(*USkeleton::StaticClass(),
		LOCTEXT("ChooseSkeletonFile", "Select an Unreal Skeleton")));
	if (!Skeleton) return;
	TArray<FAnimationAuthoringBone> Bones;
	FString Error;
	if (!FVoxelAssetBaker::ImportSkeleton(*Skeleton, Bones, Error))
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
	SkeletonEdit.Skeleton = Skeleton;
	Edits.Add(SkeletonEdit);
	ApplyEdits(Edits, LOCTEXT("ImportSkeletonTransaction", "Import Skeleton"));
}

void FVoxelAssetToolkit::ImportSequence()
{
	UAnimSequence* Sequence = Cast<UAnimSequence>(ChooseTransferAsset(*UAnimSequence::StaticClass(),
		LOCTEXT("ChooseAnimationFile", "Select an Unreal Animation Sequence")));
	if (!Sequence) return;
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetClip;
	FString Error;
	if (!FVoxelAssetBaker::ImportSequence(*Sequence, Asset->Data.Bones, Edit.Clip, Error))
	{
		Report(Error);
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("ImportAnimationTransaction", "Import Animation"));
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildTransferMenu()
{
	FMenuBuilder Menu(true, nullptr);
	const FCanExecuteAction CanEdit = FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify);
	AssetAuthoringTransfer::BeginImport(Menu);
	Menu.AddMenuEntry(LOCTEXT("ImportPackage", "Import Package…"),
		LOCTEXT("ImportPackageTip", "Import a .voxelpkg file, a legacy voxel snapshot, or a voxel transfer manifest."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ImportTransfer), CanEdit));
	Menu.AddMenuEntry(LOCTEXT("ImportSkeleton", "Import Skeleton…"), LOCTEXT("ImportSkeletonTip", "Select an Unreal Skeleton file."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ImportSkeleton), CanEdit));
	Menu.AddMenuEntry(LOCTEXT("ImportSequence", "Import Animation…"), LOCTEXT("ImportSequenceTip", "Select an Unreal Animation Sequence file."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ImportSequence), CanEdit));
	Menu.AddMenuEntry(LOCTEXT("ImportReferenceImageMenu", "Import Image…"), LOCTEXT("ImportReferenceImageTip", "Select a PNG or JPEG reference image."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ImportReferenceImage, FGuid()), CanEdit));
	Menu.EndSection();

	AssetAuthoringTransfer::BeginExport(Menu);
	const FVoxelAssetPart* Part = SelectedKind == EVoxelAssetTreeKind::Part ? FindPart() : nullptr;
	if (Part && (!Part->Cells.IsEmpty() || !Part->Cuboids.IsEmpty()))
	{
		Menu.AddMenuEntry(LOCTEXT("ExportPartPackage", "Export Selected Mesh…"), LOCTEXT("ExportPartPackageTip", "Write a package for this mesh in its local coordinates."),
			FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ExportTransfer, false)));
	}
	Menu.AddMenuEntry(LOCTEXT("ExportWholePackage", "Export Whole Asset…"), LOCTEXT("ExportWholePackageTip", "Write the full authoring source to one .voxelpkg file."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ExportTransfer, true)));
	Menu.EndSection();

	return Menu.MakeWidget();
}

void FVoxelAssetToolkit::ImportReferenceImage(FGuid InReference)
{
	if (!CanModify()) return;
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	if (!Desktop)
	{
		Report(LOCTEXT("ReferenceDialogUnavailable", "File dialog is unavailable."));
		return;
	}
	const FGuid Revision = Asset->Revision;
	TArray<FString> Files;
	if (!Desktop->OpenFileDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		LOCTEXT("SelectReferenceImage", "Select a reference image").ToString(), FString(), FString(),
		TEXT("Image (*.png;*.jpg;*.jpeg)|*.png;*.jpg;*.jpeg"), 0, Files) || Files.IsEmpty() || !CanModify() || Revision != Asset->Revision)
	{
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetReference;
	if (InReference.IsValid())
	{
		const FVoxelAssetReference* Existing = Asset->Data.References.FindByPredicate([InReference](const FVoxelAssetReference& Reference)
		{
			return Reference.Id == InReference;
		});
		if (!Existing) return;
		Edit.Reference = *Existing;
	}
	else
	{
		Edit.Reference.Id = FGuid::NewGuid();
	}

	FString Error;
	if (!AssetSourceTextureEditor::ReadImageFile(Files[0], Edit.Reference.EmbeddedTexture, Error))
	{
		Report(Error);
		return;
	}
	Edit.Reference.Texture.Reset();
	if (!InReference.IsValid())
	{
		const FAssetSourceTexture& Image = Edit.Reference.EmbeddedTexture;
		const double Scale = 100.0 / FMath::Max(Image.Width, Image.Height);
		Edit.Reference.SizeCm = FVector2D(Image.Width * Scale, Image.Height * Scale);
	}
	const FGuid Id = Edit.Reference.Id;
	ApplyEdits({Edit}, LOCTEXT("ImportReferenceImageTransaction", "Import Reference Image"), false,
		[this, Id]
		{
			SelectedKind = EVoxelAssetTreeKind::Reference;
			SelectedId = Id;
		});
}

void FVoxelAssetToolkit::ImportTransfer()
{
	if (!CanModify())
	{
		return;
	}
	if (!FDesktopPlatformModule::Get())
	{
		Report(LOCTEXT("TransferDialogUnavailable", "File dialog is unavailable."));
		return;
	}
	const FGuid Revision = Asset->Revision;
	const FString Input = AssetAuthoringTransfer::ChooseImportFile(LOCTEXT("ChooseTransferPackage", "Import Voxel Package"),
		GetTransferDirectory(), TEXT("Voxel Packages and Legacy Files (*.voxelpkg;*.vxsnap;*.json)|*.voxelpkg;*.vxsnap;*.json"));
	if (Input.IsEmpty() || !CanModify())
	{
		return;
	}
	FString Error;
	if (!FVoxelAssetEditing::ImportTransferFile(*Asset, Revision, Input, Error))
	{
		Report(Error);
		return;
	}
	LastTransferDirectory = FPaths::GetPath(FPaths::ConvertRelativePathToFull(Input));
	if (Revision != Asset->Revision)
	{
		SaveRecovery();
	}
	Report(LOCTEXT("TransferImported", "Source data imported. Save the asset to keep it."));
}

void FVoxelAssetToolkit::ExportTransfer(bool bInWholeAsset)
{
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	if (!Desktop)
	{
		Report(LOCTEXT("TransferDialogUnavailable", "File dialog is unavailable."));
		return;
	}
	const void* Parent = FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr);
	if (bInWholeAsset)
	{
		FString Base = FPaths::MakeValidFileName(Asset->Data.Name.ToString());
		if (Base.IsEmpty())
		{
			Base = TEXT("VoxelAsset");
		}
		TArray<FString> Files;
		if (!Desktop->SaveFileDialog(Parent, LOCTEXT("SaveWholePackage", "Export Voxel Package").ToString(), GetTransferDirectory(),
			Base + TEXT(".voxelpkg"), TEXT("Voxel Package (*.voxelpkg)|*.voxelpkg"), 0, Files) || Files.IsEmpty())
		{
			return;
		}
		FString Filename = Files[0];
		if (FPaths::GetExtension(Filename).IsEmpty())
		{
			Filename += TEXT(".voxelpkg");
		}
		FString Error;
		if (!FVoxelAssetEditing::ExportWholeAssetPackage(*Asset, Filename, Error))
		{
			Report(Error);
			return;
		}
		LastTransferDirectory = FPaths::GetPath(FPaths::ConvertRelativePathToFull(Filename));
		Report(FText::Format(LOCTEXT("TransferExported", "Package exported to {0}."), FText::FromString(Filename)));
		return;
	}

	const FVoxelAssetPart* Part = SelectedKind == EVoxelAssetTreeKind::Part ? FindPart() : nullptr;
	if (!Part || (Part->Cells.IsEmpty() && Part->Cuboids.IsEmpty()))
	{
		return;
	}
	const FGuid PartId = Part->Id;
	const FString Name = Asset->Data.Name.ToString() + TEXT("-") + Part->Name.ToString();
	FString ParentDirectory;
	if (!Desktop->OpenDirectoryDialog(Parent,
		LOCTEXT("ChooseTransferDestination", "Choose where to create the package").ToString(), GetTransferDirectory(), ParentDirectory))
	{
		return;
	}
	FString Base = FPaths::MakeValidFileName(Name);
	if (Base.IsEmpty())
	{
		Base = TEXT("VoxelAsset");
	}
	FString Directory = ParentDirectory / Base;
	if (IFileManager::Get().DirectoryExists(*Directory) || IFileManager::Get().FileExists(*Directory))
	{
		Directory += TEXT("-") + FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);
	}
	FString Error;
	if (!FVoxelAssetEditing::ExportTransferPackage(*Asset, PartId, Directory, Error))
	{
		Report(Error);
		return;
	}
	LastTransferDirectory = ParentDirectory;
	Report(FText::Format(LOCTEXT("TransferExported", "Package exported to {0}."), FText::FromString(Directory)));
}

FString FVoxelAssetToolkit::GetTransferDirectory() const
{
	return LastTransferDirectory.IsEmpty() ? FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()) : LastTransferDirectory;
}

void FVoxelAssetToolkit::Refresh(bool bInRefreshViewport, bool bInRefreshTree)
{
	if (!Asset || bRefreshing)
	{
		return;
	}
	TGuardValue<bool> Guard(bRefreshing, true);
	if (UsedPose.IsValid() && !Asset->Data.Poses.ContainsByPredicate([this](const FVoxelAssetPose& Pose) { return Pose.Id == UsedPose; }))
	{
		UsedPose.Invalidate();
	}
	if (AssetDetails && (AssetDetailsRevision != Asset->Revision || AssetDetailsBuild != Asset->LastBuild.Id || bAssetDetailsBuildSaved != Asset->LastBuild.bSaved))
	{
		AssetDetailsRevision = Asset->Revision;
		AssetDetailsBuild = Asset->LastBuild.Id;
		bAssetDetailsBuildSaved = Asset->LastBuild.bSaved;
		AssetDetails->RequestForceRefresh();
	}
	if (Candidate.IsSet() && CandidateSourceRevision != Asset->Revision)
	{
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
	}
	if (bInRefreshTree)
	{
		RebuildTree();
		if (AnimationTimeline)
		{
			AnimationTimeline->RefreshTracks();
		}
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
	}
	if (OperationRevision != Asset->Revision)
	{
		PrepareOperation(Operation->Edit.Type);
	}
	UpdateTimelineSummary();
	if (ViewportWidget && bInRefreshViewport)
	{
		ViewportWidget->SetData(GetDisplayedData());
		ViewportWidget->RefreshWeights();
		ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
	}
}

void FVoxelAssetToolkit::SaveRecovery()
{
	bRecoveryPending = true;
	RecoveryRequestedAt = FPlatformTime::Seconds();
	RecoveryRevision = Asset->Revision;
}

void FVoxelAssetToolkit::PollRecovery(bool bInFlush)
{
	auto FinishWrite = [this]()
	{
		const FString Error = RecoveryWrite.Get();
		if (Error.IsEmpty())
		{
			bRecoveryWritten = true;
		}
		else
		{
			Report(FText::Format(LOCTEXT("RecoveryWriteFailed", "Could not write the recovery snapshot: {0}"), FText::FromString(Error)));
		}
		RecoveryWrite.Reset();
	};
	if (RecoveryWrite.IsValid())
	{
		if (!bInFlush && !RecoveryWrite.IsReady())
		{
			return;
		}
		FinishWrite();
	}
	if (!Asset || !bRecoveryPending || (!bInFlush && FPlatformTime::Seconds() - RecoveryRequestedAt < 0.25))
	{
		return;
	}
	bRecoveryPending = false;
	FString PrepareError;
	TUniqueFunction<bool(FString&)> Writer = FVoxelAssetEditing::PrepareRecoveryWrite(*Asset, PrepareError);
	if (!Writer)
	{
		Report(FText::Format(LOCTEXT("RecoveryPrepareFailed", "Could not prepare the recovery snapshot: {0}"), FText::FromString(PrepareError)));
		return;
	}
	RecoveryWrite = Async(EAsyncExecution::ThreadPool, [Writer = MoveTemp(Writer)]() mutable
	{
		FString Error;
		if (!Writer(Error) && Error.IsEmpty())
		{
			Error = TEXT("Snapshot output failed.");
		}
		return Error;
	});
	if (bInFlush)
	{
		FinishWrite();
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

bool FVoxelAssetToolkit::MatchesContext(const FTransactionContext& InContext,
	const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjects) const
{
	return AssetRigAttachments::MatchUndoContext(Asset.Get(), InContext, TransactionObjects, bUndoRedoSocketEdit) &&
		InContext.Context != AssetMeshMaterialEdits::TransactionContext;
}

void FVoxelAssetToolkit::PostUndo(bool bInSuccess)
{
	const bool bRefreshSocketOnly = bUndoRedoSocketEdit && !Candidate.IsSet();
	bUndoRedoSocketEdit = false;
	if (bInSuccess)
	{
		CancelEdits();
		EndStroke(true);
		EndBoneWidget(true);
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
		bPlaying = false;
		if (bRefreshSocketOnly)
		{
			Refresh(false, false);
			RefreshSelectionDetails();
			if (ViewportWidget) ViewportWidget->RequestRedraw();
			SaveRecovery();
			return;
		}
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
	// Undo and redo refresh from PostUndo after the complete transaction has been restored.
	if (InObject == Asset && !bRefreshing && !GIsTransacting)
	{
		const FName Member = InEvent.GetMemberPropertyName();
		if (Member == GET_MEMBER_NAME_CHECKED(UAssetBase, DisplayName) ||
			Member == GET_MEMBER_NAME_CHECKED(UVoxelAsset, ThumbnailFraming))
		{
			return;
		}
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
	if (!Asset || bStroke || bBuilding || Candidate.IsSet() || EditTask || bPlaying || UsedPose.IsValid() ||
		(SelectedKind != EVoxelAssetTreeKind::Bone && !(bAnimationPreview && SelectedKind == EVoxelAssetTreeKind::Clip)))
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
	if (InDrag.IsNearlyZero() && InRotation.IsNearlyZero() && InScale.IsNearlyZero())
	{
		return true;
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
	FAnimationAuthoringClip Preview;
	if (BoneWidgetClip.IsValid())
	{
		Preview = *FindClip();
	}
	FAnimationAuthoringKey Key = BoneWidgetEdit.Key;
	Key.LocalTransform = LocalTransform;
	FString Error;
	if (!FAnimationAuthoring::SetKey(Preview, BoneWidgetBone, Key, Error))
	{
		Report(Error);
		return false;
	}
	BoneWidgetTransform = NextTransform;
	ViewportWidget->PreviewClip(Preview, Key.Frame);
	return true;
}

void FVoxelAssetToolkit::EndBoneWidget(bool bInCancel)
{
	if (!bBoneWidget)
	{
		return;
	}
	bBoneWidget = false;
	if (!bInCancel && Asset->Revision == BoneWidgetRevision &&
		ApplyEdits({BoneWidgetEdit}, LOCTEXT("BoneWidgetTransaction", "Manipulate Bone")))
	{
		if (EditTask) EditTask->bRestoreBonePreview = true;
		return;
	}
	ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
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
	if (!bInBoxSelect && (Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Line))
	{
		const FVoxelAssetPart* Target = Asset->Data.Parts.FindByPredicate([PartId](const FVoxelAssetPart& Part)
		{
			return Part.Id == PartId;
		});
		if (!Target)
		{
			return;
		}
		const bool bTargetVariable = Target->bVariableSizeVoxels || !Target->Cuboids.IsEmpty();
		if (bVariableSizeBrush != bTargetVariable)
		{
			const FText Message = FText::Format(LOCTEXT("BrushPartModeMismatch", "The brush uses {0}. Mesh {1} uses {2}. Change the brush mode to draw on this mesh."),
				VoxelModeLabel(bVariableSizeBrush), FText::FromName(Target->Name), VoxelModeLabel(bTargetVariable));
			Report(Message);
			FNotificationInfo Notification(Message);
			Notification.ExpireDuration = 4.0f;
			FSlateNotificationManager::Get().AddNotification(Notification);
			return;
		}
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
		if (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty())
		{
			Report(LOCTEXT("WeightRequiresFixedGrid", "Weight Paint requires a fixed-grid mesh."));
			return;
		}
		const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
		if (!Bone || Bone->bLocked)
		{
			Report(LOCTEXT("WeightBoneLocked", "Select an unlocked bone before painting weights."));
			return;
		}
	}
	if (Part->bLocked && !bInBoxSelect)
	{
		Report(LOCTEXT("PartLocked", "The mesh is locked. Unlock it before editing."));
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

FVector FVoxelAssetToolkit::GetBrushVoxelSize() const
{
	return BrushVoxelSize.BoundToBox(FVector(0.125), FVector(1000.0));
}

void FVoxelAssetToolkit::AppendBrush(const FIntVector& InCell)
{
	const int32 Radius = Tool == EVoxelAssetTool::Weight ? WeightBrushRadius : BrushRadius;
	for (int32 OffsetZ = -Radius; OffsetZ <= Radius; ++OffsetZ)
	{
		for (int32 OffsetY = -Radius; OffsetY <= Radius; ++OffsetY)
		{
			for (int32 OffsetX = -Radius; OffsetX <= Radius; ++OffsetX)
			{
				const FIntVector Position = InCell + FIntVector(OffsetX, OffsetY, OffsetZ);
				if (Tool == EVoxelAssetTool::Weight)
				{
					const double Distance = FVector(OffsetX, OffsetY, OffsetZ).Size();
					if (Distance > Radius + 0.5) { continue; }
					float& Falloff = StrokeWeightFalloff.FindOrAdd(Position);
					Falloff = FMath::Max(Falloff, static_cast<float>(1.0 - Distance / (Radius + 1.0)));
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
		const bool bAdding = Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Line;
		if (!bAdding && Tool != EVoxelAssetTool::Erase && Tool != EVoxelAssetTool::Paint)
		{
			bStrokeValid = false;
			Report(LOCTEXT("CuboidBrushUnsupported", "Use the voxel region operations for this tool until variable-size brush support is available."));
			return;
		}
		const FVector Size = bAdding ? GetBrushVoxelSize() : FVector(Part->CellSizeCm);
		auto ToBrushCell = [&](const FIntVector& InPosition)
		{
			const FVector Position = FVector(InPosition) * Part->CellSizeCm / Size;
			return FIntVector(FMath::FloorToInt(Position.X + UE_DOUBLE_SMALL_NUMBER),
				FMath::FloorToInt(Position.Y + UE_DOUBLE_SMALL_NUMBER), FMath::FloorToInt(Position.Z + UE_DOUBLE_SMALL_NUMBER));
		};
		TSet<FIntVector> Positions;
		const int32 Limit = FVoxelAssetLimits().MaxOperations;
		if (Tool == EVoxelAssetTool::Line)
		{
			const FIntVector Start = ToBrushCell(StrokeStart);
			const FIntVector End = ToBrushCell(StrokeEnd);
			const FIntVector Delta = End - Start;
			const int32 Steps = FMath::Max3(FMath::Abs(Delta.X), FMath::Abs(Delta.Y), FMath::Abs(Delta.Z));
			if (Steps >= Limit)
			{
				bStrokeValid = false;
				Report(LOCTEXT("CuboidLineBudget", "The line exceeds the operation limit."));
				return;
			}
			for (int32 Step = 0; Step <= Steps; ++Step)
			{
				const FVector Point = FMath::Lerp(FVector(Start), FVector(End), double(Step) / FMath::Max(Steps, 1));
				Positions.Add(FIntVector(FMath::RoundToInt(Point.X), FMath::RoundToInt(Point.Y), FMath::RoundToInt(Point.Z)));
			}
		}
		else
		{
			for (const FIntVector& Position : StrokeCells)
			{
				Positions.Add(bAdding ? ToBrushCell(Position) : Position);
			}
		}
		if (Positions.Num() > Limit)
		{
			bStrokeValid = false;
			Report(LOCTEXT("CuboidBrushBudget", "The variable-size voxel stroke exceeds the operation limit."));
			return;
		}
		StrokeEdits.Reset();
		for (const FIntVector& Position : Positions)
		{
			const FVector Minimum = FVector(Position) * Size;
			const FVector Maximum = FVector(Position + FIntVector(1)) * Size;
			if (bAdding && Part->Cuboids.ContainsByPredicate([&](const FVoxelAssetCuboid& Voxel)
			{
				const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
				return Minimum.X < End.X && Maximum.X > Voxel.MinimumCm.X && Minimum.Y < End.Y && Maximum.Y > Voxel.MinimumCm.Y && Minimum.Z < End.Z && Maximum.Z > Voxel.MinimumCm.Z;
			})) continue;
			FVoxelAssetEdit& Region = StrokeEdits.AddDefaulted_GetRef();
			Region.Type = bAdding ? EVoxelAssetEdit::AddCuboid : Tool == EVoxelAssetTool::Erase ? EVoxelAssetEdit::EraseCuboidRegion : EVoxelAssetEdit::PaintCuboidRegion;
			Region.Target = SelectedPart;
			Region.Cuboid.MinimumCm = Minimum;
			Region.Cuboid.SizeCm = Size;
			Region.Cuboid.Palette = SelectedPalette;
			if (bAdding && SelectedBone.IsValid())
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
			ViewportWidget->SetData(StrokeCandidate.GetValue());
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
				AssetWeightBrush::Redistribute(Cell.Weights, SelectedBone, NewWeight, 3, UE_SMALL_NUMBER,
					[](const FGuid& Left, const FGuid& Right) { return Left.ToString() < Right.ToString(); });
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
		ViewportWidget->SetData(StrokeCandidate.GetValue());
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
		if (!IsEditingDetailsProperty())
		{
			Operation->Edit.Selection = Selection;
			Details->ForceRefresh();
		}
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
		ViewportWidget->SetData(GetDisplayedData());
		ViewportWidget->RefreshWeights();
		ViewportWidget->RequestRedraw();
	}
	RebuildTree();
}

#undef LOCTEXT_NAMESPACE

