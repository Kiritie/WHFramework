#include "Asset/Authoring/SAssetMeshLODViewport.h"

#include "AdvancedPreviewScene.h"
#include "Asset/Authoring/AssetAuthoringPreviewScene.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "EditorViewportClient.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureCube.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "StaticMeshResources.h"
#include "Viewports.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	class FMeshLODViewportClient final : public FEditorViewportClient
	{
	public:
		using FEditorViewportClient::FEditorViewportClient;

		TWeakPtr<FEditorViewportClient> OtherView;

		void PerspectiveCameraMoved() override
		{
			if (const TSharedPtr<FEditorViewportClient> Other = OtherView.Pin())
			{
				SAssetMeshLODViewport::CopyCamera(*this, *Other);
			}
		}
	};
}

void SAssetMeshLODViewport::Construct(const FArguments& Args)
{
	Scene = MakeShared<FAdvancedPreviewScene>(FPreviewScene::ConstructionValues());
	if (AssetAuthoringPreviewScene::ConfigureLighting(*Scene, NeutralSky))
	{
		Scene->UpdateCaptureContents();
	}
	StaticComponent = NewObject<UStaticMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	SkeletalComponent = NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	StaticComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	SkeletalComponent->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Scene->AddComponent(StaticComponent, FTransform::Identity);
	Scene->AddComponent(SkeletalComponent, FTransform::Identity);
	SEditorViewport::Construct(SEditorViewport::FArguments());
}

SAssetMeshLODViewport::~SAssetMeshLODViewport()
{
	if (Client) Client->Viewport = nullptr;
	if (Scene && StaticComponent) Scene->RemoveComponent(StaticComponent);
	if (Scene && SkeletalComponent) Scene->RemoveComponent(SkeletalComponent);
}

TSharedRef<FEditorViewportClient> SAssetMeshLODViewport::MakeEditorViewportClient()
{
	TSharedRef<FMeshLODViewportClient> View = MakeShared<FMeshLODViewportClient>(nullptr, Scene.Get(), SharedThis(this));
	View->SetViewMode(VMI_Lit);
	View->SetViewLocation(EditorViewportDefs::DefaultPerspectiveViewLocation);
	View->SetViewRotation(EditorViewportDefs::DefaultPerspectiveViewRotation);
	View->SetRealtime(false);
	View->EngineShowFlags.SetGrid(false);
	return View;
}

void SAssetMeshLODViewport::LinkCamera(const TSharedRef<SAssetMeshLODViewport>& Other)
{
	LinkCameraClient(Other->Client.ToSharedRef());
	Other->LinkCameraClient(Client.ToSharedRef());
}

void SAssetMeshLODViewport::LinkCameraClient(const TSharedRef<FEditorViewportClient>& Other)
{
	StaticCastSharedPtr<FMeshLODViewportClient>(Client)->OtherView = Other;
}

void SAssetMeshLODViewport::CopyCamera(const FEditorViewportClient& Source, FEditorViewportClient& Destination)
{
	if (Destination.GetViewportType() != Source.GetViewportType())
	{
		Destination.SetViewportType(Source.GetViewportType());
	}
	Destination.SetViewLocation(Source.GetViewLocation());
	Destination.SetViewRotation(Source.GetViewRotation());
	Destination.SetLookAtLocation(Source.GetLookAtLocation());
	Destination.ViewFOV = Source.ViewFOV;
	Destination.SetOrthoZoom(Source.GetOrthoZoom());
	Destination.Invalidate();
}

void SAssetMeshLODViewport::SetMesh(UStaticMesh* Static, USkeletalMesh* Skeletal, int32 LODIndex, bool bFocus)
{
	StaticComponent->SetStaticMesh(Static);
	StaticComponent->SetForcedLodModel(LODIndex + 1);
	const bool bNewSkeletalMesh = SkeletalComponent->GetSkeletalMeshAsset() != Skeletal;
	SkeletalComponent->SetSkeletalMesh(Skeletal);
	SkeletalComponent->SetForcedLOD(LODIndex + 1);
	if (Skeletal)
	{
		const bool bChangedLOD = SkeletalComponent->UpdateLODStatus();
		if (bChangedLOD || bNewSkeletalMesh)
		{
			SkeletalComponent->RefreshBoneTransforms();
			SkeletalComponent->MarkRenderDynamicDataDirty();
		}
	}
	if (bFocus && (Static || Skeletal))
	{
		Client->FocusViewportOnBox(Static ? Static->GetBounds().GetBox() : Skeletal->GetBounds().GetBox(), true);
		StaticCastSharedPtr<FMeshLODViewportClient>(Client)->PerspectiveCameraMoved();
	}
	Client->Invalidate();
}

#define LOCTEXT_NAMESPACE "AssetMeshLODPreview"

namespace
{
	struct FRenderLODStats
	{
		int32 Triangles;
		int32 Vertices;
		float ScreenSize;
	};

	TOptional<FRenderLODStats> ReadLOD(const UObject* Mesh, int32 Index)
	{
		if (const USkeletalMesh* Skeletal = Cast<USkeletalMesh>(Mesh))
		{
			const FSkeletalMeshRenderData* Render = Skeletal->GetResourceForRendering();
			const FSkeletalMeshLODInfo* Info = Skeletal->GetLODInfo(Index);
			if (Render && Info && Render->LODRenderData.IsValidIndex(Index))
			{
				const FSkeletalMeshLODRenderData& LOD = Render->LODRenderData[Index];
				return FRenderLODStats{int32(LOD.GetTotalFaces()), int32(LOD.GetNumVertices()), Info->ScreenSize.Default};
			}
		}
		if (const UStaticMesh* Static = Cast<UStaticMesh>(Mesh))
		{
			const FStaticMeshRenderData* Render = Static->GetRenderData();
			if (Render && Render->LODResources.IsValidIndex(Index))
			{
				const FStaticMeshLODResources& LOD = Render->LODResources[Index];
				return FRenderLODStats{int32(LOD.GetNumTriangles()), int32(LOD.GetNumVertices()), Render->ScreenSize[Index].Default};
			}
		}
		return {};
	}
}

void SAssetMeshLODComparison::Construct(const FArguments& Args)
{
	Viewport = SNew(SAssetMeshLODViewport);
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4, 2)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth()
			[SAssignNew(LODSelector, SComboBox<TSharedPtr<int32>>)
				.OptionsSource(&Levels)
				.IsEnabled_Lambda([this] { return Levels.Num() > 1; })
				.OnGenerateWidget_Lambda([](TSharedPtr<int32> Item) { return SNew(STextBlock).Text(LevelName(*Item)); })
				.OnSelectionChanged_Lambda([this](TSharedPtr<int32> Item, ESelectInfo::Type SelectInfo)
				{
					if (Item && SelectInfo != ESelectInfo::Direct) SelectLevel(*Item, false);
				})
				[SNew(STextBlock).Text_Lambda([this] { return Levels.IsEmpty() ? LOCTEXT("NoLevels", "No LODs") : LevelName(Level); })]]
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(8, 0)
			[SNew(STextBlock).Text_Lambda([this] { return OriginLabel; })]
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[AssetAuthoringPreviewScene::MakeViewportPanel(Viewport.ToSharedRef(), TAttribute<FText>::CreateLambda([this] { return Stats; }))]
	];
}

FText SAssetMeshLODComparison::LevelName(int32 Index)
{
	return FText::Format(LOCTEXT("Level", "LOD {0}"), FText::AsNumber(Index));
}

bool SAssetMeshLODComparison::SetMesh(UObject* Mesh, const FText& Origin, int32 PreferredLOD, bool bFocus)
{
	ComparedMesh.Reset(Mesh);
	OriginLabel = Origin;
	LODSelector->ClearSelection();
	Levels.Reset();
	for (int32 Index = 0; ReadLOD(Mesh, Index).IsSet(); ++Index)
	{
		Levels.Add(MakeShared<int32>(Index));
	}
	LODSelector->RefreshOptions();
	if (Levels.IsEmpty())
	{
		ComparedMesh.Reset();
		Viewport->SetMesh(nullptr, nullptr, 0);
		Stats = FText::GetEmpty();
		Level = 0;
		return false;
	}
	Level = FMath::Clamp(PreferredLOD, 0, Levels.Num() - 1);
	LODSelector->SetSelectedItem(Levels[Level]);
	SelectLevel(Level, bFocus);
	return true;
}

void SAssetMeshLODComparison::SelectLevel(int32 Index, bool bFocus)
{
	UObject* Mesh = ComparedMesh.Get();
	const TOptional<FRenderLODStats> Data = ReadLOD(Mesh, Index);
	if (!Data.IsSet()) return;
	Level = Index;
	Viewport->SetMesh(Cast<UStaticMesh>(Mesh), Cast<USkeletalMesh>(Mesh), Index, bFocus);
	Stats = FText::Format(LOCTEXT("PreviewStats", "{0} triangles  ·  {1} vertices\nScreen size: {2}"),
		FText::AsNumber(Data->Triangles), FText::AsNumber(Data->Vertices), FText::AsNumber(Data->ScreenSize));
}

FText SAssetMeshLODComparison::FormatSourceStats(const UObject* Mesh)
{
	const TOptional<FRenderLODStats> Data = ReadLOD(Mesh, 0);
	return Data.IsSet() ? FText::Format(LOCTEXT("SourceStats", "{0} triangles  ·  {1} vertices"),
		FText::AsNumber(Data->Triangles), FText::AsNumber(Data->Vertices)) : FText::GetEmpty();
}

#undef LOCTEXT_NAMESPACE
