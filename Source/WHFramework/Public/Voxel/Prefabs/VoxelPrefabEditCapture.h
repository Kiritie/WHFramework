#pragma once

#include "CoreMinimal.h"
#include "Templates/Atomic.h"
#include "Voxel/Save/VoxelDeltaTypes.h"

class UVoxelModule;
struct FVoxelOverlaySnapshotSet;

/** Captures the shared superflat edit source and decodes persisted sections off the game thread. */
class WHFRAMEWORK_API FVoxelPrefabEditCapture : public TSharedFromThis<FVoxelPrefabEditCapture, ESPMode::ThreadSafe>
{
public:
	FVoxelPrefabEditCapture() = default;
	using FCompletion = TFunction<void(bool, TArray<FVoxelCellEdit>, TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe>, FString)>;

	static TSharedPtr<FVoxelPrefabEditCapture, ESPMode::ThreadSafe> Start(UVoxelModule& InModule, FCompletion InCompletion, FString& OutError);
	void Cancel();

private:
	TAtomic<bool> bCancelled{false};
};
