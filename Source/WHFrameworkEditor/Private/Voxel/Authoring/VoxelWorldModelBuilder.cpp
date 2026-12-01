#include "Voxel/Authoring/VoxelWorldModelBuilder.h"

#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"

bool FVoxelWorldModelBuilder::Build(const UVoxelAsset& InSource, TArray<FVoxelBakedModelSection>& OutSections, FString& OutError)
{
	FVoxelAssetMeshResult Mesh;
	if (!FVoxelAssetMesh::Build(InSource.Data, Mesh, OutError, nullptr, FGuid(), true,
		InSource.GetRenderMode())) return false;

	TArray<FVoxelBakedModelSection> Sections;
	Sections.Reserve(Mesh.Sections.Num());
	for (const FVoxelAssetMeshSection& Source : Mesh.Sections)
	{
		if (Source.Indices.Num() % 3 != 0 || Source.Indices.ContainsByPredicate([&Source](int32 Index)
				{ return !Source.Positions.IsValidIndex(Index); }))
		{
			OutError = TEXT("Voxel model section is missing palette or vertex data.");
			return false;
		}
		FVoxelBakedModelSection& Target = Sections.AddDefaulted_GetRef();
		Target.PositionsCm = Source.Positions;
		Target.Indices = Source.Indices;
	}
	OutSections = MoveTemp(Sections);
	OutError.Reset();
	return true;
}
