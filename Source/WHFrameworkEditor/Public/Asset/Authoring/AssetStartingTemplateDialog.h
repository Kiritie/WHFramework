#pragma once

#include "CoreMinimal.h"

struct FAssetStartingTemplateType
{
	UClass* AssetClass = nullptr;
	FName Category;
	FText Label;
};

struct FAssetStartingTemplate
{
	FName Key;
	FText Label;
	FText Description;
	FSoftObjectPath Source;
};

class WHFRAMEWORKEDITOR_API FAssetStartingTemplateDialog
{
public:
	static void GetSourceTypes(UClass* Base, TArray<FAssetStartingTemplateType>& Out);
	static bool Pick(const FText& Title, const TArray<FAssetStartingTemplateType>& Types,
		TFunctionRef<void(const FAssetStartingTemplateType&, TArray<FAssetStartingTemplate>&, FName&)> GetTemplates,
		FAssetStartingTemplateType& OutType, FAssetStartingTemplate& OutTemplate);
};
