#include "Asset/Authoring/AssetAuthoringMeshLOD.h"

#include "Asset/Creator/AssetBuild.h"
#include "AssetCompilingManager.h"
#include "Engine/SkeletalMesh.h"
#include "IMeshReductionInterfaces.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "LODUtilities.h"
#include "Misc/CoreMisc.h"
#include "Modules/ModuleManager.h"
#include "Rendering/SkeletalMeshModel.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "SkeletalMeshTypes.h"

bool AssetAuthoringMeshLOD::Validate(TConstArrayView<FAssetMeshLODLevel> Levels, FString& Error)
{
	if (Levels.Num() > 7)
	{
		Error = TEXT("Specify no more than seven LOD levels after LOD 0.");
		return false;
	}
	float PreviousRatio = 1.0f;
	float PreviousScreen = 1.0f;
	for (int32 Index = 0; Index < Levels.Num(); ++Index)
	{
		const float Ratio = Levels[Index].TriangleRatio;
		const float Screen = Levels[Index].ScreenSize;
		if (!FMath::IsFinite(Ratio) || !FMath::IsFinite(Screen) || Ratio <= 0.0f || Ratio >= PreviousRatio ||
			Screen <= 0.0f || Screen >= PreviousScreen)
		{
			Error = FString::Printf(TEXT("LOD %d: Triangle Ratio and Screen Size must be greater than 0 and lower than the previous level."), Index + 1);
			return false;
		}
		PreviousRatio = Ratio;
		PreviousScreen = Screen;
	}
	Error.Reset();
	return true;
}

bool AssetAuthoringMeshLOD::Apply(USkeletalMesh& Mesh, const FAssetMeshLODSettings& Settings, FString& Error)
{
	if (!Validate(Settings.Levels, Error))
	{
		return false;
	}
	if (Settings.Levels.IsEmpty())
	{
		return true;
	}
	const ITargetPlatform* Platform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	IMeshReductionModule* ReductionModule = FModuleManager::LoadModulePtr<IMeshReductionModule>(TEXT("MeshReductionInterface"));
	const IMeshReduction* Reducer = ReductionModule ? ReductionModule->GetSkeletalMeshReductionInterface() : nullptr;
	if (!Platform || !Reducer || !Reducer->IsSupported())
	{
		Error = TEXT("Skeletal LOD generation requires an enabled Unreal skeletal mesh reduction provider.");
		return false;
	}
	const TArray<UObject*> MeshObjects{&Mesh};
	FAssetCompilingManager::Get().FinishCompilationForObjects(MeshObjects);
	const FSkeletalMeshModel* Model = Mesh.GetImportedModel();
	if (!Model || Model->LODModels.IsEmpty() || Mesh.GetLODNum() != Model->LODModels.Num())
	{
		Error = TEXT("Could not prepare the base skeletal mesh for LOD generation.");
		return false;
	}
	const int32 LODCount = Settings.Levels.Num() + 1;
	{
		FScopedSkeletalMeshPostEditChange PostEdit(&Mesh);
		Mesh.InvalidateDeriveDataCacheGUID();
		FSkeletalMeshUpdateContext Context;
		Context.SkeletalMesh = &Mesh;
		for (int32 Index = Mesh.GetLODNum() - 1; Index >= LODCount; --Index)
		{
			FLODUtilities::RemoveLOD(Context, Index);
		}
		Mesh.GetLODInfo(0)->ScreenSize = FPerPlatformFloat(1.0f);
		for (int32 Index = 1; Index < LODCount; ++Index)
		{
			FSkeletalMeshLODInfo* LOD = Mesh.GetLODInfo(Index);
			if (!LOD)
			{
				LOD = &Mesh.AddLODInfo();
			}
			const FAssetMeshLODLevel& Level = Settings.Levels[Index - 1];
			LOD->ScreenSize = FPerPlatformFloat(Level.ScreenSize);
			LOD->ReductionSettings.BaseLOD = 0;
			LOD->ReductionSettings.TerminationCriterion = SMTC_NumOfTriangles;
			LOD->ReductionSettings.ReductionMethod = SMOT_NumOfTriangles;
			LOD->ReductionSettings.NumOfTrianglesPercentage = Level.TriangleRatio;
			LOD->ReductionSettings.bRemapMorphTargets = true;
			FLODUtilities::SimplifySkeletalMeshLOD(Context, Index, Platform, true);
			if (!Mesh.GetImportedModel()->LODModels.IsValidIndex(Index) || !Mesh.GetLODInfo(Index)->bHasBeenSimplified)
			{
				Error = FString::Printf(TEXT("Unreal could not simplify skeletal LOD %d."), Index);
				return false;
			}
		}
	}
	FAssetCompilingManager::Get().FinishCompilationForObjects(MeshObjects);
	const FSkeletalMeshRenderData* RenderData = Mesh.GetResourceForRendering();
	if (!RenderData || RenderData->LODRenderData.Num() != LODCount)
	{
		Error = TEXT("The built skeletal mesh does not contain the requested LOD levels.");
		return false;
	}
	for (int32 Index = 0; Index < LODCount; ++Index)
	{
		if (RenderData->LODRenderData[Index].GetTotalFaces() == 0)
		{
			Error = FString::Printf(TEXT("The built skeletal LOD %d has no triangles."), Index);
			return false;
		}
	}
	return true;
}
