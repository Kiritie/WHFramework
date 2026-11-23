#include "Voxel/Authoring/VoxelAssetEditing.h"

#include "Animation/Authoring/AnimationAuthoring.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"

namespace VoxelAssetCellsPrivate
{
	bool IsCoordinateValid(const FIntVector& InPosition, const FVoxelAssetLimits& InLimits)
	{
		return FMath::Abs(int64(InPosition.X)) <= InLimits.MaxCoordinate &&
			FMath::Abs(int64(InPosition.Y)) <= InLimits.MaxCoordinate &&
			FMath::Abs(int64(InPosition.Z)) <= InLimits.MaxCoordinate;
	}
}

bool FVoxelAssetEditing::EditCells(FVoxelAssetData& InOutData, const FVoxelAssetEdit& InEdit, FString& OutError, const TAtomic<bool>* InCancel)
{
	using namespace VoxelAssetCellsPrivate;
	FVoxelAssetPart* Part = InOutData.Parts.FindByPredicate([&InEdit](const FVoxelAssetPart& Entry) { return Entry.Id == InEdit.Target; });
	if (!Part)
	{
		OutError = TEXT("The target part does not exist");
		return false;
	}
	if (Part->bLocked)
	{
		OutError = TEXT("Unlock the target part before editing cells");
		return false;
	}
	if (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty())
	{
		OutError = TEXT("This grid operation does not yet support variable-size voxels.");
		return false;
	}
	const FVoxelAssetLimits Limits;
	if (InEdit.Selection.Num() > Limits.MaxCells || InEdit.Cells.Num() > Limits.MaxCells || InEdit.Weights.Num() > 4)
	{
		OutError = TEXT("Cell operation input exceeds authoring capacity");
		return false;
	}
	TMap<FIntVector, FVoxelAssetCell> Cells;
	Cells.Reserve(Part->Cells.Num());
	for (const FVoxelAssetCell& Cell : Part->Cells)
	{
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Cell operation cancelled");
			return false;
		}
		Cells.Add(Cell.Position, Cell);
	}
	TSet<FIntVector> Selected;
	for (const FIntVector& Position : InEdit.Selection)
	{
		if (!IsCoordinateValid(Position, Limits))
		{
			OutError = TEXT("Selection coordinates exceed authoring limits");
			return false;
		}
		Selected.Add(Position);
	}
	if (InEdit.Type == EVoxelAssetEdit::FillBox || InEdit.Type == EVoxelAssetEdit::EraseBox || InEdit.Type == EVoxelAssetEdit::PaintBox)
	{
		int64 Volume = 1;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const int64 Size = int64(InEdit.Maximum[Axis]) - int64(InEdit.Minimum[Axis]) + 1;
			if (Size <= 0 || Size > Limits.MaxCells || Volume > Limits.MaxCells / Size)
			{
				OutError = TEXT("Brush box exceeds operation capacity");
				return false;
			}
			Volume *= Size;
		}
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (FMath::Abs(int64(InEdit.Minimum[Axis])) > Limits.MaxCoordinate || FMath::Abs(int64(InEdit.Maximum[Axis])) > Limits.MaxCoordinate)
			{
				OutError = TEXT("Brush coordinates exceed authoring limits");
				return false;
			}
		}
		for (int32 PositionX = InEdit.Minimum.X; PositionX <= InEdit.Maximum.X; ++PositionX)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Cell operation cancelled");
				return false;
			}
			for (int32 PositionY = InEdit.Minimum.Y; PositionY <= InEdit.Maximum.Y; ++PositionY)
			{
				for (int32 PositionZ = InEdit.Minimum.Z; PositionZ <= InEdit.Maximum.Z; ++PositionZ)
				{
					const FIntVector Position(PositionX, PositionY, PositionZ);
					if (InEdit.Type == EVoxelAssetEdit::EraseBox)
					{
						Cells.Remove(Position);
					}
					else if (InEdit.Type == EVoxelAssetEdit::PaintBox)
					{
						if (FVoxelAssetCell* Cell = Cells.Find(Position))
						{
							Cell->Palette = InEdit.Secondary;
						}
					}
					else
					{
						FVoxelAssetCell Cell;
						Cell.Position = Position;
						Cell.Palette = InEdit.Secondary;
						Cell.Weights = InEdit.Weights;
						if (const FVoxelAssetCell* Existing = Cells.Find(Position); Existing && InEdit.Weights.IsEmpty())
						{
							Cell.Weights = Existing->Weights;
						}
						Cells.Add(Position, MoveTemp(Cell));
					}
				}
			}
		}
	}
	else if (InEdit.Type == EVoxelAssetEdit::DrawLine)
	{
		if (!IsCoordinateValid(InEdit.Minimum, Limits) || !IsCoordinateValid(InEdit.Maximum, Limits))
		{
			OutError = TEXT("Line endpoints exceed authoring limits");
			return false;
		}
		FIntVector Offset;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			Offset[Axis] = static_cast<int32>(int64(InEdit.Maximum[Axis]) - int64(InEdit.Minimum[Axis]));
		}
		const int32 Steps = FMath::Max3(FMath::Abs(Offset.X), FMath::Abs(Offset.Y), FMath::Abs(Offset.Z));
		if (Steps > Limits.MaxCoordinate * 2 || InEdit.Count < 1 || InEdit.Count > 33)
		{
			OutError = TEXT("Line length or brush width exceeds limits");
			return false;
		}
		for (int32 StepIndex = 0; StepIndex <= Steps; ++StepIndex)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Line operation cancelled");
				return false;
			}
			const FVector Center = FVector(InEdit.Minimum) + FVector(Offset) * (Steps > 0 ? double(StepIndex) / Steps : 0.0);
			const FIntVector Start(FMath::RoundToInt(Center.X) - InEdit.Count / 2, FMath::RoundToInt(Center.Y) - InEdit.Count / 2, FMath::RoundToInt(Center.Z) - InEdit.Count / 2);
			for (int32 OffsetX = 0; OffsetX < InEdit.Count; ++OffsetX)
			{
				for (int32 OffsetY = 0; OffsetY < InEdit.Count; ++OffsetY)
				{
					for (int32 OffsetZ = 0; OffsetZ < InEdit.Count; ++OffsetZ)
					{
						FVoxelAssetCell Cell;
						Cell.Position = Start + FIntVector(OffsetX, OffsetY, OffsetZ);
						if (!IsCoordinateValid(Cell.Position, Limits))
						{
							OutError = TEXT("Line brush extends beyond authoring coordinates");
							return false;
						}
						Cell.Palette = InEdit.Secondary;
						Cell.Weights = InEdit.Weights;
						if (const FVoxelAssetCell* Existing = Cells.Find(Cell.Position); Existing && InEdit.Weights.IsEmpty())
						{
							Cell.Weights = Existing->Weights;
						}
						Cells.Add(Cell.Position, MoveTemp(Cell));
						if (Cells.Num() > Limits.MaxCells)
						{
							OutError = TEXT("Line operation exceeds cell budget");
							return false;
						}
					}
				}
			}
		}
	}
	else if (InEdit.Type == EVoxelAssetEdit::ResamplePart)
	{
		const double CellSize = InEdit.Part.CellSizeCm;
		if (!FMath::IsFinite(CellSize) || CellSize < 0.125 || CellSize > 25.0 || (!InEdit.bValue && !FMath::IsNearlyEqual(CellSize, Part->CellSizeCm)))
		{
			OutError = TEXT("Precision change needs an explicit resampling decision and a supported cell size");
			return false;
		}
		FBox Bounds(ForceInit);
		for (const TPair<FIntVector, FVoxelAssetCell>& Pair : Cells)
		{
			Bounds += FVector(Pair.Key) * Part->CellSizeCm;
			Bounds += FVector(Pair.Key + FIntVector(1)) * Part->CellSizeCm;
		}
		TMap<FIntVector, FVoxelAssetCell> Resampled;
		if (Bounds.IsValid)
		{
			FIntVector Minimum;
			FIntVector Maximum;
			int64 Volume = 1;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				Minimum[Axis] = FMath::FloorToInt(Bounds.Min[Axis] / CellSize);
				Maximum[Axis] = FMath::CeilToInt(Bounds.Max[Axis] / CellSize) - 1;
				const int64 Size = int64(Maximum[Axis]) - Minimum[Axis] + 1;
				if (Size < 1 || Size > Limits.MaxCells || Volume > Limits.MaxCells / Size)
				{
					OutError = TEXT("Resampling volume exceeds the operation budget");
					return false;
				}
				Volume *= Size;
			}
			if (!IsCoordinateValid(Minimum, Limits) || !IsCoordinateValid(Maximum, Limits))
			{
				OutError = TEXT("Resampled coordinates exceed authoring limits");
				return false;
			}
			for (int32 PositionX = Minimum.X; PositionX <= Maximum.X; ++PositionX)
			{
				if (InCancel && InCancel->Load())
				{
					OutError = TEXT("Resampling cancelled");
					return false;
				}
				for (int32 PositionY = Minimum.Y; PositionY <= Maximum.Y; ++PositionY)
				{
					for (int32 PositionZ = Minimum.Z; PositionZ <= Maximum.Z; ++PositionZ)
					{
						const FIntVector Position(PositionX, PositionY, PositionZ);
						const FVector OldGrid = (FVector(Position) + FVector(0.5)) * CellSize / Part->CellSizeCm;
						const FIntVector OldPosition(FMath::FloorToInt(OldGrid.X), FMath::FloorToInt(OldGrid.Y), FMath::FloorToInt(OldGrid.Z));
						if (const FVoxelAssetCell* OldCell = Cells.Find(OldPosition))
						{
							FVoxelAssetCell Cell = *OldCell;
							Cell.Position = Position;
							Resampled.Add(Position, MoveTemp(Cell));
						}
					}
				}
			}
		}
		Cells = MoveTemp(Resampled);
		Part->CellSizeCm = CellSize;
	}
	else if (InEdit.Type == EVoxelAssetEdit::SetCells)
	{
		if (InEdit.Cells.Num() > Limits.MaxCells)
		{
			OutError = TEXT("Imported cell count exceeds capacity");
			return false;
		}
		for (const FVoxelAssetCell& Cell : InEdit.Cells)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Cell import cancelled");
				return false;
			}
			if (!IsCoordinateValid(Cell.Position, Limits))
			{
				OutError = TEXT("Imported cell coordinates exceed authoring limits");
				return false;
			}
			Cells.Add(Cell.Position, Cell);
		}
	}
	else if (InEdit.Type == EVoxelAssetEdit::EraseCells)
	{
		for (const FIntVector& Position : Selected)
		{
			Cells.Remove(Position);
		}
	}
	else if (InEdit.Type == EVoxelAssetEdit::FloodPaint)
	{
		const FVoxelAssetCell* Seed = Cells.Find(InEdit.Minimum);
		if (!Seed)
		{
			OutError = TEXT("Fill seed is empty");
			return false;
		}
		const FGuid OldPalette = Seed->Palette;
		const FIntVector Directions[] = {FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1)};
		TArray<FIntVector> Pending;
		TSet<FIntVector> Visited;
		Pending.Add(InEdit.Minimum);
		Visited.Add(InEdit.Minimum);
		for (int32 Cursor = 0; Cursor < Pending.Num(); ++Cursor)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Cell operation cancelled");
				return false;
			}
			Cells.FindChecked(Pending[Cursor]).Palette = InEdit.Secondary;
			for (const FIntVector& Direction : Directions)
			{
				const FIntVector Position = Pending[Cursor] + Direction;
				const FVoxelAssetCell* Neighbor = Cells.Find(Position);
				if (Neighbor && Neighbor->Palette == OldPalette && !Visited.Contains(Position))
				{
					Visited.Add(Position);
					Pending.Add(Position);
				}
			}
		}
	}
	else if (InEdit.Type == EVoxelAssetEdit::BindCells || InEdit.Type == EVoxelAssetEdit::AutoBind)
	{
		TArray<FTransform> BoneLocal;
		TArray<FTransform> BoneComponent;
		TMap<FGuid, FTransform> PartTransforms;
		if (InEdit.Type == EVoxelAssetEdit::AutoBind && (InOutData.Bones.IsEmpty() ||
			!FAnimationAuthoring::Evaluate(InOutData.Bones, nullptr, 0.0, BoneLocal, BoneComponent, OutError) ||
			!FVoxelAssetMesh::PartTransforms(InOutData, PartTransforms, OutError)))
		{
			if (OutError.IsEmpty())
			{
				OutError = TEXT("Automatic binding needs a valid skeleton");
			}
			return false;
		}
		TArray<TArray<FVector>> SegmentEnds;
		TSet<FGuid> EligibleBones;
		if (InEdit.Type == EVoxelAssetEdit::AutoBind)
		{
			for (const FGuid& Id : InEdit.InfluenceBones)
			{
				if (!Id.IsValid() || EligibleBones.Contains(Id) ||
					!InOutData.Bones.ContainsByPredicate([&Id](const FAnimationAuthoringBone& Bone) { return Bone.Id == Id; }))
				{
					OutError = TEXT("Automatic binding bone selection contains an invalid or duplicate bone.");
					return false;
				}
				EligibleBones.Add(Id);
			}
			if (EligibleBones.IsEmpty())
			{
				for (const FAnimationAuthoringBone& Bone : InOutData.Bones) EligibleBones.Add(Bone.Id);
			}
			for (int32 BoneIndex = 0; BoneIndex < InOutData.Bones.Num(); ++BoneIndex)
			{
				TArray<FVector>& Ends = SegmentEnds.AddDefaulted_GetRef();
				for (int32 ChildIndex = 0; ChildIndex < InOutData.Bones.Num(); ++ChildIndex)
				{
					if (InOutData.Bones[ChildIndex].Parent == InOutData.Bones[BoneIndex].Id &&
						EligibleBones.Contains(InOutData.Bones[ChildIndex].Id))
					{
						Ends.Add(BoneComponent[ChildIndex].GetTranslation());
					}
				}
				if (Ends.IsEmpty()) Ends.Add(BoneComponent[BoneIndex].GetTranslation());
			}
		}
		for (TPair<FIntVector, FVoxelAssetCell>& Pair : Cells)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Cell operation cancelled");
				return false;
			}
			if (!Selected.IsEmpty() && !Selected.Contains(Pair.Key))
			{
				continue;
			}
			if (InEdit.Type == EVoxelAssetEdit::BindCells)
			{
				Pair.Value.Weights = InEdit.Weights;
				continue;
			}
			const FVector Position = PartTransforms.FindChecked(Part->Id).TransformPosition((FVector(Pair.Key) + FVector(0.5)) * Part->CellSizeCm);
			const int32 InfluenceCount = FMath::Clamp(InEdit.Count, 1, FMath::Min(4, EligibleBones.Num()));
			TArray<TPair<int32, double>, TInlineAllocator<4>> Distances;
			for (int32 BoneIndex = 0; BoneIndex < InOutData.Bones.Num(); ++BoneIndex)
			{
				if (!EligibleBones.Contains(InOutData.Bones[BoneIndex].Id)) continue;
				double DistanceSquared = TNumericLimits<double>::Max();
				for (const FVector& End : SegmentEnds[BoneIndex])
				{
					const FVector Nearest = FMath::ClosestPointOnSegment(Position, BoneComponent[BoneIndex].GetTranslation(), End);
					DistanceSquared = FMath::Min(DistanceSquared, FVector::DistSquared(Position, Nearest));
				}
				int32 InsertIndex = 0;
				while (InsertIndex < Distances.Num() &&
					(Distances[InsertIndex].Value < DistanceSquared ||
						(Distances[InsertIndex].Value == DistanceSquared && Distances[InsertIndex].Key < BoneIndex)))
				{
					++InsertIndex;
				}
				if (InsertIndex < InfluenceCount)
				{
					if (Distances.Num() == InfluenceCount) Distances.Pop(EAllowShrinking::No);
					Distances.Insert(TPair<int32, double>(BoneIndex, DistanceSquared), InsertIndex);
				}
			}
			Pair.Value.Weights.Reset();
			float Total = 0.0f;
			for (int32 InfluenceIndex = 0; InfluenceIndex < InfluenceCount; ++InfluenceIndex)
			{
				FVoxelAssetWeight& Influence = Pair.Value.Weights.AddDefaulted_GetRef();
				Influence.Bone = InOutData.Bones[Distances[InfluenceIndex].Key].Id;
				Influence.Weight = float(1.0 / FMath::Max(0.01, Distances[InfluenceIndex].Value));
				Total += Influence.Weight;
			}
			for (FVoxelAssetWeight& Influence : Pair.Value.Weights)
			{
				Influence.Weight /= Total;
			}
		}
	}
	else
	{
		if (Selected.IsEmpty() || InEdit.Count < 1 || InEdit.Count > 64 || InEdit.Axis < 0 || InEdit.Axis > 2 ||
			InEdit.Transform.ContainsNaN() || !InEdit.Transform.GetRotation().IsNormalized())
		{
			OutError = TEXT("Selection or transform parameters are invalid");
			return false;
		}
		TArray<FVoxelAssetCell> Original;
		for (const FIntVector& Position : Selected)
		{
			if (const FVoxelAssetCell* Cell = Cells.Find(Position))
			{
				Original.Add(*Cell);
			}
			else
			{
				OutError = TEXT("Selection contains a missing cell");
				return false;
			}
		}
		if (InEdit.Type == EVoxelAssetEdit::TransformCells)
		{
			for (const FIntVector& Position : Selected)
			{
				Cells.Remove(Position);
			}
		}
		const int32 Copies = InEdit.Type == EVoxelAssetEdit::ExtrudeCells || InEdit.Type == EVoxelAssetEdit::CopyCells ? InEdit.Count : 1;
		if (int64(Original.Num()) * Copies + Cells.Num() > Limits.MaxCells)
		{
			OutError = TEXT("Array or extrusion exceeds cell capacity");
			return false;
		}
		TSet<FIntVector> Destinations;
		for (const FVoxelAssetCell& OriginalCell : Original)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Cell operation cancelled");
				return false;
			}
			FVector Transformed = (FVector(OriginalCell.Position) + FVector(0.5)) * Part->CellSizeCm;
			for (int32 CopyIndex = 1; CopyIndex <= Copies; ++CopyIndex)
			{
				FVoxelAssetCell Cell = OriginalCell;
				if (InEdit.Type == EVoxelAssetEdit::MirrorCells)
				{
					Cell.Position[InEdit.Axis] = -Cell.Position[InEdit.Axis] - 1;
				}
				else if (InEdit.Type == EVoxelAssetEdit::ExtrudeCells)
				{
					for (int32 Axis = 0; Axis < 3; ++Axis)
					{
						const int64 Coordinate = int64(OriginalCell.Position[Axis]) + int64(InEdit.Minimum[Axis]) * CopyIndex;
						if (FMath::Abs(Coordinate) > Limits.MaxCoordinate)
						{
							OutError = TEXT("Extruded coordinates exceed authoring limits");
							return false;
						}
						Cell.Position[Axis] = static_cast<int32>(Coordinate);
					}
				}
				else
				{
					Transformed = InEdit.Transform.TransformPosition(Transformed);
					const FVector Grid = Transformed / Part->CellSizeCm - FVector(0.5);
					if (Grid.ContainsNaN() || Grid.GetAbsMax() > double(Limits.MaxCoordinate) + 0.001)
					{
						OutError = TEXT("Transformed coordinates are not finite or exceed authoring limits");
						return false;
					}
					Cell.Position = FIntVector(FMath::RoundToInt(Grid.X), FMath::RoundToInt(Grid.Y), FMath::RoundToInt(Grid.Z));
					if (!Grid.Equals(FVector(Cell.Position), 0.001))
					{
						OutError = TEXT("Cell transform must preserve the lattice; use part transform for arbitrary rotation or scaling");
						return false;
					}
				}
				if (!IsCoordinateValid(Cell.Position, Limits))
				{
					OutError = TEXT("Transformed cells exceed authoring coordinates");
					return false;
				}
				if (Destinations.Contains(Cell.Position) || (Cells.Contains(Cell.Position) && !InEdit.bValue))
				{
					OutError = TEXT("Transformed cells overlap; explicitly allow replacement or adjust the transform");
					return false;
				}
				Destinations.Add(Cell.Position);
				Cells.Add(Cell.Position, MoveTemp(Cell));
			}
		}
	}
	if (Cells.Num() > Limits.MaxCells)
	{
		OutError = TEXT("Part cell budget exceeded");
		return false;
	}
	Part->Cells.Reset(Cells.Num());
	for (TPair<FIntVector, FVoxelAssetCell>& Pair : Cells)
	{
		Part->Cells.Add(MoveTemp(Pair.Value));
	}
	OutError.Reset();
	return true;
}
