#include "Character/Asset/CharacterAssetThumbnailRenderer.h"

#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterAssetEditorService.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "Misc/ObjectThumbnail.h"
#include "ObjectTools.h"
#include "SceneView.h"
#include "ThumbnailHelpers.h"
#include "ThumbnailRendering/ThumbnailManager.h"
#include "UObject/UObjectGlobals.h"

bool UCharacterAssetThumbnailRenderer::CanVisualizeAsset(UObject* Object)
{
	const UCharacterAsset* Source = Cast<UCharacterAsset>(Object);
	return Source && (!Source->Data.Faces.IsEmpty() || Source->Inputs.FindByPredicate([Source](const FVoxelAssetProduct& Input)
	{
		return Input.Source == Source->Id && Input.Kind == TEXT("SkeletalMesh");
	}));
}

void UCharacterAssetThumbnailRenderer::Draw(UObject* Object, int32 X, int32 Y, uint32 Width, uint32 Height,
	FRenderTarget* RenderTarget, FCanvas* Canvas, bool bAdditionalViewFamily)
{
	UCharacterAsset* Source = Cast<UCharacterAsset>(Object);
	if (!Source || !CanVisualizeAsset(Source))
	{
		return;
	}
	if (!SourceModifiedHandle.IsValid())
	{
		SourceModifiedHandle = FCoreUObjectDelegates::OnObjectModified.AddUObject(this, &UCharacterAssetThumbnailRenderer::OnSourceModified);
	}

	FThumbnailPreviewScene* Scene = nullptr;
	if (!Source->Data.Faces.IsEmpty())
	{
		if (PreviewSource.Get() != Source)
		{
			FString Error;
			PreviewMesh = FCharacterAssetEditorService::CreatePreviewStaticMesh(*Source, Error);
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

void UCharacterAssetThumbnailRenderer::OnSourceModified(UObject* Object)
{
	UCharacterAsset* Source = Cast<UCharacterAsset>(Object);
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

void UCharacterAssetThumbnailRenderer::BeginDestroy()
{
	FCoreUObjectDelegates::OnObjectModified.Remove(SourceModifiedHandle);
	StaticScene.Reset();
	SkeletalScene.Reset();
	Super::BeginDestroy();
}
