#pragma once

#include "CoreMinimal.h"

class UStaticMesh;
struct FAssetMeshLODLevel;
struct FMeshBuildSettings;
struct FMeshDescription;

namespace AssetStaticMeshBuild
{
	bool SetSource(UStaticMesh& Mesh, FMeshDescription&& Description, TConstArrayView<FAssetMeshLODLevel> Levels,
		const FMeshBuildSettings& Settings, FString& Error);
	bool Build(UStaticMesh& Mesh, FString& Error);
}
