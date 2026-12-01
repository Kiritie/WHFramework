#include "Voxel/Authoring/VoxelAssetGeometryTools.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Editor.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"
#include "Voxel/Authoring/VoxelAssetPolygonWeightStroke.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ProceduralMeshComponent.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPolygonWeightsTest, "WHFramework.VoxelAsset.Geometry.PolygonWeights",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPolygonPartSelectionTest, "WHFramework.VoxelAsset.Geometry.PolygonPartSelection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPolygonWeightBrushTest, "WHFramework.VoxelAsset.Geometry.PolygonWeightBrush",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPolygonColorBrushTest, "WHFramework.VoxelAsset.Geometry.PolygonColorBrush",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetPolygonColorBrushTest::RunTest(const FString& InParameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelColorBrushTests/Source_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(Package, TEXT("Source"), RF_Transactional);
	Asset->InitializeNewAsset(EVoxelAssetRenderMode::LowPoly);
	ON_SCOPE_EXIT { Package->SetDirtyFlag(false); };
	FVoxelAssetPart& Part = Asset->Data.Parts[0];
	FVoxelAssetPolygonSurface& Surface = Part.PolygonSurface;
	FVoxelAssetPalette& Tint = Asset->Data.Palette[0];
	Tint.Color = FLinearColor(0.5f, 1.0f, 1.0f, 1.0f);
	Surface.Palette = Tint.Id;
	Surface.Indices = {0, 1, 2, 3, 4, 5};
	const FColor Original(10, 100, 150, 173);
	for (const FVector& Position : {FVector(0, 0, 0), FVector(3, 0, 0), FVector(0, 3, 0), FVector(0, 0, 1), FVector(3, 0, 1), FVector(0, 3, 1)})
	{
		FVoxelAssetSurfaceVertex& Vertex = Surface.Vertices.AddDefaulted_GetRef();
		Vertex.PositionCm = Position;
		Vertex.Color = Original;
	}
	const FTransform Transformed(FVector(10, -5, 20));
	Part.LocalTransform = Transformed;
	FVoxelAssetPolygonColorStroke Stroke(Surface, Transformed, Part.Id, 4.0, 1.0f, FLinearColor::Red);
	FVoxelAssetPolygonHit Hit;
	Hit.Vertices = FIntVector(0, 1, 2);
	Hit.Position = Transformed.GetTranslation();
	Hit.Part = FGuid::NewGuid();
	TestFalse(TEXT("A neighboring part cannot receive the color"), Stroke.Paint(Hit));
	Hit.Part = Part.Id;
	TestTrue(TEXT("Paint color on a visible source triangle"), Stroke.Paint(Hit));
	TestFalse(TEXT("Repeated samples do not stack color"), Stroke.Paint(Hit));
	TestEqual(TEXT("Only vertices connected to the hit triangle are staged"), Stroke.GetColors().Num(), 3);
	const FColor Expected(255, 0, 0, Original.A);
	TestEqual(TEXT("Palette application preserves authored opacity"), Stroke.GetColors().FindRef(0), Expected);
	TestEqual(TEXT("Preview leaves the source untouched"), Surface.Vertices[0].Color, Original);
	FString Error;
	const FText Label = FText::FromString(TEXT("Paint test"));
	TestFalse(TEXT("Reject a stale paint stroke"), FVoxelAssetEditing::CommitPolygonColors(*Asset, FGuid::NewGuid(), Part.Id, Stroke.GetColors(), Label, Error));
	Part.bLocked = true;
	TestFalse(TEXT("Reject a paint stroke on a locked part"), FVoxelAssetEditing::CommitPolygonColors(*Asset, Asset->Revision, Part.Id, Stroke.GetColors(), Label, Error));
	Part.bLocked = false;
	TestTrue(TEXT("Commit the stroke"), FVoxelAssetEditing::CommitPolygonColors(*Asset, Asset->Revision, Part.Id, Stroke.GetColors(), Label, Error));
	TestEqual(TEXT("Commit preserves the disconnected layer"), Surface.Vertices[3].Color, Original);
	TestTrue(TEXT("Undo restores source color"), GEditor->UndoTransaction());
	TestEqual(TEXT("The original color survives undo"), Surface.Vertices[0].Color, Original);
	TestTrue(TEXT("Redo restores the stroke"), GEditor->RedoTransaction());
	TestEqual(TEXT("The paint color survives redo"), Surface.Vertices[0].Color, Expected);
	FVoxelAssetMeshResult Mesh;
	if (!TestTrue(TEXT("Render the painted polygon source"), FVoxelAssetMesh::Build(Asset->Data, Mesh, Error, nullptr, {}, true, Asset->GetRenderMode())))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("The shared mesh build uses the exact tinted color"), Mesh.Sections[0].Colors[0].Equals(FLinearColor::FromSRGBColor(Expected) * Tint.Color, 1.e-6f));
	return true;
}

bool FVoxelAssetPolygonWeightBrushTest::RunTest(const FString& InParameters)
{
	const FGuid Part = FGuid::NewGuid();
	const FGuid Selected = FGuid::NewGuid();
	const FGuid Base = FGuid::NewGuid();
	const FGuid Locked = FGuid::NewGuid();
	FVoxelAssetPolygonSurface Surface;
	for (const FVector& Position : {FVector(0, 0, 0), FVector(1, 0, 0), FVector(0, 1, 0),
		FVector(0, 0, 0.1), FVector(1, 0, 0.1), FVector(0, 1, 0.1)})
	{
		FVoxelAssetSurfaceVertex& Vertex = Surface.Vertices.AddDefaulted_GetRef();
		Vertex.PositionCm = Position;
		Vertex.Weights = {{Base, 1.0f}};
	}
	Surface.Indices = {0, 1, 2, 3, 4, 5};
	Surface.Vertices[1].Weights = {{Base, 0.6f}, {Locked, 0.4f}};
	Surface.Vertices[2].Weights = {{Base, 0.7f}, {FGuid::NewGuid(), 0.15f}, {FGuid::NewGuid(), 0.1f}, {FGuid::NewGuid(), 0.05f}};
	TSet<FGuid> LockedBones;
	LockedBones.Add(Locked);
	FVoxelAssetPolygonWeightStroke Stroke(Surface, FTransform::Identity, Part, Selected, MoveTemp(LockedBones), 2.0, 1.0f, 0.5f);
	FVoxelAssetPolygonHit Hit;
	Hit.Part = FGuid::NewGuid();
	Hit.Vertices = FIntVector(0, 1, 2);
	TestFalse(TEXT("A different part cannot join the stroke"), Stroke.Paint(Hit));
	Hit.Part = Part;
	if (!TestTrue(TEXT("Paint the visible triangle's connected neighborhood"), Stroke.Paint(Hit)))
	{
		return false;
	}
	TestFalse(TEXT("Repeating the same sample does not accumulate strength"), Stroke.Paint(Hit));
	TestEqual(TEXT("The locked influence and nearby disconnected shell are outside the edit"), Stroke.GetWeights().Num(), 2);
	TestEqual(TEXT("Preview has not modified the source weights"), Surface.Vertices[0].Weights[0].Bone, Base);
	FVoxelAssetPolygonSurface Candidate = Surface;
	Stroke.Apply(Candidate);
	const FVoxelAssetWeight* Center = Candidate.Vertices[0].Weights.FindByPredicate([Selected](const FVoxelAssetWeight& Weight) { return Weight.Bone == Selected; });
	if (TestNotNull(TEXT("The center receives the selected bone"), Center))
	{
		TestEqual(TEXT("The center receives the configured strength"), Center->Weight, 0.5f);
	}
	TestEqual(TEXT("A locked influence is preserved"), Candidate.Vertices[1].Weights[1].Weight, 0.4f);
	TestEqual(TEXT("The disconnected triangle's nearest vertex retains its original bone"), Candidate.Vertices[3].Weights[0].Bone, Base);
	TestEqual(TEXT("Painting into a four-influence vertex keeps the influence cap"), Candidate.Vertices[2].Weights.Num(), 4);
	float Sum = 0.0f;
	for (const FVoxelAssetWeight& Weight : Candidate.Vertices[2].Weights)
	{
		Sum += Weight.Weight;
	}
	TestTrue(TEXT("Painted weights remain normalized"), FMath::IsNearlyEqual(Sum, 1.0f));
	TestTrue(TEXT("The stroke preserves source triangle indices"), Candidate.Indices == Surface.Indices);
	return true;
}

bool FVoxelAssetPolygonPartSelectionTest::RunTest(const FString& InParameters)
{
	FVoxelAssetData Source;
	Source.Id = FGuid::NewGuid();
	Source.Name = TEXT("PolygonSelection");
	FVoxelAssetPalette& Palette = Source.Palette.AddDefaulted_GetRef();
	Palette.Id = FGuid::NewGuid();
	Palette.Name = TEXT("Surface");
	FVoxelAssetPart& Group = Source.Parts.AddDefaulted_GetRef();
	const FGuid GroupId = Group.Id = FGuid::NewGuid();
	Group.Name = TEXT("Clothing");
	auto AddTrianglePart = [&](FName InName, const FGuid& InParent, double InHeight)
	{
		FVoxelAssetPart& Part = Source.Parts.AddDefaulted_GetRef();
		Part.Id = FGuid::NewGuid();
		Part.Name = InName;
		Part.Parent = InParent;
		Part.PolygonSurface.Palette = Palette.Id;
		Part.PolygonSurface.Indices = {0, 1, 2};
		for (const FVector& Position : {FVector(0, 0, InHeight), FVector(2, 0, InHeight), FVector(0, 2, InHeight)})
		{
			Part.PolygonSurface.Vertices.AddDefaulted_GetRef().PositionCm = Position;
		}
		return Part.Id;
	};
	const FGuid Body = AddTrianglePart(TEXT("Body"), FGuid(), 0.0);
	const FGuid Collar = AddTrianglePart(TEXT("Collar"), GroupId, 2.0);
	FVoxelAssetMeshResult Mesh;
	FString Error;
	if (!TestTrue(TEXT("Build polygon selection fixture"), FVoxelAssetMesh::Build(Source, Mesh, Error, nullptr, {}, true, EVoxelAssetRenderMode::LowPoly)) ||
		!TestEqual(TEXT("Both surfaces share the rendered palette section"), Mesh.Sections.Num(), 1))
	{
		AddError(Error);
		return false;
	}
	const FVoxelAssetMeshSection& Section = Mesh.Sections[0];
	if (!TestEqual(TEXT("Palette section retains both contributing parts"), Section.PolygonParts.Num(), 2))
	{
		return false;
	}
	TestEqual(TEXT("First range starts at first rendered index"), Section.PolygonParts[0].FirstIndex, 0);
	TestEqual(TEXT("Second range follows first range"), Section.PolygonParts[1].FirstIndex, Section.PolygonParts[0].IndexCount);
	TestEqual(TEXT("Ranges cover complete rendered index buffer"), Section.PolygonParts[1].FirstIndex + Section.PolygonParts[1].IndexCount, Section.Indices.Num());

	TStrongObjectPtr<UProceduralMeshComponent> Component(NewObject<UProceduralMeshComponent>());
	Component->CreateMeshSection_LinearColor(0, Section.Positions, Section.Indices, Section.Normals, Section.UVs, Section.Colors, {}, false, false);
	const FProcMeshSection* Rendered = Component->GetProcMeshSection(0);
	if (!TestNotNull(TEXT("Rendered section exists"), Rendered))
	{
		return false;
	}
	auto Hit = [&Section, Rendered](double InZ, const FVector& InDirection, bool bTwoSided = false)
	{
		FVoxelAssetPolygonHit Result;
		Section.TracePolygonParts(FVector(0.5, 0.5, InZ), InDirection, bTwoSided, [Rendered](int32 Index) -> const FVector&
		{
			return Rendered->ProcVertexBuffer[Index].Position;
		}, Result);
		return Result;
	};
	const FVoxelAssetPolygonHit InitialHit = Hit(10.0, -FVector::UpVector);
	TestEqual(TEXT("Frontmost visible source part wins"), InitialHit.Part, Collar);
	TestEqual(TEXT("Section hit returns local source vertex indices"), InitialHit.Vertices, FIntVector(0, 2, 1));
	TestTrue(TEXT("Section hit returns the actual surface point"), InitialHit.Position.Equals(FVector(0.5, 0.5, 2)));
	TestFalse(TEXT("Single-sided polygon backs are skipped"), Hit(-10.0, FVector::UpVector).Part.IsValid());
	TestEqual(TEXT("Two-sided palette permits picking its visible back"), Hit(-10.0, FVector::UpVector, true).Part, Body);
	TArray<FVector> PosedPositions = Section.Positions;
	const FVoxelAssetPolygonPartRange& CollarRange = *Section.PolygonParts.FindByPredicate([Collar](const FVoxelAssetPolygonPartRange& Range)
	{
		return Range.Part == Collar;
	});
	const int32 EndIndex = CollarRange.FirstIndex + CollarRange.IndexCount;
	for (int32 Index = CollarRange.FirstIndex; Index < EndIndex; ++Index)
	{
		PosedPositions[Section.Indices[Index]].Z -= 4.0;
	}
	Component->UpdateMeshSection_LinearColor(0, PosedPositions, Section.Normals, Section.UVs, Section.Colors, {}, false);
	TestEqual(TEXT("Moved rendered positions change which part is hit"), Hit(10.0, -FVector::UpVector).Part, Body);

	Source.Parts[0].bVisible = false;
	FVoxelAssetMeshResult HiddenGroup;
	if (!TestTrue(TEXT("Rebuild with hidden ancestor"), FVoxelAssetMesh::Build(Source, HiddenGroup, Error, nullptr, {}, true, EVoxelAssetRenderMode::LowPoly)) ||
		!TestEqual(TEXT("Body palette section remains visible"), HiddenGroup.Sections.Num(), 1) ||
		!TestEqual(TEXT("Hidden ancestor's child emits no pickable range"), HiddenGroup.Sections[0].PolygonParts.Num(), 1))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("The visible sibling retains its identity"), HiddenGroup.Sections[0].PolygonParts[0].Part, Body);
	return true;
}

bool FVoxelAssetPolygonWeightsTest::RunTest(const FString& InParameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelGeometryTests/Weights_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(Package, NAME_None, RF_Transactional));
	Source->InitializeNewAsset(EVoxelAssetRenderMode::LowPoly);
	const FGuid PartId = Source->Data.Parts[0].Id;
	const FGuid RootId = FGuid::NewGuid();
	const FGuid TipId = FGuid::NewGuid();
	FAnimationAuthoringBone& Root = Source->Data.Bones.AddDefaulted_GetRef();
	Root.Id = RootId;
	Root.Name = TEXT("Root");
	FAnimationAuthoringBone& Tip = Source->Data.Bones.AddDefaulted_GetRef();
	Tip.Id = TipId;
	Tip.Parent = RootId;
	Tip.Name = TEXT("Tip");
	Tip.LocalTransform.SetTranslation(FVector(0, 0, 5));
	{
		FVoxelAssetPolygonSurface& Surface = Source->Data.Parts[0].PolygonSurface;
		Surface.Palette = Source->Data.Palette[0].Id;
		Surface.Vertices.SetNum(3);
		Surface.Vertices[1].PositionCm = FVector(2, 0, 0);
		Surface.Vertices[2].PositionCm = FVector(0, 3, 0);
		Surface.Indices = {0, 1, 2};
	}
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelPolygonTests");
	IFileManager::Get().MakeDirectory(*Directory, true);
	const FString WeightFile = FPaths::CreateTempFilename(*Directory, TEXT("Weights"), TEXT(".json"));
	const FString SnapshotFile = FPaths::CreateTempFilename(*Directory, TEXT("Snapshot"), TEXT(".json"));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*WeightFile);
		IFileManager::Get().Delete(*SnapshotFile);
		Package->SetDirtyFlag(false);
	};
	FString Error;
	FString Json;
	if (!TestTrue(TEXT("Export an unbound template"), FVoxelAssetEditing::ExportPolygonWeights(*Source, PartId, WeightFile, Error)) ||
		!TestTrue(TEXT("Read exported template"), FFileHelper::LoadFileToString(Json, *WeightFile)))
	{
		AddError(Error);
		return false;
	}
	TestTrue(TEXT("Surface fingerprint matches the external little-endian fixture"), Json.Contains(TEXT("33eb43d0e664d0eaeafefeb15d1e967d")));
	TestTrue(TEXT("Rig fingerprint matches the external little-endian fixture"), Json.Contains(TEXT("8cf2ff17830f16fb1843d3c4ca5b1ef4")));
	Json = TEXT(R"JSON({"format":1,"surfaceFingerprint":"33eb43d0e664d0eaeafefeb15d1e967d","rigFingerprint":"8cf2ff17830f16fb1843d3c4ca5b1ef4","weights":[
		[{"bone":"Root","weight":1}],[{"bone":"Root","weight":0.25},{"bone":"Tip","weight":0.75}],[{"bone":"Tip","weight":1}]
	]})JSON");
	const FGuid Revision = Source->Revision;
	auto Import = [&](const FString& InJson, const FGuid& InRevision)
	{
		return FFileHelper::SaveStringToFile(InJson, *WeightFile) &&
			FVoxelAssetEditing::ImportPolygonWeights(*Source, InRevision, PartId, WeightFile, Error);
	};
	Source->Data.Bones[1].LocalTransform.SetTranslation(FVector(0, 0, 6));
	TestFalse(TEXT("Matching bone names with a different reference pose are rejected"), Import(Json, Revision));
	Source->Data.Bones[1].LocalTransform.SetTranslation(FVector(0, 0, 5));
	Swap(Source->Data.Parts[0].PolygonSurface.Indices[1], Source->Data.Parts[0].PolygonSurface.Indices[2]);
	TestFalse(TEXT("Reordered triangles are rejected"), Import(Json, Revision));
	Swap(Source->Data.Parts[0].PolygonSurface.Indices[1], Source->Data.Parts[0].PolygonSurface.Indices[2]);
	TestFalse(TEXT("Unknown bone name is rejected"), Import(Json.Replace(TEXT("\"Tip\""), TEXT("\"Other\"")), Revision));
	TestFalse(TEXT("Unnormalized weights are rejected"), Import(Json.Replace(TEXT("0.75"), TEXT("0.25")), Revision));
	TestEqual(TEXT("Failed imports do not change the revision"), Source->Revision, Revision);
	TestTrue(TEXT("Failed imports do not leave partial weights"), Source->Data.Parts[0].PolygonSurface.Vertices[0].Weights.IsEmpty());
	if (!TestTrue(TEXT("Bind the existing surface by bone name"), Import(Json, Revision)))
	{
		AddError(Error);
		return false;
	}
	TestFalse(TEXT("A stale revision cannot rebind the surface"), Import(Json, Revision));
	FVoxelAssetMeshResult Mesh;
	if (!TestTrue(TEXT("Assemble the bound polygon mesh"), FVoxelAssetMesh::Build(Source->Data, Mesh, Error, nullptr, {}, true, Source->GetRenderMode())))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Weight binding preserves vertex count"), Mesh.VertexCount, 3);
	TestEqual(TEXT("Weight binding preserves face count"), Mesh.ExposedFaces, 1);
	TestTrue(TEXT("Tip influence reaches the mesh consumer"), Mesh.Sections[0].Weights[1].ContainsByPredicate([TipId](const FVoxelAssetWeight& Weight)
	{
		return Weight.Bone == TipId && FMath::IsNearlyEqual(Weight.Weight, 0.75f);
	}));
	const FString BoundHash = FVoxelAssetEditing::Fingerprint(Source->Data);
	if (!TestTrue(TEXT("Export bound polygon snapshot"), FVoxelAssetEditing::ExportJson(*Source, SnapshotFile, Error, true)))
	{
		AddError(Error);
		return false;
	}
	Source->Data.Parts[0].PolygonSurface.Vertices[1].Weights.Reset();
	if (!TestTrue(TEXT("Recover weights from the source snapshot"), FVoxelAssetEditing::ImportJson(*Source, SnapshotFile, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Snapshot restores identical weighted source"), FVoxelAssetEditing::Fingerprint(Source->Data), BoundHash);
	return true;
}

bool FVoxelAssetRenderTopologyTest::RunTest(const FString& InParameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelGeometryTests/Source_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(Package, NAME_None, RF_Transactional));
	Source->InitializeNewAsset(EVoxelAssetRenderMode::LowPoly);
	Source->InitializeNewAsset(EVoxelAssetRenderMode::Pixel);
	TestEqual(TEXT("Creation mode remains locked"), Source->GetRenderMode(), EVoxelAssetRenderMode::LowPoly);
	TestEqual(TEXT("Pixel remains the default"), GetDefault<UVoxelAsset>()->GetRenderMode(), EVoxelAssetRenderMode::Pixel);
	TestFalse(TEXT("Low Poly excludes cell strokes"), FVoxelAssetEditing::SupportsEdit(Source->GetRenderMode(), EVoxelAssetEdit::SetCells));
	TestTrue(TEXT("Low Poly can edit animation keys"), FVoxelAssetEditing::SupportsEdit(Source->GetRenderMode(), EVoxelAssetEdit::SetKey));

	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelPolygonTests");
	IFileManager::Get().MakeDirectory(*Directory, true);
	const FString SurfaceFile = FPaths::CreateTempFilename(*Directory, TEXT("Surface"), TEXT(".json"));
	const FString ExportedFile = FPaths::CreateTempFilename(*Directory, TEXT("Export"), TEXT(".json"));
	const FString SnapshotFile = FPaths::CreateTempFilename(*Directory, TEXT("Snapshot"), TEXT(".json"));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*SurfaceFile);
		IFileManager::Get().Delete(*ExportedFile);
		IFileManager::Get().Delete(*SnapshotFile);
		Package->SetDirtyFlag(false);
	};
	const FString Json = TEXT(R"JSON({"vertices":[
		{"positionCm":{"x":0,"y":0,"z":0},"normal":{"x":0,"y":0,"z":1},"uv":{"x":0,"y":0},"color":{"r":128,"g":64,"b":32,"a":255}},
		{"positionCm":{"x":2,"y":0,"z":0},"normal":{"x":0,"y":0.6,"z":0.8},"uv":{"x":1,"y":0},"color":{"r":64,"g":128,"b":32,"a":255}},
		{"positionCm":{"x":0,"y":3,"z":0},"normal":{"x":0.6,"y":0,"z":0.8},"uv":{"x":0,"y":1},"color":{"r":32,"g":64,"b":128,"a":255}},
		{"positionCm":{"x":2,"y":3,"z":0},"normal":{"x":0,"y":0,"z":1},"uv":{"x":1,"y":1},"color":{"r":32,"g":64,"b":128,"a":255}}
	],"indices":[0,1,2,1,3,2]})JSON");
	if (!TestTrue(TEXT("Write the portable source fixture"), FFileHelper::SaveStringToFile(Json, *SurfaceFile)))
	{
		return false;
	}
	FString Error;
	const FGuid PartId = Source->Data.Parts[0].Id;
	const FGuid InitialRevision = Source->Revision;
	if (!TestTrue(TEXT("Read local JSON into the selected part"), FVoxelAssetEditing::ImportPolygonSurface(*Source, InitialRevision, PartId, SurfaceFile, FGuid(), Error)))
	{
		AddError(Error);
		return false;
	}
	TestFalse(TEXT("Stale revision cannot replace the part"), FVoxelAssetEditing::ImportPolygonSurface(*Source, InitialRevision, PartId, SurfaceFile, FGuid(), Error));
	FVoxelAssetPart& Part = Source->Data.Parts[0];
	FVoxelAssetPolygonSurface& Surface = Part.PolygonSurface;
	TestEqual(TEXT("8-bit imported color is preserved"), Surface.Vertices[0].Color, FColor(128, 64, 32, 255));
	TestEqual(TEXT("Portable UV is preserved"), Surface.Vertices[2].UV, FVector2D(0, 1));
	TestFalse(TEXT("Pixel rejects polygon source"), FVoxelAssetEditing::ValidateForMode(Source->Data, EVoxelAssetRenderMode::Pixel, Error));
	FVoxelAssetData Invalid = Source->Data;
	Invalid.Parts[0].PolygonSurface.Indices[2] = 500;
	TestFalse(TEXT("Out-of-range polygon indices are rejected"), FVoxelAssetEditing::ValidateForMode(Invalid, Source->GetRenderMode(), Error));

	FAnimationAuthoringBone& Bone = Source->Data.Bones.AddDefaulted_GetRef();
	Bone.Id = FGuid::NewGuid();
	Bone.Name = TEXT("Root");
	Surface.Vertices[0].Weights.Add({Bone.Id, 1.0f});
	const FString SurfaceHash = FVoxelAssetEditing::Fingerprint(Source->Data);
	FVoxelAssetMeshResult Mesh;
	if (!TestTrue(TEXT("Build uses only authored vertices and triangles"), FVoxelAssetMesh::Build(Source->Data, Mesh, Error, nullptr, {}, true, Source->GetRenderMode())))
	{
		AddError(Error);
		return false;
	}
	if (!TestEqual(TEXT("One palette section"), Mesh.Sections.Num(), 1))
	{
		return false;
	}
	const FVoxelAssetMeshSection& Section = Mesh.Sections[0];
	TestEqual(TEXT("Four distinct positions retained"), Mesh.VertexCount, 4);
	TestEqual(TEXT("Two source triangles retained"), Mesh.ExposedFaces, 2);
	TestTrue(TEXT("Authored smooth normal survives"), Section.Normals[1].Equals(Surface.Vertices[1].Normal, 0.001));
	TestTrue(TEXT("Authored vertex color survives"), Section.Colors[0].Equals(FLinearColor::FromSRGBColor(Surface.Vertices[0].Color), 0.001));
	TestEqual(TEXT("Vertex weight reaches mesh assembly"), Section.Weights[0][0].Bone, Bone.Id);

	if (!TestTrue(TEXT("Export reusable polygon source"), FVoxelAssetEditing::ExportPolygonSurface(*Source, PartId, ExportedFile, Error)) ||
		!TestTrue(TEXT("Export full source snapshot"), FVoxelAssetEditing::ExportJson(*Source, SnapshotFile, Error, true)))
	{
		AddError(Error);
		return false;
	}
	Surface = FVoxelAssetPolygonSurface();
	if (!TestTrue(TEXT("Reimport generated surface JSON"), FVoxelAssetEditing::ImportPolygonSurface(*Source, Source->Revision, PartId, ExportedFile, FGuid(), Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Surface JSON retains positions, indices, normals, colors, UVs and skin weights"), FVoxelAssetEditing::Fingerprint(Source->Data), SurfaceHash);
	Source->Data.Parts[0].PolygonSurface = FVoxelAssetPolygonSurface();
	if (!TestTrue(TEXT("Restore source snapshot"), FVoxelAssetEditing::ImportJson(*Source, SnapshotFile, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Snapshot retains polygon source and binding"), FVoxelAssetEditing::Fingerprint(Source->Data), SurfaceHash);

	TStrongObjectPtr<UVoxelAsset> Pixel(NewObject<UVoxelAsset>(Package, NAME_None, RF_Transactional));
	Pixel->InitializeNewAsset();
	Pixel->Data = Source->Data;
	Pixel->Data.Parts[0].PolygonSurface = FVoxelAssetPolygonSurface();
	const FGuid PixelRevision = Pixel->Revision;
	TestFalse(TEXT("Snapshot cannot switch creation mode"), FVoxelAssetEditing::ImportJson(*Pixel, SnapshotFile, Error));
	TestEqual(TEXT("Rejected snapshot preserves target revision"), Pixel->Revision, PixelRevision);
	TestEqual(TEXT("Rejected snapshot preserves target mode"), Pixel->GetRenderMode(), EVoxelAssetRenderMode::Pixel);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPolygonAssemblyTest, "WHFramework.VoxelAsset.Geometry.PolygonAssembly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetPolygonAssemblyTest::RunTest(const FString& InParameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelGeometryTests/Assembly_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(Package, NAME_None, RF_Transactional));
	Source->InitializeNewAsset(EVoxelAssetRenderMode::LowPoly);
	const FGuid BodyId = Source->Data.Parts[0].Id;
	FAnimationAuthoringBone& Bone = Source->Data.Bones.AddDefaulted_GetRef();
	Bone.Id = FGuid::NewGuid();
	Bone.Name = TEXT("Root");
	const FGuid BoneId = Bone.Id;
	FVoxelAssetPolygonSurface& TemplateSurface = Source->Data.Parts[0].PolygonSurface;
	TemplateSurface.Palette = Source->Data.Palette[0].Id;
	TemplateSurface.Vertices.SetNum(3);
	TemplateSurface.Vertices[1].PositionCm = FVector(3, 0, 0);
	TemplateSurface.Vertices[2].PositionCm = FVector(0, 4, 0);
	TemplateSurface.Indices = {0, 1, 2};
	for (FVoxelAssetSurfaceVertex& Vertex : TemplateSurface.Vertices)
	{
		Vertex.Color = FColor(200, 100, 50);
		Vertex.Weights.Add({BoneId, 1.0f});
	}

	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelPolygonTests");
	IFileManager::Get().MakeDirectory(*Directory, true);
	const FString SurfacePath = FPaths::CreateTempFilename(*Directory, TEXT("Part"), TEXT(".json"));
	const FString WeightsPath = FPaths::CreateTempFilename(*Directory, TEXT("Weights"), TEXT(".json"));
	const FString ManifestPath = FPaths::CreateTempFilename(*Directory, TEXT("Assembly"), TEXT(".voxel.json"));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*SurfacePath);
		IFileManager::Get().Delete(*WeightsPath);
		IFileManager::Get().Delete(*ManifestPath);
		Package->SetDirtyFlag(false);
	};
	FString Error;
	if (!FVoxelAssetEditing::ExportPolygonWeights(*Source, BodyId, WeightsPath, Error))
	{
		AddError(Error);
		return false;
	}
	for (FVoxelAssetSurfaceVertex& Vertex : TemplateSurface.Vertices)
	{
		Vertex.Weights.Reset();
	}
	if (!FVoxelAssetEditing::ExportPolygonSurface(*Source, BodyId, SurfacePath, Error))
	{
		AddError(Error);
		return false;
	}
	TemplateSurface = FVoxelAssetPolygonSurface();
	const FGuid StartRevision = Source->Revision;
	const FString StartHash = FVoxelAssetEditing::Fingerprint(Source->Data);
	auto WriteManifest = [&](const FString& InBodyFile, bool bInIncludeWeights = true)
	{
		const FString WeightsField = bInIncludeWeights
			? FString::Printf(TEXT(",\"weights\":\"%s\""), *FPaths::GetCleanFilename(WeightsPath))
			: FString();
		const FString Manifest = FString::Printf(TEXT(R"JSON({
			"format":"WHVoxelPolygonAssembly","version":1,"units":"cm","parts":[
				{"name":"Hair","surface":"%s","offsetCm":[4,-2,11]%s},
				{"name":"Body","surface":"%s","offsetCm":[1,2,3]}
			]
		})JSON"), *FPaths::GetCleanFilename(SurfacePath), *WeightsField, *InBodyFile);
		return FFileHelper::SaveStringToFile(Manifest, *ManifestPath);
	};
	if (!TestTrue(TEXT("Write an assembly with a late bad path"), WriteManifest(TEXT("../outside.json"))))
	{
		return false;
	}
	TestFalse(TEXT("A manifest cannot refer outside its own folder"), FVoxelAssetEditing::ImportPolygonAssembly(*Source, StartRevision, ManifestPath, Error));
	TestEqual(TEXT("Failed import keeps the source revision"), Source->Revision, StartRevision);
	TestEqual(TEXT("Failed import leaves all parts untouched"), FVoxelAssetEditing::Fingerprint(Source->Data), StartHash);

	if (!TestTrue(TEXT("Write the valid assembly manifest"), WriteManifest(FPaths::GetCleanFilename(SurfacePath))) ||
		!TestTrue(TEXT("Import the full assembly"), FVoxelAssetEditing::ImportPolygonAssembly(*Source, StartRevision, ManifestPath, Error)))
	{
		AddError(Error);
		return false;
	}
	const FGuid ImportedRevision = Source->Revision;
	TestFalse(TEXT("Assembly import changes the source revision"), ImportedRevision == StartRevision);
	if (!TestEqual(TEXT("Create only the missing part"), Source->Data.Parts.Num(), 2))
	{
		return false;
	}
	const FVoxelAssetPart& Body = Source->Data.Parts[0];
	const FVoxelAssetPart& Hair = Source->Data.Parts[1];
	TestEqual(TEXT("Replace the existing matching part in place"), Body.Id, BodyId);
	TestEqual(TEXT("Body uses the same placement protocol as any part"), Body.LocalTransform.GetTranslation(), FVector(1, 2, 3));
	TestEqual(TEXT("Hair has its own placement"), Hair.LocalTransform.GetTranslation(), FVector(4, -2, 11));
	TestFalse(TEXT("Body is a root part"), Body.Parent.IsValid());
	TestFalse(TEXT("Hair is a root part"), Hair.Parent.IsValid());
	TestEqual(TEXT("Vertices stay in part-local coordinates"), Hair.PolygonSurface.Vertices[1].PositionCm, FVector(3, 0, 0));
	TestTrue(TEXT("Optional weights bind against the existing rig"),
		Hair.PolygonSurface.Vertices[1].Weights.Num() == 1 && Hair.PolygonSurface.Vertices[1].Weights[0].Bone == BoneId);
	TestTrue(TEXT("Omitting weights does not copy another part's binding"), Body.PolygonSurface.Vertices[1].Weights.IsEmpty());
	FVoxelAssetMeshResult Mesh;
	if (!TestTrue(TEXT("Build the assembly preview"), FVoxelAssetMesh::Build(Source->Data, Mesh, Error, nullptr, {}, true, Source->GetRenderMode())) ||
		!TestEqual(TEXT("The parts use the same palette section"), Mesh.Sections.Num(), 1) ||
		!TestEqual(TEXT("Each source keeps its own polygon range"), Mesh.Sections[0].PolygonParts.Num(), 2))
	{
		AddError(Error);
		return false;
	}
	const FVoxelAssetMeshSection& Section = Mesh.Sections[0];
	for (const FVoxelAssetPolygonPartRange& Range : Section.PolygonParts)
	{
		const FVoxelAssetPart& Part = Range.Part == BodyId ? Body : Hair;
		TestEqual(TEXT("Preview applies each placement exactly once"), Section.Positions[Range.FirstVertex + 1],
			Part.LocalTransform.GetTranslation() + FVector(3, 0, 0));
	}
	TestFalse(TEXT("Stale revisions cannot reimport"), FVoxelAssetEditing::ImportPolygonAssembly(*Source, StartRevision, ManifestPath, Error));
	if (!TestTrue(TEXT("Identical reimport succeeds"), FVoxelAssetEditing::ImportPolygonAssembly(*Source, ImportedRevision, ManifestPath, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Identical reimport leaves the revision unchanged"), Source->Revision, ImportedRevision);
	const FString AssemblyHash = FVoxelAssetEditing::Fingerprint(Source->Data);
	if (!TestTrue(TEXT("Prepare the same geometry without a weights entry"), WriteManifest(FPaths::GetCleanFilename(SurfacePath), false)) ||
		!TestTrue(TEXT("Import the same geometry without a weights entry"), FVoxelAssetEditing::ImportPolygonAssembly(*Source, ImportedRevision, ManifestPath, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Existing weights stay attached to identical topology"), FVoxelAssetEditing::Fingerprint(Source->Data), AssemblyHash);
	TestTrue(TEXT("One undo removes the assembly"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo restores every part"), FVoxelAssetEditing::Fingerprint(Source->Data), StartHash);
	TestTrue(TEXT("One redo restores the assembly"), GEditor->RedoTransaction());
	TestEqual(TEXT("Redo restores all surfaces, weights and placement"), FVoxelAssetEditing::Fingerprint(Source->Data), AssemblyHash);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetTransferPackageTest, "WHFramework.VoxelAsset.Transfer.PackageRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetTransferPackageTest::RunTest(const FString& InParameters)
{
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelPackageTests");
	IFileManager& Files = IFileManager::Get();
	Files.MakeDirectory(*Directory, true);
	for (const EVoxelAssetRenderMode Mode : {EVoxelAssetRenderMode::Pixel, EVoxelAssetRenderMode::LowPoly})
	{
		const FString Unique = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelGeometryTests/Transfer_") + Unique));
		TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(Package, NAME_None, RF_Transactional));
		Source->InitializeNewAsset(Mode);
		const FString WholeDirectory = Directory / (Unique + TEXT("-Whole"));
		const FString PartDirectory = Directory / (Unique + TEXT("-Part"));
		const FString LegacyJson = Directory / (Unique + TEXT(".json"));
		const FString LegacyCompressed = Directory / (Unique + TEXT(".vxsnap"));
		ON_SCOPE_EXIT
		{
			for (const FString& Folder : {WholeDirectory, PartDirectory})
			{
				TArray<FString> Entries;
				Files.FindFiles(Entries, *(Folder / TEXT("*")), true, false);
				for (const FString& Entry : Entries)
				{
					Files.Delete(*(Folder / Entry));
				}
				Files.DeleteDirectory(*Folder, false, false);
			}
			Files.Delete(*LegacyJson);
			Files.Delete(*LegacyCompressed);
			Package->SetDirtyFlag(false);
		};
		FVoxelAssetPart& Part = Source->Data.Parts[0];
		const FGuid PartId = Part.Id;
		Part.LocalTransform = FTransform(FRotator(0, 30, 0), FVector(1, 2, 3));
		Part.PivotCm = FVector(1, 1, 1);
		Part.bSeparateMesh = true;
		const FGuid Palette = Source->Data.Palette[0].Id;
		FAnimationAuthoringBone& Bone = Source->Data.Bones.AddDefaulted_GetRef();
		Bone.Id = FGuid::NewGuid();
		Bone.Name = TEXT("Root");
		const FGuid BoneId = Bone.Id;
		FAnimationAuthoringClip& Clip = Source->Data.Clips.AddDefaulted_GetRef();
		Clip.Id = FGuid::NewGuid();
		Clip.Name = TEXT("LimbCheck");
		Clip.bIncludeInBuild = false;
		const FGuid HistoryId = FGuid::NewGuid();
		Source->History.AddDefaulted_GetRef().Id = HistoryId;
		Source->ThumbnailFraming.bUseCustomBounds = true;
		if (Mode == EVoxelAssetRenderMode::Pixel)
		{
			FVoxelAssetCell& Cell = Part.Cells.AddDefaulted_GetRef();
			Cell.Position = FIntVector(1, 0, 0);
			Cell.Palette = Palette;
			Cell.Weights.Add({BoneId, 1.0f});
		}
		else
		{
			Part.PolygonSurface.Palette = Palette;
			Part.PolygonSurface.Vertices.SetNum(3);
			Part.PolygonSurface.Vertices[0].Weights.Add({BoneId, 1.0f});
			Part.PolygonSurface.Vertices[1].PositionCm = FVector(2, 0, 0);
			Part.PolygonSurface.Vertices[2].PositionCm = FVector(0, 2, 0);
			Part.PolygonSurface.Indices = {0, 1, 2};
		}
		Source->Data.Name = TEXT("TransferFixture");
		const FString OriginalHash = FVoxelAssetEditing::Fingerprint(Source->Data);
		FString Error;
		if (!TestTrue(TEXT("Export a complete source package"), FVoxelAssetEditing::ExportTransferPackage(*Source, FGuid(), WholeDirectory, Error)) ||
			!TestTrue(TEXT("Export a selected part package"), FVoxelAssetEditing::ExportTransferPackage(*Source, PartId, PartDirectory, Error)) ||
			!TestTrue(TEXT("Create an old JSON fixture"), FVoxelAssetEditing::ExportJson(*Source, LegacyJson, Error)) ||
			!TestTrue(TEXT("Create an old compressed fixture"), FVoxelAssetEditing::ExportJson(*Source, LegacyCompressed, Error, true)))
		{
			AddError(Error);
			return false;
		}
		FString Manifest;
		TestTrue(TEXT("Read the fixed root manifest"), FFileHelper::LoadFileToString(Manifest, *(WholeDirectory / TEXT("manifest.json"))));
		TestFalse(TEXT("New packages omit generated build records"), Manifest.Contains(TEXT("LastBuild")));
		TestTrue(TEXT("Root metadata and part geometry references are distinct"),
			Manifest.Contains(TEXT("localTransform")) && Manifest.Contains(Mode == EVoxelAssetRenderMode::Pixel ? TEXT("\"voxels\"") : TEXT("\"surface\"")));
		if (Mode == EVoxelAssetRenderMode::LowPoly)
		{
			TestTrue(TEXT("Polygon weights are an independent payload"), Manifest.Contains(TEXT(".weights.json")));
		}

		const FVector DestinationOffset(8, -2, 17);
		Source->Data.Parts[0].LocalTransform.SetTranslation(DestinationOffset);
		Source->Data.Parts[0].Cells.Reset();
		Source->Data.Parts[0].PolygonSurface = FVoxelAssetPolygonSurface();
		if (!TestTrue(TEXT("Import a part package"), FVoxelAssetEditing::ImportTransferPackage(*Source, Source->Revision, PartDirectory, Error)))
		{
			AddError(Error);
			return false;
		}
		TestEqual(TEXT("A part package preserves destination placement"), Source->Data.Parts[0].LocalTransform.GetTranslation(), DestinationOffset);
		FVoxelAssetPart& Extra = Source->Data.Parts.AddDefaulted_GetRef();
		Extra.Id = FGuid::NewGuid();
		Extra.Name = TEXT("RemoveOnRestore");
		Source->Data.Name = TEXT("ChangesBeforeRestore");
		Source->Data.Clips.Reset();
		Source->History.Reset();
		Source->ThumbnailFraming.bUseCustomBounds = false;
		if (!TestTrue(TEXT("Restore the whole authored source"), FVoxelAssetEditing::ImportTransferPackage(*Source, Source->Revision, WholeDirectory, Error)))
		{
			AddError(Error);
			return false;
		}
		TestEqual(TEXT("Complete package restores source data without retaining extra parts"), FVoxelAssetEditing::Fingerprint(Source->Data), OriginalHash);
		TestTrue(TEXT("The animation Build exclusion is retained"), Source->Data.Clips.Num() == 1 && !Source->Data.Clips[0].bIncludeInBuild);
		TestTrue(TEXT("The authoring history is retained"), Source->History.Num() == 1 && Source->History[0].Id == HistoryId);
		TestTrue(TEXT("Thumbnail framing is restored"), Source->ThumbnailFraming.bUseCustomBounds);
		for (const FString& Legacy : {LegacyJson, LegacyCompressed})
		{
			Source->Data.Name = TEXT("ChangesBeforeLegacyImport");
			if (!TestTrue(TEXT("Read an old snapshot through the compatibility entry"), FVoxelAssetEditing::ImportTransferFile(*Source, Source->Revision, FGuid(), Legacy, Error)))
			{
				AddError(Error);
				return false;
			}
			TestEqual(TEXT("Legacy import keeps its original authoring data"), FVoxelAssetEditing::Fingerprint(Source->Data), OriginalHash);
		}
	}
	return true;
}

#endif
