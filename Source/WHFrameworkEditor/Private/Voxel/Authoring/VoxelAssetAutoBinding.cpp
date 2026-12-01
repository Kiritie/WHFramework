#include "Voxel/Authoring/VoxelAssetAutoBinding.h"

#include "Animation/Authoring/AnimationAuthoring.h"

bool FVoxelAssetAutoBinding::Initialize(const TArray<FAnimationAuthoringBone>& InBones,
	const TArray<FGuid>& InInfluenceBones, int32 InCount, FString& OutError)
{
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	if (InBones.IsEmpty() || !FAnimationAuthoring::Evaluate(InBones, nullptr, 0.0, Local, Component, OutError))
	{
		if (OutError.IsEmpty())
		{
			OutError = TEXT("Automatic binding needs a valid skeleton.");
		}
		return false;
	}
	TSet<FGuid> Eligible;
	for (const FGuid& Bone : InInfluenceBones)
	{
		if (!Bone.IsValid() || Eligible.Contains(Bone) ||
			!InBones.ContainsByPredicate([&Bone](const FAnimationAuthoringBone& Entry) { return Entry.Id == Bone; }))
		{
			OutError = TEXT("Automatic binding bone selection contains an invalid or duplicate bone.");
			return false;
		}
		Eligible.Add(Bone);
	}
	Segments.Reset();
	TMap<FGuid, int32> SegmentByBone;
	for (int32 Index = 0; Index < InBones.Num(); ++Index)
	{
		const FGuid& Bone = InBones[Index].Id;
		if (Eligible.IsEmpty() || Eligible.Contains(Bone))
		{
			SegmentByBone.Add(Bone, Segments.Num());
			FBoneSegments& BoneSegments = Segments.AddDefaulted_GetRef();
			BoneSegments.Bone = Bone;
			BoneSegments.Start = Component[Index].GetTranslation();
		}
	}
	for (const FAnimationAuthoringBone& Bone : InBones)
	{
		const int32* SegmentIndex = SegmentByBone.Find(Bone.Id);
		const int32* ParentSegment = SegmentByBone.Find(Bone.Parent);
		if (SegmentIndex && ParentSegment)
		{
			Segments[*ParentSegment].Ends.Add(Segments[*SegmentIndex].Start);
		}
	}
	for (FBoneSegments& BoneSegments : Segments)
	{
		if (BoneSegments.Ends.IsEmpty())
		{
			BoneSegments.Ends.Add(BoneSegments.Start);
		}
	}
	InfluenceCount = FMath::Clamp(InCount, 1, FMath::Min(4, Segments.Num()));
	return true;
}

void FVoxelAssetAutoBinding::BindPoint(const FVector& InPosition, TArray<FVoxelAssetWeight>& OutWeights) const
{
	TArray<TPair<int32, double>, TInlineAllocator<4>> Distances;
	for (int32 Index = 0; Index < Segments.Num(); ++Index)
	{
		const FBoneSegments& BoneSegments = Segments[Index];
		double DistanceSquared = TNumericLimits<double>::Max();
		for (const FVector& End : BoneSegments.Ends)
		{
			const FVector Nearest = FMath::ClosestPointOnSegment(InPosition, BoneSegments.Start, End);
			DistanceSquared = FMath::Min(DistanceSquared, FVector::DistSquared(InPosition, Nearest));
		}
		int32 Insert = 0;
		while (Insert < Distances.Num() && Distances[Insert].Value <= DistanceSquared)
		{
			++Insert;
		}
		if (Insert < InfluenceCount)
		{
			if (Distances.Num() == InfluenceCount)
			{
				Distances.Pop(EAllowShrinking::No);
			}
			Distances.Insert(TPair<int32, double>(Index, DistanceSquared), Insert);
		}
	}

	OutWeights.Reset(InfluenceCount);
	float Total = 0.0f;
	for (const TPair<int32, double>& Distance : Distances)
	{
		const float Weight = float(1.0 / FMath::Max(0.01, Distance.Value));
		OutWeights.Add({Segments[Distance.Key].Bone, Weight});
		Total += Weight;
	}
	for (FVoxelAssetWeight& Influence : OutWeights)
	{
		Influence.Weight /= Total;
	}
}
