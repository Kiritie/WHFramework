#include "Voxel/Generation/VoxelGenerationPipeline.h"

#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Generation/Ecology/VoxelEcology.h"
#include "Voxel/Generation/Terrain/VoxelTerrainNoiseBatch.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationQuery.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Task/VoxelTerrainParallel.h"

namespace
{
	void EnumeratePipelineRootSources(const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
	{
		static_cast<const FVoxelGenerationPipeline*>(InContext)->VisitRequiredSources(InVisit);
	}

	void EnumeratePipelineQuerySources(const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
	{
		static_cast<const FVoxelGenerationQuery*>(InContext)->VisitRequiredSources(InVisit);
	}

	int32 NextPipelineScratchCapacity(const int32 InRequired, const int32 InCapacity)
	{
		return int32(FMath::Min<int64>(MAX_int32,
			FMath::Max<int64>(InRequired, FMath::Max<int64>(4, int64(InCapacity) * 2))));
	}

	template<typename ElementType>
	bool AppendPipelineScratch(
		FVoxelGenerationWorkspace& InWorkspace,
		TArray<ElementType>& InArray,
		const ElementType& InValue,
		FString& OutError)
	{
		if (InArray.Num() == MAX_int32)
		{
			OutError = TEXT("Oversized: generation pipeline scratch element count");
			return false;
		}
		if (InArray.Num() == InArray.Max() &&
			!InWorkspace.ReserveArray(InArray, NextPipelineScratchCapacity(InArray.Num() + 1, InArray.Max()), OutError))
		{
			return false;
		}
		InArray.Add(InValue);
		return true;
	}

	template<typename ElementType>
	void CopyPipelineOutput(const TArray<ElementType>& InValues, const TArrayView<ElementType> OutValues)
	{
		check(InValues.Num() == OutValues.Num());
		for (int32 Index = 0; Index < InValues.Num(); ++Index)
		{
			OutValues[Index] = InValues[Index];
		}
	}

#if WITH_DEV_AUTOMATION_TESTS
	bool AllowLegacyPipelineArrayOutput(
		const TSharedRef<FVoxelGenerationPlanCache, ESPMode::ThreadSafe>& InCache,
		FString& OutError)
	{
		if (InCache->GetResources())
		{
			OutError = TEXT("InvalidResource: bound generation pipeline requires an explicitly granted caller span or visitor");
			return false;
		}
		return true;
	}
#endif

	bool MakeColumnGridBounds(
		const FVoxelGenerationSettings& InSettings,
		const FIntPoint& InOrigin,
		const int32 InWidth,
		const int32 InHeight,
		const int32 InStep,
		FVoxelGenerationBounds& OutBounds,
		int32& OutCount,
		FString& OutError)
	{
		if (InWidth <= 0 || InHeight <= 0 ||
			InWidth > 4096 || InHeight > 4096 || InStep <= 0)
		{
			OutError = TEXT("Voxel column grid parameters are invalid");
			return false;
		}

		const int64 Count = static_cast<int64>(InWidth) * InHeight;
		const int64 LastX = static_cast<int64>(InOrigin.X) +
			static_cast<int64>(InWidth - 1) * InStep;
		const int64 LastY = static_cast<int64>(InOrigin.Y) +
			static_cast<int64>(InHeight - 1) * InStep;
		if (Count > MAX_int32 || LastX >= MAX_int32 || LastY >= MAX_int32)
		{
			OutError = TEXT("Voxel column grid exceeds coordinate range");
			return false;
		}

		OutBounds = {
			FIntVector(InOrigin.X, InOrigin.Y, InSettings.MinZ),
			FIntVector(static_cast<int32>(LastX + 1),
				static_cast<int32>(LastY + 1), InSettings.MaxZ)
		};
		OutCount = static_cast<int32>(Count);
		OutError.Reset();
		return true;
	}
}

FVoxelCoarseOverlayCapture::FVoxelCoarseOverlayCapture()
{
}

FVoxelCoarseOverlayCapture::~FVoxelCoarseOverlayCapture()
{
}

FVoxelCoarseOverlayCapture::FVoxelCoarseOverlayCapture(FVoxelCoarseOverlayCapture&& InOther)
	: Lease(MoveTemp(InOther.Lease)), Consumer(InOther.Consumer), Cells(MoveTemp(InOther.Cells))
{
}

FVoxelCoarseOverlayCapture& FVoxelCoarseOverlayCapture::operator=(FVoxelCoarseOverlayCapture&& InOther)
{
	if (this != &InOther)
	{
		Cells = MoveTemp(InOther.Cells);
		Lease = MoveTemp(InOther.Lease);
		Consumer = InOther.Consumer;
	}
	return *this;
}

uint64 FVoxelGenerationPipeline::GetRequiredInputBytes() const
{
	FVoxelGenerationRequiredCapacity Capacity;
	FString Error;
	return FVoxelGenerationRequiredSourceScope::Measure(this, EnumeratePipelineRootSources, Capacity, Error)
		? Capacity.Bytes[int32(EVoxelTerrainResourcePool::Input)] : MAX_uint64;
}

int32 FVoxelGenerationPipeline::GetRequiredInputLeaseCount() const
{
	FVoxelGenerationRequiredCapacity Capacity;
	FString Error;
	return FVoxelGenerationRequiredSourceScope::Measure(this, EnumeratePipelineRootSources, Capacity, Error)
		? Capacity.LeaseCount : MAX_int32;
}

void FVoxelGenerationPipeline::VisitRequiredSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
{
	const auto& Resources = Cache->GetResources();
	if (!Resources) return;
	uint64 Bytes;
	int32 Count;
	Cache->GetRequiredInputCapacity(Bytes, Count);
	if (Count) InVisit({&Cache.Get(), 0, EVoxelTerrainResourcePool::Input, Bytes, Count});
	FVoxelGenerationRequiredSourceScope::VisitLease(RootLease.Get(), InVisit);
	FVoxelGenerationRequiredSourceScope::VisitLease(Config->InputLease.Get(), InVisit);
	FVoxelGenerationRequiredSourceScope::VisitLease(Config->RecipeInputLease.Get(), InVisit);
	if (Overlay) Overlay->VisitRequiredSources(InVisit);
}

void FVoxelGenerationPipeline::MarkPublished() const
{
	if (RootLease) RootLease->MarkPublished();
	if (Overlay) Overlay->MarkPublished();
}

bool FVoxelGenerationPipeline::ResolveAllocation(
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& OutResources,
	FVoxelGenerationConsumerKey& OutConsumer,
	FString& OutError) const
{
	OutResources = Cache->GetResources();
	if (OutResources)
	{
		if (!FVoxelGenerationConsumerScope::GetConsumerKey() &&
			!FVoxelGenerationPlanningReadScope::GetConsumerKey() &&
			!FVoxelGenerationPlanningReadScope::GetTaskStamp())
		{
			OutError = TEXT("InvalidConsumer: generation pipeline requires its original execution consumer");
			return false;
		}
		if (!Cache->ResolveConsumer(OutConsumer, OutError))
		{
			return false;
		}
		OutError.Reset();
		return true;
	}
#if WITH_DEV_AUTOMATION_TESTS
	OutError.Reset();
	return true;
#else
	OutError = TEXT("InvalidConsumer: generation pipeline has no original resource ledger");
	return false;
#endif
}

bool FVoxelGenerationPipeline::AddOutputRequirements(
	const FVoxelTerrainResourceLease* InOutputLease,
	uint64& InOutRequiredInputBytes,
	int32& InOutRequiredLeaseCount,
	uint64& OutRequiredWorkingBytes,
	FString& OutError) const
{
	OutRequiredWorkingBytes = 0;
	const auto& Resources = Cache->GetResources();
	if (!InOutputLease || !Resources || !InOutputLease->IsOwnedBy(*Resources))
	{
		return true;
	}
	const uint64 Bytes = InOutputLease->Bytes();
	const EVoxelTerrainResourcePool Pool = InOutputLease->GetPool();
	if (Pool >= EVoxelTerrainResourcePool::Count)
	{
		OutError = TEXT("InvalidResource: generation pipeline output lease is not active");
		return false;
	}
	if (InOutRequiredLeaseCount == MAX_int32)
	{
		OutError = TEXT("CapacityUnachievable: generation pipeline required output lease count");
		return false;
	}
	if (Pool == EVoxelTerrainResourcePool::Input)
	{
		if (Bytes > MAX_uint64 - InOutRequiredInputBytes)
		{
			OutError = TEXT("CapacityUnachievable: generation pipeline required output input peak");
			return false;
		}
		InOutRequiredInputBytes += Bytes;
	}
	else if (Pool == EVoxelTerrainResourcePool::Working)
	{
		OutRequiredWorkingBytes = Bytes;
	}
	// 零字节的原租约仍有活跃 handle，不能因 payload 已释放而漏计其固定输入。
	++InOutRequiredLeaseCount;
	return true;
}

bool FVoxelGenerationPipeline::EnumerateCaveEntrances(
	const FIntPoint& InMin,
	const FIntPoint& InMax,
	TFunctionRef<bool(const FVoxelCaveEntrance&, const FVoxelGenerationWorkspace&, FString&)> InVisit,
	FString& OutError,
	const FVoxelTerrainResourceLease* InOutputLease) const
{
	if (!Config->Recipe || InMin.X > InMax.X || InMin.Y > InMax.Y ||
		!VoxelGeneration::IsWorldCell(InMin.X) || !VoxelGeneration::IsWorldCell(InMin.Y) ||
		!VoxelGeneration::IsWorldCell(InMax.X) || !VoxelGeneration::IsWorldCell(InMax.Y))
	{
		OutError = TEXT("Invalid cave entrance bounds");
		return false;
	}
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		OutError.Reset();
		return true;
	}
	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);
	if (!FVoxelGenerationQuery::Create(Config, Cache, Query, OutError, true,
		IsInGameThread(), IsInGameThread(), nullptr, InOutputLease))
	{
		return false;
	}
	const auto& Settings = Config->Recipe->Settings;
	const FVoxelGenerationBounds Bounds{FIntVector(InMin.X, InMin.Y, Settings.MinZ),
		FIntVector(int32(FMath::Min<int64>(int64(InMax.X) + 1, MAX_int32)),
			int32(FMath::Min<int64>(int64(InMax.Y) + 1, MAX_int32)), Settings.MaxZ)};
	FVoxelGenerationPlanKeyRanges Ranges;
	if (!FVoxelGenerationQuery::GetPlanKeyRanges(Bounds, Settings, Ranges, OutError))
	{
		return false;
	}
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	if (!ResolveAllocation(Resources, Consumer, OutError))
	{
		return false;
	}
	// 工作区先声明，候选数组和去重表的 native backing 先于原租约销毁。
	const uint64 SourceInputBytes = Query.GetRequiredInputBytes();
	const int32 SourceLeaseCount = Query.GetRequiredInputLeaseCount();
	uint64 RequiredInputBytes = SourceInputBytes;
	int32 RequiredLeaseCount = SourceLeaseCount;
	uint64 RequiredWorkingBytes = 0;
	if (!AddOutputRequirements(InOutputLease, RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes, OutError))
	{
		return false;
	}
	FVoxelGenerationWorkspace Workspace(Resources, Consumer,
		RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes);
	TSet<FVoxelStableId> Seen;
	TArray<FVoxelCaveEntrance> Entrances;
	int32 MissingPlans = 0;
	for (int64 Y = Ranges.TileMin.Y; Y <= Ranges.TileMax.Y; ++Y)
	{
		for (int64 X = Ranges.TileMin.X; X <= Ranges.TileMax.X; ++X)
		{
			if (!FVoxelGenerationPlanningReadScope::CanPublish() &&
				FVoxelGenerationPlanningReadScope::PublishBlockError() == TEXT("Canceled"))
			{
				OutError = TEXT("Canceled");
				return false;
			}
			const FVoxelGenerationTileKey Key{FIntVector(int32(X), int32(Y), 0)};
			FVoxelCavePlanPtr Plan;
			if (!Query.EnsureCavePlan(Key, Plan, OutError))
			{
				if (OutError.StartsWith(TEXT("DependencyNotReady")))
				{
					++MissingPlans;
					continue;
				}
				return false;
			}
			if (MissingPlans) continue;
			for (const FVoxelCaveEntrance& Entrance : Plan->Entrances)
			{
				const bool bMouth = Entrance.MouthCenter.X >= InMin.X && Entrance.MouthCenter.Y >= InMin.Y && Entrance.MouthCenter.X <= InMax.X && Entrance.MouthCenter.Y <= InMax.Y;
				const bool bInterior = Entrance.InteriorJoin.X >= InMin.X && Entrance.InteriorJoin.Y >= InMin.Y && Entrance.InteriorJoin.X <= InMax.X && Entrance.InteriorJoin.Y <= InMax.Y;
				if ((bMouth || bInterior) && !Seen.Contains(Entrance.Id))
				{
					if (Seen.Num() == MAX_int32)
					{
						OutError = TEXT("Oversized: generation pipeline cave entrance identities");
						return false;
					}
					if (!Workspace.ReserveSet(Seen, Seen.Num() + 1, OutError) ||
						!AppendPipelineScratch(Workspace, Entrances, Entrance, OutError))
					{
						return false;
					}
					Seen.Add(Entrance.Id);
				}
			}
		}
	}
	if (MissingPlans || !FVoxelGenerationPlanningReadScope::CanPublish())
	{
		if (MissingPlans)
			UE_LOG(LogTemp, Display, TEXT("Voxel cave entrance dependencies: tiles=%d missing=%d"), Ranges.TileCount, MissingPlans);
		OutError = FVoxelGenerationPlanningReadScope::PublishBlockError();
		return false;
	}
	// 去重已结束，先释放表再退相应授额，为调用者的候选输出保留真实峰值空间。
	Workspace.FreeSet(Seen);
	// visitor 的工作区已经计入自己原输出，Source 只声明自己仍强持的依赖，避免回传重复计费。
	Workspace.SetRequirements(SourceInputBytes, SourceLeaseCount, 0);
	// 完整读集已成功，输出 callback 不再触发后续原生采样或去重增长。
	for (const FVoxelCaveEntrance& Entrance : Entrances)
	{
		if (!InVisit(Entrance, Workspace, OutError))
		{
			if (OutError.IsEmpty())
			{
				OutError = TEXT("Voxel cave entrance output visitor rejected a candidate");
			}
			return false;
		}
	}
	OutError.Reset();
	return true;
}

bool FVoxelGenerationPipeline::Create(
	TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
	TSharedRef<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> InCache,
	TSharedPtr<const FVoxelGenerationPipeline, ESPMode::ThreadSafe>& OutPipeline,
	FString& OutError,
	TSharedPtr<const IVoxelGenerationOverlay, ESPMode::ThreadSafe> InOverlay,
	const bool bInRequirePlanPreflight)
{
	const auto& Resources = InCache->GetResources();
	const FVoxelGenerationConsumerKey& Consumer = InCache->GetControlConsumer();
	if (!Resources || !Consumer.IsValid() || !InConfig->Recipe ||
		!InConfig->InputLease || !InConfig->InputLease->IsOwnedBy(*Resources) ||
		InConfig->InputLease->GetPool() != EVoxelTerrainResourcePool::Input ||
		!InConfig->RecipeInputLease || !InConfig->RecipeInputLease->IsOwnedBy(*Resources) ||
		InConfig->RecipeInputLease->GetPool() != EVoxelTerrainResourcePool::Input)
	{
		OutError = TEXT("InvalidResource: generation pipeline requires its original frozen config and fact cache");
		return false;
	}
	if (InOverlay && InOverlay->GetResourceOwner() != Resources.Get())
	{
		OutError = TEXT("InvalidResource: pipeline overlay requires the same original fact ledger");
		return false;
	}
	FVoxelGenerationRequiredSourceScope OverlaySources(Resources.Get(), InOverlay.Get(),
		[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
		{
			static_cast<const IVoxelGenerationOverlay*>(Context)->VisitRequiredSources(Visit);
		});
	struct FRootSources
	{
		const FVoxelGenerationRuntimeConfig& Config;
		const FVoxelGenerationPlanCache& Cache;
	};
	const FRootSources Inputs{InConfig.Get(), InCache.Get()};
	FVoxelGenerationRequiredSourceScope InputSources(Resources.Get(), &Inputs,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const FRootSources& Sources = *static_cast<const FRootSources*>(InContext);
			uint64 Bytes;
			int32 Count;
			Sources.Cache.GetRequiredInputCapacity(Bytes, Count);
			if (Count) InVisit({&Sources.Cache, 0, EVoxelTerrainResourcePool::Input, Bytes, Count});
			FVoxelGenerationRequiredSourceScope::VisitLease(Sources.Config.InputLease.Get(), InVisit);
			FVoxelGenerationRequiredSourceScope::VisitLease(Sources.Config.RecipeInputLease.Get(), InVisit);
		});
	FVoxelGenerationRequiredSourceScope OldSources(Resources.Get(),
		OutPipeline && OutPipeline->Cache->GetResources() == Resources ? OutPipeline.Get() : nullptr,
		EnumeratePipelineRootSources);
	FVoxelGenerationRequiredCapacity Required;
	if (!FVoxelGenerationRequiredSourceScope::Collect(*Resources, nullptr, Required, OutError)) return false;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	const EVoxelTerrainResourceAdmission Admission = Resources->TryAcquire(Consumer,
		EVoxelTerrainResourcePool::Input, VoxelBoundedAllocation::WorkerSharedBytes<FVoxelGenerationPipeline>(),
		Lease, 0, Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
			? TEXT("CapacityUnachievable: generation pipeline root")
			: Admission == EVoxelTerrainResourceAdmission::InvalidRequest
			? TEXT("InvalidResource: generation pipeline root") : TEXT("CapacityBlocked: generation pipeline root");
		return false;
	}
	TSharedPtr<FVoxelGenerationPipeline, ESPMode::ThreadSafe> Candidate =
		VoxelBoundedAllocation::MakeWorkerShared<FVoxelGenerationPipeline>(Lease,
			InConfig, InCache, MoveTemp(InOverlay), bInRequirePlanPreflight);
	Candidate->RootLease = MoveTemp(Lease);
	OutPipeline = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

FVoxelGenerationPipeline::FVoxelGenerationPipeline(
	TSharedRef<
		const FVoxelGenerationRuntimeConfig,
		ESPMode::ThreadSafe> InConfig,
	TSharedRef<
		FVoxelGenerationPlanCache,
		ESPMode::ThreadSafe> InCache,
	TSharedPtr<const IVoxelGenerationOverlay, ESPMode::ThreadSafe> InOverlay,
	const bool bInRequirePlanPreflight)
	: Config(InConfig)
	, Cache(InCache)
	, Overlay(MoveTemp(InOverlay))
	, bRequirePlanPreflight(bInRequirePlanPreflight)
{
}

bool FVoxelGenerationPipeline::QueryReadyWaterfalls(
	const FIntPoint& InMin,
	const FIntPoint& InMax,
	TFunctionRef<bool(const FVoxelWaterfallSemantic&, const FVoxelGenerationWorkspace&, FString&)> InVisit,
	FString& OutError,
	const FVoxelTerrainResourceLease* InOutputLease) const
{
	if (InMin.X > InMax.X || InMin.Y > InMax.Y || !Config->Recipe ||
		!VoxelGeneration::IsWorldCell(InMin.X) || !VoxelGeneration::IsWorldCell(InMin.Y) ||
		!VoxelGeneration::IsWorldCell(InMax.X) || !VoxelGeneration::IsWorldCell(InMax.Y))
	{
		OutError = TEXT("Invalid waterfall query bounds");
		return false;
	}
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		OutError.Reset();
		return true;
	}
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	if (!ResolveAllocation(Resources, Consumer, OutError))
	{
		return false;
	}
	FVoxelGenerationRequiredSourceScope RootSources(Resources.Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationRequiredSourceScope OutputSources(Resources.Get(),
		InOutputLease && Resources && InOutputLease->IsOwnedBy(*Resources) ? InOutputLease : nullptr);
	const uint64 SourceInputBytes = GetRequiredInputBytes();
	const int32 SourceLeaseCount = GetRequiredInputLeaseCount();
	uint64 RequiredInputBytes = SourceInputBytes;
	int32 RequiredLeaseCount = SourceLeaseCount;
	uint64 RequiredWorkingBytes = 0;
	if (!AddOutputRequirements(InOutputLease, RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes, OutError))
	{
		return false;
	}
	FVoxelGenerationWorkspace Workspace(Resources, Consumer,
		RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes);
	TArray<FVoxelWaterfallSemantic> Waterfalls;
	const auto First = FVoxelGenerationQuery::HydrologyKeyForVoxel(InMin.X, InMin.Y, Config->Recipe->Settings, Config->Recipe->AlgorithmVersion);
	const auto Last = FVoxelGenerationQuery::HydrologyKeyForVoxel(InMax.X, InMax.Y, Config->Recipe->Settings, Config->Recipe->AlgorithmVersion);
	for (int64 Y = First.Coordinate.Y; Y <= Last.Coordinate.Y; ++Y)
	{
		for (int64 X = First.Coordinate.X; X <= Last.Coordinate.X; ++X)
		{
			FVoxelHydrologyPlanPtr Plan;
			if (!Cache->FindHydrology({FIntPoint(int32(X), int32(Y))}, Plan) || !Plan)
			{
				continue;
			}
			FVoxelGenerationRequiredSourceScope PlanSources(Resources.Get(),
				Plan->ResourceLease && Resources && Plan->ResourceLease->IsOwnedBy(*Resources) ? Plan->ResourceLease.Get() : nullptr);
			for (const FVoxelWaterfallSemantic& Fall : Plan->Waterfalls)
			{
				if (Fall.Upstream.X >= InMin.X && Fall.Upstream.Y >= InMin.Y &&
					Fall.Upstream.X <= InMax.X && Fall.Upstream.Y <= InMax.Y)
				{
					if (!AppendPipelineScratch(Workspace, Waterfalls, Fall, OutError))
					{
						return false;
					}
				}
			}
		}
	}
	Workspace.SetRequirements(SourceInputBytes, SourceLeaseCount, 0);
	for (const FVoxelWaterfallSemantic& Fall : Waterfalls)
	{
		if (!InVisit(Fall, Workspace, OutError))
		{
			if (OutError.IsEmpty())
			{
				OutError = TEXT("Voxel waterfall output visitor rejected a candidate");
			}
			return false;
		}
	}
	OutError.Reset();
	return true;
}

void FVoxelGenerationPipeline::ReleaseOverlaySectionConsumer(const FIntVector& InSection) const
{
	if (Overlay) Overlay->ReleaseSectionConsumer(InSection);
}

void FVoxelGenerationPipeline::BindRetentionResources(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer) const
{
	check(IsInGameThread() && InConsumer.IsValid());
	if (RetentionResources)
	{
		check(RetentionResources.Get() == &InResources.Get() && RetentionConsumer == InConsumer);
		return;
	}
	RetentionResources = InResources;
	RetentionConsumer = InConsumer;
}

void FVoxelGenerationPipeline::SetOverlayPlanningServices(FVoxelGenerationPlanningServices InServices) const
{
	if (Overlay) Overlay->SetPlanningServices(MoveTemp(InServices));
}

void FVoxelGenerationPipeline::NotifyOverlayPlanningDependencyReady(const FVoxelGenerationConsumerKey& InConsumer) const
{
	if (Overlay) Overlay->NotifyPlanningDependencyReady(InConsumer);
}

FVoxelOverlayPreflightStatus FVoxelGenerationPipeline::EnsureOverlayConsumerReady(
	const FVoxelGenerationConsumerKey& InConsumer,
	const FVoxelGenerationBounds& InBounds,
	const EVoxelWorkClass InWorkClass,
	const FVoxelTerrainServicePriority& InPriority) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanOverlayConsumer);
	return Overlay ? Overlay->EnsureConsumerReady(InConsumer, InBounds, InWorkClass, InPriority) : FVoxelOverlayPreflightStatus();
}

void FVoxelGenerationPipeline::ReleaseOverlayConsumer(const FVoxelGenerationConsumerKey& InConsumer) const
{
	if (Overlay) Overlay->ReleaseConsumer(InConsumer);
}

void FVoxelGenerationPipeline::SetTypedOverlayConsumerWakeCallback(
	TFunction<void(const FVoxelGenerationConsumerKey&)> InCallback) const
{
	if (Overlay) Overlay->SetTypedConsumerWakeCallback(MoveTemp(InCallback));
}

void FVoxelGenerationPipeline::SetOverlayServicePriorityDonation(
	TFunction<void(const FVoxelTaskStamp&, EVoxelWorkClass, const FVoxelTerrainServicePriority&)> InCallback) const
{
	if (Overlay) Overlay->SetServicePriorityDonation(MoveTemp(InCallback));
}

void FVoxelGenerationPipeline::AdvanceOverlayConsumerWakes(const double InDeadlineSeconds, const int32 InLimit) const
{
	if (Overlay) Overlay->AdvanceConsumerWakes(InDeadlineSeconds, InLimit);
}

FVoxelOverlayPreflightStatus FVoxelGenerationPipeline::EnsureOverlayBoundsReady(
	const FVoxelGenerationBounds& InBounds, const EVoxelWorkClass InWorkClass, const int32 InSourcePriority) const
{
	return Overlay ? Overlay->EnsureBoundsReady(InBounds, InWorkClass, InSourcePriority) : FVoxelOverlayPreflightStatus();
}

FVoxelOverlayPreflightStatus FVoxelGenerationPipeline::EnsureCoarseOverlayBoundsReady(
	const FVoxelGenerationBounds& InBounds, const EVoxelWorkClass InWorkClass, const int32 InSourcePriority,
	const double InDistanceScore, const double InForwardScore) const
{
	return Overlay ? Overlay->EnsureCoarseBoundsReady(InBounds, InWorkClass, InSourcePriority, InDistanceScore, InForwardScore) : FVoxelOverlayPreflightStatus();
}

FVoxelOverlayPreflightStatus FVoxelGenerationPipeline::EnsureOverlaySectionReady(
	const FIntVector& InSectionCoordinate,
	const EVoxelWorkClass InWorkClass,
	const int32 InSourcePriority,
	const double InDistanceScore,
	const double InForwardScore) const
{
	return Overlay ? Overlay->EnsureSectionReady(InSectionCoordinate, InWorkClass,
		InSourcePriority, InDistanceScore, InForwardScore) :
		FVoxelOverlayPreflightStatus();
}

bool FVoxelGenerationPipeline::GenerateSection(
	const FIntVector& InSectionCoordinate,
	const TArrayView<FVoxelBlockState> OutBaseBlocks,
	FString& OutError,
	const TAtomic<bool>* InCancel,
	const FVoxelTerrainResourceLease* InOutputLease) const
{
	return GenerateSectionWindow(InSectionCoordinate, FVoxelSectionWindow(), OutBaseBlocks, OutError, InCancel, InOutputLease);
}

bool FVoxelGenerationPipeline::GenerateSectionWindow(
	const FIntVector& InSectionCoordinate,
	const FVoxelSectionWindow& InWindow,
	const TArrayView<FVoxelBlockState> OutBaseBlocks,
	FString& OutError,
	const TAtomic<bool>* InCancel,
	const FVoxelTerrainResourceLease* InOutputLease,
	const bool bInAllowPartialOutput,
	FVoxelGenerationColumnScratch* InColumnScratch) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_GenerateSection);
	TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_GenerateSectionDirectSpan, bInAllowPartialOutput);

	constexpr int32 SectionSide = VoxelBlock::Size;
	const int32 SectionCellCount = InWindow.Num();
	if (!InWindow.IsValid() || OutBaseBlocks.Num() != SectionCellCount)
	{
		OutError = TEXT("InvalidResource: generation window requires its exact caller-owned output span");
		return false;
	}

	const FInt64Vector WideMin(int64(InSectionCoordinate.X) * SectionSide,
		int64(InSectionCoordinate.Y) * SectionSide, int64(InSectionCoordinate.Z) * SectionSide);
	const FInt64Vector WideMax = WideMin + FInt64Vector(SectionSide);
	if (WideMin.X < VoxelGeneration::WorldCellMin || WideMin.Y < VoxelGeneration::WorldCellMin ||
		WideMin.Z < VoxelGeneration::WorldCellMin || WideMax.X > VoxelGeneration::WorldCellMaxExclusive ||
		WideMax.Y > VoxelGeneration::WorldCellMaxExclusive || WideMax.Z > VoxelGeneration::WorldCellMaxExclusive)
	{
		OutError = TEXT("Invalid generation section outside world cell domain");
		return false;
	}
	const FIntVector WorldMin(int32(WideMin.X), int32(WideMin.Y), int32(WideMin.Z));

	const FVoxelGenerationBounds Bounds {
		WorldMin + InWindow.Min,
		WorldMin + InWindow.Max
	};

	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	if (Config->TerrainType == EVoxelTerrainType::Superflat && bInAllowPartialOutput && !Overlay)
	{
		TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
		FVoxelGenerationConsumerKey Consumer;
		if (!ResolveAllocation(Resources, Consumer, OutError)) return false;
		if (InColumnScratch)
		{
			const int64 Count = int64(InColumnScratch->Side) * InColumnScratch->Side;
			if (InColumnScratch->Owner != this || !(InColumnScratch->Consumer == Consumer) ||
				InColumnScratch->Side <= 0 || Count > MAX_int32 ||
				InColumnScratch->Columns.Num() != Count || InColumnScratch->Valid.Num() != Count)
			{
				OutError = TEXT("InvalidResource: natural column scratch belongs to another sampling task");
				return false;
			}
			const uint64 Generation = Cache->GetHydrologyGeneration();
			if (InColumnScratch->bGenerationBound && InColumnScratch->HydrologyGeneration != Generation)
			{
				OutError = TEXT("Canceled");
				return false;
			}
			InColumnScratch->HydrologyGeneration = Generation;
			InColumnScratch->bGenerationBound = true;
		}
		uint64 RequiredInputBytes = GetRequiredInputBytes();
		int32 RequiredLeaseCount = GetRequiredInputLeaseCount();
		uint64 RequiredWorkingBytes = 0;
		if (!AddOutputRequirements(InOutputLease, RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes, OutError)) return false;
		for (int32 Z = InWindow.Min.Z; Z < InWindow.Max.Z; ++Z)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Canceled");
				return false;
			}
			const FVoxelBlockState State = WorldMin.Z + Z == VoxelGeneration::SuperflatSurfaceZ ? Config->Grass : Config->Air;
			for (int32 Y = InWindow.Min.Y; Y < InWindow.Max.Y; ++Y)
				for (int32 X = InWindow.Min.X; X < InWindow.Max.X; ++X)
					OutBaseBlocks[InWindow.Index(FIntVector(X, Y, Z))] = State;
		}
		OutError.Reset();
		return true;
	}
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);

	if (!FVoxelGenerationQuery::Create(
			Config,
			Cache,
			Query,
			OutError,
			!bRequirePlanPreflight,
			false,
			bRequirePlanPreflight,
			nullptr,
			InOutputLease) ||
		!Query.Prepare(
			Bounds,
			OutError,
			InCancel))
	{
		return false;
	}

	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	if (!ResolveAllocation(Resources, Consumer, OutError))
	{
		return false;
	}
	if (InColumnScratch)
	{
		const int64 Count = int64(InColumnScratch->Side) * InColumnScratch->Side;
		if (InColumnScratch->Owner != this || !(InColumnScratch->Consumer == Consumer) ||
			InColumnScratch->Side <= 0 || Count > MAX_int32 ||
			InColumnScratch->Columns.Num() != Count || InColumnScratch->Valid.Num() != Count)
		{
			OutError = TEXT("InvalidResource: natural column scratch belongs to another sampling task");
			return false;
		}
		const uint64 Generation = Query.GetHydrologyGeneration();
		if (Generation != Cache->GetHydrologyGeneration() ||
			(InColumnScratch->bGenerationBound && InColumnScratch->HydrologyGeneration != Generation))
		{
			OutError = TEXT("Canceled");
			return false;
		}
		InColumnScratch->HydrologyGeneration = Generation;
		InColumnScratch->bGenerationBound = true;
	}
	uint64 RequiredInputBytes = Query.GetRequiredInputBytes();
	int32 RequiredLeaseCount = Query.GetRequiredInputLeaseCount();
	uint64 RequiredWorkingBytes = 0;
	if (!AddOutputRequirements(InOutputLease, RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes, OutError))
	{
		return false;
	}
	FVoxelGenerationWorkspace Workspace(Resources, Consumer,
		RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes);
	TArray<FVoxelBlockState> Blocks;
	TArrayView<FVoxelBlockState> WindowBlocks = OutBaseBlocks;
	if (!bInAllowPartialOutput)
	{
		if (!Workspace.ReserveArray(Blocks, SectionCellCount, OutError))
		{
			return false;
		}
		Blocks.SetNumUninitialized(SectionCellCount);
		WindowBlocks = MakeArrayView(Blocks);
	}

	if (!SampleSectionColumns(Query, WorldMin, InWindow, WindowBlocks, Consumer, InColumnScratch,
		InCancel, bRequirePlanPreflight && bInAllowPartialOutput, OutError)) return false;

	if (Overlay && !Overlay->ApplySectionWindow(InSectionCoordinate, InWindow, WindowBlocks,
		OutError, InCancel))
	{
		return false;
	}

	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	if (!bInAllowPartialOutput)
	{
		CopyPipelineOutput(Blocks, OutBaseBlocks);
	}

	OutError.Reset();
	return true;
}

bool FVoxelGenerationPipeline::SampleSectionColumns(const FVoxelGenerationQuery& InQuery, const FIntVector& InOrigin,
	const FVoxelSectionWindow& InWindow, TArrayView<FVoxelBlockState> OutBlocks,
	const FVoxelGenerationConsumerKey& InConsumer, FVoxelGenerationColumnScratch* InScratch,
	const TAtomic<bool>* InCancel, bool bAllowPublishedRows, FString& OutError) const
{
	using FWaterWindow = FVoxelGenerationQuery::FPublishedHydrologyWindow;
	FWaterWindow Water;
	bool bUseWater = false;
	const bool bFullExactBase = InConsumer.Kind == EVoxelGenerationConsumerKind::F0Section && InWindow.Num() == VoxelBlock::Volume;
	// 完整基底与较大的分片采样都能共享已发布的水文；每行只写自己的体素，不需要跨行暂存列。
	if (bAllowPublishedRows && (bFullExactBase || (InScratch && InWindow.Num() >= VoxelBlock::Volume / 4)))
	{
		const FIntPoint Min(InOrigin.X + InWindow.Min.X, InOrigin.Y + InWindow.Min.Y);
		const FIntPoint Max(InOrigin.X + InWindow.Max.X - 1, InOrigin.Y + InWindow.Max.Y - 1);
		if (!InQuery.TryCapturePublishedHydrologyWindow(Min, Max, Water, bUseWater, OutError)) return false;
	}
	TOptional<FVoxelGenerationRequiredSourceScope> WaterSources;
	if (bUseWater) WaterSources.Emplace(Cache->GetResources().Get(), &Water,
		[](const void* Source, FVoxelGenerationRequiredSourceScope::FVisit Visit)
		{
			static_cast<const FWaterWindow*>(Source)->VisitRequiredSources(Visit);
		});
	struct FRowResult
	{
		int32 Hits = 0;
		int32 Misses = 0;
		bool bSucceeded = true;
		FString Error;
	};
	FRowResult Results[VoxelBlock::Size];
	const int32 Depth = InWindow.Max.Z - InWindow.Min.Z;
	const int32 SliceArea = (InWindow.Max.X - InWindow.Min.X) * (InWindow.Max.Y - InWindow.Min.Y);
	const int32 MinZ = InOrigin.Z + InWindow.Min.Z;
	const int32 RowCount = InWindow.Max.Y - InWindow.Min.Y;
	const auto SampleRow = [&](int32 Y, FRowResult& Row, FVoxelTerrainHeightBatch* Heights)
	{
		uint32 Symbols[VoxelBlock::Size];
		for (int32 X = InWindow.Min.X; X < InWindow.Max.X; ++X)
		{
			const FIntPoint XY(InOrigin.X + X, InOrigin.Y + Y);
			FVoxelColumnSample Local;
			FVoxelColumnSample* Column = nullptr;
			uint8* Valid = nullptr;
			if (InScratch)
			{
				const int64 LocalX = int64(XY.X) - InScratch->Min.X;
				const int64 LocalY = int64(XY.Y) - InScratch->Min.Y;
				if (LocalX >= 0 && LocalX < InScratch->Side && LocalY >= 0 && LocalY < InScratch->Side)
				{
					const int32 Index = int32(LocalX + LocalY * InScratch->Side);
					Column = &InScratch->Columns[Index];
					Valid = &InScratch->Valid[Index];
				}
			}
			if (Valid && *Valid)
			{
				++Row.Hits;
			}
			else if (Column || bUseWater)
			{
				if (!Column) Column = &Local;
				if (bUseWater)
				{
					if (!InQuery.SamplePublishedEnvironmentColumn(XY.X, XY.Y, Water, *Column, Heights))
					{
						Row.Error = TEXT("Canceled");
						return false;
					}
				}
				else if (!InQuery.SampleEnvironmentColumn(XY.X, XY.Y, *Column, Row.Error, InCancel)) return false;
				if (Valid)
				{
					*Valid = 1;
					++Row.Misses;
				}
			}
			if (!InQuery.SampleColumnSymbols(XY, MinZ, MakeArrayView(Symbols, Depth), Row.Error, Column)) return false;
			FVoxelBlockState State;
			int32 Destination = InWindow.Index(FIntVector(X, Y, InWindow.Min.Z));
			for (int32 Index = 0; Index < Depth; ++Index, Destination += SliceArea)
			{
				if ((Index == 0 || Symbols[Index] != Symbols[Index - 1]) && !Config->ToRuntime(Symbols[Index], State))
				{
					Row.Error = TEXT("Voxel generation returned an invalid recipe symbol");
					return false;
				}
				OutBlocks[Destination] = State;
			}
		}
		return true;
	};
	if (bUseWater)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_SectionPublishedRows);
		TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_ExactBasePublishedRows, bFullExactBase);
		VoxelTerrainParallel::ForRanges(RowCount, 4, [&](int32 Begin, int32 End)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_SectionParallelRows, End - Begin < RowCount);
			FVoxelGenerationConsumerScope Owner(InConsumer);
			FVoxelTerrainHeightBatch Heights = InQuery.MakeTerrainHeightBatch();
			for (int32 Row = Begin; Row < End; ++Row)
			{
				Results[Row].bSucceeded = SampleRow(Row + InWindow.Min.Y, Results[Row], &Heights);
				if (!Results[Row].bSucceeded) return;
			}
		});
		if (!InQuery.IsPublishedHydrologyWindowCurrent(Water))
		{
			OutError = TEXT("Canceled");
			return false;
		}
	}
	else
	{
		for (int32 Row = 0; Row < RowCount; ++Row)
		{
			Results[Row].bSucceeded = SampleRow(Row + InWindow.Min.Y, Results[Row], nullptr);
			if (!Results[Row].bSucceeded) break;
		}
	}
	for (int32 Row = 0; Row < RowCount; ++Row)
	{
		if (InScratch)
		{
			InScratch->Hits += Results[Row].Hits;
			InScratch->Misses += Results[Row].Misses;
		}
		if (!Results[Row].bSucceeded)
		{
			OutError = MoveTemp(Results[Row].Error);
			return false;
		}
	}
#if !UE_BUILD_SHIPPING
	static const bool bValidateColumns = FParse::Param(FCommandLine::Get(), TEXT("ValidateVoxelColumnScratch"));
	if (bValidateColumns && (InScratch || (bFullExactBase && bUseWater)))
	{
		uint32 Reference[VoxelBlock::Size];
		for (int32 Y = InWindow.Min.Y; Y < InWindow.Max.Y; ++Y)
			for (int32 X = InWindow.Min.X; X < InWindow.Max.X; ++X)
			{
				const FIntPoint XY(InOrigin.X + X, InOrigin.Y + Y);
				if ((GetTypeHash(FIntVector(XY.X, XY.Y, MinZ)) & 1023u) != 0) continue;
				TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_SectionReferenceColumn);
				if (!InQuery.SampleColumnSymbols(XY, MinZ, MakeArrayView(Reference, Depth), OutError)) return false;
				for (int32 Index = 0; Index < Depth; ++Index)
				{
					FVoxelBlockState Expected;
					const auto Actual = OutBlocks[InWindow.Index(FIntVector(X, Y, InWindow.Min.Z + Index))];
					if (!Config->ToRuntime(Reference[Index], Expected) || Actual != Expected)
					{
						OutError = FString::Printf(TEXT("Fine column mismatch at (%d,%d,%d): sampled=%u reference=%u"),
							XY.X, XY.Y, MinZ + Index, Actual.Pack(), Reference[Index]);
						return false;
					}
				}
			}
	}
#endif
	return true;
}

bool FVoxelGenerationPipeline::SampleColumn(
	const int32 InX,
	const int32 InY,
	FVoxelColumnSample& OutColumn,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (InX == MAX_int32 || InY == MAX_int32)
	{
		OutError = TEXT("Voxel column exceeds coordinate range");
		return false;
	}

	const FVoxelGenerationBounds Bounds {
		FIntVector(
			InX,
			InY,
			Config->Recipe->
				Settings.MinZ),
		FIntVector(
			InX + 1,
			InY + 1,
			Config->Recipe->
				Settings.MaxZ)
	};

	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);

	if (!FVoxelGenerationQuery::Create(
			Config,
			Cache,
			Query,
			OutError) ||
		!Query.PrepareColumns(
			Bounds,
			OutError,
			InCancel))
	{
		return false;
	}

	return Query.SampleColumn(
		InX,
		InY,
		OutColumn,
		OutError);
}

bool FVoxelGenerationPipeline::VisitNaturalEcologyOwners(const FVoxelGenerationBounds& InBounds,
	TConstArrayView<FIntVector> InPositions,
	TFunctionRef<bool(const FIntVector&, const FVoxelBlockState&, const FVoxelStableId&, EVoxelEcologySourceKind, FString&)> InVisit,
	FString& OutError, const TAtomic<bool>* InCancel) const
{
	if (!InBounds.IsValid() || !VoxelCoord::IsValid(InBounds.Min) ||
		!VoxelCoord::IsValid(InBounds.Max - FIntVector(1)))
	{
		OutError = TEXT("Invalid natural ecology ownership bounds");
		return false;
	}
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		if (int64(InBounds.Max[Axis]) - InBounds.Min[Axis] > VoxelBlock::Size)
		{
			OutError = TEXT("Natural ecology ownership query exceeds one section per axis");
			return false;
		}
	}
	for (const FIntVector& Position : InPositions)
	{
		if (!InBounds.Contains(Position))
		{
			OutError = TEXT("Natural ecology ownership position is outside the query bounds");
			return false;
		}
	}
	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);
	if (!FVoxelGenerationQuery::Create(Config, Cache, Query, OutError, !bRequirePlanPreflight,
		false, bRequirePlanPreflight) || !Query.Prepare(InBounds, OutError, InCancel)) return false;
	for (const FIntVector& Position : InPositions)
	{
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		uint32 Symbol = 0;
		FVoxelStableId Owner;
		EVoxelEcologySourceKind SourceKind = EVoxelEcologySourceKind::None;
		FVoxelBlockState Block;
		if (!Query.SampleEcologyOwner(Position, Symbol, Owner, OutError, &SourceKind) || !Config->ToRuntime(Symbol, Block))
		{
			if (OutError.IsEmpty()) OutError = TEXT("Natural ecology symbol is not registered");
			return false;
		}
		if (!InVisit(Position, Block, Owner, SourceKind, OutError)) return false;
	}
	OutError.Reset();
	return true;
}

bool FVoxelGenerationPipeline::ApplyOverlayWithWriteMask(const FIntVector& InSection,
	const FVoxelSectionWindow& InWindow, TArrayView<FVoxelBlockState> InOutBlocks,
	TArrayView<uint8> OutWritten, FString& OutError, const TAtomic<bool>* InCancel) const
{
	if (!InWindow.IsValid() || InOutBlocks.Num() != InWindow.Num() || OutWritten.Num() != InWindow.Num())
	{
		OutError = TEXT("Overlay write query requires exact section window buffers");
		return false;
	}
	FMemory::Memzero(OutWritten.GetData(), OutWritten.Num());
	if (!Overlay)
	{
		OutError.Reset();
		return true;
	}
	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	return Overlay->ApplySectionWindow(InSection, InWindow, InOutBlocks, OutError, InCancel, OutWritten);
}

bool FVoxelGenerationPipeline::EnumerateTrees(
	const FVoxelGenerationBounds& InBounds,
	TFunctionRef<void(const FIntVector&, int32, FVoxelStableId, const FVoxelColumnSample&)> InVisit,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		if (!InBounds.IsValid() || (InCancel && InCancel->Load()))
		{
			OutError = InBounds.IsValid() ? TEXT("Canceled") : TEXT("Invalid tree bounds");
			return false;
		}
		OutError.Reset();
		return true;
	}
	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);
	if (!FVoxelGenerationQuery::Create(Config, Cache, Query, OutError, false, bRequirePlanPreflight)) return false;
	bool bSampleFailed = false;
	FString FirstSampleError;
	auto SampleColumn = [&](const FIntVector& Position, FVoxelColumnSample& Column)
	{
		if (bSampleFailed) return false;
		FString SampleError;
		if (!Query.SampleEnvironmentColumn(Position.X, Position.Y, Column, SampleError, InCancel))
		{
			if (!bSampleFailed) FirstSampleError = MoveTemp(SampleError);
			bSampleFailed = true;
			return false;
		}
		return true;
	};
	auto SampleBase = [&](const FIntVector& Position, const FVoxelColumnSample& Column, uint32& Symbol)
	{
		if (InCancel && InCancel->Load())
		{
			bSampleFailed = true;
			FirstSampleError = TEXT("Canceled");
			return false;
		}
		Symbol = Position.Z <= Column.SurfaceZ ? Config->Recipe->Palette.Stone : Config->Recipe->Palette.Air;
		return true;
	};
	const FVoxelEcologyGenerator Ecology(Config->Recipe.ToSharedRef());
	int32 Candidates = 0;
	int32 Accepted = 0;
	Ecology.EnumerateTrees(InBounds, SampleColumn, SampleBase,
		[&](const FIntVector& Anchor, const int32 Height, const FVoxelStableId Id, const FVoxelColumnSample& Column)
		{
			InVisit(Anchor, Height, Id, Column);
		}, Candidates, Accepted, InCancel);
	if (bSampleFailed)
	{
		OutError = MoveTemp(FirstSampleError);
		return false;
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	OutError.Reset();
	return true;
}

bool FVoxelGenerationPipeline::SampleEnvironment(
	const int32 InX,
	const int32 InY,
	FVoxelEnvironmentSample& OutSample,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (InX == MAX_int32 || InY == MAX_int32)
	{
		OutError = TEXT("Voxel environment exceeds coordinate range");
		return false;
	}

	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);
	if (!FVoxelGenerationQuery::Create(Config, Cache, Query, OutError))
	{
		return false;
	}
	return Query.SampleEnvironmentColumn(
		InX, InY, OutSample.Column, OutError, InCancel);
}

bool FVoxelGenerationPipeline::TrySampleEnvironment(const FIntPoint& InCell, FVoxelEnvironmentSample& OutSample) const
{
	if (Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		if (!VoxelGeneration::IsWorldCell(InCell.X) || !VoxelGeneration::IsWorldCell(InCell.Y)) return false;
		OutSample.Column = Config->MakeSuperflatColumn();
		return true;
	}
	FVoxelNaturalColumnEntryPtr Entry;
	if (!Cache->FindNaturalColumn(InCell, Entry)) return false;
	OutSample.Column = Entry->Column;
	return true;
}

TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>
FVoxelGenerationPipeline::RetainHydrologyForPlanning(
	const FIntPoint& InCenter,
	const int32 InSampleRadiusCells, FString* OutError) const
{
	if (!RetentionResources || !RetentionConsumer.IsValid())
	{
		if (OutError) *OutError = TEXT("InvalidResource: planning retention requires original fact resources");
		return nullptr;
	}
	FVoxelGenerationConsumerKey FrozenConsumer;
	FString Error;
	if (!Cache->ResolveConsumer(FrozenConsumer, Error))
	{
		if (OutError) *OutError = MoveTemp(Error);
		return nullptr;
	}
	const FVoxelGenerationSettings& Settings = Config->Recipe->Settings;
	const int64 RegionSide = static_cast<int64>(FMath::Max(8, Settings.HydrologyRegionSide)) *
		FMath::Max(1, Settings.HydrologyCellSize);
	FVoxelGenerationCacheRetentionPoint Point;
	Point.Center = InCenter;
	Point.HydrologyRadiusCells = static_cast<int32>(FMath::Min<int64>(MAX_int32,
		static_cast<int64>(FMath::Max(0, InSampleRadiusCells)) + RegionSide));
	auto Consumer = RetentionConsumer;
	if (const auto* Stamp = FVoxelGenerationPlanningReadScope::GetTaskStamp(); Stamp &&
		Stamp->OwnerId.IsValid() && Stamp->OwnerIncarnation != 0 && Stamp->Token != 0)
	{
		if (Stamp->WorldEpoch != RetentionConsumer.WorldEpoch) return nullptr;
		Consumer = {EVoxelGenerationConsumerKind::WorldFact, Stamp->WorldEpoch, Stamp->OwnerId, Stamp->OwnerIncarnation,
			EVoxelGenerationSpatialKind::Section, Stamp->Section, Stamp->Section, Stamp->Token};
	}
	if (const auto* CapturedConsumer = FVoxelGenerationPlanningReadScope::GetConsumerKey())
	{
		if (!CapturedConsumer->IsValid() || CapturedConsumer->WorldEpoch != RetentionConsumer.WorldEpoch) return nullptr;
		// 重试使用原逻辑消费者，不能把本次任务 Token 的释放伪装成外部容量事件。
		Consumer = *CapturedConsumer;
	}
	if (const auto* ScopeConsumer = FVoxelGenerationConsumerScope::GetConsumerKey())
	{
		if (!ScopeConsumer->IsValid() || ScopeConsumer->WorldEpoch != RetentionConsumer.WorldEpoch ||
			(FVoxelGenerationPlanningReadScope::GetConsumerKey() && !(Consumer == *ScopeConsumer))) return nullptr;
		Consumer = *ScopeConsumer;
	}
	TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> Lease;
	const bool bRetained = Cache->RetainForTask(Point, RetentionResources.ToSharedRef(), Cache->GetResources() ? FrozenConsumer : Consumer, Lease, Error);
	if (OutError) *OutError = MoveTemp(Error);
	return bRetained ? Lease : nullptr;
}

bool FVoxelGenerationPipeline::SampleEnvironments(
	const FIntPoint& InOrigin,
	const int32 InWidth,
	const int32 InHeight,
	const int32 InStep,
	const TArrayView<FVoxelEnvironmentSample> OutSamples,
	FString& OutError,
	const TAtomic<bool>* InCancel,
	const bool bInUseColumnCache,
	const FVoxelTerrainResourceLease* InOutputLease) const
{
	FVoxelGenerationBounds Bounds;
	int32 Count = 0;
	if (!MakeColumnGridBounds(Config->Recipe->Settings, InOrigin,
		InWidth, InHeight, InStep, Bounds, Count, OutError))
	{
		return false;
	}
	if (OutSamples.Num() != Count)
	{
		OutError = TEXT("InvalidResource: environment sampling requires the complete caller-owned output span");
		return false;
	}

	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);
	if (!FVoxelGenerationQuery::Create(Config, Cache, Query, OutError,
			bInUseColumnCache, bRequirePlanPreflight, false, nullptr, InOutputLease) ||
		!Query.PrepareColumns(Bounds, OutError, InCancel))
	{
		return false;
	}

	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	if (!ResolveAllocation(Resources, Consumer, OutError))
	{
		return false;
	}
	uint64 RequiredInputBytes = Query.GetRequiredInputBytes();
	int32 RequiredLeaseCount = Query.GetRequiredInputLeaseCount();
	uint64 RequiredWorkingBytes = 0;
	if (!AddOutputRequirements(InOutputLease, RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes, OutError))
	{
		return false;
	}
	FVoxelGenerationWorkspace Workspace(Resources, Consumer,
		RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes);
	TArray<FVoxelEnvironmentSample> Samples;
	if (!Workspace.ReserveArray(Samples, Count, OutError))
	{
		return false;
	}
	Samples.SetNumUninitialized(Count);
	int32 Index = 0;
	for (int32 Y = 0; Y < InHeight; ++Y)
	{
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		for (int32 X = 0; X < InWidth; ++X)
		{
			const int32 WorldX = static_cast<int32>(
				static_cast<int64>(InOrigin.X) + static_cast<int64>(X) * InStep);
			const int32 WorldY = static_cast<int32>(
				static_cast<int64>(InOrigin.Y) + static_cast<int64>(Y) * InStep);
			if (!Query.SampleEnvironmentColumn(WorldX, WorldY,
				Samples[Index++].Column, OutError, InCancel))
			{
				return false;
			}
		}
	}

	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	CopyPipelineOutput(Samples, OutSamples);
	OutError.Reset();
	return true;
}

bool FVoxelGenerationPipeline::SampleEnvironmentColumns(
	const FIntPoint& InOrigin, const int32 InWidth, const int32 InHeight, const int32 InStep,
	const TArrayView<FVoxelColumnSample> OutColumns, FString& OutError,
	const TAtomic<bool>* InCancel, const bool bInUseColumnCache,
	const FVoxelTerrainResourceLease* InOutputLease) const
{
	return SampleColumnGrid(InOrigin, InWidth, InHeight, InStep, OutColumns, OutError,
		InCancel, bInUseColumnCache, InOutputLease, true);
}

bool FVoxelGenerationPipeline::SampleColumns(
	const FIntPoint& InOrigin,
	const int32 InWidth,
	const int32 InHeight,
	const int32 InStep,
	const TArrayView<FVoxelColumnSample> OutColumns,
	FString& OutError,
	const TAtomic<bool>* InCancel,
	const bool bInUseColumnCache,
	const FVoxelTerrainResourceLease* InOutputLease) const
{
	return SampleColumnGrid(InOrigin, InWidth, InHeight, InStep, OutColumns, OutError,
		InCancel, bInUseColumnCache, InOutputLease, false);
}

bool FVoxelGenerationPipeline::SampleColumnGrid(
	const FIntPoint& InOrigin, const int32 InWidth, const int32 InHeight, const int32 InStep,
	const TArrayView<FVoxelColumnSample> OutColumns, FString& OutError,
	const TAtomic<bool>* InCancel, const bool bInUseColumnCache,
	const FVoxelTerrainResourceLease* InOutputLease, const bool bInEnvironmentOnly) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_SampleColumns);
	TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_SampleEnvironmentColumns, bInEnvironmentOnly);

	FVoxelGenerationBounds Bounds;
	int32 Count = 0;
	if (!MakeColumnGridBounds(Config->Recipe->Settings, InOrigin,
		InWidth, InHeight, InStep, Bounds, Count, OutError))
	{
		return false;
	}
	if (OutColumns.Num() != Count)
	{
		OutError = TEXT("InvalidResource: column sampling requires the complete caller-owned output span");
		return false;
	}

	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	if (bInEnvironmentOnly && Config->TerrainType == EVoxelTerrainType::Superflat)
	{
		TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
		FVoxelGenerationConsumerKey Consumer;
		if (!ResolveAllocation(Resources, Consumer, OutError)) return false;
		uint64 RequiredInputBytes = GetRequiredInputBytes();
		int32 RequiredLeaseCount = GetRequiredInputLeaseCount();
		uint64 RequiredWorkingBytes = 0;
		if (!AddOutputRequirements(InOutputLease, RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes, OutError)) return false;
		const FVoxelColumnSample Column = Config->MakeSuperflatColumn();
		for (int32 Y = 0; Y < InHeight; ++Y)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Canceled");
				return false;
			}
			for (int32 X = 0; X < InWidth; ++X) OutColumns[X + Y * InWidth] = Column;
		}
		OutError.Reset();
		return true;
	}
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);

	if (!FVoxelGenerationQuery::Create(
			Config,
			Cache,
			Query,
			OutError,
			bInUseColumnCache,
			bRequirePlanPreflight,
			false,
			nullptr,
			InOutputLease) ||
		!Query.PrepareColumns(
			Bounds,
			OutError,
			InCancel))
	{
		return false;
	}

	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	if (!ResolveAllocation(Resources, Consumer, OutError))
	{
		return false;
	}
	uint64 RequiredInputBytes = Query.GetRequiredInputBytes();
	int32 RequiredLeaseCount = Query.GetRequiredInputLeaseCount();
	uint64 RequiredWorkingBytes = 0;
	if (!AddOutputRequirements(InOutputLease, RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes, OutError))
	{
		return false;
	}
	FVoxelGenerationWorkspace Workspace(Resources, Consumer,
		RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes);
	TArray<FVoxelColumnSample> Columns;
	TArrayView<FVoxelColumnSample> SampledColumns = OutColumns;
	if (!bInEnvironmentOnly)
	{
		if (!Workspace.ReserveArray(Columns, Count, OutError))
		{
			return false;
		}
		Columns.SetNumUninitialized(Count);
		SampledColumns = MakeArrayView(Columns);
	}

	int32 Index = 0;

	for (int32 Y = 0;
		Y < InHeight;
		++Y)
	{
		if (InCancel &&
			InCancel->Load())
		{
			OutError =
				TEXT("Canceled");

			return false;
		}

		for (int32 X = 0;
			X < InWidth;
			++X)
		{
			const int32 WorldX = static_cast<int32>(static_cast<int64>(InOrigin.X) + static_cast<int64>(X) * InStep);
			const int32 WorldY = static_cast<int32>(static_cast<int64>(InOrigin.Y) + static_cast<int64>(Y) * InStep);
			FVoxelColumnSample& Column = SampledColumns[Index++];
			if (!(bInEnvironmentOnly ? Query.SampleEnvironmentColumn(WorldX, WorldY, Column, OutError, InCancel) :
				Query.SampleColumn(WorldX, WorldY, Column, OutError)))
			{
				return false;
			}
		}
	}

	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	if (!bInEnvironmentOnly)
	{
		CopyPipelineOutput(Columns, OutColumns);
	}

	OutError.Reset();
	return true;
}

bool FVoxelGenerationPipeline::SampleBlock(
	const FIntVector& InPosition,
	FVoxelBlockState& OutState,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (!VoxelGeneration::IsWorldCell(InPosition.X) || !VoxelGeneration::IsWorldCell(InPosition.Y) ||
		!VoxelGeneration::IsWorldCell(InPosition.Z))
	{
		OutError = TEXT("Invalid block position outside world cell domain");
		return false;
	}
	FVoxelGenerationRequiredSourceScope RootSources(Cache->GetResources().Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationQuery Query;
	FVoxelGenerationRequiredSourceScope QuerySources(Cache->GetResources().Get(), &Query, EnumeratePipelineQuerySources);

	const FVoxelGenerationBounds Bounds {
		InPosition,
		InPosition +
			FIntVector(1)
	};

	if (!FVoxelGenerationQuery::Create(
			Config,
			Cache,
			Query,
			OutError) ||
		!Query.Prepare(
			Bounds,
			OutError,
			InCancel))
	{
		return false;
	}

	uint32 RecipeValue = 0;

	if (!Query.SampleSymbol(
			InPosition,
			RecipeValue,
			OutError) ||
		!Config->ToRuntime(
			RecipeValue,
			OutState))
	{
		if (OutError.IsEmpty())
		{
			OutError =
				TEXT("Voxel generation returned an invalid recipe symbol");
		}

		return false;
	}

	OutError.Reset();
	return true;
}

bool FVoxelGenerationPipeline::BuildCoarseOverlay(
	const FIntVector& InOrigin,
	const int32 InStep,
	const int32 InGridSide,
	FVoxelCoarseOverlayCapture& OutCells,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_BuildCoarseOverlay);

	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	if (!ResolveAllocation(Resources, Consumer, OutError)) return false;
	FVoxelGenerationRequiredSourceScope RootSources(Resources.Get(), this, EnumeratePipelineRootSources);
	FVoxelGenerationRequiredSourceScope OldOutputSources(Resources.Get(),
		OutCells.Lease && Resources && OutCells.Lease->IsOwnedBy(*Resources) ? OutCells.Lease.Get() : nullptr);
	if (Resources && OutCells.Lease && !(OutCells.Consumer == Consumer))
	{
		OutError = TEXT("InvalidConsumer: coarse overlay replacement requires its original consumer");
		return false;
	}
	if (Resources && VoxelGenerationAllocation::AllocatedBytes(OutCells.Cells) &&
		(!OutCells.Lease || !OutCells.Lease->IsOwnedBy(*Resources) ||
			OutCells.Lease->GetPool() != EVoxelTerrainResourcePool::Working ||
			OutCells.Lease->Bytes() != VoxelGenerationAllocation::AllocatedBytes(OutCells.Cells)))
	{
		OutError = TEXT("InvalidResource: coarse overlay replacement requires its original native map lease");
		return false;
	}
	uint64 RequiredInputBytes = GetRequiredInputBytes();
	int32 RequiredLeaseCount = GetRequiredInputLeaseCount();
	uint64 RequiredWorkingBytes = 0;
	if (!AddOutputRequirements(OutCells.Lease.Get(), RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes, OutError)) return false;
	FVoxelGenerationWorkspace Workspace(Resources, Consumer, RequiredInputBytes, RequiredLeaseCount, RequiredWorkingBytes);
	FVoxelCoarseOverlayCapture Candidate;
	if (Overlay)
	{
		if (!Overlay->BuildCoarse(InOrigin, InStep, InGridSide, Candidate.Cells, OutError, InCancel, &Workspace))
		{
			return false;
		}
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	Candidate.Lease = Workspace.TakeLease();
	Candidate.Consumer = Consumer;
	OutCells = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

void FVoxelGenerationPipeline::SetOverlayConsumerWakeCallback(TFunction<void(const FIntVector&)> InCallback) const
{
	if (Overlay)
	{
		Overlay->SetConsumerWakeCallback(MoveTemp(InCallback));
	}
}

#if WITH_DEV_AUTOMATION_TESTS
bool FVoxelGenerationPipeline::GenerateSection(
	const FIntVector& InSectionCoordinate,
	TArray<FVoxelBlockState>& OutBaseBlocks,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	if (!AllowLegacyPipelineArrayOutput(Cache, OutError))
	{
		return false;
	}
	TArray<FVoxelBlockState> Candidate;
	Candidate.SetNumUninitialized(VoxelBlock::Volume);
	if (!GenerateSection(InSectionCoordinate, MakeArrayView(Candidate), OutError, InCancel))
	{
		return false;
	}
	OutBaseBlocks = MoveTemp(Candidate);
	return true;
}

bool FVoxelGenerationPipeline::SampleEnvironments(
	const FIntPoint& InOrigin,
	const int32 InWidth,
	const int32 InHeight,
	const int32 InStep,
	TArray<FVoxelEnvironmentSample>& OutSamples,
	FString& OutError,
	const TAtomic<bool>* InCancel,
	const bool bInUseColumnCache) const
{
	if (!AllowLegacyPipelineArrayOutput(Cache, OutError))
	{
		return false;
	}
	FVoxelGenerationBounds Bounds;
	int32 Count = 0;
	if (!MakeColumnGridBounds(Config->Recipe->Settings, InOrigin,
		InWidth, InHeight, InStep, Bounds, Count, OutError))
	{
		return false;
	}
	TArray<FVoxelEnvironmentSample> Candidate;
	Candidate.SetNumUninitialized(Count);
	if (!SampleEnvironments(InOrigin, InWidth, InHeight, InStep,
		MakeArrayView(Candidate), OutError, InCancel, bInUseColumnCache))
	{
		return false;
	}
	OutSamples = MoveTemp(Candidate);
	return true;
}

bool FVoxelGenerationPipeline::SampleColumns(
	const FIntPoint& InOrigin,
	const int32 InWidth,
	const int32 InHeight,
	const int32 InStep,
	TArray<FVoxelColumnSample>& OutColumns,
	FString& OutError,
	const TAtomic<bool>* InCancel,
	const bool bInUseColumnCache) const
{
	if (!AllowLegacyPipelineArrayOutput(Cache, OutError))
	{
		return false;
	}
	FVoxelGenerationBounds Bounds;
	int32 Count = 0;
	if (!MakeColumnGridBounds(Config->Recipe->Settings, InOrigin,
		InWidth, InHeight, InStep, Bounds, Count, OutError))
	{
		return false;
	}
	TArray<FVoxelColumnSample> Candidate;
	Candidate.SetNumUninitialized(Count);
	if (!SampleColumns(InOrigin, InWidth, InHeight, InStep,
		MakeArrayView(Candidate), OutError, InCancel, bInUseColumnCache))
	{
		return false;
	}
	OutColumns = MoveTemp(Candidate);
	return true;
}

bool FVoxelGenerationPipeline::QueryReadyWaterfalls(
	const FIntPoint& InMin,
	const FIntPoint& InMax,
	TArray<FVoxelWaterfallSemantic>& OutWaterfalls,
	FString& OutError) const
{
	if (!AllowLegacyPipelineArrayOutput(Cache, OutError))
	{
		return false;
	}
	TArray<FVoxelWaterfallSemantic> Candidate;
	if (!QueryReadyWaterfalls(InMin, InMax,
		[&Candidate](const FVoxelWaterfallSemantic& InFall, const FVoxelGenerationWorkspace&, FString&)
		{
			Candidate.Add(InFall);
			return true;
		}, OutError))
	{
		return false;
	}
	OutWaterfalls = MoveTemp(Candidate);
	return true;
}

bool FVoxelGenerationPipeline::EnumerateCaveEntrances(
	const FIntPoint& InMin,
	const FIntPoint& InMax,
	TArray<FVoxelCaveEntrance>& OutEntrances,
	FString& OutError) const
{
	if (!AllowLegacyPipelineArrayOutput(Cache, OutError))
	{
		return false;
	}
	TArray<FVoxelCaveEntrance> Candidate;
	if (!EnumerateCaveEntrances(InMin, InMax,
		[&Candidate](const FVoxelCaveEntrance& InEntrance, const FVoxelGenerationWorkspace&, FString&)
		{
			Candidate.Add(InEntrance);
			return true;
		}, OutError))
	{
		return false;
	}
	OutEntrances = MoveTemp(Candidate);
	return true;
}
#endif
