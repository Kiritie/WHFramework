#include "Voxel/Network/VoxelRepresentationSync.h"
#include "Voxel/Network/VoxelGeometryWire.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"

#include "Voxel/Network/VoxelNetworkCodec.h"
#include "Voxel/Serialization/VoxelBinaryCodec.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Rendering/VoxelViewLod.h"
#include "Voxel/VoxelModule.h"

namespace
{
	constexpr uint32 RepresentationMagic = 0x31505356;
	constexpr int32 MaxRepresentationRawBytes = FVoxelRepresentationSync::MaximumRawPartBytes;

	bool ValidateRepresentationRequest(const FVoxelRepresentationRequest& InRequest, FString& OutError)
	{
		if (!InRequest.Geometry.Validate(OutError))
		{
			return false;
		}
		EVoxelTerrainRepresentation Representation = EVoxelTerrainRepresentation::None;
		switch (InRequest.Type)
		{
		case EVoxelRepresentationWireType::SurfaceProxy:
			Representation = EVoxelTerrainRepresentation::Surface;
			break;
		case EVoxelRepresentationWireType::MacroTerrain:
			Representation = EVoxelTerrainRepresentation::Macro;
			break;
		default:
			break;
		}
		if (Representation == EVoxelTerrainRepresentation::None || InRequest.Serial == 0 ||
			InRequest.Geometry.Key != FVoxelTerrainSpatialKey{Representation, InRequest.Key.Coordinate, InRequest.Key.Level})
		{
			OutError = TEXT("Representation request disagrees with its actual geometry identity");
			return false;
		}
		return true;
	}

	bool ResolveBuildBounds(const FVoxelTerrainGeometry& InGeometry,
		const FVoxelGenerationSettings& InSettings, FVoxelGenerationBounds& OutBounds, FString& OutError)
	{
		FIntVector Min, Max;
		const int32 Step = InGeometry.SampleStepCells;
		const int32 Margin = FMath::Max(Step, InSettings.Ecology.Tree.bEnabled ? InSettings.Ecology.Tree.CrownRadius : 0);
		const FIntVector Padding(Margin, Margin, InGeometry.Key.IsColumn() ? 0 : Step);
		if (!VoxelStreamingGeometry::TrySamplingBounds(InGeometry, Padding, Padding, Min, Max, OutError))
		{
			return false;
		}
		OutBounds = {Min, Max};
		return true;
	}

	bool WriteGeometry(FVoxelByteWriter& Writer, const FVoxelTerrainGeometry& Geometry,
		uint64 RequestId, uint64 Revision, FString& Error)
	{
		TArray<uint8> Bytes;
		if (!VoxelGeometryWire::Encode({Geometry, RequestId, Revision}, Bytes, Error)) return false;
		Writer.Raw(Bytes);
		return Writer.IsValid();
	}

	// All bodies carry only sparse block overrides in the actual sampling halo.
	bool AcquireRepresentationWorking(const uint64 Bytes,
		TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources, const FVoxelGenerationConsumerKey& Consumer,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& OutLease, FString& OutError)
	{
		FVoxelGenerationRequiredCapacity Required;
		if (!FVoxelGenerationRequiredSourceScope::Collect(Resources.Get(), nullptr, Required, OutError)) return false;
		const uint64 Limit = Resources->Snapshot().Limits.WorkingBytes;
		const auto Admission = Bytes > Limit || Required.Bytes[1] > Limit - Bytes ? EVoxelTerrainResourceAdmission::CapacityUnachievable :
			Resources->TryAcquire(Consumer, EVoxelTerrainResourcePool::Working, Bytes, OutLease, 0, Required.Bytes[0], Required.LeaseCount);
		if (Admission == EVoxelTerrainResourceAdmission::Granted) return true;
		OutError = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: representation codec Working") :
			Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? TEXT("CapacityUnachievable: representation codec Working") :
			TEXT("InvalidRequest: representation codec native source");
		return false;
	}

	FString RepresentationCodecError(const EVoxelTerrainResourceAdmission Admission)
	{
		return Admission == EVoxelTerrainResourceAdmission::CapacityBlocked ? TEXT("CapacityBlocked: representation native codec") :
			Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable ? TEXT("CapacityUnachievable: representation native codec") :
			Admission == EVoxelTerrainResourceAdmission::InvalidRequest ? TEXT("InvalidRequest: representation native codec") :
			TEXT("Voxel representation codec is invalid");
	}

	bool ReserveRawWriter(const uint64 InBytes, FVoxelByteWriter& InWriter,
		TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
		const FVoxelGenerationConsumerKey& InConsumer,
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& OutLease, FString& OutError)
	{
		if (!InConsumer.IsValid() || InBytes == 0 || InBytes > MaxRepresentationRawBytes)
		{
			OutError = TEXT("Oversized: invalid representation codec input");
			return false;
		}
		const uint64 Bytes = VoxelGenerationAllocation::Private::ArrayReserveBytes<uint8, FDefaultAllocator>(int32(InBytes)) +
			VoxelGenerationAllocation::Private::ArrayReserveBytes<uint8, FDefaultAllocator>(VoxelGeometryWire::HeaderBytes);
		if (!AcquireRepresentationWorking(Bytes, InResources, InConsumer, OutLease, OutError)) return false;
		return InWriter.Reserve(int32(InBytes));
	}

	bool FinishCompressed(FVoxelByteWriter& InWriter, FVoxelBinaryBuffer& OutBytes, FString& OutError,
		TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
		const FVoxelGenerationConsumerKey& InConsumer, const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>& RawLease)
	{
		const FVoxelGenerationRequiredSourceScope RawSource(&InResources.Get(), RawLease.Get());
		TArray<uint8> Raw;
		bool bCapacityBlocked = false;
		EVoxelTerrainResourceAdmission Admission = EVoxelTerrainResourceAdmission::Granted;
		if (!InWriter.Finish(Raw) || !VoxelBinary::CompressGranted(Raw, OutBytes, InResources,
			InConsumer, MaxRepresentationRawBytes, FVoxelNetworkCodec::MaxRepresentationBytes, bCapacityBlocked, &Admission))
		{
			OutError = RepresentationCodecError(Admission);
			return false;
		}
		OutError.Reset();
		return true;
	}

	bool OpenCompressed(TConstArrayView<uint8> InBytes, FVoxelBinaryBuffer& OutRaw, FString& OutError,
		TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
		const FVoxelGenerationConsumerKey& InConsumer)
	{
		if (!InConsumer.IsValid() || InBytes.Num() > FVoxelNetworkCodec::MaxRepresentationBytes)
		{
			OutError = TEXT("Invalid representation compression input");
			return false;
		}
		FVoxelByteReader Header(InBytes);
		const uint32 Magic = Header.U32();
		const uint32 RawBytes = Header.U32();
		Header.U32();
		const auto Compressed = Header.BlobView(MaxRepresentationRawBytes + 65536);
		if (!Header.End() || Magic != 0x315a5856 || !RawBytes ||
			RawBytes > MaxRepresentationRawBytes || Compressed.IsEmpty())
		{
			OutError = TEXT("Voxel representation compression envelope is invalid");
			return false;
		}
		FVoxelBinaryBuffer Candidate;
		if (!AcquireRepresentationWorking(VoxelGenerationAllocation::Private::ArrayReserveBytes<uint8, FDefaultAllocator>(int32(RawBytes)),
			InResources, InConsumer, Candidate.ResourceLease, OutError)) return false;
		const FVoxelGenerationRequiredSourceScope RawSource(&InResources.Get(), Candidate.ResourceLease.Get());
		bool bCapacityBlocked = false;
		EVoxelTerrainResourceAdmission Admission;
		if (!VoxelBinary::DecompressGranted(InBytes, Candidate.Bytes, InResources, InConsumer,
			MaxRepresentationRawBytes, bCapacityBlocked, &Admission))
		{
			OutError = RepresentationCodecError(Admission);
			return false;
		}
		check(Candidate.Bytes.GetAllocatedSize() <= Candidate.ResourceLease->Bytes());
		OutRaw = MoveTemp(Candidate);
		return true;
	}
}

bool FVoxelRepresentationSync::PrepareServerBuild(UVoxelModule& InModule, const FVoxelRepresentationRequest& InRequest,
	FVoxelRepresentationBuildInput& OutInput, FString& OutError, const FVoxelGenerationConsumerKey* InConsumer)
{
	const auto* Runtime = InModule.GetRuntime();
	if (!Runtime || !ValidateRepresentationRequest(InRequest, OutError)) return false;
	if (!InModule.GetRegionStore().IsDirectoryReady())
	{ OutError = TEXT("WaitingOverlay: authoritative save directory is not ready"); return false; }
	FVoxelGenerationBounds Bounds;
	if (!ResolveBuildBounds(InRequest.Geometry, InModule.GetManifest().Settings, Bounds, OutError)) return false;
	FVoxelRepresentationBuildInput Input;
	FVoxelOverlaySectionPage Page{InRequest.Part, SectionsPerPart};
	if (!InModule.CaptureFineOverlays(Bounds, Input.OverlayCapture, OutError, InConsumer, &Page)) return false;
	Input.bLastPart = Page.bLast;
	Input.Request = InRequest;
	Input.Revision = Runtime->GetChangeHierarchy().CaptureVersionSnapshot().GetGeometryRevision(InRequest.Geometry);
	OutInput = MoveTemp(Input);
	OutError.Reset();
	return true;
}

bool FVoxelRepresentationSync::EncodeSparsePart(const FVoxelGeometryWireHeader& InHeader, const uint32 InPart,
	const FVoxelGenerationBounds& InBounds, const FVoxelOverlaySnapshotSet& InSnapshot, FVoxelBinaryBuffer& OutBytes,
	FString& OutError, TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer, const TAtomic<bool>* InCancel)
{
	if (!InBounds.IsValid()) { OutError = TEXT("Invalid remote overlay sampling bounds"); return false; }
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> SortLease;
	const uint64 KeyBytes = VoxelBoundedAllocation::ArrayBytes<FIntVector>(InSnapshot.Num());
	if (KeyBytes && !AcquireRepresentationWorking(KeyBytes, InResources, InConsumer, SortLease, OutError)) return false;
	const FVoxelGenerationRequiredSourceScope KeySource(&InResources.Get(), SortLease.Get());
	TArray<FIntVector> Keys;
	Keys.Reserve(InSnapshot.Num());
	if (!InSnapshot.VisitModifiedOverlays(InBounds, [&Keys](const FIntVector& Key, const FVoxelOverlaySnapshot&)
	{
		Keys.Add(Key);
		return true;
	}, OutError, InCancel)) return false;
	Keys.Sort([](const FIntVector& A, const FIntVector& B)
	{
		if (A.X != B.X) return A.X < B.X;
		if (A.Y != B.Y) return A.Y < B.Y;
		return A.Z < B.Z;
	});
	const int32 Count = Keys.Num();
	if (Count > SectionsPerPart) { OutError = TEXT("Sparse directory page exceeds its section limit"); return false; }
	int32 MaxBlocks = 0;
	uint64 RawBytes = 73 + uint64(Count) * 22;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		const int32 Blocks = InSnapshot.Find(Keys[Index])->Blocks.Num();
		if (Blocks > VoxelBlock::Volume) { OutError = TEXT("Invalid sparse overlay cell count"); return false; }
		MaxBlocks = FMath::Max(MaxBlocks, Blocks);
		RawBytes += uint64(Blocks) * 6;
	}
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> CellsLease, RawLease;
	const uint64 CellBytes = VoxelBoundedAllocation::ArrayBytes<int32>(MaxBlocks);
	if (CellBytes && !AcquireRepresentationWorking(CellBytes, InResources, InConsumer, CellsLease, OutError)) return false;
	const FVoxelGenerationRequiredSourceScope CellSource(&InResources.Get(), CellsLease.Get());
	FVoxelByteWriter Writer(MaximumRawPartBytes);
	if (!ReserveRawWriter(RawBytes, Writer, InResources, InConsumer, RawLease, OutError)) return false;
	Writer.U32(RepresentationMagic);
	if (!WriteGeometry(Writer, InHeader.Geometry, InHeader.RequestId, InHeader.ContentRevision, OutError)) return false;
	Writer.U32(InPart);
	Writer.U8(uint8(Count));
	TArray<int32> Cells;
	Cells.Reserve(MaxBlocks);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
		const FIntVector Section = Keys[Index];
		const auto& Overlay = *InSnapshot.Find(Section);
		const FIntVector Origin = Section * VoxelBlock::Size;
		Cells.Reset();
		for (const auto& Pair : Overlay.Blocks)
		{
			if (Pair.Key < 0 || Pair.Key >= VoxelBlock::Volume) { OutError = TEXT("Invalid authoritative sparse index"); return false; }
			if (InBounds.Contains(Origin + VoxelCoord::Unlinear(uint16(Pair.Key)))) Cells.Add(Pair.Key);
		}
		Cells.Sort();
		FVoxelNetworkCodec::WriteVector(Writer, Section);
		Writer.U64(Overlay.Revision);
		Writer.U16(uint16(Cells.Num()));
		for (const int32 Cell : Cells)
		{
			Writer.U16(uint16(Cell));
			Writer.U32(Overlay.Blocks.FindChecked(Cell).Pack());
		}
	}
	if (!FinishCompressed(Writer, OutBytes, OutError, InResources, InConsumer, RawLease)) return false;
	return true;
}

bool FVoxelRepresentationSync::DecodeSparsePart(TConstArrayView<uint8> InBytes, const FVoxelGeometryWireHeader& InExpected,
	const uint32 InPart, const FVoxelGenerationBounds& InBounds, const FVoxelRegistrySnapshot& InRegistry,
	TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe>& OutSnapshot, FString& OutError,
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources, const FVoxelGenerationConsumerKey& InConsumer)
{
	FVoxelBinaryBuffer Raw;
	if (!OpenCompressed(InBytes, Raw, OutError, InResources, InConsumer)) return false;
	const FVoxelGenerationRequiredSourceScope RawSource(&InResources.Get(), Raw.ResourceLease.Get());
	FVoxelByteReader Reader(Raw.Bytes);
	if (Reader.U32() != RepresentationMagic) { OutError = TEXT("Invalid sparse overlay magic"); return false; }
	FVoxelGeometryWireHeader Header;
	if (!VoxelGeometryWire::Decode(Reader.View(VoxelGeometryWire::HeaderBytes), Header, OutError) ||
		!VoxelGeometryWire::ValidateExpected(Header, InExpected, OutError) ||
		Header.ContentRevision != InExpected.ContentRevision || Reader.U32() != InPart)
	{ OutError = TEXT("Sparse overlay identity does not match request"); return false; }
	const int32 Count = Reader.U8();
	if (!InBounds.IsValid() || Count > SectionsPerPart) { OutError = TEXT("Invalid sparse overlay header"); return false; }
	const auto Parse = [&](FVoxelByteReader Cursor, FVoxelOverlaySnapshotSet* Output, uint64& Capacity)
	{
		FIntVector Previous;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const FIntVector Section = FVoxelNetworkCodec::ReadVector(Cursor);
			const uint64 Revision = Cursor.U64();
			const int32 Num = Cursor.U16();
			if (!VoxelCoord::IsValidSection({Section.X, Section.Y, Section.Z}, InBounds.Min.Z, InBounds.Max.Z) ||
				Num > VoxelBlock::Volume || Num * 6 > Cursor.Remaining() ||
				(Index && !(Previous.X != Section.X ? Previous.X < Section.X :
					Previous.Y != Section.Y ? Previous.Y < Section.Y : Previous.Z < Section.Z))) return false;
			const FIntVector Origin = Section * VoxelBlock::Size;
			if (!InBounds.Intersects({Origin, Origin + FIntVector(VoxelBlock::Size)})) return false;
			Previous = Section;
			Capacity += VoxelBoundedAllocation::MapBytes<int32, FVoxelBlockState>(Num);
			FVoxelOverlaySnapshot* Entry = nullptr;
			if (Output)
			{
				Entry = &Output->Sections.Add(Section);
				Entry->Section = Section;
				Entry->Revision = Revision;
				Entry->Blocks.Reserve(Num);
			}
			int32 PreviousCell = INDEX_NONE;
			for (int32 Item = 0; Item < Num; ++Item)
			{
				const int32 Cell = Cursor.U16();
				const auto State = FVoxelBlockState::Unpack(Cursor.U32());
				if (Cell <= PreviousCell || Cell >= VoxelBlock::Volume || !InRegistry.IsValid(State) ||
					!InBounds.Contains(Origin + VoxelCoord::Unlinear(uint16(Cell)))) return false;
				if (Entry) Entry->Blocks.Add(Cell, State);
				PreviousCell = Cell;
			}
		}
		return Cursor.End();
	};
	uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelOverlaySnapshotSet>() +
		VoxelBoundedAllocation::MapBytes<FIntVector, FVoxelOverlaySnapshot>(Count);
	if (!Parse(Reader, nullptr, Bytes)) { OutError = TEXT("Invalid sparse overlay cells or bounds"); return false; }
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Lease;
	FVoxelGenerationRequiredCapacity Required;
	if (!FVoxelGenerationRequiredSourceScope::Collect(InResources.Get(), nullptr, Required, OutError)) return false;
	const auto Admission = InResources->TryAcquire(InConsumer, EVoxelTerrainResourcePool::Input, Bytes, Lease, 0,
		Required.Bytes[int32(EVoxelTerrainResourcePool::Input)], Required.LeaseCount);
	if (Admission != EVoxelTerrainResourceAdmission::Granted) { OutError = RepresentationCodecError(Admission); return false; }
	auto Decoded = VoxelBoundedAllocation::MakeWorkerShared<FVoxelOverlaySnapshotSet>(Lease);
	Decoded->ResourceLease = Lease;
	Decoded->Sections.Reserve(Count);
	uint64 Ignored = 0;
	if (!Parse(Reader, Decoded.Get(), Ignored)) { OutError = TEXT("Sparse overlay read failed"); return false; }
	verify(Lease->Resize(VoxelBoundedAllocation::WorkerSharedBytes<FVoxelOverlaySnapshotSet>() + Decoded->GetAllocatedBytes()));
	OutSnapshot = MoveTemp(Decoded);
	OutError.Reset();
	return true;
}

FVoxelRepresentationPageBuild::FVoxelRepresentationPageBuild(TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer) : Resources(MoveTemp(InResources)), Consumer(InConsumer)
{
}

bool FVoxelRepresentationPageBuild::Initialize(FVoxelRepresentationBuildInput&& InInput, FString& OutError)
{
	if (!Consumer.IsValid() || !ValidateRepresentationRequest(InInput.Request, OutError)) return false;
	Input = MoveTemp(InInput);
	return Reader.Initialize(MoveTemp(Input.OverlayCapture), OutError);
}

bool FVoxelRepresentationPageBuild::Advance(FVoxelBinaryBuffer& OutBytes, bool& bOutComplete,
	FString& OutError, const TAtomic<bool>* InCancel)
{
	bOutComplete = false;
	if (bTaken) { OutError = TEXT("Sparse overlay part is already taken"); return false; }
	if (InCancel && InCancel->Load()) { OutError = TEXT("Canceled"); return false; }
	if (!ReadResult.Snapshot)
	{
		const TAtomic<bool> NeverCanceled(false);
		bool bComplete = false;
		if (!Reader.Advance(1, InCancel ? *InCancel : NeverCanceled, bComplete, OutError)) return false;
		if (!bComplete) return true;
		if (!Reader.TakeResult(ReadResult)) { OutError = TEXT("Cannot take pinned sparse overlay snapshot"); return false; }
	}
	if (!FVoxelRepresentationSync::EncodeSparsePart({Input.Request.Geometry, Input.Request.Serial, Input.Revision},
		Input.Request.Part, ReadResult.Bounds, *ReadResult.Snapshot, OutBytes, OutError, Resources, Consumer, InCancel)) return false;
	bTaken = bOutComplete = true;
	return true;
}
