#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPath.h"

enum class EImageGeneratorTextureUsage : uint8
{
	World,
	UI
};

struct FImageGeneratorOptions
{
	FIntPoint Size = FIntPoint::ZeroValue;
	int32 Margin = 0;
	bool bTransparent = true;
	EImageGeneratorTextureUsage TextureUsage = EImageGeneratorTextureUsage::UI;

	bool Validate(FText& OutError) const;
	FString BuildPrompt(const FString& InPrompt) const;
};

class FImageGeneratorOutput
{
public:
	bool Resolve(const FString& InDirectory, const FString& InContentFolder, const FString& InName,
		bool bInUniqueName, FText& OutError);
	FText Save(const TArray<uint8>& InPng, const FImageGeneratorOptions& InOptions, FString& OutFilename, FSoftObjectPath& OutTexture) const;
	static bool SplitSheet(const TArray<uint8>& InPng, FIntPoint InGrid, int32 InCount,
		TArray<TArray<uint8>>& OutTiles, FIntPoint& OutTileSize, FText& OutError);

private:
	FString Filename;
	FString TexturePackage;
};
