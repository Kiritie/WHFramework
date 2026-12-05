#include "Voxel/Rendering/VoxelViewManager.h"

#include "Voxel/Streaming/VoxelInterestRuntime.h"
#include "Voxel/Chunks/VoxelSectionKey.h"

#include "Algo/BinarySearch.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "UObject/StrongObjectPtr.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Voxel/Components/VoxelMeshComponent.h"
#include "Voxel/Geometry/VoxelSectionMesher.h"
#include "Voxel/Generation/VoxelGenerationBinding.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"
#include "Voxel/Generation/VoxelGenerationPlanCache.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Network/VoxelNetworkTypes.h"
#include "Voxel/Network/VoxelRepresentationSync.h"
#include "Voxel/Network/VoxelGeometryWire.h"
#include "Voxel/Rendering/VoxelHeightfieldMesher.h"
#include "Voxel/Rendering/VoxelCoverage.h"
#include "Voxel/Rendering/VoxelMeshClipper.h"
#include "Voxel/Rendering/VoxelViewPublisher.h"
#include "Voxel/Rendering/VoxelTerrainRenderer.h"
#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/Rendering/VoxelMacroTerrain.h"
#include "Voxel/Rendering/VoxelMaterialSet.h"
#include "Voxel/Rendering/VoxelHeightfieldPageBuild.h"
#include "Voxel/Rendering/VoxelHeightfieldPageMesh.h"
#include "Voxel/Rendering/VoxelCoarseBuildStorage.h"
#include "Voxel/Rendering/VoxelCoarseFootprint.h"
#include "Voxel/Rendering/VoxelWaterView.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Runtime/VoxelFineOverlayRead.h"
#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Voxel/VoxelModule.h"

namespace
{
	TArray<FIntRect> CollectPartialCoarseColumns(const FVoxelTerrainSpatialKey& InKey, const VoxelCoarseFootprint::FDisks& InDisks)
	{
		TArray<FIntRect> Columns;
		if (VoxelCoarseFootprint::Classify(InKey, InDisks) != VoxelCoarseFootprint::EOwnership::Partial) return Columns;
		TArray<FBox> Spans;
		VoxelCoarseFootprint::Append(InKey, InDisks, true, Spans);
		Columns.Reserve(Spans.Num());
		for (const FBox& Span : Spans)
			Columns.Emplace(int32(Span.Min.X), int32(Span.Min.Y), int32(Span.Max.X), int32(Span.Max.Y));
		return Columns;
	}

	TArray<FIntRect> GetMacroSamplingColumns(const FVoxelTerrainSpatialKey& InKey, const FVoxelInterestSet& InInterest,
		const FVoxelViewSettings& InSettings)
	{
		VoxelCoarseFootprint::FDisks Disks[2];
		VoxelCoarseFootprint::Gather(InInterest, Disks);
		auto& MacroDisks = Disks[VoxelStreamingGeometry::CoarseStageIndex(EVoxelTerrainRepresentation::Macro)];
		if (VoxelCoarseFootprint::Classify(InKey, MacroDisks) != VoxelCoarseFootprint::EOwnership::Partial) return {};

		// 已接纳的远景边界页额外采样移动方向上的一个重排步长，供下一次接棒使用。
		// 页面选择和最终可见范围仍由已经提交的圆形视域决定。
		for (const auto& Pair : InInterest.Sources)
		{
			const auto& View = Pair.Value;
			const auto& Source = View.Source;
			if (!Source.bLocalView || Source.InitialLayoutCenter || Source.Purpose != EVoxelStreamingSourcePurpose::Observer) continue;
			const FVector Direction = Source.VelocityCellsPerSecond.GetSafeNormal2D();
			if (Direction.IsNearlyZero()) continue;
			const int32 Stage = VoxelStreamingGeometry::CoarseStageIndex(EVoxelTerrainRepresentation::Macro);
			auto Preview = VoxelCoarseFootprint::GetDisk(View, Stage);
			if (Preview.Radius <= 0) continue;
			const int32 Step = VoxelViewLod::ResolveReplanSteps(Source, InSettings, &View).Macro;
			Preview.Center.X = int32(FMath::Clamp<int64>(int64(Preview.Center.X) + FMath::RoundToInt64(Direction.X * Step), MIN_int32, MAX_int32));
			Preview.Center.Y = int32(FMath::Clamp<int64>(int64(Preview.Center.Y) + FMath::RoundToInt64(Direction.Y * Step), MIN_int32, MAX_int32));
			MacroDisks.AddUnique(Preview);
		}
		return CollectPartialCoarseColumns(InKey, MacroDisks);
	}

	template<typename TileDataType>
	void PreserveSampledCoarseColumns(const TileDataType* InPrevious, TArray<FIntRect>& InOutRequested)
	{
		if (!InPrevious || InOutRequested.IsEmpty()) return;
		if (InPrevious->UnsampledColumns.IsEmpty())
		{
			InOutRequested.Reset();
			return;
		}
		const FIntPoint Origin = InPrevious->GetBuildOrigin();
		for (const auto& Shard : InPrevious->SampledShards)
		{
			const FIntPoint Min = Origin + FIntPoint(Shard.LocalMinCells.X, Shard.LocalMinCells.Y);
			InOutRequested.Emplace(Min, Min + FIntPoint(Shard.CellCounts.X, Shard.CellCounts.Y) * InPrevious->Step);
		}
	}

	struct FScopedCoverageGateRead
	{
		bool& ReadScope;
		uint64& Revision;
		bool bPrevious;
		FScopedCoverageGateRead(bool& InReadScope, uint64& InRevision)
			: ReadScope(InReadScope), Revision(InRevision), bPrevious(InReadScope)
		{
			ReadScope = true;
			Revision |= uint64(1);
		}
		~FScopedCoverageGateRead()
		{
			ReadScope = bPrevious;
			// 保留Scope内扩展覆盖导致的状态版本变化，仅恢复临时读标记。
			Revision = (Revision & ~uint64(1)) | uint64(bPrevious);
		}
	};

	struct FGrantedCoverageApply
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> PreviousLease;
		TFunction<void(FVoxelTaskResult&&)> Apply;
		void* Context = nullptr;
		void (*BeforeApply)(void*, const FVoxelTaskResult&) = nullptr;

		void Consume(FVoxelTaskResult&& InResult) const
		{
			if (BeforeApply) BeforeApply(Context, InResult);
			Apply(MoveTemp(InResult));
		}
	};

	struct FDeferredGrantedCoverageApply
	{
		TSharedPtr<FGrantedCoverageApply, ESPMode::ThreadSafe> Apply;
		TSharedPtr<FVoxelTaskResult, ESPMode::ThreadSafe> Result;
		void operator()() const { Apply->Consume(MoveTemp(*Result)); }
	};

struct FRepresentationOverlayRead : IVoxelOverlaySource
{
	TSharedPtr<const FVoxelRemoteCoarseInput, ESPMode::ThreadSafe> Remote;
	TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry;
	FVoxelGenerationBounds RemoteBounds;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> FragmentLease;
	TArray<TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe>> Decoded;
	TOptional<FIntVector> LastRemoteSection;
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> FactResources;
	FVoxelGenerationConsumerKey FactConsumer;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
	TAtomic<bool> bWaitingFacts{false};
	TAtomic<uint64> FactCapacityVersion{0};
	uint64 BeforeFactBuild = 0;
	FVoxelFineOverlayRead Reader;
	TSharedPtr<FVoxelFineOverlayReadResult, ESPMode::ThreadSafe> Result;

	virtual bool VisitModifiedOverlays(const FVoxelGenerationBounds& Bounds,
		TFunctionRef<bool(const FIntVector&, const FVoxelOverlaySnapshot&)> Visit,
		FString& Error, const TAtomic<bool>* Cancel) const override
	{
		if (!Remote) return Result && Result->Snapshot->VisitModifiedOverlays(Bounds, Visit, Error, Cancel);
		if (Cancel && Cancel->Load()) { Error = TEXT("Canceled"); return false; }
		for (const auto& Part : Decoded)
			if (!Part->VisitModifiedOverlays(Bounds, Visit, Error, Cancel)) return false;
		Error.Reset();
		return true;
	}

#if WITH_DEV_AUTOMATION_TESTS
	virtual bool EnumerateModifiedSections(const FVoxelGenerationBounds& Bounds, TArray<FIntVector>& Keys,
		const TAtomic<bool>* Cancel) const override
	{
		Keys.Reset();
		FString Error;
		return VisitModifiedOverlays(Bounds, [&Keys](const FIntVector& Key, const FVoxelOverlaySnapshot&)
		{
			Keys.Add(Key);
			return true;
		}, Error, Cancel);
	}

	virtual bool ReadOverlay(const FIntVector& Key, FVoxelOverlaySnapshot& Out) const override
	{
		if (!Remote) return Result && Result->Snapshot->ReadOverlay(Key, Out);
		for (const auto& Part : Decoded)
			if (Part->ReadOverlay(Key, Out)) return true;
		return false;
	}
#endif

	void Begin()
	{
		bWaitingFacts.Store(false);
		BeforeFactBuild = FactResources->ReleaseVersionExcludingOwner(FactConsumer);
	}

	bool IsBlocked() const
	{
		if (!bWaitingFacts.Load()) return false;
		uint64 Version = 0;
		return !FactResources->TryGetReleaseVersionExcludingOwner(FactConsumer, Version) || Version <= FactCapacityVersion.Load();
	}

	bool DeferFacts(FVoxelTaskResult& OutTask)
	{
		if (OutTask.bCanceled || !OutTask.Error.StartsWith(TEXT("CapacityBlocked"))) return false;
		FactCapacityVersion.Store(BeforeFactBuild);
		bWaitingFacts.Store(true);
		OutTask.bSuccess = OutTask.bContinue = true;
		OutTask.Error.Reset();
		return true;
	}

	bool Advance(FVoxelTaskResult& OutTask, const TAtomic<bool>& InCancel)
	{
		bWaitingFacts.Store(false);
		if (Remote)
		{
			if (Decoded.Num() == Remote->Fragments.Num()) return true;
			const FVoxelGenerationRequiredSourceScope Sources(FactResources.Get(), this,
				[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
				{
					const auto& Read = *static_cast<const FRepresentationOverlayRead*>(Context);
					FVoxelGenerationRequiredSourceScope::VisitLease(Read.MetadataLease.Get(), Visit);
					FVoxelGenerationRequiredSourceScope::VisitLease(Read.FragmentLease.Get(), Visit);
					FVoxelGenerationRequiredSourceScope::VisitLease(Read.Remote->MetadataLease.Get(), Visit);
					for (const auto& Part : Read.Remote->Fragments) FVoxelGenerationRequiredSourceScope::VisitLease(Part.Data->Lease.Get(), Visit);
					for (const auto& Part : Read.Decoded) FVoxelGenerationRequiredSourceScope::VisitLease(Part->ResourceLease.Get(), Visit);
				}, &InCancel);
			if (!FragmentLease)
			{
				const uint64 Bytes = VoxelBoundedAllocation::ArrayBytes<TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe>>(Remote->Fragments.Num());
				FVoxelGenerationRequiredCapacity Required;
				if (!FVoxelGenerationRequiredSourceScope::Collect(*FactResources, nullptr, Required, OutTask.Error))
				{ OutTask.bCanceled = InCancel.Load(); return false; }
				const auto Admission = FactResources->TryAcquire(FactConsumer, EVoxelTerrainResourcePool::Input, Bytes, FragmentLease, 0,
					Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
				if (Admission != EVoxelTerrainResourceAdmission::Granted)
				{
					OutTask.Error = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ?
						TEXT("CapacityBlocked: remote overlay fragment table") : TEXT("Oversized: remote overlay fragment table");
					DeferFacts(OutTask);
					return false;
				}
				Decoded.Reserve(Remote->Fragments.Num());
			}
			const int32 Index = Decoded.Num();
			const auto& Part = Remote->Fragments[Index];
			TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe> Snapshot;
			if (!FVoxelRepresentationSync::DecodeSparsePart(Part.Data->Bytes, { Remote->Geometry, Part.RequestId, Remote->Revision },
				uint32(Index), RemoteBounds, *Registry, Snapshot, OutTask.Error, FactResources.ToSharedRef(), FactConsumer))
			{
				DeferFacts(OutTask);
				return false;
			}
			const auto Less = [](const FIntVector& A, const FIntVector& B)
			{
				if (A.X != B.X) return A.X < B.X;
				if (A.Y != B.Y) return A.Y < B.Y;
				return A.Z < B.Z;
			};
			if ((Index + 1 < Remote->Fragments.Num() && Snapshot->Num() != FVoxelRepresentationSync::SectionsPerPart) ||
				(Index && !Snapshot->Num()))
			{ OutTask.Error = TEXT("Incomplete sparse overlay partition"); return false; }
			TOptional<FIntVector> Largest;
			for (const auto& Entry : Snapshot->Sections)
			{
				if (LastRemoteSection && !Less(*LastRemoteSection, Entry.Key))
				{ OutTask.Error = TEXT("Sparse overlay fragments overlap"); return false; }
				if (!Largest || Less(*Largest, Entry.Key)) Largest = Entry.Key;
			}
			LastRemoteSection = Largest;
			Decoded.Add(MoveTemp(Snapshot));
			if (Decoded.Num() == Remote->Fragments.Num()) return true;
			OutTask.bSuccess = OutTask.bContinue = OutTask.bContinueImmediately = true;
			return false;
		}
		if (!Result)
		{
			bool bComplete = false;
			if (!Reader.Advance(1, InCancel, bComplete, OutTask.Error))
			{
				if (OutTask.Error.StartsWith(TEXT("CapacityBlocked")))
				{
					FactCapacityVersion.Store(BeforeFactBuild);
					bWaitingFacts.Store(true);
					OutTask.bSuccess = OutTask.bContinue = true;
					OutTask.Error.Reset();
				}
				return false;
			}
			if (!bComplete)
			{
				if (OutTask.Error.StartsWith(TEXT("CapacityBlocked")))
				{
					FactCapacityVersion.Store(BeforeFactBuild);
					bWaitingFacts.Store(true);
					OutTask.Error.Reset();
				}
				OutTask.bSuccess = true;
				OutTask.bContinue = true;
				OutTask.bContinueImmediately = !bWaitingFacts.Load() && OutTask.Error.IsEmpty() && !InCancel.Load();
				return false;
			}
			auto Taken = MetadataLease ? VoxelBoundedAllocation::MakeWorkerShared<FVoxelFineOverlayReadResult>(MetadataLease) :
				MakeShared<FVoxelFineOverlayReadResult, ESPMode::ThreadSafe>();
			if (!Reader.TakeResult(*Taken))
			{
				OutTask.Error = TEXT("表示构建无法取得完整Overlay读取结果");
				return false;
			}
			Result = MoveTemp(Taken);
		}
		OutTask.OverlayReadResult = Result;
		return true;
	}
};
	struct FHeightfieldMeshEstimate
	{
		bool bCounting = true;
		FVoxelHeightfieldPageMesh Counter;
		TSharedPtr<FVoxelSurfaceTileData, ESPMode::ThreadSafe> Surface;
		TSharedPtr<FVoxelWaterSurfaceTileData, ESPMode::ThreadSafe> Water;
		TSharedPtr<FVoxelMacroTileData, ESPMode::ThreadSafe> Macro;
		bool bCompacted = false;
	};
	constexpr int32 ViewSectionSide = VoxelBlock::Size;

	TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> RetainEnvironmentData(
		const FVoxelGenerationPipeline& Generator, const FVoxelGenerationBounds& Bounds)
	{
		const int64 Width = static_cast<int64>(Bounds.Max.X) - Bounds.Min.X;
		const int64 Height = static_cast<int64>(Bounds.Max.Y) - Bounds.Min.Y;
		return Generator.RetainHydrologyForPlanning(
			FIntPoint(static_cast<int32>(static_cast<int64>(Bounds.Min.X) + Width / 2),
				static_cast<int32>(static_cast<int64>(Bounds.Min.Y) + Height / 2)),
			static_cast<int32>((FMath::Max(Width, Height) + 1) / 2));
	}

	FVoxelGenerationConsumerKey MakeCoarseGenerationConsumer(const FVoxelTerrainGeometry& Geometry, const FVoxelTaskStamp& Stamp)
	{
		FIntVector Min, Max;
		if (!Geometry.Key.TryBounds(Geometry.WorldMinZ, Geometry.WorldMaxZ, Min, Max)) return {};
		return {EVoxelGenerationConsumerKind::Heightfield,
			Stamp.WorldEpoch, Stamp.OwnerId, Stamp.OwnerIncarnation, EVoxelGenerationSpatialKind::Bounds, Min, Max, Stamp.Token};
	}

	TSharedPtr<FVoxelCoarseBuildStorage, ESPMode::ThreadSafe> CreateCoarseBuildStorage(
		FVoxelTaskScheduler& Scheduler, FVoxelTaskRequest& Request,
		const FVoxelTerrainGeometry& Geometry, const uint64 InControllerBytes,
		const int32 InShardArrays = 2, const int32 InInitialShardArrays = 0)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewCoarseInputStorage);
		const FVoxelGenerationConsumerKey Consumer = MakeCoarseGenerationConsumer(Geometry, Request.Stamp);
		if (!Consumer.IsValid()) return nullptr;
		int32 InitialShardCount = 0;
		FString Error;
		if (InInitialShardArrays && !VoxelStreamingGeometry::CountShards(Geometry,
			Geometry.Key.IsColumn() ? 32 : 16, 4096, InitialShardCount, Error))
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::Oversized);
			return nullptr;
		}
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Metadata;
		const uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelCoarseBuildStorage>() + InControllerBytes +
			InShardArrays * VoxelBoundedAllocation::ArrayBytes<FVoxelTerrainBuildShard>(4096) +
			InInitialShardArrays * VoxelBoundedAllocation::ArrayBytes<FVoxelTerrainBuildShard>(InitialShardCount);
		if (!Scheduler.GetTerrainResources()->Acquire(Consumer, EVoxelTerrainResourcePool::Input, Bytes, Metadata))
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::InputMemory, Bytes);
			return nullptr;
		}
		const uint64 ResultBytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelTaskResult>() +
			VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionMeshResult>() +
			VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineOverlayReadResult>();
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResultInput;
		const auto ResultAdmission = Scheduler.GetTerrainResources()->TryAcquire(Consumer,
			EVoxelTerrainResourcePool::Input, ResultBytes, ResultInput, 0, Metadata->Bytes(), 1);
		if (ResultAdmission != EVoxelTerrainResourceAdmission::Granted)
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp,
				ResultAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked ? EVoxelTaskBlockReason::InputMemory :
				EVoxelTaskBlockReason::Oversized, ResultBytes);
			return nullptr;
		}
		auto Storage = VoxelBoundedAllocation::MakeWorkerShared<FVoxelCoarseBuildStorage>(Metadata,
			Scheduler.GetTerrainResources(), Consumer, Metadata, ResultInput);
		Request.GenerationConsumer = Consumer;
		Request.SetRequiredBindingInput(Request.GetRequiredBindingInputBytes() + Metadata->Bytes() + ResultInput->Bytes(),
			Request.GetRequiredBindingInputLeaseCount() + 2);
		{
			FString CallbackBindingError;
			if (!Request.BindGetBlockReason(Scheduler.GetTerrainResources(), (Request.GenerationConsumer.IsValid() ? Request.GenerationConsumer : Scheduler.GetControlConsumer()),
				[Storage] { return Storage->BlockReason(); }, CallbackBindingError))
			{
				Scheduler.ObserveDemand(Request.Kind, Request.Stamp,
					CallbackBindingError.StartsWith(TEXT("Oversized")) || CallbackBindingError.StartsWith(TEXT("CapacityUnachievable"))
						? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
				return nullptr;
			}
		}
		// 自有租约已占用唯一四账本；旧 Scheduler 计数只保留未迁移任务。
		Request.InputBytes = 0;
		Request.ReservedBytes = 1;
		return Storage;
	}

	bool AdmitCoarseCompletion(FVoxelTaskScheduler& Scheduler, FVoxelTaskRequest& Request,
		const TSharedPtr<FVoxelCoarseBuildStorage, ESPMode::ThreadSafe>& Storage)
	{
		const auto Admission = Storage->ReserveCompletion();
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp,
				Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? EVoxelTaskBlockReason::Memory :
				EVoxelTaskBlockReason::Oversized, Request.InputBytes, Storage->GeometryCapacityBytes);
			return false;
		}
		Request.SetRequiredBindingInput(Request.GetRequiredBindingInputBytes(),
			Request.GetRequiredBindingInputLeaseCount() + 1);
		return true;
	}

	TAutoConsoleVariable<int32> CVarVoxelDebugRepresentation(
		TEXT("wh.Voxel.DebugRepresentation"),
		1,
		TEXT("Logs voxel representation Wanted/Ready/SourceId/Visible state. 0=off, 1=summary, 2=nearby keys."),
		ECVF_Cheat);

	void AppendNonEmptyBatches(
		FVoxelSectionMeshResult& InOutTarget,
		FVoxelSectionMeshResult&& InSource)
	{
		for (FVoxelRenderBatch& Batch : InSource.Batches)
		{
			if (!Batch.Mesh.Vertices.IsEmpty() && !Batch.Mesh.Triangles.IsEmpty())
			{
				InOutTarget.Batches.Add(MoveTemp(Batch));
			}
		}
	}

}

FVoxelViewManager::FVoxelViewManager(
	UVoxelModule& InModule,
	FVoxelTaskScheduler& InScheduler,
	const uint64 InWorldEpoch)
	: Module(InModule),
	  Scheduler(InScheduler),
	  WorldEpoch(InWorldEpoch),
	  OriginalWorld(InModule.GetWorld()),
	  TerrainFrameBudget(InModule.GetTerrainFrameContext().GetPublishBudget())
{
	const auto SelectionConsumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, TaskOwnerId, TaskOwnerIncarnation, {}, 1);
	FineShardAdmissionSelection.BindResources(Scheduler.GetTerrainResources(), SelectionConsumer);
	FineShardPresentationSelection.BindResources(Scheduler.GetTerrainResources(), SelectionConsumer);
	for (int32 Stage = 0; Stage < 2; ++Stage)
	{
		AdmissionSelection[Stage].BindResources(Scheduler.GetTerrainResources(), SelectionConsumer);
	}
	BindCoverageIndexResources();
	Publisher = MakeUnique<FVoxelViewPublisher>(Module, Scheduler, WorldEpoch);
	Publisher->SetGeometryValidator([this](const FVoxelTaskStamp& Stamp)
	{
		return IsRepresentationStampCurrent(Stamp);
	});
	Publisher->SetRetainedGeometryOwnerValidator([this](const FVoxelTaskStamp& Stamp)
	{
		return Stamp.WorldEpoch == WorldEpoch && Stamp.OwnerId == TaskOwnerId &&
			Stamp.OwnerIncarnation == TaskOwnerIncarnation;
	});
	Publisher->SetCommitGate([this](const FVoxelPublishGroupKey& Key)
	{
		const FVoxelCoverageRect Rect = PublishGroupCoverageRect(Key);
		const bool bDefer = Rect.IsValid() && ShouldDeferCoverage(Rect);
		const uint64 Frame = Module.GetTerrainFrameContext().GetFrameCounter();
		++CommitGateQueryCount;
		if (CommitGateQueryFrame != Frame)
		{
			CommitGateQueryFrame = Frame;
			++CommitGateQueriedFrames;
		}
		if (bDefer)
		{
			++CommitGateClosedQueryCount;
			if (CommitGateClosedFrame != Frame)
			{
				CommitGateConsecutiveClosedFrames = CommitGateClosedFrame != MAX_uint64 && CommitGateClosedFrame + 1 == Frame ?
					CommitGateConsecutiveClosedFrames + 1 : 1;
				CommitGateClosedFrame = Frame;
				++CommitGateClosedFrames;
			}
		}
		return !bDefer;
	}, CoverageCommitGateRevision);
}

FVoxelViewManager::~FVoxelViewManager()
{
	Reset();
}

void FVoxelViewManager::Tick(
	const uint64 InInterestRevision,
	const TConstArrayView<FVector> InObservers)
{
	if (bStopRequested || Module.GetWorldState() == EVoxelWorldState::Closing) return;
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewManager);
	const double TickStart = FPlatformTime::Seconds();
	bTerrainFrameBudgetActive = true;
	FrameTimings = {};
	const bool bCoverageDrainThisTick = bCoverageDrainPending;
	LastServiceResourceAdmission = EVoxelTerrainResourceAdmission::None;
	AdvanceCoverageIndexRecovery(TerrainDeadline(0.03));
	{
		const double ApplyDeadline = TerrainDeadline(0.25);
		FDeferredCoverageCallback Callback;
		for (int32 Step = 0; Step < 32 && FPlatformTime::Seconds() < ApplyDeadline && DeferredCoverageCallbacks.Dequeue(Callback); ++Step)
		{
			const bool bBlocked = Callback.Bounds.IsValid() ? ShouldDeferCoverage(Callback.Bounds) : CoverageContinuation.IsValid();
			if (bBlocked) DeferredCoverageCallbacks.Enqueue(MoveTemp(Callback));
			else if (Callback.Work.IsValid())
			{
				while (!Callback.Work.IsComplete() && FPlatformTime::Seconds() < ApplyDeadline)
					Callback.Work.Resume();
				if (!Callback.Work.IsComplete()) DeferredCoverageCallbacks.Enqueue(MoveTemp(Callback));
			}
			else Callback.Apply();
		}
		for (int32 Step = 0; Step < 32 && !DeferredCoverageResults.IsEmpty() && FPlatformTime::Seconds() < ApplyDeadline; ++Step)
		{
			DeferredCoverageResultCursor %= DeferredCoverageResults.Num();
			const int32 Index = DeferredCoverageResultCursor++;
			if (ShouldDeferCoverage(DeferredCoverageResults[Index].Stamp)) continue;
			FVoxelTaskResult Result = MoveTemp(DeferredCoverageResults[Index]);
			DeferredCoverageResults.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			OnTask(MoveTemp(Result));
		}
	}
	Publisher->SetObservers(InObservers);
	const auto Run = [this](EVoxelPublishPhase Phase, auto&& Operation)
	{
		const double Start = FPlatformTime::Seconds();
		const uint8 Index = uint8(Phase);
		double& Estimate = ManagerPhaseEstimateMilliseconds[Index];
		const auto& Policy = Module.GetViewSettings().Budget;
		const double Floor = Policy.PublishOperationEstimateFloorMilliseconds;
		const double Ceiling = FMath::Min(double(Policy.PublishOperationEstimateCeilingMilliseconds), double(Policy.TerrainPublishMilliseconds) * 0.5);
		Estimate = FMath::Clamp(Estimate > 0.0 ? Estimate : Floor, Floor, Ceiling);
		const bool bCanYield = Phase == EVoxelPublishPhase::Admission || Phase == EVoxelPublishPhase::Prepare ||
			Phase == EVoxelPublishPhase::Retire || Phase == EVoxelPublishPhase::Plan;
		const double StartEstimate = bCanYield ? FMath::Min(Estimate, TerrainFrameBudget.RemainingMilliseconds(Start)) : Estimate;
		if (!TerrainFrameBudget.TryStart(Phase, Start, StartEstimate))
		{
			const uint64 Count = ++ManagerPhaseDeferrals[Index];
			if (Count == 60 || Count % 600 == 0)
				UE_LOG(LogTemp, Warning, TEXT("Voxel manager deferral: phase=%d consecutive=%llu estimateMs=%.3f"), Index, Count, Estimate);
			return false;
		}
		ManagerPhaseDeferrals[Index] = 0;
		Operation();
		const double End = FPlatformTime::Seconds();
		Estimate = FMath::Clamp(FMath::Lerp(Estimate, (End - Start) * 1000.0, 0.15), Floor, Ceiling);
		TerrainFrameBudget.Finish(Phase, Start, End);
		return true;
	};
	// 地形 GT 的发布、覆盖、准入、回收共用同一个期限；被推迟阶段保留队列/游标。
	// 有覆盖续算时，每轮给覆盖两次队首机会，其他阶段各一次；始终推进轮转游标。
	const bool bCoveragePriority = CoverageContinuation.IsValid() && !bCoverageDrainThisTick && AppliedInterestSnapshot.IsValid();
#if !UE_BUILD_SHIPPING
	const TCHAR* SlowestAdmission = TEXT("none");
	double SlowestAdmissionMilliseconds = 0.0;
#endif
	constexpr int32 WeightedPhases[] = {0, 1, 2, 3, 4, 2};
	const int32 SlotCount = bCoveragePriority ? UE_ARRAY_COUNT(WeightedPhases) : 5;
	NextManagerPhase %= SlotCount;
	const int32 FirstPhase = bCoveragePriority ? WeightedPhases[NextManagerPhase] : NextManagerPhase;
	NextManagerPhase = (NextManagerPhase + 1) % SlotCount;
	for (int32 Attempt = 0; Attempt < 5 && TerrainFrameBudget.RemainingMilliseconds(FPlatformTime::Seconds()) > 0.0; ++Attempt)
	{
		const int32 Phase = (FirstPhase + Attempt) % 5;
		const bool bCurrentInterest = AppliedInterestSnapshot.IsValid();
		if (Phase == 0 &&
			(InterestWorkspace || CommittedWorkspaceEvents || !AppliedInterestSnapshot ||
			Module.GetDesiredInterestSnapshot() != Module.GetCurrentInterestSnapshot() ||
			AppliedInterestRevision != Module.GetDesiredInterestSnapshot()->PublicationRevision))
			AdvanceInterestInputs(InInterestRevision, InObservers);
		else if (Phase == 0 && bTaskPrioritiesDirty)
			Run(EVoxelPublishPhase::Priority, [this, InObservers]
			{
				PriorityObservers = TArray<FVector>(InObservers);
				const auto Latest = Module.GetCurrentInterestSnapshot();
				if (Latest && AppliedInterestSnapshot && Latest->PublicationRevision == AppliedInterestSnapshot->PublicationRevision &&
					!PendingInterestSnapshot)
					AppliedInterestSnapshot = Latest;
				RebuildAdmissions(InObservers);
				UpdateTaskPriorities();
				Publisher->InvalidatePriorities();
				bTaskPrioritiesDirty = false;
			});
		else if (Phase == 1 && bCurrentInterest)
		{
			Run(EVoxelPublishPhase::Commit, [this] { Publisher->GetTerrainRenderer().AdvanceFramePublication(); });
			Run(EVoxelPublishPhase::Retire, [this]
			{
				const double Deadline = TerrainDeadline(0.1);
				AdvanceNativeFineRetirement(Deadline);
				Publisher->GetTerrainRenderer().AdvanceRetirement(
					[this](const FIntVector& Section) { OnPresentationReady(Section); }, Deadline);
			});
			const bool bAllowCommit = true;
			const double RemainingMilliseconds = TerrainFrameBudget.RemainingMilliseconds(FPlatformTime::Seconds());
			if (RemainingMilliseconds > 0.0)
			{
				// 发布保留自己的续跑状态，给本帧覆盖与准入留下同一预算内的服务机会。
				const bool bFullPublicationSlice = bCoverageDrainThisTick || FirstPhase == 1;
				const double PublicationMilliseconds = RemainingMilliseconds * (bFullPublicationSlice ? 1.0 : 0.5);
				Publisher->Tick(TerrainFrameBudget, bAllowCommit, TerrainDeadline(PublicationMilliseconds));
				if (bCoverageDrainThisTick)
				{
					bCoverageDrainPending = false;
				}
			}
			if (bAllowCommit)
			{
				for (const auto& Key : Publisher->TakeRetryOwners())
				{
					const FVoxelCoverageRect Rect = PublishGroupCoverageRect(Key);
					if (Rect.IsValid())
						MarkCoverageDirty(Rect);
					if (Key.Representation == 0)
					{
						MarkFinePageDirty({Key.Coordinate, Key.Level});
						bFinePresentationDirty = true;
					}
				}
			}
		}
		else if (Phase == 2 && bCurrentInterest && GetInputRoot().bInitialLayout &&
			(InitialLayoutContinuation.IsValid() || bInitialLayoutDirty))
			Run(EVoxelPublishPhase::Plan, [this]
			{
				const double SliceMilliseconds = FMath::Min(
					double(Module.GetViewSettings().Budget.TerrainPublishMilliseconds) * 0.25,
					TerrainFrameBudget.RemainingMilliseconds(FPlatformTime::Seconds()) * 0.5);
				AdvanceInitialLayout(TerrainDeadline(SliceMilliseconds));
			});
		else if (Phase == 2 && bCurrentInterest && !GetInputRoot().bInitialLayout && !bCoverageDrainThisTick &&
			(CoverageContinuation.IsValid() || bCoverageDirty))
			Run(EVoxelPublishPhase::Plan, [this, bCoveragePriority]
			{
				const double SliceMilliseconds = FMath::Min(
					double(Module.GetViewSettings().Budget.TerrainPublishMilliseconds) * (bCoveragePriority ? 0.5 : 0.25),
					TerrainFrameBudget.RemainingMilliseconds(FPlatformTime::Seconds()) * 0.5);
				AdvanceCoveragePlan(TerrainDeadline(SliceMilliseconds));
			});
		else if (Phase == 3 && bCurrentInterest)
		{
			const auto RunAdmission = [&, this](const TCHAR* Name, auto&& Operation)
			{
				const double Remaining = double(Module.GetViewSettings().Budget.AdmissionMilliseconds) -
					TerrainFrameBudget.GetTiming(EVoxelPublishPhase::Admission).Milliseconds;
				if (Remaining <= 0.0) return;
				const double Deadline = TerrainDeadline(Remaining);
				Run(EVoxelPublishPhase::Admission, [&]
				{
#if !UE_BUILD_SHIPPING
					const double Start = FPlatformTime::Seconds();
#endif
					Operation(Deadline);
#if !UE_BUILD_SHIPPING
					const double Milliseconds = (FPlatformTime::Seconds() - Start) * 1000.0;
					if (Milliseconds > SlowestAdmissionMilliseconds)
					{
						SlowestAdmission = Name;
						SlowestAdmissionMilliseconds = Milliseconds;
					}
#endif
				});
			};
			const int32 FirstService = NextAdmissionPhase;
			NextAdmissionPhase = (FirstService + 1) % 4;
			for (int32 Service = 0; Service < 4 && TerrainFrameBudget.RemainingMilliseconds(FPlatformTime::Seconds()) > 0.0; ++Service)
			{
				switch ((FirstService + Service) % 4)
				{
				case 0:
					Run(EVoxelPublishPhase::Prepare, [this]
					{
						// 已完成 Fine 页的转账、Atom 创建和上传共享本帧额度，随配置上限扩展。
						// 单次呈现微步仍受内部 0.25ms 量子约束，避免大页独占整个阶段。
						const bool bInitial = GetInputRoot().bInitialLayout;
						const double SliceMilliseconds = FMath::Max(0.25,
							double(Module.GetViewSettings().Budget.TerrainPublishMilliseconds) * (bInitial ? 0.25 : 0.125));
						const double Deadline = TerrainDeadline(SliceMilliseconds);
						FFinePresentationBatches Batches;
						for (int32 Step = 0; Step < 32 && FPlatformTime::Seconds() < Deadline; ++Step)
						{
							if (!PrepareFineShardPresentations(Deadline, &Batches)) break;
						}
						for (auto& Band : Batches.Lanes)
							for (auto& Batch : Band) FlushFinePresentations(Batch);
					});
					break;
				case 1:
					RunAdmission(TEXT("data"), [this](const double Deadline) { ProcessDataAdmissions(Deadline); });
					break;
				case 2:
					RunAdmission(TEXT("fineShard"), [this](const double Deadline) { ProcessFineShardAdmissions(Deadline); });
					break;
				case 3:
					RunAdmission(TEXT("mesh"), [this](const double Deadline) { ProcessAdmissions(Deadline); });
					break;
				}
			}
		}
		else if (Phase == 4 && bCurrentInterest &&
				 (RetirementContinuation.IsValid() || FPlatformTime::Seconds() >= NextRetireCheck))
			Run(EVoxelPublishPhase::Retire, [this]
			{
				CleanupRetiredRepresentations(FPlatformTime::Seconds());
				NextRetireCheck = FPlatformTime::Seconds();
			});
	}
	RefreshTerrainBuildStage();
	RefreshTerrainStatistics();
#if !UE_BUILD_SHIPPING
	if (TickStart >= NextInterestProgressLog)
	{
		const uint64 Frame = Module.GetTerrainFrameContext().GetFrameCounter();
		const uint64 ActivePassFrames = CoverageContinuation.IsValid() ? Frame - CoveragePassFirstFrame + 1 : 0;
		const uint64 ConsecutiveClosedFrames = CommitGateClosedFrame == Frame ? CommitGateConsecutiveClosedFrames : 0;
		UE_LOG(LogTemp, Display,
			TEXT("Voxel commit gate: queriedFrames=%llu closedFrames=%llu closedRatio=%.4f queries=%llu blockedQueries=%llu consecutiveClosedFrames=%llu activePassFrames=%llu passFrames=1:%llu 2-4:%llu 5-16:%llu 17+:%llu"),
			CommitGateQueriedFrames, CommitGateClosedFrames,
			CommitGateQueriedFrames ? double(CommitGateClosedFrames) / double(CommitGateQueriedFrames) : 0.0,
			CommitGateQueryCount, CommitGateClosedQueryCount, ConsecutiveClosedFrames, ActivePassFrames,
			CoveragePassFrameBuckets[0], CoveragePassFrameBuckets[1], CoveragePassFrameBuckets[2], CoveragePassFrameBuckets[3]);
		const auto DesiredInterest = Module.GetDesiredInterestSnapshot();
		const auto CurrentInterest = Module.GetCurrentInterestSnapshot();
		const auto& RenderInterest = GetViewInterest();
		UE_LOG(LogTemp, Display,
			TEXT("Voxel publication input progress: interestRevision=%llu desiredPublication=%llu currentPublication=%llu appliedPublication=%llu pendingPublication=%llu workspaceActive=%d workspacePhase=%d workspaceCursor=%d hierarchyWaiting=%d eventsActive=%d eventsPhase=%d eventsCursor=%d fine=%d admissions=%d geometry=%d"),
			InInterestRevision, DesiredInterest ? DesiredInterest->PublicationRevision : 0,
			CurrentInterest ? CurrentInterest->PublicationRevision : 0, AppliedInterestRevision, PendingInterestRevision,
			InterestWorkspace.IsValid(), InterestWorkspace ? InterestWorkspace->Phase : -1,
			InterestWorkspace ? InterestWorkspace->Cursor : -1, InterestWorkspace && InterestWorkspace->bWaitingHierarchyCapacity,
			CommittedWorkspaceEvents.IsValid(), CommittedWorkspaceEvents ? CommittedWorkspaceEvents->Phase : -1,
			CommittedWorkspaceEvents ? CommittedWorkspaceEvents->Cursor : -1, GetInputRoot().FineWanted.Num(), Admissions.Num(),
			RenderInterest.Geometry.Num());
		for (const auto& Pair : RenderInterest.Sources)
		{
			const auto& Render = Pair.Value;
			if (!Render.Source.bLocalView || !Render.bHasStageCenters ||
				Render.Source.Purpose != EVoxelStreamingSourcePurpose::Observer ||
				!Render.Source.Has(EVoxelStreamingCapability::WorldVisual)) continue;
			const auto* Desired = DesiredInterest ? DesiredInterest->Sources.Find(Pair.Key) : nullptr;
			if (!Desired || !Desired->bHasStageCenters) continue;
			const FIntVector Center = Desired->Source.GetLayoutCenter();
			UE_LOG(LogTemp, Display,
				TEXT("Voxel coarse view centers: desiredPublication=%llu appliedPublication=%llu source=(%d,%d) desiredMiddle=(%d,%d) desiredMacro=(%d,%d) renderMiddle=(%d,%d) renderMacro=(%d,%d)"),
				DesiredInterest->PublicationRevision, AppliedInterestRevision, Center.X, Center.Y,
				Desired->StageCenters[0].X, Desired->StageCenters[0].Y, Desired->StageCenters[1].X, Desired->StageCenters[1].Y,
				Render.StageCenters[0].X, Render.StageCenters[0].Y, Render.StageCenters[1].X, Render.StageCenters[1].Y);
		}
		NextInterestProgressLog = TickStart + 5.0;
		LogRepresentationState(InObservers);
		const auto& Accepted = GetViewInterest();
		UE_LOG(LogTemp, Display, TEXT("Voxel publication admission inputs: priorities=%d first=%d lanes=%d/%d/%d/%d admissionMs=%.6f"),
			AdmissionPriorities.Num(), AdmissionPriorities.IsEmpty() ? -1 : AdmissionPriorities[0],
			Accepted.AdmissionLanes[0].Num(), Accepted.AdmissionLanes[1].Num(), Accepted.AdmissionLanes[2].Num(), Accepted.AdmissionLanes[3].Num(),
			Module.GetViewSettings().Budget.AdmissionMilliseconds);
		UE_LOG(LogTemp, Display, TEXT("Voxel Fine admission scan: total=%d scanned=%llu attempts=%llu eventAttempts=%llu readyQueue=%d capacityQueue=%d cursor=%d/%d remaining=%d/%d pendingNew=%d/%d"),
			Accepted.PublicationInputs ? Accepted.PublicationInputs->FineShards.Num() : 0,
			FineShardAdmissionScans, FineShardAdmissionAttempts, FineShardReadyAttempts, FineShardReadyCount, FineShardWorkQueues[0].Slots.Num(),
			CriticalFineShardAdmissions.ScanCursor, BackgroundFineShardAdmissions.ScanCursor,
			CriticalFineShardAdmissions.Remaining, BackgroundFineShardAdmissions.Remaining,
			CriticalFineShardAdmissions.Pending.Num(), BackgroundFineShardAdmissions.Pending.Num());
	}
#endif
	FrameTimings.PublishPrepareMilliseconds = TerrainFrameBudget.GetTiming(EVoxelPublishPhase::Prepare).Milliseconds;
	FrameTimings.PublishCommitMilliseconds = TerrainFrameBudget.GetTiming(EVoxelPublishPhase::Commit).Milliseconds;
	FrameTimings.PublishPlanMilliseconds = TerrainFrameBudget.GetTiming(EVoxelPublishPhase::Plan).Milliseconds;
	FrameTimings.PublishPriorityMilliseconds = TerrainFrameBudget.GetTiming(EVoxelPublishPhase::Priority).Milliseconds;
	FrameTimings.AdmissionMilliseconds = TerrainFrameBudget.GetTiming(EVoxelPublishPhase::Admission).Milliseconds;
	FrameTimings.RetireMilliseconds = TerrainFrameBudget.GetTiming(EVoxelPublishPhase::Retire).Milliseconds;
	FrameTimings.PublishMaximumOperationMilliseconds = 0.0;
	for (int32 Phase = 1; Phase < static_cast<int32>(EVoxelPublishPhase::Count); ++Phase)
		FrameTimings.PublishMaximumOperationMilliseconds = FMath::Max(FrameTimings.PublishMaximumOperationMilliseconds,
			TerrainFrameBudget.GetTiming(static_cast<EVoxelPublishPhase>(Phase)).MaximumOperationMilliseconds);
	FrameTimings.PublishTotalMilliseconds = TerrainFrameBudget.TotalMilliseconds(FPlatformTime::Seconds());
	FrameTimings.bPublishBudgetOverrun = TerrainFrameBudget.HasOverrun(FPlatformTime::Seconds());
	bTerrainFrameBudgetActive = false;
#if !UE_BUILD_SHIPPING
	if (FrameTimings.bPublishBudgetOverrun && FPlatformTime::Seconds() >= NextBudgetLog)
	{
		UE_LOG(LogTemp, Display, TEXT("Voxel terrain budget overrun: totalMs=%.3f maximumOperationMs=%.3f budgetMs=%.3f planMs=%.3f admissionMs=%.3f slowestAdmission=%s slowestAdmissionMs=%.3f prepareMs=%.3f commitMs=%.3f retireMs=%.3f workers=%d invalidTiming=%d overloaded=%d"),
			FrameTimings.PublishTotalMilliseconds, FrameTimings.PublishMaximumOperationMilliseconds, Module.GetTerrainFrameContext().GetAllocation().TotalMilliseconds,
			FrameTimings.PublishPlanMilliseconds, FrameTimings.AdmissionMilliseconds, SlowestAdmission, SlowestAdmissionMilliseconds,
			FrameTimings.PublishPrepareMilliseconds,
			FrameTimings.PublishCommitMilliseconds, FrameTimings.RetireMilliseconds,
			Module.GetTerrainFrameContext().GetAllocation().MaximumWorkers,
			Module.GetTerrainFrameContext().GetAllocation().bInvalidTiming,
			Module.GetTerrainFrameContext().GetAllocation().bBaseFrameOverloaded);
		NextBudgetLog = FPlatformTime::Seconds() + 5.0;
	}
#endif
}

void FVoxelViewManager::AdvanceCoveragePlan(const double InDeadline)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewCoveragePlan);
	if (bCoverageDrainPending || FPlatformTime::Seconds() >= InDeadline)
	{
		return;
	}
	const double Start = FPlatformTime::Seconds();
	if (!CoverageContinuation.IsValid())
	{
		CoveragePassFirstFrame = Module.GetTerrainFrameContext().GetFrameCounter();
		bActiveCoverageFull = bCoverageDirtyFull;
		bCoverageDirtyFull = false;
		const int32 Count = bActiveCoverageFull ? 0 : FMath::Min(DirtyCoverageRects.Num(), 1);
		ActiveDirtyCoverageRects.Append(DirtyCoverageRects.GetData(), Count);
		DirtyCoverageRects.RemoveAt(0, Count, EAllowShrinking::No);
		bCoverageDirty = !DirtyCoverageRects.IsEmpty();
		CoverageInterestSnapshot = AppliedInterestSnapshot ? AppliedInterestSnapshot : Module.GetCurrentInterestSnapshot();
		CoverageInputRoot = AppliedInputRoot;
		CoverageStartedSeconds = Start;
		if (bActiveCoverageFull)
		{
			ActiveCoveragePublishGroups = MoveTemp(OpenPublishGroups);
		}
		CoverageContinuation = ResolveCoverageVisibilitySteps();
		InvalidateCoverageCommitGate();
	}
	{
		FScopedCoverageGateRead ReadScope(bCoverageReadScope, CoverageCommitGateRevision);
		while (!CoverageContinuation.IsComplete() && FPlatformTime::Seconds() < InDeadline)
		{
			CoverageContinuation.Resume();
			++CoverageMicrosteps;
		}
	}
	if (CoverageContinuation.IsComplete())
	{
		const uint64 Frames = Module.GetTerrainFrameContext().GetFrameCounter() - CoveragePassFirstFrame + 1;
		const int32 Bucket = Frames <= 1 ? 0 : Frames <= 4 ? 1 : Frames <= 16 ? 2 : 3;
		++CoveragePassFrameBuckets[Bucket];
		CoverageContinuation.Reset();
		CoverageInterestSnapshot.Reset();
		ReleaseInputRoot(CoverageInputRoot);
		ActiveDirtyCoverageRects.Reset();
		bActiveCoverageFull = true;
		for (const FVoxelCoverageRect& Rect : FailedPublishCoverageRects)
			MarkCoverageDirty(Rect);
		FailedPublishCoverageRects.Reset();
		// 下一次完整 Tick 先消费已提交覆盖快照，不等待所有组或渲染回执清空。
		bCoverageDrainPending = true;
		InvalidateCoverageCommitGate();
	}
	LastCoverageMilliseconds = (FPlatformTime::Seconds() - Start) * 1000.0;
	FrameTimings.CoverageMilliseconds += LastCoverageMilliseconds;
}

bool FVoxelViewManager::IsAdmissionDataReady(const FVoxelViewAdmission& InAdmission, const bool bIncludePending) const
{
	if (InAdmission.Kind == EVoxelViewAdmissionKind::Fine)
	{
		const FVoxelSection* Section = Module.GetRuntime()->FindSection(InAdmission.FineKey);
		return Section && Section->Status == EVoxelSectionStatus::DataReady;
	}
	if (IsAdmissionMeshReady(InAdmission)) return true;
	FVoxelTaskKey Key;
	Key.Stamp.WorldEpoch = WorldEpoch;
	EVoxelTaskKind MeshKind = EVoxelTaskKind::None;
	const FVoxelChangeHierarchy& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
	switch (InAdmission.Kind)
	{
	case EVoxelViewAdmissionKind::Surface:
		Key.Kind = EVoxelTaskKind::GenerateSurface;
		MeshKind = EVoxelTaskKind::BuildSurface;
		Key.Stamp.SurfaceKey = InAdmission.SurfaceKey;
		Key.Stamp.Revision = Hierarchy.GetSurfaceRevision(InAdmission.SurfaceKey);
		if (const auto* Geometry = GetViewInterest().FindGeometry(InAdmission.SurfaceKey))
		{
			Key.Stamp = MakeRepresentationStamp(*Geometry, Key.Stamp.Revision);
		}
		else
		{
			return false;
		}
		break;
	case EVoxelViewAdmissionKind::Macro:
		Key.Kind = EVoxelTaskKind::GenerateMacro;
		MeshKind = EVoxelTaskKind::BuildMacro;
		Key.Stamp.MacroKey = InAdmission.MacroKey;
		Key.Stamp.Revision = Hierarchy.GetMacroRevision(InAdmission.MacroKey);
		if (const auto* Geometry = GetViewInterest().FindGeometry(InAdmission.MacroKey))
		{
			Key.Stamp = MakeRepresentationStamp(*Geometry, Key.Stamp.Revision);
		}
		else
		{
			return false;
		}
		break;
	default:
		return false;
	}
	return PreparedData.Contains(Key) || HasDeferredRepresentation(Key.Stamp) || Scheduler.Has(Key.Stamp, MeshKind) ||
		(bIncludePending && Scheduler.Has(Key.Stamp, Key.Kind));
}

void FVoxelViewManager::ProcessDataAdmissions(const double InDeadline)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewDataAdmissions);
	ProcessServiceAdmissions(true, InDeadline);
}

void FVoxelViewManager::RecordServiceResourceAdmission(const EVoxelTerrainResourceAdmission InAdmission)
{
	if (LastServiceResourceAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ||
		LastServiceResourceAdmission == EVoxelTerrainResourceAdmission::InvalidRequest) return;
	if (InAdmission != EVoxelTerrainResourceAdmission::Granted || LastServiceResourceAdmission == EVoxelTerrainResourceAdmission::None)
		LastServiceResourceAdmission = InAdmission;
}

void FVoxelViewManager::EnumerateServiceResourceSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
{
	const auto Resources = Scheduler.GetTerrainResources();
	const auto Visit = [&Resources, InVisit](const FVoxelTerrainResourceLease* Lease)
	{
		if (Lease && Lease->IsOwnedBy(*Resources)) FVoxelGenerationRequiredSourceScope::VisitLease(Lease, InVisit);
	};
	for (int32 Stage = 0; Stage < 2; ++Stage)
	{
		Visit(AdmissionAgeLeases[Stage].Get());
		Visit(AdmissionSelection[Stage].GetResourceLease());
	}
	Visit(AppliedInputRoot ? AppliedInputRoot->ResourceLease.Get() : nullptr);
	const auto& Interest = GetViewInterest();
	for (const auto& Lease : Interest.CoarsePlanLeases) Visit(Lease.Get());
	Visit(Interest.DemandLease.Get());
	Visit(Interest.CompositionLease.Get());
	Visit(Interest.CopyLease.Get());
	Visit(Interest.FinalizationLease.Get());
	Visit(Interest.CoarseCompositionLease.Get());
}

bool FVoxelViewManager::ReserveServiceAdmissionAges(const int32 InStage, const int32 InCount)
{
	auto& Ages = AdmissionAges[InStage];
	auto& Lease = AdmissionAgeLeases[InStage];
	using FElement = TPair<FVoxelTaskKey, FAdmissionServiceAge>;
	if (InCount < 0)
	{
		RecordServiceResourceAdmission(EVoxelTerrainResourceAdmission::CapacityUnachievable);
		return false;
	}
	if (VoxelGenerationAllocation::Private::SetCanReserve<FElement>(Ages, InCount)) return true;
	const auto Resources = Scheduler.GetTerrainResources();
	const auto Consumer = GetServiceControlConsumer();
	const uint64 BeforeAdmission = Resources->ReleaseVersionExcludingOwner(Consumer);
	if (bAdmissionAgeCapacityWaiting[InStage] && BeforeAdmission <= AdmissionAgeCapacityVersions[InStage])
	{
		RecordServiceResourceAdmission(EVoxelTerrainResourceAdmission::CapacityBlocked);
		return false;
	}
	const int64 CapacityWide = FMath::Max<int64>(8, FMath::Max<int64>(InCount, int64(AdmissionAgeCapacities[InStage]) * 2));
	if (CapacityWide > MAX_int32)
	{
		RecordServiceResourceAdmission(EVoxelTerrainResourceAdmission::CapacityUnachievable);
		UE_LOG(LogTemp, Error, TEXT("CapacityUnachievable: terrain admission age count"));
		return false;
	}
	const int32 Capacity = int32(CapacityWide);
	const uint64 OldBytes = VoxelGenerationAllocation::AllocatedBytes(Ages);
	const uint64 NewBytes = VoxelGenerationAllocation::Private::SetReserveBytes<FElement>(Ages, Capacity);
	FVoxelGenerationRequiredCapacity Required;
	FString Error;
	if (NewBytes > MAX_uint64 - OldBytes ||
		!FVoxelGenerationRequiredSourceScope::Collect(*Resources, Lease.Get(), Required, Error))
	{
		RecordServiceResourceAdmission(EVoxelTerrainResourceAdmission::CapacityUnachievable);
		UE_LOG(LogTemp, Error, TEXT("CapacityUnachievable: terrain admission age peak %s"), *Error);
		return false;
	}
	const auto Admission = Lease ? Lease->TryResize(OldBytes + NewBytes, Required.Bytes[0], Required.LeaseCount) :
		Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input, OldBytes + NewBytes, Lease, 0, Required.Bytes[0], Required.LeaseCount);
	RecordServiceResourceAdmission(Admission);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		bAdmissionAgeCapacityWaiting[InStage] = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked;
		AdmissionAgeCapacityVersions[InStage] = BeforeAdmission;
		if (Admission != EVoxelTerrainResourceAdmission::CapacityBlocked)
			UE_LOG(LogTemp, Error, TEXT("Terrain admission age rejected: stage=%d admission=%d"), InStage, int32(Admission));
		return false;
	}
	Ages.Reserve(Capacity);
	const uint64 ActualBytes = VoxelGenerationAllocation::AllocatedBytes(Ages);
	check(ActualBytes <= NewBytes);
	const auto Settled = Lease->TryResize(ActualBytes);
	check(Settled == EVoxelTerrainResourceAdmission::Granted);
	AdmissionAgeCapacities[InStage] = Capacity;
	bAdmissionAgeCapacityWaiting[InStage] = false;
	return true;
}

bool FVoxelViewManager::IsServiceAdmissionIdentityCurrent(const FVoxelTaskKey& InIdentity) const
{
	if (InIdentity.Stamp.WorldEpoch != WorldEpoch) return false;
	FVoxelViewAdmission Admission;
	const auto& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
	uint64 Revision = 0;
	const FVoxelTerrainGeometry* Geometry = nullptr;
	switch (InIdentity.Kind)
	{
	case EVoxelTaskKind::BuildFineMesh:
	{
		Admission.Kind = EVoxelViewAdmissionKind::Fine;
		Admission.FineKey = InIdentity.Stamp.Section;
		const auto* Section = Module.GetRuntime()->FindSection(Admission.FineKey);
		if (!GetInputRoot().FineWanted.Contains(Admission.FineKey) || !Section || Section->Status != EVoxelSectionStatus::DataReady ||
			Section->Stamp.Token != InIdentity.Stamp.Token || Section->CommittedRevision != InIdentity.Stamp.Revision) return false;
		break;
	}
	case EVoxelTaskKind::GenerateSurface:
	case EVoxelTaskKind::BuildSurface:
		Admission.Kind = EVoxelViewAdmissionKind::Surface;
		Admission.SurfaceKey = InIdentity.Stamp.SurfaceKey;
		if (!GetInputRoot().SurfaceWanted.Contains(Admission.SurfaceKey)) return false;
		Geometry = GetViewInterest().FindGeometry(Admission.SurfaceKey);
		Revision = Hierarchy.GetSurfaceRevision(Admission.SurfaceKey);
		break;
	case EVoxelTaskKind::GenerateMacro:
	case EVoxelTaskKind::BuildMacro:
		Admission.Kind = EVoxelViewAdmissionKind::Macro;
		Admission.MacroKey = InIdentity.Stamp.MacroKey;
		if (!GetInputRoot().MacroWanted.Contains(Admission.MacroKey)) return false;
		Geometry = GetViewInterest().FindGeometry(Admission.MacroKey);
		Revision = Hierarchy.GetMacroRevision(Admission.MacroKey);
		break;
	default:
		return false;
	}
	if (Admission.Kind != EVoxelViewAdmissionKind::Fine &&
		(!Geometry || !IsRepresentationStampCurrent(InIdentity.Stamp) || *Geometry != InIdentity.Stamp.GeometryIdentity ||
			(Module.IsAuthority() ? Revision != InIdentity.Stamp.Revision : Revision > InIdentity.Stamp.Revision))) return false;
	const bool bDataOnly = InIdentity.Kind == EVoxelTaskKind::GenerateSurface || InIdentity.Kind == EVoxelTaskKind::GenerateMacro;
	return !IsAdmissionTerminalFailure(Admission) && !(bDataOnly ? IsAdmissionDataReady(Admission, true) : IsAdmissionMeshReady(Admission));
}

void FVoxelViewManager::PruneServiceAdmissionAges(const int32 InStage, const double InDeadline)
{
	auto& Ages = AdmissionAges[InStage];
	int32& Cursor = AdmissionAgeCleanupCursors[InStage];
	for (int32 Step = 0; Step < 32 && !Ages.IsEmpty() && FPlatformTime::Seconds() < InDeadline; ++Step)
	{
		Cursor %= Ages.GetMaxIndex();
		const FSetElementId Id = FSetElementId::FromInteger(Cursor++);
		if (!Ages.IsValidId(Id)) continue;
		const FVoxelTaskKey Identity = Ages.Get(Id).Key;
		if (!IsServiceAdmissionIdentityCurrent(Identity)) Ages.Remove(Identity);
	}
	if (Ages.IsEmpty())
	{
		const bool bRetiredStorage = AdmissionAgeLeases[InStage].IsValid();
		Ages.Empty();
		AdmissionAgeLeases[InStage].Reset();
		AdmissionAgeCapacities[InStage] = 0;
		Cursor = 0;
		if (bRetiredStorage)
		{
			bAdmissionAgeCapacityWaiting[InStage] = false;
			bServiceSelectionCapacityWaiting[InStage] = false;
		}
	}
}

void FVoxelViewManager::ProcessServiceAdmissions(const bool bInDataOnly, const double InDeadline)
{
	const auto& Interest = GetViewInterest();
	const auto& Policy = Module.GetViewSettings();
	const int32 Stage = bInDataOnly ? 0 : 1;
	const int32 Limits[] = {bInDataOnly ? 0 : Policy.Budget.FineAdmissionPerFrame,
		0,
		bInDataOnly ? Policy.Budget.DataAdmissionPerFrame : Policy.Budget.SurfaceAdmissionPerFrame,
		bInDataOnly ? Policy.Budget.DataAdmissionPerFrame : Policy.Budget.MacroAdmissionPerFrame};
	int32 Submitted[4] = {};
	int32 Scanned[4] = {};
	int32 Eligible[4] = {};
	int32 Attempted[4] = {};
	const bool bReportProgress = FPlatformTime::Seconds() >= NextInterestProgressLog;
	ON_SCOPE_EXIT
	{
		if (bReportProgress)
		{
			UE_LOG(LogTemp, Display, TEXT("Voxel service admission scan: dataOnly=%d scanned=%d/%d/%d/%d eligible=%d/%d/%d/%d attempted=%d/%d/%d/%d submitted=%d/%d/%d/%d"),
				bInDataOnly, Scanned[0], Scanned[1], Scanned[2], Scanned[3],
				Eligible[0], Eligible[1], Eligible[2], Eligible[3],
				Attempted[0], Attempted[1], Attempted[2], Attempted[3],
				Submitted[0], Submitted[1], Submitted[2], Submitted[3]);
		}
	};
	const double Deadline = FMath::Min(InDeadline, TerrainDeadline(Policy.Budget.AdmissionMilliseconds));
	const double StartedScanning = FPlatformTime::Seconds();
	if (StartedScanning >= Deadline) return;
	const double ScanDeadline = StartedScanning + (Deadline - StartedScanning) * 0.5;
	PruneServiceAdmissionAges(Stage, ScanDeadline);
	const auto Resources = Scheduler.GetTerrainResources();
	FVoxelGenerationRequiredSourceScope Sources(&Resources.Get(), this,
		[](const void* Context, FVoxelGenerationRequiredSourceScope::FVisit Visit)
		{
			static_cast<const FVoxelViewManager*>(Context)->EnumerateServiceResourceSources(Visit);
		});
	TArray<FVoxelTerrainServiceCandidate, TInlineAllocator<128>> Candidates;
	TArray<FVoxelTaskKey, TInlineAllocator<128>> Identities;
	TArray<int32, TInlineAllocator<128>> CandidateAdmissions;
	const int32 MinimumKind = bInDataOnly ? 1 : 0;
	const int32 KindCount = 4 - MinimumKind;
	const int32 FirstKind = MinimumKind + ServiceAdmissionKinds[Stage];
	ServiceAdmissionKinds[Stage] = (ServiceAdmissionKinds[Stage] + 1) % KindCount;
	for (int32 Offset = 0; Offset < KindCount && FPlatformTime::Seconds() < ScanDeadline; ++Offset)
	{
		const int32 Kind = MinimumKind + (FirstKind - MinimumKind + Offset) % KindCount;
		const auto& Lane = Interest.AdmissionLanes[Kind];
		int32& Scan = ServiceAdmissionScans[Stage][Kind];
		const int32 ScanCount = FMath::Min(32, Lane.Num());
		int32 FirstCandidate = INDEX_NONE;
		for (int32 Attempt = 0; Attempt < ScanCount && FPlatformTime::Seconds() < ScanDeadline; ++Attempt)
		{
			Scan %= Lane.Num();
			const int32 LaneIndex = Scan;
			const int32 Index = Lane[Scan++];
			++Scanned[Kind];
			const auto& Admission = Admissions[Index];
			FVoxelTaskKey Identity;
			const FVoxelTerrainGeometry* Geometry = nullptr;
			const auto& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
			uint64 Revision = 0;
			switch (Admission.Kind)
			{
			case EVoxelViewAdmissionKind::Fine:
			{
				const FVoxelSection* Section = Module.GetRuntime()->FindSection(Admission.FineKey);
				if (!Section || Section->Status != EVoxelSectionStatus::DataReady) continue;
				Identity.Kind = EVoxelTaskKind::BuildFineMesh;
				Identity.Stamp.WorldEpoch = WorldEpoch;
				Identity.Stamp.Section = Admission.FineKey;
				Identity.Stamp.Token = Section->Stamp.Token;
				Identity.Stamp.Revision = Section->CommittedRevision;
				break;
			}
			case EVoxelViewAdmissionKind::Surface:
				Identity.Kind = bInDataOnly ? EVoxelTaskKind::GenerateSurface : EVoxelTaskKind::BuildSurface;
				Geometry = Interest.FindGeometry(Admission.SurfaceKey);
				Revision = Hierarchy.GetSurfaceRevision(Admission.SurfaceKey);
				break;
			case EVoxelViewAdmissionKind::Macro:
				Identity.Kind = bInDataOnly ? EVoxelTaskKind::GenerateMacro : EVoxelTaskKind::BuildMacro;
				Geometry = Interest.FindGeometry(Admission.MacroKey);
				Revision = Hierarchy.GetMacroRevision(Admission.MacroKey);
				break;
			default:
				continue;
			}
			if (Geometry) Identity.Stamp = MakeRepresentationStamp(*Geometry, Revision);
			else if (Admission.Kind != EVoxelViewAdmissionKind::Fine) continue;
			const bool bReady = bInDataOnly ? IsAdmissionDataReady(Admission, true) : IsAdmissionMeshReady(Admission);
			if (bReady || IsAdmissionTerminalFailure(Admission))
			{
				AdmissionAges[Stage].Remove(Identity);
				if (!Scheduler.Has(Identity.Stamp, Identity.Kind) && !HasDeferredRepresentation(Identity.Stamp))
				{
					if (bReady) Scheduler.CancelTask(Identity.Kind, Identity.Stamp);
					if (bInDataOnly && PreparedEnvironmentRetentions.Remove(Identity) > 0)
						Module.ReleaseGenerationFacts(MakeCoarseGenerationConsumer(Identity.Stamp.GeometryIdentity, Identity.Stamp));
				}
				continue;
			}
			if (Scheduler.Has(Identity.Stamp, Identity.Kind) || HasDeferredRepresentation(Identity.Stamp) || Limits[Kind] <= 0) continue;
			if (!bInDataOnly && Geometry && Module.IsAuthority())
			{
				const EVoxelTaskKind DataKind = Admission.Kind == EVoxelViewAdmissionKind::Surface ? EVoxelTaskKind::GenerateSurface : EVoxelTaskKind::GenerateMacro;
				if (!PreparedData.Contains({DataKind, Identity.Stamp})) continue;
			}
			EVoxelWorkClass WorkClass = EVoxelWorkClass::Visible;
			FVoxelTerrainServicePriority Priority;
			if (!ResolveTaskServicePriority(Identity.Kind, Identity.Stamp, WorkClass, Priority)) continue;
			FAdmissionServiceAge* Age = AdmissionAges[Stage].Find(Identity);
			if (!Age)
			{
				if (NextAdmissionSequence == MAX_uint64 || AdmissionAges[Stage].Num() == MAX_int32)
				{
					RecordServiceResourceAdmission(EVoxelTerrainResourceAdmission::CapacityUnachievable);
					UE_LOG(LogTemp, Error, TEXT("CapacityUnachievable: terrain admission age identity"));
					return;
				}
				if (!ReserveServiceAdmissionAges(Stage, AdmissionAges[Stage].Num() + 1))
				{
					if (LastServiceResourceAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked) continue;
					return;
				}
				Age = &AdmissionAges[Stage].Add(Identity, {FPlatformTime::Seconds(), ++NextAdmissionSequence});
			}
			FVoxelTerrainServiceCandidate Candidate;
			Candidate.Index = Candidates.Num();
			Candidate.Priority = Priority;
			Candidate.FirstQueuedSeconds = Age->FirstQueuedSeconds;
			Candidate.Sequence = Age->Sequence;
			Candidate.EstimatedMicroseconds = AdmissionCostEstimates[Stage][Kind] > 0.0 ?
				AdmissionCostEstimates[Stage][Kind] : 25.0;
			Candidate.bRunnable = true;
			Candidates.Add(Candidate);
			++Eligible[Kind];
			Identities.Add(Identity);
			CandidateAdmissions.Add(Index);
			if (FirstCandidate == INDEX_NONE) FirstCandidate = LaneIndex;
		}
		// 数据续跑保留已捕获事实的前沿；网格输入已完整，失败候选不能挡住后续 owner。
		if (bInDataOnly && FirstCandidate != INDEX_NONE) Scan = FirstCandidate;
	}
	if (Candidates.IsEmpty() || FPlatformTime::Seconds() >= Deadline) return;
	const uint64 BeforeSelection = Resources->ReleaseVersionExcludingOwner(GetServiceControlConsumer());
	if (bServiceSelectionCapacityWaiting[Stage] && !AdmissionSelection[Stage].GetResourceLease() &&
		BeforeSelection <= ServiceSelectionCapacityVersions[Stage])
	{
		RecordServiceResourceAdmission(EVoxelTerrainResourceAdmission::CapacityBlocked);
		return;
	}
	FString SelectionError;
	if (!AdmissionSelection[Stage].Prepare(SelectionError))
	{
		const auto Admission = AdmissionSelection[Stage].GetLastResourceAdmission();
		RecordServiceResourceAdmission(Admission);
		bServiceSelectionCapacityWaiting[Stage] = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked;
		ServiceSelectionCapacityVersions[Stage] = BeforeSelection;
		if (!bServiceSelectionCapacityWaiting[Stage]) UE_LOG(LogTemp, Error, TEXT("%s"), *SelectionError);
		return;
	}
	bServiceSelectionCapacityWaiting[Stage] = false;
	RecordServiceResourceAdmission(EVoxelTerrainResourceAdmission::Granted);
	for (int32 Attempt = 0; Attempt < Candidates.Num() && FPlatformTime::Seconds() < Deadline; ++Attempt)
	{
		auto& Frame = Module.GetTerrainFrameContext();
		FVoxelTerrainServiceCapacity Capacity;
		Capacity.MaximumWaitSeconds = Policy.Fine.MaximumBackgroundWaitSeconds;
		Capacity.bAllowOverdueOpportunity = Frame.IsOverdueOpportunityAvailable();
		Capacity.bPreserveDistanceOrder = true;
		FVoxelTerrainServiceCharge Charge;
		const int32 Selected = AdmissionSelection[Stage].Select(Candidates, Capacity, FPlatformTime::Seconds(), Charge);
		if (Selected == INDEX_NONE) break;
		if (FPlatformTime::Seconds() >= Deadline)
		{
			verify(AdmissionSelection[Stage].RefundBeforeStart(Charge.Serial));
			break;
		}
		if (Charge.bOverdueOpportunity) Frame.ConsumeOverdueOpportunity();
		Candidates[Selected].bRunnable = false;
		const auto& Identity = Identities[Selected];
		const FVoxelViewAdmission* Admission = &Admissions[CandidateAdmissions[Selected]];
		const int32 Kind = int32(Admission->Kind);
		const double Started = FPlatformTime::Seconds();
		++Attempted[Kind];
		bool bSubmitted = false;
		if (!bInDataOnly) bSubmitted = TrySubmitAdmission(*Admission);
		else switch (Admission->Kind)
		{
		case EVoxelViewAdmissionKind::Surface: bSubmitted = RequestSurface(Admission->SurfaceKey, Admission->Priority, true); break;
		case EVoxelViewAdmissionKind::Macro: bSubmitted = RequestMacro(Admission->MacroKey, Admission->Priority, true); break;
		default: break;
		}
		const double Actual = FMath::Max(1.0, (FPlatformTime::Seconds() - Started) * 1000000.0);
		verify(AdmissionSelection[Stage].Settle(Charge.Serial, Actual));
		double& Estimate = AdmissionCostEstimates[Stage][Kind];
		Estimate = Estimate > 0.0 ? FMath::Lerp(Estimate, Actual, 0.15) : Actual;
		Submitted[Kind] += bSubmitted ? 1 : 0;
		if (bSubmitted) AdmissionAges[Stage].Remove(Identity);
		if (Submitted[Kind] >= Limits[Kind])
		{
			for (auto& Candidate : Candidates)
			{
				if (Identities[Candidate.Index].Kind == Identity.Kind) Candidate.bRunnable = false;
			}
		}
	}
}


FVoxelTaskStamp FVoxelViewManager::MakeRepresentationStamp(const FVoxelTerrainGeometry& InGeometry, const uint64 InRevision) const
{
	check(IsInGameThread());
	if (const auto* Existing = RepresentationAttempts.Find(InGeometry.Key);
		Existing && Existing->Stamp.WorldEpoch == WorldEpoch && Existing->Stamp.OwnerId == TaskOwnerId &&
		Existing->Stamp.OwnerIncarnation == TaskOwnerIncarnation &&
		Existing->Stamp.bHasGeometryIdentity && Existing->Stamp.GeometryIdentity == InGeometry)
	{
		if (Existing->Stamp.Revision == InRevision) return Existing->Stamp;
		if (!Module.IsAuthority() && Existing->Stamp.Revision > InRevision)
		{
			const EVoxelTaskKind Kind = InGeometry.Key.Representation == EVoxelTerrainRepresentation::Surface ?
				EVoxelTaskKind::GenerateSurface : EVoxelTaskKind::GenerateMacro;
			const auto* Pending = PreparedData.Find({Kind, Existing->Stamp});
			if (Pending && *Pending && ((*Pending)->PreparedRevisionAdmission == EVoxelTerrainResourceAdmission::None ||
				(*Pending)->PreparedRevisionAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked))
				return Existing->Stamp;
		}
	}
	check(NextRepresentationAttempt != MAX_uint64);
	FVoxelTaskStamp Stamp;
	Stamp.OwnerId = TaskOwnerId;
	Stamp.OwnerIncarnation = TaskOwnerIncarnation;
	Stamp.WorldEpoch = WorldEpoch;
	Stamp.Token = ++NextRepresentationAttempt;
	Stamp.Revision = InRevision;
	Stamp.bHasGeometryIdentity = true;
	Stamp.GeometryIdentity = InGeometry;
	switch (InGeometry.Key.Representation)
	{
	case EVoxelTerrainRepresentation::Surface:
		Stamp.SurfaceKey = {FIntPoint(InGeometry.Key.Coordinate.X, InGeometry.Key.Coordinate.Y), InGeometry.Key.Level};
		break;
	case EVoxelTerrainRepresentation::Macro:
		Stamp.MacroKey = {FIntPoint(InGeometry.Key.Coordinate.X, InGeometry.Key.Coordinate.Y), InGeometry.Key.Level};
		break;
	default:
		checkNoEntry();
	}
	RepresentationAttempts.Add(InGeometry.Key, {Stamp, EVoxelTaskKind::None});
	return Stamp;
}

void FVoxelViewManager::RecordDataAdmissionGate(const FVoxelTaskStamp& InStamp, const FName InGate)
{
	if (auto* Attempt = RepresentationAttempts.Find(InStamp.GeometryIdentity.Key);
		Attempt && Attempt->Stamp == InStamp) Attempt->DataAdmissionGate = InGate;
}

bool FVoxelViewManager::IsRepresentationStampCurrent(const FVoxelTaskStamp& InStamp) const
{
	if (!InStamp.bHasGeometryIdentity || InStamp.WorldEpoch != WorldEpoch || InStamp.OwnerId != TaskOwnerId ||
		InStamp.OwnerIncarnation != TaskOwnerIncarnation)
	{
		return false;
	}
	const auto* Current = RepresentationAttempts.Find(InStamp.GeometryIdentity.Key);
	return Current && Current->Stamp == InStamp;
}

bool FVoxelViewManager::HasDeferredRepresentation(const FVoxelTaskStamp& InStamp) const
{
	if (!InStamp.bHasGeometryIdentity) return false;
	const auto* Current = RepresentationAttempts.Find(InStamp.GeometryIdentity.Key);
	return Current && Current->Stamp == InStamp && Current->DeferredKind != EVoxelTaskKind::None;
}

bool FVoxelViewManager::IsPreparedDataCurrent(const FVoxelTaskKey& InKey) const
{
	if (!IsRepresentationStampCurrent(InKey.Stamp)) return false;
	const FVoxelChangeHierarchy& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
	const auto RevisionCurrent = [this, &InKey](const uint64 Known)
	{
		// 客户端的新回复在 Worker 验证后才推进已知版本；排队期间允许尚未接纳的新版本。
		return Module.IsAuthority() ? Known == InKey.Stamp.Revision : Known <= InKey.Stamp.Revision;
	};
	switch (InKey.Kind)
	{
	case EVoxelTaskKind::GenerateSurface:
		return GetInputRoot().SurfaceWanted.Contains(InKey.Stamp.SurfaceKey) && RevisionCurrent(Hierarchy.GetSurfaceRevision(InKey.Stamp.SurfaceKey)) &&
			   GetViewInterest().FindGeometry(InKey.Stamp.SurfaceKey) &&
			   *GetViewInterest().FindGeometry(InKey.Stamp.SurfaceKey) == InKey.Stamp.GeometryIdentity;
	case EVoxelTaskKind::GenerateMacro:
		return GetInputRoot().MacroWanted.Contains(InKey.Stamp.MacroKey) && RevisionCurrent(Hierarchy.GetMacroRevision(InKey.Stamp.MacroKey)) &&
			   GetViewInterest().FindGeometry(InKey.Stamp.MacroKey) &&
			   *GetViewInterest().FindGeometry(InKey.Stamp.MacroKey) == InKey.Stamp.GeometryIdentity;
	default:
		return false;
	}
}

void FVoxelViewManager::PrunePreparedData()
{
	for (auto It = RemoteCoarseInputs.CreateIterator(); It; ++It)
	{
		const auto* Geometry = GetViewInterest().Geometry.Find(It.Key());
		if (!Geometry || *Geometry != It.Value()->Geometry) It.RemoveCurrent();
	}
	for (auto It = PreparedEnvironmentRetentions.CreateIterator(); It; ++It)
		if (!IsPreparedDataCurrent(It.Key()))
		{
			Module.ReleaseGenerationFacts(MakeCoarseGenerationConsumer(It.Key().Stamp.GeometryIdentity, It.Key().Stamp));
			It.RemoveCurrent();
		}
	for (auto It = PreparedData.CreateIterator(); It; ++It)
	{
		const EVoxelTaskKind MeshKind = It.Key().Kind == EVoxelTaskKind::GenerateSurface ? EVoxelTaskKind::BuildSurface : EVoxelTaskKind::BuildMacro;
		if (!IsPreparedDataCurrent(It.Key()) || Scheduler.IsTerminal(It.Key()) || Scheduler.IsTerminal({MeshKind, It.Key().Stamp}))
		{
			PreparedDataBytes -= It.Value()->ResultBytes() + sizeof(FVoxelTaskResult) + sizeof(FVoxelTaskKey);
			It.RemoveCurrent();
		}
	}
	Scheduler.CancelMatching([this](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp)
	{
		return (Kind == EVoxelTaskKind::GenerateSurface ||
			Kind == EVoxelTaskKind::GenerateMacro) && !IsPreparedDataCurrent({ Kind, Stamp });
	});
}

bool FVoxelViewManager::CheckCoarsePreflight(const FVoxelGenerationDependencyStatus& InStatus, const FVoxelTaskRequest& InRequest, const TCHAR* InStage)
{
	return CheckCoarsePreflight(InStatus.bReady, InStatus.bFailed, InStatus.Error, InRequest, InStage);
}

bool FVoxelViewManager::CheckCoarsePreflight(const FVoxelOverlayPreflightStatus& InStatus, const FVoxelTaskRequest& InRequest, const TCHAR* InStage)
{
	return CheckCoarsePreflight(InStatus.bReady, InStatus.bFailed, InStatus.Error, InRequest, InStage);
}

bool FVoxelViewManager::CheckCoarsePreflight(const bool bInReady, const bool bInFailed, const FString& InError,
	const FVoxelTaskRequest& InRequest, const TCHAR* InStage)
{
	if (bInFailed)
	{
		Module.ReleaseGenerationFacts(InRequest.GenerationConsumer);
		PreparedEnvironmentRetentions.Remove({InRequest.Kind, InRequest.Stamp});
		Scheduler.ObserveDemand(InRequest.Kind, InRequest.Stamp, EVoxelTaskBlockReason::TerminalFailure,
			InRequest.InputBytes, InRequest.ReservedBytes);
		UE_LOG(LogTemp, Warning, TEXT("Voxel coarse preflight failed: stage=%s kind=%d error=%s"),
			InStage, int32(InRequest.Kind), *InError);
		return false;
	}
	return bInReady;
}

TSharedPtr<FVoxelGenerationCacheRetentionLease, ESPMode::ThreadSafe> FVoxelViewManager::RetainPreparedEnvironment(
	const FVoxelTaskKey& InKey, const FVoxelGenerationPipeline& InGenerator,
	const FVoxelGenerationBounds& InBounds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewEnvironmentRetention);
	if (const auto* Existing = PreparedEnvironmentRetentions.Find(InKey)) return *Existing;
	// 中远景的事实订阅早于工作任务，必须单独限制在途预检，给已登记的共享事实留下输入空间。
	const int32 MaximumPreflights = FMath::Max(1, Module.GetViewSettings().Budget.CoveragePreparationBatchSize);
	if (PreparedEnvironmentRetentions.Num() >= MaximumPreflights)
	{
		RecordDataAdmissionGate(InKey.Stamp, TEXT("EnvironmentPreflightBacklog"));
		return nullptr;
	}
	auto Retention = RetainEnvironmentData(InGenerator, InBounds);
	if (Retention) PreparedEnvironmentRetentions.Add(InKey, Retention);
	return Retention;
}

bool FVoxelViewManager::EnqueuePreparedData(FVoxelTaskRequest&& InRequest, const uint64 InCompletionBytes)
{
	if (Scheduler.Has(InRequest.Stamp, InRequest.Kind) || HasDeferredRepresentation(InRequest.Stamp)) return false;
	const uint64 Limit = GetInputRoot().bInitialLayout ? Scheduler.GetTerrainResources()->Snapshot().Limits.ResidentBytes :
		(InRequest.WorkClass == EVoxelWorkClass::Prefetch ? 128ull : 256ull) * 1024ull * 1024ull;
	// ReservedBytes 对原生账本任务仅为占位值 1；数据队列的背压必须使用已授予的真实完成容量。
	const uint64 Reservation = FMath::Max(InCompletionBytes, InRequest.ReservedBytes) + sizeof(FVoxelTaskResult) + sizeof(FVoxelTaskKey);
	RecordDataAdmissionGate(InRequest.Stamp, TEXT("PreparedDataQuota"));
	if (PreparedDataBytes + PendingDataBytes + Reservation > Limit)
	{
		Scheduler.ObserveDemand(InRequest.Kind, InRequest.Stamp,
			Reservation > Limit ? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::Memory,
			InRequest.InputBytes, Reservation);
		return false;
	}
	{
		FString CallbackBindingError;
		if (!InRequest.BindApply(Scheduler.GetTerrainResources(), (InRequest.GenerationConsumer.IsValid() ? InRequest.GenerationConsumer : Scheduler.GetControlConsumer()),
			[this, Reservation](FVoxelTaskResult&& Result)
	{
		PendingDataBytes -= Reservation;
		const FVoxelTaskKey Key { Result.Kind, Result.Stamp };
		if (Result.bCanceled)
		{
			RecordDataAdmissionGate(Key.Stamp, Result.bAdmissionDisplaced ? TEXT("DataDisplaced") : TEXT("DataCanceled"));
			return;
		}
		if (Result.Error.StartsWith(TEXT("DependencyNotReady")))
		{
			RecordDataAdmissionGate(Key.Stamp, TEXT("DataDependencyRetry"));
			return;
		}
		if (!IsPreparedDataCurrent(Key))
		{
			RecordDataAdmissionGate(Key.Stamp, TEXT("DataStale"));
			return;
		}
		if (Result.OverlayReadResult && !Module.IsOverlayReadCurrent(*Result.OverlayReadResult))
		{
			++TerrainWorkMetrics.Stale;
			RecordDataAdmissionGate(Key.Stamp, TEXT("DataOverlayStale"));
			return;
		}
		if (!Result.bSuccess)
		{
			RecordDataAdmissionGate(Key.Stamp, TEXT("DataFailed"));
			Scheduler.ObserveDemand(Result.Kind, Result.Stamp, EVoxelTaskBlockReason::TerminalFailure);
			UE_LOG(LogTemp, Warning, TEXT("Voxel data preparation failed: kind=%d error=%s"),
				static_cast<int32>(Result.Kind), *Result.Error);
			return;
		}
		const auto& Interest = GetViewInterest();
		const auto* Geometry = Result.Surface ? Interest.FindGeometry(Result.Surface->Key) :
			Result.Macro ? Interest.FindGeometry(Result.Macro->Key) : nullptr;
		if (!Geometry || (Result.Surface && *Geometry != Result.Surface->Geometry) || (Result.Macro && *Geometry != Result.Macro->Geometry))
		{
			RecordDataAdmissionGate(Key.Stamp, TEXT("DataGeometryStale"));
			return;
		}
		RemovePreparedData(Key);
		Result.PreparedRevisionAdmission = Module.IsAuthority() ? EVoxelTerrainResourceAdmission::Granted : EVoxelTerrainResourceAdmission::None;
		TSharedPtr<FVoxelTaskResult, ESPMode::ThreadSafe> Prepared;
		if (Result.InputResourceLease)
		{
			const auto Metadata = Result.InputResourceLease;
			Prepared = VoxelBoundedAllocation::MakeWorkerShared<FVoxelTaskResult>(Metadata, MoveTemp(Result));
		}
#if WITH_DEV_AUTOMATION_TESTS
		else Prepared = MakeShared<FVoxelTaskResult, ESPMode::ThreadSafe>(MoveTemp(Result));
#endif
		if (!Prepared)
		{
			RecordDataAdmissionGate(Key.Stamp, TEXT("DataMetadataFailed"));
			Scheduler.ObserveDemand(Key.Kind, Key.Stamp, EVoxelTaskBlockReason::TerminalFailure);
			return;
		}
		PreparedDataBytes += Prepared->ResultBytes() + sizeof(FVoxelTaskResult) + sizeof(FVoxelTaskKey);
		PreparedData.Add(Key, Prepared);
		if (!TryAcceptPreparedRevision(Key, *Prepared))
		{
			RecordDataAdmissionGate(Key.Stamp, TEXT("DataRevisionWait"));
			return;
		}
		RecordDataAdmissionGate(Key.Stamp, TEXT("DataAccepted"));
	}, CallbackBindingError))
		{
			Scheduler.ObserveDemand(InRequest.Kind, InRequest.Stamp,
				CallbackBindingError.StartsWith(TEXT("Oversized")) || CallbackBindingError.StartsWith(TEXT("CapacityUnachievable"))
					? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
			return false;
		}
	}
	const FVoxelTaskKey RetentionKey{InRequest.Kind, InRequest.Stamp};
	const FVoxelGenerationConsumerKey FactConsumer = InRequest.GenerationConsumer;
	RecordDataAdmissionGate(InRequest.Stamp, TEXT("SchedulerAdmission"));
	if (!EnqueueViewTask(MoveTemp(InRequest)))
		return false;
	RecordDataAdmissionGate(RetentionKey.Stamp, TEXT("DataQueued"));
	if (FactConsumer.IsValid())
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CoarseFactsHandoff);
		Module.ReleaseGenerationFacts(FactConsumer);
	}
	PreparedEnvironmentRetentions.Remove(RetentionKey);
	PendingDataBytes += Reservation;
	return true;
}

void FVoxelViewManager::RemovePreparedData(const FVoxelTaskKey& InKey)
{
	if (const auto* Data = PreparedData.Find(InKey))
	{
		PreparedDataBytes -= (*Data)->ResultBytes() + sizeof(FVoxelTaskResult) + sizeof(FVoxelTaskKey);
		PreparedData.Remove(InKey);
	}
}

bool FVoxelViewManager::TryAcceptPreparedRevision(const FVoxelTaskKey& InKey, FVoxelTaskResult& InOutResult)
{
	if (!IsPreparedDataCurrent(InKey)) return false;
	if (InOutResult.PreparedRevisionAdmission == EVoxelTerrainResourceAdmission::Granted) return true;
	if (InOutResult.PreparedRevisionAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ||
		InOutResult.PreparedRevisionAdmission == EVoxelTerrainResourceAdmission::InvalidRequest) return false;
	auto& Runtime = *Module.GetRuntime();
	auto& Hierarchy = Runtime.GetChangeHierarchy();
	const auto Resources = Runtime.GetTerrainResources();
	const auto Consumer = Hierarchy.GetControlConsumer();
	if (Consumer.IsValid() && Consumer.WorldEpoch != InKey.Stamp.WorldEpoch) return false;
	uint64 BeforeAdmission = 0;
	if (!Resources->TryGetReleaseVersionExcludingOwner(Consumer, BeforeAdmission)) return false;
	if (InOutResult.PreparedRevisionAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked &&
		BeforeAdmission <= InOutResult.PreparedRevisionCapacityVersion) return false;
	FString Error;
	bool bAccepted = false;
	FVoxelGenerationRequiredSourceScope ResultSource(&Resources.Get(), InOutResult.InputResourceLease.Get());
	switch (InKey.Kind)
	{
	case EVoxelTaskKind::GenerateSurface:
		bAccepted = Hierarchy.GetSurfaceRevision(InKey.Stamp.SurfaceKey) == InKey.Stamp.Revision ||
			Hierarchy.SetSurfaceRevision(InKey.Stamp.SurfaceKey, InKey.Stamp.Revision, Error);
		break;
	case EVoxelTaskKind::GenerateMacro:
		bAccepted = Hierarchy.GetMacroRevision(InKey.Stamp.MacroKey) == InKey.Stamp.Revision ||
			Hierarchy.SetMacroRevision(InKey.Stamp.MacroKey, InKey.Stamp.Revision, Error);
		break;
	default:
		InOutResult.PreparedRevisionAdmission = EVoxelTerrainResourceAdmission::InvalidRequest;
		return false;
	}
	InOutResult.PreparedRevisionAdmission = bAccepted ? EVoxelTerrainResourceAdmission::Granted : Hierarchy.GetLastResourceAdmission();
	InOutResult.PreparedRevisionCapacityVersion = BeforeAdmission;
	if (!bAccepted)
	{
		Scheduler.ObserveDemand(InKey.Kind, InKey.Stamp,
			InOutResult.PreparedRevisionAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked ? EVoxelTaskBlockReason::InputMemory :
			InOutResult.PreparedRevisionAdmission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? EVoxelTaskBlockReason::Oversized :
			EVoxelTaskBlockReason::TerminalFailure);
	}
	return bAccepted;
}

TSharedPtr<const FVoxelTaskResult, ESPMode::ThreadSafe> FVoxelViewManager::FindPreparedData(const FVoxelTaskKey& InKey)
{
	const auto* Data = PreparedData.Find(InKey);
	if (!Data || !*Data || !TryAcceptPreparedRevision(InKey, **Data)) return nullptr;
	return *Data;
}

int32 FVoxelViewManager::AdmissionTerrainStage(const FVoxelViewAdmission& InAdmission) const
{
	return static_cast<int32>(InAdmission.Kind);
}

bool FVoxelViewManager::ResolveTaskServicePriority(const EVoxelTaskKind InKind, const FVoxelTaskStamp& InStamp,
	EVoxelWorkClass& InOutWorkClass, FVoxelTerrainServicePriority& OutPriority) const
{
	const auto& Latest = Module.GetCurrentInterest();
	const FVoxelTerrainServicePriority* Priority = nullptr;
	FBox FineCells(ForceInit);
	FVoxelTerrainSpatialKey Spatial;
	switch (InKind)
	{
	case EVoxelTaskKind::BuildFineShard:
		if (InStamp.bHasGeometryIdentity)
		{
			const auto& Geometry = InStamp.GeometryIdentity;
			const int32 Side = int32(Geometry.Key.SideCells());
			const FVector Minimum = FVector(Geometry.Key.Coordinate) * Side;
			FineCells = FBox(Minimum, Minimum + FVector(Side));
			if (Geometry.Key.Level == 0)
			{
				if (const auto* Demand = Latest.Exact.Find(Geometry.Key.Coordinate); Demand && Demand->bFineRender)
				{
					Priority = &Demand->ServicePriority;
					InOutWorkClass = FVoxelTerrainWorkSelection::IsNear(Priority->Band) ? EVoxelWorkClass::Critical : EVoxelWorkClass::Interactive;
				}
			}
			if (!Priority)
			{
				if (const auto* Demand = FindFineDemand(Latest, {Geometry.Key.Coordinate * Side, Side}))
				{
					Priority = &Demand->ServicePriority;
					InOutWorkClass = FVoxelTerrainWorkSelection::IsNear(Priority->Band) ? EVoxelWorkClass::Critical : EVoxelWorkClass::Visible;
				}
			}
		}
		break;
	case EVoxelTaskKind::BuildFineMesh:
		if (InStamp.Section == FIntVector(MIN_int32, 1, 0))
		{
			const FVoxelFinePageKey Page{InStamp.ViewKey.Coordinate, InStamp.ViewKey.Level};
			Priority = Latest.FinePageServicePriorities.Find(Page);
			InOutWorkClass = Latest.CriticalFinePages.Contains(Page) ? EVoxelWorkClass::Critical : EVoxelWorkClass::Interactive;
		}
		else if (const auto* Demand = Latest.Exact.Find(InStamp.Section))
		{
			const FVector Minimum = FVector(InStamp.Section) * VoxelBlock::Size;
			FineCells = FBox(Minimum, Minimum + FVector(VoxelBlock::Size));
			Priority = &Demand->ServicePriority;
			InOutWorkClass = FVoxelTerrainWorkSelection::IsNear(Priority->Band) ? EVoxelWorkClass::Critical : EVoxelWorkClass::Interactive;
		}
		break;
	case EVoxelTaskKind::BuildSurface:
	case EVoxelTaskKind::GenerateSurface:
		Spatial = {EVoxelTerrainRepresentation::Surface, FIntVector(InStamp.SurfaceKey.Coordinate.X, InStamp.SurfaceKey.Coordinate.Y, 0), InStamp.SurfaceKey.Level};
		Priority = Latest.GeometryServicePriorities.Find(Spatial);
		InOutWorkClass = InKind == EVoxelTaskKind::GenerateSurface ? EVoxelWorkClass::Prefetch : EVoxelWorkClass::Exploration;
		break;
	case EVoxelTaskKind::BuildMacro:
	case EVoxelTaskKind::GenerateMacro:
		Spatial = {EVoxelTerrainRepresentation::Macro, FIntVector(InStamp.MacroKey.Coordinate.X, InStamp.MacroKey.Coordinate.Y, 0), InStamp.MacroKey.Level};
		Priority = Latest.GeometryServicePriorities.Find(Spatial);
		InOutWorkClass = InKind == EVoxelTaskKind::GenerateMacro ? EVoxelWorkClass::Prefetch : EVoxelWorkClass::Background;
		break;
	default:
		return false;
	}
	if (!Priority)
	{
		return false;
	}
	OutPriority = FineCells.IsValid ? Module.GetFineMovementPriority(FineCells, *Priority) : *Priority;
	if (FVoxelTerrainWorkSelection::IsNear(OutPriority.Band))
	{
		InOutWorkClass = EVoxelWorkClass::Critical;
	}
	return true;
}

void FVoxelViewManager::UpdateTaskPriorities()
{
	Scheduler.UpdateServicePriorities([this](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp,
		EVoxelWorkClass& WorkClass, FVoxelTerrainServicePriority& Priority)
	{
		ResolveTaskServicePriority(Kind, Stamp, WorkClass, Priority);
	});

	Scheduler.UpdateTerrainStages(
		[this](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp, int32& Stage)
		{
			switch (Kind)
			{
			case EVoxelTaskKind::BuildSurface:
				Stage = IsCriticalDependency({EVoxelTerrainRepresentation::Surface, FIntVector(Stamp.SurfaceKey.Coordinate.X, Stamp.SurfaceKey.Coordinate.Y, 0),
							Stamp.SurfaceKey.Level})
							? 0
							: 2;
				break;
			case EVoxelTaskKind::BuildMacro:
				Stage = IsCriticalDependency(
							{EVoxelTerrainRepresentation::Macro, FIntVector(Stamp.MacroKey.Coordinate.X, Stamp.MacroKey.Coordinate.Y, 0), Stamp.MacroKey.Level})
							? 0
							: 3;
				break;
			default:
				break;
			}
		});
}

void FVoxelViewManager::ProcessAdmissions(const double InDeadline)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewMeshAdmissions);
	ProcessServiceAdmissions(false, InDeadline);
}

double FVoxelViewManager::MinimumObserverDistanceCells(const FVector& InWorldCenter) const
{
	double BestSquared = TNumericLimits<double>::Max();
	for (const FVector& Observer : PriorityObservers)
	{
		BestSquared = FMath::Min(BestSquared, FVector::DistSquared(InWorldCenter, Observer));
	}
	return PriorityObservers.IsEmpty() ? 0.0 : FMath::Sqrt(BestSquared) / FMath::Max(1.0, Module.BlockSize());
}

FVector FVoxelViewManager::SurfaceWorldCenter(const FVoxelSurfaceTileKey& InKey) const
{
	const FVoxelCoverageRect Bounds = SurfaceCoverageRect(InKey);
	return FVector(FVector2D(Bounds.Min + Bounds.Max) * (0.5 * Module.BlockSize()),
		PriorityObservers.IsEmpty() ? 0.0 : PriorityObservers[0].Z);
}

double FVoxelViewManager::MinimumObserverDistanceCells(const FVoxelGenerationBounds& InCellBounds) const
{
	const FBox Bounds(FVector(InCellBounds.Min), FVector(InCellBounds.Max));
	double BestSquared = MAX_dbl;
	for (const FVector& Observer : PriorityObservers)
	{
		BestSquared = FMath::Min(BestSquared, Bounds.ComputeSquaredDistanceToPoint(Observer / FMath::Max(1.0, Module.BlockSize())));
	}
	return PriorityObservers.IsEmpty() ? 0.0 : FMath::Sqrt(BestSquared);
}

FVector FVoxelViewManager::MacroWorldCenter(const FVoxelMacroTileKey& InKey) const
{
	const FVoxelCoverageRect Bounds = MacroCoverageRect(InKey);
	return FVector(FVector2D(Bounds.Min + Bounds.Max) * (0.5 * Module.BlockSize()),
		PriorityObservers.IsEmpty() ? 0.0 : PriorityObservers[0].Z);
}

void FVoxelViewManager::RebuildAdmissions(TConstArrayView<FVector> InObservers)
{
	Admissions = GetViewInterest().Admissions;
	AdmissionPriorities = GetViewInterest().AdmissionPriorities;
	// 优先级可以比有限预算下的扫描更频繁地刷新。保留轮转位置以免尾部任务一直无法进入候选集。
	// 下一次扫描按当前队列长度取模，候选中的距离仍取当前优先级。
}

bool FVoxelViewManager::IsAdmissionMeshReady(const FVoxelViewAdmission& A) const
{
	switch (A.Kind)
	{
	case EVoxelViewAdmissionKind::Fine:
		return IsFineGeometryPrepared(A.FineKey);
	case EVoxelViewAdmissionKind::Surface:
		{
		const auto Data = SurfaceData.FindRef(A.SurfaceKey);
		const auto* Geometry = GetViewInterest().FindGeometry(A.SurfaceKey);
		return SurfaceReady.Contains(A.SurfaceKey) && Data && Geometry && Data->Geometry == *Geometry;
		}
	case EVoxelViewAdmissionKind::Macro:
		{
		const auto Data = MacroData.FindRef(A.MacroKey);
		const auto* Geometry = GetViewInterest().FindGeometry(A.MacroKey);
		return MacroReady.Contains(A.MacroKey) && Data && Geometry && Data->Geometry == *Geometry;
		}
	default:
		return true;
	}
}

bool FVoxelViewManager::IsAdmissionPresented(const FVoxelViewAdmission& InAdmission) const
{
	if (!IsAdmissionMeshReady(InAdmission)) return false;
	FVoxelViewSourceId SourceId;
	switch (InAdmission.Kind)
	{
	case EVoxelViewAdmissionKind::Fine:
		if (!VisibleTerrainNodes.Contains({InAdmission.FineKey, 0})) return false;
		return IsFinePresented(InAdmission.FineKey);
	case EVoxelViewAdmissionKind::Surface:
		SourceId = SurfaceSources.FindRef(InAdmission.SurfaceKey);
		break;
	case EVoxelViewAdmissionKind::Macro:
		SourceId = MacroSources.FindRef(InAdmission.MacroKey);
		break;
	default:
		return true;
	}
	return SourceId && Publisher->IsCommitted(SourceId);
}

bool FVoxelViewManager::IsTerrainGeometryPresented(const FVoxelTerrainGeometry& InGeometry) const
{
	const auto* Current = GetViewInterest().Geometry.Find(InGeometry.Key);
	if (!Current || *Current != InGeometry) return false;
	FVoxelViewAdmission Admission;
	switch (InGeometry.Key.Representation)
	{
	case EVoxelTerrainRepresentation::Surface:
		Admission.Kind = EVoxelViewAdmissionKind::Surface;
		Admission.SurfaceKey = {FIntPoint(InGeometry.Key.Coordinate.X, InGeometry.Key.Coordinate.Y), InGeometry.Key.Level};
		break;
	case EVoxelTerrainRepresentation::Macro:
		Admission.Kind = EVoxelViewAdmissionKind::Macro;
		Admission.MacroKey = {FIntPoint(InGeometry.Key.Coordinate.X, InGeometry.Key.Coordinate.Y), InGeometry.Key.Level};
		break;
	default:
		return false;
	}
	return IsAdmissionPresented(Admission);
}

void FVoxelViewManager::RefreshTerrainBuildStage()
{
	if (!bTerrainBuildStageDirty) return;
	bTerrainBuildStageDirty = false;
	int32 Stage = 3;
	const auto Presented = CapturePresentedSnapshot();
	for (const FVoxelViewAdmission& Admission : GetViewInterest().Admissions)
	{
		const int32 Kind = static_cast<uint8>(Admission.Kind);
		// Fine 保持可玩呈现门禁；粗地形按网格就绪推进构建，呈现交接由发布分组保证。
		// 等待所有 Proxy 呈现会阻止其退役所需的 Surface 构建，形成跨表示循环依赖。
		bool bReady = IsAdmissionMeshReady(Admission);
		if (Admission.Kind == EVoxelViewAdmissionKind::Fine)
		{
			bReady = IsAdmissionPresented(Admission);
			if (!bReady && IsFineGeometryPrepared(Admission.FineKey) && Presented && Presented->GetWorldEpoch() == WorldEpoch)
			{
				const auto* Evidence = Presented->Find(Admission.FineKey);
				bReady = Evidence && Evidence->Content.SampleStepCells == 1 && Evidence->GeometryLease &&
					(Evidence->Owner.Kind == EVoxelFineOwnerKind::F0 || Evidence->Owner.Kind == EVoxelFineOwnerKind::F1Plus);
			}
		}
		if (Kind < Stage && !bReady) Stage = Kind;
		if (Stage == 0) break;
	}
	if (Stage != Scheduler.GetObservedTerrainStage())
	{
		UE_LOG(LogTemp, Display, TEXT("Voxel terrain mesh stage: %d -> %d interest=%llu"),
			Scheduler.GetObservedTerrainStage(), Stage, Module.GetInterestRevision());
		Scheduler.SetObservedTerrainStage(Stage);
	}
}

bool FVoxelViewManager::IsAdmissionTerminalFailure(const FVoxelViewAdmission& A) const
{
	if (A.Kind == EVoxelViewAdmissionKind::Fine)
	{
		const auto* Section = Module.GetRuntime()->FindSection(A.FineKey);
		const auto* Slot = FineShardSlots.Find({A.FineKey * VoxelBlock::Size, VoxelBlock::Size});
		return (Section && Section->Status == EVoxelSectionStatus::Failed) || (Slot && !Slot->Build.GetFailure().IsEmpty());
	}
	FVoxelTaskStamp Stamp;
	Stamp.WorldEpoch = WorldEpoch;
	const auto& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
	EVoxelTaskKind DataKind, MeshKind;
	const FVoxelTerrainGeometry* Geometry = nullptr;
	if (A.Kind == EVoxelViewAdmissionKind::Surface)
	{
		Stamp.SurfaceKey = A.SurfaceKey;
		Stamp.Revision = Hierarchy.GetSurfaceRevision(A.SurfaceKey);
		Geometry = GetViewInterest().FindGeometry(A.SurfaceKey);
		DataKind = EVoxelTaskKind::GenerateSurface; MeshKind = EVoxelTaskKind::BuildSurface;
	}
	else
	{
		Stamp.MacroKey = A.MacroKey;
		Stamp.Revision = Hierarchy.GetMacroRevision(A.MacroKey);
		Geometry = GetViewInterest().FindGeometry(A.MacroKey);
		DataKind = EVoxelTaskKind::GenerateMacro; MeshKind = EVoxelTaskKind::BuildMacro;
	}
	if (!Geometry) return false; Stamp = MakeRepresentationStamp(*Geometry, Stamp.Revision);
	return Scheduler.IsTerminal({DataKind, Stamp}) || Scheduler.IsTerminal({MeshKind, Stamp});
}

void FVoxelViewManager::RefreshTaskPriorities()
{
	if (GetViewInterest().PublicationInputs)
	{
		bTaskPrioritiesDirty = true;
		bTerrainBuildStageDirty = true;
		return;
	}
	// Standalone fixtures may build a Fine plan without an accepted publication snapshot.
	// Source movement can change presentation bands without changing logical demand.
	RebuildFinePagePlan();
	bTerrainBuildStageDirty = true;
	RefreshTerrainBuildStage();
	RebuildAdmissions(PriorityObservers);
	UpdateTaskPriorities();
}

#if WITH_DEV_AUTOMATION_TESTS
TMap<int32, uint8> FVoxelViewManager::ResolveAdmissionLanes(
	const TConstArrayView<FVoxelViewAdmission> InAdmissions,
	const TFunctionRef<bool(const FVoxelViewAdmission&)> InIsReady)
{
	TMap<int32, uint8> Lanes;
	for (const FVoxelViewAdmission& Admission : InAdmissions)
	{
		if (InIsReady(Admission)) continue;
		Lanes.FindOrAdd(Admission.Priority) |= 1 << static_cast<uint8>(Admission.Kind);
	}
	return Lanes;
}

int32 FVoxelViewManager::ResolveActiveAdmissionKind(
	const TConstArrayView<FVoxelViewAdmission> InAdmissions,
	const TFunctionRef<bool(const FVoxelViewAdmission&)> InIsReady,
	int32* OutPriority)
{
	int32 ActiveKind = 4;
	int32 ActivePriority = MAX_int32;
	for (const FVoxelViewAdmission& Admission : InAdmissions)
	{
		if (!InIsReady(Admission))
		{
			if (Admission.Priority < ActivePriority)
			{
				ActivePriority = Admission.Priority;
				ActiveKind = static_cast<int32>(Admission.Kind);
			}
			else if (Admission.Priority == ActivePriority)
			{
				ActiveKind = FMath::Min(ActiveKind, static_cast<int32>(Admission.Kind));
			}
		}
	}
	if (OutPriority) *OutPriority = ActivePriority;
	return ActiveKind;
}

#endif

bool FVoxelViewManager::TrySubmitAdmission(const FVoxelViewAdmission& A)
{
	switch (A.Kind)
	{
	case EVoxelViewAdmissionKind::Fine:
		if (const FVoxelSection* Section = Module.GetRuntime()->FindSection(A.FineKey);
			Section && Section->Status == EVoxelSectionStatus::DataReady)
		{
			const uint64* Revision = FineRevisions.Find(A.FineKey);
			if (IsFineGeometryPrepared(A.FineKey) && Revision && *Revision == Section->CommittedRevision)
			{
				return false;
			}
			return RequestFine(A.FineKey, Section->CommittedRevision);
		}
		return false;
	case EVoxelViewAdmissionKind::Surface:
		if (IsAdmissionMeshReady(A)) return false;
		return RequestSurface(A.SurfaceKey, A.Priority);
	case EVoxelViewAdmissionKind::Macro:
		if (IsAdmissionMeshReady(A)) return false;
		return RequestMacro(A.MacroKey, A.Priority);
	default: return false;
	}
}

void FVoxelViewManager::CancelStaleViewTasks()
{
	PrunePreparedData();
	Scheduler.CancelMatching([this](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp)
	{
		switch (Kind)
		{
		case EVoxelTaskKind::BuildFineMesh:
			if (Stamp.Section.X == MIN_int32 && Stamp.Section.Y == 1) return !GetInputRoot().FinePagePlan.Pages.Contains({Stamp.ViewKey.Coordinate, Stamp.ViewKey.Level});
			return !GetInputRoot().FineWanted.Contains(Stamp.Section);
		case EVoxelTaskKind::BuildSurface:
			if (!IsRepresentationStampCurrent(Stamp)) return true;
			[[fallthrough]];
		case EVoxelTaskKind::BuildWater:
			return !GetInputRoot().SurfaceWanted.Contains(Stamp.SurfaceKey) || !GetViewInterest().FindGeometry(Stamp.SurfaceKey) ||
				   (!Stamp.bHasGeometryIdentity || *GetViewInterest().FindGeometry(Stamp.SurfaceKey) != Stamp.GeometryIdentity);
		case EVoxelTaskKind::BuildMacro:
			return !IsRepresentationStampCurrent(Stamp) || !GetInputRoot().MacroWanted.Contains(Stamp.MacroKey) || !GetViewInterest().FindGeometry(Stamp.MacroKey) ||
				   (!Stamp.bHasGeometryIdentity || *GetViewInterest().FindGeometry(Stamp.MacroKey) != Stamp.GeometryIdentity);
		default: return false;
		}
	});
}

bool FVoxelViewManager::UsesClippedCoarsePages() const
{
	const UWorld* World = OriginalWorld.Get();
	return World && World->GetNetMode() == NM_Standalone;
}

TArray<FIntRect> FVoxelViewManager::GetRequestedCoarseColumns(const FVoxelTerrainSpatialKey& InKey) const
{
	VoxelCoarseFootprint::FDisks Disks[2];
	VoxelCoarseFootprint::Gather(GetViewInterest(), Disks);
	return CollectPartialCoarseColumns(InKey, Disks[VoxelStreamingGeometry::CoarseStageIndex(InKey.Representation)]);
}

void FVoxelViewManager::RefreshCoarseFootprint(const FVoxelTerrainSpatialKey& InKey)
{
	if (!UsesClippedCoarsePages()) return;
	const FIntPoint Coordinate(InKey.Coordinate.X, InKey.Coordinate.Y);
	const FVoxelSurfaceTileKey SurfaceKey{Coordinate, InKey.Level};
	const FVoxelMacroTileKey MacroKey{Coordinate, InKey.Level};
	const bool bSurface = InKey.Representation == EVoxelTerrainRepresentation::Surface;
	const auto Surface = bSurface ? SurfaceData.FindRef(SurfaceKey) : nullptr;
	const auto Macro = bSurface ? nullptr : MacroData.FindRef(MacroKey);
	if (Surface || Macro)
	{
		const auto& Unsampled = Surface ? Surface->UnsampledColumns : Macro->UnsampledColumns;
		if (Unsampled.IsEmpty()) return;
		const auto Requested = GetRequestedCoarseColumns(InKey);
		if (!Requested.IsEmpty() && !Unsampled.ContainsByPredicate([&](const FIntRect& Missing)
		{
			return Requested.ContainsByPredicate([&](const FIntRect& Required) { return Required.Intersect(Missing); });
		})) return;
	}
	// 内容版本与网络空间键不动。新的采样需求使用新任务令牌，已呈现的网格继续参与交接。
	RepresentationAttempts.Remove(InKey);
	if (bSurface)
	{
		SurfaceRevisions.Remove(SurfaceKey);
		SurfaceReady.Remove(SurfaceKey);
	}
	else
	{
		MacroRevisions.Remove(MacroKey);
		MacroReady.Remove(MacroKey);
	}
	bTerrainBuildStageDirty = true;
}

void FVoxelViewManager::LogRepresentationState(const TConstArrayView<FVector> InObservers)
{
	const auto Statistics = Scheduler.GetTerrainStatistics();
	const auto Presented = CapturePresentedSnapshot();
	const auto GeometryResources = Scheduler.GetTerrainResources()->Snapshot();
	const auto FactResources = Scheduler.GetRuntimeResources()->Snapshot();
	if (Statistics)
	{
		const auto Work = Statistics->GetWorkAccounting();
		UE_LOG(LogTemp, Display, TEXT("Voxel work accounting: epoch=%llu completed=%llu used=%llu discarded=%llu unresolved=%llu executeMs=%.3f usedMs=%.3f discardedMs=%.3f unresolvedMs=%.3f effectiveRatio=%.4f"),
			WorldEpoch, Work.Completed, Work.Used, Work.Discarded, Work.Unresolved, Work.CompletedMilliseconds,
			Work.UsedMilliseconds, Work.DiscardedMilliseconds, Work.UnresolvedMilliseconds, Work.EffectiveRatio());
	}
	UE_LOG(LogTemp, Display, TEXT("Voxel actual RT coverage: serial=%llu F0Atoms=%d F1PlusAtoms=%d SurfaceKeys=%d MacroKeys=%d metricsInputRevision=%llu phase=%d cursor=%d"),
		Presented ? Presented->GetSerial() : 0, Presented ? Presented->GetOwnerAtomCount(EVoxelFineOwnerKind::F0) : 0,
		Presented ? Presented->GetOwnerAtomCount(EVoxelFineOwnerKind::F1Plus) : 0,
		Presented ? Presented->GetCoarseOwnerCount(EVoxelFineOwnerKind::Surface) : 0,
		Presented ? Presented->GetCoarseOwnerCount(EVoxelFineOwnerKind::Macro) : 0,
		StatisticsInputRevision, StatisticsInputPhase, StatisticsInputCursor);
	int32 RetiringPages[5] = {};
	for (const FVoxelPublishGroupKey& Key : RetirementQueue)
	{
		if (Key.Representation < UE_ARRAY_COUNT(RetiringPages)) ++RetiringPages[Key.Representation];
	}
	UE_LOG(LogTemp, Display, TEXT("Voxel retirement queue: finePages=%d fineSections=%d middle=%d macro=%d active=%d"),
		RetiringPages[0], RetiringPages[4], RetiringPages[2], RetiringPages[3], RetirementContinuation.IsValid());
	UE_LOG(LogTemp, Display, TEXT("Voxel prepared data: readyBytes=%llu pendingBytes=%llu initialQueueLimit=%llu"),
		PreparedDataBytes, PendingDataBytes, GetInputRoot().bInitialLayout ? GeometryResources.Limits.ResidentBytes : 0);
	UE_LOG(LogTemp, Display, TEXT("Voxel resource grants: Geometry Input=%llu Working=%llu Staged=%llu Resident=%llu Overlap=%llu Facts Input=%llu Working=%llu Staged=%llu Resident=%llu Overlap=%llu"),
		GeometryResources.Used[int32(EVoxelTerrainResourcePool::Input)], GeometryResources.Used[int32(EVoxelTerrainResourcePool::Working)], GeometryResources.Used[int32(EVoxelTerrainResourcePool::Staged)], GeometryResources.Used[int32(EVoxelTerrainResourcePool::Resident)], GeometryResources.Used[int32(EVoxelTerrainResourcePool::ResidentOverlap)],
		FactResources.Used[int32(EVoxelTerrainResourcePool::Input)], FactResources.Used[int32(EVoxelTerrainResourcePool::Working)], FactResources.Used[int32(EVoxelTerrainResourcePool::Staged)], FactResources.Used[int32(EVoxelTerrainResourcePool::Resident)], FactResources.Used[int32(EVoxelTerrainResourcePool::ResidentOverlap)]);
#if !UE_BUILD_SHIPPING
	const auto& Interest = GetViewInterest();
	if (Interest.PublicationInputs)
	{
		const auto& Targets = Interest.PublicationInputs->Geometry;
		int32 Logged = 0;
		for (int32 Scanned = 0; Scanned < Targets.Num() && Logged < 8; ++Scanned)
		{
			HeightfieldPublicationLogCursor %= Targets.Num();
			const auto& Geometry = Targets[HeightfieldPublicationLogCursor++];
			if (!Geometry.Key.IsColumn()) continue;
			const bool bSurface = Geometry.Key.Representation == EVoxelTerrainRepresentation::Surface;
			const FIntPoint Coordinate(Geometry.Key.Coordinate.X, Geometry.Key.Coordinate.Y);
			const uint8 Level = Geometry.Key.Level;
			const FVoxelViewSourceId Source = bSurface ? SurfaceSources.FindRef({Coordinate, Level}) : MacroSources.FindRef({Coordinate, Level});
			uint64 Triangles = 0;
			bool bFinalPartition = false;
			const bool bNativeReady = Source && Publisher->GetPresentedTriangles(Source, Triangles, bFinalPartition);
			if (Source && Publisher->IsCommitted(Source) && !Publisher->IsHidden(Source) && bNativeReady) continue;
			++Logged;
			const auto* Attempt = RepresentationAttempts.Find(Geometry.Key);
			const EVoxelTaskKind DataKind = bSurface ? EVoxelTaskKind::GenerateSurface : EVoxelTaskKind::GenerateMacro;
			const EVoxelTaskKind MeshKind = bSurface ? EVoxelTaskKind::BuildSurface : EVoxelTaskKind::BuildMacro;
			const bool bDataTask = Attempt && Scheduler.Has(Attempt->Stamp, DataKind);
			const bool bMeshTask = Attempt && Scheduler.Has(Attempt->Stamp, MeshKind);
			UE_LOG(LogTemp, Display,
				TEXT("Voxel heightfield publication proof: key=%d:%d:%d:0:%d token=%llu dataTask=%d meshTask=%d preparedData=%d dataGate=%s source=%s committed=%d hidden=%d publishing=%d nativeReady=%d triangles=%llu finalPartition=%d"),
				int32(Geometry.Key.Representation), Coordinate.X, Coordinate.Y, int32(Level), Attempt ? Attempt->Stamp.Token : 0,
				bDataTask, bMeshTask, Attempt && PreparedData.Contains({DataKind, Attempt->Stamp}),
				Attempt ? *Attempt->DataAdmissionGate.ToString() : TEXT("None"), *Source.Value.ToString(),
				Source && Publisher->IsCommitted(Source), Source && Publisher->IsHidden(Source),
				Publisher->IsGroupBusy({uint8(bSurface ? 2 : 3), Coordinate, Level}), bNativeReady, Triangles, bFinalPartition);
		}
	}
#endif
}
void FVoxelViewManager::UpdateWantedTimestamps(
	const double InNow)
{
	auto Refresh = [InNow](auto& Times, const auto& Wanted)
	{
		for (auto& Pair : Times)
		{
			if (Wanted.Contains(Pair.Key)) Pair.Value = InNow;
		}
	};
	Refresh(FineLastWanted, GetInputRoot().FineWanted);
	Refresh(SurfaceLastWanted, GetInputRoot().SurfaceWanted);
	Refresh(MacroLastWanted, GetInputRoot().MacroWanted);
}

FVoxelCoverageBox FVoxelViewManager::FineCoverageBox(const FIntVector& InKey) const
{
	const FIntVector Min = InKey * ViewSectionSide;
	return { Min, Min + FIntVector(ViewSectionSide) };
}

FVoxelCoverageRect FVoxelViewManager::FineCoverageRect(const FIntVector& InKey) const
{
	return FineCoverageBox(InKey).ProjectXY();
}

FVoxelCoverageRect FVoxelViewManager::SurfaceCoverageRect(const FVoxelSurfaceTileKey& InKey) const
{
	const int32 Side = VoxelViewLod::SurfaceSide(Module.GetViewSettings().Lod, InKey.Level);
	const FIntPoint Min = InKey.Coordinate * Side;
	return { Min, Min + FIntPoint(Side, Side) };
}

FVoxelCoverageRect FVoxelViewManager::MacroCoverageRect(const FVoxelMacroTileKey& InKey) const
{
	const int32 Side = VoxelViewLod::MacroSide(Module.GetViewSettings().Lod, InKey.Level);
	const FIntPoint Min = InKey.Coordinate * Side;
	return { Min, Min + FIntPoint(Side, Side) };
}

void FVoxelViewManager::GatherReadyWantedFineBoxes(TArray<FVoxelCoverageBox>& OutCoverage) const
{
	OutCoverage.Reset();
	OutCoverage.Reserve(FineReady.Num());
	for (const FIntVector& Key : FineReady)
	{
		if (GetInputRoot().FineWanted.Contains(Key) && VisibleTerrainNodes.Contains({Key, 0}) &&
			IsFinePresented(Key)) OutCoverage.Add(FineCoverageBox(Key));
	}
}

void FVoxelViewManager::GatherReadyWantedSurfaceRects(TArray<FVoxelCoverageRect>& OutCoverage) const
{
	OutCoverage.Reset();
	OutCoverage.Reserve(SurfaceReady.Num());
	for (const FVoxelSurfaceTileKey& Key : SurfaceReady)
	{
		FVoxelViewSourceId SourceId = SurfaceSources.FindRef(Key);
		if (GetInputRoot().SurfaceWanted.Contains(Key) && SourceId && !Publisher->IsHidden(SourceId) &&
			Publisher->IsCommitted(SourceId)) OutCoverage.Add(SurfaceCoverageRect(Key));
	}
}

void FVoxelViewManager::GatherReadyWantedMacroRects(TArray<FVoxelCoverageRect>& OutCoverage) const
{
	OutCoverage.Reset();
	OutCoverage.Reserve(MacroReady.Num());
	for (const FVoxelMacroTileKey& Key : MacroReady)
	{
		FVoxelViewSourceId SourceId = MacroSources.FindRef(Key);
		if (GetInputRoot().MacroWanted.Contains(Key) && SourceId && !Publisher->IsHidden(SourceId) &&
			Publisher->IsCommitted(SourceId)) OutCoverage.Add(MacroCoverageRect(Key));
	}
}

void FVoxelViewManager::GatherCurrentRenderDomainRects(TArray<FVoxelCoverageRect>& OutCoverage) const
{
	OutCoverage.Reset();
	OutCoverage.Reserve(GetInputRoot().FineWanted.Num() + GetInputRoot().SurfaceWanted.Num() + GetInputRoot().MacroWanted.Num());
	for (const FIntVector& Key : GetInputRoot().FineWanted) OutCoverage.Add(FineCoverageRect(Key));
	for (const FVoxelSurfaceTileKey& Key : GetInputRoot().SurfaceWanted) OutCoverage.Add(SurfaceCoverageRect(Key));
	for (const FVoxelMacroTileKey& Key : GetInputRoot().MacroWanted) OutCoverage.Add(MacroCoverageRect(Key));
}

bool FVoxelViewManager::IsFineReplacementReady(const FIntVector& InKey) const
{
	FCoveragePassSnapshot Snapshot;
	BuildCoveragePassSnapshot(Snapshot);
	return IsFineReplacementReady(InKey, Snapshot);
}

bool FVoxelViewManager::IsSurfaceReplacementReady(const FVoxelSurfaceTileKey& InKey) const
{
	FCoveragePassSnapshot Snapshot;
	BuildCoveragePassSnapshot(Snapshot);
	return IsSurfaceReplacementReady(InKey, Snapshot);
}

bool FVoxelViewManager::IsMacroReplacementReady(const FVoxelMacroTileKey& InKey) const
{
	FCoveragePassSnapshot Snapshot;
	BuildCoveragePassSnapshot(Snapshot);
	return IsMacroReplacementReady(InKey, Snapshot);
}

bool FVoxelViewManager::IsFineInsideRenderDomain(const FIntVector& InKey) const
{
	const auto Bounds = FineCoverageBox(InKey);
	return CoverageIndex.AnyRecord(Bounds.Min, Bounds.Max, [](const FVoxelCoverageRecord& Record) { return Record.bWanted; });
}

bool FVoxelViewManager::IsSurfaceInsideRenderDomain(const FVoxelSurfaceTileKey& InKey) const
{
	const auto Bounds = FVoxelCoverageBox{FIntVector(SurfaceCoverageRect(InKey).Min.X, SurfaceCoverageRect(InKey).Min.Y, MIN_int32 + 1), FIntVector(SurfaceCoverageRect(InKey).Max.X, SurfaceCoverageRect(InKey).Max.Y, MAX_int32)};
	return CoverageIndex.AnyRecord(Bounds.Min, Bounds.Max, [](const FVoxelCoverageRecord& Record) { return Record.bWanted; });
}

bool FVoxelViewManager::IsMacroInsideRenderDomain(const FVoxelMacroTileKey& InKey) const
{
	const auto Bounds = FVoxelCoverageBox{FIntVector(MacroCoverageRect(InKey).Min.X, MacroCoverageRect(InKey).Min.Y, MIN_int32 + 1), FIntVector(MacroCoverageRect(InKey).Max.X, MacroCoverageRect(InKey).Max.Y, MAX_int32)};
	return CoverageIndex.AnyRecord(Bounds.Min, Bounds.Max, [](const FVoxelCoverageRecord& Record) { return Record.bWanted; });
}

void FVoxelViewManager::MarkCoverageDirty()
{
	if (GetInputRoot().bInitialLayout)
	{
		bInitialLayoutDirty = true;
		return;
	}
	bCoverageDirty = true;
	bCoverageDirtyFull = true;
	DirtyCoverageRects.Reset();
}

void FVoxelViewManager::MarkCoverageDirty(const FVoxelCoverageRect& InBounds)
{
	if (GetInputRoot().bInitialLayout)
	{
		bInitialLayoutDirty = true;
		return;
	}
	if (!InBounds.IsValid())
	{
		MarkCoverageDirty();
		return;
	}
	bCoverageDirty = true;
	if (bCoverageDirtyFull) return;
	RefreshIndexedCoverage(InBounds);
	MergeCoverageRect(DirtyCoverageRects, InBounds);
}

void FVoxelViewManager::MergeCoverageRect(TArray<FVoxelCoverageRect>& InOutRects, const FVoxelCoverageRect& InBounds)
{
	FVoxelCoverageRect Merged{InBounds.Min - FIntPoint(1, 1),
		InBounds.Max + FIntPoint(1, 1)};
	for (const FVoxelCoverageRect& Existing : InOutRects)
	{
		check(Existing.IsValid());
	}
	const auto Contains = [](const FVoxelCoverageRect& Outer, const FVoxelCoverageRect& Inner)
	{
		return Outer.Min.X <= Inner.Min.X && Outer.Min.Y <= Inner.Min.Y &&
			Outer.Max.X >= Inner.Max.X && Outer.Max.Y >= Inner.Max.Y;
	};
	int32 FirstMerged = INDEX_NONE;
	bool bMergedAny;
	do
	{
		bMergedAny = false;
		for (int32 Index = 0; Index < InOutRects.Num(); ++Index)
		{
			FVoxelCoverageRect& Existing = InOutRects[Index];
			if (!Existing.IsValid() || !Merged.Intersects(Existing))
			{
				continue;
			}
			// 弯曲的交接带不能合成包围矩形，否则会冻结两段之间无变化的地形。
			const bool bSharedXSpan = Merged.Min.X == Existing.Min.X && Merged.Max.X == Existing.Max.X;
			const bool bSharedYSpan = Merged.Min.Y == Existing.Min.Y && Merged.Max.Y == Existing.Max.Y;
			if (!bSharedXSpan && !bSharedYSpan && !Contains(Merged, Existing) && !Contains(Existing, Merged)) continue;
			Merged.Min.X = FMath::Min(Merged.Min.X, Existing.Min.X);
			Merged.Min.Y = FMath::Min(Merged.Min.Y, Existing.Min.Y);
			Merged.Max.X = FMath::Max(Merged.Max.X, Existing.Max.X);
			Merged.Max.Y = FMath::Max(Merged.Max.Y, Existing.Max.Y);
			FirstMerged = FirstMerged == INDEX_NONE ? Index : FMath::Min(FirstMerged, Index);
			Existing = {};
			bMergedAny = true;
		}
	}
	while (bMergedAny);
	if (FirstMerged == INDEX_NONE)
	{
		InOutRects.Add(Merged);
		return;
	}
	int32 Write = FirstMerged;
	InOutRects[Write++] = Merged;
	for (int32 Read = FirstMerged + 1; Read < InOutRects.Num(); ++Read)
	{
		if (InOutRects[Read].IsValid())
		{
			if (Write != Read) InOutRects[Write] = InOutRects[Read];
			++Write;
		}
	}
	InOutRects.SetNum(Write, EAllowShrinking::No);
}

void FVoxelViewManager::InvalidateCoverageCommitGate()
{
	check(CoverageCommitGateRevision <= MAX_uint64 - 2);
	CoverageCommitGateRevision += 2;
	if (Publisher) Publisher->InvalidateCommitReadiness();
}

void FVoxelViewManager::ExpandActiveCoverage(const FVoxelCoverageRect& InBounds)
{
	if (bActiveCoverageFull) return;
	if (!InBounds.IsValid())
	{
		bActiveCoverageFull = true;
		InvalidateCoverageCommitGate();
		return;
	}
	if (CoverageAffects(InBounds)) return;
	MergeCoverageRect(ActiveDirtyCoverageRects, InBounds);
	InvalidateCoverageCommitGate();
}

void FVoxelViewManager::ApplyInterestDelta(const FVoxelInterestDelta& InDelta)
{
	if (GetViewInterest().PublicationInputs)
	{
		// Index, dirty scopes and retirement events are applied by bounded input cursors.
		QueuedInterestSnapshot = Module.GetDesiredInterestSnapshot();
		bTerrainBuildStageDirty = true;
		bHeightfieldTopologyDirty |= !InDelta.AddedSurface.IsEmpty() || !InDelta.RemovedSurface.IsEmpty() ||
			!InDelta.AddedMacro.IsEmpty() || !InDelta.RemovedMacro.IsEmpty();
		return;
	}
	for (const auto& Key : InDelta.RemovedFine) QueueRetirement({4, Key, 0});
	for (const auto& Key : InDelta.RemovedSurface) QueueRetirement({2, Key.Coordinate, Key.Level});
	for (const auto& Key : InDelta.RemovedMacro) QueueRetirement({3, Key.Coordinate, Key.Level});
	for (const auto& Key : InDelta.ChangedGeometry)
	{
		if (const auto* Geometry = GetViewInterest().Geometry.Find(Key))
		{
			FString Error;
			if (!Module.GetRuntime()->GetChangeHierarchy().RegisterGeometry(*Geometry, Error))
			{
				QueuedInterestSnapshot = Module.GetDesiredInterestSnapshot();
				return;
			}
			FIntVector Min, Max;
			if (Key.TryBounds(Geometry->WorldMinZ, Geometry->WorldMaxZ, Min, Max))
				MarkCoverageDirty({FIntPoint(Min.X, Min.Y), FIntPoint(Max.X, Max.Y)});
			bHeightfieldTopologyDirty |= Key.IsColumn();
		}
	}
	bTerrainBuildStageDirty = true;
	RefreshTerrainBuildStage();
	bHeightfieldTopologyDirty |= !InDelta.AddedSurface.IsEmpty() || !InDelta.RemovedSurface.IsEmpty() || !InDelta.AddedMacro.IsEmpty() || !InDelta.RemovedMacro.IsEmpty();
	if (bCoverageDirtyFull || !InDelta.bVisualPartitionChanged) return;
	for (const FIntVector& Key : InDelta.AddedFine) MarkCoverageDirty(FineCoverageRect(Key));
	for (const FIntVector& Key : InDelta.RemovedFine) MarkCoverageDirty(FineCoverageRect(Key));
	for (const FVoxelSurfaceTileKey& Key : InDelta.AddedSurface) MarkCoverageDirty(SurfaceCoverageRect(Key));
	for (const FVoxelSurfaceTileKey& Key : InDelta.RemovedSurface) MarkCoverageDirty(SurfaceCoverageRect(Key));
	for (const FVoxelMacroTileKey& Key : InDelta.AddedMacro) MarkCoverageDirty(MacroCoverageRect(Key));
	for (const FVoxelMacroTileKey& Key : InDelta.RemovedMacro) MarkCoverageDirty(MacroCoverageRect(Key));
}

bool FVoxelViewManager::CoverageAffects(const FVoxelCoverageRect& InBounds) const
{
	return bActiveCoverageFull ||
		VoxelCoverage::IntersectsAny2D(InBounds, ActiveDirtyCoverageRects);
}

void FVoxelViewManager::RetryActiveCoverage()
{
	bCoverageRetryRequested = true;
	if (bActiveCoverageFull || ActiveDirtyCoverageRects.IsEmpty())
	{
		MarkCoverageDirty();
		return;
	}
	bCoverageDirty = true;
	if (bCoverageDirtyFull) return;
	DirtyCoverageRects.Append(ActiveDirtyCoverageRects);
}

FVoxelCoverageRect FVoxelViewManager::PublishGroupCoverageRect(const FVoxelPublishGroupKey& InKey) const
{
	const auto Bounds = FVoxelPublishGroupPlanner::OwnershipBounds(InKey, Module.BlockSize(), Module.GetViewSettings().Lod);
	if (!Bounds.IsValid) return {};
	return {
		FIntPoint(FMath::FloorToInt(Bounds.Min.X / Module.BlockSize()), FMath::FloorToInt(Bounds.Min.Y / Module.BlockSize())),
		FIntPoint(FMath::CeilToInt(Bounds.Max.X / Module.BlockSize()), FMath::CeilToInt(Bounds.Max.Y / Module.BlockSize()))};
}

void FVoxelViewManager::MarkPublishGroupCoverageDirty(const FVoxelPublishGroupKey& InKey)
{
	const FVoxelCoverageRect Rect = PublishGroupCoverageRect(InKey);
	if (!Rect.IsValid())
	{
		MarkCoverageDirty();
		return;
	}
	// 覆盖 pass 内不改写覆盖索引，避免同 pass 冻结的提交校验被自身刷新作废。
	if (CoverageContinuation.IsValid() || bCoverageReadScope)
	{
		MergeCoverageRect(FailedPublishCoverageRects, Rect);
		return;
	}
	MarkCoverageDirty(Rect);
}

void FVoxelViewManager::MarkPublishGroupCoverageDirty(const FGuid& InGroup)
{
	const FVoxelPublishGroupKey* Key = ActiveCoveragePublishGroups.FindKey(InGroup);
	if (!Key) Key = OpenPublishGroups.FindKey(InGroup);
	if (!Key)
	{
		MarkCoverageDirty();
		return;
	}
	MarkPublishGroupCoverageDirty(*Key);
}

FGuid FVoxelViewManager::BeginPublishGroup(const FVoxelPublishGroupKey& InKey)
{
	auto& Groups = bCoverageReadScope ? ActiveCoveragePublishGroups : OpenPublishGroups;
	if (const FGuid* Existing = Groups.Find(InKey))
		return *Existing;
	if (bCoverageReadScope)
		if (const FGuid* Existing = OpenPublishGroups.Find(InKey))
		{
			const FGuid Group = *Existing;
			OpenPublishGroups.Remove(InKey);
			Groups.Add(InKey, Group);
			return Group;
		}
	const FGuid Group = Publisher->BeginGroup(InKey);
	Groups.Add(InKey, Group);
	return Group;
}

bool FVoxelViewManager::ShouldDeferCoverage(const FVoxelCoverageRect& InBounds) const
{
	if (!CoverageContinuation.IsValid() || bCoverageReadScope) return false;
	const FVoxelCoverageRect Halo{InBounds.Min - FIntPoint(16), InBounds.Max + FIntPoint(16)};
	return CoverageAffects(Halo);
}

bool FVoxelViewManager::ShouldDeferCoverage(const FVoxelTaskStamp& InStamp) const
{
	if (!CoverageContinuation.IsValid() || bCoverageReadScope) return false;
	if (InStamp.bHasGeometryIdentity)
	{
		FIntVector Min, Max;
		if (!InStamp.GeometryIdentity.Key.TryBounds(InStamp.GeometryIdentity.WorldMinZ, InStamp.GeometryIdentity.WorldMaxZ, Min, Max)) return true;
		return ShouldDeferCoverage(FVoxelCoverageRect{FIntPoint(Min.X, Min.Y), FIntPoint(Max.X, Max.Y)});
	}
	return ShouldDeferCoverage(FineCoverageRect(InStamp.Section));
}

FVoxelCoverageRect FVoxelViewManager::CoverageBounds(const FVoxelTaskStamp& InStamp) const
{
	if (!InStamp.bHasGeometryIdentity) return FineCoverageRect(InStamp.Section);
	FIntVector Min, Max;
	if (!InStamp.GeometryIdentity.Key.TryBounds(InStamp.GeometryIdentity.WorldMinZ, InStamp.GeometryIdentity.WorldMaxZ, Min, Max)) return {};
	return {FIntPoint(Min.X, Min.Y), FIntPoint(Max.X, Max.Y)};
}

void FVoxelViewManager::ResolveCoverageVisibility()
{
	{
		FScopedCoverageGateRead ReadScope(bCoverageReadScope, CoverageCommitGateRevision);
		auto Steps = GetInputRoot().bInitialLayout ? ResolveInitialLayoutSteps() : ResolveCoverageVisibilitySteps();
		while (!Steps.IsComplete())
			Steps.Resume();
	}
	if (!CoverageContinuation.IsValid())
	{
		for (const FVoxelCoverageRect& Rect : FailedPublishCoverageRects)
			MarkCoverageDirty(Rect);
		FailedPublishCoverageRects.Reset();
	}
}

bool FVoxelViewManager::CommitTerrainOwnership(const FVoxelPublishGroupKey& InKey, const TConstArrayView<FVoxelViewKey> InTarget)
{
	// 每代提交替换此 owner 当前的完整节点集，包括前代在快照形成后才提交的节点。
	TArray<FVoxelViewKey>& Current = VisibleTerrainNodesByGroup.FindOrAdd(InKey);
	bool bChanged = false;
	for (const FVoxelViewKey& Node : Current)
		if (!InTarget.Contains(Node))
		{
			bChanged |= VisibleTerrainNodes.Remove(Node) > 0;
			IndexCoverage(Node);
		}
	for (const FVoxelViewKey& Node : InTarget)
		if (!VisibleTerrainNodes.Contains(Node))
		{
			VisibleTerrainNodes.Add(Node);
			bChanged = true;
		}
	for (const auto& Node : InTarget)
		IndexCoverage(Node);
	Current = TArray<FVoxelViewKey>(InTarget);
	if (Current.IsEmpty())
		VisibleTerrainNodesByGroup.Remove(InKey);
	return bChanged;
}

void FVoxelViewManager::QueueRetirement(const FVoxelPublishGroupKey& InKey)
{
	if (!RetirementIndices.Contains(InKey))
		RetirementIndices.Add(InKey, RetirementQueue.Add(InKey));
}

void FVoxelViewManager::RemoveRetirement(const FVoxelPublishGroupKey& InKey)
{
	const auto* Found = RetirementIndices.Find(InKey);
	if (!Found)
		return;
	const int32 Index = *Found;
	RetirementIndices.Remove(InKey);
	RetirementQueue.RemoveAtSwap(Index, 1, EAllowShrinking::No);
	if (RetirementQueue.IsValidIndex(Index))
		RetirementIndices.FindChecked(RetirementQueue[Index]) = Index;
	RetirementCursor = RetirementQueue.IsEmpty() ? 0 : RetirementCursor % RetirementQueue.Num();
}


bool FVoxelViewManager::OnTask(FVoxelTaskResult&& InResult)
{
	if (bStopRequested || Module.GetWorldState() == EVoxelWorldState::Closing) return true;
	if (InResult.OverlayReadResult && !Module.IsOverlayReadCurrent(*InResult.OverlayReadResult))
	{
		++TerrainWorkMetrics.Stale;
		InResult.bCanceled = true;
		InResult.bSuccess = false;
	}
	if (InResult.bCanceled)
		++TerrainWorkMetrics.Canceled;
	if (InResult.Stamp.WorldEpoch != WorldEpoch)
		++TerrainWorkMetrics.Stale;
	if (ShouldDeferCoverage(InResult.Stamp) && InResult.bSuccess && !InResult.bCanceled && InResult.Stamp.WorldEpoch == WorldEpoch &&
		(InResult.Kind == EVoxelTaskKind::BuildFineMesh || InResult.Kind == EVoxelTaskKind::BuildSurface ||
			InResult.Kind == EVoxelTaskKind::BuildMacro))
	{
		DeferredCoverageResults.Add(MoveTemp(InResult));
		return true;
	}
	if (InResult.Stamp.WorldEpoch != WorldEpoch || InResult.bCanceled || !InResult.bSuccess)
	{
		if (InResult.Stamp.WorldEpoch == WorldEpoch && !InResult.bCanceled && !InResult.bSuccess)
		{
			Scheduler.ObserveDemand(InResult.Kind, InResult.Stamp, EVoxelTaskBlockReason::TerminalFailure);
			UE_LOG(LogTemp, Warning, TEXT("Voxel representation task failed: kind=%d error=%s"), static_cast<int32>(InResult.Kind), *InResult.Error);
		}
		return InResult.Kind == EVoxelTaskKind::BuildFineMesh ||
			   InResult.Kind == EVoxelTaskKind::BuildSurface || InResult.Kind == EVoxelTaskKind::BuildWater || InResult.Kind == EVoxelTaskKind::BuildMacro;
	}

	switch (InResult.Kind)
	{
	case EVoxelTaskKind::BuildFineMesh:
		if (PublishFine(InResult))
			MarkCoverageDirty(FineCoverageRect(InResult.Stamp.Section));
		return true;
	case EVoxelTaskKind::BuildSurface:
		if (InResult.Surface && GetInputRoot().SurfaceWanted.Contains(InResult.Stamp.SurfaceKey) && PublishSurface(InResult))
		{
			const FVoxelSurfaceTileKey Key = InResult.Stamp.SurfaceKey;
			MarkCoverageDirty(SurfaceCoverageRect(Key));
			if (InResult.Water)
				WaterData.Add(Key, InResult.Water);
			else
				WaterData.Remove(Key);
		}
		return true;
	case EVoxelTaskKind::BuildWater:
		// 升级过程中已排队的旧 Water 任务只做丢弃。
		return true;
	case EVoxelTaskKind::BuildMacro:
		if (InResult.Macro && GetInputRoot().MacroWanted.Contains(InResult.Stamp.MacroKey) && PublishMacro(InResult))
		{
			MarkCoverageDirty(MacroCoverageRect(InResult.Stamp.MacroKey));
		}
		return true;
	default:
		return false;
	}
}

TSharedPtr<const FVoxelRemoteCoarseInput, ESPMode::ThreadSafe> FVoxelViewManager::GetRemoteCoarseInput(
	const FVoxelTerrainGeometry& InGeometry, const uint64 InRequiredRevision)
{
	const auto* Found = RemoteCoarseInputs.Find(InGeometry.Key);
	const bool bCurrent = Found && (*Found)->Geometry == InGeometry && (*Found)->Revision >= InRequiredRevision;
	if (bCurrent && (*Found)->bComplete) return *Found;
	const auto Type = InGeometry.Key.Representation == EVoxelTerrainRepresentation::Surface ?
		EVoxelRepresentationWireType::SurfaceProxy : EVoxelRepresentationWireType::MacroTerrain;
	Module.RequestRemoteRepresentation(Type, {InGeometry.Key.Coordinate, InGeometry.Key.Level},
		bCurrent ? (*Found)->Revision : InRequiredRevision, bCurrent ? uint32((*Found)->Fragments.Num()) : 0, &InGeometry);
	return nullptr;
}

bool FVoxelViewManager::ApplyRemoteRepresentation(const FVoxelRepresentationReply& InReply, const FVoxelTerrainGeometry& InExpected, FString& OutError)
{
	const auto Type = InReply.Type == EVoxelRepresentationWireType::SurfaceProxy ?
		EVoxelTerrainRepresentation::Surface : EVoxelTerrainRepresentation::Macro;
	const FVoxelTerrainSpatialKey Key{Type, InReply.Key.Coordinate, InReply.Key.Level};
	const auto* Geometry = GetViewInterest().Geometry.Find(Key);
	if (!Geometry || *Geometry != InExpected) { OutError.Reset(); return true; }
	auto Input = RemoteCoarseInputs.FindRef(Key);
	if (InReply.Kind == EVoxelRepresentationReplyKind::Retry)
	{
		if (Input && Input->Revision < InReply.Revision) RemoteCoarseInputs.Remove(Key);
		OutError.Reset();
		return true;
	}
	if (InReply.Kind == EVoxelRepresentationReplyKind::Rejected)
	{
		const auto Kind = Type == EVoxelTerrainRepresentation::Surface ? EVoxelTaskKind::GenerateSurface : EVoxelTaskKind::GenerateMacro;
		Scheduler.ObserveDemand(Kind, MakeRepresentationStamp(*Geometry, InReply.Revision), EVoxelTaskBlockReason::TerminalFailure);
		OutError.Reset();
		return true;
	}
	if (Input && Input->Geometry == *Geometry && Input->Revision > InReply.Revision) { OutError.Reset(); return true; }
	if (!Input || Input->Geometry != *Geometry || Input->Revision != InReply.Revision)
	{
		if (InReply.Part != 0) { RemoteCoarseInputs.Remove(Key); OutError.Reset(); return true; }
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
		if (!Scheduler.GetTerrainResources()->Acquire(Scheduler.GetControlConsumer(), EVoxelTerrainResourcePool::Input,
			VoxelBoundedAllocation::WorkerSharedBytes<FVoxelRemoteCoarseInput>(), Lease))
		{ OutError = TEXT("Remote terrain input capacity deferred"); return false; }
		Input = VoxelBoundedAllocation::MakeWorkerShared<FVoxelRemoteCoarseInput>(Lease);
		Input->MetadataLease = Lease;
		Input->Geometry = *Geometry;
		Input->Revision = InReply.Revision;
		RemoteCoarseInputs.Add(Key, Input);
	}
	if (Input->bComplete || InReply.Part < uint32(Input->Fragments.Num())) { OutError.Reset(); return true; }
	if (InReply.Part != uint32(Input->Fragments.Num())) { OutError = TEXT("Sparse overlay part has a gap"); return false; }
	if (InReply.bLastPart)
	{
		auto& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
		const FIntPoint Column(Key.Coordinate.X, Key.Coordinate.Y);
		const bool bSurface = Type == EVoxelTerrainRepresentation::Surface;
		const uint64 Current = bSurface ? Hierarchy.GetSurfaceRevision({Column, Key.Level}) : Hierarchy.GetMacroRevision({Column, Key.Level});
		if (Current > InReply.Revision) { RemoteCoarseInputs.Remove(Key); OutError.Reset(); return true; }
		if (Current < InReply.Revision && !(bSurface ? Hierarchy.SetSurfaceRevision({Column, Key.Level}, InReply.Revision, OutError) :
			Hierarchy.SetMacroRevision({Column, Key.Level}, InReply.Revision, OutError)))
		{
			if (Hierarchy.GetLastResourceAdmission() == EVoxelTerrainResourceAdmission::CapacityBlocked)
				OutError = TEXT("Remote terrain input capacity deferred");
			return false;
		}
	}
	if (InReply.Kind == EVoxelRepresentationReplyKind::Unchanged)
	{
		if (InReply.Part || !InReply.bLastPart || !InReply.DataView().IsEmpty())
		{ OutError = TEXT("Invalid empty sparse overlay proof"); return false; }
	}
	else if (InReply.Kind == EVoxelRepresentationReplyKind::Data)
	{
		auto Body = InReply.SharedData;
		if (InReply.DataView().IsEmpty()) { OutError = TEXT("Missing sparse overlay body"); return false; }
		if (!Body)
		{
			TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> BodyLease;
			const uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelRepresentationReplyData>() +
				VoxelBoundedAllocation::ArrayBytes<uint8>(InReply.Data.Num());
			if (!Scheduler.GetTerrainResources()->Acquire(Scheduler.GetControlConsumer(), EVoxelTerrainResourcePool::Input, Bytes, BodyLease))
			{ OutError = TEXT("Remote terrain input capacity deferred"); return false; }
			auto Copy = VoxelBoundedAllocation::MakeWorkerShared<FVoxelRepresentationReplyData>(BodyLease);
			Copy->Lease = BodyLease;
			Copy->Bytes.Reserve(InReply.Data.Num());
			Copy->Bytes.Append(InReply.Data);
			Body = MoveTemp(Copy);
		}
		if (!Body->Lease || Body->Lease->Bytes() < VoxelBoundedAllocation::WorkerSharedBytes<FVoxelRepresentationReplyData>() + Body->Bytes.GetAllocatedSize())
		{ OutError = TEXT("Sparse overlay body is missing its reservation"); return false; }
		if (Input->Fragments.Num() == Input->Fragments.Max())
		{
			const int32 Count = FMath::Max(4, Input->Fragments.Num() * 2);
			const uint64 Fixed = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelRemoteCoarseInput>();
			const uint64 Capacity = VoxelBoundedAllocation::ArrayBytes<FVoxelRemoteCoarseFragment>(Count);
			if (!Input->MetadataLease->Resize(Fixed + Input->Fragments.GetAllocatedSize() + Capacity))
			{ OutError = TEXT("Remote terrain input capacity deferred"); return false; }
			Input->Fragments.Reserve(Count);
			verify(Input->MetadataLease->Resize(Fixed + Input->Fragments.GetAllocatedSize()));
		}
		Input->Fragments.Add({InReply.Serial, MoveTemp(Body)});
	}
	else { OutError = TEXT("Unknown sparse overlay response"); return false; }
	Input->bComplete = InReply.bLastPart;
	bTerrainBuildStageDirty = true;
	Scheduler.SetObservedTerrainStage(0);
	OutError.Reset();
	return true;
}

bool FVoxelViewManager::InvalidateRemoteRepresentations(const FVoxelRepresentationInvalidate& InInvalidate,
	int32& InOutCursor, FString& OutError, const int32 InMaximumEntries)
{
	if (InOutCursor < 0 || InOutCursor > InInvalidate.Entries.Num() || InInvalidate.Entries.IsEmpty() ||
		InInvalidate.Entries.Num() > 256 || InMaximumEntries <= 0)
	{
		OutError = TEXT("InvalidRequest: remote invalidation cursor or native count");
		return false;
	}
	auto& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
	for (int32 Processed = 0; InOutCursor < InInvalidate.Entries.Num() && Processed < InMaximumEntries; ++Processed)
	{
		const auto& Entry = InInvalidate.Entries[InOutCursor];
		const auto& Key = Entry.Geometry.Key;
		const auto* Desired = GetViewInterest().Geometry.Find(Key);
		if (!Desired || *Desired != Entry.Geometry)
		{
			++InOutCursor;
			continue;
		}
		const FVoxelCoverageRect Bounds = Key.Representation == EVoxelTerrainRepresentation::Surface ?
			SurfaceCoverageRect({FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level}) :
			MacroCoverageRect({FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level});
		if (ShouldDeferCoverage(Bounds))
		{
			OutError = TEXT("PlanningPending: original invalidation awaits coverage cut");
			return false;
		}
		bool bChanged = false;
		switch (Key.Representation)
		{
		case EVoxelTerrainRepresentation::Surface:
		{
			const FVoxelSurfaceTileKey Surface{FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level};
			if (Entry.Revision <= Hierarchy.GetSurfaceRevision(Surface)) break;
			if (!Hierarchy.SetSurfaceRevision(Surface, Entry.Revision, OutError)) return false;
			bChanged = true;
			break;
		}
		case EVoxelTerrainRepresentation::Macro:
		{
			const FVoxelMacroTileKey Macro{FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level};
			if (Entry.Revision <= Hierarchy.GetMacroRevision(Macro)) break;
			if (!Hierarchy.SetMacroRevision(Macro, Entry.Revision, OutError)) return false;
			bChanged = true;
			break;
		}
		default:
			OutError = TEXT("InvalidRequest: remote invalidation representation");
			return false;
		}
		if (bChanged)
		{
			bTerrainBuildStageDirty = true;
			Scheduler.SetObservedTerrainStage(0);
			InvalidateRepresentationKey(Key);
		}
		++InOutCursor;
	}
	if (InOutCursor < InInvalidate.Entries.Num())
	{
		OutError = TEXT("PlanningPending: original remote invalidation cursor");
		return false;
	}
	OutError.Reset();
	return true;
}

void FVoxelViewManager::InvalidateSection(const FIntVector& InKey)
{
	OnContentChanged(InKey);
	if (ShouldDeferCoverage(FineCoverageRect(InKey)))
	{
		++CoverageContentRevision;
		DeferredCoverageCallbacks.Enqueue({FineCoverageRect(InKey),
			[this, InKey]
			{
				InvalidateSection(InKey);
			}});
		return;
	}
	bTerrainBuildStageDirty = true;
	Scheduler.SetObservedTerrainStage(0);
	PrunePreparedData();
	InvalidateNeighbors(InKey);
	InvalidateFinePresentation(InKey);
	Scheduler.CancelSection(InKey);
	if (!Module.IsAuthority()) return;
	Module.GetRuntime()->GetChangeHierarchy().VisitAffectedKeys(InKey,
		[this](const FVoxelTerrainSpatialKey& Key) { InvalidateRepresentationKey(Key); });
}

void FVoxelViewManager::InvalidateRepresentationKeys(const FVoxelAffectedRepresentationKeys& InAffected)
{
	for (const auto& Key : InAffected.Surface)
		InvalidateRepresentationKey({EVoxelTerrainRepresentation::Surface, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0), Key.Level});
	for (const auto& Key : InAffected.Macro)
		InvalidateRepresentationKey({EVoxelTerrainRepresentation::Macro, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0), Key.Level});
}

void FVoxelViewManager::InvalidateRepresentationKey(const FVoxelTerrainSpatialKey& InKey)
{
	RemoteCoarseInputs.Remove(InKey);
	const FVoxelCoverageRect Bounds = InKey.Representation == EVoxelTerrainRepresentation::Surface ?
		SurfaceCoverageRect({FIntPoint(InKey.Coordinate.X, InKey.Coordinate.Y), InKey.Level}) :
		MacroCoverageRect({FIntPoint(InKey.Coordinate.X, InKey.Coordinate.Y), InKey.Level});
	if (ShouldDeferCoverage(Bounds))
	{
		++CoverageContentRevision;
		DeferredCoverageCallbacks.Enqueue({Bounds, [this, InKey] { InvalidateRepresentationKey(InKey); }});
		return;
	}
	bTerrainBuildStageDirty = true;
	Scheduler.SetObservedTerrainStage(0);
	if (InKey.Representation == EVoxelTerrainRepresentation::Surface)
	{
		const FVoxelSurfaceTileKey Key{FIntPoint(InKey.Coordinate.X, InKey.Coordinate.Y), InKey.Level};
		const bool bRelevant = GetInputRoot().SurfaceWanted.Contains(Key) || SurfaceReady.Contains(Key) || SurfaceSources.Contains(Key) || SurfaceData.Contains(Key);
		SurfaceRevisions.Remove(Key);
		bHeightfieldTopologyDirty |= SurfaceReady.Remove(Key) > 0;
		if (bRelevant) MarkCoverageDirty(SurfaceCoverageRect(Key));
		SurfaceData.Remove(Key);
		WaterData.Remove(Key);
	}
	else if (InKey.Representation == EVoxelTerrainRepresentation::Macro)
	{
		const FVoxelMacroTileKey Key{FIntPoint(InKey.Coordinate.X, InKey.Coordinate.Y), InKey.Level};
		const bool bRelevant = GetInputRoot().MacroWanted.Contains(Key) || MacroReady.Contains(Key) || MacroSources.Contains(Key) || MacroData.Contains(Key);
		MacroRevisions.Remove(Key);
		bHeightfieldTopologyDirty |= MacroReady.Remove(Key) > 0;
		if (bRelevant) MarkCoverageDirty(MacroCoverageRect(Key));
		MacroData.Remove(Key);
	}
}

void FVoxelViewManager::InvalidateNeighbors(const FIntVector& InKey)
{
	if (ShouldDeferCoverage(FineCoverageRect(InKey)))
	{
		++CoverageContentRevision;
		DeferredCoverageCallbacks.Enqueue({FineCoverageRect(InKey),
			[this, InKey]
			{
				InvalidateNeighbors(InKey);
			}});
		return;
	}
	WakeFineShardNaturalProofs(InKey);
	bTerrainBuildStageDirty = true;
	Scheduler.SetObservedTerrainStage(0);
	TSet<FIntVector> Neighbors;
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		for (const int32 Sign : {-1, 1})
		{
			FIntVector Key = InKey;
			Key[Axis] += Sign;
			if (!GetInputRoot().FineWanted.Contains(Key) && !FineReady.Contains(Key))
				continue;
			const bool bRemoved = FineReady.Remove(Key) > 0;
			if (bRemoved)
				MarkCoverageDirty(FineCoverageRect(Key));
			InvalidateFinePresentation(Key);
			Neighbors.Add(Key);
		}
	}
	if (Neighbors.IsEmpty())
		return;
	Scheduler.CancelMatching(
		[&Neighbors](const EVoxelTaskKind Kind, const FVoxelTaskStamp& Stamp)
		{
			return Kind == EVoxelTaskKind::BuildFineMesh && Neighbors.Contains(Stamp.Section);
		});
}

void FVoxelViewManager::Reset()
{
	FString Error;
	const bool bReset = TryResetForWorldStop(Error);
	ensureMsgf(bReset, TEXT("Voxel view retirement incomplete: %s"), *Error);
}

bool FVoxelViewManager::TryResetForWorldStop(FString& OutError)
{
	if (bStopComplete) return true;
	if (bStopInProgress) { OutError = TEXT("Voxel retirement is already in progress"); return false; }
	TGuardValue<bool> Stopping(bStopInProgress, true);
	bStopRequested = true;
	Publisher->BeginWorldStop();
	if (!bStopPrepared)
	{
		CancelInterestWorkspace();
		ReleaseInterestWorkspace(CommittedWorkspaceEvents);
		ResetRetirementContinuation();
		while (!FineShardSlots.IsEmpty()) RetireFineShard(FineShardSlots.CreateConstIterator().Key());
		FineShardSlots.Empty();
		FineShardSlotOrder.Empty();
		FineShardAdmissionSelection.Reset();
		for (int32 Stage = 0; Stage < 2; ++Stage)
		{
		}
		FineShardPresentationSelection.Reset();
		for (auto& Queue : FinePresentationQueues) Queue.Empty();
		for (auto& Queue : FineShardWorkQueues) { Queue.Slots.Empty(); Queue.Cursor = 0; }
		FineShardBackingLease.Reset();
		FineShardBackingCapacity = FineShardBackingRejectedCount = 0;
		FineShardBackingReleaseVersion = 0;
		FineShardBackingAdmission = EVoxelTerrainResourceAdmission::Granted;
		FineShardAdmissionInputs.Reset();
		CriticalFineShardAdmissions = {};
		BackgroundFineShardAdmissions = {};
		check(FineShardReadyCount == 0);
		NextFineAdmissionBand = 1;
		FineMovementAdmissionCursor = 0;
		FineShardScanSerial = 0;
		FineShardAdmissionScans = 0;
		FineShardAdmissionAttempts = 0;
		FineAirProofAccepted = 0;
		FineEnclosedProofAccepted = 0;
		FineShardReadyAttempts = 0;
		FineShardPresentationCursor = 0;
		ConsecutiveFineMovementPreparations = 0;
		check(TaskOwnerIncarnation != MAX_uint64);
		++TaskOwnerIncarnation;
		CoverageIndexRetries.Empty();
		CoverageIndexRetryLease.Reset();
		CoverageIndexRetryCapacity = CoverageIndexRetryCursor = 0;
		BindCoverageIndexResources();
		RepresentationAttempts.Reset();
		InitialLayoutContinuation.Reset();
		bInitialLayoutDirty = true;
		CoverageContinuation.Reset();
		InvalidateCoverageCommitGate();
		CommitGateQueriedFrames = 0;
		CommitGateClosedFrames = 0;
		CommitGateQueryCount = 0;
		CommitGateClosedQueryCount = 0;
		CommitGateQueryFrame = MAX_uint64;
		CommitGateClosedFrame = MAX_uint64;
		CommitGateConsecutiveClosedFrames = 0;
		CoveragePassFirstFrame = 0;
		for (uint64& Count : CoveragePassFrameBuckets) Count = 0;
		FailedPublishCoverageRects.Reset();
		CoverageInterestSnapshot.Reset();
		bCoverageDrainPending = false;
		bCoverageReadScope = false;
		CoverageCommitGateRevision &= ~uint64(1);
		bCoverageRetryRequested = false;
		ReleaseInputRoot(CoverageInputRoot);
		ReleaseInputRoot(AppliedInputRoot);
		DeferredCoverageResults.Reset();
		DeferredCoverageResultCursor = 0;
		DeferredCoverageCallbacks.Empty();
		GeometryMetrics.Reset();
		PresentedGeometryMetrics.Reset();
		TerrainWorkMetrics = {};
		bTerrainBuildStageDirty = true;
		Scheduler.SetObservedTerrainStage(0);
		for (const TPair<FVoxelSurfaceTileKey, FVoxelViewSourceId>& Pair : SurfaceSources)
		{
			if (Pair.Value)
				Publisher->Forget(Pair.Value);
		}
		for (const TPair<FVoxelSurfaceTileKey, FVoxelViewSourceId>& Pair : WaterSources)
		{
			if (Pair.Value)
				Publisher->Forget(Pair.Value);
		}
		for (const TPair<FVoxelMacroTileKey, FVoxelViewSourceId>& Pair : MacroSources)
		{
			if (Pair.Value)
				Publisher->Forget(Pair.Value);
		}
		PreparedData.Reset();
		RemoteCoarseInputs.Reset();
		for (const auto& Entry : PreparedEnvironmentRetentions)
			Module.ReleaseGenerationFacts(MakeCoarseGenerationConsumer(Entry.Key.Stamp.GeometryIdentity, Entry.Key.Stamp));
		PreparedEnvironmentRetentions.Reset();
		PreparedDataBytes = 0;
		PendingDataBytes = 0;
		for (auto& Scans : DataScanIndices)
			Scans.Reset();
		for (auto& Scans : DataFrontierScanIndices)
			Scans.Reset();
		FineSectionsWithRenderableMesh.Reset();
		for (int32 Stage = 0; Stage < 2; ++Stage)
		{
			verify(AdmissionSelection[Stage].Reset());
			AdmissionAges[Stage].Empty();
			AdmissionAgeLeases[Stage].Reset();
			AdmissionAgeCapacities[Stage] = 0;
			AdmissionAgeCleanupCursors[Stage] = 0;
			bAdmissionAgeCapacityWaiting[Stage] = false;
			AdmissionAgeCapacityVersions[Stage] = 0;
			bServiceSelectionCapacityWaiting[Stage] = false;
			ServiceSelectionCapacityVersions[Stage] = 0;
			ServiceAdmissionKinds[Stage] = 0;
			for (int32 Kind = 0; Kind < 4; ++Kind)
			{
				ServiceAdmissionScans[Stage][Kind] = 0;
				AdmissionCostEstimates[Stage][Kind] = 0.0;
			}
		}
		GetInputRoot().FinePagePlan = {};
		PresentedFineSectionOwners.Reset();
		DirtyFinePages.Reset();
		PendingFinePages.Reset();
		bFinePresentationDirty = true;
		bHeightfieldTopologyDirty = true;
		FineRevisions.Reset();
		SurfaceSources.Reset();
		WaterSources.Reset();
		MacroSources.Reset();
		SurfaceRevisions.Reset();
		MacroRevisions.Reset();
		VisibleTerrainNodes.Reset();
		VisibleTerrainNodesByGroup.Reset();
		CoverageIndex.Reset();
		HeightfieldCoverageIndex.Reset();
		GetInputRoot().FineWanted.Reset();
		GetInputRoot().bInitialLayout = false;
		GetInputRoot().SurfaceWanted.Reset();
		GetInputRoot().MacroWanted.Reset();
		FineReady.Reset();
		SurfaceReady.Reset();
		MacroReady.Reset();
		SurfaceData.Reset();
		WaterData.Reset();
		MacroData.Reset();
		FineLastWanted.Reset();
		SurfaceLastWanted.Reset();
		MacroLastWanted.Reset();
		Admissions = {};
		PendingPublicationInputs.Reset();
		PendingInterestSnapshot.Reset();
		QueuedInterestSnapshot.Reset();
		AppliedInterestSnapshot.Reset();
		PendingInterestRevision = 0;
		bTaskPrioritiesDirty = false;
		InterestInputPhase = InterestInputCursor = 0;
		PendingFinePagePlan = {};
		PendingLayoutInvalidations.Reset();
		PriorityObservers.Reset();
		for (auto& Scans : AdmissionScanIndices)
			Scans.Reset();
		bStopPrepared = true;
	}
	if (!Publisher->TryResetForWorldStop(OutError)) return false;
	OpenPublishGroups.Reset();
	ActiveCoveragePublishGroups.Reset();
	AppliedInterestRevision = 0;
	LastActiveAdmissionKind = 4;
	LastActiveAdmissionPriority = MAX_int32;
	LastActiveDataKind = 4;
	AdmissionPriorities = {};
	LastResolvedFrontier = 0.0;
	MarkCoverageDirty();
	ActiveDirtyCoverageRects.Reset();
	bActiveCoverageFull = true;
	RetirementQueue.Reset();
	RetirementIndices.Reset();
	RetirementCursor = 0;
	NextRetireCheck = 0.0;
	LastRetireMilliseconds = 0.0;
	NextRepresentationDebugLog = 0.0;
	HeightfieldPublicationLogCursor = 0;
	bStopComplete = true;
	OutError.Reset();
	return true;
}

bool FVoxelViewManager::RequiresSectionData(const FIntVector& InKey) const
{
	return Publisher->GetTerrainRenderer().RequiresF0RuntimeData(InKey,
		[this](const FIntVector& Section, const FVoxelFineOwnerEvidence& Evidence)
		{
			return (Evidence.Owner.Kind == EVoxelFineOwnerKind::F1Plus && IsLatestFinePresented(Section)) ||
				Publisher->IsCurrentAtomEvidence(Section, Evidence);
		});
}

bool FVoxelViewManager::HasPrimaryRepresentation() const
{
	const auto Presented = CapturePresentedSnapshot();
	return Presented && (Presented->GetFineAtomCount() > 0 ||
		Presented->GetCoarseOwnerCount(EVoxelFineOwnerKind::Surface) > 0 || Presented->GetCoarseOwnerCount(EVoxelFineOwnerKind::Macro) > 0);
}

FVoxelRepresentationReadiness FVoxelViewManager::GetRepresentationReadiness() const
{
	FVoxelRepresentationReadiness Result;
	const auto Presented = CapturePresentedSnapshot();
	Result.PresentedFine = Presented ? Presented->GetFineAtomCount() : 0;
	Result.PresentedSurface = Presented ? Presented->GetCoarseOwnerCount(EVoxelFineOwnerKind::Surface) : 0;
	Result.PresentedMacro = Presented ? Presented->GetCoarseOwnerCount(EVoxelFineOwnerKind::Macro) : 0;
	return Result;
}

#if !UE_BUILD_SHIPPING
bool FVoxelViewManager::TryCountPublishedTerrainMeshes(int32& OutCount, uint64& OutSerial, uint64& OutScratchBytes,
	double& OutMilliseconds, FString& OutError) const
{
	return Publisher->GetTerrainRenderer().TryCountPublishedTerrainMeshes(OutCount, OutSerial, OutScratchBytes, OutMilliseconds, OutError);
}
#endif

FVoxelTerrainReadinessSnapshot FVoxelViewManager::CaptureTerrainReadiness() const
{
	const FVoxelInterestSet& Interest = GetViewInterest();
	FVoxelTerrainReadinessSnapshot Snapshot;
	Snapshot.WorldEpoch = WorldEpoch;
	Snapshot.PublicationRevision = Interest.PublicationRevision;
	Snapshot.FineLayoutRevision = FinePageLayoutRevision;
	Snapshot.bAdoptingInputs = bConsumingPublicationInputs;
	Snapshot.bInitialLayout = GetInputRoot().bInitialLayout;
	for (const auto& Pair : Interest.Sources)
	{
		Snapshot.Sources.Add(Pair.Key, Pair.Value.Source);
	}
	TSet<FIntVector> CountedFineSections;
	Snapshot.Targets.Reserve(Interest.Geometry.Num());
	for (const auto& Pair : Interest.Geometry)
	{
		FVoxelTerrainTargetReadiness& Target = Snapshot.Targets.AddDefaulted_GetRef();
		Target.Geometry = Pair.Value;
		const FVoxelTerrainSpatialKey& Key = Pair.Key;
		FVoxelViewSourceId SourceId;
		if (Key.Representation == EVoxelTerrainRepresentation::Fine)
		{
			const FVoxelFinePageKey Page{Key.Coordinate, Key.Level};
			TArray<FIntVector> Sections;
			FVoxelFinePagePlanner::GatherSections(Page, Sections);
			Target.RequiredSections = Sections.Num();
			Target.bMeshReady = !Sections.IsEmpty();
			Target.bKnownEmpty = !Sections.IsEmpty();
			Target.bNativeGeometryReady = !Sections.IsEmpty();
			const auto& Renderer = Publisher->GetTerrainRenderer();
			for (const FIntVector& Section : Sections)
			{
				const FVoxelSection* Data = Module.GetRuntime()->FindSection(Section);
				Target.bFailed |= Data && Data->Status == EVoxelSectionStatus::Failed;
				const auto* Actual = Renderer.FindPresentedNativeAtom(Section);
				const bool bPresented = Actual && IsFinePresentationCurrent(Actual->Evidence);
				const bool bPrepared = IsFineGeometryPrepared(Section);
				Target.bFailed |= IsFineReadinessTerminalFailure(Section, bPrepared, bPresented);
				if (!bPresented && Target.PresentationGate.IsNone())
				{
					const auto* Logical = Renderer.FindPresentedAtom(Section);
					const auto* Evidence = Actual ? &Actual->Evidence : Logical ? &Logical->Evidence : nullptr;
					if (Evidence && !IsFinePresentationCurrent(*Evidence))
					{
						const auto Geometry = StaticCastSharedPtr<const FVoxelFineShardEvidence>(Evidence->GeometryLease);
						if (!Geometry) Target.PresentationGate = TEXT("FineEvidenceMissing");
						else if (!Module.IsOverlayVersionCurrent(Geometry->OverlayVersion)) Target.PresentationGate = TEXT("FineOverlayProofStale");
						else if (Geometry->Attempt.Input.DataRevision != Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(Geometry->Attempt.Input.Shard))
							Target.PresentationGate = TEXT("FineShardRevisionStale");
						else Target.PresentationGate = TEXT("FineContentIdentityStale");
					}
					else if (Logical) Target.PresentationGate = TEXT("FineNativeAtomMissing");
					else if (bPrepared) Target.PresentationGate = TEXT("FineCommitPending");
				}
				// 当前版本的精细网格证明采样已完成，体素基座此时可能已经释放。
				const bool bShardDataReady = bPrepared || bPresented;
				Target.ReadySections += (Data && Data->Status == EVoxelSectionStatus::DataReady) || bShardDataReady ? 1 : 0;
				Target.PresentedSections += bPresented ? 1 : 0;
				Target.bMeshReady &= bPrepared || bPresented;
				Target.bPublishing |= bPrepared && !bPresented;
				const bool bNativeReady = bPresented;
				bool bAlreadyCounted = false;
				CountedFineSections.Add(Section, &bAlreadyCounted);
				if (!bAlreadyCounted)
				{
					++Snapshot.FineUniqueTargetAtoms;
					if (bNativeReady)
					{
						++Snapshot.FineUniqueNativeClassifiedAtoms;
						Snapshot.FineUniqueNativeNonemptyAtoms += Actual->DrawTriangles > 0 ? 1 : 0;
					}
				}
				Target.bKnownEmpty &= bNativeReady && Actual->DrawTriangles == 0;
				Target.bNativeGeometryReady &= bNativeReady;
				if (bNativeReady) Target.NativeTriangles += Actual->DrawTriangles;
			}
			Target.bDataReady = Target.RequiredSections > 0 && Target.ReadySections == Target.RequiredSections;
			Target.bPresented = Target.RequiredSections > 0 && Target.PresentedSections == Target.RequiredSections;
			Target.bVisible = Target.bPresented;
			Target.bNativeKnownEmpty = Target.bNativeGeometryReady && Target.NativeTriangles == 0;
		}
		else
		{
			FVoxelViewAdmission Admission;
			uint8 GroupKind = 0;
			switch (Key.Representation)
			{
			case EVoxelTerrainRepresentation::Surface:
				Admission.Kind = EVoxelViewAdmissionKind::Surface;
				Admission.SurfaceKey = {FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level};
				SourceId = SurfaceSources.FindRef(Admission.SurfaceKey);
				GroupKind = 2;
				break;
			case EVoxelTerrainRepresentation::Macro:
				Admission.Kind = EVoxelViewAdmissionKind::Macro;
				Admission.MacroKey = {FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level};
				SourceId = MacroSources.FindRef(Admission.MacroKey);
				GroupKind = 3;
				break;
			default:
				continue;
			}
			Target.bDataReady = IsAdmissionDataReady(Admission);
			if (const auto* Attempt = RepresentationAttempts.Find(Key)) Target.DataAdmissionGate = Attempt->DataAdmissionGate;
			if (Target.bDataReady) Target.DataAdmissionGate = TEXT("DataReady");
			else if (!Module.IsAuthority())
			{
				const auto Remote = RemoteCoarseInputs.FindRef(Key);
				const auto& Hierarchy = Module.GetRuntime()->GetChangeHierarchy();
				const uint64 Revision = Key.Representation == EVoxelTerrainRepresentation::Surface ?
					Hierarchy.GetSurfaceRevision(Admission.SurfaceKey) : Hierarchy.GetMacroRevision(Admission.MacroKey);
				if (!Remote) Target.DataAdmissionGate = TEXT("RemoteInputMissing");
				else if (Remote->Geometry != Target.Geometry || Remote->Revision < Revision) Target.DataAdmissionGate = TEXT("RemoteInputStale");
				else if (!Remote->bComplete) Target.DataAdmissionGate = TEXT("RemoteInputIncomplete");
			}
			Target.bMeshReady = IsAdmissionMeshReady(Admission);
			Target.bPresented = IsAdmissionPresented(Admission);
			Target.bFailed = IsAdmissionTerminalFailure(Admission);
			Target.bPublishing = Publisher->IsGroupBusy({GroupKind, Key.Coordinate, Key.Level});
			Target.bPresentationHidden = SourceId && Publisher->IsHidden(SourceId);
			if (const FVoxelTerrainGeometryMetrics* Metrics = GeometryMetrics.Find(Key))
			{
				Target.bKnownEmpty = Target.bMeshReady && Metrics->Geometry == Target.Geometry && Metrics->bGenerated && Metrics->Triangles == 0;
				Target.bMeshMetricsAvailable = Target.bMeshReady && Metrics->Geometry == Target.Geometry && Metrics->bGenerated;
				if (Target.bMeshMetricsAvailable)
				{
					Target.MeshVertices = Metrics->Vertices;
					Target.MeshTriangles = Metrics->Triangles;
					Target.MeshBytes = Metrics->MeshBytes;
				}
			}
			bool bFinalPartition = false;
			Target.bNativeGeometryReady = Target.bPresented && Publisher->GetPresentedTriangles(SourceId, Target.NativeTriangles, bFinalPartition);
			if (!Target.bNativeGeometryReady)
				Publisher->GetPresentedTriangles(SourceId, Target.RetainedCoarseTriangles, bFinalPartition, false);
			Target.bNativeKnownEmpty = Target.bNativeGeometryReady && bFinalPartition && GetInputRoot().bInitialLayout && Target.NativeTriangles == 0;
			Target.bKnownEmpty |= Target.bMeshReady && Target.bNativeKnownEmpty;
		}
		if (Key.Representation != EVoxelTerrainRepresentation::Fine)
			Target.bVisible = Target.bMeshReady && SourceId && !Publisher->IsHidden(SourceId) && Publisher->IsPresented(SourceId);
		if (!Target.bKnownEmpty && Target.bPresented && !Target.bNativeGeometryReady)
		{
			Target.bPresented = false;
			Target.PresentationGate = TEXT("NativePresentationPending");
		}
		if (!Target.bKnownEmpty && Target.bNativeGeometryReady && Target.NativeTriangles == 0)
		{
			Target.bPresented = false;
			Target.PresentationGate = TEXT("NativeCoverageEmpty");
		}
		Target.bVisible = Target.bPresented && Target.bNativeGeometryReady && Target.NativeTriangles > 0;
		if (Target.PresentationGate.IsNone())
		{
			Target.PresentationGate = Target.bFailed ? TEXT("Failed") : !Target.bDataReady ? TEXT("DataPending") :
				!Target.bMeshReady ? TEXT("MeshPending") : Target.bPresented ? TEXT("Presented") :
				Target.bPublishing ? TEXT("Publishing") : Target.bPresentationHidden ? TEXT("Hidden") : TEXT("Uncommitted");
		}
	}
	return Snapshot;
}

FVoxelPrimaryFineReadiness FVoxelViewManager::GetPrimaryFineReadiness(const TMap<FIntVector, FVoxelExactDemand>& InExact) const
{
	FVoxelPrimaryFineReadiness Result;
	const auto& Renderer = Publisher->GetTerrainRenderer();
	for (const auto& Pair : InExact)
	{
		if (!Pair.Value.bWarmupData || !Pair.Value.bFineRender) continue;
		++Result.Required;
		const bool bPrepared = IsFineGeometryPrepared(Pair.Key);
		const bool bPresented = IsLatestFinePresented(Pair.Key);
		const auto* Actual = Renderer.FindPresentedAtom(Pair.Key);
		Result.Ready += bPrepared;
		Result.Owned += bPresented;
		Result.Presented += bPresented;
		Result.Renderable += bPresented && Actual && !Actual->Evidence.bKnownEmpty;
		Result.PublicationPending += Renderer.IsLocked(Pair.Key);
		Result.bFailed |= IsFineReadinessTerminalFailure(Pair.Key, bPrepared, bPresented);
	}
	return Result;
}

FVoxelPrimaryFineReadiness FVoxelViewManager::GetFineRadiusReadiness(TConstArrayView<FIntVector> InFineKeys) const
{
	FVoxelPrimaryFineReadiness Result;
	const auto& Renderer = Publisher->GetTerrainRenderer();
	for (const FIntVector& Key : InFineKeys)
	{
		++Result.Required;
		const bool bPresented = IsLatestFinePresented(Key);
		const auto* Actual = Renderer.FindPresentedAtom(Key);
		const bool bPrepared = IsFineGeometryPrepared(Key);
		Result.Ready += bPrepared;
		Result.Owned += bPresented;
		Result.Presented += bPresented;
		Result.Renderable += bPresented && Actual && !Actual->Evidence.bKnownEmpty;
		Result.PublicationPending += Renderer.IsLocked(Key);
		Result.bFailed |= IsFineReadinessTerminalFailure(Key, bPrepared, bPresented);
	}
	return Result;
}
void FVoxelViewManager::AdvanceInterestInputs(const uint64 InRevision, TConstArrayView<FVector> InObservers)
{
	const double Deadline = TerrainDeadline(1.0);
	AdvanceCommittedInterestEvents(Deadline);
	if (CommittedWorkspaceEvents) return;
	const auto Latest = Module.GetDesiredInterestSnapshot();
	if (!Latest) return;
	QueuedInterestSnapshot = Latest;
	if (InterestWorkspace && InterestWorkspace->Snapshot->PublicationRevision != Latest->PublicationRevision)
		CancelInterestWorkspace();
	if (!InterestWorkspace && (!AppliedInterestSnapshot || AppliedInterestRevision != Latest->PublicationRevision ||
		Latest != Module.GetCurrentInterestSnapshot()))
	{
		if (!BeginInterestWorkspace(QueuedInterestSnapshot)) return;
		PriorityObservers = TArray<FVector>(InObservers);
	}
	AdvanceInterestWorkspace(Deadline);
	TryCommitInterestRoot();
	AdvanceCommittedInterestEvents(Deadline);
}
bool FVoxelViewManager::TryResolveFineWithoutMesh(const FIntVector& InSection, const uint64 InRevision)
{
	const FVoxelSection* Section = Module.GetRuntime()->FindSection(InSection);
	const TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry = Module.GetRegistry();
	if (!Section || Section->Status != EVoxelSectionStatus::DataReady || Section->CommittedRevision != InRevision ||
		!Section->HasMaterializedBase() || !Registry)
	{
		return false;
	}

	auto IsOccludingFullCube = [&Registry](const FVoxelBlockState& Block)
	{
		if (Block.IsAir())
		{
			return false;
		}
		const FVoxelRuntimeDefinition* Definition = Registry->Find(Block.TypeId);
		return Definition && Definition->Shape == EVoxelShapeKind::FullCube && Definition->bOccludes;
	};

	bool bAllAir = true;
	bool bFullyOccluding = true;
	for (int32 Index = 0; Index < VoxelBlock::Volume; ++Index)
	{
		const FVoxelBlockState& Block = Section->GetMaterializedBlock(Index);
		if (Block.IsAir())
		{
			bFullyOccluding = false;
			continue;
		}
		bAllAir = false;
		if (!IsOccludingFullCube(Block))
		{
			bFullyOccluding = false;
			break;
		}
	}

	if (!bAllAir && !bFullyOccluding)
	{
		return false;
	}

	if (bFullyOccluding)
	{
		for (int32 Face = 0; Face < 6; ++Face)
		{
			const int32 Axis = Face / 2;
			const int32 UAxis = (Axis + 1) % 3;
			const int32 VAxis = (Axis + 2) % 3;
			FIntVector NeighborKey = InSection;
			NeighborKey[Axis] += Face % 2 == 0 ? 1 : -1;
			const FVoxelSection* Neighbor = Module.GetRuntime()->FindSection(NeighborKey);
			if (!Neighbor || Neighbor->Status != EVoxelSectionStatus::DataReady ||
				!Neighbor->HasMaterializedBase())
			{
				return false;
			}

			for (int32 V = 0; V < ViewSectionSide; ++V)
			{
				for (int32 U = 0; U < ViewSectionSide; ++U)
				{
					FIntVector Local = FIntVector::ZeroValue;
					Local[Axis] = Face % 2 == 0 ? 0 : ViewSectionSide - 1;
					Local[UAxis] = U;
					Local[VAxis] = V;
					const int32 Index = Local.X + ViewSectionSide * (Local.Y + ViewSectionSide * Local.Z);
					if (!IsOccludingFullCube(Neighbor->GetMaterializedBlock(Index)))
					{
						return false;
					}
				}
			}
		}
	}

	FVoxelTaskResult Result;
	Result.Kind = EVoxelTaskKind::BuildFineMesh;
	Result.Stamp.WorldEpoch = WorldEpoch;
	Result.Stamp.Token = Section->Stamp.Token;
	Result.Stamp.Revision = InRevision;
	Result.Stamp.Section = InSection;
	Result.bSuccess = true;
	Result.FineMesh = MakeShared<FVoxelSectionMeshResult, ESPMode::ThreadSafe>();
	const bool bPublished = PublishFine(Result);
	if (bPublished)
		MarkCoverageDirty(FineCoverageRect(InSection));
	return bPublished;
}
bool FVoxelViewManager::RequestFine(const FIntVector& InSection, const uint64 InRevision)
{
	return RequestF0Fine(InSection, InRevision);
}
bool FVoxelViewManager::RequestSurface(const FVoxelSurfaceTileKey& InKey, const int32 InPriority, const bool bDataOnly)
{
	const bool bReportAdmission = !bDataOnly && FPlatformTime::Seconds() >= NextInterestProgressLog;
	const TCHAR* MeshAdmissionStage = TEXT("Wanted");
	FString MeshAdmissionError;
	ON_SCOPE_EXIT
	{
		if (bReportAdmission)
		{
			UE_LOG(LogTemp, Display, TEXT("Voxel Surface mesh admission: coordinate=(%d,%d) level=%d stage=%s error=%s"),
				InKey.Coordinate.X, InKey.Coordinate.Y, InKey.Level, MeshAdmissionStage, *MeshAdmissionError);
		}
	};
	const bool bInitialData = bDataOnly && GetInputRoot().bInitialLayout;
	if (GetInputRoot().bInitialLayout && !GetInputRoot().SurfaceWanted.Contains(InKey)) return false;
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewRequestSurface);
	MeshAdmissionStage = TEXT("Geometry");
	const auto* DesiredGeometry = GetViewInterest().FindGeometry(InKey);
	if (!DesiredGeometry)
		return false;
	const FVoxelTerrainGeometry Geometry = *DesiredGeometry;
	FString GeometryError;
	if (!Geometry.Validate(GeometryError) ||
		Geometry.Key != FVoxelTerrainSpatialKey{EVoxelTerrainRepresentation::Surface, FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0), InKey.Level}) return false;
	TSharedPtr<const FVoxelRemoteCoarseInput, ESPMode::ThreadSafe> RemoteInput;
	if (!Module.IsAuthority())
	{
		RemoteInput = GetRemoteCoarseInput(Geometry, Module.GetRuntime()->GetChangeHierarchy().GetSurfaceRevision(InKey));
		if (!RemoteInput) return false;
	}

	const TSharedPtr<const FVoxelGenerationPipeline, ESPMode::ThreadSafe> Generator = Module.GetGenerator();

	const TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config = Module.GetGenerationConfig();

	const TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry = Module.GetRegistry();

	if (!Generator || !Config || !Registry)
	{
		return false;
	}

	FVoxelTaskRequest Request;
	Request.SourcePriority = InPriority;

	Request.Kind = EVoxelTaskKind::BuildSurface;

	Request.WorkClass = EVoxelWorkClass::Exploration;

	const bool bCriticalDependency =
		IsCriticalDependency(FVoxelTerrainSpatialKey{EVoxelTerrainRepresentation::Surface, FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0), InKey.Level});
	if (bCriticalDependency)
	{
		Request.WorkClass = EVoxelWorkClass::Critical;
		Request.TerrainStage = 0;
	}
	Request.Stamp.WorldEpoch = WorldEpoch;

	Request.Stamp.SurfaceKey = InKey;

	Request.Stamp.Revision = RemoteInput ? RemoteInput->Revision : Module.GetRuntime()->GetChangeHierarchy().GetSurfaceRevision(InKey);

	Request.Stamp = MakeRepresentationStamp(Geometry, Request.Stamp.Revision);
	Request.GenerationConsumer = MakeCoarseGenerationConsumer(Geometry, Request.Stamp);
	MeshAdmissionStage = TEXT("Consumer");
	if (!Request.GenerationConsumer.IsValid()) return false;
	FVoxelGenerationConsumerScope ConsumerScope(Request.GenerationConsumer);
	struct FAdmissionFactSources
	{
		const FVoxelViewManager* Manager;
		FVoxelGenerationConsumerKey Consumer;
		FVoxelTaskKey RetentionKey;
	};
	const FAdmissionFactSources FactSourceContext{this, Request.GenerationConsumer, {EVoxelTaskKind::GenerateSurface, Request.Stamp}};
	const auto GenerationFactResources = Scheduler.GetRuntimeResources();
	FVoxelGenerationRequiredSourceScope FactSources(&GenerationFactResources.Get(), &FactSourceContext,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Sources = *static_cast<const FAdmissionFactSources*>(InContext);
			Sources.Manager->Module.VisitGenerationFactSources(Sources.Consumer, InVisit);
			if (const auto* Retention = Sources.Manager->PreparedEnvironmentRetentions.Find(Sources.RetentionKey); Retention && *Retention)
			{
				const auto& Lease = (*Retention)->GetResourceLease();
				if (Lease->IsOwnedBy(*Sources.Manager->Scheduler.GetRuntimeResources()))
					FVoxelGenerationRequiredSourceScope::VisitLease(&Lease.Get(), InVisit);
			}
		});
	ON_SCOPE_EXIT
	{
		if (bDataOnly && Scheduler.IsTerminal(FactSourceContext.RetentionKey))
		{
			Module.ReleaseGenerationFacts(FactSourceContext.Consumer);
			PreparedEnvironmentRetentions.Remove(FactSourceContext.RetentionKey);
		}
	};

	Request.ReservedBytes = 1;
	Request.DistanceScore = MinimumObserverDistanceCells(SurfaceWorldCenter(InKey));
	Request.ForwardScore = 0.0;

	MeshAdmissionStage = TEXT("ExistingTaskOrDeferred");
	if (Scheduler.Has(Request.Stamp, Request.Kind) || HasDeferredRepresentation(Request.Stamp))
	{
		return false;
	}

	const FVoxelTaskKey DataKey{EVoxelTaskKind::GenerateSurface, Request.Stamp};
	TSharedPtr<const FVoxelTaskResult, ESPMode::ThreadSafe> Prepared;
	if (bDataOnly)
	{
		if (PreparedData.Contains(DataKey) || Scheduler.Has(Request.Stamp, DataKey.Kind))
			return false;
		Request.Kind = DataKey.Kind;
		Request.WorkClass = bCriticalDependency ? EVoxelWorkClass::Critical : EVoxelWorkClass::Prefetch;
	}
	else
	{
		MeshAdmissionStage = PreparedData.Contains(DataKey) ? TEXT("PreparedRevision") : TEXT("PreparedMissing");
		Prepared = FindPreparedData(DataKey);
		if (!Prepared) return false;
		MeshAdmissionStage = TEXT("PreparedPayload");
		if (!Prepared->Surface) return false;
		MeshAdmissionStage = TEXT("PreparedGeometry");
		if (Prepared->Surface->Geometry != Geometry) return false;
	}

	const FVoxelGenerationSettings Settings = Module.GetManifest().Settings;
	MeshAdmissionStage = TEXT("SamplingBounds");
	FVoxelFineOverlayCapture OverlayCapture;
	const int32 Step = Geometry.SampleStepCells;
	const int32 Margin = FMath::Max(Step, Settings.Ecology.Tree.bEnabled ? Settings.Ecology.Tree.CrownRadius : 0);
	FVoxelGenerationBounds OverlayBounds;
	const FIntVector Padding(Margin, Margin, 0);
	if (!VoxelStreamingGeometry::TrySamplingBounds(Geometry, Padding, Padding, OverlayBounds.Min, OverlayBounds.Max, GeometryError)) return false;
	FString OverlayError;
	Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::Dependency, Request.InputBytes, Request.ReservedBytes);
	if (bDataOnly)
	{
		RecordDataAdmissionGate(Request.Stamp, TEXT("QueueAdmission"));
		if (!CanEnqueueViewTask(Request))
		{
			return false;
		}
	}
	const bool bRequiresNaturalPlanning = bDataOnly && Generator->GetRuntimeConfig()->TerrainType != EVoxelTerrainType::Superflat;
	if (bRequiresNaturalPlanning) RecordDataAdmissionGate(Request.Stamp, TEXT("EnvironmentRetention"));
	const auto EnvironmentRetention = bRequiresNaturalPlanning ? RetainPreparedEnvironment(DataKey, *Generator, OverlayBounds) : nullptr;
	if (bRequiresNaturalPlanning && !EnvironmentRetention) return false;
	if (bRequiresNaturalPlanning) RecordDataAdmissionGate(Request.Stamp, TEXT("HydrologyPreflight"));
	if (bRequiresNaturalPlanning && !CheckCoarsePreflight(Module.EnsureEnvironmentGeometry(Request.GenerationConsumer, Geometry, Request.WorkClass, InPriority, Request.DistanceScore, Request.ForwardScore), Request, TEXT("Natural")))
		return false;
	const auto EnvironmentInputs = bRequiresNaturalPlanning ? Module.GetEnvironmentGeometryInputs(Request.GenerationConsumer, Geometry) : nullptr;
	if (bRequiresNaturalPlanning)
	{
		if (!EnvironmentInputs) return false;
		PreparedEnvironmentRetentions.FindChecked(DataKey) = EnvironmentInputs->GetRetention();
	}
	if (bDataOnly) RecordDataAdmissionGate(Request.Stamp, TEXT("ProjectOverlayPreflight"));
	if (bDataOnly && !CheckCoarsePreflight(Generator->EnsureCoarseOverlayBoundsReady(OverlayBounds, Request.WorkClass, InPriority, Request.DistanceScore, Request.ForwardScore), Request, TEXT("ProjectOverlay")))
		return false;
	if (bDataOnly) RecordDataAdmissionGate(Request.Stamp, TEXT("OverlayCapture"));
	if (bDataOnly && !RemoteInput && !Module.CaptureFineOverlays(OverlayBounds, OverlayCapture, OverlayError, &Request.GenerationConsumer))
		return false;
	Request.InputBytes = Prepared ? Prepared->ResultBytes() : OverlayCapture.AllocatedBytes();

	if (bDataOnly) RecordDataAdmissionGate(Request.Stamp, TEXT("BuildStorage"));
	MeshAdmissionStage = TEXT("BuildStorage");
	TArray<FIntRect> RequestedColumns;
	if (bDataOnly && UsesClippedCoarsePages())
	{
		RequestedColumns = GetRequestedCoarseColumns(Geometry.Key);
		PreserveSampledCoarseColumns(SurfaceData.FindRef(InKey).Get(), RequestedColumns);
	}
	const auto BuildStorage = CreateCoarseBuildStorage(Scheduler, Request, Geometry,
        VoxelBoundedAllocation::WorkerSharedBytes<FVoxelHeightfieldPageBuild>() +
        VoxelBoundedAllocation::WorkerSharedBytes<FVoxelHeightfieldPageMesh>() +
        VoxelBoundedAllocation::WorkerSharedBytes<FHeightfieldMeshEstimate>() +
        VoxelBoundedAllocation::WorkerSharedBytes<FRepresentationOverlayRead>() +
		(RequestedColumns.IsEmpty() ? 0 : VoxelBoundedAllocation::ArrayBytes<FIntRect>(4096)), 1, bDataOnly ? 2 : 1);
    if (!BuildStorage) return false;
	BuildStorage->WorkingCapacityBytes = uint64(Module.GetViewSettings().Fine.MaximumMeshPieceMegabytes) * 1024 * 1024;
	const uint64 GeometryLimit = uint64(Module.GetViewSettings().Fine.MaximumShardGeometryMegabytes) * 1024 * 1024;
    TSharedPtr<FHeightfieldMeshEstimate, ESPMode::ThreadSafe> MeshEstimate;
	TSharedPtr<FVoxelHeightfieldPageBuild, ESPMode::ThreadSafe> PageBuild;
	TSharedPtr<FRepresentationOverlayRead, ESPMode::ThreadSafe> OverlayRead;
	if (bDataOnly)
	{
		PageBuild = VoxelBoundedAllocation::MakeWorkerShared<FVoxelHeightfieldPageBuild>(BuildStorage->MetadataLease);
		FString Error;
		MeshEstimate = VoxelBoundedAllocation::MakeWorkerShared<FHeightfieldMeshEstimate>(BuildStorage->MetadataLease);
		if (!PageBuild->Initialize(Geometry, Error, RequestedColumns) || (!bInitialData && !MeshEstimate->Counter.Initialize(Geometry, Error, 0, true, BuildStorage->WorkingCapacityBytes, GeometryLimit)))
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::Oversized);
			return false;
		}
		OverlayRead = VoxelBoundedAllocation::MakeWorkerShared<FRepresentationOverlayRead>(BuildStorage->MetadataLease);
        OverlayRead->MetadataLease = BuildStorage->ResultInputLease;
        OverlayRead->FactResources = Scheduler.GetRuntimeResources();
        OverlayRead->FactConsumer = BuildStorage->Consumer;
        {
			FString CallbackBindingError;
			if (!Request.BindGetBlockReason(Scheduler.GetTerrainResources(), (Request.GenerationConsumer.IsValid() ? Request.GenerationConsumer : Scheduler.GetControlConsumer()),
				[BuildStorage, OverlayRead]
        {
            if (OverlayRead->IsBlocked())
                return EVoxelTaskBlockReason::Memory;
            return BuildStorage->BlockReason();
        }, CallbackBindingError))
			{
				Scheduler.ObserveDemand(Request.Kind, Request.Stamp,
					CallbackBindingError.StartsWith(TEXT("Oversized")) || CallbackBindingError.StartsWith(TEXT("CapacityUnachievable"))
						? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
				return false;
			}
        }
		OverlayRead->Remote = RemoteInput;
		OverlayRead->Registry = Registry;
		OverlayRead->RemoteBounds = OverlayBounds;
		if (!RemoteInput && !OverlayRead->Reader.Initialize(MoveTemp(OverlayCapture), Error)) return false;
		Request.bResumable = true;
		BuildStorage->GeometryCapacityBytes = PageBuild->MaximumRetainedBytes() + 4 * VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionMeshResult>() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSurfaceTileData>() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelWaterSurfaceTileData>() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelMacroTileData>();
		Request.ReservedBytes = 1;
	}
	TSharedPtr<FVoxelHeightfieldPageMesh, ESPMode::ThreadSafe> PageMesh;
	if (!bDataOnly)
	{
		MeshAdmissionStage = TEXT("MeshCounterOrPlan");
		PageMesh = VoxelBoundedAllocation::MakeWorkerShared<FVoxelHeightfieldPageMesh>(BuildStorage->MetadataLease);
		FString Error;
		const uint64 RetainedBytes = Prepared->Surface->EstimatedMeshBytes + 64ull * 1024ull;
		if (Prepared->Surface->EstimatedMeshBytes == 0)
		{
			MeshEstimate = VoxelBoundedAllocation::MakeWorkerShared<FHeightfieldMeshEstimate>(BuildStorage->MetadataLease);
			if (!MeshEstimate->Counter.Initialize(Geometry, Error, 0, true, BuildStorage->WorkingCapacityBytes, GeometryLimit))
			{
				MeshAdmissionError = Error;
				return false;
			}
		}
		else if (!PageMesh->Initialize(Geometry, Error, RetainedBytes, false, BuildStorage->WorkingCapacityBytes, GeometryLimit))
		{
			MeshAdmissionError = Error;
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::Oversized);
			return false;
		}
		Request.bResumable = true;
		BuildStorage->GeometryCapacityBytes = MeshEstimate ? 0 : RetainedBytes + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionMeshResult>();
		Request.ReservedBytes = 1;
	}
	if (bDataOnly) RecordDataAdmissionGate(Request.Stamp, TEXT("CompletionCapacity"));
	MeshAdmissionStage = TEXT("CompletionCapacity");
	if ((bDataOnly || !MeshEstimate) && !AdmitCoarseCompletion(Scheduler, Request, BuildStorage)) return false;
	{
		FString CallbackBindingError;
		if (!Request.BindExecute(Scheduler.GetTerrainResources(), (Request.GenerationConsumer.IsValid() ? Request.GenerationConsumer : Scheduler.GetControlConsumer()),
			[BuildStorage, bDataOnly, bInitialData, GeometryLimit, PageBuild, MeshEstimate, PageMesh, Prepared, OverlayRead, Generator, EnvironmentInputs, Config, Registry,
						  Settings, InKey, Geometry, TextureStretch = Module.GetViewSettings().MaximumTextureStretchCells,
						  Lod = Module.GetViewSettings().Lod](const TAtomic<bool>& InCancel)
	{
		FVoxelGenerationRequiredSourceScope EnvironmentSources(Generator->GetPlanCache()->GetResources().Get(), EnvironmentInputs.Get(),
			[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
			{
				if (InContext) static_cast<const FVoxelGenerationEnvironmentInputs*>(InContext)->VisitRequiredSources(InVisit);
			}, &InCancel);
		FVoxelTaskResult Result;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> WorkingLease;
		if (bDataOnly) OverlayRead->Begin();
		const bool bCountMesh = !bDataOnly && MeshEstimate && MeshEstimate->bCounting;
		if (!(bCountMesh ? BuildStorage->BeginCount(Result, WorkingLease) : BuildStorage->Begin(Result, WorkingLease))) return Result;
		Result.InputResourceLease = BuildStorage->ResultInputLease;
		if (bDataOnly && !OverlayRead->Advance(Result, InCancel))
		{
			return Result;
		}
		if (!bDataOnly)
		{
			Result.OverlayReadResult = Prepared->OverlayReadResult;
		}

		if (bCountMesh)
		{
			FVoxelSectionMeshResult CountedMesh;
			bool bComplete = false;
			Result.bSuccess = MeshEstimate->Counter.Advance(*Prepared->Surface, *Prepared->Water, *Config, *Registry, TextureStretch, CountedMesh, bComplete, Result.Error, &InCancel);
			if (!Result.bSuccess) return Result;
			if (bComplete)
			{
				const uint64 RetainedBytes = MeshEstimate->Counter.GetEstimatedMeshBytes() + 64ull * 1024ull;
				Result.bSuccess = PageMesh->Initialize(Geometry, Result.Error, RetainedBytes, false,
					BuildStorage->WorkingCapacityBytes, GeometryLimit);
				if (!Result.bSuccess) return Result;
				BuildStorage->GeometryCapacityBytes = RetainedBytes + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionMeshResult>();
				MeshEstimate->bCounting = false;
			}
			Result.bContinue = true;
			Result.bContinueImmediately = true;
			return Result;
		}

		if (bDataOnly)
		{
			if (MeshEstimate->Surface)
			{
				if (!MeshEstimate->bCompacted)
				{
					if (!BuildStorage->CompactGeometryArray(MeshEstimate->Surface->DistantCells,
						PageBuild->MaximumDistantBytes(), WorkingLease, Result)) return Result;
					MeshEstimate->bCompacted = true;
				}
				if (bInitialData)
				{
					Result.Surface = MeshEstimate->Surface;
					Result.Water = MeshEstimate->Water;
					Result.bSuccess = true;
					BuildStorage->SettleCompleted(Result, nullptr, 0, &InCancel);
					return Result;
				}
				FVoxelSectionMeshResult CountedMesh;
				bool bComplete = false;
				Result.bSuccess = MeshEstimate->Counter.Advance(
					*MeshEstimate->Surface, *MeshEstimate->Water, *Config, *Registry, TextureStretch, CountedMesh, bComplete, Result.Error, &InCancel);
				if (!Result.bSuccess)
					return Result;
				if (!bComplete)
				{
					Result.bContinue = true;
					Result.bContinueImmediately = true;
					return Result;
				}
				MeshEstimate->Surface->EstimatedMeshBytes = MeshEstimate->Counter.GetEstimatedMeshBytes();
				Result.Surface = MeshEstimate->Surface;
				Result.Water = MeshEstimate->Water;
				BuildStorage->SettleCompleted(Result, nullptr, 0, &InCancel);
				return Result;
			}
			Result.Surface = BuildStorage->MakeResult<FVoxelSurfaceTileData>();

			const FVoxelSurfaceProxyBuilder Builder(Generator.ToSharedRef(), Config.ToSharedRef(), Settings, *OverlayRead, Registry.ToSharedRef(), Lod);

			bool bComplete = false;
			Result.bSuccess = PageBuild->Advance(Builder, *Result.Surface, bComplete, Result.Error, &InCancel);
			if (Result.Surface) Result.Surface->ResourceLease = BuildStorage->GeometryLease;
			if (!Result.bSuccess && !InCancel.Load() && OverlayRead->DeferFacts(Result))
			{
				Result.Surface.Reset();
				return Result;
			}
			if (Result.bSuccess && !bComplete)
			{
				Result.Surface.Reset();
				Result.bContinue = true;
				Result.bContinueImmediately = true;
				return Result;
			}

			if (!Result.bSuccess)
				return Result;
			Result.Water = BuildStorage->MakeResult<FVoxelWaterSurfaceTileData>();
			FVoxelWaterViewBuilder WaterBuilder;
			Result.bSuccess = WaterBuilder.Build(*Result.Surface, *Result.Water, Result.Error);
			if (Result.Water) Result.Water->ResourceLease = BuildStorage->GeometryLease;
			if (Result.Surface) Result.Surface->ResourceLease = BuildStorage->GeometryLease;
			if (!Result.bSuccess)
			{
				return Result;
			}
			MeshEstimate->Surface = Result.Surface;
			MeshEstimate->Water = Result.Water;
			Result.Surface.Reset();
			Result.Water.Reset();
			Result.bContinue = true;
			Result.bContinueImmediately = true;
			return Result;
		}
		Result.SurfaceMesh = BuildStorage->MakeResult<FVoxelSectionMeshResult>();
		bool bComplete = false;
		Result.bSuccess = PageMesh->Advance(
			*Prepared->Surface, *Prepared->Water, *Config, *Registry, TextureStretch, *Result.SurfaceMesh, bComplete, Result.Error, &InCancel);
		if (Result.SurfaceMesh) Result.SurfaceMesh->ResourceLease = BuildStorage->GeometryLease;
		if (Result.bSuccess && bComplete)
		{
			Result.SurfaceMesh->InputWorkReceipt = Prepared->WorkReceipt;
			Result.SurfaceMesh->FrozenSurface = Prepared->Surface;
			Result.SurfaceMesh->FrozenWater = Prepared->Water;
			BuildStorage->SettleCompleted(Result, nullptr, 0, &InCancel);
		}
		if (Result.bSuccess && !bComplete)
		{
			Result.SurfaceMesh.Reset();
			Result.bContinue = true;
			Result.bContinueImmediately = true;
			return Result;
		}
		Result.Surface = Prepared->Surface;
		Result.Water = Prepared->Water;

		return Result;
	}, CallbackBindingError))
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp,
				CallbackBindingError.StartsWith(TEXT("Oversized")) || CallbackBindingError.StartsWith(TEXT("CapacityUnachievable"))
					? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
			return false;
		}
	}

	if (bDataOnly)
		return EnqueuePreparedData(MoveTemp(Request), BuildStorage->GeometryCapacityBytes);
	MeshAdmissionStage = TEXT("Enqueue");
	if (!EnqueueViewTask(MoveTemp(Request)))
		return false;
	// 保留原数据直到网格成功接纳，避免取消后重建数据。
	MeshAdmissionStage = TEXT("Submitted");
	return true;
}

bool FVoxelViewManager::RequestMacro(const FVoxelMacroTileKey& InKey, const int32 InPriority, const bool bDataOnly)
{
	const bool bInitialData = bDataOnly && GetInputRoot().bInitialLayout;
	if (GetInputRoot().bInitialLayout && !GetInputRoot().MacroWanted.Contains(InKey)) return false;
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewRequestMacro);
	const auto* DesiredGeometry = GetViewInterest().FindGeometry(InKey);
	if (!DesiredGeometry)
		return false;
	const FVoxelTerrainGeometry Geometry = *DesiredGeometry;
	FString GeometryError;
	if (!Geometry.Validate(GeometryError) ||
		Geometry.Key != FVoxelTerrainSpatialKey{EVoxelTerrainRepresentation::Macro, FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0), InKey.Level}) return false;
	TSharedPtr<const FVoxelRemoteCoarseInput, ESPMode::ThreadSafe> RemoteInput;
	if (!Module.IsAuthority())
	{
		RemoteInput = GetRemoteCoarseInput(Geometry, Module.GetRuntime()->GetChangeHierarchy().GetMacroRevision(InKey));
		if (!RemoteInput) return false;
	}

	const TSharedPtr<const FVoxelGenerationPipeline, ESPMode::ThreadSafe> Generator = Module.GetGenerator();

	const TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config = Module.GetGenerationConfig();

	const TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> Registry = Module.GetRegistry();

	if (!Generator || !Config || !Registry)
	{
		return false;
	}

	FVoxelTaskRequest Request;
	Request.SourcePriority = InPriority;

	Request.Kind = EVoxelTaskKind::BuildMacro;

	Request.WorkClass = EVoxelWorkClass::Background;

	const bool bCriticalDependency =
		IsCriticalDependency(FVoxelTerrainSpatialKey{EVoxelTerrainRepresentation::Macro, FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0), InKey.Level});
	if (bCriticalDependency)
	{
		Request.WorkClass = EVoxelWorkClass::Critical;
		Request.TerrainStage = 0;
	}
	Request.Stamp.WorldEpoch = WorldEpoch;

	Request.Stamp.MacroKey = InKey;

	Request.Stamp.Revision = RemoteInput ? RemoteInput->Revision : Module.GetRuntime()->GetChangeHierarchy().GetMacroRevision(InKey);

	Request.Stamp = MakeRepresentationStamp(Geometry, Request.Stamp.Revision);
	Request.GenerationConsumer = MakeCoarseGenerationConsumer(Geometry, Request.Stamp);
	if (!Request.GenerationConsumer.IsValid()) return false;
	FVoxelGenerationConsumerScope ConsumerScope(Request.GenerationConsumer);
	struct FAdmissionFactSources
	{
		const FVoxelViewManager* Manager;
		FVoxelGenerationConsumerKey Consumer;
		FVoxelTaskKey RetentionKey;
	};
	const FAdmissionFactSources FactSourceContext{this, Request.GenerationConsumer, {EVoxelTaskKind::GenerateMacro, Request.Stamp}};
	const auto GenerationFactResources = Scheduler.GetRuntimeResources();
	FVoxelGenerationRequiredSourceScope FactSources(&GenerationFactResources.Get(), &FactSourceContext,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Sources = *static_cast<const FAdmissionFactSources*>(InContext);
			Sources.Manager->Module.VisitGenerationFactSources(Sources.Consumer, InVisit);
			if (const auto* Retention = Sources.Manager->PreparedEnvironmentRetentions.Find(Sources.RetentionKey); Retention && *Retention)
			{
				const auto& Lease = (*Retention)->GetResourceLease();
				if (Lease->IsOwnedBy(*Sources.Manager->Scheduler.GetRuntimeResources()))
					FVoxelGenerationRequiredSourceScope::VisitLease(&Lease.Get(), InVisit);
			}
		});
	ON_SCOPE_EXIT
	{
		if (bDataOnly && Scheduler.IsTerminal(FactSourceContext.RetentionKey))
		{
			Module.ReleaseGenerationFacts(FactSourceContext.Consumer);
			PreparedEnvironmentRetentions.Remove(FactSourceContext.RetentionKey);
		}
	};

	Request.ReservedBytes = 1;
	Request.DistanceScore = MinimumObserverDistanceCells(MacroWorldCenter(InKey));
	Request.ForwardScore = 0.0;

	if (Scheduler.Has(Request.Stamp, Request.Kind) || HasDeferredRepresentation(Request.Stamp))
	{
		return false;
	}

	const FVoxelTaskKey DataKey{EVoxelTaskKind::GenerateMacro, Request.Stamp};
	TSharedPtr<const FVoxelTaskResult, ESPMode::ThreadSafe> Prepared;
	if (bDataOnly)
	{
		if (PreparedData.Contains(DataKey) || Scheduler.Has(Request.Stamp, DataKey.Kind))
			return false;
		Request.Kind = DataKey.Kind;
		Request.WorkClass = bCriticalDependency ? EVoxelWorkClass::Critical : EVoxelWorkClass::Prefetch;
	}
	else
	{
		Prepared = FindPreparedData(DataKey);
		if (!Prepared || !Prepared->Macro || Prepared->Macro->Geometry != Geometry)
			return false;
	}

	const FVoxelGenerationSettings Settings = Module.GetManifest().Settings;
	const int32 Step = Geometry.SampleStepCells;
	const int32 Margin = FMath::Max(Step, Settings.Ecology.Tree.bEnabled ? Settings.Ecology.Tree.CrownRadius : 0);
	FVoxelFineOverlayCapture OverlayCapture;
	FString OverlayError;
	FVoxelGenerationBounds Bounds;
	const FIntVector Padding(Margin, Margin, 0);
	if (!VoxelStreamingGeometry::TrySamplingBounds(Geometry, Padding, Padding, Bounds.Min, Bounds.Max, GeometryError)) return false;
	Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::Dependency, Request.InputBytes, Request.ReservedBytes);
	if (bDataOnly)
	{
		RecordDataAdmissionGate(Request.Stamp, TEXT("QueueAdmission"));
		if (!CanEnqueueViewTask(Request))
		{
			return false;
		}
	}
	const bool bRequiresNaturalPlanning = bDataOnly && Generator->GetRuntimeConfig()->TerrainType != EVoxelTerrainType::Superflat;
	if (bRequiresNaturalPlanning) RecordDataAdmissionGate(Request.Stamp, TEXT("EnvironmentRetention"));
	const auto EnvironmentRetention = bRequiresNaturalPlanning ? RetainPreparedEnvironment(DataKey, *Generator, Bounds) : nullptr;
	if (bRequiresNaturalPlanning && !EnvironmentRetention) return false;
	if (bRequiresNaturalPlanning) RecordDataAdmissionGate(Request.Stamp, TEXT("HydrologyPreflight"));
	if (bRequiresNaturalPlanning && !CheckCoarsePreflight(Module.EnsureEnvironmentGeometry(Request.GenerationConsumer, Geometry, Request.WorkClass, InPriority, Request.DistanceScore, Request.ForwardScore), Request, TEXT("Natural")))
		return false;
	const auto EnvironmentInputs = bRequiresNaturalPlanning ? Module.GetEnvironmentGeometryInputs(Request.GenerationConsumer, Geometry) : nullptr;
	if (bRequiresNaturalPlanning)
	{
		if (!EnvironmentInputs) return false;
		PreparedEnvironmentRetentions.FindChecked(DataKey) = EnvironmentInputs->GetRetention();
	}
	if (bDataOnly) RecordDataAdmissionGate(Request.Stamp, TEXT("ProjectOverlayPreflight"));
	if (bDataOnly && !CheckCoarsePreflight(Generator->EnsureCoarseOverlayBoundsReady(Bounds, Request.WorkClass, InPriority, Request.DistanceScore, Request.ForwardScore), Request, TEXT("ProjectOverlay")))
		return false;
	if (bDataOnly) RecordDataAdmissionGate(Request.Stamp, TEXT("OverlayCapture"));
	if (bDataOnly && !RemoteInput && !Module.CaptureFineOverlays(Bounds, OverlayCapture, OverlayError, &Request.GenerationConsumer))
	{
		return false;
	}
	Request.InputBytes = Prepared ? Prepared->ResultBytes() : OverlayCapture.AllocatedBytes();
	if (bDataOnly) RecordDataAdmissionGate(Request.Stamp, TEXT("BuildStorage"));
	TArray<FIntRect> RequestedColumns;
	if (bDataOnly && UsesClippedCoarsePages())
	{
		RequestedColumns = GetMacroSamplingColumns(Geometry.Key, GetViewInterest(), Module.GetViewSettings());
		PreserveSampledCoarseColumns(MacroData.FindRef(InKey).Get(), RequestedColumns);
	}
	const auto BuildStorage = CreateCoarseBuildStorage(Scheduler, Request, Geometry,
        VoxelBoundedAllocation::WorkerSharedBytes<FVoxelHeightfieldPageBuild>() +
        VoxelBoundedAllocation::WorkerSharedBytes<FVoxelHeightfieldPageMesh>() +
        VoxelBoundedAllocation::WorkerSharedBytes<FHeightfieldMeshEstimate>() +
        VoxelBoundedAllocation::WorkerSharedBytes<FRepresentationOverlayRead>() +
		(RequestedColumns.IsEmpty() ? 0 : VoxelBoundedAllocation::ArrayBytes<FIntRect>(4096)), 1, bDataOnly ? 2 : 1);
    if (!BuildStorage) return false;
	BuildStorage->WorkingCapacityBytes = uint64(Module.GetViewSettings().Fine.MaximumMeshPieceMegabytes) * 1024 * 1024;
	const uint64 GeometryLimit = uint64(Module.GetViewSettings().Fine.MaximumShardGeometryMegabytes) * 1024 * 1024;
    TSharedPtr<FHeightfieldMeshEstimate, ESPMode::ThreadSafe> MeshEstimate;
	TSharedPtr<FVoxelHeightfieldPageBuild, ESPMode::ThreadSafe> PageBuild;
	TSharedPtr<FRepresentationOverlayRead, ESPMode::ThreadSafe> OverlayRead;
	if (bDataOnly)
	{
		PageBuild = VoxelBoundedAllocation::MakeWorkerShared<FVoxelHeightfieldPageBuild>(BuildStorage->MetadataLease);
		FString Error;
		MeshEstimate = VoxelBoundedAllocation::MakeWorkerShared<FHeightfieldMeshEstimate>(BuildStorage->MetadataLease);
		if (!PageBuild->Initialize(Geometry, Error, RequestedColumns) || (!bInitialData && !MeshEstimate->Counter.Initialize(Geometry, Error, 0, true, BuildStorage->WorkingCapacityBytes, GeometryLimit)))
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::Oversized);
			return false;
		}
		OverlayRead = VoxelBoundedAllocation::MakeWorkerShared<FRepresentationOverlayRead>(BuildStorage->MetadataLease);
        OverlayRead->MetadataLease = BuildStorage->ResultInputLease;
        OverlayRead->FactResources = Scheduler.GetRuntimeResources();
        OverlayRead->FactConsumer = BuildStorage->Consumer;
        {
			FString CallbackBindingError;
			if (!Request.BindGetBlockReason(Scheduler.GetTerrainResources(), (Request.GenerationConsumer.IsValid() ? Request.GenerationConsumer : Scheduler.GetControlConsumer()),
				[BuildStorage, OverlayRead]
        {
            if (OverlayRead->IsBlocked())
                return EVoxelTaskBlockReason::Memory;
            return BuildStorage->BlockReason();
        }, CallbackBindingError))
			{
				Scheduler.ObserveDemand(Request.Kind, Request.Stamp,
					CallbackBindingError.StartsWith(TEXT("Oversized")) || CallbackBindingError.StartsWith(TEXT("CapacityUnachievable"))
						? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
				return false;
			}
        }
		OverlayRead->Remote = RemoteInput;
		OverlayRead->Registry = Registry;
		OverlayRead->RemoteBounds = Bounds;
		if (!RemoteInput && !OverlayRead->Reader.Initialize(MoveTemp(OverlayCapture), Error)) return false;
		Request.bResumable = true;
		BuildStorage->GeometryCapacityBytes = PageBuild->MaximumRetainedBytes() + 4 * VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionMeshResult>() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSurfaceTileData>() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelWaterSurfaceTileData>() + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelMacroTileData>();
		Request.ReservedBytes = 1;
	}
	TSharedPtr<FVoxelHeightfieldPageMesh, ESPMode::ThreadSafe> PageMesh;
	if (!bDataOnly)
	{
		PageMesh = VoxelBoundedAllocation::MakeWorkerShared<FVoxelHeightfieldPageMesh>(BuildStorage->MetadataLease);
		FString Error;
		const uint64 RetainedBytes = Prepared->Macro->EstimatedMeshBytes + 64ull * 1024ull;
		if (Prepared->Macro->EstimatedMeshBytes == 0)
		{
			MeshEstimate = VoxelBoundedAllocation::MakeWorkerShared<FHeightfieldMeshEstimate>(BuildStorage->MetadataLease);
			if (!MeshEstimate->Counter.Initialize(Geometry, Error, 0, true, BuildStorage->WorkingCapacityBytes, GeometryLimit)) return false;
		}
		else if (!PageMesh->Initialize(Geometry, Error, RetainedBytes, false, BuildStorage->WorkingCapacityBytes, GeometryLimit))
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp, EVoxelTaskBlockReason::Oversized);
			return false;
		}
		Request.bResumable = true;
		BuildStorage->GeometryCapacityBytes = MeshEstimate ? 0 : RetainedBytes + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionMeshResult>();
		Request.ReservedBytes = 1;
	}
	if (bDataOnly) RecordDataAdmissionGate(Request.Stamp, TEXT("CompletionCapacity"));
	if ((bDataOnly || !MeshEstimate) && !AdmitCoarseCompletion(Scheduler, Request, BuildStorage)) return false;
	{
		FString CallbackBindingError;
		if (!Request.BindExecute(Scheduler.GetTerrainResources(), (Request.GenerationConsumer.IsValid() ? Request.GenerationConsumer : Scheduler.GetControlConsumer()),
			[BuildStorage, bDataOnly, bInitialData, GeometryLimit, PageBuild, MeshEstimate, PageMesh, Prepared, OverlayRead, Settings, Generator, EnvironmentInputs, Config,
						  Registry, InKey, Geometry, TextureStretch = Module.GetViewSettings().MaximumTextureStretchCells,
						  Lod = Module.GetViewSettings().Lod](const TAtomic<bool>& InCancel)
	{
		FVoxelGenerationRequiredSourceScope EnvironmentSources(Generator->GetPlanCache()->GetResources().Get(), EnvironmentInputs.Get(),
			[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
			{
				if (InContext) static_cast<const FVoxelGenerationEnvironmentInputs*>(InContext)->VisitRequiredSources(InVisit);
			}, &InCancel);
		FVoxelTaskResult Result;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> WorkingLease;
		if (bDataOnly) OverlayRead->Begin();
		const bool bCountMesh = !bDataOnly && MeshEstimate && MeshEstimate->bCounting;
		if (!(bCountMesh ? BuildStorage->BeginCount(Result, WorkingLease) : BuildStorage->Begin(Result, WorkingLease))) return Result;
		Result.InputResourceLease = BuildStorage->ResultInputLease;
		if (bDataOnly && !OverlayRead->Advance(Result, InCancel))
		{
			return Result;
		}
		if (!bDataOnly)
		{
			Result.OverlayReadResult = Prepared->OverlayReadResult;
		}

		if (bCountMesh)
		{
			FVoxelSectionMeshResult CountedMesh;
			bool bComplete = false;
			Result.bSuccess = MeshEstimate->Counter.Advance(*Prepared->Macro, *Config, *Registry, TextureStretch, CountedMesh, bComplete, Result.Error, &InCancel);
			if (!Result.bSuccess) return Result;
			if (bComplete)
			{
				const uint64 RetainedBytes = MeshEstimate->Counter.GetEstimatedMeshBytes() + 64ull * 1024ull;
				Result.bSuccess = PageMesh->Initialize(Geometry, Result.Error, RetainedBytes, false,
					BuildStorage->WorkingCapacityBytes, GeometryLimit);
				if (!Result.bSuccess) return Result;
				BuildStorage->GeometryCapacityBytes = RetainedBytes + VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionMeshResult>();
				MeshEstimate->bCounting = false;
			}
			Result.bContinue = true;
			Result.bContinueImmediately = true;
			return Result;
		}

		if (bDataOnly)
		{
			if (MeshEstimate->Macro)
			{
				if (!MeshEstimate->bCompacted)
				{
					if (!BuildStorage->CompactGeometryArray(MeshEstimate->Macro->DistantCells,
						PageBuild->MaximumDistantBytes(), WorkingLease, Result)) return Result;
					MeshEstimate->bCompacted = true;
				}
				if (bInitialData)
				{
					Result.Macro = MeshEstimate->Macro;
					Result.bSuccess = true;
					BuildStorage->SettleCompleted(Result, nullptr, 0, &InCancel);
					return Result;
				}
				FVoxelSectionMeshResult CountedMesh;
				bool bComplete = false;
				Result.bSuccess =
					MeshEstimate->Counter.Advance(*MeshEstimate->Macro, *Config, *Registry, TextureStretch, CountedMesh, bComplete, Result.Error, &InCancel);
				if (!Result.bSuccess)
					return Result;
				if (!bComplete)
				{
					Result.bContinue = true;
					Result.bContinueImmediately = true;
					return Result;
				}
				MeshEstimate->Macro->EstimatedMeshBytes = MeshEstimate->Counter.GetEstimatedMeshBytes();
				Result.Macro = MeshEstimate->Macro;
				BuildStorage->SettleCompleted(Result, nullptr, 0, &InCancel);
				return Result;
			}
			Result.Macro = BuildStorage->MakeResult<FVoxelMacroTileData>();

			const FVoxelMacroTerrainBuilder Builder(Generator.ToSharedRef(), Config.ToSharedRef(), Settings, *OverlayRead, Registry.ToSharedRef(), Lod);

			bool bComplete = false;
			Result.bSuccess = PageBuild->Advance(Builder, *Result.Macro, bComplete, Result.Error, &InCancel);
			if (Result.Macro) Result.Macro->ResourceLease = BuildStorage->GeometryLease;
			if (!Result.bSuccess && !InCancel.Load() && OverlayRead->DeferFacts(Result))
			{
				Result.Macro.Reset();
				return Result;
			}
			if (Result.bSuccess && !bComplete)
			{
				Result.Macro.Reset();
				Result.bContinue = true;
				Result.bContinueImmediately = true;
				return Result;
			}

			if (!Result.bSuccess)
				return Result;
			MeshEstimate->Macro = Result.Macro;
			Result.Macro.Reset();
			Result.bContinue = true;
			Result.bContinueImmediately = true;
			return Result;
		}
		Result.MacroMesh = BuildStorage->MakeResult<FVoxelSectionMeshResult>();
		bool bComplete = false;
		Result.bSuccess = PageMesh->Advance(*Prepared->Macro, *Config, *Registry, TextureStretch, *Result.MacroMesh, bComplete, Result.Error, &InCancel);
		if (Result.MacroMesh) Result.MacroMesh->ResourceLease = BuildStorage->GeometryLease;
		if (Result.bSuccess && bComplete)
		{
			Result.MacroMesh->InputWorkReceipt = Prepared->WorkReceipt;
			Result.MacroMesh->FrozenMacro = Prepared->Macro;
			BuildStorage->SettleCompleted(Result, nullptr, 0, &InCancel);
		}
		if (Result.bSuccess && !bComplete)
		{
			Result.MacroMesh.Reset();
			Result.bContinue = true;
			Result.bContinueImmediately = true;
			return Result;
		}
		Result.Macro = Prepared->Macro;

		return Result;
	}, CallbackBindingError))
		{
			Scheduler.ObserveDemand(Request.Kind, Request.Stamp,
				CallbackBindingError.StartsWith(TEXT("Oversized")) || CallbackBindingError.StartsWith(TEXT("CapacityUnachievable"))
					? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
			return false;
		}
	}

	if (bDataOnly)
		return EnqueuePreparedData(MoveTemp(Request), BuildStorage->GeometryCapacityBytes);
	if (!EnqueueViewTask(MoveTemp(Request)))
		return false;
	// 保留原数据直到网格成功接纳，避免取消后重建数据。
	return true;
}

bool FVoxelViewManager::HasRenderableMesh(const FVoxelSectionMeshResult& InMesh)
{
	for (const FVoxelRenderBatch& Batch : InMesh.Batches)
	{
		if (!Batch.Mesh.Vertices.IsEmpty() && !Batch.Mesh.Triangles.IsEmpty())
			return true;
	}
	return false;
}

bool FVoxelViewManager::PublishFine(const FVoxelTaskResult& InResult)
{
	const FIntVector& Key = InResult.Stamp.Section;
	if (!InResult.FineMesh || !GetInputRoot().FineWanted.Contains(Key))
		return false;
	const FVoxelSection* Section = Module.GetRuntime()->FindSection(Key);
	if (!Section || Section->Stamp.Epoch != InResult.Stamp.WorldEpoch || Section->Stamp.Token != InResult.Stamp.Token ||
		Section->CommittedRevision != InResult.Stamp.Revision)
		return false;
	FineReady.Add(Key);
	FineRevisions.Add(Key, InResult.Stamp.Revision);
	if (HasRenderableMesh(*InResult.FineMesh)) FineSectionsWithRenderableMesh.Add(Key);
	else FineSectionsWithRenderableMesh.Remove(Key);
	IndexCoverage(FVoxelViewKey{Key, 0});
	FineLastWanted.Add(Key, FPlatformTime::Seconds());
	if (const FVoxelFinePageKey* Page = GetInputRoot().FinePagePlan.SectionOwners.Find(Key))
		MarkFinePageDirty(*Page);
	bFinePresentationDirty = true;
	bTerrainBuildStageDirty = true;
	MarkCoverageDirty(FineCoverageRect(Key));
	return true;
}

bool FVoxelViewManager::PublishSurface(const FVoxelTaskResult& InResult)
{
	const auto* DesiredGeometry = GetViewInterest().FindGeometry(InResult.Stamp.SurfaceKey);
	if (!InResult.Surface || !DesiredGeometry || InResult.Surface->Geometry != *DesiredGeometry)
		return false;
	const FVoxelSurfaceTileKey& Key = InResult.Stamp.SurfaceKey;
	if (!InResult.Surface || !InResult.SurfaceMesh || !GetInputRoot().SurfaceWanted.Contains(Key) ||
		!IsRepresentationStampCurrent(InResult.Stamp) ||
		Module.GetRuntime()->GetChangeHierarchy().GetSurfaceRevision(Key) != InResult.Stamp.Revision)
	{
		return false;
	}

	FVoxelViewSourceId SourceId = SurfaceSources.FindRef(Key);
	const int32 TileSide = InResult.Surface->GetTileSide();
	InResult.SurfaceMesh->Stamp = InResult.Stamp;
	const TSharedPtr<const FVoxelSectionMeshResult, ESPMode::ThreadSafe> Mesh = InResult.SurfaceMesh;
	if (!Publisher->StageImmutable(BeginPublishGroup({2, Key.Coordinate, Key.Level}), SourceId,
			FVector(Key.Coordinate.X * TileSide, Key.Coordinate.Y * TileSide, 0) * Module.BlockSize(), Module.BlockSize(), Mesh, 2))
	{
		SurfaceReady.Remove(Key);
		return false;
	}
	SurfaceSources.Add(Key, SourceId);
	bTerrainBuildStageDirty = true;
	SurfaceReady.Add(Key);
	bHeightfieldTopologyDirty = true;
	SurfaceLastWanted.Add(Key, FPlatformTime::Seconds());
	SurfaceRevisions.Add(Key, InResult.Stamp.Revision);
	SurfaceData.Add(Key, InResult.Surface);
	IndexCoverage(Key);
	RecordTerrainMesh(
		{EVoxelTerrainRepresentation::Surface, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0), Key.Level}, *Mesh, InResult.ExecuteMilliseconds);
	RemovePreparedData({EVoxelTaskKind::GenerateSurface, InResult.Stamp});
	return true;
}

void FVoxelViewManager::PublishWater(const FVoxelTaskResult& InResult)
{
	const FVoxelSurfaceTileKey& Key = InResult.Stamp.SurfaceKey;

	if (!InResult.Water || !InResult.WaterMesh || !GetInputRoot().SurfaceWanted.Contains(Key) ||
		!IsRepresentationStampCurrent(InResult.Stamp) ||
		Module.GetRuntime()->GetChangeHierarchy().GetSurfaceRevision(Key) != InResult.Stamp.Revision)
	{
		return;
	}

	FVoxelViewSourceId SourceId = WaterSources.FindRef(Key);

	const int32 TileSide = (InResult.Water->Side - 1) * InResult.Water->Step;
	InResult.WaterMesh->Stamp = InResult.Stamp;

	if (Publisher->Stage(BeginPublishGroup({2, Key.Coordinate, Key.Level}), SourceId,
			FVector(Key.Coordinate.X * TileSide, Key.Coordinate.Y * TileSide, 0) * Module.BlockSize(), Module.BlockSize(), MoveTemp(*InResult.WaterMesh), 2))
	{
		WaterSources.Add(Key, SourceId);
	}
}

bool FVoxelViewManager::PublishMacro(const FVoxelTaskResult& InResult)
{
	const auto* DesiredGeometry = GetViewInterest().FindGeometry(InResult.Stamp.MacroKey);
	if (!InResult.Macro || !DesiredGeometry || InResult.Macro->Geometry != *DesiredGeometry)
	{
		return false;
	}

	const FVoxelMacroTileKey& Key = InResult.Stamp.MacroKey;

	if (!InResult.MacroMesh || !GetInputRoot().MacroWanted.Contains(Key) || !IsRepresentationStampCurrent(InResult.Stamp) ||
		Module.GetRuntime()->GetChangeHierarchy().GetMacroRevision(Key) != InResult.Stamp.Revision)
	{
		return false;
	}

	FVoxelViewSourceId SourceId = MacroSources.FindRef(Key);
	const int32 TileSide = InResult.Macro->GetTileSide();
	InResult.MacroMesh->Stamp = InResult.Stamp;
	const TSharedPtr<const FVoxelSectionMeshResult, ESPMode::ThreadSafe> Mesh = InResult.MacroMesh;

	if (Publisher->StageImmutable(BeginPublishGroup({3, Key.Coordinate, Key.Level}), SourceId,
			FVector(Key.Coordinate.X * TileSide, Key.Coordinate.Y * TileSide, 0) * Module.BlockSize(), Module.BlockSize(), Mesh, 3))
	{
		MacroSources.Add(Key, SourceId);
		MacroData.Add(Key, InResult.Macro);
		MacroReady.Add(Key);
		MacroLastWanted.Add(Key, FPlatformTime::Seconds());
		MacroRevisions.Add(Key, InResult.Stamp.Revision);

		bTerrainBuildStageDirty = true;
		bHeightfieldTopologyDirty = true;
		IndexCoverage(Key);
		RecordTerrainMesh(
			{EVoxelTerrainRepresentation::Macro, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0), Key.Level}, *Mesh, InResult.ExecuteMilliseconds);
		RemovePreparedData({EVoxelTaskKind::GenerateMacro, InResult.Stamp});
		return true;
	}

	MacroReady.Remove(Key);
	return false;
}

bool FVoxelViewManager::IsFineCoverageReady(const FIntVector& InSection, const IVoxelTerrainPresentedSnapshot* InPresented) const
{
	if (!InPresented || InPresented->GetWorldEpoch() != WorldEpoch) return false;
	const auto* Evidence = InPresented->Find(InSection);
	if (!Evidence || Evidence->Content.SampleStepCells != 1 ||
		(Evidence->Owner.Kind != EVoxelFineOwnerKind::F0 && Evidence->Owner.Kind != EVoxelFineOwnerKind::F1Plus)) return false;
	const auto Geometry = StaticCastSharedPtr<const FVoxelFineShardEvidence>(Evidence->GeometryLease);
	return Geometry && Module.IsOverlayVersionCurrent(Geometry->OverlayVersion) &&
		Evidence->Content.GeneratorIdentity == Module.GetManifest().BaseSampleHash &&
		Evidence->Content.RecipeRevision == Module.GetManifest().RecipeHash &&
		Evidence->Content.RegistryRevision == Module.GetRegistry()->Hash &&
		Evidence->Content.ShapeRevision == Module.GetShapes()->GetContentHash() &&
		Geometry->Attempt.Input.DataRevision == Module.GetRuntime()->GetChangeHierarchy().GetFineShardRevision(Geometry->Attempt.Input.Shard);
}

bool FVoxelViewManager::IsFinePresented(const FIntVector& InSection) const
{
	return IsLatestFinePresented(InSection);
}

void FVoxelViewManager::RebuildFinePagePlan()
{
	const auto& Planned = GetViewInterest().FinePagePlan;
	FVoxelFinePagePlan Next;
	if (Planned)
	{
		Next = *Planned;
	}
	else
	{
		TArray<FVoxelStreamingSource> Sources;
		for (const auto& Pair : GetViewInterest().Sources)
			Sources.Add(Pair.Value.Source);
		FString Error;
		if (!FVoxelFinePagePlanner::Build(GetInputRoot().FineWanted, Sources, Module.GetViewSettings(), Next, Error))
		{
			if (LastFinePagePlanningError != Error)
			{
				UE_LOG(LogTemp, Error, TEXT("Fine page plan rejected; committed layout retained: %s"), *Error);
				LastFinePagePlanningError = Error;
			}
			return;
		}
	}
	LastFinePagePlanningError.Reset();
	for (const auto& Pair : Next.SectionOwners)
	{
		const FVoxelFinePageKey* Previous = GetInputRoot().FinePagePlan.SectionOwners.Find(Pair.Key);
		if (!Previous || *Previous != Pair.Value)
		{
			InvalidateFinePageLayout(Pair.Value);
			if (Previous)
			{
				InvalidateFinePageLayout(*Previous);
			}
			MarkCoverageDirty(FineCoverageRect(Pair.Key));
		}
	}
	for (const auto& Pair : GetInputRoot().FinePagePlan.SectionOwners)
	{
		if (!Next.SectionOwners.Contains(Pair.Key))
		{
			InvalidateFinePageLayout(Pair.Value);
			MarkCoverageDirty(FineCoverageRect(Pair.Key));
		}
	}
	if (Next.Pages.Num() != GetInputRoot().FinePagePlan.Pages.Num() || !Next.Pages.Difference(GetInputRoot().FinePagePlan.Pages).IsEmpty())
	{
		++FinePageLayoutRevision;
	}
	for (const auto& Page : GetInputRoot().FinePagePlan.Pages)
		if (!Next.Pages.Contains(Page))
		{
			RetireFinePageLayoutState(Page);
			QueueRetirement({0, Page.Coordinate, Page.Level});
		}
	GetInputRoot().FinePagePlan = MoveTemp(Next);
	bFinePresentationDirty |= !DirtyFinePages.IsEmpty();
}

void FVoxelViewManager::GatherFinePageCandidates(const TSet<FVoxelViewKey>& InCandidates, TSet<FVoxelFinePageKey>& OutPages) const
{
	OutPages.Reset();
	const auto AddScopedPages = [this, &OutPages](const TSet<FVoxelFinePageKey>& Pages)
	{
		for (const FVoxelFinePageKey& Page : Pages)
		{
			const FVoxelGenerationBounds Bounds = Page.GetBounds();
			if (CoverageAffects({FIntPoint(Bounds.Min.X, Bounds.Min.Y), FIntPoint(Bounds.Max.X, Bounds.Max.Y)}))
				OutPages.Add(Page);
		}
	};
	AddScopedPages(DirtyFinePages);
	AddScopedPages(PendingFinePages);
	for (const FVoxelViewKey& Node : InCandidates)
	{
		if (Node.Level != 0)
			continue;
		if (const FVoxelFinePageKey* Page = PresentedFineSectionOwners.Find(Node.Coordinate))
			OutPages.Add(*Page);
		if (const FVoxelFinePageKey* Page = GetInputRoot().FinePagePlan.SectionOwners.Find(Node.Coordinate))
			OutPages.Add(*Page);
	}
	for (const FVoxelFinePageKey& Page : OutPages.Array())
	{
		TArray<FIntVector> Sections;
		FVoxelFinePagePlanner::GatherSections(Page, Sections);
		for (const FIntVector& Section : Sections)
		{
			if (const FVoxelFinePageKey* Desired = GetInputRoot().FinePagePlan.SectionOwners.Find(Section))
				OutPages.Add(*Desired);
		}
	}
}

void FVoxelViewManager::InvalidateFinePresentation(const FIntVector& InSection)
{
	FineSectionsWithRenderableMesh.Remove(InSection);
	FineReady.Remove(InSection);
	FineRevisions.Remove(InSection);
	if (const FVoxelFinePageKey* Page = GetInputRoot().FinePagePlan.SectionOwners.Find(InSection))
	{
		MarkFinePageDirty(*Page);
	}
	if (const FVoxelFinePageKey* Page = PresentedFineSectionOwners.Find(InSection))
		MarkFinePageDirty(*Page);
	bFinePresentationDirty = true;
	MarkCoverageDirty(FineCoverageRect(InSection));
}

FVoxelCoverageRect FVoxelViewManager::TerrainCoverageRect(const FVoxelViewKey& InKey) const
{
	return FineCoverageRect(InKey.Coordinate);
}

void FVoxelViewManager::BuildCoveragePassSnapshot(FCoveragePassSnapshot& OutSnapshot) const
{
	++CoverageSnapshotBuildCount;
	OutSnapshot = {};
	TSet<FIntVector> FineCandidates;
	TSet<FVoxelSurfaceTileKey> SurfaceCandidates;
	TSet<FVoxelMacroTileKey> MacroCandidates;
	if (bActiveCoverageFull)
	{
		CaptureCoverageCandidates(FineCandidates, SurfaceCandidates, MacroCandidates);
		SurfaceCandidates = GetInputRoot().SurfaceWanted;
		MacroCandidates = GetInputRoot().MacroWanted;
	}
	else
		CaptureCoverageCandidates(FineCandidates, SurfaceCandidates, MacroCandidates);
	for (const FIntVector& Section : FineCandidates)
	{
		if (!GetInputRoot().FineWanted.Contains(Section) || !VisibleTerrainNodes.Contains({Section, 0}) || !IsFinePresented(Section))
			continue;
		OutSnapshot.PresentedFineSections.Add(Section);
		if (const auto* Owner = PresentedFineSectionOwners.Find(Section)) OutSnapshot.PresentedFineOwners.Add(Section, *Owner);
		OutSnapshot.Fine.Add(FineCoverageBox(Section));
	}
	for (const auto& Key : SurfaceCandidates)
	{
		FVoxelViewSourceId SourceId = SurfaceSources.FindRef(Key);
		if (GetInputRoot().SurfaceWanted.Contains(Key) && SurfaceReady.Contains(Key) && SourceId && !Publisher->IsHidden(SourceId) && Publisher->IsCommitted(SourceId))
			OutSnapshot.Surface.Add(SurfaceCoverageRect(Key));
	}
	for (const auto& Key : MacroCandidates)
	{
		FVoxelViewSourceId SourceId = MacroSources.FindRef(Key);
		if (GetInputRoot().MacroWanted.Contains(Key) && MacroReady.Contains(Key) && SourceId && !Publisher->IsHidden(SourceId) && Publisher->IsCommitted(SourceId))
			OutSnapshot.Macro.Add(MacroCoverageRect(Key));
	}
	OutSnapshot.Heightfield = OutSnapshot.Surface;
	OutSnapshot.Heightfield.Append(OutSnapshot.Macro);
	for (const auto& Key : SurfaceCandidates)
		OutSnapshot.WantedHeightfield.Add(SurfaceCoverageRect(Key));
	for (const auto& Key : MacroCandidates)
		OutSnapshot.WantedHeightfield.Add(MacroCoverageRect(Key));
	OutSnapshot.bComplete = true;
}

bool FVoxelViewManager::IsFineReplacementReady(const FIntVector& InKey, const FCoveragePassSnapshot& InSnapshot) const
{
	return VoxelCoverage::IsFullyCovered2D(FineCoverageRect(InKey), InSnapshot.Heightfield);
}

bool FVoxelViewManager::IsSurfaceReplacementReady(const FVoxelSurfaceTileKey& InKey, const FCoveragePassSnapshot& InSnapshot) const
{
	return VoxelCoverage::IsFullyCovered2D(SurfaceCoverageRect(InKey), InSnapshot.Macro);
}

bool FVoxelViewManager::IsMacroReplacementReady(const FVoxelMacroTileKey& InKey, const FCoveragePassSnapshot& InSnapshot) const
{
	return VoxelCoverage::IsFullyCovered2D(MacroCoverageRect(InKey), InSnapshot.Surface);
}

double FVoxelViewManager::TerrainDeadline(const double InMaximumMilliseconds) const
{
	return Module.GetTerrainFrameContext().Deadline(InMaximumMilliseconds);
}

void FVoxelViewManager::IndexCoverage(const FVoxelViewKey& InKey)
{
	FVoxelCoverageRecord Value;
	auto* Record = &Value;
	if (InKey.Level != 0) return;
	Record->Geometry.Key = FVoxelTerrainSpatialKey::FineSection(InKey.Coordinate);
	Record->Stamp = {WorldEpoch, 0, FineRevisions.FindRef(InKey.Coordinate), 0};
	Record->bCommitted = VisibleTerrainNodes.Contains(InKey);
	Record->bWanted = GetInputRoot().FineWanted.Contains(InKey.Coordinate);
	Record->bHasGeometry = FineReady.Contains(InKey.Coordinate) && FineSectionsWithRenderableMesh.Contains(InKey.Coordinate);
	Record->Geometry.SampleStepCells = 1;
	Record->Geometry.WorldMinZ = Module.GetManifest().Settings.MinZ;
	Record->Geometry.WorldMaxZ = Module.GetManifest().Settings.MaxZ;
	Record->bReady = IsFineGeometryPrepared(InKey.Coordinate);
	if (const auto* Actual = Publisher->GetTerrainRenderer().FindPresentedAtom(InKey.Coordinate))
	{
		Record->Stamp.ContentRevision = Actual->Evidence.Content.DataRevision;
		Record->bCommitted = IsLatestFinePresented(InKey.Coordinate);
		Record->bReady |= Record->bCommitted;
		Record->bHasGeometry = !Actual->Evidence.bKnownEmpty;
	}
	const auto Bounds = FineCoverageBox(InKey.Coordinate);
	Record->Min = Bounds.Min;
	Record->Max = Bounds.Max;
	ApplyCoverageIndexRecord(*Record);
}

void FVoxelViewManager::IndexCoverage(const FVoxelSurfaceTileKey& InKey)
{
	FVoxelCoverageRecord Value;
	auto* Record = &Value;
	Record->Geometry.Key = {EVoxelTerrainRepresentation::Surface, FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0), InKey.Level};
	if (const auto Data = SurfaceData.FindRef(InKey))
		Record->Geometry = Data->Geometry;
	else if (const auto* Geometry = GetViewInterest().FindGeometry(InKey))
		Record->Geometry = *Geometry;
	Record->Geometry.WorldMinZ = Module.GetManifest().Settings.MinZ;
	Record->Geometry.WorldMaxZ = Module.GetManifest().Settings.MaxZ;
	Record->Stamp = {WorldEpoch, 0, SurfaceRevisions.FindRef(InKey), 0};
	Record->bWanted = GetInputRoot().SurfaceWanted.Contains(InKey);
	Record->bReady = SurfaceReady.Contains(InKey);
	Record->bHasGeometry = Record->bReady;
	Record->bCommitted = SurfaceSources.FindRef(InKey) && Publisher->IsCommitted(SurfaceSources.FindRef(InKey));
	Record->Geometry.Key.TryBounds(Record->Geometry.WorldMinZ, Record->Geometry.WorldMaxZ, Record->Min, Record->Max);
	ApplyCoverageIndexRecord(*Record);
}

void FVoxelViewManager::IndexCoverage(const FVoxelMacroTileKey& InKey)
{
	FVoxelCoverageRecord Value;
	auto* Record = &Value;
	Record->Geometry.Key = {EVoxelTerrainRepresentation::Macro, FIntVector(InKey.Coordinate.X, InKey.Coordinate.Y, 0), InKey.Level};
	if (const auto Data = MacroData.FindRef(InKey))
		Record->Geometry = Data->Geometry;
	else if (const auto* Geometry = GetViewInterest().FindGeometry(InKey))
		Record->Geometry = *Geometry;
	Record->Geometry.WorldMinZ = Module.GetManifest().Settings.MinZ;
	Record->Geometry.WorldMaxZ = Module.GetManifest().Settings.MaxZ;
	Record->Stamp = {WorldEpoch, 0, MacroRevisions.FindRef(InKey), 0};
	Record->bWanted = GetInputRoot().MacroWanted.Contains(InKey);
	Record->bReady = MacroReady.Contains(InKey);
	Record->bHasGeometry = Record->bReady;
	Record->bCommitted = MacroSources.FindRef(InKey) && Publisher->IsCommitted(MacroSources.FindRef(InKey));
	Record->Geometry.Key.TryBounds(Record->Geometry.WorldMinZ, Record->Geometry.WorldMaxZ, Record->Min, Record->Max);
	ApplyCoverageIndexRecord(*Record);
}

void FVoxelViewManager::CaptureCoverageCandidates(
	TSet<FIntVector>& OutFine, TSet<FVoxelSurfaceTileKey>& OutSurface, TSet<FVoxelMacroTileKey>& OutMacro) const
{
	for (const FVoxelCoverageRect& Rect : ActiveDirtyCoverageRects)
	{
		FVoxelCoverageLocalSnapshot Snapshot;
		CoverageIndex.Capture(FIntVector(Rect.Min.X - 1, Rect.Min.Y - 1, MIN_int32 + 1), FIntVector(Rect.Max.X + 1, Rect.Max.Y + 1, MAX_int32), Snapshot);
		CoverageIndexNodesVisited += Snapshot.VisitedIndexNodes;
		CoverageRecordsExamined += Snapshot.ExaminedRecords;
		CoverageRecordsCaptured += Snapshot.Records.Num();
		CoverageReadGuards += Snapshot.Guards.Num();
		for (const auto& Record : Snapshot.Records)
		{
			const auto& Key = Record->Geometry.Key;
			switch (Key.Representation)
			{
			case EVoxelTerrainRepresentation::Fine:
				OutFine.Add(Key.Coordinate);
				break;
			case EVoxelTerrainRepresentation::Surface:
				OutSurface.Add({FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level});
				break;
			case EVoxelTerrainRepresentation::Macro:
				OutMacro.Add({FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level});
				break;
			default:
				break;
			}
		}
	}
}

void FVoxelViewManager::RefreshIndexedCoverage(const FVoxelCoverageRect& InBounds)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CoverageRefreshIndexed);
	FVoxelCoverageLocalSnapshot Snapshot;
	CoverageIndex.Capture(FIntVector(InBounds.Min.X, InBounds.Min.Y, MIN_int32 + 1), FIntVector(InBounds.Max.X, InBounds.Max.Y, MAX_int32), Snapshot);
	for (const auto& Record : Snapshot.Records)
	{
		const auto& Key = Record->Geometry.Key;
		switch (Key.Representation)
		{
		case EVoxelTerrainRepresentation::Fine:
		case EVoxelTerrainRepresentation::Surface:
			IndexCoverage(FVoxelSurfaceTileKey{FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level});
			break;
		case EVoxelTerrainRepresentation::Macro:
			IndexCoverage(FVoxelMacroTileKey{FIntPoint(Key.Coordinate.X, Key.Coordinate.Y), Key.Level});
			break;
		default:
			break;
		}
	}
}

const FVoxelInterestSet& FVoxelViewManager::GetViewInterest() const
{
	if (bRetirementReadScope && RetirementInterestSnapshot)
		return *RetirementInterestSnapshot;
	if (bCoverageReadScope && CoverageInterestSnapshot)
		return *CoverageInterestSnapshot;
	return AppliedInterestSnapshot ? *AppliedInterestSnapshot : Module.GetCurrentInterest();
}

void FVoxelViewManager::MarkFinePageDirty(const FVoxelFinePageKey& InPage)
{
	DirtyFinePages.Add(InPage);
	bFinePresentationDirty = true;
}

void FVoxelViewManager::InvalidateFinePageLayout(const FVoxelFinePageKey& InPage)
{
	MarkFinePageDirty(InPage);
}

void FVoxelViewManager::RetireFinePageLayoutState(const FVoxelFinePageKey& InPage)
{
	DirtyFinePages.Remove(InPage);
}

bool FVoxelViewManager::IsCriticalDependency(const FVoxelTerrainSpatialKey& InKey) const
{
	return Module.GetCurrentInterest().CriticalDependencies.Contains(InKey);
}

bool FVoxelViewManager::IsCriticalDependency(const FVoxelViewAdmission& InAdmission) const
{
	if (InAdmission.Kind == EVoxelViewAdmissionKind::Fine)
	{
		const auto& Interest = Module.GetCurrentInterest();
		if (Interest.FinePagePlan)
		{
			const auto* Page = Interest.FinePagePlan->SectionOwners.Find(InAdmission.FineKey);
			if (Page && Interest.CriticalFinePages.Contains(*Page))
			{
				return true;
			}
		}
		const auto* Demand = Interest.Exact.Find(InAdmission.FineKey);
		return Demand && (Demand->bWarmupData || Demand->bWarmupCollision || Demand->bMovementCriticalData || Demand->bMovementCriticalCollision ||
							 Demand->bMovementCriticalFine);
	}
	const FVoxelTerrainSpatialKey Key =
		InAdmission.Kind == EVoxelViewAdmissionKind::Surface
			? FVoxelTerrainSpatialKey{EVoxelTerrainRepresentation::Surface,
				  FIntVector(InAdmission.SurfaceKey.Coordinate.X, InAdmission.SurfaceKey.Coordinate.Y, 0), InAdmission.SurfaceKey.Level}
			: FVoxelTerrainSpatialKey{EVoxelTerrainRepresentation::Macro, FIntVector(InAdmission.MacroKey.Coordinate.X, InAdmission.MacroKey.Coordinate.Y, 0),
				  InAdmission.MacroKey.Level};
	return IsCriticalDependency(Key);
}

FVoxelGameThreadContinuation FVoxelViewManager::ResolveCoverageVisibilitySteps()
{
	bCoverageRetryRequested = false;
	ON_SCOPE_EXIT
	{
		if (bCoverageRetryRequested)
		{
			// 失败发生在提交之前；归还原分组，下一轮按最新输入重新计算覆盖。
			RestorePublicationGroups();
			bHeightfieldTopologyDirty = true;
		}
	};
	PrepareFineShardPresentations();
	const auto PresentedFine = CapturePresentedSnapshot();
	check(!GetInputRoot().bInitialLayout);
	FPublicationLayout Layout;
	Layout.PlanningStartedSeconds = FPlatformTime::Seconds();
	auto& CoverageSnapshot = Layout.CoverageSnapshot;
	auto& TerrainSourceCandidates = Layout.TerrainSourceCandidates;
	auto& TargetTerrainNodes = Layout.TargetTerrainNodes;
	auto& PreviousTerrainNodes = Layout.PreviousTerrainNodes;
	auto& CandidateLease = Layout.CandidateLease;
	auto& LocalFineKeys = Layout.LocalFineKeys;
	auto& LocalSurfaceKeys = Layout.LocalSurfaceKeys;
	auto& LocalMacroKeys = Layout.LocalMacroKeys;
	bool bCaptured = false;
	co_await CaptureCoverageCandidateSteps(LocalFineKeys, LocalSurfaceKeys, LocalMacroKeys, CandidateLease, bCaptured);
	if (!bCaptured) { RetryActiveCoverage(); co_return; }
	for (const auto& Key : LocalFineKeys)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		if (VisibleTerrainNodes.Contains({Key, 0}))
			PreviousTerrainNodes.Add({Key, 0});
	}
	co_await BuildCoverageSnapshotSteps(CoverageSnapshot);
	if (!CoverageSnapshot.bComplete) { RetryActiveCoverage(); co_return; }
	co_await VoxelGameThread::AppendSteps(TargetTerrainNodes, PreviousTerrainNodes);
	for (const FVoxelViewKey& Node : PreviousTerrainNodes)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		const bool bWanted = GetInputRoot().FineWanted.Contains(Node.Coordinate);
		if (!bWanted)
		{
			bool bReplacement = Node.Level == 0 && !VoxelCoverage::IntersectsAny2D(FineCoverageRect(Node.Coordinate), CoverageSnapshot.WantedHeightfield);
			if (!bReplacement)
			{
				co_await VoxelCoverage::IsFullyCovered2DSteps(TerrainCoverageRect(Node), CoverageSnapshot.Heightfield, bReplacement);
			}
			if (bReplacement)
			{
				TargetTerrainNodes.Remove(Node);
			}
		}
		if (CoverageAffects(TerrainCoverageRect(Node)))
			TerrainSourceCandidates.Add(Node);
	}
	for (const FIntVector& Section : LocalFineKeys)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		if (GetInputRoot().FineWanted.Contains(Section) && IsFineCoverageReady(Section, PresentedFine.Get()))
			TargetTerrainNodes.Add({Section, 0});
	}
	for (const auto& Node : TargetTerrainNodes)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		if (CoverageAffects(TerrainCoverageRect(Node)))
			TerrainSourceCandidates.Add(Node);
	}
	if (bCoverageRetryRequested) co_return;
	if (!bActiveCoverageFull)
	{
		auto TerrainRect = [this](const FVoxelViewKey& Key)
		{
			return FineCoverageRect(Key.Coordinate);
		};
		for (const FVoxelViewKey& Key : TargetTerrainNodes)
		{
			co_await FVoxelGameThreadContinuation::Yield();
			if (!VisibleTerrainNodes.Contains(Key) && !CoverageAffects(TerrainRect(Key)))
			{
				ExpandActiveCoverage(TerrainRect(Key));
				TerrainSourceCandidates.Add(Key);
			}
		}
		if (!bActiveCoverageFull)
		{
			for (const FVoxelViewKey& Key : PreviousTerrainNodes)
			{
				co_await FVoxelGameThreadContinuation::Yield();
				if (!TargetTerrainNodes.Contains(Key) && !CoverageAffects(TerrainRect(Key)))
				{
					ExpandActiveCoverage(TerrainRect(Key));
					TerrainSourceCandidates.Add(Key);
				}
			}
		}
	}
	co_await PublishTerrainLayoutSteps(MoveTemp(Layout));
}

FVoxelGameThreadContinuation FVoxelViewManager::RecheckPublishedCoverageSteps(const uint64 InIncarnation, TArray<FVoxelCoverageRect> InRecheck)
{
	for (const auto& Rect : InRecheck)
	{
		co_await FVoxelGameThreadContinuation::Yield();
		if (InIncarnation != TaskOwnerIncarnation) co_return;
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_ViewPublishedCoverageRecheck);
		MarkCoverageDirty(Rect);
	}
}

void FVoxelViewManager::ApplyTaskServicePriority(FVoxelTaskRequest& InRequest) const
{
	FVoxelTerrainServicePriority Priority;
	if (ResolveTaskServicePriority(InRequest.Kind, InRequest.Stamp, InRequest.WorkClass, Priority))
	{
		InRequest.ServiceBand = Priority.Band;
		InRequest.DistanceScore = Priority.DistanceCells;
		InRequest.ForwardScore = Priority.ForwardScore;
		InRequest.SourcePriority = Priority.SourcePriority;
		InRequest.SourceStableKey = Priority.SourceStableKey;
	}
}

bool FVoxelViewManager::CanEnqueueViewTask(const FVoxelTaskRequest& InRequest)
{
	FVoxelTaskRequest Candidate;
	Candidate.Kind = InRequest.Kind;
	Candidate.Stamp = InRequest.Stamp;
	Candidate.GenerationConsumer = InRequest.GenerationConsumer;
	Candidate.WorkClass = InRequest.WorkClass;
	Candidate.TerrainStage = InRequest.TerrainStage;
	Candidate.SourcePriority = InRequest.SourcePriority;
	Candidate.DistanceScore = InRequest.DistanceScore;
	Candidate.ForwardScore = InRequest.ForwardScore;
	Candidate.SourceStableKey = InRequest.SourceStableKey;
	Candidate.ServiceBand = InRequest.ServiceBand;
	Candidate.InputBytes = InRequest.InputBytes;
	Candidate.ReservedBytes = InRequest.ReservedBytes;
	ApplyTaskServicePriority(Candidate);
	return Scheduler.CanEnqueue(Candidate);
}

bool FVoxelViewManager::EnqueueViewTask(FVoxelTaskRequest&& InRequest)
{
	if (HasDeferredRepresentation(InRequest.Stamp)) return false;
	// 本地粗层原先走 Module 默认分发；交接必须与显式 Apply 使用同一生命周期。
	if (!InRequest.Apply && (
		InRequest.Kind == EVoxelTaskKind::BuildSurface || InRequest.Kind == EVoxelTaskKind::BuildMacro))
	{
		const auto Consumer = InRequest.GenerationConsumer.IsValid() ? InRequest.GenerationConsumer : Scheduler.GetControlConsumer();
		FString BindingError;
		if (!InRequest.BindApply(Scheduler.GetTerrainResources(), Consumer,
			[this](FVoxelTaskResult&& Result) { OnTask(MoveTemp(Result)); }, BindingError))
		{
			Scheduler.ObserveDemand(InRequest.Kind, InRequest.Stamp,
				BindingError.StartsWith(TEXT("CapacityBlocked")) ? EVoxelTaskBlockReason::InputMemory : EVoxelTaskBlockReason::Oversized);
			return false;
		}
	}
	ApplyTaskServicePriority(InRequest);
	if (InRequest.Apply)
	{
		const auto Consumer = InRequest.GenerationConsumer.IsValid() ? InRequest.GenerationConsumer : Scheduler.GetControlConsumer();
		const uint64 MetadataBytes = VoxelBoundedAllocation::WorkerSharedBytes<FGrantedCoverageApply>() +
			VoxelBoundedAllocation::WorkerSharedBytes<FVoxelTaskResult>() +
			VoxelBoundedAllocation::FunctionBytes<FDeferredGrantedCoverageApply, false>();
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
		const auto Admission = Scheduler.GetTerrainResources()->TryAcquire(Consumer, EVoxelTerrainResourcePool::Input,
			MetadataBytes, MetadataLease, 0, InRequest.GetBindingBytes() + InRequest.GetRequiredBindingInputBytes(),
			InRequest.GetBindingLeaseCount() + InRequest.GetRequiredBindingInputLeaseCount());
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			Scheduler.ObserveDemand(InRequest.Kind, InRequest.Stamp,
				Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
			return false;
		}
		const uint64 PreviousRequiredInputBytes = InRequest.GetRequiredBindingInputBytes();
		const int32 PreviousRequiredLeaseCount = InRequest.GetRequiredBindingInputLeaseCount();
		InRequest.SetRequiredBindingInput(PreviousRequiredInputBytes + MetadataBytes, PreviousRequiredLeaseCount + 1);
		FString BindingError;
		if (!InRequest.WrapApply(Scheduler.GetTerrainResources(), Consumer,
			[this, MetadataLease, Kind = InRequest.Kind](TFunction<void(FVoxelTaskResult&&)>&& Previous,
				TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> PreviousLease)
		{
			const auto Apply = VoxelBoundedAllocation::MakeWorkerShared<FGrantedCoverageApply>(MetadataLease);
			Apply->MetadataLease = MetadataLease;
			Apply->PreviousLease = MoveTemp(PreviousLease);
			Apply->Apply = MoveTemp(Previous);
			Apply->Context = this;
			Apply->BeforeApply = [](void* Context, const FVoxelTaskResult& Result)
			{
				if (!Result.Stamp.bHasGeometryIdentity) return;
				auto& Manager = *static_cast<FVoxelViewManager*>(Context);
				auto* Attempt = Manager.RepresentationAttempts.Find(Result.Stamp.GeometryIdentity.Key);
				if (Attempt && Attempt->Stamp == Result.Stamp && Attempt->DeferredKind == Result.Kind)
					Attempt->DeferredKind = EVoxelTaskKind::None;
			};
			return [this, Apply, Kind](FVoxelTaskResult&& InResult)
		{
			const bool bDeferred = ShouldDeferCoverage(InResult.Stamp);
			if (bDeferred)
			{
				const auto Result = VoxelBoundedAllocation::MakeWorkerShared<FVoxelTaskResult>(Apply->MetadataLease, MoveTemp(InResult));
				if (Result->bSuccess && !Result->bCanceled && IsRepresentationStampCurrent(Result->Stamp) &&
					(Kind == EVoxelTaskKind::BuildSurface || Kind == EVoxelTaskKind::BuildMacro))
				{
					auto& Attempt = RepresentationAttempts.FindChecked(Result->Stamp.GeometryIdentity.Key);
					check(Attempt.DeferredKind == EVoxelTaskKind::None);
					Attempt.DeferredKind = Kind;
				}
				const auto Bounds = CoverageBounds(Result->Stamp);
				DeferredCoverageCallbacks.Enqueue({Bounds, FDeferredGrantedCoverageApply{Apply, Result}, Apply->MetadataLease});
				return;
			}
			Apply->Consume(MoveTemp(InResult));
		};
		}, BindingError))
		{
			InRequest.SetRequiredBindingInput(PreviousRequiredInputBytes, PreviousRequiredLeaseCount);
			Scheduler.ObserveDemand(InRequest.Kind, InRequest.Stamp,
				BindingError.StartsWith(TEXT("Oversized")) ? EVoxelTaskBlockReason::Oversized : EVoxelTaskBlockReason::InputMemory);
			return false;
		}
	}
	return Scheduler.Enqueue(MoveTemp(InRequest));
}

void FVoxelViewManager::RecordTerrainMesh(const FVoxelTerrainSpatialKey& InKey, const FVoxelSectionMeshResult& InMesh, const double InBuildMilliseconds)
{
	auto& Metrics = GeometryMetrics.FindOrAdd(InKey);
	if (const auto* Geometry = GetViewInterest().Geometry.Find(InKey))
		Metrics.Geometry = *Geometry;
	else
		Metrics.Geometry = {InKey, 1, Module.GetManifest().Settings.MinZ, Module.GetManifest().Settings.MaxZ, 0, 0};
	Metrics.Vertices = Metrics.Triangles = 0;
	for (const auto& Batch : InMesh.Batches)
	{
		Metrics.Vertices += Batch.Mesh.Vertices.Num();
		Metrics.Triangles += Batch.Mesh.Triangles.Num() / 3;
	}
	Metrics.MeshBytes = InMesh.Bytes();
	Metrics.BuildMilliseconds = InBuildMilliseconds;
	Metrics.bGenerated = true;
	++TerrainWorkMetrics.Completed;
	TerrainWorkMetrics.BuildMilliseconds += InBuildMilliseconds;
}

FVoxelTerrainWorkMetrics FVoxelViewManager::GetTerrainWorkMetrics() const
{
	return TerrainWorkMetrics;
}

void FVoxelViewManager::LogTerrainGeometryMetrics() const
{
	struct FBucket
	{
		int32 Pages = 0;
		uint64 Vertices = 0;
		uint64 Triangles = 0;
		uint64 Bytes = 0;
		double AreaCells = 0.0;
		double BuildMilliseconds = 0.0;
		TSet<FIntPoint> Footprints;
	};
	const auto Log = [this](const TCHAR* Phase, const TMap<FVoxelTerrainSpatialKey, FVoxelTerrainGeometryMetrics>& Values)
	{
		TMap<uint64, FBucket> Buckets;
		for (const auto& Pair : Values)
		{
			const auto& Metrics = Pair.Value;
			const auto& Geometry = Metrics.Geometry;
			auto& Bucket =
				Buckets.FindOrAdd((uint64(Geometry.Key.Representation) << 56) | (uint64(Geometry.Key.Level) << 48) | uint32(Geometry.SampleStepCells));
			++Bucket.Pages;
			Bucket.Vertices += Metrics.Vertices;
			Bucket.Triangles += Metrics.Triangles;
			Bucket.Bytes += Metrics.MeshBytes;
			bool bAlreadyCounted = false;
			Bucket.Footprints.Add(FIntPoint(Geometry.Key.Coordinate.X, Geometry.Key.Coordinate.Y), &bAlreadyCounted);
			if (!bAlreadyCounted)
			{
				Bucket.AreaCells += double(Geometry.Key.SideCells()) * Geometry.Key.SideCells();
			}
			Bucket.BuildMilliseconds += Metrics.BuildMilliseconds;
		}
		for (const auto& Pair : Buckets)
			UE_LOG(LogTemp, Display,
				TEXT("Voxel geometry actual: phase=%s epoch=%llu rep=%d level=%u step=%u pages=%d ownershipAreaCells=%.0f vertices=%llu triangles=%llu "
					 "bytes=%llu buildMs=%.3f"),
				Phase, WorldEpoch, int32(Pair.Key >> 56), uint8(Pair.Key >> 48), uint32(Pair.Key), Pair.Value.Pages, Pair.Value.AreaCells, Pair.Value.Vertices,
				Pair.Value.Triangles, Pair.Value.Bytes, Pair.Value.BuildMilliseconds);
	};
	Log(TEXT("generated"), GeometryMetrics);
	Log(TEXT("presented"), PresentedGeometryMetrics);
	const auto Work = GetTerrainWorkMetrics();
	UE_LOG(LogTemp, Display,
		TEXT("Voxel terrain work: epoch=%llu completed=%llu failed=%llu canceled=%llu stale=%llu retry=%llu buildMs=%.3f coverageSteps=%llu pendingCoverage=%d "
			 "ageMs=%.3f"),
		WorldEpoch, Work.Completed, Work.Failed, Work.Canceled, Work.Stale, Work.Retried, Work.BuildMilliseconds, CoverageMicrosteps,
		CoverageContinuation.IsValid(), CoverageContinuation.IsValid() ? (FPlatformTime::Seconds() - CoverageStartedSeconds) * 1000.0 : 0.0);
}
