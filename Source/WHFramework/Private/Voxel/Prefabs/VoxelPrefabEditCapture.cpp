#include "Voxel/Prefabs/VoxelPrefabEditCapture.h"

#include "Async/Async.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Runtime/VoxelFineOverlayRead.h"
#include "Voxel/VoxelModule.h"

TSharedPtr<FVoxelPrefabEditCapture, ESPMode::ThreadSafe> FVoxelPrefabEditCapture::Start(UVoxelModule& InModule, FCompletion InCompletion, FString& OutError)
{
	check(IsInGameThread());
	if (!InModule.IsReady() || !InModule.GetRuntime() || InModule.GetManifest().TerrainType != EVoxelTerrainType::Superflat || !InCompletion)
	{
		OutError = TEXT("Prefab capture requires a ready superflat world and a completion callback.");
		return nullptr;
	}
	constexpr int32 Limit = VoxelBlock::MaxAbsCoordinate;
	const FVoxelGenerationBounds Bounds{FIntVector(-Limit, -Limit, 0), FIntVector(Limit, Limit, Limit)};
	FVoxelFineOverlayCapture Capture;
	if (!InModule.CaptureFineOverlays(Bounds, Capture, OutError)) return nullptr;
	const TSharedRef<FVoxelPrefabEditCapture, ESPMode::ThreadSafe> Job = MakeShared<FVoxelPrefabEditCapture, ESPMode::ThreadSafe>();
	const TWeakObjectPtr<UVoxelModule> WeakModule(&InModule);
	Async(EAsyncExecution::ThreadPool, [Job, WeakModule, Capture = MoveTemp(Capture), Completion = MoveTemp(InCompletion)]() mutable
	{
		FString Error;
		FVoxelFineOverlayRead Reader;
		FVoxelFineOverlayReadResult ReadResult;
		bool bComplete = false;
		bool bSuccess = Reader.Initialize(MoveTemp(Capture), Error) && Reader.Advance(MAX_int32, Job->bCancelled, bComplete, Error) && bComplete && Reader.TakeResult(ReadResult);
		if (!bSuccess && Error.IsEmpty()) Error = Job->bCancelled.Load() ? TEXT("Prefab capture cancelled.") : TEXT("Prefab capture could not obtain resources for all modified sections.");
		TArray<FVoxelCellEdit> Cells;
		if (bSuccess && ReadResult.Snapshot)
		{
			ReadResult.Snapshot->Visit([&](const FIntVector& Section, const FVoxelOverlaySnapshot& Overlay)
			{
				for (const TPair<int32, FVoxelBlockState>& Pair : Overlay.Blocks)
				{
					if (!bSuccess || Job->bCancelled.Load()) return;
					if (Pair.Key < 0 || Pair.Key >= VoxelBlock::Volume)
					{
						Error = TEXT("A committed prefab edit has an invalid cell index.");
						bSuccess = false;
						return;
					}
					const FIntVector Position = VoxelCoord::Origin(FVoxelSectionKey{Section.X, Section.Y, Section.Z}) + VoxelCoord::Unlinear(uint16(Pair.Key));
					if (Position.Z < 0 || !VoxelCoord::IsValid(Position)) continue;
					FVoxelCellEdit& Cell = Cells.AddDefaulted_GetRef();
					Cell.Position = Position;
					Cell.Value = Pair.Value;
				}
			});
			if (bSuccess && !Job->bCancelled.Load())
			{
				Cells.Sort([](const FVoxelCellEdit& A, const FVoxelCellEdit& B)
				{
					return A.Position.X != B.Position.X ? A.Position.X < B.Position.X : A.Position.Y != B.Position.Y ? A.Position.Y < B.Position.Y : A.Position.Z < B.Position.Z;
				});
			}
		}
		AsyncTask(ENamedThreads::GameThread, [Job, WeakModule, Completion = MoveTemp(Completion), ReadResult = MoveTemp(ReadResult), Cells = MoveTemp(Cells), Error = MoveTemp(Error), bSuccess]() mutable
		{
			if (Job->bCancelled.Load()) return;
			UVoxelModule* Module = WeakModule.Get();
			if (!bSuccess || !Module || !Module->IsReady() || !Module->IsOverlayReadCurrent(ReadResult))
			{
				Completion(false, {}, nullptr, Error.IsEmpty() ? TEXT("The world changed while reading prefab edits; try again.") : MoveTemp(Error));
				return;
			}
			Completion(true, MoveTemp(Cells), MoveTemp(ReadResult.Snapshot), FString());
		});
	});
	OutError.Reset();
	return Job;
}

void FVoxelPrefabEditCapture::Cancel()
{
	bCancelled.Store(true);
}
