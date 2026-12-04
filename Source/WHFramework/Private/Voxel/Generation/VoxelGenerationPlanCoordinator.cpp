#include "Voxel/Generation/VoxelGenerationPlanCoordinator.h"

#include "HAL/PlatformTime.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Generation/Caves/VoxelCaveGenerator.h"
#include "Voxel/Generation/Hydrology/VoxelHydrologyComponent.h"
#include "Voxel/Generation/Hydrology/VoxelHydrologyMacroInput.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationQuery.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "VoxelHydrologyWait.h"

namespace
{
	constexpr int32 MaximumHydrologyDependencies = 4096;

	bool HasValidSourcePriority(const FVoxelTerrainServicePriority& InPriority)
	{
		return InPriority.SourceStableKey.IsValid() && FMath::IsFinite(InPriority.DistanceCells) &&
			InPriority.DistanceCells >= 0.0 && FMath::IsFinite(InPriority.ForwardScore) &&
			InPriority.Band >= EVoxelTerrainServiceBand::P0 && InPriority.Band <= EVoxelTerrainServiceBand::P6;
	}

	bool IsHydrologyComponent(const EVoxelGenerationPlanKind Kind)
	{
		return Kind == EVoxelGenerationPlanKind::HydrologyPath || Kind == EVoxelGenerationPlanKind::HydrologyWaterProfile;
	}

	bool IsHydrologyRegionFact(const EVoxelGenerationPlanKind Kind)
	{
		return IsHydrologyComponent(Kind) || Kind == EVoxelGenerationPlanKind::HydrologyRegionGraph;
	}

	int32 MaximumMissingPerExecution(const FVoxelGenerationPlanDependency& Dependency, const FVoxelGenerationSettings& Settings)
	{
		const auto Kind = Dependency.Kind;
		if (Kind == EVoxelGenerationPlanKind::HydrologyTopology) return 0;
		if (Kind == EVoxelGenerationPlanKind::Hydrology)
		{
			// Topology and water profiles are requested in separate steps.
			FIntPoint First, Last;
			int32 Count = 0;
			FVoxelGenerationPlanCache::GetCoverageTopologyRange(Dependency.HydrologyKey, Settings, First, Last, Count);
			return FMath::Max(FVoxelGenerationPlanCache::MaximumCoverageProfileBatch, Count);
		}
		return IsHydrologyRegionFact(Kind) ? FVoxelHydrologyMacroInput::MaximumRegionInputTiles : MaximumHydrologyDependencies;
	}

	EVoxelGenerationPlanKind GetPrerequisiteKind(const FVoxelGenerationPlanDependency& InFact)
	{
		if (InFact.Kind == EVoxelGenerationPlanKind::Hydrology) return EVoxelGenerationPlanKind::HydrologyWaterProfile;
		if (IsHydrologyRegionFact(InFact.Kind)) return EVoxelGenerationPlanKind::HydrologyTopology;
		return EVoxelGenerationPlanKind::Hydrology;
	}

	bool OwnsHydrologyBuild(const EVoxelGenerationPlanKind Kind)
	{
		return Kind == EVoxelGenerationPlanKind::Hydrology || IsHydrologyRegionFact(Kind);
	}

	FIntPoint PrerequisiteRetentionCenter(const FVoxelGenerationPlanDependency& InDependency, const FVoxelGenerationSettings& Settings)
	{
		const int64 Side = InDependency.Kind == EVoxelGenerationPlanKind::Hydrology ? VoxelHydrology::CoverageSide :
			IsHydrologyRegionFact(InDependency.Kind) ? int64(Settings.HydrologyCellSize) * Settings.HydrologyRegionSide :
			InDependency.Kind == EVoxelGenerationPlanKind::Ecology ? FVoxelGenerationQuery::EcologyTileSide :
			FVoxelGenerationQuery::GenerationPlanTileSide;
		const auto Coordinate = InDependency.Coordinate();
		return FIntPoint(int32(FMath::Clamp<int64>(int64(Coordinate.X) * Side, MIN_int32, MAX_int32)),
			int32(FMath::Clamp<int64>(int64(Coordinate.Y) * Side, MIN_int32, MAX_int32)));
	}

	struct FPlanReadDependencies final : FVoxelTaskCustomPayload
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		TArray<FVoxelGenerationPlanDependency> Missing;
		uint64 PeakBytes = 0;
		uint64 RequiredInputBytes = 0;
		int32 RequiredLeaseCount = 0;
		bool bOverflow = false;
		TAtomic<bool> bWaitingCapacity{false};
		TAtomic<uint64> CapacityVersion{0};
		FVoxelHydrologyWait HydrologyWait;
		virtual uint64 GetAllocatedBytes() const override
		{
			return VoxelBoundedAllocation::WorkerSharedBytes<FPlanReadDependencies>() + VoxelGenerationAllocation::AllocatedBytes(Missing);
		}
		virtual uint64 GetResourceAccountedBytes() const override { return GetAllocatedBytes(); }
		void ReleaseMissing()
		{
			Missing.Empty();
			verify(Lease->Resize(VoxelBoundedAllocation::WorkerSharedBytes<FPlanReadDependencies>()));
		}
	};

	FVoxelGenerationPlanDependency MakeDependency(
		const EVoxelGenerationPlanKind InKind,
		const FIntVector& InCoordinate)
	{
		FVoxelGenerationPlanDependency Dependency;
		Dependency.Kind = InKind;
		switch (InKind)
		{
		case EVoxelGenerationPlanKind::Hydrology:
		case EVoxelGenerationPlanKind::HydrologyPath:
		case EVoxelGenerationPlanKind::HydrologyWaterProfile:
		case EVoxelGenerationPlanKind::HydrologyRegionGraph:
		case EVoxelGenerationPlanKind::HydrologyTopology:
			Dependency.HydrologyKey.Coordinate = FIntPoint(InCoordinate.X, InCoordinate.Y);
			break;
		case EVoxelGenerationPlanKind::Ecology:
			Dependency.EcologyKey.Coordinate = FIntPoint(InCoordinate.X, InCoordinate.Y);
			break;
		default:
			Dependency.TileKey.Coordinate = InCoordinate;
			break;
		}
		Dependency.StableHash = VoxelGeneration::MakeSeed(0, InCoordinate,
			0x965fe9283ac50d17ull ^ static_cast<uint64>(InKind));
		return Dependency;
	}
}

bool FVoxelGenerationPlanDependency::operator==(
	const FVoxelGenerationPlanDependency& InOther) const
{
	return Kind == InOther.Kind && Coordinate() == InOther.Coordinate();
}

FIntVector FVoxelGenerationPlanDependency::Coordinate() const
{
	switch (Kind)
	{
	case EVoxelGenerationPlanKind::Hydrology:
	case EVoxelGenerationPlanKind::HydrologyPath:
	case EVoxelGenerationPlanKind::HydrologyWaterProfile:
	case EVoxelGenerationPlanKind::HydrologyRegionGraph:
	case EVoxelGenerationPlanKind::HydrologyTopology:
		return FIntVector(HydrologyKey.Coordinate.X, HydrologyKey.Coordinate.Y, 0);
	case EVoxelGenerationPlanKind::Ecology:
		return FIntVector(EcologyKey.Coordinate.X, EcologyKey.Coordinate.Y, 0);
	default:
		return TileKey.Coordinate;
	}
}

FVoxelGenerationPlanCoordinator::FVoxelGenerationPlanCoordinator(
	FVoxelTaskScheduler& InScheduler,
	TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
	TSharedRef<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> InCache,
	const uint64 InWorldEpoch)
	: Scheduler(InScheduler)
	, Config(InConfig)
	, Cache(InCache)
	, WorldEpoch(InWorldEpoch)
	, Resources(InScheduler.GetRuntimeResources())
	, ControlConsumer{EVoxelGenerationConsumerKind::WorldFact, InWorldEpoch, FGuid::NewGuid(), 1,
		EVoxelGenerationSpatialKind::Column, FIntVector::ZeroValue, FIntVector::ZeroValue, 1}
	, PriorityGraph(Resources, ControlConsumer)
{
}

FVoxelGenerationPlanCoordinator::~FVoxelGenerationPlanCoordinator()
{
	Reset();
}

void FVoxelGenerationPlanCoordinator::VisitControlSources(const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
{
	const auto& Owner = *static_cast<const FVoxelGenerationPlanCoordinator*>(InContext);
	uint64 CacheBytes;
	int32 CacheLeaseCount;
	Owner.Cache->GetRequiredInputCapacity(CacheBytes, CacheLeaseCount);
	if (CacheLeaseCount) InVisit({&Owner.Cache.Get(), 0, EVoxelTerrainResourcePool::Input, CacheBytes, CacheLeaseCount});
	for (const auto* Lease : {Owner.Config->InputLease.Get(), Owner.Config->RecipeInputLease.Get()})
		if (Lease && Lease->IsOwnedBy(Owner.Resources.Get())) FVoxelGenerationRequiredSourceScope::VisitLease(Lease, InVisit);
	if (Owner.Storage)
		for (const auto* Lease : {Owner.Storage->ResourceLease.Get(), Owner.Storage->StatesLease.Get(), Owner.Storage->ConsumersLease.Get(),
			Owner.Storage->FactsLease.Get(), Owner.Storage->EnvironmentLease.Get()})
			if (Lease && Lease->IsOwnedBy(Owner.Resources.Get())) FVoxelGenerationRequiredSourceScope::VisitLease(Lease, InVisit);
}

bool FVoxelGenerationPlanCoordinator::PrepareStorage(FString& OutError)
{
	check(IsInGameThread());

	const auto CacheResources = Cache->GetResources();
	if (CacheResources && (CacheResources.Get() != &Resources.Get() ||
		Cache->GetControlConsumer().WorldEpoch != WorldEpoch))
	{
		OutError = TEXT("Invalid original generation cache resource or world identity");
		return false;
	}
	if (!Cache->BindHydrologyRecipe(Config->Recipe->RecipeHash, Config->Recipe->AlgorithmVersion, OutError)) return false;
	if (Storage) return true;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	FVoxelGenerationRequiredSourceScope RootSources(&Resources.Get(), this, &VisitControlSources);
	FVoxelGenerationRequiredCapacity Required;
	if (!FVoxelGenerationRequiredSourceScope::Collect(Resources.Get(), nullptr, Required, OutError)) return false;
	const auto Admission = Resources->TryAcquire(ControlConsumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<FStorage>(), Lease, 0,
		Required.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: generation coordinator storage") :
			Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? TEXT("CapacityUnachievable: generation coordinator storage and original roots") :
			TEXT("InvalidRequest: generation coordinator storage");
		return false;
	}
	Storage = VoxelBoundedAllocation::MakeWorkerShared<FStorage>(Lease);
	Storage->Owner = this;
	Storage->ResourceLease = MoveTemp(Lease);
	return true;
}

template<typename KeyType, typename ValueType>
bool FVoxelGenerationPlanCoordinator::PrepareMap(TMap<KeyType, ValueType>& InMap, const int32 InRequired,
	int32& InCapacity, TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InLease, FString& OutError)
{
	if (InRequired < 0 || InRequired > (1 << 20))
	{
		OutError = TEXT("Oversized: generation coordinator control entries");
		return false;
	}
	if (InRequired <= InCapacity) return true;
	const int32 Capacity = FMath::Max(InRequired, FMath::Max(4, InCapacity * 2));
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	FVoxelGenerationRequiredSourceScope RootSources(&Resources.Get(), this, &VisitControlSources);
	// 原map仍占有旧backing；新租约与它同时存在，来源按原serial去重。
	FVoxelGenerationRequiredSourceScope PreviousMapSource(&Resources.Get(), InLease.Get());
	FVoxelGenerationRequiredCapacity Required;
	if (!FVoxelGenerationRequiredSourceScope::Collect(Resources.Get(), nullptr, Required, OutError)) return false;
	const auto Admission = Resources->TryAcquire(ControlConsumer, EVoxelTerrainResourcePool::Input,
		VoxelGenerationAllocation::Private::SetReserveBytes<TPair<KeyType, ValueType>>(InMap, Capacity), Lease, 0,
		Required.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: generation coordinator control map") :
			Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? TEXT("CapacityUnachievable: generation coordinator control map and retained inputs") :
			TEXT("InvalidRequest: generation coordinator control map");
		return false;
	}
	InMap.Reserve(Capacity);
	check(VoxelGenerationAllocation::AllocatedBytes(InMap) <= Lease->Bytes());
	InLease = MoveTemp(Lease);
	InCapacity = Capacity;
	return true;
}

bool FVoxelGenerationPlanCoordinator::PreparePrerequisites(FState& InState, const int32 InRequired, FString& OutError)
{
	if (InRequired < 0 || InRequired > MaximumHydrologyDependencies)
	{
		OutError = TEXT("生成事实的累计采样闭包超过上限");
		return false;
	}
	if (InRequired <= InState.PrerequisitesCapacity) return true;
	const int32 Capacity = FMath::Min(MaximumHydrologyDependencies,
		FMath::Max(InRequired, FMath::Max(4, InState.PrerequisitesCapacity * 2)));
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	FVoxelGenerationRequiredSourceScope RootSources(&Resources.Get(), this, &VisitControlSources);
	FVoxelGenerationRequiredSourceScope StateSources(&Resources.Get(), &InState,
		[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
		{
			const auto& State = *static_cast<const FState*>(Context);
			for (const auto* Original : {State.PrerequisitesLease.Get(), State.DonationsLease.Get()})
				if (Original) FVoxelGenerationRequiredSourceScope::VisitLease(Original, Visit);
			if (State.PrerequisiteRetention)
				FVoxelGenerationRequiredSourceScope::VisitLease(&State.PrerequisiteRetention->GetResourceLease().Get(), Visit);
		});
	FVoxelGenerationRequiredCapacity Required;
	if (!FVoxelGenerationRequiredSourceScope::Collect(Resources.Get(), nullptr, Required, OutError)) return false;
	const auto Admission = Resources->TryAcquire(ControlConsumer, EVoxelTerrainResourcePool::Input,
		VoxelGenerationAllocation::Private::ArrayReserveBytes<FVoxelGenerationPlanDependency, FDefaultAllocator>(Capacity), Lease, 0,
		Required.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: generation prerequisite array") :
			Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? TEXT("CapacityUnachievable: generation prerequisite array and retained inputs") :
			TEXT("InvalidRequest: generation prerequisite array");
		return false;
	}
	InState.Prerequisites.Reserve(Capacity);
	check(InState.Prerequisites.GetAllocatedSize() <= Lease->Bytes());
	InState.PrerequisitesLease = MoveTemp(Lease);
	InState.PrerequisitesCapacity = Capacity;
	return true;
}

bool FVoxelGenerationPlanCoordinator::GatherForBounds(
	const FVoxelGenerationBounds& InBounds,
	const FVoxelGenerationConsumerKey& InConsumer,
	FVoxelGenerationPlanDependencyCapture& OutDependencies,
	FString& OutError, FVoxelGenerationBoundsPlanRanges* OutRanges) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanGatherBounds);
	if (!InBounds.IsValid() || !Config->Recipe || !InConsumer.IsValid() || InConsumer.WorldEpoch != WorldEpoch)
	{
		OutError = TEXT("Voxel plan preflight received invalid bounds, recipe or consumer");
		return false;
	}
	const FVoxelGenerationSettings& Settings = Config->Recipe->Settings;
	FVoxelGenerationPlanKeyRanges Ranges;
	if (!FVoxelGenerationQuery::GetPlanKeyRanges(InBounds, Settings, Ranges, OutError)) return false;
	constexpr int32 MaximumFacts = 1 << 20;
	if (int64(Ranges.TileCount) * 3 + Ranges.EcologyCount > MaximumFacts)
	{
		OutError = TEXT("Oversized: generation preflight root facts");
		return false;
	}
	const auto MinRegion = FVoxelGenerationQuery::HydrologyKeyForVoxel(InBounds.Min.X, InBounds.Min.Y, Settings, Config->Recipe->AlgorithmVersion).Coordinate;
	const auto MaxRegion = FVoxelGenerationQuery::HydrologyKeyForVoxel(InBounds.Max.X - 1, InBounds.Max.Y - 1, Settings, Config->Recipe->AlgorithmVersion).Coordinate;
	const int64 Width = int64(MaxRegion.X) - MinRegion.X + 1;
	const int64 Height = int64(MaxRegion.Y) - MinRegion.Y + 1;
	if (Width <= 0 || Height <= 0 || Width > MaximumHydrologyDependencies ||
		Height > MaximumHydrologyDependencies || Width > MaximumHydrologyDependencies / Height)
	{
		OutError = TEXT("生成采样范围超过水文闭包上限");
		return false;
	}
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ClosureLease;
	TSet<FVoxelGenerationPlanDependency> Closure;
	int32 Capacity = 0;
	const auto Append = [&](const FVoxelGenerationPlanDependency& Fact)
	{
		if (Closure.Contains(Fact)) return true;
		if (Closure.Num() == MaximumFacts)
		{
			OutError = TEXT("Oversized: generation preflight closure");
			return false;
		}
		if (Closure.Num() == Capacity)
		{
			const int32 NewCapacity = FMath::Max(4, Capacity * 2);
			const uint64 Bytes = VoxelGenerationAllocation::Private::SetReserveBytes<FVoxelGenerationPlanDependency>(Closure, NewCapacity);
			if (Bytes + (ClosureLease ? ClosureLease->Bytes() : 0) > Resources->Snapshot().Limits.WorkingBytes)
			{
				OutError = TEXT("CapacityUnachievable: generation preflight closure backing");
				return false;
			}
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> NewLease;
			if (!Resources->Acquire(InConsumer, EVoxelTerrainResourcePool::Working,
				Bytes, NewLease))
			{
				OutError = TEXT("CapacityBlocked: generation preflight closure backing");
				return false;
			}
			Closure.Reserve(NewCapacity);
			check(VoxelGenerationAllocation::AllocatedBytes(Closure) <= NewLease->Bytes());
			ClosureLease = MoveTemp(NewLease);
			Capacity = NewCapacity;
		}
		Closure.Add(Fact);
		return true;
	};
	const auto AppendFact = [&](const FVoxelGenerationPlanDependency& Fact)
	{
		if (!Append(Fact)) return false;
		FIntPoint Min;
		FIntPoint Max;
		int32 Reads = 0;
		if (!GetPrerequisiteRange(Fact, Min, Max, Reads, OutError)) return false;
		if (Reads)
			for (int64 Y = Min.Y; Y <= Max.Y; ++Y)
				for (int64 X = Min.X; X <= Max.X; ++X)
					if (!Append(MakeDependency(GetPrerequisiteKind(Fact), FIntVector(int32(X), int32(Y), 0)))) return false;
		return true;
	};
	for (int64 Y = Ranges.TileMin.Y; Y <= Ranges.TileMax.Y; ++Y)
	{
		for (int64 X = Ranges.TileMin.X; X <= Ranges.TileMax.X; ++X)
			for (const auto Kind : {EVoxelGenerationPlanKind::Cave, EVoxelGenerationPlanKind::Structure, EVoxelGenerationPlanKind::Feature})
				if (!AppendFact(MakeDependency(Kind, FIntVector(int32(X), int32(Y), 0)))) return false;
	}
	for (int64 Y = Ranges.EcologyMin.Y; Y <= Ranges.EcologyMax.Y; ++Y)
	{
		for (int64 X = Ranges.EcologyMin.X; X <= Ranges.EcologyMax.X; ++X)
			if (!AppendFact(MakeDependency(EVoxelGenerationPlanKind::Ecology, FIntVector(int32(X), int32(Y), 0)))) return false;
	}
	for (int64 Y = MinRegion.Y; Y <= MaxRegion.Y; ++Y)
		for (int64 X = MinRegion.X; X <= MaxRegion.X; ++X)
			if (!Append(MakeDependency(EVoxelGenerationPlanKind::Hydrology, FIntVector(int32(X), int32(Y), 0)))) return false;


	FVoxelGenerationPlanDependencyCapture Candidate;
	const uint64 Bytes = VoxelBoundedAllocation::ArrayBytes<FVoxelGenerationPlanDependency>(Closure.Num());
	const uint64 Limit = Resources->Snapshot().Limits.InputBytes;
	const uint64 Previous = OutDependencies.Lease && OutDependencies.Lease->IsOwnedBy(Resources.Get()) ? OutDependencies.Lease->Bytes() : 0;
	if (Bytes > Limit || Previous > Limit - Bytes)
	{
		OutError = TEXT("CapacityUnachievable: generation preflight capture");
		return false;
	}
	if (!Resources->Acquire(InConsumer, EVoxelTerrainResourcePool::Input,
		Bytes, Candidate.Lease))
	{
		OutError = TEXT("CapacityBlocked: generation preflight capture");
		return false;
	}
	Candidate.Values.Reserve(Closure.Num());
	check(Candidate.Values.GetAllocatedSize() <= Candidate.Lease->Bytes());
	for (const auto& Fact : Closure) Candidate.Values.Add(Fact);
	OutDependencies = MoveTemp(Candidate);
	if (OutRanges) *OutRanges = {Ranges.TileMin, Ranges.TileMax, Ranges.EcologyMin, Ranges.EcologyMax, MinRegion, MaxRegion};
	OutError.Reset();
	return true;
}

bool FVoxelGenerationPlanCoordinator::GatherEnvironmentSamples(const FIntPoint& InOrigin,
	const int32 InWidth, const int32 InHeight, const int32 InStep, const FVoxelGenerationConsumerKey& InConsumer,
	FVoxelGenerationPlanDependencyCapture& OutDependencies, FString& OutError) const
{
	check(IsInGameThread());
	if (!Config->Recipe || !InConsumer.IsValid() || InConsumer.WorldEpoch != WorldEpoch ||
		InWidth <= 0 || InHeight <= 0 || InStep <= 0 || InWidth > MaximumHydrologyDependencies ||
		InHeight > MaximumHydrologyDependencies / InWidth)
	{
		OutError = TEXT("InvalidRequest: environment sample grid or consumer");
		return false;
	}
	const int64 LastX = int64(InOrigin.X) + (int64(InWidth) - 1) * InStep;
	const int64 LastY = int64(InOrigin.Y) + (int64(InHeight) - 1) * InStep;
	if (InOrigin.X < VoxelGeneration::WorldCellMin || InOrigin.Y < VoxelGeneration::WorldCellMin ||
		LastX >= VoxelGeneration::WorldCellMaxExclusive || LastY >= VoxelGeneration::WorldCellMaxExclusive)
	{
		OutError = TEXT("InvalidRequest: environment sample grid outside world cell domain");
		return false;
	}
	const auto& Settings = Config->Recipe->Settings;
	int32 Width = 0;
	int32 Height = 0;
	int32 PreviousX = 0;
	int32 PreviousY = 0;
	for (int32 Index = 0; Index < InWidth; ++Index)
	{
		const int32 CellX = int32(int64(InOrigin.X) + int64(Index) * InStep);
		const int32 RegionX = FVoxelGenerationQuery::HydrologyKeyForVoxel(CellX, InOrigin.Y, Settings, Config->Recipe->AlgorithmVersion).Coordinate.X;
		if (Index == 0 || PreviousX != RegionX)
		{
			++Width;
			PreviousX = RegionX;
		}
	}
	for (int32 Index = 0; Index < InHeight; ++Index)
	{
		const int32 CellY = int32(int64(InOrigin.Y) + int64(Index) * InStep);
		const int32 RegionY = FVoxelGenerationQuery::HydrologyKeyForVoxel(InOrigin.X, CellY, Settings, Config->Recipe->AlgorithmVersion).Coordinate.Y;
		if (Index == 0 || PreviousY != RegionY)
		{
			++Height;
			PreviousY = RegionY;
		}
	}
	const int32 Count = Width * Height;
	const uint64 Bytes = VoxelBoundedAllocation::ArrayBytes<FVoxelGenerationPlanDependency>(Count);
	const bool bPreviousOwned = OutDependencies.Lease && OutDependencies.Lease->IsOwnedBy(Resources.Get());
	FVoxelGenerationPlanDependencyCapture Candidate;
	const auto Admission = Resources->TryAcquire(InConsumer, EVoxelTerrainResourcePool::Input, Bytes, Candidate.Lease,
		0, bPreviousOwned ? OutDependencies.Lease->Bytes() : 0, bPreviousOwned ? 1 : 0);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
			? TEXT("CapacityBlocked: environment sample dependency capture")
			: Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
			? TEXT("CapacityUnachievable: environment sample dependency capture")
			: TEXT("InvalidRequest: environment sample dependency capture");
		return false;
	}
	Candidate.Values.Reserve(Count);
	check(Candidate.Values.GetAllocatedSize() <= Candidate.Lease->Bytes());
	for (int32 Row = 0; Row < InHeight; ++Row)
	{
		const int32 CellY = int32(int64(InOrigin.Y) + int64(Row) * InStep);
		const int32 RegionY = FVoxelGenerationQuery::HydrologyKeyForVoxel(InOrigin.X, CellY, Settings, Config->Recipe->AlgorithmVersion).Coordinate.Y;
		if (Row > 0 && PreviousY == RegionY)
		{
			continue;
		}
		PreviousY = RegionY;
		for (int32 Column = 0; Column < InWidth; ++Column)
		{
			const int32 CellX = int32(int64(InOrigin.X) + int64(Column) * InStep);
			const int32 RegionX = FVoxelGenerationQuery::HydrologyKeyForVoxel(CellX, InOrigin.Y, Settings, Config->Recipe->AlgorithmVersion).Coordinate.X;
			if (Column > 0 && PreviousX == RegionX)
			{
				continue;
			}
			PreviousX = RegionX;
			Candidate.Values.Add(MakeDependency(EVoxelGenerationPlanKind::Hydrology, FIntVector(RegionX, RegionY, 0)));
		}
	}
	check(Candidate.Values.Num() == Count);
	OutDependencies = MoveTemp(Candidate);
	OutError.Reset();
	return true;


}

bool FVoxelGenerationPlanCoordinator::GatherEnvironmentGeometry(const FVoxelGenerationBounds& InBounds,
	const FIntPoint& InOrigin, const int32 InWidth, const int32 InHeight, const int32 InStep,
	const bool bIncludeTreeCandidates, const FVoxelGenerationConsumerKey& InConsumer,
	FVoxelGenerationPlanDependencyCapture& OutDependencies, FString& OutError) const
{
	constexpr int32 MaximumFacts = 1 << 20;
	if (!Config->Recipe || !InBounds.IsValid() || !InConsumer.IsValid() || InConsumer.WorldEpoch != WorldEpoch ||
		InWidth <= 0 || InHeight <= 0 || InStep <= 0 || InWidth > MaximumFacts || InHeight > MaximumFacts / InWidth)
	{ OutError = TEXT("Invalid or oversized sparse environment geometry"); return false; }
	const int64 LastX = int64(InOrigin.X) + (int64(InWidth) - 1) * InStep;
	const int64 LastY = int64(InOrigin.Y) + (int64(InHeight) - 1) * InStep;
	if (!VoxelGeneration::IsWorldCell(InOrigin.X) || !VoxelGeneration::IsWorldCell(InOrigin.Y) ||
		!VoxelGeneration::IsWorldCell(LastX) || !VoxelGeneration::IsWorldCell(LastY) ||
		InOrigin.X < InBounds.Min.X || InOrigin.Y < InBounds.Min.Y || LastX >= InBounds.Max.X || LastY >= InBounds.Max.Y)
	{ OutError = TEXT("Sparse environment samples outside declared bounds"); return false; }
	const auto& Settings = Config->Recipe->Settings;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ClosureLease;
	TSet<FVoxelGenerationPlanDependency> Closure;
	int32 Capacity = 0;
	const auto Append = [&](const FVoxelGenerationPlanDependency& Fact)
	{
		if (Closure.Contains(Fact)) return true;
		if (Closure.Num() == MaximumFacts) { OutError = TEXT("Oversized: sparse environment facts"); return false; }
		if (Closure.Num() == Capacity)
		{
			const int32 NewCapacity = FMath::Max(4, Capacity * 2);
			const uint64 Bytes = VoxelGenerationAllocation::Private::SetReserveBytes<FVoxelGenerationPlanDependency>(Closure, NewCapacity);
			if (Bytes + (ClosureLease ? ClosureLease->Bytes() : 0) > Resources->Snapshot().Limits.WorkingBytes)
			{ OutError = TEXT("CapacityUnachievable: sparse environment capture backing"); return false; }
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> NewLease;
			if (!Resources->Acquire(InConsumer, EVoxelTerrainResourcePool::Working, Bytes, NewLease))
			{ OutError = TEXT("CapacityBlocked: sparse environment capture backing"); return false; }
			Closure.Reserve(NewCapacity);
			check(VoxelGenerationAllocation::AllocatedBytes(Closure) <= NewLease->Bytes());
			ClosureLease = MoveTemp(NewLease); Capacity = NewCapacity;
		}
		Closure.Add(Fact); return true;
	};
	const auto AppendCell = [&](const int32 X, const int32 Y)
	{
		const auto Key = FVoxelGenerationQuery::HydrologyKeyForVoxel(X, Y, Settings, Config->Recipe->AlgorithmVersion);
		return Append(MakeDependency(EVoxelGenerationPlanKind::Hydrology, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0)));
	};

		const int32 CoverageSide = int32(FVoxelGenerationQuery::HydrologyKeySide(Settings, Config->Recipe->AlgorithmVersion));
		const auto NextSampleInDifferentRegion = [CoverageSide, InStep](const int32 Origin, const int32 Region, const int32 AxisCount)
		{
			const int64 Distance = (int64(Region) + 1) * CoverageSide - Origin;
			return int32(FMath::Min<int64>(AxisCount, (Distance + InStep - 1) / InStep));
		};
		// 水文覆盖是按两个坐标轴划分的规则网格。只访问采样点命中的区域，跨过区域内的重复点。
		for (int32 Y = 0; Y < InHeight;)
		{
			const int64 CellY = int64(InOrigin.Y) + int64(Y) * InStep;
			const int32 RegionY = int32(VoxelGeneration::FloorDivideWide(CellY, CoverageSide));
			for (int32 X = 0; X < InWidth;)
			{
				const int64 CellX = int64(InOrigin.X) + int64(X) * InStep;
				const int32 RegionX = int32(VoxelGeneration::FloorDivideWide(CellX, CoverageSide));
				if (!Append(MakeDependency(EVoxelGenerationPlanKind::Hydrology, FIntVector(RegionX, RegionY, 0)))) return false;
				X = NextSampleInDifferentRegion(InOrigin.X, RegionX, InWidth);
			}
			Y = NextSampleInDifferentRegion(InOrigin.Y, RegionY, InHeight);
		}
		const auto& Trees = Settings.Ecology.Tree;
		if (bIncludeTreeCandidates && Trees.bEnabled && FMath::Clamp(int32((int64(Trees.ChancePermille) * Trees.DensityPermille) / 1000), 0, 1000) > 0)
		{
			const int32 Spacing = FMath::Max(4, Trees.Spacing);
			const int64 MinGX = VoxelGeneration::FloorDivideWide(InBounds.Min.X, Spacing);
			const int64 MaxGX = VoxelGeneration::FloorDivideWide(int64(InBounds.Max.X) - 1, Spacing);
			const int64 MinGY = VoxelGeneration::FloorDivideWide(InBounds.Min.Y, Spacing);
			const int64 MaxGY = VoxelGeneration::FloorDivideWide(int64(InBounds.Max.Y) - 1, Spacing);
			const int64 W = MaxGX - MinGX + 1, H = MaxGY - MinGY + 1;
			if (W > MaximumFacts || H > MaximumFacts / W) { OutError = TEXT("Oversized: sparse tree candidate facts"); return false; }
			for (int64 GY = MinGY; GY <= MaxGY; ++GY) for (int64 GX = MinGX; GX <= MaxGX; ++GX)
			{
				const uint64 Seed = VoxelGeneration::MakeSeed(Settings.Seed, FIntVector(int32(GX), int32(GY), 0), 0x62CEBFAD38B9C4D1ull);
				const int32 DX = VoxelGeneration::RandomRange(VoxelGeneration::Mix(Seed ^ 0x91827211ABF49D33ull), 0, Spacing - 1);
				const int32 DY = VoxelGeneration::RandomRange(VoxelGeneration::Mix(Seed ^ 0x42CF9A177A16C593ull), 0, Spacing - 1);
				FIntVector XY;
				if (!VoxelGeneration::TryWorldCell(FInt64Vector(GX * Spacing + DX, GY * Spacing + DY, 0), XY)) continue;
				if (XY.X >= InBounds.Min.X && XY.X < InBounds.Max.X && XY.Y >= InBounds.Min.Y && XY.Y < InBounds.Max.Y &&
					!AppendCell(XY.X, XY.Y)) return false;
			}
		}

	FVoxelGenerationPlanDependencyCapture Candidate;
	const uint64 Bytes = VoxelBoundedAllocation::ArrayBytes<FVoxelGenerationPlanDependency>(Closure.Num());
	const uint64 Limit = Resources->Snapshot().Limits.InputBytes;
	const uint64 Previous = OutDependencies.Lease && OutDependencies.Lease->IsOwnedBy(Resources.Get()) ? OutDependencies.Lease->Bytes() : 0;
	if (Bytes > Limit || Previous > Limit - Bytes) { OutError = TEXT("CapacityUnachievable: sparse environment capture"); return false; }
	if (!Resources->Acquire(InConsumer, EVoxelTerrainResourcePool::Input, Bytes, Candidate.Lease))
	{ OutError = TEXT("CapacityBlocked: sparse environment capture"); return false; }
	Candidate.Values.Reserve(Closure.Num());
	check(Candidate.Values.GetAllocatedSize() <= Candidate.Lease->Bytes());
	for (const auto& Fact : Closure) Candidate.Values.Add(Fact);
	OutDependencies = MoveTemp(Candidate); OutError.Reset(); return true;
}

bool FVoxelGenerationPlanCoordinator::GetPrerequisiteRange(const FVoxelGenerationPlanDependency& InDependency,
	FIntPoint& OutMin, FIntPoint& OutMax, int32& OutCount, FString& OutError) const
{
	OutCount = 0;
	OutError.Reset();
	if (!Config->Recipe) { OutError = TEXT("生成计划缺少配方"); return false; }
	const auto& Settings = Config->Recipe->Settings;
	const auto Coordinate = InDependency.Coordinate();

	if (InDependency.Kind == EVoxelGenerationPlanKind::HydrologyTopology || IsHydrologyRegionFact(InDependency.Kind))
	{
		if (IsHydrologyRegionFact(InDependency.Kind))
		{
			if (FVoxelHydrologyMacroInput::GetRegionInputRange(InDependency.HydrologyKey, Settings, OutMin, OutMax))
			{
				OutCount = (OutMax.X - OutMin.X + 1) * (OutMax.Y - OutMin.Y + 1);
				return true;
			}
		}
		else if (FVoxelHydrologyMacroInput::IsRegion(InDependency.HydrologyKey, Settings)) return true;
		OutError = TEXT("Invalid hydrology region dependency outside world cell domain");
		return false;
	}
	if (InDependency.Kind == EVoxelGenerationPlanKind::Hydrology)
	{
		const int64 Side = FVoxelGenerationQuery::HydrologyKeySide(Settings, Config->Recipe->AlgorithmVersion);
		const FInt64Vector2 Core(int64(Coordinate.X) * Side, int64(Coordinate.Y) * Side);
		if (Coordinate.Z != 0 || Core.X >= VoxelGeneration::WorldCellMaxExclusive || Core.Y >= VoxelGeneration::WorldCellMaxExclusive ||
			Core.X + Side <= VoxelGeneration::WorldCellMin || Core.Y + Side <= VoxelGeneration::WorldCellMin)
		{
			OutError = TEXT("Invalid hydrology dependency outside world cell domain");
			return false;
		}
		if (!FVoxelHydrologyComponentBuild::GetCoverageRegionRange(InDependency.HydrologyKey, Settings, OutMin, OutMax, OutError))
			return false;
		const int64 Width = int64(OutMax.X) - OutMin.X + 1;
		const int64 Height = int64(OutMax.Y) - OutMin.Y + 1;
		if (Width <= 0 || Height <= 0 || Width > MaximumHydrologyDependencies ||
			Height > MaximumHydrologyDependencies / Width)
		{
			OutError = TEXT("Oversized: hydrology coverage component prerequisites");
			return false;
		}
		OutCount = int32(Width * Height);
		return true;
	}
	const bool bEcology = InDependency.Kind == EVoxelGenerationPlanKind::Ecology;
	const int64 Side = bEcology ? FVoxelGenerationQuery::EcologyTileSide : FVoxelGenerationQuery::GenerationPlanTileSide;
	const FInt64Vector CoreMin(int64(Coordinate.X) * Side, int64(Coordinate.Y) * Side,
		bEcology ? Settings.MinZ : int64(Coordinate.Z) * Side);
	FVoxelGenerationBounds CoreBounds;
	if ((bEcology && Coordinate.Z != 0) || !VoxelGeneration::ClipWorldBounds(CoreMin,
		FInt64Vector(CoreMin.X + Side, CoreMin.Y + Side, bEcology ? Settings.MaxZ : CoreMin.Z + Side), CoreBounds))
	{
		OutError = TEXT("Invalid generation dependency outside world cell domain");
		return false;
	}
	int64 Margin = 0;
	if (InDependency.Kind == EVoxelGenerationPlanKind::Cave) Margin = FVoxelCaveGenerator::GetMaximumReach(Settings);
	else if (bEcology) Margin = FMath::Max(Settings.Ecology.Grass.PatchRadius, Settings.Ecology.Flower.PatchRadius);
	else if (InDependency.Kind == EVoxelGenerationPlanKind::Feature)
	{
		for (const auto& Feature : Config->Recipe->Features) Margin = FMath::Max<int64>(Margin, Feature.Placement.Spacing - 1);
	}
	const auto At = [this, &Settings](int64 X, int64 Y)
	{
		return FVoxelGenerationQuery::HydrologyKeyForVoxel(int32(FMath::Clamp<int64>(X, MIN_int32, MAX_int32 - 1)),
			int32(FMath::Clamp<int64>(Y, MIN_int32, MAX_int32 - 1)), Settings, Config->Recipe->AlgorithmVersion).Coordinate;
	};
	OutMin = At(int64(CoreBounds.Min.X) - Margin, int64(CoreBounds.Min.Y) - Margin);
	OutMax = At(int64(CoreBounds.Max.X) - 1 + Margin, int64(CoreBounds.Max.Y) - 1 + Margin);
	const int64 Width = int64(OutMax.X) - OutMin.X + 1;
	const int64 Height = int64(OutMax.Y) - OutMin.Y + 1;
	if (Width <= 0 || Height <= 0 || Width > MaximumHydrologyDependencies ||
		Height > MaximumHydrologyDependencies || Width > MaximumHydrologyDependencies / Height)
	{
		OutError = TEXT("单个生成事实的水文闭包超过上限");
		return false;
	}
	OutCount = int32(Width * Height);
	return true;
}

bool FVoxelGenerationPlanCoordinator::GatherPrerequisites(const FVoxelGenerationPlanDependency& InDependency,
	FVoxelGenerationPlanDependencyCapture& OutDependencies, FString& OutError) const
{
	FIntPoint Min;
	FIntPoint Max;
	int32 Count = 0;
	if (!GetPrerequisiteRange(InDependency, Min, Max, Count, OutError)) return false;
	FVoxelGenerationPlanDependencyCapture Candidate;
	if (Count)
	{
		const uint64 Bytes = VoxelBoundedAllocation::ArrayBytes<FVoxelGenerationPlanDependency>(Count);
		const uint64 Limit = Resources->Snapshot().Limits.InputBytes;
		const uint64 Previous = OutDependencies.Lease && OutDependencies.Lease->IsOwnedBy(Resources.Get()) ? OutDependencies.Lease->Bytes() : 0;
		if (Bytes > Limit || Previous > Limit - Bytes)
		{
			OutError = TEXT("CapacityUnachievable: generation prerequisite capture");
			return false;
		}
		if (!Resources->Acquire(ControlConsumer, EVoxelTerrainResourcePool::Input,
			Bytes, Candidate.Lease))
		{
			OutError = TEXT("CapacityBlocked: generation prerequisite capture");
			return false;
		}
		Candidate.Values.Reserve(Count);
		check(Candidate.Values.GetAllocatedSize() <= Candidate.Lease->Bytes());
		for (int64 Y = Min.Y; Y <= Max.Y; ++Y)
			for (int64 X = Min.X; X <= Max.X; ++X)
				Candidate.Values.Add(MakeDependency(GetPrerequisiteKind(InDependency), FIntVector(int32(X), int32(Y), 0)));
	}
	OutDependencies = MoveTemp(Candidate);
	return true;
}

bool FVoxelGenerationPlanCoordinator::RetainDependencies(
	TConstArrayView<FVoxelGenerationPlanDependency> InDependencies,
	const FIntPoint& InCenter, const FVoxelGenerationConsumerKey& InConsumer,
	TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>& OutRetention, FString& OutError) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanRetainDependencies);
	if (!Config->Recipe || !InConsumer.IsValid() || InConsumer.WorldEpoch != WorldEpoch)
	{
		OutError = TEXT("InvalidConsumer: generation cache retention");
		return false;
	}
	FVoxelGenerationCacheRetentionPoint Point;
	Point.Center = InCenter;
	const auto& Settings = Config->Recipe->Settings;
	const int64 HydrologySide = FVoxelGenerationQuery::HydrologyKeySide(Settings, Config->Recipe->AlgorithmVersion);
	for (const FVoxelGenerationPlanDependency& Dependency : InDependencies)
	{
		const FIntVector Coordinate = Dependency.Coordinate();
		const bool bRegionalHydrology = Dependency.Kind == EVoxelGenerationPlanKind::HydrologyTopology || IsHydrologyRegionFact(Dependency.Kind);
		const bool bHydrology = Dependency.Kind == EVoxelGenerationPlanKind::Hydrology;
		const bool bEcology = Dependency.Kind == EVoxelGenerationPlanKind::Ecology;
		Point.bKeepSharedHydrologyWhilePending |= bHydrology || IsHydrologyRegionFact(Dependency.Kind);
		const int64 Side = bRegionalHydrology ? int64(Settings.HydrologyCellSize) * Settings.HydrologyRegionSide :
			bHydrology ? HydrologySide : bEcology ? FVoxelGenerationQuery::EcologyTileSide : FVoxelGenerationQuery::GenerationPlanTileSide;
		// Cache 按水文/生态中心与其他计划原点回收；保留实际依赖键直到消费者完成。
		const int64 Offset = bRegionalHydrology || bHydrology || bEcology ? Side / 2 : 0;
		const int64 Distance = FMath::Max(FMath::Abs(static_cast<int64>(Coordinate.X) * Side + Offset - InCenter.X),
			FMath::Abs(static_cast<int64>(Coordinate.Y) * Side + Offset - InCenter.Y));
		int32& Radius = bRegionalHydrology || bHydrology ? Point.HydrologyRadiusCells : Point.PlanRadiusCells;
		Radius = FMath::Max(Radius, static_cast<int32>(FMath::Min<int64>(MAX_int32, Distance)));
	}
	return Cache->RetainForTask(Point, Resources, InConsumer, OutRetention, OutError);
}

FVoxelGenerationDependencyStatus FVoxelGenerationPlanCoordinator::EnsureEnvironment(const FIntPoint& InCell)
{
	const FVoxelHydrologyRegionKey Key = FVoxelGenerationQuery::HydrologyKeyForVoxel(
		InCell.X, InCell.Y, Config->Recipe->Settings, Config->Recipe->AlgorithmVersion);
	const FVoxelGenerationPlanDependency Dependency = MakeDependency(
		EVoxelGenerationPlanKind::Hydrology,
		FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0));
	const auto Consumer = EnvironmentConsumer({FIntVector(InCell.X, InCell.Y, 0), FIntVector(InCell.X, InCell.Y, 0)}, true);
	if (!Consumer.IsValid()) return {false, false, TEXT("CapacityBlocked: generation environment attempt")};
	return Ensure(MakeArrayView(&Dependency, 1), EVoxelWorkClass::Interactive, 0, 0.0, 0.0, Consumer);
}

FVoxelGenerationDependencyStatus FVoxelGenerationPlanCoordinator::EnsureEnvironmentBounds(
	const FVoxelGenerationBounds& InBounds, const EVoxelWorkClass InWorkClass,
	const int32 InSourcePriority, const double InDistanceScore, const double InForwardScore)
{
	check(IsInGameThread());
	if (!InBounds.IsValid() || !Config->Recipe)
		return { false, true, TEXT("Environment preflight received invalid bounds or recipe") };
	if (Config->TerrainType == EVoxelTerrainType::Superflat) return {true, false, {}};

	const auto& Settings = Config->Recipe->Settings;
	const FIntPoint Min = FVoxelGenerationQuery::HydrologyKeyForVoxel(
		InBounds.Min.X, InBounds.Min.Y, Settings, Config->Recipe->AlgorithmVersion).Coordinate;
	const FIntPoint Max = FVoxelGenerationQuery::HydrologyKeyForVoxel(
		InBounds.Max.X - 1, InBounds.Max.Y - 1, Settings, Config->Recipe->AlgorithmVersion).Coordinate;
	const int64 Width = int64(Max.X) - Min.X + 1;
	const int64 Height = int64(Max.Y) - Min.Y + 1;
	if (Width <= 0 || Height <= 0 || Width > MaximumHydrologyDependencies ||
		Height > MaximumHydrologyDependencies || Width > MaximumHydrologyDependencies / Height)
		return { false, true, TEXT("Environment preflight exceeds hydrology dependency limit") };
	const int32 Count = int32(Width * Height);
	const FVoxelGenerationConsumerKey Consumer = EnvironmentConsumer(InBounds, false);
	if (!Consumer.IsValid()) return {false, false, TEXT("CapacityBlocked: generation environment attempt")};
	FVoxelGenerationPlanDependencyCapture Dependencies;
	if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::ArrayBytes<FVoxelGenerationPlanDependency>(int32(Count)), Dependencies.Lease))
		return {false, false, TEXT("CapacityBlocked: generation environment capture")};
	Dependencies.Values.Reserve(static_cast<int32>(Count));
	check(Dependencies.Values.GetAllocatedSize() <= Dependencies.Lease->Bytes());
	for (int64 Y = Min.Y; Y <= Max.Y; ++Y)
		for (int64 X = Min.X; X <= Max.X; ++X)
			Dependencies.Values.Add(MakeDependency(EVoxelGenerationPlanKind::Hydrology,
				FIntVector(static_cast<int32>(X), static_cast<int32>(Y), 0)));
	const FVoxelGenerationDependencyStatus Status = Ensure(Dependencies.Values, InWorkClass,
		InSourcePriority, InDistanceScore, InForwardScore, Consumer);
	if (Status.bReady || Status.bFailed)
	{
		ReleaseConsumer(Consumer);
	}
	return Status;
}

bool FVoxelGenerationPlanCoordinator::IsCached(const FVoxelGenerationPlanDependency& InDependency) const
{
	return Cache->HasPlan(InDependency.Kind, InDependency.Coordinate());
}

void FVoxelGenerationPlanCoordinator::RefreshQueuedPriorities()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanRefreshQueuedPriorities);
	if (!Storage || !Storage->bQueuedPrioritiesDirty) return;
	const auto CapturedStorage = Storage;
	Storage->bQueuedPrioritiesDirty = false;
	Scheduler.UpdateServicePriorities([this, CapturedStorage](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp,
		EVoxelWorkClass& WorkClass, FVoxelTerrainServicePriority& Priority)
	{
		if (Storage != CapturedStorage || Kind != EVoxelTaskKind::BuildGenerationPlan || Stamp.WorldEpoch != WorldEpoch) return;
		if (Stamp.Revision == CoverageBatchRevision && Stamp.OwnerId == EnvironmentOwnerId && Stamp.OwnerIncarnation == EnvironmentOwnerIncarnation)
		{
			GetCoverageBatchPriority(Stamp, WorkClass, Priority);
			return;
		}
		const uint64 KindValue = Stamp.Revision;
		if (KindValue >= static_cast<uint64>(EVoxelGenerationPlanKind::Count)) return;
		const FVoxelGenerationPlanDependency Dependency = MakeDependency(
			static_cast<EVoxelGenerationPlanKind>(KindValue), Stamp.Section);
		if (const FState* State = Storage->States.Find(Dependency))
		{
			if (State->AttemptId != Stamp.Token)
			{
				return;
			}
			WorkClass = State->WorkClass;
			Priority = State->ServicePriority;
		}
	});
}

void FVoxelGenerationPlanCoordinator::LinkPendingAdmission(FState& InState)
{
	if (InState.bAdmissionLinked || InState.WaitingPrerequisite.IsValid())
	{
		return;
	}
	InState.bAdmissionLinked = true;
	InState.PreviousAdmission = Storage->AdmissionTail;
	InState.NextAdmission.Invalidate();
	if (Storage->AdmissionTail.IsValid())
	{
		Storage->States.FindChecked(Storage->PriorityFacts.FindChecked(Storage->AdmissionTail)).NextAdmission = InState.PriorityNode;
	}
	else
	{
		Storage->AdmissionHead = InState.PriorityNode;
	}
	Storage->AdmissionTail = InState.PriorityNode;
	++Storage->AdmissionCount;
}

void FVoxelGenerationPlanCoordinator::WakePrerequisiteWaiters(const FGuid& InPrerequisite)
{
	PriorityGraph.VisitConsumers(InPrerequisite, [this, &InPrerequisite](const FGuid& ParentNode)
	{
		const auto* Dependency = Storage->PriorityFacts.Find(ParentNode);
		if (!Dependency) return;
		FState& Parent = Storage->States.FindChecked(*Dependency);
		if (Parent.WaitingPrerequisite != InPrerequisite) return;
		Parent.WaitingPrerequisite.Invalidate();
		if (Parent.State == EVoxelPlanDependencyState::Missing && !Parent.bInFlight)
			LinkPendingAdmission(Parent);
	});
}

void FVoxelGenerationPlanCoordinator::UnlinkPendingAdmission(FState& InState)
{
	if (!InState.bAdmissionLinked)
	{
		return;
	}
	if (InState.PreviousAdmission.IsValid())
	{
		Storage->States.FindChecked(Storage->PriorityFacts.FindChecked(InState.PreviousAdmission)).NextAdmission = InState.NextAdmission;
	}
	else
	{
		Storage->AdmissionHead = InState.NextAdmission;
	}
	if (InState.NextAdmission.IsValid())
	{
		Storage->States.FindChecked(Storage->PriorityFacts.FindChecked(InState.NextAdmission)).PreviousAdmission = InState.PreviousAdmission;
	}
	else
	{
		Storage->AdmissionTail = InState.PreviousAdmission;
	}
	InState.PreviousAdmission.Invalidate();
	InState.NextAdmission.Invalidate();
	InState.bAdmissionLinked = false;
	check(Storage->AdmissionCount > 0);
	--Storage->AdmissionCount;
}

void FVoxelGenerationPlanCoordinator::ClearPendingRequest(FState& InState)
{
	InState.WaitingPrerequisite.Invalidate();
	UnlinkPendingAdmission(InState);
	// 冷记录在 worker 销毁 callable，最后一个读取持有者再释放原正文租约。
	DetachPendingRequest(InState).Reset();
	InState.PendingReadDependencies.Reset();
	InState.bAttemptPendingAdmission = false;
	InState.AttemptFirstRunnableSeconds = -1.0;
	InState.bWaitingTaskCapacity = false;
	InState.bWaitingTaskQueueCapacity = false;
	InState.bWaitingCapacity = false;
}

void FVoxelGenerationPlanCoordinator::FailAdmission(const FVoxelGenerationPlanDependency& InDependency, FState& InState,
	const FString& InError, const EVoxelTaskBlockReason InReason)
{
	if (InState.PendingRequest.IsSet())
	{
		const auto& Request = InState.PendingRequest.GetValue();
		Scheduler.ObserveDemand(Request.Kind, Request.Stamp, InReason, Request.InputBytes, Request.ReservedBytes);
	}
	ClearPendingRequest(InState);
	InState.State = EVoxelPlanDependencyState::Failed;
	InState.Error = InError;
	WakeConsumers(InDependency);
}

void FVoxelGenerationPlanCoordinator::WaitForTaskAdmission(FState& InState, const uint64 InVersion,
	const EVoxelTaskBlockReason InReason)
{
	InState.bWaitingTaskCapacity = true;
	InState.TaskCapacityVersion = InVersion;
	LinkPendingAdmission(InState);
	const auto& Request = InState.PendingRequest.GetValue();
	InState.bWaitingTaskQueueCapacity = InReason == EVoxelTaskBlockReason::PendingCapacity;
	if (InState.bWaitingTaskQueueCapacity)
	{
		InState.TaskQueueVersion = Scheduler.GetQueueAdmissionVersion();
		InState.TaskQueueResourceVersion = Scheduler.GetTerrainResources()->Snapshot().Version;
		InState.TaskQueueInputBytes = Request.InputBytes;
		InState.TaskQueuePriority = FVoxelTaskScheduler::ResolveServicePriority(Request);
		InState.TaskQueueWorkClass = Request.WorkClass;
		const double AgeDeadline = Request.QueuedAt + 0.5;
		InState.TaskQueueRetryAt = FPlatformTime::Seconds() < AgeDeadline ? AgeDeadline : MAX_dbl;
	}
	Scheduler.ObserveDemand(Request.Kind, Request.Stamp, InReason, Request.InputBytes, Request.ReservedBytes);
}

void FVoxelGenerationPlanCoordinator::RejectTaskBinding(const FVoxelGenerationPlanDependency& InDependency, FState& InState,
	const FString& InError, const uint64 InVersion)
{
	if (InError.StartsWith(TEXT("CapacityBlocked")))
	{
		WaitForTaskAdmission(InState, InVersion, EVoxelTaskBlockReason::InputMemory);
	}
	else
	{
		FailAdmission(InDependency, InState, InError,
			InError.StartsWith(TEXT("Oversized")) || InError.StartsWith(TEXT("CapacityUnachievable")) ?
			EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::TerminalFailure);
	}
}

int32 FVoxelGenerationPlanCoordinator::AdvancePendingAdmissions(const double InDeadline, const int32 InMaximumFacts)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanPendingAdmissions);
	if (!Storage)
	{
		return 0;
	}
	FVoxelTaskScheduler::FEnqueueBatch EnqueueBatch(Scheduler);
	FVoxelGenerationRequiredSourceScope RootSources(&Resources.Get(), this, &VisitControlSources);
	const int32 InitialCount = Storage->AdmissionCount;
	const int32 Maximum = FMath::Min(FMath::Max(0, InMaximumFacts), InitialCount);
	int32 Processed = 0;
	int32 Visited = 0;
	while (Storage && Storage->AdmissionHead.IsValid() && Processed < Maximum && Visited < InitialCount && FPlatformTime::Seconds() <= InDeadline)
	{
		const auto Dependency = Storage->PriorityFacts.FindChecked(Storage->AdmissionHead);
		auto& State = Storage->States.FindChecked(Dependency);
		UnlinkPendingAdmission(State);
		++Processed;
		++Visited;
		if (State.Donations.IsEmpty() && !PriorityGraph.HasConsumers(State.PriorityNode))
		{
			ForgetFact(Dependency);
			continue;
		}
		if (IsCached(Dependency))
		{
			ClearPendingRequest(State);
			State.State = EVoxelPlanDependencyState::Ready;
			State.Error.Reset();
			WakeConsumers(Dependency);
			continue;
		}
		if (PriorityGraph.GetDependencyCount(State.PriorityNode) != State.Prerequisites.Num())
		{
			// A capacity rejection can leave the discovered keys recorded before their graph edges exist.
			FClosureRegistration Registration(*this);
			FString Error;
			if (!RegisterClosure(Dependency, Registration, Error))
			{
				auto& Current = Storage->States.FindChecked(Dependency);
				if (Error.StartsWith(TEXT("CapacityBlocked"))) LinkPendingAdmission(Current);
				else FailAdmission(Dependency, Current, Error, EVoxelTaskBlockReason::TerminalFailure);
				continue;
			}
			Registration.Commit();
			// Registration can grow the state map, so reacquire the parent on the next admission.
			LinkPendingAdmission(Storage->States.FindChecked(Dependency));
			continue;
		}
		if (const FVoxelGenerationPlanDependency* Missing = FindMissingPrerequisite(State))
		{
			FState* Child = Storage->States.Find(*Missing);
			if (!Child || !PriorityGraph.HasDependency(State.PriorityNode, Child->PriorityNode))
			{
				// A partial registration can be retried by the original consumer.
				LinkPendingAdmission(State);
				continue;
			}
			if (Child->State == EVoxelPlanDependencyState::Failed)
			{
				FailAdmission(Dependency, State, Child->Error, EVoxelTaskBlockReason::TerminalFailure);
				continue;
			}
			State.WaitingPrerequisite = Child->PriorityNode;
			if (!Child->bInFlight)
			{
				// The cache may have retired a previous result since this edge was registered.
				Child->State = EVoxelPlanDependencyState::Missing;
				LinkPendingAdmission(*Child);
			}
			continue;
		}
		{
			const auto CapturedStorage = Storage;
			const FGuid CapturedNode = State.PriorityNode;
			if (Dependency.Kind == EVoxelGenerationPlanKind::Hydrology)
			{
				const int32 Batched = TryQueueCoverageBatch(Dependency, State, InitialCount - Visited, InDeadline);
				if (Batched)
				{
					Visited += Batched - 1;
					if (Storage != CapturedStorage) break;
					EnqueueBatch.DispatchInitialWave(InDeadline);
					if (Storage != CapturedStorage) break;
					continue;
				}
			}
			const bool bQueued = Queue(Dependency, State);
			// Enqueue 可以触发外部回调，旧槽引用不能跨越它继续使用。
			if (Storage != CapturedStorage || !Storage || Storage->Owner != this)
			{
				break;
			}
			const auto* Current = Storage->States.Find(Dependency);
			if (Current && Current->PriorityNode == CapturedNode &&
				(Current->PendingRequest.IsSet() || (Current->State == EVoxelPlanDependencyState::Missing && Current->bAttemptPendingAdmission)))
			{
				LinkPendingAdmission(Storage->States.FindChecked(Dependency));
			}
			if (bQueued)
			{
				EnqueueBatch.DispatchInitialWave(InDeadline);
				if (Storage != CapturedStorage) break;
			}
		}
	}
	return Processed;
}

FVoxelTaskStamp FVoxelGenerationPlanCoordinator::MakeTaskStamp(
	const FVoxelGenerationPlanDependency& InDependency, const uint64 InAttempt) const
{
	FVoxelTaskStamp Stamp;
	Stamp.WorldEpoch = WorldEpoch;
	Stamp.Token = InAttempt;
	Stamp.OwnerId = EnvironmentOwnerId;
	Stamp.OwnerIncarnation = EnvironmentOwnerIncarnation;
	Stamp.Revision = static_cast<uint8>(InDependency.Kind);
	Stamp.Section = InDependency.Coordinate();
	return Stamp;
}

bool FVoxelGenerationPlanCoordinator::Queue(
	const FVoxelGenerationPlanDependency& InDependency,
	FState& InOutState)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanQueueAttempt);
	if (!PreparePendingRequest(InDependency, InOutState)) return false;
	auto& Request = InOutState.PendingRequest.GetValue();
	Request.WorkClass = InOutState.WorkClass;
	Request.SourcePriority = InOutState.SourcePriority;
	Request.DistanceScore = InOutState.DistanceScore;
	Request.ForwardScore = InOutState.ForwardScore;
	Request.ServiceBand = InOutState.ServicePriority.Band;
	Request.SourceStableKey = InOutState.ServicePriority.SourceStableKey;
	// 正文由原 Cache 租约承担，任务只返回已经授额的读取闭包。
	const auto CaptureConsumer = Request.GenerationConsumer;
	if (InOutState.bWaitingTaskCapacity && InOutState.bWaitingTaskQueueCapacity)
	{
		const bool bSameQueue = Scheduler.GetQueueAdmissionVersion() == InOutState.TaskQueueVersion;
		const bool bSameResources = Scheduler.GetTerrainResources()->Snapshot().Version == InOutState.TaskQueueResourceVersion;
		const bool bSameRequest = Request.InputBytes == InOutState.TaskQueueInputBytes &&
			Request.WorkClass == InOutState.TaskQueueWorkClass &&
			FVoxelTaskScheduler::ResolveServicePriority(Request) == InOutState.TaskQueuePriority;
		if (bSameQueue && bSameResources && bSameRequest && FPlatformTime::Seconds() < InOutState.TaskQueueRetryAt)
		{
			return false;
		}
	}
	else if (InOutState.bWaitingTaskCapacity && Scheduler.GetTerrainResources()->ReleaseVersionExcludingOwner(CaptureConsumer) <=
		InOutState.TaskCapacityVersion)
	{
		return false;
	}
	InOutState.bWaitingTaskCapacity = false;
	InOutState.bWaitingTaskQueueCapacity = false;
	if (InOutState.bWaitingCapacity && Resources->ReleaseVersionExcludingOwner(CaptureConsumer) <= InOutState.CapacityVersion) return false;
	InOutState.bWaitingCapacity = false;
	const uint64 BeforeAdmission = Resources->ReleaseVersionExcludingOwner(CaptureConsumer);
	if ((!InOutState.PrerequisiteRetention || InOutState.bPrerequisiteRetentionPending) && !InOutState.Prerequisites.IsEmpty())
	{
		const FIntPoint Center = PrerequisiteRetentionCenter(InDependency, Config->Recipe->Settings);
		FString Error;
		if (!RetainDependencies(InOutState.Prerequisites, Center, CaptureConsumer, InOutState.PrerequisiteRetention, Error))
		{
			InOutState.bWaitingCapacity = Error.StartsWith(TEXT("CapacityBlocked"));
			InOutState.CapacityVersion = BeforeAdmission;
			if (InOutState.bWaitingCapacity)
			{
				LinkPendingAdmission(InOutState);
			}
			else
			{
				FailAdmission(InDependency, InOutState, Error,
					Error.StartsWith(TEXT("Oversized")) || Error.StartsWith(TEXT("CapacityUnachievable")) ?
					EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::TerminalFailure);
			}
			return false;
		}
		InOutState.bPrerequisiteRetentionPending = false;
	}
	if (!InOutState.PendingReadDependencies)
	{
		// 这些原 Input 授额在本次读取构建期间不可释放；不能把永久峰值不足记成外部容量等待。
		uint64 RequiredInputBytes = Cache->GetRootInputBytes();
		int32 RequiredLeaseCount = RequiredInputBytes ? 1 : 0;
		uint64 Serials[8] = {};
		int32 SerialCount = 0;
		const FVoxelTerrainResourceLease* RequiredLeases[] =
		{
			Storage->ResourceLease.Get(), Storage->StatesLease.Get(), Storage->ConsumersLease.Get(),
			Storage->FactsLease.Get(), Storage->EnvironmentLease.Get(),
			InOutState.PrerequisitesLease.Get(), InOutState.DonationsLease.Get(),
			InOutState.PendingRequest.Record->ResourceLease.Get()
		};
		for (const auto* Lease : RequiredLeases)
		{
			if (!Lease || !Lease->IsOwnedBy(Resources.Get()) || Lease->GetPool() != EVoxelTerrainResourcePool::Input)
			{
				continue;
			}
			const uint64 Serial = Lease->Serial();
			bool bKnown = false;
			for (int32 Index = 0; Index < SerialCount; ++Index)
			{
				bKnown |= Serials[Index] == Serial;
			}
			if (bKnown)
			{
				continue;
			}
			const uint64 Bytes = Lease->Bytes();
			if (Bytes > MAX_uint64 - RequiredInputBytes)
			{
				FailAdmission(InDependency, InOutState, TEXT("Oversized: generation read input floor overflow"),
					EVoxelTaskBlockReason::Oversized);
				return false;
			}
			Serials[SerialCount++] = Serial;
			RequiredInputBytes += Bytes;
			++RequiredLeaseCount;
		}
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ReadLease;
		const uint64 BeforeReadAdmission = Resources->ReleaseVersionExcludingOwner(CaptureConsumer);
		const uint64 ReadBytes = VoxelBoundedAllocation::WorkerSharedBytes<FPlanReadDependencies>();
		const int32 MaximumMissing = MaximumMissingPerExecution(InDependency, Config->Recipe->Settings);
		const uint64 PeakBytes = MaximumMissing > 0 ?
			ReadBytes + VoxelGenerationAllocation::Private::ArrayReserveBytes<FVoxelGenerationPlanDependency, FDefaultAllocator>(MaximumMissing) : ReadBytes;
		const auto Admission = Resources->TryAcquire(CaptureConsumer, EVoxelTerrainResourcePool::Input,
			ReadBytes,
			ReadLease, 0, RequiredInputBytes, RequiredLeaseCount);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			if (Admission == EVoxelTerrainResourceAdmission::CapacityBlocked)
			{
				InOutState.bWaitingCapacity = true;
				InOutState.CapacityVersion = BeforeReadAdmission;
				LinkPendingAdmission(InOutState);
			}
			else
			{
				FailAdmission(InDependency, InOutState,
					Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
					TEXT("Oversized: generation plan read capture is unreachable") : TEXT("InvalidResource: generation plan read capture"),
					Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
					EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::TerminalFailure);
			}
			return false;
		}
		auto ReadDependencies = VoxelBoundedAllocation::MakeWorkerShared<FPlanReadDependencies>(ReadLease);
		ReadDependencies->Lease = MoveTemp(ReadLease);
		ReadDependencies->PeakBytes = PeakBytes;
		ReadDependencies->RequiredInputBytes = RequiredInputBytes;
		ReadDependencies->RequiredLeaseCount = RequiredLeaseCount;
		check(ReadDependencies->GetAllocatedBytes() <= ReadDependencies->Lease->Bytes());
		InOutState.PendingReadDependencies = MoveTemp(ReadDependencies);
	}
	const auto ReadDependencies = StaticCastSharedPtr<FPlanReadDependencies>(InOutState.PendingReadDependencies);
	Request.InputBytes = ReadDependencies->PeakBytes;
	Request.bResumable = true;
	const uint64 BeforeTaskAdmission = Scheduler.GetTerrainResources()->ReleaseVersionExcludingOwner(CaptureConsumer);
	if (!Request.bBlockBound)
	{
		FString CallbackBindingError;
		if (!Request.BindGetBlockReason(Scheduler.GetTerrainResources(), (Request.GenerationConsumer.IsValid() ? Request.GenerationConsumer : Scheduler.GetControlConsumer()),
			[ReadDependencies, CapturedResources = Resources, CaptureConsumer]
			{
				if (ReadDependencies->HydrologyWait.IsBlocked()) return EVoxelTaskBlockReason::Dependency;
				if (!ReadDependencies->bWaitingCapacity.Load()) return EVoxelTaskBlockReason::None;
				uint64 Version = 0;
				return CapturedResources->TryGetReleaseVersionExcludingOwner(CaptureConsumer, Version) &&
					Version > ReadDependencies->CapacityVersion.Load() ? EVoxelTaskBlockReason::None : EVoxelTaskBlockReason::Memory;
			}, CallbackBindingError))
		{
			RejectTaskBinding(InDependency, InOutState, CallbackBindingError, BeforeTaskAdmission);
			return false;
		}
	}
	if (!Request.bExecuteBound)
	{
		FString CallbackBindingError;
		if (!Request.BindExecute(Scheduler.GetTerrainResources(), (Request.GenerationConsumer.IsValid() ? Request.GenerationConsumer : Scheduler.GetControlConsumer()),
			[Dependency = InDependency, CapturedConfig = Config,
			CapturedCache = Cache, PrerequisiteRetention = InOutState.PrerequisiteRetention, ReadDependencies,
			CapturedResources = Resources, CapturedStamp = Request.Stamp, CaptureConsumer](const TAtomic<bool>& Cancel)
			{
				FVoxelTaskResult Result;
				if (Cancel.Load())
				{
					Result.bCanceled = true;
					return Result;
				}
				ReadDependencies->bWaitingCapacity.Store(false);
				ReadDependencies->HydrologyWait = {};
				check(ReadDependencies->Missing.IsEmpty() && ReadDependencies->Missing.GetAllocatedSize() == 0);
				ReadDependencies->bOverflow = false;
				const uint64 BeforeBuild = CapturedResources->ReleaseVersionExcludingOwner(CaptureConsumer);
				const auto ReadAdmission = ReadDependencies->Lease->TryResize(ReadDependencies->PeakBytes,
					ReadDependencies->RequiredInputBytes, ReadDependencies->RequiredLeaseCount);
				if (ReadAdmission != EVoxelTerrainResourceAdmission::Granted)
				{
					if (ReadAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked)
					{
						ReadDependencies->CapacityVersion.Store(BeforeBuild);
						ReadDependencies->bWaitingCapacity.Store(true);
						Result.bSuccess = true;
						Result.bContinue = true;
					}
					else
					{
						Result.Error = TEXT("Oversized: generation plan read capture is unreachable");
					}
					return Result;
				}
				const int32 MaximumMissing = MaximumMissingPerExecution(Dependency, CapturedConfig->Recipe->Settings);
				ReadDependencies->Missing.Reserve(MaximumMissing);
				check(ReadDependencies->GetAllocatedBytes() <= ReadDependencies->Lease->Bytes());
				FVoxelGenerationQuery Query;
				if (!FVoxelGenerationQuery::Create(CapturedConfig, CapturedCache,
					Query, Result.Error, false, true, false, &CaptureConsumer, ReadDependencies->Lease.Get()))
				{
					Result.bCanceled = Cancel.Load();
					if (!Result.bCanceled && Result.Error.StartsWith(TEXT("CapacityBlocked")))
					{
						ReadDependencies->CapacityVersion.Store(BeforeBuild);
						ReadDependencies->bWaitingCapacity.Store(true);
						Result.bSuccess = true;
						Result.bContinue = true;
						Result.Error.Reset();
					}
					ReadDependencies->ReleaseMissing();
					return Result;
				}
				// 原生查询保留构建权限；随后绑定原任务身份，不把它变成项目只读 preflight。
				auto ObserveMissing = [ReadDependencies, MaximumMissing](EVoxelGenerationPlanKind Kind, const FIntVector& Coordinate)
				{
					const auto Missing = MakeDependency(Kind, Coordinate);
					if (ReadDependencies->Missing.Contains(Missing)) return;
					if (ReadDependencies->Missing.Num() == MaximumMissing) ReadDependencies->bOverflow = true;
					else ReadDependencies->Missing.Add(Missing);
				};
				const FVoxelGenerationPlanningReadScope::FObserver Observer(ObserveMissing);
				FVoxelGenerationPlanningReadScope NativeReads(&Observer, &CapturedStamp, &Cancel, &CaptureConsumer);
				FVoxelHydrologyWait ObservedHydrologyWait;
				FVoxelHydrologyWaitScope HydrologyWaitScope(ObservedHydrologyWait);

				switch (Dependency.Kind)
				{
				case EVoxelGenerationPlanKind::Hydrology:
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanHydrologyImmediateBatch);
					FVoxelHydrologyPlanPtr Plan;
					// 同一次 Worker 调用只复用局部 Query 与读取授额；等待外部依赖时仍返回原调度路径。
					constexpr int32 MaximumImmediateSteps = 32;
					const double BatchDeadline = FPlatformTime::Seconds() + 0.002;
					int32 Steps = 0;
					do
					{
						Plan.Reset();
						Result.Error.Reset();
						Result.bSuccess = Query.EnsureHydrologyPlan(Dependency.HydrologyKey,
							Plan, Result.Error, &Cancel, true);
						++Steps;
					} while (!Result.bSuccess && !Cancel.Load() && !ReadDependencies->bOverflow &&
						ReadDependencies->Missing.IsEmpty() && Result.Error.StartsWith(TEXT("YieldedImmediate:")) &&
						Steps < MaximumImmediateSteps && FPlatformTime::Seconds() < BatchDeadline);
#if !UE_BUILD_SHIPPING
					if (Steps > 1)
					{
						static TAtomic<uint64> Batches{0};
						const uint64 Count = ++Batches;
						if ((Count & (Count - 1)) == 0)
							UE_LOG(LogTemp, Display, TEXT("Voxel hydrology immediate query batches: %llu lastSteps=%d"), Count, Steps);
					}
#endif
					break;
				}

				case EVoxelGenerationPlanKind::HydrologyPath:
				case EVoxelGenerationPlanKind::HydrologyWaterProfile:
				case EVoxelGenerationPlanKind::HydrologyRegionGraph:
				{
					Result.bSuccess = Query.AdvanceScheduledHydrologyRegion(Dependency.HydrologyKey, Dependency.Kind, Result.Error, &Cancel);
					break;
				}
				case EVoxelGenerationPlanKind::HydrologyTopology:
				{
					FVoxelHydrologyPlanPtr Topology;
					Result.bSuccess = Query.EnsureHydrologyTopology(Dependency.HydrologyKey, Topology, Result.Error, &Cancel);
					break;
				}
				case EVoxelGenerationPlanKind::Cave:
				{
					FVoxelCavePlanPtr Plan;
					Result.bSuccess = Query.EnsureCavePlan(Dependency.TileKey,
						Plan, Result.Error, &Cancel);
					break;
				}
				case EVoxelGenerationPlanKind::Structure:
				{
					FVoxelStructurePlanPtr Plan;
					Result.bSuccess = Query.EnsureStructurePlan(Dependency.TileKey,
						Plan, Result.Error, &Cancel);
					break;
				}
				case EVoxelGenerationPlanKind::Feature:
				{
					FVoxelFeaturePlanPtr Plan;
					Result.bSuccess = Query.EnsureFeaturePlan(Dependency.TileKey,
						Plan, Result.Error, &Cancel);
					break;
				}
				case EVoxelGenerationPlanKind::Ecology:
				{
					FVoxelEcologyPlanPtr Plan;
					Result.bSuccess = Query.EnsureEcologyPlan(Dependency.EcologyKey,
						Plan, Result.Error, &Cancel);
					break;
				}
				case EVoxelGenerationPlanKind::Count:
					Result.Error = TEXT("Invalid generation plan kind");
					break;
				}
				Result.bCanceled = Cancel.Load();
				if (ReadDependencies->bOverflow)
				{
					Result.bSuccess = false;
					Result.Error = TEXT("生成事实的实际采样闭包超过上限");
				}
				Result.CustomPayload = ReadDependencies;
				if (!Result.bCanceled && !ReadDependencies->bOverflow && Result.Error.StartsWith(TEXT("Yielded")))
				{
					Result.bSuccess = true;
					Result.bContinue = true;
					// 保留生产者的即时续跑证明，让调度器在本次工作线程授额内连续推进。
					Result.bContinueImmediately = Result.Error.StartsWith(TEXT("YieldedImmediate:"));
					if (!Result.bContinueImmediately && ObservedHydrologyWait.IsBlocked())
					{
						TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanSliceWaitForProducer);
						CapturedCache->RecordHydrologyProducerWait(ObservedHydrologyWait.Producer);
						ReadDependencies->HydrologyWait = MoveTemp(ObservedHydrologyWait);
#if !UE_BUILD_SHIPPING
						static TAtomic<uint64> HydrologyWaits{0};
						const uint64 Count = ++HydrologyWaits;
						if ((Count & (Count - 1)) == 0)
						{
							UE_LOG(LogTemp, Display, TEXT("Voxel hydrology waits on active slice: count=%llu epoch=%llu"),
								Count, CapturedStamp.WorldEpoch);
						}
#endif
					}
					Result.Error.Reset();
				}

				if (!Result.bCanceled && !ReadDependencies->bOverflow && Result.Error.StartsWith(TEXT("CapacityBlocked")))
				{
					ReadDependencies->CapacityVersion.Store(BeforeBuild);
					ReadDependencies->bWaitingCapacity.Store(true);
					Result.bSuccess = true;
					Result.bContinue = true;
					Result.Error.Reset();
				}
				if (!Result.Error.StartsWith(TEXT("DependencyNotReady")))
				{
					ReadDependencies->ReleaseMissing();
				}
				return Result;
			}, CallbackBindingError))
		{
			RejectTaskBinding(InDependency, InOutState, CallbackBindingError, BeforeTaskAdmission);
			return false;
		}
	}
	if (!Request.bApplyBound)
	{
		FString CallbackBindingError;
		if (!Request.BindApply(Scheduler.GetTerrainResources(), (Request.GenerationConsumer.IsValid() ? Request.GenerationConsumer : Scheduler.GetControlConsumer()),
			[this, WeakStorage = TWeakPtr<FStorage, ESPMode::ThreadSafe>(Storage), Dependency = InDependency](FVoxelTaskResult&& Result)
			{
				const auto CapturedStorage = WeakStorage.Pin();
				if (!CapturedStorage || CapturedStorage->Owner != this) return;
				FState* State = Storage->States.Find(Dependency);
				if (!State || Result.Stamp.WorldEpoch != WorldEpoch || Result.Stamp.OwnerId != EnvironmentOwnerId ||
					Result.Stamp.OwnerIncarnation != EnvironmentOwnerIncarnation || Result.Stamp.Token != State->AttemptId)
				{
					return;
				}
				State->bInFlight = false;
				if (Result.bCanceled)
				{
					const uint64 Count = ++Storage->CanceledResults;
					if (Count <= 8 || Count % 1024 == 0)
					{
						UE_LOG(LogTemp, Display, TEXT("Voxel plan canceled result: count=%llu kind=%d key=%s attempt=%llu cached=%d executeMs=%.3f subscriptions=%d parents=%d displaced=%d pendingAdmission=%d"),
							Count, int32(Dependency.Kind), *Dependency.Coordinate().ToString(), Result.Stamp.Token,
							IsCached(Dependency), Result.ExecuteMilliseconds, State->Donations.Num(), PriorityGraph.HasConsumers(State->PriorityNode),
							Result.bAdmissionDisplaced, State->bAttemptPendingAdmission);
					}
				}

				const bool bNeedsDependencies = !Result.bCanceled && Result.Error.StartsWith(TEXT("DependencyNotReady"));
				bool bDependenciesScheduled = false;
				if (bNeedsDependencies)
				{
					const auto Reads = StaticCastSharedPtr<const FPlanReadDependencies>(Result.CustomPayload);
					if (Reads)
					{
						FClosureRegistration Registration(*this);
						int32 Required = State->Prerequisites.Num();
						for (const auto& Missing : Reads->Missing) if (!State->Prerequisites.Contains(Missing)) ++Required;
#if !UE_BUILD_SHIPPING
						static const bool bTraceHydrologyDependencies = FParse::Param(FCommandLine::Get(),
							TEXT("TerrainHydrologyDependencyDetails"));
						if (bTraceHydrologyDependencies && IsHydrologyComponent(Dependency.Kind))
						{
							FString TopologyKeys;
							for (const auto& Missing : Reads->Missing)
							{
								const bool bKnown = State->Prerequisites.Contains(Missing);
								TopologyKeys.Appendf(TEXT(" %s[%s,%s]"), *Missing.Coordinate().ToString(),
									bKnown ? TEXT("known") : TEXT("new"), IsCached(Missing) ? TEXT("ready") : TEXT("missing"));
							}
							UE_LOG(LogTemp, Display, TEXT("Voxel hydrology topology wait: epoch=%llu kind=%d region=%s token=%llu inputs:%s"),
								Result.Stamp.WorldEpoch, int32(Dependency.Kind), *Dependency.Coordinate().ToString(),
								Result.Stamp.Token, *TopologyKeys);
						}
#endif
						FString AdmissionError;
						bool bRegistered = PreparePrerequisites(*State, Required, AdmissionError);
						if (!bRegistered) Result.Error = MoveTemp(AdmissionError);
						for (const auto& Missing : Reads->Missing)
						{
							if (!bRegistered) break;
							if (!State->Prerequisites.Contains(Missing))
							{
								if (State->Prerequisites.Num() == MaximumHydrologyDependencies)
								{
									Result.Error = TEXT("生成事实的累计采样闭包超过上限");
									bRegistered = false;
									break;
								}
								check(TopologyRevision != MAX_uint64);
								++TopologyRevision;
								State->bHasObservedPrerequisites = true;
								State->Prerequisites.Add(Missing);
							}
						}
						for (const auto& Missing : Reads->Missing)
						{
							if (!bRegistered) break;
							State = Storage->States.Find(Dependency);
							if (!State->Prerequisites.Contains(Missing)) continue;
							FString Error;
							if (!RegisterClosure(Missing, Registration, Error))
							{
								Result.Error = MoveTemp(Error);
								bRegistered = false;
								break;
							}
						}
						State = Storage->States.Find(Dependency);
						const FVoxelGenerationConsumerKey RetentionConsumer{EVoxelGenerationConsumerKind::WorldFact, Result.Stamp.WorldEpoch,
							Result.Stamp.OwnerId, Result.Stamp.OwnerIncarnation, EVoxelGenerationSpatialKind::Section,
							Result.Stamp.Section, Result.Stamp.Section, Result.Stamp.Token};
						FString RetentionError;
						State->bPrerequisiteRetentionPending = true;
						if (!RetainDependencies(State->Prerequisites,
							PrerequisiteRetentionCenter(Dependency, Config->Recipe->Settings),
							RetentionConsumer, State->PrerequisiteRetention, RetentionError))
						{
							Result.Error = MoveTemp(RetentionError);
							bRegistered = false;
						}
						else State->bPrerequisiteRetentionPending = false;
						if (bRegistered)
						{
							FString GraphError;
							if (SetFactDependencies(Dependency, GraphError))
							{
								Registration.Commit();
								for (const auto& Missing : Reads->Missing)
								{
									FState& Child = Storage->States.FindChecked(Missing);
									if (Child.State != EVoxelPlanDependencyState::Failed && !Child.bInFlight)
										LinkPendingAdmission(Child);
								}
								bDependenciesScheduled = !Reads->Missing.IsEmpty();
							}
							else Result.Error = MoveTemp(GraphError);
						}
					}
				}
				State = Storage->States.Find(Dependency);
				check(State);
				ON_SCOPE_EXIT
				{
					// The coordinator now owns this dependency wait. Wake terrain consumers on the result.
					if (!bDependenciesScheduled) WakeConsumers(Dependency);
					const FState* Current = Storage->States.Find(Dependency);
					if (Current && Current->Donations.IsEmpty() && Current->State != EVoxelPlanDependencyState::Queued &&
						!PriorityGraph.HasConsumers(Current->PriorityNode))
					{
						ForgetFact(Dependency);
					}
				};
				if (Result.bCanceled || Result.Error.StartsWith(TEXT("DependencyNotReady")) ||
					Result.Error.StartsWith(TEXT("CapacityBlocked")))
				{
					// 容量置换继续同一逻辑请求，不能遗留旧准入记录或重置首次请求时间。
					const bool bContinuingHydrology = OwnsHydrologyBuild(Dependency.Kind) && bNeedsDependencies;
					State->bAttemptPendingAdmission = Result.bAdmissionDisplaced || bContinuingHydrology;
					State->State = EVoxelPlanDependencyState::Missing;
					LinkPendingAdmission(*State);
					return;
				}
				if (Result.bSuccess)
				{
					Result.MarkWorkUsed();
					State->State = EVoxelPlanDependencyState::Ready;
					State->Error.Reset();
					return;
				}
				if (bNeedsDependencies && OwnsHydrologyBuild(Dependency.Kind))
				{
					Cache->CancelScheduledHydrologyBuild(Dependency.Kind, Dependency.HydrologyKey, WorldEpoch, EnvironmentOwnerId,
						EnvironmentOwnerIncarnation, State->AttemptId);
				}
				State->State = EVoxelPlanDependencyState::Failed;
				State->Error = MoveTemp(Result.Error);
				UE_LOG(LogTemp, Error, TEXT("Voxel plan build failed: kind=%d key=%s error=%s"),
					static_cast<int32>(Dependency.Kind), *Dependency.Coordinate().ToString(),
					*State->Error);
			}, CallbackBindingError))
		{
			RejectTaskBinding(InDependency, InOutState, CallbackBindingError, BeforeTaskAdmission);
			return false;
		}
	}
	// Scheduler 的成功入队会 Pump 并通知外部；Request 与槽引用必须在调用前分离。
	const auto AdmissionStorage = Storage;
	const FGuid AdmissionNode = InOutState.PriorityNode;
	const FVoxelTaskStamp AdmissionStamp = Request.Stamp;
	FVoxelTaskRequest Submission = MoveTemp(Request);
	UnlinkPendingAdmission(InOutState);
	// 保留同一原生冷记录跨越 Enqueue；拒收时恢复它，不在满额池重新分配。
	auto PendingRecord = DetachPendingRequest(InOutState);
	InOutState.PendingReadDependencies.Reset();
	InOutState.bAttemptPendingAdmission = false;
	InOutState.bWaitingTaskCapacity = false;
	InOutState.bWaitingTaskQueueCapacity = false;
	InOutState.bWaitingCapacity = false;
	InOutState.State = EVoxelPlanDependencyState::Queued;
	InOutState.bInFlight = true;
	if (Scheduler.Enqueue(MoveTemp(Submission)))
	{
		return true;
	}
	if (Storage != AdmissionStorage || !Storage || Storage->Owner != this ||
		AdmissionStamp.OwnerIncarnation != EnvironmentOwnerIncarnation)
	{
		return false;
	}
	auto* Current = Storage->States.Find(InDependency);
	if (!Current || Current->PriorityNode != AdmissionNode || Current->AttemptId != AdmissionStamp.Token ||
		Current->PendingRequest.IsSet() || !Current->bInFlight || Current->State != EVoxelPlanDependencyState::Queued ||
		Submission.GenerationConsumer != CaptureConsumer)
	{
		return false;
	}
	Current->bInFlight = false;
	Current->State = EVoxelPlanDependencyState::Missing;
	Current->bAttemptPendingAdmission = true;
	Current->PendingReadDependencies = ReadDependencies;
	PendingRecord->Request = MoveTemp(Submission);
	AttachPendingRequest(*Current, MoveTemp(PendingRecord));
	const auto Reason = Current->PendingRequest.GetValue().Blocked;
	{
		const uint16 Reasons = static_cast<uint16>(Reason);
		if (Reasons & (static_cast<uint16>(EVoxelTaskBlockReason::Oversized) | static_cast<uint16>(EVoxelTaskBlockReason::TerminalFailure)))
		{
			FailAdmission(InDependency, *Current, Reasons & static_cast<uint16>(EVoxelTaskBlockReason::Oversized) ?
				TEXT("Oversized: generation task admission is unreachable") : TEXT("InvalidRequest: generation task admission rejected"), Reason);
		}
		else
		{
			WaitForTaskAdmission(*Current, BeforeTaskAdmission, Reason);
		}
	}
	return false;
}

FVoxelGenerationDependencyStatus FVoxelGenerationPlanCoordinator::Ensure(
	TConstArrayView<FVoxelGenerationPlanDependency> InDependencies,
	const EVoxelWorkClass InWorkClass,
	const int32 InSourcePriority,
	const double InDistanceScore,
	const double InForwardScore,
	const FVoxelGenerationConsumerKey& InConsumer)
{
	check(IsInGameThread());
	if (!InConsumer.IsValid() || InConsumer.WorldEpoch != WorldEpoch ||
		!FMath::IsFinite(InDistanceScore) || InDistanceScore < 0.0 || !FMath::IsFinite(InForwardScore))
	{
		return {false, true, TEXT("Invalid generation consumer or priority")};
	}
	FVoxelTaskRequest PriorityRequest;
	PriorityRequest.Kind = EVoxelTaskKind::GenerateExactBase;
	PriorityRequest.WorkClass = InWorkClass;
	PriorityRequest.SourcePriority = InSourcePriority;
	PriorityRequest.DistanceScore = InDistanceScore;
	PriorityRequest.ForwardScore = InForwardScore;
	PriorityRequest.SourceStableKey = InConsumer.OwnerId;
	const FVoxelTerrainServicePriority Priority = FVoxelTaskScheduler::ResolveServicePriority(PriorityRequest);
	return Ensure(InDependencies, InWorkClass, Priority, InConsumer);
}

FVoxelGenerationDependencyStatus FVoxelGenerationPlanCoordinator::Ensure(
	TConstArrayView<FVoxelGenerationPlanDependency> InDependencies, const EVoxelWorkClass InWorkClass,
	const FVoxelTerrainServicePriority& Priority, const FVoxelGenerationConsumerKey& InConsumer,
	const FVoxelGenerationCacheRetentionLease* InRetainedDependencies, const bool bInGatheredBoundsClosure)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanNaturalEnsure);
	check(IsInGameThread());
	if (!InConsumer.IsValid() || InConsumer.WorldEpoch != WorldEpoch || !HasValidSourcePriority(Priority))
	{
		return {false, true, TEXT("生成事实需要完整Source优先级与Consumer身份")};
	}

	if (Storage)
		if (const auto* Existing = Storage->Consumers.Find(InConsumer); Existing && Existing->bRetiring)
			return {false, false, {}, true};

	// Section 或 Fine 分片已持有原保留租约；仅在完整闭包都已缓存且尚无订阅时跳过临时图注册。
	// 任一未知前置、缺失事实或版本变化都交回原 Ensure、订阅和唤醒路径。
	bool bValidateReadyShortcut = false;
#if !UE_BUILD_SHIPPING
	static const bool bValidateShortcut = FParse::Param(FCommandLine::Get(), TEXT("ValidateVoxelPlanReadyShortcut"));
	static bool bDisableShortcut = false;
	static uint64 ShortcutCandidates = 0;
	static uint64 ShortcutValidations = 0;
#endif
	if (InRetainedDependencies && InRetainedDependencies->GetResourceLease()->IsOwnedBy(Resources.Get()) &&
		(InConsumer.Kind == EVoxelGenerationConsumerKind::F0Section || InConsumer.Kind == EVoxelGenerationConsumerKind::FineShard) &&
		Storage && Storage->Owner == this && !Storage->Consumers.Contains(InConsumer) &&
		InDependencies.Num() > 0 && InDependencies.Num() <= 512
#if !UE_BUILD_SHIPPING
		&& !bDisableShortcut
#endif
		)
	{
		const auto IsCompleteAndCached = [&]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanRetainedReadyShortcut);
			const uint64 Generation = Cache->GetHydrologyGeneration();
			const uint64 Retirement = Cache->GetHydrologyRetirementRevision();
			constexpr int32 MaximumBatch = FVoxelGenerationPlanCache::MaximumAvailabilityBatch;
			FVoxelGenerationPlanAvailabilityQuery Queries[MaximumBatch];
			for (int32 First = 0; First < InDependencies.Num();)
			{
				const int32 Count = FMath::Min(MaximumBatch, InDependencies.Num() - First);
				for (int32 Index = 0; Index < Count; ++Index)
				{
					const auto& Dependency = InDependencies[First + Index];
					Queries[Index].Kind = Dependency.Kind;
					Queries[Index].Coordinate = Dependency.Coordinate();
				}
				Cache->HasPlans(MakeArrayView(Queries, Count));
				for (int32 Index = 0; Index < Count; ++Index) if (!Queries[Index].bReady) return false;
				First += Count;
			}
			constexpr uint32 SlotCount = 1024;
			uint16 Slots[SlotCount] = {};
			// GatherForBounds 已按当前配方加入每个计划键的完整前置范围。
			// 任意外部传入的键列表仍需验证闭包，不能只凭缓存命中通过。
			if (!bInGatheredBoundsClosure)
			{
				for (int32 Index = 0; Index < InDependencies.Num(); ++Index)
				{
					uint32 Slot = GetTypeHash(InDependencies[Index]) & (SlotCount - 1);
					while (Slots[Slot] && !(InDependencies[Slots[Slot] - 1] == InDependencies[Index]))
						Slot = (Slot + 1) & (SlotCount - 1);
					Slots[Slot] = uint16(Index + 1);
				}
			}
			const auto Contains = [&](const FVoxelGenerationPlanDependency& InDependency)
			{
				uint32 Slot = GetTypeHash(InDependency) & (SlotCount - 1);
				while (Slots[Slot])
				{
					if (InDependencies[Slots[Slot] - 1] == InDependency) return true;
					Slot = (Slot + 1) & (SlotCount - 1);
				}
				return false;
			};
			for (const auto& Dependency : InDependencies)
			{
				if (const FState* State = Storage->States.Find(Dependency))
				{
					if (!State->PriorityNode.IsValid() || State->bRegistering || State->bRegistrationPending ||
						State->State != EVoxelPlanDependencyState::Ready || State->bInFlight ||
						State->bAttemptPendingAdmission || State->bAdmissionLinked || State->PendingRequest.IsSet()) return false;
					if (!bInGatheredBoundsClosure)
						for (const auto& Prerequisite : State->Prerequisites) if (!Contains(Prerequisite)) return false;
				}
				else if (!bInGatheredBoundsClosure && Dependency.Kind != EVoxelGenerationPlanKind::Hydrology)
				{
					FIntPoint Min;
					FIntPoint Max;
					int32 Count = 0;
					FString Error;
					if (!GetPrerequisiteRange(Dependency, Min, Max, Count, Error)) return false;
					if (Count)
						for (int64 Y = Min.Y; Y <= Max.Y; ++Y)
							for (int64 X = Min.X; X <= Max.X; ++X)
								if (!Contains(MakeDependency(GetPrerequisiteKind(Dependency), FIntVector(int32(X), int32(Y), 0)))) return false;
				}
			}
			return Generation == Cache->GetHydrologyGeneration() && Retirement == Cache->GetHydrologyRetirementRevision();
		};
		if (IsCompleteAndCached())
		{
#if !UE_BUILD_SHIPPING
			++ShortcutCandidates;
			bValidateReadyShortcut = bValidateShortcut && (ShortcutCandidates % 128) == 1;
			if (!bValidateReadyShortcut)
			{
				if ((ShortcutCandidates & (ShortcutCandidates - 1)) == 0)
					UE_LOG(LogTemp, Display, TEXT("Voxel retained plan ready shortcut: candidates=%llu validations=%llu"), ShortcutCandidates, ShortcutValidations);
				return {true, false, {}};
			}
#else
			return {true, false, {}};
#endif
		}
	}
	// 同一请求复用哈希，查找仍核对完整身份，不缓存事实就绪状态。
	const uint32 ConsumerHash = GetTypeHash(InConsumer);
	FString Error;
	if (!PrepareStorage(Error)) return {false, !Error.StartsWith(TEXT("CapacityBlocked")), MoveTemp(Error)};
	const auto CapturedStorage = Storage;
	FVoxelGenerationDependencyStatus Status;
	{
		// 登记期间保留原批次边界，事实任务由原准入队列按共享期限推进。
		FVoxelTaskScheduler::FEnqueueBatch EnqueueBatch(Scheduler);
		FVoxelGenerationRequiredSourceScope RootSources(&Resources.Get(), this, &VisitControlSources);
		FClosureRegistration Registration(*this);
		FClosureDemand Desired(*this);
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnsureClosure);
			for (const auto& Dependency : InDependencies)
			{
				if (!RegisterClosure(Dependency, Registration, Error))
					return {false, !Error.StartsWith(TEXT("CapacityBlocked")), MoveTemp(Error)};
				Desired.Add(Dependency);
			}
		}
		FConsumerState* Consumer = Storage->Consumers.FindByHash(ConsumerHash, InConsumer);
		if (!Consumer)
		{
			if (!PrepareMap<FVoxelGenerationConsumerKey, FConsumerState>(Storage->Consumers, Storage->Consumers.Num() + 1,
				Storage->ConsumersCapacity, Storage->ConsumersLease, Error)) return {false, !Error.StartsWith(TEXT("CapacityBlocked")), MoveTemp(Error)};
			const FGuid Node = FGuid::NewGuid();
			if (!PriorityGraph.Register(Node, Priority, Error)) return {false, !Error.StartsWith(TEXT("CapacityBlocked")), MoveTemp(Error)};
			Consumer = &Storage->Consumers.Add(InConsumer);
			Consumer->PriorityNode = Node;
		}
		Consumer->bHydrologyReadinessTracked = false;
		bool bSameDependencies = false;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnsureBinding);
			bool bSame = Consumer->Dependencies.Num() == Desired.Count;
			for (FGuid Node = Desired.Head; bSame && Node.IsValid();)
			{
				const auto& Dependency = Storage->PriorityFacts.FindChecked(Node);
				bSame = Consumer->Dependencies.Contains(Dependency);
				Node = Storage->States.FindChecked(Dependency).NextDesired;
			}
			bSameDependencies = bSame;
			if (!bSame)
			{
				check(Consumer->SubscriptionRevision != MAX_uint64);
				++Consumer->SubscriptionRevision;
				int32 GrowthCount = 0;
				for (FGuid Node = Desired.Head; Node.IsValid();)
				{
					const auto& State = Storage->States.FindChecked(Storage->PriorityFacts.FindChecked(Node));
					if (State.Donations.FindByHash(ConsumerHash, InConsumer) == nullptr && State.Donations.Num() + 1 > State.DonationsCapacity) ++GrowthCount;
					Node = State.NextDesired;
				}
				FVoxelGenerationRequiredSourceScope PreviousDependenciesSource(&Resources.Get(), Consumer->DependenciesLease.Get());
				FVoxelGenerationRequiredCapacity RequiredScratch;
				if (!FVoxelGenerationRequiredSourceScope::Collect(Resources.Get(), nullptr, RequiredScratch, Error))
					return {false, true, MoveTemp(Error)};
				FVoxelGenerationWorkspace Scratch(Resources, ControlConsumer,
					RequiredScratch.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], RequiredScratch.LeaseCount);
				TSet<FGuid> DependencyNodes;
				TArray<FDonationGrowth> Growth;
				ON_SCOPE_EXIT
				{
					Scratch.FreeArray(Growth);
					Scratch.FreeSet(DependencyNodes);
				};
				if (!Scratch.ReserveSet(DependencyNodes, Desired.Count, Error) ||
					!Scratch.ReserveArray(Growth, GrowthCount, Error))
					return {false, !Error.StartsWith(TEXT("CapacityBlocked")), MoveTemp(Error)};
				// 新租约在本段只由Growth强持，提交前未向任何其它来源暴露，也不会调整池/字节。
				// 因此可精确累加实际Input字节和原租约数，避免第N次授额重放前N-1个来源。
				FVoxelGenerationRequiredCapacity GrowthCapacity;
				FVoxelGenerationRequiredSourceScope GrowthSources(&Resources.Get(), &GrowthCapacity,
					[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
					{
						const auto& Capacity = *static_cast<const FVoxelGenerationRequiredCapacity*>(Context);
						if (Capacity.LeaseCount) Visit({Context, 0, EVoxelTerrainResourcePool::Input,
							Capacity.Bytes[int32(EVoxelTerrainResourcePool::Input)], Capacity.LeaseCount});
					});
				const double DonationStarted = FPlatformTime::Seconds();
				for (FGuid Node = Desired.Head; Node.IsValid();)
				{
					const auto& State = Storage->States.FindChecked(Storage->PriorityFacts.FindChecked(Node));
					DependencyNodes.Add(Node);
					if (State.Donations.FindByHash(ConsumerHash, InConsumer) == nullptr && State.Donations.Num() + 1 > State.DonationsCapacity)
					{
						FDonationGrowth Plan;
						Plan.Node = Node;
						Plan.Capacity = FMath::Max(State.Donations.Num() + 1, FMath::Max(4, State.DonationsCapacity * 2));
						FVoxelGenerationRequiredSourceScope PreviousDonationSource(&Resources.Get(), State.DonationsLease.Get());
						FVoxelGenerationRequiredCapacity Required;
						if (!FVoxelGenerationRequiredSourceScope::Collect(Resources.Get(), nullptr, Required, Error))
							return {false, true, MoveTemp(Error)};
						const auto Admission = Resources->TryAcquire(ControlConsumer, EVoxelTerrainResourcePool::Input,
							VoxelGenerationAllocation::Private::SetReserveBytes<TPair<FVoxelGenerationConsumerKey, FDonation>>(State.Donations, Plan.Capacity),
							Plan.Lease, 0, Required.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
						if (Admission != EVoxelTerrainResourceAdmission::Granted)
						{
							return {false, Admission != EVoxelTerrainResourceAdmission::CapacityBlocked,
								Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: generation donations") :
								Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? TEXT("CapacityUnachievable: generation donations and retained inputs") :
								TEXT("InvalidRequest: generation donations")};
						}
						EVoxelTerrainResourcePool GrantedPool;
						uint64 GrantedBytes = 0;
						uint64& PrefixBytes = GrowthCapacity.Bytes[int32(EVoxelTerrainResourcePool::Input)];
						if (!Plan.Lease->ReadCapacity(GrantedPool, GrantedBytes) || GrantedPool != EVoxelTerrainResourcePool::Input ||
							GrantedBytes > MAX_uint64 - PrefixBytes || GrowthCapacity.LeaseCount == MAX_int32)
							return {false, true, TEXT("CapacityUnachievable: invalid owned donation prefix")};
						PrefixBytes += GrantedBytes;
						++GrowthCapacity.LeaseCount;
						Growth.Add(MoveTemp(Plan));
					}
					Node = State.NextDesired;
				}
				if (Growth.Num() >= 1024)
					UE_LOG(LogTemp, Display, TEXT("Voxel donation preparation: dependencies=%d growth=%d inputBytes=%llu leases=%d ms=%.3f"),
						Desired.Count, Growth.Num(), GrowthCapacity.Bytes[int32(EVoxelTerrainResourcePool::Input)],
						GrowthCapacity.LeaseCount, (FPlatformTime::Seconds() - DonationStarted) * 1000.0);
				if (!PrepareMap<FVoxelGenerationPlanDependency, FSubscription>(Consumer->Dependencies, Desired.Count,
					Consumer->Capacity, Consumer->DependenciesLease, Error)) return {false, !Error.StartsWith(TEXT("CapacityBlocked")), MoveTemp(Error)};
				for (auto& Plan : Growth)
				{
					EVoxelTerrainResourcePool GrantedPool;
					uint64 GrantedBytes = 0;
					uint64& PrefixBytes = GrowthCapacity.Bytes[int32(EVoxelTerrainResourcePool::Input)];
					if (!Plan.Lease->ReadCapacity(GrantedPool, GrantedBytes) || GrantedPool != EVoxelTerrainResourcePool::Input ||
						GrantedBytes > PrefixBytes || GrowthCapacity.LeaseCount <= 0)
						return {false, true, TEXT("CapacityUnachievable: invalid donation ownership transfer")};
					auto& State = Storage->States.FindChecked(Storage->PriorityFacts.FindChecked(Plan.Node));
					State.Donations.Reserve(Plan.Capacity);
					check(VoxelGenerationAllocation::AllocatedBytes(State.Donations) <= Plan.Lease->Bytes());
					PrefixBytes -= GrantedBytes;
					--GrowthCapacity.LeaseCount;
					State.DonationsLease = MoveTemp(Plan.Lease);
					State.DonationsCapacity = Plan.Capacity;
				}
				check(GrowthCapacity.LeaseCount == 0 && GrowthCapacity.Bytes[int32(EVoxelTerrainResourcePool::Input)] == 0);
				if (!PriorityGraph.SetDependencies(Consumer->PriorityNode, DependencyNodes, Error))
					return {false, !Error.StartsWith(TEXT("CapacityBlocked")), MoveTemp(Error)};
			}
			PriorityGraph.SetPriority(Consumer->PriorityNode, Priority);
			Registration.Commit();
		}
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnsurePrune);
			if (!bSameDependencies)
			{
				for (auto Edge = Consumer->Dependencies.CreateIterator(); Edge; ++Edge)
				{
					if (!Desired.Contains(Edge.Key()))
					{
						UnlinkSubscriptionWake(*Consumer, Edge.Value());
						RemoveSubscription(Edge.Key(), InConsumer, Edge.Value().Id);
						Edge.RemoveCurrent();
					}
				}
			}
		}
		const bool bRefreshDonations = !bSameDependencies || Consumer->DonationWorkClass != InWorkClass ||
			!Consumer->DonationPriority.IsSet() || Consumer->DonationPriority.GetValue() != Priority;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnsureReadiness);
#if CPUPROFILERTRACE_ENABLED
			const int32 ProbeIndex = Desired.Count > 0 ? int32((ConsumerHash ^ uint32(GFrameCounter)) % uint32(Desired.Count)) : INDEX_NONE;
			int32 ReadinessIndex = 0;
#endif
			const auto SelectProbe = [&]()
			{
#if CPUPROFILERTRACE_ENABLED
				return ReadinessIndex++ == ProbeIndex;
#else
				return false;
#endif
			};
			Status.bReady = true;
			const uint64 HydrologyRevision = Cache->GetHydrologyRetirementRevision();
			bool bOnlyLeafHydrology = Desired.Count > 0;
			Consumer->MissingHydrology = 0;
			const auto VisitReadiness = [&](const FVoxelGenerationPlanDependency& Dependency, FSubscription* Subscription,
				const bool bProbe, const bool* InCached)
			{
				auto& State = Storage->States.FindChecked(Dependency);
				if (!Subscription)
				{
					checkf(NextSubscriptionId != MAX_uint64, TEXT("Generation subscription serial exhausted"));
					Subscription = &Consumer->Dependencies.Add(Dependency);
					Subscription->Id = ++NextSubscriptionId;
				}
				if (bRefreshDonations)
				{
					const auto Previous = State.ServicePriority;
					const FDonation* ExistingDonation = State.Donations.FindByHash(ConsumerHash, InConsumer);
					if (!ExistingDonation || ExistingDonation->WorkClass != InWorkClass ||
						ExistingDonation->Priority != Priority || ExistingDonation->SubscriptionId != Subscription->Id)
					{
						TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnsureDonationChange);
						UpdateDonation(State, InConsumer, {InWorkClass, Priority, Subscription->Id});
					}
					if (State.bInFlight && Previous != State.ServicePriority) Cache->RecordPlanDonation(Dependency.Kind);
				}
				bool bCached;
				if (InCached) bCached = *InCached;
				else
				{
#if CPUPROFILERTRACE_ENABLED
					TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_PlanReadinessCacheProbe, bProbe);
#endif
					bCached = IsCached(Dependency);
				}
				if (bCached)
				{
					const bool bPendingRequest = State.bAttemptPendingAdmission || State.PendingRequest.IsSet();
					const bool bBecameReady = State.State != EVoxelPlanDependencyState::Ready;
					if (bPendingRequest || State.WaitingPrerequisite.IsValid()) ClearPendingRequest(State);
					State.State = EVoxelPlanDependencyState::Ready;
					State.Error.Reset();
					if (bPendingRequest) WakeConsumers(Dependency);
					else if (bBecameReady) WakePrerequisiteWaiters(State.PriorityNode);
				}
				else if (State.State == EVoxelPlanDependencyState::Ready)
					State.State = State.bInFlight ? EVoxelPlanDependencyState::Queued : EVoxelPlanDependencyState::Missing;
				if (State.State == EVoxelPlanDependencyState::Failed)
				{
					Status.bFailed = true;
					Status.Error = State.Error;
				}
				Status.bReady &= bCached;
				bOnlyLeafHydrology &= Dependency.Kind == EVoxelGenerationPlanKind::Hydrology && State.Prerequisites.IsEmpty();
				Subscription->bHydrologyReady = bCached;
				if (!bCached) ++Consumer->MissingHydrology;
				if (Subscription->bWakePending)
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnsureAcknowledgeWake);
					// 本次已消费该事实的最新状态；后续变化仍可按原订阅重新唤醒。
					UnlinkSubscriptionWake(*Consumer, *Subscription);
				}
				return State.NextDesired;
			};
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_PlanReadinessExistingSubscriptions, bSameDependencies);
				TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_PlanReadinessChangedSubscriptions, !bSameDependencies);
				if (Desired.Count <= FVoxelGenerationPlanCache::ShardCount)
				{
					if (bSameDependencies)
					{
						for (auto& Edge : Consumer->Dependencies)
						{
							const bool bProbe = SelectProbe();
							TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_PlanReadinessEdgeProbe, bProbe);
							VisitReadiness(Edge.Key, &Edge.Value, bProbe, nullptr);
						}
					}
					else
					{
						for (FGuid Node = Desired.Head; Node.IsValid();)
						{
							const bool bProbe = SelectProbe();
							TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_PlanReadinessEdgeProbe, bProbe);
							const auto Dependency = Storage->PriorityFacts.FindChecked(Node);
							Node = VisitReadiness(Dependency, Consumer->Dependencies.Find(Dependency), bProbe, nullptr);
						}
					}
				}
				else
				{
					constexpr int32 MaximumBatch = FVoxelGenerationPlanCache::MaximumAvailabilityBatch;
					FVoxelGenerationPlanAvailabilityQuery Queries[MaximumBatch];
					const FVoxelGenerationPlanDependency* Dependencies[MaximumBatch];
					FSubscription* Subscriptions[MaximumBatch];
					int32 Count = 0;
					const auto Flush = [&]()
					{
						if (Count == 0) return;
						Cache->HasPlans(MakeArrayView(Queries, Count));
						for (int32 Index = 0; Index < Count; ++Index)
						{
							const bool bProbe = SelectProbe();
							TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_PlanReadinessEdgeProbe, bProbe);
							VisitReadiness(*Dependencies[Index], bSameDependencies ? Subscriptions[Index] :
								Consumer->Dependencies.Find(*Dependencies[Index]), bProbe, &Queries[Index].bReady);
						}
						Count = 0;
					};
					const auto Append = [&](const FVoxelGenerationPlanDependency& Dependency, FSubscription* Subscription)
					{
						Dependencies[Count] = &Dependency;
						Subscriptions[Count] = Subscription;
						Queries[Count].Kind = Dependency.Kind;
						Queries[Count].Coordinate = Dependency.Coordinate();
						if (++Count == MaximumBatch) Flush();
					};
					if (bSameDependencies)
					{
						for (auto& Edge : Consumer->Dependencies) Append(Edge.Key, &Edge.Value);
					}
					else
					{
						// 新订阅也从原 Desired 链收集同批键；查原缓存后再创建订阅，不逐边取锁。
						for (FGuid Node = Desired.Head; Node.IsValid();)
						{
							const auto& Dependency = Storage->PriorityFacts.FindChecked(Node);
							Node = Storage->States.FindChecked(Dependency).NextDesired;
							Append(Dependency, nullptr);
						}
					}
					Flush();
				}
			}
			check(Consumer->Dependencies.Num() == Desired.Count);
			Consumer->DonationPriority = Priority;
			Consumer->DonationWorkClass = InWorkClass;
			Consumer->HydrologyRetirementRevision = HydrologyRevision;
			Consumer->bHydrologyReadinessTracked = bOnlyLeafHydrology && !Status.bFailed &&
				HydrologyRevision == Cache->GetHydrologyRetirementRevision();
#if !UE_BUILD_SHIPPING
			static uint64 ReadinessCalls = 0;
			static uint64 ExistingEdges = 0;
			static uint64 ChangedEdges = 0;
			if (bSameDependencies) ExistingEdges += uint64(Desired.Count);
			else ChangedEdges += uint64(Desired.Count);
			++ReadinessCalls;
			if (ReadinessCalls <= 4 || ReadinessCalls % 128 == 0)
			{
				UE_LOG(LogTemp, Display, TEXT("Voxel readiness traversal: calls=%llu desired=%d same=%d existingEdges=%llu changedEdges=%llu avoidedLookups=%llu"),
					ReadinessCalls, Desired.Count, bSameDependencies, ExistingEdges, ChangedEdges, ExistingEdges * 3);
			}
#endif
		}
		AdvancePriorityDonations();
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnsureQueue);
			for (FGuid Node = Desired.Head; Node.IsValid();)
			{
				const auto Dependency = Storage->PriorityFacts.FindChecked(Node);
				auto& State = Storage->States.FindChecked(Dependency);
				const FGuid Next = State.NextDesired;
				if (State.State == EVoxelPlanDependencyState::Missing && !State.bInFlight) LinkPendingAdmission(State);
				if (Storage != Desired.CapturedStorage || !Storage || Storage->Owner != this || Storage->Consumers.FindByHash(ConsumerHash, InConsumer) == nullptr)
				{
					Status.bReady = false;
					Status.bNeedsAdvance = true;
					return Status;
				}
				const auto* Current = Storage->States.Find(Dependency);
				if (!Current || (Current->State != EVoxelPlanDependencyState::Ready &&
					!Current->bInFlight && !Current->bAdmissionLinked && !Current->WaitingPrerequisite.IsValid())) Status.bNeedsAdvance = true;
				if (Current && Current->State == EVoxelPlanDependencyState::Failed)
				{
					Status.bReady = false;
					Status.bFailed = true;
					Status.Error = Current->Error;
				}
				Node = Next;
			}
		}
		RefreshQueuedPriorities();
	}
	if (Storage != CapturedStorage || !Storage || Storage->Owner != this || Storage->Consumers.FindByHash(ConsumerHash, InConsumer) == nullptr)
	{
		Status.bReady = false;
		Status.bNeedsAdvance = true;
	}
	if (Storage == CapturedStorage && Storage && Storage->Owner == this)
	{
		if (auto* Consumer = Storage->Consumers.Find(InConsumer); Consumer &&
			(Status.bFailed || Status.bNeedsAdvance || !Status.Error.IsEmpty()))
			Consumer->bHydrologyReadinessTracked = false;
	}
#if !UE_BUILD_SHIPPING
	if (bValidateReadyShortcut)
	{
		if (!Status.bReady || Status.bFailed || Status.bNeedsAdvance || !Status.Error.IsEmpty())
		{
			bDisableShortcut = true;
			UE_LOG(LogTemp, Error, TEXT("Voxel retained plan ready shortcut mismatch: ready=%d failed=%d needsAdvance=%d error=%s"),
				Status.bReady, Status.bFailed, Status.bNeedsAdvance, *Status.Error);
		}
		else
		{
			++ShortcutValidations;
			if ((ShortcutValidations & (ShortcutValidations - 1)) == 0)
				UE_LOG(LogTemp, Display, TEXT("Voxel retained plan ready shortcut reference checks: %llu"), ShortcutValidations);
		}
	}
#endif
	return Status;
}

FVoxelRetainedBoundsReadiness FVoxelGenerationPlanCoordinator::GetRetainedBoundsReadiness(
	const FVoxelGenerationConsumerKey& InConsumer, const FVoxelGenerationPlanDependencyCapture& InCapture,
	const FVoxelGenerationCacheRetentionLease* InRetention, const EVoxelWorkClass InWorkClass,
	const FVoxelTerrainServicePriority& InPriority) const
{
	check(IsInGameThread());
	FVoxelRetainedBoundsReadiness Proof;
	if (!InConsumer.IsValid() || InConsumer.WorldEpoch != WorldEpoch || !HasValidSourcePriority(InPriority) ||
		(InConsumer.Kind != EVoxelGenerationConsumerKind::FineShard && InConsumer.Kind != EVoxelGenerationConsumerKind::F0Section) ||
		!InCapture.Lease || InCapture.Values.IsEmpty() || !InRetention || !InRetention->IsOwnedBy(Cache.Get()) ||
		!InCapture.Lease->IsOwnedBy(Resources.Get()) || !InRetention->GetResourceLease()->IsOwnedBy(Resources.Get())) return Proof;
	// Emerge holds this immutable GatherForBounds capture and retention until this exact consumer is released.
	Proof.WorldEpoch = WorldEpoch;
	Proof.CoordinatorIncarnation = ControlConsumer.OwnerIncarnation;
	Proof.CacheGeneration = Cache->GetHydrologyGeneration();
	Proof.AvailabilityRevision = Cache->GetPlanAvailabilityRevision();
	Proof.TopologyRevision = TopologyRevision;
	Proof.CaptureSerial = InCapture.Lease->Serial();
	Proof.RetentionSerial = InRetention->GetResourceLease()->Serial();
	if (!Proof.AvailabilityRevision || !Storage || Storage->Owner != this) return Proof;
	if (const auto* Subscriber = Storage->Consumers.Find(InConsumer))
	{
		if (Subscriber->bRetiring || Subscriber->bWakeQueued || Subscriber->WakeHead.IsValid() ||
			Subscriber->DonationWorkClass != InWorkClass || !Subscriber->DonationPriority.IsSet() ||
			Subscriber->DonationPriority.GetValue() != InPriority) return Proof;
		Proof.SubscriptionNode = Subscriber->PriorityNode;
		Proof.SubscriptionRevision = Subscriber->SubscriptionRevision;
	}
	Proof.bEligible = true;
	return Proof;
}

bool FVoxelGenerationPlanCoordinator::HasVerifiedBounds(const FVoxelGenerationBoundsPlanRanges& InRanges,
	const FVoxelRetainedBoundsReadiness& Previous, const FVoxelRetainedBoundsReadiness& Current) const
{
	if (!Storage || !Current.bEligible ||
		(Current.SubscriptionNode.IsValid() && !Current.HasSameBinding(Previous))) return false;
	const auto& Entry = Storage->VerifiedBounds[GetTypeHash(InRanges) % UE_ARRAY_COUNT(Storage->VerifiedBounds)];
	if (!Entry.Proof.bEligible || !Current.HasSamePlanVersions(Entry.Proof) || Entry.Ranges != InRanges) return false;
	// Existing donations include observed upstream edges. Their old binding remains authoritative only within
	// its topology revision and a full subscribed validation of the same closure.
	return !Current.SubscriptionNode.IsValid() || (Previous.TopologyRevision == Current.TopologyRevision &&
		Entry.Proof.SubscriptionNode.IsValid());
}

void FVoxelGenerationPlanCoordinator::RememberVerifiedBounds(const FVoxelGenerationBoundsPlanRanges& InRanges,
	const FVoxelRetainedBoundsReadiness& Proof)
{
	check(Storage && Proof.bEligible);
	auto& Entry = Storage->VerifiedBounds[GetTypeHash(InRanges) % UE_ARRAY_COUNT(Storage->VerifiedBounds)];
	if (Entry.Proof.bEligible && Entry.Proof.SubscriptionNode.IsValid() && Proof.HasSamePlanVersions(Entry.Proof) &&
		Entry.Ranges == InRanges) return;
	Entry = {InRanges, Proof};
}

bool FVoxelGenerationPlanCoordinator::TryGetEnvironmentGeometryReadiness(
	const FVoxelGenerationConsumerKey& InConsumer, const EVoxelWorkClass InWorkClass,
	const FVoxelTerrainServicePriority& InPriority, FVoxelGenerationDependencyStatus& OutStatus) const
{
	check(IsInGameThread());
	const auto* Consumer = Storage && Storage->Owner == this && InConsumer.WorldEpoch == WorldEpoch ?
		Storage->Consumers.Find(InConsumer) : nullptr;
	if (!ConsumerWakeCallback || !Consumer || Consumer->bRetiring || !Consumer->bHydrologyReadinessTracked ||
		Consumer->DonationWorkClass != InWorkClass || !Consumer->DonationPriority.IsSet() ||
		Consumer->DonationPriority.GetValue() != InPriority ||
		Consumer->HydrologyRetirementRevision != Cache->GetHydrologyRetirementRevision()) return false;
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_EnvironmentGeometryIncrementalReadiness);
	OutStatus = {};
	OutStatus.bReady = Consumer->MissingHydrology == 0;
	return true;
}

void FVoxelGenerationPlanCoordinator::Reset()
{
	check(IsInGameThread());
	check(EnvironmentOwnerIncarnation != MAX_uint64 && ControlConsumer.OwnerIncarnation != MAX_uint64);
	const uint64 PreviousIncarnation = EnvironmentOwnerIncarnation++;
	if (Storage)
	{
		// 先解除本地未入队捕获，再撤销 Scheduler 中的旧代。
		Storage->Owner = nullptr;
		for (auto& Pair : Storage->States)
		{
			ClearPendingRequest(Pair.Value);
			if (!CancelCoverageMember(Pair.Value) && OwnsHydrologyBuild(Pair.Key.Kind) && Pair.Value.AttemptId)
			{
				Cache->CancelScheduledHydrologyBuild(Pair.Key.Kind, Pair.Key.HydrologyKey, WorldEpoch, EnvironmentOwnerId,
					PreviousIncarnation, Pair.Value.AttemptId);
			}

		}
	}
	// 在任何 Scheduler 通知之前撤掉旧存储，重入的新代不能被本次 Reset 再删除。
	auto RetiringStorage = MoveTemp(Storage);
	++ControlConsumer.OwnerIncarnation;
	PriorityGraph.Reset();
	Scheduler.CancelMatching([Epoch = WorldEpoch, Owner = EnvironmentOwnerId, PreviousIncarnation](EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp)
	{
		return Kind == EVoxelTaskKind::BuildGenerationPlan && Stamp.WorldEpoch == Epoch &&
			Stamp.OwnerId == Owner && Stamp.OwnerIncarnation == PreviousIncarnation;
	});
}

void FVoxelGenerationPlanCoordinator::RetireEnvironmentConsumer(const FVoxelGenerationConsumerKey& InConsumer)
{
	check(IsInGameThread());
	if (!Storage) return;
	if (auto* Consumer = Storage->Consumers.Find(InConsumer); Consumer && !Consumer->bRetiring)
	{
		UnlinkConsumerWake(*Consumer);
		Consumer->WakeHead.Invalidate();
		Consumer->WakeTail.Invalidate();
		Consumer->PreviousRetiring = Storage->RetiringTail;
		if (Storage->RetiringTail.IsValid()) Storage->Consumers.FindChecked(Storage->RetiringTail).NextRetiring = InConsumer;
		else Storage->RetiringHead = InConsumer;
		Storage->RetiringTail = InConsumer;
		Consumer->bRetiring = true;
	}
	if (InConsumer.Kind == EVoxelGenerationConsumerKind::Environment)
	{
		auto Space = InConsumer;
		Space.RequestSerial = 1;
		if (const auto* Current = Storage->EnvironmentAttempts.Find(Space); Current && *Current == InConsumer)
			Storage->EnvironmentAttempts.Remove(Space);
	}
}

void FVoxelGenerationPlanCoordinator::UnlinkRetiringConsumer(FConsumerState& InState)
{
	if (!InState.bRetiring) return;
	if (InState.PreviousRetiring.IsValid()) Storage->Consumers.FindChecked(InState.PreviousRetiring).NextRetiring = InState.NextRetiring;
	else Storage->RetiringHead = InState.NextRetiring;
	if (InState.NextRetiring.IsValid()) Storage->Consumers.FindChecked(InState.NextRetiring).PreviousRetiring = InState.PreviousRetiring;
	else Storage->RetiringTail = InState.PreviousRetiring;
	InState.PreviousRetiring = {};
	InState.NextRetiring = {};
	InState.bRetiring = false;
}

int32 FVoxelGenerationPlanCoordinator::AdvanceRetiringConsumers(const double InDeadline, const int32 InMaximumEdges)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnvironmentRetirement);
	const auto CapturedStorage = Storage;
	int32 Processed = 0;
	while (Storage && Storage == CapturedStorage && Storage->Owner == this && Storage->RetiringHead.IsValid() &&
		Processed < InMaximumEdges && FPlatformTime::Seconds() < InDeadline)
	{
		const auto Key = Storage->RetiringHead;
		auto& Consumer = Storage->Consumers.FindChecked(Key);
		++Processed;
		if (Consumer.RetirementCursor >= Consumer.Dependencies.GetMaxIndex())
		{
			const FGuid Node = Consumer.PriorityNode;
			UnlinkRetiringConsumer(Consumer);
			Storage->Consumers.Remove(Key);
			PriorityGraph.Remove(Node);
			continue;
		}
		const auto Index = FSetElementId::FromInteger(Consumer.RetirementCursor++);
		if (!Consumer.Dependencies.IsValidId(Index)) continue;
		const auto Dependency = Consumer.Dependencies.Get(Index).Key;
		const uint64 Id = Consumer.Dependencies.Get(Index).Value.Id;
		if (const auto* State = Storage->States.Find(Dependency))
		{
			// 只释放此环境订阅的边。共享前置由事实图保留，直到最后一个父事实释放。
			PriorityGraph.RemoveDependency(Consumer.PriorityNode, State->PriorityNode);
		}
		Consumer.Dependencies.Remove(Dependency);
		RemoveSubscription(Dependency, Key, Id);
	}
	return Processed;
}

void FVoxelGenerationPlanCoordinator::ReleaseConsumer(const FVoxelGenerationConsumerKey& InConsumer)
{
	check(IsInGameThread());
	if (!Storage) return;
	if (const auto* Consumer = Storage->Consumers.Find(InConsumer); Consumer && Consumer->bRetiring) return;
	const auto CapturedStorage = Storage;
	if (auto* Consumer = Storage->Consumers.Find(InConsumer))
	{
		const FGuid Node = Consumer->PriorityNode;
		if (!Consumer->bRetiring)
			for (auto& Edge : Consumer->Dependencies)
				UnlinkSubscriptionWake(*Consumer, Edge.Value);
		UnlinkConsumerWake(*Consumer);
		UnlinkRetiringConsumer(*Consumer);
		// 先脱离可重入查找表，再逐个撤销；旧依赖正文与授额在局部一起持有。
		FConsumerState Releasing = MoveTemp(*Consumer);
		Storage->Consumers.Remove(InConsumer);
		PriorityGraph.Remove(Node);
		for (const auto& Edge : Releasing.Dependencies)
		{
			RemoveSubscription(Edge.Key, InConsumer, Edge.Value.Id);
			if (Storage != CapturedStorage || !Storage || Storage->Owner != this)
			{
				return;
			}
		}
	}
	if (InConsumer.Kind == EVoxelGenerationConsumerKind::Environment)
	{
		auto Space = InConsumer;
		Space.RequestSerial = 1;
		if (const auto* Current = Storage->EnvironmentAttempts.Find(Space); Current && *Current == InConsumer)
			Storage->EnvironmentAttempts.Remove(Space);
	}
	AdvancePriorityDonations();
	RefreshQueuedPriorities();
}

void FVoxelGenerationPlanCoordinator::RemoveSubscription(const FVoxelGenerationPlanDependency& InDependency,
	const FVoxelGenerationConsumerKey& InConsumer, const uint64 InSubscriptionId)
{
	FState* State = Storage->States.Find(InDependency);
	const FDonation* Donation = State ? State->Donations.Find(InConsumer) : nullptr;
	if (!Donation || Donation->SubscriptionId != InSubscriptionId)
	{
		return;
	}
	const bool bRemovedWinner = Donation->SubscriptionId == State->BestDonationId;
	State->Donations.Remove(InConsumer);
	if (bRemovedWinner) ResolveDonations(*State);
	else
	{
		const auto* Own = PriorityGraph.FindOwn(State->PriorityNode);
		check(Own);
		ApplyDonationPriority(*State, *Own, State->WorkClass, State->BestDonationId);
	}
	RecordDonationMutation(*State);
	if (!State->Donations.IsEmpty() || PriorityGraph.HasConsumers(State->PriorityNode))
	{
		return;
	}
	if (State->bInFlight)
	{
		const uint64 Attempt = State->AttemptId;
		const FVoxelTaskStamp Stamp = MakeTaskStamp(InDependency, Attempt);
		const uint64 Count = ++Storage->SubscriptionCancellations;
		if (Count <= 8 || Count % 1024 == 0)
		{
			UE_LOG(LogTemp, Display, TEXT("Voxel plan subscription cancellation: count=%llu kind=%d key=%s attempt=%llu consumerKind=%d cached=%d prerequisites=%d"),
				Count, int32(InDependency.Kind), *InDependency.Coordinate().ToString(), Attempt, int32(InConsumer.Kind),
				IsCached(InDependency), State->Prerequisites.Num());
		}
		FVoxelTaskStamp EmptyBatch;
		if (CancelCoverageMember(*State, &EmptyBatch))
		{
			if (EmptyBatch.Token) Scheduler.CancelTask(EVoxelTaskKind::BuildGenerationPlan, EmptyBatch);
			return;
		}
		if (OwnsHydrologyBuild(InDependency.Kind))
		{
			Cache->CancelScheduledHydrologyBuild(InDependency.Kind, InDependency.HydrologyKey, WorldEpoch, EnvironmentOwnerId,
				EnvironmentOwnerIncarnation, Attempt);
		}

		Scheduler.CancelTask(EVoxelTaskKind::BuildGenerationPlan, Stamp);
	}
	else
	{
		ForgetFact(InDependency);
	}
}

uint64 FVoxelGenerationPlanCoordinator::GetWaitingConsumers(const EVoxelGenerationPlanKind InKind) const
{
	if (!Storage) return 0;
	uint64 Count = 0;
	for (const auto& Consumer : Storage->Consumers)
	{
		if (Consumer.Value.bRetiring) continue;
		for (const auto& Edge : Consumer.Value.Dependencies)
		{
			const auto* State = Storage->States.Find(Edge.Key);
			if (Edge.Key.Kind == InKind && State && State->State != EVoxelPlanDependencyState::Ready &&
				State->State != EVoxelPlanDependencyState::Failed)
			{
				++Count;
				break;
			}
		}
	}
	return Count;
}

void FVoxelGenerationPlanCoordinator::SetConsumerWakeCallback(TFunction<void(const FVoxelGenerationConsumerKey&)> InCallback)
{
	ConsumerWakeCallback = MoveTemp(InCallback);
}

void FVoxelGenerationPlanCoordinator::LinkConsumerWake(const FVoxelGenerationConsumerKey& InConsumer, FConsumerState& InState)
{
	if (InState.bWakeQueued) return;
	InState.bWakeQueued = true;
	InState.PreviousWake = Storage->WakeTail;
	InState.NextWake = {};
	if (Storage->WakeTail.IsValid()) Storage->Consumers.FindChecked(Storage->WakeTail).NextWake = InConsumer;
	else Storage->WakeHead = InConsumer;
	Storage->WakeTail = InConsumer;
}

void FVoxelGenerationPlanCoordinator::UnlinkConsumerWake(FConsumerState& InState)
{
	if (!InState.bWakeQueued) return;
	if (InState.PreviousWake.IsValid()) Storage->Consumers.FindChecked(InState.PreviousWake).NextWake = InState.NextWake;
	else Storage->WakeHead = InState.NextWake;
	if (InState.NextWake.IsValid()) Storage->Consumers.FindChecked(InState.NextWake).PreviousWake = InState.PreviousWake;
	else Storage->WakeTail = InState.PreviousWake;
	InState.PreviousWake = {};
	InState.NextWake = {};
	InState.bWakeQueued = false;
}

void FVoxelGenerationPlanCoordinator::UnlinkSubscriptionWake(FConsumerState& InConsumer, FSubscription& InSubscription)
{
	if (!InSubscription.bWakePending) return;
	if (InSubscription.PreviousWake.IsValid())
		InConsumer.Dependencies.FindChecked(Storage->PriorityFacts.FindChecked(InSubscription.PreviousWake)).NextWake = InSubscription.NextWake;
	else InConsumer.WakeHead = InSubscription.NextWake;
	if (InSubscription.NextWake.IsValid())
		InConsumer.Dependencies.FindChecked(Storage->PriorityFacts.FindChecked(InSubscription.NextWake)).PreviousWake = InSubscription.PreviousWake;
	else InConsumer.WakeTail = InSubscription.PreviousWake;
	InSubscription.PreviousWake.Invalidate();
	InSubscription.NextWake.Invalidate();
	InSubscription.bWakePending = false;
	if (!InConsumer.WakeHead.IsValid()) UnlinkConsumerWake(InConsumer);
}

void FVoxelGenerationPlanCoordinator::WakeConsumers(const FVoxelGenerationPlanDependency& InDependency)
{
	const auto* State = Storage ? Storage->States.Find(InDependency) : nullptr;
	if (!State) return;
	if (State->State == EVoxelPlanDependencyState::Ready || State->State == EVoxelPlanDependencyState::Failed)
		WakePrerequisiteWaiters(State->PriorityNode);
	if (!ConsumerWakeCallback) return;
	for (const auto& Donation : State->Donations)
	{
		auto* Consumer = Storage->Consumers.Find(Donation.Key);
		auto* Edge = Consumer && !Consumer->bRetiring ? Consumer->Dependencies.Find(InDependency) : nullptr;
		if (!Edge || Edge->Id != Donation.Value.SubscriptionId || Donation.Key.WorldEpoch != WorldEpoch) continue;
		if (Consumer->bHydrologyReadinessTracked)
		{
			if (InDependency.Kind != EVoxelGenerationPlanKind::Hydrology ||
				State->State != EVoxelPlanDependencyState::Ready || !State->Prerequisites.IsEmpty())
				Consumer->bHydrologyReadinessTracked = false;
			else if (!Edge->bHydrologyReady)
			{
				check(Consumer->MissingHydrology > 0);
				--Consumer->MissingHydrology;
				Edge->bHydrologyReady = true;
			}
		}
		if (Edge->bWakePending) continue;
		Edge->bWakePending = true;
		Edge->PreviousWake = Consumer->WakeTail;
		Edge->NextWake.Invalidate();
		if (Consumer->WakeTail.IsValid())
			Consumer->Dependencies.FindChecked(Storage->PriorityFacts.FindChecked(Consumer->WakeTail)).NextWake = State->PriorityNode;
		else Consumer->WakeHead = State->PriorityNode;
		Consumer->WakeTail = State->PriorityNode;
		LinkConsumerWake(Donation.Key, *Consumer);
	}
}

int32 FVoxelGenerationPlanCoordinator::AdvanceConsumerWakes(const double InDeadline, const int32 InMaximumEdges)
{
	check(IsInGameThread());
	const int32 Maximum = FMath::Max(0, InMaximumEdges);
	const double Started = FPlatformTime::Seconds();
	if (Storage && Started < InDeadline) LogStorageDiagnostics(Started);
	const double RetirementDeadline = FMath::Min(InDeadline, Started + FMath::Max(0.0, InDeadline - Started) * 0.5);
	const int32 RetirementSteps = AdvanceRetiringConsumers(RetirementDeadline, Maximum / 2);
	const int32 Remaining = Maximum - RetirementSteps;
	if (Storage && PriorityGraph.IsPending() && FPlatformTime::Seconds() < InDeadline) AdvancePriorityDonations();
	if (Storage && FPlatformTime::Seconds() < InDeadline) RefreshQueuedPriorities();
	const int32 AdmissionBudget = Storage && Storage->WakeHead.IsValid() ? Remaining / 2 : Remaining;
	const int32 AdmissionSteps = AdvancePendingAdmissions(InDeadline, AdmissionBudget);
	int32 Processed = 0;
	while (Storage && Storage->WakeHead.IsValid() && Processed < Remaining - AdmissionSteps && FPlatformTime::Seconds() <= InDeadline)
	{
		const auto ConsumerKey = Storage->WakeHead;
		auto& Consumer = Storage->Consumers.FindChecked(ConsumerKey);
		const auto Dependency = Storage->PriorityFacts.FindChecked(Consumer.WakeHead);
		auto& Edge = Consumer.Dependencies.FindChecked(Dependency);
		const uint64 Id = Edge.Id;
		UnlinkSubscriptionWake(Consumer, Edge);
		if (Consumer.bWakeQueued)
		{
			UnlinkConsumerWake(Consumer);
			LinkConsumerWake(ConsumerKey, Consumer);
		}
		++Processed;
		const auto* State = Storage->States.Find(Dependency);
		const auto* Donation = State ? State->Donations.Find(ConsumerKey) : nullptr;
		if (Donation && Donation->SubscriptionId == Id && ConsumerKey.WorldEpoch == WorldEpoch && ConsumerWakeCallback)
			ConsumerWakeCallback(ConsumerKey);
	}
	return Processed + RetirementSteps;
}

FVoxelGenerationConsumerKey FVoxelGenerationPlanCoordinator::EnvironmentConsumer(
	const FVoxelGenerationBounds& InBounds, const bool bInColumn)
{
	FString Error;
	if (!PrepareStorage(Error)) return {};
	const FVoxelGenerationConsumerKey Space{EVoxelGenerationConsumerKind::Environment, WorldEpoch, EnvironmentOwnerId, EnvironmentOwnerIncarnation,
		bInColumn ? EVoxelGenerationSpatialKind::Column : EVoxelGenerationSpatialKind::Bounds,
		InBounds.Min, InBounds.Max, 1};
	if (const auto* Existing = Storage->EnvironmentAttempts.Find(Space)) return *Existing;
	if (!PrepareMap<FVoxelGenerationConsumerKey, FVoxelGenerationConsumerKey>(Storage->EnvironmentAttempts,
		Storage->EnvironmentAttempts.Num() + 1, Storage->EnvironmentCapacity, Storage->EnvironmentLease, Error)) return {};
	checkf(NextEnvironmentAttempt != MAX_uint64, TEXT("环境请求代耗尽"));
	auto Consumer = Space;
	Consumer.RequestSerial = ++NextEnvironmentAttempt;
	Storage->EnvironmentAttempts.Add(Space, Consumer);
	return Consumer;
}

FVoxelGenerationPlanCoordinator::FClosureRegistration::FClosureRegistration(FVoxelGenerationPlanCoordinator& InOwner)
	: Owner(InOwner)
	, CapturedStorage(InOwner.Storage)
{
}

FVoxelGenerationPlanCoordinator::FClosureRegistration::~FClosureRegistration()
{
	if (Owner.Storage != CapturedStorage)
	{
		return;
	}
	while (Head.IsValid() && Owner.Storage == CapturedStorage)
	{
		const auto Dependency = Owner.Storage->PriorityFacts.FindChecked(Head);
		auto& State = Owner.Storage->States.FindChecked(Dependency);
		Head = State.NextRegistration;
		State.NextRegistration.Invalidate();
		State.bRegistrationPending = false;
		if (!bCommitted)
		{
			check(State.Donations.IsEmpty() && !State.bInFlight);
			Owner.ForgetFact(Dependency, false);
		}
	}
}

void FVoxelGenerationPlanCoordinator::FClosureRegistration::Add(FState& InState)
{
	InState.NextRegistration = Head;
	InState.bRegistrationPending = true;
	Head = InState.PriorityNode;
}

void FVoxelGenerationPlanCoordinator::FClosureRegistration::Commit()
{
	bCommitted = true;
	while (Head.IsValid())
	{
		auto& State = CapturedStorage->States.FindChecked(CapturedStorage->PriorityFacts.FindChecked(Head));
		Head = State.NextRegistration;
		State.NextRegistration.Invalidate();
		State.bRegistrationPending = false;
	}
}

FVoxelGenerationPlanCoordinator::FClosureDemand::FClosureDemand(FVoxelGenerationPlanCoordinator& InOwner)
	: Owner(InOwner)
	, CapturedStorage(InOwner.Storage)
{
}

FVoxelGenerationPlanCoordinator::FClosureDemand::~FClosureDemand()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanEnsureDemandRelease);
	if (Owner.Storage != CapturedStorage)
	{
		return;
	}
	while (Head.IsValid() && Owner.Storage == CapturedStorage)
	{
		const auto Dependency = CapturedStorage->PriorityFacts.FindChecked(Head);
		auto& State = CapturedStorage->States.FindChecked(Dependency);
		Head = State.NextDesired;
		State.NextDesired.Invalidate();
		State.bDesired = false;
		if (State.Donations.IsEmpty() && !State.bInFlight && !Owner.PriorityGraph.HasConsumers(State.PriorityNode))
		{
			Owner.ForgetFact(Dependency);
		}
	}
}

void FVoxelGenerationPlanCoordinator::FClosureDemand::Add(const FVoxelGenerationPlanDependency& InDependency)
{
	auto& State = Owner.Storage->States.FindChecked(InDependency);
	if (State.bDesired) return;
	State.bDesired = true;
	State.NextDesired = Head;
	Head = State.PriorityNode;
	++Count;
	for (const auto& Prerequisite : State.Prerequisites) Add(Prerequisite);
}

bool FVoxelGenerationPlanCoordinator::FClosureDemand::Contains(const FVoxelGenerationPlanDependency& InDependency) const
{
	const auto* State = Owner.Storage->States.Find(InDependency);
	return State && State->bDesired;
}

bool FVoxelGenerationPlanCoordinator::SetFactDependencies(const FVoxelGenerationPlanDependency& InDependency, FString& OutError)
{
	const auto& State = Storage->States.FindChecked(InDependency);
	// 同一事实的前置只追加；删除子事实会同步移除图边，数量相同即直接边仍完整。
	if (PriorityGraph.GetDependencyCount(State.PriorityNode) == State.Prerequisites.Num())
	{
		OutError.Reset();
		return true;
	}
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	const uint64 Bytes = VoxelBoundedAllocation::SetBytes<FGuid>(State.Prerequisites.Num());
	if (Bytes && !Resources->Acquire(ControlConsumer, EVoxelTerrainResourcePool::Working, Bytes, Lease))
	{
		OutError = TEXT("CapacityBlocked: generation dependency edges");
		return false;
	}
	TSet<FGuid> Edges;
	Edges.Reserve(State.Prerequisites.Num());
	for (const auto& Prerequisite : State.Prerequisites)
	{
		const auto* Child = Storage->States.Find(Prerequisite);
		if (!Child)
		{
			OutError = TEXT("CapacityBlocked: generation read closure registration incomplete");
			return false;
		}
		Edges.Add(Child->PriorityNode);
	}
	return PriorityGraph.SetDependencies(State.PriorityNode, Edges, OutError);
}

bool FVoxelGenerationPlanCoordinator::RegisterClosure(const FVoxelGenerationPlanDependency& InDependency,
	FClosureRegistration& InRegistration, FString& OutError)
{
	auto* Existing = Storage->States.Find(InDependency);
	if (Existing && Existing->PriorityNode.IsValid())
	{
		if (Existing->bRegistering)
		{
			OutError = TEXT("生成事实的采样依赖形成循环");
			return false;
		}
		// 同代已核对的整棵前置图可以直接复用。每个消费者仍单独建立订阅并检查事实就绪性。
		if (Existing->bDesired || Existing->RegisteredClosureRevision == TopologyRevision ||
			(Existing->Prerequisites.IsEmpty() && PriorityGraph.GetDependencyCount(Existing->PriorityNode) == 0)) return true;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanRegisterClosure);
	const uint64 StartRevision = TopologyRevision;
	const auto FinishRegistration = [&]()
	{
		if (!SetFactDependencies(InDependency, OutError)) return false;
		if (TopologyRevision == StartRevision)
			Storage->States.FindChecked(InDependency).RegisteredClosureRevision = StartRevision;
		return true;
	};
	if (Existing && Existing->PriorityNode.IsValid())
	{
		Existing->bRegistering = true;
		ON_SCOPE_EXIT
		{
			Storage->States.FindChecked(InDependency).bRegistering = false;
		};
		const int32 Count = Existing->Prerequisites.Num();
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const auto Prerequisite = Storage->States.FindChecked(InDependency).Prerequisites[Index];
			if (!RegisterClosure(Prerequisite, InRegistration, OutError)) return false;
		}
		return FinishRegistration();
	}
	FIntPoint Min;
	FIntPoint Max;
	int32 Count = 0;
	if (!GetPrerequisiteRange(InDependency, Min, Max, Count, OutError)) return false;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> PrerequisitesLease;
	if (Count && !Resources->Acquire(ControlConsumer, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::ArrayBytes<FVoxelGenerationPlanDependency>(Count), PrerequisitesLease))
	{
		OutError = TEXT("CapacityBlocked: generation prerequisite capture");
		return false;
	}
	TArray<FVoxelGenerationPlanDependency> Prerequisites;
	Prerequisites.Reserve(Count);
	if (Count)
	{
		for (int64 Y = Min.Y; Y <= Max.Y; ++Y)
			for (int64 X = Min.X; X <= Max.X; ++X)
				Prerequisites.Add(MakeDependency(GetPrerequisiteKind(InDependency), FIntVector(int32(X), int32(Y), 0)));
	}
	for (const auto& Prerequisite : Prerequisites)
		if (!RegisterClosure(Prerequisite, InRegistration, OutError)) return false;
	if (!PrepareMap<FVoxelGenerationPlanDependency, FState>(Storage->States, Storage->States.Num() + 1,
		Storage->StatesCapacity, Storage->StatesLease, OutError) ||
		!PrepareMap<FGuid, FVoxelGenerationPlanDependency>(Storage->PriorityFacts, Storage->PriorityFacts.Num() + 1,
			Storage->FactsCapacity, Storage->FactsLease, OutError)) return false;
	const FGuid Node = FGuid::NewGuid();
	if (!PriorityGraph.Register(Node, {}, OutError)) return false;
	auto& State = Storage->States.Add(InDependency);
	State.PriorityNode = Node;
	State.Prerequisites = MoveTemp(Prerequisites);
	State.PrerequisitesLease = MoveTemp(PrerequisitesLease);
	State.PrerequisitesCapacity = Count;
	Storage->PriorityFacts.Add(Node, InDependency);
	InRegistration.Add(State);
	if (!State.Prerequisites.IsEmpty())
	{
		const FIntPoint Center = PrerequisiteRetentionCenter(InDependency, Config->Recipe->Settings);
		// 已知闭包从登记到消费者释放都归事实槽持有，不能等待全部就绪才保护先完成的部分。
		if (!RetainDependencies(State.Prerequisites, Center, ControlConsumer, State.PrerequisiteRetention, OutError))
		{
			return false;
		}
	}
	return FinishRegistration();
}

const FVoxelGenerationPlanDependency* FVoxelGenerationPlanCoordinator::FindMissingPrerequisite(const FState& InState) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanPrerequisiteScan);
	if (InState.Prerequisites.Num() <= FVoxelGenerationPlanCache::ShardCount)
	{
		for (const auto& Dependency : InState.Prerequisites) if (!IsCached(Dependency)) return &Dependency;
		return nullptr;
	}
	constexpr int32 MaximumBatch = FVoxelGenerationPlanCache::MaximumAvailabilityBatch;
	FVoxelGenerationPlanAvailabilityQuery Queries[MaximumBatch];
	for (int32 First = 0; First < InState.Prerequisites.Num();)
	{
		const int32 Count = FMath::Min(MaximumBatch, InState.Prerequisites.Num() - First);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const auto& Dependency = InState.Prerequisites[First + Index];
			Queries[Index].Kind = Dependency.Kind;
			Queries[Index].Coordinate = Dependency.Coordinate();
		}
		Cache->HasPlans(MakeArrayView(Queries, Count));
		for (int32 Index = 0; Index < Count; ++Index) if (!Queries[Index].bReady) return &InState.Prerequisites[First + Index];
		First += Count;
	}
	return nullptr;
}

void FVoxelGenerationPlanCoordinator::AdvancePriorityDonations()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanAdvanceDonations);
	PriorityGraph.Advance(128, [this](const FGuid& Node, const FVoxelTerrainServicePriority& Priority)
	{
		const auto* Fact = Storage->PriorityFacts.Find(Node);
		auto* State = Fact ? Storage->States.Find(*Fact) : nullptr;
		if (!State) return;
		if (State->bInFlight && State->ServicePriority != Priority)
		{
			Storage->bQueuedPrioritiesDirty = true;
			Cache->RecordPlanDonation(Fact->Kind);
		}
		State->ServicePriority = Priority;
		State->SourcePriority = Priority.SourcePriority;
		State->DistanceScore = Priority.DistanceCells;
		State->ForwardScore = Priority.ForwardScore;
	});
}

void FVoxelGenerationPlanCoordinator::ForgetFact(const FVoxelGenerationPlanDependency& InDependency, const bool bReleasePrerequisites)
{
	if (auto* State = Storage->States.Find(InDependency))
	{
		// 同步 Enqueue 通知可释放消费者；原 Ensure 闭包结束后再移除其正在遍历的槽。
		if (State->bDesired || State->bRegistrationPending)
		{
			return;
		}
		if (State->bHasObservedPrerequisites || PriorityGraph.HasConsumers(State->PriorityNode))
		{
			check(TopologyRevision != MAX_uint64);
			++TopologyRevision;
		}
		const auto Node = State->PriorityNode;
		const uint64 Attempt = State->AttemptId;
		const FVoxelTaskStamp Stamp = MakeTaskStamp(InDependency, Attempt);
		if (State->bInFlight)
		{
			const uint64 Count = ++Storage->ForgottenInFlight;
			if (Count <= 8 || Count % 1024 == 0)
			{
				UE_LOG(LogTemp, Display, TEXT("Voxel plan forgotten in-flight: count=%llu kind=%d key=%s attempt=%llu cached=%d subscriptions=%d parents=%d"),
					Count, int32(InDependency.Kind), *InDependency.Coordinate().ToString(), Attempt, IsCached(InDependency),
					State->Donations.Num(), PriorityGraph.HasConsumers(Node));
			}
		}
		FVoxelTaskStamp EmptyBatch;
		const bool bBatchMember = CancelCoverageMember(*State, &EmptyBatch);
		if (!bBatchMember && OwnsHydrologyBuild(InDependency.Kind) && Attempt)
		{
			Cache->CancelScheduledHydrologyBuild(InDependency.Kind, InDependency.HydrologyKey, WorldEpoch, EnvironmentOwnerId,
				EnvironmentOwnerIncarnation, Attempt);
		}

		const auto CapturedStorage = Storage;
		ClearPendingRequest(*State);
		auto PrerequisitesLease = MoveTemp(State->PrerequisitesLease);
		auto Prerequisites = MoveTemp(State->Prerequisites);
		WakePrerequisiteWaiters(Node);
		PriorityGraph.Remove(Node);
		Storage->PriorityFacts.Remove(Node);
		Storage->States.Remove(InDependency);
		if (EmptyBatch.Token)
		{
			Scheduler.CancelTask(EVoxelTaskKind::BuildGenerationPlan, EmptyBatch);
		}
		else if (Attempt && !bBatchMember)
		{
			Scheduler.CancelTask(EVoxelTaskKind::BuildGenerationPlan, Stamp);
		}
		if (Storage != CapturedStorage || !Storage || Storage->Owner != this)
		{
			return;
		}
		if (bReleasePrerequisites)
		{
			for (const auto& Prerequisite : Prerequisites)
			{
				if (Storage != CapturedStorage || !Storage || Storage->Owner != this)
				{
					break;
				}
				const auto* Child = Storage->States.Find(Prerequisite);
				if (Child && Child->Donations.IsEmpty() && !Child->bInFlight && !PriorityGraph.HasConsumers(Child->PriorityNode))
					ForgetFact(Prerequisite);
			}
		}
	}
}

void FVoxelGenerationPlanCoordinator::ReleaseEnvironment(const FIntPoint& InCell)
{
	if (!Storage) return;
	const auto CapturedStorage = Storage;
	const FIntVector Cell(InCell.X, InCell.Y, 0);
	const FVoxelGenerationConsumerKey Space{EVoxelGenerationConsumerKind::Environment, WorldEpoch, EnvironmentOwnerId, EnvironmentOwnerIncarnation,
		EVoxelGenerationSpatialKind::Column, Cell, Cell, 1};
	if (const auto* Current = Storage->EnvironmentAttempts.Find(Space))
	{
		const auto Consumer = *Current;
		ReleaseConsumer(Consumer);
		if (Storage == CapturedStorage && Storage && Storage->Owner == this)
		{
			Storage->EnvironmentAttempts.Remove(Space);
		}
	}
}
