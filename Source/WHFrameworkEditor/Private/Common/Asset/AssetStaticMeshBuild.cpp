#include "Common/Asset/AssetStaticMeshBuild.h"

#include "Common/Asset/AssetBuild.h"
#include "AssetCompilingManager.h"
#include "Common/Asset/AssetAuthoringMeshLOD.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSourceData.h"
#include "MeshDescription.h"
#include "StaticMeshResources.h"

bool AssetStaticMeshBuild::SetSource(UStaticMesh& Mesh, FMeshDescription&& Description, TConstArrayView<FAssetMeshLODLevel> Levels,
	const FMeshBuildSettings& Settings, FString& Error)
{
	if (!AssetAuthoringMeshLOD::Validate(Levels, Error))
	{
		return false;
	}
	Mesh.SetNumSourceModels(1 + Levels.Num());
	FStaticMeshSourceModel& Base = Mesh.GetSourceModel(0);
	Base.BuildSettings = Settings;
	Base.ScreenSize.Default = 1.0f;
	Mesh.CreateMeshDescription(0, MoveTemp(Description));
	Mesh.CommitMeshDescription(0);
	Mesh.bAutoComputeLODScreenSize = false;
	for (int32 Index = 0; Index < Levels.Num(); ++Index)
	{
		const FAssetMeshLODLevel& Level = Levels[Index];
		FStaticMeshSourceModel& Source = Mesh.GetSourceModel(Index + 1);
		Source.BuildSettings = Settings;
		Source.ReductionSettings.BaseLODModel = 0;
		Source.ReductionSettings.PercentTriangles = Level.TriangleRatio;
		Source.ScreenSize.Default = Level.ScreenSize;
	}
	return true;
}

bool AssetStaticMeshBuild::Build(UStaticMesh& Mesh, FString& Error)
{
	TArray<FText> BuildErrors;
	Mesh.Build(true, &BuildErrors);
	if (!BuildErrors.IsEmpty())
	{
		Error = BuildErrors[0].ToString();
		return false;
	}
	const TArray<UObject*> MeshObjects{&Mesh};
	FAssetCompilingManager::Get().FinishCompilationForObjects(MeshObjects);
	const FStaticMeshRenderData* RenderData = Mesh.GetRenderData();
	if (!RenderData || RenderData->LODResources.Num() != Mesh.GetNumSourceModels())
	{
		Error = TEXT("Static LOD build did not produce every requested level. Check the configured mesh reduction provider.");
		return false;
	}
	for (const FStaticMeshLODResources& LOD : RenderData->LODResources)
	{
		if (LOD.GetNumTriangles() == 0)
		{
			Error = TEXT("Static LOD build produced empty geometry.");
			return false;
		}
	}
	return true;
}
