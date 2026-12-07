#pragma once

#include "CoreMinimal.h"
#include "UObject/PrimaryAssetId.h"
#include "Voxel/Save/VoxelDeltaTypes.h"

class FVoxelSceneObjectRegistry;
class FVoxelShapeRegistry;
class FVoxelWorldRuntime;
class UInventoryModule;
class UVoxelModule;
struct FInventoryCommandResult;
struct FVoxelRegistrySnapshot;
struct FVoxelRuntimeDefinition;
struct FVoxelOverlaySnapshotSet;

/** Frozen scene editing scope; coordinates are relative to Origin and Max is exclusive. */
struct WHFRAMEWORK_API FVoxelSceneEditContext
{
	FIntVector Origin = FIntVector::ZeroValue;
	FIntVector Min = FIntVector::ZeroValue;
	FIntVector Max = FIntVector::ZeroValue;
	TArray<FPrimaryAssetId> AllowedTypes;
	int32 MaxCells = 4096;
	FString WorldContextJson;
	FString ObjectContextJson;
	TSet<FString> AllowedObjects;
	TMap<FGuid, uint64> ObservedObjects;
	double BlockSizeCm = 0.0;
	bool bHasWorldContext = false;
	bool bObservedCellsComplete = false;
	TMap<FIntVector, FVoxelBlockState> ObservedCells;
};

struct WHFRAMEWORK_API FVoxelSceneSnapshot
{
	FString Json;
	TMap<FIntVector, FVoxelBlockState> ObservedCells;
};

struct WHFRAMEWORK_API FVoxelSceneEditVersion
{
	FGuid InventoryWorldEpoch;
	uint64 VoxelWorldEpoch = 0;
	uint64 RegistryHash = 0;
};

/** Shared validation for edits to ordinary voxel scene blocks. */
class WHFRAMEWORK_API FVoxelSceneEditing
{
public:
	static TArray<uint16> GetValidStateExamples(const FVoxelRegistrySnapshot& InRegistry, const FVoxelRuntimeDefinition& InDefinition);
	static bool BuildSchema(const TArray<FPrimaryAssetId>& InAllowedTypes, FString& OutJson, bool bIncludeObjects = false);
	static bool ValidateContext(const FVoxelSceneEditContext& InContext, const FVoxelRegistrySnapshot& InRegistry, TMap<FString, uint16>& OutTypes, FString& OutError);
	static bool BuildPlan(const FVoxelSceneEditContext& InContext, const FVoxelRegistrySnapshot& InRegistry, const FVoxelWorldRuntime& InWorld, const FVoxelShapeRegistry& InShapes, const FString& InArguments, TArray<FVoxelCellEdit>& OutCells, FString& OutSummary, FString& OutError);
	static bool MakeSnapshot(const FIntVector& InOrigin, const FVoxelRegistrySnapshot& InRegistry, const FVoxelOverlaySnapshotSet& InSnapshot, const TArray<FVoxelCellEdit>& InCells, FVoxelSceneSnapshot& OutSnapshot, FString& OutError, const TAtomic<bool>* InCancelled = nullptr);
	static bool ValidatePlainBlocks(const FVoxelRegistrySnapshot& InRegistry, const FVoxelWorldRuntime& InWorld, const TArray<FVoxelCellEdit>& InCells, FString& OutError);
	static bool ValidateCandidate(const FVoxelRegistrySnapshot& InRegistry, const FVoxelWorldRuntime& InWorld, const FVoxelShapeRegistry& InShapes, const TArray<FVoxelCellEdit>& InCells, FString& OutError);
	static bool Submit(UVoxelModule& InVoxel, UInventoryModule& InInventory, const FVoxelSceneEditVersion& InVersion, const TArray<FVoxelCellEdit>& InCells, FInventoryCommandResult& OutResult, FString& OutError);
};
