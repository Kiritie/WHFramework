#include "Voxel/Authoring/VoxelAssetLoft.h"

namespace VoxelAssetLoftPrivate
{
	constexpr int32 PerimeterSamples = 32;
	constexpr double SectionTolerance = 0.38;
	constexpr float WeightTolerance = 0.10f;
	const FIntPoint Neighbors[] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};

	struct FBounds
	{
		FIntVector Min = FIntVector(MAX_int32);
		FIntVector Max = FIntVector(MIN_int32);

		explicit FBounds(const FVoxelAssetPart& InPart)
		{
			for (const FVoxelAssetCell& Cell : InPart.Cells)
			{
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					Min[Axis] = FMath::Min(Min[Axis], Cell.Position[Axis]);
					Max[Axis] = FMath::Max(Max[Axis], Cell.Position[Axis]);
				}
			}
		}

		int64 Span(int32 InAxis) const
		{
			return int64(Max[InAxis]) - Min[InAxis] + 1;
		}
	};

	struct FSlice
	{
		TMap<FIntPoint, const FVoxelAssetCell*> Cells;
		TSet<FIntPoint> Interior;
		FGuid Palette;
		TArray<FGuid> PerimeterPalettes;
		FVector2D Center = FVector2D::ZeroVector;
		FVector2D Radii = FVector2D::ZeroVector;
		double Fill = 0.0;
		int32 CoreCount = 0;
		bool bContainsBand = false;

		FGuid PaletteAt(int32 InSegment) const
		{
			return PerimeterPalettes.IsEmpty() ? Palette : PerimeterPalettes[InSegment];
		}
	};

	FVector2D PerimeterDirection(double InSide, int32 InSideCount)
	{
		const double Angle = InSide * 2.0 * UE_DOUBLE_PI / InSideCount;
		return FVector2D(FMath::Cos(Angle), FMath::Sin(Angle));
	}

	double TracePerimeter(const FSlice& InSlice, const FVector2D& InDirection, bool bInInner)
	{
		FIntPoint Cell(FMath::FloorToInt(InSlice.Center.X), FMath::FloorToInt(InSlice.Center.Y));
		FIntPoint Step;
		FVector2D Crossing;
		FVector2D Interval;
		for (int32 Axis = 0; Axis < 2; ++Axis)
		{
			Step[Axis] = InDirection[Axis] >= 0.0 ? 1 : -1;
			if (FMath::Abs(InDirection[Axis]) <= UE_DOUBLE_SMALL_NUMBER)
			{
				Crossing[Axis] = Interval[Axis] = TNumericLimits<double>::Max();
			}
			else
			{
				const double Boundary = Cell[Axis] + (Step[Axis] > 0 ? 1.0 : 0.0);
				Crossing[Axis] = (Boundary - InSlice.Center[Axis]) / InDirection[Axis];
				Interval[Axis] = 1.0 / FMath::Abs(InDirection[Axis]);
			}
		}
		double Distance = 0.0;
		while (InSlice.Interior.Contains(Cell) || (!bInInner && InSlice.Cells.Contains(Cell)))
		{
			Distance = FMath::Min(Crossing.X, Crossing.Y);
			for (int32 Axis = 0; Axis < 2; ++Axis)
			{
				if (FMath::IsNearlyEqual(Crossing[Axis], Distance, UE_DOUBLE_KINDA_SMALL_NUMBER))
				{
					Cell[Axis] += Step[Axis];
					Crossing[Axis] += Interval[Axis];
				}
			}
		}
		return Distance;
	}

	TArray<FVector2D> FitPerimeter(const TArray<FSlice>& InSlices, TConstArrayView<int32> InSupported, int32 InSideCount, bool bInInner)
	{
		TArray<FVector2D> Perimeter;
		TArray<double> Distances;
		Distances.Reserve(InSupported.Num());
		for (int32 Side = 0; Side < InSideCount; ++Side)
		{
			const FVector2D Direction = PerimeterDirection(Side, InSideCount);
			Distances.Reset();
			for (const int32 Index : InSupported)
			{
				const FSlice& Slice = InSlices[Index];
				const FVector2D Ray = Direction * Slice.Radii;
				Distances.Add(TracePerimeter(Slice, Ray, bInInner));
			}
			Distances.Sort();
			const double Median = (Distances[(Distances.Num() - 1) / 2] + Distances[Distances.Num() / 2]) * 0.5;
			Perimeter.Add(Direction * Median);
		}
		return Perimeter;
	}

	bool MapPerimeterPalettes(FSlice& InOutSlice, const TArray<FIntPoint>& InBoundary, int32 InPaletteCount, int32 InSideCount)
	{
		// 材质沿截面周长投影。色线可以在折面的内部而不产生折角。
		TArray<FVector2D> Directions;
		Directions.Reserve(InBoundary.Num());
		for (const FIntPoint& Point : InBoundary)
		{
			Directions.Add(((FVector2D(Point) + FVector2D(0.5, 0.5) - InOutSlice.Center) / InOutSlice.Radii).GetSafeNormal());
		}
		TSet<FGuid> ProjectedPalettes;
		InOutSlice.PerimeterPalettes.Reserve(PerimeterSamples);
		for (int32 Sample = 0; Sample < PerimeterSamples; ++Sample)
		{
			const FVector2D Direction = PerimeterDirection((Sample + 0.5) * InSideCount / PerimeterSamples, InSideCount);
			double Best = -2.0;
			FGuid Palette;
			for (int32 Point = 0; Point < Directions.Num(); ++Point)
			{
				const double Agreement = FVector2D::DotProduct(Direction, Directions[Point]);
				const FGuid& Candidate = InOutSlice.Cells.FindChecked(InBoundary[Point])->Palette;
				if (Agreement > Best || (Agreement == Best && Candidate < Palette))
				{
					Best = Agreement;
					Palette = Candidate;
				}
			}
			InOutSlice.PerimeterPalettes.Add(Palette);
			ProjectedPalettes.Add(Palette);
		}
		return ProjectedPalettes.Num() == InPaletteCount;
	}

	bool IsSectionBand(const FVoxelAssetPart& InBand, const FBounds& InBounds, const TArray<FSlice>& InSlices,
		int32 InAxis, int32 InU, int32 InV)
	{
		if (InBand.Cells.IsEmpty())
		{
			return false;
		}
		const FBounds Bounds(InBand);
		const int64 Length = Bounds.Span(InAxis);
		if (Bounds.Min[InAxis] <= InBounds.Min[InAxis] || Bounds.Max[InAxis] >= InBounds.Max[InAxis] ||
			Length * 4 > InBounds.Span(InAxis) || InBand.Cells.Num() < 0.60 * double(Length) * Bounds.Span(InU) * Bounds.Span(InV))
		{
			return false;
		}
		for (const int32 Axis : {InU, InV})
		{
			if (int64(Bounds.Min[Axis]) < int64(InBounds.Min[Axis]) - 1 ||
				int64(Bounds.Max[Axis]) > int64(InBounds.Max[Axis]) + 1 || Bounds.Span(Axis) * 4 < InBounds.Span(Axis) * 3)
			{
				return false;
			}
		}
		int32 Overlap = 0;
		for (const FVoxelAssetCell& Cell : InBand.Cells)
		{
			const FIntVector& Position = Cell.Position;
			Overlap += InSlices[Position[InAxis] - InBounds.Min[InAxis]].Cells.Contains({Position[InU], Position[InV]});
		}
		return Overlap >= 0.20 * InBand.Cells.Num();
	}

	void CollectSlices(const FVoxelAssetPart& InPart, const FBounds& InBounds, int32 InAxis, int32 InU, int32 InV,
		TArray<FSlice>& InOutSlices, bool bInBand)
	{
		for (const FVoxelAssetCell& Cell : InPart.Cells)
		{
			const FIntVector& Position = Cell.Position;
			FSlice& Slice = InOutSlices[Position[InAxis] - InBounds.Min[InAxis]];
			Slice.Cells.Add({Position[InU], Position[InV]}, &Cell);
			Slice.bContainsBand |= bInBand;
			Slice.CoreCount += bInBand ? 0 : 1;
		}
	}

	int32 CountConnectedSection(const FSlice& InSlice, const FIntPoint& InStart)
	{
		TArray<FIntPoint> Queue = {InStart};
		TSet<FIntPoint> Visited = {InStart};
		for (int32 Index = 0; Index < Queue.Num(); ++Index)
		{
			const FIntPoint Cell = Queue[Index];
			for (const FIntPoint& Delta : Neighbors)
			{
				const FIntPoint Next = Cell + Delta;
				if (InSlice.Cells.Contains(Next) && !Visited.Contains(Next))
				{
					Visited.Add(Next);
					Queue.Add(Next);
				}
			}
		}
		return Visited.Num();
	}

	bool MeasureSlice(FSlice& InOutSlice, int32 InSideCount)
	{
		if (InOutSlice.Cells.IsEmpty())
		{
			return false;
		}
		const FIntPoint Origin = InOutSlice.Cells.CreateConstIterator().Key();
		FIntPoint Min(MAX_int32, MAX_int32);
		FIntPoint Max(MIN_int32, MIN_int32);
		FVector2D Sum = FVector2D::ZeroVector;
		FVector2D SquaredSum = FVector2D::ZeroVector;
		TMap<FGuid, int32> SurfaceColors;
		TArray<FIntPoint> Boundary;
		for (const TPair<FIntPoint, const FVoxelAssetCell*>& Entry : InOutSlice.Cells)
		{
			const FIntPoint Grid = Entry.Key - Origin;
			const FVector2D Point(Grid);
			Sum += Point;
			SquaredSum += Point * Point;
			Min.X = FMath::Min(Min.X, Grid.X);
			Min.Y = FMath::Min(Min.Y, Grid.Y);
			Max.X = FMath::Max(Max.X, Grid.X);
			Max.Y = FMath::Max(Max.Y, Grid.Y);
			for (const FIntPoint& Neighbor : Neighbors)
			{
				if (!InOutSlice.Cells.Contains(Entry.Key + Neighbor))
				{
					++SurfaceColors.FindOrAdd(Entry.Value->Palette);
					Boundary.Add(Entry.Key);
					break;
				}
			}
		}
		int32 DominantCount = 0;
		for (const TPair<FGuid, int32>& Color : SurfaceColors)
		{
			if (Color.Value > DominantCount || (Color.Value == DominantCount && Color.Key < InOutSlice.Palette))
			{
				DominantCount = Color.Value;
				InOutSlice.Palette = Color.Key;
			}
		}
		// 当厚色带填满原主体的稀疏截面时，以它的材质作为该层连续外壳。
		const bool bBandBridgesSparseCore = InOutSlice.bContainsBand && int64(InOutSlice.CoreCount) * 10 <= InOutSlice.Cells.Num() &&
			int64(DominantCount) * 100 >= int64(Boundary.Num()) * 92;
		double Count = InOutSlice.Cells.Num();
		const double BoundsArea = double(Max.X - Min.X + 1) * (Max.Y - Min.Y + 1);
		FVector2D Mean = Sum / Count;
		const FIntPoint CenterCell = Origin + FIntPoint(FMath::RoundToInt(Mean.X), FMath::RoundToInt(Mean.Y));
		const bool bSolidCenter = InOutSlice.Cells.Contains(CenterCell);
		// 分叉截面须保留各支的边界。实心轮廓容许至多两个离散的体素采样点。
		const int32 AllowedIsolated = bSolidCenter ? 2 : 0;
		if (!bBandBridgesSparseCore &&
			InOutSlice.Cells.Num() - CountConnectedSection(InOutSlice, bSolidCenter ? CenterCell : Origin) > AllowedIsolated)
		{
			return false;
		}
		if (!bSolidCenter)
		{
			if (BoundsArea > Count * 6.0)
			{
				return false;
			}
			// 空气连到截面外缘时是开口。封闭的内腔保留独立轮廓，绝不封成实心盖。
			TArray<FIntPoint> Queue = {CenterCell};
			InOutSlice.Interior.Add(CenterCell);
			for (int32 Index = 0; Index < Queue.Num(); ++Index)
			{
				const FIntPoint Cell = Queue[Index];
				const FIntPoint Local = Cell - Origin;
				if (Local.X <= Min.X || Local.X >= Max.X || Local.Y <= Min.Y || Local.Y >= Max.Y)
				{
					return false;
				}
				const FVector2D Point(Local);
				Sum += Point;
				SquaredSum += Point * Point;
				for (const FIntPoint& Delta : Neighbors)
				{
					const FIntPoint Next = Cell + Delta;
					if (!InOutSlice.Cells.Contains(Next) && !InOutSlice.Interior.Contains(Next))
					{
						InOutSlice.Interior.Add(Next);
						Queue.Add(Next);
					}
				}
			}
			Count += InOutSlice.Interior.Num();
			Mean = Sum / Count;
		}
		const FVector2D Variance = SquaredSum / Count - Mean * Mean;
		InOutSlice.Center = FVector2D(Origin) + Mean + FVector2D(0.5, 0.5);
		InOutSlice.Radii = 2.0 * FVector2D(FMath::Sqrt(FMath::Max(0.0, Variance.X) + 1.0 / 12.0),
			FMath::Sqrt(FMath::Max(0.0, Variance.Y) + 1.0 / 12.0));
		InOutSlice.Fill = Count / BoundsArea;
		return InOutSlice.Palette.IsValid() && (SurfaceColors.Num() == 1 || bBandBridgesSparseCore ||
			MapPerimeterPalettes(InOutSlice, Boundary, SurfaceColors.Num(), InSideCount));
	}

	TArray<FVector> FitSections(const TArray<FSlice>& InSlices)
	{
		TArray<FVector> Samples;
		Samples.Reserve(InSlices.Num());
		for (const FSlice& Slice : InSlices)
		{
			Samples.Emplace(Slice.Center.X, Slice.Center.Y, FMath::Sqrt(Slice.Radii.X * Slice.Radii.Y));
		}
		// 对真实的轮廓台阶分段拟合，保持裙边等外沿宽度，避免将薄的收边平均到数个截面。
		TArray<FVector> Sections;
		int32 Start = 0;
		int32 End = 1;
		const auto IsStep = [&Samples](int32 InIndex)
		{
			const double Left = Samples[InIndex - 1].Z;
			const double Right = Samples[InIndex].Z;
			return FMath::Abs(Left - Right) > FMath::Max(0.9, FMath::Max(Left, Right) * 0.20);
		};
		while (End < Samples.Num() && !IsStep(End))
		{
			++End;
		}
		Sections.Add(Samples[0]);
		for (int32 Level = 1; Level < Samples.Num(); ++Level)
		{
			if (Level == End)
			{
				Sections.Add(Samples[Level - 1].Z >= Samples[Level].Z ? Samples[Level - 1] : Samples[Level]);
				Start = End++;
				while (End < Samples.Num() && !IsStep(End))
				{
					++End;
				}
				continue;
			}
			FVector Sum = FVector::ZeroVector;
			double Total = 0;
			for (int32 Slice = FMath::Max(Level - 4, Start); Slice < FMath::Min(Level + 4, End); ++Slice)
			{
				const double Weight = 4.0 - FMath::Abs(Slice + 0.5 - Level);
				Sum += Samples[Slice] * Weight;
				Total += Weight;
			}
			Sections.Add(Sum / Total);
		}
		Sections.Add(Samples.Last());
		return Sections;
	}

	TArray<FVoxelAssetWeight> SampleWeights(const TArray<FSlice>& InSlices, int32 InLevel, const FVector2D& InPoint);

	void SelectSections(const TArray<FSlice>& InSlices, const TArray<FVector>& InSections, TArray<int32>& OutLevels)
	{
		TArray<TArray<FVoxelAssetWeight>> SectionWeights;
		SectionWeights.Reserve(InSections.Num());
		for (int32 Level = 0; Level < InSections.Num(); ++Level)
		{
			SectionWeights.Add(SampleWeights(InSlices, Level, FVector2D(InSections[Level].X, InSections[Level].Y)));
		}
		TBitArray<> Levels(false, InSections.Num());
		TArray<FIntPoint> Intervals;
		int32 Start = 0;
		Levels[0] = true;
		for (int32 Level = 1; Level <= InSlices.Num(); ++Level)
		{
			if (Level == InSlices.Num() || InSlices[Level - 1].Palette != InSlices[Level].Palette ||
				InSlices[Level - 1].PerimeterPalettes != InSlices[Level].PerimeterPalettes)
			{
				Levels[Level] = true;
				Intervals.Add({Start, Level});
				Start = Level;
			}
		}
		while (!Intervals.IsEmpty())
		{
			const FIntPoint Span = Intervals.Pop(EAllowShrinking::No);
			double MaxError = 1.0;
			int32 Split = INDEX_NONE;
			for (int32 Level = Span.X + 1; Level < Span.Y; ++Level)
			{
				const double Alpha = double(Level - Span.X) / (Span.Y - Span.X);
				const FVector Interpolated = FMath::Lerp(InSections[Span.X], InSections[Span.Y], Alpha);
				double Error = FVector::Dist(Interpolated, InSections[Level]) / SectionTolerance;
				TMap<FGuid, float> WeightError;
				const auto AddWeights = [&](int32 InIndex, float InScale)
				{
					for (const FVoxelAssetWeight& Weight : SectionWeights[InIndex])
					{
						WeightError.FindOrAdd(Weight.Bone) += InScale * Weight.Weight;
					}
				};
				AddWeights(Span.X, 1.0 - Alpha);
				AddWeights(Span.Y, Alpha);
				AddWeights(Level, -1.0f);
				for (const TPair<FGuid, float>& Weight : WeightError)
				{
					Error = FMath::Max(Error, double(FMath::Abs(Weight.Value) / WeightTolerance));
				}
				if (Error > MaxError)
				{
					MaxError = Error;
					Split = Level;
				}
			}
			if (Split != INDEX_NONE)
			{
				Levels[Split] = true;
				Intervals.Add({Span.X, Split});
				Intervals.Add({Split, Span.Y});
			}
		}
		for (int32 Level = 0; Level < Levels.Num(); ++Level)
		{
			if (Levels[Level])
			{
				OutLevels.Add(Level);
			}
		}
	}

	TArray<FVoxelAssetWeight> SampleWeights(const TArray<FSlice>& InSlices, int32 InLevel, const FVector2D& InPoint)
	{
		TMap<FGuid, float> Weights;
		for (int32 Slice = FMath::Max(InLevel - 1, 0); Slice < FMath::Min(InLevel + 1, InSlices.Num()); ++Slice)
		{
			for (const TPair<FIntPoint, const FVoxelAssetCell*>& Cell : InSlices[Slice].Cells)
			{
				const double Distance = FVector2D::DistSquared(InPoint, FVector2D(Cell.Key) + FVector2D(0.5, 0.5));
				const float Influence = 1.0 / FMath::Square(0.5 + Distance);
				for (const FVoxelAssetWeight& Weight : Cell.Value->Weights)
				{
					Weights.FindOrAdd(Weight.Bone) += Influence * Weight.Weight;
				}
			}
		}
		TArray<FVoxelAssetWeight> Result;
		for (const TPair<FGuid, float>& Weight : Weights)
		{
			Result.Add({Weight.Key, Weight.Value});
		}
		Result.Sort([](const FVoxelAssetWeight& Left, const FVoxelAssetWeight& Right)
		{
			return Left.Weight == Right.Weight ? Left.Bone < Right.Bone : Left.Weight > Right.Weight;
		});
		Result.SetNum(FMath::Min(Result.Num(), 4));
		float Total = 0;
		for (const FVoxelAssetWeight& Weight : Result)
		{
			Total += Weight.Weight;
		}
		for (FVoxelAssetWeight& Weight : Result)
		{
			Weight.Weight = Total > 0.0f ? Weight.Weight / Total : 0.0f;
		}
		return Result;
	}
}

bool FVoxelAssetLoft::Fit(const FVoxelAssetPart& InPart, TConstArrayView<const FVoxelAssetPart*> InParts,
	const TSet<const FVoxelAssetPart*>& InUsedParts, FVoxelAssetLoft& OutLoft)
{
	using namespace VoxelAssetLoftPrivate;
	if (InUsedParts.Contains(&InPart) || InPart.Cells.IsEmpty())
	{
		return false;
	}
	const FBounds Bounds(InPart);
	int32 Axis = 0;
	for (int32 Other = 1; Other < 3; ++Other)
	{
		if (Bounds.Span(Other) > Bounds.Span(Axis))
		{
			Axis = Other;
		}
	}
	const int32 Major = Axis;
	if (Bounds.Span(Major) < 2 * FMath::Max(Bounds.Span((Major + 1) % 3), Bounds.Span((Major + 2) % 3)))
	{
		int32 SectionsAxis = Major;
		for (int32 Other = 0; Other < 3; ++Other)
		{
			if (Bounds.Span(Other) < Bounds.Span(SectionsAxis))
			{
				SectionsAxis = Other;
			}
		}
		const int64 Thickness = Bounds.Span(SectionsAxis);
		const int64 Breadth = FMath::Min(Bounds.Span((SectionsAxis + 1) % 3), Bounds.Span((SectionsAxis + 2) % 3));
		if (Breadth < 14 || Thickness * 2 < Breadth || Thickness * 4 > Breadth * 3)
		{
			return false;
		}
		Axis = SectionsAxis;
	}
	const int32 U = (Axis + 1) % 3;
	const int32 V = (Axis + 2) % 3;
	const int64 Length = Bounds.Span(Axis);
	const int64 Breadth = FMath::Min(Bounds.Span(U), Bounds.Span(V));
	if (Breadth < 4 || Length > InPart.Cells.Num())
	{
		return false;
	}
	TArray<FSlice> Slices;
	Slices.SetNum(static_cast<int32>(Length));
	CollectSlices(InPart, Bounds, Axis, U, V, Slices, false);
	TSet<const FVoxelAssetPart*> Parts;
	Parts.Add(&InPart);
	for (const FVoxelAssetPart* Band : InParts)
	{
		if (Band != &InPart && !InUsedParts.Contains(Band) && IsSectionBand(*Band, Bounds, Slices, Axis, U, V))
		{
			CollectSlices(*Band, Bounds, Axis, U, V, Slices, true);
			Parts.Add(Band);
		}
	}
	const int32 SideCount = Breadth >= 8 ? 16 : 8;
	const int32 SamplesPerSide = PerimeterSamples / SideCount;
	TArray<int32> Supported;
	double AspectSum = 0;
	bool bHollow = false;
	for (int32 Index = 0; Index < Slices.Num(); ++Index)
	{
		FSlice& Slice = Slices[Index];
		if (!MeasureSlice(Slice, SideCount))
		{
			return false;
		}
		if (Index == 0)
		{
			bHollow = !Slice.Interior.IsEmpty();
		}
		if (bHollow == Slice.Interior.IsEmpty() || (bHollow && !Slice.PerimeterPalettes.IsEmpty()))
		{
			return false;
		}
		if (Slice.Fill >= 0.60 && FMath::Min(Slice.Radii.X, Slice.Radii.Y) >= 1.5)
		{
			Supported.Add(Index);
			AspectSum += Slice.Radii.X / Slice.Radii.Y;
		}
	}
	if (Supported.Num() * 5 < Length * 4 || !Slices[0].PerimeterPalettes.IsEmpty() || !Slices.Last().PerimeterPalettes.IsEmpty())
	{
		return false;
	}
	// 用实际体素边界确定共有轮廓。相邻截面对应边平行，保持侧面共面。
	const double Aspect = FMath::Sqrt(AspectSum / Supported.Num());
	const FVector2D Scale(Aspect, 1.0 / Aspect);
	const TArray<FVector2D> Perimeter = FitPerimeter(Slices, Supported, SideCount, false);
	const TArray<FVector2D> Inside = bHollow ? FitPerimeter(Slices, Supported, SideCount, true) : TArray<FVector2D>();
	const TArray<FVector> Sections = FitSections(Slices);
	TArray<int32> Levels;
	SelectSections(Slices, Sections, Levels);
	TArray<int32, TInlineAllocator<PerimeterSamples>> Segments;
	for (int32 Segment = 0; Segment < PerimeterSamples; ++Segment)
	{
		if (Segment % SamplesPerSide == 0 || Slices.ContainsByPredicate([Segment](const FSlice& Slice)
		{
			return Slice.PaletteAt(Segment) != Slice.PaletteAt(Segment - 1);
		}))
		{
			Segments.Add(Segment);
		}
	}
	const int32 RingSize = Segments.Num();
	const int32 RingStride = RingSize * (bHollow ? 2 : 1);
	FVoxelAssetLoft Loft;
	for (int32 Level = 0; Level < Slices.Num(); ++Level)
	{
		for (const TPair<FIntPoint, const FVoxelAssetCell*>& Cell : Slices[Level].Cells)
		{
			for (const FIntPoint& Neighbor : Neighbors)
			{
				Loft.ExposedFaces += !Slices[Level].Cells.Contains(Cell.Key + Neighbor);
			}
			Loft.ExposedFaces += Level == 0 || !Slices[Level - 1].Cells.Contains(Cell.Key);
			Loft.ExposedFaces += Level == Slices.Num() - 1 || !Slices[Level + 1].Cells.Contains(Cell.Key);
		}
	}
	for (const int32 Level : Levels)
	{
		const FVector& Section = Sections[Level];
		const FVector2D Center(Section.X, Section.Y);
		for (int32 Loop = 0; Loop < (bHollow ? 2 : 1); ++Loop)
		{
			const TArray<FVector2D>& Shape = Loop == 0 ? Perimeter : Inside;
			for (const int32 Segment : Segments)
			{
				const int32 Side = Segment / SamplesPerSide;
				const double Alpha = double(Segment % SamplesPerSide) / SamplesPerSide;
				const FVector2D Radial = FMath::Lerp(Shape[Side], Shape[(Side + 1) % SideCount], Alpha);
				const FVector2D Point = Center + Radial * Scale * Section.Z;
				FVector Position;
				Position[Axis] = Bounds.Min[Axis] + Level;
				Position[U] = Point.X;
				Position[V] = Point.Y;
				Loft.Vertices.Add({Position, SampleWeights(Slices, Level, Point)});
			}
		}
	}
	for (int32 Ring = 1; Ring < Levels.Num(); ++Ring)
	{
		const int32 Lower = (Ring - 1) * RingStride;
		const int32 Upper = Ring * RingStride;
		for (int32 Segment = 0; Segment < RingSize; ++Segment)
		{
			const int32 Next = (Segment + 1) % RingSize;
			const FGuid Palette = Slices[Levels[Ring - 1]].PaletteAt(Segments[Segment]);
			Loft.Faces.Add({Palette,
				{Lower + Segment, Lower + Next, Upper + Next, Upper + Segment}});
			if (bHollow)
			{
				Loft.Faces.Add({Palette, {Lower + RingSize + Next, Lower + RingSize + Segment,
					Upper + RingSize + Segment, Upper + RingSize + Next}});
			}
		}
	}
	for (const int32 Level : {0, Slices.Num()})
	{
		const bool bTop = Level != 0;
		const int32 Ring = bTop ? (Levels.Num() - 1) * RingStride : 0;
		const FGuid& Palette = bTop ? Slices.Last().Palette : Slices[0].Palette;
		if (bHollow)
		{
			for (int32 Segment = 0; Segment < RingSize; ++Segment)
			{
				const int32 From = Ring + Segment;
				const int32 To = Ring + (Segment + 1) % RingSize;
				Loft.Faces.Add({Palette, {From, bTop ? To : From + RingSize, To + RingSize, bTop ? From + RingSize : To}});
			}
			continue;
		}
		const FVector2D Center(Sections[Level].X, Sections[Level].Y);
		FVector Position;
		Position[Axis] = Bounds.Min[Axis] + Level;
		Position[U] = Center.X;
		Position[V] = Center.Y;
		const int32 Hub = Loft.Vertices.Add({Position, SampleWeights(Slices, Level, Center)});
		for (int32 Segment = 0; Segment < RingSize; ++Segment)
		{
			const int32 From = Ring + Segment;
			const int32 To = Ring + (Segment + 1) % RingSize;
			Loft.Faces.Add({Palette, {Hub, bTop ? From : To, bTop ? To : From, INDEX_NONE}});
		}
	}
	Loft.Parts = MoveTemp(Parts);
	OutLoft = MoveTemp(Loft);
	return true;
}
