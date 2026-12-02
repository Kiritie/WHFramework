#include "Voxel/Task/VoxelWorkerCpuBenchmark.h"

#if WITH_EDITOR
#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "Misc/QueuedThreadPool.h"

namespace
{
	constexpr uint64 Iterations = 4000000000ull;
	constexpr uint64 InitialSeed = 0x853c49e6748fea9bull;
	struct FKernelInput { uint64 Seed; uint64 Count; };

	bool RunKernel(FKernelInput Input, uint64& Result, const TAtomic<bool>* Cancel)
	{
		uint64 State = Input.Seed;
		for (uint64 Base = 0; Base < Input.Count; Base += 65536)
		{
			if (Cancel && Cancel->Load()) return false;
			const uint64 Count = FMath::Min<uint64>(65536, Input.Count - Base);
			for (uint64 I = 0; I < Count; ++I)
			{
				State ^= State >> 27;
				State *= 0x94d049bb133111ebull;
				State ^= State << 17;
			}
		}
		Result = State;
		return true;
	}

	struct FTaskOutput { bool Success = false; uint64 Value = 0; };

	FTaskOutput RunTask(bool Remote, FKernelInput Input)
	{
		FTaskOutput Result;
		if (!Remote) { Result.Success = RunKernel(Input, Result.Value, nullptr); return Result; }
		TArray<uint8> Reply;
		FString Error;
		if (!FVoxelTerrainWorkerProcess::Request(TEXT("SyntheticCpu"),
			MakeArrayView(reinterpret_cast<const uint8*>(&Input), int32(sizeof(Input))), Reply, Error, nullptr) ||
			Reply.Num() != sizeof(Result.Value))
		{
			UE_LOG(LogTemp, Error, TEXT("Voxel CPU benchmark request failed: %s"), *Error);
			return Result;
		}
		FMemory::Memcpy(&Result.Value, Reply.GetData(), sizeof(Result.Value));
		Result.Success = true;
		return Result;
	}

	bool RunRound(FQueuedThreadPool& Pool, bool Remote, int32 Round, TArray<uint64>& Values)
	{
		const TCHAR* Mode = Remote ? TEXT("Worker") : TEXT("Editor");
		const int32 Count = Pool.GetNumThreads();
		TArray<TFuture<FTaskOutput>> Tasks;
		Tasks.Reserve(Count);
		Values.Reset(Count);
		UE_LOG(LogTemp, Display, TEXT("Voxel CPU benchmark begin: mode=%s round=%d threads=%d iterationsPerThread=%llu"),
			Mode, Round, Count, Iterations);
		const double Start = FPlatformTime::Seconds();
		for (int32 Lane = 0; Lane < Count; ++Lane)
			Tasks.Add(AsyncPool(Pool, [Remote, Lane] { return RunTask(Remote, {InitialSeed + uint64(Lane), Iterations}); }));
		bool Ok = true;
		uint64 Checksum = 0;
		for (auto& Task : Tasks)
		{
			const auto Result = Task.Get();
			Ok &= Result.Success;
			Values.Add(Result.Value);
			Checksum = Checksum * 1099511628211ull + Result.Value;
		}
		UE_LOG(LogTemp, Display, TEXT("Voxel CPU benchmark end: mode=%s round=%d seconds=%.6f checksum=%016llx"),
			Mode, Round, FPlatformTime::Seconds() - Start, Checksum);
		return Ok;
	}

	bool BenchmarkScheduled = false;
}

bool FVoxelWorkerCpuBenchmark::Execute(TConstArrayView<uint8> Input, TArray<uint8>& Output, FString& Error, const TAtomic<bool>* Cancel)
{
	if (Input.Num() != sizeof(FKernelInput)) { Error = TEXT("Invalid CPU benchmark input"); return false; }
	FKernelInput Job;
	FMemory::Memcpy(&Job, Input.GetData(), sizeof(Job));
	if (Job.Count > Iterations) { Error = TEXT("CPU benchmark input exceeds workload"); return false; }
	uint64 Value = 0;
	if (!RunKernel(Job, Value, Cancel)) { Error = TEXT("Canceled"); return false; }
	Output.SetNumUninitialized(sizeof(Value));
	FMemory::Memcpy(Output.GetData(), &Value, sizeof(Value));
	return true;
}

void FVoxelWorkerCpuBenchmark::Schedule(TSharedPtr<FQueuedThreadPool> Pool)
{
	check(IsInGameThread());
	if (!Pool || BenchmarkScheduled || IsRunningCommandlet() || FVoxelTerrainWorkerProcess::IsConfigured()) return;
	BenchmarkScheduled = true;
	FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([Pool](float)
	{
		if (FVoxelTerrainWorkerProcess::IsConfigured()) { BenchmarkScheduled = false; return false; }
		FVoxelTerrainWorkerProcess::Start();
		Async(EAsyncExecution::Thread, [Pool]
		{
			const FKernelInput Warmup{InitialSeed, 1000000};
			const auto Local = RunTask(false, Warmup);
			const auto Remote = RunTask(true, Warmup);
			bool Ok = Local.Success && Remote.Success && Local.Value == Remote.Value;
			TArray<uint64> Reference;
			for (int32 Round = 1; Ok && Round <= 3; ++Round)
			{
				for (int32 Pass = 0; Ok && Pass < 2; ++Pass)
				{
					TArray<uint64> Values;
					const bool RunRemote = ((Round + Pass) % 2) == 0;
					Ok = RunRound(*Pool, RunRemote, Round, Values);
					if (Reference.IsEmpty()) Reference = Values;
					else Ok &= Values == Reference;
				}
			}
			AsyncTask(ENamedThreads::GameThread, [Ok]
			{
				FVoxelTerrainWorkerProcess::Stop();
				BenchmarkScheduled = false;
				UE_LOG(LogTemp, Display, TEXT("Voxel CPU benchmark finished: success=%d"), Ok ? 1 : 0);
			});
		});
		return false;
	}), 20.0f);
}
#endif
