#include "Voxel/Authoring/VoxelAssetCuboids.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetCuboidRoundTripTest, "WHFramework.VoxelAsset.Cuboids.LegacyRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetCuboidRoundTripTest::RunTest(const FString& InParameters)
{
	FVoxelAssetPart Part;
	Part.CellSizeCm = 1.25;
	const FGuid Wood = FGuid::NewGuid();
	const FGuid Iron = FGuid::NewGuid();
	const FGuid Bone = FGuid::NewGuid();
	for (int32 Z = -1; Z < 2; ++Z)
		for (int32 Y = 0; Y < 2; ++Y)
			for (int32 X = -2; X < 2; ++X)
			{
				FVoxelAssetCell& Cell = Part.Cells.AddDefaulted_GetRef();
				Cell.Position = FIntVector(X, Y, Z);
				Cell.Palette = Wood;
			}
	Part.Cells[0].Palette = Iron;
	FVoxelAssetWeight Weight;
	Weight.Bone = Bone;
	Weight.Weight = 1.0f;
	Part.Cells[1].Weights.Add(Weight);
	TArray<FVoxelAssetCuboid> Cuboids;
	FString Error;
	if (!TestTrue(TEXT("Pack legacy cells"), FVoxelAssetCuboids::PackLegacy(Part, Cuboids, Error))) { AddError(Error); return false; }
	FVoxelAssetPart NegativeBoundary;
	NegativeBoundary.CellSizeCm = 2.6;
	for (int32 Y = -14; Y < 5; ++Y)
	{
		FVoxelAssetCell& Cell = NegativeBoundary.Cells.AddDefaulted_GetRef();
		Cell.Position = FIntVector(-6, Y, 5);
		Cell.Palette = Y < -1 ? Wood : Iron;
	}
	TArray<FVoxelAssetCuboid> BoundaryCuboids;
	if (!TestTrue(TEXT("Pack negative fractional boundaries"), FVoxelAssetCuboids::PackLegacy(NegativeBoundary, BoundaryCuboids, Error))) { AddError(Error); return false; }
	if (TestEqual(TEXT("Different palettes form two cuboids"), BoundaryCuboids.Num(), 2))
	{
		const FVoxelAssetCuboid& A = BoundaryCuboids[0];
		const FVoxelAssetCuboid& B = BoundaryCuboids[1];
		TestFalse(TEXT("Adjacent negative fractional boundaries do not overlap"), FVoxelAssetCuboids::Overlaps(A.MinimumCm.Y, A.MinimumCm.Y + A.SizeCm.Y, B.MinimumCm.Y, B.MinimumCm.Y + B.SizeCm.Y));
		TestTrue(TEXT("Adjacent faces share a boundary"), FVoxelAssetCuboids::SameBoundary(A.MinimumCm.Y + A.SizeCm.Y, B.MinimumCm.Y));
	}
	TestTrue(TEXT("A solid volume is represented by fewer voxels"), Cuboids.Num() < Part.Cells.Num());
	TArray<FVoxelAssetCell> Expanded;
	if (!TestTrue(TEXT("Expand packed voxels"), FVoxelAssetCuboids::ExpandToLegacy(Cuboids, Part.CellSizeCm, 100, Expanded, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("Round trip preserves the occupied cell count"), Expanded.Num(), Part.Cells.Num());
	for (const FVoxelAssetCell& Original : Part.Cells)
	{
		const FVoxelAssetCell* Cell = Expanded.FindByPredicate([&Original](const FVoxelAssetCell& Candidate) { return Candidate.Position == Original.Position; });
		if (TestNotNull(TEXT("Original coordinate remains occupied"), Cell))
		{
			TestEqual(TEXT("Palette is preserved"), Cell->Palette, Original.Palette);
			TestTrue(TEXT("Weights are preserved"), FVoxelAssetCell::StaticStruct()->CompareScriptStruct(Cell, &Original, 0));
		}
	}
	FVoxelAssetCuboid Overlap = Cuboids[0];
	Cuboids.Add(Overlap);
	TestFalse(TEXT("Overlapping cuboids are rejected"), FVoxelAssetCuboids::ExpandToLegacy(Cuboids, Part.CellSizeCm, 100, Expanded, Error));
	Cuboids = {Overlap};
	Cuboids[0].SizeCm.X += 0.1;
	TestFalse(TEXT("Nonaligned dimensions cannot silently lose geometry"), FVoxelAssetCuboids::ExpandToLegacy(Cuboids, Part.CellSizeCm, 100, Expanded, Error));
	FVoxelAssetCuboid Solid;
	Solid.MinimumCm = FVector(-2.0, 0.0, 0.0);
	Solid.SizeCm = FVector(4.0, 6.0, 8.0);
	Solid.Palette = Wood;
	Solid.Weights.Add(Weight);
	TArray<FVoxelAssetCuboid> Slices;
	if (!TestTrue(TEXT("Cut a cuboid without expanding it"), FVoxelAssetCuboids::Subtract(Solid,
		FBox(FVector(-1.0, 2.0, 3.0), FVector(1.0, 4.0, 5.0)), Slices, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("An interior cut produces six surrounding cuboids"), Slices.Num(), 6);
	double RemainingVolume = 0.0;
	for (const FVoxelAssetCuboid& Slice : Slices)
	{
		RemainingVolume += Slice.SizeCm.X * Slice.SizeCm.Y * Slice.SizeCm.Z;
		TestEqual(TEXT("Cut retains the palette"), Slice.Palette, Wood);
		TestEqual(TEXT("Cut retains the bone influence"), Slice.Weights.Num(), 1);
	}
	TestTrue(TEXT("Cut preserves exactly the unremoved volume"), FMath::IsNearlyEqual(RemainingVolume, 184.0));
	const FBox Cut(FVector(-1.0, 2.0, 3.0), FVector(1.0, 4.0, 5.0));
	TArray<FVoxelAssetCuboid> Edited;
	if (!TestTrue(TEXT("Repaint an interior region"), FVoxelAssetCuboids::EditRegion({Solid}, Cut, &Iron, 7, Edited, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("Repaint retains the surrounding volume and painted center"), Edited.Num(), 7);
	TestEqual(TEXT("Center receives the requested palette"), Edited.Last().Palette, Iron);
	TestEqual(TEXT("Center retains its bone influence"), Edited.Last().Weights[0].Bone, Bone);
	const TArray<FVoxelAssetCuboid> BeforeLimitFailure = Edited;
	TestFalse(TEXT("Edit refuses to exceed the voxel limit"), FVoxelAssetCuboids::EditRegion({Solid}, Cut, &Iron, 6, Edited, Error));
	TestEqual(TEXT("Failed edits leave the output unchanged"), Edited.Num(), BeforeLimitFailure.Num());
	if (!TestTrue(TEXT("Erase an interior region"), FVoxelAssetCuboids::EditRegion({Solid}, Cut, nullptr, 6, Edited, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("Erase removes the center"), Edited.Num(), 6);
	FVoxelAssetCuboid Left = Solid;
	Left.SizeCm.X = 2.0;
	FVoxelAssetCuboid Right = Left;
	Right.MinimumCm.X += 2.0;
	Edited = {Right, Left};
	FVoxelAssetCuboids::MergeAdjacent(Edited);
	TestEqual(TEXT("Adjacent matching voxels merge"), Edited.Num(), 1);
	TestTrue(TEXT("Merge preserves bounds"), Edited[0].MinimumCm == Solid.MinimumCm && Edited[0].SizeCm == Solid.SizeCm);
	Right.Palette = Iron;
	Edited = {Right, Left};
	FVoxelAssetCuboids::MergeAdjacent(Edited);
	TestEqual(TEXT("Different palettes remain separate"), Edited.Num(), 2);
	FVoxelAssetPalette Palette;
	Palette.Id = Wood;
	FVoxelAssetCuboid Large;
	Large.MinimumCm = FVector::ZeroVector;
	Large.SizeCm = FVector(2.0, 2.0, 2.0);
	Large.Palette = Wood;
	FVoxelAssetCuboid Small = Large;
	Small.MinimumCm = FVector(2.0, 0.0, 0.0);
	Small.SizeCm = FVector::OneVector;
	FVoxelAssetMeshResult Mesh;
	if (!TestTrue(TEXT("Build partly adjacent cuboids"), FVoxelAssetMesh::BuildCuboids({Large, Small}, {Palette}, FTransform::Identity, Mesh, Error))) { AddError(Error); return false; }
	double Area = 0.0;
	for (const FVoxelAssetMeshSection& Section : Mesh.Sections)
		for (int32 Index = 0; Index < Section.Indices.Num(); Index += 3)
		{
			const FVector A = Section.Positions[Section.Indices[Index]];
			const FVector B = Section.Positions[Section.Indices[Index + 1]];
			const FVector C = Section.Positions[Section.Indices[Index + 2]];
			Area += FVector::CrossProduct(B - A, C - A).Size() * 0.5;
			TestTrue(TEXT("Triangle winding matches the existing voxel convention"),
				FVector::DotProduct(FVector::CrossProduct(B - A, C - A), Section.Normals[Section.Indices[Index]]) < 0.0);
		}
	TestTrue(TEXT("Only the shared portion of the adjacent faces is removed"), FMath::IsNearlyEqual(Area, 28.0));
	FVoxelAssetCuboid FractionalA = Large;
	FractionalA.MinimumCm = FVector(0.0, -48.9795918367347, 0.0);
	FVoxelAssetCuboid FractionalB = FractionalA;
	FractionalB.MinimumCm.X = 2.0;
	FractionalB.MinimumCm.Y += 7.105427357601002e-15;
	FVoxelAssetMeshResult FractionalMesh;
	if (!TestTrue(TEXT("Build nearly coincident fractional faces"), FVoxelAssetMesh::BuildCuboids({FractionalA, FractionalB}, {Palette}, FTransform::Identity, FractionalMesh, Error))) { AddError(Error); return false; }
	for (const FVoxelAssetMeshSection& Section : FractionalMesh.Sections)
		for (int32 Index = 0; Index < Section.Indices.Num(); Index += 3)
		{
			const FVector A = Section.Positions[Section.Indices[Index]];
			const FVector B = Section.Positions[Section.Indices[Index + 1]];
			const FVector C = Section.Positions[Section.Indices[Index + 2]];
			TestTrue(TEXT("Fractional face clipping creates no zero-area triangles"), FVector::CrossProduct(B - A, C - A).SizeSquared() > 1.e-12);
		}
	const FGuid OtherBone = FGuid::NewGuid();
	FVoxelAssetWeight OtherWeight;
	OtherWeight.Bone = OtherBone;
	OtherWeight.Weight = 1.0f;
	Large.Weights = {Weight};
	Small.Weights = {OtherWeight};
	FVoxelAssetMeshResult SmoothMesh;
	if (!TestTrue(TEXT("Build smooth weighted cuboids"), FVoxelAssetMesh::BuildCuboids({Large, Small}, {Palette}, FTransform::Identity, SmoothMesh, Error, nullptr, true))) { AddError(Error); return false; }
	bool bFoundSharedInfluence = false;
	for (const FVoxelAssetMeshSection& Section : SmoothMesh.Sections)
		for (const TArray<FVoxelAssetWeight>& Influences : Section.Weights)
			bFoundSharedInfluence |= Influences.Num() == 2;
	TestTrue(TEXT("Touching voxel corners blend both bone influences"), bFoundSharedInfluence);
	bool bFoundJunction = false;
	for (const FVoxelAssetMeshSection& Section : SmoothMesh.Sections)
		for (int32 Index = 0; Index < Section.Positions.Num(); ++Index)
			if (Section.Positions[Index].Equals(FVector(2.0, 1.0, 0.0)) &&
				Section.Normals[Index].Equals(FVector(0.0, 0.0, -1.0)) && Section.Weights[Index].Num() == 2)
				bFoundJunction = true;
	TestTrue(TEXT("The large coplanar face has a blended vertex at the small voxel junction"), bFoundJunction);
	Small.MinimumCm = FVector(2.0, 2.0, 2.0);
	FVoxelAssetMeshResult CornerMesh;
	if (!TestTrue(TEXT("Build corner-touching weighted cuboids"), FVoxelAssetMesh::BuildCuboids({Large, Small}, {Palette}, FTransform::Identity, CornerMesh, Error, nullptr, true))) { AddError(Error); return false; }
	for (const FVoxelAssetMeshSection& Section : CornerMesh.Sections)
		for (int32 Index = 0; Index < Section.Positions.Num(); ++Index)
			if (Section.Positions[Index].Equals(FVector(2.0, 2.0, 2.0)))
				TestEqual(TEXT("Corner-only contact does not blend unrelated bones"), Section.Weights[Index].Num(), 1);
	FVoxelAssetData Source;
	Source.Id = FGuid::NewGuid();
	Source.Name = TEXT("CuboidFixture");
	Palette.Name = TEXT("Wood");
	Source.Palette.Add(Palette);
	FVoxelAssetPart& SourcePart = Source.Parts.AddDefaulted_GetRef();
	SourcePart.Id = FGuid::NewGuid();
	SourcePart.Name = TEXT("Body");
	const FGuid PartId = SourcePart.Id;
	for (int32 X = 0; X < 4; ++X)
	{
		FVoxelAssetCell& Cell = SourcePart.Cells.AddDefaulted_GetRef();
		Cell.Position = FIntVector(X, 0, 0);
		Cell.Palette = Wood;
	}
	FVoxelAssetEdit Pack;
	Pack.Type = EVoxelAssetEdit::PackPartCuboids;
	Pack.Target = PartId;
	FVoxelAssetData Candidate;
	if (!TestTrue(TEXT("Stage a legacy part conversion"), FVoxelAssetEditing::Stage(Source, {Pack}, Candidate, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("Contiguous legacy cells become one voxel"), Candidate.Parts[0].Cuboids.Num(), 1);
	TestTrue(TEXT("Legacy cells are removed only from the staged result"), Candidate.Parts[0].Cells.IsEmpty() && Source.Parts[0].Cells.Num() == 4);
	FVoxelAssetEdit Unpack;
	Unpack.Type = EVoxelAssetEdit::UnpackPartCuboids;
	Unpack.Target = PartId;
	FVoxelAssetData FixedGrid;
	if (!TestTrue(TEXT("Switch aligned variable voxels back to fixed grid"), FVoxelAssetEditing::Stage(Candidate, {Unpack}, FixedGrid, Error)))
	{
		AddError(Error);
		return false;
	}
	TestFalse(TEXT("The switched part uses fixed grid"), FixedGrid.Parts[0].bVariableSizeVoxels);
	TestEqual(TEXT("Switching restores the original number of cells"), FixedGrid.Parts[0].Cells.Num(), SourcePart.Cells.Num());
	FVoxelAssetData OffGrid = Candidate;
	OffGrid.Parts[0].Cuboids[0].SizeCm.X += 0.25 * SourcePart.CellSizeCm;
	TestFalse(TEXT("Switching rejects dimensions that cannot be represented exactly"), FVoxelAssetEditing::Stage(OffGrid, {Unpack}, FixedGrid, Error));
	FVoxelAssetMeshResult PackedPixel;
	if (!TestTrue(TEXT("Build packed pixel mesh"), FVoxelAssetMesh::Build(Candidate, PackedPixel, Error))) { AddError(Error); return false; }
	TestFalse(TEXT("Low Poly does not reconstruct a packed pixel model"), FVoxelAssetMesh::Build(Candidate, PackedPixel, Error, nullptr, {}, false, EVoxelAssetRenderMode::LowPoly));
	FVoxelAssetEdit Carve;
	Carve.Type = EVoxelAssetEdit::EraseCuboidRegion;
	Carve.Target = PartId;
	Carve.Cuboid.MinimumCm = FVector(1.0, 0.0, 0.0);
	Carve.Cuboid.SizeCm = FVector::OneVector;
	FVoxelAssetData Carved;
	if (!TestTrue(TEXT("Stage carving a variable-size voxel"), FVoxelAssetEditing::Stage(Candidate, {Carve}, Carved, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("Carving splits the staged voxel"), Carved.Parts[0].Cuboids.Num(), 2);
	Carve.Cuboid.MinimumCm = FVector::ZeroVector;
	Carve.Cuboid.SizeCm = FVector(4.0, 1.0, 1.0);
	FVoxelAssetData Empty;
	if (!TestTrue(TEXT("Erase all variable-size voxels"), FVoxelAssetEditing::Stage(Candidate, {Carve}, Empty, Error))) { AddError(Error); return false; }
	TestTrue(TEXT("Empty part retains variable-size representation"), Empty.Parts[0].bVariableSizeVoxels && Empty.Parts[0].Cuboids.IsEmpty());
	FVoxelAssetEdit LegacyAdd;
	LegacyAdd.Type = EVoxelAssetEdit::SetCells;
	LegacyAdd.Target = PartId;
	LegacyAdd.Cells.Add(Source.Parts[0].Cells[0]);
	FVoxelAssetData Rejected;
	TestFalse(TEXT("Empty variable-size part rejects legacy grid writes"), FVoxelAssetEditing::Stage(Empty, {LegacyAdd}, Rejected, Error));
	FVoxelAssetEdit Add;
	Add.Type = EVoxelAssetEdit::AddCuboid;
	Add.Target = PartId;
	Add.Cuboid = Candidate.Parts[0].Cuboids[0];
	FVoxelAssetData Restored;
	TestTrue(TEXT("Empty variable-size part accepts a new cuboid"), FVoxelAssetEditing::Stage(Empty, {Add}, Restored, Error));
	FVoxelAssetData DecimalSource = Source;
	FVoxelAssetPalette SecondPalette = Palette;
	SecondPalette.Id = Iron;
	SecondPalette.Name = TEXT("Iron");
	DecimalSource.Palette.Add(SecondPalette);
	FVoxelAssetPart& DecimalPart = DecimalSource.Parts[0];
	DecimalPart.CellSizeCm = 2.6;
	DecimalPart.Cells.SetNum(2);
	DecimalPart.Cells[0].Position = FIntVector(0, 0, 6);
	DecimalPart.Cells[1].Position = FIntVector(0, 0, 7);
	DecimalPart.Cells[1].Palette = Iron;
	FVoxelAssetData DecimalPacked;
	if (!TestTrue(TEXT("Pack touching cells on a fractional grid"), FVoxelAssetEditing::Stage(DecimalSource, {Pack}, DecimalPacked, Error))) { AddError(Error); return false; }
	FVoxelAssetMeshResult DecimalMesh;
	if (!TestTrue(TEXT("Build touching fractional voxels"), FVoxelAssetMesh::BuildCuboids(DecimalPacked.Parts[0].Cuboids, DecimalPacked.Palette, FTransform::Identity, DecimalMesh, Error))) { AddError(Error); return false; }
	double DecimalArea = 0.0;
	for (const FVoxelAssetMeshSection& Section : DecimalMesh.Sections)
		for (int32 Index = 0; Index < Section.Indices.Num(); Index += 3)
		{
			const FVector A = Section.Positions[Section.Indices[Index]], B = Section.Positions[Section.Indices[Index + 1]], C = Section.Positions[Section.Indices[Index + 2]];
			DecimalArea += FVector::CrossProduct(B - A, C - A).Size() * 0.5;
		}
	TestTrue(TEXT("Fractional shared faces are removed"), FMath::IsNearlyEqual(DecimalArea, 10.0 * 2.6 * 2.6, 1.e-6));
	DecimalPacked.Parts[0].Cuboids[1].MinimumCm.Z -= 0.01;
	TestFalse(TEXT("Meaningful overlap is rejected"), FVoxelAssetEditing::Validate(DecimalPacked, Error));
	return true;
}
#endif
