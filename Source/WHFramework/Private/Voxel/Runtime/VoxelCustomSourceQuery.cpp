#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"

EVoxelCustomSourceQuery FVoxelWorldRuntime::GatherCustomSources(const FBox& InBounds, const double InBlockSize,
	const TConstArrayView<FVoxelCellEdit> InPlannedEdits, const FVoxelPreparedInventoryCommit* InPrepared,
	FVoxelCustomSourceResults& OutResults, FString& OutError) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_RuntimeGatherCustomSources);
	check(IsInGameThread());
	OutResults.Reset();
	TArray<FIntVector>& OutSources = OutResults.Sources;
	OutError.Reset();
	FIntVector QueryMin;
	FIntVector QueryMax;
	if (!InBounds.IsValid || !FMath::IsFinite(InBlockSize) || InBlockSize <= 0 ||
		!VoxelCoord::FromWorld(InBounds.Min, InBlockSize, QueryMin) ||
		!VoxelCoord::FromWorld(InBounds.Max, InBlockSize, QueryMax) ||
		(InPrepared && (!InPrepared->bPrepared || InPrepared->WorldEpoch != WorldEpoch || !InPlannedEdits.IsEmpty())))
	{
		OutError = TEXT("Invalid Custom source query");
		return EVoxelCustomSourceQuery::Invalid;
	}
	FIntVector OwnerMin;
	FIntVector OwnerMax;
	if (!Registry->GetCustomModelOwnerRange(InBounds, InBlockSize, OwnerMin, OwnerMax))
	{
		return EVoxelCustomSourceQuery::Ready;
	}
	const FVoxelSectionKey Min = VoxelCoord::Section(OwnerMin);
	const FVoxelSectionKey Max = VoxelCoord::Section(OwnerMax);
	constexpr int64 MaximumSections = 65536;
	constexpr int64 MaximumPlanVisits = 8 * 1024 * 1024;
	constexpr int64 MaximumIndexedCells = 8 * 1024 * 1024;
	constexpr int32 MaximumSources = 65536;
	const int64 CountX = int64(Max.X) - Min.X + 1;
	const int64 CountY = int64(Max.Y) - Min.Y + 1;
	const int64 CountZ = int64(Max.Z) - Min.Z + 1;
	if (CountX > MaximumSections || CountY > MaximumSections / CountX ||
		CountZ > MaximumSections / (CountX * CountY) ||
		(!InPlannedEdits.IsEmpty() && CountX * CountY * CountZ > MaximumPlanVisits / InPlannedEdits.Num()) ||
		(InPrepared && !InPrepared->Sections.IsEmpty() &&
			CountX * CountY * CountZ > MaximumPlanVisits / InPrepared->Sections.Num()))
	{
		OutError = TEXT("CapacityUnachievable: Custom source query exceeds traversal budget");
		return EVoxelCustomSourceQuery::Invalid;
	}
	int64 IndexedCells = 0;
	for (int32 Z = Min.Z; Z <= Max.Z; ++Z)
	for (int32 Y = Min.Y; Y <= Max.Y; ++Y)
	for (int32 X = Min.X; X <= Max.X; ++X)
	{
		const FVoxelSectionKey Key{X, Y, Z};
		const FIntVector SectionPosition(X, Y, Z);
		const FVoxelSection* Section = FindSection(SectionPosition);
		if (!Section || Section->Status != EVoxelSectionStatus::DataReady ||
			(!bAuthority && (!RemoteSectionValidator || !RemoteSectionValidator(SectionPosition, Section->CommittedRevision))))
		{
			OutResults.Reset();
			OutError = TEXT("Custom source section is not ready");
			return EVoxelCustomSourceQuery::NeedsData;
		}
		const FVoxelPreparedInventorySection* Prepared = nullptr;
		if (InPrepared)
		{
			for (const FVoxelPreparedInventorySection& Candidate : InPrepared->Sections)
				if (Candidate.Section == SectionPosition) { Prepared = &Candidate; break; }
			if (Prepared && (!Prepared->bLoaded || Prepared->Data.Blocks.Num() != VoxelBlock::Volume))
			{
				OutResults.Reset();
				OutError = TEXT("Prepared Custom source section is not ready");
				return EVoxelCustomSourceQuery::NeedsData;
			}
		}
		uint64 Regions = Section->CustomRegionMask;
		if (Prepared)
			for (const FVoxelSectionCellEdit& Edit : Prepared->Data.Patch.Edits)
			{
				const FIntVector P = VoxelCoord::Unlinear(uint16(Edit.CellIndex));
				Regions |= VoxelCustomRegions::Bit(P);
			}
		int32 PlanIndices[VoxelBlock::Volume];
		if (!InPlannedEdits.IsEmpty())
		{
			FMemory::Memset(PlanIndices, 0xff, sizeof(PlanIndices));
			for (int32 Index = 0; Index < InPlannedEdits.Num(); ++Index)
			{
				const FVoxelCellEdit& Edit = InPlannedEdits[Index];
				if (VoxelCoord::Section(Edit.Position) != Key) continue;
				const FIntVector P = VoxelCoord::Local(Edit.Position);
				PlanIndices[VoxelCoord::Linear(P)] = Index;
				Regions |= VoxelCustomRegions::Bit(P);
			}
		}
		const bool bNeedsNaturalBlocks = !Prepared && !Section->HasMaterializedBase();
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> NaturalLease;
		TArray<FVoxelBlockState> NaturalBlocks;
		const FIntVector SectionOrigin = VoxelCoord::Origin(Key);
		const FIntVector LocalMin = OwnerMin - SectionOrigin;
		const FIntVector LocalMax = OwnerMax - SectionOrigin + FIntVector(1);
		const auto RegionWindow = [&](const int32 Region)
		{
			const FIntVector Base = VoxelCustomRegions::Origin(Region);
			return FVoxelSectionWindow{Base.ComponentMax(LocalMin),
				(Base + FIntVector(VoxelCustomRegions::Side)).ComponentMin(LocalMax)};
		};
		// 生成器仍应用完整的自然地形及项目覆盖，只让确实可能持有越界模型的格进入临时窗口。
		FVoxelSectionWindow NaturalWindow{FIntVector(VoxelBlock::Size), FIntVector::ZeroValue};
		if (bNeedsNaturalBlocks)
		{
			for (int32 Region = 0; Region < VoxelCustomRegions::Count; ++Region)
			{
				if (!(Regions & (uint64(1) << Region))) continue;
				const FVoxelSectionWindow Window = RegionWindow(Region);
				if (!Window.IsValid()) continue;
				NaturalWindow.Min = NaturalWindow.Min.ComponentMin(Window.Min);
				NaturalWindow.Max = NaturalWindow.Max.ComponentMax(Window.Max);
			}
		}
		const auto ReadWindow = [&]()
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_RuntimeCustomSourceWindow);
			const int32 Num = NaturalWindow.Num();
			check(Num > 0);
			const auto Consumer = FVoxelGenerationConsumerKey::Section(WorldEpoch, RuntimeOwnerId,
				Section->Stamp.Token, SectionPosition, ++NextAllocationSerial);
			if (!TerrainResources->Acquire(Consumer, EVoxelTerrainResourcePool::Working,
				VoxelBoundedAllocation::ArrayBytes<FVoxelBlockState>(Num), NaturalLease))
			{
				OutError = TEXT("CapacityBlocked: Custom source natural window");
				return false;
			}
			NaturalBlocks.SetNumUninitialized(Num);
			return GenerateNaturalWindow(*Section, SectionPosition, NaturalWindow,
				MakeArrayView(NaturalBlocks), NaturalLease.Get(), OutError);
		};
		for (int32 Region = 0; Region < VoxelCustomRegions::Count; ++Region)
		{
			if (!(Regions & (uint64(1) << Region))) continue;
			const FVoxelSectionWindow Window = RegionWindow(Region);
			if (!Window.IsValid()) continue;
			const FIntVector& First = Window.Min;
			const FIntVector Last = Window.Max - FIntVector(1);
			const FIntVector Count = Last - First + FIntVector(1);
			IndexedCells += Count.X * Count.Y * Count.Z;
			if (IndexedCells > MaximumIndexedCells)
			{
				OutResults.Reset();
				OutError = TEXT("CapacityUnachievable: Custom source cell traversal exceeds budget");
				return EVoxelCustomSourceQuery::Invalid;
			}
			for (int32 DZ = First.Z; DZ <= Last.Z; ++DZ)
			for (int32 DY = First.Y; DY <= Last.Y; ++DY)
			for (int32 DX = First.X; DX <= Last.X; ++DX)
			{
				const FIntVector Local(DX, DY, DZ);
				const FIntVector Cell = SectionOrigin + Local;
				const int32 Index = VoxelCoord::Linear(Local);
				FVoxelBlockState State;
				if (!InPlannedEdits.IsEmpty() && PlanIndices[Index] != INDEX_NONE) State = InPlannedEdits[PlanIndices[Index]].Value;
				else if (Prepared) State = Prepared->Data.Blocks[Index];
				else if (!bNeedsNaturalBlocks) State = Section->GetMaterializedBlock(Index);
				else if (const FVoxelBlockState* Override = Section->Overlay.Find(Index)) State = *Override;
				else
				{
					if (NaturalBlocks.IsEmpty() && !ReadWindow())
					{
						OutResults.Reset();
						return EVoxelCustomSourceQuery::NeedsData;
					}
					State = NaturalBlocks[NaturalWindow.Index(Local)];
				}
				const FVoxelRuntimeDefinition* Definition = Registry->Find(State.TypeId);
				if (!Definition || Definition->Shape != EVoxelShapeKind::Custom) continue;
				const FVector WorldOrigin = FVector(Cell) * InBlockSize + FVector(InBlockSize * 0.5, InBlockSize * 0.5, 0.0);
				if (Definition->ModelBoundsCm.IsValid && !FBox(WorldOrigin + Definition->ModelBoundsCm.Min,
					WorldOrigin + Definition->ModelBoundsCm.Max).Intersect(InBounds)) continue;
				if (OutSources.Num() >= MaximumSources)
				{
					OutResults.Reset();
					OutError = TEXT("CapacityUnachievable: Custom source result exceeds budget");
					return EVoxelCustomSourceQuery::Invalid;
				}
				if (OutSources.Num() == OutSources.Max())
				{
					const int32 Capacity = FMath::Min(MaximumSources, FMath::Max(32, OutSources.Num() * 2));
					const uint64 Bytes = VoxelBoundedAllocation::ArrayBytes<FIntVector>(Capacity);
					const uint64 ReplacementBytes = Bytes + VoxelBoundedAllocation::ArrayBytes<FIntVector>(OutSources.Max());
					if ((!OutResults.Lease && (NextAllocationSerial == MAX_uint64 ||
						!TerrainResources->Acquire(FVoxelGenerationConsumerKey::Section(WorldEpoch, RuntimeOwnerId, 1,
							{}, ++NextAllocationSerial), EVoxelTerrainResourcePool::Working, Bytes, OutResults.Lease))) ||
						(OutSources.Max() > 0 && !OutResults.Lease->Resize(ReplacementBytes)))
					{
						OutResults.Reset();
						OutError = TEXT("CapacityBlocked: Custom source result allocation");
						return EVoxelCustomSourceQuery::Invalid;
					}
					OutSources.Reserve(Capacity);
					OutResults.Lease->Resize(Bytes);
				}
				OutSources.Add(Cell);
			}
		}
	}
	return EVoxelCustomSourceQuery::Ready;
}
