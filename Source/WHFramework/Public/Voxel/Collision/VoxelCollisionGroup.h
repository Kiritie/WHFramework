#pragma once

#include "Voxel/Chunks/VoxelSectionKey.h"

namespace VoxelCollisionGroup
{
	constexpr int32 SideCells = 32;
	constexpr int32 MemberCount = 1;
	static_assert(SideCells == VoxelBlock::Size);

	inline FIntVector Coordinate(const FIntVector& InSection)
	{
		return InSection;
	}

	inline FIntVector Anchor(const FIntVector& InSection)
	{
		return InSection;
	}

	inline FIntVector Member(const FIntVector& InAnchor, const int32 InIndex)
	{
		check(InIndex >= 0 && InIndex < MemberCount);
		return InAnchor;
	}
}
