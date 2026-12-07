#pragma once

#include "CoreMinimal.h"
#include "Engine/Texture.h"
#include "AssetSourceTexture.generated.h"

USTRUCT()
struct WHFRAMEWORK_API FAssetSourceTexture
{
	GENERATED_BODY()

	UPROPERTY()
	FGuid Id;

	UPROPERTY()
	FName Name;

	UPROPERTY()
	int32 Width = 0;

	UPROPERTY()
	int32 Height = 0;

	UPROPERTY()
	TEnumAsByte<ETextureSourceFormat> Format = TSF_Invalid;

	UPROPERTY()
	bool bSRGB = true;

	UPROPERTY()
	TEnumAsByte<TextureCompressionSettings> Compression = TC_Default;

	UPROPERTY()
	TArray<uint8> Pixels;

	UPROPERTY()
	bool bVisible = true;

	bool HasPixels() const
	{
		return !Pixels.IsEmpty();
	}
};
