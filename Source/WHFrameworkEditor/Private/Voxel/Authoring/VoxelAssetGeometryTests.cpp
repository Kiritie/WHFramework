#include "Voxel/Authoring/VoxelAssetGeometryTools.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetLoft.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPartPivotTest, "WHFramework.VoxelAsset.Geometry.PartPivot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetPartPivotTest::RunTest(const FString& InParameters)
{
	FVoxelAssetData Source;
	Source.Id = FGuid::NewGuid();
	Source.Name = TEXT("PivotFixture");
	FVoxelAssetPalette& Palette = Source.Palette.AddDefaulted_GetRef();
	Palette.Id = FGuid::NewGuid();
	Palette.Name = TEXT("Surface");
	FVoxelAssetPart& Part = Source.Parts.AddDefaulted_GetRef();
	Part.Id = FGuid::NewGuid();
	Part.Name = TEXT("Door");
	Part.LocalTransform = FTransform(FRotator(0, 90, 0), FVector(30, 40, 0));
	FVoxelAssetCell& Cell = Part.Cells.AddDefaulted_GetRef();
	Cell.Position = FIntVector(2, 3, 0);
	Cell.Palette = Palette.Id;
	TestTrue(TEXT("Default pivot is the asset origin"), Part.PivotCm.IsZero());
	FString Error;
	FVoxelAssetMeshResult Whole;
	if (!FVoxelAssetMesh::Build(Source, Whole, Error, nullptr, {}, true)) { AddError(Error); return false; }
	TMap<FGuid, FTransform> Transforms;
	if (!FVoxelAssetMesh::PartTransforms(Source, Transforms, Error)) { AddError(Error); return false; }
	for (const FVector Pivot : { FVector::ZeroVector, FVector(25, 50, 0) })
	{
		Part.PivotCm = Pivot;
		FVoxelAssetMeshResult Isolated;
		if (!FVoxelAssetMesh::Build(Source, Isolated, Error, nullptr, Part.Id)) { AddError(Error); return false; }
		if (!TestEqual(TEXT("Part and whole have one section"), Isolated.Sections.Num(), Whole.Sections.Num())) return false;
		const auto& Expected = Whole.Sections[0].Positions;
		const auto& Actual = Isolated.Sections[0].Positions;
		if (!TestEqual(TEXT("Part vertex count is preserved"), Actual.Num(), Expected.Num())) return false;
		const FTransform Placement = FVoxelAssetMesh::PartPivotTransform(Part, Transforms.FindChecked(Part.Id));
		for (int32 Index = 0; Index < Actual.Num(); ++Index)
		{
			if (!TestTrue(TEXT("Pivot placement preserves model geometry"), Placement.TransformPosition(Actual[Index]).Equals(Expected[Index], 0.001))) return false;
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetGeometryIslandTest, "WHFramework.VoxelAsset.Geometry.IslandCandidate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetGeometryIslandTest::RunTest(const FString& InParameters)
{
	FVoxelAssetData Source;
	Source.Id = FGuid::NewGuid();
	Source.Name = TEXT("GeometryFixture");
	FVoxelAssetPalette Palette;
	Palette.Id = FGuid::NewGuid();
	Palette.Name = TEXT("Solid");
	Source.Palette.Add(Palette);
	FVoxelAssetPart Part;
	Part.Id = FGuid::NewGuid();
	Part.Name = TEXT("Body");
	for (const FIntVector& Position : { FIntVector(0, 0, 0), FIntVector(1, 0, 0), FIntVector(10, 0, 0) })
	{
		FVoxelAssetCell Cell;
		Cell.Position = Position;
		Cell.Palette = Palette.Id;
		Part.Cells.Add(Cell);
	}
	Source.Parts.Add(Part);
	const FString OriginalHash = FVoxelAssetEditing::Fingerprint(Source);
	FVoxelAssetGeometryReport Report;
	FString Error;
	if (!TestTrue(TEXT("Analyze valid source"), FVoxelAssetGeometryTools::Analyze(Source, Report, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Two six-connected islands"), Report.Islands.Num(), 2);
	FVoxelAssetData Candidate;
	int32 Removed = 0;
	if (!TestTrue(TEXT("Stage only isolated block"), FVoxelAssetGeometryTools::StageIslandRemoval(Source, Part.Id, 1, Candidate, Removed, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Exactly one block removed"), Removed, 1);
	TestEqual(TEXT("Largest component retained"), Candidate.Parts[0].Cells.Num(), 2);
	TestEqual(TEXT("Staging never mutates source"), FVoxelAssetEditing::Fingerprint(Source), OriginalHash);
	Source.Parts[0].bLocked = true;
	TestFalse(TEXT("Locked part cannot be repaired"), FVoxelAssetGeometryTools::StageIslandRemoval(Source, Part.Id, 1, Candidate, Removed, Error));
	Source.Parts[0].bLocked = false;
	const FVoxelAssetCell Duplicate = Source.Parts[0].Cells[0];
	Source.Parts[0].Cells.Add(Duplicate);
	TestFalse(TEXT("Duplicate geometry fails validation rather than silent repair"), FVoxelAssetGeometryTools::Analyze(Source, Report, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetGeometryLODTest, "WHFramework.VoxelAsset.Geometry.LODContract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetGeometryLODTest::RunTest(const FString& InParameters)
{
	FVoxelAssetLOD LOD;
	FString Error;
	TestTrue(TEXT("Empty optional chain preserves LOD0"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.StaticTriangleRatios = { 0.5f, 0.25f };
	LOD.StaticScreenSizes = { 0.4f, 0.1f };
	TestTrue(TEXT("Decreasing authored chain accepted"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.StaticScreenSizes = { 0.1f, 0.4f };
	TestFalse(TEXT("Increasing screen thresholds rejected"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.StaticScreenSizes = { 0.4f };
	TestFalse(TEXT("Mismatched arrays rejected"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.StaticScreenSizes = { 0.4f, 0.1f };
	LOD.StaticTriangleRatios[1] = 0.5f;
	TestFalse(TEXT("Equal triangle ratios rejected"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.StaticTriangleRatios[1] = 0.25f;
	LOD.ExpectedInstances = 0;
	TestFalse(TEXT("Invalid instance budget rejected"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetRenderTopologyTest, "WHFramework.VoxelAsset.Geometry.RenderTopology",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetRenderTopologyTest::RunTest(const FString& InParameters)
{
	TestTrue(TEXT("Asset default is Pixel"), GetDefault<UVoxelAsset>()->RenderMode == EVoxelAssetRenderMode::Pixel);
	FVoxelAssetData Source;
	Source.Id = FGuid::NewGuid();
	Source.Name = TEXT("RenderTopology");
	FVoxelAssetPalette& Palette = Source.Palette.AddDefaulted_GetRef();
	Palette.Id = FGuid::NewGuid();
	Palette.Name = TEXT("Surface");
	FVoxelAssetPart& Part = Source.Parts.AddDefaulted_GetRef();
	Part.Id = FGuid::NewGuid();
	Part.Name = TEXT("Shell");
	Part.CellSizeCm = 1.0;
	const auto Populate = [&](bool bInHollow)
	{
		Part.Cells.Reset();
		for (int32 Z = 0; Z < 24; ++Z)
		{
			for (int32 Y = -4; Y < 4; ++Y)
			{
				for (int32 X = -5; X < 5; ++X)
				{
					if (!bInHollow || X < -3 || X >= 3 || Y < -2 || Y >= 2)
					{
						FVoxelAssetCell& Cell = Part.Cells.AddDefaulted_GetRef();
						Cell.Position = FIntVector(X, Y, Z);
						Cell.Palette = Palette.Id;
					}
				}
			}
		}
	};
	Populate(true);
	const FString Before = FVoxelAssetEditing::Fingerprint(Source);
	FString Error;
	FVoxelAssetMeshResult DefaultMesh;
	FVoxelAssetMeshResult PixelMesh;
	FVoxelAssetMeshResult LowPolyMesh;
	if (!TestTrue(TEXT("Implicit mode builds"), FVoxelAssetMesh::Build(Source, DefaultMesh, Error)) ||
		!TestTrue(TEXT("Explicit Pixel builds"), FVoxelAssetMesh::Build(Source, PixelMesh, Error, nullptr, {}, false, EVoxelAssetRenderMode::Pixel)) ||
		!TestTrue(TEXT("LowPoly builds"), FVoxelAssetMesh::Build(Source, LowPolyMesh, Error, nullptr, {}, false, EVoxelAssetRenderMode::LowPoly)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Rendering leaves source untouched"), FVoxelAssetEditing::Fingerprint(Source), Before);
	TestEqual(TEXT("Both modes count the same exposed source faces"), LowPolyMesh.ExposedFaces, PixelMesh.ExposedFaces);
	if (!TestEqual(TEXT("Default mode contains the surface section"), DefaultMesh.Sections.Num(), 1) ||
		!TestEqual(TEXT("Explicit Pixel contains the surface section"), PixelMesh.Sections.Num(), 1) ||
		!TestEqual(TEXT("LowPoly contains the surface section"), LowPolyMesh.Sections.Num(), 1))
	{
		return false;
	}
	TestTrue(TEXT("Pixel default yields the same positions"), DefaultMesh.Sections[0].Positions == PixelMesh.Sections[0].Positions);
	TestTrue(TEXT("Pixel default yields the same triangles"), DefaultMesh.Sections[0].Indices == PixelMesh.Sections[0].Indices);
	const FVoxelAssetMeshSection& Section = LowPolyMesh.Sections[0];
	for (int32 Index = 0; Index < Section.Indices.Num(); Index += 3)
	{
		FVector Hit;
		FVector Normal;
		if (FMath::SegmentTriangleIntersection(FVector(0.0, 0.0, -1.0), FVector(0.0, 0.0, 25.0),
			Section.Positions[Section.Indices[Index]], Section.Positions[Section.Indices[Index + 1]],
			Section.Positions[Section.Indices[Index + 2]], Hit, Normal))
		{
			AddError(TEXT("LowPoly closed the hollow section."));
			return false;
		}
	}
	const FVoxelAssetPart* Parts[] = {&Part};
	FVoxelAssetLoft Loft;
	const TSet<const FVoxelAssetPart*> Used;
	TestTrue(TEXT("Thin shell uses matched inside and outside rings"), FVoxelAssetLoft::Fit(Part, Parts, Used, Loft));
	Populate(false);
	TestTrue(TEXT("A continuous solid fits before splitting the end"), FVoxelAssetLoft::Fit(Part, Parts, Used, Loft));
	Part.Cells.RemoveAll([](const FVoxelAssetCell& Cell) { return Cell.Position.Z == 23 && Cell.Position.X == 3; });
	TestFalse(TEXT("A separated tip must not become one ring"), FVoxelAssetLoft::Fit(Part, Parts, Used, Loft));
	Populate(true);
	const FGuid ShellId = Part.Id;
	FVoxelAssetPalette& AccentPalette = Source.Palette.AddDefaulted_GetRef();
	AccentPalette.Id = FGuid::NewGuid();
	AccentPalette.Name = TEXT("Accent");
	FVoxelAssetPart& Accent = Source.Parts.AddDefaulted_GetRef();
	Accent.Id = FGuid::NewGuid();
	Accent.Name = TEXT("Accent");
	Accent.CellSizeCm = 1.0;
	FVoxelAssetCell& Cell = Accent.Cells.AddDefaulted_GetRef();
	Cell.Position = FIntVector(7, 0, 0);
	Cell.Palette = AccentPalette.Id;
	const TSet<FGuid> PixelParts = {Accent.Id};
	const FString PurePixelHash = FVoxelAssetBaker::SourceFingerprint(Source, EVoxelAssetRenderMode::Pixel);
	const FString PureLowPolyHash = FVoxelAssetBaker::SourceFingerprint(Source, EVoxelAssetRenderMode::LowPoly);
	TestEqual(TEXT("Pixel mode ignores a stored override"), FVoxelAssetBaker::SourceFingerprint(Source, EVoxelAssetRenderMode::Pixel, PixelParts), PurePixelHash);
	TestTrue(TEXT("Mixed mode changes the build identity"),
		FVoxelAssetBaker::SourceFingerprint(Source, EVoxelAssetRenderMode::LowPoly, PixelParts) != PureLowPolyHash);
	FVoxelAssetMeshResult PixelAccent;
	FVoxelAssetMeshResult Mixed;
	if (!TestTrue(TEXT("Build one pixel part"), FVoxelAssetMesh::Build(Source, PixelAccent, Error, nullptr, Accent.Id)) ||
		!TestTrue(TEXT("Build mixed modes"), FVoxelAssetMesh::Build(Source, Mixed, Error, nullptr, {}, true, EVoxelAssetRenderMode::LowPoly, PixelParts)))
	{
		AddError(Error);
		return false;
	}
	const FVoxelAssetMeshSection* MixedAccent = Mixed.Sections.FindByPredicate([&AccentPalette](const FVoxelAssetMeshSection& Entry)
	{
		return Entry.Palette == AccentPalette.Id;
	});
	if (!TestNotNull(TEXT("Mixed output contains the pixel accent"), MixedAccent) ||
		!TestEqual(TEXT("Explicit isolated accent has one section"), PixelAccent.Sections.Num(), 1))
	{
		return false;
	}
	TestTrue(TEXT("Mixed accent retains exact pixel triangles"),
		MixedAccent->Positions == PixelAccent.Sections[0].Positions && MixedAccent->Indices == PixelAccent.Sections[0].Indices);
	FVoxelAssetMeshResult LowPolyShell;
	TestTrue(TEXT("The other part still uses LowPoly"),
		FVoxelAssetMesh::Build(Source, LowPolyShell, Error, nullptr, ShellId, true, EVoxelAssetRenderMode::LowPoly, PixelParts) &&
		Mixed.VertexCount == LowPolyShell.VertexCount + PixelAccent.VertexCount);
	return true;
}

#endif
