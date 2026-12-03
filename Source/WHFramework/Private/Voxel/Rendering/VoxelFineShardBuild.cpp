#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Geometry/VoxelSectionMesher.h"
#include "Voxel/Geometry/VoxelCollisionBuilder.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

EVoxelTerrainResourceAdmission VoxelFineShardCapacity::TryReserve(
	const TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe>& InResources,
	const FVoxelGenerationConsumerKey& InConsumer, const EVoxelTerrainResourcePool InPool, const uint64 InBytes,
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& InOutLease, FString& OutError,
	uint64& OutBeforeVersion, const uint64 InAdditionalWorkingBytes, const uint64 InAdditionalStagedBytes,
	const int32 InAdditionalLeaseCount, EVoxelTerrainResourcePool* OutUnachievablePool)
{
	if (OutUnachievablePool)
	{
		*OutUnachievablePool = EVoxelTerrainResourcePool::Count;
	}
	OutBeforeVersion = InResources->ReleaseVersionExcludingOwner(InConsumer);
	if (!InConsumer.IsValid() || InPool >= EVoxelTerrainResourcePool::Count || InBytes == 0 ||
		InAdditionalLeaseCount < 0 || (InOutLease &&
			(!InOutLease->IsOwnedBy(*InResources) || InOutLease->GetPool() != InPool)) ||
		(InResources->GetControlConsumer().IsValid() &&
			InConsumer.WorldEpoch != InResources->GetControlConsumer().WorldEpoch))
	{
		OutError = TEXT("InvalidRequest: Fine capacity domain or lease");
		return EVoxelTerrainResourceAdmission::InvalidRequest;
	}
	FVoxelGenerationRequiredCapacity Sources;
	if (!FVoxelGenerationRequiredSourceScope::Collect(*InResources, InOutLease.Get(), Sources, OutError))
	{
		OutError = TEXT("CapacityUnachievable: Fine required source capacity cannot be represented");
		return EVoxelTerrainResourceAdmission::CapacityUnachievable;
	}
	const auto Limits = InResources->Snapshot().Limits;
	const uint64 PoolLimits[] = {Limits.InputBytes, Limits.WorkingBytes, Limits.StagedBytes,
		Limits.ResidentBytes - Limits.OverlapBytes, Limits.OverlapBytes};
	for (int32 Pool = 0; Pool < static_cast<int32>(EVoxelTerrainResourcePool::Count); ++Pool)
	{
		uint64 Remaining = PoolLimits[Pool];
		const uint64 Additional = Pool == static_cast<int32>(EVoxelTerrainResourcePool::Working)
			? InAdditionalWorkingBytes : Pool == static_cast<int32>(EVoxelTerrainResourcePool::Staged)
				? InAdditionalStagedBytes : 0;
		for (const uint64 Bytes : {Sources.Bytes[Pool], Additional,
			Pool == static_cast<int32>(InPool) ? InBytes : uint64(0)})
		{
			if (Bytes > Remaining)
			{
				if (OutUnachievablePool)
				{
					*OutUnachievablePool = static_cast<EVoxelTerrainResourcePool>(Pool);
				}
				OutError = TEXT("CapacityUnachievable: Fine retained inputs and indivisible native peak exceed pool limit");
				return EVoxelTerrainResourceAdmission::CapacityUnachievable;
			}
			Remaining -= Bytes;
		}
	}
	if (InAdditionalLeaseCount > MAX_int32 - Sources.LeaseCount)
	{
		OutError = TEXT("CapacityUnachievable: Fine required lease count exceeds integer range");
		return EVoxelTerrainResourceAdmission::CapacityUnachievable;
	}
	const uint64 InputBytes = Sources.Bytes[static_cast<int32>(EVoxelTerrainResourcePool::Input)];
	const int32 LeaseCount = Sources.LeaseCount + InAdditionalLeaseCount;
	const auto Admission = InOutLease ? InOutLease->TryResize(InBytes, InputBytes, LeaseCount) :
		InResources->TryAcquire(InConsumer, InPool, InBytes, InOutLease, 0, InputBytes, LeaseCount);
	if (Admission != EVoxelTerrainResourceAdmission::Granted)
	{
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
			? TEXT("CapacityBlocked: Fine native capacity admission")
			: Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable
				? TEXT("CapacityUnachievable: Fine native capacity and required inputs")
				: TEXT("InvalidRequest: Fine native capacity admission");
		return Admission;
	}
	OutError.Reset();
	return Admission;
}

const FVoxelSectionCollisionResult* FVoxelFineShardGeometry::FindBlockingGeometry(const FIntVector& InSection) const
{
	const int32 Span = Attempt.Input.Shard.SideCells / VoxelBlock::Size;
	const FIntVector Offset = InSection - Attempt.Input.Shard.Min / VoxelBlock::Size;
	if (Offset.GetMin() < 0 || Offset.GetMax() >= Span) return nullptr;
	return BlockingGeometry[Offset.X + Span * (Offset.Y + Span * Offset.Z)].Get();
}

bool FVoxelFineShardEvidence::TryIsFluid(const FIntVector& InCell, bool& bOutFluid) const
{
	bOutFluid = false;
	const FVoxelFineShardKey& Shard = Attempt.Input.Shard;
	if (!bCoverageValidated || !Shard.Bounds().Contains(InCell)) return false;
	if (FluidMask)
	{
		const FIntVector Local = InCell - Shard.Min;
		const int32 Side = Shard.SideCells;
		const int32 Index = Local.X + Side * (Local.Y + Side * Local.Z);
		if (!FluidMask->Words.IsValidIndex(Index / 32)) return false;
		bOutFluid = (FluidMask->Words[Index / 32] & (uint32(1) << (Index % 32))) != 0;
	}
	return true;
}

uint64 FVoxelFineShardGeometry::GetResourceAccountedBytes() const
{
	uint64 Bytes = MetadataLease ? MetadataLease->Bytes() : 0;
	if (FluidMask) Bytes += FluidMask->ResourceLease->Bytes();
	for (const FVoxelFineMeshPiece& Piece : Pieces)
	{
		// 每个 Piece 在提交时取得独立租约；这里不再临时创建 GT 去重表。
		if (Piece.Mesh && Piece.Mesh->ResourceLease)
		{
			Bytes += Piece.Mesh->ResourceLease->Bytes();
		}
	}
	for (const auto& Blocking : BlockingGeometry)
	{
		if (Blocking && Blocking->ResourceLease) Bytes += Blocking->ResourceLease->Bytes();
	}
	return Bytes;
}

bool FVoxelFineShardGeometry::TransferResources(const EVoxelTerrainResourcePool InPool) const
{
	bResidentResourcesReady.Store(false);
	bool bTransferred = MetadataLease && MetadataLease->Transfer(InPool);
	if (FluidMask) bTransferred &= FluidMask->ResourceLease->Transfer(InPool);
	for (const FVoxelFineMeshPiece& Piece : Pieces)
	{
		bTransferred &= Piece.Mesh && Piece.Mesh->ResourceLease && Piece.Mesh->ResourceLease->Transfer(InPool);
	}
	for (const auto& Blocking : BlockingGeometry)
	{
		if (Blocking) bTransferred &= Blocking->ResourceLease && Blocking->ResourceLease->Transfer(InPool);
	}
	bResidentResourcesReady.Store(bTransferred && InPool == EVoxelTerrainResourcePool::Resident);
	return bTransferred;
}

FIntVector FVoxelFineMeshPiece::GetBatchCellOrigin(const FVoxelRenderBatch& InBatch) const
{
	const int32 Side = FMath::Max(1, Key.SideCells / VoxelBlock::Size);
	const int32 Index = InBatch.FineAtomIndex;
	check(Index < Side * Side * Side);
	return Key.Min + FIntVector(Index % Side, (Index / Side) % Side, Index / (Side * Side)) * VoxelBlock::Size;
}

namespace
{
	bool FindFineModelPointInWindow(const FVoxelRuntimeDefinition& InDefinition, const FBox& InLocalWindow,
		FVector& OutPoint)
	{
		for (const auto& Section : InDefinition.BakedModel)
		{
			for (int32 Index = 0; Index < Section.Indices.Num(); Index += 3)
			{
				TArray<FVector, TInlineAllocator<9>> Polygon{
					Section.PositionsCm[Section.Indices[Index]],
					Section.PositionsCm[Section.Indices[Index + 1]],
					Section.PositionsCm[Section.Indices[Index + 2]]};
				for (int32 Face = 0; Face < 6 && !Polygon.IsEmpty(); ++Face)
				{
					const int32 Axis = Face / 2;
					const bool bUpper = (Face & 1) != 0;
					const double Plane = bUpper ? InLocalWindow.Max[Axis] : InLocalWindow.Min[Axis];
					TArray<FVector, TInlineAllocator<9>> Clipped;
					FVector Previous = Polygon.Last();
					for (const FVector& Point : Polygon)
					{
						const bool bPreviousInside = bUpper ? Previous[Axis] <= Plane : Previous[Axis] >= Plane;
						const bool bInside = bUpper ? Point[Axis] <= Plane : Point[Axis] >= Plane;
						if (bPreviousInside != bInside)
						{
							FVector Crossing = FMath::Lerp(Previous, Point, (Plane - Previous[Axis]) / (Point[Axis] - Previous[Axis]));
							Crossing[Axis] = Plane;
							Clipped.Add(Crossing);
						}
						if (bInside) Clipped.Add(Point);
						Previous = Point;
					}
					Polygon = MoveTemp(Clipped);
				}
				if (Polygon.IsEmpty()) continue;
				FVector Center = FVector::ZeroVector;
				for (const FVector& Point : Polygon) Center += Point;
				Center /= Polygon.Num();
				if (!InLocalWindow.IsInside(Center)) continue;
				OutPoint = Center;
				return true;
			}
		}
		return false;
	}
}

bool FVoxelFineExternalModel::Select(const FIntVector& InOwner, const FVoxelRuntimeDefinition& InDefinition,
	const double InBlockSizeCm, const TConstArrayView<FVoxelGenerationBounds> InWindows, FVoxelFineExternalModel& OutModel)
{
	if (InDefinition.Shape != EVoxelShapeKind::Custom || !InDefinition.ModelBoundsCm.IsValid ||
		!FMath::IsFinite(InBlockSizeCm) || InBlockSizeCm <= 0.0)
	{
		return false;
	}
	for (const auto& Window : InWindows)
	{
		if (Window.Contains(InOwner)) return false;
	}
	const FVector OwnerOrigin = (FVector(InOwner) + FVector(0.5, 0.5, 0.0)) * InBlockSizeCm;
	const FBox ModelBounds(OwnerOrigin + InDefinition.ModelBoundsCm.Min, OwnerOrigin + InDefinition.ModelBoundsCm.Max);
	TOptional<FIntVector> PresentationCell;
	for (const auto& Window : InWindows)
	{
		if (!Window.IsValid()) continue;
		const FBox WindowBounds(FVector(Window.Min) * InBlockSizeCm, FVector(Window.Max) * InBlockSizeCm);
		// 几何贴到外边界时，不为它建立近景加载需求。
		if (ModelBounds.Max.X <= WindowBounds.Min.X || ModelBounds.Min.X >= WindowBounds.Max.X ||
			ModelBounds.Max.Y <= WindowBounds.Min.Y || ModelBounds.Min.Y >= WindowBounds.Max.Y ||
			ModelBounds.Max.Z <= WindowBounds.Min.Z || ModelBounds.Min.Z >= WindowBounds.Max.Z) continue;
		const FVector ModelOrigin = OwnerOrigin + InDefinition.ModelOffsetCm;
		FVector LocalPoint;
		FIntVector Candidate;
		if (!FindFineModelPointInWindow(InDefinition, FBox(WindowBounds.Min - ModelOrigin, WindowBounds.Max - ModelOrigin), LocalPoint) ||
			!VoxelCoord::FromWorld(ModelOrigin + LocalPoint, InBlockSizeCm, Candidate)) continue;

		if (!PresentationCell || Candidate.X < PresentationCell->X ||
			(Candidate.X == PresentationCell->X && (Candidate.Y < PresentationCell->Y ||
			(Candidate.Y == PresentationCell->Y && Candidate.Z < PresentationCell->Z))))
		{
			PresentationCell = Candidate;
		}
	}
	if (!PresentationCell) return false;
	OutModel = {InOwner, PresentationCell.GetValue(), InDefinition.TypeId};
	return true;
}

uint64 FVoxelFineShardSamples::AllocatedBytes() const
{
	uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineShardSamples>() +
		Snapshot.Blocks.GetAllocatedSize() + ExternalModels.GetAllocatedSize();
	for (const TArray<uint32>& Face : Snapshot.Halo)
	{
		Bytes += Face.GetAllocatedSize();
	}
	return Bytes;
}

FVoxelFineShardSampler::FVoxelFineShardSampler(TSharedRef<const FVoxelGenerationPipeline, ESPMode::ThreadSafe> InGenerator,
	TSharedRef<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe> InOverlay,
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer, TSharedPtr<const void, ESPMode::ThreadSafe> InRegistrationLease,
	TSharedPtr<const FVoxelFineOverlayVersionProof, ESPMode::ThreadSafe> InOverlayVersion)
	: Generator(InGenerator), Overlay(InOverlay), Resources(InResources), Consumer(InConsumer),
	RegistrationLease(MoveTemp(InRegistrationLease)), OverlayVersion(MoveTemp(InOverlayVersion))
{
}

bool FVoxelFineNeighborBases::CopyWindow(const FIntVector& InOffset, const FVoxelSectionWindow& InWindow,
	TArrayView<FVoxelBlockState> OutBlocks) const
{
	for (uint8 Face = 0; Face < UE_ARRAY_COUNT(Faces); ++Face)
	{
		if (VoxelCoord::Direction(Face) != InOffset) continue;
		if (NaturalAirFaces & (1 << Face))
		{
			check(InWindow.Num() == OutBlocks.Num());
			for (auto& Block : OutBlocks) Block = FVoxelBlockState{};
			return true;
		}
		const auto Base = Faces[Face].Pin();
		if (!Base) return false;
		check(Base->Num() == VoxelBlock::Volume && InWindow.Num() == OutBlocks.Num());
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineReuseNeighborWindow);
		const FIntVector Size = InWindow.Max - InWindow.Min;
		const FVoxelBlockState* First = Base->GetData() + VoxelCoord::Linear(InWindow.Min);
		if (Size.X == VoxelBlock::Size && Size.Y == VoxelBlock::Size)
		{
			FMemory::Memcpy(OutBlocks.GetData(), First, OutBlocks.Num() * sizeof(FVoxelBlockState));
			return true;
		}
		FVoxelBlockState* Destination = OutBlocks.GetData();
		for (int32 Z = 0; Z < Size.Z; ++Z)
		{
			const FVoxelBlockState* Slice = First + Z * VoxelBlock::FaceArea;
			if (Size.X == VoxelBlock::Size)
			{
				const int32 Count = Size.X * Size.Y;
				FMemory::Memcpy(Destination, Slice, Count * sizeof(FVoxelBlockState));
				Destination += Count;
				continue;
			}
			for (int32 Y = 0; Y < Size.Y; ++Y)
			{
				const FVoxelBlockState* Row = Slice + Y * VoxelBlock::Size;
				if (Size.X == 1) *Destination = *Row;
				else FMemory::Memcpy(Destination, Row, Size.X * sizeof(FVoxelBlockState));
				Destination += Size.X;
			}
		}
		return true;
	}
	return false;
}

void FVoxelFineShardSampler::SetCenterBases(
	TConstArrayView<TSharedPtr<const TArray<FVoxelBlockState>, ESPMode::ThreadSafe>> InBases)
{
	check(!bInitialized);
	CenterBases = InBases;
}

void FVoxelFineShardSampler::SetNeighborBases(const FVoxelFineNeighborBases& InBases, const bool bInRequireExistingBases)
{
	check(!bInitialized);
	NeighborBases = &InBases;
	bRequireExistingBases = bInRequireExistingBases;
}

void FVoxelFineShardSampler::SetExternalModelQuery(const FVoxelRegistrySnapshot& InRegistry, const double InBlockSizeCm,
	const TConstArrayView<FVoxelGenerationBounds> InWindows, const FVoxelGenerationBounds& InOwnerBounds)
{
	check(!bInitialized);
	ExternalRegistry = &InRegistry;
	ExternalBlockSizeCm = InBlockSizeCm;
	ExternalWindows = InWindows;
	ExternalOwners = InOwnerBounds;
}

bool FVoxelFineShardSampler::GatherRequiredSections(const FVoxelFineShardKey& InKey,
	TArray<FIntVector>& OutSections, FString& OutError)
{
	if (!InKey.Validate(OutError) || InKey.Min.GetMin() <= MIN_int32 + 16 ||
		int64(InKey.Min.GetMax()) + InKey.SideCells + 16 >= MAX_int32)
	{
		OutError = TEXT("Fine Shard 无法安全建立一圈 Halo");
		return false;
	}
	const FVoxelGenerationBounds Core = InKey.Bounds();
	TArray<FVoxelGenerationBounds, TInlineAllocator<7>> Pieces;
	Pieces.Add(Core);
	for (int32 Face = 0; Face < 6; ++Face)
	{
		const int32 Axis = Face / 2;
		FVoxelGenerationBounds Halo = Core;
		if (Face & 1)
		{
			Halo.Max[Axis] = Core.Min[Axis];
			Halo.Min[Axis] = Core.Min[Axis] - 1;
		}
		else
		{
			Halo.Min[Axis] = Core.Max[Axis];
			Halo.Max[Axis] = Core.Max[Axis] + 1;
		}
		Pieces.Add(Halo);
	}
	OutSections.Reset();
	const int32 AxisCount = InKey.SideCells / VoxelBlock::Size + 3;
	OutSections.Reserve(AxisCount * AxisCount * AxisCount);
	for (const FVoxelGenerationBounds& Piece : Pieces)
	{
		const FIntVector First(int32(FVoxelFineSpatial::FloorDivide(Piece.Min.X, VoxelBlock::Size)),
			int32(FVoxelFineSpatial::FloorDivide(Piece.Min.Y, VoxelBlock::Size)), int32(FVoxelFineSpatial::FloorDivide(Piece.Min.Z, VoxelBlock::Size)));
		const FIntVector Last(int32(FVoxelFineSpatial::FloorDivide(int64(Piece.Max.X) - 1, VoxelBlock::Size)),
			int32(FVoxelFineSpatial::FloorDivide(int64(Piece.Max.Y) - 1, VoxelBlock::Size)),
			int32(FVoxelFineSpatial::FloorDivide(int64(Piece.Max.Z) - 1, VoxelBlock::Size)));
		for (int32 SectionZ = First.Z; SectionZ <= Last.Z; ++SectionZ)
		{
			for (int32 SectionY = First.Y; SectionY <= Last.Y; ++SectionY)
			{
				for (int32 SectionX = First.X; SectionX <= Last.X; ++SectionX)
				{
					OutSections.AddUnique(FIntVector(SectionX, SectionY, SectionZ));
				}
			}
		}
	}
	OutSections.Sort([](const FIntVector& First, const FIntVector& Second)
	{
		if (First.Z != Second.Z)
		{
			return First.Z < Second.Z;
		}
		if (First.Y != Second.Y)
		{
			return First.Y < Second.Y;
		}
		return First.X < Second.X;
	});
	OutError.Reset();
	return true;
}

void FVoxelFineShardSampler::VisitResourceSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
{
	const auto Visit = [&](const FVoxelTerrainResourceLease* InLease)
	{
		if (InLease && InLease->IsOwnedBy(*Resources))
		{
			FVoxelGenerationRequiredSourceScope::VisitLease(InLease, InVisit);
		}
	};
	Visit(InputLease.Get());
	Visit(SamplingLease.Get());
	Visit(Samples ? Samples->ResourceLease.Get() : nullptr);
	Visit(OverlayVersion ? OverlayVersion->ResourceLease.Get() : nullptr);
	Visit(Overlay->ResourceLease.Get());
	Overlay->Visit([&](const FIntVector&, const FVoxelOverlaySnapshot& InSnapshot)
	{
		Visit(InSnapshot.ResourceLease.Get());
		Visit(InSnapshot.IndexLease.Get());
	});
}

bool FVoxelFineShardSampler::Initialize(const FVoxelFineBuildAttempt& InAttempt, const uint64 InRecipeHash,
	const int32 InWorldMinZ, const int32 InWorldMaxZ, FString& OutError)
{
	if (bInitialized || Samples || InputLease || SamplingLease || InAttempt.Serial == 0 || InAttempt.Input.WorldEpoch == 0 || InAttempt.Input.Incarnation == 0 ||
		InWorldMinZ >= InWorldMaxZ || InWorldMinZ % VoxelBlock::Size != 0 || InWorldMaxZ % VoxelBlock::Size != 0 ||
		!Consumer.IsValid() || Consumer.Kind != EVoxelGenerationConsumerKind::FineShard ||
		Consumer.WorldEpoch != InAttempt.Input.WorldEpoch || Consumer.OwnerIncarnation != InAttempt.Input.Incarnation ||
		Consumer.RequestSerial != InAttempt.Serial || Consumer.Min != InAttempt.Input.Shard.Min ||
		Consumer.Max != InAttempt.Input.Shard.Bounds().Max || !InAttempt.Input.Shard.Validate(OutError))
	{
		if (OutError.IsEmpty())
		{
			OutError = TEXT("Fine 采样状态不能初始化");
		}
		return false;
	}
	FVoxelGenerationRequiredSourceScope SourceScope(&Resources.Get(), this,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			static_cast<const FVoxelFineShardSampler*>(InContext)->VisitResourceSources(InVisit);
		});
	WorldMinZ = InWorldMinZ;
	WorldMaxZ = InWorldMaxZ;
	using namespace VoxelBoundedAllocation;
	const int32 Side = InAttempt.Input.Shard.SideCells;
	const int32 AxisCount = Side / VoxelBlock::Size + 3;
	FIntVector ExternalMin = FIntVector::ZeroValue;
	FIntVector ExternalMax = FIntVector::ZeroValue;
	int32 ExternalSectionCount = 0;
	if (ExternalRegistry)
	{
		ExternalOwners.Min.Z = FMath::Max(ExternalOwners.Min.Z, WorldMinZ);
		ExternalOwners.Max.Z = FMath::Min(ExternalOwners.Max.Z, WorldMaxZ);
		if (ExternalOwners.IsValid())
		{
			const auto First = VoxelCoord::Section(ExternalOwners.Min);
			const auto Last = VoxelCoord::Section(ExternalOwners.Max - FIntVector(1));
			ExternalMin = FIntVector(First.X, First.Y, First.Z);
			ExternalMax = FIntVector(Last.X, Last.Y, Last.Z);
			const int64 CountX = int64(ExternalMax.X) - ExternalMin.X + 1;
			const int64 CountY = int64(ExternalMax.Y) - ExternalMin.Y + 1;
			const int64 CountZ = int64(ExternalMax.Z) - ExternalMin.Z + 1;
			constexpr int32 MaximumExternalSections = 65536;
			if (CountX > MaximumExternalSections || CountY > MaximumExternalSections / CountX ||
				CountZ > MaximumExternalSections / (CountX * CountY))
			{
				OutError = TEXT("CapacityUnachievable: Fine external model sampling sections");
				return false;
			}
			ExternalSectionCount = int32(CountX * CountY * CountZ);
		}
	}
	const int32 RequiredCapacity = AxisCount * AxisCount * AxisCount + ExternalSectionCount;
	const uint64 SampleBytes = WorkerSharedBytes<FVoxelFineShardSamples>() + ArrayBytes<uint32>(Side * Side * Side) +
		6 * ArrayBytes<uint32>(Side * Side);
	// 管线临时使用一个体素区段、一列符号及本任务 XY 范围的自然列缓存。
	// 生成与覆盖工作项各自持有独立的事实预留。
	const uint64 SamplingBytes = ArrayBytes<FIntVector>(RequiredCapacity) +
		InitialGrowBytes<FVoxelBlockState>(VoxelBlock::Volume) + 2 * InitialGrowBytes<uint32>(VoxelBlock::Size) +
		ArrayBytes<FVoxelColumnSample>(Side * Side) + ArrayBytes<uint8>(Side * Side);
	uint64 BeforeAdmission = 0;
	if (VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Input,
		SampleBytes, InputLease, OutError, BeforeAdmission, SamplingBytes, 0, 1) != EVoxelTerrainResourceAdmission::Granted ||
		VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Working,
			SamplingBytes, SamplingLease, OutError, BeforeAdmission) != EVoxelTerrainResourceAdmission::Granted)
	{
		InputLease.Reset();
		SamplingLease.Reset();
		return false;
	}
	RequiredSections.Reserve(RequiredCapacity);
	if (!GatherRequiredSections(InAttempt.Input.Shard, RequiredSections, OutError))
	{
		RequiredSections.Empty();
		InputLease.Reset();
		SamplingLease.Reset();
		return false;
	}
	if (ExternalSectionCount > 0)
	{
		const int32 OrdinarySectionCount = RequiredSections.Num();
		for (int32 Z = ExternalMin.Z; Z <= ExternalMax.Z; ++Z)
		for (int32 Y = ExternalMin.Y; Y <= ExternalMax.Y; ++Y)
		for (int32 X = ExternalMin.X; X <= ExternalMax.X; ++X)
		{
			const FIntVector Section(X, Y, Z);
			const FIntVector SectionMin = Section * VoxelBlock::Size;
			const FVoxelGenerationBounds Candidate{SectionMin.ComponentMax(ExternalOwners.Min),
				(SectionMin + FIntVector(VoxelBlock::Size)).ComponentMin(ExternalOwners.Max)};
			if (MakeArrayView(RequiredSections.GetData(), OrdinarySectionCount).Contains(Section) ||
				ExternalWindows.ContainsByPredicate([&](const FVoxelGenerationBounds& Window)
				{
					return Window.Contains(Candidate.Min) && Window.Contains(Candidate.Max - FIntVector(1));
				})) continue;
			RequiredSections.Add(Section);
		}
	}
	ColumnScratch.Owner = &Generator.Get();
	ColumnScratch.Consumer = Consumer;
	ColumnScratch.Min = FIntPoint(InAttempt.Input.Shard.Min.X, InAttempt.Input.Shard.Min.Y);
	ColumnScratch.Side = Side;
	ColumnScratch.Columns.Reserve(Side * Side);
	ColumnScratch.Columns.SetNumUninitialized(Side * Side);
	ColumnScratch.Valid.Reserve(Side * Side);
	ColumnScratch.Valid.Init(0, Side * Side);
	Samples = MakeWorkerShared<FVoxelFineShardSamples>(InputLease);
	Samples->RegistrationLease = RegistrationLease;
	Samples->OverlayVersion = OverlayVersion;
	Samples->Attempt = InAttempt;
	Samples->ResourceLease = InputLease;
	auto& Snapshot = Samples->Snapshot;
	Snapshot.GridSide = Side;
	Snapshot.Section = FIntVector(int32(FVoxelFineSpatial::FloorDivide(InAttempt.Input.Shard.Min.X, VoxelBlock::Size)),
		int32(FVoxelFineSpatial::FloorDivide(InAttempt.Input.Shard.Min.Y, VoxelBlock::Size)),
		int32(FVoxelFineSpatial::FloorDivide(InAttempt.Input.Shard.Min.Z, VoxelBlock::Size)));
	Snapshot.Stamp.Epoch = InAttempt.Input.WorldEpoch;
	Snapshot.Stamp.Token = InAttempt.Input.Incarnation;
	Snapshot.Stamp.RecipeHash = InRecipeHash;
	Snapshot.Revision = InAttempt.Input.MeshRevision;
	Snapshot.Blocks.Reserve(Side * Side * Side);
	Snapshot.Blocks.Init(0, Side * Side * Side);
	for (int32 Face = 0; Face < 6; ++Face)
	{
		Snapshot.Halo[Face].Reserve(Side * Side);
		Snapshot.Halo[Face].Init(0, Side * Side);
		Snapshot.Known[Face] = false;
	}
	NextSection = 0;
	bComplete = false;
	if (Samples->AllocatedBytes() > SampleBytes || RequiredSections.GetAllocatedSize() > ArrayBytes<FIntVector>(RequiredCapacity) ||
		ColumnScratch.Columns.GetAllocatedSize() > ArrayBytes<FVoxelColumnSample>(Side * Side) ||
		ColumnScratch.Valid.GetAllocatedSize() > ArrayBytes<uint8>(Side * Side))
	{
		OutError = TEXT("EstimateMismatch: Fine sampling allocator capacity");
		Samples.Reset();
		RequiredSections.Empty();
		ColumnScratch.Columns.Empty();
		ColumnScratch.Valid.Empty();
		InputLease.Reset();
		SamplingLease.Reset();
		return false;
	}
	bInitialized = true;
	OutError.Reset();
	return true;
}

FVoxelSectionWindow FVoxelFineShardSampler::RequiredWindow(const FIntVector& InSection) const
{
	check(Samples);
	const FIntVector SectionMin = InSection * VoxelBlock::Size;
	const FIntVector ShardMin = Samples->Attempt.Input.Shard.Min;
	const int32 Side = Samples->Snapshot.GridSide;
	FVoxelSectionWindow Window;
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		Window.Min[Axis] = FMath::Clamp(ShardMin[Axis] - 1 - SectionMin[Axis], 0, VoxelBlock::Size);
		Window.Max[Axis] = FMath::Clamp(ShardMin[Axis] + Side + 1 - SectionMin[Axis], 0, VoxelBlock::Size);
	}
	if (ExternalRegistry && ExternalOwners.IsValid())
	{
		const FVoxelGenerationBounds Section{SectionMin, SectionMin + FIntVector(VoxelBlock::Size)};
		if (Section.Intersects(ExternalOwners))
		{
			const FIntVector Min = Section.Min.ComponentMax(ExternalOwners.Min) - SectionMin;
			const FIntVector Max = Section.Max.ComponentMin(ExternalOwners.Max) - SectionMin;
			if (Window.IsValid())
			{
				Window.Min = Window.Min.ComponentMin(Min);
				Window.Max = Window.Max.ComponentMax(Max);
			}
			else
			{
				Window.Min = Min;
				Window.Max = Max;
			}
		}
	}
	return Window;
}

EVoxelFineBuildProgress FVoxelFineShardSampler::CollectExternalModels(const FIntVector& InSection,
	const FVoxelSectionWindow& InWindow, const TConstArrayView<FVoxelBlockState> InBlocks,
	const TAtomic<bool>& InCancel, FString& OutError)
{
	if (!ExternalRegistry || !ExternalOwners.IsValid()) return EVoxelFineBuildProgress::Working;
	const FIntVector SectionMin = InSection * VoxelBlock::Size;
	const FVoxelGenerationBounds Section{SectionMin, SectionMin + FIntVector(VoxelBlock::Size)};
	if (!Section.Intersects(ExternalOwners)) return EVoxelFineBuildProgress::Working;
	const FIntVector Min = InWindow.Min.ComponentMax(Section.Min.ComponentMax(ExternalOwners.Min) - SectionMin);
	const FIntVector Max = InWindow.Max.ComponentMin(Section.Max.ComponentMin(ExternalOwners.Max) - SectionMin);
	const FVoxelGenerationBounds Shard = Samples->Attempt.Input.Shard.Bounds();
	const auto* Edits = Overlay->Find(InSection);
	TArray<FVoxelFineExternalModel, TFixedAllocator<4096>> Found;
	for (int32 Z = Min.Z; Z < Max.Z; ++Z)
	{
		if (InCancel.Load()) return EVoxelFineBuildProgress::Canceled;
		for (int32 Y = Min.Y; Y < Max.Y; ++Y)
		for (int32 X = Min.X; X < Max.X; ++X)
		{
			const FIntVector Local(X, Y, Z);
			const FIntVector Owner = SectionMin + Local;
			if (Shard.Contains(Owner)) continue;
			const auto* Edit = Edits ? Edits->Blocks.Find(VoxelCoord::Linear(Local)) : nullptr;
			const FVoxelBlockState Block = Edit ? *Edit : InBlocks[InWindow.Index(Local)];
			const auto* Definition = Block.IsAir() ? nullptr : ExternalRegistry->Find(Block.TypeId);
			FVoxelFineExternalModel Model;
			if (Definition && FVoxelFineExternalModel::Select(Owner, *Definition, ExternalBlockSizeCm, ExternalWindows, Model) &&
				Shard.Contains(Model.PresentationCell)) Found.Add(Model);
		}
	}
	if (Found.IsEmpty()) return EVoxelFineBuildProgress::Working;
	auto& Models = Samples->ExternalModels;
	const int32 Required = Models.Num() + Found.Num();
	if (Required > Models.Max())
	{
		using namespace VoxelBoundedAllocation;
		const int32 Capacity = FMath::Max(Required, Models.Max() * 2);
		const auto Admission = InputLease->TryResize(Samples->AllocatedBytes() + ArrayBytes<FVoxelFineExternalModel>(Capacity));
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ?
				TEXT("CapacityBlocked: Fine external model samples") : TEXT("CapacityUnachievable: Fine external model samples");
			return Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ?
				EVoxelFineBuildProgress::CapacityBlocked : EVoxelFineBuildProgress::Failed;
		}
		Models.Reserve(Capacity);
		verify(InputLease->TryResize(Samples->AllocatedBytes()) == EVoxelTerrainResourceAdmission::Granted);
	}
	Models.Append(Found);
	return EVoxelFineBuildProgress::Working;
}

void FVoxelFineShardSampler::CopySection(const FIntVector& InSection, const FVoxelSectionWindow& InWindow, TConstArrayView<FVoxelBlockState> InBlocks)
{
	check(InWindow.IsValid() && InBlocks.Num() == InWindow.Num() && Samples);
	auto& Snapshot = Samples->Snapshot;
	const int32 Side = Snapshot.GridSide;
	const FIntVector SectionMin = InSection * VoxelBlock::Size;
	const FIntVector LocalOrigin = SectionMin - Samples->Attempt.Input.Shard.Min;
	const FVoxelOverlaySnapshot* SectionOverlay = Overlay->Find(InSection);
	const auto CopyRange = [&](const FIntVector& InLocalMin, const FIntVector& InLocalMax,
		TArray<uint32>& Destination, const FIntVector& Stride)
	{
		FVoxelSectionWindow Range;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			Range.Min[Axis] = FMath::Max(InWindow.Min[Axis], InLocalMin[Axis] - LocalOrigin[Axis]);
			Range.Max[Axis] = FMath::Min(InWindow.Max[Axis], InLocalMax[Axis] - LocalOrigin[Axis]);
		}
		if (!Range.IsValid()) return;
		const auto DestinationIndex = [&LocalOrigin, &Stride](const FIntVector& InCell)
		{
			const FIntVector Local = LocalOrigin + InCell;
			return Local.X * Stride.X + Local.Y * Stride.Y + Local.Z * Stride.Z;
		};
		for (int32 CellZ = Range.Min.Z; CellZ < Range.Max.Z; ++CellZ)
		{
			for (int32 CellY = Range.Min.Y; CellY < Range.Max.Y; ++CellY)
			{
				const FIntVector Row(Range.Min.X, CellY, CellZ);
				int32 SourceIndex = InWindow.Index(Row);
				int32 OutputIndex = DestinationIndex(Row);
				for (int32 CellX = Range.Min.X; CellX < Range.Max.X; ++CellX)
				{
					Destination[OutputIndex] = InBlocks[SourceIndex++].Pack();
					OutputIndex += Stride.X;
				}
			}
		}
		if (SectionOverlay)
		{
			for (const auto& Edit : SectionOverlay->Blocks)
			{
				if (Edit.Key < 0 || Edit.Key >= VoxelBlock::Volume) continue;
				const FIntVector Cell = VoxelCoord::Unlinear(uint16(Edit.Key));
				const int32 WorldZ = SectionMin.Z + Cell.Z;
				if (WorldZ < WorldMinZ || WorldZ >= WorldMaxZ || !Range.Contains(Cell)) continue;
				Destination[DestinationIndex(Cell)] = Edit.Value.Pack();
			}
		}
	};
	CopyRange(FIntVector::ZeroValue, FIntVector(Side), Snapshot.Blocks, FIntVector(1, Side, Side * Side));
	for (uint8 Face = 0; Face < 6; ++Face)
	{
		const int32 Axis = Face / 2;
		FIntVector Min = FIntVector::ZeroValue;
		FIntVector Max(Side);
		Min[Axis] = (Face & 1) ? -1 : Side;
		Max[Axis] = Min[Axis] + 1;
		FIntVector Stride = FIntVector::ZeroValue;
		Stride[(Axis + 1) % 3] = 1;
		Stride[(Axis + 2) % 3] = Side;
		CopyRange(Min, Max, Snapshot.Halo[Face], Stride);
	}
}

EVoxelFineBuildProgress FVoxelFineShardSampler::Advance(const int32 InMaximumSections,
	const TAtomic<bool>& InCancel, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineVoxelSample);
	FVoxelGenerationConsumerScope ConsumerScope(Consumer);
	if (!Samples || InMaximumSections <= 0)
	{
		OutError = TEXT("Fine 采样任务没有有效执行窗口");
		return EVoxelFineBuildProgress::Failed;
	}
	if (InCancel.Load())
	{
		OutError = TEXT("Canceled");
		return EVoxelFineBuildProgress::Canceled;
	}
	if (bComplete)
	{
		return EVoxelFineBuildProgress::Complete;
	}
	for (int32 Work = 0; Work < InMaximumSections && RequiredSections.IsValidIndex(NextSection); ++Work)
	{
		const FIntVector Key = RequiredSections[NextSection];
		const FVoxelSectionWindow Window = RequiredWindow(Key);
		if (!Window.IsValid())
		{
			OutError = TEXT("Fine 采样 Section 没有实际消费窗口");
			return EVoxelFineBuildProgress::Failed;
		}
		const auto& Shard = Samples->Attempt.Input.Shard;
		const int32 Span = Shard.SideCells / VoxelBlock::Size;
		const FIntVector Offset = Key - Shard.Min / VoxelBlock::Size;
		const int64 SectionMinZ = int64(Key.Z) * VoxelBlock::Size;
		const bool bWithinWorld = SectionMinZ >= WorldMinZ && SectionMinZ + VoxelBlock::Size <= WorldMaxZ;
		TConstArrayView<FVoxelBlockState> FrozenBase;
		if (bWithinWorld && Window.Num() == VoxelBlock::Volume && Offset.GetMin() >= 0 && Offset.GetMax() < Span &&
			CenterBases.Num() == Span * Span * Span)
		{
			const auto& Base = CenterBases[Offset.X + Span * (Offset.Y + Span * Offset.Z)];
			if (Base) FrozenBase = MakeArrayView(*Base);
		}
		TArray<FVoxelBlockState, TFixedAllocator<VoxelBlock::Volume>> Blocks;
		bool bReusedNeighbor = false;
		if (FrozenBase.IsEmpty() && bWithinWorld)
		{
			// 本地栈候选仅成功后复制进快照，失败时允许直接丢弃。
			Blocks.SetNumUninitialized(Window.Num());
			bReusedNeighbor = NeighborBases && Span == 1 && NeighborBases->CopyWindow(Offset, Window, MakeArrayView(Blocks));
			if (!bReusedNeighbor && bRequireExistingBases)
			{
				TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineFrozenInputExpired);
				OutError = TEXT("Fine natural input expired before sampling");
				return EVoxelFineBuildProgress::Canceled;
			}
			if (!bReusedNeighbor && !Generator->GenerateSectionWindow(Key, Window, MakeArrayView(Blocks), OutError, &InCancel, nullptr, true, &ColumnScratch))
			{
				if (InCancel.Load())
				{
					return EVoxelFineBuildProgress::Canceled;
				}
				if (OutError.StartsWith(TEXT("CapacityBlocked"))) return EVoxelFineBuildProgress::CapacityBlocked;
				return OutError.StartsWith(TEXT("DependencyNotReady")) ?
					EVoxelFineBuildProgress::DependencyNotReady : EVoxelFineBuildProgress::Failed;
			}
		}
		else if (FrozenBase.IsEmpty())
		{
			Blocks.Init(FVoxelBlockState(), Window.Num());
		}
		const auto Natural = FrozenBase.IsEmpty() ? TConstArrayView<FVoxelBlockState>(Blocks.GetData(), Blocks.Num()) : FrozenBase;
		if (Natural.Num() != Window.Num())
		{
			OutError = TEXT("精确生成器返回的 Section 大小错误");
			return EVoxelFineBuildProgress::Failed;
		}
		const auto ExternalStatus = CollectExternalModels(Key, Window, Natural, InCancel, OutError);
		if (ExternalStatus != EVoxelFineBuildProgress::Working) return ExternalStatus;
		CopySection(Key, Window, Natural);
#if !UE_BUILD_SHIPPING
		const int32 ReusedFaceCells = bReusedNeighbor ? Window.Num() : 0;
		ReusedHaloCells += ReusedFaceCells;
		ReusedNaturalCells += FrozenBase.Num() + ReusedFaceCells;
#endif
		++NextSection;
		if (InCancel.Load())
		{
			OutError = TEXT("Canceled");
			return EVoxelFineBuildProgress::Canceled;
		}
	}
	if (NextSection == RequiredSections.Num())
	{
		for (bool& bKnown : Samples->Snapshot.Known)
		{
			bKnown = true;
		}
		bComplete = true;
#if !UE_BUILD_SHIPPING
		uint64 OutputCells = 0;
		uint64 NaturalCells = 0;
		for (const FIntVector& Section : RequiredSections)
		{
			const uint64 Cells = uint64(RequiredWindow(Section).Num());
			OutputCells += Cells;
			if (int64(Section.Z) * VoxelBlock::Size >= WorldMinZ && int64(Section.Z) * VoxelBlock::Size + VoxelBlock::Size <= WorldMaxZ) NaturalCells += Cells;
		}
		const FIntVector Min = Samples->Attempt.Input.Shard.Min;
		const uint64 ReferenceChecks = FParse::Param(FCommandLine::Get(), TEXT("ValidateVoxelColumnScratch")) && ColumnScratch.Hits > 0
			? (ColumnScratch.Hits - 1) / 1024 + 1 : 0;
		UE_LOG(LogTemp, Display, TEXT("Fine section window sample: min=(%d,%d,%d) side=%d sections=%d outputCells=%llu naturalCells=%llu reusedNaturalCells=%llu fullSectionCells=%llu directSpanBytes=%llu coreColumnsComputed=%llu coreColumnsReused=%llu columnReferenceChecks=%llu reusedHaloCells=%llu existingInputsOnly=%d"),
			Min.X, Min.Y, Min.Z, Samples->Snapshot.GridSide, RequiredSections.Num(), OutputCells, NaturalCells, ReusedNaturalCells, uint64(RequiredSections.Num()) * VoxelBlock::Volume,
			(NaturalCells - ReusedNaturalCells) * sizeof(FVoxelBlockState), ColumnScratch.Misses, ColumnScratch.Hits, ReferenceChecks,
			ReusedHaloCells, bRequireExistingBases ? 1 : 0);
#endif
	}
	OutError.Reset();
	return bComplete ? EVoxelFineBuildProgress::Complete : EVoxelFineBuildProgress::Working;
}

TSharedPtr<const FVoxelFineShardSamples, ESPMode::ThreadSafe> FVoxelFineShardSampler::TakeResult()
{
	if (!bComplete || !Samples)
	{
		return nullptr;
	}
	TSharedPtr<const FVoxelFineShardSamples, ESPMode::ThreadSafe> Result = Samples;
	bComplete = false;
	Samples.Reset();
	RequiredSections.Empty();
	ColumnScratch.Columns.Empty();
	ColumnScratch.Valid.Empty();
	verify(InputLease->TryResize(Result->AllocatedBytes()) == EVoxelTerrainResourceAdmission::Granted);
	InputLease.Reset();
	SamplingLease.Reset();
	return Result;
}

uint64 FVoxelFineShardSampler::AllocatedBytes() const
{
	return sizeof(*this) + RequiredSections.GetAllocatedSize() + ColumnScratch.Columns.GetAllocatedSize() +
		ColumnScratch.Valid.GetAllocatedSize() + Overlay->GetAllocatedBytes() +
		(Samples ? Samples->AllocatedBytes() : 0) + 4096ull * sizeof(FVoxelBlockState);
}

const TArray<FIntVector>& FVoxelFineShardSampler::GetRequiredSections() const
{
	return RequiredSections;
}

uint64 FVoxelFineShardGeometry::GetAllocatedBytes() const
{
	uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineShardGeometry>() + Pieces.GetAllocatedSize();
	if (FluidMask)
	{
		Bytes += VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineFluidMask>() + FluidMask->Words.GetAllocatedSize();
	}
	for (const auto& Blocking : BlockingGeometry)
	{
		if (Blocking) Bytes += Blocking->Bytes();
	}
	for (const FVoxelFineMeshPiece& Piece : Pieces)
	{
		if (!Piece.Mesh)
		{
			continue;
		}
		Bytes += VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionMeshResult>() + Piece.Mesh->Batches.GetAllocatedSize();
		for (const FVoxelRenderBatch& Batch : Piece.Mesh->Batches)
		{
			Bytes += Batch.Mesh.Vertices.GetAllocatedSize() + Batch.Mesh.Normals.GetAllocatedSize() +
				Batch.Mesh.Triangles.GetAllocatedSize() + Batch.Mesh.UV0.GetAllocatedSize() +
				Batch.Mesh.UV1.GetAllocatedSize() + Batch.Mesh.UV2.GetAllocatedSize() +
				Batch.Mesh.Colors.GetAllocatedSize() + Batch.Mesh.Tangents.GetAllocatedSize();
		}
	}
	return Bytes;
}

bool FVoxelFineShardMeshing::Slice(const FVoxelFineShardSamples& InSource, const FVoxelFineShardKey& InWindow,
	FVoxelSectionSnapshot& OutSnapshot, FString& OutError)
{
	if (!InWindow.Validate(OutError) || !FVoxelFineSpatial::ContainsBounds(InSource.Attempt.Input.Shard.Bounds(), InWindow.Bounds()))
	{
		OutError = TEXT("Fine 子分片不在原始精确快照内");
		return false;
	}
	FVoxelSectionSnapshot Candidate;
	Candidate.Stamp = InSource.Snapshot.Stamp;
	Candidate.Revision = InSource.Snapshot.Revision;
	Candidate.Section = InSource.Snapshot.Section;
	Candidate.GridSide = InWindow.SideCells;
	const int32 Side = Candidate.GridSide;
	const FIntVector Offset = InWindow.Min - InSource.Attempt.Input.Shard.Min;
	Candidate.Blocks.Reserve(Side * Side * Side);
	Candidate.Blocks.SetNumUninitialized(Side * Side * Side);
	for (int32 CellZ = 0; CellZ < Side; ++CellZ)
	{
		for (int32 CellY = 0; CellY < Side; ++CellY)
		{
			for (int32 CellX = 0; CellX < Side; ++CellX)
			{
				FVoxelBlockState State;
				if (!InSource.Snapshot.TrySample(Offset + FIntVector(CellX, CellY, CellZ), State))
				{
					OutError = TEXT("Fine 子分片中心数据不完整");
					return false;
				}
				Candidate.Blocks[CellX + Side * (CellY + Side * CellZ)] = State.Pack();
			}
		}
	}
	for (int32 Face = 0; Face < 6; ++Face)
	{
		const int32 Axis = Face / 2;
		const int32 HorizontalAxis = (Axis + 1) % 3;
		const int32 VerticalAxis = (Axis + 2) % 3;
		Candidate.Halo[Face].Reserve(Side * Side);
		Candidate.Halo[Face].SetNumUninitialized(Side * Side);
		for (int32 Vertical = 0; Vertical < Side; ++Vertical)
		{
			for (int32 Horizontal = 0; Horizontal < Side; ++Horizontal)
			{
				FIntVector Local = Offset;
				Local[Axis] += (Face & 1) ? -1 : Side;
				Local[HorizontalAxis] += Horizontal;
				Local[VerticalAxis] += Vertical;
				FVoxelBlockState State;
				if (!InSource.Snapshot.TrySample(Local, State))
				{
					OutError = TEXT("Fine 子分片 Halo 不完整");
					return false;
				}
				Candidate.Halo[Face][Horizontal + Side * Vertical] = State.Pack();
			}
		}
		Candidate.Known[Face] = true;
	}
	OutSnapshot = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}
