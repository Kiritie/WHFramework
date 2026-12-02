#include "Voxel/Task/VoxelTerrainWorkerComponent.h"

#include "HAL/PlatformProcess.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopeLock.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Voxel/Generation/Climate/VoxelClimateGenerator.h"
#include "Voxel/Generation/Hydrology/VoxelHydrologyComponent.h"
#include "Voxel/Generation/Terrain/VoxelTerrainGenerator.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelGenerationBinding.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationPlanCache.h"
#include "Voxel/Generation/VoxelGenerationPlanningRead.h"
#include "Voxel/Generation/VoxelGenerationRecipeCodec.h"
#include "Voxel/Generation/VoxelHydrologyWait.h"
#include "Voxel/Task/VoxelTerrainResources.h"
#include "Voxel/Task/VoxelTerrainWorkerProcess.h"

namespace VoxelWorkerComponent
{
	constexpr uint32 RequestTag = 0x32514348;
	constexpr uint32 ReplyTag = 0x32524348;

	struct FIdentity
	{
		uint64 Recipe = 0;
		uint64 Epoch = 0;
		uint64 Generation = 0;
		FVoxelHydrologyRegionKey Key;
		uint8 Detail = 0;
		bool operator==(const FIdentity&) const = default;

		bool Serialize(FArchive& Ar, uint32 ExpectedTag)
		{
			uint32 Tag = ExpectedTag;
			Ar << Tag << Recipe << Epoch << Generation << Key.Coordinate.X << Key.Coordinate.Y << Detail;
			return !Ar.IsError() && Tag == ExpectedTag && Epoch && Generation && Detail <= uint8(EVoxelHydrologyChannelDetail::WaterProfile);
		}
	};

	bool Stop(const TAtomic<bool>* Cancel)
	{
		return IsEngineExitRequested() || (Cancel && Cancel->Load());
	}

	bool ErrorResult(FString& Error, const TCHAR* Text)
	{
		Error = Text;
		return false;
	}

	template<typename T, typename F>
	bool Array(FArchive& Ar, TArray<T>& Values, int32 MinimumBytes, F&& Element, FString& Error, const TAtomic<bool>* Cancel)
	{
		int32 Num = Values.Num();
		Ar << Num;
		if (Ar.IsLoading())
		{
			if (Ar.IsError() || Num < 0 || int64(Num) * MinimumBytes > Ar.TotalSize() - Ar.Tell())
				return ErrorResult(Error, TEXT("InvalidResource: river component array length"));
			if (!VoxelGenerationAllocation::RetainArray(Values, Num, Error)) return false;
			Values.SetNum(Num);
		}
		for (int32 I = 0; I < Num; ++I)
		{
			if ((I & 1023) == 0 && Stop(Cancel)) return ErrorResult(Error, TEXT("Canceled"));
			if (!Element(Values[I]) || Ar.IsError()) return false;
		}
		return !Ar.IsError();
	}
}

bool FVoxelTerrainWorkerComponent::SerializeBody(FArchive& Ar, FVoxelHydrologyRiverComponent& Component,
	FString& Error, const TAtomic<bool>* Cancel)
{
	using namespace VoxelWorkerComponent;
	auto XY = [&](FIntPoint& P) { Ar << P.X << P.Y; return !Ar.IsError(); };
	auto& Plan = Component.Plan;
	Ar << Component.Key.X << Component.Key.Y << Component.Fingerprint << Component.TotalRainWeight
		<< Component.IncomingRainWeight << Component.ReceivedRainWeight << Component.ExportedRainWeight;
	if (!Array(Ar, Component.DrainageCells, 8, XY, Error, Cancel) ||
		!Array(Ar, Component.PathSegments, 16, [&](auto& S) { return XY(S.From) && XY(S.To); }, Error, Cancel)) return false;
	Ar << Plan.Grid.CellSize << Plan.RiverSeed << Plan.RiverShapeSmoothingPasses << Plan.RiverMeanderStrength
		<< Plan.RiverMeanderFrequency << Plan.RiverMeanderOctaves << Plan.RiverMaxMeanderAngle
		<< Plan.bCompleteRiverIndex << Plan.bMacroAuthoritative << Plan.CoreMin << Plan.CoreMax;
	auto Point = [&](auto& P)
	{
		Ar << P.Position << P.WaterZ << P.BedHalfWidth << P.WaterHalfWidth << P.BankWidth << P.ShoreWidth << P.Depth << P.Accumulation;
		return !Ar.IsError();
	};
	auto River = [&](FVoxelRiverRoute& R)
	{
		Ar << R.Id.High << R.Id.Low << R.OwnerRegion.Coordinate << R.bContinuation << R.Min << R.Max;
		if (!Array(Ar, R.Points, 40, Point, Error, Cancel)) return false;
		if (!Array(Ar, R.ShapePoints, 44, [&](auto& P) { Ar << P.bAnchor; return Point(P); }, Error, Cancel)) return false;
		return Array(Ar, R.MeanderPoints, 62, [&](auto& P)
		{
			Ar << P.bAnchor << P.MeanderOffset << P.Curvature << P.bWalkableMargins;
			Ar << P.LeftBankBias << P.RightBankBias << P.TerrainWaterCapZ;
			return Point(P);
		}, Error, Cancel);
	};
	if (!Array(Ar, Plan.Rivers, 52, River, Error, Cancel) ||
		!Array(Ar, Plan.Waterfalls, 44, [&](auto& F)
		{ Ar << F.Id.High << F.Id.Low << F.Upstream << F.Downstream << F.HalfWidthCells; return !Ar.IsError(); }, Error, Cancel)) return false;

	// The staged component builder computes its spatial buckets incrementally. Preserve the certified index.
	auto& Buckets = Plan.RiverSegmentsByHydrologyCell;
	auto References = [&](auto& Refs)
	{
		return Array(Ar, Refs, 8, [&](auto& Ref)
		{
			Ar << Ref.RiverIndex << Ref.ShapePointIndex;
			return !Ar.IsError() && (!Ar.IsLoading() || (Plan.Rivers.IsValidIndex(Ref.RiverIndex) &&
				Plan.Rivers[Ref.RiverIndex].MeanderPoints.IsValidIndex(Ref.ShapePointIndex)));
		}, Error, Cancel);
	};
	int32 Num = Buckets.Num();
	Ar << Num;
	if (Ar.IsLoading())
	{
		if (Ar.IsError() || Num < 0 || int64(Num) * 12 > Ar.TotalSize() - Ar.Tell())
			return ErrorResult(Error, TEXT("InvalidResource: river component spatial index"));
		if (!VoxelGenerationAllocation::RetainMap(Buckets, Num, Error)) return false;
		for (int32 I = 0; I < Num; ++I)
		{
			FIntPoint Cell;
			if (!XY(Cell) || Buckets.Contains(Cell)) return false;
			if (!References(Buckets.Add(Cell))) return false;
		}
	}
	else
	{
		for (auto& Pair : Buckets)
		{
			auto Cell = Pair.Key;
			if (!XY(Cell) || !References(Pair.Value)) return false;
		}
	}
	return !Ar.IsError();
}

struct FVoxelTerrainWorkerComponent::FWorld
{
	uint64 RecipeHash = 0, Epoch = 0, Generation = 0;
	FVoxelGenerationConsumerKey Control;
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> Config;
	TSharedPtr<const FVoxelTerrainGenerator, ESPMode::ThreadSafe> Terrain;
	TSharedPtr<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> Cache;
	FCriticalSection Maintenance;

	bool Initialize(uint64 Hash, uint64 WorldEpoch, uint64 CacheGeneration, TConstArrayView<uint8> Bytes, FString& Error)
	{
		FVoxelGenerationRecipe Recipe;
		if (!FVoxelGenerationRecipeCodec::Decode(Bytes, Recipe, Error) || Recipe.RecipeHash != Hash)
			return VoxelWorkerComponent::ErrorResult(Error, TEXT("InvalidResource: worker component recipe"));
		RecipeHash = Hash;
		Epoch = WorldEpoch;
		Generation = CacheGeneration;
		Control = FVoxelGenerationConsumerKey::Section(Epoch, FGuid::NewGuid(), 1, {}, 1);
		if (!FVoxelTerrainResources::Create({}, Control, Resources, Error)) return false;
		FVoxelGenerationRuntimeConfig Source;
		Source.Recipe = MakeShared<const FVoxelGenerationRecipe, ESPMode::ThreadSafe>(MoveTemp(Recipe));
		// Hydrology consumes frozen recipe symbols only; the worker has no host block registry.
		for (int32 I = 0; I < Source.Recipe->BlockNames.Num(); ++I)
		{
			Source.SymbolToRuntime.Add(uint16(I));
			Source.RuntimeToSymbol.Add(uint16(I));
		}
		if (!FVoxelGenerationBinding::Freeze(Source, Resources.ToSharedRef(), Control, Config, Error)) return false;
		const auto Climate = MakeShared<const FVoxelClimateGenerator, ESPMode::ThreadSafe>(Config->Recipe.ToSharedRef());
		Terrain = MakeShared<const FVoxelTerrainGenerator, ESPMode::ThreadSafe>(Config->Recipe.ToSharedRef(), Climate);
		return FVoxelGenerationPlanCache::Create(Resources.ToSharedRef(), Control, Cache, Error) &&
			Cache->BindHydrologyRecipe(RecipeHash, Config->Recipe->AlgorithmVersion, Error);
	}
	bool ReadTopology(const FVoxelHydrologyRegionKey& Key, FVoxelHydrologyPlanPtr& Out, FString& Error, const TAtomic<bool>* Cancel)
	{
		return Cache->GetOrBuildHydrologyTopology(Key, [&](FVoxelHydrologyPlan& Plan, FString& BuildError)
		{
			const FVoxelHydrologyGenerator Generator(Config->Recipe.ToSharedRef(), Terrain.ToSharedRef());
			return Generator.BuildTopology(Key, Plan, BuildError, Cancel);
		}, Out, Error, Cancel);
	}

	void RelievePressure()
	{
		FScopeLock Lock(&Maintenance);
		Cache->TickMaintenance(1024);
	}
};

TSharedPtr<FVoxelTerrainWorkerComponent::FWorld, ESPMode::ThreadSafe> FVoxelTerrainWorkerComponent::ResolveWorld(
	uint64 RecipeHash, uint64 Epoch, uint64 Generation, TConstArrayView<uint8> Recipe, FString& Error)
{
	if (!Epoch || !Generation || FVoxelGenerationRecipeCodec::Hash(Recipe) != RecipeHash)
	{
		Error = TEXT("InvalidResource: worker world identity");
		return nullptr;
	}
	FScopeLock Lock(&WorldMutex);
	if (!World || World->RecipeHash != RecipeHash || World->Epoch != Epoch || World->Generation != Generation)
	{
		auto Next = MakeShared<FWorld, ESPMode::ThreadSafe>();
		if (!Next->Initialize(RecipeHash, Epoch, Generation, Recipe, Error)) return nullptr;
		World = Next;
	}
	return World;
}

bool FVoxelTerrainWorkerComponent::GetTopology(uint64 RecipeHash, uint64 Epoch, uint64 Generation,
	TConstArrayView<uint8> Recipe, const FVoxelHydrologyRegionKey& Key, FVoxelHydrologyPlanPtr& Out,
	FString& Error, const TAtomic<bool>* Cancel)
{
	const auto Current = ResolveWorld(RecipeHash, Epoch, Generation, Recipe, Error);
	if (!Current) return false;
	const auto Consumer = FVoxelGenerationConsumerKey::Section(Epoch, FGuid::NewGuid(), 1, FIntVector(Key.Coordinate.X, Key.Coordinate.Y, 0), 1);
	FVoxelGenerationConsumerScope ConsumerScope(Consumer);
	while (!VoxelWorkerComponent::Stop(Cancel))
	{
		FVoxelHydrologyWait Wait;
		FVoxelHydrologyWaitScope WaitScope(Wait);
		if (Current->ReadTopology(Key, Out, Error, Cancel)) return true;
		if (Error.StartsWith(TEXT("CapacityBlocked"))) Current->RelievePressure();
		else if (!Error.StartsWith(TEXT("Yielded")) && !Error.StartsWith(TEXT("DependencyNotReady")) && Error != TEXT("Canceled")) return false;
		do { FPlatformProcess::SleepNoStats(0.001f); } while (Wait.IsBlocked() && !VoxelWorkerComponent::Stop(Cancel));
	}
	return VoxelWorkerComponent::ErrorResult(Error, TEXT("Canceled"));
}

bool FVoxelTerrainWorkerComponent::Execute(TConstArrayView<uint8> Input, TArray<uint8>& Output, FString& Error, const TAtomic<bool>* Cancel)
{
	using namespace VoxelWorkerComponent;
	FMemoryReaderView Reader(FMemoryView(Input.GetData(), Input.Num()));
	FIdentity Identity;
	if (!Identity.Serialize(Reader, RequestTag)) return ErrorResult(Error, TEXT("InvalidResource: worker component request"));
	const auto Bytes = Input.RightChop(int32(Reader.Tell()));
	const auto Current = ResolveWorld(Identity.Recipe, Identity.Epoch, Identity.Generation, Bytes, Error);
	if (!Current) return false;
	const auto Detail = static_cast<EVoxelHydrologyChannelDetail>(Identity.Detail);
	const auto Consumer = FVoxelGenerationConsumerKey::Section(Identity.Epoch, FGuid::NewGuid(), 1,
		FIntVector(Identity.Key.Coordinate.X, Identity.Key.Coordinate.Y, Identity.Detail), 1);
	FVoxelGenerationConsumerScope ConsumerScope(Consumer);
	FVoxelGenerationWorkspace Scratch(Current->Resources, Consumer);
	struct FTileRead
	{
		FVoxelHydrologyPlanPtr Plan;
		bool bRead = false;
	};
	TMap<FVoxelHydrologyRegionKey, FTileRead> Tiles;
	ON_SCOPE_EXIT { Scratch.FreeMap(Tiles); };
	// One cell and its lake halo touch at most nine tiles. The first pending cell stops the native graph.
	TArray<FVoxelHydrologyRegionKey, TInlineAllocator<9>> MissingTiles;
	const auto RequestTile = [&](const FVoxelHydrologyRegionKey& Key, FString&)
	{
		MissingTiles.AddUnique(Key);
		return true;
	};
	const auto Lookup = [&](const FVoxelHydrologyRegionKey& Key) -> const FVoxelHydrologyPlan*
	{
		if (auto* Read = Tiles.Find(Key))
		{
			Read->bRead = true;
			return Read->Plan.Get();
		}
		// Nested graph/runoff continuations can yield through a shared gate before the enclosing
		// component exports its missing list. Keep the actual miss with the caller that observed it.
		MissingTiles.AddUnique(Key);
		return nullptr;
	};
	TSharedPtr<const FVoxelHydrologyRiverComponent, ESPMode::ThreadSafe> Result;
	bool bBuilt = false;
	ON_SCOPE_EXIT
	{
		if (!bBuilt) Current->Cache->CancelHydrologyBuild(Identity.Key, Consumer.WorldEpoch, Consumer.OwnerId, Consumer.OwnerIncarnation, Consumer.RequestSerial);
	};
	while (!Stop(Cancel))
	{
		FVoxelHydrologyWait Wait;
		FVoxelHydrologyWaitScope WaitScope(Wait);
		MissingTiles.Reset();
		for (auto& Pair : Tiles) Pair.Value.bRead = false;
		if (Current->Cache->AdvanceHydrologyComponent(Identity.Key, Current->Config.ToSharedRef(), Lookup, RequestTile, Result, Error, Cancel, Detail))
		{
			bBuilt = true;
			break;
		}
		if (!Error.StartsWith(TEXT("CapacityBlocked")) && !Error.StartsWith(TEXT("Yielded")) &&
			!Error.StartsWith(TEXT("DependencyNotReady"))) return false;
		// A suspended read may return before visiting tiles after the first absent one. Keep those
		// inputs until the read completes, matching the coverage owner's successful-slice lifetime.
		if (MissingTiles.IsEmpty() || Error.StartsWith(TEXT("CapacityBlocked")))
		{
			for (auto It = Tiles.CreateIterator(); It; ++It)
				if (!It.Value().bRead) It.RemoveCurrent();
		}
		bool bCapacityBlocked = Error.StartsWith(TEXT("CapacityBlocked"));
		for (const auto& Key : MissingTiles)
		{
			if (Tiles.Contains(Key)) continue;
			FVoxelHydrologyPlanPtr Tile;
			if (!Current->ReadTopology(Key, Tile, Error, Cancel) || !Scratch.ReserveMap(Tiles, Tiles.Num() + 1, Error))
			{
				if (Error.StartsWith(TEXT("CapacityBlocked"))) bCapacityBlocked = true;
				else if (!Error.StartsWith(TEXT("Yielded")) && !Error.StartsWith(TEXT("DependencyNotReady")) && Error != TEXT("Canceled")) return false;
				break;
			}
			Tiles.Add(Key, FTileRead{MoveTemp(Tile), true});
		}
		if (bCapacityBlocked)
		{
			Current->RelievePressure();
			FPlatformProcess::SleepNoStats(0.001f);
		}
		while (Wait.IsBlocked() && !Stop(Cancel)) FPlatformProcess::SleepNoStats(0.001f);
	}
	if (!bBuilt || Stop(Cancel)) return ErrorResult(Error, TEXT("Canceled"));
	TArray<uint8> Reply;
	FMemoryWriter Writer(Reply);
	Identity.Serialize(Writer, ReplyTag);
	// Saving serializes existing native data. It never resizes or writes into published containers.
	if (!SerializeBody(Writer, const_cast<FVoxelHydrologyRiverComponent&>(*Result), Error, Cancel)) return false;
	uint64 Hash = FVoxelGenerationRecipeCodec::Hash(Reply);
	Writer << Hash;
	Output = MoveTemp(Reply);
	Error.Reset();
	return true;
}

bool FVoxelTerrainWorkerComponent::Request(const FVoxelGenerationRecipe& Recipe, const FVoxelHydrologyRegionKey& Key,
	EVoxelHydrologyChannelDetail Detail, uint64 WorldEpoch, uint64 Generation, FVoxelHydrologyRiverComponent& OutResult,
	FString& Error, const TAtomic<bool>* Cancel)
{
	using namespace VoxelWorkerComponent;
	FIdentity Identity{Recipe.RecipeHash, WorldEpoch, Generation, Key, uint8(Detail)};
	TArray<uint8> RecipeBytes, Input, Reply;
	if (!FVoxelGenerationRecipeCodec::Encode(Recipe, RecipeBytes, Error)) return false;
	FMemoryWriter Writer(Input);
	if (!Identity.Serialize(Writer, RequestTag)) return ErrorResult(Error, TEXT("InvalidResource: worker component identity"));
	Writer.Serialize(RecipeBytes.GetData(), RecipeBytes.Num());
	if (!FVoxelTerrainWorkerProcess::Request(TEXT("HydrologyComponent"), Input, Reply, Error, Cancel)) return false;
	if (Reply.Num() < int32(sizeof(uint64))) return ErrorResult(Error, TEXT("InvalidResource: truncated component reply"));
	const auto Body = MakeArrayView(Reply).LeftChop(sizeof(uint64));
	uint64 Hash = 0;
	FMemoryReaderView Trailer(FMemoryView(Reply.GetData() + Body.Num(), sizeof(Hash)));
	Trailer << Hash;
	if (Hash != FVoxelGenerationRecipeCodec::Hash(Body)) return ErrorResult(Error, TEXT("InvalidResource: river component wire hash"));
	FMemoryReaderView Reader(FMemoryView(Body.GetData(), Body.Num()));
	FIdentity Returned;
	if (!Returned.Serialize(Reader, ReplyTag) || !(Identity == Returned))
		return ErrorResult(Error, TEXT("InvalidResource: stale river component reply"));
	FVoxelHydrologyRiverComponent Component;
	ON_SCOPE_EXIT
	{
		if (auto* Scope = FVoxelGenerationAllocationScope::Get())
		{
			const uint64 Native = Component.GetAllocatedBytes();
			Component = {};
			Scope->ReleaseRetainedBytes(Native);
		}
	};
	Component.Generation = Generation;
	Component.Detail = Detail;
	if (!SerializeBody(Reader, Component, Error, Cancel) || Reader.Tell() != Reader.TotalSize())
	{
		if (Error.IsEmpty()) Error = TEXT("InvalidResource: incomplete river component payload");
		return false;
	}
	if (Component.Key != OutResult.Key) return ErrorResult(Error, TEXT("InvalidResource: hydro component coordinate mismatch"));
	OutResult = MoveTemp(Component);
	Error.Reset();
	return true;
}
