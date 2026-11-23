#include "Voxel/Runtime/VoxelWorldRuntime.h"

#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"

EVoxelCustomSourceQuery FVoxelWorldRuntime::GatherCustomSources(const FBox& InBounds, const double InBlockSize,
	const TConstArrayView<FVoxelCellEdit> InPlannedEdits, const FVoxelPreparedInventoryCommit* InPrepared,
	FVoxelCustomSourceResults& OutResults, FString& OutError) const
{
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
	if (!Registry->CustomModelBoundsCm.IsValid) return EVoxelCustomSourceQuery::Ready;
	const FVector Origin(0.5, 0.5, 0.0);
	const FBox Relative(Origin + Registry->CustomModelBoundsCm.Min / InBlockSize,
		Origin + Registry->CustomModelBoundsCm.Max / InBlockSize);
	FIntVector OwnerMin;
	FIntVector OwnerMax;
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		OwnerMin[Axis] = FMath::CeilToInt(FMath::Clamp(InBounds.Min[Axis] / InBlockSize - Relative.Max[Axis] - 1.e-9,
			double(-VoxelBlock::MaxAbsCoordinate), double(VoxelBlock::MaxAbsCoordinate - 1)));
		OwnerMax[Axis] = FMath::FloorToInt(FMath::Clamp(InBounds.Max[Axis] / InBlockSize - Relative.Min[Axis] + 1.e-9,
			double(-VoxelBlock::MaxAbsCoordinate), double(VoxelBlock::MaxAbsCoordinate - 1)));
		if (OwnerMin[Axis] > OwnerMax[Axis]) return EVoxelCustomSourceQuery::Ready;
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
		FVoxelBlockState Probe;
		if (!Section || Section->Status != EVoxelSectionStatus::DataReady || Section->Blocks.Num() != 4096 ||
			!TryGetBlock(VoxelCoord::Origin(Key), Probe))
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
			if (Prepared && (!Prepared->bLoaded || Prepared->Data.Blocks.Num() != 4096))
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
				Regions |= uint64(1) << ((P.X >> 2) | ((P.Y >> 2) << 2) | ((P.Z >> 2) << 4));
			}
		int32 PlanIndices[4096];
		if (!InPlannedEdits.IsEmpty())
		{
			FMemory::Memset(PlanIndices, 0xff, sizeof(PlanIndices));
			for (int32 Index = 0; Index < InPlannedEdits.Num(); ++Index)
			{
				const FVoxelCellEdit& Edit = InPlannedEdits[Index];
				if (VoxelCoord::Section(Edit.Position) != Key) continue;
				const FIntVector P = VoxelCoord::Local(Edit.Position);
				PlanIndices[VoxelCoord::Linear(P)] = Index;
				Regions |= uint64(1) << ((P.X >> 2) | ((P.Y >> 2) << 2) | ((P.Z >> 2) << 4));
			}
		}
		for (int32 Region = 0; Region < 64; ++Region)
		{
			if (!(Regions & (uint64(1) << Region))) continue;
			IndexedCells += 64;
			if (IndexedCells > MaximumIndexedCells)
			{
				OutResults.Reset();
				OutError = TEXT("CapacityUnachievable: Custom source cell traversal exceeds budget");
				return EVoxelCustomSourceQuery::Invalid;
			}
			const FIntVector Base((Region & 3) * 4, ((Region >> 2) & 3) * 4, (Region >> 4) * 4);
			for (int32 DZ = 0; DZ < 4; ++DZ)
			for (int32 DY = 0; DY < 4; ++DY)
			for (int32 DX = 0; DX < 4; ++DX)
			{
				const FIntVector Local = Base + FIntVector(DX, DY, DZ);
				const FIntVector Cell = VoxelCoord::Origin(Key) + Local;
				if (Cell.X < OwnerMin.X || Cell.Y < OwnerMin.Y || Cell.Z < OwnerMin.Z ||
					Cell.X > OwnerMax.X || Cell.Y > OwnerMax.Y || Cell.Z > OwnerMax.Z) continue;
				const int32 Index = VoxelCoord::Linear(Local);
				const FVoxelBlockState& State = !InPlannedEdits.IsEmpty() && PlanIndices[Index] != INDEX_NONE
					? InPlannedEdits[PlanIndices[Index]].Value : Prepared ? Prepared->Data.Blocks[Index] : Section->Blocks[Index];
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
