#pragma once

#include "Animation/Skeleton.h"

namespace AssetMontageSlots
{
	inline bool Validate(const USkeleton* Skeleton, const TMap<FName, FName>& Slots, FString& Error)
	{
		for (const auto& Slot : Slots)
		{
			if (Slot.Key.IsNone() || Slot.Value.IsNone() || !Skeleton || !Skeleton->ContainsSlotName(Slot.Key) || Skeleton->GetSlotGroupName(Slot.Key) != Slot.Value)
			{
				Error = FString::Printf(TEXT("Expected montage slot %s in group %s on %s."),
					*Slot.Key.ToString(), *Slot.Value.ToString(), *GetPathNameSafe(Skeleton));
				return false;
			}
		}
		return true;
	}
}
