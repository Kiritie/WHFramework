#pragma once

#include "CoreMinimal.h"

struct FAssetTemplateType
{
	UClass* AssetClass = nullptr;
	FName Category;
	FText Label;
};

struct FAssetTemplate
{
	FName Key;
	FText Label;
	FText Description;
	FSoftObjectPath Source;
};

class WHFRAMEWORKEDITOR_API FAssetTemplateDialog
{
public:
	static void GetSourceTypes(UClass* Base, TArray<FAssetTemplateType>& Out);
	static void GetSavedTemplates(UClass* TemplateClass, TArray<FAssetTemplate>& Out,
		TFunctionRef<bool(const UObject&, FText&, FText&)> ReadTemplate);
	static FString GetTemplateFolder(const UObject& Source, const TCHAR* Category);
	static bool Pick(const FText& Title, const TArray<FAssetTemplateType>& Types,
		TFunctionRef<void(const FAssetTemplateType&, TArray<FAssetTemplate>&, FName&)> GetTemplates,
		FAssetTemplateType& OutType, FAssetTemplate& OutTemplate);
};
