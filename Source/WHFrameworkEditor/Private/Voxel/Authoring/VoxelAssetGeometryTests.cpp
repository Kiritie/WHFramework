#include "Voxel/Authoring/VoxelAssetGeometryTools.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Editor.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"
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
	LOD.Levels = {{0.5f, 0.4f}, {0.25f, 0.1f}};
	TestTrue(TEXT("Decreasing authored chain accepted"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.Levels[1].ScreenSize = 0.5f;
	TestFalse(TEXT("Increasing screen thresholds rejected"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.Levels[1].ScreenSize = 0.f;
	TestFalse(TEXT("Missing screen threshold rejected"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.Levels[1].ScreenSize = 0.1f;
	LOD.Levels[1].TriangleRatio = 0.5f;
	TestFalse(TEXT("Equal triangle ratios rejected"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	LOD.Levels[1].TriangleRatio = 0.25f;
	LOD.ExpectedInstances = 0;
	TestFalse(TEXT("Invalid instance budget rejected"), FVoxelAssetGeometryTools::ValidateLOD(LOD, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetLegacySurfaceTest, "WHFramework.VoxelAsset.Geometry.LegacySurfaceMigration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetLegacySurfaceTest::RunTest(const FString& InParameters)
{
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>());
	Source->InitializeNewAsset();
	FVoxelAssetPolygonSurface& Legacy = Source->Data.Parts[0].PolygonSurface;
	Legacy.Palette = Source->Data.Palette[0].Id;
	Legacy.Vertices.SetNum(3);
	Legacy.Vertices[1].PositionCm = FVector(2, 0, 0);
	Legacy.Vertices[2].PositionCm = FVector(0, 2, 0);
	Legacy.Indices = {0, 1, 2};
	const FString Before = FVoxelAssetEditing::Fingerprint(Source->Data);
	FString Error;
	FVoxelAssetMeshResult Mesh;
	TestFalse(TEXT("The old source cannot build an empty voxel mesh"), FVoxelAssetMesh::Build(Source->Data, Mesh, Error));
	TestTrue(TEXT("Validation identifies the migration destination"), Error.Contains(TEXT("Character Asset")));
	TestEqual(TEXT("Rejecting a legacy mesh preserves its source geometry"), FVoxelAssetEditing::Fingerprint(Source->Data), Before);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetTransferPackageTest, "WHFramework.VoxelAsset.Transfer.PackageRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetTransferPackageTest::RunTest(const FString& InParameters)
{
	const FString Directory = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelPackageTests");
	IFileManager& Files = IFileManager::Get();
	Files.MakeDirectory(*Directory, true);
	const FString Unique = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelGeometryTests/Transfer_") + Unique));
	TStrongObjectPtr<UVoxelAsset> Source(NewObject<UVoxelAsset>(Package, NAME_None, RF_Transactional));
	Source->InitializeNewAsset();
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
	FVoxelAssetCell& Cell = Part.Cells.AddDefaulted_GetRef();
	Cell.Position = FIntVector(1, 0, 0);
	Cell.Palette = Palette;
	Cell.Weights.Add({BoneId, 1.0f});
	Source->Data.Name = TEXT("TransferFixture");
	const FString OriginalBuildHash = FVoxelAssetBaker::SourceFingerprint(*Source);
	FVoxelAssetReference& Image = Source->Data.References.AddDefaulted_GetRef();
	Image.Id = FGuid::NewGuid();
	Image.LocalTransform.SetTranslation(FVector(2, 4, 8));
	Image.SizeCm = FVector2D(40, 20);
	Image.bVisible = false;
	Image.EmbeddedTexture.Name = TEXT("ReferenceFixture");
	Image.EmbeddedTexture.Format = TSF_BGRA8;
	Image.EmbeddedTexture.Width = 2;
	Image.EmbeddedTexture.Height = 1;
	Image.EmbeddedTexture.Pixels = {0, 32, 64, 255, 128, 160, 192, 255};
	TestEqual(TEXT("Embedded reference images do not stale built products"), FVoxelAssetBaker::SourceFingerprint(*Source), OriginalBuildHash);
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
	TestTrue(TEXT("The manifest points to a separate reference image file"), Manifest.Contains(TEXT("Images.json")));
	TestTrue(TEXT("Reference images are present in the complete package"), Files.FileExists(*(WholeDirectory / TEXT("Images.json"))));
	TestFalse(TEXT("A part package does not include reference images"), Files.FileExists(*(PartDirectory / TEXT("Images.json"))));
	TestTrue(TEXT("Root metadata and part geometry references are distinct"),
		Manifest.Contains(TEXT("localTransform")) && Manifest.Contains(TEXT("\"voxels\"")));

	const FVector DestinationOffset(8, -2, 17);
	Source->Data.Parts[0].LocalTransform.SetTranslation(DestinationOffset);
	Source->Data.Parts[0].Cells.Reset();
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
	Source->Data.References.Reset();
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
		if (!TestTrue(TEXT("Read an old snapshot through the compatibility entry"), FVoxelAssetEditing::ImportTransferFile(*Source, Source->Revision, Legacy, Error)))
		{
			AddError(Error);
			return false;
		}
		TestEqual(TEXT("Legacy import keeps its original authoring data"), FVoxelAssetEditing::Fingerprint(Source->Data), OriginalHash);
	}
	return true;
}

#endif
