#include "Character/Asset/CharacterSkinWeightStroke.h"

#include "Asset/Authoring/AssetWeightBrush.h"
#include "BoneWeights.h"
#include "Character/Asset/CharacterSourceGeometry.h"

FCharacterSkinWeightStroke::FCharacterSkinWeightStroke(const FCharacterSourceData& InSource, int32 InBone,
	double InRadiusCm, float InStrength, bool bInErase, TConstArrayView<FVector> PreviewPositions, int32 SoloPart)
	: Source(InSource)
	, Bone(InBone)
	, BoneId(InSource.Bones.IsValidIndex(InBone) ? InSource.Bones[InBone].Id : FGuid())
	, RadiusCm(InRadiusCm)
	, Strength(FMath::IsFinite(InStrength) ? FMath::Clamp(InStrength, 0.0f, 1.0f) : 0.0f)
	, bErase(bInErase)
{
	Positions.Reserve(Source.Vertices.Num());
	const bool bUsePreviewPositions = PreviewPositions.Num() == Source.Vertices.Num();
	for (int32 Index = 0; Index < Source.Vertices.Num(); ++Index)
	{
		const FVector& Position = Positions.Add_GetRef(bUsePreviewPositions ? PreviewPositions[Index] : FVector(Source.Vertices[Index].Position));
		if (!Position.ContainsNaN())
		{
			Bounds += Position;
		}
	}
	if (BoneId.IsValid())
	{
		Neighbors.SetNum(Positions.Num());
		ProtectedVertices.Init(false, Positions.Num());
	}
	Triangles.Reserve(Source.Faces.Num());
	for (const FCharacterSourceFace& Face : Source.Faces)
	{
		FIntVector Vertices(INDEX_NONE);
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			if (Source.Corners.IsValidIndex(Face.Corners[Corner]))
			{
				Vertices[Corner] = Source.Corners[Face.Corners[Corner]].Vertex;
			}
		}
		if (!Positions.IsValidIndex(Vertices.X) || !Positions.IsValidIndex(Vertices.Y) || !Positions.IsValidIndex(Vertices.Z) ||
			Vertices.X == Vertices.Y || Vertices.Y == Vertices.Z || Vertices.Z == Vertices.X ||
			Positions[Vertices.X].ContainsNaN() || Positions[Vertices.Y].ContainsNaN() || Positions[Vertices.Z].ContainsNaN())
		{
			continue;
		}
		const bool bVisible = CharacterGeometry::IsPartVisible(Source, Face.Part, SoloPart);
		if (bVisible)
		{
			Triangles.Add({Vertices, Face.Part});
		}
		if (Neighbors.IsEmpty()) continue;
		if (!bVisible || CharacterGeometry::IsPartLocked(Source, Face.Part))
		{
			ProtectedVertices[Vertices.X] = true;
			ProtectedVertices[Vertices.Y] = true;
			ProtectedVertices[Vertices.Z] = true;
			continue;
		}
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			const int32 First = Vertices[Corner];
			const int32 Second = Vertices[(Corner + 1) % 3];
			Neighbors[First].AddUnique(Second);
			Neighbors[Second].AddUnique(First);
		}
	}
}

bool FCharacterSkinWeightStroke::FindHit(const FVector& LocalRayOrigin, const FVector& LocalRayDirection, FCharacterSkinWeightHit& OutHit) const
{
	if (!Bounds.IsValid || LocalRayOrigin.ContainsNaN() || LocalRayDirection.ContainsNaN())
	{
		return false;
	}
	const FVector Direction = LocalRayDirection.GetSafeNormal();
	if (Direction.IsNearlyZero())
	{
		return false;
	}
	const double RayLength = FVector::DotProduct(Bounds.GetCenter() - LocalRayOrigin, Direction) + Bounds.GetExtent().Length();
	if (RayLength <= 0.0)
	{
		return false;
	}
	FVector RayEnd = LocalRayOrigin + Direction * RayLength;
	bool bFound = false;
	for (const FTriangle& Triangle : Triangles)
	{
		FVector Position;
		FVector Normal;
		if (FMath::SegmentTriangleIntersection(LocalRayOrigin, RayEnd,
			Positions[Triangle.Vertices.X], Positions[Triangle.Vertices.Y], Positions[Triangle.Vertices.Z], Position, Normal))
		{
			RayEnd = Position;
			OutHit.Position = Position;
			OutHit.Vertices = Triangle.Vertices;
			OutHit.Part = Triangle.Part;
			bFound = true;
		}
	}
	return bFound;
}

bool FCharacterSkinWeightStroke::Paint(const FCharacterSkinWeightHit& Hit)
{
	if (!Source.Bones.IsValidIndex(Bone) || Source.Bones[Bone].Id != BoneId || Source.Bones[Bone].bLocked ||
		CharacterGeometry::IsPartLocked(Source, Hit.Part) || Strength <= 0.0f ||
		!FMath::IsFinite(RadiusCm) || RadiusCm <= 0.0 || Hit.Position.ContainsNaN() ||
		!Positions.IsValidIndex(Hit.Vertices.X) || !Positions.IsValidIndex(Hit.Vertices.Y) || !Positions.IsValidIndex(Hit.Vertices.Z))
	{
		return false;
	}
	struct FSample
	{
		int32 Vertex;
		double Distance;
	};
	const auto IsCloser = [](const FSample& Left, const FSample& Right) { return Left.Distance < Right.Distance; };
	TArray<FSample> Pending;
	TMap<int32, double> Distances;
	const auto Enqueue = [&](int32 Vertex, double Distance)
	{
		if (ProtectedVertices[Vertex])
		{
			return;
		}
		const double* Previous = Distances.Find(Vertex);
		if (Distance < RadiusCm && (!Previous || Distance < *Previous))
		{
			Distances.Add(Vertex, Distance);
			Pending.HeapPush(FSample{Vertex, Distance}, IsCloser);
		}
	};
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		const int32 Vertex = Hit.Vertices[Corner];
		Enqueue(Vertex, FVector::Dist(Hit.Position, Positions[Vertex]));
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
		if (Falloff > PreviousFalloff)
		{
			PreviousFalloff = Falloff;
			bChanged |= PaintVertex(Sample.Vertex, Falloff);
		}
	}
	return bChanged;
}

bool FCharacterSkinWeightStroke::PaintVertex(int32 Vertex, float Falloff)
{
	const TArray<FCharacterSourceWeight>& Original = Source.Vertices[Vertex].Weights;
	TArray<FCharacterSourceWeight> Result;
	Result.Reserve(Original.Num() + 1);
	float Total = 0.0f;
	float Selected = 0.0f;
	for (const FCharacterSourceWeight& Weight : Original)
	{
		if (!Source.Bones.IsValidIndex(Weight.Bone) || !FMath::IsFinite(Weight.Weight) || Weight.Weight <= 0.0f)
		{
			continue;
		}
		Total += Weight.Weight;
		if (Weight.Bone == Bone)
		{
			Selected += Weight.Weight;
		}
		else
		{
			FCharacterSourceWeight* Existing = Result.FindByPredicate([&Weight](const FCharacterSourceWeight& Entry) { return Entry.Bone == Weight.Bone; });
			if (Existing)
			{
				Existing->Weight += Weight.Weight;
			}
			else
			{
				Result.Add(Weight);
			}
		}
	}
	const float OldWeight = Total > UE_SMALL_NUMBER ? Selected / Total : 0.0f;
	const float NewWeight = FMath::Lerp(OldWeight, bErase ? 0.0f : 1.0f, Strength * Falloff);
	if (FMath::IsNearlyEqual(OldWeight, NewWeight) || (bErase && Result.IsEmpty()))
	{
		return false;
	}
	const int32 MaxOtherWeights = UE::AnimationCore::MaxInlineBoneWeightCount - (NewWeight > UE_SMALL_NUMBER ? 1 : 0);
	AssetWeightBrush::Redistribute(Result, Bone, NewWeight, MaxOtherWeights, 0.0f,
		[](int32 Left, int32 Right) { return Left < Right; });
	Weights.Add(Vertex, MoveTemp(Result));
	return true;
}

bool FCharacterSkinWeightStroke::Apply(FCharacterSourceData& Data) const
{
	if (&Data != &Source || Data.Vertices.Num() != Positions.Num() || !Data.Bones.IsValidIndex(Bone) ||
		Data.Bones[Bone].Id != BoneId || Weights.IsEmpty())
	{
		return false;
	}
	for (const auto& Entry : Weights)
	{
		Data.Vertices[Entry.Key].Weights = Entry.Value;
	}
	return true;
}
