#pragma once

#include "Asset/Creator/AssetBuild.h"
#include "UObject/Object.h"
#include "CharacterGeometryTools.generated.h"

class SWidget;
class UCharacterAsset;

UCLASS(Transient)
class UCharacterGeometryOptions final : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "LOD")
	FAssetMeshLODSettings LOD;
};

TSharedRef<SWidget> MakeCharacterGeometryTools(UCharacterAsset& Source,
	TDelegate<void(const FAssetMeshLODSettings&)> ApplyLOD);
