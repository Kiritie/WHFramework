#pragma once

#include "Common/Asset/AssetBuild.h"
#include "UObject/Object.h"
#include "ObjectGeometryTools.generated.h"

class SWidget;
class UObjectAsset;

UCLASS(Transient)
class UObjectGeometryOptions final : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "LOD")
	FAssetMeshLODSettings LOD;
};

TSharedRef<SWidget> MakeObjectGeometryTools(UObjectAsset& Source,
	TDelegate<void(const FAssetMeshLODSettings&)> ApplyLOD);
