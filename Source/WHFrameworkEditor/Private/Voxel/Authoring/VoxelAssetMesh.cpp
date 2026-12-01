#include "Voxel/Authoring/VoxelAssetMesh.h"

#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetCuboids.h"

namespace VoxelAssetMeshPrivate
{
	bool IsTransformValid(const FTransform& InTransform)
	{
		return !InTransform.ContainsNaN() && InTransform.GetRotation().IsNormalized() &&
			InTransform.GetScale3D().GetMin() > 0.001 && InTransform.GetScale3D().GetMax() < 1000.0 &&
			InTransform.GetTranslation().GetAbsMax() < 1000000.0;
	}

	int32 FindMeshSection(const FGuid& InPalette, TMap<FGuid, int32>& InOutSections, FVoxelAssetMeshResult& InOutMesh)
	{
		if (const int32* Found = InOutSections.Find(InPalette))
		{
			return *Found;
		}
		const int32 Index = InOutMesh.Sections.AddDefaulted();
		InOutMesh.Sections[Index].Palette = InPalette;
		InOutSections.Add(InPalette, Index);
		return Index;
	}

}

FTransform FVoxelAssetMesh::PartPivotTransform(const FVoxelAssetPart& InPart, const FTransform& InPartTransform)
{
	FTransform Result = InPartTransform;
	Result.SetTranslation(InPart.PivotCm);
	return Result;
}

bool FVoxelAssetMesh::PartTransforms(const FVoxelAssetData& InData, TMap<FGuid, FTransform>& OutTransforms, FString& OutError)
{
	OutTransforms.Reset();
	TSet<FGuid> Ids;
	for (const FVoxelAssetPart& Part : InData.Parts)
	{
		if (!Part.Id.IsValid() || Ids.Contains(Part.Id) || !VoxelAssetMeshPrivate::IsTransformValid(Part.LocalTransform))
		{
			OutError = TEXT("Part identity or transform is invalid");
			return false;
		}
		Ids.Add(Part.Id);
	}
	while (OutTransforms.Num() < InData.Parts.Num())
	{
		const int32 Previous = OutTransforms.Num();
		for (const FVoxelAssetPart& Part : InData.Parts)
		{
			if (OutTransforms.Contains(Part.Id))
			{
				continue;
			}
			if (!Part.Parent.IsValid())
			{
				OutTransforms.Add(Part.Id, Part.LocalTransform);
			}
			else if (const FTransform* Parent = OutTransforms.Find(Part.Parent))
			{
				const FVector Scale = Parent->GetScale3D();
				if (!FMath::IsNearlyEqual(Scale.X, Scale.Y) || !FMath::IsNearlyEqual(Scale.Y, Scale.Z))
				{
					OutError = TEXT("Nonuniform parent scaling would introduce shear; scale leaf parts or resample cells");
					return false;
				}
				FTransform Component = Part.LocalTransform * *Parent;
				Component.NormalizeRotation();
				if (!VoxelAssetMeshPrivate::IsTransformValid(Component))
				{
					OutError = TEXT("Accumulated part transform exceeds the supported position or scale range");
					return false;
				}
				OutTransforms.Add(Part.Id, Component);
			}
		}
		if (Previous == OutTransforms.Num())
		{
			OutError = TEXT("Part hierarchy contains a missing parent or cycle");
			return false;
		}
	}
	OutError.Reset();
	return true;
}

bool FVoxelAssetMesh::Build(const FVoxelAssetData& InData, FVoxelAssetMeshResult& OutMesh, FString& OutError,
	const TAtomic<bool>* InCancel, FGuid InOnlyPart, bool bInIncludeSeparate, EVoxelAssetRenderMode InRenderMode)
{
	OutMesh = FVoxelAssetMeshResult();
	TMap<FGuid, FTransform> Transforms;
	if (!FVoxelAssetEditing::ValidateForMode(InData, InRenderMode, OutError, InCancel) || !PartTransforms(InData, Transforms, OutError))
	{
		return false;
	}
	return BuildSurface(InData, Transforms, OutMesh, OutError, InCancel, InOnlyPart, bInIncludeSeparate, InRenderMode);
}

bool FVoxelAssetMesh::BuildSurface(const FVoxelAssetData& InData, const TMap<FGuid, FTransform>& Transforms, FVoxelAssetMeshResult& OutMesh,
	FString& OutError, const TAtomic<bool>* InCancel, FGuid InOnlyPart, bool bInIncludeSeparate,
	EVoxelAssetRenderMode InRenderMode)
{
	using namespace VoxelAssetMeshPrivate;
	auto IsIncluded = [&](const FVoxelAssetPart& Part)
	{
		if (!Part.bVisible || (InOnlyPart.IsValid() && Part.Id != InOnlyPart) ||
			(!InOnlyPart.IsValid() && Part.bSeparateMesh && !bInIncludeSeparate)) return false;
		FGuid ParentId = Part.Parent;
		while (ParentId.IsValid())
		{
			const FVoxelAssetPart* Parent = InData.Parts.FindByPredicate([&ParentId](const FVoxelAssetPart& Entry) { return Entry.Id == ParentId; });
			if (!Parent || !Parent->bVisible) return false;
			ParentId = Parent->Parent;
		}
		return true;
	};
	auto NeedsGridSurface = [&](const FVoxelAssetPart& Part)
	{
		return IsIncluded(Part) && !Part.Cuboids.IsEmpty() && Part.bSmoothWeights &&
			Part.Cuboids.ContainsByPredicate([](const FVoxelAssetCuboid& Voxel) { return !Voxel.Weights.IsEmpty(); });
	};
	if (InRenderMode == EVoxelAssetRenderMode::Pixel && InData.Parts.ContainsByPredicate(NeedsGridSurface))
	{
		FVoxelAssetData GridData = InData;
		bool bConverted = false;
		for (FVoxelAssetPart& Part : GridData.Parts)
		{
			if (!NeedsGridSurface(Part)) continue;
			TArray<FVoxelAssetCell> Cells;
			FString GridError;
			if (!FVoxelAssetCuboids::ExpandToLegacy(Part.Cuboids, Part.CellSizeCm, FVoxelAssetLimits().MaxCells, Cells, GridError))
			{
				continue;
			}
			Part.Cells = MoveTemp(Cells);
			Part.Cuboids.Reset();
			Part.bVariableSizeVoxels = false;
			bConverted = true;
		}
		if (bConverted)
		{
			// 展开格是临时表面输入，单部件展开与网格顶点各有自己的容量限制。
			return BuildSurface(GridData, Transforms, OutMesh, OutError, InCancel, InOnlyPart, bInIncludeSeparate, InRenderMode);
		}
	}
	TMap<FGuid, const FVoxelAssetPalette*> Palette;
	for (const FVoxelAssetPalette& Entry : InData.Palette)
	{
		Palette.Add(Entry.Id, &Entry);
	}
	TMap<FGuid, int32> Sections;
	TArray<const FVoxelAssetPart*> Parts;
	for (const FVoxelAssetPart& Part : InData.Parts)
	{
		Parts.Add(&Part);
	}
	Parts.Sort([](const FVoxelAssetPart& Left, const FVoxelAssetPart& Right) { return Left.Id.ToString() < Right.Id.ToString(); });
	for (const FVoxelAssetPart* Part : Parts)
	{
		if (!IsIncluded(*Part))
		{
			continue;
		}
		const FTransform& PartTransform = Transforms.FindChecked(Part->Id);
		const FTransform Transform = InOnlyPart.IsValid()
			? FTransform(-PartTransform.InverseTransformPosition(Part->PivotCm)) : PartTransform;
		if (InRenderMode == EVoxelAssetRenderMode::LowPoly)
		{
			const FVoxelAssetPolygonSurface& Surface = Part->PolygonSurface;
			if (Surface.Indices.IsEmpty())
			{
				continue;
			}
			FVoxelAssetMeshSection& Section = OutMesh.Sections[FindMeshSection(Surface.Palette, Sections, OutMesh)];
			const int32 Base = Section.Positions.Num();
			Section.PolygonParts.Add({Part->Id, Section.Indices.Num(), Surface.Indices.Num(), Base});
			const FLinearColor Tint = Palette.FindChecked(Surface.Palette)->Color;
			for (const FVoxelAssetSurfaceVertex& Vertex : Surface.Vertices)
			{
				if (InCancel && InCancel->Load())
				{
					OutError = TEXT("Preview mesh build cancelled");
					return false;
				}
				const FVector Position = Transform.TransformPosition(Vertex.PositionCm);
				Section.Positions.Add(Position);
				Section.Normals.Add(Transform.GetRotation().RotateVector(Vertex.Normal / Transform.GetScale3D()).GetSafeNormal());
				Section.UVs.Add(Vertex.UV);
				Section.Colors.Add(FLinearColor::FromSRGBColor(Vertex.Color) * Tint);
				Section.Weights.Add(Vertex.Weights);
				OutMesh.Bounds += Position;
			}
			for (int32 Index = 0; Index < Surface.Indices.Num(); Index += 3)
			{
				// UE 面索引与源数据的外法线叉积约定相反。
				Section.Indices.Add(Base + Surface.Indices[Index]);
				Section.Indices.Add(Base + Surface.Indices[Index + 2]);
				Section.Indices.Add(Base + Surface.Indices[Index + 1]);
			}
			OutMesh.VertexCount += Surface.Vertices.Num();
			OutMesh.ExposedFaces += Surface.Indices.Num() / 3;
			continue;
		}
		if (!Part->Cuboids.IsEmpty())
		{
			FVoxelAssetMeshResult CuboidMesh;
			if (!BuildCuboids(Part->Cuboids, InData.Palette, Transform, CuboidMesh, OutError, InCancel, Part->bSmoothWeights))
			{
				return false;
			}
			if (int64(OutMesh.VertexCount) + CuboidMesh.VertexCount > FVoxelAssetLimits().MaxVertices)
			{
				OutError = TEXT("Combined voxel surfaces exceed vertex capacity.");
				return false;
			}
			OutMesh.Bounds += CuboidMesh.Bounds;
			OutMesh.VertexCount += CuboidMesh.VertexCount;
			OutMesh.ExposedFaces += CuboidMesh.ExposedFaces;
			OutMesh.Sections.Append(MoveTemp(CuboidMesh.Sections));
			continue;
		}
		const double CellSize = Part->CellSizeCm;
		const bool bSmoothWeights = Part->bSmoothWeights;
		const bool bMergeFaces = !Part->Cells.ContainsByPredicate([](const FVoxelAssetCell& Cell) { return !Cell.Weights.IsEmpty(); });
		TMap<FIntVector, const FVoxelAssetCell*> Occupied;
		for (const FVoxelAssetCell& Cell : Part->Cells)
		{
			Occupied.Add(Cell.Position, &Cell);
		}
		TArray<const FVoxelAssetCell*> Cells;
		Occupied.GenerateValueArray(Cells);
		Cells.Sort([](const FVoxelAssetCell& Left, const FVoxelAssetCell& Right)
		{
			if (Left.Position.X != Right.Position.X)
			{
				return Left.Position.X < Right.Position.X;
			}
			if (Left.Position.Y != Right.Position.Y)
			{
				return Left.Position.Y < Right.Position.Y;
			}
			return Left.Position.Z < Right.Position.Z;
		});
		TSet<FIntVector> MergedFaces[6];
		for (const FVoxelAssetCell* Cell : Cells)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Preview mesh build cancelled");
				return false;
			}
			const FVoxelAssetPalette* const* SurfaceEntry = Palette.Find(Cell->Palette);
			if (!SurfaceEntry)
			{
				OutError = TEXT("Cell refers to a missing palette");
				return false;
			}
			const FVoxelAssetPalette& Surface = **SurfaceEntry;
			const int32 SectionIndex = FindMeshSection(Cell->Palette, Sections, OutMesh);
			FVoxelAssetMeshSection& Section = OutMesh.Sections[SectionIndex];
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				for (int32 Sign : {-1, 1})
				{
					TSet<FIntVector>& Merged = MergedFaces[Axis * 2 + (Sign > 0 ? 1 : 0)];
					if (bMergeFaces && Merged.Contains(Cell->Position))
					{
						continue;
					}
					FIntVector NeighborPosition = Cell->Position;
					NeighborPosition[Axis] += Sign;
					const FVoxelAssetCell* const* Neighbor = Occupied.Find(NeighborPosition);
					if (Neighbor)
					{
						const FVoxelAssetPalette* const* NeighborPalette = Palette.Find((*Neighbor)->Palette);
						if (NeighborPalette && ((**NeighborPalette).Surface != EVoxelAssetSurface::Translucent || (*Neighbor)->Palette == Cell->Palette))
						{
							continue;
						}
					}
					if (int64(OutMesh.VertexCount) + 4 > FVoxelAssetLimits().MaxVertices)
					{
						OutError = TEXT("Exposed surface exceeds vertex capacity; reduce precision or split the asset");
						return false;
					}
					int32 UAxis = (Axis + 1) % 3;
					int32 VAxis = (Axis + 2) % 3;
					if (Sign < 0)
					{
						Swap(UAxis, VAxis);
					}
					int32 Width = 1;
					int32 Height = 1;
					if (bMergeFaces)
					{
						auto CanMerge = [&](const FIntVector& Position)
						{
							if (Merged.Contains(Position))
							{
								return false;
							}
							const FVoxelAssetCell* const* Candidate = Occupied.Find(Position);
							if (!Candidate || (*Candidate)->Palette != Cell->Palette)
							{
								return false;
							}
							FIntVector Adjacent = Position;
							Adjacent[Axis] += Sign;
							if (const FVoxelAssetCell* const* Neighbor = Occupied.Find(Adjacent))
							{
								const FVoxelAssetPalette* const* NeighborPalette = Palette.Find((*Neighbor)->Palette);
								if (NeighborPalette && ((**NeighborPalette).Surface != EVoxelAssetSurface::Translucent || (*Neighbor)->Palette == Cell->Palette))
								{
									return false;
								}
							}
							return true;
						};
						FIntVector Candidate = Cell->Position;
						while (true)
						{
							Candidate[UAxis] = Cell->Position[UAxis] + Width;
							if (!CanMerge(Candidate)) break;
							++Width;
						}
						while (true)
						{
							bool bCompleteRow = true;
							for (int32 Column = 0; Column < Width; ++Column)
							{
								Candidate = Cell->Position;
								Candidate[UAxis] += Column;
								Candidate[VAxis] += Height;
								if (!CanMerge(Candidate)) { bCompleteRow = false; break; }
							}
							if (!bCompleteRow) break;
							++Height;
						}
						for (int32 Row = 0; Row < Height; ++Row)
						{
							for (int32 Column = 0; Column < Width; ++Column)
							{
								Candidate = Cell->Position;
								Candidate[UAxis] += Column;
								Candidate[VAxis] += Row;
								Merged.Add(Candidate);
							}
						}
					}
					FVector Normal = FVector::ZeroVector;
					Normal[Axis] = Sign;
					Normal = Transform.GetRotation().RotateVector(Normal / Transform.GetScale3D()).GetSafeNormal();
					const int32 First = Section.Positions.Num();
					const int32 Corners[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
					for (int32 CornerIndex = 0; CornerIndex < 4; ++CornerIndex)
					{
						FIntVector GridPoint = Cell->Position;
						GridPoint[Axis] += Sign > 0 ? 1 : 0;
						GridPoint[UAxis] += Corners[CornerIndex][0] * Width;
						GridPoint[VAxis] += Corners[CornerIndex][1] * Height;
						Section.Normals.Add(Normal);
						Section.Colors.Add(Surface.Color);
						const FVector Position = Transform.TransformPosition(FVector(GridPoint) * CellSize);
						Section.Positions.Add(Position);
						Section.UVs.Emplace(double(GridPoint[UAxis]) * CellSize / 100.0, double(GridPoint[VAxis]) * CellSize / 100.0);
						TArray<FVoxelAssetWeight> Weights = Cell->Weights;
						if (bSmoothWeights && !Weights.IsEmpty())
						{
							TMap<FGuid, float> Accumulated;
							for (int32 OffsetX = -1; OffsetX <= 0; ++OffsetX)
							{
								for (int32 OffsetY = -1; OffsetY <= 0; ++OffsetY)
								{
									for (int32 OffsetZ = -1; OffsetZ <= 0; ++OffsetZ)
									{
										if (const FVoxelAssetCell* const* Adjacent = Occupied.Find(GridPoint + FIntVector(OffsetX, OffsetY, OffsetZ)))
										{
											for (const FVoxelAssetWeight& Weight : (*Adjacent)->Weights)
											{
												Accumulated.FindOrAdd(Weight.Bone) += Weight.Weight;
											}
										}
									}
								}
							}
							Weights.Reset();
							for (const TPair<FGuid, float>& Pair : Accumulated)
							{
								FVoxelAssetWeight& Weight = Weights.AddDefaulted_GetRef();
								Weight.Bone = Pair.Key;
								Weight.Weight = Pair.Value;
							}
							Weights.Sort([](const FVoxelAssetWeight& Left, const FVoxelAssetWeight& Right) { return Left.Weight == Right.Weight ? Left.Bone.ToString() < Right.Bone.ToString() : Left.Weight > Right.Weight; });
							if (Weights.Num() > 4)
							{
								Weights.SetNum(4);
							}
							float Total = 0.0f;
							for (const FVoxelAssetWeight& Weight : Weights)
							{
								Total += Weight.Weight;
							}
							for (FVoxelAssetWeight& Weight : Weights)
							{
								Weight.Weight /= Total;
							}
						}
						Section.Weights.Add(MoveTemp(Weights));
						OutMesh.Bounds += Position;
					}
					OutMesh.ExposedFaces += Width * Height;
					for (int32 Offset : {0, 2, 1, 0, 3, 2})
					{
						Section.Indices.Add(First + Offset);
					}
					OutMesh.VertexCount += 4;
				}
			}
		}
	}
	OutError.Reset();
	return true;
}

bool FVoxelAssetMesh::BuildIndex(const FVoxelAssetData& InData, FVoxelAssetSpatialIndex& OutIndex, FString& OutError)
{
	OutIndex.Parts.Reset();
	const FVoxelAssetLimits Limits;
	if (InData.Parts.Num() > Limits.MaxParts)
	{
		OutError = TEXT("Spatial index part capacity exceeded");
		return false;
	}
	TMap<FGuid, FTransform> Transforms;
	if (!PartTransforms(InData, Transforms, OutError))
	{
		return false;
	}
	int64 TotalCells = 0;
	for (const FVoxelAssetPart& Part : InData.Parts)
	{
		TotalCells += int64(Part.Cells.Num()) + Part.Cuboids.Num();
		if (TotalCells > Limits.MaxCells)
		{
			OutError = TEXT("Spatial index cell capacity exceeded");
			return false;
		}
		if (!FMath::IsFinite(Part.CellSizeCm) || Part.CellSizeCm < 0.125 || Part.CellSizeCm > 25.0)
		{
			OutError = TEXT("Spatial index cell size is invalid");
			return false;
		}
		bool bVisible = Part.bVisible;
		FGuid ParentId = Part.Parent;
		while (ParentId.IsValid())
		{
			const FVoxelAssetPart* Parent = InData.Parts.FindByPredicate([&ParentId](const FVoxelAssetPart& Entry) { return Entry.Id == ParentId; });
			bVisible = bVisible && Parent->bVisible;
			ParentId = Parent->Parent;
		}
		if (!bVisible || (Part.Cells.IsEmpty() && Part.Cuboids.IsEmpty()))
		{
			continue;
		}
		FVoxelAssetSpatialPart& Indexed = OutIndex.Parts.AddDefaulted_GetRef();
		Indexed.Id = Part.Id;
		Indexed.Transform = Transforms.FindChecked(Part.Id);
		Indexed.CellSizeCm = Part.CellSizeCm;
		for (const FVoxelAssetCuboid& Voxel : Part.Cuboids)
		{
			const FVector Minimum = Voxel.MinimumCm / Part.CellSizeCm;
			const FVector Maximum = (Voxel.MinimumCm + Voxel.SizeCm) / Part.CellSizeCm;
			Indexed.CuboidBounds.Emplace(Minimum, Maximum);
			Indexed.Bounds += Minimum;
			Indexed.Bounds += Maximum;
		}
		for (const FVoxelAssetCell& Cell : Part.Cells)
		{
			if (FMath::Abs(int64(Cell.Position.X)) > Limits.MaxCoordinate || FMath::Abs(int64(Cell.Position.Y)) > Limits.MaxCoordinate ||
				FMath::Abs(int64(Cell.Position.Z)) > Limits.MaxCoordinate)
			{
				OutError = TEXT("Spatial index cell coordinate exceeds authoring limits");
				return false;
			}
			Indexed.Occupied.Add(Cell.Position);
			Indexed.Bounds += FVector(Cell.Position);
			Indexed.Bounds += FVector(Cell.Position + FIntVector(1));
		}
	}
	OutError.Reset();
	return true;
}

void FVoxelAssetMeshSection::TracePolygonParts(const FVector& InOrigin, const FVector& InDirection, bool bInTwoSided,
	TFunctionRef<const FVector&(int32)> InGetPosition, FVoxelAssetPolygonHit& InOutHit) const
{
	for (const FVoxelAssetPolygonPartRange& Range : PolygonParts)
	{
		const int32 EndIndex = Range.FirstIndex + Range.IndexCount;
		for (int32 Index = Range.FirstIndex; Index < EndIndex; Index += 3)
		{
			const FVector& First = InGetPosition(Indices[Index]);
			const FVector Edge1 = InGetPosition(Indices[Index + 1]) - First;
			const FVector Edge2 = InGetPosition(Indices[Index + 2]) - First;
			const FVector Cross = FVector::CrossProduct(InDirection, Edge2);
			const double Determinant = FVector::DotProduct(Edge1, Cross);
			// These buffer indices use UE's winding, so visible front faces yield a negative determinant.
			if (bInTwoSided ? FMath::IsNearlyZero(Determinant, UE_DOUBLE_SMALL_NUMBER) : Determinant >= -UE_DOUBLE_SMALL_NUMBER)
			{
				continue;
			}
			const FVector Offset = InOrigin - First;
			const double U = FVector::DotProduct(Offset, Cross) / Determinant;
			const FVector SecondCross = FVector::CrossProduct(Offset, Edge1);
			const double V = FVector::DotProduct(InDirection, SecondCross) / Determinant;
			const double Distance = FVector::DotProduct(Edge2, SecondCross) / Determinant;
			if (U >= 0.0 && V >= 0.0 && U + V <= 1.0 && Distance >= 0.0 && Distance < InOutHit.Distance)
			{
				InOutHit.Part = Range.Part;
				InOutHit.Vertices = FIntVector(Indices[Index], Indices[Index + 1], Indices[Index + 2]) - FIntVector(Range.FirstVertex);
				InOutHit.Position = InOrigin + InDirection * Distance;
				InOutHit.Distance = Distance;
			}
		}
	}
}

bool FVoxelAssetMesh::Raycast(const FVoxelAssetSpatialIndex& InIndex, const FVector& InOrigin, const FVector& InDirection, FGuid& OutPart, FIntVector& OutCell, FIntVector& OutNormal)
{
	if (InOrigin.ContainsNaN() || InDirection.ContainsNaN() || InDirection.IsNearlyZero())
	{
		return false;
	}
	double BestDistance = TNumericLimits<double>::Max();
	bool bHit = false;
	for (const FVoxelAssetSpatialPart& Part : InIndex.Parts)
	{
		const FVector Origin = Part.Transform.InverseTransformPosition(InOrigin) / Part.CellSizeCm;
		const FVector Direction = Part.Transform.InverseTransformVector(InDirection) / Part.CellSizeCm;
		if (Origin.ContainsNaN() || Direction.ContainsNaN())
		{
			continue;
		}
		for (const FBox& Bounds : Part.CuboidBounds)
		{
			double Near = 0.0, Far = BestDistance;
			FIntVector Normal = FIntVector::ZeroValue;
			bool bMiss = false;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				if (FMath::Abs(Direction[Axis]) < UE_DOUBLE_SMALL_NUMBER)
				{
					if (Origin[Axis] < Bounds.Min[Axis] || Origin[Axis] >= Bounds.Max[Axis]) bMiss = true;
					continue;
				}
				double Entry = (Bounds.Min[Axis] - Origin[Axis]) / Direction[Axis];
				double Exit = (Bounds.Max[Axis] - Origin[Axis]) / Direction[Axis];
				if (Entry > Exit) Swap(Entry, Exit);
				if (Entry > Near)
				{
					Near = Entry;
					Normal = FIntVector::ZeroValue;
					Normal[Axis] = Direction[Axis] > 0.0 ? -1 : 1;
				}
				Far = FMath::Min(Far, Exit);
			}
			if (bMiss || Near > Far || Far < 0.0 || Near >= BestDistance) continue;
			if (Normal == FIntVector::ZeroValue)
			{
				int32 Axis = 0;
				if (FMath::Abs(Direction.Y) > FMath::Abs(Direction.X)) Axis = 1;
				if (FMath::Abs(Direction.Z) > FMath::Abs(Direction[Axis])) Axis = 2;
				Normal[Axis] = Direction[Axis] > 0.0 ? -1 : 1;
			}
			const FVector Hit = Origin + Direction * (Near + 0.00001);
			if (Hit.GetAbsMax() > FVoxelAssetLimits().MaxCoordinate + 2.0) continue;
			BestDistance = Near;
			OutPart = Part.Id;
			OutCell = FIntVector(FMath::FloorToInt(Hit.X), FMath::FloorToInt(Hit.Y), FMath::FloorToInt(Hit.Z));
			OutNormal = Normal;
			bHit = true;
		}
		if (Part.Occupied.IsEmpty()) continue;
		double Entry = 0.0;
		double Exit = BestDistance;
		FIntVector EntryNormal = FIntVector::ZeroValue;
		bool bMiss = false;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (FMath::Abs(Direction[Axis]) < UE_DOUBLE_SMALL_NUMBER)
			{
				bMiss |= Origin[Axis] < Part.Bounds.Min[Axis] || Origin[Axis] >= Part.Bounds.Max[Axis];
				continue;
			}
			double Near = (Part.Bounds.Min[Axis] - Origin[Axis]) / Direction[Axis];
			double Far = (Part.Bounds.Max[Axis] - Origin[Axis]) / Direction[Axis];
			if (Near > Far)
			{
				Swap(Near, Far);
			}
			if (Near > Entry)
			{
				Entry = Near;
				EntryNormal = FIntVector::ZeroValue;
				EntryNormal[Axis] = Direction[Axis] > 0.0 ? -1 : 1;
			}
			Exit = FMath::Min(Exit, Far);
		}
		if (bMiss || Entry > Exit || Exit < 0.0)
		{
			continue;
		}
		const FVector Start = Origin + Direction * (Entry + 0.00001);
		if (Start.ContainsNaN() || Start.GetAbsMax() > FVoxelAssetLimits().MaxCoordinate + 2.0)
		{
			continue;
		}
		FIntVector Position(FMath::FloorToInt(Start.X), FMath::FloorToInt(Start.Y), FMath::FloorToInt(Start.Z));
		FVector Next;
		FVector Delta;
		FIntVector Step;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			Step[Axis] = Direction[Axis] > 0.0 ? 1 : -1;
			Delta[Axis] = FMath::Abs(Direction[Axis]) < UE_DOUBLE_SMALL_NUMBER ? TNumericLimits<double>::Max() : FMath::Abs(1.0 / Direction[Axis]);
			Next[Axis] = FMath::Abs(Direction[Axis]) < UE_DOUBLE_SMALL_NUMBER ? TNumericLimits<double>::Max() : (Position[Axis] + (Step[Axis] > 0 ? 1.0 : 0.0) - Origin[Axis]) / Direction[Axis];
		}
		double Distance = Entry;
		const int32 MaximumSteps = FVoxelAssetLimits().MaxCoordinate * 6 + 6;
		for (int32 Iteration = 0; Iteration < MaximumSteps && Distance <= Exit; ++Iteration)
		{
			if (Part.Occupied.Contains(Position))
			{
				if (EntryNormal == FIntVector::ZeroValue)
				{
					int32 Axis = 0;
					if (FMath::Abs(Direction.Y) > FMath::Abs(Direction.X))
					{
						Axis = 1;
					}
					if (FMath::Abs(Direction.Z) > FMath::Abs(Direction[Axis]))
					{
						Axis = 2;
					}
					EntryNormal[Axis] = -Step[Axis];
				}
				BestDistance = Distance;
				OutPart = Part.Id;
				OutCell = Position;
				OutNormal = EntryNormal;
				bHit = true;
				break;
			}
			const int32 Axis = Next.X <= Next.Y && Next.X <= Next.Z ? 0 : (Next.Y <= Next.Z ? 1 : 2);
			Distance = Next[Axis];
			Next[Axis] += Delta[Axis];
			Position[Axis] += Step[Axis];
			EntryNormal = FIntVector::ZeroValue;
			EntryNormal[Axis] = -Step[Axis];
		}
	}
	return bHit;
}
