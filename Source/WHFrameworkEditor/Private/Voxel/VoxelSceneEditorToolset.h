#pragma once

#include "ToolsetRegistry/ToolsetDefinition.h"
#include "VoxelSceneEditorToolset.generated.h"

/** Explicit access to a running voxel scene for external tools. */
UCLASS()
class UVoxelSceneEditorToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/** Describe one PIE world's registered blocks and current edit versions. */
	UFUNCTION(meta = (AICallable))
	static FString DescribeScene(int32 Instance);

	/** Start an asynchronous read of all committed superflat edits. */
	UFUNCTION(meta = (AICallable))
	static FString StartSceneRead(int32 Instance);

	/** Read at most 512 cells from a completed snapshot. */
	UFUNCTION(meta = (AICallable))
	static FString ReadScenePage(const FString& ReadId, int32 Offset, int32 Count);

	/** Submit a scene proposal against a completed, unchanged read. */
	UFUNCTION(meta = (AICallable))
	static FString ApplySceneEdits(const FString& ReadId, const FString& ProposalJson);

	/** Apply an existing prefab to the running scene at an explicit origin. */
	UFUNCTION(meta = (AICallable))
	static FString LoadPrefab(int32 Instance, const FString& AssetPath, FIntVector Origin);

	/** Export a current scene read back to an existing prefab; save separately. */
	UFUNCTION(meta = (AICallable))
	static FString UpdatePrefab(const FString& ReadId, const FString& AssetPath, FIntVector Origin, bool bApply);

	/** Release or cancel a scene read. */
	UFUNCTION(meta = (AICallable))
	static bool CloseSceneRead(const FString& ReadId);

	static void CloseAllSceneReads();
};
