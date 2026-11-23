#pragma once

#include "ThumbnailRendering/DefaultSizedThumbnailRenderer.h"
#include "VoxelAssetThumbnailRenderer.generated.h"

struct FVoxelAssetThumbnailState;

UCLASS()
class UVoxelAssetThumbnailRenderer : public UDefaultSizedThumbnailRenderer
{
	GENERATED_BODY()

public:
	virtual void BeginDestroy() override;
	virtual bool CanVisualizeAsset(UObject* Object) override;
	virtual EThumbnailRenderFrequency GetThumbnailRenderFrequency(UObject* Object) const override { return EThumbnailRenderFrequency::OnPropertyChange; }
	virtual void Draw(UObject* Object, int32 X, int32 Y, uint32 Width, uint32 Height, FRenderTarget* Viewport, FCanvas* Canvas, bool bAdditionalViewFamily) override;

private:
	FVoxelAssetThumbnailState* State = nullptr;
};
