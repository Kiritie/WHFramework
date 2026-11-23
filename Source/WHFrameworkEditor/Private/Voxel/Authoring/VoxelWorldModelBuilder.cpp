#include "Voxel/Authoring/VoxelWorldModelBuilder.h"

#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"

bool FVoxelWorldModelBuilder::Build(const UVoxelAsset& InSource, TArray<FVoxelBakedModelSection>& OutSections, FString& OutError)
{
	FVoxelAssetMeshResult Mesh;
	if (!FVoxelAssetMesh::Build(InSource.Data, Mesh, OutError, nullptr, FGuid(), true,
		InSource.RenderMode, InSource.PixelRenderParts)) return false;

	TArray<FVoxelBakedModelSection> Sections;
	Sections.Reserve(Mesh.Sections.Num());
	for (const FVoxelAssetMeshSection& Source : Mesh.Sections)
	{
		const FVoxelAssetPalette* Palette = InSource.Data.Palette.FindByPredicate(
			[&Source](const FVoxelAssetPalette& Entry) { return Entry.Id == Source.Palette; });
		if (!Palette || Source.Positions.Num() != Source.Normals.Num() || Source.Positions.Num() != Source.UVs.Num() ||
			Source.Positions.Num() != Source.Colors.Num() ||
			Source.Indices.Num() % 3 != 0 || Source.Indices.ContainsByPredicate([&Source](int32 Index)
				{ return !Source.Positions.IsValidIndex(Index); }))
		{
			OutError = TEXT("Voxel model section is missing palette or vertex data.");
			return false;
		}
		FVoxelBakedModelSection& Target = Sections.AddDefaulted_GetRef();
		Target.PositionsCm = Source.Positions;
		Target.Normals = Source.Normals;
		Target.UVs = Source.UVs;
		Target.VertexColors = Source.Colors;
		Target.Indices = Source.Indices;
		Target.Color = Palette->Color;
		Target.Surface = static_cast<uint8>(Palette->Surface);
		Target.Roughness = Palette->Roughness;
		Target.Metallic = Palette->Metallic;
		Target.Emissive = Palette->Emissive;
		Target.Material = Palette->Material;
	}
	OutSections = MoveTemp(Sections);
	OutError.Reset();
	return true;
}
