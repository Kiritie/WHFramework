#pragma once
#include "CoreMinimal.h"
class UPackage;
class WHFRAMEWORKEDITOR_API FVoxelEditorAssetIO
{
public:
    static UObject* LoadOrCreate(UClass* Class,const FString& PackageName,FString& Error);
    static bool Save(UObject* Asset,FString& Error);
    static bool SaveTextAtomically(const FString& Text, const FString& Filename, FString& Error);
    static bool SaveBytesAtomically(TArrayView64<const uint8> Bytes, const FString& Filename, FString& Error);
};
