#pragma once

#include "CoreMinimal.h"

struct FAssetCreationRequest;

/** Registers built-in sources and opens Asset Creator. */
class WHFRAMEWORKEDITOR_API FAssetCreator
{
public:
	static void RegisterBuildSources();
	static void UnregisterBuildSources();
	static void CloseWindows();
	static void OpenWindow(const FAssetCreationRequest* InRequest = nullptr, bool bInRepublish = false);
	static void ShowReferences();
	static void RefreshReferences();
};
