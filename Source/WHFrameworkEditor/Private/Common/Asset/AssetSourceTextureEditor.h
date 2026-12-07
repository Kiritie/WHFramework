#pragma once

#include "CoreMinimal.h"

struct FAssetSourceTexture;
class UTexture2D;

namespace AssetSourceTextureEditor
{
	bool ReadImageFile(const FString& Filename, FAssetSourceTexture& OutTexture, FString& OutError);
	bool Initialize(const FAssetSourceTexture& Source, UTexture2D& Texture, FString& OutError);
	UTexture2D* CreatePreview(const FAssetSourceTexture& Source, FString& OutError);
}
