#pragma once

#include "CoreMinimal.h"

class UVoxelAsset;
struct FAssetCreationSourceState;

class WHFRAMEWORKEDITOR_API FVoxelAssetCreator
{
public:
	static void RegisterTemplates();
	static void UnregisterTemplates();
	static bool ValidateSource(const UVoxelAsset& InSource, FString& OutError);
	static bool ValidateBuildSource(UObject& InSource, FAssetCreationSourceState& OutState, FString& OutError);
};
