#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationQuery.h"
#include "Voxel/Generation/Ecology/VoxelEcology.h"
#include "Voxel/Rendering/VoxelHeightfieldMesher.h"
#include "Voxel/Rendering/VoxelHeightfieldPageBuild.h"
#include "Voxel/Rendering/VoxelHeightfieldPageMesh.h"
#include "Voxel/Rendering/VoxelMeshClipper.h"
#include "Voxel/Rendering/VoxelMacroTerrain.h"
#include "Voxel/Rendering/VoxelSurfaceProxy.h"
#include "Voxel/Rendering/VoxelWaterView.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Rendering/VoxelViewManager.h"
#include "Voxel/Tests/VoxelTestUtilities.h"

namespace
{
	class FVoxelTestOverlaySource final : public IVoxelOverlaySource
	{
	public:
		virtual bool VisitModifiedOverlays(const FVoxelGenerationBounds& InBounds,
			TFunctionRef<bool(const FIntVector&, const FVoxelOverlaySnapshot&)> InVisit,
			FString& OutError, const TAtomic<bool>* InCancel = nullptr) const override
		{
			OutError.Reset();
			for (const auto& Pair : Overlays)
			{
				if (InCancel && InCancel->Load())
				{
					OutError = TEXT("Canceled");
					return false;
				}
				const FVoxelGenerationBounds Bounds{Pair.Key * VoxelBlock::Size, (Pair.Key + FIntVector(1)) * VoxelBlock::Size};
				if (Bounds.Intersects(InBounds) && !InVisit(Pair.Key, Pair.Value)) return false;
			}
			return true;
		}

		virtual bool EnumerateModifiedSections(
			const FVoxelGenerationBounds& InBounds,
			TArray<FIntVector>& OutSections,
			const TAtomic<bool>* InCancel = nullptr) const override
		{
			for (const TPair<FIntVector, FVoxelOverlaySnapshot>& Pair : Overlays)
			{
				if (InCancel && InCancel->Load())
				{
					OutSections.Reset();
					return false;
				}
				const FVoxelGenerationBounds SectionBounds{
					Pair.Key * VoxelBlock::Size,
					(Pair.Key + FIntVector(1)) * VoxelBlock::Size
				};
				if (SectionBounds.Intersects(InBounds))
				{
					OutSections.Add(Pair.Key);
				}
			}
			return true;
		}

		virtual bool ReadOverlay(
			const FIntVector& InSection,
			FVoxelOverlaySnapshot& OutOverlay) const override
		{
			const FVoxelOverlaySnapshot* Found = Overlays.Find(InSection);
			if (!Found)
			{
				return false;
			}
			OutOverlay = *Found;
			return true;
		}

		void Set(const FIntVector& InPosition, const FVoxelBlockState InState)
		{
			const FIntVector Section(
				VoxelGeneration::FloorDivide(InPosition.X, VoxelBlock::Size),
				VoxelGeneration::FloorDivide(InPosition.Y, VoxelBlock::Size),
				VoxelGeneration::FloorDivide(InPosition.Z, VoxelBlock::Size));
			auto PositiveMod = [](const int32 InValue)
			{
				const int32 Value = InValue % VoxelBlock::Size;
				return Value < 0 ? Value + VoxelBlock::Size : Value;
			};
			const int32 Index =
				PositiveMod(InPosition.X) +
				PositiveMod(InPosition.Y) * VoxelBlock::Size +
				PositiveMod(InPosition.Z) * VoxelBlock::Size * VoxelBlock::Size;
			FVoxelOverlaySnapshot& Overlay = Overlays.FindOrAdd(Section);
			Overlay.Section = Section;
			Overlay.Revision = 1;
			Overlay.Blocks.Add(Index, InState);
		}

	private:
		TMap<FIntVector, FVoxelOverlaySnapshot> Overlays;
	};
}


namespace
{
	FVoxelTerrainGeometry FixtureGeometry(const FVoxelSurfaceTileKey& Key, int32 Step)
	{
		return {{EVoxelTerrainRepresentation::Surface, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0), Key.Level}, Step, -128, 4096, 17, 23};
	}
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelKnownEmptyMeshTest,
	"WHFramework.Voxel.Rendering.KnownEmptyMesh", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelKnownEmptyMeshTest::RunTest(const FString& Parameters)
{
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[1].Shape = EVoxelShapeKind::FullCube;
	Registry.Definitions[1].bOccludes = true;
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Blocks.Init(0, VoxelBlock::Volume);
	TestTrue(TEXT("Air is ready without any neighbor data or mesh task"), FVoxelSectionMesher::IsKnownEmpty(Snapshot, Registry));
	const uint32 Solid = FVoxelBlockState(1, 0).Pack();
	Snapshot.Blocks.Init(Solid, VoxelBlock::Volume);
	TestFalse(TEXT("Unknown boundaries cannot prove solid geometry is enclosed"), FVoxelSectionMesher::IsKnownEmpty(Snapshot, Registry));
	for (int32 Face = 0; Face < 6; ++Face)
	{
		Snapshot.Known[Face] = true;
		Snapshot.Halo[Face].Init(Solid, VoxelBlock::FaceArea);
	}
	TestTrue(TEXT("Fully enclosed solid is ready without meshing"), FVoxelSectionMesher::IsKnownEmpty(Snapshot, Registry));
	for (int32 Face = 0; Face < 6; ++Face)
	{
		Snapshot.Halo[Face][17] = 0;
		TestFalse(TEXT("An exposed face in every direction requires geometry"), FVoxelSectionMesher::IsKnownEmpty(Snapshot, Registry));
		Snapshot.Halo[Face][17] = Solid;
	}
	Snapshot.Blocks[2048] = 0;
	TestFalse(TEXT("An internal cavity must not be discarded"), FVoxelSectionMesher::IsKnownEmpty(Snapshot, Registry));
	Snapshot.Blocks[2048] = Solid;
	Registry.Definitions[1].bOccludes = false;
	TestFalse(TEXT("Nonoccluding materials still require meshing"), FVoxelSectionMesher::IsKnownEmpty(Snapshot, Registry));
	return true;
}

namespace
{
	TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> MakeSurfaceRegistry()
	{
		FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
		for (FVoxelRuntimeDefinition& Definition : Registry.Definitions)
		{
			Definition.bSolid = Definition.TypeId != 0 && Definition.TypeId != 6 && Definition.TypeId != 7;
		}
		return MakeShared<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe>(MoveTemp(Registry));
	}

	bool BuildSurfaceForTest(const FVoxelSurfaceProxyBuilder& Builder, const FVoxelSurfaceTileKey& Key,
		FVoxelSurfaceTileData& Data, FString& Error, const FVoxelTerrainGeometry& Geometry)
	{
		const double Deadline = FPlatformTime::Seconds() + 30.0;
		do
		{
			Error.Reset();
			if (Builder.Build(Key, Data, Error, nullptr, nullptr, nullptr, Geometry)) return true;
			if (!Error.StartsWith(TEXT("YieldedImmediate:"))) return false;
		}
		while (FPlatformTime::Seconds() < Deadline);
		Error = FString::Printf(TEXT("Surface test timed out while continuing generation: %s"), *Error);
		return false;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelMeshCoverageClipTest,
	"WHFramework.Voxel.Rendering.CoverageClip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMeshCoverageClipTest::RunTest(const FString& InParameters)
{
	const auto Config = VoxelTest::MakeGenerationConfig();
	const auto Registry = VoxelTest::MakeRegistry();
	const TArray<int32> Heights = { 10, 10, 10, 10 };
	const TArray<FVoxelBlockState> Materials = { FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0) };
	FVoxelSectionMeshResult Source;
	FString Error;
	if (!TestTrue(TEXT("Coarse test surface builds"), FVoxelHeightfieldMesher::BuildBlockyTerrain(
		2, 8, Heights, Materials, *Config, *Registry, Source, Error))) return false;
	Source.Batches[0].MaterialVariant = 2;
	FVoxelSectionMeshResult Unclipped;
	VoxelMeshClipper::Subtract(Source, {}, Unclipped);
	for (int32 BatchIndex = 0; BatchIndex < Source.Batches.Num(); ++BatchIndex)
	{
		TestEqual(TEXT("Unchanged triangles retain shared vertices"),
			Unclipped.Batches[BatchIndex].Mesh.Vertices.Num(), Source.Batches[BatchIndex].Mesh.Vertices.Num());
		TestEqual(TEXT("Clipping preserves the material variant"),
			Unclipped.Batches[BatchIndex].MaterialVariant, Source.Batches[BatchIndex].MaterialVariant);
	}
	TArray<FBox> Boxes = { FBox(FVector(2, 2, -100), FVector(6, 6, 100)) };
	auto Check = [this, &Source, &Boxes](const double ExpectedArea)
	{
		FVoxelSectionMeshResult Clipped;
		VoxelMeshClipper::Subtract(Source, Boxes, Clipped);
		double Area = 0.0;
		for (const FVoxelRenderBatch& Batch : Clipped.Batches)
		{
			const FVoxelMeshBuffers& Mesh = Batch.Mesh;
			TestTrue(TEXT("Clipped mesh attributes remain valid"), Mesh.Validate());
			for (int32 Index = 0; Index < Mesh.Vertices.Num(); ++Index)
			{
				TestTrue(TEXT("Clipping preserves the coarse face texture mapping"),
					Mesh.UV0[Index].Equals(FVector2D(Mesh.Vertices[Index].X, Mesh.Vertices[Index].Y) / 4.0));
			}
			for (int32 Triangle = 0; Triangle < Mesh.Triangles.Num(); Triangle += 3)
			{
				const FVector& A = Mesh.Vertices[Mesh.Triangles[Triangle]];
				const FVector& B = Mesh.Vertices[Mesh.Triangles[Triangle + 1]];
				const FVector& C = Mesh.Vertices[Mesh.Triangles[Triangle + 2]];
				Area += FVector::CrossProduct(B - A, C - A).Size() * 0.5;
				for (const FBox& Box : Boxes)
				{
					TestFalse(TEXT("No retained triangle lies in finer coverage"), Box.IsInside((A + B + C) / 3.0));
				}
			}
		}
		TestTrue(TEXT("Only covered area is removed, remainder has no holes"), FMath::IsNearlyEqual(Area, ExpectedArea));
	};
	Check(48.0);
	Boxes.Add(FBox(FVector(4, 0, -100), FVector(8, 8, 100)));
	Check(24.0);
	Boxes = { FBox(FVector(0, 0, -100), FVector(8, 8, 100)) };
	Check(0.0);
	Boxes.Reset();
	Check(64.0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelCoverageResultBudgetTest,
	"WHFramework.Voxel.Rendering.CoverageResultBudget",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCoverageResultBudgetTest::RunTest(const FString& InParameters)
{
	const auto Source = MakeShared<FVoxelSectionMeshResult, ESPMode::ThreadSafe>();
	Source->Batches.AddDefaulted_GetRef().Mesh.Vertices.SetNum(4096);
	const auto Payload = MakeShared<FVoxelViewCoverageResult, ESPMode::ThreadSafe>();
	Payload->Meshes.Add(Source);
	FVoxelTaskResult Result;
	Result.CustomPayload = Payload;
	TestTrue(TEXT("Reusing a large mesh fits the publisher's minimum task reservation"), Result.ResultBytes() <= 1024);
	const uint64 SharedBytes = Result.ResultBytes();
	Payload->OwnedMeshBytes = Source->Bytes();
	TestEqual(TEXT("Newly clipped geometry is charged to the scheduler result budget"),
		Result.ResultBytes(), SharedBytes + Source->Bytes());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelEmptyRepresentationReadinessTest,
	"WHFramework.Voxel.Rendering.EmptyRepresentationReadiness",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelEmptyRepresentationReadinessTest::RunTest(const FString& InParameters)
{
	FVoxelPrimaryFineReadiness State;
	State.Required = 2;
	State.Ready = 2;
	TestFalse(TEXT("Mesh data alone does not complete presentation"), State.IsComplete());
	State.Presented = 1;
	State.Renderable = 1;
	TestFalse(TEXT("A visible neighbour does not hide an unfinished replacement"), State.IsComplete());
	State.Presented = 2;
	State.Renderable = 0;
	TestTrue(TEXT("Successfully committed empty regions complete readiness"), State.IsComplete());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelUnknownBoundaryTest,
	"WHFramework.Voxel.Rendering.UnknownBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelUnknownBoundaryTest::RunTest(const FString& InParameters)
{
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[1].bSolid = true;
	Registry.Definitions[1].bOccludes = true;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Blocks.Init(FVoxelBlockState(1, 0).Pack(), 4096);
	auto CountTriangles = [this, &Registry, &Shapes, &Snapshot]()
	{
		FVoxelSectionMeshResult Mesh;
		TestTrue(TEXT("Boundary test mesh builds"), FVoxelSectionMesher::Build(Snapshot, Registry, Shapes, Mesh));
		int32 Count = 0;
		for (const FVoxelRenderBatch& Batch : Mesh.Batches) Count += Batch.Mesh.Triangles.Num() / 3;
		return Count;
	};
	TestEqual(TEXT("Unknown neighbours do not produce an enclosing box"), CountTriangles(), 0);
	Snapshot.Known[4] = true;
	Snapshot.Halo[4].Init(0, 256);
	TestEqual(TEXT("Only the confirmed air side is rendered"), CountTriangles(), 2);
	Snapshot.Halo[4].Init(FVoxelBlockState(1, 0).Pack(), 256);
	TestEqual(TEXT("Confirmed solid neighbour suppresses the shared face"), CountTriangles(), 0);
	Snapshot.Blocks[8 + 8 * 16 + 8 * 256] = 0;
	TestEqual(TEXT("Known internal air cavity still renders its six sides"), CountTriangles(), 12);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPrefabCustomModelTest, "WHFramework.Voxel.Rendering.PrefabCustomModel", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPrefabCustomModelTest::RunTest(const FString& InParameters)
{
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	FVoxelRuntimeDefinition& Definition = Registry.Definitions[1];
	Definition.Shape = EVoxelShapeKind::Custom;
	Definition.ModelOffsetCm = FVector(0, 0, 5);
	Definition.WorldRenderMesh = FSoftObjectPath(TEXT("/Engine/BasicShapes/Cube.Cube"));
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Blocks.Init(0, 4096);
	Snapshot.Blocks[0] = FVoxelBlockState(1, 0).Pack();
	for (int32 Face = 0; Face < 6; ++Face)
	{
		Snapshot.Known[Face] = true;
		Snapshot.Halo[Face].Init(0, 256);
	}
	FVoxelSectionMeshResult Mesh;
	if (!TestTrue(TEXT("Custom prefab model builds"), FVoxelSectionMesher::Build(Snapshot, Registry, Shapes, Mesh,
		nullptr, 1.0, FIntVector::ZeroValue, 0, false, nullptr, 20.0))) return false;
	TestEqual(TEXT("Shared static mesh instance"), Mesh.WorldModelInstances.Num(), 1);
	TestEqual(TEXT("No custom terrain triangles"), Mesh.Batches.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCoarseCustomSampleTest, "WHFramework.Voxel.Rendering.CoarseCustomSample", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCoarseCustomSampleTest::RunTest(const FString& InParameters)
{
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[1].Shape = EVoxelShapeKind::Custom;
	Registry.Definitions[1].bSolid = true;
	Registry.Definitions[1].bOccludes = true;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Blocks.Init(0, 4096);
	Snapshot.Blocks[0] = FVoxelBlockState(1, 0).Pack();
	Snapshot.Blocks[1] = FVoxelBlockState(1, 0).Pack();
	for (int32 Face = 0; Face < 6; ++Face)
	{
		Snapshot.Known[Face] = true;
		Snapshot.Halo[Face].Init(0, 256);
	}
	FVoxelSectionMeshResult Mesh;
	if (!TestTrue(TEXT("Coarse samples build"), FVoxelSectionMesher::Build(Snapshot, Registry, Shapes, Mesh,
		nullptr, 1.0, FIntVector::ZeroValue, 0, false, nullptr, 0.0, true))) return false;
	int32 Triangles = 0;
	for (const FVoxelRenderBatch& Batch : Mesh.Batches) Triangles += Batch.Mesh.Triangles.Num() / 3;
	TestEqual(TEXT("Solid coarse samples merge into one outer box"), Triangles, 12);
	Registry.Definitions[1].bSolid = false;
	FVoxelSectionMeshResult Decoration;
	if (!TestTrue(TEXT("Non-solid coarse samples build"), FVoxelSectionMesher::Build(Snapshot, Registry, Shapes, Decoration,
		nullptr, 1.0, FIntVector::ZeroValue, 0, false, nullptr, 0.0, true))) return false;
	TestEqual(TEXT("Non-solid decoration does not become an opaque coarse cube"), Decoration.TriangleCount, uint64(0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCoarseTextureScaleTest, "WHFramework.Voxel.Rendering.CoarseTextureScale", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCoarseTextureScaleTest::RunTest(const FString& InParameters)
{
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[1].bSolid = true;
	Registry.Definitions[1].bOccludes = true;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Blocks.Init(FVoxelBlockState(1, 0).Pack(), 4096);
	for (int32 Face = 0; Face < 6; ++Face)
	{
		Snapshot.Known[Face] = true;
		Snapshot.Halo[Face].Init(0, 256);
	}
	FVoxelSectionMeshResult Fine;
	FVoxelSectionMeshResult Coarse;
	TestTrue(TEXT("Fine mesh builds"), FVoxelSectionMesher::Build(Snapshot, Registry, Shapes, Fine));
	TestTrue(TEXT("Coarse mesh builds"), FVoxelSectionMesher::Build(Snapshot, Registry, Shapes, Coarse, nullptr, 8.0 / VoxelViewLod::TexturePeriodCells(8, 4.0)));
	bool bFineRepeats = false;
	for (const FVoxelRenderBatch& Batch : Fine.Batches)
	{
		for (const FVector2D& UV : Batch.Mesh.UV0)
		{
			bFineRepeats |= UV.X > 1.0 || UV.Y > 1.0;
		}
	}
	TestTrue(TEXT("Fine mesh retains per-cell texture detail"), bFineRepeats);
	for (const FVoxelRenderBatch& Batch : Coarse.Batches)
	{
		for (const FVector2D& UV : Batch.Mesh.UV0)
		{
			TestTrue(TEXT("Coarse texture period is bounded rather than stretched across the merged face"), UV.X >= 0.0 && UV.X <= 32.0 && UV.Y >= 0.0 && UV.Y <= 32.0);
		}
	}
	TestEqual(TEXT("Greedy merge preserves per-cell UV extent"), Coarse.Batches[0].Mesh.UV0[1].Size(), Fine.Batches[0].Mesh.UV0[1].Size() * 2.0);
	TestEqual(TEXT("LOD step four uses one tile per coarse cell"), VoxelViewLod::TexturePeriodCells(4, 4.0), 4.0);
	TestEqual(TEXT("Very coarse geometry cannot increase texture stretching"), VoxelViewLod::TexturePeriodCells(256, 4.0), 4.0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelSurfaceTreeOwnershipTest,
	"WHFramework.Voxel.Rendering.SurfaceTreeOwnership",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSurfaceTreeOwnershipTest::RunTest(const FString& InParameters)
{
	FVoxelGenerationRuntimeConfig MutableConfig = *VoxelTest::MakeGenerationConfig();
	FVoxelGenerationRecipe Recipe = *MutableConfig.Recipe;
	Recipe.Settings.SeaLevel = -64;
	Recipe.Settings.RiverSourceAccumulation = 1000000;
	Recipe.Settings.Ecology.Tree.bEnabled = true;
	Recipe.Settings.Ecology.Tree.Spacing = 4;
	Recipe.Settings.Ecology.Tree.ChancePermille = 1000;
	Recipe.Settings.Ecology.Tree.MinHeight = 8;
	Recipe.Settings.Ecology.Tree.MaxHeight = 8;
	Recipe.Settings.Ecology.Tree.CrownRadius = 2;
	Recipe.Settings.Ecology.Tree.MaxSlopePermille = 10000;
	Recipe.Settings.Ecology.Tree.Temperature = {-32768, 32767};
	Recipe.Settings.Ecology.Tree.Moisture = {-32768, 32767};
	Recipe.Settings.Ecology.Tree.bAllowNearWater = true;
	Recipe.Ecology.TreeTrunk = 8;
	Recipe.Ecology.TreeLeaves = 9;
	MutableConfig.Recipe = MakeShared<const FVoxelGenerationRecipe, ESPMode::ThreadSafe>(MoveTemp(Recipe));
	const TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config =
		MakeShared<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe>(MoveTemp(MutableConfig));
	const auto Cache = MakeShared<FVoxelGenerationPlanCache, ESPMode::ThreadSafe>();
	FVoxelGenerationQuery Query;
	FString Error;
	if (!TestTrue(TEXT("Tree test query creates"),
		FVoxelGenerationQuery::Create(Config, Cache, Query, Error))) return false;
	const FVoxelEcologyGenerator Ecology(Config->Recipe.ToSharedRef());
	int32 EmittedBeforeStop = 0;
	const bool bFinishedEmission = Ecology.EmitTree(FIntVector(0, 0, 0), 8, 2, FVoxelTreeSpecies(), FVoxelStableId(),
		[&EmittedBeforeStop](const FVoxelEcologyPlanWrite&)
		{
			++EmittedBeforeStop;
			return false;
		});
	TestFalse(TEXT("Tree emission reports a stopped visitor"), bFinishedEmission);
	TestEqual(TEXT("Stopped tree emission does not continue producing cells"), EmittedBeforeStop, 1);
	auto SampleColumn = [&Query, &Error](const FIntVector& Position,
		FVoxelColumnSample& Column)
	{
		return Query.SampleEnvironmentColumn(Position.X, Position.Y, Column, Error);
	};
	auto SampleBase = [&SampleColumn, &Config](const FIntVector& Position,
		uint32& Symbol)
	{
		FVoxelColumnSample Column;
		if (!SampleColumn(Position, Column)) return false;
		Symbol = Position.Z <= Column.SurfaceZ ?
			Config->Recipe->Palette.Stone : Config->Recipe->Palette.Air;
		return true;
	};
	int32 Candidates = 0;
	int32 Accepted = 0;
	FIntVector FirstAnchor = FIntVector::ZeroValue;
	FVoxelStableId FirstTreeId;
	Ecology.EnumerateTrees({FIntVector(0, 0, -64), FIntVector(32, 32, 128)},
		SampleColumn,
		[&SampleBase](const FIntVector& Position, const FVoxelColumnSample&, uint32& Symbol)
		{
			return SampleBase(Position, Symbol);
		},
		[&FirstAnchor, &FirstTreeId](const FIntVector& Anchor, const int32 Height,
			const FVoxelStableId Id, const FVoxelColumnSample&)
		{
			if (!FirstTreeId.IsValid())
			{
				FirstAnchor = Anchor;
				FirstTreeId = Id;
			}
		}, Candidates, Accepted);
	if (!TestTrue(TEXT("Tree planner accepts candidates"), Accepted > 0)) return false;
	const FVoxelGenerationBounds OwnershipBounds{
		FirstAnchor, FirstAnchor + FIntVector(1, 1, 8)
	};
	if (!TestTrue(TEXT("Tree ownership query prepares"), Query.Prepare(OwnershipBounds, Error))) return false;
	const FVoxelGenerationPipeline OwnershipPipeline(Config, Cache);
	TArray<FIntVector> OwnershipPositions;
	for (int32 Z = 0; Z < 8; ++Z) OwnershipPositions.Add(FirstAnchor + FIntVector(0, 0, Z));
	TMap<FIntVector, FVoxelStableId> BatchOwners;
	TMap<FIntVector, FVoxelBlockState> BatchBlocks;
	if (!TestTrue(TEXT("Tree ownership batch resolves"), OwnershipPipeline.VisitNaturalEcologyOwners(
		OwnershipBounds, OwnershipPositions,
		[&BatchOwners, &BatchBlocks](const FIntVector& Position, const FVoxelBlockState& Block, const FVoxelStableId& Owner, EVoxelEcologySourceKind, FString&)
		{
			BatchOwners.Add(Position, Owner);
			BatchBlocks.Add(Position, Block);
			return true;
		}, Error))) return false;
	bool bFoundOwnedCell = false;
	for (int32 Z = 0; Z < 8; ++Z)
	{
		const FIntVector Position = FirstAnchor + FIntVector(0, 0, Z);
		uint32 Symbol = 0;
		uint32 TracedSymbol = 0;
		bool bOwned = false;
		if (!TestTrue(TEXT("Natural symbol samples"), Query.SampleSymbol(Position, Symbol, Error)) ||
			!TestTrue(TEXT("Natural ownership samples"), Query.SampleEcologyOwnership(Position, FirstTreeId, TracedSymbol, bOwned, Error))) return false;
		TestEqual(TEXT("Ownership query preserves the generated symbol"), TracedSymbol, Symbol);
		FVoxelStableId ResolvedOwner;
		EVoxelEcologySourceKind SourceKind = EVoxelEcologySourceKind::None;
		uint32 ResolvedSymbol = 0;
		if (!TestTrue(TEXT("Natural owner resolves without a candidate"), Query.SampleEcologyOwner(Position, ResolvedSymbol, ResolvedOwner, Error, &SourceKind))) return false;
		if (bOwned) TestTrue(TEXT("Tree ownership is distinguished from other ecology"), SourceKind == EVoxelEcologySourceKind::Tree);
		TestEqual(TEXT("Resolved owner preserves the generated symbol"), ResolvedSymbol, Symbol);
		TestTrue(TEXT("Owner resolution agrees with the identity query"), (ResolvedOwner == FirstTreeId) == bOwned);
		FVoxelBlockState ExpectedBlock;
		if (!TestTrue(TEXT("Natural symbol converts to a runtime block"), Config->ToRuntime(Symbol, ExpectedBlock))) return false;
		TestTrue(TEXT("Batch preserves natural owner and state"), BatchOwners.FindChecked(Position) == ResolvedOwner &&
			BatchBlocks.FindChecked(Position) == ExpectedBlock);
		bFoundOwnedCell |= bOwned;
		bool bWrongOwner = true;
		FVoxelStableId WrongId = FirstTreeId;
		WrongId.Low ^= 1;
		if (!TestTrue(TEXT("Other owner samples"), Query.SampleEcologyOwnership(Position, WrongId, TracedSymbol, bWrongOwner, Error))) return false;
		TestFalse(TEXT("A different identity cannot own this tree cell"), bWrongOwner);
	}
	TestTrue(TEXT("Generated tree has an owned trunk cell"), bFoundOwnedCell);
	const TSharedRef<FVoxelGenerationPipeline, ESPMode::ThreadSafe> SurfaceGenerator =
		MakeShared<FVoxelGenerationPipeline, ESPMode::ThreadSafe>(Config, Cache);
	FVoxelTestOverlaySource NoSurfaceEdits;
	const FVoxelSurfaceProxyBuilder SurfaceBuilder(SurfaceGenerator, Config,
		Config->Recipe->Settings, NoSurfaceEdits, MakeSurfaceRegistry());
	FVoxelSurfaceTileData SurfaceTrees;
	if (!TestTrue(TEXT("Distant tree surface builds"),
		SurfaceBuilder.Build({FIntPoint::ZeroValue, 1}, SurfaceTrees, Error, nullptr, nullptr, nullptr, FixtureGeometry(FVoxelSurfaceTileKey{FIntPoint::ZeroValue, 1}, 1)))) return false;
	bool bTrunkOwned = false;
	bool bCrownOwned = false;
	const FIntPoint TileMin = SurfaceTrees.Key.Coordinate * SurfaceTrees.GetTileSide();
	const FIntPoint TileMax = TileMin + FIntPoint(
		SurfaceTrees.GetTileSide(), SurfaceTrees.GetTileSide());
	for (const FVoxelDistantCell& Cell : SurfaceTrees.DistantCells)
	{
		if (!TestTrue(TEXT("Distant cell stays inside its owner tile"),
			Cell.Min.X >= TileMin.X && Cell.Min.Y >= TileMin.Y &&
			Cell.Max.X <= TileMax.X && Cell.Max.Y <= TileMax.Y)) return false;
		if (Cell.SourceTreeId != FirstTreeId) continue;
		bTrunkOwned |= Cell.State.TypeId == 8;
		bCrownOwned |= Cell.State.TypeId == 9;
	}
	TestTrue(TEXT("Distant trunk preserves ecology tree identity"), bTrunkOwned);
	TestTrue(TEXT("Distant crown preserves the same ecology tree identity"), bCrownOwned);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelWaterViewTest,
	"WHFramework.Voxel.Rendering.WaterView",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterViewTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelSurfaceTileData Surface;
	Surface.Side = 2;
	Surface.Step = 4;
	Surface.Revision = 9;
	Surface.GroundZ = { 4, 8, 7, 0 };
	Surface.WaterZ = { 7, 8, 9, MIN_int32 };
	Surface.Flags = { VoxelSurface_River, VoxelSurface_Lake, VoxelSurface_Ocean, 0 };
	FVoxelWaterSurfaceTileData Water;
	FString Error;
	const FVoxelWaterViewBuilder Builder;
	TestTrue(TEXT("Water tile builds"), Builder.Build(Surface, Water, Error));
	TestEqual(TEXT("One-cell river is preserved"), Water.WaterZ[0], 7);
	TestEqual(TEXT("River kind"), Water.WaterKind[0], uint8(EVoxelWaterKind::River));
	TestEqual(TEXT("Lake kind"), Water.WaterKind[1], uint8(EVoxelWaterKind::Lake));
	TestEqual(TEXT("Ocean kind"), Water.WaterKind[2], uint8(EVoxelWaterKind::Ocean));
	TestEqual(TEXT("Dry cell kind"), Water.WaterKind[3], uint8(EVoxelWaterKind::None));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelSurfaceDistantEditsTest,
	"WHFramework.Voxel.Rendering.SurfaceDistantEdits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSurfaceDistantEditsTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const auto Config = VoxelTest::MakeGenerationConfig();
	const auto Generator = VoxelTest::MakeGenerator();
	FVoxelGenerationSettings Settings = Config->Recipe->Settings;
	Settings.MaxZ = 512;
	FVoxelTestOverlaySource Overlay;
	const FVoxelSurfaceProxyBuilder Builder(Generator, Config, Settings, Overlay, MakeSurfaceRegistry());
	const FVoxelSurfaceTileKey Key{FIntPoint::ZeroValue, 5};
	const FVoxelTerrainGeometry Geometry{{EVoxelTerrainRepresentation::Surface, FIntVector::ZeroValue, Key.Level}, 16, Settings.MinZ, Settings.MaxZ, 17, 23};
	FString Error;
	FVoxelSurfaceTileData Natural;
	if (!BuildSurfaceForTest(Builder, Key, Natural, Error, Geometry)) { AddError(FString::Printf(TEXT("Coarse surface build failed: %s"), *Error)); return false; }
	const int32 BaseZ = (VoxelGeneration::FloorDivide(Natural.GroundZ[0] + 31, 16) + 1) * 16;
	Overlay.Set(FIntVector(0, 0, BaseZ), FVoxelBlockState(1, 0));
	FVoxelSurfaceTileData Tiny;
	if (!TestTrue(TEXT("Small player edit builds"), BuildSurfaceForTest(Builder, Key, Tiny, Error, Geometry))) return false;
	TestEqual(TEXT("Subcell edit does not create a distant block"), Tiny.DistantCells.Num(), Natural.DistantCells.Num());
	for (int32 Z = 1; Z < 16; ++Z)
	{
		Overlay.Set(FIntVector(0, 0, BaseZ + Z), FVoxelBlockState(1, 0));
	}
	FVoxelSurfaceTileData Built;
	if (!TestTrue(TEXT("Visible player construction builds"), BuildSurfaceForTest(Builder, Key, Built, Error, Geometry))) return false;
	bool bFound = false;
	for (const FVoxelDistantCell& Cell : Built.DistantCells)
	{
		bFound |= Cell.Min == FIntVector(0, 0, BaseZ) &&
			Cell.Max == FIntVector(1, 1, BaseZ + 16) && Cell.State == FVoxelBlockState(1, 0);
	}
	TestTrue(TEXT("Distant construction keeps its actual dimensions"), bFound);
	for (int32 X = 8; X < 32; ++X)
	{
		Overlay.Set(FIntVector(X, 4, BaseZ + 32), FVoxelBlockState(1, 0));
	}
	FVoxelSurfaceTileData CrossBoundary;
	if (!TestTrue(TEXT("Cross-boundary construction builds"),
		BuildSurfaceForTest(Builder, Key, CrossBoundary, Error, Geometry))) return false;
	bool bShowsShortEdge = false;
	for (const FVoxelDistantCell& Cell : CrossBoundary.DistantCells)
	{
		bShowsShortEdge |= Cell.Min == FIntVector(8, 4, BaseZ + 32) &&
			Cell.Max.X > 16 && Cell.Max.Y == 5 &&
			Cell.Max.Z == BaseZ + 33 &&
			Cell.State == FVoxelBlockState(1, 0);
	}
	TestTrue(TEXT("A large connected construction retains the segment across a coarse-cell boundary"),
		bShowsShortEdge);
	for (int32 Z = 0; Z < 16; ++Z)
	{
		Overlay.Set(FIntVector(0, 0, BaseZ + Z), FVoxelBlockState());
	}
	FVoxelSurfaceTileData Removed;
	if (!TestTrue(TEXT("Destroyed construction builds"),
		BuildSurfaceForTest(Builder, Key, Removed, Error, Geometry))) return false;
	bool bRetainsDestroyedColumn = false;
	for (const FVoxelDistantCell& Cell : Removed.DistantCells)
	{
		bRetainsDestroyedColumn |= Cell.Min == FIntVector(0, 0, BaseZ) &&
			Cell.Max == FIntVector(1, 1, BaseZ + 16);
	}
	TestFalse(TEXT("Destroyed player construction is absent from distant representation"),
		bRetainsDestroyedColumn);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelSurfaceProxyOverlayTest,
	"WHFramework.Voxel.Rendering.SurfaceOverlay",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSurfaceProxyOverlayTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config =
		VoxelTest::MakeGenerationConfig();
	const TSharedRef<FVoxelGenerationPipeline, ESPMode::ThreadSafe> Generator = VoxelTest::MakeGenerator();
	FVoxelGenerationSettings SurfaceSettings = Config->Recipe->Settings;
	SurfaceSettings.MaxZ = 512;
	FVoxelTestOverlaySource Overlay;
	FVoxelSurfaceProxyBuilder Builder(Generator, Config, SurfaceSettings, Overlay, MakeSurfaceRegistry());
	const FVoxelSurfaceTileKey Key{ FIntPoint::ZeroValue, 0 };
	FVoxelSurfaceTileData Natural;
	FString Error;
	if (!BuildSurfaceForTest(Builder, Key, Natural, Error, FixtureGeometry(Key, 1))) { AddError(FString::Printf(TEXT("Natural surface build failed: %s"), *Error)); return false; }
	const int32 NaturalGround = Natural.GroundZ[0];
	Overlay.Set(FIntVector(-1, 0, NaturalGround + 1), FVoxelBlockState());
	FVoxelSurfaceTileData BorderEdit;
	TestTrue(TEXT("Border edit surface builds"), BuildSurfaceForTest(Builder, Key, BorderEdit, Error, FixtureGeometry(Key, 1)));
	TestTrue(TEXT("Adjacent edit revision is captured for distant silhouettes"),
		BorderEdit.Revision > Natural.Revision);
	TestEqual(TEXT("Adjacent edit leaves sampled ground unchanged"),
		BorderEdit.GroundZ[0], NaturalGround);

	Overlay.Set(FIntVector(0, 0, NaturalGround - 20), FVoxelBlockState());
	FVoxelSurfaceTileData UndergroundEdit;
	TestTrue(TEXT("Underground overlay surface builds"), BuildSurfaceForTest(Builder, Key, UndergroundEdit, Error, FixtureGeometry(Key, 1)));
	TestEqual(TEXT("Underground edit does not change surface"), UndergroundEdit.GroundZ[0], NaturalGround);

	Overlay.Set(FIntVector(0, 0, NaturalGround), FVoxelBlockState());
	FVoxelSurfaceTileData SurfaceEdit;
	TestTrue(TEXT("Surface overlay builds"), BuildSurfaceForTest(Builder, Key, SurfaceEdit, Error, FixtureGeometry(Key, 1)));
	TestTrue(
		FString::Printf(
			TEXT("Surface removal lowers the visible ground (natural=%d, edited=%d)"),
			NaturalGround,
			SurfaceEdit.GroundZ[0]),
		SurfaceEdit.GroundZ[0] < NaturalGround);

	FVoxelGenerationRuntimeConfig RemappedConfig = *Config;
	RemappedConfig.RuntimeToSymbol[1] = 3;
	const TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Remapped =
		MakeShared<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe>(MoveTemp(RemappedConfig));
	FVoxelTestOverlaySource MaterialOverlay;
	MaterialOverlay.Set(FIntVector(0, 0, NaturalGround + 1), FVoxelBlockState(1, 0));
	FVoxelSurfaceProxyBuilder RemappedBuilder(
		Generator,
		Remapped,
		SurfaceSettings,
		MaterialOverlay, MakeSurfaceRegistry());
	FVoxelSurfaceTileData MaterialEdit;
	TestTrue(TEXT("Remapped material overlay builds"), BuildSurfaceForTest(RemappedBuilder, Key, MaterialEdit, Error, FixtureGeometry(Key, 1)));
	TestEqual(TEXT("Overlay material retains runtime identity"), MaterialEdit.SurfaceStates[0].Pack(), uint32(1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelSurfaceNonSolidCustomTest,
	"WHFramework.Voxel.Rendering.SurfaceNonSolidCustom",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSurfaceNonSolidCustomTest::RunTest(const FString& InParameters)
{
	const auto Config = VoxelTest::MakeGenerationConfig();
	const auto Generator = VoxelTest::MakeGenerator();
	FVoxelGenerationSettings Settings = Config->Recipe->Settings;
	Settings.MaxZ = 512;
	FVoxelRegistrySnapshot Registry = *MakeSurfaceRegistry();
	FVoxelRuntimeDefinition Custom;
	Custom.TypeId = uint16(Registry.Definitions.Num());
	Custom.Shape = EVoxelShapeKind::Custom;
	Custom.bSolid = false;
	Registry.Definitions.Add(Custom);
	const auto SharedRegistry = MakeShared<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe>(MoveTemp(Registry));
	FVoxelTestOverlaySource Overlay;
	const FVoxelSurfaceProxyBuilder Builder(Generator, Config, Settings, Overlay, SharedRegistry);
	const FVoxelSurfaceTileKey Key{FIntPoint::ZeroValue, 5};
	const FVoxelTerrainGeometry Geometry{{EVoxelTerrainRepresentation::Surface, FIntVector::ZeroValue, Key.Level}, 16, Settings.MinZ, Settings.MaxZ, 17, 23};
	FString Error;
	FVoxelSurfaceTileData Natural;
	if (!BuildSurfaceForTest(Builder, Key, Natural, Error, Geometry)) { AddError(FString::Printf(TEXT("Natural surface build failed: %s"), *Error)); return false; }
	const int32 BaseZ = (VoxelGeneration::FloorDivide(Natural.GroundZ[0] + 31, 16) + 1) * 16;
	for (int32 Z = 0; Z < 16; ++Z)
	{
		Overlay.Set(FIntVector(0, 0, BaseZ + Z), FVoxelBlockState(Custom.TypeId, 0));
	}
	FVoxelSurfaceTileData WithObject;
	if (!TestTrue(TEXT("Surface with non-solid custom voxels builds"), BuildSurfaceForTest(Builder, Key, WithObject, Error, Geometry))) return false;
	TestEqual(TEXT("Non-solid custom voxels do not replace terrain height"), WithObject.GroundZ[0], Natural.GroundZ[0]);
	TestEqual(TEXT("Non-solid custom voxels do not replace terrain material"), WithObject.SurfaceStates[0].Pack(), Natural.SurfaceStates[0].Pack());
	for (const FVoxelDistantCell& Cell : WithObject.DistantCells)
	{
		TestNotEqual(TEXT("Non-solid custom voxels do not become distant solid boxes"), Cell.State.TypeId, Custom.TypeId);
	}
	Overlay.Set(FIntVector(0, 0, BaseZ + 16), FVoxelBlockState(1, 0));
	FVoxelSurfaceTileData WithBlock;
	if (!TestTrue(TEXT("Ordinary block above non-solid voxels builds"), BuildSurfaceForTest(Builder, Key, WithBlock, Error, Geometry))) return false;
	TestEqual(TEXT("Ordinary blocks still update terrain height"), WithBlock.GroundZ[0], BaseZ + 16);
	TestEqual(TEXT("Ordinary blocks retain their material"), WithBlock.SurfaceStates[0].TypeId, uint16(1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelMacroOverlayTest, "WHFramework.Voxel.Rendering.MacroOverlay", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMacroOverlayTest::RunTest(const FString& InParameters)
{
	const auto Config = VoxelTest::MakeGenerationConfig();
	const auto Generator = VoxelTest::MakeGenerator();
	FVoxelTestOverlaySource Overlay;
	FVoxelGenerationSettings Settings = Config->Recipe->Settings;
	Settings.MaxZ = 512;
	Overlay.Set(FIntVector(0, 0, 511), FVoxelBlockState(1, 0));
	const FVoxelMacroTerrainBuilder MacroBuilder(Generator, Config, Settings, Overlay, MakeSurfaceRegistry());
	FVoxelMacroTileData Macro;
	FString Error;
	const FVoxelMacroTileKey Key{FIntPoint::ZeroValue, 7};
	const FVoxelTerrainGeometry Geometry{{EVoxelTerrainRepresentation::Macro, FIntVector::ZeroValue, Key.Level},
		64, Settings.MinZ, Settings.MaxZ, 17, 23};
	if (!TestTrue(TEXT("Macro consumes immutable edits"), MacroBuilder.Build(Key, Macro, Error, nullptr, Geometry)))
	{
		return false;
	}
	TestEqual(TEXT("Edited top reaches distant representation"), Macro.Height[0], 511);
	TestEqual(TEXT("Edited material reaches distant representation"), Macro.SurfaceStates[0].Pack(), uint32(1));
	TestEqual(TEXT("Macro preserves coarse sampling scale"), Macro.Step, 64);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelMacroWaterMeshTest,
	"WHFramework.Voxel.Rendering.MacroWaterMesh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelMacroWaterMeshTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const auto Config = VoxelTest::MakeGenerationConfig();
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[6].RenderGroup = EVoxelRenderGroup::Water;
	FVoxelMacroTileData Macro;
	Macro.Side = 2;
	Macro.Step = 64;
	Macro.Height = { 10, 10, 10, 10 };
	Macro.WaterHeight = { 12, MIN_int32, MIN_int32, MIN_int32 };
	Macro.WaterKind = {uint8(EVoxelWaterKind::Ocean),
		uint8(EVoxelWaterKind::None), uint8(EVoxelWaterKind::None),
		uint8(EVoxelWaterKind::None)};
	Macro.SurfaceStates = { FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0) };
	Macro.ForestCoverage = { 0, 0, 0, 0 };
	FVoxelSectionMeshResult Mesh;
	FString Error;
	if (!TestTrue(TEXT("Macro terrain and water build"),
		FVoxelHeightfieldMesher::BuildMacro(Macro, *Config, Registry, Mesh, Error)))
	{
		return false;
	}
	int32 WaterVertices = 0;
	bool bGroundHasMaterialTint = false;
	const FLinearColor GroundTint = Registry.Definitions[1].Face(0, 4).Tint;
	for (const FVoxelRenderBatch& Batch : Mesh.Batches)
	{
		if (Batch.Group == EVoxelRenderGroup::Water)
		{
			WaterVertices += Batch.Mesh.Vertices.Num();
		}
		else if (!Batch.Mesh.Colors.IsEmpty())
		{
			bGroundHasMaterialTint |= Batch.Mesh.Colors[0].Equals(GroundTint);
		}
	}
	TestEqual(TEXT("One wet macro corner produces only a clipped water triangle"), WaterVertices, 3);
	TestTrue(TEXT("Zero forest coverage does not darken macro ground"), bGroundHasMaterialTint);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelBlockyFlatTest,
	"WHFramework.Voxel.Rendering.Blocky.Flat",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBlockyFlatTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config =
		VoxelTest::MakeGenerationConfig();
	const TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry =
		VoxelTest::MakeRegistry();
	const TArray<int32> Heights = { 10, 10, 10, 10, 10, 10, 10, 10, 10 };
	const TArray<FVoxelBlockState> Materials = { FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0) };
	FVoxelSectionMeshResult Mesh;
	FString Error;
	TestTrue(TEXT("Flat blocky terrain builds"), FVoxelHeightfieldMesher::BuildBlockyTerrain(
		3, 1, Heights, Materials, *Config, *Registry, Mesh, Error));
	int32 Vertices = 0;
	for (const FVoxelRenderBatch& Batch : Mesh.Batches)
	{
		Vertices += Batch.Mesh.Vertices.Num();
		for (const FVector& Normal : Batch.Mesh.Normals)
		{
			TestTrue(TEXT("Flat top normal points upward"), Normal.Z > 0.99);
		}
	}
	TestEqual(TEXT("平坦地表合并为一个矩形且没有内部侧面"), Vertices, 4);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelBlockyStepTest,
	"WHFramework.Voxel.Rendering.Blocky.Step",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBlockyStepTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config =
		VoxelTest::MakeGenerationConfig();
	const TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry =
		VoxelTest::MakeRegistry();
	const TArray<int32> Heights = { 10, 4, 4, 10, 4, 4, 10, 4, 4 };
	const TArray<FVoxelBlockState> Materials = { FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0) };
	FVoxelSectionMeshResult Mesh;
	FString Error;
	TestTrue(TEXT("Stepped blocky terrain builds"), FVoxelHeightfieldMesher::BuildBlockyTerrain(
		3, 1, Heights, Materials, *Config, *Registry, Mesh, Error));
	int32 VerticalQuads = 0;
	for (const FVoxelRenderBatch& Batch : Mesh.Batches)
	{
		for (int32 Vertex = 0; Vertex + 3 < Batch.Mesh.Vertices.Num(); Vertex += 4)
		{
			const TConstArrayView<FVector> Quad(&Batch.Mesh.Vertices[Vertex], 4);
			const double MinZ = FMath::Min(FMath::Min(Quad[0].Z, Quad[1].Z), FMath::Min(Quad[2].Z, Quad[3].Z));
			const double MaxZ = FMath::Max(FMath::Max(Quad[0].Z, Quad[1].Z), FMath::Max(Quad[2].Z, Quad[3].Z));
			if (FMath::IsNearlyEqual(MaxZ - MinZ, 6.0))
			{
				++VerticalQuads;
			}
		}
	}
	TestEqual(TEXT("连续同平面台阶侧面合并为一个矩形"), VerticalQuads, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelBlockyNoSlopeTest,
	"WHFramework.Voxel.Rendering.Blocky.NoSlope",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBlockyNoSlopeTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config =
		VoxelTest::MakeGenerationConfig();
	const TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry =
		VoxelTest::MakeRegistry();
	const TArray<int32> Heights = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
	const TArray<FVoxelBlockState> Materials = { FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0) };
	FVoxelSectionMeshResult Mesh;
	FString Error;
	TestTrue(TEXT("Irregular blocky terrain builds"), FVoxelHeightfieldMesher::BuildBlockyTerrain(
		3, 1, Heights, Materials, *Config, *Registry, Mesh, Error));
	for (const FVoxelRenderBatch& Batch : Mesh.Batches)
	{
		for (int32 Vertex = 0; Vertex + 3 < Batch.Mesh.Vertices.Num(); Vertex += 4)
		{
			const FVector& A = Batch.Mesh.Vertices[Vertex];
			const FVector& B = Batch.Mesh.Vertices[Vertex + 1];
			const FVector& C = Batch.Mesh.Vertices[Vertex + 2];
			const FVector& D = Batch.Mesh.Vertices[Vertex + 3];
			const bool bHorizontal = FMath::IsNearlyEqual(A.Z, B.Z) &&
				FMath::IsNearlyEqual(B.Z, C.Z) && FMath::IsNearlyEqual(C.Z, D.Z);
			const bool bVertical = FMath::IsNearlyEqual(A.X, B.X) &&
				FMath::IsNearlyEqual(B.X, C.X) && FMath::IsNearlyEqual(C.X, D.X) ||
				FMath::IsNearlyEqual(A.Y, B.Y) && FMath::IsNearlyEqual(B.Y, C.Y) &&
				FMath::IsNearlyEqual(C.Y, D.Y);
			TestTrue(TEXT("Every blocky quad is horizontal or vertical"), bHorizontal || bVertical);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelWaterContinuousTest,
	"WHFramework.Voxel.Rendering.Water.Continuous",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelWaterContinuousTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelWaterSurfaceTileData Water;
	Water.Side = 2;
	Water.Step = 1;
	Water.WaterZ = { 2, 3, 4, 5 };
	Water.GroundZ = { 0, 0, 0, 0 };
	Water.WaterKind.Init(static_cast<uint8>(EVoxelWaterKind::River), 4);
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[6].RenderGroup = EVoxelRenderGroup::Water;
	FVoxelSectionMeshResult Mesh;
	FString Error;
	TestTrue(TEXT("Continuous water builds"), FVoxelHeightfieldMesher::BuildWater(
		Water, Registry, Mesh, Error));
	TestFalse(TEXT("Wet cell produces a surface"), Mesh.Batches.IsEmpty());
	if (Mesh.Batches.IsEmpty())
	{
		return false;
	}
	const FVoxelMeshBuffers& Full = Mesh.Batches[0].Mesh;
	TestEqual(TEXT("Four wet corners retain four water heights"), Full.Vertices.Num(), 4);
	if (Full.Vertices.Num() == 4)
	{
		TestEqual(TEXT("Southwest water height"), Full.Vertices[0].Z, 3.0);
		TestEqual(TEXT("Southeast water height"), Full.Vertices[1].Z, 4.0);
		TestEqual(TEXT("Northeast water height"), Full.Vertices[2].Z, 6.0);
		TestEqual(TEXT("Northwest water height"), Full.Vertices[3].Z, 5.0);
	}
	auto WaterArea = [](const FVoxelSectionMeshResult& InMesh)
	{
		double Area = 0.0;
		for (const FVoxelRenderBatch& Batch : InMesh.Batches)
		{
			const FVoxelMeshBuffers& Buffers = Batch.Mesh;
			for (int32 Index = 0; Index + 2 < Buffers.Triangles.Num(); Index += 3)
			{
				const FVector& A = Buffers.Vertices[Buffers.Triangles[Index]];
				const FVector& B = Buffers.Vertices[Buffers.Triangles[Index + 1]];
				const FVector& C = Buffers.Vertices[Buffers.Triangles[Index + 2]];
				Area += FMath::Abs((B.X - A.X) * (C.Y - A.Y) -
					(B.Y - A.Y) * (C.X - A.X)) * 0.5;
			}
		}
		return Area;
	};
	TestEqual(TEXT("Full wet cell covers its full footprint"), WaterArea(Mesh), 1.0);
	Water.WaterKind[1] = static_cast<uint8>(EVoxelWaterKind::None);
	Water.WaterZ[1] = MIN_int32;
	TestTrue(TEXT("Shoreline water builds"), FVoxelHeightfieldMesher::BuildWater(Water, Registry, Mesh, Error));
	TestEqual(TEXT("Three wet corners omit the dry corner"), WaterArea(Mesh), 0.875);
	Water.WaterKind[0] = static_cast<uint8>(EVoxelWaterKind::None);
	TestTrue(TEXT("Dry owning cell builds"), FVoxelHeightfieldMesher::BuildWater(Water, Registry, Mesh, Error));
	TestEqual(TEXT("Two adjacent wet corners occupy half the cell"), WaterArea(Mesh), 0.5);
	Water.WaterKind[2] = static_cast<uint8>(EVoxelWaterKind::None);
	TestTrue(TEXT("Single wet corner builds"), FVoxelHeightfieldMesher::BuildWater(Water, Registry, Mesh, Error));
	TestEqual(TEXT("Single wet corner occupies an eighth of the cell"), WaterArea(Mesh), 0.125);
	Water.WaterKind[0] = static_cast<uint8>(EVoxelWaterKind::River);
	Water.WaterZ[0] = 2;
	TestTrue(TEXT("Opposite wet corners build separately"),
		FVoxelHeightfieldMesher::BuildWater(Water, Registry, Mesh, Error));
	TestEqual(TEXT("Diagonal wet corners do not bridge dry land"), WaterArea(Mesh), 0.25);
	Water.WaterKind[0] = static_cast<uint8>(EVoxelWaterKind::None);
	Water.WaterKind[3] = static_cast<uint8>(EVoxelWaterKind::None);
	TestTrue(TEXT("Dry cell builds"), FVoxelHeightfieldMesher::BuildWater(Water, Registry, Mesh, Error));
	TestEqual(TEXT("Dry cell has no water footprint"), WaterArea(Mesh), 0.0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelSurfaceStateTest,
	"WHFramework.Voxel.Rendering.SurfaceState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSurfaceStateTest::RunTest(const FString& InParameters)
{
	FVoxelGenerationRuntimeConfig MutableConfig = *VoxelTest::MakeGenerationConfig();
	FVoxelGenerationRecipe Recipe = *MutableConfig.Recipe;
	Recipe.Settings.MaxZ = 4096;
	MutableConfig.Recipe = MakeShared<const FVoxelGenerationRecipe, ESPMode::ThreadSafe>(MoveTemp(Recipe));
	const auto Config = MakeShared<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe>(MoveTemp(MutableConfig));
	const auto Generator = MakeShared<FVoxelGenerationPipeline, ESPMode::ThreadSafe>(Config,
		MakeShared<FVoxelGenerationPlanCache, ESPMode::ThreadSafe>());
	FVoxelRegistrySnapshot Definitions = *MakeSurfaceRegistry();
	Definitions.Definitions[9].bSolid = false;
	const auto Registry = MakeShared<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe>(MoveTemp(Definitions));
	FVoxelTestOverlaySource Overlay;
	FVoxelSurfaceProxyBuilder Builder(Generator, Config, Config->Recipe->Settings, Overlay, Registry);
	const FVoxelSurfaceTileKey Key { FIntPoint::ZeroValue, 0 };
	FVoxelSurfaceTileData Data;
	FString Error;
	if (!TestTrue(TEXT("Natural reference builds"), Builder.Build(Key, Data, Error, nullptr, nullptr, nullptr, FixtureGeometry(Key, 1))))
	{
		AddError(Error);
		return false;
	}
	const int32 Ground = Data.GroundZ[0];
	const int32 EditedWaterZ = FMath::Max(Ground, Data.WaterZ[0]) + 8;
	if (!TestTrue(TEXT("Water edit remains above natural ground and water within world bounds"),
		EditedWaterZ + 1 < Config->Recipe->Settings.MaxZ)) return false;
	Overlay.Set(FIntVector(0, 0, EditedWaterZ + 1), FVoxelBlockState(9, 0));
	if (!TestTrue(FString::Printf(TEXT("Decoration edit builds: %s"), *Error),
		Builder.Build(Key, Data, Error, nullptr, nullptr, nullptr, FixtureGeometry(Key, 1))))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Non-solid decoration cannot raise terrain"), Data.GroundZ[0], Ground);
	Overlay.Set(FIntVector(0, 0, EditedWaterZ), Config->Water);
	TestTrue(TEXT("Water edit builds"), Builder.Build(Key, Data, Error, nullptr, nullptr, nullptr, FixtureGeometry(Key, 1)));
	TestEqual(TEXT("Water is separate from solid ground"), Data.GroundZ[0], Ground);
	TestEqual(TEXT("Edited water level is preserved"), Data.WaterZ[0], EditedWaterZ);
	FVoxelWaterSurfaceTileData Water;
	TestTrue(TEXT("Edited water view builds"), FVoxelWaterViewBuilder().Build(Data, Water, Error));
	TestTrue(TEXT("Water without natural hydrology flags remains visible"), Water.WaterKind[0] != uint8(EVoxelWaterKind::None));
	Overlay.Set(FIntVector(0, 0, EditedWaterZ), Config->Air);
	TestTrue(TEXT("Removed water builds"), Builder.Build(Key, Data, Error, nullptr, nullptr, nullptr, FixtureGeometry(Key, 1)));
	TestTrue(TEXT("Removed water does not retain stale level"), Data.WaterZ[0] < EditedWaterZ);
	for (int32 Z = Config->Recipe->Settings.MinZ; Z < Config->Recipe->Settings.MaxZ; ++Z)
	{
		Overlay.Set(FIntVector(0, 0, Z), Config->Air);
	}
	TestTrue(TEXT("Fully cleared column builds"), Builder.Build(Key, Data, Error, nullptr, nullptr, nullptr, FixtureGeometry(Key, 1)));
	TestEqual(TEXT("Cleared column has no phantom ground"), Data.GroundZ[0], MIN_int32);
	TestEqual(TEXT("Cleared column has no phantom water"), Data.WaterZ[0], MIN_int32);
	FVoxelSectionMeshResult Mesh;
	const TArray<int32> EmptyHeights { MIN_int32, MIN_int32, MIN_int32, MIN_int32 };
	const TArray<FVoxelBlockState> EmptyMaterials { FVoxelBlockState(0, 0), FVoxelBlockState(0, 0), FVoxelBlockState(0, 0), FVoxelBlockState(0, 0) };
	TestTrue(TEXT("Empty terrain mesh builds"), FVoxelHeightfieldMesher::BuildBlockyTerrain(
		2, 4, EmptyHeights, EmptyMaterials, *Config, *Registry, Mesh, Error));
	TestEqual(TEXT("Empty terrain has no artificial cap or wall"), Mesh.Batches.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHeightfieldPositiveBoundaryTest, "WHFramework.Voxel.Rendering.Blocky.PositiveBoundary", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHeightfieldPositiveBoundaryTest::RunTest(const FString& InParameters)
{
	const auto Config = VoxelTest::MakeGenerationConfig();
	const auto Registry = VoxelTest::MakeRegistry();
	const TArray<int32> Heights { 10, 4, 10, 4 };
	const TArray<FVoxelBlockState> Materials { FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0) };
	FVoxelSectionMeshResult Mesh;
	FString Error;
	TestTrue(TEXT("Single tile with lower positive neighbor builds"), FVoxelHeightfieldMesher::BuildBlockyTerrain(
		2, 4, Heights, Materials, *Config, *Registry, Mesh, Error));
	int32 Walls = 0;
	for (const auto& Batch : Mesh.Batches)
	{
		for (int32 Index = 0; Index < Batch.Mesh.Vertices.Num(); Index += 4)
		{
			if (FMath::Abs(Batch.Mesh.Normals[Index].X) < 0.5) continue;
			++Walls;
			for (int32 Corner = 0; Corner < 4; ++Corner)
			{
				const FVector& Vertex = Batch.Mesh.Vertices[Index + Corner];
				TestEqual(TEXT("Shared wall is on the exact tile boundary"), Vertex.X, 4.0);
				TestTrue(TEXT("Wall joins actual surfaces instead of a fixed depth skirt"), Vertex.Z == 5.0 || Vertex.Z == 11.0);
			}
		}
	}
	TestEqual(TEXT("The tile owns one wall against the adjacent sample"), Walls, 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelHeightfieldNoUnconditionalSkirtTest, "WHFramework.Voxel.Rendering.Blocky.NoUnconditionalSkirt", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelHeightfieldNoUnconditionalSkirtTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const auto Config = VoxelTest::MakeGenerationConfig();
	const auto Registry = VoxelTest::MakeRegistry();
	const TArray<int32> Heights { 100, 0, 100, 0 };
	const TArray<FVoxelBlockState> Materials { FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0), FVoxelBlockState(1, 0) };
	FVoxelSectionMeshResult Mesh;
	FString Error;
	if (!TestTrue(TEXT("Heightfield with a steep LOD boundary builds"),
		FVoxelHeightfieldMesher::BuildBlockyTerrain(2, 4, Heights, Materials,
			*Config, *Registry, Mesh, Error)))
	{
		return false;
	}
	bool bHasDeepPerimeterWall = false;
	for (const FVoxelRenderBatch& Batch : Mesh.Batches)
	{
		for (const FVector& Vertex : Batch.Mesh.Vertices)
		{
			bHasDeepPerimeterWall |= Vertex.X == 0.0 && Vertex.Z < 1.0;
		}
	}
	TestFalse(TEXT("Base terrain adds no unconditional deep perimeter wall"), bHasDeepPerimeterWall);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelChangedCoverageBoundsTest,
	"WHFramework.Voxel.Rendering.ChangedCoverageBounds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelChangedCoverageBoundsTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	for (const double Origin : {-64.0, 0.0})
	{
		for (const double Height : {0.0, 16.0})
		{
			const FBox Source(FVector(Origin, 0, 0), FVector(Origin + 64, 64, Height));
			const TArray<FBox> Previous{FBox(FVector(Origin, 0, -8), FVector(Origin + 24, 64, 24))};
			const TArray<FBox> Current{FBox(FVector(Origin + 8, 0, -8), FVector(Origin + 32, 64, 24))};
			TArray<FBox> Changed;
			VoxelMeshClipper::FindChangedCoverageBounds(Previous, Current, Source, Changed);
			TestEqual(TEXT("A translated clipping window changes only its two edge strips"), Changed.Num(), 2);
			for (int32 X = 1; X < 64; ++X)
			{
				const FVector Point(Origin + X + 0.25, 4, Height * 0.5);
				const bool bExpected = Previous[0].IsInside(Point) != Current[0].IsInside(Point);
				const bool bChanged = Changed.ContainsByPredicate([&Point](const FBox& Box) { return Box.IsInsideOrOn(Point); });
				TestEqual(TEXT("Changed coverage matches the old/new exclusion union difference"), bChanged, bExpected);
			}
			TArray<FBox> Reverse;
			VoxelMeshClipper::FindChangedCoverageBounds(Current, Previous, Source, Reverse);
			TestTrue(TEXT("Clipping changes are symmetric under handoff direction"), Changed == Reverse);
		}
	}
	const FBox Source(FVector::ZeroVector, FVector(64, 64, 16));
	const TArray<FBox> Previous{FBox(FVector(16, 16, 0), FVector(48, 48, 8))};
	const TArray<FBox> Current{FBox(FVector(16, 16, 4), FVector(48, 48, 12))};
	TArray<FBox> Changed;
	VoxelMeshClipper::FindChangedCoverageBounds(Previous, Current, Source, Changed);
	for (const double Z : {2.0, 6.0, 10.0, 14.0})
	{
		const FVector Point(24, 24, Z);
		TestEqual(TEXT("Vertical clipping changes retain height semantics"),
			Changed.ContainsByPredicate([&Point](const FBox& Box) { return Box.IsInside(Point); }), Z == 2.0 || Z == 10.0);
	}
	const TArray<FBox> Split{
		FBox(FVector(0, 0, 0), FVector(16, 32, 16)), FBox(FVector(16, 0, 0), FVector(32, 32, 16))};
	const TArray<FBox> Merged{FBox(FVector::ZeroVector, FVector(32, 32, 16))};
	VoxelMeshClipper::FindChangedCoverageBounds(Split, Merged, Source, Changed);
	TestTrue(TEXT("Equivalent exclusion partitions produce no physical change"), Changed.IsEmpty());
	const TArray<FBox> Outside{FBox(FVector(80, 80, 0), FVector(96, 96, 16))};
	VoxelMeshClipper::FindChangedCoverageBounds({}, Outside, Source, Changed);
	TestTrue(TEXT("Exclusions outside the source geometry create no dependency footprint"), Changed.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelRepresentationWindowInputTest,
	"WHFramework.Voxel.Rendering.RepresentationWindowInput",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelRepresentationWindowInputTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const auto Config = VoxelTest::MakeGenerationConfig();
	const auto Cache = MakeShared<FVoxelGenerationPlanCache, ESPMode::ThreadSafe>();
	const auto Generator = MakeShared<FVoxelGenerationPipeline, ESPMode::ThreadSafe>(Config, Cache);
	const auto Registry = MakeSurfaceRegistry();
	FVoxelTestOverlaySource Overlays;
	const FVoxelSurfaceProxyBuilder SurfaceBuilder(Generator, Config, Config->Recipe->Settings, Overlays, Registry);
	const FVoxelMacroTerrainBuilder MacroBuilder(Generator, Config, Config->Recipe->Settings, Overlays, Registry);
	const FVoxelSurfaceTileKey SurfaceKey{FIntPoint::ZeroValue, 3};
	const FVoxelMacroTileKey MacroKey{FIntPoint::ZeroValue, 3};
	const FVoxelTerrainGeometry SurfaceGeometry = FixtureGeometry(SurfaceKey, 2);
	FVoxelTerrainGeometry MacroGeometry = SurfaceGeometry;
	MacroGeometry.Key.Representation = EVoxelTerrainRepresentation::Macro;
	FVoxelSurfaceTileData Surface;
	FVoxelMacroTileData Macro;
	Surface.Revision = 73;
	Surface.GroundZ.Add(11);
	Macro.Revision = 91;
	Macro.Height.Add(13);
	FString Error;
	const TArray<FVoxelTerrainBuildShard> InvalidWindows{
		{FIntVector::ZeroValue, FIntVector(16, 8, 0)},
		{FIntVector(1, 0, 0), FIntVector(16, 16, 0)},
		{FIntVector::ZeroValue, FIntVector(16)},
		{FIntVector(128, 0, 0), FIntVector(16, 16, 0)},
		{FIntVector::ZeroValue, FIntVector(257, 257, 0)}};
	for (const FVoxelTerrainBuildShard& Window : InvalidWindows)
	{
		TestFalse(TEXT("Surface rejects invalid execution windows before allocating a candidate"),
			SurfaceBuilder.Build(SurfaceKey, Surface, Error, nullptr, nullptr, nullptr, SurfaceGeometry, &Window));
		TestFalse(TEXT("Macro rejects invalid execution windows before allocating a candidate"),
			MacroBuilder.Build(MacroKey, Macro, Error, nullptr, MacroGeometry, &Window));
		TestEqual(TEXT("Rejected Surface input retains the original content revision"), Surface.Revision, uint64(73));
		TestEqual(TEXT("Rejected Surface input retains the original height"), Surface.GroundZ[0], 11);
		TestEqual(TEXT("Rejected Macro input retains the original content revision"), Macro.Revision, uint64(91));
		TestEqual(TEXT("Rejected Macro input retains the original height"), Macro.Height[0], 13);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelClippedHeightfieldPageTest,
	"WHFramework.Voxel.Rendering.ClippedHeightfieldPage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelClippedHeightfieldPageTest::RunTest(const FString& InParameters)
{
	FVoxelGenerationRuntimeConfig FlatConfig = *VoxelTest::MakeGenerationConfig();
	FlatConfig.TerrainType = EVoxelTerrainType::Superflat;
	const auto Config = MakeShared<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe>(MoveTemp(FlatConfig));
	const auto Cache = MakeShared<FVoxelGenerationPlanCache, ESPMode::ThreadSafe>();
	const auto Generator = MakeShared<FVoxelGenerationPipeline, ESPMode::ThreadSafe>(Config, Cache);
	FVoxelRegistrySnapshot RegistryValue = *MakeSurfaceRegistry();
	RegistryValue.Definitions[Config->Water.TypeId].RenderGroup = EVoxelRenderGroup::Water;
	const auto Registry = MakeShared<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe>(MoveTemp(RegistryValue));
	const FVoxelTestOverlaySource Overlays;
	const FVoxelSurfaceProxyBuilder SurfaceBuilder(Generator, Config, Config->Recipe->Settings, Overlays, Registry);
	const FVoxelMacroTerrainBuilder MacroBuilder(Generator, Config, Config->Recipe->Settings, Overlays, Registry);
	const TArray<FIntRect> Requested{{-63, 1, -50, 14}, {-47, 1, -40, 8}};
	const FVoxelTerrainGeometry SurfaceGeometry{{EVoxelTerrainRepresentation::Surface, FIntVector(-1, 0, 0), 2},
		4, -64, 128, 17, 23};
	FVoxelTerrainGeometry MacroGeometry = SurfaceGeometry;
	MacroGeometry.Key.Representation = EVoxelTerrainRepresentation::Macro;
	FString Error;
	const auto BuildPage = [&](const FVoxelTerrainGeometry& Geometry, const auto& Builder, auto& Data)
	{
		FVoxelHeightfieldPageBuild Page;
		if (!Page.Initialize(Geometry, Error, Requested)) return false;
		const uint64 Capacity = Page.MaximumRetainedBytes();
		bool bComplete = false;
		for (int32 Step = 0; Step < 32 && !bComplete; ++Step)
			if (!Page.Advance(Builder, Data, bComplete, Error, nullptr)) return false;
		TestEqual(TEXT("Clipped page retains its capacity after transfer"), Page.MaximumRetainedBytes(), Capacity);
		TestTrue(TEXT("Completed page keeps its parent geometry"), Data.Geometry == Geometry);
		return bComplete;
	};
	FVoxelSurfaceTileData Surface;
	FVoxelMacroTileData Macro;
	if (!BuildPage(SurfaceGeometry, SurfaceBuilder, Surface) || !BuildPage(MacroGeometry, MacroBuilder, Macro))
	{
		AddError(Error.IsEmpty() ? TEXT("Clipped page never completed") : Error);
		return false;
	}
	int32 SampledQuads = 0;
	for (const auto& Shard : Surface.SampledShards) SampledQuads += Shard.CellCounts.X * Shard.CellCounts.Y;
	TestEqual(TEXT("Only requested sample quads are built"), SampledQuads, 20);
	TestEqual(TEXT("Far data skips the same windows as mid terrain"), Macro.SampledShards.Num(), Surface.SampledShards.Num());
	TestEqual(TEXT("Boundary vertices are sampled for intersecting quads"), Surface.GroundZ[0], VoxelGeneration::SuperflatSurfaceZ);
	TestEqual(TEXT("Surface outside every requested quad is unsampled"), Surface.GroundZ.Last(), MIN_int32);
	TestEqual(TEXT("Macro outside every requested quad is unsampled"), Macro.Height.Last(), MIN_int32);
	int32 MissingArea = 0;
	for (const FIntRect& Rect : Surface.UnsampledColumns) MissingArea += Rect.Width() * Rect.Height();
	TestEqual(TEXT("The native page can exclude all unsampled columns"), MissingArea, 64 * 64 - 320);
	TestTrue(TEXT("Middle and far pages expose the same unavailable footprint"), Surface.UnsampledColumns == Macro.UnsampledColumns);
	FVoxelWaterSurfaceTileData Water;
	if (!FVoxelWaterViewBuilder().Build(Surface, Water, Error)) { AddError(Error); return false; }

	const auto MeshPage = [&](const FVoxelTerrainGeometry& Geometry, auto InAdvance)
	{
		FVoxelHeightfieldPageMesh Page;
		FVoxelSectionMeshResult Mesh;
		if (!Page.Initialize(Geometry, Error)) return false;
		bool bComplete = false;
		for (int32 Step = 0; Step < 32 && !bComplete; ++Step)
			if (!InAdvance(Page, Mesh, bComplete)) return false;
		if (!bComplete) return false;
		double Area = 0.0;
		for (const auto& Batch : Mesh.Batches)
		{
			for (int32 Index = 0; Index < Batch.Mesh.Triangles.Num(); Index += 3)
			{
				const FVector A = Batch.Mesh.Vertices[Batch.Mesh.Triangles[Index]];
				const FVector B = Batch.Mesh.Vertices[Batch.Mesh.Triangles[Index + 1]];
				const FVector C = Batch.Mesh.Vertices[Batch.Mesh.Triangles[Index + 2]];
				Area += 0.5 * FMath::Abs(FVector::CrossProduct(B - A, C - A).Z);
			}
		}
		return TestEqual(TEXT("Merged page emits exactly the selected sample quads"), Area, 320.0);
	};
	const bool bSurfaceMeshed = MeshPage(SurfaceGeometry, [&](auto& Page, auto& Mesh, bool& bComplete)
	{
		return Page.Advance(Surface, Water, *Config, *Registry, 32.0, Mesh, bComplete, Error, nullptr);
	});
	const bool bMacroMeshed = MeshPage(MacroGeometry, [&](auto& Page, auto& Mesh, bool& bComplete)
	{
		return Page.Advance(Macro, *Config, *Registry, 32.0, Mesh, bComplete, Error, nullptr);
	});
	if ((!bSurfaceMeshed || !bMacroMeshed) && !Error.IsEmpty()) AddError(Error);
	return bSurfaceMeshed && bMacroMeshed;
}

#endif
