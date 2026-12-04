#include "Voxel/Generation/VoxelGenerationPlanCache.h"

#include "Algo/AnyOf.h"
#include "HAL/PlatformProcess.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Misc/ScopeExit.h"
#include "Voxel/Generation/VoxelGenerationBinding.h"
#include "Voxel/Generation/Climate/VoxelClimateGenerator.h"
#include "Voxel/Generation/Terrain/VoxelTerrainGenerator.h"
#include "Voxel/Generation/Hydrology/VoxelHydrologyComponent.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationQuery.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"
#include "VoxelHydrologyWait.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Task/VoxelTerrainResources.h"

namespace
{
	struct FScheduledHydrologyGraphReads
	{
		const FVoxelGenerationPlanCache* Cache;
		const FVoxelHydrologyMacroInput::FRequestTile* Request;
	};

	// 只在同步组件调用栈中借用观察器，独立图任务及直接查询仍由原 gate 推进生产。
	thread_local const FScheduledHydrologyGraphReads* ScheduledHydrologyGraphReads = nullptr;

	bool TryGetHydrologyFaceKey(const FVoxelHydrologyRegionKey& InKey, const FIntPoint& InOffset, FVoxelHydrologyRegionKey& OutKey)
	{
		const int64 X = int64(InKey.Coordinate.X) + InOffset.X;
		const int64 Y = int64(InKey.Coordinate.Y) + InOffset.Y;
		if (X < MIN_int32 || X > MAX_int32 || Y < MIN_int32 || Y > MAX_int32) return false;
		OutKey.Coordinate = FIntPoint(int32(X), int32(Y));
		return true;
	}

	constexpr int32 GenerationPlanTileSide = 256;
	constexpr int32 LakeAnchorSide = 64;
	constexpr int32 MaximumControlEntries = 1 << 20;
	constexpr int32 MaximumRetiredEntriesPerGroup = 64;

	void EnumerateCacheRequiredSources(const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
	{
		const auto& Cache = *static_cast<const FVoxelGenerationPlanCache*>(InContext);
		uint64 Bytes;
		int32 Count;
		Cache.GetRequiredInputCapacity(Bytes, Count);
		if (Count) InVisit({&Cache, 0, EVoxelTerrainResourcePool::Input, Bytes, Count});
	}

	template<typename ValueType>
	using TRetiredCacheValues = TArray<TSharedPtr<const ValueType, ESPMode::ThreadSafe>,
		TFixedAllocator<MaximumRetiredEntriesPerGroup>>;

	// 七族原生正文共用原消费者的构建额度与发布后的稳定缓存租约。
	template<typename ValueType>
	struct TCacheBodyCapacity
	{
		static constexpr bool Enabled =
			std::is_same_v<ValueType, FVoxelBaseColumnEntry> ||
			std::is_same_v<ValueType, FVoxelNaturalColumnEntry> ||
			std::is_same_v<ValueType, FVoxelHydrologyPlan> ||
			std::is_same_v<ValueType, FVoxelCavePlan> ||
			std::is_same_v<ValueType, FVoxelFeaturePlan> ||
			std::is_same_v<ValueType, FVoxelStructurePlan> ||
			std::is_same_v<ValueType, FVoxelEcologyPlan>;

		static uint64 BackingBytes(const ValueType& InValue)
		{
			if constexpr (std::is_same_v<ValueType, FVoxelBaseColumnEntry> ||
				std::is_same_v<ValueType, FVoxelNaturalColumnEntry>)
			{
				// 列正文的所有字段内嵌，GetAllocatedBytes 含 root，不能重复加入。
				return 0;
			}
			else
			{
				return InValue.GetAllocatedBytes();
			}
		}
	};

	template<typename KeyType>
	FVoxelGenerationConsumerKey CacheBodyOwner(
		const FVoxelGenerationConsumerKey& InControlConsumer, const KeyType& InKey)
	{
		auto Consumer = InControlConsumer;
		if constexpr (std::is_same_v<KeyType, FIntPoint>)
		{
			Consumer.SpatialKind = EVoxelGenerationSpatialKind::Column;
			Consumer.Min = FIntVector(InKey.X, InKey.Y, 0);
		}
		else if constexpr (std::is_same_v<KeyType, FVoxelHydrologyNetworkKey>)
		{
			Consumer.SpatialKind = EVoxelGenerationSpatialKind::Section;
			Consumer.Min = FIntVector(InKey.Seed.X, InKey.Seed.Y, InKey.bEntireRegion ? 1 : 0);
		}
		else
		{
			// Region/Tile key 是元数据身份，不转换成 world cell。
			Consumer.SpatialKind = EVoxelGenerationSpatialKind::Section;
			if constexpr (std::is_same_v<KeyType, FVoxelGenerationTileKey>)
			{
				Consumer.Min = InKey.Coordinate;
			}
			else
			{
				Consumer.Min = FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0);
			}
		}
		Consumer.Max = Consumer.Min;
		return Consumer;
	}

	bool ResolveBuildConsumer(
		const FVoxelGenerationConsumerKey& InControlConsumer,
		FVoxelGenerationConsumerKey& OutConsumer,
		FString& OutError)
	{
		OutConsumer = InControlConsumer;
		if (const auto* Stamp = FVoxelGenerationPlanningReadScope::GetTaskStamp())
		{
			if (Stamp->WorldEpoch != InControlConsumer.WorldEpoch || !Stamp->OwnerId.IsValid() ||
				Stamp->OwnerIncarnation == 0 || Stamp->Token == 0)
			{
				OutError = TEXT("InvalidConsumer: generation cache task requires the original complete World identity");
				return false;
			}
			OutConsumer = {EVoxelGenerationConsumerKind::WorldFact, Stamp->WorldEpoch, Stamp->OwnerId,
				Stamp->OwnerIncarnation, EVoxelGenerationSpatialKind::Section, Stamp->Section, Stamp->Section, Stamp->Token};
		}
		const auto* ReadConsumer = FVoxelGenerationPlanningReadScope::GetConsumerKey();
		if (ReadConsumer)
		{
			if (!ReadConsumer->IsValid() || ReadConsumer->WorldEpoch != InControlConsumer.WorldEpoch)
			{
				OutError = TEXT("InvalidConsumer: generation cache logical consumer belongs to another World");
				return false;
			}
			OutConsumer = *ReadConsumer;
		}
		if (const auto* Consumer = FVoxelGenerationConsumerScope::GetConsumerKey())
		{
			if (!Consumer->IsValid() || Consumer->WorldEpoch != InControlConsumer.WorldEpoch ||
				(ReadConsumer && !(*Consumer == *ReadConsumer)))
			{
				OutError = TEXT("InvalidConsumer: generation cache scopes require the same original World consumer");
				return false;
			}
			OutConsumer = *Consumer;
		}
		return OutConsumer.IsValid();
	}

	int32 NextControlCapacity(const int32 InRequired, const int32 InCapacity)
	{
		return FMath::Min(MaximumControlEntries,
			FMath::Max(InRequired, FMath::Max(4, InCapacity * 2)));
	}

	bool AcquireHydrologyBody(const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
		const FVoxelGenerationConsumerKey& InConsumer, const uint64 InBytes,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& OutWorking,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& OutResident, FString& OutError)
	{
		if (!InResources)
		{
			return true;
		}
		FVoxelGenerationRequiredCapacity Required;
		if (!FVoxelGenerationRequiredSourceScope::Collect(*InResources, nullptr, Required, OutError))
		{
			return false;
		}
		const auto Limits = InResources->Snapshot().Limits;
		const uint64 WorkingSources = Required.Bytes[int32(EVoxelTerrainResourcePool::Working)];
		const uint64 ResidentSources = Required.Bytes[int32(EVoxelTerrainResourcePool::Resident)];
		const uint64 ResidentLimit = Limits.ResidentBytes - Limits.OverlapBytes;
		if (WorkingSources > Limits.WorkingBytes || InBytes > Limits.WorkingBytes - WorkingSources ||
			ResidentSources > ResidentLimit || InBytes > ResidentLimit - ResidentSources)
		{
			OutError = TEXT("Oversized: hydrology owner and required pool sources");
			return false;
		}
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Working;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Resident;
		const auto WorkingAdmission = InResources->TryAcquire(InConsumer, EVoxelTerrainResourcePool::Working, InBytes, Working,
			0, Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
		const auto ResidentAdmission = WorkingAdmission == EVoxelTerrainResourceAdmission::Granted ?
			InResources->TryAcquire(InConsumer, EVoxelTerrainResourcePool::Resident, InBytes, Resident,
				0, Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount + 1) : WorkingAdmission;
		if (WorkingAdmission != EVoxelTerrainResourceAdmission::Granted || ResidentAdmission != EVoxelTerrainResourceAdmission::Granted)
		{
			OutError = WorkingAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked || ResidentAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked ?
				TEXT("CapacityBlocked: hydrology owner and resident reservation") : TEXT("CapacityUnachievable: hydrology owner and original sources");
			return false;
		}
		OutWorking = MoveTemp(Working);
		OutResident = MoveTemp(Resident);
		return true;
	}

	template<typename KeyType, typename ValueType, typename CapacityType>
	bool PrepareControlMap(
		TMap<KeyType, ValueType>& InMap,
		const int32 InRequired,
		int32& InCapacity,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InLease,
		CapacityType& InControlCapacity,
		const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
		const FVoxelGenerationConsumerKey& InControlConsumer,
		FString& OutError)
	{
		if (InRequired <= InCapacity)
		{
			return true;
		}
		const int32 Capacity = NextControlCapacity(InRequired, InCapacity);
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		if (InResources)
		{
			FVoxelGenerationRequiredCapacity Sources;
			if (!FVoxelGenerationRequiredSourceScope::Collect(*InResources, nullptr, Sources, OutError)) return false;
			const auto Admission = InResources->TryAcquire(InControlConsumer, EVoxelTerrainResourcePool::Input,
				VoxelGenerationAllocation::Private::SetReserveBytes<TPair<KeyType, ValueType>>(InMap, Capacity), Lease,
				0, Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Sources.LeaseCount);
			if (Admission != EVoxelTerrainResourceAdmission::Granted)
			{
				OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
					? TEXT("CapacityUnachievable: generation cache control map and original sources")
					: TEXT("CapacityBlocked: generation cache control map");
				return false;
			}
		}
		// 原 backing 租约仍在，完整新 backing 在 Reserve 前覆盖重分配峰值。
		InMap.Reserve(Capacity);
		if (Lease)
		{
			check(VoxelGenerationAllocation::AllocatedBytes(InMap) <= Lease->Bytes());
			const bool bResized = Lease->Resize(VoxelGenerationAllocation::AllocatedBytes(InMap));
			check(bResized);
		}
		InControlCapacity.Replace(InLease.Get(), Lease.Get());
		InLease = MoveTemp(Lease);
		InCapacity = Capacity;
		return true;
	}

	template<typename KeyType, typename CapacityType>
	bool PrepareControlKeys(
		TArray<KeyType>& InKeys,
		const int32 InRequired,
		int32& InCapacity,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InLease,
		CapacityType& InControlCapacity,
		const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
		const FVoxelGenerationConsumerKey& InControlConsumer,
		FString& OutError)
	{
		if (InRequired <= InCapacity)
		{
			return true;
		}
		const int32 Capacity = NextControlCapacity(InRequired, InCapacity);
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		if (InResources)
		{
			FVoxelGenerationRequiredCapacity Sources;
			if (!FVoxelGenerationRequiredSourceScope::Collect(*InResources, nullptr, Sources, OutError)) return false;
			const auto Admission = InResources->TryAcquire(InControlConsumer, EVoxelTerrainResourcePool::Input,
				VoxelGenerationAllocation::Private::ArrayReserveBytes<KeyType, FDefaultAllocator>(Capacity), Lease,
				0, Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Sources.LeaseCount);
			if (Admission != EVoxelTerrainResourceAdmission::Granted)
			{
				OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
					? TEXT("CapacityUnachievable: generation cache control keys and original sources")
					: TEXT("CapacityBlocked: generation cache control keys");
				return false;
			}
		}
		InKeys.Reserve(Capacity);
		if (Lease)
		{
			check(VoxelGenerationAllocation::AllocatedBytes(InKeys) <= Lease->Bytes());
			const bool bResized = Lease->Resize(VoxelGenerationAllocation::AllocatedBytes(InKeys));
			check(bResized);
		}
		InControlCapacity.Replace(InLease.Get(), Lease.Get());
		InLease = MoveTemp(Lease);
		InCapacity = Capacity;
		return true;
	}

	template<typename KeyType, typename ValueType, typename BuildGateType, typename BackingType, typename CapacityType>
	bool PrepareControlStorage(
		TMap<KeyType, TSharedPtr<const ValueType, ESPMode::ThreadSafe>>& InValues,
		TMap<KeyType, TSharedPtr<BuildGateType, ESPMode::ThreadSafe>>& InBuilds,
		TArray<KeyType>& InKeys,
		BackingType& InBacking,
		CapacityType& InControlCapacity,
		const int32 InAdditionalValues,
		const int32 InAdditionalBuilds,
		const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
		const FVoxelGenerationConsumerKey& InControlConsumer,
		FString& OutError)
	{
		const int64 ValuesRequired = static_cast<int64>(InValues.Num()) + InBuilds.Num() + InAdditionalValues;
		const int64 KeysRequired = static_cast<int64>(InKeys.Num()) + InBuilds.Num() + InAdditionalValues;
		const int64 BuildsRequired = static_cast<int64>(InBuilds.Num()) + InAdditionalBuilds;
		if (ValuesRequired > MaximumControlEntries || KeysRequired > MaximumControlEntries || BuildsRequired > MaximumControlEntries)
		{
			OutError = TEXT("Oversized: generation cache control entries");
			return false;
		}
		// 预留所有在途 gate 的发布槽，成功完成不会再增长 values 或 keys。
		return PrepareControlMap(InValues, int32(ValuesRequired), InBacking.ValuesCapacity, InBacking.ValuesLease, InControlCapacity,
			InResources, InControlConsumer, OutError) &&
			PrepareControlKeys(InKeys, int32(KeysRequired), InBacking.KeysCapacity, InBacking.KeysLease, InControlCapacity,
				InResources, InControlConsumer, OutError) &&
			PrepareControlMap(InBuilds, int32(BuildsRequired), InBacking.BuildsCapacity, InBacking.BuildsLease, InControlCapacity,
				InResources, InControlConsumer, OutError);
	}

	bool TryTileRetentionPosition(
		const FIntVector& InCoordinate,
		const int32 InSide,
		const bool bInUseCenter,
		FInt64Vector2& OutPosition)
	{
		const FInt64Vector Origin(
			static_cast<int64>(InCoordinate.X) * InSide,
			static_cast<int64>(InCoordinate.Y) * InSide,
			static_cast<int64>(InCoordinate.Z) * InSide);
		FVoxelGenerationBounds Bounds;
		if (!VoxelGeneration::ClipWorldBounds(
			Origin,
			FInt64Vector(Origin.X + InSide, Origin.Y + InSide, Origin.Z + InSide),
			Bounds))
		{
			return false;
		}

		// 完整 lattice 的元数据代表点允许域外；交集只验 key，不改变其中心或身份。
		OutPosition = FInt64Vector2(
			Origin.X + (bInUseCenter ? InSide / 2 : 0),
			Origin.Y + (bInUseCenter ? InSide / 2 : 0));
		return true;
	}

	bool TryHydrologyRetentionPosition(
		const FVoxelHydrologyRegionKey& InKey,
		const int32 InRegionSide,
		const int32 InCellSize,
		FInt64Vector2& OutPosition)
	{
		const int64 RegionSide = FMath::Max(1, InRegionSide);
		const int32 CellSize = FMath::Max(1, InCellSize);
		const int64 CellMin = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, CellSize);
		const int64 CellMax = VoxelGeneration::FloorDivideWide(
			VoxelGeneration::WorldCellMaxExclusive - 1, CellSize) + 1;
		const auto ClipAxis = [RegionSide, CellSize, CellMin, CellMax](
			const int32 InCoordinate, int64& OutCenter)
		{
			// 两因子乘积在 int64 内；先验 logical 交集再乘 CellSize，非法 key 不计算第三因子。
			const int64 Origin = static_cast<int64>(InCoordinate) * RegionSide;
			const int64 MinCell = FMath::Max(Origin, CellMin);
			const int64 MaxCell = FMath::Min(Origin + RegionSide, CellMax);
			if (MinCell >= MaxCell)
			{
				return false;
			}
			// 保留原完整 region 中心语义；此元数据不用于采样或转换成 world cell。
			OutCenter = Origin * CellSize + (RegionSide * CellSize) / 2;
			return true;
		};

		FInt64Vector2 Center;
		if (!ClipAxis(InKey.Coordinate.X, Center.X) || !ClipAxis(InKey.Coordinate.Y, Center.Y))
		{
			return false;
		}
		OutPosition = Center;
		return true;
	}

	template<typename KeyType, typename ValueType>
	using TConstCachePtr =
		TSharedPtr<
			const ValueType,
			ESPMode::ThreadSafe>;

	// 调用方持有原 shard 写锁；每个门闩的正文与错误只能完成一次。
	template<typename BuildGateType>
	bool CompleteBuildGate(
		BuildGateType& InGate,
		const TSharedPtr<const void, ESPMode::ThreadSafe>& InResult,
		const FString& InError)
	{
		if (InGate.bCompleted)
		{
			return false;
		}

		InGate.Result = InResult;
		InGate.bSuccess = InResult.IsValid();
		FCString::Strncpy(InGate.Error, InGate.bSuccess ? TEXT("") : *InError, UE_ARRAY_COUNT(InGate.Error));
		InGate.bCompleted = true;
		++InGate.HydrologyAvailability;
		return true;
	}

	template<typename KeyType, typename ValueType, typename BuildGateType, typename BackingType, typename CapacityType>
	bool GetOrBuildValue(
		FRWLock& InLock,
		TMap<KeyType, TConstCachePtr<KeyType, ValueType>>& InValues,
		TMap<KeyType, TSharedPtr<BuildGateType, ESPMode::ThreadSafe>>& InBuilds,
		TArray<KeyType>& InKeys,
		BackingType& InBacking,
		CapacityType& InControlCapacity,
		const FVoxelGenerationPlanCache& InCache,
		const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
		const FVoxelGenerationConsumerKey& InControlConsumer,
		const KeyType& InKey,
		TFunctionRef<bool(ValueType&, FString&)> InBuild,
		TConstCachePtr<KeyType, ValueType>& OutValue,
		FString& OutError,
		const TAtomic<bool>* InCancel,
		const bool bInAllowGameThreadBuilds,
		const bool bInAllowWorkerWait,
		TFunctionRef<void(uint64)> InRecordWait,
		TFunction<void(bool)> InRecordLookup = {},
		const bool bInObserveHydrologyBuild = false,
		const TAtomic<bool>* InBatchCancel = nullptr)
	{
		const auto IsCanceled = [InCancel, InBatchCancel]
		{
			return (InCancel && InCancel->Load()) || (InBatchCancel && InBatchCancel->Load());
		};
		struct FOutputSource
		{
			const TConstCachePtr<KeyType, ValueType>& Value;
			const FVoxelTerrainResources* Resources;
		};
		const FOutputSource OutputSource{OutValue, InResources.Get()};
		FVoxelGenerationRequiredSourceScope OutputSources(InResources.Get(), &OutputSource,
			[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
			{
				const auto& Source = *static_cast<const FOutputSource*>(InContext);
				const auto& Value = Source.Value;
				if (Value && Value->ResourceLease && Source.Resources && Value->ResourceLease->IsOwnedBy(*Source.Resources))
				{
					if constexpr (std::is_same_v<ValueType, FVoxelHydrologyPlan>)
					{
						Value->VisitHydrologyLeases([&](const FVoxelTerrainResourceLease* InLease)
						{
							FVoxelGenerationRequiredSourceScope::VisitLease(InLease, InVisit);
						});
					}
					else FVoxelGenerationRequiredSourceScope::VisitLease(Value->ResourceLease.Get(), InVisit);
				}
			});
		FVoxelGenerationRequiredSourceScope CacheSources(InResources.Get(), &InCache,
			[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
			{
				const auto& Cache = *static_cast<const FVoxelGenerationPlanCache*>(InContext);
				uint64 Bytes;
				int32 Count;
				Cache.GetRequiredInputCapacity(Bytes, Count);
				if (Count) InVisit({&Cache, 0, EVoxelTerrainResourcePool::Input, Bytes, Count});
			});
		FVoxelGenerationConsumerKey BuildConsumer;
		if (InResources && !ResolveBuildConsumer(InControlConsumer, BuildConsumer, OutError))
		{
			return false;
		}
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> BodyLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResidentReservation;
		TConstCachePtr<KeyType, ValueType> ReadyValue;
		{
			FReadScopeLock Scope(InLock);

			if (const TConstCachePtr<KeyType, ValueType>* Found =
				InValues.Find(InKey))
			{
				ReadyValue = *Found;
			}
		}
		if (ReadyValue)
		{
			OutValue = MoveTemp(ReadyValue);
			OutError.Reset();
			if (InRecordLookup) InRecordLookup(true);
			return true;
		}
		if (InRecordLookup) InRecordLookup(false);

		// 运行时主线程只读取已发布值，冷查询不得创建构建门闩或执行构建器。
		if (!bInAllowGameThreadBuilds && IsInGameThread())
		{
			OutError = TEXT("DependencyNotReady: voxel generation cache key is not published");
			return false;
		}

		TSharedPtr<BuildGateType, ESPMode::ThreadSafe> Gate;
		bool bOwner = false;

		{
			FWriteScopeLock Scope(InLock);

			if (const TConstCachePtr<KeyType, ValueType>* Found =
				InValues.Find(InKey))
			{
				ReadyValue = *Found;
			}
			else if (TSharedPtr<BuildGateType, ESPMode::ThreadSafe>* Existing =
				InBuilds.Find(InKey))
			{
				Gate = *Existing;
			}
			else
			{
				if (!PrepareControlStorage(InValues, InBuilds, InKeys, InBacking, InControlCapacity, 1, 1,
					InResources, InControlConsumer, OutError))
				{
					return false;
				}
				TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> GateLease;
				FVoxelGenerationRequiredCapacity Sources;
				if (InResources && !FVoxelGenerationRequiredSourceScope::Collect(*InResources, nullptr, Sources, OutError)) return false;
				const auto GateAdmission = InResources ? InResources->TryAcquire(BuildConsumer, EVoxelTerrainResourcePool::Input,
					VoxelBoundedAllocation::WorkerSharedBytes<BuildGateType>(), GateLease, 0,
					Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Sources.LeaseCount) : EVoxelTerrainResourceAdmission::Granted;
				if (GateAdmission != EVoxelTerrainResourceAdmission::Granted)
				{
					OutError = GateAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable
						? TEXT("CapacityUnachievable: generation cache build gate and original sources")
						: TEXT("CapacityBlocked: generation cache build gate");
					return false;
				}
				FVoxelGenerationRequiredSourceScope GateSources(InResources.Get(), GateLease.Get());
				if constexpr (TCacheBodyCapacity<ValueType>::Enabled)
				{
					const uint64 BodyBytes = VoxelBoundedAllocation::WorkerSharedBytes<const ValueType>();
					if (InResources)
					{
						if (!FVoxelGenerationRequiredSourceScope::Collect(*InResources, nullptr, Sources, OutError)) return false;
						const auto Limits = InResources->Snapshot().Limits;
						const uint64 Working = Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Working)];
						const uint64 Resident = Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Resident)];
						if (Working > Limits.WorkingBytes || BodyBytes > Limits.WorkingBytes - Working ||
							Resident > Limits.ResidentBytes - Limits.OverlapBytes ||
							BodyBytes > Limits.ResidentBytes - Limits.OverlapBytes - Resident)
						{
							OutError = TEXT("Oversized: generation cache native body and original sources exceed pool limit");
							return false;
						}
						const auto WorkingAdmission = InResources->TryAcquire(BuildConsumer, EVoxelTerrainResourcePool::Working,
							BodyBytes, BodyLease, 0, Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Sources.LeaseCount);
						const auto ResidentAdmission = WorkingAdmission == EVoxelTerrainResourceAdmission::Granted
							? InResources->TryAcquire(BuildConsumer, EVoxelTerrainResourcePool::Resident, BodyBytes, ResidentReservation,
								0, Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Sources.LeaseCount + 1)
							: WorkingAdmission;
						if (WorkingAdmission != EVoxelTerrainResourceAdmission::Granted || ResidentAdmission != EVoxelTerrainResourceAdmission::Granted)
						{
							OutError = WorkingAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ||
								ResidentAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable
								? TEXT("CapacityUnachievable: generation cache native body and original sources")
								: TEXT("CapacityBlocked: generation cache native body");
							return false;
						}
					}
				}
				Gate = GateLease ? VoxelBoundedAllocation::MakeWorkerShared<BuildGateType>(GateLease) :
					MakeShared<BuildGateType, ESPMode::ThreadSafe>();

				InBuilds.Add(
					InKey,
					Gate);

				bOwner = true;
			}
		}
		if (ReadyValue)
		{
			OutValue = MoveTemp(ReadyValue);
			OutError.Reset();
			return true;
		}
		if (!Gate)
		{
			OutError = TEXT("Voxel generation cache contains an invalid published value");
			return false;
		}
		const FVoxelGenerationRequiredSource GateSource{Gate.Get(), 0, EVoxelTerrainResourcePool::Input,
			VoxelBoundedAllocation::WorkerSharedBytes<BuildGateType>()};
		FVoxelGenerationRequiredSourceScope ActiveGateSource(InResources.Get(), &GateSource,
			[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
			{
				InVisit(*static_cast<const FVoxelGenerationRequiredSource*>(InContext));
			});

		if (!bOwner)
		{
			if (bInObserveHydrologyBuild && !IsInGameThread() && !bInAllowWorkerWait)
			{
				FReadScopeLock Scope(InLock);
				if (!Gate->bCompleted)
				{
					FVoxelHydrologyWaitScope::Observe(EVoxelHydrologyProducer::Topology,
						TSharedPtr<const TAtomic<uint64>, ESPMode::ThreadSafe>(Gate, &Gate->HydrologyAvailability));
					OutError = TEXT("Yielded: waiting for the topology producer");
					return false;
				}
				if (!Gate->bSuccess)
				{
					OutError = Gate->Error;
					return false;
				}
				OutValue = StaticCastSharedPtr<const ValueType>(Gate->Result);
				OutError.Reset();
				return true;
			}
			if (!bInAllowWorkerWait || IsInGameThread())
			{
				OutError = TEXT("DependencyNotReady: voxel generation cache key is building");
				return false;
			}
			const double WaitStart =
				FPlatformTime::Seconds();

			for (;;)
			{
				bool bCompleted = false;
				{
					FReadScopeLock Scope(InLock);
					bCompleted = Gate->bCompleted;
				}
				if (bCompleted)
				{
					break;
				}
				if (IsCanceled())
				{
					OutError =
						TEXT("Canceled");

					return false;
				}
				// 仅 tooling 允许 worker 轮询；gate 不拥有未知平台事件分配。
				FPlatformProcess::Sleep(0.002f);
			}

			const uint64 WaitMicroseconds =
				static_cast<uint64>(
					FMath::Max(
						0.0,
						(FPlatformTime::Seconds() -
							WaitStart) *
							1000000.0));

			InRecordWait(
				WaitMicroseconds);

			{
				FReadScopeLock Scope(InLock);
				if (IsCanceled())
				{
					OutError = TEXT("Canceled");
					return false;
				}
				if (!Gate->bCompleted || !Gate->bSuccess)
				{
					OutError = Gate->Error;
					return false;
				}
				// 读取原门闩持有的正文，Reset 后的新同 key 不属于本次等待。
				ReadyValue = StaticCastSharedPtr<const ValueType>(Gate->Result);
			}
			if (ReadyValue)
			{
				OutValue = MoveTemp(ReadyValue);
				OutError.Reset();
				return true;
			}

			OutError =
				TEXT(
					"Voxel generation cache build completed without publishing a value");

			return false;
		}

		// scope 与原租约先声明；失败正文先释放 native backing，随后才退出上下文与授额。
		TOptional<FVoxelGenerationAllocationScope> AllocationScope;
		if constexpr (TCacheBodyCapacity<ValueType>::Enabled)
		{
			AllocationScope.Emplace(InResources, BuildConsumer, BodyLease, ResidentReservation,
				VoxelBoundedAllocation::WorkerSharedBytes<const ValueType>());
		}
		ValueType LocalValue;
		FString BuildError;

		bool bSuccess =
			!IsCanceled() &&
			InBuild(
				LocalValue,
				BuildError);
		if constexpr (TCacheBodyCapacity<ValueType>::Enabled)
		{
			if (!AllocationScope->Check(BuildError))
			{
				bSuccess = false;
			}
			else if (bSuccess)
			{
				bSuccess = AllocationScope->ValidateRetainedBytes(TCacheBodyCapacity<ValueType>::BackingBytes(LocalValue), BuildError);
			}
		}

		TConstCachePtr<KeyType, ValueType> BuiltValue;

		if (bSuccess && !IsCanceled())
		{
			LocalValue.ResourceLease = BodyLease;
			BuiltValue = BodyLease ? VoxelBoundedAllocation::MakeWorkerShared<const ValueType>(BodyLease, MoveTemp(LocalValue)) :
				MakeShared<const ValueType, ESPMode::ThreadSafe>(MoveTemp(LocalValue));
		}

		FString ResultError;
		{
			FWriteScopeLock Scope(
				InLock);

			// builder 返回 true 仍可能已经撤销；发布前在原锁内重新验收。
			const bool bCanceled = IsCanceled();
			const TSharedPtr<BuildGateType, ESPMode::ThreadSafe>* Current =
				InBuilds.Find(InKey);
			if (Current && *Current == Gate && !Gate->bCompleted)
			{
				if (bCanceled)
				{
					BuildError = TEXT("Canceled");
				}
				else if (const TConstCachePtr<KeyType, ValueType>* Published = InValues.Find(InKey))
				{
					// 同 key 的已发布 immutable 优先，旧 owner 不得覆盖。
					ReadyValue = *Published;
				}
				else if (BuiltValue)
				{
					bool bCanPublish = true;
					if constexpr (TCacheBodyCapacity<ValueType>::Enabled)
					{
						if (BodyLease)
						{
							const auto CacheOwner = CacheBodyOwner(InControlConsumer, InKey);
							bCanPublish = BodyLease->CommitReservation(ResidentReservation.ToSharedRef(), CacheOwner);
							if (!bCanPublish) BuildError = TEXT("CapacityBlocked: generation cache native body publication");
						}
					}
					if (bCanPublish)
					{
						check(InValues.Num() < InBacking.ValuesCapacity);
						check(InKeys.Num() < InBacking.KeysCapacity);
						InValues.Add(InKey, BuiltValue);
						InKeys.Add(InKey);
						if (BodyLease) BodyLease->MarkPublished();
						ReadyValue = BuiltValue;
					}
				}

				if (!ReadyValue && BuildError.IsEmpty())
				{
					BuildError = TEXT("Voxel generation cache build failed");
				}
				CompleteBuildGate(*Gate, ReadyValue, BuildError);
				InBuilds.Remove(InKey);
			}

			if (bCanceled)
			{
				ReadyValue.Reset();
				ResultError = TEXT("Canceled");
			}
			else if (Gate->bCompleted)
			{
				ReadyValue = StaticCastSharedPtr<const ValueType>(Gate->Result);
				ResultError = Gate->Error;
			}
			else
			{
				ResultError = TEXT("DependencyNotReady: voxel generation cache build gate was replaced");
			}
		}

		if (!ReadyValue)
		{
			OutError = MoveTemp(ResultError);
			return false;
		}

		OutValue =
			MoveTemp(
				ReadyValue);

		OutError.Reset();
		return true;
	}

	template<typename KeyType, typename ValueType, typename BuildGateType, typename BackingType, typename CapacityType>
	bool StoreValue(
		FRWLock& InLock,
		TMap<KeyType, TConstCachePtr<KeyType, ValueType>>& InValues,
		TMap<KeyType, TSharedPtr<BuildGateType, ESPMode::ThreadSafe>>& InBuilds,
		TArray<KeyType>& InKeys,
		BackingType& InBacking,
		CapacityType& InControlCapacity,
		const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
		const FVoxelGenerationConsumerKey& InControlConsumer,
		const KeyType& InKey,
		TConstCachePtr<KeyType, ValueType> InValue,
		FString& OutError)
	{
		if (!InValue)
		{
			OutError = TEXT("InvalidValue: generation cache Store requires an immutable body");
			return false;
		}
		FVoxelGenerationConsumerKey Consumer;
		if (InResources && !ResolveBuildConsumer(InControlConsumer, Consumer, OutError)) return false;

		TSharedPtr<BuildGateType, ESPMode::ThreadSafe> Gate;
		{
			FWriteScopeLock Scope(InLock);
			if (const TConstCachePtr<KeyType, ValueType>* Published = InValues.Find(InKey))
			{
				// 已发布的同 key 正文不更换，传入引用也在锁外退出。
				if (const TSharedPtr<BuildGateType, ESPMode::ThreadSafe>* Existing = InBuilds.Find(InKey))
				{
					Gate = *Existing;
					CompleteBuildGate(*Gate, *Published, FString());
					InBuilds.Remove(InKey);
				}
			}
			else
			{
				if (InResources)
				{
					OutError = TEXT("InvalidResource: generation cache Store cannot prove the original native body lease");
					return false;
				}
				const int32 Additional = InBuilds.Contains(InKey) ? 0 : 1;
				if (!PrepareControlStorage(InValues, InBuilds, InKeys, InBacking, InControlCapacity, Additional, 0,
					InResources, InControlConsumer, OutError))
				{
					return false;
				}
				check(InValues.Num() < InBacking.ValuesCapacity);
				check(InKeys.Num() < InBacking.KeysCapacity);
				InValues.Add(InKey, InValue);
				InKeys.Add(InKey);
				if (const TSharedPtr<BuildGateType, ESPMode::ThreadSafe>* Existing = InBuilds.Find(InKey))
				{
					Gate = *Existing;
					CompleteBuildGate(*Gate, InValue, FString());
					InBuilds.Remove(InKey);
				}
			}
		}
		OutError.Reset();
		return true;
	}

	template<typename KeyType, typename BuildGateType>
	void CancelBuildGates(TMap<KeyType, TSharedPtr<BuildGateType, ESPMode::ThreadSafe>>& InBuilds)
	{
		for (auto& Pair : InBuilds)
		{
			CompleteBuildGate(*Pair.Value, nullptr, TEXT("DependencyNotReady: voxel generation cache reset during build"));
		}
	}

	template<typename KeyType, typename ValueType, typename KeepPredicate>
	bool TrimMapBudgeted(
		TMap<KeyType, TSharedPtr<const ValueType, ESPMode::ThreadSafe>>& InValues,
		TArray<KeyType>& InKeys,
		int32& InOutCursor,
		int32& InOutBudget,
		TRetiredCacheValues<ValueType>& OutRetired,
		TAtomic<uint64>* AvailabilityRevision,
		KeepPredicate&& InKeep,
		const bool bRetireUnreferenced = false)
	{
		while (InOutBudget > 0 &&
			!InKeys.IsEmpty())
		{
			if (OutRetired.Num() == MaximumRetiredEntriesPerGroup)
			{
				return false;
			}
			InOutCursor =
				FMath::Clamp(
					InOutCursor,
					0,
					InKeys.Num() - 1);

			const KeyType Key =
				InKeys[
					InOutCursor];

			--InOutBudget;

			if (!InValues.Contains(Key))
			{
				InKeys.RemoveAtSwap(
					InOutCursor,
					1,
					EAllowShrinking::No);

				if (InKeys.IsEmpty())
				{
					InOutCursor = 0;
				}

				continue;
			}

			if (!InKeep(Key) || (bRetireUnreferenced && InValues.FindChecked(Key).IsUnique()))
			{
				if (TSharedPtr<const ValueType, ESPMode::ThreadSafe>* Retired =
					InValues.Find(Key))
				{
					if (AvailabilityRevision)
					{
						check(AvailabilityRevision->Load() != MAX_uint64);
						++(*AvailabilityRevision);
					}
					/**
					 * 把最后一个 shared ref Move 到锁外释放。
					 * 避免大型 plan/array 在 shard lock 内析构。
					 */
					OutRetired.Add(
						MoveTemp(*Retired));
				}

				InValues.Remove(
					Key);

				InKeys.RemoveAtSwap(
					InOutCursor,
					1,
					EAllowShrinking::No);

				if (InKeys.IsEmpty())
				{
					InOutCursor = 0;
				}

				continue;
			}

			InOutCursor =
				(InOutCursor + 1) %
				InKeys.Num();
		}
		return true;
	}
}

struct FVoxelGenerationPlanCache::FHydrologyRegionOwner
{
	FHydrologyRegionOwner(TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
		TSharedRef<const FVoxelClimateGenerator, ESPMode::ThreadSafe> InClimate,
		TSharedRef<const FVoxelTerrainGenerator, ESPMode::ThreadSafe> InTerrain,
		const FVoxelHydrologyRegionKey& InKey, const FVoxelGenerationConsumerKey& InConsumer,
		uint64 InGeneration)
		: Config(InConfig), Climate(InClimate), Terrain(InTerrain), Consumer(InConsumer), Generation(InGeneration)
	{
		Plan.Key = InKey;
		LastDiagnosticSeconds = FPlatformTime::Seconds();
	}
	~FHydrologyRegionOwner()
	{
	}

	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> BodyLease;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResidentReservation;
	TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config;
	TSharedPtr<const FVoxelClimateGenerator, ESPMode::ThreadSafe> Climate;
	TSharedPtr<const FVoxelTerrainGenerator, ESPMode::ThreadSafe> Terrain;
	FVoxelGenerationConsumerKey Consumer;
	uint64 Generation = 0;
    double BuildMilliseconds = 0.0;
	FIntPoint FirstRegion = FIntPoint::ZeroValue;
	int32 RegionRows = 0;
	int32 RegionCount = 0;
	TArray<FVoxelHydrologyRegionKey> MissingTiles;
	struct FTopologyRead
	{
		FVoxelHydrologyPlanPtr Plan;
		bool bRead = false;
	};
	TMap<FVoxelHydrologyRegionKey, FTopologyRead> Tiles;
	uint64 TopologyAttempts = 0;
	uint64 TopologyHits = 0;
#if !UE_BUILD_SHIPPING
	uint64 TopologyBorrowReads = 0;
#endif
	double LastDiagnosticSeconds = 0.0;
	FVoxelHydrologyPlan Plan;
	int32 MissingIndex = 0;
	int32 RegionIndex = 0;
	int32 TileCapacity = 0;
	TAtomic<bool> bCanceled{false};
	bool bTopologyReady = false;
	bool bRegionRangeReady = false;
	bool bReady = false;

	void BeginTileReads()
	{
		for (auto& Pair : Tiles) Pair.Value.bRead = false;
	}

	void ReleaseUnusedTiles()
	{
		for (auto It = Tiles.CreateIterator(); It; ++It)
		{
			if (!It.Value().bRead) It.RemoveCurrent();
		}
	}

	uint64 GetAllocatedBytes() const
	{
		return
			VoxelGenerationAllocation::AllocatedBytes(MissingTiles) +
			VoxelGenerationAllocation::AllocatedBytes(Tiles) + Plan.GetAllocatedBytes();
	}

	void VisitSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
	{
		if (Config)
		{
			FVoxelGenerationRequiredSourceScope::VisitLease(Config->InputLease.Get(), InVisit);
			FVoxelGenerationRequiredSourceScope::VisitLease(Config->RecipeInputLease.Get(), InVisit);
		}
		if (Climate && (!Config || Config->Samplers.Climate != Climate)) InVisit({Climate.Get(), 0, EVoxelTerrainResourcePool::Input,
			VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelClimateGenerator>()});
		if (Terrain && (!Config || Config->Samplers.Terrain != Terrain)) InVisit({Terrain.Get(), 0, EVoxelTerrainResourcePool::Input,
			VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelTerrainGenerator>()});
		for (const auto& Pair : Tiles)
		{
			FVoxelGenerationRequiredSourceScope::VisitLease(Pair.Value.Plan->ResourceLease.Get(), InVisit);
		}
		Plan.VisitHydrologyLeases([&](const FVoxelTerrainResourceLease* InLease)
		{
			FVoxelGenerationRequiredSourceScope::VisitLease(InLease, InVisit);
		});
	}
};

struct FVoxelGenerationPlanCache::FHydrologyGraphOwner
{
	FHydrologyGraphOwner(TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
		const FVoxelGenerationConsumerKey& InConsumer, const uint64 InGeneration)
		: Config(InConfig), Consumer(InConsumer), Generation(InGeneration)
	{
		Build.Emplace();
	}

	~FHydrologyGraphOwner()
	{
	}

	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> BodyLease;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResidentReservation;
	TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config;
	FVoxelGenerationConsumerKey Consumer;
	uint64 Generation = 0;
	TAtomic<bool> bCanceled{false};
	TOptional<FVoxelHydrologyRegionGraphBuild> Build;
	FVoxelHydrologyRegionGraph Result;
	double AdvanceMilliseconds = 0.0;
	bool bInitialized = false;
	bool bReady = false;

	uint64 GetAllocatedBytes() const
	{
		return Result.GetAllocatedBytes() + (Build.IsSet() ? Build->GetAllocatedBytes() : 0);
	}

	void VisitSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
	{
		if (Config)
		{
			FVoxelGenerationRequiredSourceScope::VisitLease(Config->InputLease.Get(), InVisit);
			FVoxelGenerationRequiredSourceScope::VisitLease(Config->RecipeInputLease.Get(), InVisit);
		}
	}
};

struct FVoxelGenerationPlanCache::FHydrologyFactOwnerBase
{
    FHydrologyFactOwnerBase(TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
        const FVoxelGenerationConsumerKey& InConsumer, uint64 InGeneration)
        : Config(InConfig), Consumer(InConsumer), Generation(InGeneration)
    {
    }
    ~FHydrologyFactOwnerBase()
    {
    }
    const FVoxelTerrainResources* Resources = nullptr;
    TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> BodyLease;
    TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResidentReservation;
    TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config;
    FVoxelGenerationConsumerKey Consumer;
    uint64 Generation = 0;
    TAtomic<bool> bCanceled{false};
    uint64 ControlProbeReads = 0;
    uint64 ControlProbeHits = 0;
    uint64 ControlProbeSameCellAfterMiss = 0;
    FIntPoint LastControlProbeMissCell = FIntPoint::ZeroValue;
    uint64 LastControlProbeMissRevision = 0;
    bool bLastControlProbeMiss = false;
    struct FDependency
    {
        TSharedPtr<const void, ESPMode::ThreadSafe> Body;
        TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
        bool bAcrossSlices = false;
        const FVoxelHydrologyRegionGraph* Graph = nullptr;
        const FVoxelHydrologyNetworkResult* Controls = nullptr;
        const FVoxelHydrologyNetworkRunoff* Runoff = nullptr;
        const FVoxelHydrologySourcePlan* Sources = nullptr;
        FIntPoint Region = FIntPoint::ZeroValue;
        bool bRegionInput = false;
    };
    TArray<FDependency> Dependencies;
    template<typename ResultType>
    bool Pin(const TSharedPtr<const ResultType, ESPMode::ThreadSafe>& InBody, FString& OutError, bool bAcrossSlices = false)
    {
        if (auto* Existing = Dependencies.FindByPredicate([&](const FDependency& InDependency) { return InDependency.Body.Get() == InBody.Get(); }))
        {
            Existing->bAcrossSlices |= bAcrossSlices;
            return true;
        }
        FVoxelGenerationRequiredSourceScope Source(Resources, InBody->ResourceLease.Get());
        if (!VoxelGenerationAllocation::RetainArray(Dependencies, Dependencies.Num() + 1, OutError)) return false;
        Dependencies.Add({InBody, InBody->ResourceLease, bAcrossSlices});
        if constexpr (std::is_same_v<ResultType, FVoxelHydrologyRegionGraph>)
        {
            Dependencies.Last().Graph = InBody.Get();
        }
        else if constexpr (std::is_same_v<ResultType, FVoxelHydrologyNetworkResult>)
        {
            Dependencies.Last().Controls = InBody.Get();
        }
        else if constexpr (std::is_same_v<ResultType, FVoxelHydrologyNetworkRunoff>)
        {
            Dependencies.Last().Runoff = InBody.Get();
        }
        else if constexpr (std::is_same_v<ResultType, FVoxelHydrologySourcePlan>)
        {
            Dependencies.Last().Sources = InBody.Get();
        }
        return true;
    }
    template<typename ResultType>
    bool PinRegion(const TSharedPtr<const ResultType, ESPMode::ThreadSafe>& InBody, const FIntPoint& InRegion, FString& OutError)
    {
        if (!Pin(InBody, OutError, true)) return false;
        auto& Dependency = *Dependencies.FindByPredicate([&](const FDependency& InDependency) { return InDependency.Body.Get() == InBody.Get(); });
        Dependency.Region = InRegion;
        Dependency.bRegionInput = true;
        return true;
    }
    void KeepRegionInputs(const FIntPoint& InCurrent, const FIntPoint* InHome = nullptr)
    {
        for (auto& Dependency : Dependencies)
            if (Dependency.bRegionInput)
                Dependency.bAcrossSlices = Dependency.Region == InCurrent || (InHome && Dependency.Region == *InHome);
    }
    void KeepSourceScanInputs(const bool bInGraph, const bool bInRunoff)
    {
        for (auto& Dependency : Dependencies)
            if (Dependency.bRegionInput)
                Dependency.bAcrossSlices = (Dependency.Graph && bInGraph) || (Dependency.Runoff && bInRunoff);
    }
    const FVoxelHydrologyNetworkRunoff* FindPinnedRunoff(const FIntPoint& InRegion) const
    {
        for (const auto& Dependency : Dependencies)
            if (Dependency.Runoff && Dependency.Runoff->Coordinate == InRegion) return Dependency.Runoff;
        return nullptr;
    }
    const FVoxelHydrologySourcePlan* FindPinnedSources(const FIntPoint& InRegion) const
    {
        for (const auto& Dependency : Dependencies)
            if (Dependency.Sources && Dependency.bRegionInput && Dependency.Region == InRegion) return Dependency.Sources;
        return nullptr;
    }
    const FVoxelHydrologyRegionGraph* FindPinnedGraph(const FIntPoint& InCoordinate, int32 InSide) const
    {
        for (const auto& Dependency : Dependencies)
        {
            const auto* Graph = Dependency.Graph;
            if (Graph && VoxelGeneration::FloorDivide(Graph->Minimum.X, InSide) == InCoordinate.X &&
                VoxelGeneration::FloorDivide(Graph->Minimum.Y, InSide) == InCoordinate.Y) return Graph;
        }
        return nullptr;
    }
    const FVoxelHydrologyNetworkCell* ReadPinnedControl(const FIntPoint& InCell, FString& OutError)
    {
        const FVoxelHydrologyNetworkCell* Found = nullptr;
        FDependency* Reader = nullptr;
        for (auto& Dependency : Dependencies)
            if (Dependency.Controls)
                if (const auto* Cell = Dependency.Controls->Find(InCell))
                {
                    if (Found && !(*Found == *Cell))
                    {
                        OutError = TEXT("HydrologyComponentConflict: overlapping shared controls disagree");
                        return nullptr;
                    }
                    if (!Reader || Dependency.bAcrossSlices)
                    {
                        Reader = &Dependency;
                        Found = Cell;
                    }
                }
        // 下一片仍可能读取同一证明的其他节点；只保留最近实际读取的一份。
        // 切换证明后，旧正文在本片结束归还，Graph 的冻结索引租约不受影响。
        if (Reader)
            for (auto& Dependency : Dependencies)
                if (Dependency.Controls) Dependency.bAcrossSlices = &Dependency == Reader;
        return Found;
    }
    void ReleaseSliceDependencies()
    {
        // 网络续跑仍会按冻结索引重读区域图；完成或取消前它们仍是实际读者。
        Dependencies.RemoveAll([](const FDependency& InDependency) { return !InDependency.bAcrossSlices; });
    }
    void VisitSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
    {
        if (Config)
        {
            FVoxelGenerationRequiredSourceScope::VisitLease(Config->InputLease.Get(), InVisit);
            FVoxelGenerationRequiredSourceScope::VisitLease(Config->RecipeInputLease.Get(), InVisit);
        }
        for (const auto& Dependency : Dependencies)
            FVoxelGenerationRequiredSourceScope::VisitLease(Dependency.Lease.Get(), InVisit);
    }
};

template<typename BuildType, typename ResultType>
struct FVoxelGenerationPlanCache::THydrologyFactOwner : FHydrologyFactOwnerBase
{
    THydrologyFactOwner(TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
        const FVoxelGenerationConsumerKey& InConsumer, uint64 InGeneration)
        : FHydrologyFactOwnerBase(InConfig, InConsumer, InGeneration)
    {
        if constexpr (!std::is_same_v<BuildType, FVoxelHydrologyComponentBuild>) Build.Emplace();
    }
    ~THydrologyFactOwner()
    {
        if constexpr (std::is_same_v<BuildType, FVoxelHydrologyComponentBuild>)
            UE_LOG(LogTemp, Display, TEXT("Voxel component lifecycle: event=Destroyed lease=%llu ready=%d"),
                BodyLease ? BodyLease->Serial() : 0, int32(bReady));
    }
    TOptional<BuildType> Build;
    ResultType Result;
    bool bInitialized = false;
    bool bReady = false;
    double LastDiagnosticSeconds = 0;
    uint64 GetAllocatedBytes() const
    {
        return VoxelGenerationAllocation::AllocatedBytes(Dependencies) + Result.GetAllocatedBytes() + (Build.IsSet() ? Build->GetAllocatedBytes() : 0);
    }
    void VisitSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
    {
        FHydrologyFactOwnerBase::VisitSources(InVisit);
        if constexpr (std::is_same_v<BuildType, FVoxelHydrologyComponentBuild>)
            if (Build.IsSet()) Build->VisitSources(InVisit);
    }
};

struct FVoxelGenerationPlanCache::FBuildGate
{
	FBuildGate()
	{
	}

	~FBuildGate()
	{
	}

	TSharedPtr<FHydrologyRegionOwner, ESPMode::ThreadSafe> HydrologyOwner;
	TSharedPtr<FHydrologyGraphOwner, ESPMode::ThreadSafe> HydrologyGraphOwner;
	TSharedPtr<FHydrologyFactOwnerBase, ESPMode::ThreadSafe> HydrologyFactOwner;
	bool bAdvancingHydrology = false;
	TAtomic<uint64> HydrologyAvailability{0};
	// Result/Error/bSuccess/bCompleted 仅在所属 shard 锁下读写。
	TSharedPtr<const void, ESPMode::ThreadSafe> Result;
	bool bCompleted = false;
	bool bSuccess = false;
	TCHAR Error[1024] = {};
};

#if WITH_DEV_AUTOMATION_TESTS
FVoxelGenerationPlanCache::FVoxelGenerationPlanCache(
	const bool bInAllowGameThreadBuilds,
	const bool bInAllowWorkerWait)
	: bAllowGameThreadBuilds(
		bInAllowGameThreadBuilds)
	, bAllowWorkerWait(bInAllowWorkerWait)
{
	InitializeShards();
}
#endif

FVoxelGenerationPlanCache::FVoxelGenerationPlanCache(
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InControlConsumer,
	const bool bInAllowGameThreadBuilds,
	const bool bInAllowWorkerWait)
	: Resources(InResources)
	, ControlConsumer(InControlConsumer)
	, bAllowGameThreadBuilds(bInAllowGameThreadBuilds)
	, bAllowWorkerWait(bInAllowWorkerWait)
{
	InitializeShards();
}

bool FVoxelGenerationPlanCache::Create(
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InControlConsumer,
	TSharedPtr<FVoxelGenerationPlanCache, ESPMode::ThreadSafe>& OutCache,
	FString& OutError,
	const bool bInAllowGameThreadBuilds,
	const bool bInAllowWorkerWait)
{
	if (!InControlConsumer.IsValid() || (InResources->GetControlConsumer().IsValid() &&
		InResources->GetControlConsumer().WorldEpoch != InControlConsumer.WorldEpoch))
	{
		OutError = TEXT("InvalidConsumer: generation cache requires a complete World control identity");
		return false;
	}
	const uint64 RootBytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelGenerationPlanCache>() +
		uint64(ShardCount) * (FMemory::QuantizeSize(sizeof(FNaturalShard), alignof(FNaturalShard)) +
			FMemory::QuantizeSize(sizeof(FPlanShard), alignof(FPlanShard))) +
		VoxelBoundedAllocation::ArrayBytes<TUniquePtr<FNaturalShard>>(ShardCount) +
		VoxelBoundedAllocation::ArrayBytes<TUniquePtr<FPlanShard>>(ShardCount);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	FVoxelGenerationRequiredSourceScope OldCacheSources(
		OutCache && OutCache->GetResources().Get() == &InResources.Get() ? &InResources.Get() : nullptr,
		OutCache.Get(), EnumerateCacheRequiredSources);
	FVoxelGenerationRequiredCapacity Required;
	if (!FVoxelGenerationRequiredSourceScope::Collect(InResources.Get(), nullptr, Required, OutError)) return false;
	const auto Admission = InResources->TryAcquire(InControlConsumer, EVoxelTerrainResourcePool::Input, RootBytes, Lease,
		0, Required.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
			? TEXT("CapacityUnachievable: generation cache root, shards and native ledger")
			: TEXT("CapacityBlocked: generation cache root and shards");
		return false;
	}
	// 在类工厂中调用私有构造器；控制器/deleter 与 WorkerSharedBytes 使用同一实际类型。
	TSharedPtr<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> Cache(
		new FVoxelGenerationPlanCache(InResources, InControlConsumer, bInAllowGameThreadBuilds, bInAllowWorkerWait),
		VoxelBoundedAllocation::TWorkerDeleter<FVoxelGenerationPlanCache>{Lease});
	Cache->RootInputBytes = RootBytes;
	Cache->RootLease = Lease;
	OutCache = MoveTemp(Cache);
	OutError.Reset();
	return true;
}

void FVoxelGenerationPlanCache::InitializeShards()
{
	for (auto& Waits : HydrologyProducerWaits) Waits.Store(0);
	for (int32 Index = 0; Index < PlanKindCount; ++Index)
	{
		PlanHits[Index].Store(0);
		PlanMisses[Index].Store(0);
		PlanDonations[Index].Store(0);
	}
	NaturalShards.Reserve(ShardCount);
	PlanShards.Reserve(ShardCount);
	NaturalShards.SetNum(
		ShardCount);

	PlanShards.SetNum(
		ShardCount);

	for (int32 Index = 0;
		Index < ShardCount;
		++Index)
	{
		NaturalShards[Index] =
			MakeUnique<FNaturalShard>();

		PlanShards[Index] =
			MakeUnique<FPlanShard>();
	}
}

FVoxelGenerationPlanCache::~FVoxelGenerationPlanCache()
{
	LogHydrologyProducerWaits();
	Reset();
}

void FVoxelGenerationPlanCache::LogHydrologyProducerWaits() const
{
#if !UE_BUILD_SHIPPING
	const auto Waits = [this](EVoxelHydrologyProducer Producer) { return HydrologyProducerWaits[int32(Producer)].Load(); };
	if (AdditionalHydrologyGraphSlices.Load() || Algo::AnyOf(HydrologyProducerWaits, [](const auto& Count) { return Count.Load() != 0; }))
	{
		UE_LOG(LogTemp, Display, TEXT("Voxel hydrology producer waits: epoch=%llu topology=%llu graph=%llu control=%llu runoff=%llu sourceBucket=%llu sources=%llu channels=%llu component=%llu coverage=%llu additionalGraphSlices=%llu"),
			ControlConsumer.WorldEpoch, Waits(EVoxelHydrologyProducer::Topology), Waits(EVoxelHydrologyProducer::RegionGraph),
			Waits(EVoxelHydrologyProducer::Control), Waits(EVoxelHydrologyProducer::Runoff), Waits(EVoxelHydrologyProducer::SourceBucket),
			Waits(EVoxelHydrologyProducer::Sources), Waits(EVoxelHydrologyProducer::Channels), Waits(EVoxelHydrologyProducer::Component),
			Waits(EVoxelHydrologyProducer::Coverage), AdditionalHydrologyGraphSlices.Load());
	}
#endif
}

const TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& FVoxelGenerationPlanCache::GetResources() const
{
	return Resources;
}

void FVoxelGenerationPlanCache::FControlBackingCapacity::Replace(
	const FVoxelTerrainResourceLease* InOldLease,
	const FVoxelTerrainResourceLease* InNewLease)
{
	const uint64 OldBytes = InOldLease ? InOldLease->Bytes() : 0;
	const uint64 NewBytes = InNewLease ? InNewLease->Bytes() : 0;
	FWriteScopeLock Scope(Lock);
	check(OldBytes <= Bytes && NewBytes <= MAX_uint64 - (Bytes - OldBytes));
	Bytes = Bytes - OldBytes + NewBytes;
	LeaseCount += int32(InNewLease != nullptr) - int32(InOldLease != nullptr);
	check(LeaseCount >= 0);
}

void FVoxelGenerationPlanCache::MarkPublished() const
{
	if (RootLease) RootLease->MarkPublished();
}

void FVoxelGenerationPlanCache::GetRequiredInputCapacity(uint64& OutBytes, int32& OutLeaseCount) const
{
	FReadScopeLock Scope(ControlBackingCapacity.Lock);
	OutBytes = RootInputBytes + ControlBackingCapacity.Bytes;
	OutLeaseCount = int32(RootInputBytes != 0) + ControlBackingCapacity.LeaseCount;
}

const FVoxelGenerationConsumerKey& FVoxelGenerationPlanCache::GetControlConsumer() const
{
	return ControlConsumer;
}

bool FVoxelGenerationPlanCache::ResolveConsumer(
	FVoxelGenerationConsumerKey& OutConsumer, FString& OutError) const
{
	FVoxelGenerationConsumerKey Consumer;
	if (!Resources)
	{
#if WITH_DEV_AUTOMATION_TESTS
		OutConsumer = ControlConsumer;
		OutError.Reset();
		return true;
#else
		OutError = TEXT("InvalidConsumer: generation cache has no original World ledger");
		return false;
#endif
	}
	if (!ResolveBuildConsumer(ControlConsumer, Consumer, OutError))
	{
		return false;
	}
	OutConsumer = Consumer;
	OutError.Reset();
	return true;
}

int32 FVoxelGenerationPlanCache::NaturalShardIndex(
	const FIntPoint& InKey) const
{
	return
		static_cast<int32>(
			GetTypeHash(InKey) %
			ShardCount);
}

int32 FVoxelGenerationPlanCache::PlanShardIndex(
	const FVoxelHydrologyRegionKey& InKey) const
{
	return
		static_cast<int32>(
			GetTypeHash(InKey) %
			ShardCount);
}

int32 FVoxelGenerationPlanCache::PlanShardIndex(
	const FVoxelHydrologyNetworkKey& InKey) const
{
	return static_cast<int32>(GetTypeHash(InKey) % ShardCount);
}

int32 FVoxelGenerationPlanCache::PlanShardIndex(
	const FVoxelGenerationTileKey& InKey) const
{
	return
		static_cast<int32>(
			GetTypeHash(InKey) %
			ShardCount);
}

int32 FVoxelGenerationPlanCache::PlanShardIndex(
	const FVoxelEcologyTileKey& InKey) const
{
	return static_cast<int32>(GetTypeHash(InKey) % ShardCount);
}

void FVoxelGenerationPlanCache::RecordGateWait(
	const uint64 InMicroseconds)
{
	++GateWaitCount;
	GateWaitMicroseconds.AddExchange(
		InMicroseconds);
}

FVoxelPlanDiagnostics FVoxelGenerationPlanCache::GetPlanDiagnostics(const EVoxelGenerationPlanKind InKind) const
{
	const int32 Index = static_cast<int32>(InKind);
	FReadScopeLock Lock(PlanDiagnosticsLock);
	FVoxelPlanDiagnostics Result = PlanBuildDiagnostics[Index];
	Result.HitCount = PlanHits[Index].Load();
	Result.MissCount = PlanMisses[Index].Load();
	Result.PriorityDonations = PlanDonations[Index].Load();
	return Result;
}

void FVoxelGenerationPlanCache::RecordPlanLookup(const EVoxelGenerationPlanKind InKind, const bool bInHit) const
{
	(bInHit ? PlanHits[static_cast<int32>(InKind)] : PlanMisses[static_cast<int32>(InKind)]).AddExchange(1);
}

void FVoxelGenerationPlanCache::RecordPlanBuild(const EVoxelGenerationPlanKind InKind,
	const double InMilliseconds, const bool bInFailed)
{
	FWriteScopeLock Lock(PlanDiagnosticsLock);
	PlanBuildDiagnostics[static_cast<int32>(InKind)].RecordBuild(InMilliseconds, bInFailed);
}

void FVoxelGenerationPlanCache::RecordPlanDonation(const EVoxelGenerationPlanKind InKind)
{
	PlanDonations[static_cast<int32>(InKind)].AddExchange(1);
}

void FVoxelGenerationPlanCache::RecordHydrologyProducerWait(const EVoxelHydrologyProducer InProducer)
{
	check(InProducer < EVoxelHydrologyProducer::Count);
	++HydrologyProducerWaits[int32(InProducer)];
}

bool FVoxelGenerationPlanCache::GetOrBuildBaseColumn(
	const FIntPoint& InPosition,
	TFunctionRef<bool(
		FVoxelBaseColumnEntry&,
		FString&)> InBuild,
	FVoxelBaseColumnEntryPtr& OutEntry,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	FNaturalShard& Shard =
		*NaturalShards[
			NaturalShardIndex(
				InPosition)];

	return GetOrBuildValue<
		FIntPoint,
		FVoxelBaseColumnEntry,
		FBuildGate>(
			Shard.Lock,
			Shard.BaseColumns,
			Shard.BaseColumnBuilds,
			Shard.BaseColumnKeys,
			Shard.BaseColumnBacking,
			ControlBackingCapacity,
			*this,
			Resources,
			ControlConsumer,
			InPosition,
			InBuild,
			OutEntry,
			OutError,
			InCancel,
			bAllowGameThreadBuilds,
			bAllowWorkerWait,
			[this](const uint64 InWait)
			{
				RecordGateWait(InWait);
			});
}

bool FVoxelGenerationPlanCache::GetOrBuildNaturalColumn(
	const FIntPoint& InPosition,
	TFunctionRef<bool(
		FVoxelNaturalColumnEntry&,
		FString&)> InBuild,
	FVoxelNaturalColumnEntryPtr& OutEntry,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	FNaturalShard& Shard =
		*NaturalShards[
			NaturalShardIndex(
				InPosition)];

	return GetOrBuildValue<
		FIntPoint,
		FVoxelNaturalColumnEntry,
		FBuildGate>(
			Shard.Lock,
			Shard.NaturalColumns,
			Shard.NaturalColumnBuilds,
			Shard.NaturalColumnKeys,
			Shard.NaturalColumnBacking,
			ControlBackingCapacity,
			*this,
			Resources,
			ControlConsumer,
			InPosition,
			InBuild,
			OutEntry,
			OutError,
			InCancel,
			bAllowGameThreadBuilds,
			bAllowWorkerWait,
			[this](const uint64 InWait)
			{
				RecordGateWait(InWait);
			});
}

bool FVoxelGenerationPlanCache::FindNaturalColumn(const FIntPoint& InPosition, FVoxelNaturalColumnEntryPtr& OutEntry) const
{
	const FNaturalShard& Shard = *NaturalShards[NaturalShardIndex(InPosition)];
	FReadScopeLock Scope(Shard.Lock);
	const FVoxelNaturalColumnEntryPtr* Found = Shard.NaturalColumns.Find(InPosition);
	OutEntry = Found ? *Found : nullptr;
	return OutEntry.IsValid();
}

bool FVoxelGenerationPlanCache::FindHydrologyComponent(const FVoxelHydrologyRegionKey& InKey,
	const EVoxelHydrologyChannelDetail InDetail, TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe>& OutComponent) const
{
	const FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	FReadScopeLock Scope(Shard.Lock);
	const auto* Found = Shard.RiverComponents.Values.Find({InKey.Coordinate, InDetail});
	OutComponent = Found ? *Found : nullptr;
	if (OutComponent && (OutComponent->Generation != HydrologyGeneration.Load() || bHydrologyResetting.Load())) OutComponent.Reset();
	return OutComponent.IsValid();
}

bool FVoxelGenerationPlanCache::HasPlan(const EVoxelGenerationPlanKind InKind, const FIntVector& InCoordinate) const
{
	switch (InKind)
	{
	case EVoxelGenerationPlanKind::HydrologyPath:
	case EVoxelGenerationPlanKind::HydrologyWaterProfile:
	{
		const auto Detail = InKind == EVoxelGenerationPlanKind::HydrologyPath ?
			EVoxelHydrologyChannelDetail::Connectivity : EVoxelHydrologyChannelDetail::WaterProfile;
		TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe> Component;
		const bool bHit = FindHydrologyComponent({FIntPoint(InCoordinate.X, InCoordinate.Y)}, Detail, Component);
		RecordPlanLookup(InKind, bHit);
		return bHit;
	}
	case EVoxelGenerationPlanKind::HydrologyRegionGraph:
	{
		FVoxelHydrologyRegionGraphPtr Graph;
		const bool bHit = FindHydrologyGraph({FIntPoint(InCoordinate.X, InCoordinate.Y)}, Graph);
		RecordPlanLookup(InKind, bHit);
		return bHit;
	}
	case EVoxelGenerationPlanKind::HydrologyTopology:
	{
		FVoxelHydrologyPlanPtr Topology;
		const bool bHit = FindHydrologyTopology({FIntPoint(InCoordinate.X, InCoordinate.Y)}, Topology);
		RecordPlanLookup(InKind, bHit);
		return bHit;
	}
	case EVoxelGenerationPlanKind::Hydrology:
	{
		FVoxelHydrologyRegionKey Key;
		Key.Coordinate = FIntPoint(InCoordinate.X, InCoordinate.Y);
		const FPlanShard& Shard = *PlanShards[PlanShardIndex(Key)];
		FReadScopeLock Scope(Shard.Lock);
		const auto* Found = Shard.Hydrology.Find(Key);
		const bool bHit = Found && Found->IsValid();
		RecordPlanLookup(InKind, bHit);
		return bHit;
	}
	case EVoxelGenerationPlanKind::Cave:
	{
		FVoxelGenerationTileKey Key;
		Key.Coordinate = InCoordinate;
		const FPlanShard& Shard = *PlanShards[PlanShardIndex(Key)];
		FReadScopeLock Scope(Shard.Lock);
		const auto* Found = Shard.Caves.Find(Key);
		const bool bHit = Found && Found->IsValid();
		RecordPlanLookup(InKind, bHit);
		return bHit;
	}
	case EVoxelGenerationPlanKind::Structure:
	{
		FVoxelGenerationTileKey Key;
		Key.Coordinate = InCoordinate;
		const FPlanShard& Shard = *PlanShards[PlanShardIndex(Key)];
		FReadScopeLock Scope(Shard.Lock);
		const auto* Found = Shard.Structures.Find(Key);
		const bool bHit = Found && Found->IsValid();
		RecordPlanLookup(InKind, bHit);
		return bHit;
	}
	case EVoxelGenerationPlanKind::Feature:
	{
		FVoxelGenerationTileKey Key;
		Key.Coordinate = InCoordinate;
		const FPlanShard& Shard = *PlanShards[PlanShardIndex(Key)];
		FReadScopeLock Scope(Shard.Lock);
		const auto* Found = Shard.Features.Find(Key);
		const bool bHit = Found && Found->IsValid();
		RecordPlanLookup(InKind, bHit);
		return bHit;
	}
	case EVoxelGenerationPlanKind::Ecology:
	{
		FVoxelEcologyTileKey Key;
		Key.Coordinate = FIntPoint(InCoordinate.X, InCoordinate.Y);
		const FPlanShard& Shard = *PlanShards[PlanShardIndex(Key)];
		FReadScopeLock Scope(Shard.Lock);
		const auto* Found = Shard.Ecology.Find(Key);
		const bool bHit = Found && Found->IsValid();
		RecordPlanLookup(InKind, bHit);
		return bHit;
	}
	default:
		return false;
	}
}

void FVoxelGenerationPlanCache::HasPlans(TArrayView<FVoxelGenerationPlanAvailabilityQuery> InOutQueries) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PlanCacheAvailabilityBatch);
	uint64 Hits[PlanKindCount] = {};
	uint64 Misses[PlanKindCount] = {};
	for (int32 First = 0; First < InOutQueries.Num();)
	{
		const int32 Count = FMath::Min(MaximumAvailabilityBatch, InOutQueries.Num() - First);
		auto Queries = InOutQueries.Slice(First, Count);
		int32 Heads[ShardCount];
		int32 Next[MaximumAvailabilityBatch];
		for (int32& Head : Heads) Head = INDEX_NONE;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			auto& Query = Queries[Index];
			Query.bReady = false;
			int32 ShardIndex = INDEX_NONE;
			switch (Query.Kind)
			{
			case EVoxelGenerationPlanKind::HydrologyPath:
			case EVoxelGenerationPlanKind::HydrologyWaterProfile:
			case EVoxelGenerationPlanKind::HydrologyRegionGraph:
			case EVoxelGenerationPlanKind::HydrologyTopology:
			case EVoxelGenerationPlanKind::Hydrology:
			{
				FVoxelHydrologyRegionKey Key;
				Key.Coordinate = FIntPoint(Query.Coordinate.X, Query.Coordinate.Y);
				ShardIndex = PlanShardIndex(Key);
				break;
			}
			case EVoxelGenerationPlanKind::Ecology:
			{
				FVoxelEcologyTileKey Key;
				Key.Coordinate = FIntPoint(Query.Coordinate.X, Query.Coordinate.Y);
				ShardIndex = PlanShardIndex(Key);
				break;
			}
			case EVoxelGenerationPlanKind::Cave:
			case EVoxelGenerationPlanKind::Structure:
			case EVoxelGenerationPlanKind::Feature:
			{
				FVoxelGenerationTileKey Key;
				Key.Coordinate = Query.Coordinate;
				ShardIndex = PlanShardIndex(Key);
				break;
			}
			default:
				continue;
			}
			Next[Index] = Heads[ShardIndex];
			Heads[ShardIndex] = Index;
		}
		for (int32 ShardIndex = 0; ShardIndex < ShardCount; ++ShardIndex)
		{
			if (Heads[ShardIndex] == INDEX_NONE) continue;
			const FPlanShard& Shard = *PlanShards[ShardIndex];
			FReadScopeLock Scope(Shard.Lock);
			for (int32 Index = Heads[ShardIndex]; Index != INDEX_NONE; Index = Next[Index])
			{
				auto& Query = Queries[Index];
				const auto IsPresent = [](const auto* Found) { return Found && Found->IsValid(); };
				switch (Query.Kind)
				{
				case EVoxelGenerationPlanKind::HydrologyPath:
				case EVoxelGenerationPlanKind::HydrologyWaterProfile:
				{
					const auto Detail = Query.Kind == EVoxelGenerationPlanKind::HydrologyPath ?
						EVoxelHydrologyChannelDetail::Connectivity : EVoxelHydrologyChannelDetail::WaterProfile;
					const auto* Found = Shard.RiverComponents.Values.Find({FIntPoint(Query.Coordinate.X, Query.Coordinate.Y), Detail});
					Query.bReady = IsPresent(Found) && (*Found)->Generation == HydrologyGeneration.Load() && !bHydrologyResetting.Load();
					break;
				}
				case EVoxelGenerationPlanKind::HydrologyRegionGraph:
				{
					const FVoxelHydrologyRegionKey Key{FIntPoint(Query.Coordinate.X, Query.Coordinate.Y)};
					const auto* Found = Shard.HydrologyGraphs.Find(Key);
					Query.bReady = IsPresent(Found) && (*Found)->Generation == HydrologyGeneration.Load() && !bHydrologyResetting.Load();
					break;
				}
				case EVoxelGenerationPlanKind::HydrologyTopology:
				{
					const FVoxelHydrologyRegionKey Key{FIntPoint(Query.Coordinate.X, Query.Coordinate.Y)};
					Query.bReady = IsPresent(Shard.HydrologyTopology.Find(Key));
					break;
				}
				case EVoxelGenerationPlanKind::Hydrology:
				{
					FVoxelHydrologyRegionKey Key;
					Key.Coordinate = FIntPoint(Query.Coordinate.X, Query.Coordinate.Y);
					Query.bReady = IsPresent(Shard.Hydrology.Find(Key));
					break;
				}
				case EVoxelGenerationPlanKind::Ecology:
				{
					FVoxelEcologyTileKey Key;
					Key.Coordinate = FIntPoint(Query.Coordinate.X, Query.Coordinate.Y);
					Query.bReady = IsPresent(Shard.Ecology.Find(Key));
					break;
				}
				case EVoxelGenerationPlanKind::Cave:
				case EVoxelGenerationPlanKind::Structure:
				case EVoxelGenerationPlanKind::Feature:
				{
					FVoxelGenerationTileKey Key;
					Key.Coordinate = Query.Coordinate;
					if (Query.Kind == EVoxelGenerationPlanKind::Cave) Query.bReady = IsPresent(Shard.Caves.Find(Key));
					else if (Query.Kind == EVoxelGenerationPlanKind::Structure) Query.bReady = IsPresent(Shard.Structures.Find(Key));
					else Query.bReady = IsPresent(Shard.Features.Find(Key));
					break;
				}
				default:
					break;
				}
				++(Query.bReady ? Hits[static_cast<int32>(Query.Kind)] : Misses[static_cast<int32>(Query.Kind)]);
			}
		}
		First += Count;
	}
	for (int32 Kind = 0; Kind < UE_ARRAY_COUNT(Hits); ++Kind)
	{
		if (Hits[Kind]) PlanHits[Kind].AddExchange(Hits[Kind]);
		if (Misses[Kind]) PlanMisses[Kind].AddExchange(Misses[Kind]);
	}
}

bool FVoxelGenerationEnvironmentInputs::IsCurrent(const FVoxelGenerationPlanCache& InCache, const FVoxelGenerationConsumerKey& InConsumer) const
{
	return Cache.Get() == &InCache && Consumer == InConsumer && ResourceLease && Retention &&
		CacheGeneration == InCache.GetHydrologyGeneration() && !Plans.IsEmpty();
}

void FVoxelGenerationEnvironmentInputs::VisitRequiredSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
{
	FVoxelGenerationRequiredSourceScope::VisitLease(ResourceLease.Get(), InVisit);
	if (Retention) FVoxelGenerationRequiredSourceScope::VisitLease(&Retention->GetResourceLease().Get(), InVisit);
	for (const auto& Source : Sources)
		FVoxelGenerationRequiredSourceScope::VisitLease(Source.Get(), InVisit);
}

bool FVoxelGenerationPlanCache::CaptureEnvironmentInputs(const FVoxelGenerationConsumerKey& InConsumer, const int32 InCount,
	TFunctionRef<FVoxelHydrologyRegionKey(int32)> InKeyAt,
	const TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>& InRetention,
	TSharedPtr<const FVoxelGenerationEnvironmentInputs, ESPMode::ThreadSafe>& OutInputs, FString& OutError) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_EnvironmentInputsCapture);
	if (!Resources || !InConsumer.IsValid() || InConsumer.WorldEpoch != ControlConsumer.WorldEpoch ||
		!InRetention || !InRetention->GetResourceLease()->IsOwnedBy(*Resources) || InCount <= 0 || InCount > (1 << 20))
	{
		OutError = TEXT("InvalidRequest: environment completed inputs");
		return false;
	}
	const uint64 Generation = GetHydrologyGeneration();
	if (bHydrologyResetting.Load()) { OutError = TEXT("Canceled: environment cache reset"); return false; }
	struct FEnvironmentInputSources
	{
		const FVoxelGenerationPlanCache* Cache;
		const FVoxelGenerationCacheRetentionLease* Retention;
		const FVoxelGenerationEnvironmentInputs* Previous;
		int32 Count;
		TFunctionRef<FVoxelHydrologyRegionKey(int32)> KeyAt;
	};
	const FEnvironmentInputSources CapturedSources{this, InRetention.Get(), OutInputs.Get(), InCount, InKeyAt};
	FVoxelGenerationRequiredSourceScope Sources(Resources.Get(), &CapturedSources,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Captured = *static_cast<const FEnvironmentInputSources*>(InContext);
			uint64 Bytes;
			int32 Count;
			Captured.Cache->GetRequiredInputCapacity(Bytes, Count);
			if (Count) InVisit({Captured.Cache, 0, EVoxelTerrainResourcePool::Input, Bytes, Count});
			FVoxelGenerationRequiredSourceScope::VisitLease(&Captured.Retention->GetResourceLease().Get(), InVisit);
			if (Captured.Previous) Captured.Previous->VisitRequiredSources(InVisit);
			// 精确保留范围覆盖当前全局读端；授额最低输入仍枚举原计划真实来源。
			for (int32 Index = 0; Index < Captured.Count; ++Index)
			{
				FVoxelHydrologyPlanPtr Plan;
				if (Captured.Cache->FindHydrology(Captured.KeyAt(Index), Plan) && Plan)
					Plan->VisitHydrologyLeases([InVisit](const FVoxelTerrainResourceLease* InLease)
					{
						FVoxelGenerationRequiredSourceScope::VisitLease(InLease, InVisit);
					});
			}
		});
	FVoxelGenerationRequiredCapacity Required;
	if (!FVoxelGenerationRequiredSourceScope::Collect(*Resources, nullptr, Required, OutError)) return false;
	// 只量当前计划闭包，避免按整个 Cache 的来源数量分配每个完成输入目录。
	FVoxelGenerationRequiredCapacity PlanSources;
	if (!FVoxelGenerationRequiredSourceScope::Measure(&CapturedSources,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Captured = *static_cast<const FEnvironmentInputSources*>(InContext);
			for (int32 Index = 0; Index < Captured.Count; ++Index)
			{
				FVoxelHydrologyPlanPtr Plan;
				if (Captured.Cache->FindHydrology(Captured.KeyAt(Index), Plan) && Plan)
					Plan->VisitHydrologyLeases([InVisit](const FVoxelTerrainResourceLease* InLease)
					{
						FVoxelGenerationRequiredSourceScope::VisitLease(InLease, InVisit);
					});
			}
		}, PlanSources, OutError)) return false;
	if (PlanSources.LeaseCount <= 0 || PlanSources.LeaseCount > MAX_int32 / 4)
	{
		OutError = TEXT("CapacityUnachievable: environment source directory");
		return false;
	}
	using FLeaseOwner = TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>;
	const int32 SourceSlots = int32(FMath::RoundUpToPowerOfTwo(uint32(PlanSources.LeaseCount) * 2));
	const uint64 SourceIndexBytes = VoxelBoundedAllocation::ArrayBytes<int32>(SourceSlots);
	const uint64 RetainedBytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelGenerationEnvironmentInputs>() +
		VoxelBoundedAllocation::ArrayBytes<FVoxelHydrologyPlanPtr>(InCount) +
		VoxelBoundedAllocation::ArrayBytes<FLeaseOwner>(PlanSources.LeaseCount);
	const uint64 Bytes = RetainedBytes + SourceIndexBytes;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Metadata;
	const auto Admission = Resources->TryAcquire(InConsumer, EVoxelTerrainResourcePool::Input, Bytes, Metadata, 0,
		Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: environment completed inputs") :
			Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? TEXT("CapacityUnachievable: environment completed inputs") :
			TEXT("InvalidRequest: environment completed input grant");
		return false;
	}
	auto Candidate = VoxelBoundedAllocation::MakeWorkerShared<FVoxelGenerationEnvironmentInputs>(Metadata);
	Candidate->ResourceLease = MoveTemp(Metadata);
	Candidate->Cache = AsShared();
	Candidate->Retention = InRetention;
	Candidate->Consumer = InConsumer;
	Candidate->CacheGeneration = Generation;
	Candidate->Plans.Reserve(InCount);
	check(Candidate->Plans.GetAllocatedSize() <= VoxelBoundedAllocation::ArrayBytes<FVoxelHydrologyPlanPtr>(InCount));
	Candidate->Sources.Reserve(PlanSources.LeaseCount);
	check(Candidate->Sources.GetAllocatedSize() <= VoxelBoundedAllocation::ArrayBytes<FLeaseOwner>(PlanSources.LeaseCount));
	// 哈希槽只用于捕获；先计入授额，释放后归还容量。
	TArray<int32> SourceIndex;
	SourceIndex.Reserve(SourceSlots);
	SourceIndex.SetNumZeroed(SourceSlots);
	check(SourceIndex.GetAllocatedSize() <= SourceIndexBytes);
	for (int32 Index = 0; Index < InCount; ++Index)
	{
		const auto Key = InKeyAt(Index);
		FVoxelHydrologyPlanPtr Plan;
		if (!FindHydrology(Key, Plan) || !Plan || Plan->Key != Key)
		{
			OutError = TEXT("DependencyNotReady: environment completed hydrology input");
			return false;
		}
		bool bInvalidLease = !Plan->ResourceLease;
		Plan->VisitHydrologyLeaseOwners([&](const FLeaseOwner& InLease)
		{
			if (!InLease || bInvalidLease) { bInvalidLease = true; return; }
			const uint64 Serial = InLease->Serial();
			uint32 Slot = GetTypeHash(Serial) & (SourceSlots - 1);
			for (int32 Probe = 0; Probe < SourceSlots; ++Probe, Slot = (Slot + 1) & (SourceSlots - 1))
			{
				int32& Entry = SourceIndex[Slot];
				if (Entry && Candidate->Sources[Entry - 1]->Serial() == Serial) return;
				if (Entry) continue;
				EVoxelTerrainResourcePool Pool;
				uint64 PlanBytes;
				if (Candidate->Sources.Num() >= PlanSources.LeaseCount || !InLease->IsOwnedBy(*Resources) ||
					!InLease->ReadCapacity(Pool, PlanBytes) || Pool >= EVoxelTerrainResourcePool::Count)
				{ bInvalidLease = true; return; }
				Entry = Candidate->Sources.Add(InLease) + 1;
				return;
			}
			bInvalidLease = true;
		});
		if (bInvalidLease) { OutError = TEXT("InvalidResource: environment hydrology input lease"); return false; }
		Candidate->Plans.Add(MoveTemp(Plan));
	}
	SourceIndex.Empty();
	verify(Candidate->ResourceLease->Resize(RetainedBytes));
	if (bHydrologyResetting.Load() || Generation != GetHydrologyGeneration())
	{
		OutError = TEXT("Canceled: environment input generation changed");
		return false;
	}
	Candidate->ResourceLease->MarkPublished();
	OutInputs = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

bool FVoxelGenerationPlanCache::FindHydrology(
	const FVoxelHydrologyRegionKey& InKey,
	FVoxelHydrologyPlanPtr& OutPlan) const
{
	const FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	FReadScopeLock Scope(
		Shard.Lock);

	if (const FVoxelHydrologyPlanPtr* Found =
		Shard.Hydrology.Find(InKey))
	{
		OutPlan = *Found;
		RecordPlanLookup(EVoxelGenerationPlanKind::Hydrology, OutPlan.IsValid());
		return OutPlan.IsValid();
	}

	RecordPlanLookup(EVoxelGenerationPlanKind::Hydrology, false);
	return false;
}

bool FVoxelGenerationPlanCache::StoreHydrology(
	const FVoxelHydrologyRegionKey& InKey,
	FVoxelHydrologyPlanPtr InPlan,
	FString* OutError)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	FString Error;
	const bool bStored = StoreValue(Shard.Lock, Shard.Hydrology, Shard.HydrologyBuilds,
		Shard.HydrologyKeys, Shard.HydrologyBacking, ControlBackingCapacity, Resources, ControlConsumer, InKey, MoveTemp(InPlan), Error);
	if (OutError) *OutError = MoveTemp(Error);
	return bStored;
}

bool FVoxelGenerationPlanCache::GetOrBuildHydrology(
	const FVoxelHydrologyRegionKey& InKey,
	TFunctionRef<bool(
		FVoxelHydrologyPlan&,
		FString&)> InBuild,
	FVoxelHydrologyPlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel, const TAtomic<bool>* InBatchCancel)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	return GetOrBuildValue<
		FVoxelHydrologyRegionKey,
		FVoxelHydrologyPlan,
		FBuildGate>(
			Shard.Lock,
			Shard.Hydrology,
			Shard.HydrologyBuilds,
			Shard.HydrologyKeys,
			Shard.HydrologyBacking,
			ControlBackingCapacity,
			*this,
			Resources,
			ControlConsumer,
			InKey,
			[this, &InBuild](FVoxelHydrologyPlan& Value, FString& Error)
			{
				const double Started = FPlatformTime::Seconds();
				const bool bSuccess = InBuild(Value, Error);
				if (bSuccess || (!Error.StartsWith(TEXT("DependencyNotReady")) &&
					!Error.StartsWith(TEXT("CapacityBlocked")) && Error != TEXT("Canceled")))
					RecordPlanBuild(EVoxelGenerationPlanKind::Hydrology, (FPlatformTime::Seconds() - Started) * 1000.0, !bSuccess);
				return bSuccess;
			},
			OutPlan,
			OutError,
			InCancel,
			bAllowGameThreadBuilds,
			bAllowWorkerWait,
			[this](const uint64 InWait)
			{
				RecordGateWait(InWait);
			}, [this](const bool bHit) { RecordPlanLookup(EVoxelGenerationPlanKind::Hydrology, bHit); }, false, InBatchCancel);
}

bool FVoxelGenerationPlanCache::FindHydrologyTopology(const FVoxelHydrologyRegionKey& InKey,
	FVoxelHydrologyPlanPtr& OutPlan, const uint64 InExpectedGeneration) const
{
	const FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	FReadScopeLock Scope(Shard.Lock);
	if (InExpectedGeneration && (bHydrologyResetting.Load() || HydrologyGeneration.Load() != InExpectedGeneration))
		return false;
	if (const auto* Found = Shard.HydrologyTopology.Find(InKey))
	{
		OutPlan = *Found;
		return OutPlan.IsValid();
	}
	return false;
}

bool FVoxelGenerationPlanCache::GetOrBuildHydrologyTopology(
	const FVoxelHydrologyRegionKey& InKey,
	TFunctionRef<bool(
		FVoxelHydrologyPlan&,
		FString&)> InBuild,
	FVoxelHydrologyPlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	double BuildStarted = 0.0;
	const auto Build = [&](FVoxelHydrologyPlan& Plan, FString& Error)
	{
		BuildStarted = FPlatformTime::Seconds();
		return InBuild(Plan, Error);
	};
	const bool bReady = GetOrBuildValue<
		FVoxelHydrologyRegionKey,
		FVoxelHydrologyPlan,
		FBuildGate>(
			Shard.Lock,
			Shard.HydrologyTopology,
			Shard.HydrologyTopologyBuilds,
			Shard.HydrologyTopologyKeys,
			Shard.HydrologyTopologyBacking,
			ControlBackingCapacity,
			*this,
			Resources,
			ControlConsumer,
			InKey,
			Build,
			OutPlan,
			OutError,
			InCancel,
			bAllowGameThreadBuilds,
			bAllowWorkerWait,
			[this](const uint64 InWait)
			{
				RecordGateWait(InWait);
			}, {}, true);
	if (BuildStarted > 0.0 && (bReady || (!(InCancel && InCancel->Load()) &&
		!OutError.StartsWith(TEXT("CapacityBlocked")) && OutError != TEXT("Canceled"))))
	{
		RecordPlanBuild(EVoxelGenerationPlanKind::HydrologyTopology,
			(FPlatformTime::Seconds() - BuildStarted) * 1000.0, !bReady);
	}
	return bReady;
}

bool FVoxelGenerationPlanCache::FindHydrologyGraph(const FVoxelHydrologyRegionKey& InKey, FVoxelHydrologyRegionGraphPtr& OutGraph) const
{
	const FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	FReadScopeLock Scope(Shard.Lock);
	const auto* Found = Shard.HydrologyGraphs.Find(InKey);
	if (!Found || !*Found || bHydrologyResetting.Load() || (*Found)->Generation != HydrologyGeneration.Load())
	{
		return false;
	}
	OutGraph = *Found;
	return true;
}

bool FVoxelGenerationPlanCache::AdvanceHydrologyGraph(const FVoxelHydrologyRegionKey& InKey,
    TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
    FVoxelHydrologyMacroInput::FTileLookup InLookup, FVoxelHydrologyMacroInput::FRequestTile InRequestTile,
    FVoxelHydrologyRegionGraphPtr& OutGraph, FString& OutError, const TAtomic<bool>* InCancel, bool* bOutScheduledRead)
{
    const auto& Settings = InConfig->Recipe->Settings;
    const FVoxelHydrologyPlan* Tiles[FVoxelHydrologyMacroInput::MaximumRegionInputTiles]{};
    FIntPoint First;
    int32 Width = 0;
    const auto ReadCell = [&](const FIntPoint& InCell, FVoxelHydrologyRegionSample& OutSample, FString& InError)
    {
        if (Width == 0)
        {
            FIntPoint Last;
            if (!FVoxelHydrologyMacroInput::GetRegionInputRange(InKey, Settings, First, Last))
            {
                InError = TEXT("Invalid hydrology graph topology range");
                return EVoxelHydrologyClosureRead::Failed;
            }
            Width = Last.X - First.X + 1;
            bool bMissing = false;
            for (int64 Y = First.Y; Y <= Last.Y; ++Y)
                for (int64 X = First.X; X <= Last.X; ++X)
                {
                    const FVoxelHydrologyRegionKey Key{FIntPoint(int32(X), int32(Y))};
                    auto& Tile = Tiles[(Y - First.Y) * Width + X - First.X];
                    Tile = InLookup(Key);
                    if (!Tile)
                    {
                        if (!InRequestTile(Key, InError)) return EVoxelHydrologyClosureRead::Failed;
                        bMissing = true;
                    }
                }
            if (bMissing) return EVoxelHydrologyClosureRead::Pending;
        }
        // 拓扑正文由调用者固定到本次 Advance 结束。区域内部的取样按相同规则直接索引。
        const auto Lookup = [&](const FVoxelHydrologyRegionKey& Key)
        {
            return Tiles[(Key.Coordinate.Y - First.Y) * Width + (Key.Coordinate.X - First.X)];
        };
        FIntPoint WorldPosition;
        return FVoxelHydrologyMacroInput::Read(Settings, InCell, Lookup, InRequestTile, OutSample, WorldPosition, InError);
    };
    return AdvanceHydrologyGraph(InKey, InConfig, ReadCell, OutGraph, OutError, InCancel, bOutScheduledRead);
}

bool FVoxelGenerationPlanCache::AdvanceHydrologyGraph(const FVoxelHydrologyRegionKey& InKey,
	TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
	FVoxelHydrologyRegionGraphBuild::FReadCell InReadCell, FVoxelHydrologyRegionGraphPtr& OutGraph,
	FString& OutError, const TAtomic<bool>* InCancel, bool* bOutScheduledRead)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyRegionGraph);
	if (bOutScheduledRead) *bOutScheduledRead = false;
	OutError.Reset();
	if (InCancel && InCancel->Load())
	{
		FVoxelGenerationConsumerKey Consumer;
		if (ResolveConsumer(Consumer, OutError))
		{
			CancelHydrologyGraphBuild(InKey, Consumer.WorldEpoch, Consumer.OwnerId, Consumer.OwnerIncarnation, Consumer.RequestSerial);
		}
		OutError = TEXT("Canceled");
		return false;
	}
	if (bHydrologyResetting.Load())
	{
		OutError = TEXT("Yielded: hydrology graph invalidation in progress");
		return false;
	}
	const uint64 Generation = HydrologyGeneration.Load();
	if (!BindHydrologyRecipe(InConfig->Recipe->RecipeHash, InConfig->Recipe->AlgorithmVersion, OutError, Generation))
	{
		return false;
	}
	if (FindHydrologyGraph(InKey, OutGraph))
	{
		return true;
	}
	if (ScheduledHydrologyGraphReads && ScheduledHydrologyGraphReads->Cache == this)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyGraphActualReadMiss);
		if ((*ScheduledHydrologyGraphReads->Request)(InKey, OutError))
		{
			if (bOutScheduledRead) *bOutScheduledRead = true;
			OutError = TEXT("Yielded: scheduled hydrology region graph");
		}
		return false;
	}
	if (!bAllowGameThreadBuilds && IsInGameThread())
	{
		OutError = TEXT("DependencyNotReady: hydrology region graph");
		return false;
	}
	FVoxelGenerationConsumerKey Consumer;
	if (!ResolveConsumer(Consumer, OutError))
	{
		return false;
	}
	FVoxelGenerationRequiredSourceScope CacheSources(Resources.Get(), this, EnumerateCacheRequiredSources);
	FVoxelGenerationRequiredSourceScope ConfigSources(Resources.Get(), &InConfig,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Config = *static_cast<const TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe>*>(InContext);
			FVoxelGenerationRequiredSourceScope::VisitLease(Config->InputLease.Get(), InVisit);
			FVoxelGenerationRequiredSourceScope::VisitLease(Config->RecipeInputLease.Get(), InVisit);
		});
	struct FOutputSource
	{
		const FVoxelHydrologyRegionGraphPtr& Graph;
		const FVoxelTerrainResources* Resources;
	};
	const FOutputSource Output{OutGraph, Resources.Get()};
	FVoxelGenerationRequiredSourceScope OutputSources(Resources.Get(), &Output,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Source = *static_cast<const FOutputSource*>(InContext);
			if (Source.Graph && Source.Graph->ResourceLease && Source.Resources && Source.Graph->ResourceLease->IsOwnedBy(*Source.Resources))
			{
				FVoxelGenerationRequiredSourceScope::VisitLease(Source.Graph->ResourceLease.Get(), InVisit);
			}
		});
	FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	TSharedPtr<FBuildGate, ESPMode::ThreadSafe> Gate;
	{
		TOptional<FWriteScopeLock> Scope;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyGraphAcquireShard);
			Scope.Emplace(Shard.Lock);
		}
		if (Generation != HydrologyGeneration.Load() || bHydrologyResetting.Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		if (const auto* Existing = Shard.HydrologyGraphs.Find(InKey))
		{
			OutGraph = *Existing;
			return true;
		}
		if (const auto* Existing = Shard.HydrologyGraphBuilds.Find(InKey))
		{
			Gate = *Existing;
			if (Gate->bAdvancingHydrology)
			{
				FVoxelHydrologyWaitScope::Observe(EVoxelHydrologyProducer::RegionGraph,
					TSharedPtr<const TAtomic<uint64>, ESPMode::ThreadSafe>(Gate, &Gate->HydrologyAvailability));
				OutError = TEXT("Yielded: hydrology graph has an active worker");
				return false;
			}
		}
		else
		{
			if (!PrepareControlStorage(Shard.HydrologyGraphs, Shard.HydrologyGraphBuilds, Shard.HydrologyGraphKeys,
				Shard.HydrologyGraphBacking, ControlBackingCapacity, 1, 1, Resources, ControlConsumer, OutError))
			{
				return false;
			}
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> GateLease;
			if (Resources)
			{
				FVoxelGenerationRequiredCapacity Required;
				if (!FVoxelGenerationRequiredSourceScope::Collect(*Resources, nullptr, Required, OutError))
				{
					return false;
				}
				const auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input,
					VoxelBoundedAllocation::WorkerSharedBytes<FBuildGate>(), GateLease,
					0, Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
				if (Admission != EVoxelTerrainResourceAdmission::Granted)
				{
					OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ?
						TEXT("CapacityBlocked: hydrology graph gate") : TEXT("CapacityUnachievable: hydrology graph gate");
					return false;
				}
			}
			FVoxelGenerationRequiredSourceScope GateSource(Resources.Get(), GateLease.Get());
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Working;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Resident;
			if (!AcquireHydrologyBody(Resources, Consumer, VoxelBoundedAllocation::WorkerSharedBytes<FHydrologyGraphOwner>(), Working, Resident, OutError))
			{
				return false;
			}
			Gate = GateLease ? VoxelBoundedAllocation::MakeWorkerShared<FBuildGate>(GateLease) : MakeShared<FBuildGate, ESPMode::ThreadSafe>();
			Gate->HydrologyGraphOwner = Working ? VoxelBoundedAllocation::MakeWorkerShared<FHydrologyGraphOwner>(Working, InConfig, Consumer, Generation) :
				MakeShared<FHydrologyGraphOwner, ESPMode::ThreadSafe>(InConfig, Consumer, Generation);
			Gate->HydrologyGraphOwner->BodyLease = MoveTemp(Working);
			Gate->HydrologyGraphOwner->ResidentReservation = MoveTemp(Resident);
			Shard.HydrologyGraphBuilds.Add(InKey, Gate);
		}
		Gate->bAdvancingHydrology = true;
	}
	const auto Owner = Gate->HydrologyGraphOwner;
	const FVoxelGenerationRequiredSource GateRoot{Gate.Get(), 0, EVoxelTerrainResourcePool::Input, VoxelBoundedAllocation::WorkerSharedBytes<FBuildGate>()};
	FVoxelGenerationRequiredSourceScope GateSource(Resources.Get(), &GateRoot,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			InVisit(*static_cast<const FVoxelGenerationRequiredSource*>(InContext));
		});
	FVoxelGenerationRequiredSourceScope OwnerSources(Resources.Get(), Owner.Get(),
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			static_cast<const FHydrologyGraphOwner*>(InContext)->VisitSources(InVisit);
		});
	FVoxelGenerationAllocationScope Allocation(Resources, Owner->Consumer, Owner->BodyLease, Owner->ResidentReservation,
		VoxelBoundedAllocation::WorkerSharedBytes<FHydrologyGraphOwner>(), Owner->GetAllocatedBytes());
	bool bTerminal = false;
	ON_SCOPE_EXIT
	{
		FWriteScopeLock Scope(Shard.Lock);
		Gate->bAdvancingHydrology = false;
		++Gate->HydrologyAvailability;
		if (bTerminal)
		{
			const auto* Current = Shard.HydrologyGraphBuilds.Find(InKey);
			if (Current && *Current == Gate)
			{
				CompleteBuildGate(*Gate, nullptr, OutError);
				Shard.HydrologyGraphBuilds.Remove(InKey);
			}
		}
	};
	const auto Stop = [&](const FString& InError)
	{
		OutError = InError;
		bTerminal = !OutError.StartsWith(TEXT("Yielded")) && !OutError.StartsWith(TEXT("CapacityBlocked"));
		return false;
	};
	if (!Allocation.Check(OutError))
	{
		return Stop(OutError);
	}
	if (Owner->bCanceled.Load() || Generation != HydrologyGeneration.Load())
	{
		return Stop(TEXT("Canceled"));
	}
	if (!Owner->bInitialized)
	{
		const auto& Settings = Owner->Config->Recipe->Settings;
		if (Settings.HydrologyCellSize <= 0 || Settings.HydrologyRegionSide <= 0)
		{
			return Stop(TEXT("InvalidRecipe: hydrology graph dimensions"));
		}
		const int64 Minimum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, Settings.HydrologyCellSize);
		const int64 Maximum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, Settings.HydrologyCellSize) + 1;
		const int64 MinX = FMath::Max(Minimum, int64(InKey.Coordinate.X) * Settings.HydrologyRegionSide);
		const int64 MinY = FMath::Max(Minimum, int64(InKey.Coordinate.Y) * Settings.HydrologyRegionSide);
		const int64 MaxX = FMath::Min(Maximum, (int64(InKey.Coordinate.X) + 1) * Settings.HydrologyRegionSide);
		const int64 MaxY = FMath::Min(Maximum, (int64(InKey.Coordinate.Y) + 1) * Settings.HydrologyRegionSide);
		if (MinX >= MaxX || MinY >= MaxY || MaxX - MinX > 4096 || MaxY - MinY > 4096)
		{
			return Stop(TEXT("InvalidRecipe: hydrology graph core is outside the physical world"));
		}
		if (!Owner->Build->Initialize(FIntPoint(int32(MinX), int32(MinY)), int32(MaxX - MinX), int32(MaxY - MinY),
			Settings.HydrologyCellSize, Generation, OutError))
		{
			return Stop(OutError);
		}
		Owner->bInitialized = true;
	}
	if (!Owner->bReady)
	{
		const double BatchStart = FPlatformTime::Seconds();
		const double BatchDeadline = BatchStart + 0.002;
		EVoxelHydrologyRegionStep Step;
		for (int32 Slice = 0; ; ++Slice)
		{
			Step = Owner->Build->Advance(Generation, InReadCell, 4096, OutError, &Owner->bCanceled);
			if ((InCancel && InCancel->Load()) || Owner->bCanceled.Load() || Generation != HydrologyGeneration.Load() || bHydrologyResetting.Load())
			{
				return Stop(TEXT("Canceled"));
			}
			if (!Allocation.ValidateRetainedBytes(Owner->GetAllocatedBytes(), OutError))
			{
				return Stop(OutError);
			}
			// 只有耗尽操作片并且仍能推进时续算。输入和资源等待必须回到调用者。
			if (Step != EVoxelHydrologyRegionStep::Yielded || Slice >= 7 || IsInGameThread() ||
				!FVoxelGenerationPlanningReadScope::CanPublish() || FVoxelHydrologyWaitScope::HasBlockedProducer() ||
				FPlatformTime::Seconds() >= BatchDeadline) break;
			++AdditionalHydrologyGraphSlices;
		}
		Owner->AdvanceMilliseconds += (FPlatformTime::Seconds() - BatchStart) * 1000.0;
		if (Step == EVoxelHydrologyRegionStep::NeedInput || Step == EVoxelHydrologyRegionStep::Yielded)
		{
			return Stop(Step == EVoxelHydrologyRegionStep::NeedInput ? TEXT("Yielded: hydrology graph needs frozen input") : TEXT("YieldedImmediate: hydrology region graph"));
		}
		if (Step != EVoxelHydrologyRegionStep::Ready)
		{
			return Stop(OutError);
		}
		Owner->Result = Owner->Build->TakeResult();
		Owner->Build.Reset();
		Owner->Config.Reset();
		Owner->bReady = true;
	}
	{
		FWriteScopeLock Scope(Shard.Lock);
		const auto* Current = Shard.HydrologyGraphBuilds.Find(InKey);
		if (!Current || *Current != Gate || Gate->bCompleted || Owner->bCanceled.Load() ||
			Generation != HydrologyGeneration.Load() || bHydrologyResetting.Load() || (InCancel && InCancel->Load()))
		{
			return Stop(TEXT("Canceled"));
		}
		Owner->Result.ResourceLease = Owner->BodyLease;
		if (Owner->BodyLease && !Owner->BodyLease->CommitReservation(Owner->ResidentReservation.ToSharedRef(), CacheBodyOwner(ControlConsumer, InKey)))
		{
			return Stop(TEXT("CapacityBlocked: hydrology graph publication"));
		}
		const FVoxelHydrologyRegionGraphPtr Published(Owner, &Owner->Result);
		check(Shard.HydrologyGraphs.Num() < Shard.HydrologyGraphBacking.ValuesCapacity);
		check(Shard.HydrologyGraphKeys.Num() < Shard.HydrologyGraphBacking.KeysCapacity);
		Shard.HydrologyGraphs.Add(InKey, Published);
		Shard.HydrologyGraphKeys.Add(InKey);
		if (Owner->BodyLease)
		{
			Owner->BodyLease->MarkPublished();
		}
		CompleteBuildGate(*Gate, Published, FString());
		Shard.HydrologyGraphBuilds.Remove(InKey);
		OutGraph = Published;
	}
	RecordPlanBuild(EVoxelGenerationPlanKind::HydrologyRegionGraph, Owner->AdvanceMilliseconds, false);
	OutError.Reset();
	return true;
}

template<typename BuildType, typename ResultType, typename KeyType>
bool FVoxelGenerationPlanCache::AdvanceHydrologyFact(const KeyType& InKey,
    TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
    THydrologyFactStorage<ResultType, KeyType> FPlanShard::* InStorage,
    TFunctionRef<bool(THydrologyFactOwner<BuildType, ResultType>&, FString&)> InInitialize,
    TFunctionRef<EVoxelHydrologyRegionStep(THydrologyFactOwner<BuildType, ResultType>&, FString&)> InAdvance,
    TSharedPtr<const ResultType, ESPMode::ThreadSafe>& OutResult, FString& OutError, const TAtomic<bool>* InCancel,
    const double InBatchDeadline)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyMacroFact);
	OutError.Reset();
	if (InCancel && InCancel->Load())
	{
        FVoxelGenerationConsumerKey Consumer;
        if (ResolveConsumer(Consumer, OutError))
        {
            CancelHydrologyDependencies(Consumer.WorldEpoch, Consumer.OwnerId, Consumer.OwnerIncarnation, Consumer.RequestSerial);
            FPlanShard& CancelShard = *PlanShards[PlanShardIndex(InKey)];
            TSharedPtr<FBuildGate, ESPMode::ThreadSafe> Retired;
            FWriteScopeLock Scope(CancelShard.Lock);
            auto& Storage = CancelShard.*InStorage;
            const auto* Existing = Storage.Builds.Find(InKey);
            if (Existing && (*Existing)->HydrologyFactOwner)
            {
                const auto& Bound = (*Existing)->HydrologyFactOwner->Consumer;
                if (Bound.WorldEpoch == Consumer.WorldEpoch && Bound.OwnerId == Consumer.OwnerId &&
                    Bound.OwnerIncarnation == Consumer.OwnerIncarnation && Bound.RequestSerial == Consumer.RequestSerial)
                {
                    Retired = *Existing;
                    Retired->HydrologyFactOwner->bCanceled.Store(true);
                    CompleteBuildGate(*Retired, nullptr, TEXT("Canceled"));
                    Storage.Builds.Remove(InKey);
                }
            }
        }
		OutError = TEXT("Canceled");
		return false;
	}
	if (bHydrologyResetting.Load())
	{
		OutError = TEXT("Yielded: hydrology macro fact invalidation in progress");
		return false;
	}
	const uint64 Generation = HydrologyGeneration.Load();
	if (!BindHydrologyRecipe(InConfig->Recipe->RecipeHash, InConfig->Recipe->AlgorithmVersion, OutError, Generation))
	{
		return false;
	}
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyMacroFactLookup);
        const FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
        FReadScopeLock Scope(Shard.Lock);
        if (const auto* Existing = (Shard.*InStorage).Values.Find(InKey))
        {
            if ((*Existing)->Generation == Generation && !bHydrologyResetting.Load())
            {
                OutResult = *Existing;
                return true;
            }
        }
    }
	if (!bAllowGameThreadBuilds && IsInGameThread())
	{
		OutError = TEXT("DependencyNotReady: hydrology macro fact");
		return false;
	}
	FVoxelGenerationConsumerKey Consumer;
	if (!ResolveConsumer(Consumer, OutError))
	{
		return false;
	}
	FVoxelGenerationRequiredSourceScope CacheSources(Resources.Get(), this, EnumerateCacheRequiredSources);
	FVoxelGenerationRequiredSourceScope ConfigSources(Resources.Get(), &InConfig,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Config = *static_cast<const TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe>*>(InContext);
			FVoxelGenerationRequiredSourceScope::VisitLease(Config->InputLease.Get(), InVisit);
			FVoxelGenerationRequiredSourceScope::VisitLease(Config->RecipeInputLease.Get(), InVisit);
		});
	struct FOutputSource
	{
		const TSharedPtr<const ResultType, ESPMode::ThreadSafe>& Graph;
		const FVoxelTerrainResources* Resources;
	};
	const FOutputSource Output{OutResult, Resources.Get()};
	FVoxelGenerationRequiredSourceScope OutputSources(Resources.Get(), &Output,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Source = *static_cast<const FOutputSource*>(InContext);
			if (Source.Graph && Source.Graph->ResourceLease && Source.Resources && Source.Graph->ResourceLease->IsOwnedBy(*Source.Resources))
			{
				FVoxelGenerationRequiredSourceScope::VisitLease(Source.Graph->ResourceLease.Get(), InVisit);
			}
		});
	FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	auto& Storage = Shard.*InStorage;
	TSharedPtr<FBuildGate, ESPMode::ThreadSafe> Gate;
	{
		FWriteScopeLock Scope(Shard.Lock);
		if (Generation != HydrologyGeneration.Load() || bHydrologyResetting.Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		if (const auto* Existing = Storage.Values.Find(InKey))
		{
			OutResult = *Existing;
			return true;
		}
		if (const auto* Existing = Storage.Builds.Find(InKey))
		{
			Gate = *Existing;
			if (Gate->bAdvancingHydrology)
			{
				constexpr auto Producer = []()
				{
					if constexpr (std::is_same_v<BuildType, FVoxelHydrologyNetworkSearch>) return EVoxelHydrologyProducer::Control;
					else if constexpr (std::is_same_v<BuildType, FVoxelHydrologyNetworkRunoffBuild>) return EVoxelHydrologyProducer::Runoff;
					else if constexpr (std::is_same_v<BuildType, FVoxelHydrologySourceBucketBuild>) return EVoxelHydrologyProducer::SourceBucket;
					else if constexpr (std::is_same_v<BuildType, FVoxelHydrologySourcePlanBuild>) return EVoxelHydrologyProducer::Sources;
					else if constexpr (std::is_same_v<BuildType, FVoxelHydrologyChannelPlanBuild>) return EVoxelHydrologyProducer::Channels;
					else
					{
						static_assert(std::is_same_v<BuildType, FVoxelHydrologyComponentBuild>);
						return EVoxelHydrologyProducer::Component;
					}
				}();
				FVoxelHydrologyWaitScope::Observe(Producer,
					TSharedPtr<const TAtomic<uint64>, ESPMode::ThreadSafe>(Gate, &Gate->HydrologyAvailability));
				OutError = TEXT("Yielded: hydrology macro fact has an active worker");
				return false;
			}
		}
		else
		{
			if (!PrepareControlStorage(Storage.Values, Storage.Builds, Storage.Keys,
				Storage.Backing, ControlBackingCapacity, 1, 1, Resources, ControlConsumer, OutError))
			{
				return false;
			}
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> GateLease;
			if (Resources)
			{
				FVoxelGenerationRequiredCapacity Required;
				if (!FVoxelGenerationRequiredSourceScope::Collect(*Resources, nullptr, Required, OutError))
				{
					return false;
				}
				const auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input,
					VoxelBoundedAllocation::WorkerSharedBytes<FBuildGate>(), GateLease,
					0, Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
				if (Admission != EVoxelTerrainResourceAdmission::Granted)
				{
					OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ?
						TEXT("CapacityBlocked: hydrology macro fact gate") : TEXT("CapacityUnachievable: hydrology macro fact gate");
					return false;
				}
			}
			FVoxelGenerationRequiredSourceScope GateSource(Resources.Get(), GateLease.Get());
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Working;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Resident;
			if (!AcquireHydrologyBody(Resources, Consumer, VoxelBoundedAllocation::WorkerSharedBytes<THydrologyFactOwner<BuildType, ResultType>>(), Working, Resident, OutError))
			{
				return false;
			}
			Gate = GateLease ? VoxelBoundedAllocation::MakeWorkerShared<FBuildGate>(GateLease) : MakeShared<FBuildGate, ESPMode::ThreadSafe>();
			Gate->HydrologyFactOwner = Working ? VoxelBoundedAllocation::MakeWorkerShared<THydrologyFactOwner<BuildType, ResultType>>(Working, InConfig, Consumer, Generation) :
				MakeShared<THydrologyFactOwner<BuildType, ResultType>, ESPMode::ThreadSafe>(InConfig, Consumer, Generation);
			Gate->HydrologyFactOwner->BodyLease = MoveTemp(Working);
			Gate->HydrologyFactOwner->ResidentReservation = MoveTemp(Resident);
			Storage.Builds.Add(InKey, Gate);
		}
		Gate->bAdvancingHydrology = true;
	}
	const auto Owner = StaticCastSharedPtr<THydrologyFactOwner<BuildType, ResultType>>(Gate->HydrologyFactOwner);
	Owner->Resources = Resources.Get();
	const FVoxelGenerationRequiredSource GateRoot{Gate.Get(), 0, EVoxelTerrainResourcePool::Input, VoxelBoundedAllocation::WorkerSharedBytes<FBuildGate>()};
	FVoxelGenerationRequiredSourceScope GateSource(Resources.Get(), &GateRoot,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			InVisit(*static_cast<const FVoxelGenerationRequiredSource*>(InContext));
		});
	FVoxelGenerationRequiredSourceScope OwnerSources(Resources.Get(), Owner.Get(),
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			static_cast<const THydrologyFactOwner<BuildType, ResultType>*>(InContext)->VisitSources(InVisit);
		});
	FVoxelGenerationAllocationScope Allocation(Resources, Owner->Consumer, Owner->BodyLease, Owner->ResidentReservation,
		VoxelBoundedAllocation::WorkerSharedBytes<THydrologyFactOwner<BuildType, ResultType>>(), Owner->GetAllocatedBytes());
	bool bTerminal = false;
	ON_SCOPE_EXIT
	{
		FWriteScopeLock Scope(Shard.Lock);
		Gate->bAdvancingHydrology = false;
		++Gate->HydrologyAvailability;
		if (bTerminal)
		{
			const auto* Current = Storage.Builds.Find(InKey);
			if (Current && *Current == Gate)
			{
				CompleteBuildGate(*Gate, nullptr, OutError);
				Storage.Builds.Remove(InKey);
			}
		}
	};
	const auto Stop = [&](const FString& InError)
	{
		OutError = InError;
		bTerminal = !OutError.StartsWith(TEXT("Yielded")) && !OutError.StartsWith(TEXT("CapacityBlocked"));
		return false;
	};
	if (!Allocation.Check(OutError))
	{
		return Stop(OutError);
	}
	if (Owner->bCanceled.Load() || Generation != HydrologyGeneration.Load())
	{
		return Stop(TEXT("Canceled"));
	}
    if (!Owner->bInitialized)
    {
        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyMacroFactInitialize);
        if (!InInitialize(*Owner, OutError))
        {
            Owner->ReleaseSliceDependencies();
            return Stop(OutError);
        }
        Owner->bInitialized = true;
    }
	if (!Owner->bReady)
	{
        EVoxelHydrologyRegionStep Step;
        {
            if constexpr (std::is_same_v<BuildType, FVoxelHydrologyNetworkSearch>)
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyFactControl);
                Step = InAdvance(*Owner, OutError);
            }
            else if constexpr (std::is_same_v<BuildType, FVoxelHydrologyNetworkRunoffBuild>)
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyFactRunoff);
                Step = InAdvance(*Owner, OutError);
            }
            else if constexpr (std::is_same_v<BuildType, FVoxelHydrologySourceBucketBuild>)
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyFactSourceBucket);
                Step = InAdvance(*Owner, OutError);
            }
            else if constexpr (std::is_same_v<BuildType, FVoxelHydrologySourcePlanBuild>)
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyFactSources);
                Step = InAdvance(*Owner, OutError);
            }
            else if constexpr (std::is_same_v<BuildType, FVoxelHydrologyChannelPlanBuild>)
            {
                TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyFactChannel);
                Step = InAdvance(*Owner, OutError);
            }
            else
            {
                static_assert(std::is_same_v<BuildType, FVoxelHydrologyComponentBuild>);
                TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_HydrologyComponentOwnerBatch, InBatchDeadline > 0.0);
                for (int32 Iteration = 0; ; ++Iteration)
                {
                    {
                        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyFactComponent);
                        Step = InAdvance(*Owner, OutError);
                    }
                    if (Step != EVoxelHydrologyRegionStep::Yielded || InBatchDeadline <= 0.0 ||
                        !OutError.StartsWith(TEXT("YieldedImmediate:"))) break;
                    if (FVoxelHydrologyWaitScope::HasBlockedProducer())
                    {
                        OutError = TEXT("Yielded: hydrology component awaits a shared producer");
                        break;
                    }
                    if (Iteration >= 31 || !FVoxelGenerationPlanningReadScope::CanPublish() ||
                        FPlatformTime::Seconds() >= InBatchDeadline) break;

                    // Each original slice drops its temporary readers and checks both real byte grants.
                    // The key's producer stays reserved across consecutive runnable slices; the shard lock is free.
                    Owner->ReleaseSliceDependencies();
                    if ((InCancel && InCancel->Load()) || Owner->bCanceled.Load() || Generation != HydrologyGeneration.Load() ||
                        bHydrologyResetting.Load() || (Resources && Resources->GetControlConsumer().IsValid() &&
                            Resources->GetControlConsumer().WorldEpoch != Owner->Consumer.WorldEpoch)) return Stop(TEXT("Canceled"));
                    if (!Allocation.ValidateRetainedBytes(Owner->GetAllocatedBytes(), OutError)) return Stop(OutError);
                    OutError.Reset();
                }
            }
        }
        Owner->ReleaseSliceDependencies();
        if constexpr (std::is_same_v<BuildType, FVoxelHydrologyNetworkRunoffBuild>)
        {
            const double Now = FPlatformTime::Seconds();
			if (Now - Owner->LastDiagnosticSeconds >= 5.0 || Step == EVoxelHydrologyRegionStep::Ready)
            {
                Owner->LastDiagnosticSeconds = Now;
                int32 PinnedRegionGraphs = 0;
                for (const auto& Held : Owner->Dependencies) if (Held.Graph) ++PinnedRegionGraphs;
                UE_LOG(LogTemp, Display, TEXT("Voxel macro runoff progress: epoch=%llu region=(%d,%d) nodes=%d graphReaders=%d working=%llu step=%d controlProbeReads=%llu controlProbeHits=%llu controlSameCellAfterMiss=%llu pinnedRegionGraphs=%d status=%s"),
                    Owner->Consumer.WorldEpoch, InKey.Coordinate.X, InKey.Coordinate.Y, Owner->Build->GetNodeCount(),
                    Owner->Dependencies.Num(), Owner->GetAllocatedBytes(), int32(Step), Owner->ControlProbeReads, Owner->ControlProbeHits,
                    Owner->ControlProbeSameCellAfterMiss, PinnedRegionGraphs, *OutError);
				if (Step == EVoxelHydrologyRegionStep::Ready)
					UE_LOG(LogTemp, Display, TEXT("Voxel runoff lifecycle: event=Ready generation=%llu region=(%d,%d) lease=%llu attempt=%llu fingerprint=%llu"),
						Generation, InKey.Coordinate.X, InKey.Coordinate.Y, Owner->BodyLease ? Owner->BodyLease->Serial() : 0,
						Owner->Consumer.RequestSerial, Owner->Build->GetResult().Fingerprint);
            }
        }
		if ((InCancel && InCancel->Load()) || Owner->bCanceled.Load() || Generation != HydrologyGeneration.Load())
		{
			return Stop(TEXT("Canceled"));
		}
		if (!Allocation.ValidateRetainedBytes(Owner->GetAllocatedBytes(), OutError))
		{
			return Stop(OutError);
		}
		if (Step == EVoxelHydrologyRegionStep::NeedInput || Step == EVoxelHydrologyRegionStep::Yielded)
		{
			if (OutError.StartsWith(TEXT("DependencyNotReady"))) OutError = TEXT("YieldedImmediate: ") + OutError;
			return Stop(OutError.IsEmpty() ? TEXT("YieldedImmediate: hydrology macro dependency") : OutError);
		}
		if (Step != EVoxelHydrologyRegionStep::Ready)
		{
			return Stop(OutError);
		}
		if constexpr (std::is_same_v<BuildType, FVoxelHydrologyComponentBuild>)
		{
			const uint64 BeforeTakeResult = Owner->GetAllocatedBytes();
			if (Owner->Build.IsSet())
			{
				Owner->Result = Owner->Build->TakeResult();
				Owner->Build.Reset();
			}
			Allocation.ReleaseRetainedBytes(BeforeTakeResult - Owner->GetAllocatedBytes());
			if (!Allocation.ValidateRetainedBytes(Owner->GetAllocatedBytes(), OutError)) return Stop(OutError);
			UE_LOG(LogTemp, Display, TEXT("Voxel component lifecycle: event=Ready epoch=%llu region=(%d,%d) lease=%llu fingerprint=%llu bytes=%llu"),
				Owner->Consumer.WorldEpoch, Owner->Result.Key.X, Owner->Result.Key.Y,
				Owner->BodyLease ? Owner->BodyLease->Serial() : 0, Owner->Result.Fingerprint, Owner->GetAllocatedBytes());
		}
		else
		{
			Owner->Result = Owner->Build->TakeResult();
			Owner->Build.Reset();
		}
		VoxelGenerationAllocation::FreeRetainedArray(Owner->Dependencies);
		Owner->Config.Reset();
		Owner->bReady = true;
	}
	{
		FWriteScopeLock Scope(Shard.Lock);
		const auto* Current = Storage.Builds.Find(InKey);
		if (!Current || *Current != Gate || Gate->bCompleted || Owner->bCanceled.Load() ||
			Generation != HydrologyGeneration.Load() || bHydrologyResetting.Load() || (InCancel && InCancel->Load()))
		{
			return Stop(TEXT("Canceled"));
		}
		Owner->Result.ResourceLease = Owner->BodyLease;
		if (Owner->BodyLease && !Owner->BodyLease->CommitReservation(Owner->ResidentReservation.ToSharedRef(), CacheBodyOwner(ControlConsumer, InKey)))
		{
			return Stop(TEXT("CapacityBlocked: hydrology macro fact publication"));
		}
		const TSharedPtr<const ResultType, ESPMode::ThreadSafe> Published(Owner, &Owner->Result);
		check(Storage.Values.Num() < Storage.Backing.ValuesCapacity);
		check(Storage.Keys.Num() < Storage.Backing.KeysCapacity);
		Storage.Values.Add(InKey, Published);
		Storage.Keys.Add(InKey);
		if constexpr (std::is_same_v<BuildType, FVoxelHydrologyNetworkSearch>)
			++HydrologyControlPublicationRevision;
		if constexpr (std::is_same_v<BuildType, FVoxelHydrologyComponentBuild>)
			UE_LOG(LogTemp, Display, TEXT("Voxel component lifecycle: event=Published epoch=%llu region=(%d,%d) lease=%llu publishedLease=%llu fingerprint=%llu"),
				Owner->Consumer.WorldEpoch, Owner->Result.Key.X, Owner->Result.Key.Y,
				Owner->BodyLease ? Owner->BodyLease->Serial() : 0,
				Published->ResourceLease ? Published->ResourceLease->Serial() : 0, Published->Fingerprint);
		if constexpr (std::is_same_v<BuildType, FVoxelHydrologyNetworkRunoffBuild>)
			UE_LOG(LogTemp, Display, TEXT("Voxel runoff lifecycle: event=Published generation=%llu region=(%d,%d) lease=%llu attempt=%llu fingerprint=%llu"),
				Generation, InKey.Coordinate.X, InKey.Coordinate.Y, Owner->BodyLease ? Owner->BodyLease->Serial() : 0,
				Owner->Consumer.RequestSerial, Owner->Result.Fingerprint);
		if (Owner->BodyLease)
		{
			Owner->BodyLease->MarkPublished();
		}
		CompleteBuildGate(*Gate, Published, FString());
		Storage.Builds.Remove(InKey);
		OutResult = Published;
	}
	OutError.Reset();
	return true;
}


bool FVoxelGenerationPlanCache::FindHydrologyControl(const FIntPoint& InCell, const FVoxelGenerationRuntimeConfig& InConfig,
    const uint64 InGeneration,
    TSharedPtr<const FVoxelHydrologyNetworkResult, ESPMode::ThreadSafe>& OutResult) const
{
    OutResult.Reset();
    {
        FReadScopeLock Scope(RetentionLock);
        if (!InConfig.Recipe || HydrologyRecipeHash != InConfig.Recipe->RecipeHash ||
            HydrologyAlgorithmVersion != InConfig.Recipe->AlgorithmVersion) return false;
    }
    const int32 InCellSize = InConfig.Recipe->Settings.HydrologyCellSize;
    const int32 InRegionSide = InConfig.Recipe->Settings.HydrologyRegionSide;
    if (InCellSize <= 0 || InRegionSide <= 0 || InRegionSide > 4096 || !InGeneration ||
        InGeneration != HydrologyGeneration.Load() || bHydrologyResetting.Load()) return false;
    const int64 Minimum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, InCellSize);
    const int64 Maximum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMaxExclusive - 1, InCellSize);
    if (InCell.X < Minimum || InCell.Y < Minimum || InCell.X > Maximum || InCell.Y > Maximum) return false;
    const auto Read = [&](const FVoxelHydrologyNetworkKey& InKey)
    {
        const FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
        {
            FReadScopeLock Scope(Shard.Lock);
            const auto* Cached = Shard.HydrologyControls.Values.Find(InKey);
            if (Cached && (*Cached)->Generation == InGeneration && (*Cached)->Find(InCell)) OutResult = *Cached;
        }
        if (InGeneration != HydrologyGeneration.Load() || bHydrologyResetting.Load()) OutResult.Reset();
        return OutResult.IsValid();
    };
    if (Read({InCell, false})) return true;
    const FIntPoint Coordinate(VoxelGeneration::FloorDivide(InCell.X, InRegionSide),
        VoxelGeneration::FloorDivide(InCell.Y, InRegionSide));
    static const FIntPoint Offsets[] = {FIntPoint(0, 0), FIntPoint(-1, 0), FIntPoint(1, 0),
        FIntPoint(0, -1), FIntPoint(0, 1), FIntPoint(-1, -1), FIntPoint(1, -1), FIntPoint(-1, 1), FIntPoint(1, 1)};
    for (const FIntPoint& Offset : Offsets)
    {
        const int64 X = (int64(Coordinate.X) + Offset.X) * InRegionSide;
        const int64 Y = (int64(Coordinate.Y) + Offset.Y) * InRegionSide;
        if (X > Maximum || Y > Maximum || X + InRegionSide <= Minimum || Y + InRegionSide <= Minimum) continue;
        // 物理核心左上角始终是保留边界节点，与整区请求的 Nodes[0] 身份一致。
        const FIntPoint Seed(int32(FMath::Max(Minimum, X)), int32(FMath::Max(Minimum, Y)));
        if (Read({Seed, true})) return true;
    }
    return false;
}

bool FVoxelGenerationPlanCache::AdvanceHydrologyControl(const FVoxelHydrologyNetworkKey& InKey,
    TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
    FVoxelHydrologyMacroInput::FTileLookup InLookup, FVoxelHydrologyMacroInput::FRequestTile InRequestTile,
    TSharedPtr<const FVoxelHydrologyNetworkResult, ESPMode::ThreadSafe>& OutResult,
    FString& OutError, const TAtomic<bool>* InCancel, const double InDeadlineSeconds)
{
    using FOwner = THydrologyFactOwner<FVoxelHydrologyNetworkSearch, FVoxelHydrologyNetworkResult>;
    const auto Initialize = [&](FOwner& InOwner, FString& InError)
    {
        const auto& Settings = InConfig->Recipe->Settings;
        return InKey.bEntireRegion
            ? InOwner.Build->InitializeRegion(InKey.Seed, Settings.HydrologyCellSize, Settings.HydrologyRegionSide, InOwner.Generation, InError)
            : InOwner.Build->Initialize(InKey.Seed, Settings.HydrologyCellSize, Settings.HydrologyRegionSide, InOwner.Generation, InError);
    };
    const auto Advance = [&](FOwner& InOwner, FString& InError)
    {
        const auto Reader = [&](const FIntPoint& InCoordinate, const FVoxelHydrologyRegionGraph*& OutGraph, FString& ReadError)
        {
            if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() || InOwner.Generation != HydrologyGeneration.Load())
            {
                ReadError = TEXT("Canceled");
                return EVoxelHydrologyClosureRead::Failed;
            }
            if (const auto* Pinned = InOwner.FindPinnedGraph(InCoordinate, InConfig->Recipe->Settings.HydrologyRegionSide))
            {
                OutGraph = Pinned;
                ReadError.Reset();
                return EVoxelHydrologyClosureRead::Ready;
            }
            FVoxelHydrologyRegionGraphPtr Graph;
            if (!AdvanceHydrologyGraph({InCoordinate}, InConfig, InLookup, InRequestTile, Graph, ReadError, InCancel))
                return ReadError.StartsWith(TEXT("Yielded")) || ReadError.StartsWith(TEXT("DependencyNotReady"))
                    ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
            if (!InOwner.Pin(Graph, ReadError, true)) return EVoxelHydrologyClosureRead::Failed;
            OutGraph = Graph.Get();
            return EVoxelHydrologyClosureRead::Ready;
        };
        const auto Step = InOwner.Build->Advance(InOwner.Generation, Reader, 4096, InError, &InOwner.bCanceled,
            InDeadlineSeconds > 0.0 ? InDeadlineSeconds : FPlatformTime::Seconds() + 0.001);
        switch (Step)
        {
        case EVoxelHydrologyNetworkStep::Ready: return EVoxelHydrologyRegionStep::Ready;
        case EVoxelHydrologyNetworkStep::Yielded: return EVoxelHydrologyRegionStep::Yielded;
        case EVoxelHydrologyNetworkStep::NeedInput: return EVoxelHydrologyRegionStep::NeedInput;
        case EVoxelHydrologyNetworkStep::CapacityBlocked: return EVoxelHydrologyRegionStep::CapacityBlocked;
        case EVoxelHydrologyNetworkStep::Canceled: return EVoxelHydrologyRegionStep::Canceled;
        default: return EVoxelHydrologyRegionStep::Failed;
        }
    };
    const uint64 RequestedGeneration = HydrologyGeneration.Load();
    const bool bReady = AdvanceHydrologyFact<FVoxelHydrologyNetworkSearch, FVoxelHydrologyNetworkResult>(InKey, InConfig,
        &FPlanShard::HydrologyControls, Initialize, Advance, OutResult, OutError, InCancel);
    // 构建者取消可使共享门退休；未取消的同代读者应重新接纳，不能被连带取消。
    if (!bReady && OutError == TEXT("Canceled") && !(InCancel && InCancel->Load()) &&
        RequestedGeneration == HydrologyGeneration.Load() && !bHydrologyResetting.Load())
        OutError = TEXT("YieldedImmediate: shared control producer retired");
    return bReady;
}

bool FVoxelGenerationPlanCache::AdvanceHydrologyRunoff(const FVoxelHydrologyRegionKey& InKey,
    TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
    FVoxelHydrologyMacroInput::FTileLookup InLookup, FVoxelHydrologyMacroInput::FRequestTile InRequestTile,
    TSharedPtr<const FVoxelHydrologyNetworkRunoff, ESPMode::ThreadSafe>& OutResult,
    FString& OutError, const TAtomic<bool>* InCancel)
{
    using FOwner = THydrologyFactOwner<FVoxelHydrologyNetworkRunoffBuild, FVoxelHydrologyNetworkRunoff>;
    const auto ReadGraph = [&](FOwner& InOwner, const FIntPoint& InCoordinate, const FVoxelHydrologyRegionGraph*& OutGraph, FString& InError)
    {
        if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() || InOwner.Generation != HydrologyGeneration.Load())
        {
            InError = TEXT("Canceled");
            return EVoxelHydrologyClosureRead::Failed;
        }
        // 正文已经由本 owner 的真实依赖租约固定，无需每个节点再绑定配方及争用缓存锁。
        if (const auto* Pinned = InOwner.FindPinnedGraph(InCoordinate, InConfig->Recipe->Settings.HydrologyRegionSide))
        {
            OutGraph = Pinned;
            InError.Reset();
            return EVoxelHydrologyClosureRead::Ready;
        }
        FVoxelHydrologyRegionGraphPtr Graph;
        bool bRequestedGraph = false;
        if (!AdvanceHydrologyGraph(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Graph, InError, InCancel, &bRequestedGraph))
        {
            // 当前游标已经被实际的物理邻图阻塞。目标径流会读取每个边界节点的四向物理连边，
            // 可同时接纳其余有效面，且不添加对角区域或推测控制搜索范围。
            const int64 OffsetX = int64(InCoordinate.X) - InKey.Coordinate.X;
            const int64 OffsetY = int64(InCoordinate.Y) - InKey.Coordinate.Y;
            if (bRequestedGraph && FMath::Abs(OffsetX) + FMath::Abs(OffsetY) == 1)
            {
                const auto* RootGraph = InOwner.FindPinnedGraph(InKey.Coordinate, InConfig->Recipe->Settings.HydrologyRegionSide);
                const uint8 ProvenFaces = RootGraph ? RootGraph->RetainedBoundaryFaces : 0;
                static const FIntPoint Faces[] = {FIntPoint(-1, 0), FIntPoint(1, 0), FIntPoint(0, -1), FIntPoint(0, 1)};
                for (int32 Index = 0; Index < UE_ARRAY_COUNT(Faces); ++Index)
                {
                    const FIntPoint Face = Faces[Index];
                    if (!(ProvenFaces & (1 << Index)) || (Face.X == OffsetX && Face.Y == OffsetY)) continue;
                    FVoxelHydrologyRegionKey Neighbor;
                    if (!TryGetHydrologyFaceKey(InKey, Face, Neighbor) ||
                        !FVoxelHydrologyMacroInput::IsRegion(Neighbor, InConfig->Recipe->Settings) ||
                        InOwner.FindPinnedGraph(Neighbor.Coordinate, InConfig->Recipe->Settings.HydrologyRegionSide)) continue;
                    FVoxelHydrologyRegionGraphPtr Other;
                    if (!FindHydrologyGraph(Neighbor, Other))
                    {
                        TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyGraphSiblingRequest);
                        if (!(*ScheduledHydrologyGraphReads->Request)(Neighbor, InError)) return EVoxelHydrologyClosureRead::Failed;
                    }
                }
            }
            return InError.StartsWith(TEXT("Yielded")) || InError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
        }
        if (!InOwner.Pin(Graph, InError, true)) return EVoxelHydrologyClosureRead::Failed;
        OutGraph = Graph.Get();
        return EVoxelHydrologyClosureRead::Ready;
    };
    const auto Initialize = [&](FOwner& InOwner, FString& InError)
    {
        const auto& Settings = InConfig->Recipe->Settings;
        return InOwner.Build->Initialize(InKey.Coordinate, Settings.HydrologyCellSize, Settings.HydrologyRegionSide, InOwner.Generation, InError);
    };
    const auto Advance = [&](FOwner& InOwner, FString& InError)
    {
        const double Deadline = FPlatformTime::Seconds() + 0.002;
        const auto Reader = [&](const FIntPoint& InCoordinate, const FVoxelHydrologyRegionGraph*& OutGraph, FString& ReadError)
        {
            return ReadGraph(InOwner, InCoordinate, OutGraph, ReadError);
        };
        if (InOwner.Build->GetNodeCount() == 0)
        {
            // Runoff visits every retained node, including each physical border. Their neighboring graphs
            // are independent inputs even though the runoff traversal still visits them in canonical order.
            const auto& Settings = InConfig->Recipe->Settings;
            static const FIntPoint Faces[] = {FIntPoint(-1, 0), FIntPoint(1, 0), FIntPoint(0, -1), FIntPoint(0, 1)};
            constexpr int32 MaximumInputs = FVoxelHydrologyMacroInput::MaximumRegionInputTiles;
            if (!InOwner.FindPinnedGraph(InKey.Coordinate, Settings.HydrologyRegionSide))
            {
                FVoxelHydrologyRegionGraphPtr RootGraph;
                if (FindHydrologyGraph(InKey, RootGraph))
                {
                    // 等待边界拓扑期间也要保留首个径流节点已经可用的图。
                    if (!InOwner.Pin(RootGraph, InError, true)) return EVoxelHydrologyRegionStep::Failed;
                }
            }
            TArray<FVoxelHydrologyRegionKey, TFixedAllocator<MaximumInputs>> Missing;
            for (const FIntPoint& Face : Faces)
            {
                FVoxelHydrologyRegionKey Neighbor;
                if (!TryGetHydrologyFaceKey(InKey, Face, Neighbor)) continue;
                FIntPoint First, Last;
                if (!FVoxelHydrologyMacroInput::GetRegionInputRange(Neighbor, Settings, First, Last)) continue;
                FVoxelHydrologyRegionGraphPtr CachedGraph;
                if (FindHydrologyGraph(Neighbor, CachedGraph)) continue;

                for (int32 Y = First.Y; Y <= Last.Y && Missing.Num() < MaximumInputs; ++Y)
                {
                    for (int32 X = First.X; X <= Last.X && Missing.Num() < MaximumInputs; ++X)
                    {
                        const FVoxelHydrologyRegionKey Tile{FIntPoint(X, Y)};
                        if (!Missing.Contains(Tile) && !InLookup(Tile)) Missing.Add(Tile);
                    }
                }
                if (Missing.Num() == MaximumInputs) break;
            }
            for (const FVoxelHydrologyRegionKey& Tile : Missing)
            {
                if (!InRequestTile(Tile, InError)) return EVoxelHydrologyRegionStep::Failed;
            }
            if (!Missing.IsEmpty())
            {
                InError = TEXT("YieldedImmediate: hydrology runoff boundary topology");
                return EVoxelHydrologyRegionStep::NeedInput;
            }
        }
        const auto ReadControl = [&](const FIntPoint& InCell, FVoxelHydrologyNetworkCell& OutControl, FString& ReadError)
        {
            ReadError.Reset();
            if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() ||
                InOwner.Generation != HydrologyGeneration.Load() || bHydrologyResetting.Load())
            {
                ReadError = TEXT("Canceled");
                return EVoxelHydrologyClosureRead::Failed;
            }
            if (const auto* Pinned = InOwner.ReadPinnedControl(InCell, ReadError))
            {
                OutControl = *Pinned;
                ReadError.Reset();
                return EVoxelHydrologyClosureRead::Ready;
            }
            if (!ReadError.IsEmpty()) return EVoxelHydrologyClosureRead::Failed;
            const int32 Side = InConfig->Recipe->Settings.HydrologyRegionSide;
            TSharedPtr<const FVoxelHydrologyNetworkResult, ESPMode::ThreadSafe> Controls;
            const uint64 Publication = HydrologyControlPublicationRevision.Load();
            const bool bSameMiss = InOwner.bLastControlProbeMiss && InOwner.LastControlProbeMissCell == InCell;
            if (bSameMiss) ++InOwner.ControlProbeSameCellAfterMiss;
            // 同代且未发布新控制事实时，直接继续原构建门，避免每次续跑扫描相同的邻区缓存。
            bool bFoundControl = false;
            if (!bSameMiss || InOwner.LastControlProbeMissRevision != Publication)
            {
                ++InOwner.ControlProbeReads;
                TRACE_CPUPROFILER_EVENT_SCOPE_CONDITIONAL(Voxel_HydrologyFindControlSample, (InOwner.ControlProbeReads & 1023) == 0);
                bFoundControl = FindHydrologyControl(InCell, *InConfig, InOwner.Generation, Controls);
                InOwner.bLastControlProbeMiss = !bFoundControl;
                InOwner.LastControlProbeMissCell = InCell;
                InOwner.LastControlProbeMissRevision = Publication;
            }
            if (bFoundControl)
            {
                ++InOwner.ControlProbeHits;
            }
            else
            {
                const FIntPoint Coordinate(VoxelGeneration::FloorDivide(InCell.X, Side), VoxelGeneration::FloorDivide(InCell.Y, Side));
                const FVoxelHydrologyRegionGraph* Graph = nullptr;
                const auto Read = Reader(Coordinate, Graph, ReadError);
                if (Read != EVoxelHydrologyClosureRead::Ready) return Read;
                const bool bEntireRegion = Coordinate == InKey.Coordinate;
                const FVoxelHydrologyNetworkKey Key{bEntireRegion ? Graph->Nodes[0].Cell : InCell, bEntireRegion};
                if (!AdvanceHydrologyControl(Key, InConfig, InLookup, InRequestTile, Controls, ReadError, &InOwner.bCanceled, Deadline))
                    return ReadError.StartsWith(TEXT("Yielded")) || ReadError.StartsWith(TEXT("DependencyNotReady"))
                        ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
            }
            // 先借入正文；ReadPinnedControl 只保留最近实际使用的一份跨片工作集。
            if (!InOwner.Pin(Controls, ReadError)) return EVoxelHydrologyClosureRead::Failed;
            const auto* Cell = InOwner.ReadPinnedControl(InCell, ReadError);
            if (!Cell)
            {
                if (ReadError.IsEmpty()) ReadError = TEXT("Hydrology shared control proof does not contain the required node");
                return EVoxelHydrologyClosureRead::Failed;
            }
            OutControl = *Cell;
            return EVoxelHydrologyClosureRead::Ready;
        };
        return InOwner.Build->Advance(InOwner.Generation, Reader, ReadControl, 4096, InError, &InOwner.bCanceled, Deadline);
    };
    return AdvanceHydrologyFact<FVoxelHydrologyNetworkRunoffBuild, FVoxelHydrologyNetworkRunoff>(InKey, InConfig,
        &FPlanShard::HydrologyRunoff, Initialize, Advance, OutResult, OutError, InCancel);
}

bool FVoxelGenerationPlanCache::AdvanceHydrologySourceBucket(const FVoxelHydrologyRegionKey& InKey,
    TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
    FVoxelHydrologyMacroInput::FTileLookup InLookup, FVoxelHydrologyMacroInput::FRequestTile InRequestTile,
    TSharedPtr<const FVoxelHydrologySourceBucket, ESPMode::ThreadSafe>& OutResult,
    FString& OutError, const TAtomic<bool>* InCancel)
{
    using FOwner = THydrologyFactOwner<FVoxelHydrologySourceBucketBuild, FVoxelHydrologySourceBucket>;
    const auto ReadGraph = [&](FOwner& InOwner, const FIntPoint& InCoordinate, const FVoxelHydrologyRegionGraph*& OutGraph, FString& InError)
    {
        InOwner.KeepRegionInputs(InCoordinate);
        if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() || InOwner.Generation != HydrologyGeneration.Load())
        {
            InError = TEXT("Canceled");
            return EVoxelHydrologyClosureRead::Failed;
        }
        // 正文已经由本 owner 的真实依赖租约固定，无需每个节点再绑定配方及争用缓存锁。
        if (const auto* Pinned = InOwner.FindPinnedGraph(InCoordinate, InConfig->Recipe->Settings.HydrologyRegionSide))
        {
            OutGraph = Pinned;
            InError.Reset();
            return EVoxelHydrologyClosureRead::Ready;
        }
        FVoxelHydrologyRegionGraphPtr Graph;
        if (!AdvanceHydrologyGraph(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Graph, InError, InCancel))
            return InError.StartsWith(TEXT("Yielded")) || InError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
        if (!InOwner.PinRegion(Graph, InCoordinate, InError)) return EVoxelHydrologyClosureRead::Failed;
        OutGraph = Graph.Get();
        return EVoxelHydrologyClosureRead::Ready;
    };
    const auto ReadRunoff = [&](FOwner& InOwner, const FIntPoint& InCoordinate, const FVoxelHydrologyNetworkRunoff*& OutRunoff, FString& InError)
    {
        if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() || InOwner.Generation != HydrologyGeneration.Load())
        {
            InError = TEXT("Canceled");
            return EVoxelHydrologyClosureRead::Failed;
        }
        if (const auto* Pinned = InOwner.FindPinnedRunoff(InCoordinate))
        {
            OutRunoff = Pinned;
            InError.Reset();
            return EVoxelHydrologyClosureRead::Ready;
        }
        TSharedPtr<const FVoxelHydrologyNetworkRunoff, ESPMode::ThreadSafe> Runoff;
        if (!AdvanceHydrologyRunoff(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Runoff, InError, InCancel))
            return InError.StartsWith(TEXT("Yielded")) || InError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
        if (!InOwner.PinRegion(Runoff, InCoordinate, InError)) return EVoxelHydrologyClosureRead::Failed;
        OutRunoff = Runoff.Get();
        return EVoxelHydrologyClosureRead::Ready;
    };
    const auto Initialize = [&](FOwner& InOwner, FString& InError)
    {
        const auto& Settings = InConfig->Recipe->Settings;
        return InOwner.Build->Initialize(InKey.Coordinate, Settings, InOwner.Generation, InError);
    };
    const auto Advance = [&](FOwner& InOwner, FString& InError)
    {
        const auto Reader = [&](const FIntPoint& InCell, FVoxelHydrologySourceCell& OutCell, FString& ReadError)
        {
            const int32 Side = InConfig->Recipe->Settings.HydrologyRegionSide;
            const FIntPoint Coordinate(VoxelGeneration::FloorDivide(InCell.X, Side), VoxelGeneration::FloorDivide(InCell.Y, Side));
            const FVoxelHydrologyRegionGraph* Graph = nullptr;
            auto Read = ReadGraph(InOwner, Coordinate, Graph, ReadError);
            if (Read != EVoxelHydrologyClosureRead::Ready) return Read;
            const FVoxelHydrologyNetworkRunoff* Runoff = nullptr;
            Read = ReadRunoff(InOwner, Coordinate, Runoff, ReadError);
            if (Read != EVoxelHydrologyClosureRead::Ready) return Read;
            return Runoff->SampleSourceCell(*Graph, InCell, OutCell, ReadError) ? EVoxelHydrologyClosureRead::Ready : EVoxelHydrologyClosureRead::Failed;
        };
        return InOwner.Build->Advance(InOwner.Generation, Reader, 256, InError, &InOwner.bCanceled);
    };
    return AdvanceHydrologyFact<FVoxelHydrologySourceBucketBuild, FVoxelHydrologySourceBucket>(InKey, InConfig,
        &FPlanShard::HydrologySourceBucket, Initialize, Advance, OutResult, OutError, InCancel);
}

bool FVoxelGenerationPlanCache::AdvanceHydrologySources(const FVoxelHydrologyRegionKey& InKey,
    TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
    FVoxelHydrologyMacroInput::FTileLookup InLookup, FVoxelHydrologyMacroInput::FRequestTile InRequestTile,
    TSharedPtr<const FVoxelHydrologySourcePlan, ESPMode::ThreadSafe>& OutResult,
    FString& OutError, const TAtomic<bool>* InCancel)
{
    using FOwner = THydrologyFactOwner<FVoxelHydrologySourcePlanBuild, FVoxelHydrologySourcePlan>;
    const auto ReadGraph = [&](FOwner& InOwner, const FIntPoint& InCoordinate, const FVoxelHydrologyRegionGraph*& OutGraph, FString& InError)
    {
        if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() || InOwner.Generation != HydrologyGeneration.Load())
        {
            InError = TEXT("Canceled");
            return EVoxelHydrologyClosureRead::Failed;
        }
        // 正文已经由本 owner 的真实依赖租约固定，无需每个节点再绑定配方及争用缓存锁。
        if (const auto* Pinned = InOwner.FindPinnedGraph(InCoordinate, InConfig->Recipe->Settings.HydrologyRegionSide))
        {
            OutGraph = Pinned;
            InError.Reset();
            return EVoxelHydrologyClosureRead::Ready;
        }
        FVoxelHydrologyRegionGraphPtr Graph;
        if (!AdvanceHydrologyGraph(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Graph, InError, InCancel))
            return InError.StartsWith(TEXT("Yielded")) || InError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
        if (!InOwner.PinRegion(Graph, InCoordinate, InError)) return EVoxelHydrologyClosureRead::Failed;
        OutGraph = Graph.Get();
        return EVoxelHydrologyClosureRead::Ready;
    };
    const auto ReadRunoff = [&](FOwner& InOwner, const FIntPoint& InCoordinate, const FVoxelHydrologyNetworkRunoff*& OutRunoff, FString& InError)
    {
        if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() || InOwner.Generation != HydrologyGeneration.Load())
        {
            InError = TEXT("Canceled");
            return EVoxelHydrologyClosureRead::Failed;
        }
        if (const auto* Pinned = InOwner.FindPinnedRunoff(InCoordinate))
        {
            OutRunoff = Pinned;
            InError.Reset();
            return EVoxelHydrologyClosureRead::Ready;
        }
        TSharedPtr<const FVoxelHydrologyNetworkRunoff, ESPMode::ThreadSafe> Runoff;
        if (!AdvanceHydrologyRunoff(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Runoff, InError, InCancel))
            return InError.StartsWith(TEXT("Yielded")) || InError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
        if (!InOwner.PinRegion(Runoff, InCoordinate, InError)) return EVoxelHydrologyClosureRead::Failed;
        OutRunoff = Runoff.Get();
        return EVoxelHydrologyClosureRead::Ready;
    };
    const auto Initialize = [&](FOwner& InOwner, FString& InError)
    {
        const auto& Settings = InConfig->Recipe->Settings;
        const FVoxelHydrologyRegionGraph* Graph = nullptr;
        if (ReadGraph(InOwner, InKey.Coordinate, Graph, InError) != EVoxelHydrologyClosureRead::Ready) return false;
        const FVoxelHydrologyNetworkRunoff* Runoff = nullptr;
        if (ReadRunoff(InOwner, InKey.Coordinate, Runoff, InError) != EVoxelHydrologyClosureRead::Ready) return false;
        return InOwner.Build->Initialize(*Graph, *Runoff, Settings, InError);
    };
    const auto Advance = [&](FOwner& InOwner, FString& InError)
    {
        const FVoxelHydrologyRegionGraph* Graph = nullptr;
        if (InOwner.Build->NeedsGraph() && ReadGraph(InOwner, InKey.Coordinate, Graph, InError) != EVoxelHydrologyClosureRead::Ready) return EVoxelHydrologyRegionStep::NeedInput;
        const FVoxelHydrologyNetworkRunoff* Runoff = nullptr;
        if (InOwner.Build->NeedsRunoff() && ReadRunoff(InOwner, InKey.Coordinate, Runoff, InError) != EVoxelHydrologyClosureRead::Ready) return EVoxelHydrologyRegionStep::NeedInput;
        const auto Reader = [&](const FIntPoint& InCoordinate, const FVoxelHydrologySourceBucket*& OutBucket, FString& ReadError)
        {
            TSharedPtr<const FVoxelHydrologySourceBucket, ESPMode::ThreadSafe> Bucket;
            if (!AdvanceHydrologySourceBucket(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Bucket, ReadError, InCancel))
                return ReadError.StartsWith(TEXT("Yielded")) || ReadError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
            if (!InOwner.Pin(Bucket, ReadError)) return EVoxelHydrologyClosureRead::Failed;
            OutBucket = Bucket.Get();
            return EVoxelHydrologyClosureRead::Ready;
        };
        const auto Step = InOwner.Build->Advance(InOwner.Generation, Graph, Runoff, Reader, 256, InError, &InOwner.bCanceled);
        InOwner.KeepSourceScanInputs(InOwner.Build->NeedsGraph(), InOwner.Build->NeedsRunoff());
        return Step;
    };
    return AdvanceHydrologyFact<FVoxelHydrologySourcePlanBuild, FVoxelHydrologySourcePlan>(InKey, InConfig,
        &FPlanShard::HydrologySources, Initialize, Advance, OutResult, OutError, InCancel);
}

bool FVoxelGenerationPlanCache::AdvanceHydrologyChannels(const FVoxelHydrologyRegionKey& InKey,
    TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
    FVoxelHydrologyMacroInput::FTileLookup InLookup, FVoxelHydrologyMacroInput::FRequestTile InRequestTile,
    TSharedPtr<const FVoxelHydrologyChannelPlan, ESPMode::ThreadSafe>& OutResult,
    FString& OutError, const TAtomic<bool>* InCancel, const EVoxelHydrologyChannelDetail InDetail)
{
    using FOwner = THydrologyFactOwner<FVoxelHydrologyChannelPlanBuild, FVoxelHydrologyChannelPlan>;
    const auto ReadGraph = [&](FOwner& InOwner, const FIntPoint& InCoordinate, const FVoxelHydrologyRegionGraph*& OutGraph, FString& InError)
    {
        InOwner.KeepRegionInputs(InCoordinate, &InKey.Coordinate);
        if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() || InOwner.Generation != HydrologyGeneration.Load())
        {
            InError = TEXT("Canceled");
            return EVoxelHydrologyClosureRead::Failed;
        }
        // 正文已经由本 owner 的真实依赖租约固定，无需每个节点再绑定配方及争用缓存锁。
        if (const auto* Pinned = InOwner.FindPinnedGraph(InCoordinate, InConfig->Recipe->Settings.HydrologyRegionSide))
        {
            OutGraph = Pinned;
            InError.Reset();
            return EVoxelHydrologyClosureRead::Ready;
        }
        FVoxelHydrologyRegionGraphPtr Graph;
        if (!AdvanceHydrologyGraph(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Graph, InError, InCancel))
            return InError.StartsWith(TEXT("Yielded")) || InError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
        if (!InOwner.PinRegion(Graph, InCoordinate, InError)) return EVoxelHydrologyClosureRead::Failed;
        OutGraph = Graph.Get();
        return EVoxelHydrologyClosureRead::Ready;
    };
    const auto ReadRunoff = [&](FOwner& InOwner, const FIntPoint& InCoordinate, const FVoxelHydrologyNetworkRunoff*& OutRunoff, FString& InError)
    {
        if ((InCancel && InCancel->Load()) || InOwner.bCanceled.Load() || InOwner.Generation != HydrologyGeneration.Load())
        {
            InError = TEXT("Canceled");
            return EVoxelHydrologyClosureRead::Failed;
        }
        if (const auto* Pinned = InOwner.FindPinnedRunoff(InCoordinate))
        {
            OutRunoff = Pinned;
            InError.Reset();
            return EVoxelHydrologyClosureRead::Ready;
        }
        TSharedPtr<const FVoxelHydrologyNetworkRunoff, ESPMode::ThreadSafe> Runoff;
        if (!AdvanceHydrologyRunoff(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Runoff, InError, InCancel))
            return InError.StartsWith(TEXT("Yielded")) || InError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
        if (!InOwner.PinRegion(Runoff, InCoordinate, InError)) return EVoxelHydrologyClosureRead::Failed;
        OutRunoff = Runoff.Get();
        return EVoxelHydrologyClosureRead::Ready;
    };
    const auto Initialize = [&](FOwner& InOwner, FString& InError)
    {
        const auto& Settings = InConfig->Recipe->Settings;
        return InOwner.Build->Initialize(InKey.Coordinate, Settings.HydrologyCellSize, Settings.HydrologyRegionSide, InOwner.Generation, InError, InDetail);
    };
    const auto Advance = [&](FOwner& InOwner, FString& InError)
    {
        const auto Reader = [&](const FIntPoint& InCoordinate, FVoxelHydrologyChannelInputs& OutInputs, FString& ReadError)
        {
            auto Read = ReadGraph(InOwner, InCoordinate, OutInputs.Graph, ReadError);
            if (Read != EVoxelHydrologyClosureRead::Ready) return Read;
            Read = ReadRunoff(InOwner, InCoordinate, OutInputs.Runoff, ReadError);
            if (Read != EVoxelHydrologyClosureRead::Ready) return Read;
            if (const auto* Pinned = InOwner.FindPinnedSources(InCoordinate))
            {
                OutInputs.Sources = Pinned;
            }
            else
            {
                TSharedPtr<const FVoxelHydrologySourcePlan, ESPMode::ThreadSafe> Sources;
                if (!AdvanceHydrologySources(FVoxelHydrologyRegionKey{InCoordinate}, InConfig, InLookup, InRequestTile, Sources, ReadError, InCancel))
                    return ReadError.StartsWith(TEXT("Yielded")) || ReadError.StartsWith(TEXT("DependencyNotReady")) ? EVoxelHydrologyClosureRead::Pending : EVoxelHydrologyClosureRead::Failed;
                if (!InOwner.PinRegion(Sources, InCoordinate, ReadError)) return EVoxelHydrologyClosureRead::Failed;
                OutInputs.Sources = Sources.Get();
            }
            return EVoxelHydrologyClosureRead::Ready;
        };
        return InOwner.Build->Advance(InOwner.Generation, Reader, 256, InError, &InOwner.bCanceled);
    };
    return AdvanceHydrologyFact<FVoxelHydrologyChannelPlanBuild, FVoxelHydrologyChannelPlan>(FVoxelHydrologyChannelKey{InKey.Coordinate, InDetail}, InConfig,
        &FPlanShard::HydrologyChannels, Initialize, Advance, OutResult, OutError, InCancel);
}

bool FVoxelGenerationPlanCache::AdvanceHydrologyComponent(const FVoxelHydrologyRegionKey& InKey,
    TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
    FVoxelHydrologyMacroInput::FTileLookup InLookup, FVoxelHydrologyMacroInput::FRequestTile InRequestTile,
    TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe>& OutResult,
    FString& OutError, const TAtomic<bool>* InCancel, const EVoxelHydrologyChannelDetail InDetail,
    const double InBatchDeadline, const FVoxelHydrologyMacroInput::FRequestTile* InRequestGraph)
{
    const FScheduledHydrologyGraphReads GraphReads{this, InRequestGraph};
    TGuardValue<const FScheduledHydrologyGraphReads*> GraphScope(ScheduledHydrologyGraphReads, InRequestGraph ? &GraphReads : nullptr);
    if (!FVoxelHydrologyMacroInput::IsRegion(InKey, InConfig->Recipe->Settings))
    {
        OutError = TEXT("Invalid hydrology component region outside world domain");
        return false;
    }
    using FOwner = THydrologyFactOwner<FVoxelHydrologyComponentBuild, FVoxelHydrologyRiverComponent>;
    const auto Initialize = [&](FOwner& InOwner, FString&)
    {
        const auto& Settings = InConfig->Recipe->Settings;
        const int64 Minimum = VoxelGeneration::FloorDivideWide(VoxelGeneration::WorldCellMin, Settings.HydrologyCellSize);
        InOwner.Result.Key = FIntPoint(
            int32(FMath::Max(Minimum, int64(InKey.Coordinate.X) * Settings.HydrologyRegionSide)),
            int32(FMath::Max(Minimum, int64(InKey.Coordinate.Y) * Settings.HydrologyRegionSide)));
        InOwner.Build.Emplace(InConfig, *this, InOwner.Result.Key, InDetail);
        UE_LOG(LogTemp, Display, TEXT("Voxel component lifecycle: event=Created epoch=%llu region=(%d,%d) lease=%llu attempt=%llu"),
            InOwner.Consumer.WorldEpoch, InOwner.Result.Key.X, InOwner.Result.Key.Y,
            InOwner.BodyLease ? InOwner.BodyLease->Serial() : 0, InOwner.Consumer.RequestSerial);
        return true;
    };
    // 合法 halo 不大于一个区域边长，单次读取最多触达 3×3 个拓扑所有者。
    TArray<FVoxelHydrologyRegionKey, TFixedAllocator<FVoxelHydrologyMacroInput::MaximumRegionInputTiles>> RequestedTiles;
    const auto Advance = [&](FOwner& InOwner, FString& InError)
    {
        const auto Step = InOwner.Build->Advance(InLookup, 256, InError, &InOwner.bCanceled);
        switch (Step)
        {
        case EVoxelHydrologyComponentStep::Ready:
            return EVoxelHydrologyRegionStep::Ready;
        case EVoxelHydrologyComponentStep::NeedTiles:
            if (InOwner.Build->GetMissingTiles().IsEmpty())
            {
                InError = TEXT("HydrologyConflict: component requested no actionable topology tile");
                return EVoxelHydrologyRegionStep::Failed;
            }
            RequestedTiles.Append(InOwner.Build->GetMissingTiles());
            InError = TEXT("YieldedImmediate: hydrology component requires topology input");
            return EVoxelHydrologyRegionStep::NeedInput;
        case EVoxelHydrologyComponentStep::Yielded:
            if (InError.StartsWith(TEXT("DependencyNotReady")))
                InError = TEXT("Yielded: hydrology component waits for shared fine water: ") + InError;
            else if (InError.IsEmpty())
                InError = TEXT("Yielded: hydrology component without proven progress");
            return EVoxelHydrologyRegionStep::Yielded;
        case EVoxelHydrologyComponentStep::CapacityBlocked:
            return EVoxelHydrologyRegionStep::CapacityBlocked;
        case EVoxelHydrologyComponentStep::Canceled:
            return EVoxelHydrologyRegionStep::Canceled;
        default:
            if (InError.IsEmpty()) InError = TEXT("HydrologyConflict: regional component did not produce a complete result");
            return EVoxelHydrologyRegionStep::Failed;
        }
    };
    const uint64 RequestedGeneration = HydrologyGeneration.Load();
    const bool bReady = AdvanceHydrologyFact<FVoxelHydrologyComponentBuild, FVoxelHydrologyRiverComponent>(FVoxelHydrologyChannelKey{InKey.Coordinate, InDetail}, InConfig,
        &FPlanShard::RiverComponents, Initialize, Advance, OutResult, OutError, InCancel, InBatchDeadline);
    // 缺输入回到调用者作用域后请求，不能把覆盖区数组的扩展记入共享组件正文。
    if (!bReady && !RequestedTiles.IsEmpty() && OutError.StartsWith(TEXT("Yielded")))
    {
        for (const auto& Tile : RequestedTiles)
        {
            if (!InRequestTile(Tile, OutError)) return false;
        }
        OutError = TEXT("YieldedImmediate: hydrology component requires topology input");
    }
    if (!bReady && OutError == TEXT("Canceled") && !(InCancel && InCancel->Load()) &&
        RequestedGeneration == HydrologyGeneration.Load() && !bHydrologyResetting.Load())
        OutError = TEXT("YieldedImmediate: shared component producer retired");
    return bReady;
}

void FVoxelGenerationPlanCache::CancelHydrologyGraphBuild(const FVoxelHydrologyRegionKey& InKey, const uint64 InWorldEpoch,
	const FGuid& InOwnerId, const uint64 InOwnerIncarnation, const uint64 InAttemptId)
{
	FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	TSharedPtr<FBuildGate, ESPMode::ThreadSafe> Retired;
	{
		FWriteScopeLock Scope(Shard.Lock);
		const auto* Existing = Shard.HydrologyGraphBuilds.Find(InKey);
		if (!Existing || !(*Existing)->HydrologyGraphOwner)
		{
			return;
		}
		const auto& Consumer = (*Existing)->HydrologyGraphOwner->Consumer;
		if (Consumer.WorldEpoch != InWorldEpoch || Consumer.OwnerId != InOwnerId ||
			Consumer.OwnerIncarnation != InOwnerIncarnation || Consumer.RequestSerial != InAttemptId)
		{
			return;
		}
		Retired = *Existing;
		Retired->HydrologyGraphOwner->bCanceled.Store(true);
		CompleteBuildGate(*Retired, nullptr, TEXT("Canceled"));
		Shard.HydrologyGraphBuilds.Remove(InKey);
	}
}

bool FVoxelGenerationPlanCache::BindHydrologyRecipe(uint64 InRecipeHash, uint32 InAlgorithmVersion, FString& OutError, uint64 InExpectedGeneration)
{
	if (!FVoxelGenerationRecipe::IsSupportedAlgorithmVersion(InAlgorithmVersion))
	{
		OutError = TEXT("InvalidRecipe: unsupported hydrology algorithm version");
		return false;
	}
	const auto Validate = [&]()
	{
		if (InExpectedGeneration && InExpectedGeneration != HydrologyGeneration.Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		if (bHydrologyResetting.Load())
		{
			OutError = TEXT("Yielded: hydrology cache invalidation in progress");
			return false;
		}
		if (HydrologyAlgorithmVersion != 0 &&
			(HydrologyRecipeHash != InRecipeHash || HydrologyAlgorithmVersion != InAlgorithmVersion))
		{
			OutError = TEXT("InvalidRecipe: recipe change requires a new cache and world generation");
			return false;
		}
		OutError.Reset();
		return true;
	};
	{
		// 配方绑定后仅做并发读取；首次绑定仍须在写锁中重新检查。
		FReadScopeLock Scope(RetentionLock);
		if (HydrologyAlgorithmVersion != 0) return Validate();
	}
	FWriteScopeLock Scope(RetentionLock);
	if (!Validate())
	{
		return false;
	}
	if (HydrologyAlgorithmVersion == 0)
	{
		HydrologyRecipeHash = InRecipeHash;
		HydrologyAlgorithmVersion = InAlgorithmVersion;
	}
	return true;
}

bool FVoxelGenerationPlanCache::GetCoverageTopologyRange(const FVoxelHydrologyRegionKey& InKey,
	const FVoxelGenerationSettings& InSettings, FIntPoint& OutFirst, FIntPoint& OutLast, int32& OutCount)
{
	const int64 Side = VoxelHydrology::CoverageSide;
	const int64 X = int64(InKey.Coordinate.X) * Side, Y = int64(InKey.Coordinate.Y) * Side;
	const int64 MinX = FMath::Max<int64>(VoxelGeneration::WorldCellMin, X);
	const int64 MinY = FMath::Max<int64>(VoxelGeneration::WorldCellMin, Y);
	const int64 MaxX = FMath::Min<int64>(VoxelGeneration::WorldCellMaxExclusive, X + Side);
	const int64 MaxY = FMath::Min<int64>(VoxelGeneration::WorldCellMaxExclusive, Y + Side);
	OutCount = 0;
	if (MinX >= MaxX || MinY >= MaxY) return false;
	OutFirst = FVoxelGenerationQuery::HydrologyTopologyKeyForVoxel(int32(MinX), int32(MinY), InSettings).Coordinate;
	OutLast = FVoxelGenerationQuery::HydrologyTopologyKeyForVoxel(int32(MaxX - 1), int32(MaxY - 1), InSettings).Coordinate;
	const int64 Width = int64(OutLast.X) - OutFirst.X + 1, Height = int64(OutLast.Y) - OutFirst.Y + 1;
	if (Width <= 0 || Height <= 0 || Width > MAX_int32 / Height) return false;
	OutCount = int32(Width * Height);
	return true;
}

namespace
{
	bool FinishHydrologyCoverage(FVoxelHydrologyPlan& Plan, const FVoxelGenerationRecipe& Recipe,
		const TAtomic<bool>* Cancel, FString& Error, const TAtomic<bool>* BatchCancel = nullptr)
	{
		const auto IsCanceled = [Cancel, BatchCancel]
		{
			return (Cancel && Cancel->Load()) || (BatchCancel && BatchCancel->Load());
		};
		Plan.RiverComponents.Sort([](const auto& Left, const auto& Right)
		{
			return Left->Key.X != Right->Key.X ? Left->Key.X < Right->Key.X : Left->Key.Y < Right->Key.Y;
		});
		const auto OwnsFall = [&](const FVoxelWaterfallSemantic& Fall)
		{
			return FVoxelGenerationQuery::HydrologyKeyForVoxel(Fall.Upstream.X, Fall.Upstream.Y,
				Recipe.Settings, Recipe.AlgorithmVersion) == Plan.Key;
		};
		int64 Count = 0;
		for (const auto& Component : Plan.RiverComponents)
		{
			for (int32 Index = 0; Index < Component->Plan.Waterfalls.Num(); ++Index)
			{
				if ((Index & 127) == 0 && IsCanceled()) { Error = TEXT("Canceled"); return false; }
				Count += OwnsFall(Component->Plan.Waterfalls[Index]) ? 1 : 0;
			}
		}
		if (Count > MAX_int32) { Error = TEXT("Oversized: hydrology region waterfall semantics"); return false; }
		if (!VoxelGenerationAllocation::RetainArray(Plan.Waterfalls, int32(Count), Error)) return false;
		Plan.Waterfalls.Reset();
		for (const auto& Component : Plan.RiverComponents)
		{
			for (int32 Index = 0; Index < Component->Plan.Waterfalls.Num(); ++Index)
			{
				if ((Index & 127) == 0 && IsCanceled()) { Error = TEXT("Canceled"); return false; }
				const auto& Fall = Component->Plan.Waterfalls[Index];
				if (OwnsFall(Fall)) Plan.Waterfalls.Add(Fall);
			}
		}
		return true;
	}
}

bool FVoxelGenerationPlanCache::TryPublishReadyHydrologyCoverage(const FVoxelHydrologyRegionKey& InKey,
	const FVoxelGenerationRuntimeConfig& InConfig, const uint64 InGeneration, const TAtomic<bool>& InCancel,
	const TAtomic<bool>& InBatchCancel)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyCoverageFromPublishedInputs);
	// Passive tools may synchronously wait on a producer. A batch only assembles immutable dependencies.
	if (bAllowWorkerWait || IsInGameThread() || !InConfig.Recipe || InCancel.Load() || InBatchCancel.Load() ||
		bHydrologyResetting.Load() || InGeneration != HydrologyGeneration.Load()) return false;
	const auto& Recipe = *InConfig.Recipe;
	FString Error;
	if (!BindHydrologyRecipe(Recipe.RecipeHash, Recipe.AlgorithmVersion, Error, InGeneration)) return false;
	FIntPoint FirstTile, LastTile, FirstRegion, LastRegion;
	int32 TileCount = 0;
	if (!GetCoverageTopologyRange(InKey, Recipe.Settings, FirstTile, LastTile, TileCount) ||
		!FVoxelHydrologyComponentBuild::GetCoverageRegionRange(InKey, Recipe.Settings, FirstRegion, LastRegion, Error)) return false;
	// Very large custom recipes keep their cursor and release the worker between steps.
	constexpr int32 MaximumInputs = 16;
	const int64 Width = int64(LastRegion.X) - FirstRegion.X + 1, Height = int64(LastRegion.Y) - FirstRegion.Y + 1;
	if (TileCount > MaximumInputs || Width <= 0 || Height <= 0 || Width > MaximumInputs / Height) return false;
	FVoxelHydrologyPlanPtr Published;
	const bool bPublished = GetOrBuildHydrology(InKey, [&](FVoxelHydrologyPlan& Plan, FString& BuildError)
	{
		if (InCancel.Load() || InBatchCancel.Load() || bHydrologyResetting.Load() || InGeneration != HydrologyGeneration.Load())
		{ BuildError = TEXT("Canceled"); return false; }
		Plan.Key = InKey;
		FVoxelGenerationRequiredSourceScope Inputs(Resources.Get(), &Plan,
			[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
			{
				static_cast<const FVoxelHydrologyPlan*>(Context)->VisitHydrologyLeases([&](const FVoxelTerrainResourceLease* Lease)
				{
					FVoxelGenerationRequiredSourceScope::VisitLease(Lease, Visit);
				});
			});
		if (!VoxelGenerationAllocation::RetainArray(Plan.TopologyPlans, TileCount, BuildError) ||
			!VoxelGenerationAllocation::RetainArray(Plan.RiverComponents, int32(Width * Height), BuildError)) return false;
		for (int64 Y = FirstTile.Y; Y <= LastTile.Y; ++Y)
			for (int64 X = FirstTile.X; X <= LastTile.X; ++X)
			{
				FVoxelHydrologyPlanPtr Tile;
				if (!FindHydrologyTopology({FIntPoint(int32(X), int32(Y))}, Tile))
				{ BuildError = TEXT("DependencyNotReady: hydrology topology"); return false; }
				Plan.TopologyPlans.Add(MoveTemp(Tile));
			}
		Plan.TopologyPlan = Plan.TopologyPlans[0];
		for (int64 X = FirstRegion.X; X <= LastRegion.X; ++X)
			for (int64 Y = FirstRegion.Y; Y <= LastRegion.Y; ++Y)
			{
				TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe> Component;
				if (!FindHydrologyComponent({FIntPoint(int32(X), int32(Y))}, EVoxelHydrologyChannelDetail::WaterProfile, Component))
				{ BuildError = TEXT("DependencyNotReady: hydrology water profile"); return false; }
				Plan.RiverComponents.Add(MoveTemp(Component));
			}
		return FinishHydrologyCoverage(Plan, Recipe, &InCancel, BuildError, &InBatchCancel);
	}, Published, Error, &InCancel, &InBatchCancel);
	return bPublished && !InCancel.Load() && !InBatchCancel.Load() && !bHydrologyResetting.Load() && InGeneration == HydrologyGeneration.Load();
}

bool FVoxelGenerationPlanCache::AdvanceHydrologyPlan(const FVoxelHydrologyRegionKey& InKey,
	TSharedRef<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> InConfig,
	TSharedRef<const FVoxelClimateGenerator, ESPMode::ThreadSafe> InClimate,
	TSharedRef<const FVoxelTerrainGenerator, ESPMode::ThreadSafe> InTerrain,
	FVoxelHydrologyPlanPtr& OutPlan, FString& OutError, const TAtomic<bool>* InCancel, bool bInScheduleHydrologyDependencies)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyCoverage);
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	if (bHydrologyResetting.Load())
	{
		OutError = TEXT("Yielded: hydrology cache invalidation in progress");
		return false;
	}
	const uint64 Generation = HydrologyGeneration.Load();
	if (!BindHydrologyRecipe(InConfig->Recipe->RecipeHash, InConfig->Recipe->AlgorithmVersion, OutError, Generation)) return false;
	if (FindHydrology(InKey, OutPlan))
	{
		if (Generation != HydrologyGeneration.Load())
		{
			OutPlan.Reset();
			OutError = TEXT("Canceled");
			return false;
		}
		OutError.Reset();
		return true;
	}
	if (!bAllowGameThreadBuilds && IsInGameThread())
	{
		OutError = TEXT("DependencyNotReady: Hydrology");
		return false;
	}
	FVoxelGenerationConsumerKey Consumer;
	if (Resources && !ResolveBuildConsumer(ControlConsumer, Consumer, OutError)) return false;
	if (!Resources) Consumer = ControlConsumer;
	FVoxelGenerationRequiredSourceScope CacheSources(Resources.Get(), this, EnumerateCacheRequiredSources);
	struct FHydrologyOutputSources
	{
		const FVoxelHydrologyPlanPtr& Plan;
		const FVoxelTerrainResources* Resources;
	};
	const FHydrologyOutputSources OutputSources{OutPlan, Resources.Get()};
	FVoxelGenerationRequiredSourceScope PreviousOutput(Resources.Get(), &OutputSources,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Source = *static_cast<const FHydrologyOutputSources*>(InContext);
			if (Source.Plan)
			{
				Source.Plan->VisitHydrologyLeases([&](const FVoxelTerrainResourceLease* InLease)
				{
					if (Source.Resources && InLease && InLease->IsOwnedBy(*Source.Resources))
						FVoxelGenerationRequiredSourceScope::VisitLease(InLease, InVisit);
				});
			}
		});

	const auto AcquireBody = [&](const uint64 InBytes,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& OutWorking,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& OutResident)
	{
		return AcquireHydrologyBody(Resources, Consumer, InBytes, OutWorking, OutResident, OutError);
	};

	FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	TSharedPtr<FBuildGate, ESPMode::ThreadSafe> Gate;
	{
		TOptional<FWriteScopeLock> Scope;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyCoverageAcquireShard);
			Scope.Emplace(Shard.Lock);
		}
		if (Generation != HydrologyGeneration.Load() || bHydrologyResetting.Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		if (const auto* Existing = Shard.Hydrology.Find(InKey))
		{
			OutPlan = *Existing;
			OutError.Reset();
			return true;
		}
		if (const auto* Existing = Shard.HydrologyBuilds.Find(InKey))
		{
			Gate = *Existing;
			if (!Gate->HydrologyOwner)
			{
				FVoxelHydrologyWaitScope::Observe(EVoxelHydrologyProducer::Coverage,
					TSharedPtr<const TAtomic<uint64>, ESPMode::ThreadSafe>(Gate, &Gate->HydrologyAvailability));
				OutError = TEXT("Yielded: hydrology coverage is being assembled");
				return false;
			}
			if (Gate->bAdvancingHydrology)
			{
				FVoxelHydrologyWaitScope::Observe(EVoxelHydrologyProducer::Coverage,
					TSharedPtr<const TAtomic<uint64>, ESPMode::ThreadSafe>(Gate, &Gate->HydrologyAvailability));
				OutError = TEXT("Yielded: hydrology component has an active worker");
				return false;
			}
		}
		else
		{
			if (!PrepareControlStorage(Shard.Hydrology, Shard.HydrologyBuilds, Shard.HydrologyKeys,
				Shard.HydrologyBacking, ControlBackingCapacity, 1, 1, Resources, ControlConsumer, OutError)) return false;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> GateLease;
			FVoxelGenerationRequiredCapacity Required;
			if (Resources)
			{
				if (!FVoxelGenerationRequiredSourceScope::Collect(*Resources, nullptr, Required, OutError)) return false;
				const auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input,
					VoxelBoundedAllocation::WorkerSharedBytes<FBuildGate>(), GateLease, 0,
					Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
				if (Admission != EVoxelTerrainResourceAdmission::Granted)
				{
					OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
						? TEXT("CapacityBlocked: hydrology owner gate") : TEXT("CapacityUnachievable: hydrology owner gate");
					return false;
				}
			}
			FVoxelGenerationRequiredSourceScope GateSource(Resources.Get(), GateLease.Get());
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Working;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Resident;
			if (!AcquireBody(VoxelBoundedAllocation::WorkerSharedBytes<FHydrologyRegionOwner>(), Working, Resident)) return false;
			Gate = GateLease ? VoxelBoundedAllocation::MakeWorkerShared<FBuildGate>(GateLease) :
				MakeShared<FBuildGate, ESPMode::ThreadSafe>();
			Gate->HydrologyOwner = Working ? VoxelBoundedAllocation::MakeWorkerShared<FHydrologyRegionOwner>(Working,
				InConfig, InClimate, InTerrain, InKey, Consumer, Generation) :
				MakeShared<FHydrologyRegionOwner, ESPMode::ThreadSafe>(InConfig, InClimate, InTerrain, InKey, Consumer, Generation);
			Gate->HydrologyOwner->BodyLease = MoveTemp(Working);
			Gate->HydrologyOwner->ResidentReservation = MoveTemp(Resident);
			Shard.HydrologyBuilds.Add(InKey, Gate);
		}
		Gate->bAdvancingHydrology = true;
	}

	const auto Owner = Gate->HydrologyOwner;
	const FVoxelGenerationRequiredSource GateRoot{Gate.Get(), 0, EVoxelTerrainResourcePool::Input,
		VoxelBoundedAllocation::WorkerSharedBytes<FBuildGate>()};
	FVoxelGenerationRequiredSourceScope GateSource(Resources.Get(), &GateRoot,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			InVisit(*static_cast<const FVoxelGenerationRequiredSource*>(InContext));
		});
	FVoxelGenerationRequiredSourceScope OwnerSources(Resources.Get(), Owner.Get(),
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			static_cast<const FHydrologyRegionOwner*>(InContext)->VisitSources(InVisit);
		});
	FVoxelGenerationAllocationScope RegionAllocation(Resources, Owner->Consumer, Owner->BodyLease,
		Owner->ResidentReservation, VoxelBoundedAllocation::WorkerSharedBytes<FHydrologyRegionOwner>(), Owner->GetAllocatedBytes());
	bool bTerminal = false;
    bool bPublished = false;
    const double AdvanceStarted = FPlatformTime::Seconds();
	ON_SCOPE_EXIT
	{
        Owner->BuildMilliseconds += (FPlatformTime::Seconds() - AdvanceStarted) * 1000.0;
		if (AdvanceStarted - Owner->LastDiagnosticSeconds >= 5.0)
		{
			Owner->LastDiagnosticSeconds = AdvanceStarted;
			UE_LOG(LogTemp, Display, TEXT("Voxel macro input progress: coverage=%s retainedTiles=%d topologyAttempts=%llu topologyHits=%llu seed=%d/%d error=%s"),
				*Owner->Plan.Key.Coordinate.ToString(), Owner->Tiles.Num(), Owner->TopologyAttempts, Owner->TopologyHits,
				Owner->RegionIndex, Owner->RegionCount, *OutError);
#if !UE_BUILD_SHIPPING
			if (Owner->TopologyBorrowReads)
				UE_LOG(LogTemp, Display, TEXT("Voxel macro topology borrow: coverage=%s ownerBorrowReads=%llu"),
					*Owner->Plan.Key.Coordinate.ToString(), Owner->TopologyBorrowReads);
#endif
		}
#if !UE_BUILD_SHIPPING
		if ((bPublished || bTerminal) && Owner->TopologyBorrowReads)
		{
			static TAtomic<uint64> RetiredOwners{0};
			static TAtomic<uint64> RetiredBorrowReads{0};
			RetiredBorrowReads.AddExchange(Owner->TopologyBorrowReads);
			const uint64 Count = ++RetiredOwners;
			if ((Count & (Count - 1)) == 0)
				UE_LOG(LogTemp, Display, TEXT("Voxel macro topology borrow retired: processOwnersWithBorrow=%llu processBorrowReads=%llu"),
					Count, RetiredBorrowReads.Load());
		}
#endif
        if (bPublished || (bTerminal && OutError != TEXT("Canceled")))
            RecordPlanBuild(EVoxelGenerationPlanKind::Hydrology, Owner->BuildMilliseconds, !bPublished);
		FWriteScopeLock Scope(Shard.Lock);
		Gate->bAdvancingHydrology = false;
		++Gate->HydrologyAvailability;
		if (bTerminal)
		{
			const auto* Current = Shard.HydrologyBuilds.Find(InKey);
			if (Current && *Current == Gate)
			{
				CompleteBuildGate(*Gate, nullptr, OutError);
				Shard.HydrologyBuilds.Remove(InKey);
			}

		}
	};
	const auto Stop = [&](const FString& InError)
	{
		OutError = InError;
		bTerminal = !OutError.StartsWith(TEXT("CapacityBlocked")) &&
			!OutError.StartsWith(TEXT("Yielded")) && !OutError.StartsWith(TEXT("DependencyNotReady"));
		return false;
	};
	// 仅合并生产者明确允许即时续跑的片段，真实依赖等待仍交回原调度路径。
	const auto AdvanceStep = [&]() -> bool
	{
		if (!RegionAllocation.Check(OutError)) return Stop(OutError);
		if (Owner->bCanceled.Load() || Owner->Generation != HydrologyGeneration.Load()) return Stop(TEXT("Canceled"));

		// 缺失拓扑只发布粗格地面、雨量与接收体；河网和曲线由宏观组件统一求解。
		if (Owner->MissingIndex < Owner->MissingTiles.Num())
		{
			const auto Missing = Owner->MissingTiles[Owner->MissingIndex];
			if (!Owner->Tiles.Contains(Missing))
			{
				if (Owner->Tiles.Num() == MAX_int32) return Stop(TEXT("Oversized: hydrology topology tile count"));
				if (Owner->Tiles.Num() + 1 > Owner->TileCapacity)
				{
					const int32 Capacity = int32(FMath::Min<int64>(MAX_int32,
						FMath::Max<int64>(Owner->Tiles.Num() + 1, FMath::Max<int64>(4, int64(Owner->TileCapacity) * 2))));
					if (!VoxelGenerationAllocation::RetainMap(Owner->Tiles, Capacity, OutError)) return Stop(OutError);
					Owner->TileCapacity = Capacity;
				}
				FVoxelHydrologyPlanPtr Tile;
				bool bAttempted = false;
				if (bInScheduleHydrologyDependencies)
				{
					if (!FindHydrologyTopology(Missing, Tile))
					{
						FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::HydrologyTopology,
							FIntVector(Missing.Coordinate.X, Missing.Coordinate.Y, 0));
						return Stop(TEXT("DependencyNotReady: hydrology topology"));
					}
				}
				// 同步查询没有外部调度器，直接完成请求的拓扑。
				else if (!GetOrBuildHydrologyTopology(Missing,
					[&](FVoxelHydrologyPlan& InPlan, FString& InError)
					{
						TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_HydrologyDiscoveredTopology);
						const FVoxelHydrologyGenerator Generator(Owner->Config->Recipe.ToSharedRef(), Owner->Terrain.ToSharedRef());
						bAttempted = true;
						++Owner->TopologyAttempts;
						const auto Lookup = [&](const FVoxelHydrologyRegionKey& Key, FVoxelHydrologyPlanPtr& Out)
							{ return FindHydrologyTopology(Key, Out, Owner->Generation); };
						const FVoxelHydrologyGenerator::FFindHeightSource FindHeights(Lookup);
						return Generator.BuildTopology(Missing, InPlan, InError, InCancel, Owner->Consumer.WorldEpoch, Owner->Generation, &FindHeights);
					}, Tile, OutError, InCancel))
				{
					if (OutError.StartsWith(TEXT("DependencyNotReady"))) OutError = TEXT("Yielded: hydrology topology tile is building");
					if (OutError == TEXT("Canceled") && !(InCancel && InCancel->Load()) &&
						Owner->Generation == HydrologyGeneration.Load() && !bHydrologyResetting.Load())
					{
						OutError = TEXT("YieldedImmediate: topology producer retired");
					}
					return Stop(OutError);
				}
				if (!bAttempted) ++Owner->TopologyHits;
				Owner->Tiles.Add(Missing, FHydrologyRegionOwner::FTopologyRead{MoveTemp(Tile), false});
			}
			++Owner->MissingIndex;
			return Stop(TEXT("YieldedImmediate: hydrology topology input advanced"));
		}
		const auto Lookup = [&](const FVoxelHydrologyRegionKey& InTile) -> const FVoxelHydrologyPlan*
		{
			if (auto* Found = Owner->Tiles.Find(InTile))
			{
				Found->bRead = true;
				return Found->Plan.Get();
			}
			// 覆盖拓扑按 Y、X 顺序保存；仅借用同键正文，其他情况沿原缺失路径请求。
			const auto& Topologies = Owner->Plan.TopologyPlans;
			if (Topologies.IsEmpty() || !Topologies[0] || !Topologies.Last()) return nullptr;
			const FIntPoint First = Topologies[0]->Key.Coordinate;
			const FIntPoint Last = Topologies.Last()->Key.Coordinate;
			const int64 Width = int64(Last.X) - First.X + 1;
			const int64 OffsetX = int64(InTile.Coordinate.X) - First.X;
			const int64 OffsetY = int64(InTile.Coordinate.Y) - First.Y;
			if (Width <= 0 || Width > Topologies.Num() || OffsetX < 0 || OffsetX >= Width ||
				OffsetY < 0 || OffsetY > (int64(Topologies.Num()) - 1) / Width) return nullptr;
			const int64 Index = OffsetY * Width + OffsetX;
			if (Index >= Topologies.Num()) return nullptr;
			const FVoxelHydrologyPlan* Topology = Topologies[int32(Index)].Get();
			if (!Topology || !(Topology->Key == InTile)) return nullptr;
#if !UE_BUILD_SHIPPING
			++Owner->TopologyBorrowReads;
#endif
			return Topology;
		};
		if (!Owner->bRegionRangeReady)
		{
			FIntPoint Max;
			if (!FVoxelHydrologyComponentBuild::GetCoverageRegionRange(InKey, Owner->Config->Recipe->Settings,
				Owner->FirstRegion, Max, OutError)) return Stop(OutError);
			const FIntPoint Min = Owner->FirstRegion;
			const int64 Rows = int64(Max.Y) - Min.Y + 1;
			const int64 Columns = int64(Max.X) - Min.X + 1;
			if (Rows <= 0 || Columns <= 0 || Columns > MAX_int32 / Rows)
				return Stop(TEXT("Oversized: hydrology coverage region count"));
			Owner->RegionRows = int32(Rows);
			Owner->RegionCount = int32(Rows * Columns);
			Owner->bRegionRangeReady = true;
		}
		if (!Owner->bTopologyReady)
		{
			bool bWaitingForTopology = false;
			const auto& Settings = Owner->Config->Recipe->Settings;
			FIntPoint First, Last;
			int32 Count = 0;
			if (!GetCoverageTopologyRange(InKey, Settings, First, Last, Count)) return Stop(TEXT("Invalid hydrology coverage topology range"));
			Owner->MissingTiles.Reset();
			Owner->MissingIndex = 0;
			for (int64 TY = First.Y; TY <= Last.Y; ++TY)
				for (int64 TX = First.X; TX <= Last.X; ++TX)
				{
					const FVoxelHydrologyRegionKey TopologyKey{FIntPoint(int32(TX), int32(TY))};
					if (Owner->Tiles.Contains(TopologyKey)) continue;
					if (!VoxelGenerationAllocation::RetainArray(Owner->MissingTiles, Owner->MissingTiles.Num() + 1, OutError))
					{
						Owner->MissingTiles.Reset();
						return Stop(OutError);
					}
					Owner->MissingTiles.Add(TopologyKey);
				}
			if (bInScheduleHydrologyDependencies)
			{
				for (const auto& TopologyKey : Owner->MissingTiles)
				{
					FVoxelHydrologyPlanPtr Topology;
					if (!FindHydrologyTopology(TopologyKey, Topology))
					{
						FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::HydrologyTopology,
							FIntVector(TopologyKey.Coordinate.X, TopologyKey.Coordinate.Y, 0));
						bWaitingForTopology = true;
					}
				}
			}
			// 覆盖所需的拓扑键已全部确定，按同一批依赖交给调度器合并和传递优先级。
			if (bWaitingForTopology) return Stop(TEXT("DependencyNotReady: hydrology topology"));
			if (!Owner->MissingTiles.IsEmpty()) return Stop(TEXT("YieldedImmediate: hydrology coverage requires macro topology"));
			if (!VoxelGenerationAllocation::RetainArray(Owner->Plan.TopologyPlans, int32(Count), OutError)) return Stop(OutError);
			Owner->Plan.TopologyPlans.Reset();
			for (int64 TY = First.Y; TY <= Last.Y; ++TY)
				for (int64 TX = First.X; TX <= Last.X; ++TX)
					Owner->Plan.TopologyPlans.Add(Owner->Tiles.FindChecked(FVoxelHydrologyRegionKey{FIntPoint(int32(TX), int32(TY))}).Plan);
			Owner->Plan.TopologyPlan = Owner->Plan.TopologyPlans[0];
			Owner->bTopologyReady = true;
		}
		if (Owner->RegionIndex < Owner->RegionCount)
		{
			const auto ComponentKeyAt = [&Owner](const int32 InIndex)
			{
				return FVoxelHydrologyRegionKey{Owner->FirstRegion +
					FIntPoint(InIndex / Owner->RegionRows, InIndex % Owner->RegionRows)};
			};
			const FVoxelHydrologyRegionKey ComponentKey = ComponentKeyAt(Owner->RegionIndex);
			TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe> SharedComponent;
			if (bInScheduleHydrologyDependencies)
			{
				if (!FindHydrologyComponent(ComponentKey, EVoxelHydrologyChannelDetail::WaterProfile, SharedComponent))
				{
					FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::HydrologyWaterProfile,
						FIntVector(ComponentKey.Coordinate.X, ComponentKey.Coordinate.Y, 0));
					// Report independent producers together. The cursor still assembles published profiles in order.
					const int32 BatchCount = FMath::Min(MaximumCoverageProfileBatch, Owner->RegionCount - Owner->RegionIndex);
					for (int32 Offset = 1; Offset < BatchCount; ++Offset)
					{
						const FVoxelHydrologyRegionKey NextKey = ComponentKeyAt(Owner->RegionIndex + Offset);
						TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe> NextComponent;
						if (!FindHydrologyComponent(NextKey, EVoxelHydrologyChannelDetail::WaterProfile, NextComponent))
						{
							FVoxelGenerationPlanningReadScope::Missing(EVoxelGenerationPlanKind::HydrologyWaterProfile,
								FIntVector(NextKey.Coordinate.X, NextKey.Coordinate.Y, 0));
						}
					}
					return Stop(TEXT("DependencyNotReady: hydrology water profile"));
				}
			}
			else
			{
				if (!VoxelGenerationAllocation::RetainArray(Owner->MissingTiles, FVoxelHydrologyMacroInput::MaximumRegionInputTiles, OutError)) return Stop(OutError);
				Owner->MissingTiles.Reset();
				Owner->MissingIndex = 0;
				Owner->BeginTileReads();
				const auto RequestTile = [&](const FVoxelHydrologyRegionKey& InTile, FString&)
				{
					Owner->MissingTiles.Add(InTile);
					return true;
				};
				if (!AdvanceHydrologyComponent(ComponentKey, Owner->Config.ToSharedRef(), Lookup, RequestTile,
					SharedComponent, OutError, InCancel))
				{
					if (Owner->MissingIndex >= Owner->MissingTiles.Num()) Owner->ReleaseUnusedTiles();
					return Stop(OutError);
				}
				Owner->ReleaseUnusedTiles();
			}
			if (Owner->bCanceled.Load() || Owner->Generation != HydrologyGeneration.Load() ||
				(InCancel && InCancel->Load())) return Stop(TEXT("Canceled"));
			FVoxelGenerationRequiredSourceScope ComponentSource(Resources.Get(), SharedComponent->ResourceLease.Get());
			if (!VoxelGenerationAllocation::RetainArray(Owner->Plan.RiverComponents,
				Owner->Plan.RiverComponents.Num() + 1, OutError)) return Stop(OutError);
			Owner->Plan.RiverComponents.Add(SharedComponent);
			++Owner->RegionIndex;
			return Stop(TEXT("YieldedImmediate: hydrology component committed"));
		}

		if (!Owner->bReady)
		{
			if (!FinishHydrologyCoverage(Owner->Plan, *Owner->Config->Recipe, InCancel, OutError)) return Stop(OutError);
			VoxelGenerationAllocation::FreeRetainedArray(Owner->MissingTiles);
			VoxelGenerationAllocation::FreeRetainedMap(Owner->Tiles);
			Owner->Config.Reset();
			Owner->Climate.Reset();
			Owner->Terrain.Reset();
			Owner->bReady = true;
		}
		if (!RegionAllocation.ValidateRetainedBytes(Owner->GetAllocatedBytes(), OutError)) return Stop(OutError);
		{
			FWriteScopeLock Scope(Shard.Lock);
			const auto* Current = Shard.HydrologyBuilds.Find(InKey);
			if (!Current || *Current != Gate || Gate->bCompleted || Owner->bCanceled.Load() || Owner->Generation != HydrologyGeneration.Load() ||
				(InCancel && InCancel->Load())) return Stop(TEXT("Canceled"));
			Owner->Plan.ResourceLease = Owner->BodyLease;
			if (Owner->BodyLease && !Owner->BodyLease->CommitReservation(Owner->ResidentReservation.ToSharedRef(),
				CacheBodyOwner(ControlConsumer, InKey))) return Stop(TEXT("CapacityBlocked: hydrology region publication"));
			const FVoxelHydrologyPlanPtr Published(Owner, &Owner->Plan);
			check(Shard.Hydrology.Num() < Shard.HydrologyBacking.ValuesCapacity);
			check(Shard.HydrologyKeys.Num() < Shard.HydrologyBacking.KeysCapacity);
			Shard.Hydrology.Add(InKey, Published);
			Shard.HydrologyKeys.Add(InKey);
			if (Owner->BodyLease) Owner->BodyLease->MarkPublished();
			CompleteBuildGate(*Gate, Published, FString());
			Shard.HydrologyBuilds.Remove(InKey);
			OutPlan = Published;
		}
		bPublished = true;
		OutError.Reset();
		return true;
	};
	constexpr int32 MaximumImmediateSteps = 16;
	const double BatchDeadline = FPlatformTime::Seconds() + 0.001;
	int32 Steps = 0;
#if !UE_BUILD_SHIPPING
	ON_SCOPE_EXIT
	{
		if (Steps > 1)
		{
			static TAtomic<uint64> Batches{0};
			const uint64 Count = ++Batches;
			if ((Count & (Count - 1)) == 0)
				UE_LOG(LogTemp, Display, TEXT("Voxel hydrology coverage immediate batches: %llu lastSteps=%d"), Count, Steps);
		}
	};
#endif
	for (;;)
	{
		if (InCancel && InCancel->Load()) return Stop(TEXT("Canceled"));
		if (Steps > 0 && !RegionAllocation.ValidateRetainedBytes(Owner->GetAllocatedBytes(), OutError)) return Stop(OutError);
		OutError.Reset();
		const bool bComplete = AdvanceStep();
		++Steps;
		if (bComplete || !OutError.StartsWith(TEXT("YieldedImmediate:")) ||
			Steps >= MaximumImmediateSteps || FPlatformTime::Seconds() >= BatchDeadline) return bComplete;
	}
}

void FVoxelGenerationPlanCache::CancelHydrologyDependencies(uint64 InWorldEpoch, const FGuid& InOwnerId,
    uint64 InOwnerIncarnation, uint64 InAttemptId)
{
	constexpr int32 MaximumRetiredPerBatch = 16;
	for (auto& Shard : PlanShards)
	{
		for (;;)
		{
			TArray<TSharedPtr<FBuildGate, ESPMode::ThreadSafe>, TFixedAllocator<MaximumRetiredPerBatch>> Retired;
			{
				FWriteScopeLock Scope(Shard->Lock);
				const auto Cancel = [&](auto& InBuilds, auto InOwner, const bool bRunoff = false)
				{
					for (auto It = InBuilds.CreateIterator(); It && Retired.Num() < MaximumRetiredPerBatch; ++It)
					{
						const auto& Owner = InOwner(*It.Value());
						if (!Owner) continue;
						const auto& Consumer = Owner->Consumer;
						if (Consumer.WorldEpoch != InWorldEpoch || Consumer.OwnerId != InOwnerId ||
							Consumer.OwnerIncarnation != InOwnerIncarnation || Consumer.RequestSerial != InAttemptId) continue;
						if (bRunoff)
							UE_LOG(LogTemp, Display, TEXT("Voxel runoff lifecycle: event=ConsumerCanceled generation=%llu lease=%llu attempt=%llu advancing=%d"),
								Owner->Generation, Owner->BodyLease ? Owner->BodyLease->Serial() : 0, Consumer.RequestSerial, int32(It.Value()->bAdvancingHydrology));
						Owner->bCanceled.Store(true);
						CompleteBuildGate(*It.Value(), nullptr, TEXT("Canceled"));
						Retired.Add(It.Value());
						It.RemoveCurrent();
					}
				};
				const auto FactOwner = [](FBuildGate& Gate) -> const auto& { return Gate.HydrologyFactOwner; };
				Cancel(Shard->HydrologyGraphBuilds, [](FBuildGate& Gate) -> const auto& { return Gate.HydrologyGraphOwner; });
				Cancel(Shard->HydrologyControls.Builds, FactOwner);
				Cancel(Shard->HydrologyRunoff.Builds, FactOwner, true);
				Cancel(Shard->HydrologySourceBucket.Builds, FactOwner);
				Cancel(Shard->HydrologySources.Builds, FactOwner);
				Cancel(Shard->HydrologyChannels.Builds, FactOwner);
				Cancel(Shard->RiverComponents.Builds, FactOwner);
			}
			if (Retired.Num() < MaximumRetiredPerBatch) break;
		}
	}
}

void FVoxelGenerationPlanCache::CancelHydrologyBuild(const FVoxelHydrologyRegionKey& InKey,
	uint64 InWorldEpoch, const FGuid& InOwnerId, uint64 InOwnerIncarnation, uint64 InAttemptId)
{
	CancelHydrologyDependencies(InWorldEpoch, InOwnerId, InOwnerIncarnation, InAttemptId);
	CancelHydrologyCoverageBuild(InKey, InWorldEpoch, InOwnerId, InOwnerIncarnation, InAttemptId);
}

void FVoxelGenerationPlanCache::CancelScheduledHydrologyBuild(EVoxelGenerationPlanKind InKind,
	const FVoxelHydrologyRegionKey& InKey, uint64 InWorldEpoch, const FGuid& InOwnerId,
	uint64 InOwnerIncarnation, uint64 InAttemptId)
{
	if (InKind == EVoxelGenerationPlanKind::Hydrology)
	{
		// 调度覆盖只读取由独立请求发布的宏观组件；本次编号只可能拥有对应覆盖键。
		CancelHydrologyCoverageBuild(InKey, InWorldEpoch, InOwnerId, InOwnerIncarnation, InAttemptId);
		return;
	}
	if (InKind == EVoxelGenerationPlanKind::HydrologyRegionGraph)
	{
		CancelHydrologyGraphBuild(InKey, InWorldEpoch, InOwnerId, InOwnerIncarnation, InAttemptId);
		return;
	}
	check(InKind == EVoxelGenerationPlanKind::HydrologyPath || InKind == EVoxelGenerationPlanKind::HydrologyWaterProfile);
	CancelHydrologyDependencies(InWorldEpoch, InOwnerId, InOwnerIncarnation, InAttemptId);
}

void FVoxelGenerationPlanCache::CancelHydrologyCoverageBuild(const FVoxelHydrologyRegionKey& InKey,
	uint64 InWorldEpoch, const FGuid& InOwnerId, uint64 InOwnerIncarnation, uint64 InAttemptId)
{
	FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	TSharedPtr<FBuildGate, ESPMode::ThreadSafe> Retired;
	{
		FWriteScopeLock Scope(Shard.Lock);
		const auto* Existing = Shard.HydrologyBuilds.Find(InKey);
		if (!Existing || !(*Existing)->HydrologyOwner) return;
		const auto& Consumer = (*Existing)->HydrologyOwner->Consumer;
		if (Consumer.WorldEpoch != InWorldEpoch || Consumer.OwnerId != InOwnerId ||
			Consumer.OwnerIncarnation != InOwnerIncarnation || Consumer.RequestSerial != InAttemptId) return;
		Retired = *Existing;
		Retired->HydrologyOwner->bCanceled.Store(true);
		CompleteBuildGate(*Retired, nullptr, TEXT("Canceled"));
		Shard.HydrologyBuilds.Remove(InKey);
	}
}

bool FVoxelGenerationPlanCache::FindCave(
	const FVoxelGenerationTileKey& InKey,
	FVoxelCavePlanPtr& OutPlan) const
{
	const FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	FReadScopeLock Scope(
		Shard.Lock);

	if (const FVoxelCavePlanPtr* Found =
		Shard.Caves.Find(InKey))
	{
		OutPlan = *Found;
		RecordPlanLookup(EVoxelGenerationPlanKind::Cave, OutPlan.IsValid());
		return OutPlan.IsValid();
	}

	RecordPlanLookup(EVoxelGenerationPlanKind::Cave, false);
	return false;
}

bool FVoxelGenerationPlanCache::StoreCave(
	const FVoxelGenerationTileKey& InKey,
	FVoxelCavePlanPtr InPlan,
	FString* OutError)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	FString Error;
	const bool bStored = StoreValue(Shard.Lock, Shard.Caves, Shard.CaveBuilds,
		Shard.CaveKeys, Shard.CaveBacking, ControlBackingCapacity, Resources, ControlConsumer, InKey, MoveTemp(InPlan), Error);
	if (OutError) *OutError = MoveTemp(Error);
	return bStored;
}

bool FVoxelGenerationPlanCache::GetOrBuildCave(
	const FVoxelGenerationTileKey& InKey,
	TFunctionRef<bool(
		FVoxelCavePlan&,
		FString&)> InBuild,
	FVoxelCavePlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	return GetOrBuildValue<
		FVoxelGenerationTileKey,
		FVoxelCavePlan,
		FBuildGate>(
			Shard.Lock,
			Shard.Caves,
			Shard.CaveBuilds,
			Shard.CaveKeys,
			Shard.CaveBacking,
			ControlBackingCapacity,
			*this,
			Resources,
			ControlConsumer,
			InKey,
			[this, &InBuild](FVoxelCavePlan& Value, FString& Error)
			{
				const double Started = FPlatformTime::Seconds();
				const bool bSuccess = InBuild(Value, Error);
				if (bSuccess || (!Error.StartsWith(TEXT("DependencyNotReady")) &&
					!Error.StartsWith(TEXT("CapacityBlocked")) && Error != TEXT("Canceled")))
					RecordPlanBuild(EVoxelGenerationPlanKind::Cave, (FPlatformTime::Seconds() - Started) * 1000.0, !bSuccess);
				return bSuccess;
			},
			OutPlan,
			OutError,
			InCancel,
			bAllowGameThreadBuilds,
			bAllowWorkerWait,
			[this](const uint64 InWait)
			{
				RecordGateWait(InWait);
			}, [this](const bool bHit) { RecordPlanLookup(EVoxelGenerationPlanKind::Cave, bHit); });
}

bool FVoxelGenerationPlanCache::FindFeature(
	const FVoxelGenerationTileKey& InKey,
	FVoxelFeaturePlanPtr& OutPlan) const
{
	const FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	FReadScopeLock Scope(
		Shard.Lock);

	if (const FVoxelFeaturePlanPtr* Found =
		Shard.Features.Find(InKey))
	{
		OutPlan = *Found;
		RecordPlanLookup(EVoxelGenerationPlanKind::Feature, OutPlan.IsValid());
		return OutPlan.IsValid();
	}

	RecordPlanLookup(EVoxelGenerationPlanKind::Feature, false);
	return false;
}

bool FVoxelGenerationPlanCache::FindEcology(
	const FVoxelEcologyTileKey& InKey,
	FVoxelEcologyPlanPtr& OutPlan) const
{
	const FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	FReadScopeLock Scope(Shard.Lock);
	if (const FVoxelEcologyPlanPtr* Found = Shard.Ecology.Find(InKey))
	{
		OutPlan = *Found;
		RecordPlanLookup(EVoxelGenerationPlanKind::Ecology, OutPlan.IsValid());
		return OutPlan.IsValid();
	}
	RecordPlanLookup(EVoxelGenerationPlanKind::Ecology, false);
	return false;
}

bool FVoxelGenerationPlanCache::GetOrBuildEcology(
	const FVoxelEcologyTileKey& InKey,
	TFunctionRef<bool(FVoxelEcologyPlan&, FString&)> InBuild,
	FVoxelEcologyPlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	FPlanShard& Shard = *PlanShards[PlanShardIndex(InKey)];
	return GetOrBuildValue<FVoxelEcologyTileKey, FVoxelEcologyPlan, FBuildGate>(
		Shard.Lock,
		Shard.Ecology,
		Shard.EcologyBuilds,
		Shard.EcologyKeys,
		Shard.EcologyBacking,
		ControlBackingCapacity,
		*this,
		Resources,
		ControlConsumer,
		InKey,
			[this, &InBuild](FVoxelEcologyPlan& Value, FString& Error)
			{
				const double Started = FPlatformTime::Seconds();
				const bool bSuccess = InBuild(Value, Error);
				if (bSuccess || (!Error.StartsWith(TEXT("DependencyNotReady")) &&
					!Error.StartsWith(TEXT("CapacityBlocked")) && Error != TEXT("Canceled")))
					RecordPlanBuild(EVoxelGenerationPlanKind::Ecology, (FPlatformTime::Seconds() - Started) * 1000.0, !bSuccess);
				return bSuccess;
			},
		OutPlan,
		OutError,
		InCancel,
		bAllowGameThreadBuilds,
		bAllowWorkerWait,
		[this](const uint64 InWait)
		{
			RecordGateWait(InWait);
		}, [this](const bool bHit) { RecordPlanLookup(EVoxelGenerationPlanKind::Ecology, bHit); });
}

bool FVoxelGenerationPlanCache::StoreFeature(
	const FVoxelGenerationTileKey& InKey,
	FVoxelFeaturePlanPtr InPlan,
	FString* OutError)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	FString Error;
	const bool bStored = StoreValue(Shard.Lock, Shard.Features, Shard.FeatureBuilds,
		Shard.FeatureKeys, Shard.FeatureBacking, ControlBackingCapacity, Resources, ControlConsumer, InKey, MoveTemp(InPlan), Error);
	if (OutError) *OutError = MoveTemp(Error);
	return bStored;
}

bool FVoxelGenerationPlanCache::GetOrBuildFeature(
	const FVoxelGenerationTileKey& InKey,
	TFunctionRef<bool(
		FVoxelFeaturePlan&,
		FString&)> InBuild,
	FVoxelFeaturePlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	return GetOrBuildValue<
		FVoxelGenerationTileKey,
		FVoxelFeaturePlan,
		FBuildGate>(
			Shard.Lock,
			Shard.Features,
			Shard.FeatureBuilds,
			Shard.FeatureKeys,
			Shard.FeatureBacking,
			ControlBackingCapacity,
			*this,
			Resources,
			ControlConsumer,
			InKey,
			[this, &InBuild](FVoxelFeaturePlan& Value, FString& Error)
			{
				const double Started = FPlatformTime::Seconds();
				const bool bSuccess = InBuild(Value, Error);
				if (bSuccess || (!Error.StartsWith(TEXT("DependencyNotReady")) &&
					!Error.StartsWith(TEXT("CapacityBlocked")) && Error != TEXT("Canceled")))
					RecordPlanBuild(EVoxelGenerationPlanKind::Feature, (FPlatformTime::Seconds() - Started) * 1000.0, !bSuccess);
				return bSuccess;
			},
			OutPlan,
			OutError,
			InCancel,
			bAllowGameThreadBuilds,
			bAllowWorkerWait,
			[this](const uint64 InWait)
			{
				RecordGateWait(InWait);
			}, [this](const bool bHit) { RecordPlanLookup(EVoxelGenerationPlanKind::Feature, bHit); });
}

bool FVoxelGenerationPlanCache::FindStructure(
	const FVoxelGenerationTileKey& InKey,
	FVoxelStructurePlanPtr& OutPlan) const
{
	const FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	FReadScopeLock Scope(
		Shard.Lock);

	if (const FVoxelStructurePlanPtr* Found =
		Shard.Structures.Find(InKey))
	{
		OutPlan = *Found;
		RecordPlanLookup(EVoxelGenerationPlanKind::Structure, OutPlan.IsValid());
		return OutPlan.IsValid();
	}

	RecordPlanLookup(EVoxelGenerationPlanKind::Structure, false);
	return false;
}

bool FVoxelGenerationPlanCache::StoreStructure(
	const FVoxelGenerationTileKey& InKey,
	FVoxelStructurePlanPtr InPlan,
	FString* OutError)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	FString Error;
	const bool bStored = StoreValue(Shard.Lock, Shard.Structures, Shard.StructureBuilds,
		Shard.StructureKeys, Shard.StructureBacking, ControlBackingCapacity, Resources, ControlConsumer, InKey, MoveTemp(InPlan), Error);
	if (OutError) *OutError = MoveTemp(Error);
	return bStored;
}

bool FVoxelGenerationPlanCache::GetOrBuildStructure(
	const FVoxelGenerationTileKey& InKey,
	TFunctionRef<bool(
		FVoxelStructurePlan&,
		FString&)> InBuild,
	FVoxelStructurePlanPtr& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	FPlanShard& Shard =
		*PlanShards[
			PlanShardIndex(InKey)];

	return GetOrBuildValue<
		FVoxelGenerationTileKey,
		FVoxelStructurePlan,
		FBuildGate>(
			Shard.Lock,
			Shard.Structures,
			Shard.StructureBuilds,
			Shard.StructureKeys,
			Shard.StructureBacking,
			ControlBackingCapacity,
			*this,
			Resources,
			ControlConsumer,
			InKey,
			[this, &InBuild](FVoxelStructurePlan& Value, FString& Error)
			{
				const double Started = FPlatformTime::Seconds();
				const bool bSuccess = InBuild(Value, Error);
				if (bSuccess || (!Error.StartsWith(TEXT("DependencyNotReady")) &&
					!Error.StartsWith(TEXT("CapacityBlocked")) && Error != TEXT("Canceled")))
					RecordPlanBuild(EVoxelGenerationPlanKind::Structure, (FPlatformTime::Seconds() - Started) * 1000.0, !bSuccess);
				return bSuccess;
			},
			OutPlan,
			OutError,
			InCancel,
			bAllowGameThreadBuilds,
			bAllowWorkerWait,
			[this](const uint64 InWait)
			{
				RecordGateWait(InWait);
			}, [this](const bool bHit) { RecordPlanLookup(EVoxelGenerationPlanKind::Structure, bHit); });
}

bool FVoxelGenerationPlanCache::UpdateRetention(
	const FVoxelGenerationCacheRetention& InRetention,
	const int32 InPointCount,
	TFunctionRef<bool(TArrayView<FVoxelGenerationCacheRetentionPoint>, FString&)> InFill,
	FString& OutError,
	const TAtomic<bool>* InCancel)
{
	if (InPointCount < 0)
	{
		OutError = TEXT("Oversized: generation cache retention point count");
		return false;
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	if (Resources && !ControlConsumer.IsValid())
	{
		OutError = TEXT("InvalidConsumer: generation cache retention requires the original complete control identity");
		return false;
	}
#if !WITH_DEV_AUTOMATION_TESTS
	if (!Resources)
	{
		OutError = TEXT("InvalidConsumer: generation cache retention has no original World ledger");
		return false;
	}
#endif

	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CandidateLease;
	FVoxelGenerationRequiredSourceScope CacheSources(Resources.Get(), this, EnumerateCacheRequiredSources);
	FVoxelGenerationCacheRetention Candidate;
	Candidate.HydrologyRegionSide = InRetention.HydrologyRegionSide;
	Candidate.HydrologyCellSize = InRetention.HydrologyCellSize;
	Candidate.Revision = InRetention.Revision;
	const uint64 Bytes = VoxelGenerationAllocation::Private::ArrayReserveBytes<
		FVoxelGenerationCacheRetentionPoint, FDefaultAllocator>(InPointCount);
	if (Resources)
	{
		FReadScopeLock Scope(RetentionLock);
		FVoxelGenerationRequiredCapacity Required;
		if (!FVoxelGenerationRequiredSourceScope::Collect(*Resources, nullptr, Required, OutError)) return false;
		const uint64 Limit = Resources->Snapshot().Limits.InputBytes;
		const uint64 PreviousBytes = Required.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)];
		if (Bytes > Limit || PreviousBytes > Limit - Bytes)
		{
			OutError = TEXT("Oversized: generation cache retention snapshot allocation peak exceeds original input pool limit");
			return false;
		}
		const auto Admission = Bytes ? Resources->TryAcquire(ControlConsumer, EVoxelTerrainResourcePool::Input,
			Bytes, CandidateLease, 0, PreviousBytes, Required.LeaseCount) : EVoxelTerrainResourceAdmission::Granted;
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
				? TEXT("CapacityUnachievable: retention snapshot and fixed native input")
				: TEXT("CapacityBlocked: generation cache retention snapshot input capacity");
			return false;
		}
	}
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}

	Candidate.Points.Reserve(InPointCount);
	Candidate.Points.SetNum(InPointCount);
	if (CandidateLease)
	{
		const uint64 ActualBytes = VoxelGenerationAllocation::AllocatedBytes(Candidate.Points);
		check(ActualBytes <= CandidateLease->Bytes());
		const bool bResized = CandidateLease->Resize(ActualBytes);
		check(bResized);
	}
	if (!InFill(MakeArrayView(Candidate.Points), OutError))
	{
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Canceled");
		}
		else if (OutError.IsEmpty())
		{
			OutError = TEXT("Generation cache retention source fill failed");
		}
		return false;
	}

	{
		FWriteScopeLock Scope(RetentionLock);
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Canceled");
			return false;
		}
		Swap(Retention.Points, Candidate.Points);
		ControlBackingCapacity.Replace(RetentionLease.Get(), CandidateLease.Get());
		Swap(RetentionLease, CandidateLease);
		Retention.HydrologyRegionSide = Candidate.HydrologyRegionSide;
		Retention.HydrologyCellSize = Candidate.HydrologyCellSize;
		Retention.Revision = Candidate.Revision;
	}
	Candidate.Points.Empty();
	CandidateLease.Reset();
	OutError.Reset();
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
void FVoxelGenerationPlanCache::UpdateRetention(const FVoxelGenerationCacheRetention& InRetention)
{
	FString Error;
	const bool bUpdated = UpdateRetention(InRetention, InRetention.Points.Num(),
		[&InRetention](TArrayView<FVoxelGenerationCacheRetentionPoint> OutPoints, FString&)
		{
			for (int32 Index = 0; Index < OutPoints.Num(); ++Index)
			{
				OutPoints[Index] = InRetention.Points[Index];
			}
			return true;
		}, Error);
	checkf(bUpdated, TEXT("%s"), *Error);
}
#endif

FVoxelGenerationCacheRetentionLease::FVoxelGenerationCacheRetentionLease(
	TSharedRef<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> InCache,
	TSharedRef<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InResourceLease,
	const FVoxelGenerationCacheRetentionPoint& InPoint,
	const uint64 InId)
	: ResourceLease(MoveTemp(InResourceLease))
	, Cache(MoveTemp(InCache))
	, Point(InPoint)
	, Id(InId)
{
}

FVoxelGenerationCacheRetentionLease::~FVoxelGenerationCacheRetentionLease()
{
	Cache->ReleaseTaskRetention(*this);
}

void FVoxelGenerationCacheRetentionLease::FDeleter::operator()(FVoxelGenerationCacheRetentionLease* InLease) const
{
	delete InLease;
}

uint64 FVoxelGenerationCacheRetentionLease::GetRequiredAllocationBytes()
{
	using FController = SharedPointerInternals::TReferenceControllerWithDeleter<
		FVoxelGenerationCacheRetentionLease, FDeleter, ESPMode::ThreadSafe>;
	return FMemory::QuantizeSize(sizeof(FVoxelGenerationCacheRetentionLease), alignof(FVoxelGenerationCacheRetentionLease)) +
		FMemory::QuantizeSize(sizeof(FController), alignof(FController));
}

bool FVoxelGenerationPlanCache::RetainForTask(
	const FVoxelGenerationCacheRetentionPoint& InPoint,
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer,
	TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>& OutLease,
	FString& OutError)
{
	if (!InConsumer.IsValid())
	{
		OutError = TEXT("InvalidConsumer: voxel cache retention requires a complete consumer key");
		return false;
	}
	if (Resources && (Resources.Get() != &InResources.Get() || InConsumer.WorldEpoch != ControlConsumer.WorldEpoch))
	{
		OutError = TEXT("InvalidConsumer: voxel cache retention must use the original World ledger");
		return false;
	}

	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
	TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> NewLease;
	FVoxelGenerationRequiredSourceScope CacheSources(Resources.Get(), this, EnumerateCacheRequiredSources);
	FVoxelGenerationRequiredSourceScope OldOutputSources(&InResources.Get(),
		OutLease && OutLease->ResourceLease->IsOwnedBy(InResources.Get()) ? &OutLease->ResourceLease.Get() : nullptr);
	{
		FWriteScopeLock Scope(RetentionLock);
		if (NextTaskRetentionId == MAX_uint64)
		{
			OutError = TEXT("CapacityUnachievable: voxel cache task retention identity exhausted");
			return false;
		}

		FVoxelGenerationRequiredCapacity Required;
		if (!FVoxelGenerationRequiredSourceScope::Collect(InResources.Get(), nullptr, Required, OutError)) return false;
		const auto Admission = InResources->TryAcquire(InConsumer, EVoxelTerrainResourcePool::Input,
			FVoxelGenerationCacheRetentionLease::GetRequiredAllocationBytes(), ResourceLease,
			0, Required.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			OutError = Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
				? TEXT("CapacityUnachievable: voxel cache task retention and original native sources")
				: TEXT("CapacityBlocked: voxel cache task retention input capacity");
			return false;
		}

		const uint64 Id = NextTaskRetentionId++;
		// deleter 随控制器存活；对象析构不能让尚有 weak 引用的控制器提前退容量。
		NewLease = TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe>(
			new FVoxelGenerationCacheRetentionLease(AsShared(), ResourceLease.ToSharedRef(), InPoint, Id),
			FVoxelGenerationCacheRetentionLease::FDeleter{ResourceLease.ToSharedRef()});
		NewLease->Previous = TaskRetentionTail;
		if (TaskRetentionTail)
		{
			TaskRetentionTail->Next = NewLease.Get();
		}
		else
		{
			TaskRetentionHead = NewLease.Get();
		}
		TaskRetentionTail = NewLease.Get();
	}

	OutLease = MoveTemp(NewLease);
	OutError.Reset();
	return true;
}

void FVoxelGenerationPlanCache::ReleaseTaskRetention(FVoxelGenerationCacheRetentionLease& InLease)
{
	FWriteScopeLock Scope(RetentionLock);
	if (InLease.Previous)
	{
		InLease.Previous->Next = InLease.Next;
	}
	else
	{
		TaskRetentionHead = InLease.Next;
	}
	if (InLease.Next)
	{
		InLease.Next->Previous = InLease.Previous;
	}
	else
	{
		TaskRetentionTail = InLease.Previous;
	}
	InLease.Previous = nullptr;
	InLease.Next = nullptr;
	InLease.Id = 0;
}

bool FVoxelGenerationPlanCache::IsRetained(
	const FInt64Vector2& InPosition,
	int32 FVoxelGenerationCacheRetentionPoint::* InRadius) const
{
	const auto ContainsPoint = [&InPosition, InRadius](const FVoxelGenerationCacheRetentionPoint& InPoint)
	{
		return FMath::Abs(InPosition.X - InPoint.Center.X) <= InPoint.*InRadius &&
			FMath::Abs(InPosition.Y - InPoint.Center.Y) <= InPoint.*InRadius;
	};
	for (const FVoxelGenerationCacheRetentionPoint& Point : Retention.Points)
	{
		if (ContainsPoint(Point))
		{
			return true;
		}
	}
	for (const FVoxelGenerationCacheRetentionLease* Lease = TaskRetentionHead; Lease; Lease = Lease->Next)
	{
		if (ContainsPoint(Lease->Point))
		{
			return true;
		}
	}
	return false;
}

void FVoxelGenerationPlanCache::TickMaintenance(
	const int32 InMaxEntries)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(
		Voxel_GenerationCacheMaintenance);

	int32 RemainingBudget =
		FMath::Max(
			0,
			InMaxEntries);

	if (RemainingBudget <= 0)
	{
		return;
	}
#if !UE_BUILD_SHIPPING
	uint64 DiagnosticInputUsed = 0, DiagnosticInputLimit = 0;
#endif
	bool bNaturalCapacityPressure = false;
	bool bHydrologyCapacityPressure = false;
	uint64 NaturalHeadroom = 0;
	uint64 HydrologyHeadroom = 0;
	uint64 RequestedHeadroom = 0;
	// 自然列由冻结配置确定；容量紧张时退休仅由 Cache 持有的正文，为新采样腾出空间。
	// 正在读取的 shared ref 及依赖就绪所需的五族计划继续保持原有生命周期。
	if (Resources)
	{
		const auto State = Resources->Snapshot();
#if !UE_BUILD_SHIPPING
		DiagnosticInputUsed = State.Used[int32(EVoxelTerrainResourcePool::Input)];
		DiagnosticInputLimit = State.Limits.InputBytes;
#endif
		const uint64 NativeLimit = State.Limits.ResidentBytes - State.Limits.OverlapBytes;
		// 至少留出一轮自然列和常规驻留区的 1/16，不能只在剩余不足一个计划正文时才开始退休。
		NaturalHeadroom = FMath::Min(NativeLimit / 4, FMath::Max(NativeLimit / 16,
			uint64(MaximumRetiredEntriesPerGroup * ShardCount) *
			(VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelBaseColumnEntry>() +
				VoxelBoundedAllocation::WorkerSharedBytes<const FVoxelNaturalColumnEntry>())));
		bNaturalCapacityPressure = State.RequiredResidentHeadroomBytes > 0 ||
			State.Used[int32(EVoxelTerrainResourcePool::Resident)] >= NativeLimit - NaturalHeadroom;
		RequestedHeadroom = State.RequiredResidentHeadroomBytes;
		const uint64 HydrologyAdmissionBytes = FMath::Max3(
			VoxelBoundedAllocation::WorkerSharedBytes<FHydrologyRegionOwner>(),
			VoxelBoundedAllocation::WorkerSharedBytes<FHydrologyGraphOwner>(),
			VoxelBoundedAllocation::WorkerSharedBytes<THydrologyFactOwner<FVoxelHydrologyComponentBuild, FVoxelHydrologyRiverComponent>>());
		int32 RegionSide;
		{
			FReadScopeLock Scope(RetentionLock);
			RegionSide = FMath::Max(0, Retention.HydrologyRegionSide);
		}
		const int64 RegionCells = int64(RegionSide) * RegionSide;
		const uint64 LocalAllocationBytes = RegionCells > MAX_int32 || uint64(RegionCells) > NaturalHeadroom / sizeof(FVoxelHydrologyLocalCell) ?
			NaturalHeadroom : VoxelBoundedAllocation::ArrayBytes<FVoxelHydrologyLocalCell>(int32(RegionCells));
		HydrologyHeadroom = FMath::Min(NaturalHeadroom, FMath::Max(HydrologyAdmissionBytes,
			LocalAllocationBytes));
		bHydrologyCapacityPressure = RequestedHeadroom > 0 ||
			State.Used[int32(EVoxelTerrainResourcePool::Resident)] >= NativeLimit - HydrologyHeadroom;
	}

	bool bActiveHydrologyBuild = false;
	if (!bHydrologyCapacityPressure)
	{
		// 求解会跨区反复读取；直接检查原构建门，不增加任务计数或第二份持有关系。
		for (const auto& Shard : PlanShards)
		{
			FReadScopeLock Scope(Shard->Lock);
			if (!Shard->HydrologyBuilds.IsEmpty() || !Shard->HydrologyGraphBuilds.IsEmpty() ||
                !Shard->HydrologyControls.Builds.IsEmpty() ||
                !Shard->HydrologyRunoff.Builds.IsEmpty() ||
                !Shard->HydrologySourceBucket.Builds.IsEmpty() ||
                !Shard->HydrologySources.Builds.IsEmpty() ||
                !Shard->HydrologyChannels.Builds.IsEmpty() || !Shard->RiverComponents.Builds.IsEmpty())
			{
				bActiveHydrologyBuild = true;
				break;
			}
		}
	}

	int32 RemainingGroups = 15;
	auto TakeGroupBudget =
		[&RemainingBudget, &RemainingGroups]()
		{
			const int32 GroupBudget =
				RemainingGroups > 0
					? int32((int64(RemainingBudget) + RemainingGroups - 1) / RemainingGroups)
					: 0;

			RemainingBudget -= GroupBudget;
			--RemainingGroups;
			return GroupBudget;
		};

	const int32 PressureColumnBudget = bNaturalCapacityPressure ?
		FMath::Min(MaximumRetiredEntriesPerGroup, RemainingBudget / 4) : 0;
	RemainingBudget -= PressureColumnBudget * 2;
	int32 HydrologyBudget = TakeGroupBudget();
	int32 TopologyBudget = TakeGroupBudget();
	int32 GraphBudget = TakeGroupBudget();
	int32 ControlsBudget = TakeGroupBudget();
	int32 RunoffBudget = TakeGroupBudget();
	int32 SourceBucketBudget = TakeGroupBudget();
	int32 SourcesBudget = TakeGroupBudget();
	int32 ChannelsBudget = TakeGroupBudget();
	int32 ComponentBudget = TakeGroupBudget();
	int32 BaseColumnBudget = TakeGroupBudget() + PressureColumnBudget;
	int32 NaturalColumnBudget = TakeGroupBudget() + PressureColumnBudget;
	int32 CaveBudget = TakeGroupBudget();
	int32 EcologyBudget = TakeGroupBudget();
	int32 FeatureBudget = TakeGroupBudget();
	int32 StructureBudget = TakeGroupBudget();
	TRetiredCacheValues<FVoxelBaseColumnEntry> RetiredBaseColumns;
	TRetiredCacheValues<FVoxelNaturalColumnEntry> RetiredNaturalColumns;
	TRetiredCacheValues<FVoxelHydrologyPlan> RetiredHydrology;
	TRetiredCacheValues<FVoxelHydrologyPlan> RetiredTopology;
	TRetiredCacheValues<FVoxelHydrologyRegionGraph> RetiredGraphs;
	TRetiredCacheValues<FVoxelHydrologyNetworkResult> RetiredControls;
	TRetiredCacheValues<FVoxelHydrologyNetworkRunoff> RetiredRunoff;
	TRetiredCacheValues<FVoxelHydrologySourceBucket> RetiredSourceBucket;
	TRetiredCacheValues<FVoxelHydrologySourcePlan> RetiredSources;
	TRetiredCacheValues<FVoxelHydrologyChannelPlan> RetiredChannels;
	TRetiredCacheValues<FVoxelHydrologyRiverComponent> RetiredComponents;
	TRetiredCacheValues<FVoxelCavePlan> RetiredCaves;
	TRetiredCacheValues<FVoxelEcologyPlan> RetiredEcology;
	TRetiredCacheValues<FVoxelFeaturePlan> RetiredFeatures;
	TRetiredCacheValues<FVoxelStructurePlan> RetiredStructures;

	// 保留锁覆盖逐项裁剪；任务点直接读取原节点，接纳与析构不能越过当前检查。
	TOptional<FReadScopeLock> RetentionScope;
	RetentionScope.Emplace(RetentionLock);

	if (Retention.Revision == 0 && NextTaskRetentionId == 1)
	{
		return;
	}
	// 依赖消费者跨批次保留租约。两个批次之间即使没有构建门，也仍可能复用上游水文正文。
	if (!bActiveHydrologyBuild && !bHydrologyCapacityPressure)
	{
		for (auto* Lease = TaskRetentionHead; Lease; Lease = Lease->Next)
		{
			if (Lease->Point.bKeepSharedHydrologyWhilePending)
			{
				bActiveHydrologyBuild = true;
				break;
			}
		}
	}
	const auto IsMacroRegionRetained = [this](const FIntPoint& InCoordinate)
	{
		const int64 Side = int64(Retention.HydrologyRegionSide) * Retention.HydrologyCellSize;
		if (Side <= 0) return false;
		const int64 MinX = FMath::Max(VoxelGeneration::WorldCellMin, int64(InCoordinate.X) * Side);
		const int64 MinY = FMath::Max(VoxelGeneration::WorldCellMin, int64(InCoordinate.Y) * Side);
		const int64 MaxX = FMath::Min(VoxelGeneration::WorldCellMaxExclusive - 1, (int64(InCoordinate.X) + 1) * Side - 1);
		const int64 MaxY = FMath::Min(VoxelGeneration::WorldCellMaxExclusive - 1, (int64(InCoordinate.Y) + 1) * Side - 1);
		if (MinX > MaxX || MinY > MaxY) return false;
		const auto Intersects = [&](const FVoxelGenerationCacheRetentionPoint& InPoint)
		{
			const int64 Radius = InPoint.HydrologyRadiusCells;
			return Radius >= 0 && MinX <= int64(InPoint.Center.X) + Radius && MaxX >= int64(InPoint.Center.X) - Radius &&
				MinY <= int64(InPoint.Center.Y) + Radius && MaxY >= int64(InPoint.Center.Y) - Radius;
		};
		for (const auto& Point : Retention.Points) if (Intersects(Point)) return true;
		for (auto* Lease = TaskRetentionHead; Lease; Lease = Lease->Next) if (Intersects(Lease->Point)) return true;
		return false;
	};

	const int32 ShardIndex =
		MaintenanceShardCursor %
		ShardCount;

	bool bRetirementLimited = false;
#if !UE_BUILD_SHIPPING
	static double NextPressureDiagnostic = 0.0;
	const bool bLogPressure = (bNaturalCapacityPressure ||
		(DiagnosticInputLimit && DiagnosticInputUsed >= DiagnosticInputLimit / 2)) &&
		FPlatformTime::Seconds() >= NextPressureDiagnostic;
	if (bLogPressure)
	{
		uint64 ControlBytes = 0;
		int32 ControlLeases = 0;
		GetRequiredInputCapacity(ControlBytes, ControlLeases);
		UE_LOG(LogTemp, Display, TEXT("Voxel fact input ownership: used=%llu limit=%llu cacheControlBytes=%llu cacheControlLeases=%d"),
			DiagnosticInputUsed, DiagnosticInputLimit, ControlBytes, ControlLeases);
	}
#endif

	{
		FNaturalShard& Shard =
			*NaturalShards[
				ShardIndex];

		FWriteScopeLock Scope(
			Shard.Lock);

		bRetirementLimited |= !TrimMapBudgeted(
			Shard.BaseColumns,
			Shard.BaseColumnKeys,
			Shard.BaseColumnCursor,
			BaseColumnBudget,
			RetiredBaseColumns, nullptr,
			[this](
				const FIntPoint& InKey)
			{
				return VoxelGeneration::IsWorldCell(InKey.X) && VoxelGeneration::IsWorldCell(InKey.Y) && IsRetained(
					FInt64Vector2(InKey.X, InKey.Y),
					&FVoxelGenerationCacheRetentionPoint::NaturalRadiusCells);
			}, bNaturalCapacityPressure);

		bRetirementLimited |= !TrimMapBudgeted(
			Shard.NaturalColumns,
			Shard.NaturalColumnKeys,
			Shard.NaturalColumnCursor,
			NaturalColumnBudget,
			RetiredNaturalColumns, nullptr,
			[this](
				const FIntPoint& InKey)
			{
				return VoxelGeneration::IsWorldCell(InKey.X) && VoxelGeneration::IsWorldCell(InKey.Y) && IsRetained(
					FInt64Vector2(InKey.X, InKey.Y),
					&FVoxelGenerationCacheRetentionPoint::NaturalRadiusCells);
			}, bNaturalCapacityPressure);

	}

	{
		FPlanShard& Shard =
			*PlanShards[
				ShardIndex];

		FWriteScopeLock Scope(
			Shard.Lock);

		const int32 PreviousHydrologyCount = Shard.Hydrology.Num();
		bRetirementLimited |= !TrimMapBudgeted(
			Shard.Hydrology,
			Shard.HydrologyKeys,
			Shard.HydrologyCursor,
			HydrologyBudget,
			RetiredHydrology, &PlanAvailabilityRevision,
			[this](
				const FVoxelHydrologyRegionKey& InKey)
			{
				FInt64Vector2 RegionCenter;
				return TryHydrologyRetentionPosition(InKey,
					VoxelHydrology::CoverageSide, 1, RegionCenter) && IsRetained(
					RegionCenter,
					&FVoxelGenerationCacheRetentionPoint::HydrologyRadiusCells);
			});
		if (Shard.Hydrology.Num() != PreviousHydrologyCount)
		{
			check(HydrologyRetirementRevision.Load() != MAX_uint64);
			++HydrologyRetirementRevision;
		}

        bRetirementLimited |= !TrimMapBudgeted(
            Shard.HydrologyTopology, Shard.HydrologyTopologyKeys, Shard.HydrologyTopologyCursor,
            TopologyBudget, RetiredTopology, &PlanAvailabilityRevision,
            [this, &Shard, bHydrologyCapacityPressure, bActiveHydrologyBuild](const FVoxelHydrologyRegionKey& Key)
            {
                const auto* Cached = Shard.HydrologyTopology.Find(Key);
                if (!Cached) return false;
                if (!Cached->IsUnique()) return true;
                if (bHydrologyCapacityPressure) return false;
                if (bActiveHydrologyBuild) return true;
                const auto& Grid = (*Cached)->Grid;
                if (Grid.CellSize <= 0 || Grid.Width <= 0 || Grid.Height <= 0) return false;
                const int64 MinimumX = FMath::Max<int64>(VoxelGeneration::WorldCellMin,
                    int64(Grid.WorldMinCell.X) * Grid.CellSize);
                const int64 MinimumY = FMath::Max<int64>(VoxelGeneration::WorldCellMin,
                    int64(Grid.WorldMinCell.Y) * Grid.CellSize);
                const int64 MaximumX = FMath::Min<int64>(VoxelGeneration::WorldCellMaxExclusive - 1,
                    (int64(Grid.WorldMinCell.X) + Grid.Width) * Grid.CellSize - 1);
                const int64 MaximumY = FMath::Min<int64>(VoxelGeneration::WorldCellMaxExclusive - 1,
                    (int64(Grid.WorldMinCell.Y) + Grid.Height) * Grid.CellSize - 1);
                if (MinimumX > MaximumX || MinimumY > MaximumY) return false;
                // 沿已发布拓扑的真实格域保留，不能把外部引用短暂清空当作任务已结束。
                const auto Intersects = [&](const FVoxelGenerationCacheRetentionPoint& Point)
                {
                    const int64 Radius = Point.HydrologyRadiusCells;
                    return Radius >= 0 && MinimumX <= int64(Point.Center.X) + Radius &&
                        MaximumX >= int64(Point.Center.X) - Radius &&
                        MinimumY <= int64(Point.Center.Y) + Radius &&
                        MaximumY >= int64(Point.Center.Y) - Radius;
                };
                for (const auto& Point : Retention.Points) if (Intersects(Point)) return true;
                for (auto* Lease = TaskRetentionHead; Lease; Lease = Lease->Next)
                    if (Intersects(Lease->Point)) return true;
                return false;
            });

		bRetirementLimited |= !TrimMapBudgeted(
			Shard.HydrologyGraphs, Shard.HydrologyGraphKeys, Shard.HydrologyGraphCursor,
			GraphBudget, RetiredGraphs, &PlanAvailabilityRevision,
			[this, &Shard, bHydrologyCapacityPressure, bActiveHydrologyBuild](const FVoxelHydrologyRegionKey& InKey)
			{
				const auto* Cached = Shard.HydrologyGraphs.Find(InKey);
				if (!Cached)
				{
					return false;
				}
				if (!Cached->IsUnique())
				{
					return true;
				}
				if (bHydrologyCapacityPressure)
				{
					return false;
				}
				if (bActiveHydrologyBuild)
				{
					return true;
				}
				const auto& Graph = **Cached;
				const int64 MinX = int64(Graph.Minimum.X) * Graph.CellSize;
				const int64 MinY = int64(Graph.Minimum.Y) * Graph.CellSize;
				const int64 MaxX = FMath::Min(VoxelGeneration::WorldCellMaxExclusive - 1, (int64(Graph.Minimum.X) + Graph.Width) * Graph.CellSize - 1);
				const int64 MaxY = FMath::Min(VoxelGeneration::WorldCellMaxExclusive - 1, (int64(Graph.Minimum.Y) + Graph.Height) * Graph.CellSize - 1);
				const auto Intersects = [&](const FVoxelGenerationCacheRetentionPoint& InPoint)
				{
					const int64 Radius = InPoint.HydrologyRadiusCells;
					return Radius >= 0 && MinX <= int64(InPoint.Center.X) + Radius && MaxX >= int64(InPoint.Center.X) - Radius &&
						MinY <= int64(InPoint.Center.Y) + Radius && MaxY >= int64(InPoint.Center.Y) - Radius;
				};
				for (const auto& Point : Retention.Points)
				{
					if (Intersects(Point))
					{
						return true;
					}
				}
				for (auto* Lease = TaskRetentionHead; Lease; Lease = Lease->Next)
				{
					if (Intersects(Lease->Point))
					{
						return true;
					}
				}
				return false;
			});

        bRetirementLimited |= !TrimMapBudgeted(Shard.HydrologyControls.Values, Shard.HydrologyControls.Keys,
            Shard.HydrologyControls.Cursor, ControlsBudget, RetiredControls, &PlanAvailabilityRevision,
            [this, &Shard, &IsMacroRegionRetained, bActiveHydrologyBuild, bHydrologyCapacityPressure](const FVoxelHydrologyNetworkKey& InKey)
            {
                const auto* Cached = Shard.HydrologyControls.Values.Find(InKey);
                const int32 Side = Retention.HydrologyRegionSide;
                return Cached && (!Cached->IsUnique() || (!bHydrologyCapacityPressure &&
					(bActiveHydrologyBuild || (Side > 0 && IsMacroRegionRetained(FIntPoint(
						VoxelGeneration::FloorDivide(InKey.Seed.X, Side), VoxelGeneration::FloorDivide(InKey.Seed.Y, Side)))))));
            }, bHydrologyCapacityPressure);
        bRetirementLimited |= !TrimMapBudgeted(Shard.HydrologyRunoff.Values, Shard.HydrologyRunoff.Keys,
            Shard.HydrologyRunoff.Cursor, RunoffBudget, RetiredRunoff, &PlanAvailabilityRevision,
            [&Shard, &IsMacroRegionRetained, bActiveHydrologyBuild, bHydrologyCapacityPressure](const FVoxelHydrologyRegionKey& InKey)
            {
                const auto* Cached = Shard.HydrologyRunoff.Values.Find(InKey);
                return Cached && (!Cached->IsUnique() || (!bHydrologyCapacityPressure &&
					(bActiveHydrologyBuild || IsMacroRegionRetained(InKey.Coordinate))));
            }, bHydrologyCapacityPressure);
        bRetirementLimited |= !TrimMapBudgeted(Shard.HydrologySourceBucket.Values, Shard.HydrologySourceBucket.Keys,
            Shard.HydrologySourceBucket.Cursor, SourceBucketBudget, RetiredSourceBucket, &PlanAvailabilityRevision,
            [&Shard, bActiveHydrologyBuild](const FVoxelHydrologyRegionKey& InKey)
            {
                const auto* Cached = Shard.HydrologySourceBucket.Values.Find(InKey);
                return Cached && (!Cached->IsUnique() || bActiveHydrologyBuild);
            }, bHydrologyCapacityPressure);
        bRetirementLimited |= !TrimMapBudgeted(Shard.HydrologySources.Values, Shard.HydrologySources.Keys,
            Shard.HydrologySources.Cursor, SourcesBudget, RetiredSources, &PlanAvailabilityRevision,
            [&Shard, &IsMacroRegionRetained, bActiveHydrologyBuild, bHydrologyCapacityPressure](const FVoxelHydrologyRegionKey& InKey)
            {
                const auto* Cached = Shard.HydrologySources.Values.Find(InKey);
                return Cached && (!Cached->IsUnique() || (!bHydrologyCapacityPressure &&
					(bActiveHydrologyBuild || IsMacroRegionRetained(InKey.Coordinate))));
            }, bHydrologyCapacityPressure);
        bRetirementLimited |= !TrimMapBudgeted(Shard.HydrologyChannels.Values, Shard.HydrologyChannels.Keys,
            Shard.HydrologyChannels.Cursor, ChannelsBudget, RetiredChannels, &PlanAvailabilityRevision,
            [&Shard, &IsMacroRegionRetained, bActiveHydrologyBuild, bHydrologyCapacityPressure](const FVoxelHydrologyChannelKey& InKey)
            {
                const auto* Cached = Shard.HydrologyChannels.Values.Find(InKey);
                return Cached && (!Cached->IsUnique() || (!bHydrologyCapacityPressure &&
					(bActiveHydrologyBuild || IsMacroRegionRetained(InKey.Coordinate))));
            }, bHydrologyCapacityPressure);

		const int32 FirstRetiredComponent = RetiredComponents.Num();
		bRetirementLimited |= !TrimMapBudgeted(
			Shard.RiverComponents.Values, Shard.RiverComponents.Keys, Shard.RiverComponents.Cursor,
			ComponentBudget, RetiredComponents, &PlanAvailabilityRevision,
			[&Shard, &IsMacroRegionRetained](const FVoxelHydrologyChannelKey& Key)
			{
				const auto& Component = Shard.RiverComponents.Values.FindChecked(Key);
				if (!Component.IsUnique()) return true;
				return IsMacroRegionRetained(Key.Coordinate);
			});
		if (RetiredComponents.Num() != FirstRetiredComponent)
		{
			check(HydrologyRetirementRevision.Load() != MAX_uint64);
			++HydrologyRetirementRevision;
		}

		bRetirementLimited |= !TrimMapBudgeted(
			Shard.Caves,
			Shard.CaveKeys,
			Shard.CaveCursor,
			CaveBudget,
			RetiredCaves, &PlanAvailabilityRevision,
			[this](
				const FVoxelGenerationTileKey& InKey)
			{
				FInt64Vector2 Origin;
				return TryTileRetentionPosition(InKey.Coordinate, GenerationPlanTileSide, false, Origin) && IsRetained(
					Origin,
					&FVoxelGenerationCacheRetentionPoint::PlanRadiusCells);
			});

		bRetirementLimited |= !TrimMapBudgeted(
			Shard.Ecology,
			Shard.EcologyKeys,
			Shard.EcologyCursor,
			EcologyBudget,
			RetiredEcology, &PlanAvailabilityRevision,
			[this](const FVoxelEcologyTileKey& InKey)
			{
				FInt64Vector2 Center;
				return TryTileRetentionPosition(FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0),
					64, true, Center) && IsRetained(
					Center,
					&FVoxelGenerationCacheRetentionPoint::PlanRadiusCells);
			});

		bRetirementLimited |= !TrimMapBudgeted(
			Shard.Features,
			Shard.FeatureKeys,
			Shard.FeatureCursor,
			FeatureBudget,
			RetiredFeatures, &PlanAvailabilityRevision,
			[this](
				const FVoxelGenerationTileKey& InKey)
			{
				FInt64Vector2 Origin;
				return TryTileRetentionPosition(InKey.Coordinate, GenerationPlanTileSide, false, Origin) && IsRetained(
					Origin,
					&FVoxelGenerationCacheRetentionPoint::PlanRadiusCells);
			});

		bRetirementLimited |= !TrimMapBudgeted(
			Shard.Structures,
			Shard.StructureKeys,
			Shard.StructureCursor,
			StructureBudget,
			RetiredStructures, &PlanAvailabilityRevision,
			[this](
				const FVoxelGenerationTileKey& InKey)
			{
				FInt64Vector2 Origin;
				return TryTileRetentionPosition(InKey.Coordinate, GenerationPlanTileSide, false, Origin) && IsRetained(
					Origin,
					&FVoxelGenerationCacheRetentionPoint::PlanRadiusCells);
			});


#if !UE_BUILD_SHIPPING
		if (bLogPressure)
		{
			uint64 BodyBytes[8] = {};
			int32 BodyCounts[8] = {};
			int32 AdvancingRegions = 0;
			uint64 MaximumBytes = 0;
			int32 MaximumKind = INDEX_NONE;
			const auto AddBody = [&](const int32 Kind, const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& Lease)
			{
				if (!Lease) return;
				const uint64 Bytes = Lease->Bytes();
				BodyBytes[Kind] += Bytes;
				++BodyCounts[Kind];
				if (Bytes > MaximumBytes)
				{
					MaximumBytes = Bytes;
					MaximumKind = Kind;
				}
			};
			for (const auto& Pair : Shard.HydrologyBuilds)
			{
				const auto& Gate = *Pair.Value;
				const auto& Owner = Gate.HydrologyOwner;
				if (!Owner) continue;
				AddBody(0, Owner->BodyLease);
				if (Gate.bAdvancingHydrology) ++AdvancingRegions;
			}
			for (const auto& Pair : Shard.HydrologyGraphBuilds)
				if (Pair.Value->HydrologyGraphOwner) AddBody(2, Pair.Value->HydrologyGraphOwner->BodyLease);
			const auto AddFacts = [&](const auto& Builds, const int32 Kind)
			{
				for (const auto& Pair : Builds)
					if (Pair.Value->HydrologyFactOwner) AddBody(Kind, Pair.Value->HydrologyFactOwner->BodyLease);
			};
			AddFacts(Shard.HydrologyControls.Builds, 7);
			AddFacts(Shard.HydrologyRunoff.Builds, 3);
			AddFacts(Shard.HydrologySourceBucket.Builds, 4);
			AddFacts(Shard.HydrologySources.Builds, 5);
			AddFacts(Shard.HydrologyChannels.Builds, 6);
			AddFacts(Shard.RiverComponents.Builds, 1);
			UE_LOG(LogTemp, Display, TEXT("Voxel fact build pressure: shard=%d region=%d/%llu component=%d/%llu graph=%d/%llu runoff=%d/%llu bucket=%d/%llu sources=%d/%llu channels=%d/%llu controls=%d/%llu advancingRegions=%d topologyBuilders=%d maxKind=%d maxBytes=%llu"),
				ShardIndex, BodyCounts[0], BodyBytes[0], BodyCounts[1], BodyBytes[1], BodyCounts[2], BodyBytes[2],
				BodyCounts[3], BodyBytes[3], BodyCounts[4], BodyBytes[4], BodyCounts[5], BodyBytes[5], BodyCounts[6], BodyBytes[6], BodyCounts[7], BodyBytes[7],
				AdvancingRegions, Shard.HydrologyTopologyBuilds.Num(), MaximumKind, MaximumBytes);
		}
#endif
	}
	if (!bRetirementLimited)
	{
		MaintenanceShardCursor = (ShardIndex + 1) % ShardCount;
	}
	RetentionScope.Reset();
	for (const auto& Runoff : RetiredRunoff)
		UE_LOG(LogTemp, Display, TEXT("Voxel runoff lifecycle: event=Retired generation=%llu region=(%d,%d) lease=%llu fingerprint=%llu pressure=%d"),
			Runoff->Generation, Runoff->Coordinate.X, Runoff->Coordinate.Y, Runoff->ResourceLease ? Runoff->ResourceLease->Serial() : 0,
			Runoff->Fingerprint, int32(bHydrologyCapacityPressure));
#if !UE_BUILD_SHIPPING
	if (bLogPressure)
	{
		const auto State = Resources->Snapshot();
		UE_LOG(LogTemp, Display, TEXT("Voxel natural cache pressure: epoch=%llu resident=%llu nativeLimit=%llu headroom=%llu hydrologyHeadroom=%llu requestedHeadroom=%llu hydrologyPressure=%d checkedLimit=%d retiredBase=%d retiredNatural=%d shard=%d"),
			ControlConsumer.WorldEpoch, State.Used[int32(EVoxelTerrainResourcePool::Resident)],
			State.Limits.ResidentBytes - State.Limits.OverlapBytes, NaturalHeadroom, HydrologyHeadroom, RequestedHeadroom, int32(bHydrologyCapacityPressure), InMaxEntries,
			RetiredBaseColumns.Num(), RetiredNaturalColumns.Num(), ShardIndex);
		NextPressureDiagnostic = FPlatformTime::Seconds() + 5.0;
	}
#endif
	RetiredBaseColumns.Reset();
	RetiredNaturalColumns.Reset();
	RetiredHydrology.Reset();
	RetiredTopology.Reset();
	RetiredGraphs.Reset();
	RetiredControls.Reset();
	RetiredRunoff.Reset();
	RetiredSourceBucket.Reset();
	RetiredSources.Reset();
	RetiredChannels.Reset();
	RetiredComponents.Reset();
	RetiredCaves.Reset();
	RetiredEcology.Reset();
	RetiredFeatures.Reset();
	RetiredStructures.Reset();
}

void FVoxelGenerationPlanCache::Reset()
{
	bHydrologyResetting.Store(true);
	check(PlanAvailabilityRevision.Load() != MAX_uint64);
	++PlanAvailabilityRevision;
	check(HydrologyRetirementRevision.Load() != MAX_uint64);
	++HydrologyRetirementRevision;
	check(HydrologyGeneration.Load() != MAX_uint64);
	++HydrologyGeneration;
	ON_SCOPE_EXIT
	{
		bHydrologyResetting.Store(false);
	};
	{
		FWriteScopeLock RetentionScope(RetentionLock);
		MaintenanceShardCursor = 0;
		// 配方身份属于此 Cache 生命周期；Reset 只清正文，同配方可重建。
	}

	// 每个 shard 采用 Retention -> shard 顺序；原正文及 backing 在两把锁外退休。
	for (int32 Index = 0;
		Index < ShardCount;
		++Index)
	{
		{
			FNaturalShard& Shard =
				*NaturalShards[Index];

			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredBaseLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredNaturalLease;
			TMap<FIntPoint, FVoxelBaseColumnEntryPtr> RetiredBaseColumns;
			TMap<FIntPoint, FVoxelNaturalColumnEntryPtr> RetiredNaturalColumns;
			{
				FWriteScopeLock RetentionScope(RetentionLock);
				FWriteScopeLock Scope(Shard.Lock);
				CancelBuildGates(Shard.BaseColumnBuilds);
				CancelBuildGates(Shard.NaturalColumnBuilds);
				Shard.BaseColumnBuilds.Reset();
				Shard.NaturalColumnBuilds.Reset();

				RetiredBaseColumns = MoveTemp(Shard.BaseColumns);
				RetiredNaturalColumns = MoveTemp(Shard.NaturalColumns);
				ControlBackingCapacity.Replace(Shard.BaseColumnBacking.ValuesLease.Get(), nullptr);
				ControlBackingCapacity.Replace(Shard.NaturalColumnBacking.ValuesLease.Get(), nullptr);
				RetiredBaseLease = MoveTemp(Shard.BaseColumnBacking.ValuesLease);
				RetiredNaturalLease = MoveTemp(Shard.NaturalColumnBacking.ValuesLease);
				Shard.BaseColumnBacking.ValuesCapacity = 0;
				Shard.NaturalColumnBacking.ValuesCapacity = 0;
				Shard.BaseColumnKeys.Reset();
				Shard.NaturalColumnKeys.Reset();
				Shard.BaseColumnCursor = 0;
				Shard.NaturalColumnCursor = 0;
			}
		}

		{
			FPlanShard& Shard =
				*PlanShards[Index];

			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredHydrologyLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredHydrologyBuildsLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredTopologyLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredGraphsLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredGraphBuildsLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredCaveLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredEcologyLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredFeatureLease;
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiredStructureLease;
			TMap<FVoxelHydrologyRegionKey, FVoxelHydrologyPlanPtr> RetiredHydrology;
			TMap<FVoxelHydrologyRegionKey, TSharedPtr<FBuildGate, ESPMode::ThreadSafe>> RetiredHydrologyBuilds;
			TMap<FVoxelHydrologyRegionKey, FVoxelHydrologyPlanPtr> RetiredTopology;
			TMap<FVoxelHydrologyRegionKey, FVoxelHydrologyRegionGraphPtr> RetiredGraphs;
			TMap<FVoxelHydrologyRegionKey, TSharedPtr<FBuildGate, ESPMode::ThreadSafe>> RetiredGraphBuilds;
            THydrologyFactStorage<FVoxelHydrologyNetworkResult, FVoxelHydrologyNetworkKey> RetiredControls;
            THydrologyFactStorage<FVoxelHydrologyNetworkRunoff> RetiredRunoff;
            THydrologyFactStorage<FVoxelHydrologySourceBucket> RetiredSourceBucket;
            THydrologyFactStorage<FVoxelHydrologySourcePlan> RetiredSources;
            THydrologyFactStorage<FVoxelHydrologyChannelPlan, FVoxelHydrologyChannelKey> RetiredChannels;
			THydrologyFactStorage<FVoxelHydrologyRiverComponent, FVoxelHydrologyChannelKey> RetiredComponents;
			TMap<FVoxelGenerationTileKey, FVoxelCavePlanPtr> RetiredCaves;
			TMap<FVoxelEcologyTileKey, FVoxelEcologyPlanPtr> RetiredEcology;
			TMap<FVoxelGenerationTileKey, FVoxelFeaturePlanPtr> RetiredFeatures;
			TMap<FVoxelGenerationTileKey, FVoxelStructurePlanPtr> RetiredStructures;
			{
				FWriteScopeLock RetentionScope(RetentionLock);
				FWriteScopeLock Scope(Shard.Lock);
				for (const auto& Pair : Shard.HydrologyBuilds)
				{
					if (Pair.Value->HydrologyOwner) Pair.Value->HydrologyOwner->bCanceled.Store(true);
				}
				CancelBuildGates(Shard.HydrologyBuilds);
				for (const auto& Pair : Shard.HydrologyGraphBuilds)
				{
					if (Pair.Value->HydrologyGraphOwner)
					{
						Pair.Value->HydrologyGraphOwner->bCanceled.Store(true);
					}
				}
				CancelBuildGates(Shard.HydrologyGraphBuilds);
				RetiredGraphBuilds = MoveTemp(Shard.HydrologyGraphBuilds);
				ControlBackingCapacity.Replace(Shard.HydrologyGraphBacking.BuildsLease.Get(), nullptr);
				RetiredGraphBuildsLease = MoveTemp(Shard.HydrologyGraphBacking.BuildsLease);
				Shard.HydrologyGraphBacking.BuildsCapacity = 0;
                for (const auto& Pair : Shard.HydrologyControls.Builds)
                    if (Pair.Value->HydrologyFactOwner) Pair.Value->HydrologyFactOwner->bCanceled.Store(true);
                CancelBuildGates(Shard.HydrologyControls.Builds);
                ControlBackingCapacity.Replace(Shard.HydrologyControls.Backing.ValuesLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologyControls.Backing.BuildsLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologyControls.Backing.KeysLease.Get(), nullptr);
                RetiredControls = MoveTemp(Shard.HydrologyControls);
                Shard.HydrologyControls.Backing = FBackingReservation();
                Shard.HydrologyControls.Cursor = 0;
                for (const auto& Pair : Shard.HydrologyRunoff.Builds)
                    if (Pair.Value->HydrologyFactOwner) Pair.Value->HydrologyFactOwner->bCanceled.Store(true);
                CancelBuildGates(Shard.HydrologyRunoff.Builds);
                ControlBackingCapacity.Replace(Shard.HydrologyRunoff.Backing.ValuesLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologyRunoff.Backing.BuildsLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologyRunoff.Backing.KeysLease.Get(), nullptr);
                RetiredRunoff = MoveTemp(Shard.HydrologyRunoff);
                Shard.HydrologyRunoff.Backing = FBackingReservation();
                Shard.HydrologyRunoff.Cursor = 0;
                for (const auto& Pair : Shard.HydrologySourceBucket.Builds)
                    if (Pair.Value->HydrologyFactOwner) Pair.Value->HydrologyFactOwner->bCanceled.Store(true);
                CancelBuildGates(Shard.HydrologySourceBucket.Builds);
                ControlBackingCapacity.Replace(Shard.HydrologySourceBucket.Backing.ValuesLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologySourceBucket.Backing.BuildsLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologySourceBucket.Backing.KeysLease.Get(), nullptr);
                RetiredSourceBucket = MoveTemp(Shard.HydrologySourceBucket);
                Shard.HydrologySourceBucket.Backing = FBackingReservation();
                Shard.HydrologySourceBucket.Cursor = 0;
                for (const auto& Pair : Shard.HydrologySources.Builds)
                    if (Pair.Value->HydrologyFactOwner) Pair.Value->HydrologyFactOwner->bCanceled.Store(true);
                CancelBuildGates(Shard.HydrologySources.Builds);
                ControlBackingCapacity.Replace(Shard.HydrologySources.Backing.ValuesLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologySources.Backing.BuildsLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologySources.Backing.KeysLease.Get(), nullptr);
                RetiredSources = MoveTemp(Shard.HydrologySources);
                Shard.HydrologySources.Backing = FBackingReservation();
                Shard.HydrologySources.Cursor = 0;
                for (const auto& Pair : Shard.HydrologyChannels.Builds)
                    if (Pair.Value->HydrologyFactOwner) Pair.Value->HydrologyFactOwner->bCanceled.Store(true);
                CancelBuildGates(Shard.HydrologyChannels.Builds);
                ControlBackingCapacity.Replace(Shard.HydrologyChannels.Backing.ValuesLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologyChannels.Backing.BuildsLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.HydrologyChannels.Backing.KeysLease.Get(), nullptr);
                RetiredChannels = MoveTemp(Shard.HydrologyChannels);
                Shard.HydrologyChannels.Backing = FBackingReservation();
                Shard.HydrologyChannels.Cursor = 0;
                for (const auto& Pair : Shard.RiverComponents.Builds)
                    if (Pair.Value->HydrologyFactOwner) Pair.Value->HydrologyFactOwner->bCanceled.Store(true);
                CancelBuildGates(Shard.RiverComponents.Builds);
                ControlBackingCapacity.Replace(Shard.RiverComponents.Backing.ValuesLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.RiverComponents.Backing.BuildsLease.Get(), nullptr);
                ControlBackingCapacity.Replace(Shard.RiverComponents.Backing.KeysLease.Get(), nullptr);
                RetiredComponents = MoveTemp(Shard.RiverComponents);
                Shard.RiverComponents.Backing = FBackingReservation();
                Shard.RiverComponents.Cursor = 0;
				CancelBuildGates(Shard.HydrologyTopologyBuilds);
				CancelBuildGates(Shard.CaveBuilds);
				CancelBuildGates(Shard.EcologyBuilds);
				CancelBuildGates(Shard.FeatureBuilds);
				CancelBuildGates(Shard.StructureBuilds);
				RetiredHydrologyBuilds = MoveTemp(Shard.HydrologyBuilds);
				ControlBackingCapacity.Replace(Shard.HydrologyBacking.BuildsLease.Get(), nullptr);
				RetiredHydrologyBuildsLease = MoveTemp(Shard.HydrologyBacking.BuildsLease);
				Shard.HydrologyBacking.BuildsCapacity = 0;
				Shard.HydrologyTopologyBuilds.Reset();
				Shard.CaveBuilds.Reset();
				Shard.EcologyBuilds.Reset();
				Shard.FeatureBuilds.Reset();
				Shard.StructureBuilds.Reset();

				RetiredHydrology = MoveTemp(Shard.Hydrology);
				RetiredTopology = MoveTemp(Shard.HydrologyTopology);
				RetiredGraphs = MoveTemp(Shard.HydrologyGraphs);
				RetiredCaves = MoveTemp(Shard.Caves);
				RetiredEcology = MoveTemp(Shard.Ecology);
				RetiredFeatures = MoveTemp(Shard.Features);
				RetiredStructures = MoveTemp(Shard.Structures);
				ControlBackingCapacity.Replace(Shard.HydrologyBacking.ValuesLease.Get(), nullptr);
				ControlBackingCapacity.Replace(Shard.HydrologyTopologyBacking.ValuesLease.Get(), nullptr);
				ControlBackingCapacity.Replace(Shard.HydrologyGraphBacking.ValuesLease.Get(), nullptr);
				ControlBackingCapacity.Replace(Shard.CaveBacking.ValuesLease.Get(), nullptr);
				ControlBackingCapacity.Replace(Shard.EcologyBacking.ValuesLease.Get(), nullptr);
				ControlBackingCapacity.Replace(Shard.FeatureBacking.ValuesLease.Get(), nullptr);
				ControlBackingCapacity.Replace(Shard.StructureBacking.ValuesLease.Get(), nullptr);
				RetiredHydrologyLease = MoveTemp(Shard.HydrologyBacking.ValuesLease);
				RetiredTopologyLease = MoveTemp(Shard.HydrologyTopologyBacking.ValuesLease);
				RetiredGraphsLease = MoveTemp(Shard.HydrologyGraphBacking.ValuesLease);
				RetiredCaveLease = MoveTemp(Shard.CaveBacking.ValuesLease);
				RetiredEcologyLease = MoveTemp(Shard.EcologyBacking.ValuesLease);
				RetiredFeatureLease = MoveTemp(Shard.FeatureBacking.ValuesLease);
				RetiredStructureLease = MoveTemp(Shard.StructureBacking.ValuesLease);
				Shard.HydrologyBacking.ValuesCapacity = 0;
				Shard.HydrologyTopologyBacking.ValuesCapacity = 0;
				Shard.HydrologyGraphBacking.ValuesCapacity = 0;
				Shard.CaveBacking.ValuesCapacity = 0;
				Shard.EcologyBacking.ValuesCapacity = 0;
				Shard.FeatureBacking.ValuesCapacity = 0;
				Shard.StructureBacking.ValuesCapacity = 0;
				Shard.HydrologyKeys.Reset();
				Shard.HydrologyTopologyKeys.Reset();
				Shard.HydrologyGraphKeys.Reset();
				Shard.CaveKeys.Reset();
				Shard.EcologyKeys.Reset();
				Shard.FeatureKeys.Reset();
				Shard.StructureKeys.Reset();
				Shard.HydrologyCursor = 0;
				Shard.HydrologyTopologyCursor = 0;
				Shard.HydrologyGraphCursor = 0;
				Shard.CaveCursor = 0;
				Shard.EcologyCursor = 0;
				Shard.FeatureCursor = 0;
				Shard.StructureCursor = 0;
			}
		}
	}
}

FVoxelGenerationCacheStats
FVoxelGenerationPlanCache::GetStats(const bool bInIncludeAllocatedBytes) const
{
	FVoxelGenerationCacheStats Stats;

	for (int32 Index = 0;
		Index < ShardCount;
		++Index)
	{
		{
			const FNaturalShard& Shard =
				*NaturalShards[Index];

			FReadScopeLock Scope(
				Shard.Lock);

			Stats.BaseColumns +=
				Shard.BaseColumns.Num();

			Stats.NaturalColumns +=
				Shard.NaturalColumns.Num();

		}

		{
			const FPlanShard& Shard =
				*PlanShards[Index];

			FReadScopeLock Scope(
				Shard.Lock);

			Stats.Hydrology +=
				Shard.Hydrology.Num();
			Stats.HydrologyGraphs += Shard.HydrologyGraphs.Num();
			Stats.HydrologyControls += Shard.HydrologyControls.Values.Num();

			Stats.Caves +=
				Shard.Caves.Num();

			Stats.Ecology +=
				Shard.Ecology.Num();

			Stats.Features +=
				Shard.Features.Num();

			Stats.Structures +=
				Shard.Structures.Num();
		}
	}

	Stats.GateWaitCount =
		GateWaitCount.Load();

	Stats.GateWaitMicroseconds =
		GateWaitMicroseconds.Load();

	if (bInIncludeAllocatedBytes)
	{
		Stats.AllocatedBytes = GetAllocatedBytes();
	}

	return Stats;
}

uint64 FVoxelGenerationPlanCache::GetAllocatedBytes() const
{
	uint64 Bytes = 0;
	{
		FReadScopeLock Scope(RetentionLock);
		Bytes = VoxelGenerationAllocation::AllocatedBytes(Retention.Points);
	}

	for (int32 Index = 0;
		Index < ShardCount;
		++Index)
	{
		{
			const FNaturalShard& Shard =
				*NaturalShards[Index];

			FReadScopeLock Scope(
				Shard.Lock);

			Bytes +=
				Shard.BaseColumns.GetAllocatedSize() +
				Shard.NaturalColumns.GetAllocatedSize() +
				Shard.BaseColumnKeys.GetAllocatedSize() +
				Shard.NaturalColumnKeys.GetAllocatedSize();

			for (const TPair<FIntPoint, FVoxelBaseColumnEntryPtr>& Pair :
				Shard.BaseColumns)
			{
				if (Pair.Value)
				{
					Bytes +=
						Pair.Value->
							GetAllocatedBytes();
				}
			}

			for (const TPair<FIntPoint, FVoxelNaturalColumnEntryPtr>& Pair :
				Shard.NaturalColumns)
			{
				if (Pair.Value)
				{
					Bytes +=
						Pair.Value->
							GetAllocatedBytes();
				}
			}
		}

		{
			const FPlanShard& Shard =
				*PlanShards[Index];

			FReadScopeLock Scope(
				Shard.Lock);

			Bytes +=
				Shard.Hydrology.GetAllocatedSize() +
				Shard.HydrologyTopology.GetAllocatedSize() +
				Shard.HydrologyTopologyKeys.GetAllocatedSize() +
				Shard.HydrologyGraphs.GetAllocatedSize() +
				Shard.HydrologyGraphBuilds.GetAllocatedSize() +
				Shard.HydrologyGraphKeys.GetAllocatedSize() +
				Shard.RiverComponents.Values.GetAllocatedSize() +
				Shard.RiverComponents.Builds.GetAllocatedSize() +
				Shard.RiverComponents.Keys.GetAllocatedSize() +
				Shard.Caves.GetAllocatedSize() +
				Shard.Ecology.GetAllocatedSize() +
				Shard.Features.GetAllocatedSize() +
				Shard.Structures.GetAllocatedSize() +
				Shard.HydrologyKeys.GetAllocatedSize() +
				Shard.CaveKeys.GetAllocatedSize() +
				Shard.EcologyKeys.GetAllocatedSize() +
				Shard.FeatureKeys.GetAllocatedSize() +
				Shard.StructureKeys.GetAllocatedSize();

			for (const TPair<FVoxelHydrologyRegionKey, FVoxelHydrologyPlanPtr>& Pair :
				Shard.Hydrology)
			{
				if (Pair.Value)
				{
					Bytes +=
						Pair.Value->
							GetAllocatedBytes();
				}
			}

            Bytes += Shard.HydrologyControls.Values.GetAllocatedSize() + Shard.HydrologyControls.Builds.GetAllocatedSize() + Shard.HydrologyControls.Keys.GetAllocatedSize();
            for (const auto& Pair : Shard.HydrologyControls.Values) Bytes += Pair.Value->GetAllocatedBytes();
            Bytes += Shard.HydrologyRunoff.Values.GetAllocatedSize() + Shard.HydrologyRunoff.Builds.GetAllocatedSize() + Shard.HydrologyRunoff.Keys.GetAllocatedSize();
            for (const auto& Pair : Shard.HydrologyRunoff.Values) Bytes += Pair.Value->GetAllocatedBytes();
            Bytes += Shard.HydrologySourceBucket.Values.GetAllocatedSize() + Shard.HydrologySourceBucket.Builds.GetAllocatedSize() + Shard.HydrologySourceBucket.Keys.GetAllocatedSize();
            for (const auto& Pair : Shard.HydrologySourceBucket.Values) Bytes += Pair.Value->GetAllocatedBytes();
            Bytes += Shard.HydrologySources.Values.GetAllocatedSize() + Shard.HydrologySources.Builds.GetAllocatedSize() + Shard.HydrologySources.Keys.GetAllocatedSize();
            for (const auto& Pair : Shard.HydrologySources.Values) Bytes += Pair.Value->GetAllocatedBytes();
            Bytes += Shard.HydrologyChannels.Values.GetAllocatedSize() + Shard.HydrologyChannels.Builds.GetAllocatedSize() + Shard.HydrologyChannels.Keys.GetAllocatedSize();
            for (const auto& Pair : Shard.HydrologyChannels.Values) Bytes += Pair.Value->GetAllocatedBytes();

			for (const auto& Pair : Shard.RiverComponents.Values)
			{
				if (Pair.Value) Bytes += Pair.Value->GetAllocatedBytes();
			}

			for (const auto& Pair : Shard.HydrologyTopology)
			{
				if (Pair.Value) Bytes += Pair.Value->GetAllocatedBytes();
			}
			for (const auto& Pair : Shard.HydrologyGraphs)
			{
				if (Pair.Value)
				{
					Bytes += Pair.Value->GetAllocatedBytes();
				}
			}

			for (const TPair<FVoxelGenerationTileKey, FVoxelCavePlanPtr>& Pair :
				Shard.Caves)
			{
				if (Pair.Value)
				{
					Bytes +=
						Pair.Value->
							GetAllocatedBytes();
				}
			}

			for (const TPair<FVoxelGenerationTileKey, FVoxelFeaturePlanPtr>& Pair :
				Shard.Features)
			{
				if (Pair.Value)
				{
					Bytes +=
						Pair.Value->
							GetAllocatedBytes();
				}
			}

			for (const TPair<FVoxelEcologyTileKey, FVoxelEcologyPlanPtr>& Pair :
				Shard.Ecology)
			{
				if (Pair.Value)
				{
					Bytes += Pair.Value->GetAllocatedBytes();
				}
			}

			for (const TPair<FVoxelGenerationTileKey, FVoxelStructurePlanPtr>& Pair :
				Shard.Structures)
			{
				if (Pair.Value)
				{
					Bytes +=
						Pair.Value->
							GetAllocatedBytes();
				}
			}
		}
	}

	return Bytes;
}
