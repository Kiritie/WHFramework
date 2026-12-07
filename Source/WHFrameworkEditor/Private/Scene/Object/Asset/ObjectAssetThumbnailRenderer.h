#pragma once

#include "ThumbnailRendering/DefaultSizedThumbnailRenderer.h"
#include "ObjectAssetThumbnailRenderer.generated.h"

class FStaticMeshThumbnailScene;
class FSkeletalMeshThumbnailScene;
class UObjectAsset;
class UStaticMesh;

UCLASS()
class UObjectAssetThumbnailRenderer final : public UDefaultSizedThumbnailRenderer
{
	GENERATED_BODY()

public:
	virtual bool CanVisualizeAsset(UObject* Object) override;
	virtual void Draw(UObject* Object, int32 X, int32 Y, uint32 Width, uint32 Height,
		FRenderTarget* RenderTarget, FCanvas* Canvas, bool bAdditionalViewFamily) override;
	virtual void BeginDestroy() override;

private:
	void OnSourceModified(UObject* Object);

	TWeakObjectPtr<UObjectAsset> PreviewSource;
	UPROPERTY(Transient)
	TObjectPtr<UStaticMesh> PreviewMesh;
	TSharedPtr<FStaticMeshThumbnailScene> StaticScene;
	TSharedPtr<FSkeletalMeshThumbnailScene> SkeletalScene;
	FDelegateHandle SourceModifiedHandle;
};
