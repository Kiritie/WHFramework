#include "Voxel/Prefabs/VoxelPrefabExportAsync.h"

#include "Voxel/Prefabs/VoxelPrefabEditCapture.h"
#include "Voxel/VoxelModule.h"
#include "Voxel/VoxelModuleStatics.h"

UVoxelPrefabExportAsync* UVoxelPrefabExportAsync::ExportVoxelPrefabAsync(const UObject* WorldContextObject)
{
	UVoxelPrefabExportAsync* Action = NewObject<UVoxelPrefabExportAsync>();
	Action->Module = UVoxelModuleStatics::GetVoxelModule(WorldContextObject);
	Action->RegisterWithGameInstance(WorldContextObject);
	return Action;
}

void UVoxelPrefabExportAsync::Activate()
{
	UVoxelModule* Voxel = Module.Get();
	FString Error;
	if (Voxel)
	{
		const TWeakObjectPtr<UVoxelPrefabExportAsync> WeakThis(this);
		CaptureJob = FVoxelPrefabEditCapture::Start(*Voxel, [WeakThis](bool bSuccess, TArray<FVoxelCellEdit> Cells, TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe> Snapshot, FString Message)
		{
			UVoxelPrefabExportAsync* Action = WeakThis.Get();
			if (!Action || Action->bFinished) return;
			Action->CaptureJob.Reset();
			FVoxelPrefabSaveData Prefab;
			UVoxelModule* Current = Action->Module.Get();
			if (bSuccess && Current && Snapshot) bSuccess = Current->BuildPrefabFromEdits(Cells, *Snapshot, Prefab, Message);
			else if (Message.IsEmpty()) Message = TEXT("The voxel world is unavailable.");
			Action->bFinished = true;
			Action->Completed.Broadcast(bSuccess, Prefab, Message);
			Action->SetReadyToDestroy();
		}, Error);
		if (CaptureJob.IsValid()) return;
	}
	if (Error.IsEmpty()) Error = TEXT("The voxel world is unavailable.");
	bFinished = true;
	Completed.Broadcast(false, FVoxelPrefabSaveData(), Error);
	SetReadyToDestroy();
}

void UVoxelPrefabExportAsync::Cancel()
{
	if (bFinished) return;
	if (CaptureJob.IsValid()) CaptureJob->Cancel();
	CaptureJob.Reset();
	bFinished = true;
	Completed.Broadcast(false, FVoxelPrefabSaveData(), TEXT("Prefab export cancelled."));
	SetReadyToDestroy();
}
