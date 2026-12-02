#include "Voxel/VoxelTerrainWorkerCommandlet.h"
#include "Voxel/Task/VoxelTerrainWorkerProcess.h"
#include "Voxel/Task/VoxelTerrainWorkerTopology.h"
#include "Voxel/Task/VoxelTerrainWorkerComponent.h"
#include "Voxel/Task/VoxelWorkerCpuBenchmark.h"
#include "Features/IModularFeatures.h"
#include "Misc/ScopeExit.h"

UVoxelTerrainWorkerCommandlet::UVoxelTerrainWorkerCommandlet()
{
	IsClient = false;
	IsServer = false;
	IsEditor = true;
	LogToConsole = false;
}

int32 UVoxelTerrainWorkerCommandlet::Main(const FString& Parameters)
{
	FVoxelTerrainWorkerComponent Service;
	class FTopologyOperation final : public IVoxelTerrainWorkerOperation
	{
	public:
		explicit FTopologyOperation(FVoxelTerrainWorkerComponent& InService) : Service(InService) {}
		virtual FName OperationName() const override { return TEXT("HydrologyTopology"); }
		virtual bool Execute(TConstArrayView<uint8> Input, TArray<uint8>& Output, FString& Error, const TAtomic<bool>* Cancel) override
		{
			return FVoxelTerrainWorkerTopology::Execute(Service, Input, Output, Error, Cancel);
		}
	private:
		FVoxelTerrainWorkerComponent& Service;
	};
	class FComponentOperation final : public IVoxelTerrainWorkerOperation
	{
	public:
		explicit FComponentOperation(FVoxelTerrainWorkerComponent& InService) : Component(InService) {}
		virtual FName OperationName() const override { return TEXT("HydrologyComponent"); }
		virtual bool Execute(TConstArrayView<uint8> Input, TArray<uint8>& Output, FString& Error, const TAtomic<bool>* Cancel) override
		{
			return Component.Execute(Input, Output, Error, Cancel);
		}
	private:
		FVoxelTerrainWorkerComponent& Component;
	};
	FVoxelWorkerCpuBenchmark Cpu;
	IModularFeatures::Get().RegisterModularFeature(Cpu.FeatureName(), &Cpu);
	ON_SCOPE_EXIT { IModularFeatures::Get().UnregisterModularFeature(Cpu.FeatureName(), &Cpu); };
	FComponentOperation Components(Service);
	IModularFeatures::Get().RegisterModularFeature(Components.FeatureName(), &Components);
	ON_SCOPE_EXIT { IModularFeatures::Get().UnregisterModularFeature(Components.FeatureName(), &Components); };
	FTopologyOperation Topology(Service);
	IModularFeatures::Get().RegisterModularFeature(Topology.FeatureName(), &Topology);
	ON_SCOPE_EXIT { IModularFeatures::Get().UnregisterModularFeature(Topology.FeatureName(), &Topology); };
	return FVoxelTerrainWorkerProcess::Serve(Parameters);
}
