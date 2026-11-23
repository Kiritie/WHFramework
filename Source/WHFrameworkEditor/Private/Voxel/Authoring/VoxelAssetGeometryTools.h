#pragma once

#include "CoreMinimal.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

struct FVoxelAssetIsland
{
	FGuid Part;
	TArray<FIntVector> Cells;
	bool bLargest = false;
};

struct FVoxelAssetGeometryReport
{
	TArray<FVoxelAssetIsland> Islands;
	int64 Cells = 0;
	int64 Triangles = 0;
	int64 Vertices = 0;
	int32 Sections = 0;
	FString Summary;
};

class FVoxelAssetGeometryTools
{
public:
	static bool ValidateLOD(const FVoxelAssetLOD& InLOD, FString& OutError);
	static bool Analyze(const FVoxelAssetData& InData, FVoxelAssetGeometryReport& OutReport, FString& OutError, bool bInBuildMesh = true);
	// 仅处理指定部件，始终保留最大连通块；候选不直接修改源资产。
	static bool StageIslandRemoval(const FVoxelAssetData& InData, const FGuid& InPart, int32 InMaximumCells, FVoxelAssetData& OutCandidate, int32& OutRemoved, FString& OutError);
};
