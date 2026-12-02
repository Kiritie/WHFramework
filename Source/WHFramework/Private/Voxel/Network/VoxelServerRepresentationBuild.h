#pragma once

#include "Voxel/Network/VoxelRepresentationSync.h"
#include "Voxel/Network/VoxelNetworkCodec.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Misc/Crc.h"

struct FVoxelServerRepresentationResult final : FVoxelTaskCustomPayload
{
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	TArray<uint8> Envelope;
	uint32 Crc = 0;
	virtual uint64 GetAllocatedBytes() const override
	{
		return VoxelBoundedAllocation::WorkerSharedBytes<FVoxelServerRepresentationResult>() + Envelope.GetAllocatedSize();
	}
	virtual uint64 GetResourceAccountedBytes() const override { return Lease ? Lease->Bytes() : 0; }
};

// 生成、Reply、Envelope 和 CRC 在 Worker 完成；GT 只接纳已编码正文。
struct FVoxelServerRepresentationBuild
{
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FVoxelGenerationConsumerKey Consumer;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease, CompletionLease;
	FVoxelBinaryBuffer EncodedData;
	FVoxelRepresentationPageBuild Page;
	FVoxelRepresentationReply Reply;
	FGuid Session;
	TAtomic<bool> bWaitingCapacity{false};
	TAtomic<uint64> CapacityVersion{0};
	// EncodedData remains pinned across transient envelope admission waits.

	FVoxelServerRepresentationBuild(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
		const FVoxelGenerationConsumerKey& InConsumer)
		: Resources(MoveTemp(InResources)), Consumer(InConsumer), Page(Resources, Consumer) {}

	bool Initialize(FVoxelRepresentationBuildInput&& Input, const FVoxelRepresentationReply& InReply,
		const FGuid& InSession, FString& Error)
	{
		if (!InReply.DataView().IsEmpty() || !InSession.IsValid() || InReply.Type != Input.Request.Type ||
			InReply.Key != Input.Request.Key || InReply.Serial != Input.Request.Serial)
		{ Error = TEXT("Invalid original server representation reply identity"); return false; }
		Reply = InReply; Session = InSession;
		return Page.Initialize(MoveTemp(Input), Error);
	}

	EVoxelTaskBlockReason BlockReason() const
	{
		if (!bWaitingCapacity.Load()) return EVoxelTaskBlockReason::None;
		uint64 Version = 0;
		return !Resources->TryGetReleaseVersionExcludingOwner(Consumer, Version) || Version <= CapacityVersion.Load() ?
			EVoxelTaskBlockReason::Memory : EVoxelTaskBlockReason::None;
	}

	FVoxelTaskResult Advance(const TAtomic<bool>& Cancel)
	{
		FVoxelTaskResult Result;
		if (Cancel.Load()) { Result.bCanceled = true; return Result; }
		const uint64 BeforeAdmission = Resources->ReleaseVersionExcludingOwner(Consumer);
		const auto Block = [&]
		{
			CapacityVersion.Store(BeforeAdmission);
			bWaitingCapacity.Store(true);
			Result.Error.Reset();
			Result.bSuccess = Result.bContinue = true;
		};
		bWaitingCapacity.Store(false);
		if (EncodedData.Bytes.IsEmpty())
		{
			// Capture reads and compression each reserve their actual working memory.
			bool Complete = false;
			if (!Page.Advance(EncodedData, Complete, Result.Error, &Cancel))
			{
				if (Result.Error.StartsWith(TEXT("CapacityBlocked"))) Block();
				else Result.bCanceled = Cancel.Load();
				return Result;
			}
			if (!Complete) { Result.bSuccess = Result.bContinue = true; return Result; }
		}
		const uint64 EncodingBytes = VoxelBoundedAllocation::ArrayBytes<uint8>(EncodedData.Bytes.Num() + 40) +
			VoxelBoundedAllocation::ArrayBytes<uint8>(EncodedData.Bytes.Num() + 69) +
			VoxelBoundedAllocation::WorkerSharedBytes<FVoxelServerRepresentationResult>();
		const FVoxelGenerationRequiredSourceScope EncodedSource(&Resources.Get(), EncodedData.ResourceLease.Get());
		FVoxelGenerationRequiredCapacity Sources;
		if (!FVoxelGenerationRequiredSourceScope::Collect(*Resources, nullptr, Sources, Result.Error)) return Result;
		const auto Limit = Resources->Snapshot().Limits.StagedBytes;
		if (EncodingBytes > Limit || Sources.Bytes[int32(EVoxelTerrainResourcePool::Staged)] > Limit - EncodingBytes)
		{ Result.Error = TEXT("Oversized: original sparse body and final reply exceed staging capacity"); return Result; }
		const auto Admission = Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Staged, EncodingBytes,
			CompletionLease, 0, Sources.Bytes[int32(EVoxelTerrainResourcePool::Input)], Sources.LeaseCount);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			if (Admission == EVoxelTerrainResourceAdmission::CapacityBlocked) Block();
			else Result.Error = TEXT("Oversized: sparse representation reply envelope");
			return Result;
		}
		Reply.Kind = EVoxelRepresentationReplyKind::Data;
		Reply.bLastPart = Page.IsLastPart();
		Reply.Data = MoveTemp(EncodedData.Bytes);
		TArray<uint8> Payload;
		if (!FVoxelNetworkCodec::EncodeRepresentationReply(Reply, Payload, Result.Error)) return Result;
		auto Output = VoxelBoundedAllocation::MakeWorkerShared<FVoxelServerRepresentationResult>(CompletionLease);
		Output->Lease = CompletionLease;
		if (!FVoxelNetworkCodec::Encode(EVoxelMessage::RepresentationReply, Session, Payload, Output->Envelope))
		{ Result.Error = TEXT("Server representation envelope encoding failed"); return Result; }
		Output->Crc = FCrc::MemCrc32(Output->Envelope.GetData(), Output->Envelope.Num());
		Reply.Data.Empty(); Payload.Empty();
		EncodedData.ResourceLease.Reset();
		verify(CompletionLease->Resize(Output->GetAllocatedBytes()));
		Result.CustomPayload = MoveTemp(Output); Result.InputResourceLease = MetadataLease; Result.bSuccess = true;
		return Result;
	}
};
