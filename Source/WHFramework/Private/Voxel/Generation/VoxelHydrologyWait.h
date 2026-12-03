#pragma once

#include "CoreMinimal.h"
#include "Voxel/Generation/VoxelPlanDiagnostics.h"

struct FVoxelHydrologyWait
{
	TWeakPtr<const TAtomic<uint64>, ESPMode::ThreadSafe> Availability;
	uint64 Version = 0;
	EVoxelHydrologyProducer Producer = EVoxelHydrologyProducer::Count;

	bool IsBlocked() const
	{
		const auto Current = Availability.Pin();
		return Current && Current->Load() == Version;
	}
};

// 水文共享事实的单次执行片结束时递增版本。等待者只引用门闩的身份，不延长构建正文的生命周期。
class FVoxelHydrologyWaitScope
{
public:
	explicit FVoxelHydrologyWaitScope(FVoxelHydrologyWait& InWait)
		: Wait(InWait), Previous(Active)
	{
		Active = this;
	}

	~FVoxelHydrologyWaitScope()
	{
		check(Active == this);
		Active = Previous;
	}

	FVoxelHydrologyWaitScope(const FVoxelHydrologyWaitScope&) = delete;
	FVoxelHydrologyWaitScope& operator=(const FVoxelHydrologyWaitScope&) = delete;

	static bool HasBlockedProducer()
	{
		return Active && Active->Wait.IsBlocked();
	}

	static void Observe(EVoxelHydrologyProducer InProducer,
		const TSharedPtr<const TAtomic<uint64>, ESPMode::ThreadSafe>& InAvailability)
	{
		if (!Active) return;
		Active->Wait.Availability = InAvailability;
		Active->Wait.Version = InAvailability->Load();
		Active->Wait.Producer = InProducer;
	}

private:
	FVoxelHydrologyWait& Wait;
	FVoxelHydrologyWaitScope* Previous;
	static inline thread_local FVoxelHydrologyWaitScope* Active = nullptr;
};
