#pragma once

#include "CoreMinimal.h"

struct FVoxelAssetData;

/** A null candidate clears the caller's preview. */
DECLARE_DELEGATE_OneParam(FOnVoxelCandidatePreview, const FVoxelAssetData*);
