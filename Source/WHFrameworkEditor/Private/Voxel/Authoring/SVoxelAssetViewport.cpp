#include "Voxel/Authoring/SVoxelAssetViewport.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "UObject/UnrealType.h"
#include "UObject/StructOnScope.h"
#include "Common/Asset/AssetSocketModelPreview.h"
#include "Common/Asset/AssetTransformViewportClient.h"
#include "Math/QuatRotationTranslationMatrix.h"
#include "Common/Asset/AssetPoseImport.h"

#include "Common/Asset/SAssetMeshLODViewport.h"

#include "AdvancedPreviewScene.h"
#include "Common/Asset/AssetAuthoringPreviewScene.h"
#include "Common/Asset/AssetAuthoringWorkspace.h"
#include "Common/Asset/AssetSourceTextureEditor.h"
#include "Async/Async.h"
#include "Async/ParallelFor.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HighResScreenshot.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "InputCoreTypes.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "ToolMenus.h"
#include "UnrealWidget.h"
#include "ViewportToolbar/UnrealEdViewportToolbar.h"
#include "ProceduralMeshComponent.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#include "ImageUtils.h"
#include "RenderingThread.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include "SceneManagement.h"
#include "SceneView.h"
#include "UnrealClient.h"
#include "Viewports.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetCommands.h"
#include "Voxel/Authoring/VoxelAssetToolkit.h"

#define LOCTEXT_NAMESPACE "VoxelAssetViewport"

struct FVoxelAssetPreviewTask
{
	TAtomic<bool> bCancelled = false;
	TAtomic<bool> bDone = false;
	TFuture<void> Future;
	FVoxelAssetData Data;
	FVoxelAssetMeshResult Mesh;
	FVoxelAssetSpatialIndex Index;
	FString Error;
	bool bSuccess = false;
};

class FVoxelAssetViewportClient final : public FAssetTransformViewportClient
{
public:
	FVoxelAssetViewportClient(const TSharedRef<SVoxelAssetViewport>& InOwner, FAdvancedPreviewScene& InScene)
		: FAssetTransformViewportClient(InScene, InOwner), Owner(InOwner)
	{
		SetViewLocation(EditorViewportDefs::DefaultPerspectiveViewLocation);
		SetViewRotation(EditorViewportDefs::DefaultPerspectiveViewRotation);
		SetViewMode(VMI_Lit);
		SetRealtime(true);
		EngineShowFlags.SetSelectionOutline(true);
		EngineShowFlags.SetModeWidgets(true);
		ReadTransform = [Weak = Owner]() -> TOptional<FAssetViewportTransform>
		{
			const TSharedPtr<SVoxelAssetViewport> View = Weak.Pin();
			return View ? View->ReadSelectionTransform() : TOptional<FAssetViewportTransform>();
		};
		CommitTransform = [Weak = Owner](FGuid Id, const FTransform& Local)
		{
			if (const TSharedPtr<SVoxelAssetViewport> View = Weak.Pin())
			{
				View->CommitSelectionTransform(Id, Local);
			}
		};
	}

	virtual ~FVoxelAssetViewportClient() override
	{
	}

	TWeakPtr<FEditorViewportClient> LODComparisonView;

	virtual void PerspectiveCameraMoved() override
	{
		if (const TSharedPtr<FEditorViewportClient> Comparison = LODComparisonView.Pin())
		{
			SAssetMeshLODViewport::CopyCamera(*this, *Comparison);
		}
	}

	virtual void Tick(float InDeltaSeconds) override
	{
		FEditorViewportClient::Tick(InDeltaSeconds);
		if (const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin())
		{
			if (ViewportWidget->bSkyCapturePending && ViewportWidget->PreviewScene)
			{
				ViewportWidget->PreviewScene->UpdateCaptureContents();
				ViewportWidget->bSkyCapturePending = false;
			}
			ViewportWidget->PollMesh();
			if (const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget->Toolkit.Pin())
			{
				Toolkit->AdvancePreview(InDeltaSeconds);
			}
			ViewportWidget->UpdateSocketModels();
		}
	}

	virtual void Draw(const FSceneView* InView, FPrimitiveDrawInterface* InPDI) override
	{
		FEditorViewportClient::Draw(InView, InPDI);
		if (const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin())
		{
			ViewportWidget->DrawOverlay(InView, InPDI);
		}
	}

	virtual FVector GetWidgetLocation() const override
	{
		if (const TOptional<FTransform> Transform = GetSelectedWorldTransform())
		{
			return Transform->GetLocation();
		}
		const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin();
		const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget ? ViewportWidget->Toolkit.Pin() : nullptr;
		FTransform Transform;
		return Toolkit && Toolkit->GetBoneWidgetTransform(Transform) ? Transform.GetLocation() : FVector::ZeroVector;
	}

	virtual UE::Widget::EWidgetMode GetWidgetMode() const override
	{
		return UsesTransformWidget() ? TransformWidgetMode : UE::Widget::WM_None;
	}

	bool UsesTransformWidget() const
	{
		const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin();
		const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget ? ViewportWidget->Toolkit.Pin() : nullptr;
		return GetSelectedWorldTransform().IsSet() || (Toolkit && Toolkit->CanTransformBone());
	}

	virtual FMatrix GetLocalCoordinateSystem() const override
	{
		if (GetSelectedWorldTransform())
		{
			return FAssetTransformViewportClient::GetLocalCoordinateSystem();
		}
		const TSharedPtr<SVoxelAssetViewport> View = Owner.Pin();
		const auto Toolkit = View ? View->Toolkit.Pin() : nullptr;
		FTransform Bone;
		return Toolkit && Toolkit->GetBoneWidgetTransform(Bone) ? FQuatRotationMatrix(Bone.GetRotation()) : FMatrix::Identity;
	}

	virtual bool InputWidgetDelta(FViewport* InViewport, EAxisList::Type InAxis, FVector& InDrag, FRotator& InRotation, FVector& InScale) override
	{
		if (FAssetTransformViewportClient::InputWidgetDelta(InViewport, InAxis, InDrag, InRotation, InScale))
		{
			return true;
		}
		const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin();
		const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget ? ViewportWidget->Toolkit.Pin() : nullptr;
		if (Toolkit && InAxis != EAxisList::None && Toolkit->CanTransformBone())
		{
			return Toolkit->ApplyBoneWidgetDelta(InDrag, InRotation, InScale);
		}
		return false;
	}

	virtual void TrackingStopped() override
	{
		if (const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin())
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget->Toolkit.Pin())
			{
				Toolkit->EndBoneWidget(false);
			}
		}
		FAssetTransformViewportClient::TrackingStopped();
	}

	virtual bool InputKey(const FInputKeyEventArgs& InArgs) override
	{
		const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin();
		const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget ? ViewportWidget->Toolkit.Pin() : nullptr;
		if (!Toolkit)
		{
			return FEditorViewportClient::InputKey(InArgs);
		}
		if (InArgs.Key == EKeys::Escape && InArgs.Event == IE_Pressed)
		{
			FinishTransform(true);
			Toolkit->EndBoneWidget(true);
			Toolkit->CancelEdits();
			Toolkit->EndStroke(true);
			InArgs.Viewport->CaptureMouse(false);
			return true;
		}
		if (InArgs.Event == IE_Pressed && UsesTransformWidget())
		{
			if (InArgs.Key == EKeys::W || InArgs.Key == EKeys::E || InArgs.Key == EKeys::R)
			{
				SetWidgetMode(InArgs.Key == EKeys::W ? UE::Widget::WM_Translate : (InArgs.Key == EKeys::E ? UE::Widget::WM_Rotate : UE::Widget::WM_Scale));
				return true;
			}
		}
		if (IsTransformWidgetInput(InArgs) || (InArgs.Key == EKeys::LeftMouseButton && Toolkit->bBoneWidget))
		{
			return FEditorViewportClient::InputKey(InArgs);
		}
		const bool bAlt = InArgs.Viewport->KeyState(EKeys::LeftAlt) || InArgs.Viewport->KeyState(EKeys::RightAlt);
		if (InArgs.Key == EKeys::LeftMouseButton && !bAlt)
		{
			if (InArgs.Event == IE_Pressed)
			{
				FVector Origin;
				FVector Direction;
				if (MakeRay(InArgs.Viewport, InArgs.Viewport->GetMouseX(), InArgs.Viewport->GetMouseY(), Origin, Direction))
				{
					const bool bControl = InArgs.Viewport->KeyState(EKeys::LeftControl) || InArgs.Viewport->KeyState(EKeys::RightControl);
					Toolkit->BeginStroke(Origin, Direction, bControl);
					InArgs.Viewport->CaptureMouse(Toolkit->bStroke);
				}
			}
			else if (InArgs.Event == IE_Released)
			{
				Toolkit->EndStroke(false);
				InArgs.Viewport->CaptureMouse(false);
			}
			return true;
		}
		return FEditorViewportClient::InputKey(InArgs);
	}

	virtual void MouseMove(FViewport* InViewport, int32 InMouseX, int32 InMouseY) override
	{
		if (!ContinuePainting(InViewport, InMouseX, InMouseY))
		{
			FEditorViewportClient::MouseMove(InViewport, InMouseX, InMouseY);
		}
	}

	virtual void CapturedMouseMove(FViewport* InViewport, int32 InMouseX, int32 InMouseY) override
	{
		if (!ContinuePainting(InViewport, InMouseX, InMouseY))
		{
			FEditorViewportClient::CapturedMouseMove(InViewport, InMouseX, InMouseY);
		}
	}

	virtual void LostFocus(FViewport* InViewport) override
	{
		if (const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin())
		{
			if (const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget->Toolkit.Pin())
			{
				Toolkit->EndBoneWidget(true);
				Toolkit->EndStroke(true);
				InViewport->CaptureMouse(false);
			}
		}
		FEditorViewportClient::LostFocus(InViewport);
	}

private:
	bool MakeRay(FViewport* InViewport, int32 InMouseX, int32 InMouseY, FVector& OutOrigin, FVector& OutDirection)
	{
		return AssetAuthoringPreviewScene::MakeCursorRay(*this, *InViewport, InMouseX, InMouseY, OutOrigin, OutDirection);
	}

	bool ContinuePainting(FViewport* InViewport, int32 InMouseX, int32 InMouseY)
	{
		const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin();
		const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget ? ViewportWidget->Toolkit.Pin() : nullptr;
		if (!Toolkit || !Toolkit->bStroke)
		{
			return false;
		}
		FVector Origin;
		FVector Direction;
		if (MakeRay(InViewport, InMouseX, InMouseY, Origin, Direction))
		{
			Toolkit->ContinueStroke(Origin, Direction);
		}
		return true;
	}

private:
	TWeakPtr<SVoxelAssetViewport> Owner;
};

SVoxelAssetViewport::SVoxelAssetViewport()
{
}

SVoxelAssetViewport::~SVoxelAssetViewport()
{
	if (MeshTask)
	{
		MeshTask->bCancelled.Store(true);
		RetiredTasks.Add(MeshTask);
		MeshTask.Reset();
	}
	// 关闭窗口是实际生命周期边界；所有 worker 退出后才允许编辑器模块卸载。
	for (const TSharedPtr<FVoxelAssetPreviewTask, ESPMode::ThreadSafe>& Task : RetiredTasks)
	{
		Task->bCancelled.Store(true);
		Task->Future.Wait();
	}
	if (PreviewScene)
	{
		for (UProceduralMeshComponent* Component : ReferenceComponents)
		{
			PreviewScene->RemoveComponent(Component);
		}
		PreviewScene->RemoveComponent(MeshComponent);
	}
	if (Client)
	{
		Client->Viewport = nullptr;
	}
}

void SVoxelAssetViewport::Construct(const FArguments& InArgs)
{
	Toolkit = InArgs._Toolkit;
	PreviewScene = MakeShared<FAdvancedPreviewScene>(FPreviewScene::ConstructionValues());
	SocketModels = MakeShared<FAssetSocketModelPreview>(*PreviewScene);
	bSkyCapturePending = AssetAuthoringPreviewScene::ConfigureLighting(*PreviewScene, NeutralSky);
	MeshComponent = NewObject<UProceduralMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	MeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	PreviewScene->AddComponent(MeshComponent, FTransform::Identity);
	SEditorViewport::Construct(SEditorViewport::FArguments());
}

TSharedRef<SWidget> SVoxelAssetViewport::MakeWorldSettings()
{
	return MakeAssetAuthoringWorldSettings(PreviewScene.ToSharedRef());
}

TSharedRef<FEditorViewportClient> SVoxelAssetViewport::MakeEditorViewportClient()
{
	Client = MakeShared<FVoxelAssetViewportClient>(SharedThis(this), *PreviewScene);
	return Client.ToSharedRef();
}

void SVoxelAssetViewport::BindCommands()
{
	SEditorViewport::BindCommands();
	if (const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin())
	{
		GetCommandList()->Append(Owner->GetToolkitCommands());
	}
}

TSharedPtr<SWidget> SVoxelAssetViewport::BuildViewportToolbar()
{
	return AssetAuthoringPreviewScene::BuildViewportToolbar(TEXT("WHFramework.VoxelAssetEditor.ViewportToolbar"), SharedThis(this),
		[](UToolMenu* ShowMenu)
		{
			const FVoxelAssetCommands& Commands = FVoxelAssetCommands::Get();
			AssetAuthoringPreviewScene::AddShowOptions(*ShowMenu, LOCTEXT("PartsDisplay", "Meshes"), FToolMenuEntry::InitMenuEntry(Commands.Grid),
				FToolMenuEntry::InitMenuEntry(Commands.Skeleton), FToolMenuEntry::InitMenuEntry(Commands.Collision),
				FToolMenuEntry::InitMenuEntry(Commands.ShowWeights), FToolMenuEntry::InitMenuEntry(Commands.SoloSelectedPart), EAssetPreviewGrid::Voxel);
		});
}

TSharedRef<SWidget> SVoxelAssetViewport::BuildCaptureMenu()
{
	return AssetAuthoringPreviewScene::BuildCaptureMenu(CaptureOptions, [Weak = TWeakPtr<SVoxelAssetViewport>(SharedThis(this))](const FAssetPreviewCaptureOptions& Settings)
	{
		if (const TSharedPtr<SVoxelAssetViewport> Viewport = Weak.Pin())
		{
			FString Path, Error;
			const bool bCaptured = Viewport->CaptureSubject(Settings.Scale, Settings.Angle, Settings.Background, Path, Error);
			if (const TSharedPtr<FVoxelAssetToolkit> Owner = Viewport->Toolkit.Pin()) Owner->Report(bCaptured ? Path : Error);
		}
	});
}

void SVoxelAssetViewport::SetData(const FVoxelAssetData& InData)
{
	bDataReady = false;
	if (MeshTask)
	{
		MeshTask->bCancelled.Store(true);
		RetiredTasks.Add(MeshTask);
	}
	MeshTask = MakeShared<FVoxelAssetPreviewTask, ESPMode::ThreadSafe>();
	MeshTask->Data = InData;
	if (const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin(); Owner && Owner->bSoloSelectedPart && Owner->SelectedPart.IsValid())
	{
		for (FVoxelAssetPart& Part : MeshTask->Data.Parts)
		{
			if (Part.Id != Owner->SelectedPart)
			{
				Part.Cells.Reset();
				Part.Cuboids.Reset();
			}
		}
	}
	const TSharedPtr<FVoxelAssetPreviewTask, ESPMode::ThreadSafe> Task = MeshTask;
	Task->Future = Async(EAsyncExecution::ThreadPool, [Task]
	{
		Task->bSuccess = FVoxelAssetMesh::Build(Task->Data, Task->Mesh, Task->Error, &Task->bCancelled, FGuid(), true);
		if (Task->bSuccess && !Task->bCancelled.Load())
		{
			Task->bSuccess = FVoxelAssetMesh::BuildIndex(Task->Data, Task->Index, Task->Error);
		}
		Task->bDone.Store(true);
	});
	Status = LOCTEXT("PreviewUpdating", "Updating preview...").ToString();
}

void SVoxelAssetViewport::PollMesh()
{
	RetiredTasks.RemoveAll([](const TSharedPtr<FVoxelAssetPreviewTask, ESPMode::ThreadSafe>& InTask)
	{
		if (InTask->bDone.Load())
		{
			InTask->Future.Wait();
			return true;
		}
		return false;
	});
	if (!MeshTask || !MeshTask->bDone.Load())
	{
		return;
	}
	const TSharedPtr<FVoxelAssetPreviewTask, ESPMode::ThreadSafe> Completed = MeshTask;
	Completed->Future.Wait();
	MeshTask.Reset();
	if (Completed->bCancelled.Load())
	{
		return;
	}
	if (!Completed->bSuccess)
	{
		Status = Completed->Error;
		return;
	}
	Data = MoveTemp(Completed->Data);
	// Geometry is computed from a frozen snapshot. Presentation-only edits may have
	// committed while it was running.
	if (const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin())
	{
		const FVoxelAssetData& Current = Owner->GetDisplayedData();
		Data.Clips = Current.Clips;
		Data.Poses = Current.Poses;
		Data.References = Current.References;
		Data.Collision = Current.Collision;
		Data.Palette = Current.Palette;
	}
	SpatialIndex = MoveTemp(Completed->Index);
	FString Error;
	TArray<FTransform> Local;
	if (!FVoxelAssetMesh::PartTransforms(Data, PartTransforms, Error) || !FAnimationAuthoring::CompileRig(Data.Bones, Rig, Error) || !FAnimationAuthoring::Evaluate(Rig, nullptr, 0.0, Local, ReferencePose, Error))
	{
		Status = Error;
		return;
	}
	ApplyMesh(MoveTemp(Completed->Mesh));
	if (!bInitialContentFocused && Mesh.Bounds.IsValid)
	{
		FocusContent();
		bInitialContentFocused = true;
	}
	UpdateReferences();
	bDataReady = true;
	SetPose(Clip, Frame);
	RefreshWeights();
}

TOptional<int32> SVoxelAssetViewport::GetDisplayedTriangleCount(FGuid MeshId) const
{
	return bDataReady ? TOptional<int32>(Mesh.PartTriangleCounts.FindRef(MeshId)) : TOptional<int32>();
}

void SVoxelAssetViewport::ApplyMesh(FVoxelAssetMeshResult&& InMesh)
{
	WeightColors.Reset();
	UploadedComponentPose = ReferencePose;
	Mesh = MoveTemp(InMesh);
	MeshComponent->ClearAllMeshSections();
	for (int32 SectionIndex = 0; SectionIndex < Mesh.Sections.Num(); ++SectionIndex)
	{
		const FVoxelAssetMeshSection& Section = Mesh.Sections[SectionIndex];
		MeshComponent->CreateMeshSection_LinearColor(SectionIndex, Section.Positions, Section.Indices, Section.Normals, Section.UVs, Section.Colors, TArray<FProcMeshTangent>(), false, false);
	}
	UpdateSectionMaterials();
	const FVector Size = Mesh.Bounds.IsValid ? Mesh.Bounds.GetSize() : FVector::ZeroVector;
	FNumberFormattingOptions Dimensions;
	Dimensions.MaximumFractionalDigits = 2;
	int64 TriangleCount = 0;
	for (const FVoxelAssetMeshSection& Section : Mesh.Sections)
	{
		TriangleCount += Section.Indices.Num() / 3;
	}
	const FText Statistics = FText::Format(LOCTEXT("PreviewStatistics", "{0} triangles · {1} vertices · {2} material sections · {3} bones · Bounds {4} × {5} × {6} cm"),
		FText::AsNumber(TriangleCount), FText::AsNumber(Mesh.VertexCount), FText::AsNumber(Mesh.Sections.Num()), FText::AsNumber(Rig.Bones.Num()),
		FText::AsNumber(Size.X, &Dimensions), FText::AsNumber(Size.Y, &Dimensions), FText::AsNumber(Size.Z, &Dimensions));
	Status = FText::Format(LOCTEXT("PixelPreviewStatistics", "{0} voxel faces · {1}"), FText::AsNumber(Mesh.ExposedFaces), Statistics).ToString();
	RequestRedraw();
}

void SVoxelAssetViewport::UpdateSectionMaterials()
{
	for (int32 SectionIndex = 0; SectionIndex < Mesh.Sections.Num(); ++SectionIndex)
	{
		const FVoxelAssetMeshSection& Section = Mesh.Sections[SectionIndex];
		if (const FVoxelAssetPalette* Palette = Data.Palette.FindByPredicate([&Section](const FVoxelAssetPalette& InPalette) { return InPalette.Id == Section.Palette; }))
		{
			FString Error;
			UMaterialInterface* Material = nullptr;
			const FVoxelAssetPalette* Previous = MaterialSources.Find(Palette->Id);
			if (Previous && Previous->Material == Palette->Material && Previous->Surface == Palette->Surface &&
				Previous->Color == Palette->Color && Previous->Roughness == Palette->Roughness &&
				Previous->Metallic == Palette->Metallic && Previous->Emissive == Palette->Emissive)
			{
				if (const TWeakObjectPtr<UMaterialInterface>* Existing = Materials.Find(Palette->Id))
				{
					Material = Existing->Get();
				}
			}
			if (!Material)
			{
				Material = FVoxelAssetBaker::CreateMaterial(*Palette, GetTransientPackage(), NAME_None, false, Error);
				if (Material)
				{
					MaterialSources.Add(Palette->Id, *Palette);
					Materials.Add(Palette->Id, TWeakObjectPtr<UMaterialInterface>(Material));
				}
			}
			if (Material)
			{
				if (MeshComponent->GetMaterial(SectionIndex) != Material)
				{
					MeshComponent->SetMaterial(SectionIndex, Material);
				}
			}
			else if (const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin())
			{
				Owner->Report(Error);
			}
		}
	}
	for (auto Iterator = MaterialSources.CreateIterator(); Iterator; ++Iterator)
	{
		if (!Data.Palette.ContainsByPredicate([&Iterator](const FVoxelAssetPalette& InPalette)
		{
			return InPalette.Id == Iterator.Key();
		}))
		{
			Materials.Remove(Iterator.Key());
			Iterator.RemoveCurrent();
		}
	}
}

void SVoxelAssetViewport::SetPose(const FGuid& InClip, double InFrame)
{
	Clip = InClip;
	Frame = InFrame;
	if (const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin(); Owner && Owner->UsedPose.IsValid())
	{
		const FVoxelAssetPose* Active = Data.Poses.FindByPredicate([&Owner](const FVoxelAssetPose& Pose) { return Pose.Id == Owner->UsedPose; });
		if (Active)
		{
			PreviewClip(AssetPoseImport::MakePreviewClip(*Active), 0.0);
			return;
		}
	}
	const FAnimationAuthoringClip* Animation = Data.Clips.FindByPredicate([this](const FAnimationAuthoringClip& InAnimation) { return InAnimation.Id == Clip; });
	TArray<FTransform> Local;
	FString Error;
	if (FAnimationAuthoring::Evaluate(Rig, Animation, Frame, Local, ComponentPose, Error))
	{
		UpdateSkin();
		RequestRedraw();
	}
	else
	{
		Status = Error;
	}
}

void SVoxelAssetViewport::SyncAuthoringPreview(const FVoxelAssetData& InData, bool bAnimation, bool bReferences, bool bCollision, bool bMaterials)
{
	if (bAnimation)
	{
		Data.Clips = InData.Clips;
		Data.Poses = InData.Poses;
		const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
		SetPose(Owner && Owner->bAnimationPreview ? Owner->SelectedClip : FGuid(),
			Owner && Owner->bAnimationPreview ? Owner->CurrentFrame : 0.0);
	}
	if (bReferences)
	{
		Data.References = InData.References;
		UpdateReferences();
	}
	if (bCollision)
	{
		Data.Collision = InData.Collision;
	}
	if (bMaterials)
	{
		Data.Palette = InData.Palette;
		UpdateSectionMaterials();
	}
	if (bReferences || bCollision || bMaterials)
	{
		RequestRedraw();
	}
}

void SVoxelAssetViewport::PreviewClip(const FAnimationAuthoringClip& InClip, double InFrame)
{
	if (!IsReady())
	{
		return;
	}
	TArray<FTransform> Local;
	FString Error;
	if (FAnimationAuthoring::Evaluate(Rig, &InClip, InFrame, Local, ComponentPose, Error))
	{
		UpdateSkin();
		RequestRedraw();
	}
	else
	{
		Status = Error;
	}
}

void SVoxelAssetViewport::RefreshWeights()
{
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (!Owner)
	{
		return;
	}
	const bool bShowWeights = Owner->bShowWeights || Owner->Tool == EVoxelAssetTool::Weight;
	if (!bShowWeights && WeightColors.IsEmpty())
	{
		return;
	}
	if (bShowWeights && !WeightMaterial)
	{
		UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
		Material->SetShadingModel(MSM_Unlit);
		Material->TwoSided = true;
		UMaterialExpressionVertexColor* VertexColor = NewObject<UMaterialExpressionVertexColor>(Material);
		Material->GetExpressionCollection().AddExpression(VertexColor);
		Material->GetEditorOnlyData()->EmissiveColor.Expression = VertexColor;
		Material->PostEditChange();
		WeightMaterial.Reset(Material);
	}
	WeightColors.Reset();
	for (int32 SectionIndex = 0; SectionIndex < Mesh.Sections.Num(); ++SectionIndex)
	{
		const FVoxelAssetMeshSection& Section = Mesh.Sections[SectionIndex];
		if (bShowWeights)
		{
			TArray<FLinearColor>& Colors = WeightColors.AddDefaulted_GetRef();
			Colors.SetNum(Section.Positions.Num());
			for (int32 VertexIndex = 0; VertexIndex < Section.Positions.Num(); ++VertexIndex)
			{
				float Weight = 0.0f;
				if (Section.Weights.IsValidIndex(VertexIndex))
				{
					for (const FVoxelAssetWeight& Influence : Section.Weights[VertexIndex])
					{
						if (Influence.Bone == Owner->SelectedBone)
						{
							Weight += Influence.Weight;
						}
					}
				}
				Colors[VertexIndex] = AssetAuthoringPreviewScene::GetWeightColor(Weight);
			}
		}
		UMaterialInterface* Material = bShowWeights ? WeightMaterial.Get() : Materials.FindRef(Mesh.Sections[SectionIndex].Palette).Get();
		MeshComponent->SetMaterial(SectionIndex, Material);
	}
	UpdateSkin(true);
	RequestRedraw();
}

void SVoxelAssetViewport::UpdateSkin(bool bForceUpload)
{
	if (ReferencePose.Num() != ComponentPose.Num())
	{
		return;
	}
	const auto MatchesPose = [this](const TArray<FTransform>& InPose)
	{
		if (InPose.Num() != ComponentPose.Num())
		{
			return false;
		}
		for (int32 BoneIndex = 0; BoneIndex < ComponentPose.Num(); ++BoneIndex)
		{
			if (!ComponentPose[BoneIndex].Equals(InPose[BoneIndex], UE_SMALL_NUMBER))
			{
				return false;
			}
		}
		return true;
	};
	if (!bForceUpload && MatchesPose(UploadedComponentPose))
	{
		return;
	}
	const bool bReferencePose = MatchesPose(ReferencePose);
	for (int32 SectionIndex = 0; SectionIndex < Mesh.Sections.Num(); ++SectionIndex)
	{
		const FVoxelAssetMeshSection& Section = Mesh.Sections[SectionIndex];
		const TArray<FLinearColor>& Colors = WeightColors.IsValidIndex(SectionIndex) ? WeightColors[SectionIndex] : Section.Colors;
		if (bReferencePose || Section.Weights.IsEmpty())
		{
			MeshComponent->UpdateMeshSection_LinearColor(SectionIndex, Section.Positions, Section.Normals, Section.UVs, Colors, TArray<FProcMeshTangent>(), false);
			continue;
		}
		TArray<FVector> Positions = Section.Positions;
		TArray<FVector> Normals = Section.Normals;
		ParallelFor(TEXT("VoxelAssetPreviewSkin"), Positions.Num(), 4096, [this, &Section, &Positions, &Normals](int32 VertexIndex)
		{
			if (!Section.Weights.IsValidIndex(VertexIndex) || Section.Weights[VertexIndex].IsEmpty())
			{
				return;
			}
			FVector Position = FVector::ZeroVector;
			FVector Normal = FVector::ZeroVector;
			double Total = 0.0;
			for (const FVoxelAssetWeight& Influence : Section.Weights[VertexIndex])
			{
				const int32* BoneIndex = Rig.Indices.Find(Influence.Bone);
				if (!BoneIndex || !ReferencePose.IsValidIndex(*BoneIndex))
				{
					continue;
				}
				const FVector LocalPosition = ReferencePose[*BoneIndex].InverseTransformPosition(Section.Positions[VertexIndex]);
				const FVector LocalNormal = ReferencePose[*BoneIndex].InverseTransformVectorNoScale(Section.Normals[VertexIndex]) * ReferencePose[*BoneIndex].GetScale3D();
				Position += ComponentPose[*BoneIndex].TransformPosition(LocalPosition) * Influence.Weight;
				Normal += ComponentPose[*BoneIndex].TransformVectorNoScale(LocalNormal / ComponentPose[*BoneIndex].GetScale3D()) * Influence.Weight;
				Total += Influence.Weight;
			}
			if (Total > UE_SMALL_NUMBER)
			{
				Positions[VertexIndex] = Position / Total;
				Normals[VertexIndex] = Normal.GetSafeNormal();
			}
		});
		MeshComponent->UpdateMeshSection_LinearColor(SectionIndex, Positions, Normals, Section.UVs, Colors, TArray<FProcMeshTangent>(), false);
	}
	UploadedComponentPose = ComponentPose;
}

void SVoxelAssetViewport::UpdateReferences()
{
	bool bUnchanged = AppliedReferences.Num() == Data.References.Num();
	for (int32 ReferenceIndex = 0; bUnchanged && ReferenceIndex < Data.References.Num(); ++ReferenceIndex)
	{
		const FVoxelAssetReference& Previous = AppliedReferences[ReferenceIndex];
		const FVoxelAssetReference& Current = Data.References[ReferenceIndex];
		bUnchanged = Previous.Id == Current.Id && Previous.Texture == Current.Texture &&
			Previous.SizeCm == Current.SizeCm &&
			FAssetSourceTexture::StaticStruct()->CompareScriptStruct(&Previous.EmbeddedTexture, &Current.EmbeddedTexture, 0);
	}
	if (bUnchanged)
	{
		for (const FVoxelAssetReference& Reference : Data.References)
		{
			if (const int32* Index = ReferenceComponentIndices.Find(Reference.Id))
			{
				UProceduralMeshComponent* Component = ReferenceComponents[*Index];
				Component->SetVisibility(Reference.bVisible);
				if (!Component->GetComponentTransform().Equals(Reference.LocalTransform))
				{
					Component->SetWorldTransform(Reference.LocalTransform);
				}
			}
		}
		return;
	}
	for (UProceduralMeshComponent* Component : ReferenceComponents)
	{
		PreviewScene->RemoveComponent(Component);
	}
	ReferenceComponents.Reset();
	ReferenceComponentIndices.Reset();
	for (const FVoxelAssetReference& Reference : Data.References)
	{
		FString Error;
		UTexture2D* Texture = Reference.EmbeddedTexture.HasPixels() ?
			AssetSourceTextureEditor::CreatePreview(Reference.EmbeddedTexture, Error) : Reference.Texture.LoadSynchronous();
		if (!Texture)
		{
			continue;
		}
		UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
		Material->SetShadingModel(MSM_Unlit);
		Material->TwoSided = true;
		Material->BlendMode = BLEND_Translucent;
		UMaterialExpressionTextureSample* Sample = NewObject<UMaterialExpressionTextureSample>(Material);
		Sample->Texture = Texture;
		Sample->SamplerType = SAMPLERTYPE_Color;
		Material->GetExpressionCollection().AddExpression(Sample);
		Material->GetEditorOnlyData()->EmissiveColor.Expression = Sample;
		Material->GetEditorOnlyData()->Opacity.Expression = Sample;
		Material->GetEditorOnlyData()->Opacity.OutputIndex = 4;
		Material->PostEditChange();
		UProceduralMeshComponent* Component = NewObject<UProceduralMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		const double HalfWidth = Reference.SizeCm.X * 0.5;
		const double HalfHeight = Reference.SizeCm.Y * 0.5;
		const TArray<FVector> Positions = {FVector(-HalfWidth, 0.0, -HalfHeight), FVector(HalfWidth, 0.0, -HalfHeight), FVector(HalfWidth, 0.0, HalfHeight), FVector(-HalfWidth, 0.0, HalfHeight)};
		const TArray<int32> Indices = {0, 2, 1, 0, 3, 2};
		const TArray<FVector> Normals = {FVector(0.0, -1.0, 0.0), FVector(0.0, -1.0, 0.0), FVector(0.0, -1.0, 0.0), FVector(0.0, -1.0, 0.0)};
		const TArray<FVector2D> UVs = {FVector2D(0.0, 1.0), FVector2D(1.0, 1.0), FVector2D(1.0, 0.0), FVector2D(0.0, 0.0)};
		const TArray<FLinearColor> Colors = {FLinearColor::White, FLinearColor::White, FLinearColor::White, FLinearColor::White};
		Component->CreateMeshSection_LinearColor(0, Positions, Indices, Normals, UVs, Colors, TArray<FProcMeshTangent>(), false, false);
		Component->SetMaterial(0, Material);
		PreviewScene->AddComponent(Component, Reference.LocalTransform);
		Component->SetVisibility(Reference.bVisible);
		ReferenceComponentIndices.Add(Reference.Id, ReferenceComponents.Add(Component));
	}
	AppliedReferences = Data.References;
}

void SVoxelAssetViewport::DrawOverlay(const FSceneView* InView, FPrimitiveDrawInterface* InPDI) const
{
	if (bCapturingSubject) return;
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (!Owner)
	{
		return;
	}
	if (Owner->bShowGrid)
	{
		AssetAuthoringPreviewScene::DrawGrid(*InPDI, EAssetPreviewGrid::Voxel);
	}
	if (Owner->bShowSkeleton)
	{
		for (int32 BoneIndex = 0; BoneIndex < Rig.Bones.Num(); ++BoneIndex)
		{
			if (!ComponentPose.IsValidIndex(BoneIndex))
			{
				continue;
			}
			const FLinearColor Color = Rig.Bones[BoneIndex].Id == Owner->SelectedBone ? FLinearColor::Yellow : FLinearColor(0.3f, 0.8f, 1.0f);
			const FVector Position = ComponentPose[BoneIndex].GetTranslation();
			InPDI->DrawPoint(Position, Color, 7.0f, SDPG_Foreground);
			const int32 ParentIndex = Rig.Parents[BoneIndex];
			if (ComponentPose.IsValidIndex(ParentIndex))
			{
				InPDI->DrawLine(ComponentPose[ParentIndex].GetTranslation(), Position, Color, SDPG_Foreground, 1.5f);
			}
		}
	}
	if (Owner->bShowCollision)
	{
		for (const FVoxelAssetCollision& Collision : Data.Collision)
		{
			if (Owner->bSoloSelectedPart && Collision.Part != Owner->SelectedPart) continue;
			const FTransform Local = Client->GetPendingLocalTransform(Collision.Id).Get(Collision.LocalTransform);
			const FTransform Transform = GetAttachmentTransform(Collision.Bone, Collision.Part, Local);
			AssetAuthoringPreviewScene::DrawCollisionBox(*InPDI, Transform, Collision.ExtentCm);
		}
		for (const FVoxelAssetSocket& Socket : Data.Sockets)
		{
			if (Owner->bSoloSelectedPart && Socket.Part != Owner->SelectedPart) continue;
			const FTransform Local = Client->GetPendingLocalTransform(Socket.Id).Get(Socket.LocalTransform);
			const FTransform Transform = GetAttachmentTransform(Socket.Bone, Socket.Part, Local);
			AssetAuthoringPreviewScene::DrawSocket(*InPDI, Transform);
		}
	}
	const FVoxelAssetPart* Part = Data.Parts.FindByPredicate([&Owner](const FVoxelAssetPart& InPart) { return InPart.Id == Owner->SelectedPart; });
	const FTransform* Transform = PartTransforms.Find(Owner->SelectedPart);
	if (Part && Transform)
	{
		if (Owner->bShowGrid && !Owner->bAnimationPreview)
		{
			const int32 FirstAxis = (Owner->PlaneAxis + 1) % 3;
			const int32 SecondAxis = (Owner->PlaneAxis + 2) % 3;
			for (int32 Line = -16; Line <= 16; ++Line)
			{
				for (int32 Direction = 0; Direction < 2; ++Direction)
				{
					const int32 Along = Direction == 0 ? FirstAxis : SecondAxis;
					const int32 Across = Direction == 0 ? SecondAxis : FirstAxis;
					FVector Start = FVector::ZeroVector;
					Start[Owner->PlaneAxis] = Owner->PlaneCoordinate * Part->CellSizeCm;
					Start[Along] = -16.0 * Part->CellSizeCm;
					Start[Across] = Line * Part->CellSizeCm;
					FVector End = Start;
					End[Along] = 16.0 * Part->CellSizeCm;
					InPDI->DrawLine(Transform->TransformPosition(Start), Transform->TransformPosition(End), FLinearColor(0.25f, 0.55f, 0.6f), SDPG_World);
				}
			}
		}
		const int32 VisibleSelection = Owner->bAnimationPreview ? 0 : FMath::Min(Owner->Selection.Num(), 2048);
		for (int32 CellIndex = 0; CellIndex < VisibleSelection; ++CellIndex)
		{
			const FVector Minimum = FVector(Owner->Selection[CellIndex]) * Part->CellSizeCm;
			DrawWireBox(InPDI, Transform->ToMatrixWithScale(), FBox(Minimum, Minimum + FVector(Part->CellSizeCm)), FLinearColor::Yellow, SDPG_Foreground);
		}
		if (Owner->bStroke)
		{
			const FVector Start = FVector(Owner->StrokeStart) * Part->CellSizeCm;
			const FVector End = FVector(Owner->StrokeEnd) * Part->CellSizeCm;
			FBox Box(ForceInit);
			Box += Start;
			Box += End;
			Box.Max += FVector(Part->CellSizeCm);
			DrawWireBox(InPDI, Transform->ToMatrixWithScale(), Box, FLinearColor(0.1f, 0.7f, 1.0f), SDPG_Foreground);
		}
	}
}

void SVoxelAssetViewport::FocusContent()
{
	const bool bCompareLOD = Client->LODComparisonView.IsValid();
	Client->FocusViewportOnBox(Mesh.Bounds.IsValid ? Mesh.Bounds : FBox(FVector(-50.0), FVector(50.0)), bCompareLOD);
	if (bCompareLOD) Client->PerspectiveCameraMoved();
}

void SVoxelAssetViewport::LinkLODComparisonCamera(const TSharedRef<SAssetMeshLODViewport>& Other)
{
	Client->LODComparisonView = Other->GetViewportClient();
	Other->LinkCameraClient(Client.ToSharedRef());
	Client->PerspectiveCameraMoved();
}

void SVoxelAssetViewport::OnFocusViewportToSelection()
{
	FocusContent();
}

void SVoxelAssetViewport::SetProjection(ELevelViewportType InType)
{
	Client->SetViewportType(InType);
	FocusContent();
	RequestRedraw();
}

FString SVoxelAssetViewport::GetCamera() const
{
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	const FVector Location = Client->GetViewLocation();
	const FRotator Rotation = Client->GetViewRotation();
	Result->SetNumberField(TEXT("projectionType"), static_cast<int32>(Client->GetViewportType()));
	Result->SetStringField(TEXT("location"), Location.ToString());
	Result->SetStringField(TEXT("rotation"), Rotation.ToString());
	Result->SetNumberField(TEXT("fieldOfView"), Client->ViewFOV);
	Result->SetNumberField(TEXT("orthoZoom"), Client->GetOrthoZoom());
	Result->SetBoolField(TEXT("ready"), IsReady());
	FString Json;
	FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json));
	return Json;
}

FString SVoxelAssetViewport::GetLighting() const
{
	if (!PreviewScene || !PreviewScene->DirectionalLight || !PreviewScene->SkyLight) return TEXT("Error: preview lighting is unavailable.");
	const FRotator Direction = PreviewScene->GetLightDirection();
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetNumberField(TEXT("pitch"), Direction.Pitch);
	Result->SetNumberField(TEXT("yaw"), Direction.Yaw);
	Result->SetNumberField(TEXT("roll"), Direction.Roll);
	Result->SetNumberField(TEXT("lightIntensity"), PreviewScene->DirectionalLight->Intensity);
	Result->SetNumberField(TEXT("skyIntensity"), PreviewScene->SkyLight->Intensity);
	Result->SetBoolField(TEXT("skyVisible"), PreviewScene->SkyLight->IsVisible());
	Result->SetStringField(TEXT("skyCubemap"), PreviewScene->SkyLight->Cubemap ? PreviewScene->SkyLight->Cubemap->GetPathName() : TEXT(""));
	Result->SetBoolField(TEXT("usingFallbackSky"), NeutralSky.IsValid() && PreviewScene->SkyLight->Cubemap == NeutralSky.Get());
	Result->SetBoolField(TEXT("autoRotate"), PreviewScene->GetCurrentProfile() && PreviewScene->GetCurrentProfile()->bRotateLightingRig);
	FString Json;
	FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json));
	return Json;
}

bool SVoxelAssetViewport::SetLighting(const FRotator& Direction, float LightIntensity, float SkyIntensity, FString& OutError)
{
	if (!PreviewScene)
	{
		OutError = TEXT("Preview lighting is unavailable.");
		return false;
	}
	if (!AssetAuthoringPreviewScene::SetLighting(*PreviewScene, Direction, LightIntensity, SkyIntensity, OutError)) return false;
	bSkyCapturePending = true;
	RequestRedraw();
	return true;
}

bool SVoxelAssetViewport::SetCamera(const FString& Projection, const FVector& Location, const FRotator& Rotation, float FieldOfView, float OrthoZoom, FString& OutError)
{
	ELevelViewportType Type = static_cast<ELevelViewportType>(-1);
	if (Projection == TEXT("Perspective")) Type = LVT_Perspective;
	else if (Projection == TEXT("Front")) Type = LVT_OrthoXZ;
	else if (Projection == TEXT("Back")) Type = LVT_OrthoNegativeXZ;
	else if (Projection == TEXT("Left")) Type = LVT_OrthoYZ;
	else if (Projection == TEXT("Right")) Type = LVT_OrthoNegativeYZ;
	else if (Projection == TEXT("Top")) Type = LVT_OrthoXY;
	else if (Projection == TEXT("Bottom")) Type = LVT_OrthoNegativeXY;
	if (static_cast<int32>(Type) < 0 || Location.ContainsNaN() || Rotation.ContainsNaN() ||
		!FMath::IsFinite(FieldOfView) || FieldOfView < 5.f || FieldOfView > 150.f ||
		!FMath::IsFinite(OrthoZoom) || OrthoZoom < 1.f || OrthoZoom > 1000000.f)
	{
		OutError = TEXT("Invalid camera: use a supported projection, finite transform, FOV 5..150 and OrthoZoom 1..1000000.");
		return false;
	}
	Client->SetViewportType(Type);
	Client->SetViewLocation(Location);
	Client->SetViewRotation(Rotation);
	Client->ViewFOV = FieldOfView;
	Client->SetOrthoZoom(OrthoZoom);
	RequestRedraw();
	return true;
}

bool SVoxelAssetViewport::CaptureSubject(int32 Scale, const FString& Angle, const FString& Background, FString& OutPath, FString& OutError)
{
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (!Owner || !IsReady() || !Client || !MeshComponent || !PreviewScene)
	{
		OutError = FString::Printf(TEXT("The voxel preview is not ready or has no visible subject. %s"), *Status);
		return false;
	}
	TGuardValue<bool> GridGuard(Owner->bShowGrid, false);
	TGuardValue<bool> SkeletonGuard(Owner->bShowSkeleton, false);
	TGuardValue<bool> CollisionGuard(Owner->bShowCollision, false);
	TGuardValue<bool> CaptureGuard(bCapturingSubject, true);
	return SocketModels->WithModelsHidden([&]
	{
		return AssetAuthoringPreviewScene::CaptureSubject(*Client, *PreviewScene, *MeshComponent, Mesh.Bounds, NeutralSky,
			Scale, Angle, Background, FPaths::ProjectSavedDir() / TEXT("Automation/VoxelPreview"), OutPath, OutError);
	});
}

bool SVoxelAssetViewport::Capture(int32 Width, int32 Height, FString& OutPath, FString& OutError)
{
	if (!IsReady() || Width < 64 || Height < 64 || Width > 4096 || Height > 4096)
	{
		OutError = TEXT("Wait for the source preview and request bounds between 64 and 4096 pixels.");
		return false;
	}
	TArray<FColor> Pixels;
	FIntVector Size;
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (!Owner)
	{
		OutError = TEXT("The voxel editor has closed.");
		return false;
	}
	TGuardValue<bool> GridGuard(Owner->bShowGrid, false);
	TGuardValue<bool> SkeletonGuard(Owner->bShowSkeleton, false);
	TGuardValue<bool> CollisionGuard(Owner->bShowCollision, false);
	Client->Viewport->Draw();
	FlushRenderingCommands();
	if (!FSlateApplication::Get().TakeScreenshot(ViewportWidget.ToSharedRef(), Pixels, Size) || Size.X <= 0 || Size.Y <= 0)
	{
		OutError = TEXT("Cannot capture the visible voxel preview viewport.");
		return false;
	}
	const double Scale = FMath::Min(1.0, FMath::Min(static_cast<double>(Width) / Size.X, static_cast<double>(Height) / Size.Y));
	const int32 OutputWidth = FMath::Max(1, FMath::RoundToInt(Size.X * Scale));
	const int32 OutputHeight = FMath::Max(1, FMath::RoundToInt(Size.Y * Scale));
	TArray<FColor> Resized;
	if (OutputWidth != Size.X || OutputHeight != Size.Y)
	{
		FImageUtils::ImageResize(Size.X, Size.Y, Pixels, OutputWidth, OutputHeight, Resized, true);
		Pixels = MoveTemp(Resized);
	}
	for (FColor& Pixel : Pixels) Pixel.A = 255;
	TArray64<uint8> Png;
	FImageUtils::PNGCompressImageArray(OutputWidth, OutputHeight, TArrayView64<const FColor>(Pixels.GetData(), Pixels.Num()), Png);
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelPreview");
	IFileManager::Get().MakeDirectory(*Directory, true);
	OutPath = FPaths::ConvertRelativePathToFull(Directory / (FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".png")));
	if (Png.IsEmpty() || !FFileHelper::SaveArrayToFile(Png, *OutPath))
	{
		OutError = TEXT("Cannot encode or save the preview PNG.");
		return false;
	}
	return true;
}
void SVoxelAssetViewport::RequestRedraw()
{
	if (Client)
	{
		Client->Invalidate();
	}
	Invalidate();
}

const FString& SVoxelAssetViewport::GetStatus() const
{
	return Status;
}

bool SVoxelAssetViewport::IsReady() const
{
	return bDataReady && !MeshTask;
}

bool SVoxelAssetViewport::Raycast(const FVector& InOrigin, const FVector& InDirection, FGuid& OutPart, FIntVector& OutCell, FIntVector& OutNormal) const
{
	return FVoxelAssetMesh::Raycast(SpatialIndex, InOrigin, InDirection, OutPart, OutCell, OutNormal);
}




FGuid SVoxelAssetViewport::PickBone(const FVector& InOrigin, const FVector& InDirection) const
{
	FGuid Result;
	double Nearest = TNumericLimits<double>::Max();
	for (int32 BoneIndex = 0; BoneIndex < ComponentPose.Num(); ++BoneIndex)
	{
		const FVector Offset = ComponentPose[BoneIndex].GetTranslation() - InOrigin;
		const double Distance = FVector::DotProduct(Offset, InDirection);
		if (Distance >= 0.0 && Distance < Nearest && (Offset - InDirection * Distance).SizeSquared() < 9.0)
		{
			Nearest = Distance;
			Result = Rig.Bones[BoneIndex].Id;
		}
	}
	return Result;
}

FTransform SVoxelAssetViewport::GetAttachmentTransform(const FGuid& Bone, const FGuid& Part, const FTransform& Local) const
{
	if (const int32* Index = Rig.Indices.Find(Bone); Index && ComponentPose.IsValidIndex(*Index))
	{
		return Local * ComponentPose[*Index];
	}
	if (const FTransform* Transform = PartTransforms.Find(Part))
	{
		return Local * *Transform;
	}
	return Local;
}

void SVoxelAssetViewport::UpdateSocketModels()
{
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (Owner)
	{
		for (const FVoxelAssetReference& Reference : Owner->GetDisplayedData().References)
		{
			if (const int32* Index = ReferenceComponentIndices.Find(Reference.Id))
			{
				UProceduralMeshComponent* Component = ReferenceComponents[*Index];
				const FTransform Transform = Client->GetPendingLocalTransform(Reference.Id).Get(Reference.LocalTransform);
				if (!Component->GetComponentTransform().Equals(Transform))
				{
					Component->SetWorldTransform(Transform);
				}
			}
		}
	}
	SocketModels->Update([&](FGuid Id) -> TOptional<FTransform>
	{
		if (Owner)
		{
			const FVoxelAssetSocket* Socket = Owner->GetDisplayedData().Sockets.FindByPredicate([Id](const FVoxelAssetSocket& Value)
			{
				return Value.Id == Id;
			});
			if (Socket && (!Owner->bSoloSelectedPart || Socket->Part == Owner->SelectedPart))
			{
				const FTransform Local = Client->GetPendingLocalTransform(Id).Get(Socket->LocalTransform);
				return GetAttachmentTransform(Socket->Bone, Socket->Part, Local);
			}
		}
		return {};
	});
}

TOptional<FAssetViewportTransform> SVoxelAssetViewport::ReadSelectionTransform() const
{
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (!Owner || !Owner->CanEditSelectionDetails() || Owner->Tool != EVoxelAssetTool::Select || !GEditor || GEditor->PlayWorld ||
		GEditor->bIsSimulatingInEditor)
	{
		return {};
	}
	const FVoxelAssetData& Source = Owner->Asset->Data;
	const auto Match = [Id = Owner->SelectedId](const auto& Entry) { return Entry.Id == Id; };
	switch (Owner->SelectedKind)
	{
	case EVoxelAssetTreeKind::Socket:
		if (const FVoxelAssetSocket* Socket = Source.Sockets.FindByPredicate(Match))
		{
			return FAssetViewportTransform{Socket->Id, Socket->LocalTransform,
				GetAttachmentTransform(Socket->Bone, Socket->Part, FTransform::Identity)};
		}
		break;
	case EVoxelAssetTreeKind::Collision:
		if (const FVoxelAssetCollision* Shape = Source.Collision.FindByPredicate(Match))
		{
			return FAssetViewportTransform{Shape->Id, Shape->LocalTransform,
				GetAttachmentTransform(Shape->Bone, Shape->Part, FTransform::Identity)};
		}
		break;
	case EVoxelAssetTreeKind::Reference:
		if (const FVoxelAssetReference* Reference = Source.References.FindByPredicate(Match))
		{
			return FAssetViewportTransform{Reference->Id, Reference->LocalTransform, FTransform::Identity};
		}
		break;
	case EVoxelAssetTreeKind::Part:
		if (const FVoxelAssetPart* Part = Source.Parts.FindByPredicate(Match))
		{
			const FTransform* Parent = PartTransforms.Find(Part->Parent);
			return FAssetViewportTransform{Part->Id, Part->LocalTransform, Parent ? *Parent : FTransform::Identity};
		}
		break;
	default: break;
	}
	return {};
}

void SVoxelAssetViewport::CommitSelectionTransform(FGuid Id, const FTransform& Local)
{
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (!Owner || !Owner->CanEditSelectionDetails() || Owner->SelectedId != Id)
	{
		return;
	}
	if (FStructProperty* Property = FindFProperty<FStructProperty>(Owner->SelectionProjection->GetStruct(), TEXT("LocalTransform")))
	{
		*Property->ContainerPtrToValuePtr<FTransform>(Owner->SelectionProjection->GetStructMemory()) = Local;
		FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
		Event.SetActiveMemberProperty(Property);
		Owner->CommitSelectionDetails(Event);
	}
}

FTransform SVoxelAssetViewport::ReadTransformParent() const
{
	if (const TOptional<FAssetViewportTransform> Target = ReadSelectionTransform())
	{
		return Target->Parent;
	}
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (const int32* Index = Owner ? Rig.Indices.Find(Owner->SelectedBone) : nullptr)
	{
		const int32 Parent = Rig.Parents[*Index];
		if (ComponentPose.IsValidIndex(Parent))
		{
			return ComponentPose[Parent];
		}
	}
	return FTransform::Identity;
}

bool SVoxelAssetViewport::GetPartTransform(const FGuid& InPart, FTransform& OutTransform) const
{
	const FTransform* Transform = PartTransforms.Find(InPart);
	if (!Transform)
	{
		return false;
	}
	OutTransform = *Transform;
	return true;
}

#undef LOCTEXT_NAMESPACE
