#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintAsyncActionBase.h"
#include "Voxel/VoxelModuleTypes.h"
#include "VoxelPrefabExportAsync.generated.h"

class FVoxelPrefabEditCapture;
class UVoxelModule;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FVoxelPrefabExportCompleted, bool, bSuccess, const FVoxelPrefabSaveData&, Prefab, const FString&, Error);

/** Exports all modified superflat cells without reading persisted sections on the game thread. */
UCLASS()
class WHFRAMEWORK_API UVoxelPrefabExportAsync : public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "Voxel|Prefab", meta = (BlueprintInternalUseOnly = "true", WorldContext = "WorldContextObject"))
	static UVoxelPrefabExportAsync* ExportVoxelPrefabAsync(const UObject* WorldContextObject);

	UPROPERTY(BlueprintAssignable)
	FVoxelPrefabExportCompleted Completed;

	virtual void Activate() override;

	UFUNCTION(BlueprintCallable, Category = "Voxel|Prefab")
	void Cancel();

private:
	TWeakObjectPtr<UVoxelModule> Module;
	TSharedPtr<FVoxelPrefabEditCapture, ESPMode::ThreadSafe> CaptureJob;
	bool bFinished = false;
};
