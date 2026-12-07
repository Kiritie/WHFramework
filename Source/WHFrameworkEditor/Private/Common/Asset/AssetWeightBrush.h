#pragma once

#include "CoreMinimal.h"

namespace AssetWeightBrush
{
	// The part/mesh adapter supplies valid influences and its own stable bone ordering.
	template <typename WeightType, typename BoneType, typename BoneSort>
	void Redistribute(TArray<WeightType>& Weights, const BoneType& Bone, float NewWeight, int32 MaxOtherWeights,
		float MinimumWeight, BoneSort&& SortBones)
	{
		Weights.RemoveAll([&Bone](const WeightType& Entry) { return Entry.Bone == Bone; });
		Weights.Sort([&SortBones](const WeightType& Left, const WeightType& Right)
		{
			return Left.Weight == Right.Weight ? SortBones(Left.Bone, Right.Bone) : Left.Weight > Right.Weight;
		});
		Weights.SetNum(FMath::Min(Weights.Num(), MaxOtherWeights), EAllowShrinking::No);
		float OtherTotal = 0.0f;
		for (const WeightType& Entry : Weights) OtherTotal += Entry.Weight;
		if (OtherTotal <= UE_SMALL_NUMBER)
		{
			// If no second influence exists, retain a valid full-weight binding.
			Weights.Reset();
			WeightType& Entry = Weights.AddDefaulted_GetRef();
			Entry.Bone = Bone;
			Entry.Weight = 1.0f;
			return;
		}
		for (WeightType& Entry : Weights) Entry.Weight *= (1.0f - NewWeight) / OtherTotal;
		Weights.RemoveAll([MinimumWeight](const WeightType& Entry) { return Entry.Weight <= MinimumWeight; });
		if (NewWeight > UE_SMALL_NUMBER)
		{
			WeightType& Entry = Weights.AddDefaulted_GetRef();
			Entry.Bone = Bone;
			Entry.Weight = NewWeight;
		}
	}
}
