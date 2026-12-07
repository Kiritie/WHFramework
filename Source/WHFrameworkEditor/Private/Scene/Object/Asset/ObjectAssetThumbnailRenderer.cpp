#include "Scene/Object/Asset/ObjectAssetThumbnailRenderer.h"

#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Asset/ObjectAssetEditorService.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ObjectThumbnail.h"
#include "ObjectTools.h"
#include "SceneView.h"
#include "ThumbnailHelpers.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#include "UObject/UObjectGlobals.h"

bool UObjectAssetThumbnailRenderer::CanVisualizeAsset(UObject* Object)
{
	const UObjectAsset* Source = Cast<UObjectAsset>(Object);
	return Source && (!Source->Data.Faces.IsEmpty() || Source->Inputs.FindByPredicate([Source](const FVoxelAssetProduct& Input)
	{
		return Input.Source == Source->Id && Input.Kind == TEXT("SkeletalMesh");
	}));
}

void UObjectAssetThumbnailRenderer::Draw(UObject* Object, int32 X, int32 Y, uint32 Width, uint32 Height,
	FRenderTarget* RenderTarget, FCanvas* Canvas, bool bAdditionalViewFamily)
{
	UObjectAsset* Source = Cast<UObjectAsset>(Object);
	if (!Source || !CanVisualizeAsset(Source))
	{
		return;
	}
	if (!SourceModifiedHandle.IsValid())
	{
		SourceModifiedHandle = FCoreUObjectDelegates::OnObjectModified.AddUObject(this, &UObjectAssetThumbnailRenderer::OnSourceModified);
	}

	FThumbnailPreviewScene* Scene = nullptr;
	if (!Source->Data.Faces.IsEmpty())
	{
		if (PreviewSource.Get() != Source)
		{
			FString Error;
			PreviewMesh = FObjectAssetEditorService::CreatePreviewStaticMesh(*Source, Error);
			if (PreviewMesh)
			{
				for (const FStaticMaterial& Slot : PreviewMesh->GetStaticMaterials())
				{
					if (UMaterialInterface* Material = Slot.MaterialInterface)
					{
						Material->EnsureIsComplete();
					}
				}
			}
			PreviewSource = Source;
		}
		if (PreviewMesh)
		{
			if (!StaticScene)
			{
				StaticScene = MakeShared<FStaticMeshThumbnailScene>();
			}
			StaticScene->SetStaticMesh(PreviewMesh);
			Scene = StaticScene.Get();
		}
	}
	else if (USkeletalMesh* SourceMesh = Source->GetSourceMesh())
	{
		if (!SkeletalScene)
		{
			SkeletalScene = MakeShared<FSkeletalMeshThumbnailScene>();
		}
		SkeletalScene->SetSkeletalMesh(SourceMesh);
		Scene = SkeletalScene.Get();
	}
	if (Scene)
	{
		FSceneViewFamilyContext ViewFamily(FSceneViewFamily::ConstructionValues(RenderTarget, Scene->GetScene(), FEngineShowFlags(ESFIM_Game))
			.SetTime(GetTime()).SetAdditionalViewFamily(bAdditionalViewFamily));
		ViewFamily.EngineShowFlags.DisableAdvancedFeatures();
		ViewFamily.EngineShowFlags.MotionBlur = 0;
		ViewFamily.EngineShowFlags.LOD = 0;
		RenderViewFamily(Canvas, &ViewFamily, Scene->CreateView(&ViewFamily, X, Y, Width, Height));
		if (Scene == StaticScene.Get())
		{
			StaticScene->SetStaticMesh(nullptr);
		}
		else
		{
			SkeletalScene->SetSkeletalMesh(nullptr);
		}
	}
}

void UObjectAssetThumbnailRenderer::OnSourceModified(UObject* Object)
{
	UObjectAsset* Source = Cast<UObjectAsset>(Object);
	if (!Source)
	{
		return;
	}
	if (PreviewSource.Get() == Source)
	{
		PreviewSource.Reset();
		PreviewMesh = nullptr;
	}
	if (FObjectThumbnail* Thumbnail = ThumbnailTools::GetThumbnailForObject(Source))
	{
		Thumbnail->MarkAsDirty();
	}
	UThumbnailManager::Get().GetOnThumbnailDirtied().Broadcast(FSoftObjectPath(Source));
}

void UObjectAssetThumbnailRenderer::BeginDestroy()
{
	FCoreUObjectDelegates::OnObjectModified.Remove(SourceModifiedHandle);
	StaticScene.Reset();
	SkeletalScene.Reset();
	Super::BeginDestroy();
}
