#include "Voxel/Generation/VoxelGenerationQuery.h"

#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Misc/ScopeExit.h"
#include "Voxel/Generation/Aquifer/VoxelAquiferGenerator.h"
#include "Voxel/Generation/Biome/VoxelBiomeGenerator.h"
#include "Voxel/Generation/Caves/VoxelCaveGenerator.h"
#include "Voxel/Generation/Climate/VoxelClimateGenerator.h"
#include "Voxel/Generation/Ecology/VoxelEcology.h"
#include "Voxel/Generation/Ecology/VoxelNaturalDecoration.h"
#include "Voxel/Generation/Hydrology/VoxelHydrology.h"
#include "Voxel/Generation/Hydrology/VoxelHydrologyComponent.h"
#include "Voxel/Generation/Hydrology/VoxelHydrologyPlanner.h"
#include "Voxel/Generation/Surface/VoxelSurfaceGenerator.h"
#include "Voxel/Generation/Terrain/VoxelTerrainGenerator.h"
#include "Voxel/Generation/Terrain/VoxelTerrainNoiseBatch.h"
#include "Voxel/Generation/VoxelFeature.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"
#include "Voxel/Generation/VoxelStructure.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Task/VoxelTerrainParallel.h"
#include "Voxel/Task/VoxelTerrainResources.h"

namespace
{
	constexpr int32 VoxelGenerationPlanTileSide = 256;
	constexpr EVoxelGenerationStage SymbolStages[] =
	{
		EVoxelGenerationStage::TerrainDensity, EVoxelGenerationStage::Aquifer,
		EVoxelGenerationStage::Surface, EVoxelGenerationStage::Carving,
		EVoxelGenerationStage::HydrologyRaster, EVoxelGenerationStage::BaseEcology,
		EVoxelGenerationStage::UndergroundStructures, EVoxelGenerationStage::SurfaceStructures,
		EVoxelGenerationStage::UndergroundOres, EVoxelGenerationStage::UndergroundDecoration,
		EVoxelGenerationStage::FluidFeatures, EVoxelGenerationStage::Vegetation,
		EVoxelGenerationStage::SurfaceDecoration, EVoxelGenerationStage::TopLayer
	};

	void EnumerateQueryRequiredSources(const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
	{
		static_cast<const FVoxelGenerationQuery*>(InContext)->VisitRequiredSources(InVisit);
	}

	FVoxelCaveCellSample SampleCaveCells(TConstArrayView<FVoxelCavePlanPtr> InPlans, const FIntVector& InPosition)
	{
		FVoxelCaveCellSample Sample;
		for (const FVoxelCavePlanPtr& Plan : InPlans)
		{
			if (Plan) Plan->SampleCell(InPosition, Sample);
		}
		return Sample;
	}

	void ApplyPublishedWater(FVoxelTerrainResources* Resources, const FVoxelHydrologyPlan& Plan,
		int32 X, int32 Y, FVoxelColumnSample& Column)
	{
		FVoxelGenerationRequiredSourceScope Source(Resources, Plan.ResourceLease.Get());
		FVoxelHydrologyInfluence Influence;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyPlanSample);
			if (!Plan.Sample(X, Y, Column.SurfaceZ, Influence)) return;
		}
		VoxelHydrology::ApplyInfluenceToColumn(Influence, Column);
	}

	FVoxelGenerationRequiredCapacity MeasureQueryOwnedSources(const FVoxelGenerationQuery& InQuery)
	{
		FVoxelGenerationRequiredCapacity Capacity;
		FString Error;
		if (!FVoxelGenerationRequiredSourceScope::Measure(&InQuery,
			[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
			{
				static_cast<const FVoxelGenerationQuery*>(InContext)->VisitRequiredSources(InVisit, false);
			}, Capacity, Error))
		{
			Capacity.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)] = MAX_uint64;
			Capacity.LeaseCount = MAX_int32;
		}
		return Capacity;
	}

	bool MakeTileBounds(const FVoxelGenerationTileKey& InKey, FVoxelGenerationBounds& OutBounds)
	{
		const FInt64Vector Min(int64(InKey.Coordinate.X) * VoxelGenerationPlanTileSide,
			int64(InKey.Coordinate.Y) * VoxelGenerationPlanTileSide, int64(InKey.Coordinate.Z) * VoxelGenerationPlanTileSide);
		return VoxelGeneration::ClipWorldBounds(Min, Min + FInt64Vector(VoxelGenerationPlanTileSide), OutBounds);
	}

	template<typename GeneratorType, typename... ArgumentTypes>
	TSharedPtr<const GeneratorType, ESPMode::ThreadSafe> MakeQueryGenerator(
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InLease, ArgumentTypes&&... InArguments)
	{
		if (InLease)
		{
			return VoxelBoundedAllocation::MakeWorkerShared<const GeneratorType>(MoveTemp(InLease),
				Forward<ArgumentTypes>(InArguments)...);
		}
#if WITH_DEV_AUTOMATION_TESTS
		return MakeShared<const GeneratorType, ESPMode::ThreadSafe>(Forward<ArgumentTypes>(InArguments)...);
#else
		checkNoEntry();
		return nullptr;
#endif
	}
}

TStaticArray<uint64, FVoxelGenerationSamplers::Count> FVoxelGenerationSamplers::AllocationSizes()
{
	return {
		VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelClimateGenerator>(),
		VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelTerrainGenerator>(),
		VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelBiomeGenerator>(),
		VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelCaveGenerator>(),
		VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelAquiferGenerator>(),
		VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelSurfaceGenerator>(),
		VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelEcologyGenerator>()
	};
}

uint64 FVoxelGenerationSamplers::AllocationBytes()
{
	uint64 Total = 0;
	for (const uint64 Bytes : AllocationSizes()) Total += Bytes;
	return Total;
}

void FVoxelGenerationSamplers::Initialize(TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> InRecipe,
	const FLeases& InLeases)
{
	Climate = MakeQueryGenerator<FVoxelClimateGenerator>(InLeases[0], InRecipe);
	Terrain = MakeQueryGenerator<FVoxelTerrainGenerator>(InLeases[1], InRecipe, Climate.ToSharedRef());
	Biome = MakeQueryGenerator<FVoxelBiomeGenerator>(InLeases[2], InRecipe);
	Cave = MakeQueryGenerator<FVoxelCaveGenerator>(InLeases[3], InRecipe);
	Aquifer = MakeQueryGenerator<FVoxelAquiferGenerator>(InLeases[4], InRecipe);
	Surface = MakeQueryGenerator<FVoxelSurfaceGenerator>(InLeases[5], InRecipe);
	Ecology = MakeQueryGenerator<FVoxelEcologyGenerator>(InLeases[6], InRecipe);
	BoundRecipe = &InRecipe.Get();
}

FVoxelGenerationQuery::FPreparedState::FPreparedState()
{
}

FVoxelGenerationQuery::FPreparedState::~FPreparedState()
{
}

FVoxelGenerationQuery::FPreparedState::FPreparedState(FPreparedState&& InOther)
{
	*this = MoveTemp(InOther);
}

FVoxelGenerationQuery::FPreparedState& FVoxelGenerationQuery::FPreparedState::operator=(FPreparedState&& InOther)
{
	if (this != &InOther)
	{
		Reset();
		Lease = MoveTemp(InOther.Lease);
		HydrologyRetention = MoveTemp(InOther.HydrologyRetention);
		Caves = MoveTemp(InOther.Caves);
		Ecology = MoveTemp(InOther.Ecology);
		Features = MoveTemp(InOther.Features);
		Structures = MoveTemp(InOther.Structures);
		ActiveStages = MoveTemp(InOther.ActiveStages);
		Bounds = InOther.Bounds;
		Cancel = InOther.Cancel;
		bColumnsPrepared = InOther.bColumnsPrepared;
		bSymbolsPrepared = InOther.bSymbolsPrepared;
		InOther.Cancel = nullptr;
		InOther.bColumnsPrepared = false;
		InOther.bSymbolsPrepared = false;
	}
	return *this;
}

void FVoxelGenerationQuery::FPreparedState::Reset()
{
	Caves.Empty();
	Ecology.Empty();
	Features.Empty();
	Structures.Empty();
	ActiveStages.Reset();
	HydrologyRetention.Reset();
	Lease.Reset();
	Cancel = nullptr;
	bColumnsPrepared = false;
	bSymbolsPrepared = false;
}

bool FVoxelGenerationQuery::FPreparedState::Reserve(
	const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
	const FVoxelGenerationConsumerKey& InConsumer,
	const int32 InTileCount,
	const int32 InEcologyCount,
	const bool bInStructuresOnly,
	const uint64 InExistingInputBytes,
	const int32 InRequiredLeaseCount,
	FString& OutError)
{
	check(!Lease && Caves.Max() == 0 && Ecology.Max() == 0 && Features.Max() == 0 && Structures.Max() == 0);
	const uint64 CaveBytes = !bInStructuresOnly && InTileCount > 0
		? VoxelGenerationAllocation::Private::ArrayReserveBytes<FVoxelCavePlanPtr, FDefaultAllocator>(InTileCount) : 0;
	const uint64 EcologyBytes = !bInStructuresOnly && InEcologyCount > 0
		? VoxelGenerationAllocation::Private::ArrayReserveBytes<FVoxelEcologyPlanPtr, FDefaultAllocator>(InEcologyCount) : 0;
	const uint64 FeatureBytes = !bInStructuresOnly && InTileCount > 0
		? VoxelGenerationAllocation::Private::ArrayReserveBytes<FVoxelFeaturePlanPtr, FDefaultAllocator>(InTileCount) : 0;
	const uint64 StructureBytes = InTileCount > 0
		? VoxelGenerationAllocation::Private::ArrayReserveBytes<FVoxelStructurePlanPtr, FDefaultAllocator>(InTileCount) : 0;
	const uint64 NewBytes = CaveBytes + EcologyBytes + FeatureBytes + StructureBytes;
	if (InResources && NewBytes > 0)
	{
		FVoxelGenerationRequiredCapacity Sources;
		if (!FVoxelGenerationRequiredSourceScope::Collect(*InResources, nullptr, Sources, OutError)) return false;
		const uint64 RequiredInput = FMath::Max(InExistingInputBytes,
			Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)]);
		const int32 RequiredCount = FMath::Max(InRequiredLeaseCount, Sources.LeaseCount);
		const uint64 InputLimit = InResources->Snapshot().Limits.InputBytes;
		if (RequiredInput > InputLimit || NewBytes > InputLimit - RequiredInput)
		{
			OutError = TEXT("Oversized: generation query prepared references");
			return false;
		}
		const auto Admission = InResources->TryAcquire(InConsumer, EVoxelTerrainResourcePool::Input, NewBytes, Lease,
			0, RequiredInput, RequiredCount);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
				? TEXT("CapacityUnachievable: generation query prepared references and required native input")
				: TEXT("CapacityBlocked: generation query prepared references");
			return false;
		}
	}
#if !WITH_DEV_AUTOMATION_TESTS
	else if (!InResources)
	{
		OutError = TEXT("InvalidConsumer: generation query prepared references have no original ledger");
		return false;
	}
#endif
	// 候选一次授予完整新 backing；已提交状态仍持有原 backing，覆盖替换峰值。
	if (!bInStructuresOnly)
	{
		Caves.Reserve(InTileCount);
		Ecology.Reserve(InEcologyCount);
		Features.Reserve(InTileCount);
	}
	Structures.Reserve(InTileCount);
	if (Lease)
	{
		const uint64 ActualBytes = VoxelGenerationAllocation::AllocatedBytes(Caves) +
			VoxelGenerationAllocation::AllocatedBytes(Ecology) + VoxelGenerationAllocation::AllocatedBytes(Features) +
			VoxelGenerationAllocation::AllocatedBytes(Structures);
		check(ActualBytes <= NewBytes);
		if (!Lease->Resize(ActualBytes))
		{
			OutError = TEXT("InvalidResource: generation query prepared reservation");
			return false;
		}
	}
	OutError.Reset();
	return true;
}

FVoxelGenerationQuery::FVoxelGenerationQuery()
{
}

FVoxelGenerationQuery::~FVoxelGenerationQuery()
{
}

uint64 FVoxelGenerationQuery::GetRequiredInputBytes() const
{
	return MeasureQueryOwnedSources(*this).Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)];
}

int32 FVoxelGenerationQuery::GetRequiredInputLeaseCount() const
{
	return MeasureQueryOwnedSources(*this).LeaseCount;
}

void FVoxelGenerationQuery::VisitRequiredSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit,
	const bool bInIncludeCallerOutput) const
{
	if (!Resources) return;
	if (Cache)
	{
		uint64 Bytes;
		int32 Count;
		Cache->GetRequiredInputCapacity(Bytes, Count);
		if (Count) InVisit({Cache.Get(), 0, EVoxelTerrainResourcePool::Input, Bytes, Count});
	}
	if (Config)
	{
		FVoxelGenerationRequiredSourceScope::VisitLease(Config->InputLease.Get(), InVisit);
		FVoxelGenerationRequiredSourceScope::VisitLease(Config->RecipeInputLease.Get(), InVisit);
	}
	const auto VisitGenerator = [&InVisit](const auto& InGenerator)
	{
		if (InGenerator)
		{
			using FGenerator = std::remove_const_t<std::remove_reference_t<decltype(*InGenerator)>>;
			InVisit({InGenerator.Get(), 0, EVoxelTerrainResourcePool::Input,
				VoxelBoundedAllocation::WorkerSharedBytes<const FGenerator>()});
		}
	};
	// The frozen configuration's input lease already covers its immutable samplers.
	if (Config && !Config->InputLease)
	{
		VisitGenerator(Samplers.Climate);
		VisitGenerator(Samplers.Terrain);
		VisitGenerator(Samplers.Biome);
		VisitGenerator(Samplers.Cave);
		VisitGenerator(Samplers.Aquifer);
		VisitGenerator(Samplers.Surface);
		VisitGenerator(Samplers.Ecology);
	}
	const auto VisitPrepared = [this, &InVisit](const FPreparedState& InState)
	{
		FVoxelGenerationRequiredSourceScope::VisitLease(InState.Lease.Get(), InVisit);
		if (InState.HydrologyRetention)
			FVoxelGenerationRequiredSourceScope::VisitLease(&InState.HydrologyRetention->GetResourceLease().Get(), InVisit);
		const auto VisitPlans = [this, &InVisit](const auto& InPlans)
		{
			for (const auto& Plan : InPlans)
			{
				if (Plan && Plan->ResourceLease && Plan->ResourceLease->IsOwnedBy(*Resources))
				{
					FVoxelGenerationRequiredSourceScope::VisitLease(Plan->ResourceLease.Get(), InVisit);
				}
			}
		};
		VisitPlans(InState.Caves);
		VisitPlans(InState.Ecology);
		VisitPlans(InState.Features);
		VisitPlans(InState.Structures);
	};
	VisitPrepared(Prepared);
	if (Preparing) VisitPrepared(*Preparing);
	if (bInIncludeCallerOutput && RequiredOutputLeaseCount) InVisit(RequiredOutputSource);
}

FVoxelGenerationQuery::FVoxelGenerationQuery(FVoxelGenerationQuery&& InOther)
{
	*this = MoveTemp(InOther);
}

FVoxelGenerationQuery& FVoxelGenerationQuery::operator=(FVoxelGenerationQuery&& InOther)
{
	if (this != &InOther)
	{
		check(!Preparing && !InOther.Preparing);
		Prepared = MoveTemp(InOther.Prepared);
		Config = MoveTemp(InOther.Config);
		Cache = MoveTemp(InOther.Cache);
		CacheGeneration = InOther.CacheGeneration;
		Resources = MoveTemp(InOther.Resources);
		Consumer = InOther.Consumer;
		RequiredOutputInputBytes = InOther.RequiredOutputInputBytes;
		RequiredOutputLeaseCount = InOther.RequiredOutputLeaseCount;
		RequiredOutputSource = InOther.RequiredOutputSource;
		InOther.RequiredOutputInputBytes = 0;
		InOther.RequiredOutputLeaseCount = 0;
		Samplers = MoveTemp(InOther.Samplers);
		bUseColumnCache = InOther.bUseColumnCache;
		bRequireReadyHydrology = InOther.bRequireReadyHydrology;
		bRequireReadyPlans = InOther.bRequireReadyPlans;
		FCString::Strncpy(PlanSampleError, InOther.PlanSampleError, UE_ARRAY_COUNT(PlanSampleError));
		MissingHydrologyContext = MoveTemp(InOther.MissingHydrologyContext);
		MissingHydrologyObserver = InOther.MissingHydrologyObserver;
		InOther.MissingHydrologyObserver = nullptr;
	}
	return *this;
}

bool FVoxelGenerationQuery::ValidateConsumer(FString& OutError) const
{
	if (!Config || !Cache)
	{
		OutError = TEXT("Voxel query is not initialized");
		return false;
	}
	if (!Resources)
	{
#if WITH_DEV_AUTOMATION_TESTS
		return true;
#else
		OutError = TEXT("InvalidConsumer: generation query has no original World ledger");
		return false;
#endif
	}
	if (Cache->GetResources().Get() != Resources.Get() || !Consumer.IsValid() ||
		Consumer.WorldEpoch != Cache->GetControlConsumer().WorldEpoch)
	{
		OutError = TEXT("InvalidConsumer: generation query lost its original World identity");
		return false;
	}
	FVoxelGenerationConsumerKey CurrentConsumer;
	if (!Cache->ResolveConsumer(CurrentConsumer, OutError))
	{
		return false;
	}
	if (const auto* ScopeConsumer = FVoxelGenerationConsumerScope::GetConsumerKey();
		ScopeConsumer && (!ScopeConsumer->IsValid() || !(*ScopeConsumer == Consumer)))
	{
		OutError = TEXT("InvalidConsumer: generation query belongs to another execution consumer");
		return false;
	}
	if (const auto* CapturedConsumer = FVoxelGenerationPlanningReadScope::GetConsumerKey();
		CapturedConsumer && !(*CapturedConsumer == Consumer))
	{
		OutError = TEXT("InvalidConsumer: generation query belongs to another logical consumer");
		return false;
	}
	return true;
}

bool FVoxelGenerationQuery::RetainHydrologyReads(
	const FVoxelGenerationBounds& InBounds,
	const int64 InMargin,
	TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>& OutRetention,
	FString& OutError) const
{
	// Ready-only 任务沿原预检闭包保留；冷构建必须让依赖活过本次自然采样。
	if (!Resources || bRequireReadyHydrology || bRequireReadyPlans) return true;
	const auto& Settings = Config->Recipe->Settings;
	const int64 Margin = FMath::Max<int64>(0, InMargin);
	const auto At = [this, &Settings](const int64 X, const int64 Y)
	{
		return HydrologyKeyForVoxel(
			int32(FMath::Clamp<int64>(X, VoxelGeneration::WorldCellMin, VoxelGeneration::WorldCellMaxExclusive - 1)),
			int32(FMath::Clamp<int64>(Y, VoxelGeneration::WorldCellMin, VoxelGeneration::WorldCellMaxExclusive - 1)), Settings, Config->Recipe->AlgorithmVersion).Coordinate;
	};
	const FIntPoint First = At(int64(InBounds.Min.X) - Margin, int64(InBounds.Min.Y) - Margin);
	const FIntPoint Last = At(int64(InBounds.Max.X) - 1 + Margin, int64(InBounds.Max.Y) - 1 + Margin);
	const int64 Side = HydrologyKeySide(Settings, Config->Recipe->AlgorithmVersion);
	const FInt64Vector2 FirstCenter(int64(First.X) * Side + Side / 2, int64(First.Y) * Side + Side / 2);
	const FInt64Vector2 LastCenter(int64(Last.X) * Side + Side / 2, int64(Last.Y) * Side + Side / 2);
	FVoxelGenerationCacheRetentionPoint Point;
	Point.Center = FIntPoint(int32(FMath::Clamp<int64>((FirstCenter.X + LastCenter.X) / 2, MIN_int32, MAX_int32)),
		int32(FMath::Clamp<int64>((FirstCenter.Y + LastCenter.Y) / 2, MIN_int32, MAX_int32)));
	const int64 Radius = FMath::Max(
		FMath::Max(FMath::Abs(FirstCenter.X - Point.Center.X), FMath::Abs(LastCenter.X - Point.Center.X)),
		FMath::Max(FMath::Abs(FirstCenter.Y - Point.Center.Y), FMath::Abs(LastCenter.Y - Point.Center.Y)));
	if (Radius > MAX_int32)
	{
		OutError = TEXT("Oversized: query hydrology retention range");
		return false;
	}
	Point.HydrologyRadiusCells = int32(Radius);
	Point.NaturalRadiusCells = -1;
	Point.PlanRadiusCells = -1;
	return Cache->RetainForTask(Point, Resources.ToSharedRef(), Consumer, OutRetention, OutError);
}

bool FVoxelGenerationQuery::GetPlanKeyRanges(const FVoxelGenerationBounds& InBounds,
	const FVoxelGenerationSettings& InSettings, FVoxelGenerationPlanKeyRanges& OutRanges, FString& OutError)
{
	if (!InBounds.IsValid())
	{
		OutError = TEXT("Invalid generation planning bounds");
		return false;
	}
	const auto At = [](const int64 Value, const int32 Side)
	{
		return VoxelGeneration::FloorDivide(int32(FMath::Clamp<int64>(Value, MIN_int32, MAX_int32 - 1)), Side);
	};
	const int64 Margin = FMath::Max(InSettings.CaveSpacing, GenerationPlanTileSide);
	const int64 EcologyMargin = int64(FMath::Max(0, FMath::Max(
		FMath::Max(InSettings.Ecology.Tree.CrownRadius, InSettings.Ecology.Grass.PatchRadius),
		InSettings.Ecology.Flower.PatchRadius))) + 2;
	FVoxelGenerationPlanKeyRanges Candidate;
	Candidate.TileMin = FIntPoint(At(int64(InBounds.Min.X) - Margin, GenerationPlanTileSide),
		At(int64(InBounds.Min.Y) - Margin, GenerationPlanTileSide));
	Candidate.TileMax = FIntPoint(At(int64(InBounds.Max.X) - 1 + Margin, GenerationPlanTileSide),
		At(int64(InBounds.Max.Y) - 1 + Margin, GenerationPlanTileSide));
	Candidate.EcologyMin = FIntPoint(At(int64(InBounds.Min.X) - EcologyMargin, EcologyTileSide),
		At(int64(InBounds.Min.Y) - EcologyMargin, EcologyTileSide));
	Candidate.EcologyMax = FIntPoint(At(int64(InBounds.Max.X) - 1 + EcologyMargin, EcologyTileSide),
		At(int64(InBounds.Max.Y) - 1 + EcologyMargin, EcologyTileSide));
	const int64 Tiles = (int64(Candidate.TileMax.X) - Candidate.TileMin.X + 1) *
		(int64(Candidate.TileMax.Y) - Candidate.TileMin.Y + 1);
	const int64 EcologyCount = (int64(Candidate.EcologyMax.X) - Candidate.EcologyMin.X + 1) *
		(int64(Candidate.EcologyMax.Y) - Candidate.EcologyMin.Y + 1);
	if (Tiles <= 0 || EcologyCount <= 0 || Tiles > MAX_int32 || EcologyCount > MAX_int32)
	{
		OutError = TEXT("Oversized: generation planning key ranges");
		return false;
	}
	Candidate.TileCount = int32(Tiles);
	Candidate.EcologyCount = int32(EcologyCount);
	OutRanges = Candidate;
	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::GetStructureKeyRange(
	const FVoxelGenerationBounds& InBounds,
	FVoxelGenerationStructureKeyRange& OutRange,
	FString& OutError)
{
	if (!InBounds.IsValid())
	{
		OutError = TEXT("Invalid structure planning bounds");
		return false;
	}
	const auto At = [](const int64 InValue)
	{
		return int32(VoxelGeneration::FloorDivideWide(
			FMath::Clamp<int64>(InValue, VoxelGeneration::WorldCellMin, VoxelGeneration::WorldCellMaxExclusive - 1),
			GenerationPlanTileSide));
	};
	FVoxelGenerationStructureKeyRange Candidate;
	Candidate.Min = FIntPoint(At(int64(InBounds.Min.X) - GenerationPlanTileSide),
		At(int64(InBounds.Min.Y) - GenerationPlanTileSide));
	Candidate.Max = FIntPoint(At(int64(InBounds.Max.X) - 1 + GenerationPlanTileSide),
		At(int64(InBounds.Max.Y) - 1 + GenerationPlanTileSide));
	const int64 Count = (int64(Candidate.Max.X) - Candidate.Min.X + 1) *
		(int64(Candidate.Max.Y) - Candidate.Min.Y + 1);
	if (Count <= 0 || Count > MAX_int32)
	{
		OutError = TEXT("Oversized: structure planning key range");
		return false;
	}
	Candidate.Count = int32(Count);
	OutRange = Candidate;
	OutError.Reset();
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
FVoxelGenerationPlanKeys FVoxelGenerationQuery::GatherPlanKeys(
	const FVoxelGenerationBounds& InBounds,
	const FVoxelGenerationSettings& InSettings)
{
	FVoxelGenerationPlanKeys Keys;
	FVoxelGenerationPlanKeyRanges Ranges;
	FString Error;
	if (!GetPlanKeyRanges(InBounds, InSettings, Ranges, Error)) return Keys;
	Keys.Tiles.Reserve(Ranges.TileCount);
	Keys.EcologyTiles.Reserve(Ranges.EcologyCount);
	for (int64 Y = Ranges.TileMin.Y; Y <= Ranges.TileMax.Y; ++Y)
	{
		for (int64 X = Ranges.TileMin.X; X <= Ranges.TileMax.X; ++X)
		{
			Keys.Tiles.Add({ FIntVector(int32(X), int32(Y), 0) });
		}
	}
	for (int64 Y = Ranges.EcologyMin.Y; Y <= Ranges.EcologyMax.Y; ++Y)
	{
		for (int64 X = Ranges.EcologyMin.X; X <= Ranges.EcologyMax.X; ++X)
		{
			Keys.EcologyTiles.Add({ FIntPoint(int32(X), int32(Y)) });
		}
	}
	return Keys;
}

void FVoxelGenerationQuery::GatherStructureTiles(
	const FVoxelGenerationBounds& InBounds,
	TArray<FVoxelGenerationTileKey>& OutTiles)
{
	FVoxelGenerationStructureKeyRange Range;
	FString Error;
	if (!GetStructureKeyRange(InBounds, Range, Error))
	{
		return;
	}
	TArray<FVoxelGenerationTileKey> Tiles;
	Tiles.Reserve(Range.Count);
	for (int64 Y = Range.Min.Y; Y <= Range.Max.Y; ++Y)
	{
		for (int64 X = Range.Min.X; X <= Range.Max.X; ++X)
		{
			Tiles.Add({ FIntVector(int32(X), int32(Y), 0) });
		}
	}
	OutTiles = MoveTemp(Tiles);
}
#endif

int64 FVoxelGenerationQuery::HydrologyKeySide(
	const FVoxelGenerationSettings& InSettings, const uint32 InAlgorithmVersion)
{
	return VoxelHydrology::CoverageSide;
}

FVoxelHydrologyRegionKey FVoxelGenerationQuery::HydrologyTopologyKeyForVoxel(
	const int32 InX, const int32 InY, const FVoxelGenerationSettings& InSettings)
{
	const int32 CellSize = FMath::Max(1, InSettings.HydrologyCellSize);
	const int32 RegionSide = FMath::Max(1, InSettings.HydrologyRegionSide);
	return { FIntPoint(
		VoxelGeneration::FloorDivide(VoxelGeneration::FloorDivide(InX, CellSize), RegionSide),
		VoxelGeneration::FloorDivide(VoxelGeneration::FloorDivide(InY, CellSize), RegionSide)) };
}

FVoxelHydrologyRegionKey FVoxelGenerationQuery::HydrologyKeyForVoxel(
	const int32 InX, const int32 InY, const FVoxelGenerationSettings& InSettings,
	const uint32 InAlgorithmVersion)
{
	return {FIntPoint(VoxelGeneration::FloorDivide(InX, VoxelHydrology::CoverageSide),
		VoxelGeneration::FloorDivide(InY, VoxelHydrology::CoverageSide))};
}

bool FVoxelGenerationQuery::SamplePlanColumn(
	const FIntVector& InPosition,
	FVoxelColumnSample& OutColumn,
	const TAtomic<bool>* InCancel) const
{
	FString Error;
	if (SampleEnvironmentColumn(InPosition.X, InPosition.Y,
		OutColumn, Error, InCancel)) return true;
	FCString::Strncpy(PlanSampleError, Error.IsEmpty() ? TEXT("Voxel plan column sampling failed") : *Error,
		UE_ARRAY_COUNT(PlanSampleError));
	return false;
}

bool FVoxelGenerationQuery::SamplePlanSymbol(
	const FIntVector& InPosition,
	uint32& OutSymbol,
	const TAtomic<bool>* InCancel) const
{
	FVoxelColumnSample Column;
	if (!SamplePlanColumn(InPosition, Column, InCancel)) return false;
	const int32 Density = Samplers.Terrain->SampleDensityQ16(InPosition,
		{ Column.SurfaceZ, Column.DensityHeight, Column.SlopePermille });
	OutSymbol = Density > 0 ? Config->Recipe->Palette.Stone : Config->Recipe->Palette.Air;
	if (Density > 0 && InPosition.Z == Column.SurfaceZ)
	{
		OutSymbol = Column.SurfaceMaterial;
	}
	return true;
}

bool FVoxelGenerationQuery::EnsureHydrologyPlan(
	const FVoxelHydrologyRegionKey& InKey,
	FVoxelHydrologyPlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel, bool bInScheduleHydrologyDependencies) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_QueryHydrologyPlan);
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyValidateConsumer);
		if (!ValidateConsumer(OutError)) return false;
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyBindRecipe);
		if (!Cache->BindHydrologyRecipe(Config->Recipe->RecipeHash, Config->Recipe->AlgorithmVersion, OutError, CacheGeneration)) return false;
	}
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	const auto& Settings = Config->Recipe->Settings;
	const int64 Side = HydrologyKeySide(Settings, Config->Recipe->AlgorithmVersion);
	const FInt64Vector2 Core(int64(InKey.Coordinate.X) * Side, int64(InKey.Coordinate.Y) * Side);
	if (Core.X >= VoxelGeneration::WorldCellMaxExclusive || Core.Y >= VoxelGeneration::WorldCellMaxExclusive ||
		Core.X + Side <= VoxelGeneration::WorldCellMin || Core.Y + Side <= VoxelGeneration::WorldCellMin)
	{
		OutError = TEXT("Invalid hydrology region outside world cell domain");
		return false;
	}
	if (bRequireReadyPlans && Cache->FindHydrology(InKey, OutPlan))
	{
		if (CacheGeneration != Cache->GetHydrologyGeneration())
			{ OutPlan.Reset(); OutError = TEXT("Canceled"); return false; }
		OutError.Reset();
		return true;
	}
	if (bRequireReadyPlans)
	{
		FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::Hydrology,
			FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0));
		OutError = TEXT("DependencyNotReady: Hydrology");
		return false;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyAdvancePlan);
	return Cache->AdvanceHydrologyPlan(InKey, Config.ToSharedRef(), Samplers.Climate.ToSharedRef(), Samplers.Terrain.ToSharedRef(),
		OutPlan, OutError, InCancel, bInScheduleHydrologyDependencies);

}

bool FVoxelGenerationQuery::AdvanceHydrologyComponent(const FVoxelHydrologyRegionKey& InKey,
	const EVoxelHydrologyChannelDetail InDetail, FString& OutError, const TAtomic<bool>* InCancel) const
{
	return AdvanceHydrologyRegion(InKey, InDetail, false, OutError, InCancel);
}

bool FVoxelGenerationQuery::AdvanceScheduledHydrologyRegion(const FVoxelHydrologyRegionKey& InKey,
	const EVoxelGenerationPlanKind InKind, FString& OutError, const TAtomic<bool>* InCancel) const
{
	TOptional<EVoxelHydrologyChannelDetail> Detail;
	switch (InKind)
	{
	case EVoxelGenerationPlanKind::HydrologyPath: Detail = EVoxelHydrologyChannelDetail::Connectivity; break;
	case EVoxelGenerationPlanKind::HydrologyWaterProfile: Detail = EVoxelHydrologyChannelDetail::WaterProfile; break;
	case EVoxelGenerationPlanKind::HydrologyRegionGraph: break;
	default: OutError = TEXT("Invalid scheduled hydrology region fact"); return false;
	}
	return AdvanceHydrologyRegion(InKey, Detail, true, OutError, InCancel);
}

bool FVoxelGenerationQuery::AdvanceHydrologyRegion(const FVoxelHydrologyRegionKey& InKey,
	const TOptional<EVoxelHydrologyChannelDetail> InDetail, const bool bInScheduleGraphs,
	FString& OutError, const TAtomic<bool>* InCancel) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyComponentBatch);
	if (!ValidateConsumer(OutError)) return false;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	FVoxelGenerationWorkspace Scratch(Resources, Consumer);
	TMap<FVoxelHydrologyRegionKey, FVoxelHydrologyPlanPtr> Tiles;
	ON_SCOPE_EXIT { Scratch.FreeMap(Tiles); };
	FString LookupError;
	const auto Lookup = [&](const FVoxelHydrologyRegionKey& Key) -> const FVoxelHydrologyPlan*
	{
		if (const auto* Existing = Tiles.Find(Key)) return Existing->Get();
		FVoxelHydrologyPlanPtr Tile;
		if (!Cache->FindHydrologyTopology(Key, Tile)) return nullptr;
		if (!Scratch.ReserveMap(Tiles, Tiles.Num() + 1, LookupError)) return nullptr;
		return Tiles.Add(Key, MoveTemp(Tile)).Get();
	};
	bool bNeedsTopology = false;
	const auto Request = [&](const FVoxelHydrologyRegionKey& Key, FString& Error)
	{
		if (!LookupError.IsEmpty()) { Error = LookupError; return false; }
		bNeedsTopology = true;
		FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::HydrologyTopology,
			FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0));
		return true;
	};
	// 同一工作批次复用已固定的拓扑。真实输入缺失或共享事实被占用时立即归还执行槽。
	const double Deadline = FPlatformTime::Seconds() + 0.002;
	if (!InDetail.IsSet())
	{
		FVoxelHydrologyRegionGraphPtr Graph;
		if (Cache->AdvanceHydrologyGraph(InKey, Config.ToSharedRef(), Lookup, Request, Graph, OutError, InCancel)) return true;
	}
	else
	{
		bool bNeedsGraph = false;
		const auto RequireGraph = [&](const FVoxelHydrologyRegionKey& Key, FString& Error)
		{
			if (InCancel && InCancel->Load()) { Error = TEXT("Canceled"); return false; }
			FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::HydrologyRegionGraph,
				FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0));
			bNeedsGraph = true;
			return true;
		};
		const FVoxelHydrologyMacroInput::FRequestTile GraphObserver(RequireGraph);
		TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe> Component;
		if (Cache->AdvanceHydrologyComponent(InKey, Config.ToSharedRef(), Lookup, Request, Component, OutError, InCancel,
			InDetail.GetValue(), Deadline, bInScheduleGraphs ? &GraphObserver : nullptr)) return true;
		if (bNeedsGraph && OutError.StartsWith(TEXT("Yielded")))
			OutError = TEXT("DependencyNotReady: hydrology region graph");
	}
	if (bNeedsTopology && OutError.StartsWith(TEXT("Yielded")))
		OutError = TEXT("DependencyNotReady: hydrology component topology");
	return false;
}

bool FVoxelGenerationQuery::CrossesRiverPath(const FIntPoint& From, const FIntPoint& To, bool& OutCrosses, FString& OutError) const
{
	OutCrosses = false;
	OutError.Reset();
	if (!ValidateConsumer(OutError)) return false;
	if (Config->TerrainType == EVoxelTerrainType::Superflat) return true;
	const auto& Settings = Config->Recipe->Settings;
	const int32 Size = Settings.HydrologyCellSize;
	// 河段从汇水格原点连向相邻格。包含窗口边缘外一格，可找到从邻区进入的线段。
	const auto Bound = [Size](int32 V, int Delta)
	{
		return int32(FMath::Clamp<int64>(int64(V) + int64(Delta) * Size, VoxelGeneration::WorldCellMin, VoxelGeneration::WorldCellMaxExclusive - 1));
	};
	const FIntPoint Min(Bound(FMath::Min(From.X, To.X), -1), Bound(FMath::Min(From.Y, To.Y), -1));
	const FIntPoint Max(Bound(FMath::Max(From.X, To.X), 1), Bound(FMath::Max(From.Y, To.Y), 1));
	const auto First = HydrologyTopologyKeyForVoxel(Min.X, Min.Y, Settings).Coordinate;
	const auto Last = HydrologyTopologyKeyForVoxel(Max.X, Max.Y, Settings).Coordinate;
	bool bMissing = false;
	const auto Side = [](const FIntPoint& A, const FIntPoint& B, const FIntPoint& P)
	{
		return (int64(B.X) - A.X) * (int64(P.Y) - A.Y) - (int64(B.Y) - A.Y) * (int64(P.X) - A.X);
	};
	const auto OppositeOrOn = [](int64 A, int64 B) { return A == 0 || B == 0 || (A < 0) != (B < 0); };
	for (int64 X = First.X; X <= Last.X; ++X)
		for (int64 Y = First.Y; Y <= Last.Y; ++Y)
		{
			const FVoxelHydrologyRegionKey Key{FIntPoint(int32(X), int32(Y))};
			TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe> Path;
			if (!Cache->FindHydrologyComponent(Key, EVoxelHydrologyChannelDetail::Connectivity, Path))
			{
				FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::HydrologyPath, FIntVector(int32(X), int32(Y), 0));
				bMissing = true;
				continue;
			}
			const auto& Edges = Path->PathSegments;
			int32 Begin = 0, End = Edges.Num();
			while (Begin < End)
			{
				const int32 Mid = Begin + (End - Begin) / 2;
				if (Edges[Mid].From.X < Min.X) Begin = Mid + 1;
				else End = Mid;
			}
			for (int32 I = Begin; I < Edges.Num() && Edges[I].From.X <= Max.X; ++I)
			{
				const auto& E = Edges[I];
				if (E.From.Y < Min.Y || E.From.Y > Max.Y ||
					FMath::Max(E.From.X, E.To.X) < FMath::Min(From.X, To.X) || FMath::Min(E.From.X, E.To.X) > FMath::Max(From.X, To.X) ||
					FMath::Max(E.From.Y, E.To.Y) < FMath::Min(From.Y, To.Y) || FMath::Min(E.From.Y, E.To.Y) > FMath::Max(From.Y, To.Y)) continue;
				if (OppositeOrOn(Side(From, To, E.From), Side(From, To, E.To)) &&
					OppositeOrOn(Side(E.From, E.To, From), Side(E.From, E.To, To))) OutCrosses = true;
			}
		}
	if (bMissing) OutError = TEXT("DependencyNotReady: road crossing awaits river path");
	return !bMissing;
}

bool FVoxelGenerationQuery::SampleRoutePlanningColumn(int32 InX, int32 InY, FVoxelColumnSample& OutColumn, FString& OutError) const
{
	FVoxelColumnSample Base;
	if (!GetBaseColumn(InX, InY, Base, OutError, nullptr)) return false;
	if (Config->TerrainType == EVoxelTerrainType::Superflat) { OutColumn = Base; return true; }
	const auto& Settings = Config->Recipe->Settings;
	const FVoxelHydrologyRegionKey Key = HydrologyTopologyKeyForVoxel(InX, InY, Settings);
	FVoxelHydrologyPlanPtr Tile;
	if (!Cache->FindHydrologyTopology(Key, Tile))
		FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::HydrologyTopology, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0));
	if (!Tile) { OutError = TEXT("DependencyNotReady: route lake topology"); return false; }
	FVoxelHydrologyInfluence BaseWater;
	Tile->SampleBaseWater(InX, InY, Base.SurfaceZ, BaseWater);
	Base.bLake = BaseWater.bLake;
	Base.bOcean |= BaseWater.bOcean;
	OutColumn = Base;
	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::EnsureHydrologyTopology(const FVoxelHydrologyRegionKey& InKey,
	FVoxelHydrologyPlanPtr& OutPlan, FString& OutError, const TAtomic<bool>* InCancel) const
{
	if (!ValidateConsumer(OutError) ||
		!Cache->BindHydrologyRecipe(Config->Recipe->RecipeHash, Config->Recipe->AlgorithmVersion, OutError, CacheGeneration))
	{
		return false;
	}
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	const FVoxelHydrologyGenerator Generator(Config->Recipe.ToSharedRef(), Samplers.Terrain.ToSharedRef());
	return Cache->GetOrBuildHydrologyTopology(InKey,
		[&](FVoxelHydrologyPlan& Plan, FString& Error)
		{
			const auto Lookup = [&](const FVoxelHydrologyRegionKey& Key, FVoxelHydrologyPlanPtr& Out)
				{ return Cache->FindHydrologyTopology(Key, Out, CacheGeneration); };
			const FVoxelHydrologyGenerator::FFindHeightSource FindHeights(Lookup);
			return Generator.BuildTopology(InKey, Plan, Error, InCancel, Cache->GetControlConsumer().WorldEpoch, CacheGeneration, &FindHeights);
		}, OutPlan, OutError, InCancel);
}

bool FVoxelGenerationQuery::EnsureCavePlan(
	const FVoxelGenerationTileKey& InKey,
	FVoxelCavePlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (!ValidateConsumer(OutError)) return false;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	FVoxelGenerationBounds Bounds;
	if (!MakeTileBounds(InKey, Bounds)) { OutError = TEXT("Invalid cave tile outside world cell domain"); return false; }
	if (bRequireReadyPlans)
	{
		if (Cache->FindCave(InKey, OutPlan))
		{
			OutError.Reset();
			return true;
		}
		FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::Cave, InKey.Coordinate);
		OutError = TEXT("DependencyNotReady: Cave");
		return false;
	}
	return Cache->GetOrBuildCave(InKey,
		[this, Bounds, InCancel](FVoxelCavePlan& Plan, FString& Error)
		{
			TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> Retention;
			if (!Preparing && !RetainHydrologyReads(Bounds, FVoxelCaveGenerator::GetMaximumReach(Config->Recipe->Settings), Retention, Error)) return false;
			FVoxelGenerationRequiredSourceScope RetentionSource(Resources.Get(), Retention ? &Retention->GetResourceLease().Get() : nullptr);
			PlanSampleError[0] = 0;
			auto ColumnSampler = [this, InCancel](
				const FIntVector& Position, FVoxelColumnSample& Column)
			{
				return SamplePlanColumn(Position, Column, InCancel);
			};
			const bool bBuilt = Samplers.Cave->BuildPlan(Bounds, ColumnSampler, Plan, Error, InCancel);
			if (PlanSampleError[0] != 0) Error = PlanSampleError;
			return bBuilt && (PlanSampleError[0] == 0);
		}, OutPlan, OutError, InCancel);
}

bool FVoxelGenerationQuery::EnsureStructurePlan(
	const FVoxelGenerationTileKey& InKey,
	FVoxelStructurePlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (!ValidateConsumer(OutError)) return false;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	FVoxelGenerationBounds Bounds;
	if (!MakeTileBounds(InKey, Bounds)) { OutError = TEXT("Invalid structure tile outside world cell domain"); return false; }
	if (bRequireReadyPlans)
	{
		if (Cache->FindStructure(InKey, OutPlan))
		{
			OutError.Reset();
			return true;
		}
		FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::Structure, InKey.Coordinate);
		OutError = TEXT("DependencyNotReady: Structure");
		return false;
	}
	return Cache->GetOrBuildStructure(InKey,
		[this, Bounds, InCancel](FVoxelStructurePlan& Plan, FString& Error)
		{
			TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> Retention;
			if (!Preparing && !RetainHydrologyReads(Bounds, 0, Retention, Error)) return false;
			FVoxelGenerationRequiredSourceScope RetentionSource(Resources.Get(), Retention ? &Retention->GetResourceLease().Get() : nullptr);
			PlanSampleError[0] = 0;
			auto ColumnSampler = [this, InCancel](
				const FIntVector& Position, FVoxelColumnSample& Column)
			{
				return SamplePlanColumn(Position, Column, InCancel);
			};
			FVoxelStructurePlanner Planner(Config->Recipe.ToSharedRef());
			const bool bBuilt = Planner.BuildPlan(Bounds, ColumnSampler, Plan, Error, InCancel);
			if (PlanSampleError[0] != 0) Error = PlanSampleError;
			return bBuilt && (PlanSampleError[0] == 0);
		}, OutPlan, OutError, InCancel);
}

bool FVoxelGenerationQuery::EnsureFeaturePlan(
	const FVoxelGenerationTileKey& InKey,
	FVoxelFeaturePlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (!ValidateConsumer(OutError)) return false;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	FVoxelGenerationBounds Bounds;
	if (!MakeTileBounds(InKey, Bounds)) { OutError = TEXT("Invalid feature tile outside world cell domain"); return false; }
	if (bRequireReadyPlans)
	{
		if (Cache->FindFeature(InKey, OutPlan))
		{
			OutError.Reset();
			return true;
		}
		FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::Feature, InKey.Coordinate);
		OutError = TEXT("DependencyNotReady: Feature");
		return false;
	}
	return Cache->GetOrBuildFeature(InKey,
		[this, Bounds, InCancel](FVoxelFeaturePlan& Plan, FString& Error)
		{
			int64 Margin = 0;
			for (const auto& Feature : Config->Recipe->Features) Margin = FMath::Max<int64>(Margin, Feature.Placement.Spacing - 1);
			TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> Retention;
			if (!Preparing && !RetainHydrologyReads(Bounds, Margin, Retention, Error)) return false;
			FVoxelGenerationRequiredSourceScope RetentionSource(Resources.Get(), Retention ? &Retention->GetResourceLease().Get() : nullptr);
			PlanSampleError[0] = 0;
			FVoxelGenerationWorkspace SamplesWorkspace;
			TMap<FIntPoint, FVoxelColumnSample> Samples;
			int32 SampleCapacity = 0;
			ON_SCOPE_EXIT { SamplesWorkspace.FreeMap(Samples); };
			auto ColumnSampler = [this, InCancel, &SamplesWorkspace, &Samples, &SampleCapacity](
				const FIntVector& Position, FVoxelColumnSample& Column)
			{
				FString SamplingError;
				const auto Fail = [this](const FString& InError)
				{
					FCString::Strncpy(PlanSampleError, *InError, UE_ARRAY_COUNT(PlanSampleError));
					return false;
				};
				if (!ValidateConsumer(SamplingError)) return Fail(SamplingError);
				if (!FVoxelGenerationPlanningReadScope::CanPublish())
					return Fail(FVoxelGenerationPlanningReadScope::PublishBlockError());
				const FIntPoint XY(Position.X, Position.Y);
				if (const auto* Existing = Samples.Find(XY)) { Column = *Existing; return true; }
				if (!SamplePlanColumn(Position, Column, InCancel)) return false;
				if (!FVoxelGenerationPlanningReadScope::CanPublish())
					return Fail(FVoxelGenerationPlanningReadScope::PublishBlockError());
				if (Samples.Num() == SampleCapacity)
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FeatureColumnCacheGrowth);
					if (SampleCapacity == MAX_int32) return Fail(TEXT("Oversized: feature sample cache capacity"));
					const int32 NextCapacity = int32(FMath::Min<int64>(MAX_int32, FMath::Max<int64>(64, int64(SampleCapacity) * 2)));
					if (!SamplesWorkspace.ReserveMap(Samples, NextCapacity, SamplingError)) return Fail(SamplingError);
					SampleCapacity = NextCapacity;
				}
				Samples.Add(XY, Column);
				return true;
			};
			auto SymbolSampler = [this, &ColumnSampler](
				const FIntVector& Position, uint32& Symbol)
			{
				// 自然列只取决于 XY；每个矿脉格仍用原坐标计算自身密度，不复用方块结果。
				FVoxelColumnSample Column;
				if (!ColumnSampler(Position, Column)) return false;
				const int32 Density = Samplers.Terrain->SampleDensityQ16(Position,
					{Column.SurfaceZ, Column.DensityHeight, Column.SlopePermille});
				Symbol = Density > 0 ? Config->Recipe->Palette.Stone : Config->Recipe->Palette.Air;
				return true;
			};
			FVoxelFeaturePlanner Planner(Config->Recipe.ToSharedRef());
			const bool bBuilt = Planner.BuildPlan(Bounds, ColumnSampler, SymbolSampler,
				Plan, Error, InCancel);
			if (PlanSampleError[0] != 0) Error = PlanSampleError;
			return bBuilt && (PlanSampleError[0] == 0);
		}, OutPlan, OutError, InCancel);
}

bool FVoxelGenerationQuery::EnsureEcologyPlan(
	const FVoxelEcologyTileKey& InKey,
	FVoxelEcologyPlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (!ValidateConsumer(OutError)) return false;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	const FInt64Vector Min(int64(InKey.Coordinate.X) * EcologyTileSide, int64(InKey.Coordinate.Y) * EcologyTileSide,
		Config->Recipe->Settings.MinZ);
	FVoxelGenerationBounds Bounds;
	if (!VoxelGeneration::ClipWorldBounds(Min, FInt64Vector(Min.X + EcologyTileSide, Min.Y + EcologyTileSide,
		Config->Recipe->Settings.MaxZ), Bounds)) { OutError = TEXT("Invalid ecology tile outside world cell domain"); return false; }
	if (bRequireReadyPlans)
	{
		if (Cache->FindEcology(InKey, OutPlan))
		{
			OutError.Reset();
			return true;
		}
		FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::Ecology,
			FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0));
		OutError = TEXT("DependencyNotReady: Ecology");
		return false;
	}
	return Cache->GetOrBuildEcology(InKey,
		[this, Bounds, InCancel](FVoxelEcologyPlan& Plan, FString& Error)
		{
			const auto& EcologySettings = Config->Recipe->Settings.Ecology;
			TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> Retention;
			if (!Preparing && !RetainHydrologyReads(Bounds, FMath::Max(EcologySettings.Grass.PatchRadius, EcologySettings.Flower.PatchRadius), Retention, Error)) return false;
			FVoxelGenerationRequiredSourceScope RetentionSource(Resources.Get(), Retention ? &Retention->GetResourceLease().Get() : nullptr);
			PlanSampleError[0] = 0;
			auto ColumnSampler = [this, InCancel](
				const FIntVector& Position, FVoxelColumnSample& Column)
			{
				return SamplePlanColumn(Position, Column, InCancel);
			};
			auto SymbolSampler = [this, InCancel](
				const FIntVector& Position, uint32& Symbol)
			{
				return SamplePlanSymbol(Position, Symbol, InCancel);
			};
			const bool bBuilt = Samplers.Ecology->BuildPlan(Bounds, ColumnSampler, SymbolSampler,
				Plan, Error, InCancel);
			if (PlanSampleError[0] != 0) Error = PlanSampleError;
			return bBuilt && (PlanSampleError[0] == 0);
		}, OutPlan, OutError, InCancel);
}

#if WITH_DEV_AUTOMATION_TESTS
	bool FVoxelGenerationSamplers::CreateUnfrozen(TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> Recipe,
		const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& Resources,
		const FVoxelGenerationConsumerKey& Consumer, FVoxelGenerationSamplers& OutSamplers, FString& OutError)
	{
		FVoxelGenerationSamplers::FLeases Leases;
		if (Resources)
		{
			FVoxelGenerationRequiredCapacity Required;
			if (!FVoxelGenerationRequiredSourceScope::Collect(*Resources, nullptr, Required, OutError)) return false;
			const uint64 Existing = Required.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)];
			const uint64 Bytes = FVoxelGenerationSamplers::AllocationBytes();
			const uint64 Limit = Resources->Snapshot().Limits.InputBytes;
			if (Existing > Limit || Bytes > Limit - Existing)
			{
				OutError = TEXT("Oversized: generation query native generator replacement");
				return false;
			}
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Root;
			const auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input, Bytes, Root,
				FVoxelGenerationSamplers::Count - 1, Existing, Required.LeaseCount);
			if (Admission != EVoxelTerrainResourceAdmission::Granted)
			{
				OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
					TEXT("CapacityUnachievable: generation query generators and required native input") :
					TEXT("CapacityBlocked: generation query native generators");
				return false;
			}
			const auto Sizes = FVoxelGenerationSamplers::AllocationSizes();
			for (int32 Index = 0; Index < FVoxelGenerationSamplers::Count - 1; ++Index)
			{
				Leases[Index] = Root->Split(Sizes[Index]);
				check(Leases[Index]);
			}
			Leases[FVoxelGenerationSamplers::Count - 1] = MoveTemp(Root);
		}
		OutSamplers.Initialize(Recipe, Leases);
		return true;
	}
#endif

bool FVoxelGenerationQuery::Create(
	TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
	TSharedRef<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> InCache,
	FVoxelGenerationQuery& OutQuery,
	FString& OutError,
	const bool bInUseColumnCache,
	const bool bInRequireReadyHydrology,
	const bool bInRequireReadyPlans,
	const FVoxelGenerationConsumerKey* InConsumer,
	const FVoxelTerrainResourceLease* InRequiredOutputLease)
{
	if (!InConfig->IsValid() ||
		!InConfig->Recipe)
	{
		OutError =
			TEXT("Voxel generation query received an invalid runtime config");

		return false;
	}

	const auto& QueryResources = InCache->GetResources();
	FVoxelGenerationRequiredSourceScope OldSources(OutQuery.Resources.Get(), &OutQuery, EnumerateQueryRequiredSources);
	struct FCreateSources
	{
		const FVoxelGenerationRuntimeConfig& Config;
		const FVoxelGenerationPlanCache& Cache;
		const FVoxelTerrainResourceLease* Output;
	};
	const FCreateSources CreateSources{InConfig.Get(), InCache.Get(),
		QueryResources && InRequiredOutputLease && InRequiredOutputLease->IsOwnedBy(*QueryResources) ? InRequiredOutputLease : nullptr};
	FVoxelGenerationRequiredSourceScope NewSources(QueryResources.Get(), &CreateSources,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Source = *static_cast<const FCreateSources*>(InContext);
			uint64 Bytes;
			int32 Count;
			Source.Cache.GetRequiredInputCapacity(Bytes, Count);
			if (Count) InVisit({&Source.Cache, 0, EVoxelTerrainResourcePool::Input, Bytes, Count});
			FVoxelGenerationRequiredSourceScope::VisitLease(Source.Config.InputLease.Get(), InVisit);
			FVoxelGenerationRequiredSourceScope::VisitLease(Source.Config.RecipeInputLease.Get(), InVisit);
			FVoxelGenerationRequiredSourceScope::VisitLease(Source.Output, InVisit);
		});
	FVoxelGenerationConsumerKey QueryConsumer;
	if (QueryResources)
	{
		if ((InConfig->InputLease && (!InConfig->InputLease->IsOwnedBy(*QueryResources) ||
			InConfig->InputLease->GetPool() != EVoxelTerrainResourcePool::Input)) ||
			(InConfig->RecipeInputLease && (!InConfig->RecipeInputLease->IsOwnedBy(*QueryResources) ||
			InConfig->RecipeInputLease->GetPool() != EVoxelTerrainResourcePool::Input)))
		{
			OutError = TEXT("InvalidResource: frozen generation snapshot belongs to another original Fact ledger");
			return false;
		}
#if !WITH_DEV_AUTOMATION_TESTS
		if (!InConfig->InputLease || !InConfig->RecipeInputLease)
		{
			OutError = TEXT("InvalidResource: generation query requires a pregranted frozen snapshot");
			return false;
		}
#endif
		const auto* ScopeConsumer = FVoxelGenerationConsumerScope::GetConsumerKey();
		const auto* ReadConsumer = FVoxelGenerationPlanningReadScope::GetConsumerKey();
		if (!InConsumer && !ScopeConsumer && !ReadConsumer &&
			!FVoxelGenerationPlanningReadScope::GetTaskStamp())
		{
			OutError = TEXT("InvalidConsumer: generation query requires the original explicit or TLS consumer");
			return false;
		}
		if (!InCache->ResolveConsumer(QueryConsumer, OutError)) return false;
		const FVoxelGenerationConsumerKey* OriginalConsumer = InConsumer ? InConsumer :
			(ScopeConsumer ? ScopeConsumer : ReadConsumer);
		if (OriginalConsumer)
		{
			if (!OriginalConsumer->IsValid() || OriginalConsumer->WorldEpoch != InCache->GetControlConsumer().WorldEpoch ||
				(ScopeConsumer && (!ScopeConsumer->IsValid() || !(*OriginalConsumer == *ScopeConsumer))) ||
				(ReadConsumer && (!ReadConsumer->IsValid() || !(*OriginalConsumer == *ReadConsumer))))
			{
				OutError = TEXT("InvalidConsumer: generation query requires the original World consumer");
				return false;
			}
			QueryConsumer = *OriginalConsumer;
		}
	}
#if !WITH_DEV_AUTOMATION_TESTS
	else
	{
		OutError = TEXT("InvalidConsumer: generation query cache has no resource domain");
		return false;
	}
#endif

	FVoxelGenerationQuery Query;

	Query.Config = InConfig;
	Query.Cache = InCache;
	Query.CacheGeneration = InCache->GetHydrologyGeneration();
	if (!InCache->BindHydrologyRecipe(InConfig->Recipe->RecipeHash, InConfig->Recipe->AlgorithmVersion, OutError, Query.CacheGeneration)) return false;
	Query.Resources = QueryResources;
	Query.Consumer = QueryConsumer;
	if (QueryResources && InRequiredOutputLease && InRequiredOutputLease->IsOwnedBy(*QueryResources))
	{
		Query.RequiredOutputInputBytes = InRequiredOutputLease->GetPool() == EVoxelTerrainResourcePool::Input ? InRequiredOutputLease->Bytes() : 0;
		Query.RequiredOutputLeaseCount = 1;
		Query.RequiredOutputSource = {nullptr, InRequiredOutputLease->Serial(),
			InRequiredOutputLease->GetPool(), InRequiredOutputLease->Bytes()};
	}
	Query.bUseColumnCache = bInUseColumnCache;
	Query.bRequireReadyHydrology = bInRequireReadyHydrology || FVoxelGenerationPlanningReadScope::RequiresReadyPlans();
	Query.bRequireReadyPlans = bInRequireReadyPlans || FVoxelGenerationPlanningReadScope::RequiresReadyPlans();

	if (InConfig->InputLease)
	{
		if (InConfig->Samplers.BoundRecipe != InConfig->Recipe.Get())
		{
			OutError = TEXT("InvalidResource: immutable terrain samplers belong to another recipe");
			return false;
		}
		Query.Samplers = InConfig->Samplers;
	}
#if WITH_DEV_AUTOMATION_TESTS
	else if (!FVoxelGenerationSamplers::CreateUnfrozen(InConfig->Recipe.ToSharedRef(), QueryResources, QueryConsumer, Query.Samplers, OutError)) return false;
#endif

	OutQuery = MoveTemp(Query);

	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::PrepareColumns(
	const FVoxelGenerationBounds& InBounds,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	if (!ValidateConsumer(OutError))
	{
		return false;
	}
	if (!InBounds.IsValid())
	{
		OutError =
			TEXT("Voxel generation query bounds are invalid");

		return false;
	}

	if (InCancel &&
		InCancel->Load())
	{
		OutError =
			TEXT("Canceled");

		return false;
	}

	FPreparedState Candidate;
	Candidate.Bounds = InBounds;
	Candidate.Cancel = InCancel;
	Candidate.bColumnsPrepared = true;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	if (Config->TerrainType != EVoxelTerrainType::Superflat &&
		!RetainHydrologyReads(InBounds, 0, Candidate.HydrologyRetention, OutError)) return false;
	Prepared = MoveTemp(Candidate);

	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::PrepareEnvironmentColumnRead(
	const int32 InX,
	const int32 InY,
	FString& OutError)
{
	if (!ValidateConsumer(OutError)) return false;
	if (!FVoxelGenerationPlanningReadScope::CanPublish())
	{
		OutError = FVoxelGenerationPlanningReadScope::PublishBlockError();
		return false;
	}
	if (!VoxelGeneration::IsWorldCell(InX) || !VoxelGeneration::IsWorldCell(InY))
	{
		OutError = TEXT("Invalid environment read outside world cell domain");
		return false;
	}
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		OutError.Reset();
		return true;
	}
	// 原预检 reader 已持有完整自然闭包；仅冷操作随实际读取增长原保留范围。
	if (!Resources || bRequireReadyHydrology || bRequireReadyPlans)
	{
		OutError.Reset();
		return true;
	}
	if (Prepared.bSymbolsPrepared || !Prepared.Structures.IsEmpty())
	{
		OutError = TEXT("InvalidQueryState: environment read retention cannot replace prepared symbol plans");
		return false;
	}
	const auto& Settings = Config->Recipe->Settings;
	const auto Key = HydrologyKeyForVoxel(InX, InY, Settings, Config->Recipe->AlgorithmVersion);
	const int64 Side = HydrologyKeySide(Settings, Config->Recipe->AlgorithmVersion);
	const int64 X = int64(Key.Coordinate.X) * Side;
	const int64 Y = int64(Key.Coordinate.Y) * Side;
	FVoxelGenerationBounds Bounds{
		{int32(FMath::Max<int64>(VoxelGeneration::WorldCellMin, X)),
			int32(FMath::Max<int64>(VoxelGeneration::WorldCellMin, Y)), 0},
		{int32(FMath::Min<int64>(VoxelGeneration::WorldCellMaxExclusive, X + Side)),
			int32(FMath::Min<int64>(VoxelGeneration::WorldCellMaxExclusive, Y + Side)), 1}};
	if (Prepared.bColumnsPrepared && Prepared.HydrologyRetention)
	{
		if (Prepared.Bounds.Min.X <= Bounds.Min.X && Prepared.Bounds.Min.Y <= Bounds.Min.Y &&
			Prepared.Bounds.Max.X >= Bounds.Max.X && Prepared.Bounds.Max.Y >= Bounds.Max.Y)
		{
			OutError.Reset();
			return true;
		}
		Bounds.Min = Prepared.Bounds.Min.ComponentMin(Bounds.Min);
		Bounds.Max = Prepared.Bounds.Max.ComponentMax(Bounds.Max);
	}
	return PrepareColumns(Bounds, OutError);
}

bool FVoxelGenerationQuery::Prepare(
	const FVoxelGenerationBounds& InBounds,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_QueryPrepare);

	if (!ValidateConsumer(OutError))
	{
		return false;
	}
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		if (!InBounds.IsValid() || (InCancel && InCancel->Load()))
		{
			OutError = InBounds.IsValid() ? TEXT("Canceled") : TEXT("Voxel generation query bounds are invalid");
			return false;
		}
		FPreparedState Candidate;
		Candidate.Bounds = InBounds;
		Candidate.Cancel = InCancel;
		Candidate.bColumnsPrepared = true;
		Candidate.bSymbolsPrepared = true;
		Prepared = MoveTemp(Candidate);
		OutError.Reset();
		return true;
	}
	const FVoxelGenerationSettings& Settings = Config->Recipe->Settings;
	FVoxelGenerationPlanKeyRanges Ranges;
	if (!GetPlanKeyRanges(InBounds, Settings, Ranges, OutError)) return false;
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}

	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FPreparedState Candidate;
	TGuardValue<const FPreparedState*> PreparingGuard(Preparing, &Candidate);
	int64 NaturalMargin = FVoxelCaveGenerator::GetMaximumReach(Settings);
	for (const auto& Feature : Config->Recipe->Features) NaturalMargin = FMath::Max<int64>(NaturalMargin, Feature.Placement.Spacing - 1);
	const int64 EcologyMargin = FMath::Max(Settings.Ecology.Grass.PatchRadius, Settings.Ecology.Flower.PatchRadius);
	FVoxelGenerationBounds NaturalBounds = InBounds;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		NaturalBounds.Min[Axis] = int32(FMath::Clamp<int64>(FMath::Min(
			int64(Ranges.TileMin[Axis]) * GenerationPlanTileSide - NaturalMargin,
			int64(Ranges.EcologyMin[Axis]) * EcologyTileSide - EcologyMargin), VoxelGeneration::WorldCellMin, VoxelGeneration::WorldCellMaxExclusive - 1));
		NaturalBounds.Max[Axis] = int32(FMath::Clamp<int64>(FMath::Max(
			(int64(Ranges.TileMax[Axis]) + 1) * GenerationPlanTileSide + NaturalMargin,
			(int64(Ranges.EcologyMax[Axis]) + 1) * EcologyTileSide + EcologyMargin), VoxelGeneration::WorldCellMin + 1, VoxelGeneration::WorldCellMaxExclusive));
	}
	if (!RetainHydrologyReads(NaturalBounds, 0, Candidate.HydrologyRetention, OutError)) return false;
	const uint64 ExistingInputBytes = GetRequiredInputBytes() + RequiredOutputInputBytes;
	if (!Candidate.Reserve(Resources, Consumer, Ranges.TileCount, Ranges.EcologyCount, false, ExistingInputBytes, GetRequiredInputLeaseCount() + RequiredOutputLeaseCount, OutError))
	{
		return false;
	}
	for (int64 Y = Ranges.TileMin.Y; Y <= Ranges.TileMax.Y; ++Y)
	{
		for (int64 X = Ranges.TileMin.X; X <= Ranges.TileMax.X; ++X)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Canceled");
				return false;
			}
			const FVoxelGenerationTileKey Key{FIntVector(int32(X), int32(Y), 0)};
			FVoxelCavePlanPtr CavePlan;
			if (!EnsureCavePlan(Key, CavePlan, OutError, InCancel)) return false;
			Candidate.Caves.Add(CavePlan);
			FVoxelStructurePlanPtr StructurePlan;
			if (!EnsureStructurePlan(Key, StructurePlan, OutError, InCancel)) return false;
			Candidate.Structures.Add(StructurePlan);
			FVoxelFeaturePlanPtr FeaturePlan;
			if (!EnsureFeaturePlan(Key, FeaturePlan, OutError, InCancel)) return false;
			Candidate.Features.Add(FeaturePlan);
		}
	}

	for (int64 Y = Ranges.EcologyMin.Y; Y <= Ranges.EcologyMax.Y; ++Y)
	{
		for (int64 X = Ranges.EcologyMin.X; X <= Ranges.EcologyMax.X; ++X)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Canceled");
				return false;
			}
			const FVoxelEcologyTileKey Key{FIntPoint(int32(X), int32(Y))};
			FVoxelEcologyPlanPtr Plan;
			if (!EnsureEcologyPlan(Key, Plan, OutError, InCancel)) return false;
			Candidate.Ecology.Add(Plan);
		}
	}

	// 在查询准备阶段剔除无关计划，避免对每个方块重复遍历整圈瓦片的空查询。
	Candidate.Caves.RemoveAll([&InBounds](const FVoxelCavePlanPtr& Plan) { return !Plan || !Plan->AffectsBounds(InBounds); });
	Candidate.Ecology.RemoveAll([&InBounds](const FVoxelEcologyPlanPtr& Plan) { return !Plan || !Plan->AffectsBounds(InBounds); });
	Candidate.Structures.RemoveAll([&InBounds](const FVoxelStructurePlanPtr& Plan) { return !Plan || !Plan->AffectsBounds(InBounds); });
	Candidate.Features.RemoveAll([&InBounds](const FVoxelFeaturePlanPtr& Plan) { return !Plan || !Plan->AffectsBounds(InBounds); });
	const auto CanWriteAtStage = [&](EVoxelGenerationStage Stage)
	{
		switch (Stage)
		{
			case EVoxelGenerationStage::TerrainDensity:
			case EVoxelGenerationStage::Aquifer:
			case EVoxelGenerationStage::Surface:
			case EVoxelGenerationStage::HydrologyRaster:
				return true;
			case EVoxelGenerationStage::Carving:
				return !Candidate.Caves.IsEmpty();
			case EVoxelGenerationStage::BaseEcology:
				return !Candidate.Ecology.IsEmpty();
			case EVoxelGenerationStage::UndergroundStructures:
			case EVoxelGenerationStage::SurfaceStructures:
				return !Candidate.Structures.IsEmpty();
			case EVoxelGenerationStage::UndergroundDecoration:
				if (!Candidate.Caves.IsEmpty() && !Config->Recipe->Ecology.NaturalDecorations.IsEmpty()) return true;
				break;
			default:
				break;
		}
		return Candidate.Features.ContainsByPredicate(
			[Stage](const FVoxelFeaturePlanPtr& Plan) { return Plan->HasWritesAtStage(Stage); });
	};
	for (const auto Stage : SymbolStages)
		if (CanWriteAtStage(Stage)) Candidate.ActiveStages.Add(Stage);
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	Candidate.Bounds = InBounds;
	Candidate.Cancel = InCancel;
	Candidate.bColumnsPrepared = true;
	Candidate.bSymbolsPrepared = true;
	Prepared = MoveTemp(Candidate);

	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::PrepareStructuresOnly(
	const FVoxelGenerationBounds& InBounds,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	if (!ValidateConsumer(OutError))
	{
		return false;
	}
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		if (!InBounds.IsValid() || (InCancel && InCancel->Load()))
		{
			OutError = InBounds.IsValid() ? TEXT("Canceled") : TEXT("Voxel generation query bounds are invalid");
			return false;
		}
		FPreparedState Candidate;
		Candidate.Bounds = InBounds;
		Candidate.Cancel = InCancel;
		Candidate.bColumnsPrepared = true;
		Prepared = MoveTemp(Candidate);
		OutError.Reset();
		return true;
	}

	FVoxelGenerationStructureKeyRange Range;
	if (!GetStructureKeyRange(InBounds, Range, OutError))
	{
		return false;
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FPreparedState Candidate;
	TGuardValue<const FPreparedState*> PreparingGuard(Preparing, &Candidate);
	const uint64 ExistingInputBytes = GetRequiredInputBytes() + RequiredOutputInputBytes;
	if (!Candidate.Reserve(Resources, Consumer, Range.Count, 0, true, ExistingInputBytes, GetRequiredInputLeaseCount() + RequiredOutputLeaseCount, OutError))
	{
		return false;
	}
	FVoxelGenerationBounds NaturalBounds = InBounds;
	for (int32 Axis = 0; Axis < 2; ++Axis)
	{
		NaturalBounds.Min[Axis] = int32(FMath::Clamp<int64>(int64(Range.Min[Axis]) * GenerationPlanTileSide,
			VoxelGeneration::WorldCellMin, VoxelGeneration::WorldCellMaxExclusive - 1));
		NaturalBounds.Max[Axis] = int32(FMath::Clamp<int64>((int64(Range.Max[Axis]) + 1) * GenerationPlanTileSide,
			VoxelGeneration::WorldCellMin + 1, VoxelGeneration::WorldCellMaxExclusive));
	}
	if (!RetainHydrologyReads(NaturalBounds, 0, Candidate.HydrologyRetention, OutError)) return false;
	for (int64 Y = Range.Min.Y; Y <= Range.Max.Y; ++Y)
	{
		for (int64 X = Range.Min.X; X <= Range.Max.X; ++X)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Canceled");
				return false;
			}
			const FVoxelGenerationTileKey Key{FIntVector(int32(X), int32(Y), 0)};
			FVoxelStructurePlanPtr StructurePlan;
			if (!EnsureStructurePlan(Key, StructurePlan, OutError, InCancel)) return false;
			Candidate.Structures.Add(StructurePlan);
		}
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	Candidate.Bounds = InBounds;
	Candidate.Cancel = InCancel;
	Candidate.bColumnsPrepared = true;
	Prepared = MoveTemp(Candidate);

	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::GetBaseColumn(
	const int32 InX,
	const int32 InY,
	FVoxelColumnSample& OutColumn,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_QueryBaseColumn);
	if (!ValidateConsumer(OutError)) return false;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	if (!VoxelGeneration::IsWorldCell(InX) || !VoxelGeneration::IsWorldCell(InY))
	{
		OutError = TEXT("Invalid base column outside world cell domain");
		return false;
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}

	if (!bUseColumnCache)
	{
		if (!ComputeBaseColumn(
			InX,
			InY,
			OutColumn))
		{
			OutError = TEXT("Voxel base column generation failed");
			return false;
		}

		OutError.Reset();
		return true;
	}

	FVoxelBaseColumnEntryPtr Entry;
	if (!Cache->GetOrBuildBaseColumn(
		FIntPoint(InX, InY),
		[this, InX, InY](FVoxelBaseColumnEntry& OutEntry, FString& BuildError)
		{
			OutEntry.Position = FIntPoint(InX, InY);
			if (!ComputeBaseColumn(InX, InY, OutEntry.Column))
			{
				BuildError = TEXT("Voxel base column generation failed");
				return false;
			}
			BuildError.Reset();
			return true;
		},
		Entry,
		OutError,
		InCancel) || !Entry)
	{
		return false;
	}

	OutColumn = Entry->Column;
	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::ComputeBaseColumn(
	const int32 InX,
	const int32 InY,
	FVoxelColumnSample& OutColumn, FVoxelTerrainHeightBatch* InHeights) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ComputeBaseColumn);
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		OutColumn = Config->MakeSuperflatColumn();
		return true;
	}
	FVoxelColumnSample Column;

	Column.Climate =
		Samplers.Climate->Sample(
			InX,
			InY);

	const FVoxelMacroTerrainSample TerrainSample =
		Samplers.Terrain->SampleMacro(
			InX,
			InY,
			Column.Climate, InHeights);
	if (InHeights) InHeights->Remember(InX, InY, TerrainSample.SurfaceZ);

	Column.SurfaceZ =
		TerrainSample.SurfaceZ;

	Column.DensityHeight =
		TerrainSample.DensityHeight;

	Column.SlopePermille =
		TerrainSample.SlopePermille;

	Column.Landform =
		TerrainSample.Landform;

	Column.BiomeIndex =
		Samplers.Biome->Resolve(
			Column.Climate,
			TerrainSample);

	const int32 SeaLevel =
		Config->Recipe->
			Settings.SeaLevel;

	if (Column.SurfaceZ <=
		SeaLevel)
	{
		Column.SurfaceWaterZ =
			SeaLevel;

		Column.bOcean = true;
	}
	else
	{
		static const FIntPoint CoastNeighbors[] =
		{
			FIntPoint(-1, 0),
			FIntPoint(1, 0),
			FIntPoint(0, -1),
			FIntPoint(0, 1)
		};

		for (const FIntPoint& Offset :
			CoastNeighbors)
		{
			FIntPoint Neighbor;
			if (!VoxelGeneration::TryWorldPoint(FInt64Vector2(int64(InX) + Offset.X, int64(InY) + Offset.Y), Neighbor)) continue;
			const int32 Height = InHeights ? InHeights->Sample(Neighbor.X, Neighbor.Y) :
				Samplers.Terrain->SampleSurfaceHeight(Neighbor.X, Neighbor.Y);
			if (Height <= SeaLevel)
			{
				Column.bCoast = true;
				break;
			}
		}
	}

	OutColumn =
		Column;

	return true;
}

bool FVoxelGenerationQuery::ComputeNaturalColumn(
	const int32 InX,
	const int32 InY,
	FVoxelColumnSample& OutColumn,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_NaturalColumn);
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
		OutColumn = Config->MakeSuperflatColumn();
		OutError.Reset();
		return true;
	}
	return GetBaseColumn(InX, InY, OutColumn, OutError, InCancel) &&
		FinishNaturalColumn(InX, InY, OutColumn, OutError, InCancel);
}

bool FVoxelGenerationQuery::SampleFilteredEnvironmentColumn(const int32 InX, const int32 InY,
	TFunctionRef<bool(const FVoxelColumnSample&)> InAcceptBase, bool& OutAccepted,
	FVoxelColumnSample& OutColumn, FString& OutError, const TAtomic<bool>* InCancel) const
{
	OutAccepted = false;
	if (!ValidateConsumer(OutError)) return false;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		OutColumn = Config->MakeSuperflatColumn();
		OutAccepted = InAcceptBase(OutColumn);
		OutError.Reset();
		return true;
	}

	FVoxelColumnSample Column;
	if (!GetBaseColumn(InX, InY, Column, OutError, InCancel))
	{
		return false;
	}

	OutAccepted = InAcceptBase(Column);
	if (!OutAccepted) return true;
	if (!FinishNaturalColumn(InX, InY, Column, OutError, InCancel)) return false;
	OutColumn = Column;
	return true;
}

bool FVoxelGenerationQuery::TryFinishPublishedEnvironmentColumn(const int32 InX, const int32 InY,
	FVoxelColumnSample& InOutBase, bool& bOutReady, FString& OutError) const
{
	bOutReady = false;
	if (!ValidateConsumer(OutError)) return false;
	if (CacheGeneration != Cache->GetHydrologyGeneration())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		bOutReady = true;
		OutError.Reset();
		return true;
	}
	const auto Key = HydrologyKeyForVoxel(InX, InY, Config->Recipe->Settings, Config->Recipe->AlgorithmVersion);
	FVoxelHydrologyPlanPtr Published;
	if (Cache->FindHydrology(Key, Published))
	{
		FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
		FVoxelColumnSample Finished = InOutBase;
		if (!FinishNaturalColumn(InX, InY, Finished, OutError, nullptr, Published.Get())) return false;
		if (CacheGeneration == Cache->GetHydrologyGeneration())
		{
			InOutBase = MoveTemp(Finished);
			bOutReady = true;
			return true;
		}
	}
	if (CacheGeneration != Cache->GetHydrologyGeneration())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	OutError.Reset();
	return true;
}

void FVoxelGenerationQuery::FPublishedHydrologyWindow::VisitRequiredSources(FVoxelGenerationRequiredSourceScope::FVisit Visit) const
{
	for (const auto& Plan : Plans)
		if (Plan) Plan->VisitHydrologyLeases([&Visit](const FVoxelTerrainResourceLease* Lease)
			{ FVoxelGenerationRequiredSourceScope::VisitLease(Lease, Visit); });
}

const FVoxelHydrologyPlan* FVoxelGenerationQuery::FPublishedHydrologyWindow::WaterAt(int32 X, int32 Y,
	const FVoxelGenerationRecipe& Recipe) const
{
	const auto Tile = HydrologyKeyForVoxel(X, Y, Recipe.Settings, Recipe.AlgorithmVersion).Coordinate - First;
	return Plans[Tile.Y * Width + Tile.X].Get();
}

bool FVoxelGenerationQuery::TryCapturePublishedHydrologyWindow(const FIntPoint& Min, const FIntPoint& Max,
	FPublishedHydrologyWindow& Out, bool& bReady, FString& Error) const
{
	bReady = false;
	Error.Reset();
	if (!ValidateConsumer(Error)) return false;
	if (Min.X > Max.X || Min.Y > Max.Y || !VoxelGeneration::IsWorldCell(Min.X) || !VoxelGeneration::IsWorldCell(Min.Y) ||
		!VoxelGeneration::IsWorldCell(Max.X) || !VoxelGeneration::IsWorldCell(Max.Y)) return true;
	if (CacheGeneration != Cache->GetHydrologyGeneration()) { Error = TEXT("Canceled"); return false; }
	FPublishedHydrologyWindow Window;
	Window.ConfigIdentity = Config;
	Window.CacheIdentity = Cache;
	Window.Consumer = Consumer;
	Window.Generation = CacheGeneration;
	Window.Min = Min;
	Window.Max = Max;
	if (Config->TerrainType != EVoxelTerrainType::Superflat)
	{
		const auto& Recipe = *Config->Recipe;
		Window.First = HydrologyKeyForVoxel(Min.X, Min.Y, Recipe.Settings, Recipe.AlgorithmVersion).Coordinate;
		const FIntPoint Last = HydrologyKeyForVoxel(Max.X, Max.Y, Recipe.Settings, Recipe.AlgorithmVersion).Coordinate;
		const int64 Width = int64(Last.X) - Window.First.X + 1;
		const int64 Height = int64(Last.Y) - Window.First.Y + 1;
		if (Width > Window.MaxSide || Height > Window.MaxSide) return true;
		Window.Width = int32(Width);
		for (int32 Y = 0; Y < Height; ++Y)
			for (int32 X = 0; X < Width; ++X)
				if (!Cache->FindHydrology({Window.First + FIntPoint(X, Y)}, Window.Plans[Y * Window.Width + X])) return true;
	}
	if (!IsPublishedHydrologyWindowCurrent(Window)) { Error = TEXT("Canceled"); return false; }
	Out = MoveTemp(Window);
	bReady = true;
	return true;
}

bool FVoxelGenerationQuery::IsPublishedHydrologyWindowCurrent(const FPublishedHydrologyWindow& Window) const
{
	return Config.IsValid() && Cache.IsValid() && Config == Window.ConfigIdentity && Cache == Window.CacheIdentity && Consumer == Window.Consumer &&
		CacheGeneration == Window.Generation && CacheGeneration == Cache->GetHydrologyGeneration();
}

FVoxelTerrainHeightBatch FVoxelGenerationQuery::MakeTerrainHeightBatch() const
{
	return FVoxelTerrainHeightBatch(*Samplers.Terrain);
}

bool FVoxelGenerationQuery::SamplePublishedEnvironmentColumn(int32 X, int32 Y, const FPublishedHydrologyWindow& Window,
	FVoxelColumnSample& Out, FVoxelTerrainHeightBatch* InHeights) const
{
	if (!Window.ConfigIdentity || Window.ConfigIdentity != Config || Window.CacheIdentity != Cache ||
		X < Window.Min.X || Y < Window.Min.Y || X > Window.Max.X || Y > Window.Max.Y ||
		(InHeights && &InHeights->Terrain != Samplers.Terrain.Get())) return false;
	if (!ComputeBaseColumn(X, Y, Out, InHeights)) return false;
	if (!Window.Width) return true;
	FString Error;
	return FinishNaturalColumn(X, Y, Out, Error, nullptr, Window.WaterAt(X, Y, *Config->Recipe));
}

bool FVoxelGenerationQuery::SamplePublishedGroundColumns(TConstArrayView<FIntPoint> Cells, TArrayView<FVoxelColumnSample> Out,
	bool& bReady, FString& Error) const
{
	bReady = false;
	if (Cells.Num() != Out.Num() || Cells.IsEmpty()) { Error = TEXT("Invalid published column batch"); return false; }
	FIntPoint Min = Cells[0], Max = Min;
	for (const FIntPoint& Cell : Cells)
	{
		Min.X = FMath::Min(Min.X, Cell.X); Min.Y = FMath::Min(Min.Y, Cell.Y);
		Max.X = FMath::Max(Max.X, Cell.X); Max.Y = FMath::Max(Max.Y, Cell.Y);
	}
	FPublishedHydrologyWindow Window;
	bool bCaptured = false;
	if (!TryCapturePublishedHydrologyWindow(Min, Max, Window, bCaptured, Error)) return false;
	if (!bCaptured) return true;
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PublishedGroundBatch);
	const auto* Cancel = FVoxelGenerationPlanningReadScope::GetCancellation();
	// 相邻道路采样共享坡度邻点。每个分片保留连续采样，避免短批占用其他规划任务的工作线程。
	constexpr int32 MinimumGroundSamplesPerRange = 32;
	VoxelTerrainParallel::ForRanges(Cells.Num(), MinimumGroundSamplesPerRange, [&](int32 Begin, int32 End)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PublishedGroundBatchLane);
		FVoxelTerrainHeightBatch Heights = MakeTerrainHeightBatch();
		for (int32 Index = Begin; Index < End; ++Index)
		{
			if (Cancel && Cancel->Load()) return;
			if (!Window.Width)
			{
				Out[Index] = Config->MakeSuperflatColumn();
				continue;
			}
			const auto& XY = Cells[Index];
			const auto Terrain = Samplers.Terrain->SampleMacro(XY.X, XY.Y, Heights);
			FVoxelColumnSample Ground;
			Ground.SurfaceZ = Terrain.SurfaceZ;
			Ground.SlopePermille = Terrain.SlopePermille;
			if (Ground.SurfaceZ <= Config->Recipe->Settings.SeaLevel)
			{
				Ground.bOcean = true;
				Ground.SurfaceWaterZ = Config->Recipe->Settings.SeaLevel;
			}
			ApplyPublishedWater(Resources.Get(), *Window.WaterAt(XY.X, XY.Y, *Config->Recipe), XY.X, XY.Y, Ground);
			Out[Index] = Ground;
		}
	});
	if ((Cancel && Cancel->Load()) || !IsPublishedHydrologyWindowCurrent(Window) || !FVoxelGenerationPlanningReadScope::CanPublish())
	{
		Error = FVoxelGenerationPlanningReadScope::CanPublish() ? TEXT("Canceled") : FVoxelGenerationPlanningReadScope::PublishBlockError();
		return false;
	}
	bReady = true;
	return true;
}

bool FVoxelGenerationQuery::FinishNaturalColumn(const int32 InX, const int32 InY, FVoxelColumnSample& InOutColumn,
	FString& OutError, const TAtomic<bool>* InCancel, const FVoxelHydrologyPlan* InPublishedWater) const
{
	if (InPublishedWater) ApplyPublishedWater(Resources.Get(), *InPublishedWater, InX, InY, InOutColumn);
	else if (!ApplyHydrology(InX, InY, InOutColumn, OutError, InCancel)) return false;
	InOutColumn.DensityHeight = InOutColumn.SurfaceZ;
	Samplers.Surface->ResolveColumn(InX, InY, InOutColumn);
	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::ApplyHydrology(
	const int32 InX,
	const int32 InY,
	FVoxelColumnSample& InOutColumn,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_NaturalHydrology);
	const FVoxelHydrologyRegionKey Key = HydrologyKeyForVoxel(
		InX, InY, Config->Recipe->Settings, Config->Recipe->AlgorithmVersion);
	FVoxelHydrologyPlanPtr Plan;
	if (bRequireReadyHydrology)
	{
		if (!ValidateConsumer(OutError)) return false;
		if ((InCancel && InCancel->Load()) || CacheGeneration != Cache->GetHydrologyGeneration())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		if (!Cache->FindHydrology(Key, Plan))
		{
			FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::Hydrology,
				FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0));
			if (MissingHydrologyObserver) MissingHydrologyObserver(MissingHydrologyContext.Get(), Key);
			OutError = TEXT("DependencyNotReady: Hydrology");
			return false;
		}
		if ((InCancel && InCancel->Load()) || CacheGeneration != Cache->GetHydrologyGeneration())
		{
			OutError = TEXT("Canceled");
			return false;
		}
	}
	else if (!EnsureHydrologyPlan(Key, Plan, OutError, InCancel) || !Plan)
	{
		return false;
	}

	ApplyPublishedWater(Resources.Get(), *Plan, InX, InY, InOutColumn);
	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::SampleEnvironmentColumn(
	const int32 InX,
	const int32 InY,
	FVoxelColumnSample& OutColumn,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (!ValidateConsumer(OutError)) return false;
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), this, EnumerateQueryRequiredSources);
	FVoxelGenerationPlanningReadScope ConsumerScope(nullptr, nullptr, InCancel, Resources ? &Consumer : nullptr);
	if (!VoxelGeneration::IsWorldCell(InX) || !VoxelGeneration::IsWorldCell(InY))
	{
		OutError = TEXT("Invalid column outside world cell domain");
		return false;
	}
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		OutColumn = Config->MakeSuperflatColumn();
		OutError.Reset();
		return true;
	}
	if (!bUseColumnCache)
	{
		return ComputeNaturalColumn(
			InX,
			InY,
			OutColumn,
			OutError,
			InCancel);
	}

	FVoxelNaturalColumnEntryPtr Entry;
	if (!Cache->GetOrBuildNaturalColumn(
		FIntPoint(InX, InY),
		[this, InX, InY, InCancel](FVoxelNaturalColumnEntry& OutEntry, FString& BuildError)
		{
			OutEntry.Position = FIntPoint(InX, InY);
			return ComputeNaturalColumn(InX, InY, OutEntry.Column, BuildError, InCancel);
		},
		Entry,
		OutError,
		InCancel) || !Entry)
	{
		return false;
	}
	OutColumn = Entry->Column;
	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::ResolveSurfaceCandidate(
	const int32 InX,
	const int32 InY,
	FVoxelSurfaceCandidate& OutCandidate,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	FVoxelColumnSample Column;
	if (!SampleEnvironmentColumn(InX, InY, Column, OutError, InCancel))
	{
		return false;
	}
	OutCandidate.XY = FIntPoint(InX, InY);
	OutCandidate.GroundZ = Column.SurfaceZ;
	OutCandidate.WaterZ = Column.SurfaceWaterZ;
	OutCandidate.SlopePermille = Column.SlopePermille;
	OutCandidate.BiomeIndex = Column.BiomeIndex;
	OutCandidate.bRiver = Column.bRiver;
	OutCandidate.bLake = Column.bLake;
	OutCandidate.bOcean = Column.bOcean;
	OutCandidate.bCoast = Column.bCoast;
	OutCandidate.bValid = OutCandidate.GroundZ >= Config->Recipe->Settings.MinZ &&
		int64(OutCandidate.GroundZ) < int64(Config->Recipe->Settings.MaxZ) - 2;
	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::IsInsidePreparedXY(
	const int32 InX,
	const int32 InY) const
{
	return
		InX >= Prepared.Bounds.Min.X &&
		InY >= Prepared.Bounds.Min.Y &&
		InX < Prepared.Bounds.Max.X &&
		InY < Prepared.Bounds.Max.Y;
}

TConstArrayView<FVoxelStructurePlanPtr>
FVoxelGenerationQuery::GetPreparedStructurePlans() const
{
	return Prepared.Structures;
}

bool FVoxelGenerationQuery::SampleColumn(
	const int32 InX,
	const int32 InY,
	FVoxelColumnSample& OutColumn,
	FString& OutError) const
{
	if (!Prepared.bColumnsPrepared)
	{
		OutError =
			TEXT("Voxel generation column query is not prepared");

		return false;
	}

	if (!SampleEnvironmentColumn(
		InX,
		InY,
		OutColumn,
		OutError,
		Prepared.Cancel))
	{
		return false;
	}
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		OutError.Reset();
		return true;
	}

	const FVoxelAquiferSample Sample =
		Samplers.Aquifer->Sample(
			FIntVector(
				InX,
				InY,
				OutColumn.SurfaceZ),
			OutColumn,
			0);

	OutColumn.GroundWaterZ =
		Sample.SurfaceZ;

	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::SampleSymbol(
	const FIntVector& InPosition,
	uint32& OutValue,
	FString& OutError) const
{
	if (!Prepared.bSymbolsPrepared ||
		!Prepared.Bounds.Contains(
			InPosition))
	{
		OutError =
			TEXT("Voxel generation position is outside prepared symbol bounds");

		return false;
	}

	FVoxelColumnSample Column;

	if (!SampleEnvironmentColumn(
		InPosition.X,
		InPosition.Y,
		Column,
		OutError,
		Prepared.Cancel))
	{
		return false;
	}

	return ResolveSymbol(InPosition, Column, OutValue, OutError);
}

bool FVoxelGenerationQuery::SampleEcologyOwnership(const FIntVector& InPosition, const FVoxelStableId& InOwner,
	uint32& OutValue, bool& bOutOwned, FString& OutError) const
{
	bOutOwned = false;
	FVoxelStableId Owner;
	if (!SampleEcologyOwner(InPosition, OutValue, Owner, OutError)) return false;
	bOutOwned = InOwner.IsValid() && Owner == InOwner;
	return true;
}

bool FVoxelGenerationQuery::SampleEcologyOwner(const FIntVector& InPosition, uint32& OutValue,
	FVoxelStableId& OutOwner, FString& OutError, EVoxelEcologySourceKind* OutSourceKind) const
{
	OutOwner = {};
	if (OutSourceKind) *OutSourceKind = EVoxelEcologySourceKind::None;
	EVoxelEcologySourceKind SourceKind = EVoxelEcologySourceKind::None;
	bool bOwned = false;
	if (!Prepared.bSymbolsPrepared || !Prepared.Bounds.Contains(InPosition))
	{
		OutError = TEXT("Voxel generation position is outside prepared symbol bounds");
		return false;
	}
	FVoxelColumnSample Column;
	if (!SampleEnvironmentColumn(InPosition.X, InPosition.Y, Column, OutError, Prepared.Cancel)) return false;
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
		return ResolveSymbol(InPosition, Column, OutValue, OutError);

	const FVoxelCaveCellSample Cave = SampleCaveCells(Prepared.Caves, InPosition);
	uint32 Value = Config->Recipe->Palette.Air;
	for (const EVoxelGenerationStage Stage : SymbolStages)
	{
		if (Stage == EVoxelGenerationStage::BaseEcology && uint16(Value) == Config->Recipe->Palette.Air)
		{
			if (!Cave.IsCarved())
			{
				for (const FVoxelEcologyPlanPtr& Plan : Prepared.Ecology)
				{
					const FVoxelEcologyPlanWrite* Write = Plan ? Plan->FindWrite(InPosition) : nullptr;
					if (!Write) continue;
					OutOwner = Write->OwnerId;
					SourceKind = Write->SourceKind;
					bOwned = OutOwner.IsValid();
					break;
				}
			}
		}
		else if (bOwned && (Stage == EVoxelGenerationStage::UndergroundStructures || Stage == EVoxelGenerationStage::SurfaceStructures))
		{
			for (const FVoxelStructurePlanPtr& Plan : Prepared.Structures)
			{
				uint32 PlannedValue = 0;
				if (Plan && (Plan->IsCleared(InPosition, Stage) || Plan->Sample(InPosition, Stage, PlannedValue)))
				{
					bOwned = false;
					break;
				}
			}
		}
		else if (bOwned && Stage > EVoxelGenerationStage::SurfaceStructures)
		{
			for (const FVoxelFeaturePlanPtr& Plan : Prepared.Features)
			{
				uint32 PlannedValue = 0;
				if (Plan && Plan->Sample(InPosition, Stage, PlannedValue) &&
					!((Stage == EVoxelGenerationStage::Vegetation || Stage == EVoxelGenerationStage::SurfaceDecoration) &&
						uint16(Value) != Config->Recipe->Palette.Air))
				{
					bOwned = false;
					break;
				}
			}
		}
		const uint32 Previous = Value;
		bool bNaturalDecoration = false;
		if (!ApplyStage(Stage, InPosition, Column, Cave, Value, OutError, &bNaturalDecoration)) return false;
		if (bOwned && Stage > EVoxelGenerationStage::BaseEcology && Value != Previous) bOwned = false;
		if (bNaturalDecoration && uint16(Previous) == Config->Recipe->Palette.Air)
		{
			OutOwner = VoxelGeneration::MakeStableId(Config->Recipe->Settings.Seed, InPosition, 0x434156454445434Full);
			SourceKind = EVoxelEcologySourceKind::CaveDecoration;
			bOwned = OutOwner.IsValid();
		}
	}
	if (!bOwned) OutOwner = {};
	if (OutSourceKind && bOwned) *OutSourceKind = SourceKind;
	OutValue = Value;
	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::SampleColumnSymbols(
	const FIntPoint& InColumn,
	const int32 InMinZ,
	const TArrayView<uint32> OutValues,
	FString& OutError,
	const FVoxelColumnSample* InNaturalColumn) const
{
	const int32 InCount = OutValues.Num();
	if (!Prepared.bSymbolsPrepared || InCount <= 0 ||
		!Prepared.Bounds.Contains(FIntVector(InColumn.X, InColumn.Y, InMinZ)) ||
		static_cast<int64>(InMinZ) + InCount > Prepared.Bounds.Max.Z)
	{
		OutError = TEXT("Voxel symbol column is outside prepared bounds");
		return false;
	}
	FVoxelColumnSample Column;
	if (InNaturalColumn)
	{
		if (!ValidateConsumer(OutError)) return false;
		if ((Prepared.Cancel && Prepared.Cancel->Load()) || CacheGeneration != Cache->GetHydrologyGeneration())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		Column = *InNaturalColumn;
	}
	else if (!SampleEnvironmentColumn(InColumn.X, InColumn.Y, Column, OutError, Prepared.Cancel))
	{
		return false;
	}
	const bool bNoPlannedWrites = Prepared.Ecology.IsEmpty() && Prepared.Structures.IsEmpty() && Prepared.Features.IsEmpty();
	int32 SampleCount = InCount;
	if (bNoPlannedWrites)
	{
		// 高于地形和各水面后，洞穴与地下装饰也无法写入；项目和存档覆盖仍在之后应用。
		const int64 LastNaturalZ = FMath::Max(
			FMath::Max(int64(Column.DensityHeight), int64(Column.SurfaceZ) - 8),
			int64(FMath::Max(Column.SurfaceWaterZ, Config->Recipe->Settings.LavaCeiling)));
		SampleCount = int32(FMath::Clamp<int64>(LastNaturalZ - InMinZ + 1, 0, InCount));
	}
	for (int32 Index = 0; Index < SampleCount; ++Index)
	{
		if (Prepared.Cancel && Prepared.Cancel->Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		const FIntVector Position(InColumn.X, InColumn.Y, InMinZ + Index);
		if (Config->TerrainType != EVoxelTerrainType::Superflat)
		{
			const FVoxelCaveCellSample Cave = SampleCaveCells(Prepared.Caves, Position);
			uint32 Value = Config->Recipe->Palette.Air;
			for (const EVoxelGenerationStage Stage : Prepared.ActiveStages)
			{
				if (!ApplyStage(Stage, Position, Column, Cave, Value, OutError)) return false;
			}
			OutValues[Index] = Value;
		}
		else if (!ResolveSymbol(Position, Column, OutValues[Index], OutError)) return false;
	}
	if (Prepared.Cancel && Prepared.Cancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	for (int32 Index = SampleCount; Index < InCount; ++Index)
	{
		OutValues[Index] = Config->Recipe->Palette.Air;
	}
#if !UE_BUILD_SHIPPING
	static const bool bValidateColumnFastPath = FParse::Param(FCommandLine::Get(), TEXT("ValidateVoxelAirColumns"));
	const bool bReducedStages = Config->TerrainType != EVoxelTerrainType::Superflat && Prepared.ActiveStages.Num() < UE_ARRAY_COUNT(SymbolStages);
	if (bValidateColumnFastPath && (bReducedStages || SampleCount < InCount) &&
		(GetTypeHash(FIntVector(InColumn.X, InColumn.Y, InMinZ)) & 2047u) == 0)
	{
		for (int32 Index = bReducedStages ? 0 : SampleCount; Index < InCount; ++Index)
		{
			uint32 Reference = 0;
			if (!ResolveSymbol(FIntVector(InColumn.X, InColumn.Y, InMinZ + Index), Column, Reference, OutError)) return false;
			if (Reference != OutValues[Index])
			{
				OutError = FString::Printf(TEXT("Voxel column fast path mismatch at (%d,%d,%d): sampled=%u reference=%u"),
					InColumn.X, InColumn.Y, InMinZ + Index, OutValues[Index], Reference);
				return false;
			}
		}
		static TAtomic<uint64> CheckedColumns{0};
		const uint64 Checked = CheckedColumns.IncrementExchange() + 1;
		if ((Checked & (Checked - 1)) == 0)
		{
			UE_LOG(LogTemp, Display, TEXT("Voxel column fast path reference checks: %llu"), Checked);
		}
	}
#endif
	OutError.Reset();
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
bool FVoxelGenerationQuery::SampleColumnSymbols(const FIntPoint& InColumn, const int32 InMinZ,
	const int32 InCount, TArray<uint32>& OutValues, FString& OutError) const
{
	if (Resources)
	{
		OutError = TEXT("InvalidResource: bound generation query requires a caller-owned symbol span");
		return false;
	}
	if (InCount <= 0)
	{
		OutError = TEXT("Voxel symbol column count is invalid");
		return false;
	}
	TArray<uint32> Values;
	Values.SetNumUninitialized(InCount);
	if (!SampleColumnSymbols(InColumn, InMinZ, MakeArrayView(Values), OutError))
	{
		return false;
	}
	OutValues = MoveTemp(Values);
	return true;
}
#endif

bool FVoxelGenerationQuery::ResolveSymbol(const FIntVector& InPosition, const FVoxelColumnSample& Column,
	uint32& OutValue, FString& OutError) const
{
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		OutValue = InPosition.Z == VoxelGeneration::SuperflatSurfaceZ ?
			Config->Recipe->Palette.Grass : Config->Recipe->Palette.Air;
		OutError.Reset();
		return true;
	}
	const FVoxelCaveCellSample Cave = SampleCaveCells(Prepared.Caves, InPosition);
	uint32 Value =
		Config->Recipe->
			Palette.Air;

	for (const EVoxelGenerationStage Stage :
		SymbolStages)
	{
		if (!ApplyStage(
			Stage,
			InPosition,
			Column,
			Cave,
			Value,
			OutError))
		{
			return false;
		}
	}

	OutValue =
		Value;

	OutError.Reset();
	return true;
}

bool FVoxelGenerationQuery::ApplyStage(
	const EVoxelGenerationStage InStage,
	const FIntVector& InPosition,
	const FVoxelColumnSample& InColumn,
	const FVoxelCaveCellSample& InCave,
	uint32& InOutValue,
	FString& OutError,
	bool* OutNaturalDecoration) const
{
	if (OutNaturalDecoration) *OutNaturalDecoration = false;
	const FVoxelGenerationPalette& Palette =
		Config->Recipe->Palette;
	if (InStage == EVoxelGenerationStage::UndergroundDecoration)
	{
		auto Cavity = [&](const FIntVector& Position)
		{
			return Position == InPosition ? InCave.IsCarved() : SampleCaveCells(Prepared.Caves, Position).IsCarved();
		};
		auto Protected = [&](const FIntVector& Position)
		{
			if (Position == InPosition ? InCave.IsProtected() : SampleCaveCells(Prepared.Caves, Position).IsProtected()) return true;
			for (const FVoxelStructurePlanPtr& Plan : Prepared.Structures)
			{
				if (Plan && (Plan->IsCleared(Position, EVoxelGenerationStage::UndergroundStructures) || Plan->IsCleared(Position, EVoxelGenerationStage::SurfaceStructures))) return true;
			}
			return false;
		};
		const uint32 Previous = InOutValue;
		InOutValue = FVoxelNaturalDecoration::Resolve(*Config->Recipe, InColumn, InPosition, InOutValue, Cavity, Protected);
		if (OutNaturalDecoration) *OutNaturalDecoration = InOutValue != Previous;
	}

	switch (InStage)
	{
	case EVoxelGenerationStage::TerrainDensity:
	{
		const FVoxelMacroTerrainSample Macro {
			InColumn.SurfaceZ,
			InColumn.DensityHeight,
			InColumn.SlopePermille
		};

		InOutValue =
			Samplers.Terrain->SampleDensityQ16(
				InPosition,
				Macro) > 0
				? Palette.Stone
				: Palette.Air;

		break;
	}

	case EVoxelGenerationStage::Aquifer:
		if ((InOutValue & 0xffffu) ==
			Palette.Air)
		{
			const FVoxelAquiferSample Sample =
				Samplers.Aquifer->Sample(
					InPosition,
					InColumn,
					-1);

			if (Sample.Fluid ==
				EVoxelFluidKind::Water)
			{
				InOutValue =
					Palette.Water;
			}
			else if (
				Sample.Fluid ==
				EVoxelFluidKind::Lava)
			{
				InOutValue =
					Palette.Lava;
			}
		}
		break;

	case EVoxelGenerationStage::Surface:
		if ((InOutValue & 0xffffu) !=
				Palette.Air &&
			InPosition.Z <=
				InColumn.SurfaceZ)
		{
			InOutValue =
				Samplers.Surface->ResolveSymbol(
					InPosition,
					InColumn,
					int64(InColumn.SurfaceZ) -
						InPosition.Z);
		}
		break;

	case EVoxelGenerationStage::Carving:
	{
		if (InCave.IsCarved())
		{
			InOutValue = Palette.Air;
			if (InCave.Kind == EVoxelCaveCell::NaturalCavity)
			{
				const FVoxelAquiferSample Fluid = Samplers.Aquifer->Sample(InPosition, InColumn, -1);
				if (Fluid.Fluid == EVoxelFluidKind::Water) InOutValue = Palette.Water;
				else if (Fluid.Fluid == EVoxelFluidKind::Lava) InOutValue = Palette.Lava;
			}
		}
		else if (InCave.Kind == EVoxelCaveCell::PassageFloor && InPosition.Z <= InColumn.SurfaceZ)
		{
			const uint16 Symbol = uint16(InOutValue);
			if (Symbol == Palette.Air || Symbol == Palette.Water || Symbol == Palette.Lava) InOutValue = Palette.Stone;
		}
		break;
	}

	case EVoxelGenerationStage::HydrologyRaster:
		if (InColumn.SurfaceWaterZ !=
				MIN_int32 &&
			InPosition.Z >
				InColumn.SurfaceZ &&
			InPosition.Z <=
				InColumn.SurfaceWaterZ)
		{
			InOutValue =
				Palette.Water;
		}
		break;

	case EVoxelGenerationStage::BaseEcology:
		if (static_cast<uint16>(InOutValue & 0xffffu) != Palette.Air)
		{
			break;
		}
		if (InCave.IsCarved())
		{
			return true;
		}
		for (const FVoxelEcologyPlanPtr& Plan : Prepared.Ecology)
		{
			uint32 PlannedValue = 0;
			if (Plan && Plan->Sample(InPosition, PlannedValue))
			{
				InOutValue = PlannedValue;
				break;
			}
		}
		break;

	case EVoxelGenerationStage::UndergroundStructures:
	case EVoxelGenerationStage::SurfaceStructures:
		for (const FVoxelStructurePlanPtr& Plan :
			Prepared.Structures)
		{
			if (!Plan)
			{
				continue;
			}

			if (Plan->IsCleared(
				InPosition,
				InStage))
			{
				InOutValue =
					Palette.Air;
			}

			uint32 PlannedValue = 0;

			if (Plan->Sample(
				InPosition,
				InStage,
				PlannedValue))
			{
				InOutValue =
					PlannedValue;
			}
		}
		break;

	default:
		for (const FVoxelFeaturePlanPtr& Plan :
			Prepared.Features)
		{
			uint32 PlannedValue = 0;

			if (!Plan ||
				!Plan->Sample(
					InPosition,
					InStage,
					PlannedValue))
			{
				continue;
			}
			if (InCave.IsProtected())
			{
				continue;
			}

			if ((InStage == EVoxelGenerationStage::Vegetation ||
				 InStage == EVoxelGenerationStage::SurfaceDecoration) &&
				static_cast<uint16>(InOutValue & 0xffffu) != Palette.Air)
			{
				continue;
			}

			InOutValue = PlannedValue;
			if (OutNaturalDecoration) *OutNaturalDecoration = false;
		}
		break;
	}

	OutError.Reset();
	return true;
}
