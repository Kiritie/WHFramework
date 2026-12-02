#include "Voxel/Task/VoxelTerrainWorkerTopology.h"

#include "Misc/ScopeExit.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Voxel/Generation/Climate/VoxelClimateGenerator.h"
#include "Voxel/Generation/Hydrology/VoxelHydrology.h"
#include "Voxel/Generation/Terrain/VoxelTerrainGenerator.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationRecipeCodec.h"
#include "Voxel/Task/VoxelTerrainWorkerComponent.h"

namespace
{
	constexpr uint32 RequestTag = 0x32515448;
	constexpr uint32 ResultTag = 0x32525448;
	constexpr int32 HeaderBytes = sizeof(uint32) + 3 * sizeof(uint64) + 2 * sizeof(int32);

	bool Fail(FString& OutError, const TCHAR* Message)
	{
		OutError = Message;
		return false;
	}

	bool Canceled(const TAtomic<bool>* InCancel, FString& OutError)
	{
		if (!InCancel || !InCancel->Load()) return false;
		OutError = TEXT("Canceled");
		return true;
	}

	void WriteHeader(FMemoryWriter& Writer, uint32 Tag, uint64 RecipeHash, uint64 Epoch, uint64 Generation, FIntPoint Coordinate)
	{
		Writer << Tag << RecipeHash << Epoch << Generation << Coordinate.X << Coordinate.Y;
	}

	bool ReadHeader(FMemoryReaderView& Reader, uint32 ExpectedTag, uint64& RecipeHash,
		uint64& Epoch, uint64& Generation, FVoxelHydrologyRegionKey& Key, FString& OutError)
	{
		uint32 Tag = 0;
		Reader << Tag << RecipeHash << Epoch << Generation << Key.Coordinate.X << Key.Coordinate.Y;
		if (Reader.IsError() || Tag != ExpectedTag || !Epoch || !Generation)
			return Fail(OutError, TEXT("InvalidResource: terrain topology protocol header"));
		return true;
	}

	bool ReadCount(FMemoryReaderView& Reader, int32 Maximum, int32 MinimumEntryBytes,
		int32& Count, FString& OutError)
	{
		Reader << Count;
		if (Reader.IsError() || Count < 0 || Count > Maximum ||
			int64(Count) * MinimumEntryBytes > Reader.TotalSize() - Reader.Tell())
			return Fail(OutError, TEXT("InvalidResource: terrain topology record count"));
		return true;
	}

	bool WriteTopology(FVoxelHydrologyPlan& Plan, uint64 RecipeHash, uint64 Epoch, uint64 Generation, TArray<uint8>& OutResponse,
		FString& OutError, const TAtomic<bool>* InCancel)
	{
		const int32 Count = Plan.Grid.GroundPlane.Num();
		int64 PayloadBytes = HeaderBytes + 2 * sizeof(int32) + sizeof(uint64) + int64(Count) * 8 +
			int64(Plan.Grid.OceanOutlets.Num()) * 8 + int64(Plan.Lakes.Num()) * 44;
		for (const auto& Lake : Plan.Lakes) PayloadBytes += int64(Lake.Cells.Num()) * 8;
		if (PayloadBytes >= MAX_int32) return Fail(OutError, TEXT("Oversized: terrain topology result"));
		TArray<uint8> Bytes;
		Bytes.Reserve(int32(PayloadBytes));
		FMemoryWriter Writer(Bytes);
		WriteHeader(Writer, ResultTag, RecipeHash, Epoch, Generation, Plan.Key.Coordinate);
		Writer.Serialize(Plan.Grid.GroundPlane.GetData(), int64(Count) * sizeof(int32));
		Writer.Serialize(Plan.Grid.RainWeight.GetData(), int64(Count) * sizeof(uint32));
		int32 Outlets = Plan.Grid.OceanOutlets.Num();
		Writer << Outlets;
		// Emit outlets in cell order so allocation and hash-table layout cannot change the fingerprint.
		for (int32 Index = 0; Index < Count; ++Index)
		{
			if ((Index & 4095) == 0 && Canceled(InCancel, OutError)) return false;
			if (int32* Plane = Plan.Grid.OceanOutlets.Find(uint32(Index))) Writer << Index << *Plane;
		}
		int32 Lakes = Plan.Lakes.Num();
		Writer << Lakes;
		for (auto& Lake : Plan.Lakes)
		{
			if (Canceled(InCancel, OutError)) return false;
			int32 Cells = Lake.Cells.Num();
			Writer << Lake.Id.High << Lake.Id.Low << Lake.OwnerRegion.Coordinate.X << Lake.OwnerRegion.Coordinate.Y
				<< Lake.WaterZ << Lake.Certificate.WaterCells << Lake.Certificate.ClosedEdges << Lake.Certificate.ConnectorEdges << Cells;
			for (int32 I = 0; I < Cells; ++I)
			{
				if ((I & 4095) == 0 && Canceled(InCancel, OutError)) return false;
				Writer << Lake.Cells[I].X << Lake.Cells[I].Y;
			}
		}
		uint64 Fingerprint = FVoxelGenerationRecipeCodec::Hash(Bytes);
		Writer << Fingerprint;
		if (Writer.IsError()) return Fail(OutError, TEXT("InvalidResource: terrain topology serialization failed"));
		OutResponse = MoveTemp(Bytes);
		OutError.Reset();
		return true;
	}
}

bool FVoxelTerrainWorkerTopology::EncodeRequest(const FVoxelGenerationRecipe& InRecipe, const FVoxelHydrologyRegionKey& InKey,
	uint64 Epoch, uint64 Generation, TArray<uint8>& OutRequest, FString& OutError)
{
	TArray<uint8> FrozenRecipe;
	if (!FVoxelGenerationRecipeCodec::Encode(InRecipe, FrozenRecipe, OutError)) return false;
	if (FVoxelGenerationRecipeCodec::Hash(FrozenRecipe) != InRecipe.RecipeHash)
		return Fail(OutError, TEXT("InvalidResource: terrain worker requires the frozen recipe hash"));
	TArray<uint8> Bytes;
	Bytes.Reserve(HeaderBytes + FrozenRecipe.Num());
	FMemoryWriter Writer(Bytes);
	WriteHeader(Writer, RequestTag, InRecipe.RecipeHash, Epoch, Generation, InKey.Coordinate);
	Writer.Serialize(FrozenRecipe.GetData(), FrozenRecipe.Num());
	if (Writer.IsError()) return Fail(OutError, TEXT("InvalidResource: terrain topology request serialization failed"));
	OutRequest = MoveTemp(Bytes);
	OutError.Reset();
	return true;
}

bool FVoxelTerrainWorkerTopology::Execute(FVoxelTerrainWorkerComponent& Service, TConstArrayView<uint8> InRequest, TArray<uint8>& OutResponse,
	FString& OutError, const TAtomic<bool>* InCancel)
{
	if (Canceled(InCancel, OutError)) return false;
	FMemoryReaderView Reader(FMemoryView(InRequest.GetData(), InRequest.Num()));
	uint64 RecipeHash = 0, Epoch = 0, Generation = 0;
	FVoxelHydrologyRegionKey Key;
	if (!ReadHeader(Reader, RequestTag, RecipeHash, Epoch, Generation, Key, OutError)) return false;
	TSharedPtr<const FVoxelHydrologyPlan, ESPMode::ThreadSafe> Plan;
	if (!Service.GetTopology(RecipeHash, Epoch, Generation, InRequest.RightChop(HeaderBytes), Key, Plan, OutError, InCancel)) return false;
	return WriteTopology(const_cast<FVoxelHydrologyPlan&>(*Plan), RecipeHash, Epoch, Generation, OutResponse, OutError, InCancel);
}

bool FVoxelTerrainWorkerTopology::DecodeResult(TConstArrayView<uint8> InResponse, const FVoxelGenerationRecipe& InExpectedRecipe,
	const FVoxelHydrologyRegionKey& InExpectedKey, uint64 Epoch, uint64 Generation, FVoxelHydrologyPlan& OutPlan, FString& OutError, const TAtomic<bool>* InCancel)
{
	if (Canceled(InCancel, OutError)) return false;
	if (InResponse.Num() < HeaderBytes + int32(sizeof(uint64))) return Fail(OutError, TEXT("InvalidResource: truncated terrain topology"));
	const auto Body = InResponse.LeftChop(sizeof(uint64));
	FMemoryReaderView Trailer(FMemoryView(InResponse.GetData() + Body.Num(), sizeof(uint64)));
	uint64 Fingerprint = 0;
	Trailer << Fingerprint;
	if (FVoxelGenerationRecipeCodec::Hash(Body) != Fingerprint) return Fail(OutError, TEXT("InvalidResource: terrain topology fingerprint mismatch"));
	FMemoryReaderView Reader(FMemoryView(Body.GetData(), Body.Num()));
	uint64 RecipeHash = 0;
	FVoxelHydrologyPlan Plan;
	ON_SCOPE_EXIT
	{
		if (auto* Scope = FVoxelGenerationAllocationScope::Get())
		{
			const uint64 RemainingBytes = Plan.GetAllocatedBytes();
			Plan = {};
			Scope->ReleaseRetainedBytes(RemainingBytes);
		}
	};
	uint64 ReturnedEpoch = 0, ReturnedGeneration = 0;
	if (!ReadHeader(Reader, ResultTag, RecipeHash, ReturnedEpoch, ReturnedGeneration, Plan.Key, OutError)) return false;
	if (ReturnedEpoch != Epoch || ReturnedGeneration != Generation || !(Plan.Key == InExpectedKey) || RecipeHash != InExpectedRecipe.RecipeHash)
		return Fail(OutError, TEXT("InvalidResource: terrain topology belongs to a different request"));
	if (!FVoxelHydrologyGenerator::DescribeTopology(Plan.Key, InExpectedRecipe.Settings, Plan.Grid, Plan.CoreMin, Plan.CoreMax, OutError)) return false;
	const int32 Count = Plan.Grid.Width * Plan.Grid.Height;
	if (int64(Count) * (sizeof(int32) + sizeof(uint32)) > uint64(Reader.TotalSize() - Reader.Tell()))
		return Fail(OutError, TEXT("InvalidResource: truncated terrain topology grids"));
	if (!VoxelGenerationAllocation::RetainArray(Plan.Grid.GroundPlane, Count, OutError) ||
		!VoxelGenerationAllocation::RetainArray(Plan.Grid.RainWeight, Count, OutError)) return false;
	Plan.Grid.GroundPlane.SetNumUninitialized(Count);
	Plan.Grid.RainWeight.SetNumUninitialized(Count);
	Reader.Serialize(Plan.Grid.GroundPlane.GetData(), int64(Count) * sizeof(int32));
	Reader.Serialize(Plan.Grid.RainWeight.GetData(), int64(Count) * sizeof(uint32));
	int32 Outlets = 0;
	if (!ReadCount(Reader, Count, 8, Outlets, OutError) || !VoxelGenerationAllocation::RetainMap(Plan.Grid.OceanOutlets, Outlets, OutError)) return false;
	int32 Previous = INDEX_NONE;
	for (int32 I = 0; I < Outlets; ++I)
	{
		if ((I & 4095) == 0 && Canceled(InCancel, OutError)) return false;
		int32 Index = 0, Plane = 0;
		Reader << Index << Plane;
		if (Index <= Previous || Index >= Count) return Fail(OutError, TEXT("InvalidResource: invalid terrain topology outlet"));
		Plan.Grid.OceanOutlets.Add(uint32(Index), Plane);
		Previous = Index;
	}
	int32 Lakes = 0;
	if (!ReadCount(Reader, Count, 44, Lakes, OutError) || !VoxelGenerationAllocation::RetainArray(Plan.Lakes, Lakes, OutError)) return false;
	for (int32 I = 0; I < Lakes; ++I)
	{
		if (Canceled(InCancel, OutError)) return false;
		auto& Lake = Plan.Lakes.AddDefaulted_GetRef();
		Reader << Lake.Id.High << Lake.Id.Low << Lake.OwnerRegion.Coordinate.X << Lake.OwnerRegion.Coordinate.Y
			<< Lake.WaterZ << Lake.Certificate.WaterCells << Lake.Certificate.ClosedEdges << Lake.Certificate.ConnectorEdges;
		int32 Cells = 0;
		if (!ReadCount(Reader, Count, 8, Cells, OutError)) return false;
		if (!Lake.Id.IsValid() || !(Lake.OwnerRegion == InExpectedKey) || Cells < 1 ||
			(I && !(Plan.Lakes[I - 1].Id < Lake.Id))) return Fail(OutError, TEXT("InvalidResource: invalid terrain topology lake"));
		if (!VoxelGenerationAllocation::RetainArray(Lake.Cells, Cells, OutError)) return false;
		for (int32 J = 0; J < Cells; ++J)
		{
			if ((J & 4095) == 0 && Canceled(InCancel, OutError)) return false;
			auto& Cell = Lake.Cells.AddDefaulted_GetRef();
			Reader << Cell.X << Cell.Y;
		}
	}
	if (Reader.IsError() || Reader.Tell() != Reader.TotalSize()) return Fail(OutError, TEXT("InvalidResource: invalid terrain topology payload length"));
	if (!Plan.BuildSpatialIndex(OutError, InCancel) || Canceled(InCancel, OutError)) return false;
	OutPlan = MoveTemp(Plan);
	OutError.Reset();
	return true;
}
