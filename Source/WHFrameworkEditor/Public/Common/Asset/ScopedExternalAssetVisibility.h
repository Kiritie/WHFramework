#pragma once

#include "CoreMinimal.h"

// UE's IK editor checks Content Browser visibility even for newly created in-memory meshes.
class WHFRAMEWORKEDITOR_API FScopedExternalAssetVisibility
{
public:
	explicit FScopedExternalAssetVisibility(const FString& ManagedDirectory);
	~FScopedExternalAssetVisibility();
	FScopedExternalAssetVisibility(const FScopedExternalAssetVisibility&) = delete;
	FScopedExternalAssetVisibility& operator=(const FScopedExternalAssetVisibility&) = delete;

private:
	FString Root;
};
