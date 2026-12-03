#pragma once

#include "CoreMinimal.h"

class UMaterialInterface;
class UTexture;
struct FCharacterSourceData;

namespace CharacterMaterials
{
	int32 ReadTexture(UTexture* Texture, FCharacterSourceData& Data, FString& Error);
	bool Read(FName Slot, UMaterialInterface* Material, const FString& ImportDirectory, FCharacterSourceData& Data, FString& Error);
	bool Write(const FCharacterSourceData& Data, const FString& Directory, TArray<UMaterialInterface*>& Materials,
		TArray<UObject*>& Created, FString& Error, TMap<const UObject*, FName>* SourceNames = nullptr);
}
