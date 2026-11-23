#include "Voxel/Authoring/VoxelAssetGeometryTools.h"

#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"

bool FVoxelAssetGeometryTools::ValidateLOD(const FVoxelAssetLOD& InLOD, FString& OutError)
{
	if (InLOD.StaticTriangleRatios.Num() > 7 || InLOD.StaticTriangleRatios.Num() != InLOD.StaticScreenSizes.Num() ||
		InLOD.ExpectedInstances < 1 || InLOD.ExpectedInstances > 10000 || InLOD.TriangleBudget < 1 || InLOD.SectionBudget < 1)
	{
		OutError = TEXT("Invalid LOD settings: at most seven levels, matching ratio and screen size arrays, and positive instance count and budgets are required.");
		return false;
	}
	float PreviousRatio = 1.0f;
	float PreviousScreen = 1.0f;
	for (int32 Index = 0; Index < InLOD.StaticTriangleRatios.Num(); ++Index)
	{
		const float Ratio = InLOD.StaticTriangleRatios[Index];
		const float Screen = InLOD.StaticScreenSizes[Index];
		if (!FMath::IsFinite(Ratio) || !FMath::IsFinite(Screen) || Ratio <= 0.0f || Ratio >= PreviousRatio || Screen <= 0.0f || Screen >= PreviousScreen)
		{
			OutError = TEXT("LOD triangle ratios and screen sizes must be between 0 and 1 and strictly decreasing.");
			return false;
		}
		PreviousRatio = Ratio;
		PreviousScreen = Screen;
	}
	OutError.Reset();
	return true;
}

bool FVoxelAssetGeometryTools::Analyze(const FVoxelAssetData& InData, FVoxelAssetGeometryReport& OutReport, FString& OutError, bool bInBuildMesh)
{
	OutReport = FVoxelAssetGeometryReport();
	if (!FVoxelAssetEditing::Validate(InData, OutError) || !ValidateLOD(InData.LOD, OutError))
	{
		// 无效/重复格、错误权重及材质由同一源验证器拒绝，不能靠删除掩盖损坏。
		return false;
	}
	const FIntVector Directions[] = { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1) };
	for (const FVoxelAssetPart& Part : InData.Parts)
	{
		OutReport.Cells += Part.Cells.Num();
		TSet<FIntVector> Remaining;
		for (const FVoxelAssetCell& Cell : Part.Cells)
		{
			Remaining.Add(Cell.Position);
		}
		int32 LargestIndex = INDEX_NONE;
		// 按源数组顺序取种子，使最大块同大小时保持稳定选择。
		for (const FVoxelAssetCell& Seed : Part.Cells)
		{
			if (!Remaining.Remove(Seed.Position))
			{
				continue;
			}
			const int32 IslandIndex = OutReport.Islands.Num();
			FVoxelAssetIsland& Island = OutReport.Islands.AddDefaulted_GetRef();
			Island.Part = Part.Id;
			Island.Cells.Add(Seed.Position);
			for (int32 Cursor = 0; Cursor < Island.Cells.Num(); ++Cursor)
			{
				const FIntVector Position = Island.Cells[Cursor];
				for (const FIntVector& Direction : Directions)
				{
					const FIntVector Neighbor = Position + Direction;
					if (Remaining.Remove(Neighbor))
					{
						Island.Cells.Add(Neighbor);
					}
				}
			}
			if (LargestIndex == INDEX_NONE || Island.Cells.Num() > OutReport.Islands[LargestIndex].Cells.Num())
			{
				LargestIndex = IslandIndex;
			}
		}
		if (LargestIndex != INDEX_NONE)
		{
			OutReport.Islands[LargestIndex].bLargest = true;
		}
	}
	if (!bInBuildMesh)
	{
		return true;
	}
	FVoxelAssetMeshResult Mesh;
	if (!FVoxelAssetMesh::Build(InData, Mesh, OutError, nullptr, FGuid(), true))
	{
		return false;
	}
	OutReport.Vertices = Mesh.VertexCount;
	OutReport.Sections = Mesh.Sections.Num();
	for (const FVoxelAssetMeshSection& Section : Mesh.Sections)
	{
		OutReport.Triangles += Section.Indices.Num() / 3;
	}
	const int64 SceneTriangles = OutReport.Triangles * InData.LOD.ExpectedInstances;
	const int64 SceneSections = int64(OutReport.Sections) * InData.LOD.ExpectedInstances;
	OutReport.Summary = FString::Printf(TEXT("Cells: %lld; connected components: %d; LOD0 triangles: %lld; vertices: %lld; material sections: %d.\nEstimated for %d instances: %lld triangles / %lld sections; %s budget.\nThis is a static estimate; moving parts, skeletal meshes and shadow passes add cost."),
		OutReport.Cells, OutReport.Islands.Num(), OutReport.Triangles, OutReport.Vertices, OutReport.Sections,
		InData.LOD.ExpectedInstances, SceneTriangles, SceneSections,
		SceneTriangles <= InData.LOD.TriangleBudget && SceneSections <= InData.LOD.SectionBudget ? TEXT("within") : TEXT("over"));
	return true;
}

bool FVoxelAssetGeometryTools::StageIslandRemoval(const FVoxelAssetData& InData, const FGuid& InPart, int32 InMaximumCells, FVoxelAssetData& OutCandidate, int32& OutRemoved, FString& OutError)
{
	OutRemoved = 0;
	if (!InPart.IsValid() || InMaximumCells < 1 || InMaximumCells > FVoxelAssetLimits().MaxCells)
	{
		OutError = TEXT("Select a part and enter a valid maximum island size.");
		return false;
	}
	const FVoxelAssetPart* Part = InData.Parts.FindByPredicate([&InPart](const FVoxelAssetPart& InEntry) { return InEntry.Id == InPart; });
	if (!Part || Part->bLocked)
	{
		OutError = TEXT("The part is missing or locked.");
		return false;
	}
	FVoxelAssetGeometryReport Analysis;
	if (!Analyze(InData, Analysis, OutError, false))
	{
		return false;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::EraseCells;
	Edit.Target = InPart;
	for (const FVoxelAssetIsland& Island : Analysis.Islands)
	{
		if (Island.Part == InPart && !Island.bLargest && Island.Cells.Num() <= InMaximumCells)
		{
			Edit.Selection.Append(Island.Cells);
		}
	}
	if (Edit.Selection.IsEmpty())
	{
		OutError = TEXT("No islands match the limit. The largest connected component is always retained.");
		return false;
	}
	OutRemoved = Edit.Selection.Num();
	const TArray<FVoxelAssetEdit> Edits = { Edit };
	return FVoxelAssetEditing::Stage(InData, Edits, OutCandidate, OutError);
}
