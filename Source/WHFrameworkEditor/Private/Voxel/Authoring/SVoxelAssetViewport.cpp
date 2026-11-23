#include "Voxel/Authoring/SVoxelAssetViewport.h"

#include "AdvancedPreviewScene.h"
#include "AssetCompilingManager.h"
#include "Async/Async.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "InputCoreTypes.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "UnrealWidget.h"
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

class FVoxelAssetViewportClient final : public FEditorViewportClient
{
public:
	FVoxelAssetViewportClient(const TSharedRef<SVoxelAssetViewport>& InOwner, FAdvancedPreviewScene& InScene)
		: FEditorViewportClient(nullptr, &InScene, InOwner), Owner(InOwner)
	{
		SetViewLocation(EditorViewportDefs::DefaultPerspectiveViewLocation);
		SetViewRotation(EditorViewportDefs::DefaultPerspectiveViewRotation);
		SetViewMode(VMI_Lit);
		SetRealtime(true);
		EngineShowFlags.SetSelectionOutline(true);
		EngineShowFlags.SetModeWidgets(true);
	}

	virtual ~FVoxelAssetViewportClient() override
	{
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
		const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin();
		const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget ? ViewportWidget->Toolkit.Pin() : nullptr;
		FTransform Transform;
		return Toolkit && Toolkit->GetBoneWidgetTransform(Transform) ? Transform.GetLocation() : FVector::ZeroVector;
	}

	virtual UE::Widget::EWidgetMode GetWidgetMode() const override
	{
		return UsesTransformWidget() ? WidgetMode : UE::Widget::WM_None;
	}

	virtual void SetWidgetMode(UE::Widget::EWidgetMode InMode) override
	{
		WidgetMode = InMode;
		Invalidate();
	}

	bool UsesTransformWidget() const
	{
		const TSharedPtr<SVoxelAssetViewport> ViewportWidget = Owner.Pin();
		const TSharedPtr<FVoxelAssetToolkit> Toolkit = ViewportWidget ? ViewportWidget->Toolkit.Pin() : nullptr;
		return Toolkit && Toolkit->CanTransformBone();
	}

	virtual FMatrix GetWidgetCoordSystem() const override
	{
		return FMatrix::Identity;
	}

	virtual bool InputWidgetDelta(FViewport* InViewport, EAxisList::Type InAxis, FVector& InDrag, FRotator& InRotation, FVector& InScale) override
	{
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
		FEditorViewportClient::TrackingStopped();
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
		if (InArgs.Key == EKeys::LeftMouseButton && (GetCurrentWidgetAxis() != EAxisList::None || Toolkit->bBoneWidget))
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
		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(InViewport, GetScene(), EngineShowFlags).SetRealtimeUpdate(true));
		FSceneView* View = CalcSceneView(&ViewFamily);
		if (!View)
		{
			return false;
		}
		FViewportCursorLocation Cursor(View, this, InMouseX, InMouseY, true);
		OutOrigin = Cursor.GetOrigin();
		OutDirection = Cursor.GetDirection().GetSafeNormal();
		return !OutDirection.IsNearlyZero();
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
	UE::Widget::EWidgetMode WidgetMode = UE::Widget::WM_Translate;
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
	if (PreviewScene->SkyLight && !PreviewScene->SkyLight->Cubemap)
	{
		// 缺失环境贴图时，给本预览场景提供中性天空补光，不改共享 profile。
		FallbackSky.Reset(FImageUtils::CreateCheckerboardCubeTexture(FColor(200, 200, 200), FColor(200, 200, 200), 16));
		if (FallbackSky.IsValid())
		{
			TArray<UObject*> CompileObjects;
			CompileObjects.Add(FallbackSky.Get());
			FAssetCompilingManager::Get().FinishCompilationForObjects(CompileObjects);
			PreviewScene->SetSkyCubemap(FallbackSky.Get());
		}
	}
	if (PreviewScene->SkyLight)
	{
		PreviewScene->SkyLight->SetVisibility(true);
		if (PreviewScene->SkyLight->Intensity <= 0.0f) PreviewScene->SetSkyBrightness(1.0f);
		bSkyCapturePending = true;
	}
	PreviewScene->SetFloorVisibility(true, true);
	PreviewScene->SetEnvironmentVisibility(true, true);
	MeshComponent = NewObject<UProceduralMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	MeshComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	PreviewScene->AddComponent(MeshComponent, FTransform::Identity);
	SEditorViewport::Construct(SEditorViewport::FArguments());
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
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	FToolBarBuilder Toolbar(Owner ? Owner->GetToolkitCommands() : GetCommandList(), FMultiBoxCustomization::None);
	Toolbar.AddToolBarButton(FVoxelAssetCommands::Get().Grid);
	Toolbar.AddToolBarButton(FVoxelAssetCommands::Get().Skeleton);
	Toolbar.AddToolBarButton(FVoxelAssetCommands::Get().Collision);
	Toolbar.AddToolBarButton(FVoxelAssetCommands::Get().Focus);
	auto Projection = [this, &Toolbar](const FText& InText, ELevelViewportType InType)
	{
		Toolbar.AddToolBarButton(FUIAction(FExecuteAction::CreateSPLambda(this, [this, InType] { SetProjection(InType); })), NAME_None, InText, FText(), FSlateIcon());
	};
	Projection(LOCTEXT("Perspective", "Perspective"), LVT_Perspective);
	Projection(LOCTEXT("Top", "Top"), LVT_OrthoXY);
	Projection(LOCTEXT("Front", "Front (+Y)"), LVT_OrthoXZ);
	Projection(LOCTEXT("Side", "Side"), LVT_OrthoYZ);
	auto LightControl = [this, &Toolbar](const FText& Label, int32 Field)
	{
		Toolbar.AddWidget(
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(3, 0)
			[
				SNew(STextBlock).Text(Label)
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(72.0f)
				[
					SNew(SNumericEntryBox<float>)
					.MinValue(Field < 2 ? -180.0f : 0.0f)
					.MaxValue(Field < 2 ? 180.0f : 20.0f)
					.Value_Lambda([this, Field]() -> TOptional<float>
					{
						if (!PreviewScene || !PreviewScene->DirectionalLight || !PreviewScene->SkyLight) return TOptional<float>();
						const FRotator Direction = PreviewScene->GetLightDirection();
						if (Field == 0) return Direction.Yaw;
						if (Field == 1) return Direction.Pitch;
						return Field == 2 ? PreviewScene->DirectionalLight->Intensity : PreviewScene->SkyLight->Intensity;
					})
					.OnValueChanged_Lambda([this, Field](float Value)
					{
						if (!PreviewScene || !PreviewScene->DirectionalLight || !PreviewScene->SkyLight) return;
						FRotator Direction = PreviewScene->GetLightDirection();
						float LightIntensity = PreviewScene->DirectionalLight->Intensity;
						float SkyIntensity = PreviewScene->SkyLight->Intensity;
						if (Field == 0) Direction.Yaw = Value;
						else if (Field == 1) Direction.Pitch = Value;
						else if (Field == 2) LightIntensity = Value;
						else SkyIntensity = Value;
						FString Error;
						SetLighting(Direction, LightIntensity, SkyIntensity, Error);
					})
				]
			]);
	};
	LightControl(LOCTEXT("LightYaw", "Yaw"), 0);
	LightControl(LOCTEXT("LightPitch", "Pitch"), 1);
	LightControl(LOCTEXT("LightIntensity", "Light"), 2);
	LightControl(LOCTEXT("SkyIntensity", "Sky"), 3);
	return Toolbar.MakeWidget();
}

void SVoxelAssetViewport::SetData(const FVoxelAssetData& InData, EVoxelAssetRenderMode InRenderMode, const TSet<FGuid>& InPixelRenderParts)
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
	Task->Future = Async(EAsyncExecution::ThreadPool, [Task, InRenderMode, PixelRenderParts = InPixelRenderParts]
	{
		Task->bSuccess = FVoxelAssetMesh::Build(Task->Data, Task->Mesh, Task->Error, &Task->bCancelled, FGuid(), true, InRenderMode, PixelRenderParts);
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

void SVoxelAssetViewport::ApplyMesh(FVoxelAssetMeshResult&& InMesh)
{
	WeightColors.Reset();
	Mesh = MoveTemp(InMesh);
	MeshComponent->ClearAllMeshSections();
	for (int32 SectionIndex = 0; SectionIndex < Mesh.Sections.Num(); ++SectionIndex)
	{
		const FVoxelAssetMeshSection& Section = Mesh.Sections[SectionIndex];
		MeshComponent->CreateMeshSection_LinearColor(SectionIndex, Section.Positions, Section.Indices, Section.Normals, Section.UVs, Section.Colors, TArray<FProcMeshTangent>(), false, false);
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
				MeshComponent->SetMaterial(SectionIndex, Material);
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
	const FVector Size = Mesh.Bounds.IsValid ? Mesh.Bounds.GetSize() : FVector::ZeroVector;
	FNumberFormattingOptions Dimensions;
	Dimensions.MaximumFractionalDigits = 2;
	Status = FText::Format(LOCTEXT("PreviewStatistics", "{0} voxel faces · {1} triangles · {2} vertices · {3} material sections · {4} bones · Bounds {5} × {6} × {7} cm"),
		FText::AsNumber(Mesh.ExposedFaces), FText::AsNumber(Mesh.VertexCount / 2), FText::AsNumber(Mesh.VertexCount), FText::AsNumber(Mesh.Sections.Num()), FText::AsNumber(Rig.Bones.Num()),
		FText::AsNumber(Size.X, &Dimensions), FText::AsNumber(Size.Y, &Dimensions), FText::AsNumber(Size.Z, &Dimensions)).ToString();
	RequestRedraw();
}

void SVoxelAssetViewport::SetPose(const FGuid& InClip, double InFrame)
{
	Clip = InClip;
	Frame = InFrame;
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
	if (Owner->bShowWeights && !WeightMaterial)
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
		TArray<FLinearColor>& Colors = WeightColors.Add_GetRef(Section.Colors);
		if (Owner->bShowWeights)
		{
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
				Colors[VertexIndex] = FLinearColor::LerpUsingHSV(FLinearColor::Blue, FLinearColor::Red, FMath::Clamp(Weight, 0.0f, 1.0f));
			}
		}
		UMaterialInterface* Material = Owner->bShowWeights ? WeightMaterial.Get() : Materials.FindRef(Mesh.Sections[SectionIndex].Palette).Get();
		MeshComponent->SetMaterial(SectionIndex, Material);
	}
	UpdateSkin();
	RequestRedraw();
}

void SVoxelAssetViewport::UpdateSkin()
{
	if (ReferencePose.Num() != ComponentPose.Num())
	{
		return;
	}
	for (int32 SectionIndex = 0; SectionIndex < Mesh.Sections.Num(); ++SectionIndex)
	{
		const FVoxelAssetMeshSection& Section = Mesh.Sections[SectionIndex];
		TArray<FVector> Positions = Section.Positions;
		TArray<FVector> Normals = Section.Normals;
		const TArray<FLinearColor>& Colors = WeightColors.IsValidIndex(SectionIndex) ? WeightColors[SectionIndex] : Section.Colors;
		for (int32 VertexIndex = 0; VertexIndex < Positions.Num(); ++VertexIndex)
		{
			if (!Section.Weights.IsValidIndex(VertexIndex) || Section.Weights[VertexIndex].IsEmpty())
			{
				continue;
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
		}
		MeshComponent->UpdateMeshSection_LinearColor(SectionIndex, Positions, Normals, Section.UVs, Colors, TArray<FProcMeshTangent>(), false);
	}
}

void SVoxelAssetViewport::UpdateReferences()
{
	bool bUnchanged = AppliedReferences.Num() == Data.References.Num();
	for (int32 ReferenceIndex = 0; bUnchanged && ReferenceIndex < Data.References.Num(); ++ReferenceIndex)
	{
		const FVoxelAssetReference& Previous = AppliedReferences[ReferenceIndex];
		const FVoxelAssetReference& Current = Data.References[ReferenceIndex];
		bUnchanged = Previous.Id == Current.Id && Previous.Texture == Current.Texture && Previous.bVisible == Current.bVisible &&
			Previous.SizeCm == Current.SizeCm && Previous.LocalTransform.Equals(Current.LocalTransform);
	}
	if (bUnchanged)
	{
		return;
	}
	for (UProceduralMeshComponent* Component : ReferenceComponents)
	{
		PreviewScene->RemoveComponent(Component);
	}
	ReferenceComponents.Reset();
	for (const FVoxelAssetReference& Reference : Data.References)
	{
		if (!Reference.bVisible)
		{
			continue;
		}
		UTexture2D* Texture = Reference.Texture.LoadSynchronous();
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
		ReferenceComponents.Add(Component);
	}
	AppliedReferences = Data.References;
}

void SVoxelAssetViewport::DrawOverlay(const FSceneView* InView, FPrimitiveDrawInterface* InPDI) const
{
	const TSharedPtr<FVoxelAssetToolkit> Owner = Toolkit.Pin();
	if (!Owner)
	{
		return;
	}
	if (Owner->bShowGrid)
	{
		for (int32 Line = -8; Line <= 8; ++Line)
		{
			const double Offset = Line * 25.0;
			InPDI->DrawLine(FVector(Offset, -200.0, 0.0), FVector(Offset, 200.0, 0.0), FLinearColor(0.25f, 0.35f, 0.45f), SDPG_World);
			InPDI->DrawLine(FVector(-200.0, Offset, 0.0), FVector(200.0, Offset, 0.0), FLinearColor(0.25f, 0.35f, 0.45f), SDPG_World);
		}
		InPDI->DrawPoint(FVector::ZeroVector, FLinearColor::White, 5.0f, SDPG_Foreground);
		InPDI->DrawLine(FVector::ZeroVector, FVector(25.0, 0.0, 0.0), FLinearColor::Red, SDPG_Foreground, 2.0f);
		InPDI->DrawLine(FVector::ZeroVector, FVector(0.0, 25.0, 0.0), FLinearColor::Green, SDPG_Foreground, 2.0f);
		InPDI->DrawLine(FVector::ZeroVector, FVector(0.0, 0.0, 25.0), FLinearColor::Blue, SDPG_Foreground, 2.0f);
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
	auto AttachmentTransform = [this](const FGuid& InBone, const FGuid& InPart, const FTransform& InLocal)
	{
		if (const int32* BoneIndex = Rig.Indices.Find(InBone))
		{
			if (ComponentPose.IsValidIndex(*BoneIndex))
			{
				return InLocal * ComponentPose[*BoneIndex];
			}
		}
		if (const FTransform* Transform = PartTransforms.Find(InPart))
		{
			return InLocal * *Transform;
		}
		return InLocal;
	};
	if (Owner->bShowCollision)
	{
		for (const FVoxelAssetCollision& Collision : Data.Collision)
		{
			if (Owner->bSoloSelectedPart && Collision.Part != Owner->SelectedPart) continue;
			const FTransform Transform = AttachmentTransform(Collision.Bone, Collision.Part, Collision.LocalTransform);
			DrawWireBox(InPDI, Transform.ToMatrixWithScale(), FBox(-Collision.ExtentCm, Collision.ExtentCm), FLinearColor::Green, SDPG_Foreground);
		}
		for (const FVoxelAssetSocket& Socket : Data.Sockets)
		{
			if (Owner->bSoloSelectedPart && Socket.Part != Owner->SelectedPart) continue;
			const FTransform Transform = AttachmentTransform(Socket.Bone, Socket.Part, Socket.LocalTransform);
			InPDI->DrawPoint(Transform.GetTranslation(), FLinearColor(1.f, 0.f, 1.f), 7.0f, SDPG_Foreground);
			InPDI->DrawLine(Transform.GetTranslation(), Transform.TransformPosition(FVector(5.0, 0.0, 0.0)), FLinearColor::Red, SDPG_Foreground);
		}
	}
	const FVoxelAssetPart* Part = Data.Parts.FindByPredicate([&Owner](const FVoxelAssetPart& InPart) { return InPart.Id == Owner->SelectedPart; });
	const FTransform* Transform = PartTransforms.Find(Owner->SelectedPart);
	if (Part && Transform)
	{
		const FVector Pivot = Part->PivotCm;
		InPDI->DrawPoint(Pivot, FLinearColor(1.f, 0.55f, 0.f), 9.0f, SDPG_Foreground);
		InPDI->DrawLine(Pivot, Pivot + Transform->GetRotation().GetAxisX() * 10.0, FLinearColor::Red, SDPG_Foreground);
		InPDI->DrawLine(Pivot, Pivot + Transform->GetRotation().GetAxisY() * 10.0, FLinearColor::Green, SDPG_Foreground);
		InPDI->DrawLine(Pivot, Pivot + Transform->GetRotation().GetAxisZ() * 10.0, FLinearColor::Blue, SDPG_Foreground);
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
	Client->FocusViewportOnBox(Mesh.Bounds.IsValid ? Mesh.Bounds : FBox(FVector(-50.0), FVector(50.0)));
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
	Result->SetBoolField(TEXT("usingFallbackSky"), FallbackSky.IsValid() && PreviewScene->SkyLight->Cubemap == FallbackSky.Get());
	Result->SetBoolField(TEXT("autoRotate"), PreviewScene->GetCurrentProfile() && PreviewScene->GetCurrentProfile()->bRotateLightingRig);
	FString Json;
	FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Json));
	return Json;
}

bool SVoxelAssetViewport::SetLighting(const FRotator& Direction, float LightIntensity, float SkyIntensity, FString& OutError)
{
	if (!PreviewScene || !PreviewScene->DirectionalLight || !PreviewScene->SkyLight)
	{
		OutError = TEXT("Preview lighting is unavailable.");
		return false;
	}
	if (Direction.ContainsNaN() || !FMath::IsFinite(LightIntensity) || !FMath::IsFinite(SkyIntensity) || LightIntensity < 0.0f || LightIntensity > 20.0f || SkyIntensity < 0.0f || SkyIntensity > 20.0f)
	{
		OutError = TEXT("Provide finite light direction and intensities between 0 and 20.");
		return false;
	}
	PreviewScene->SetLightDirection(Direction);
	PreviewScene->SetLightBrightness(LightIntensity);
	PreviewScene->SetSkyBrightness(SkyIntensity);
	PreviewScene->SkyLight->SetVisibility(SkyIntensity > 0.0f);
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
