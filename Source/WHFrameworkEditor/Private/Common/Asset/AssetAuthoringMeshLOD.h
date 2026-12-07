#pragma once

#include "CoreMinimal.h"

class USkeletalMesh;
struct FAssetMeshLODSettings;
struct FAssetMeshLODLevel;

namespace AssetAuthoringMeshLOD
{
	bool Validate(TConstArrayView<FAssetMeshLODLevel> Levels, FString& Error);
	bool Apply(USkeletalMesh& Mesh, const FAssetMeshLODSettings& Settings, FString& Error);
}
