#include "Voxel/Rendering/VoxelViewManager.h"

#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Hash/xxhash.h"
#include "Voxel/Geometry/VoxelCollisionBuilder.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "Voxel/Rendering/VoxelTerrainRenderer.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Network/VoxelOverlayReplica.h"
#include "Voxel/Runtime/VoxelFineOverlayRead.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/VoxelModule.h"

namespace
{
	TAutoConsoleVariable<int32> CVarVoxelFineWorkerMicrosteps(
		TEXT("voxel.Fine.WorkerMicrosteps"), 32,
		TEXT("同一次后台执行最多推进的 Fine 微步骤数量；1 保留单步执行。"), ECVF_Default);
	TAutoConsoleVariable<float> CVarVoxelFineWorkerSliceMilliseconds(
		TEXT("voxel.Fine.WorkerSliceMilliseconds"), 8.0f,
		TEXT("Fine 后台微步骤之间的让出时间；不抢占正在执行的单一步骤。"), ECVF_Default);
}

struct FVoxelViewManager::FF0FineWorker
{
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> WorkerLease;
	TSharedPtr<const FVoxelFineShardSamples, ESPMode::ThreadSafe> Samples;
	TUniquePtr<FVoxelFineShardMeshing> Mesher;
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry;
	TSharedRef<const FVoxelShapeRegistry, ESPMode::ThreadSafe> Shapes;
	FVoxelGenerationConsumerKey Consumer;
	FVoxelFineStreamingPolicy Policy;
	double BlockSizeCm = 0.0;
	FVoxelSectionStamp SectionStamp;
	uint64 Revision = 0;
	bool bSnapshotCaptured = false;
	uint8 NextHalo = 0;
	TAtomic<bool> bWaitingCapacity{false};
	TAtomic<uint64> CapacityVersion{0};
	uint64 BeforeCapacityBuild = 0;

	FF0FineWorker(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
		TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> InRegistry,
		TSharedRef<const FVoxelShapeRegistry, ESPMode::ThreadSafe> InShapes)
		: Resources(InResources), Registry(InRegistry), Shapes(InShapes)
	{
	}

	FVoxelTaskResult Advance(const TAtomic<bool>& InCancel)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_F0FineWorkerAdvance);
		const int32 MaximumSteps = FMath::Clamp(CVarVoxelFineWorkerMicrosteps.GetValueOnAnyThread(), 1, 64);
		const double RequestedSlice = CVarVoxelFineWorkerSliceMilliseconds.GetValueOnAnyThread();
		const double SliceMilliseconds = FMath::IsFinite(RequestedSlice) ? FMath::Clamp(RequestedSlice, 0.1, 8.0) : 2.0;
		const double Deadline = FPlatformTime::Seconds() + SliceMilliseconds / 1000.0;
		FVoxelTaskResult Result;
		for (int32 Step = 0; Step < MaximumSteps; ++Step)
		{
			Result = AdvanceStep(InCancel);
			if (!Result.bSuccess || !Result.bContinue || Result.bCanceled || InCancel.Load() ||
				bWaitingCapacity.Load() || FPlatformTime::Seconds() >= Deadline)
			{
				break;
			}
		}
		// 仅已有进展且无资源等待时复用调度器的后台时间片。
		Result.bContinueImmediately = Result.bSuccess && Result.bContinue && !Result.bCanceled &&
			!InCancel.Load() && Result.Error.IsEmpty() && !bWaitingCapacity.Load();
		return Result;
	}

	FVoxelTaskResult AdvanceStep(const TAtomic<bool>& InCancel)
	{
		FVoxelTaskResult Result;
		if (InCancel.Load())
		{
			Result.bCanceled = true;
			return Result;
		}
		const FVoxelGenerationRequiredSourceScope WorkerSource(&Resources.Get(), WorkerLease.Get());
		BeforeCapacityBuild = Resources->ReleaseVersionExcludingOwner(Consumer);
		if (!Mesher)
		{
			auto Candidate = MakeUnique<FVoxelFineShardMeshing>(Samples.ToSharedRef(), Registry, Shapes, Resources, Consumer, BlockSizeCm);
			if (!Candidate->Initialize(uint64(Policy.MaximumMeshPieceMegabytes) * 1024 * 1024,
				uint64(Policy.MaximumShardGeometryMegabytes) * 1024 * 1024, Result.Error))
			{
				if (Result.Error.StartsWith(TEXT("CapacityBlocked:")))
				{
					CapacityVersion.Store(BeforeCapacityBuild);
					bWaitingCapacity.Store(true);
					Result.bSuccess = Result.bContinue = true;
					Result.Error.Reset();
				}
				return Result;
			}
			Mesher = MoveTemp(Candidate);
			bWaitingCapacity.Store(false);
		}
		if (bWaitingCapacity.Load())
		{
			if (!Mesher->ResumeCapacity(BeforeCapacityBuild, Result.Error))
			{
				if (!Result.Error.StartsWith(TEXT("CapacityBlocked"))) return Result;
				CapacityVersion.Store(BeforeCapacityBuild);
				Result.bSuccess = Result.bContinue = true;
				Result.Error.Reset();
				return Result;
			}
			bWaitingCapacity.Store(false);
		}
		const auto Progress = Mesher->Advance(InCancel, Result.Error);
		if (Progress == EVoxelFineBuildProgress::CapacityBlocked && Mesher->IsCapacityResumable())
		{
			CapacityVersion.Store(BeforeCapacityBuild);
			bWaitingCapacity.Store(true);
			Result.bSuccess = Result.bContinue = true;
			Result.Error.Reset();
		}
		else if (Progress == EVoxelFineBuildProgress::Complete)
		{
			Result.CustomPayload = Mesher->TakeResult();
			Result.bSuccess = Result.CustomPayload.IsValid();
			Samples.Reset();
		}
		else if (Progress == EVoxelFineBuildProgress::Working) Result.bSuccess = Result.bContinue = true;
		else Result.bCanceled = Progress == EVoxelFineBuildProgress::Canceled;
		return Result;
	}
};

struct FVoxelViewManager::FFineShardWorker
{
	TSharedPtr<TAtomic<bool>, ESPMode::ThreadSafe> SamplesReady;
	TSharedPtr<const void, ESPMode::ThreadSafe> RegistrationLease;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CaptureLease;
	TOptional<FVoxelFineOverlayCapture> PendingCapture;
	FVoxelFineOverlayRead Reader;
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> FactResources;
	TAtomic<bool> bWaitingFacts{false};
	TAtomic<uint64> FactCapacityVersion{0};
	uint64 BeforeFactBuild = 0;
	TSharedPtr<const FVoxelFineOverlayReadResult, ESPMode::ThreadSafe> Overlay;
	TUniquePtr<FVoxelFineShardSampler> Sampler;
	TUniquePtr<FVoxelFineShardMeshing> Mesher;
	TSharedPtr<const FVoxelFineShardSamples, ESPMode::ThreadSafe> Samples;
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	TSharedRef<const FVoxelGenerationPipeline, ESPMode::ThreadSafe> Generator;
	TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry;
	TSharedRef<const FVoxelShapeRegistry, ESPMode::ThreadSafe> Shapes;
	FVoxelGenerationConsumerKey Consumer;
	FVoxelFineBuildAttempt Attempt;
	FVoxelFineStreamingPolicy Policy;
	double BlockSizeCm = 0.0;
	uint64 RecipeHash = 0;
	int32 WorldMinZ = 0;
	int32 WorldMaxZ = 0;
	FVoxelGenerationBounds ExternalOwners;
	TArray<FVoxelGenerationBounds> ExternalWindows;
	TArray<TSharedPtr<const TArray<FVoxelBlockState>, ESPMode::ThreadSafe>, TInlineAllocator<8>> CenterBases;
	TAtomic<bool> bWaitingCapacity{false};
	TAtomic<uint64> CapacityVersion{0};
	uint64 BeforeCapacityBuild = 0;

	FFineShardWorker(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
		TSharedRef<const FVoxelGenerationPipeline, ESPMode::ThreadSafe> InGenerator,
		TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> InRegistry,
		TSharedRef<const FVoxelShapeRegistry, ESPMode::ThreadSafe> InShapes)
		: Resources(InResources), Generator(InGenerator), Registry(InRegistry), Shapes(InShapes)
	{
	}

	FVoxelTaskResult WaitFacts()
	{
		FactCapacityVersion.Store(BeforeFactBuild);
		bWaitingFacts.Store(true);
		FVoxelTaskResult Result;
		Result.bSuccess = Result.bContinue = true;
		return Result;
	}

	FVoxelTaskResult WaitCapacity()
	{
		CapacityVersion.Store(BeforeCapacityBuild);
		bWaitingCapacity.Store(true);
		FVoxelTaskResult Result;
		Result.bSuccess = Result.bContinue = true;
		return Result;
	}

	FVoxelTaskResult Advance(const TAtomic<bool>& InCancel)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineShardWorkerAdvance);
		const int32 MaximumSteps = FMath::Clamp(CVarVoxelFineWorkerMicrosteps.GetValueOnAnyThread(), 1, 64);
		const double RequestedSlice = CVarVoxelFineWorkerSliceMilliseconds.GetValueOnAnyThread();
		const double SliceMilliseconds = FMath::IsFinite(RequestedSlice) ? FMath::Clamp(RequestedSlice, 0.1, 8.0) : 2.0;
		const double Deadline = FPlatformTime::Seconds() + SliceMilliseconds / 1000.0;
		FVoxelTaskResult Result;
		for (int32 Step = 0; Step < MaximumSteps; ++Step)
		{
			Result = AdvanceStep(InCancel);
			if (!Result.bSuccess || !Result.bContinue || Result.bCanceled || InCancel.Load() ||
				bWaitingFacts.Load() || bWaitingCapacity.Load() || FPlatformTime::Seconds() >= Deadline)
			{
				break;
			}
		}
		// 仅已有进展且无资源等待时复用调度器的后台时间片。
		Result.bContinueImmediately = Result.bSuccess && Result.bContinue && !Result.bCanceled &&
			!InCancel.Load() && Result.Error.IsEmpty() && !bWaitingFacts.Load() && !bWaitingCapacity.Load();
		return Result;
	}

	FVoxelTaskResult AdvanceStep(const TAtomic<bool>& InCancel)
	{
		FVoxelTaskResult Result;
		if (InCancel.Load()) { Result.bCanceled = true; return Result; }
		const FVoxelGenerationRequiredSourceScope WorkerSource(&Resources.Get(), CaptureLease.Get());
		BeforeCapacityBuild = Resources->ReleaseVersionExcludingOwner(Consumer);
		if (bWaitingFacts.Load())
		{
			if (FactResources->ReleaseVersionExcludingOwner(Consumer) <= FactCapacityVersion.Load())
			{
				Result.bSuccess = Result.bContinue = true;
				return Result;
			}
			bWaitingFacts.Store(false);
		}
		BeforeFactBuild = FactResources->ReleaseVersionExcludingOwner(Consumer);
		if (bWaitingCapacity.Load())
		{
			if (BeforeCapacityBuild <= CapacityVersion.Load())
			{
				Result.bSuccess = Result.bContinue = true;
				return Result;
			}
			if (Mesher && !Mesher->ResumeCapacity(BeforeCapacityBuild, Result.Error))
			{
				if (Result.Error.StartsWith(TEXT("CapacityBlocked"))) return WaitCapacity();
				return Result;
			}
			bWaitingCapacity.Store(false);
		}
		if (!Overlay)
		{
			bool bComplete = false;
			if (!Reader.Advance(1, InCancel, bComplete, Result.Error))
			{
				if (!InCancel.Load() && Result.Error.StartsWith(TEXT("CapacityBlocked"))) return WaitFacts();
				return Result;
			}
			if (Result.Error.StartsWith(TEXT("CapacityBlocked:"))) return WaitFacts();
			if (!bComplete) { Result.bSuccess = Result.bContinue = true; return Result; }
			auto Read = MakeShared<FVoxelFineOverlayReadResult, ESPMode::ThreadSafe>();
			if (!Reader.TakeResult(*Read)) { Result.Error = TEXT("Fine Shard无法取得完整Overlay"); return Result; }
			Overlay = MoveTemp(Read);
		}
		if (!Mesher)
		{
			if (!Samples && !Sampler)
			{
				auto Candidate = MakeUnique<FVoxelFineShardSampler>(Generator, Overlay->Snapshot.ToSharedRef(), Resources,
					Consumer, RegistrationLease, Overlay->VersionProof);
				Candidate->SetCenterBases(MakeArrayView(CenterBases));
				if (!ExternalWindows.IsEmpty())
					Candidate->SetExternalModelQuery(*Registry, BlockSizeCm, ExternalWindows, ExternalOwners);
				if (!Candidate->Initialize(Attempt, RecipeHash, WorldMinZ, WorldMaxZ, Result.Error))
				{
					if (Result.Error.StartsWith(TEXT("CapacityBlocked"))) return WaitCapacity();
					return Result;
				}
				Sampler = MoveTemp(Candidate);
			}
			if (!Samples)
			{
				const auto Progress = Sampler->Advance(1, InCancel, Result.Error);
				if (Progress == EVoxelFineBuildProgress::CapacityBlocked)
					return Result.Error.StartsWith(TEXT("CapacityBlocked: Fine external model samples")) ? WaitCapacity() : WaitFacts();
				if (Progress == EVoxelFineBuildProgress::Working) { Result.bSuccess = Result.bContinue = true; return Result; }
				if (Progress != EVoxelFineBuildProgress::Complete) return Result;
				Samples = Sampler->TakeResult();
				Sampler.Reset();
				CenterBases.Reset();
			}
			if (!Samples) { Result.Error = TEXT("Fine Shard采样结果不完整"); return Result; }
			if (SamplesReady) SamplesReady->Store(true);
			auto Candidate = MakeUnique<FVoxelFineShardMeshing>(Samples.ToSharedRef(), Registry, Shapes, Resources, Consumer, BlockSizeCm);
			if (!Candidate->Initialize(uint64(Policy.MaximumMeshPieceMegabytes) * 1024 * 1024,
				uint64(Policy.MaximumShardGeometryMegabytes) * 1024 * 1024, Result.Error))
			{
				if (Result.Error.StartsWith(TEXT("CapacityBlocked"))) return WaitCapacity();
				return Result;
			}
			Mesher = MoveTemp(Candidate);
			Samples.Reset();
		}
		const auto Progress = Mesher->Advance(InCancel, Result.Error);
		if (Progress == EVoxelFineBuildProgress::CapacityBlocked)
		{
			if (Mesher->IsCapacityResumable()) return WaitCapacity();
			return Result;
		}
		if (Progress == EVoxelFineBuildProgress::Working) { Result.bSuccess = Result.bContinue = true; return Result; }
		if (Progress != EVoxelFineBuildProgress::Complete) return Result;
		Result.CustomPayload = Mesher->TakeResult();
		Mesher.Reset();
		Result.OverlayReadResult = Overlay;
		Result.InputResourceLease = CaptureLease;
		Result.bSuccess = Result.CustomPayload.IsValid();
		return Result;
	}
};

namespace
{
	template<typename Allocator>
	bool GatherFineModelWindows(const FVoxelInterestSet& InInterest, const FVoxelGenerationBounds& InOwners,
		const int32 InReach, TArray<FVoxelGenerationBounds, Allocator>& OutWindows)
	{
		if (!InOwners.IsValid()) return false;
		const FVoxelGenerationBounds Nearby = InOwners.Expand(InReach);
		const auto Collect = [&](const FVoxelFineWindow& Window)
		{
			if (!Window.Serial || !Window.Bounds.Intersects(Nearby)) return true;
			if (Window.Bounds.Contains(InOwners.Min) && Window.Bounds.Contains(InOwners.Max - FIntVector(1)))
				return false;
			OutWindows.Add(Window.Bounds);
			return true;
		};
		for (const auto& Pair : InInterest.Sources)
		{
			const auto& Source = Pair.Value;
			if (!Collect(Source.GetCurrentWindow()) || (Source.GetPendingWindow() && !Collect(*Source.GetPendingWindow())))
			{
				OutWindows.Reset();
				return false;
			}
		}
		return !OutWindows.IsEmpty();
	}

	bool CaptureBounds(const FVoxelFineShardKey& InKey, const int32 InPadding, FVoxelGenerationBounds& OutBounds)
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const int64 Min = int64(InKey.Min[Axis]) - InPadding;
			const int64 Max = int64(InKey.Min[Axis]) + InKey.SideCells + InPadding;
			if (Min < MIN_int32 || Max > MAX_int32) return false;
			OutBounds.Min[Axis] = int32(Min);
			OutBounds.Max[Axis] = int32(Max);
		}
		return true;
	}
}

const FVoxelInterestSet& FVoxelViewManager::GetFineBuildInterest(const FVoxelFineShardKey& InKey) const
{
	const auto& Current = GetViewInterest();
	if (PendingInterestSnapshot && !Current.FineShardDemands.Contains(InKey) &&
		PendingInterestSnapshot->FineShardDemands.Contains(InKey)) return *PendingInterestSnapshot;
	return Current;
}

void FVoxelViewManager::RefreshExternalModelWindows(const FVoxelFineShardKey& InKey, FFineShardSlot& InOutSlot)
{
	const auto& Interest = GetFineBuildInterest(InKey);
	if (InOutSlot.ExternalModelInterestRevision == Interest.PublicationRevision) return;
	InOutSlot.ExternalModelInterestRevision = Interest.PublicationRevision;
	FVoxelGenerationBounds Owners;
	const auto Registry = Module.GetRegistry();
	const double Size = Module.BlockSize();
	const auto Bounds = InKey.Bounds();
	FIntVector InclusiveMax;
	FString Error;
	int32 Padding = 0;
	uint64 WindowSignature = 0;
	if (Registry && Registry->GetCustomModelPaddingCells(Module.GetManifest().BlockSizeCentimeters, Padding, Error) && Padding > 0 &&
		Registry->GetCustomModelOwnerRange(FBox(FVector(Bounds.Min) * Size, FVector(Bounds.Max) * Size),
			Size, Owners.Min, InclusiveMax))
	{
		Owners.Max = InclusiveMax + FIntVector(1);
		Owners.Min.Z = FMath::Max(Owners.Min.Z, Module.GetManifest().Settings.MinZ);
		Owners.Max.Z = FMath::Min(Owners.Max.Z, Module.GetManifest().Settings.MaxZ);
		TArray<FVoxelGenerationBounds, TInlineAllocator<8>> Windows;
		if (GatherFineModelWindows(Interest, Owners, Padding + 1, Windows))
		{
			// Interest 来源的枚举次序不参与同一个范围的网格版本。
			for (const auto& Window : Windows)
			{
				const int32 Coordinates[]{Window.Min.X, Window.Min.Y, Window.Min.Z, Window.Max.X, Window.Max.Y, Window.Max.Z};
				WindowSignature += FXxHash64::HashBuffer(Coordinates, sizeof(Coordinates)).Hash;
			}
			WindowSignature |= 1;
		}
	}
	InOutSlot.ExternalModelOwners = WindowSignature ? Owners : FVoxelGenerationBounds{};
	if (WindowSignature != InOutSlot.ExternalModelWindowSignature)
	{
		const bool bNeedsRebuild = InOutSlot.ExternalModelWindowSignature || InOutSlot.Build.GetPendingAttempt().IsSet() ||
			InOutSlot.Build.GetPreparedAttempt().IsSet() || !InOutSlot.Build.GetFailure().IsEmpty();
		InOutSlot.ExternalModelWindowSignature = WindowSignature;
		if (bNeedsRebuild)
		{
			InOutSlot.Build.InvalidateExternalModels();
			CancelFineShardAdmission(InKey);
		}
	}
}


bool FVoxelViewManager::ReserveFineShardSlots(const int32 InCount, FString& OutError, const bool bExactCapacity)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineSlotBacking);
	if (InCount < 0)
	{
		OutError = TEXT("InvalidRequest: Fine slot count");
		return false;
	}
	if (InCount <= FineShardBackingCapacity) return true;
	const auto Resources = Scheduler.GetTerrainResources();
	const auto Owner = FVoxelGenerationConsumerKey::Section(WorldEpoch, FineShardOwnerId, 1, {}, 1);
	const uint64 Before = Resources->ReleaseVersionExcludingOwner(Owner);
	if (InCount >= FineShardBackingRejectedCount &&
		(FineShardBackingAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ||
			(FineShardBackingAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked && Before <= FineShardBackingReleaseVersion)))
	{
		OutError = FineShardBackingAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked ?
			TEXT("CapacityBlocked: Fine slot backing waits for an external release") : TEXT("Oversized: Fine slot backing is unreachable");
		return false;
	}
	int32 Capacity = bExactCapacity ? InCount : int32(FMath::Max<int64>(InCount,
		FMath::Min<int64>(MAX_int32, FMath::Max<int64>(64, int64(FineShardBackingCapacity) * 2))));
	uint64 FinalBytes = 0;
	uint64 PeakBytes = 0;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Candidate;
	const auto ReserveBacking = [&](const int32 InCapacity)
	{
		FinalBytes = FineShardSlots.GetAllocatedSize() + FineShardSlotOrder.GetAllocatedSize();
		for (const auto& Queue : FinePresentationQueues) FinalBytes += Queue.GetAllocatedSize();
		PeakBytes = FinalBytes;
		const auto CountGrowth = [&FinalBytes, &PeakBytes](const uint64 OldBytes, const uint64 NewBytes)
		{
			if (NewBytes <= OldBytes) return;
			PeakBytes = FMath::Max(PeakBytes, FinalBytes + NewBytes);
			FinalBytes = FinalBytes - OldBytes + NewBytes;
		};
		CountGrowth(FineShardSlots.GetAllocatedSize(), VoxelBoundedAllocation::MapBytes<FVoxelFineShardKey, FFineShardSlot>(InCapacity));
		const uint64 SparseBytes = VoxelBoundedAllocation::SparseArrayBytes<FVoxelFineShardKey>(InCapacity);
		CountGrowth(FineShardSlotOrder.GetAllocatedSize(), SparseBytes);
		for (const auto& Queue : FinePresentationQueues) CountGrowth(Queue.GetAllocatedSize(), SparseBytes);
		FineShardBackingAdmission = FineShardBackingLease ? FineShardBackingLease->TryResize(PeakBytes) :
			Resources->TryAcquire(Owner, EVoxelTerrainResourcePool::Input, PeakBytes, Candidate);
		return FineShardBackingAdmission == EVoxelTerrainResourceAdmission::Granted;
	};
	// 增长余量不能阻塞当前真实需求；授额不足时只申请本次所需的容量。
	if (!ReserveBacking(Capacity) && Capacity > InCount)
	{
		Capacity = InCount;
		ReserveBacking(Capacity);
	}
	if (FineShardBackingAdmission != EVoxelTerrainResourceAdmission::Granted)
	{
#if !UE_BUILD_SHIPPING
		static double NextBackingFailureLog = 0.0;
		const double Now = FPlatformTime::Seconds();
		if (Now >= NextBackingFailureLog)
		{
			const auto State = Resources->Snapshot();
			UE_LOG(LogTemp, Display, TEXT("Voxel Fine backing admission: requested=%d current=%d capacity=%d attempted=%d currentBytes=%llu peakBytes=%llu used=%llu limit=%llu admission=%d releaseVersion=%llu"),
				InCount, FineShardSlots.Num(), FineShardBackingCapacity, Capacity,
				FineShardBackingLease ? FineShardBackingLease->Bytes() : 0, PeakBytes,
				State.Used[int32(EVoxelTerrainResourcePool::Input)], State.Limits.InputBytes,
				int32(FineShardBackingAdmission), Before);
			NextBackingFailureLog = Now + 5.0;
		}
#endif
		FineShardBackingRejectedCount = InCount;
		FineShardBackingReleaseVersion = Before;
		OutError = FineShardBackingAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked ?
			TEXT("CapacityBlocked: Fine slot backing") : FineShardBackingAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
			TEXT("Oversized: Fine slot backing is unreachable") : TEXT("InvalidRequest: Fine slot backing resource domain");
		return false;
	}
	FineShardSlots.Reserve(Capacity);
	FineShardSlotOrder.Reserve(Capacity);
	uint64 ActualBytes = FineShardSlots.GetAllocatedSize() + FineShardSlotOrder.GetAllocatedSize();
	for (auto& Queue : FinePresentationQueues)
	{
		Queue.Reserve(Capacity);
		ActualBytes += Queue.GetAllocatedSize();
	}
	check(ActualBytes <= FinalBytes);
	if (Candidate) FineShardBackingLease = MoveTemp(Candidate);
	verify(FineShardBackingLease->Resize(ActualBytes));
	FineShardBackingCapacity = Capacity;
	FineShardBackingRejectedCount = 0;
#if !UE_BUILD_SHIPPING
	if (bExactCapacity)
	{
		const auto State = Resources->Snapshot();
		UE_LOG(LogTemp, Display, TEXT("Voxel Fine initial backing: requested=%d current=%d capacity=%d bytes=%llu used=%llu limit=%llu"),
			InCount, FineShardSlots.Num(), Capacity, ActualBytes,
			State.Used[int32(EVoxelTerrainResourcePool::Input)], State.Limits.InputBytes);
	}
#endif
	OutError.Reset();
	return true;
}

bool FVoxelViewManager::EnsureFineShardRegistration(const FVoxelFineShardKey& InKey)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineRegistration);
	auto* Slot = FineShardSlots.Find(InKey);
	if (!Slot || !Slot->Build.GetFailure().IsEmpty() || IsFineShardAdmissionWaiting(*Slot)) return false;
	if (Slot->RegistrationLease) return true;
	const auto Resources = Scheduler.GetRuntimeResources();
	const auto Control = Module.GetRuntime()->GetChangeHierarchy().GetControlConsumer();
	const uint64 Before = Resources->ReleaseVersionExcludingOwner(Control);
	FString Error;
	if (Module.GetRuntime()->GetChangeHierarchy().PinFineShard(InKey, Slot->RegistrationLease, Error)) return true;
	const auto Attempt = Slot->Build.BeginAttempt();
	Slot->Consumer = {EVoxelGenerationConsumerKind::FineShard, WorldEpoch, FineShardOwnerId, Attempt.Input.Incarnation,
		EVoxelGenerationSpatialKind::Bounds, InKey.Min, InKey.Bounds().Max, Attempt.Serial};
	Slot->SubmittedStamp.WorldEpoch = WorldEpoch;
	Slot->SubmittedStamp.OwnerId = FineShardOwnerId;
	Slot->SubmittedStamp.OwnerIncarnation = Attempt.Input.Incarnation;
	Slot->SubmittedStamp.Token = Attempt.Serial;
	Slot->SubmittedStamp.Revision = Attempt.Input.MeshRevision;
	if (Error.StartsWith(TEXT("CapacityBlocked")))
	{
		Scheduler.ObserveDemand(EVoxelTaskKind::BuildFineShard, Slot->SubmittedStamp, EVoxelTaskBlockReason::InputMemory);
		WaitFineShardAdmission(*Slot, Resources, Before, &Control);
		return false;
	}
	return RejectFineShardAdmission(InKey, Attempt, Error, Before);
}

void FVoxelViewManager::ClearFineShardAdmission(FFineShardSlot& InSlot)
{
	InSlot.PendingRequest.Reset();
	InSlot.PendingWorker.Reset();
	InSlot.PendingF0Worker.Reset();
	InSlot.PendingCapture.Reset();
	InSlot.SamplesReady.Reset();
	InSlot.SamplesReadyLease.Reset();
	InSlot.AdmissionResources.Reset();
	InSlot.AdmissionConsumer = {};
	InSlot.bWaitingAdmissionCapacity = false;
	InSlot.AdmissionCapacityVersion = 0;
}

bool FVoxelViewManager::IsFineShardAdmissionWaiting(FFineShardSlot& InSlot)
{
	if (!InSlot.bWaitingAdmissionCapacity) return false;
	uint64 Version = 0;
	if (!InSlot.AdmissionResources ||
		!InSlot.AdmissionResources->TryGetReleaseVersionExcludingOwner(InSlot.AdmissionConsumer, Version) ||
		Version <= InSlot.AdmissionCapacityVersion) return true;
	InSlot.bWaitingAdmissionCapacity = false;
	InSlot.AdmissionResources.Reset();
	return false;
}

void FVoxelViewManager::WaitFineShardAdmission(FFineShardSlot& InSlot,
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources, const uint64 InVersion,
	const FVoxelGenerationConsumerKey* InCapacityOwner)
{
	InSlot.AdmissionResources = InResources;
	InSlot.AdmissionConsumer = InCapacityOwner ? *InCapacityOwner : InSlot.Consumer;
	InSlot.AdmissionCapacityVersion = InVersion;
	InSlot.bWaitingAdmissionCapacity = true;
}

bool FVoxelViewManager::RejectFineShardAdmission(const FVoxelFineShardKey& InKey,
	const FVoxelFineBuildAttempt& InAttempt, const FString& InError, const uint64 InCapacityVersion)
{
	auto* Slot = FineShardSlots.Find(InKey);
	if (!Slot || !Slot->Build.IsCurrent(InAttempt)) return false;
	const FVoxelTaskStamp Stamp = Slot->PendingRequest.IsSet() ? Slot->PendingRequest->Stamp : Slot->SubmittedStamp;
	const bool bTemporary = InError.StartsWith(TEXT("CapacityBlocked"));
	const bool bOversized = InError.StartsWith(TEXT("Oversized")) || InError.StartsWith(TEXT("CapacityUnachievable"));
	Scheduler.ObserveDemand(EVoxelTaskKind::BuildFineShard, Stamp,
		bTemporary ? EVoxelTaskBlockReason::InputMemory : bOversized ? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::TerminalFailure);
	if (bTemporary)
	{
		WaitFineShardAdmission(*Slot, Scheduler.GetTerrainResources(), InCapacityVersion);
		return false;
	}
	const auto Consumer = Slot->Consumer;
	ClearFineShardAdmission(*Slot);
	Slot->bSubmitted = false;
	Slot->Build.Complete(InAttempt, false, nullptr, InError);
	UE_LOG(LogTemp, Error, TEXT("Fine shard admission failed: min=%s side=%d attempt=%llu error=%s"),
		*InKey.Min.ToString(), InKey.SideCells, InAttempt.Serial, *InError);
	Module.ReleaseGenerationFacts(Consumer);
	return false;
}

void FVoxelViewManager::CancelFineShardAdmission(const FVoxelFineShardKey& InKey)
{
	auto* Slot = FineShardSlots.Find(InKey);
	if (!Slot) return;
	const auto Stamp = Slot->SubmittedStamp;
	const auto Consumer = Slot->Consumer;
	ClearFineShardAdmission(*Slot);
	Slot->Consumer = {};
	Slot->bSubmitted = false;
	Slot->bDependencyWake = true;
	Scheduler.CancelMatching([Stamp](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Candidate)
	{
		return Kind == EVoxelTaskKind::BuildFineShard && Candidate == Stamp;
	});
	Module.ReleaseGenerationFacts(Consumer);
}

bool FVoxelViewManager::SubmitFineShardAdmission(const FVoxelFineShardKey& InKey,
	const FVoxelFineBuildAttempt& InAttempt)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineSubmit);
	auto* Slot = FineShardSlots.Find(InKey);
	if (!Slot || !Slot->PendingRequest.IsSet() || !Slot->Build.IsCurrent(InAttempt) ||
		IsFineShardAdmissionWaiting(*Slot)) return false;
	const auto Worker = Slot->PendingWorker;
	const auto F0Worker = Slot->PendingF0Worker;
	check(bool(Worker) != bool(F0Worker));
	auto& Request = Slot->PendingRequest.GetValue();
	const auto Consumer = Slot->Consumer;
	const auto Resources = Scheduler.GetTerrainResources();
	const uint64 BeforeBinding = Resources->ReleaseVersionExcludingOwner(Consumer);
	FString Error;
	if (Worker && Worker->PendingCapture.IsSet())
	{
		const auto FactResources = Worker->FactResources.ToSharedRef();
		const uint64 BeforeRead = FactResources->ReleaseVersionExcludingOwner(Consumer);
		if (!Worker->Reader.Initialize(MoveTemp(Worker->PendingCapture.GetValue()), Error))
		{
			if (!Error.StartsWith(TEXT("CapacityBlocked"))) return RejectFineShardAdmission(InKey, InAttempt, Error, BeforeRead);
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::Memory);
			WaitFineShardAdmission(*Slot, FactResources, BeforeRead);
			return false;
		}
		Worker->PendingCapture.Reset();
	}
	const auto* Demand = GetFineBuildInterest(InKey).FineShardDemands.Find(InKey);
	// 窗口外仅供碰撞的网格没有渲染发布优先级，但仍按自身需求提交构建。
	const auto* Priority = Worker && Demand ? &Demand->ServicePriority : FindFineShardServicePriority(InKey);
	if (!Priority) return false;
	Request.ServiceBand = Priority->Band;
	Request.SourcePriority = Priority->SourcePriority;
	Request.SourceStableKey = Priority->SourceStableKey;
	Request.DistanceScore = Priority->DistanceCells;
	Request.ForwardScore = Priority->ForwardScore;
	Request.WorkClass = Request.ServiceBand <= EVoxelTerrainServiceBand::P1 ? EVoxelWorkClass::Critical :
		F0Worker ? EVoxelWorkClass::Interactive : EVoxelWorkClass::Visible;
	if (!Request.bBlockBound && !Request.BindGetBlockReason(Resources, Consumer, [Worker, F0Worker]
		{
			uint64 GeometryVersion = 0;
			if (F0Worker)
			{
				return F0Worker->bWaitingCapacity.Load() &&
					(!F0Worker->Resources->TryGetReleaseVersionExcludingOwner(F0Worker->Consumer, GeometryVersion) ||
					GeometryVersion <= F0Worker->CapacityVersion.Load()) ? EVoxelTaskBlockReason::Memory : EVoxelTaskBlockReason::None;
			}
			uint64 FactVersion = 0;
			const bool bFactsBlocked = Worker->bWaitingFacts.Load() &&
				(!Worker->FactResources->TryGetReleaseVersionExcludingOwner(Worker->Consumer, FactVersion) ||
				FactVersion <= Worker->FactCapacityVersion.Load());
			const bool bGeometryBlocked = Worker->bWaitingCapacity.Load() &&
				(!Worker->Resources->TryGetReleaseVersionExcludingOwner(Worker->Consumer, GeometryVersion) ||
				GeometryVersion <= Worker->CapacityVersion.Load());
			return bGeometryBlocked || bFactsBlocked ? EVoxelTaskBlockReason::Memory : EVoxelTaskBlockReason::None;
		}, Error)) return RejectFineShardAdmission(InKey, InAttempt, Error, BeforeBinding);
	if (!Request.bExecuteBound && !Request.BindExecute(Resources, Consumer,
		[Worker, F0Worker](const TAtomic<bool>& Cancel)
		{
			return F0Worker ? F0Worker->Advance(Cancel) : Worker->Advance(Cancel);
		}, Error)) return RejectFineShardAdmission(InKey, InAttempt, Error, BeforeBinding);
	const auto SectionStamp = F0Worker ? F0Worker->SectionStamp : FVoxelSectionStamp{};
	const uint64 Revision = F0Worker ? F0Worker->Revision : 0;
	if (!Request.bApplyBound && !Request.BindApply(Resources, Consumer,
		[this, InKey, InAttempt, Consumer, SectionStamp, Revision, bFromSection = bool(F0Worker)](FVoxelTaskResult&& Result)
		{
			if (bFromSection)
				ApplyF0FineShardResult(InKey, Revision, SectionStamp, InAttempt, Consumer, MoveTemp(Result));
			else ApplyFineShardResult(InKey, InAttempt, Consumer, MoveTemp(Result));
		}, Error)) return RejectFineShardAdmission(InKey, InAttempt, Error, BeforeBinding);
	FVoxelTaskRequest Submission = MoveTemp(Request);
	Slot->PendingRequest.Reset();
	Slot->PendingWorker.Reset();
	Slot->PendingF0Worker.Reset();
	Slot->SubmittedStamp = Submission.Stamp;
	Slot->bSubmitted = true;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineSchedulerEnqueue);
		if (Scheduler.Enqueue(MoveTemp(Submission))) return true;
	}
	Slot = FineShardSlots.Find(InKey);
	if (!Slot || Slot->Consumer != Consumer || !Slot->Build.IsCurrent(InAttempt) || !Slot->bSubmitted) return false;
	Slot->bSubmitted = false;
	Slot->PendingWorker = Worker;
	Slot->PendingF0Worker = F0Worker;
	Slot->PendingRequest.Emplace(MoveTemp(Submission));
	const auto Reason = Slot->PendingRequest->Blocked;
	if (Reason == EVoxelTaskBlockReason::Oversized || Reason == EVoxelTaskBlockReason::TerminalFailure)
		return RejectFineShardAdmission(InKey, InAttempt, Reason == EVoxelTaskBlockReason::Oversized ?
			TEXT("Oversized: Fine native task admission is unreachable") : TEXT("InvalidRequest: Fine native task admission rejected"), BeforeBinding);
	if (Reason == EVoxelTaskBlockReason::Dependency && Scheduler.Has(Slot->SubmittedStamp, EVoxelTaskKind::BuildFineShard))
	{
		Slot->PendingRequest.Reset();
		Slot->PendingWorker.Reset();
		Slot->PendingF0Worker.Reset();
		Slot->bSubmitted = true;
		return true;
	}
	WaitFineShardAdmission(*Slot, Resources, BeforeBinding);
	return false;
}

void FVoxelViewManager::ApplyF0FineShardResult(const FVoxelFineShardKey& InKey, const uint64 InRevision,
	const FVoxelSectionStamp& InSectionStamp, const FVoxelFineBuildAttempt& InAttempt,
	const FVoxelGenerationConsumerKey& InConsumer, FVoxelTaskResult&& InResult)
{
	const FIntVector Section = InKey.Min / VoxelBlock::Size;
	auto* Current = FineShardSlots.Find(InKey);
	const auto* Runtime = Module.GetRuntime();
	const FVoxelSection* Data = Runtime ? Runtime->FindSection(Section) : nullptr;
	if (!Current || Current->Consumer != InConsumer || !Current->Build.IsCurrent(InAttempt) ||
		!Current->Build.GetPendingAttempt().IsSet() || Current->Build.GetPendingAttempt().GetValue() != InAttempt) return;
	ClearFineShardAdmission(*Current);
	Current->bSubmitted = false;
	const bool bCurrent = InResult.Stamp == Current->SubmittedStamp && Data && Data->Stamp == InSectionStamp &&
		Data->CommittedRevision == InRevision && Runtime->GetChangeHierarchy().GetFineShardRevision(InKey) == InAttempt.Input.DataRevision &&
		(!InResult.bSuccess || (InResult.CustomPayload && Module.IsOverlayVersionCurrent(
			StaticCastSharedPtr<const FVoxelFineShardGeometry>(InResult.CustomPayload)->OverlayVersion)));
	const auto Geometry = InResult.bSuccess && bCurrent ? StaticCastSharedPtr<const FVoxelFineShardGeometry>(InResult.CustomPayload) : nullptr;
	if (Current->Build.Complete(InAttempt, InResult.bCanceled || !bCurrent, Geometry, MoveTemp(InResult.Error)) !=
		EVoxelFineAttemptDisposition::Accepted) return;
	Module.NotifyFineCollisionGeometryReady(InKey);
	OnPresentationReady(InKey);
	const auto UpdateDerivedCoverage = [this, InKey, Section, InRevision, Input = InAttempt.Input]
	{
		const auto* Slot = FineShardSlots.Find(InKey);
		if (!Slot || Slot->Build.GetInput() != Input || !Slot->Build.IsMeshReady()) return;
		FineReady.Add(Section);
		FineRevisions.Add(Section, InRevision);
		FineLastWanted.Add(Section, FPlatformTime::Seconds());
		IndexCoverage(FVoxelViewKey{Section, 0});
		bFinePresentationDirty = bTerrainBuildStageDirty = true;
		MarkCoverageDirty(FineCoverageRect(Section));
	};
	if (ShouldDeferCoverage(FineCoverageRect(Section)))
		DeferredCoverageCallbacks.Enqueue({FineCoverageRect(Section), UpdateDerivedCoverage});
	else UpdateDerivedCoverage();
}

void FVoxelViewManager::ProcessFineShardAdmissions(const double InDeadline)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewFineShardAdmissions);
	const auto& Interest = PendingInterestSnapshot ? *PendingInterestSnapshot : GetViewInterest();
	if (!Interest.PublicationInputs || Interest.PublicationInputs->FineShards.IsEmpty()) return;
	const double Deadline = FMath::Min(InDeadline, TerrainDeadline(Module.GetViewSettings().Budget.AdmissionMilliseconds));
	double StartedScanning = FPlatformTime::Seconds();
	if (StartedScanning >= Deadline) return;
	const auto& Keys = Interest.PublicationInputs->FineShards;
	const auto& Root = GetInputRoot();
	const int64 InitialCount = int64(Keys.Num()) + Root.FineWanted.Num();
	if (Root.bInitialLayout && InitialCount <= MAX_int32 && InitialCount > FineShardBackingCapacity)
	{
		FString Error;
		ReserveFineShardSlots(int32(InitialCount), Error, true);
		StartedScanning = FPlatformTime::Seconds();
		if (StartedScanning >= Deadline) return;
	}
	const double ScanDeadline = StartedScanning + (Deadline - StartedScanning) * 0.5;
	TArray<FVoxelTerrainServiceCandidate, TInlineAllocator<64>> Candidates;
	TArray<FVoxelFineShardKey, TInlineAllocator<64>> Captured;
	int32 Submitted = 0;
	int32 MeshReady = 0;
	int32 Failed = 0;
	int32 CapacityWaiting = 0;
	int32 DependencyWaiting = 0;
	int32 NewSlots = 0;
	const bool bReportProgress = FPlatformTime::Seconds() >= NextInterestProgressLog;
	ON_SCOPE_EXIT
	{
		if (bReportProgress)
		{
			UE_LOG(LogTemp, Display, TEXT("Voxel Fine admission sample: slots=%d sampledNew=%d submitted=%d meshReady=%d failed=%d capacityWaiting=%d dependencyWaiting=%d candidates=%d workerMicrosteps=%d workerSliceMilliseconds=%.3f"),
				FineShardSlots.Num(), NewSlots, Submitted, MeshReady, Failed, CapacityWaiting, DependencyWaiting, Candidates.Num(),
				CVarVoxelFineWorkerMicrosteps.GetValueOnGameThread(), CVarVoxelFineWorkerSliceMilliseconds.GetValueOnGameThread());
			const auto CurrentInputs = GetViewInterest().PublicationInputs;
			if (CurrentInputs)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineAdmissionCensus);
				int32 MissingSlots = 0;
				int32 SubmittedSlots = 0;
				int32 ReadySlots = 0;
				int32 FailedSlots = 0;
				int32 CapacitySlots = 0;
				int32 RequestSlots = 0;
				int32 RunnableSlots = 0;
				int32 DependencySlots = 0;
				int32 InflightSamplesReady = 0;
				int32 PresentationComplete = 0;
				int32 CollisionWaitSlots = 0;
				for (const auto& Key : CurrentInputs->FineShards)
				{
					const auto* Slot = FineShardSlots.Find(Key);
					if (!Slot) { ++MissingSlots; continue; }
					if (Slot->bSubmitted)
					{
						++SubmittedSlots;
						if (Slot->SamplesReady && Slot->SamplesReady->Load()) ++InflightSamplesReady;
					}
					else if (Slot->Build.IsMeshReady())
					{
						++ReadySlots;
						if (Slot->bPresentationComplete) ++PresentationComplete;
						if (Slot->CollisionWaitMask != 0) ++CollisionWaitSlots;
					}
					else if (!Slot->Build.GetFailure().IsEmpty()) ++FailedSlots;
					else if (Slot->bWaitingAdmissionCapacity) ++CapacitySlots;
					else if (Slot->PendingRequest.IsSet()) ++RequestSlots;
					else if (Slot->bDependencyWake) ++RunnableSlots;
					else ++DependencySlots;
				}
				UE_LOG(LogTemp, Display, TEXT("Voxel Fine admission census: wanted=%d missingSlots=%d submitted=%d meshReady=%d failed=%d capacityFlag=%d pendingRequest=%d runnableFlag=%d dependencyWaiting=%d inflightSamplesReady=%d slotPresentationComplete=%d collisionWaitSlots=%d"),
					CurrentInputs->FineShards.Num(), MissingSlots, SubmittedSlots, ReadySlots, FailedSlots, CapacitySlots,
					RequestSlots, RunnableSlots, DependencySlots, InflightSamplesReady, PresentationComplete, CollisionWaitSlots);
			}
		}
	};
	const TOptional<FVoxelFineShardKey> Continuation = FineShardAdmissionContinuation;
	FineShardAdmissionContinuation.Reset();
	const auto CaptureCandidate = [&](const FVoxelFineShardKey& Key)
	{
		const auto* Demand = Interest.FineShardDemands.Find(Key);
		if (!Demand) return;
		if (Demand->bCollisionOnly && Module.IsCollisionReady(Key.Min / VoxelBlock::Size))
		{
			if (&Interest == &GetViewInterest()) RetireFineShard(Key);
			return;
		}
		FFineShardSlot* Slot = FineShardSlots.Find(Key);
		if (Slot)
		{
			RefreshExternalModelWindows(Key, *Slot);
			if (Slot->bSubmitted) { ++Submitted; return; }
			if (Slot->Build.IsMeshReady() && !Slot->Build.GetPreparedGeometry())
			{
				const int32 Side = Key.SideCells / VoxelBlock::Size;
				const FIntVector Base = Key.Min / VoxelBlock::Size;
				for (int32 Index = 0; Index < Side * Side * Side; ++Index)
				{
					const FIntVector Section = Base + FIntVector(Index % Side, (Index / Side) % Side, Index / (Side * Side));
					const auto* Exact = Interest.Exact.Find(Section);
					if (Exact && (Exact->bCollision || Exact->bWarmupCollision) && !Module.IsCollisionReady(Section))
					{
						Slot->Build.RequestPreparedGeometry();
						Slot->bDependencyWake = true;
						break;
					}
				}
			}
			if (Slot->Build.IsMeshReady())
			{
				if (!Demand->bCollisionOnly && !Slot->bPresentationComplete && Slot->PresentationQueueIndex == INDEX_NONE)
					OnPresentationReady(Key);
				++MeshReady;
				return;
			}
			if (!Slot->Build.GetFailure().IsEmpty()) { ++Failed; return; }
			if (IsFineShardAdmissionWaiting(*Slot)) { ++CapacityWaiting; return; }
			if (!Slot->PendingRequest.IsSet() && !Slot->bDependencyWake) { ++DependencyWaiting; return; }
		}
		else ++NewSlots;
		FVoxelTerrainServiceCandidate& Candidate = Candidates.AddDefaulted_GetRef();
		Candidate.Index = Captured.Add(Key);
		Candidate.Priority = Demand->ServicePriority;
		Candidate.FirstQueuedSeconds = Slot ? Slot->FirstQueuedSeconds : Demand->FirstQueuedSeconds;
		Candidate.Sequence = Slot ? Slot->QueueSequence : Demand->QueueSequence;
		Candidate.EstimatedMicroseconds = FineShardAdmissionCostMicroseconds;
		Candidate.bRunnable = true;
		Candidate.bPublicationContinuation = Slot && Module.HasGenerationFactConsumer(Slot->Consumer);
	};
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineAdmissionScan);
		if (Continuation.IsSet())
		{
			CaptureCandidate(Continuation.GetValue());
			if (!Candidates.IsEmpty()) FineShardAdmissionContinuation = Continuation;
		}
		int32 RemainingScans = 64 - Candidates.Num();
		const auto ScanLane = [&](const int32 Start, const int32 Count, const int32 Limit, int32& Cursor, const double LaneDeadline)
		{
			const int32 ScanLimit = FMath::Min3(Limit, Count, RemainingScans);
			for (int32 Scans = 0; Scans < ScanLimit &&
				FPlatformTime::Seconds() < LaneDeadline; ++Scans)
			{
				if (Cursor >= Count) Cursor = 0;
				const FVoxelFineShardKey Key = Keys[Start + Cursor++];
				--RemainingScans;
				++FineShardAdmissionScans;
				if (!Continuation.IsSet() || Key != Continuation.GetValue()) CaptureCandidate(Key);
			}
		};
		const int32 CriticalCount = Interest.PublicationInputs->CriticalFineShardCount;
		const int32 BackgroundCount = Keys.Num() - CriticalCount;
		const double CriticalDeadline = BackgroundCount > 0 ? FMath::Lerp(StartedScanning, ScanDeadline, 0.5) : ScanDeadline;
		ScanLane(0, CriticalCount, BackgroundCount > 0 ? 32 : 64, CriticalFineShardAdmissionCursor, CriticalDeadline);
		ScanLane(CriticalCount, BackgroundCount, 64, FineShardAdmissionCursor, ScanDeadline);
	}
	FVoxelTerrainServiceCapacity Capacity;
	Capacity.MaximumWaitSeconds = Module.GetViewSettings().Fine.MaximumBackgroundWaitSeconds;
	const int32 MaximumAdmissions = FMath::Min(FMath::Max(1, Module.GetViewSettings().Budget.FineAdmissionPerFrame), Candidates.Num());
	const uint64 CapturedOwnerIncarnation = TaskOwnerIncarnation;
	for (int32 Attempt = 0; Attempt < MaximumAdmissions && FPlatformTime::Seconds() < Deadline; ++Attempt)
	{
		if (Attempt > 0 && FPlatformTime::Seconds() + FineShardAdmissionCostMicroseconds * 0.000001 >= Deadline)
		{
			break;
		}
		Capacity.bAllowOverdueOpportunity = Module.GetTerrainFrameContext().IsOverdueOpportunityAvailable();
		FVoxelTerrainServiceCharge Charge;
		int32 Chosen;
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineAdmissionSelect);
			Chosen = FineShardAdmissionSelection.Select(Candidates, Capacity, FPlatformTime::Seconds(), Charge);
		}
		if (Chosen == INDEX_NONE) break;
		if (FPlatformTime::Seconds() >= Deadline)
		{
			verify(FineShardAdmissionSelection.RefundBeforeStart(Charge.Serial));
			break;
		}
		if (Charge.bOverdueOpportunity) Module.GetTerrainFrameContext().ConsumeOverdueOpportunity();
		const double Started = FPlatformTime::Seconds();
		++FineShardAdmissionAttempts;
		if (Continuation.IsSet() && Captured[Chosen] == Continuation.GetValue()) ++FineShardAdmissionContinuationAttempts;
		if (FineShardAdmissionContinuation.IsSet() && Captured[Chosen] == FineShardAdmissionContinuation.GetValue())
			FineShardAdmissionContinuation.Reset();
		RequestFineShard(Captured[Chosen], Deadline);
		const double Actual = FMath::Max(1.0, (FPlatformTime::Seconds() - Started) * 1000000.0);
		verify(FineShardAdmissionSelection.Settle(Charge.Serial, Actual));
		if (CapturedOwnerIncarnation != TaskOwnerIncarnation)
		{
			// 重置发生在原调用的结算之前；结束旧代批次后完成选择器清理。
			verify(FineShardAdmissionSelection.Reset());
			return;
		}
		FineShardAdmissionCostMicroseconds = FMath::Lerp(FineShardAdmissionCostMicroseconds, Actual, 0.15);
		if (const auto* Slot = FineShardSlots.Find(Captured[Chosen]); Slot && !Slot->bSubmitted &&
			!Slot->bWaitingAdmissionCapacity && (Slot->PendingRequest.IsSet() || Slot->bDependencyWake) &&
			Module.HasGenerationFactConsumer(Slot->Consumer))
		{
			// 消费者续跑保留独立候选，不回退新需求的轮转扫描。
			FineShardAdmissionContinuation = Captured[Chosen];
		}
		Candidates[Chosen].bRunnable = false;
	}
}

bool FVoxelViewManager::RequestFineShard(const FVoxelFineShardKey& InKey, const double InDeadlineSeconds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineRequest);
	const auto& Interest = GetFineBuildInterest(InKey);
	const auto* Demand = Interest.FineShardDemands.Find(InKey);
	const auto Generator = Module.GetGenerator();
	const auto Registry = Module.GetRegistry();
	const auto Shapes = Module.GetShapes();
	if (!Demand || !Generator || !Registry || !Shapes) return false;
	const auto Priority = Demand->ServicePriority;
	FFineShardSlot* Slot = FineShardSlots.Find(InKey);
	if (!Slot)
	{
		FString Error;
		if (FineShardSlots.Num() == MAX_int32 || !ReserveFineShardSlots(FineShardSlots.Num() + 1, Error))
		{
#if !UE_BUILD_SHIPPING
			static double NextFineSlotFailureLog = 0.0;
			const double Now = FPlatformTime::Seconds();
			if (Now >= NextFineSlotFailureLog)
			{
				UE_LOG(LogTemp, Display, TEXT("Voxel Fine slot admission: min=%s side=%d slots=%d capacity=%d rejected=%d admission=%d error=%s"),
					*InKey.Min.ToString(), InKey.SideCells, FineShardSlots.Num(), FineShardBackingCapacity,
					FineShardBackingRejectedCount, int32(FineShardBackingAdmission), *Error);
				NextFineSlotFailureLog = Now + 5.0;
			}
#endif
			return false;
		}
		FVoxelFineMeshInput Input;
		Input.WorldEpoch = WorldEpoch;
		check(NextFineShardIncarnation < MAX_uint64);
		Input.Incarnation = ++NextFineShardIncarnation;
		Input.GeneratorIdentity = Module.GetManifest().BaseSampleHash;
		Input.RegistryRevision = Registry->Hash;
		Input.ShapeRevision = Shapes->GetContentHash();
		Input.Shard = InKey;
		Input.MeshRevision = 1;
		Input.DataRevision = Input.OverlayRevision = Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(InKey);
		FFineShardSlot Created;
		if (!Created.Build.Initialize(Input, Error)) return false;
		Created.FirstQueuedSeconds = Demand->FirstQueuedSeconds;
		Created.QueueSequence = Demand->QueueSequence;
		Created.OrderIndex = FineShardSlotOrder.Add(InKey);
		Slot = &FineShardSlots.Add(InKey, MoveTemp(Created));
		const int64 Axis = InKey.SideCells / VoxelBlock::Size;
		FineShardOwnershipAtomCapacity += Axis * Axis * Axis;
	}
	RefreshExternalModelWindows(InKey, *Slot);
	const uint64 ContentRevision = Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(InKey);
	if (Slot->Build.NotifyContentChanged(Module.GetManifest().BaseSampleHash, Registry->Hash, Shapes->GetContentHash(),
		ContentRevision, ContentRevision))
	{
		const auto Input = Slot->Build.GetInput();
		CancelFineShardAdmission(InKey);
		Slot = FineShardSlots.Find(InKey);
		if (!Slot || Slot->Build.GetInput() != Input) return false;
	}
	if (!EnsureFineShardRegistration(InKey)) return false;
	if (Slot->bSubmitted || Slot->Build.IsMeshReady() || !Slot->Build.GetFailure().IsEmpty() ||
		IsFineShardAdmissionWaiting(*Slot)) return false;
	const auto Attempt = Slot->Build.BeginAttempt();
	Slot->Consumer = {EVoxelGenerationConsumerKind::FineShard, WorldEpoch, FineShardOwnerId, Attempt.Input.Incarnation,
		EVoxelGenerationSpatialKind::Bounds, InKey.Min, InKey.Bounds().Max, Attempt.Serial};
	Slot->SubmittedStamp.WorldEpoch = WorldEpoch;
	Slot->SubmittedStamp.OwnerId = FineShardOwnerId;
	Slot->SubmittedStamp.OwnerIncarnation = Attempt.Input.Incarnation;
	Slot->SubmittedStamp.Token = Attempt.Serial;
	Slot->SubmittedStamp.Revision = Attempt.Input.MeshRevision;
	if (Slot->PendingRequest.IsSet()) return SubmitFineShardAdmission(InKey, Attempt);
	if (!Slot->bDependencyWake) return false;
	FVoxelGenerationBounds FactBounds;
	FVoxelGenerationBounds OverlayBounds;
	// 独立采样器只生成主体和一格邻面。存档覆盖读回仍按完整的相邻 Section 捕获。
	if (!CaptureBounds(InKey, 1, FactBounds) || !CaptureBounds(InKey, VoxelBlock::Size, OverlayBounds))
		return RejectFineShardAdmission(InKey, Attempt, TEXT("InvalidRequest: Fine capture bounds overflow"), 0);
	TArray<FVoxelGenerationBounds, TInlineAllocator<8>> ExternalWindows;
	const auto ExternalOwners = Slot->ExternalModelOwners;
	if (ExternalOwners.IsValid())
	{
		int32 Padding = 0;
		FString BoundsError;
		if (!Registry->GetCustomModelPaddingCells(Module.GetManifest().BlockSizeCentimeters, Padding, BoundsError) ||
			!GatherFineModelWindows(Interest, ExternalOwners, Padding + 1, ExternalWindows))
			return RejectFineShardAdmission(InKey, Attempt, TEXT("InvalidRequest: Fine external model window changed"), 0);
		FactBounds.Min = FactBounds.Min.ComponentMin(ExternalOwners.Min);
		FactBounds.Max = FactBounds.Max.ComponentMax(ExternalOwners.Max);
		OverlayBounds.Min = OverlayBounds.Min.ComponentMin(ExternalOwners.Min);
		OverlayBounds.Max = OverlayBounds.Max.ComponentMax(ExternalOwners.Max);
	}
	const auto Consumer = Slot->Consumer;
	const auto FactResources = Scheduler.GetRuntimeResources();
	const uint64 BeforeFacts = FactResources->ReleaseVersionExcludingOwner(Consumer);
	FVoxelGenerationDependencyStatus Facts;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineFacts);
		Facts = Module.EnsureGenerationFacts(Consumer, FactBounds, Priority, true, InDeadlineSeconds);
	}
	Slot = FineShardSlots.Find(InKey);
	if (!Slot || Slot->Consumer != Consumer || !Slot->Build.IsCurrent(Attempt)) return false;
	if (Facts.bFailed) return RejectFineShardAdmission(InKey, Attempt, Facts.Error, 0);
	if (!Facts.bReady)
	{
		if (Facts.Error.StartsWith(TEXT("CapacityBlocked"))) WaitFineShardAdmission(*Slot, FactResources, BeforeFacts);
		else Slot->bDependencyWake = Facts.bNeedsAdvance;
		return false;
	}
	FString Error;
	if (!Slot->PendingCapture.IsSet())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineOverlayCapture);
		FVoxelFineOverlayCapture Capture;
		if (!Module.CaptureFineOverlays(OverlayBounds, Capture, Error, &Consumer))
		{
			if (Error.StartsWith(TEXT("CapacityBlocked"))) WaitFineShardAdmission(*Slot, FactResources, BeforeFacts);
			else if (!Error.StartsWith(TEXT("WaitingOverlay"))) return RejectFineShardAdmission(InKey, Attempt, Error, 0);
			return false;
		}
		Slot->PendingCapture.Emplace(MoveTemp(Capture));
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineRequestAssembly);
	const uint64 CaptureBytes = VoxelBoundedAllocation::WorkerSharedBytes<FFineShardWorker>() +
		VoxelBoundedAllocation::ArrayBytes<FVoxelGenerationBounds>(ExternalWindows.Num()) +
		VoxelBoundedAllocation::SharedBytes<TAtomic<bool>>() +
		VoxelBoundedAllocation::SharedBytes<FVoxelFineOverlayReadResult>() +
		FMemory::QuantizeSize(sizeof(FVoxelFineShardSampler), alignof(FVoxelFineShardSampler)) +
		FMemory::QuantizeSize(sizeof(FVoxelFineShardMeshing), alignof(FVoxelFineShardMeshing));
	const auto Resources = Scheduler.GetTerrainResources();
	const uint64 BeforeCapture = Resources->ReleaseVersionExcludingOwner(Consumer);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CaptureLease;
	const auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input, CaptureBytes, CaptureLease, 0, 0, 1);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		if (Admission == EVoxelTerrainResourceAdmission::CapacityBlocked) WaitFineShardAdmission(*Slot, Resources, BeforeCapture);
		else return RejectFineShardAdmission(InKey, Attempt, Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
			TEXT("Oversized: Fine worker input is unreachable") : TEXT("InvalidRequest: Fine worker input domain"), BeforeCapture);
		return false;
	}
	const auto Worker = VoxelBoundedAllocation::MakeWorkerShared<FFineShardWorker>(CaptureLease, Resources,
		Generator.ToSharedRef(), Registry.ToSharedRef(), Shapes.ToSharedRef());
	Worker->CaptureLease = MoveTemp(CaptureLease);
	Worker->SamplesReady = MakeShared<TAtomic<bool>, ESPMode::ThreadSafe>(false);
	Slot->SamplesReadyLease = Worker->CaptureLease;
	Slot->SamplesReady = Worker->SamplesReady;
	Worker->Attempt = Attempt;
	if (Module.IsAuthority())
	{
		const int32 Span = InKey.SideCells / VoxelBlock::Size;
		const FIntVector Base = InKey.Min / VoxelBlock::Size;
		const auto& Runtime = *Module.GetRuntime();
		check(Span <= 2);
		for (int32 Z = 0; Z < Span; ++Z)
			for (int32 Y = 0; Y < Span; ++Y)
				for (int32 X = 0; X < Span; ++X)
				{
					const auto* Data = Runtime.FindSection(Base + FIntVector(X, Y, Z));
					Worker->CenterBases.Add(Data && Data->HasMaterializedBase() ? Data->BaseBlocks : nullptr);
				}
	}
	Worker->ExternalOwners = ExternalOwners;
	Worker->ExternalWindows.Reserve(ExternalWindows.Num());
	Worker->ExternalWindows.Append(ExternalWindows);
	Worker->FactResources = Slot->PendingCapture->Resources;
	Worker->RegistrationLease = Slot->RegistrationLease;
	Worker->Consumer = Consumer;
	Worker->Policy = Module.GetViewSettings().Fine;
	Worker->BlockSizeCm = Module.BlockSize();
	Worker->RecipeHash = Module.GetManifest().RecipeHash;
	Worker->WorldMinZ = Module.GetManifest().Settings.MinZ;
	Worker->WorldMaxZ = Module.GetManifest().Settings.MaxZ;
	Worker->PendingCapture.Emplace(MoveTemp(Slot->PendingCapture.GetValue()));
	Slot->PendingCapture.Reset();
	Slot->PendingWorker = Worker;
	Slot->PendingRequest.Emplace();
	auto& Request = Slot->PendingRequest.GetValue();
	Request.Kind = EVoxelTaskKind::BuildFineShard;
	Request.Stamp.OwnerId = FineShardOwnerId;
	Request.Stamp.OwnerIncarnation = Attempt.Input.Incarnation;
	Request.Stamp.WorldEpoch = WorldEpoch;
	Request.Stamp.Token = Attempt.Serial;
	Request.Stamp.Revision = Attempt.Input.MeshRevision;
	Request.Stamp.GeometryRevision = Attempt.Input.DataRevision;
	Request.Stamp.bHasGeometryIdentity = true;
	Request.Stamp.GeometryIdentity = {{EVoxelTerrainRepresentation::Fine, InKey.Min / InKey.SideCells,
		uint8(FMath::FloorLog2(uint32(InKey.SideCells / 16)))}, 1, Worker->WorldMinZ, Worker->WorldMaxZ,
		Attempt.Input.GeneratorIdentity, Attempt.Input.RegistryRevision};
	Request.ServiceBand = Priority.Band;
	Request.SourcePriority = Priority.SourcePriority;
	Request.SourceStableKey = Priority.SourceStableKey;
	Request.DistanceScore = Priority.DistanceCells;
	Request.ForwardScore = Priority.ForwardScore;
	Request.WorkClass = Request.ServiceBand <= EVoxelTerrainServiceBand::P1 ? EVoxelWorkClass::Critical : EVoxelWorkClass::Visible;
	Request.InputBytes = CaptureBytes;
	Request.ReservedBytes = sizeof(FVoxelFineShardGeometry);
	Request.FirstRunnableSeconds = Slot->FirstQueuedSeconds;
	Request.bResumable = true;
	Request.GenerationConsumer = Worker->Consumer;
	Request.SetRequiredBindingInput(Worker->CaptureLease->Bytes(), 2);
	return SubmitFineShardAdmission(InKey, Attempt);
}

void FVoxelViewManager::ApplyFineShardResult(const FVoxelFineShardKey& InKey, const FVoxelFineBuildAttempt& InAttempt,
	const FVoxelGenerationConsumerKey& InConsumer, FVoxelTaskResult&& InResult)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineApplyResult);
	Module.ReleaseGenerationFacts(InConsumer);
	FFineShardSlot* Slot = FineShardSlots.Find(InKey);
	if (Slot) RefreshExternalModelWindows(InKey, *Slot);
	if (!Slot || Slot->Consumer != InConsumer || !Slot->Build.IsCurrent(InAttempt) ||
		!Slot->Build.GetPendingAttempt().IsSet() || Slot->Build.GetPendingAttempt().GetValue() != InAttempt)
	{
		++TerrainWorkMetrics.Stale;
		return;
	}
	ClearFineShardAdmission(*Slot);
	Slot->bSubmitted = false;
	const auto* Runtime = Module.GetRuntime();
	const bool bCurrent = Runtime && InResult.Stamp == Slot->SubmittedStamp && InResult.Stamp.WorldEpoch == WorldEpoch &&
		Runtime->GetChangeHierarchy().GetFineShardRevision(InKey) == InAttempt.Input.DataRevision &&
		(!InResult.bSuccess || (InResult.OverlayReadResult && Module.IsOverlayReadCurrent(*InResult.OverlayReadResult)));
	const auto Geometry = InResult.bSuccess && bCurrent ?
		StaticCastSharedPtr<const FVoxelFineShardGeometry>(InResult.CustomPayload) : nullptr;
	const auto Disposition = Slot->Build.Complete(InAttempt, InResult.bCanceled || !bCurrent, Geometry, MoveTemp(InResult.Error));
	if (Disposition == EVoxelFineAttemptDisposition::Canceled)
	{
		if (bCurrent && InResult.bCanceled) ++TerrainWorkMetrics.Canceled;
		else ++TerrainWorkMetrics.Stale;
		const auto* Exact = InKey.SideCells == VoxelBlock::Size ? GetViewInterest().Exact.Find(InKey.Min / VoxelBlock::Size) : nullptr;
		TerrainWorkMetrics.Retried += (Exact && Exact->bFineRender) || GetViewInterest().FineShardDemands.Contains(InKey);
	}
	else if (Disposition == EVoxelFineAttemptDisposition::Stale) ++TerrainWorkMetrics.Stale;
	else if (Disposition == EVoxelFineAttemptDisposition::Failed)
	{
		++TerrainWorkMetrics.Failed;
		UE_LOG(LogTemp, Error, TEXT("Fine shard build failed: min=%s side=%d attempt=%llu error=%s"),
			*InKey.Min.ToString(), InKey.SideCells, InAttempt.Serial, *Slot->Build.GetFailure());
	}
	if (Disposition == EVoxelFineAttemptDisposition::Accepted)
	{
		Module.NotifyFineCollisionGeometryReady(InKey);
		OnPresentationReady(InKey);
	}
}

void FVoxelViewManager::OnContentChanged(const FIntVector& InSection)
{
	TArray<FVoxelFineShardKey, TInlineAllocator<32>> Invalidated;
	Module.GetRuntime()->GetChangeHierarchy().VisitAffectedFineShards(InSection, [this, &Invalidated](const FVoxelFineShardKey& Key)
	{
		if (auto* Slot = FineShardSlots.Find(Key))
		{
			const uint64 Revision = Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(Key);
			const auto Input = Slot->Build.GetInput();
			if (Slot->Build.NotifyContentChanged(Input.GeneratorIdentity, Input.RegistryRevision, Input.ShapeRevision,
				Revision, Revision))
			{
				CancelFineShardAdmission(Key);
				Invalidated.Add(Key);
			}
		}
	});
	const FVoxelGenerationBounds Changed{InSection * VoxelBlock::Size, (InSection + FIntVector(1)) * VoxelBlock::Size};
	for (auto& Pair : FineShardSlots)
	{
		auto& Slot = Pair.Value;
		if (!Slot.ExternalModelOwners.IsValid() || !Slot.ExternalModelOwners.Intersects(Changed) ||
			Invalidated.Contains(Pair.Key)) continue;
		Slot.Build.InvalidateExternalModels();
		CancelFineShardAdmission(Pair.Key);
	}
}

void FVoxelViewManager::OnOwnershipChanged(const FVoxelFineShardKey& InKey)
{
	if (auto* Slot = FineShardSlots.Find(InKey))
	{
		Slot->Build.NotifyTopologyChanged();
		EnqueueFinePresentation(InKey);
	}
}

void FVoxelViewManager::OnPresentationReady(const FVoxelFineShardKey& InKey)
{
	const auto* Slot = FineShardSlots.Find(InKey);
	const auto* Demand = GetViewInterest().FineShardDemands.Find(InKey);
	if (!Slot || !Slot->Build.IsMeshReady() || (Demand && Demand->bCollisionOnly)) return;
	EnqueueFinePresentation(InKey);
	bFinePresentationDirty = true;
	const auto Bounds = InKey.Bounds();
	MarkCoverageDirty({FIntPoint(Bounds.Min.X, Bounds.Min.Y), FIntPoint(Bounds.Max.X, Bounds.Max.Y)});
}

void FVoxelViewManager::OnGenerationDependencyReady(const FVoxelGenerationConsumerKey& InConsumer)
{
	const FVoxelFineShardKey Key{InConsumer.Min, InConsumer.Max.X - InConsumer.Min.X};
	if (auto* Slot = FineShardSlots.Find(Key); Slot && Slot->Consumer == InConsumer) Slot->bDependencyWake = true;
}

void FVoxelViewManager::RetireFineShard(const FVoxelFineShardKey& InKey)
{
	auto* Slot = FineShardSlots.Find(InKey);
	if (!Slot) return;
	FFineShardSlot Retiring = MoveTemp(*Slot);
	FineShardSlots.Remove(InKey);
	if (Retiring.PresentationQueueIndex != INDEX_NONE)
		FinePresentationQueues[Retiring.PresentationQueueBand].RemoveAt(Retiring.PresentationQueueIndex);
	FineShardSlotOrder.RemoveAt(Retiring.OrderIndex);
	const int64 Axis = InKey.SideCells / VoxelBlock::Size;
	check(FineShardOwnershipAtomCapacity >= Axis * Axis * Axis);
	FineShardOwnershipAtomCapacity -= Axis * Axis * Axis;
	ClearFineShardAdmission(Retiring);
	const auto Stamp = Retiring.SubmittedStamp;
	Scheduler.CancelMatching([Stamp](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Candidate)
	{
		return Kind == EVoxelTaskKind::BuildFineShard && Candidate == Stamp;
	});
	Module.ReleaseGenerationFacts(Retiring.Consumer);
}

void FVoxelViewManager::AdvanceNativeFineRetirement(const double InDeadline)
{
	const double Deadline = FMath::Min(InDeadline, TerrainDeadline(0.05));
	for (int32 Count = 0; Count < 8 && FPlatformTime::Seconds() < Deadline; ++Count)
	{
		if (Module.GetRuntime()->GetChangeHierarchy().AdvanceFineReleases(1) == 0) break;
	}
	const auto Snapshot = AppliedInterestSnapshot;
	if (!Snapshot || FineShardSlotOrder.IsEmpty()) return;
	for (int32 Count = 0; Count < FMath::Min(16, FineShardSlotOrder.GetMaxIndex()) && FPlatformTime::Seconds() < Deadline; ++Count)
	{
		NativeFineRetirementCursor %= FineShardSlotOrder.GetMaxIndex();
		const int32 Index = NativeFineRetirementCursor++;
		if (!FineShardSlotOrder.IsValidIndex(Index)) continue;
		const FVoxelFineShardKey Key = FineShardSlotOrder[Index];
		const auto* RuntimeDemand = Key.SideCells == VoxelBlock::Size ? Snapshot->Exact.Find(Key.Min / VoxelBlock::Size) : nullptr;
		if ((RuntimeDemand && RuntimeDemand->bFineRender) || Snapshot->FineShardDemands.Contains(Key)) continue;
		if (FPlatformTime::Seconds() >= Deadline) break;
		RetireFineShard(Key);
	}
}

bool FVoxelViewManager::RequestF0Fine(const FIntVector& InSection, const uint64 InRevision)
{
	const auto Runtime = Module.GetRuntime();
	const FVoxelSection* Section = Runtime->FindSection(InSection);
	const auto* Demand = GetViewInterest().Exact.Find(InSection);
	const auto Registry = Module.GetRegistry();
	const auto Shapes = Module.GetShapes();
	if (!Section || Section->Status != EVoxelSectionStatus::DataReady || Section->CommittedRevision != InRevision ||
		!Demand || !Demand->bFineRender || !Registry || !Shapes) return false;
	const auto Priority = Demand->ServicePriority;
	const FVoxelFineShardKey Key{InSection * VoxelBlock::Size, VoxelBlock::Size};
	FFineShardSlot* Slot = FineShardSlots.Find(Key);
	if (!Slot)
	{
		FString Error;
		if (FineShardSlots.Num() == MAX_int32 || !ReserveFineShardSlots(FineShardSlots.Num() + 1, Error)) return false;
		FVoxelFineMeshInput Input;
		Input.WorldEpoch = WorldEpoch;
		check(NextFineShardIncarnation < MAX_uint64);
		Input.Incarnation = ++NextFineShardIncarnation;
		Input.GeneratorIdentity = Module.GetManifest().BaseSampleHash;
		Input.RegistryRevision = Registry->Hash;
		Input.ShapeRevision = Shapes->GetContentHash();
		Input.MeshRevision = 1;
		Input.Shard = Key;
		Input.DataRevision = Input.OverlayRevision = Runtime->GetChangeHierarchy().GetFineShardRevision(Key);
		FFineShardSlot Created;
		if (!Created.Build.Initialize(Input, Error)) return false;
		Created.FirstQueuedSeconds = FPlatformTime::Seconds();
		check(NextFineShardSequence < MAX_uint64);
		Created.QueueSequence = ++NextFineShardSequence;
		Created.OrderIndex = FineShardSlotOrder.Add(Key);
		Slot = &FineShardSlots.Add(Key, MoveTemp(Created));
		++FineShardOwnershipAtomCapacity;
	}
	const uint64 ContentRevision = Runtime->GetChangeHierarchy().GetFineShardRevision(Key);
	if (Slot->Build.NotifyContentChanged(Module.GetManifest().BaseSampleHash, Registry->Hash, Shapes->GetContentHash(),
		ContentRevision, ContentRevision))
	{
		const auto Input = Slot->Build.GetInput();
		CancelFineShardAdmission(Key);
		Slot = FineShardSlots.Find(Key);
		if (!Slot || Slot->Build.GetInput() != Input) return false;
	}
	if (!EnsureFineShardRegistration(Key)) return false;
	if (Slot->bSubmitted || Slot->Build.IsMeshReady() || !Slot->Build.GetFailure().IsEmpty() ||
		IsFineShardAdmissionWaiting(*Slot)) return false;
	const auto Attempt = Slot->Build.BeginAttempt();
	Slot->Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, FineShardOwnerId,
		Attempt.Input.Incarnation, InSection, Attempt.Serial);
	Slot->SubmittedStamp.WorldEpoch = WorldEpoch;
	Slot->SubmittedStamp.OwnerId = FineShardOwnerId;
	Slot->SubmittedStamp.OwnerIncarnation = Attempt.Input.Incarnation;
	Slot->SubmittedStamp.Token = Attempt.Serial;
	Slot->SubmittedStamp.Revision = Attempt.Input.MeshRevision;
	Slot->SubmittedStamp.Section = InSection;
	if (Slot->PendingRequest.IsSet()) return SubmitFineShardAdmission(Key, Attempt);
	const uint64 InputBytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineShardSamples>() +
		VoxelBoundedAllocation::InitialGrowBytes<uint32>(4096) + 6 * VoxelBoundedAllocation::InitialGrowBytes<uint32>(256);
	const uint64 WorkerBytes = VoxelBoundedAllocation::WorkerSharedBytes<FF0FineWorker>() +
		FMemory::QuantizeSize(sizeof(FVoxelFineShardMeshing), alignof(FVoxelFineShardMeshing));
	const auto Resources = Scheduler.GetTerrainResources();
	const auto Consumer = Slot->Consumer;
	if (!Slot->PendingF0Worker)
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease, WorkerLease;
		const uint64 BeforeCapture = Resources->ReleaseVersionExcludingOwner(Consumer);
		auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input, InputBytes, Lease, 0, 0, 1);
		if (Admission == EVoxelTerrainResourceAdmission::Granted)
			Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input, WorkerBytes, WorkerLease, 0, Lease->Bytes(), 2);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			if (Admission == EVoxelTerrainResourceAdmission::CapacityBlocked) WaitFineShardAdmission(*Slot, Resources, BeforeCapture);
			else return RejectFineShardAdmission(Key, Attempt, Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ?
				TEXT("Oversized: F0 worker input is unreachable") : TEXT("InvalidRequest: F0 worker input domain"), BeforeCapture);
			return false;
		}
		auto Samples = VoxelBoundedAllocation::MakeWorkerShared<FVoxelFineShardSamples>(Lease);
		Samples->ResourceLease = MoveTemp(Lease);
		Samples->RegistrationLease = Slot->RegistrationLease;
		Samples->Attempt = Attempt;
		auto Worker = VoxelBoundedAllocation::MakeWorkerShared<FF0FineWorker>(WorkerLease, Resources, Registry.ToSharedRef(), Shapes.ToSharedRef());
		Worker->WorkerLease = MoveTemp(WorkerLease);
		Worker->Samples = MoveTemp(Samples);
		Worker->Consumer = Consumer;
		Worker->Policy = Module.GetViewSettings().Fine;
		Worker->BlockSizeCm = Module.BlockSize();
		Worker->SectionStamp = Section->Stamp;
		Worker->Revision = InRevision;
		Slot->PendingF0Worker = MoveTemp(Worker);
	}
	const auto Worker = Slot->PendingF0Worker;
	if (Worker->SectionStamp != Section->Stamp || Worker->Revision != InRevision)
	{
		// Runtime 实例被释放重建；结束该固定捕获，不把旧 Snapshot 重绑新实例。
		CancelFineShardAdmission(Key);
		return false;
	}
	const auto Samples = ConstCastSharedPtr<FVoxelFineShardSamples>(Worker->Samples);
	if (!Module.IsAuthority() && !Samples->OverlayVersion)
	{
		FVoxelGenerationBounds Bounds;
		FString Error;
		const auto* Replica = Module.GetOverlayReplica();
		if (!Replica || !CaptureBounds(Key, VoxelBlock::Size, Bounds)) return false;
		const uint64 BeforeVersion = Scheduler.GetRuntimeResources()->ReleaseVersionExcludingOwner(Consumer);
		if (!Replica->CaptureVersion(Bounds, Samples->OverlayVersion, Error, Consumer))
		{
			if (Error.StartsWith(TEXT("CapacityBlocked")))
				WaitFineShardAdmission(*Slot, Scheduler.GetRuntimeResources(), BeforeVersion);
			else if (!Error.StartsWith(TEXT("WaitingOverlay"))) return RejectFineShardAdmission(Key, Attempt, Error, BeforeVersion);
			return false;
		}
	}
	if (!Worker->bSnapshotCaptured)
	{
		if (!Runtime->CaptureSnapshot(InSection, Samples->Snapshot, Samples->ResourceLease)) return false;
		Worker->bSnapshotCaptured = true;
	}
	while (Worker->NextHalo < 6)
	{
		const uint8 Face = Worker->NextHalo;
		if (Samples->Snapshot.Known[Face]) { ++Worker->NextHalo; continue; }
		const int64 NeighborMinZ = (int64(InSection.Z) + (Face == 4 ? 1 : Face == 5 ? -1 : 0)) * VoxelBlock::Size;
		if (NeighborMinZ >= Module.GetManifest().Settings.MaxZ || NeighborMinZ + VoxelBlock::Size <= Module.GetManifest().Settings.MinZ)
		{
			Samples->Snapshot.Known[Face] = true;
			for (uint32& Packed : Samples->Snapshot.Halo[Face]) Packed = FVoxelBlockState().Pack();
		}
		else if (!Runtime->CompleteSnapshotHalo(Samples->Snapshot, Face)) return false;
		++Worker->NextHalo;
		return false;
	}
	Slot->PendingRequest.Emplace();
	auto& Request = Slot->PendingRequest.GetValue();
	Request.Kind = EVoxelTaskKind::BuildFineShard;
	Request.Stamp.OwnerId = FineShardOwnerId;
	Request.Stamp.OwnerIncarnation = Attempt.Input.Incarnation;
	Request.Stamp.WorldEpoch = WorldEpoch;
	Request.Stamp.Token = Attempt.Serial;
	Request.Stamp.Revision = Attempt.Input.MeshRevision;
	Request.Stamp.GeometryRevision = Attempt.Input.DataRevision;
	Request.Stamp.Section = InSection;
	Request.Stamp.bHasGeometryIdentity = true;
	Request.Stamp.GeometryIdentity = {FVoxelTerrainSpatialKey::FineSection(InSection), 1,
		Module.GetManifest().Settings.MinZ, Module.GetManifest().Settings.MaxZ,
		Attempt.Input.GeneratorIdentity, Attempt.Input.RegistryRevision};
	Request.ServiceBand = Priority.Band;
	Request.SourcePriority = Priority.SourcePriority;
	Request.SourceStableKey = Priority.SourceStableKey;
	Request.DistanceScore = Priority.DistanceCells;
	Request.ForwardScore = Priority.ForwardScore;
	Request.WorkClass = Request.ServiceBand <= EVoxelTerrainServiceBand::P1 ? EVoxelWorkClass::Critical : EVoxelWorkClass::Interactive;
	Request.FirstRunnableSeconds = Slot->FirstQueuedSeconds;
	Request.InputBytes = InputBytes + WorkerBytes;
	Request.ReservedBytes = sizeof(FVoxelFineShardGeometry);
	Request.bResumable = true;
	Request.GenerationConsumer = Worker->Consumer;
	Request.SetRequiredBindingInput(Samples->ResourceLease->Bytes() + Worker->WorkerLease->Bytes(), 3);
	return SubmitFineShardAdmission(Key, Attempt);
}

const FVoxelTerrainServicePriority* FVoxelViewManager::FindFineShardServicePriority(const FVoxelFineShardKey& InKey) const
{
	const auto& Interest = GetViewInterest();
	if (InKey.SideCells == VoxelBlock::Size)
	{
		const auto* Exact = Interest.Exact.Find(InKey.Min / VoxelBlock::Size);
		if (Exact && Exact->bFineRender) return &Exact->ServicePriority;
	}
	const auto* Shard = Interest.FineShardDemands.Find(InKey);
	return Shard && !Shard->bCollisionOnly ? &Shard->ServicePriority : nullptr;
}

void FVoxelViewManager::EnqueueFinePresentation(const FVoxelFineShardKey& InKey)
{
	FFineShardSlot* Slot = FineShardSlots.Find(InKey);
	if (!Slot || !Slot->Build.IsMeshReady()) return;
	const auto* Priority = FindFineShardServicePriority(InKey);
	if (!Priority) return;
	Slot->bPresentationComplete = false;
	const uint8 Band = static_cast<uint8>(Priority->Band);
	if (Slot->PresentationQueueIndex != INDEX_NONE)
	{
		if (Band == Slot->PresentationQueueBand) return;
		FinePresentationQueues[Slot->PresentationQueueBand].RemoveAt(Slot->PresentationQueueIndex);
	}
	else Slot->PresentationQueuedAt = Slot->FirstQueuedSeconds;
	Slot->PresentationQueueBand = Band;
	Slot->PresentationQueueIndex = FinePresentationQueues[Band].Add(InKey);
}

void FVoxelViewManager::OnFineOwnershipChanged(const FIntVector& InSection)
{
	for (int32 Side = VoxelBlock::Size; Side <= 64; Side *= 2)
	{
		FIntVector Min;
		if (!FVoxelFineSpatial::TrySnap(InSection * VoxelBlock::Size, Side, Min)) continue;
		const FVoxelFineShardKey Key{Min, Side};
		OnOwnershipChanged(Key);
	}
}

void FVoxelViewManager::OnCollisionChanged(const FIntVector& InSection)
{
	for (int32 Side = VoxelBlock::Size; Side <= 64; Side *= 2)
	{
		FIntVector Min;
		if (!FVoxelFineSpatial::TrySnap(InSection * VoxelBlock::Size, Side, Min)) continue;
		const FVoxelFineShardKey Key{Min, Side};
		auto* Slot = FineShardSlots.Find(Key);
		if (!Slot) continue;
		const auto* Demand = GetViewInterest().FineShardDemands.Find(Key);
		if (Demand && Demand->bCollisionOnly)
		{
			if (Module.IsCollisionReady(InSection)) RetireFineShard(Key);
			continue;
		}
		ReleasePresentedFineGeometry(Key, *Slot);
		if (Slot->CollisionWaitMask == 0) continue;
		const int32 AtomSide = Side / VoxelBlock::Size;
		const FIntVector Local = InSection - Min / VoxelBlock::Size;
		const int32 Index = Local.X + AtomSide * (Local.Y + AtomSide * Local.Z);
		check(Index >= 0 && Index < AtomSide * AtomSide * AtomSide && Index < 64);
		Slot->CollisionWaitMask &= ~(1ull << Index);
	}
}

void FVoxelViewManager::ReleasePresentedFineGeometry(const FVoxelFineShardKey& InKey, FFineShardSlot& InSlot)
{
	if (!InSlot.bPresentationComplete || !InSlot.RenderGeometry || !InSlot.RenderEvidence ||
		InSlot.Build.GetPreparedGeometry() != InSlot.RenderGeometry ||
		!Module.GetWorld() || Module.GetWorld()->GetNetMode() != NM_Standalone) return;

	const int32 Side = InKey.SideCells / VoxelBlock::Size;
	const FIntVector Base = InKey.Min / VoxelBlock::Size;
	if (InSlot.RenderAtoms.Num() != Side * Side * Side) return;
	const auto& Renderer = Publisher->GetTerrainRenderer();
	for (int32 Index = 0; Index < InSlot.RenderAtoms.Num(); ++Index)
	{
		const FIntVector Section = Base + FIntVector(Index % Side, (Index / Side) % Side, Index / (Side * Side));
		const auto* Presented = Renderer.FindPresentedAtom(Section);
		if (!Presented || Presented->Evidence.Content.GeometryIdentity != InSlot.RenderEvidence->GeometryIdentity ||
			!Module.IsCollisionReady(Section)) return;
	}
	InSlot.Build.ReleasePreparedGeometry(InSlot.RenderEvidence);
	InSlot.RenderGeometry.Reset();
}

void FVoxelViewManager::PrepareFineShardPresentations(const double InDeadline)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FinePresentation);
	if (!AppliedInterestSnapshot || FineShardSlotOrder.IsEmpty()) return;
	const double Deadline = FMath::Min(InDeadline, TerrainDeadline(0.25));
	const double StartedScanning = FPlatformTime::Seconds();
	if (StartedScanning >= Deadline) return;
	const double ScanDeadline = StartedScanning + (Deadline - StartedScanning) * 0.5;
	FVoxelTerrainRenderer& Renderer = Publisher->GetTerrainRenderer();
	FVoxelTerrainServiceCandidateSet CandidateSet;
	const int32 BandCount = static_cast<int32>(EVoxelTerrainServiceBand::Count) - 1;
	const int32 FirstBand = FineShardPresentationCursor;
	FineShardPresentationCursor = (FineShardPresentationCursor + 1) % BandCount;
	for (int32 Offset = 0; Offset < BandCount && FPlatformTime::Seconds() < ScanDeadline; ++Offset)
	{
		const int32 Band = 1 + (FirstBand + Offset) % BandCount;
		auto& Queue = FinePresentationQueues[Band];
		const int32 ScanCount = Queue.GetMaxIndex();
		for (int32 Scan = 0; Scan < ScanCount && FPlatformTime::Seconds() < ScanDeadline; ++Scan)
		{
			if (Queue.IsEmpty()) break;
			FinePresentationQueueCursors[Band] %= Queue.GetMaxIndex();
			const int32 Index = FinePresentationQueueCursors[Band]++;
			if (!Queue.IsValidIndex(Index)) continue;
			const auto& Key = Queue[Index];
			FFineShardSlot* Slot = FineShardSlots.Find(Key);
			if (!Slot || !Slot->Build.IsMeshReady()) continue;
			if (Slot->CollisionWaitDemandRevision != GetViewInterest().DemandRevision)
			{
				Slot->CollisionWaitMask = 0;
				Slot->CollisionWaitDemandRevision = GetViewInterest().DemandRevision;
			}
			if (Slot->bRenderPrepared && Slot->RenderGeometry == Slot->Build.GetPreparedGeometry() &&
				(!Slot->RenderGeometry || Slot->RenderLeaseCursor >= Slot->RenderGeometry->Pieces.Num()))
			{
				const int32 AtomCount = Slot->RenderAtoms.Num();
				bool bAllWaitingOrPresented = AtomCount > 0;
				bool bHasWait = false;
				const int32 AtomSide = Key.SideCells / VoxelBlock::Size;
				for (int32 AtomIndex = 0; AtomIndex < AtomCount && bAllWaitingOrPresented; ++AtomIndex)
				{
					if ((Slot->CollisionWaitMask & (1ull << AtomIndex)) != 0 ||
						(Slot->RenderTransactions[AtomIndex].IsValid() && Renderer.IsTransactionPending(Slot->RenderTransactions[AtomIndex])))
					{
						bHasWait = true;
						continue;
					}
					const FIntVector Section = Key.Min / VoxelBlock::Size + FIntVector(AtomIndex % AtomSide,
						(AtomIndex / AtomSide) % AtomSide, AtomIndex / (AtomSide * AtomSide));
					if (Key.SideCells > VoxelBlock::Size && GetInputRoot().FineWanted.Contains(Section) && IsFineGeometryPrepared(Section)) continue;
					const auto& Atom = Slot->RenderAtoms[AtomIndex];
					const auto* Existing = Renderer.FindPresentedAtom(Section);
					bAllWaitingOrPresented = Atom && Existing && Existing->Evidence.Owner == Atom->Evidence.Owner &&
						Existing->Evidence.Content == Atom->Evidence.Content;
				}
				if (bAllWaitingOrPresented && bHasWait) continue;
			}
			if (Slot->RenderGeometry == Slot->Build.GetPreparedGeometry())
			{
				if (Slot->RenderAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked)
				{
					uint64 Version = 0;
					const auto BootstrapAdmission = Renderer.GetNativeStateAdmission();
					if (Slot->bWaitingRenderBootstrap && (BootstrapAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ||
						BootstrapAdmission == EVoxelTerrainResourceAdmission::InvalidRequest))
					{
						Slot->RenderAdmission = BootstrapAdmission;
						Slot->bWaitingRenderBootstrap = false;
						continue;
					}
					const bool bBootstrapReady = Slot->bWaitingRenderBootstrap && BootstrapAdmission == EVoxelTerrainResourceAdmission::Granted;
					if (!bBootstrapReady && (!Scheduler.GetTerrainResources()->TryGetReleaseVersionExcludingOwner(Slot->Consumer, Version) ||
						Version <= Slot->RenderCapacityVersion)) continue;
					Slot->RenderAdmission = EVoxelTerrainResourceAdmission::Granted;
					Slot->bWaitingRenderBootstrap = false;
				}
				else if (Slot->RenderAdmission != EVoxelTerrainResourceAdmission::Granted) continue;
			}
			const auto* Priority = FindFineShardServicePriority(Key);
			if (!Priority) continue;
			FVoxelTerrainServiceCandidate Candidate;
			Candidate.Index = Slot->OrderIndex;
			Candidate.Priority = *Priority;
			Candidate.FirstQueuedSeconds = Slot->PresentationQueuedAt;
			Candidate.Sequence = Slot->QueueSequence;
			Candidate.EstimatedMicroseconds = FineShardPresentationCostMicroseconds;
			Candidate.bRunnable = true;
			CandidateSet.Add(Candidate);
		}
	}
	const auto Candidates = CandidateSet.GetCandidates();
	if (Candidates.IsEmpty() || FPlatformTime::Seconds() >= Deadline) return;
	FVoxelTerrainServiceCapacity Capacity;
	Capacity.bAllowOverdueOpportunity = Module.GetTerrainFrameContext().IsOverdueOpportunityAvailable();
	Capacity.MaximumWaitSeconds = Module.GetViewSettings().Fine.MaximumBackgroundWaitSeconds;
	FVoxelTerrainServiceCharge Charge;
	const int32 Chosen = FineShardPresentationSelection.Select(Candidates, Capacity, FPlatformTime::Seconds(), Charge);
	if (Chosen == INDEX_NONE) return;
	if (FPlatformTime::Seconds() >= Deadline)
	{
		verify(FineShardPresentationSelection.RefundBeforeStart(Charge.Serial));
		return;
	}
	if (Charge.bOverdueOpportunity) Module.GetTerrainFrameContext().ConsumeOverdueOpportunity();
	const double Started = FPlatformTime::Seconds();
	const FVoxelFineShardKey Key = FineShardSlotOrder[Chosen];
	FFineShardSlot& Slot = FineShardSlots.FindChecked(Key);
	const auto Geometry = Slot.Build.GetPreparedGeometry();
	const auto Resources = Scheduler.GetTerrainResources();
	const auto ObserveRenderAdmission = [&](const EVoxelTerrainResourceAdmission Admission, const uint64 Before)
	{
		Slot.RenderAdmission = Admission;
		Slot.RenderCapacityVersion = Before;
		Slot.bWaitingRenderBootstrap = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked &&
			Renderer.GetNativeStateAdmission() == EVoxelTerrainResourceAdmission::CapacityBlocked;
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
			Scheduler.ObserveDemand(EVoxelTaskKind::BuildFineShard, Slot.SubmittedStamp,
				Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? EVoxelTaskBlockReason::Memory :
				Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? EVoxelTaskBlockReason::Oversized :
				EVoxelTaskBlockReason::TerminalFailure);
	};
	const auto MakeAtom = [&](const FIntVector& Section) -> TSharedPtr<FVoxelTerrainRenderAtom, ESPMode::ThreadSafe>
	{
		const uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelTerrainRenderAtom>();
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		const uint64 Before = Resources->ReleaseVersionExcludingOwner(Slot.Consumer);
		const auto Admission = Resources->TryAcquire(Slot.Consumer, EVoxelTerrainResourcePool::Staged, Bytes, Lease,
			0, FineShardBackingLease ? FineShardBackingLease->Bytes() : 0, FineShardBackingLease ? 1 : 0);
		ObserveRenderAdmission(Admission, Before);
		if (Admission != EVoxelTerrainResourceAdmission::Granted) return nullptr;
		auto Atom = VoxelBoundedAllocation::MakeWorkerShared<FVoxelTerrainRenderAtom>(Lease);
		Atom->Section = Section;
		Atom->FineGeometry = Geometry;
		Atom->MetadataLease = MoveTemp(Lease);
		Atom->Evidence.Owner = {Key.SideCells == VoxelBlock::Size ? EVoxelFineOwnerKind::F0 : EVoxelFineOwnerKind::F1Plus,
			FineShardOwnerId, Geometry->Attempt.Input.Incarnation};
		const auto& Input = Geometry->Attempt.Input;
		Atom->Evidence.Content = {Input.WorldEpoch, Input.GeneratorIdentity, Module.GetManifest().RecipeHash,
			Input.RegistryRevision, Input.ShapeRevision, Input.DataRevision, Input.OverlayRevision,
			Input.MeshRevision, Geometry->GeometryIdentity, 1};
		Atom->Evidence.bGeometryReady = Atom->Evidence.bCanStage = Atom->Evidence.bKnownEmpty = true;
		Atom->Evidence.GeometryLease = Slot.RenderEvidence;
		return Atom;
	};
	const auto Advance = [&]() -> bool
	{
		if (Slot.RenderGeometry != Geometry)
		{
			// 每微步撤销一个未封存引用，原 Atom 的预授予 deleter 负责真实后台释放。
			if (!Slot.RenderAtoms.IsEmpty())
			{
				Slot.RenderAtoms.Pop(EAllowShrinking::No);
				return true;
			}
			Slot.RenderGeometry = Geometry;
			Slot.RenderEvidence.Reset();
			for (auto& Transaction : Slot.RenderTransactions) Transaction.Invalidate();
			Slot.RenderAdmission = EVoxelTerrainResourceAdmission::Granted;
			Slot.RenderCapacityVersion = 0;
			Slot.bWaitingRenderBootstrap = false;
			Slot.RenderPieceCursor = Slot.RenderBatchCursor = Slot.RenderAtomCursor = 0;
			Slot.RenderTriangleCursor = 0;
			Slot.RenderInstanceCursor = 0;
			Slot.RenderLeaseCursor = -1;
			Slot.CollisionWaitMask = 0;
			Slot.CollisionWaitDemandRevision = GetViewInterest().DemandRevision;
			Slot.bRenderPrepared = false;
			Slot.bPresentationComplete = Slot.bCycleNeedsPresentation = false;
		}
		// 已完成几何先转入 Resident，释放 Staged 后再创建发布 Atom 与上传 Chunk。
		while (Geometry && Slot.RenderLeaseCursor < Geometry->Pieces.Num() + int32(UE_ARRAY_COUNT(Geometry->BlockingGeometry)))
		{
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
			if (Slot.RenderLeaseCursor == -1) Lease = Geometry->MetadataLease;
			else if (Geometry->Pieces.IsValidIndex(Slot.RenderLeaseCursor))
				Lease = Geometry->Pieces[Slot.RenderLeaseCursor].Mesh->ResourceLease;
			else if (const auto& Blocking = Geometry->BlockingGeometry[Slot.RenderLeaseCursor - Geometry->Pieces.Num()])
				Lease = Blocking->ResourceLease;
			if (Lease)
			{
				const uint64 Before = Resources->ReleaseVersionExcludingOwner(Slot.Consumer);
				if (!Lease->IsOwnedBy(Resources.Get()))
				{
					ObserveRenderAdmission(EVoxelTerrainResourceAdmission::InvalidRequest, Before);
					return false;
				}
				const bool bAllowOverlap = !GetInputRoot().bInitialLayout && Renderer.HasPresentedCoverage(FBox(FVector(Key.Bounds().Min), FVector(Key.Bounds().Max)));
				if (!Lease->Transfer(EVoxelTerrainResourcePool::Resident) &&
					(!bAllowOverlap || !Lease->Transfer(EVoxelTerrainResourcePool::ResidentOverlap)))
				{
					const auto Limits = Resources->Snapshot().Limits;
					ObserveRenderAdmission(Lease->Bytes() > Limits.ResidentBytes && (!bAllowOverlap || Lease->Bytes() > Limits.OverlapBytes) ?
						EVoxelTerrainResourceAdmission::CapacityUnachievable : EVoxelTerrainResourceAdmission::CapacityBlocked, Before);
					return false;
				}
			}
			++Slot.RenderLeaseCursor;
			if (Lease) return true;
		}
		if (!Slot.RenderEvidence)
		{
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
			const uint64 Before = Resources->ReleaseVersionExcludingOwner(Slot.Consumer);
			const auto Admission = Resources->TryAcquire(Slot.Consumer, EVoxelTerrainResourcePool::Staged,
				VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineShardEvidence>(), Lease, 0,
				FineShardBackingLease ? FineShardBackingLease->Bytes() : 0, FineShardBackingLease ? 1 : 0);
			ObserveRenderAdmission(Admission, Before);
			if (Admission != EVoxelTerrainResourceAdmission::Granted) return false;
			auto Evidence = VoxelBoundedAllocation::MakeWorkerShared<FVoxelFineShardEvidence>(Lease,
				static_cast<const FVoxelFineShardEvidence&>(*Geometry));
			Evidence->MetadataLease = MoveTemp(Lease);
			Slot.RenderEvidence = MoveTemp(Evidence);
			return true;
		}
		const int32 AtomSide = Key.SideCells / VoxelBlock::Size;
		const int32 AtomCount = AtomSide * AtomSide * AtomSide;
		check(AtomCount > 0 && AtomCount <= 64);
		if (Slot.RenderAtoms.Num() < AtomCount)
		{
			const int32 AtomIndex = Slot.RenderAtoms.Num();
			const FIntVector Section = Key.Min / VoxelBlock::Size + FIntVector(AtomIndex % AtomSide,
				(AtomIndex / AtomSide) % AtomSide, AtomIndex / (AtomSide * AtomSide));
			if (auto Atom = MakeAtom(Section))
			{
				Slot.RenderAtoms.Add(MoveTemp(Atom));
				return true;
			}
			return false;
		}
		if (Geometry && Geometry->Pieces.IsValidIndex(Slot.RenderPieceCursor))
		{
			const FVoxelFineMeshPiece& Piece = Geometry->Pieces[Slot.RenderPieceCursor];
			if (!Piece.Mesh->Batches.IsValidIndex(Slot.RenderBatchCursor))
			{
				const auto& Instances = Piece.Mesh->WorldModelInstances;
				const int32 Start = Slot.RenderInstanceCursor;
				if (Instances.IsValidIndex(Start))
				{
					const int32 Span = FMath::Max(1, Piece.Key.SideCells / VoxelBlock::Size);
					const int32 Index = Instances[Start].FineAtomIndex;
					const FIntVector Origin = Piece.Key.Min +
						FIntVector(Index % Span, (Index / Span) % Span, Index / (Span * Span)) * VoxelBlock::Size;
					const FIntVector Local(
						int32(FVoxelFineSpatial::FloorDivide(Origin.X, VoxelBlock::Size)),
						int32(FVoxelFineSpatial::FloorDivide(Origin.Y, VoxelBlock::Size)),
						int32(FVoxelFineSpatial::FloorDivide(Origin.Z, VoxelBlock::Size)));
					const FIntVector Relative = Local - Key.Min / VoxelBlock::Size;
					check(Relative.GetMin() >= 0 && Relative.GetMax() < AtomSide);
					auto& Atom = Slot.RenderAtoms[Relative.X + AtomSide * (Relative.Y + AtomSide * Relative.Z)];
					int32 End = Start + 1;
					while (End < Instances.Num() && Instances[End].FineAtomIndex == Index) ++End;
					auto& Dest = Atom->WorldModelInstances;
					const uint64 OldBytes = Dest.GetAllocatedSize();
					const uint64 NewBytes = VoxelBoundedAllocation::ArrayBytes<FVoxelWorldModelInstance>(Dest.Num() + End - Start);
					if (NewBytes > OldBytes)
					{
						const uint64 Before = Resources->ReleaseVersionExcludingOwner(Slot.Consumer);
						const auto Admission = Atom->MetadataLease->TryResize(Atom->GetAllocatedBytes() + NewBytes,
							FineShardBackingLease ? FineShardBackingLease->Bytes() : 0, FineShardBackingLease ? 1 : 0);
						ObserveRenderAdmission(Admission, Before);
						if (Admission != EVoxelTerrainResourceAdmission::Granted) return false;
						Dest.Reserve(Dest.Num() + End - Start);
						verify(Atom->MetadataLease->Resize(Atom->GetAllocatedBytes()));
					}
					Dest.Append(Instances.GetData() + Start, End - Start);
					Atom->Evidence.bKnownEmpty = false;
					Slot.RenderInstanceCursor = End;
					return true;
				}
				++Slot.RenderPieceCursor;
				Slot.RenderBatchCursor = 0;
				Slot.RenderTriangleCursor = 0;
				Slot.RenderInstanceCursor = 0;
				return true;
			}
			if (Piece.Mesh->Batches[Slot.RenderBatchCursor].Mesh.Triangles.IsEmpty()) { ++Slot.RenderBatchCursor; return true; }
			const FIntVector BatchOrigin = Piece.GetBatchCellOrigin(Piece.Mesh->Batches[Slot.RenderBatchCursor]);
			const FIntVector Section(int32(FVoxelFineSpatial::FloorDivide(BatchOrigin.X, VoxelBlock::Size)),
				int32(FVoxelFineSpatial::FloorDivide(BatchOrigin.Y, VoxelBlock::Size)), int32(FVoxelFineSpatial::FloorDivide(BatchOrigin.Z, VoxelBlock::Size)));
			const FIntVector LocalSection = Section - Key.Min / VoxelBlock::Size;
			if (LocalSection.X < 0 || LocalSection.Y < 0 || LocalSection.Z < 0 ||
				LocalSection.X >= AtomSide || LocalSection.Y >= AtomSide || LocalSection.Z >= AtomSide) return false;
			const int32 PieceAtomIndex = LocalSection.X + AtomSide * (LocalSection.Y + AtomSide * LocalSection.Z);
			const auto Atom = Slot.RenderAtoms[PieceAtomIndex];
			if (!Atom) return false;
			const uint64 OldRefBytes = Atom->Chunks.GetAllocatedSize();
			const uint64 RefBytes = FMath::Max<uint64>(OldRefBytes,
				VoxelBoundedAllocation::ArrayBytes<TSharedPtr<const FVoxelTerrainRenderChunk, ESPMode::ThreadSafe>>(Atom->Chunks.Num() + 1));
			const uint64 PeakBytes = Atom->GetAllocatedBytes() + (RefBytes > OldRefBytes ? RefBytes : 0);
			const uint64 Before = Resources->ReleaseVersionExcludingOwner(Slot.Consumer);
			const auto Admission = Atom->MetadataLease->TryResize(PeakBytes,
				FineShardBackingLease ? FineShardBackingLease->Bytes() : 0, FineShardBackingLease ? 1 : 0);
			ObserveRenderAdmission(Admission, Before);
			if (Admission != EVoxelTerrainResourceAdmission::Granted) return false;
			Atom->Chunks.Reserve(Atom->Chunks.Num() + 1);
			check(Atom->Chunks.GetAllocatedSize() <= RefBytes);
			verify(Atom->MetadataLease->Resize(Atom->GetAllocatedBytes()));
			const int32 TriangleCount = Piece.Mesh->Batches[Slot.RenderBatchCursor].Mesh.Triangles.Num() / 3;
			const int32 UploadCount = FMath::Min(4096, TriangleCount - Slot.RenderTriangleCursor);
			EVoxelTerrainResourceAdmission ChunkAdmission = EVoxelTerrainResourceAdmission::None;
			const uint64 BeforeChunk = Resources->ReleaseVersionExcludingOwner(Slot.Consumer);
			const auto Chunk = Renderer.PrepareChunk(Slot.Consumer, Piece.Mesh, Slot.RenderBatchCursor,
				FVector(Piece.Key.Min) * Module.BlockSize(), Module.BlockSize(), GetInputRoot().bInitialLayout, Slot.RenderTriangleCursor, UploadCount, &ChunkAdmission);
			if (!Chunk)
			{
				ObserveRenderAdmission(ChunkAdmission, BeforeChunk);
				return false;
			}
			Atom->Chunks.Add(Chunk);
			Atom->DrawTriangles += UploadCount;
			Atom->Evidence.bKnownEmpty = false;
			Slot.RenderTriangleCursor += UploadCount;
			if (Slot.RenderTriangleCursor == TriangleCount) { ++Slot.RenderBatchCursor; Slot.RenderTriangleCursor = 0; }
			return true;
		}
		Slot.bRenderPrepared = true;
		TArray<TSharedPtr<const FVoxelTerrainRenderAtom, ESPMode::ThreadSafe>, TInlineAllocator<8>> Atoms;
		TArray<int32, TInlineAllocator<8>> AtomIndices;
		uint64 AtomMask = 0;
		uint64 CollisionMask = 0;
		bool bRequiresCollision = false;
		const bool bPublishWholeShard = Key.SideCells == 32 && Module.GetViewSettings().Fine.MaximumPageLevel == 1;
		bool bWaitingForShard = false;
		// 使用 Renderer 已有的 8-Atom 有界事务，同批保持相同碰撞契约。
		for (int32 Scan = 0; Scan < FMath::Min(8, AtomCount); ++Scan)
		{
			Slot.RenderAtomCursor %= AtomCount;
			const int32 AtomIndex = Slot.RenderAtomCursor++;
			if (AtomIndex == 0) Slot.bCycleNeedsPresentation = false;
			auto& PendingTransaction = Slot.RenderTransactions[AtomIndex];
			if (PendingTransaction.IsValid())
			{
				if (Renderer.ConsumeTransactionFailure(PendingTransaction))
				{
					PendingTransaction.Invalidate();
					Slot.RenderAdmission = EVoxelTerrainResourceAdmission::InvalidRequest;
					return false;
				}
				if (Renderer.IsTransactionPending(PendingTransaction))
				{
					Slot.bCycleNeedsPresentation = true;
					bWaitingForShard = true;
					continue;
				}
				PendingTransaction.Invalidate();
			}
			const FIntVector Section = Key.Min / VoxelBlock::Size + FIntVector(AtomIndex % AtomSide,
				(AtomIndex / AtomSide) % AtomSide, AtomIndex / (AtomSide * AtomSide));
			if (Key.SideCells > VoxelBlock::Size && GetInputRoot().FineWanted.Contains(Section) && IsFineGeometryPrepared(Section)) continue;
			const auto Atom = Slot.RenderAtoms[AtomIndex];
			if (!Atom || !Atom->IsResourceReady() || Renderer.IsLocked(Section))
			{
				Slot.bCycleNeedsPresentation = true;
				bWaitingForShard = true;
				continue;
			}
			if (const auto* Existing = Renderer.FindPresentedAtom(Section); Existing &&
				Existing->Evidence.Owner == Atom->Evidence.Owner && Existing->Evidence.Content == Atom->Evidence.Content) continue;
			Slot.bCycleNeedsPresentation = true;
			const auto* RuntimeDemand = GetViewInterest().Exact.Find(Section);
			// 全窗口后台碰撞不应延迟已准备好的远处画面；近身、预热和模拟仍要求先有真实物理回执。
			const bool bAtomRequiresCollision = RuntimeDemand &&
				(RuntimeDemand->bMovementCriticalCollision || RuntimeDemand->bWarmupCollision || RuntimeDemand->bSimulation);
			if (bAtomRequiresCollision && !Module.IsCollisionReady(Section))
			{
				// 碰撞回执到达前不创建 Native 事务，避免封存失败后重复准备和合并。
				Slot.CollisionWaitMask |= 1ull << AtomIndex;
				bWaitingForShard = true;
				continue;
			}
			Slot.CollisionWaitMask &= ~(1ull << AtomIndex);
			if (!bPublishWholeShard && !Atoms.IsEmpty() && bRequiresCollision != bAtomRequiresCollision) continue;
			bRequiresCollision |= bAtomRequiresCollision;
			if (bAtomRequiresCollision) CollisionMask |= 1ull << AtomIndex;
			Atoms.Add(Atom);
			AtomIndices.Add(AtomIndex);
			AtomMask |= 1ull << AtomIndex;
		}
		if (bPublishWholeShard && bWaitingForShard) return false;
		if (Atoms.IsEmpty())
		{
			if (Slot.RenderAtomCursor == AtomCount && !Slot.bCycleNeedsPresentation) Slot.bPresentationComplete = true;
			return !Slot.bPresentationComplete && !Slot.bCycleNeedsPresentation;
		}
		FGuid Transaction;
		EVoxelTerrainResourceAdmission TransactionAdmission = EVoxelTerrainResourceAdmission::Granted;
		const uint64 BeforeTransaction = Scheduler.GetTerrainResources()->ReleaseVersionExcludingOwner(Slot.Consumer);
		if (Renderer.PrepareAtomTransaction(Atoms, AppliedInterestRevision, bRequiresCollision,
			[this, Key, Input = Slot.RenderEvidence->Attempt.Input](const FIntVector& CheckSection, const FVoxelFineOwnerEvidence& Evidence)
			{
				const auto* Current = FineShardSlots.Find(Key);
				const bool bExactWanted = GetInputRoot().FineWanted.Contains(CheckSection);
				const auto* Demand = GetViewInterest().FineShardDemands.Find(Key);
				const bool bDemanded = (Key.SideCells == VoxelBlock::Size && bExactWanted) ||
					(Demand && !Demand->bCollisionOnly && (!bExactWanted || !IsFineGeometryPrepared(CheckSection)));
				return bDemanded && Current && Current->Build.GetInput() == Input && Current->Build.IsMeshReady() &&
					Module.IsOverlayVersionCurrent(Current->Build.GetPreparedEvidence()->OverlayVersion) &&
					Evidence.Content.WorldEpoch == WorldEpoch && Evidence.Content.SampleStepCells == 1 &&
					Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(Key) == Input.DataRevision;
			},
			[this, Key, AtomSide, CollisionMask](const FIntVector& CheckSection, const FVoxelFineOwnerEvidence&)
			{
				const FIntVector Local = CheckSection - Key.Min / VoxelBlock::Size;
				const int32 Index = Local.X + AtomSide * (Local.Y + AtomSide * Local.Z);
				return (CollisionMask & (1ull << Index)) == 0 || Module.IsCollisionReady(CheckSection);
			},
			[this, Key, AtomMask]
			{
				const int32 Side = Key.SideCells / VoxelBlock::Size;
				for (int32 Index = 0; Index < Side * Side * Side; ++Index)
					if (AtomMask & (1ull << Index)) OnPresentationReady(Key.Min / VoxelBlock::Size +
						FIntVector(Index % Side, (Index / Side) % Side, Index / (Side * Side)));
			}, Transaction,
			Candidates.FindByPredicate([Chosen](const auto& Candidate) { return Candidate.Index == Chosen; })->Priority, Slot.FirstQueuedSeconds,
			&TransactionAdmission, Slot.Consumer))
		{
			for (const int32 Index : AtomIndices) Slot.RenderTransactions[Index] = Transaction;
			return true;
		}
		else if (TransactionAdmission != EVoxelTerrainResourceAdmission::Granted)
			ObserveRenderAdmission(TransactionAdmission, BeforeTransaction);
		return false;
	};
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FinePresentationAdvance);
		// 同一候选在原0.25ms量子内推进；无进展、容量或外部依赖等待立即让出。
		for (int32 Step = 0; Step < 32 && FPlatformTime::Seconds() < Deadline; ++Step)
			if (!Advance()) break;
	}
	// 每次有界服务批次按真实耗时结算，随后重新累计等待年龄。
	Slot.PresentationQueuedAt = FPlatformTime::Seconds();
	if (Slot.bPresentationComplete && Slot.PresentationQueueIndex != INDEX_NONE)
	{
		FinePresentationQueues[Slot.PresentationQueueBand].RemoveAt(Slot.PresentationQueueIndex);
		Slot.PresentationQueueIndex = INDEX_NONE;
	}
	ReleasePresentedFineGeometry(Key, Slot);
	const double Actual = FMath::Max(1.0, (FPlatformTime::Seconds() - Started) * 1000000.0);
	verify(FineShardPresentationSelection.Settle(Charge.Serial, Actual));
	FineShardPresentationCostMicroseconds = FMath::Lerp(FineShardPresentationCostMicroseconds, Actual, 0.15);
}

void FVoxelViewManager::OnPresentationReady(const FIntVector& InSection)
{
	if (ShouldDeferCoverage(FineCoverageRect(InSection)))
	{
		DeferredCoverageCallbacks.Enqueue({FineCoverageRect(InSection), [this, InSection] { OnPresentationReady(InSection); }});
		return;
	}
	const auto* Actual = Publisher->GetTerrainRenderer().FindPresentedAtom(InSection);
	if (!Actual)
	{
		PresentedFineSectionOwners.Remove(InSection);
		VisibleTerrainNodes.Remove({InSection, 0});
		IndexCoverage(FVoxelViewKey{InSection, 0});
		MarkCoverageDirty(FineCoverageRect(InSection));
		bTerrainBuildStageDirty = true;
		return;
	}
	if (Actual->Stamp.WorldEpoch != WorldEpoch) return;
	const auto Geometry = StaticCastSharedPtr<const FVoxelFineShardEvidence>(Actual->Evidence.GeometryLease);
	if (!Geometry) return;
	const auto& Shard = Geometry->Attempt.Input.Shard;
	const FVoxelFinePageKey* Page = Shard.SideCells == VoxelBlock::Size ? GetInputRoot().FinePagePlan.SectionOwners.Find(InSection) : nullptr;
	if (!Page) Page = GetViewInterest().FineShardOwners.Find(Shard);
	if (Page) PresentedFineSectionOwners.Add(InSection, *Page);
	const FVoxelViewKey Node{InSection, 0};
	CommitTerrainOwnership({0, InSection, 0}, MakeArrayView(&Node, 1));
	MarkCoverageDirty(FineCoverageRect(InSection));
	bTerrainBuildStageDirty = true;
}

TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe> FVoxelViewManager::FindFineCollisionGeometry(
	const FIntVector& InSection, bool& bOutExpected) const
{
	bOutExpected = false;
	bool bStaleGeometry = false;
	const auto& Interest = Module.GetCurrentInterest();
	const auto* Exact = Interest.Exact.Find(InSection);
	for (int32 Side = VoxelBlock::Size; Side <= 64; Side *= 2)
	{
		FIntVector Min;
		if (!FVoxelFineSpatial::TrySnap(InSection * VoxelBlock::Size, Side, Min)) continue;
		const FVoxelFineShardKey Key{Min, Side};
		const bool bWanted = (Side == VoxelBlock::Size && Exact && Exact->bFineRender) || Interest.FineShardDemands.Contains(Key);
		if (!bWanted) continue;
		bOutExpected = true;
		const auto* Slot = FineShardSlots.Find(Key);
		if (!Slot || !Slot->Build.IsMeshReady()) continue;
		const auto Geometry = Slot->Build.GetPreparedGeometry();
		if (Geometry && Geometry->bCoverageValidated && Module.IsOverlayVersionCurrent(Geometry->OverlayVersion) &&
			Geometry->Attempt.Input.WorldEpoch == WorldEpoch &&
			Geometry->Attempt.Input.GeneratorIdentity == Module.GetManifest().BaseSampleHash &&
			Geometry->Attempt.Input.RegistryRevision == Module.GetRegistry()->Hash &&
			Geometry->Attempt.Input.ShapeRevision == Module.GetShapes()->GetContentHash() &&
			Geometry->Attempt.Input.DataRevision == Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(Key))
		{
			return Geometry;
		}
		bStaleGeometry = true;
	}
	if (bStaleGeometry && (!Module.GetWorld() || Module.GetWorld()->GetNetMode() != NM_Standalone))
		bOutExpected = false;
	return nullptr;
}

bool FVoxelViewManager::IsFineGeometryPrepared(const FIntVector& InSection) const
{
	for (int32 Side = VoxelBlock::Size; Side <= 64; Side *= 2)
	{
		FIntVector Min;
		if (!FVoxelFineSpatial::TrySnap(InSection * VoxelBlock::Size, Side, Min)) continue;
		const FVoxelFineShardKey Key{Min, Side};
		const bool bExactWanted = GetInputRoot().FineWanted.Contains(InSection);
		const auto* Demand = GetViewInterest().FineShardDemands.Find(Key);
		if (bExactWanted ? Side != VoxelBlock::Size : !Demand || Demand->bCollisionOnly) continue;
		const auto* Slot = FineShardSlots.Find(Key);
		if (Slot && Slot->Build.IsMeshReady() && Module.IsOverlayVersionCurrent(Slot->Build.GetPreparedEvidence()->OverlayVersion) &&
			Slot->Build.GetInput().DataRevision ==
			Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(Key)) return true;
	}
	return false;
}

bool FVoxelViewManager::IsFineReadinessTerminalFailure(const FIntVector& InSection,
	const bool bInGeometryPrepared, const bool bInPresented) const
{
	if (bInGeometryPrepared && bInPresented) return false;
	const auto CurrentInterest = Module.GetCurrentInterestSnapshot();
	const auto Registry = Module.GetRegistry();
	const auto Shapes = Module.GetShapes();
	const auto* Runtime = Module.GetRuntime();
	if (!CurrentInterest || !AppliedInterestSnapshot || !AppliedInputRoot || !Registry || !Shapes || !Runtime ||
		CurrentInterest.Get() != AppliedInterestSnapshot.Get() || &GetViewInterest() != AppliedInterestSnapshot.Get() ||
		&GetInputRoot() != AppliedInputRoot.Get() || Module.GetWorldEpoch() != WorldEpoch) return false;

	const auto IsCurrentSlot = [&](const FVoxelFineShardKey& Key, const FFineShardSlot& Slot)
	{
		const auto& Input = Slot.Build.GetInput();
		const uint64 Revision = Runtime->GetChangeHierarchy().GetFineShardRevision(Key);
		return Input.WorldEpoch == WorldEpoch && Input.Incarnation != 0 && Input.Shard == Key &&
			Input.GeneratorIdentity == Module.GetManifest().BaseSampleHash && Input.RegistryRevision == Registry->Hash &&
			Input.ShapeRevision == Shapes->GetContentHash() && Input.DataRevision == Revision && Input.OverlayRevision == Revision;
	};
	const auto FindPresentationTransaction = [&](const FVoxelFineShardKey& Key, const FFineShardSlot& Slot) -> const FGuid*
	{
		const int32 AtomSide = Key.SideCells / VoxelBlock::Size;
		const FIntVector Local = InSection - Key.Min / VoxelBlock::Size;
		if (AtomSide <= 0 || Local.X < 0 || Local.Y < 0 || Local.Z < 0 ||
			Local.X >= AtomSide || Local.Y >= AtomSide || Local.Z >= AtomSide) return nullptr;
		const int32 AtomIndex = Local.X + AtomSide * (Local.Y + AtomSide * Local.Z);
		return AtomIndex < UE_ARRAY_COUNT(Slot.RenderTransactions) ? &Slot.RenderTransactions[AtomIndex] : nullptr;
	};
	const auto HasCurrentGeometry = [&](const FFineShardSlot& Slot)
	{
		const auto Evidence = Slot.Build.GetPreparedEvidence();
		return Slot.Build.IsMeshReady() && Evidence && Slot.RenderEvidence &&
			Slot.RenderEvidence->GeometryIdentity == Evidence->GeometryIdentity &&
			Module.IsOverlayVersionCurrent(Evidence->OverlayVersion);
	};
	const auto IsTerminalPresentation = [&](const FVoxelFineShardKey& Key, const FFineShardSlot& Slot)
	{
		if (!HasCurrentGeometry(Slot) ||
			(Slot.RenderAdmission != EVoxelTerrainResourceAdmission::CapacityUnachievable &&
			 Slot.RenderAdmission != EVoxelTerrainResourceAdmission::InvalidRequest)) return false;
		const FGuid* Transaction = FindPresentationTransaction(Key, Slot);
		// 其他 Atom 的失败不能抢在此 Atom 的在途呈现回执之前判定。
		return Transaction && (!Transaction->IsValid() || !Publisher->GetTerrainRenderer().IsTransactionPending(*Transaction));
	};

	if (GetInputRoot().FineWanted.Contains(InSection))
	{
		const FVoxelFineShardKey Key{InSection * VoxelBlock::Size, VoxelBlock::Size};
		const auto* Slot = FineShardSlots.Find(Key);
		if (!Slot || !IsCurrentSlot(Key, *Slot)) return false;
		// F0 是 Ready 门槛自身的必需几何；F1 画面可保留，但不能替代它的构建。
		if (!bInGeometryPrepared) return !Slot->Build.GetFailure().IsEmpty();
		if (bInPresented || !IsTerminalPresentation(Key, *Slot)) return false;
		for (int32 Side = 2 * VoxelBlock::Size; Side <= 64; Side *= 2)
		{
			FIntVector Min;
			if (!FVoxelFineSpatial::TrySnap(InSection * VoxelBlock::Size, Side, Min)) continue;
			const FVoxelFineShardKey Alternative{Min, Side};
			if (!CurrentInterest->FineShardDemands.Contains(Alternative)) continue;
			const auto* Other = FineShardSlots.Find(Alternative);
			if (!Other || !IsCurrentSlot(Alternative, *Other) || !HasCurrentGeometry(*Other)) continue;
			const FGuid* Transaction = FindPresentationTransaction(Alternative, *Other);
			if (Transaction && Transaction->IsValid() && Publisher->GetTerrainRenderer().IsTransactionPending(*Transaction)) return false;
		}
		return true;
	}

	bool bHasCandidate = false;
	for (int32 Side = VoxelBlock::Size; Side <= 64; Side *= 2)
	{
		FIntVector Min;
		if (!FVoxelFineSpatial::TrySnap(InSection * VoxelBlock::Size, Side, Min)) continue;
		const FVoxelFineShardKey Key{Min, Side};
		const auto* Demand = CurrentInterest->FineShardDemands.Find(Key);
		if (!Demand || Demand->bCollisionOnly) continue;
		bHasCandidate = true;
		const auto* Slot = FineShardSlots.Find(Key);
		if (!Slot || !IsCurrentSlot(Key, *Slot)) return false;
		if (!Slot->Build.IsMeshReady())
		{
			if (Slot->Build.GetFailure().IsEmpty()) return false;
			continue;
		}
		// 有仍可建立或呈现的当前候选时保留 Pending，不把旧候选的失败提升为终态。
		if (!bInGeometryPrepared || bInPresented || !IsTerminalPresentation(Key, *Slot)) return false;
	}
	return bHasCandidate;
}

bool FVoxelViewManager::IsLatestFinePresented(const FIntVector& InSection) const
{
	const auto* Actual = Publisher->GetTerrainRenderer().FindPresentedAtom(InSection);
#if !UE_BUILD_SHIPPING
	static double NextMissingFineDiagnostic = 0.0;
	if (!Actual && GetInputRoot().FineWanted.Contains(InSection) && FPlatformTime::Seconds() >= NextMissingFineDiagnostic)
	{
		NextMissingFineDiagnostic = FPlatformTime::Seconds() + 5.0;
		if (const auto* Slot = FineShardSlots.Find({InSection * VoxelBlock::Size, VoxelBlock::Size}))
		{
			const auto Geometry = Slot->Build.GetPreparedGeometry();
			UE_LOG(LogTemp, Display, TEXT("Missing Fine publication: section=%s admission=%d queue=%d band=%d prepared=%d complete=%d pieces=%d/%d batch=%d lease=%d atoms=%d transaction=%d pending=%d locked=%d"),
				*InSection.ToString(), int32(Slot->RenderAdmission), Slot->PresentationQueueIndex, Slot->PresentationQueueBand,
				Slot->bRenderPrepared, Slot->bPresentationComplete, Slot->RenderPieceCursor, Geometry ? Geometry->Pieces.Num() : 0,
				Slot->RenderBatchCursor, Slot->RenderLeaseCursor, Slot->RenderAtoms.Num(), Slot->RenderTransactions[0].IsValid(),
				Publisher->GetTerrainRenderer().IsTransactionPending(Slot->RenderTransactions[0]), Publisher->GetTerrainRenderer().IsLocked(InSection));
		}
	}
#endif
	return Actual && Actual->Stamp.WorldEpoch == WorldEpoch && IsFinePresentationCurrent(Actual->Evidence);
}

bool FVoxelViewManager::IsFinePresentationCurrent(const FVoxelFineOwnerEvidence& InEvidence) const
{
	if (InEvidence.Content.WorldEpoch != WorldEpoch || InEvidence.Content.SampleStepCells != 1 ||
		(InEvidence.Owner.Kind != EVoxelFineOwnerKind::F0 && InEvidence.Owner.Kind != EVoxelFineOwnerKind::F1Plus)) return false;
	const auto Geometry = StaticCastSharedPtr<const FVoxelFineShardEvidence>(InEvidence.GeometryLease);
	return Geometry && Module.IsOverlayVersionCurrent(Geometry->OverlayVersion) &&
		InEvidence.Content.GeneratorIdentity == Module.GetManifest().BaseSampleHash &&
		InEvidence.Content.RecipeRevision == Module.GetManifest().RecipeHash &&
		InEvidence.Content.RegistryRevision == Module.GetRegistry()->Hash &&
		InEvidence.Content.ShapeRevision == Module.GetShapes()->GetContentHash() &&
		Geometry->Attempt.Input.DataRevision == Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(Geometry->Attempt.Input.Shard);
}

TSharedPtr<const IVoxelTerrainPresentedSnapshot, ESPMode::ThreadSafe> FVoxelViewManager::CapturePresentedSnapshot() const
{
	return Publisher->GetTerrainRenderer().CapturePresentedSnapshot();
}
