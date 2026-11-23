#include "Voxel/Authoring/VoxelAssetMesh.h"

#include "CompGeom/Delaunay2.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "MeshRegionBoundaryLoops.h"
#include "MeshSimplification.h"
#include "ProjectionTargets.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetCuboids.h"
#include "Voxel/Authoring/VoxelAssetLoft.h"

namespace VoxelAssetMeshPrivate
{
	bool IsTransformValid(const FTransform& InTransform)
	{
		return !InTransform.ContainsNaN() && InTransform.GetRotation().IsNormalized() &&
			InTransform.GetScale3D().GetMin() > 0.001 && InTransform.GetScale3D().GetMax() < 1000.0 &&
			InTransform.GetTranslation().GetAbsMax() < 1000000.0;
	}

	FIntVector CubeCorner(int32 InIndex)
	{
		return FIntVector(InIndex & 1, (InIndex >> 1) & 1, (InIndex >> 2) & 1);
	}

	struct FSurfacePoint
	{
		FVector GridPosition;
		int32 Component = 0;
		TArray<FVoxelAssetWeight> Weights;
	};

	FSurfacePoint MakeSurfacePoint(const FIntVector& InGridPoint, const FVoxelAssetCell& InCell,
		const TMap<FIntVector, const FVoxelAssetCell*>& InOccupied, bool bInSmoothWeights)
	{
		const FIntVector Min = InGridPoint - FIntVector(1);
		const FVoxelAssetCell* Corners[8];
		int32 OccupiedMask = 0;
		for (int32 Index = 0; Index < 8; ++Index)
		{
			Corners[Index] = InOccupied.FindRef(Min + CubeCorner(Index));
			if (Corners[Index])
			{
				OccupiedMask |= 1 << Index;
			}
		}

		// 同一网格角点只合并面相邻的体素，避免仅角点或棱边相接的部件被拉到一起。
		const FIntVector SeedCorner = InCell.Position - Min;
		int32 Component = 1 << (SeedCorner.X + 2 * SeedCorner.Y + 4 * SeedCorner.Z);
		int32 Pending = Component;
		while (Pending)
		{
			const int32 Corner = FMath::CountTrailingZeros(static_cast<uint32>(Pending));
			Pending &= ~(1 << Corner);
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				const int32 Neighbor = 1 << (Corner ^ (1 << Axis));
				const int32 NewCorner = Neighbor & OccupiedMask & ~Component;
				Component |= NewCorner;
				Pending |= NewCorner;
			}
		}

		FVector OffsetSum = FVector::ZeroVector;
		int32 Crossings = 0;
		int32 OccupiedCorners = 0;
		TMap<FGuid, float> Influences;
		for (int32 Index = 0; Index < 8; ++Index)
		{
			if (!(Component & (1 << Index)))
			{
				continue;
			}
			++OccupiedCorners;
			const FIntVector Corner = CubeCorner(Index);
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				if (!(OccupiedMask & (1 << (Index ^ (1 << Axis)))))
				{
					FVector Offset = FVector(Corner) - FVector(0.5);
					Offset[Axis] = 0.0;
					OffsetSum += Offset;
					++Crossings;
				}
			}
			if (bInSmoothWeights && !InCell.Weights.IsEmpty())
			{
				for (const FVoxelAssetWeight& Weight : Corners[Index]->Weights)
				{
					Influences.FindOrAdd(Weight.Bone) += Weight.Weight;
				}
			}
		}

		// 以体素边界的交点建立局部斜面，薄小细节保留更多原始厚度。
		FSurfacePoint Point;
		const double BoundaryOffsetScale = OccupiedCorners <= 2 ? 0.40 : 0.75;
		Point.GridPosition = FVector(InGridPoint) + OffsetSum * (BoundaryOffsetScale / Crossings);
		Point.Component = Component;
		if (Influences.IsEmpty())
		{
			Point.Weights = InCell.Weights;
			return Point;
		}
		for (const TPair<FGuid, float>& Influence : Influences)
		{
			Point.Weights.Add({Influence.Key, Influence.Value});
		}
		Point.Weights.Sort([](const FVoxelAssetWeight& Left, const FVoxelAssetWeight& Right)
		{
			return Left.Weight == Right.Weight ? Left.Bone < Right.Bone : Left.Weight > Right.Weight;
		});
		Point.Weights.SetNum(FMath::Min(4, Point.Weights.Num()));
		float Total = 0.0f;
		for (const FVoxelAssetWeight& Weight : Point.Weights)
		{
			Total += Weight.Weight;
		}
		for (FVoxelAssetWeight& Weight : Point.Weights)
		{
			Weight.Weight /= Total;
		}
		return Point;
	}

	struct FSurfaceVertex
	{
		FVector Position;
		TArray<FVoxelAssetWeight> Weights;
		bool bFitSurface;
		bool bKeepPosition = false;
	};

	struct FSurfaceFace
	{
		int32 Section;
		int32 Vertices[4];
	};

	struct FRenderShell
	{
		FTransform Transform;
		double CellSize;
		bool bSmoothWeights;
		bool bWeighted;
		bool bLowPoly;
		bool bAllowsLoft;
		bool bAllowsJoining;
		TArray<const FVoxelAssetPart*> Parts;
	};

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

	bool HasFaceNeighbor(const FIntVector& InPosition, const TMap<FIntVector, const FVoxelAssetCell*>& InOccupied)
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			FIntVector Offset = FIntVector::ZeroValue;
			Offset[Axis] = 1;
			if (InOccupied.Contains(InPosition - Offset) || InOccupied.Contains(InPosition + Offset))
			{
				return true;
			}
		}
		return false;
	}

	bool HasSolidBacking(const FVoxelAssetCell& InCell, const TMap<FIntVector, const FVoxelAssetCell*>& InOccupied)
	{
		// 有实心邻域的表面可以跨格拟合，一格厚的饰边保持更严格的几何限制。
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const FIntVector Min = InCell.Position - CubeCorner(Corner);
			bool bSolid = true;
			for (int32 Neighbor = 0; Neighbor < 8 && bSolid; ++Neighbor)
			{
				bSolid = InOccupied.Contains(Min + CubeCorner(Neighbor));
			}
			if (bSolid)
			{
				return true;
			}
		}
		return false;
	}

	void AddIsolatedCellFacets(const FVoxelAssetCell& InCell, int32 InSection,
		TArray<FSurfaceVertex>& OutVertices, TArray<FSurfaceFace>& OutFaces)
	{
		// 倒去独立体素的八个角。棱的中点保留体素原有外包尺寸，角面为独立三角形。
		int32 EdgeMidpoints[3][8];
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			for (int32 Corner = 0; Corner < 8; ++Corner)
			{
				if ((Corner & (1 << Axis)) == 0)
				{
					FVector Position = FVector(InCell.Position + CubeCorner(Corner));
					Position[Axis] += 0.5;
					const int32 Index = OutVertices.Add({Position, InCell.Weights, false, true});
					EdgeMidpoints[Axis][Corner] = Index;
					EdgeMidpoints[Axis][Corner | (1 << Axis)] = Index;
				}
			}
		}
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			for (int32 Side = 0; Side < 2; ++Side)
			{
				const int32 U = (Axis + (Side ? 1 : 2)) % 3;
				const int32 V = (Axis + (Side ? 2 : 1)) % 3;
				const int32 Corner = Side << Axis;
				OutFaces.Add({InSection, {
					EdgeMidpoints[U][Corner], EdgeMidpoints[V][Corner | (1 << U)],
					EdgeMidpoints[U][Corner | (1 << V)], EdgeMidpoints[V][Corner]}});
			}
		}
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			const int32 First = EdgeMidpoints[0][Corner];
			int32 Second = EdgeMidpoints[1][Corner];
			int32 Third = EdgeMidpoints[2][Corner];
			if (FMath::CountBits(static_cast<uint32>(Corner)) % 2 == 0)
			{
				Swap(Second, Third);
			}
			OutFaces.Add({InSection, {First, Second, Third, INDEX_NONE}});
		}
	}

	bool HasWeightTransition(const TArray<FVoxelAssetWeight>& InFrom, const TArray<FVoxelAssetWeight>& InTo)
	{
		for (const FVoxelAssetWeight& Weight : InFrom)
		{
			const FVoxelAssetWeight* Target = InTo.FindByPredicate([&Weight](const FVoxelAssetWeight& Entry)
			{
				return Entry.Bone == Weight.Bone;
			});
			if (FMath::Abs(Weight.Weight - (Target ? Target->Weight : 0.0f)) > 0.15f)
			{
				return true;
			}
		}
		return false;
	}

	struct FCellCenterField
	{
		explicit FCellCenterField(const TMap<FIntVector, const FVoxelAssetCell*>& InOccupied)
			: Occupied(InOccupied)
		{
		}

		double Sample(const FVector& InPosition, FVector& OutGradient)
		{
			const FVector CellSpace = InPosition - FVector(0.5);
			const FIntVector Base = FIntVector(FMath::FloorToInt(CellSpace.X), FMath::FloorToInt(CellSpace.Y), FMath::FloorToInt(CellSpace.Z));
			const FVector Fraction = CellSpace - FVector(Base);
			double Weights[3][4];
			double Derivatives[3][4];
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				SplineWeights(Fraction[Axis], Weights[Axis], Derivatives[Axis]);
			}
			double Value = 0.0;
			OutGradient = FVector::ZeroVector;
			for (int32 Z = 0; Z < 4; ++Z)
			{
				for (int32 Y = 0; Y < 4; ++Y)
				{
					for (int32 X = 0; X < 4; ++X)
					{
						const double Density = FilteredDensity(Base + FIntVector(X - 1, Y - 1, Z - 1));
						const double WX = Weights[0][X];
						const double WY = Weights[1][Y];
						const double WZ = Weights[2][Z];
						Value += Density * WX * WY * WZ;
						OutGradient += Density * FVector(Derivatives[0][X] * WY * WZ,
							WX * Derivatives[1][Y] * WZ, WX * WY * Derivatives[2][Z]);
					}
				}
			}
			return Value;
		}

	private:
		static void SplineWeights(double InT, double (&OutWeights)[4], double (&OutDerivatives)[4])
		{
			// 连续格心插值避免跨过体素采样边界时拟合方向突变。
			const double T2 = InT * InT;
			const double T3 = T2 * InT;
			const double U = 1.0 - InT;
			OutWeights[0] = U * U * U / 6.0;
			OutWeights[1] = (3.0 * T3 - 6.0 * T2 + 4.0) / 6.0;
			OutWeights[2] = (1.0 + 3.0 * InT + 3.0 * T2 - 3.0 * T3) / 6.0;
			OutWeights[3] = T3 / 6.0;
			OutDerivatives[0] = -U * U / 2.0;
			OutDerivatives[1] = 1.5 * T2 - 2.0 * InT;
			OutDerivatives[2] = 0.5 + InT - 1.5 * T2;
			OutDerivatives[3] = T2 / 2.0;
		}

		static FIntVector StencilOffset(int32 InIndex)
		{
			return FIntVector(InIndex % 3 - 1, InIndex / 3 % 3 - 1, InIndex / 9 - 1);
		}

		bool IsInExpandedSupport(const FIntVector& InPosition)
		{
			if (const bool* Cached = ExpandedSupport.Find(InPosition))
			{
				return *Cached;
			}
			bool bSolid = false;
			for (int32 Index = 0; Index < 27 && !bSolid; ++Index)
			{
				bSolid = Occupied.Contains(InPosition + StencilOffset(Index));
			}
			ExpandedSupport.Add(InPosition, bSolid);
			return bSolid;
		}

		bool HasOuterSupport(const FIntVector& InPosition)
		{
			if (Occupied.Contains(InPosition))
			{
				return true;
			}
			if (const bool* Cached = OuterSupport.Find(InPosition))
			{
				return *Cached;
			}
			// 两侧有体素但还能沿别的轴通行的间隙（如指缝）不能作为实体参与拟合。
			int32 EnclosedAxes = 0;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				FIntVector Step = FIntVector::ZeroValue;
				Step[Axis] = 1;
				EnclosedAxes += Occupied.Contains(InPosition - Step) && Occupied.Contains(InPosition + Step);
			}
			bool bSupported = EnclosedAxes >= 2;
			for (int32 Index = 0; Index < 27 && bSupported; ++Index)
			{
				bSupported = IsInExpandedSupport(InPosition + StencilOffset(Index));
			}
			OuterSupport.Add(InPosition, bSupported);
			return bSupported;
		}

		double FilteredDensity(const FIntVector& InPosition)
		{
			if (const double* Cached = Densities.Find(InPosition))
			{
				return *Cached;
			}
			constexpr int32 Weights[5] = {1, 4, 6, 4, 1};
			int32 Density = 0;
			for (int32 Z = -2; Z <= 2; ++Z)
			{
				for (int32 Y = -2; Y <= 2; ++Y)
				{
					for (int32 X = -2; X <= 2; ++X)
					{
						if (HasOuterSupport(InPosition + FIntVector(X, Y, Z)))
						{
							Density += Weights[X + 2] * Weights[Y + 2] * Weights[Z + 2];
						}
					}
				}
			}
			return Densities.Add(InPosition, Density / 4096.0);
		}

		const TMap<FIntVector, const FVoxelAssetCell*>& Occupied;
		TMap<FIntVector, bool> ExpandedSupport;
		TMap<FIntVector, bool> OuterSupport;
		TMap<FIntVector, double> Densities;
	};

	bool PreservesIncidentFaces(const UE::Geometry::FDynamicMesh3& InMesh, int32 InVertex, const FVector& InPosition,
		double InMinAreaFraction)
	{
		bool bPreservesFaces = true;
		InMesh.EnumerateVertexTriangles(InVertex, [&](int32 TriangleId)
		{
			const UE::Geometry::FIndex3i Triangle = InMesh.GetTriangle(TriangleId);
			FVector A, B, C;
			InMesh.GetTriVertices(TriangleId, A, B, C);
			const FVector Before = FVector::CrossProduct(B - A, C - A);
			const FVector AfterA = Triangle.A == InVertex ? InPosition : A;
			const FVector AfterB = Triangle.B == InVertex ? InPosition : B;
			const FVector AfterC = Triangle.C == InVertex ? InPosition : C;
			const FVector After = FVector::CrossProduct(AfterB - AfterA, AfterC - AfterA);
			const double Agreement = FVector::DotProduct(Before, After);
			bPreservesFaces &= Agreement >= Before.SizeSquared() * InMinAreaFraction;
		});
		return bPreservesFaces;
	}

	struct FPanelSample
	{
		FVector Position = FVector::ZeroVector;
		FVector Normal = FVector::ZeroVector;
	};

	FVector IntersectPanels(const FVector& InGuide, TConstArrayView<const FPanelSample*> InPanels)
	{
		const FPanelSample& First = *InPanels[0];
		const double FirstDistance = FVector::DotProduct(First.Position - InGuide, First.Normal);
		FVector Offset = First.Normal * FirstDistance;
		if (InPanels.Num() >= 2)
		{
			const FPanelSample& Second = *InPanels[1];
			const FVector Direction = FVector::CrossProduct(First.Normal, Second.Normal);
			if (Direction.SizeSquared() > 0.025)
			{
				const double SecondDistance = FVector::DotProduct(Second.Position - InGuide, Second.Normal);
				Offset += FVector::CrossProduct(Direction, First.Normal) *
					((SecondDistance - FVector::DotProduct(Offset, Second.Normal)) / Direction.SizeSquared());
				if (InPanels.Num() >= 3)
				{
					const FPanelSample& Third = *InPanels[2];
					const double Agreement = FVector::DotProduct(Direction, Third.Normal);
					if (FMath::Abs(Agreement) > 0.15)
					{
						Offset += Direction * (FVector::DotProduct(Third.Position - InGuide - Offset, Third.Normal) / Agreement);
					}
				}
			}
		}
		return InGuide + Offset;
	}

	void ReconstructSurfacePanels(UE::Geometry::FDynamicMesh3& InOutMesh, const TBitArray<>& InShapeFixedVertices,
		const TArray<FSurfaceVertex>& InVertices, const TArray<int32>& InVertexSources,
		const TMap<FIntVector, const FVoxelAssetCell*>& InOccupied, const TAtomic<bool>* InCancel,
		TArray<FPanelSample>& OutPanels, TArray<int32>& OutLabels)
	{
		using namespace UE::Geometry;
		constexpr double PanelNormalAgreement = 0.89;
		constexpr double PanelDistanceTolerance = 0.78;
		constexpr double InsetDistanceTolerance = 0.42;
		constexpr double MaxOffset = 0.95;
		FCellCenterField Field(InOccupied);
		TArray<FPanelSample> Guides;
		Guides.SetNum(InOutMesh.MaxVertexID());
		for (const int32 Vertex : InOutMesh.VertexIndicesItr())
		{
			if (InCancel && InCancel->Load())
			{
				return;
			}
			FPanelSample& Guide = Guides[Vertex];
			Guide.Position = InOutMesh.GetVertex(Vertex);
			if (InShapeFixedVertices[Vertex])
			{
				continue;
			}
			FVector Outward = FVector::ZeroVector;
			InOutMesh.EnumerateVertexTriangles(Vertex, [&](int32 TriangleId)
			{
				FVector A, B, C;
				InOutMesh.GetTriVertices(TriangleId, A, B, C);
				Outward += FVector::CrossProduct(B - A, C - A);
			});
			if (!InVertices[InVertexSources[Vertex]].bFitSurface)
			{
				// 大片薄壳也能拟合平面。薄片没有体积支撑，只用原始表面作为取样。
				Guide.Normal = Outward.GetSafeNormal();
				continue;
			}
			FVector Gradient;
			const double Density = Field.Sample(Guide.Position, Gradient);
			const double GradientMagnitude = Gradient.Size();
			if (GradientMagnitude > UE_DOUBLE_SMALL_NUMBER && FVector::DotProduct(Gradient, Outward) < 0.0)
			{
				Guide.Normal = -Gradient / GradientMagnitude;
				Guide.Position += Guide.Normal * FMath::Clamp((Density - 0.5) / GradientMagnitude, -0.4, 0.65);
			}
		}

		// 用连通外壳的一环邻域估计大面的走向。薄边和明显折角不参与跨面取样。
		TArray<FVector> SupportedNormals;
		SupportedNormals.SetNumUninitialized(InOutMesh.MaxVertexID());
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			for (const int32 Vertex : InOutMesh.VertexIndicesItr())
			{
				const FPanelSample& Guide = Guides[Vertex];
				FVector Sum = Guide.Normal;
				if (!Guide.Normal.IsNearlyZero())
				{
					for (const int32 Neighbor : InOutMesh.VtxVerticesItr(Vertex))
					{
						const FPanelSample& Other = Guides[Neighbor];
						const double Agreement = FVector::DotProduct(Guide.Normal, Other.Normal);
						if (Agreement > 0.78)
						{
							const double Distance = FVector::DistSquared(Guide.Position, Other.Position);
							Sum += Other.Normal * (FMath::Square(Agreement) / (1.0 + Distance));
						}
					}
				}
				SupportedNormals[Vertex] = Sum.GetSafeNormal();
			}
			for (const int32 Vertex : InOutMesh.VertexIndicesItr())
			{
				Guides[Vertex].Normal = SupportedNormals[Vertex];
			}
			if (InCancel && InCancel->Load())
			{
				return;
			}
		}

		TArray<FPanelSample> TriangleSamples;
		TriangleSamples.SetNum(InOutMesh.MaxTriangleID());
		TArray<double> Areas;
		Areas.SetNumZeroed(InOutMesh.MaxTriangleID());
		TMap<int32, double> SectionAreas;
		TArray<int32> Seeds;
		for (const int32 Triangle : InOutMesh.TriangleIndicesItr())
		{
			const FIndex3i T = InOutMesh.GetTriangle(Triangle);
			const FPanelSample& A = Guides[T.A];
			const FPanelSample& B = Guides[T.B];
			const FPanelSample& C = Guides[T.C];
			if (A.Normal.IsNearlyZero() || B.Normal.IsNearlyZero() || C.Normal.IsNearlyZero())
			{
				continue;
			}
			const FVector Normal = (A.Normal + B.Normal + C.Normal).GetSafeNormal();
			if (FMath::Min3(FVector::DotProduct(Normal, A.Normal), FVector::DotProduct(Normal, B.Normal),
				FVector::DotProduct(Normal, C.Normal)) < PanelNormalAgreement)
			{
				continue;
			}
			TriangleSamples[Triangle] = {(A.Position + B.Position + C.Position) / 3.0, Normal};
			Areas[Triangle] = 0.5 * FVector::CrossProduct(B.Position - A.Position, C.Position - A.Position).Size();
			SectionAreas.FindOrAdd(InOutMesh.GetTriangleGroup(Triangle)) += Areas[Triangle];
			Seeds.Add(Triangle);
		}
		// 优先从面积大的主材质出发，嵌入的颜色只服从平面，不驱动它的方向。
		TArray<double> SeedSupport;
		SeedSupport.SetNumZeroed(InOutMesh.MaxTriangleID());
		for (const int32 Seed : Seeds)
		{
			const FIndex3i Neighbors = InOutMesh.GetTriNeighbourTris(Seed);
			SeedSupport[Seed] = Areas[Seed];
			for (int32 Edge = 0; Edge < 3; ++Edge)
			{
				const int32 Neighbor = Neighbors[Edge];
				if (Neighbor != INDEX_NONE && InOutMesh.GetTriangleGroup(Neighbor) == InOutMesh.GetTriangleGroup(Seed) &&
					FVector::DotProduct(TriangleSamples[Seed].Normal, TriangleSamples[Neighbor].Normal) >= PanelNormalAgreement)
				{
					SeedSupport[Seed] += Areas[Neighbor];
				}
			}
		}
		Seeds.Sort([&SeedSupport, &SectionAreas, &InOutMesh](int32 Left, int32 Right)
		{
			const double LeftSection = SectionAreas.FindChecked(InOutMesh.GetTriangleGroup(Left));
			const double RightSection = SectionAreas.FindChecked(InOutMesh.GetTriangleGroup(Right));
			if (LeftSection != RightSection)
			{
				return LeftSection > RightSection;
			}
			return SeedSupport[Left] == SeedSupport[Right] ? Left < Right : SeedSupport[Left] > SeedSupport[Right];
		});

		TArray<int32>& Labels = OutLabels;
		Labels.Init(INDEX_NONE, InOutMesh.MaxTriangleID());
		TArray<FPanelSample>& Panels = OutPanels;
		TBitArray<> RejectedSeeds(false, InOutMesh.MaxTriangleID());
		TArray<int32> Region;
		for (const int32 Seed : Seeds)
		{
			if (InCancel && InCancel->Load())
			{
				return;
			}
			if (Labels[Seed] != INDEX_NONE || RejectedSeeds[Seed])
			{
				continue;
			}
			const FPanelSample& Start = TriangleSamples[Seed];
			const int32 BaseSection = InOutMesh.GetTriangleGroup(Seed);
			const int32 Label = Panels.Num();
			Labels[Seed] = Label;
			Region.Reset();
			Region.Add(Seed);
			FVector NormalSum = FVector::ZeroVector;
			FVector PositionSum = FVector::ZeroVector;
			double BaseArea = 0.0;
			double InsetArea = 0.0;
			for (int32 Index = 0; Index < Region.Num(); ++Index)
			{
				const int32 Triangle = Region[Index];
				const double Weight = Areas[Triangle];
				const bool bBase = InOutMesh.GetTriangleGroup(Triangle) == BaseSection;
				if (bBase)
				{
					NormalSum += TriangleSamples[Triangle].Normal * Weight;
					PositionSum += (TriangleSamples[Triangle].Position - Start.Position) * Weight;
					BaseArea += Weight;
				}
				else
				{
					InsetArea += Weight;
				}
				const FIndex3i Neighbors = InOutMesh.GetTriNeighbourTris(Triangle);
				for (int32 Edge = 0; Edge < 3; ++Edge)
				{
					const int32 Neighbor = Neighbors[Edge];
					if (Neighbor == INDEX_NONE || Labels[Neighbor] != INDEX_NONE ||
						FVector::DotProduct(TriangleSamples[Neighbor].Normal, Start.Normal) < PanelNormalAgreement)
					{
						continue;
					}
					const FIndex3i N = InOutMesh.GetTriangle(Neighbor);
					const double A = FMath::Abs(FVector::DotProduct(Guides[N.A].Position - Start.Position, Start.Normal));
					const double B = FMath::Abs(FVector::DotProduct(Guides[N.B].Position - Start.Position, Start.Normal));
					const double C = FMath::Abs(FVector::DotProduct(Guides[N.C].Position - Start.Position, Start.Normal));
					const bool bSameSection = InOutMesh.GetTriangleGroup(Neighbor) == BaseSection;
					if (FMath::Max3(A, B, C) <= (bSameSection ? PanelDistanceTolerance : InsetDistanceTolerance))
					{
						Labels[Neighbor] = Label;
						Region.Add(Neighbor);
					}
				}
			}
			if (BaseArea >= 3.0 && BaseArea >= InsetArea * 1.5)
			{
				Panels.Add({Start.Position + PositionSum / BaseArea, NormalSum.GetSafeNormal()});
			}
			else
			{
				for (const int32 Triangle : Region)
				{
					RejectedSeeds[Triangle] = InOutMesh.GetTriangleGroup(Triangle) == BaseSection;
					Labels[Triangle] = INDEX_NONE;
				}
			}
		}

		// 相交面共享折线。材质分界留在网格上，但不参与拟合分区。
		for (const int32 Vertex : InOutMesh.VertexIndicesItr())
		{
			const FPanelSample& Guide = Guides[Vertex];
			if (Guide.Normal.IsNearlyZero())
			{
				continue;
			}
			TArray<int32, TInlineAllocator<8>> Adjacent;
			InOutMesh.EnumerateVertexTriangles(Vertex, [&](int32 Triangle)
			{
				if (Labels[Triangle] >= 0)
				{
					Adjacent.AddUnique(Labels[Triangle]);
				}
			});
			Adjacent.Sort([&Panels, &Guide](int32 Left, int32 Right)
			{
				return FMath::Abs(FVector::DotProduct(Panels[Left].Position - Guide.Position, Panels[Left].Normal)) <
					FMath::Abs(FVector::DotProduct(Panels[Right].Position - Guide.Position, Panels[Right].Normal));
			});
			TArray<const FPanelSample*, TInlineAllocator<3>> Distinct;
			for (const int32 Label : Adjacent)
			{
				const FPanelSample& Panel = Panels[Label];
				if (!Distinct.ContainsByPredicate([&Panel](const FPanelSample* Other)
				{
					return FVector::DotProduct(Panel.Normal, Other->Normal) > 0.97;
				}))
				{
					Distinct.Add(&Panel);
					if (Distinct.Num() == 3)
					{
						break;
					}
				}
			}
			const FVector Original = InOutMesh.GetVertex(Vertex);
			const bool bVolume = InVertices[InVertexSources[Vertex]].bFitSurface;
			const FVector Fitted = Distinct.IsEmpty() ? Guide.Position : IntersectPanels(Guide.Position, Distinct);
			const FVector Candidate = Original + (Fitted - Original).GetClampedToMaxSize(bVolume ? MaxOffset : 0.22);
			const double MinArea = Distinct.IsEmpty() ? 0.25 : 0.08;
			if (Candidate != Original && PreservesIncidentFaces(InOutMesh, Vertex, Candidate, MinArea))
			{
				InOutMesh.SetVertex(Vertex, Candidate);
			}
		}
	}

	struct FPanelPatch
	{
		TArray<UE::Geometry::FIndex3i> Triangles;
		FVector Normal;
		int32 Section;
	};

	void CollectPanelPatches(const UE::Geometry::FDynamicMesh3& InMesh, const TArray<FPanelSample>& InPanels,
		const TArray<int32>& InLabels, const TArray<FSurfaceVertex>& InVertices, const TArray<int32>& InVertexSources,
		const TAtomic<bool>* InCancel, TBitArray<>& OutReplaced, TArray<FPanelPatch>& OutPatches)
	{
		using namespace UE::Geometry;
		constexpr double PlaneTolerance = 0.38;
		TArray<int32> Eligible;
		Eligible.Init(INDEX_NONE, InMesh.MaxTriangleID());
		for (const int32 Triangle : InMesh.TriangleIndicesItr())
		{
			if (!InLabels.IsValidIndex(Triangle) || !InPanels.IsValidIndex(InLabels[Triangle]))
			{
				continue;
			}
			const FPanelSample& Panel = InPanels[InLabels[Triangle]];
			FVector A, B, C;
			InMesh.GetTriVertices(Triangle, A, B, C);
			const double DepthA = FMath::Abs(FVector::DotProduct(A - Panel.Position, Panel.Normal));
			const double DepthB = FMath::Abs(FVector::DotProduct(B - Panel.Position, Panel.Normal));
			const double DepthC = FMath::Abs(FVector::DotProduct(C - Panel.Position, Panel.Normal));
			const FVector Normal = FVector::CrossProduct(B - A, C - A).GetSafeNormal();
			if (FMath::Max3(DepthA, DepthB, DepthC) <= PlaneTolerance && FVector::DotProduct(Normal, Panel.Normal) >= 0.75)
			{
				Eligible[Triangle] = InLabels[Triangle];
			}
		}
		TArray<int32> Region;
		for (const int32 Seed : InMesh.TriangleIndicesItr())
		{
			if (InCancel && InCancel->Load())
			{
				return;
			}
			const int32 Label = Eligible[Seed];
			if (Label == INDEX_NONE)
			{
				continue;
			}
			const int32 Section = InMesh.GetTriangleGroup(Seed);
			Region.Reset();
			Region.Add(Seed);
			Eligible[Seed] = INDEX_NONE;
			for (int32 Index = 0; Index < Region.Num(); ++Index)
			{
				const FIndex3i Neighbors = InMesh.GetTriNeighbourTris(Region[Index]);
				for (int32 Edge = 0; Edge < 3; ++Edge)
				{
					const int32 Neighbor = Neighbors[Edge];
					if (Neighbor != INDEX_NONE && Eligible[Neighbor] == Label && InMesh.GetTriangleGroup(Neighbor) == Section)
					{
						Eligible[Neighbor] = INDEX_NONE;
						Region.Add(Neighbor);
					}
				}
			}
			if (Region.Num() < 8)
			{
				continue;
			}
			const FMeshRegionBoundaryLoops Boundary(&InMesh, Region);
			if (Boundary.bFailed || Boundary.Num() == 0)
			{
				continue;
			}
			const FPanelSample& Panel = InPanels[Label];
			FVector U, V;
			Panel.Normal.FindBestAxisVectors(U, V);
			if (FVector::DotProduct(FVector::CrossProduct(U, V), Panel.Normal) < 0.0)
			{
				Swap(U, V);
			}
			const auto Project = [&](int32 Vertex)
			{
				const FVector Delta = InMesh.GetVertex(Vertex) - Panel.Position;
				return FVector2D(FVector::DotProduct(Delta, U), FVector::DotProduct(Delta, V));
			};
			TArray<FVector2D> Points;
			TArray<int32> Vertices;
			TArray<FIndex2i> Edges;
			TSet<int32> BoundaryVertices;
			for (const FEdgeLoop& Loop : Boundary.GetLoops())
			{
				const int32 Start = Points.Num();
				for (int32 Index = 0; Index < Loop.Vertices.Num(); ++Index)
				{
					const int32 Vertex = Loop.Vertices[Index];
					Points.Add(Project(Vertex));
					Vertices.Add(Vertex);
					Edges.Add({Start + Index, Start + (Index + 1) % Loop.Vertices.Num()});
					BoundaryVertices.Add(Vertex);
				}
			}
			// 轮廓及关键蒙皮采样点仍作为约束。图案边缘由材质区域自身的轮廓保留。
			TSet<int32> InteriorVertices;
			double OriginalArea = 0.0;
			for (const int32 Triangle : Region)
			{
				const FIndex3i T = InMesh.GetTriangle(Triangle);
				OriginalArea += FVector2D::CrossProduct(Project(T.B) - Project(T.A), Project(T.C) - Project(T.A));
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					const int32 Vertex = T[Corner];
					if (BoundaryVertices.Contains(Vertex) || InteriorVertices.Contains(Vertex))
					{
						continue;
					}
					const TArray<FVoxelAssetWeight>& Weights = InVertices[InVertexSources[Vertex]].Weights;
					const TArray<FVoxelAssetWeight>& Around = InVertices[InVertexSources[Vertices[0]]].Weights;
					if (HasWeightTransition(Weights, Around) || HasWeightTransition(Around, Weights))
					{
						InteriorVertices.Add(Vertex);
						Points.Add(Project(Vertex));
						Vertices.Add(Vertex);
					}
				}
			}
			FDelaunay2 Triangulation;
			TArray<FIndex3i> Faces;
			if (!Triangulation.Triangulate(Points, Edges) || !Triangulation.HasEdges(Edges) ||
				!Triangulation.GetFilledTriangles(Faces, Edges, FDelaunay2::EFillMode::NonZeroWinding) || Faces.IsEmpty() ||
				Faces.Num() >= Region.Num())
			{
				continue;
			}
			double RebuiltArea = 0.0;
			for (FIndex3i& Face : Faces)
			{
				const double Area = FVector2D::CrossProduct(Points[Face.B] - Points[Face.A], Points[Face.C] - Points[Face.A]);
				RebuiltArea += FMath::Abs(Area);
				Face = Area > 0.0 ? FIndex3i(Vertices[Face.A], Vertices[Face.B], Vertices[Face.C]) :
					FIndex3i(Vertices[Face.A], Vertices[Face.C], Vertices[Face.B]);
			}
			if (!FMath::IsNearlyEqual(OriginalArea, RebuiltArea, FMath::Max(0.001, OriginalArea * 0.002)))
			{
				continue;
			}
			for (const int32 Triangle : Region)
			{
				OutReplaced[Triangle] = true;
			}
			OutPatches.Add({MoveTemp(Faces), Panel.Normal, Section});
		}
	}

	bool AppendFacetedSurface(const TArray<FSurfaceVertex>& InVertices, const TArray<FSurfaceFace>& InFaces,
		const FTransform& InTransform, double InCellSize, bool bInSimplify,
		const TMap<FGuid, const FVoxelAssetPalette*>& InPalette, const TMap<FIntVector, const FVoxelAssetCell*>& InOccupied,
		const TAtomic<bool>* InCancel,
		FVoxelAssetMeshResult& InOutMesh, FString& OutError)
	{
		using namespace UE::Geometry;
		if (InFaces.IsEmpty())
		{
			return true;
		}
		FDynamicMesh3 Mesh;
		Mesh.EnableTriangleGroups();
		TArray<FPanelSample> Panels;
		TArray<int32> PanelLabels;
		TMap<FVector, int32> SourceVertices;
		TArray<FVector> SourcePositions;
		TArray<int32> VertexSources;
		auto AppendVertex = [&](int32 Source)
		{
			const int32 Vertex = Mesh.AppendVertex(InVertices[Source].Position);
			VertexSources.Add(Source);
			return Vertex;
		};
		for (int32 Index = 0; Index < InVertices.Num(); ++Index)
		{
			AppendVertex(Index);
		}
		auto AppendTriangle = [&](int32 First, int32 Second, int32 Third, int32 Section)
		{
			if (Mesh.AppendTriangle(First, Second, Third, Section) < 0)
			{
				// 棱边相接的壳体可共用空间坐标，但不强制共用拓扑。
				Mesh.AppendTriangle(AppendVertex(First), AppendVertex(Second), AppendVertex(Third), Section);
			}
		};
		for (const FSurfaceFace& Face : InFaces)
		{
			AppendTriangle(Face.Vertices[0], Face.Vertices[1], Face.Vertices[2], Face.Section);
			if (Face.Vertices[3] != INDEX_NONE)
			{
				AppendTriangle(Face.Vertices[0], Face.Vertices[2], Face.Vertices[3], Face.Section);
			}
		}
		if (bInSimplify)
		{
			FMeshConstraints Constraints;
			TBitArray<> ShapeFixedVertices(false, Mesh.MaxVertexID());
			for (const int32 Edge : Mesh.EdgeIndicesItr())
			{
				const FIndex2i Adjacent = Mesh.GetEdgeT(Edge);
				const FIndex2i Endpoints = Mesh.GetEdgeV(Edge);
				const FSurfaceVertex& From = InVertices[VertexSources[Endpoints.A]];
				const FSurfaceVertex& To = InVertices[VertexSources[Endpoints.B]];
				const bool bKeepShape = Adjacent.B == IndexConstants::InvalidID || From.bKeepPosition || To.bKeepPosition;
				const bool bKeepWeights = HasWeightTransition(From.Weights, To.Weights) || HasWeightTransition(To.Weights, From.Weights);
				if (bKeepShape || bKeepWeights || Mesh.GetTriangleGroup(Adjacent.A) != Mesh.GetTriangleGroup(Adjacent.B))
				{
					// 保留材质交线和蒙皮突变处的采样。
					Constraints.SetOrUpdateEdgeConstraint(Edge, FEdgeConstraint::FullyConstrained());
					Constraints.SetOrUpdateVertexConstraint(Endpoints.A, FVertexConstraint::FullyConstrained());
					Constraints.SetOrUpdateVertexConstraint(Endpoints.B, FVertexConstraint::FullyConstrained());
				}
				if (bKeepShape)
				{
					ShapeFixedVertices[Endpoints.A] = true;
					ShapeFixedVertices[Endpoints.B] = true;
				}
			}
			ReconstructSurfacePanels(Mesh, ShapeFixedVertices, InVertices, VertexSources, InOccupied, InCancel, Panels, PanelLabels);
			FDynamicMesh3 ReferenceMesh(Mesh);
			FDynamicMeshAABBTree3 ReferenceSpatial(&ReferenceMesh, true);
			FMeshProjectionTarget ReferenceTarget(&ReferenceMesh, &ReferenceSpatial);
			SourcePositions.SetNumUninitialized(Mesh.MaxVertexID());
			for (const int32 Vertex : Mesh.VertexIndicesItr())
			{
				const FVector Position = Mesh.GetVertex(Vertex);
				SourcePositions[Vertex] = Position;
				SourceVertices.Add(Position, VertexSources[Vertex]);
			}
			FProgressCancel Progress;
			Progress.CancelF = [InCancel] { return InCancel && InCancel->Load(); };
			FQEMSimplification Simplifier(&Mesh);
			Simplifier.Progress = &Progress;
			Simplifier.CollapseMode = FQEMSimplification::ESimplificationCollapseModes::MinimalExistingVertexError;
			Simplifier.bRetainQuadricMemory = true;
			Simplifier.bPreventTinyTriangles = true;
			// 长面可以跨过体素台阶。折叠后采样点偏离原表面过远时，保留该处结构。
			Simplifier.SetProjectionTarget(&ReferenceTarget);
			Simplifier.GeometricErrorConstraint = FQEMSimplification::EGeometricErrorCriteria::PredictedPointToProjectionTarget;
			Simplifier.GeometricErrorTolerance = 0.85;
			Simplifier.CustomGeometricErrorScaleF = [&InVertices, &SourceVertices](const FDynamicMesh3& Current, int32 A, int32 B)
			{
				const FSurfaceVertex& From = InVertices[SourceVertices.FindChecked(Current.GetVertex(A))];
				const FSurfaceVertex& To = InVertices[SourceVertices.FindChecked(Current.GetVertex(B))];
				// 小饰件和薄边离原表面的允许距离更小，主体仍可合成大折面。
				return From.bFitSurface && To.bFitSurface ? 1.0 : 3.0;
			};
			Simplifier.SetExternalConstraints(MoveTemp(Constraints));
			Simplifier.SimplifyToMaxError(FMath::Square(0.95));
			for (const int32 Vertex : Mesh.VertexIndicesItr())
			{
				const FVector Position = Mesh.GetVertex(Vertex);
				if (Position != SourcePositions[Vertex])
				{
					VertexSources[Vertex] = SourceVertices.FindChecked(Position);
				}
			}
		}
		if (int64(InOutMesh.VertexCount) + int64(Mesh.TriangleCount()) * 3 > FVoxelAssetLimits().MaxVertices)
		{
			OutError = TEXT("Faceted surface exceeds vertex capacity; reduce precision or split the asset");
			return false;
		}
		TBitArray<> Replaced(false, bInSimplify ? Mesh.MaxTriangleID() : 0);
		TArray<FPanelPatch> Patches;
		if (bInSimplify)
		{
			CollectPanelPatches(Mesh, Panels, PanelLabels, InVertices, VertexSources, InCancel, Replaced, Patches);
		}
		const auto EmitTriangle = [&](const FIndex3i& Triangle, int32 InSection, const FVector& Normal)
		{
			FVoxelAssetMeshSection& Section = InOutMesh.Sections[InSection];
			const FLinearColor Color = InPalette.FindChecked(Section.Palette)->Color;
			const FVector WorldNormal = InTransform.GetRotation().RotateVector(Normal / InTransform.GetScale3D()).GetSafeNormal();
			const FVector Magnitude = Normal.GetAbs();
			const int32 Axis = Magnitude.X >= Magnitude.Y && Magnitude.X >= Magnitude.Z ? 0 : (Magnitude.Y >= Magnitude.Z ? 1 : 2);
			int32 UAxis = (Axis + 1) % 3;
			int32 VAxis = (Axis + 2) % 3;
			if (Normal[Axis] < 0.0)
			{
				Swap(UAxis, VAxis);
			}
			for (const int32 Vertex : {Triangle.A, Triangle.C, Triangle.B})
			{
				const FVector Local = Mesh.GetVertex(Vertex);
				Section.Indices.Add(Section.Positions.Num());
				const FVector Position = InTransform.TransformPosition(Local * InCellSize);
				Section.Positions.Add(Position);
				Section.Normals.Add(WorldNormal);
				Section.UVs.Emplace(Local[UAxis] * InCellSize / 100.0, Local[VAxis] * InCellSize / 100.0);
				Section.Colors.Add(Color);
				Section.Weights.Add(InVertices[VertexSources[Vertex]].Weights);
				InOutMesh.Bounds += Position;
			}
			InOutMesh.VertexCount += 3;
		};
		for (const int32 TriangleId : Mesh.TriangleIndicesItr())
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Preview mesh build cancelled");
				return false;
			}
			if (bInSimplify && Replaced[TriangleId])
			{
				continue;
			}
			const FIndex3i Triangle = Mesh.GetTriangle(TriangleId);
			FVector A, B, C;
			Mesh.GetTriVertices(TriangleId, A, B, C);
			FVector Normal = FVector::CrossProduct(B - A, C - A).GetSafeNormal(UE_DOUBLE_SMALL_NUMBER);
			if (PanelLabels.IsValidIndex(TriangleId) && Panels.IsValidIndex(PanelLabels[TriangleId]))
			{
				const FPanelSample& Panel = Panels[PanelLabels[TriangleId]];
				const double DepthA = FMath::Abs(FVector::DotProduct(A - Panel.Position, Panel.Normal));
				const double DepthB = FMath::Abs(FVector::DotProduct(B - Panel.Position, Panel.Normal));
				const double DepthC = FMath::Abs(FVector::DotProduct(C - Panel.Position, Panel.Normal));
				if (FMath::Max3(DepthA, DepthB, DepthC) <= 0.30 && FVector::DotProduct(Normal, Panel.Normal) > 0.8)
				{
					Normal = Panel.Normal;
				}
			}
			EmitTriangle(Triangle, Mesh.GetTriangleGroup(TriangleId), Normal);
		}
		for (const FPanelPatch& Patch : Patches)
		{
			for (const FIndex3i& Triangle : Patch.Triangles)
			{
				EmitTriangle(Triangle, Patch.Section, Patch.Normal);
			}
		}
		return true;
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
	const TAtomic<bool>* InCancel, FGuid InOnlyPart, bool bInIncludeSeparate, EVoxelAssetRenderMode InRenderMode,
	const TSet<FGuid>& InPixelRenderParts)
{
	using namespace VoxelAssetMeshPrivate;
	OutMesh = FVoxelAssetMeshResult();
	TMap<FGuid, FTransform> Transforms;
	if (!FVoxelAssetEditing::Validate(InData, OutError, InCancel) || !PartTransforms(InData, Transforms, OutError))
	{
		return false;
	}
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
		return IsIncluded(Part) && !Part.Cuboids.IsEmpty() && ((InRenderMode == EVoxelAssetRenderMode::LowPoly && !InPixelRenderParts.Contains(Part.Id)) ||
			(Part.bSmoothWeights && Part.Cuboids.ContainsByPredicate([](const FVoxelAssetCuboid& Voxel) { return !Voxel.Weights.IsEmpty(); })));
	};
	if (InData.Parts.ContainsByPredicate(NeedsGridSurface))
	{
		// Grid-derived cuboids retain the exact original low-poly and smooth-skin behavior.
		// Arbitrary dimensions require a native continuous surface implementation instead.
		FVoxelAssetData GridData = InData;
		bool bConverted = false;
		for (FVoxelAssetPart& Part : GridData.Parts)
		{
			if (!NeedsGridSurface(Part)) continue;
			TArray<FVoxelAssetCell> Cells;
			FString GridError;
			if (!FVoxelAssetCuboids::ExpandToLegacy(Part.Cuboids, Part.CellSizeCm, FVoxelAssetLimits().MaxCells, Cells, GridError))
			{
				if (InRenderMode == EVoxelAssetRenderMode::LowPoly && !InPixelRenderParts.Contains(Part.Id))
				{
					OutError = TEXT("Low-poly cuboids cannot be represented on the editing grid: ") + GridError;
					return false;
				}
				continue;
			}
			Part.Cells = MoveTemp(Cells);
			Part.Cuboids.Reset();
			Part.bVariableSizeVoxels = false;
			bConverted = true;
		}
		if (bConverted) return Build(GridData, OutMesh, OutError, InCancel, InOnlyPart, bInIncludeSeparate, InRenderMode, InPixelRenderParts);
	}
	TMap<FGuid, const FVoxelAssetPalette*> Palette;
	for (const FVoxelAssetPalette& Entry : InData.Palette)
	{
		Palette.Add(Entry.Id, &Entry);
	}
	TMap<FGuid, int32> Sections;
	TArray<const FVoxelAssetPart*> Parts;
	TArray<FRenderShell> Shells;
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
		if (!Part->Cuboids.IsEmpty())
		{
			if (InRenderMode == EVoxelAssetRenderMode::LowPoly && !InPixelRenderParts.Contains(Part->Id))
			{
				OutError = TEXT("Low-poly generation for variable-size voxels is not implemented yet.");
				return false;
			}
			FVoxelAssetMeshResult CuboidMesh;
			if (!BuildCuboids(Part->Cuboids, InData.Palette, Transform, CuboidMesh, OutError, InCancel, Part->bSmoothWeights)) return false;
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
		const bool bWeighted = Part->Cells.ContainsByPredicate([](const FVoxelAssetCell& Cell) { return !Cell.Weights.IsEmpty(); });
		const bool bLowPoly = InRenderMode == EVoxelAssetRenderMode::LowPoly && !InPixelRenderParts.Contains(Part->Id);
		const bool bAllowsLoft = bLowPoly && (!bWeighted || Part->bSmoothWeights) &&
			!Part->Cells.ContainsByPredicate([&Palette](const FVoxelAssetCell& Cell)
			{
				return Palette.FindChecked(Cell.Palette)->Surface == EVoxelAssetSurface::Translucent;
			});
		const bool bAllowsJoining = bAllowsLoft && !InOnlyPart.IsValid() && !Part->bSeparateMesh;
		FRenderShell* Shell = nullptr;
		if (bAllowsJoining)
		{
			// 仅在同一套格心坐标中共用外壳。不同精度、独立产物和透明层保留各自几何。
			Shell = Shells.FindByPredicate([&](const FRenderShell& Candidate)
			{
				return Candidate.bAllowsJoining && Candidate.CellSize == Part->CellSizeCm &&
					Candidate.bSmoothWeights == Part->bSmoothWeights && Candidate.bWeighted == bWeighted &&
					Candidate.Transform.Equals(Transform, 0.0);
			});
		}
		if (!Shell)
		{
			Shell = &Shells.Add_GetRef({Transform, Part->CellSizeCm, Part->bSmoothWeights, bWeighted, bLowPoly, bAllowsLoft, bAllowsJoining, {}});
		}
		Shell->Parts.Add(Part);
	}
	for (FRenderShell& Shell : Shells)
	{
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Preview mesh build cancelled");
			return false;
		}
		const FTransform& Transform = Shell.Transform;
		const double CellSize = Shell.CellSize;
		const bool bSmoothWeights = Shell.bSmoothWeights;
		const bool bLowPoly = Shell.bLowPoly;
		TMap<FIntVector, const FVoxelAssetCell*> Occupied;
		TArray<const FVoxelAssetCell*> Cells;
		Shell.Parts.StableSort([](const FVoxelAssetPart& Left, const FVoxelAssetPart& Right)
		{
			return Left.Cells.Num() > Right.Cells.Num();
		});
		TSet<const FVoxelAssetPart*> LoftParts;
		if (Shell.bAllowsLoft)
		{
			TArray<FSurfaceVertex> LoftVertices;
			TArray<FSurfaceFace> LoftFaces;
			for (const FVoxelAssetPart* Part : Shell.Parts)
			{
				if (InCancel && InCancel->Load())
				{
					OutError = TEXT("Preview mesh build cancelled");
					return false;
				}
				FVoxelAssetLoft Loft;
				if (!FVoxelAssetLoft::Fit(*Part, Shell.Parts, LoftParts, Loft))
				{
					continue;
				}
				LoftParts.Append(Loft.Parts);
				OutMesh.ExposedFaces += Loft.ExposedFaces;
				const int32 Base = LoftVertices.Num();
				for (FVoxelAssetLoft::FVertex& Vertex : Loft.Vertices)
				{
					LoftVertices.Add({Vertex.Position, MoveTemp(Vertex.Weights), false});
				}
				for (const FVoxelAssetLoft::FFace& Face : Loft.Faces)
				{
					LoftFaces.Add({FindMeshSection(Face.Palette, Sections, OutMesh), {
						Face.Vertices[0] + Base, Face.Vertices[1] + Base, Face.Vertices[2] + Base,
						Face.Vertices[3] == INDEX_NONE ? INDEX_NONE : Face.Vertices[3] + Base}});
				}
			}
			if (!AppendFacetedSurface(LoftVertices, LoftFaces, Transform, CellSize, false, Palette, Occupied, InCancel, OutMesh, OutError))
			{
				return false;
			}
		}
		// 重叠格优先保留覆盖范围较小的零件颜色和绑定，外表的细条和饰边因此仍可见。
		for (const FVoxelAssetPart* Part : Shell.Parts)
		{
			if (LoftParts.Contains(Part))
			{
				continue;
			}
			for (const FVoxelAssetCell& Cell : Part->Cells)
			{
				Occupied.Add(Cell.Position, &Cell);
			}
		}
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
		// 像素模式不跨格合并带蒙皮的表面，保留原有的权重插值。
		const bool bMergeFaces = !bLowPoly && !Shell.bWeighted;
		const bool bHardWeights = Shell.bWeighted && !bSmoothWeights;
		TSet<FIntVector> MergedFaces[6];
		TMap<FIntVector4, int32> SurfaceIndices;
		TArray<FSurfaceVertex> SurfaceVertices;
		TArray<FSurfaceFace> SurfaceFaces;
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
			if (bLowPoly && !HasFaceNeighbor(Cell->Position, Occupied))
			{
				constexpr int32 FacetCount = 14;
				if (int64(OutMesh.VertexCount) + (int64(SurfaceFaces.Num()) + FacetCount) * 4 > FVoxelAssetLimits().MaxVertices)
				{
					OutError = TEXT("Exposed surface exceeds vertex capacity; reduce precision or split the asset");
					return false;
				}
				AddIsolatedCellFacets(*Cell, SectionIndex, SurfaceVertices, SurfaceFaces);
				OutMesh.ExposedFaces += 6;
				continue;
			}
			TOptional<bool> bHasSolidBacking;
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
					if (int64(OutMesh.VertexCount) + (int64(SurfaceFaces.Num()) + 1) * 4 > FVoxelAssetLimits().MaxVertices)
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
					// 透明材质之间仍按像素面生成内部界面。
					const bool bFacetedFace = bLowPoly && !Neighbor;
					FSurfaceFace Quad{SectionIndex, {}};
					const int32 Corners[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
					for (int32 CornerIndex = 0; CornerIndex < 4; ++CornerIndex)
					{
						FIntVector GridPoint = Cell->Position;
						GridPoint[Axis] += Sign > 0 ? 1 : 0;
						GridPoint[UAxis] += Corners[CornerIndex][0] * Width;
						GridPoint[VAxis] += Corners[CornerIndex][1] * Height;
						if (bFacetedFace)
						{
							if (!bHasSolidBacking.IsSet())
							{
								bHasSolidBacking = !bHardWeights && HasSolidBacking(*Cell, Occupied);
							}
							FSurfacePoint Point = MakeSurfacePoint(GridPoint, *Cell, Occupied, bSmoothWeights);
							const FIntVector Seed = Cell->Position - GridPoint + FIntVector(1);
							const int32 VertexGroup = bHardWeights ? 256 + Seed.X + 2 * Seed.Y + 4 * Seed.Z : Point.Component;
							const FIntVector4 Key(GridPoint.X, GridPoint.Y, GridPoint.Z, VertexGroup);
							if (const int32* VertexIndex = SurfaceIndices.Find(Key))
							{
								Quad.Vertices[CornerIndex] = *VertexIndex;
								SurfaceVertices[*VertexIndex].bFitSurface |= bHasSolidBacking.GetValue();
							}
							else
							{
								const int32 NewIndex = SurfaceVertices.Num();
								SurfaceIndices.Add(Key, NewIndex);
								Quad.Vertices[CornerIndex] = NewIndex;
								SurfaceVertices.Add({Point.GridPosition, MoveTemp(Point.Weights), bHasSolidBacking.GetValue()});
							}
							continue;
						}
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
					if (bFacetedFace)
					{
						SurfaceFaces.Add(Quad);
						continue;
					}
					for (int32 Offset : {0, 2, 1, 0, 3, 2})
					{
						Section.Indices.Add(First + Offset);
					}
					OutMesh.VertexCount += 4;
				}
			}
		}
		if (bLowPoly && !AppendFacetedSurface(SurfaceVertices, SurfaceFaces, Transform, CellSize,
			!bHardWeights, Palette, Occupied, InCancel, OutMesh, OutError))
		{
			return false;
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
