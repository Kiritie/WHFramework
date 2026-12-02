#pragma once

#include "CoreMinimal.h"
#include "Voxel/Network/VoxelGeometryWire.h"
#include "Voxel/Network/VoxelNetworkTypes.h"
#include "Voxel/Runtime/VoxelFineOverlayRead.h"
#include "Voxel/Serialization/VoxelBinaryCodec.h"

class UVoxelModule;

struct WHFRAMEWORK_API FVoxelRepresentationBuildInput
{
	FVoxelRepresentationRequest Request;
	FVoxelFineOverlayCapture OverlayCapture;
	uint64 Revision = 0;
	bool bLastPart = true;
};

class WHFRAMEWORK_API FVoxelRepresentationPageBuild
{
public:
	FVoxelRepresentationPageBuild(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
		const FVoxelGenerationConsumerKey& InConsumer);
	bool Initialize(FVoxelRepresentationBuildInput&& InInput, FString& OutError);
	bool Advance(FVoxelBinaryBuffer& OutBytes, bool& bOutComplete, FString& OutError,
		const TAtomic<bool>* InCancel = nullptr);
	bool IsLastPart() const { return Input.bLastPart; }
	const FVoxelFineOverlayReadResult& GetOverlayReadResult() const { return ReadResult; }

private:
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	FVoxelRepresentationBuildInput Input;
	FVoxelFineOverlayRead Reader;
	FVoxelFineOverlayReadResult ReadResult;
	bool bTaken = false;
};

struct WHFRAMEWORK_API FVoxelRemoteCoarseFragment
{
	uint64 RequestId = 0;
	TSharedPtr<const FVoxelRepresentationReplyData, ESPMode::ThreadSafe> Data;
};

struct WHFRAMEWORK_API FVoxelRemoteCoarseInput
{
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
	FVoxelTerrainGeometry Geometry;
	uint64 Revision = 0;
	TArray<FVoxelRemoteCoarseFragment> Fragments;
	bool bComplete = false;
};

class WHFRAMEWORK_API FVoxelRepresentationSync
{
public:
	static constexpr int32 SectionsPerPart = 4;
	static constexpr int32 MaximumRawPartBytes = 76 + SectionsPerPart * (22 + VoxelBlock::Volume * 6);

	static bool PrepareServerBuild(UVoxelModule& InModule, const FVoxelRepresentationRequest& InRequest,
		FVoxelRepresentationBuildInput& OutInput, FString& OutError, const FVoxelGenerationConsumerKey* InConsumer = nullptr);
	static bool EncodeSparsePart(const FVoxelGeometryWireHeader& InHeader, uint32 InPart,
		const FVoxelGenerationBounds& InBounds, const FVoxelOverlaySnapshotSet& InSnapshot,
		FVoxelBinaryBuffer& OutBytes, FString& OutError,
		TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources, const FVoxelGenerationConsumerKey& InConsumer,
		const TAtomic<bool>* InCancel = nullptr);
	static bool DecodeSparsePart(TConstArrayView<uint8> InBytes, const FVoxelGeometryWireHeader& InExpected,
		uint32 InPart, const FVoxelGenerationBounds& InBounds, const FVoxelRegistrySnapshot& InRegistry,
		TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe>& OutSnapshot, FString& OutError,
		TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources, const FVoxelGenerationConsumerKey& InConsumer);
};
