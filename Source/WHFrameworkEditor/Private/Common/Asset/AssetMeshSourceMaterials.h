#pragma once

#include "CoreMinimal.h"

class UMaterialInterface;
class UTexture;
struct FCharacterSourceData;

namespace AssetMeshSourceMaterials
{
	int32 ReadTexture(UTexture* Texture, FCharacterSourceData& Data, FString& Error);
	bool Read(FName Slot, UMaterialInterface* Material, const FString& ImportDirectory, FCharacterSourceData& Data, FString& Error);
	void ResolveTextureRoles(const FString& ModelFile, FCharacterSourceData& Data, TArray<FString>& Warnings);
	bool Write(const FCharacterSourceData& Data, const TMap<FName, TSoftObjectPtr<UMaterialInterface>>& Overrides,
		const FString& Directory, TArray<UMaterialInterface*>& Materials,
		TArray<UObject*>& Created, FString& Error, TMap<const UObject*, FName>* SourceNames = nullptr,
		const TSet<int32>* PreviewSlots = nullptr);
}
