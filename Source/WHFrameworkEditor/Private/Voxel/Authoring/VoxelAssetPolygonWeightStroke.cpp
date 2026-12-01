#include "Voxel/Authoring/VoxelAssetPolygonWeightStroke.h"

FVoxelAssetPolygonBrush::FVoxelAssetPolygonBrush(const FVoxelAssetPolygonSurface& InSource,
	const FTransform& InPartTransform, double InRadiusCm)
	: RadiusCm(InRadiusCm)
{
	Positions.Reserve(InSource.Vertices.Num());
	for (const FVoxelAssetSurfaceVertex& Vertex : InSource.Vertices)
	{
		Positions.Add(InPartTransform.TransformPosition(Vertex.PositionCm));
	}
	Neighbors.SetNum(Positions.Num());
	for (int32 Index = 0; Index < InSource.Indices.Num(); Index += 3)
	{
		for (int32 Edge = 0; Edge < 3; ++Edge)
		{
			const int32 First = InSource.Indices[Index + Edge];
			const int32 Second = InSource.Indices[Index + (Edge + 1) % 3];
			Neighbors[First].AddUnique(Second);
			Neighbors[Second].AddUnique(First);
		}
	}
}

bool FVoxelAssetPolygonBrush::Paint(const FVoxelAssetPolygonHit& InHit, TFunctionRef<bool(int32, float)> InApply)
{
	if (!Positions.IsValidIndex(InHit.Vertices.X) || !Positions.IsValidIndex(InHit.Vertices.Y) ||
		!Positions.IsValidIndex(InHit.Vertices.Z) || RadiusCm <= 0.0)
	{
		return false;
	}
	struct FSample
	{
		int32 Vertex;
		double Distance;
	};
	auto IsCloser = [](const FSample& A, const FSample& B) { return A.Distance < B.Distance; };
	TArray<FSample> Pending;
	TMap<int32, double> Distances;
	auto Enqueue = [&](int32 Vertex, double Distance)
	{
		const double* Previous = Distances.Find(Vertex);
		if (Distance < RadiusCm && (!Previous || Distance < *Previous))
		{
			Distances.Add(Vertex, Distance);
			Pending.HeapPush(FSample{Vertex, Distance}, IsCloser);
		}
	};
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		const int32 Vertex = InHit.Vertices[Corner];
		Enqueue(Vertex, FVector::Dist(InHit.Position, Positions[Vertex]));
	}
	bool bChanged = false;
	while (!Pending.IsEmpty())
	{
		FSample Sample;
		Pending.HeapPop(Sample, IsCloser, EAllowShrinking::No);
		if (Sample.Distance != Distances.FindChecked(Sample.Vertex))
		{
			continue;
		}
		for (const int32 Neighbor : Neighbors[Sample.Vertex])
		{
			Enqueue(Neighbor, Sample.Distance + FVector::Dist(Positions[Sample.Vertex], Positions[Neighbor]));
		}
		const float Falloff = static_cast<float>(1.0 - Sample.Distance / RadiusCm);
		float& PreviousFalloff = StrongestSamples.FindOrAdd(Sample.Vertex);
		if (Falloff <= PreviousFalloff)
		{
			continue;
		}
		PreviousFalloff = Falloff;
		bChanged |= InApply(Sample.Vertex, Falloff);
	}
	return bChanged;
}

FVoxelAssetPolygonWeightStroke::FVoxelAssetPolygonWeightStroke(const FVoxelAssetPolygonSurface& InSource,
	const FTransform& InPartTransform, const FGuid& InPart, const FGuid& InBone, TSet<FGuid> InLockedBones,
	double InRadiusCm, float InTargetWeight, float InStrength)
	: Part(InPart)
	, Bone(InBone)
	, Source(InSource)
	, LockedBones(MoveTemp(InLockedBones))
	, TargetWeight(InTargetWeight)
	, Strength(InStrength)
	, Brush(InSource, InPartTransform, InRadiusCm)
{
}

bool FVoxelAssetPolygonWeightStroke::Paint(const FVoxelAssetPolygonHit& InHit)
{
	if (InHit.Part != Part || Strength <= 0.0f)
	{
		return false;
	}
	return Brush.Paint(InHit, [this](int32 VertexIndex, float Falloff)
	{
		const TArray<FVoxelAssetWeight>& Original = Source.Vertices[VertexIndex].Weights;
		if (Original.ContainsByPredicate([this](const FVoxelAssetWeight& Weight) { return LockedBones.Contains(Weight.Bone); }))
		{
			return false;
		}
		const FVoxelAssetWeight* Selected = Original.FindByPredicate([this](const FVoxelAssetWeight& Weight) { return Weight.Bone == Bone; });
		const float OldWeight = Selected ? Selected->Weight : 0.0f;
		const float NewWeight = FMath::Lerp(OldWeight, TargetWeight, Strength * Falloff);
		if (FMath::IsNearlyEqual(OldWeight, NewWeight))
		{
			return false;
		}
		TArray<FVoxelAssetWeight> Result = Original;
		Result.RemoveAll([this](const FVoxelAssetWeight& Weight) { return Weight.Bone == Bone; });
		Result.Sort([](const FVoxelAssetWeight& A, const FVoxelAssetWeight& B)
		{
			return A.Weight == B.Weight ? A.Bone < B.Bone : A.Weight > B.Weight;
		});
		const int32 MaxOtherWeights = NewWeight > UE_SMALL_NUMBER ? 3 : 4;
		if (Result.Num() > MaxOtherWeights)
		{
			Result.SetNum(MaxOtherWeights);
		}
		float OtherTotal = 0.0f;
		for (const FVoxelAssetWeight& Weight : Result)
		{
			OtherTotal += Weight.Weight;
		}
		if (OtherTotal <= UE_SMALL_NUMBER)
		{
			if (Selected || NewWeight <= UE_SMALL_NUMBER)
			{
				return false;
			}
			Result = {{Bone, 1.0f}};
		}
		else
		{
			for (FVoxelAssetWeight& Weight : Result)
			{
				Weight.Weight *= (1.0f - NewWeight) / OtherTotal;
			}
			Result.RemoveAll([](const FVoxelAssetWeight& Weight) { return Weight.Weight <= UE_SMALL_NUMBER; });
			if (NewWeight > UE_SMALL_NUMBER)
			{
				Result.Add({Bone, NewWeight});
			}
		}
		Weights.Add(VertexIndex, MoveTemp(Result));
		return true;
	});
}


const TMap<int32, TArray<FVoxelAssetWeight>>& FVoxelAssetPolygonWeightStroke::GetWeights() const
{
	return Weights;
}

void FVoxelAssetPolygonWeightStroke::Apply(FVoxelAssetPolygonSurface& InOutSurface) const
{
	for (const auto& Entry : Weights)
	{
		InOutSurface.Vertices[Entry.Key].Weights = Entry.Value;
	}
}

FVoxelAssetPolygonColorStroke::FVoxelAssetPolygonColorStroke(const FVoxelAssetPolygonSurface& InSource,
	const FTransform& InPartTransform, const FGuid& InPart, double InRadiusCm, float InStrength, const FLinearColor& InColor)
	: Part(InPart)
	, Source(InSource)
	, Strength(InStrength)
	, Color(InColor)
	, Brush(InSource, InPartTransform, InRadiusCm)
{
}

bool FVoxelAssetPolygonColorStroke::Paint(const FVoxelAssetPolygonHit& InHit)
{
	if (InHit.Part != Part || Strength <= 0.0f)
	{
		return false;
	}
	return Brush.Paint(InHit, [this](int32 VertexIndex, float Falloff)
	{
		const FColor Original = Source.Vertices[VertexIndex].Color;
		FColor Painted = FMath::Lerp(FLinearColor::FromSRGBColor(Original), Color, Strength * Falloff).ToFColorSRGB();
		Painted.A = Original.A;
		const FColor* Previous = Colors.Find(VertexIndex);
		if (Painted == (Previous ? *Previous : Original))
		{
			return false;
		}
		Colors.Add(VertexIndex, Painted);
		return true;
	});
}

const TMap<int32, FColor>& FVoxelAssetPolygonColorStroke::GetColors() const
{
	return Colors;
}
