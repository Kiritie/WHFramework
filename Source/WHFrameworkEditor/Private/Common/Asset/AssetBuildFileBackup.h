#pragma once

#include "CoreMinimal.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"

class UVoxelAsset;

// Records the exact on-disk state before the product batch is saved. Backup
// files and the journal live under Saved/Voxels, never under Content.
class FAssetBuildFileBackup
{
public:
	static bool CheckNoPending(const UVoxelAsset& Owner, FString& OutError);
	static bool CheckNoPending(const FGuid& SourceId, const FString& AssetFamily, FString& OutError);
	static bool AddPackageFiles(const FString& PackageName, TSet<FString>& OutFiles);
	bool Capture(const UVoxelAsset& Owner, const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FString& OutError);
	bool Capture(const UObject& Owner, const FString& ManagedPackageDirectory, const FGuid& SourceId,
		const FString& AssetFamily, const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FString& OutError);
	bool Open(const UVoxelAsset& Owner, const FVoxelAssetBuild& Previous, const FVoxelAssetBuild& Staged, FString& OutError);
	bool Open(const UVoxelAsset& Owner, const FGuid& BuildId, FVoxelAssetBuild& OutPrevious, FVoxelAssetBuild& OutStaged, FString& OutError);
	bool SnapshotCurrent(TMap<FString, FString>& OutCurrent, FString& OutError) const;
	bool Checkpoint(const TSet<FString>& TouchedFiles, FString& OutError);
	bool ReadCheckpoint(TMap<FString, FString>& OutExpected, FString& OutError) const;
	bool MarkCommitted(FString& OutError);
	bool MarkRolledBack(FString& OutError);
	void DiscardFinalized();
	// Each modified filename must have a known current SHA-1, or "Absent" if
	// the commit removed it. Unknown or changed files are never overwritten.
	bool Restore(const TMap<FString, FString>& ExpectedCurrent, FString& OutError);
	const FString& GetJournalFilename() const { return JournalFilename; }

private:
	bool Finalize(const FString& State, FString& OutError);
	struct FEntry
	{
		FString Filename;
		FString BackupFilename;
		FString Hash;
		bool bExisted = false;
	};
	TArray<FEntry> Entries;
	FString JournalFilename;
	bool bFinalized = false;
};
