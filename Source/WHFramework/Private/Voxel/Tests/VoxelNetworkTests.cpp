#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "Voxel/Network/VoxelNetworkCodec.h"
#include "Voxel/Network/VoxelRepresentationSync.h"
#include "Voxel/Rendering/VoxelWaterView.h"
#include "Voxel/Rendering/VoxelCoarseBuildStorage.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Tests/VoxelTestUtilities.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelNetworkSectionStateCodecTest,
	"WHFramework.Voxel.Network.SectionStateCodec",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNetworkSectionStateCodecTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelSectionState Source;
	Source.Section = FIntVector(-17, 3, -9);
	Source.State = EVoxelSectionWireState::Modified;
	Source.Revision = 42;
	TArray<uint8> Bytes;
	TestTrue(TEXT("Encode section state"), FVoxelNetworkCodec::EncodeSectionState(Source, Bytes));
	FVoxelSectionState Decoded;
	TestTrue(TEXT("Decode section state"), FVoxelNetworkCodec::DecodeSectionState(Bytes, Decoded));
	TestEqual(TEXT("Section coordinate"), Decoded.Section, Source.Section);
	TestEqual(TEXT("Section state"), static_cast<uint8>(Decoded.State), static_cast<uint8>(Source.State));
	TestEqual(TEXT("Section revision"), Decoded.Revision, Source.Revision);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelNetworkPatchRejectsTrailingBytesTest,
	"WHFramework.Voxel.Network.PatchRejectsTrailingBytes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNetworkPatchRejectsTrailingBytesTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelNetworkPatchBatch Source;
	Source.TransactionId = FGuid::NewGuid();
	FVoxelSectionPatch Patch;
	Patch.Section = FIntVector(-2, 3, 4);
	Patch.FromRevision = 4;
	Patch.ToRevision = 5;
	Source.Sections.Add(Patch);
	TArray<uint8> Bytes;
	FString Error;
	TestTrue(TEXT("Encode patch batch"), FVoxelNetworkCodec::EncodePatchBatch(Source, Bytes, Error));
	Bytes.Add(0xff);
	FVoxelNetworkPatchBatch Decoded;
	TestFalse(TEXT("Trailing bytes are rejected"), FVoxelNetworkCodec::DecodePatchBatch(Bytes, Decoded, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelNetworkChangeSummaryCodecTest,
	"WHFramework.Voxel.Network.ChangeSummaryCodec",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNetworkChangeSummaryCodecTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelRegionChangeSummary Source;
	Source.Region = FIntVector(-3, 7, -1);
	Source.Revision = 91;
	Source.ModifiedMask.Init(0, 8);
	Source.ModifiedMask[0] = 1ull << 17;
	Source.ModifiedMask[7] = 1ull << 63;
	TArray<uint8> Bytes;
	FString Error;
	TestTrue(TEXT("Encode change summary"), FVoxelNetworkCodec::EncodeChangeSummary(Source, Bytes, Error));
	FVoxelRegionChangeSummary Decoded;
	TestTrue(TEXT("Decode change summary"), FVoxelNetworkCodec::DecodeChangeSummary(Bytes, Decoded, Error));
	TestEqual(TEXT("Summary region"), Decoded.Region, Source.Region);
	TestEqual(TEXT("Summary revision"), Decoded.Revision, Source.Revision);
	TestEqual(TEXT("Summary mask"), Decoded.ModifiedMask, Source.ModifiedMask);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelNetworkRepresentationInvalidateCodecTest,
	"WHFramework.Voxel.Network.RepresentationInvalidateCodec",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNetworkRepresentationInvalidateCodecTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelRepresentationInvalidate Source;
	Source.Entries.Add({{{EVoxelTerrainRepresentation::Surface, FIntVector(-5, 4, 2), 1}, 2, -128, 128, 17, 23}, 123});
	Source.Entries.Add({{{EVoxelTerrainRepresentation::Surface, FIntVector(8, -7, 0), 3}, 4, -128, 128, 17, 23}, 91});
	TArray<uint8> Bytes;
	FString Error;
	TestTrue(TEXT("Encode representation invalidation"),
		FVoxelNetworkCodec::EncodeRepresentationInvalidate(Source, Bytes, Error));
	FVoxelRepresentationInvalidate Decoded;
	TestTrue(TEXT("Decode representation invalidation"),
		FVoxelNetworkCodec::DecodeRepresentationInvalidate(Bytes, Decoded, Error));
	TestEqual(TEXT("Invalidation key count"), Decoded.Entries.Num(), Source.Entries.Num());
	TestTrue(TEXT("First complete geometry"), Decoded.Entries[0].Geometry == Source.Entries[0].Geometry);
	TestTrue(TEXT("Second complete geometry"), Decoded.Entries[1].Geometry == Source.Entries[1].Geometry);
	TestEqual(TEXT("First local revision"), Decoded.Entries[0].Revision, uint64(123));
	TestEqual(TEXT("Second local revision"), Decoded.Entries[1].Revision, uint64(91));
	Bytes.Add(0xff);
	TestFalse(TEXT("Trailing invalidation bytes rejected"), FVoxelNetworkCodec::DecodeRepresentationInvalidate(Bytes, Decoded, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelNetworkRepresentationDataCodecTest,
	"WHFramework.Voxel.Network.RepresentationDataCodec",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNetworkRepresentationDataCodecTest::RunTest(const FString& InParameters)
{
	const auto Resources = MakeShared<FVoxelTerrainResources, ESPMode::ThreadSafe>();
	const auto Registry = VoxelTest::MakeRegistry();
	const auto Consumer = FVoxelGenerationConsumerKey::Section(3, FGuid::NewGuid(), 1, {}, 1);
	const FVoxelTerrainGeometry Geometry{{EVoxelTerrainRepresentation::Surface, FIntVector(-1, 0, 0), 4}, 4, -128, 128, 17, 23};
	const FVoxelGeometryWireHeader Header{Geometry, 9, 14};
	FVoxelGenerationBounds Bounds;
	if (!Geometry.Key.TryBounds(-128, 128, Bounds.Min, Bounds.Max)) return false;
	const int32 First = VoxelCoord::Section(Bounds.Min).X;
	FVoxelOverlaySnapshotSet Source;
	TArray<FIntVector> Ordered;
	for (int32 Offset = 0; Offset < 5; ++Offset)
	{
		const FIntVector Key(First + Offset, 0, 0);
		Ordered.Add(Key);
		auto& Section = Source.Sections.Add(Key);
		Section.Section = Key;
		Section.Revision = Offset + 1;
		Section.Blocks.Add(4096, FVoxelBlockState{1, 0});
		Section.Blocks.Add(VoxelBlock::Volume - 1, FVoxelBlockState{});
	}
	FString Error;
	for (uint32 Part = 0; Part < 2; ++Part)
	{
		FVoxelBinaryBuffer Bytes;
		FVoxelOverlaySectionPage Selection{Part, FVoxelRepresentationSync::SectionsPerPart};
		TConstArrayView<FIntVector> Selected(Ordered);
		if (!Selection.Select(Selected)) return false;
		FVoxelOverlaySnapshotSet Slice;
		for (const auto& Key : Selected) Slice.Sections.Add(Key, Source.Sections.FindChecked(Key));
		if (!TestTrue(TEXT("Encode sparse overlay"), FVoxelRepresentationSync::EncodeSparsePart(Header, Part,
			Bounds, Slice, Bytes, Error, Resources, Consumer))) return false;
		TestEqual(TEXT("Only the final fragment completes the cut"), Selection.bLast, Part == 1);
		TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe> Read;
		if (!TestTrue(TEXT("Decode sparse overlay"), FVoxelRepresentationSync::DecodeSparsePart(Bytes.Bytes, Header,
			Part, Bounds, *Registry, Read, Error, Resources, Consumer))) return false;
		TestEqual(TEXT("Partition actual edited sections"), Read->Num(), Part ? 1 : 4);
		const auto* Section = Read->Find(FIntVector(First + int32(Part) * FVoxelRepresentationSync::SectionsPerPart, 0, 0));
		if (!TestNotNull(TEXT("Negative-coordinate section is present"), Section)) return false;
		TestEqual(TEXT("Index beyond the old 16-cube domain survives"), Section->Blocks.FindChecked(4096).TypeId, uint16(1));
		TestTrue(TEXT("Explicit air in last cell survives"), Section->Blocks.FindChecked(VoxelBlock::Volume - 1).IsAir());
		TestFalse(TEXT("Stale part cannot satisfy a new request"), FVoxelRepresentationSync::DecodeSparsePart(Bytes.Bytes,
			{Geometry, 10, 14}, Part, Bounds, *Registry, Read, Error, Resources, Consumer));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelNetworkGrantedCompressionLimitTest,
	"WHFramework.Voxel.Network.GrantedCompressionLimit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNetworkGrantedCompressionLimitTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	const auto Resources = MakeShared<FVoxelTerrainResources, ESPMode::ThreadSafe>();
	const auto Consumer = FVoxelGenerationConsumerKey::Section(71, FGuid::NewGuid(), 1, {}, 1);
	TArray<uint8> Raw;
	Raw.Init(0, 2 * 1024 * 1024);
	FVoxelBinaryBuffer Encoded;
	bool bCapacityBlocked = false;
	if (!TestTrue(TEXT("Compressible raw body may exceed its wire limit"),
		VoxelBinary::CompressGranted(Raw, Encoded, Resources, Consumer, Raw.Num(), 4096, bCapacityBlocked))) return false;
	TestFalse(TEXT("Successful compression is not capacity blocked"), bCapacityBlocked);
	TestTrue(TEXT("Compression bound exceeds the allowed stored bytes"), VoxelBinary::CompressionBound(Raw.Num()) > 4096);
	TestTrue(TEXT("Actual stored bytes fit the wire limit"), Encoded.Bytes.Num() <= 4096);
	TestTrue(TEXT("Output backing remains charged"), Encoded.ResourceLease &&
		Encoded.Bytes.GetAllocatedSize() <= Encoded.ResourceLease->Bytes());
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RawLease;
		if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Working,
			VoxelBoundedAllocation::ArrayBytes<uint8>(Raw.Num()), RawLease)) return false;
		TArray<uint8> Decoded;
		if (!TestTrue(TEXT("Granted native inflate roundtrip"), VoxelBinary::DecompressGranted(
			Encoded.Bytes, Decoded, Resources, Consumer, Raw.Num(), bCapacityBlocked))) return false;
		TestEqual(TEXT("Complete raw body survived the smaller wire envelope"), Decoded, Raw);
	}
	const TArray<uint8> Original = Encoded.Bytes;
	const uint64 OriginalLease = Encoded.ResourceLease->Serial();
	FVoxelTerrainResourceLimits Limits;
	Limits.WorkingBytes = 64 * 1024;
	const auto LimitedResources = MakeShared<FVoxelTerrainResources, ESPMode::ThreadSafe>();
	if (!TestTrue(TEXT("独立账本在首个租约前冻结较小Scratch限额"), LimitedResources->Configure(Limits))) return false;
	EVoxelTerrainResourceAdmission Admission;
	TestFalse(TEXT("Native required allocation exceeds the configured limit"), VoxelBinary::CompressGranted(
		Raw, Encoded, LimitedResources, Consumer, Raw.Num(), 4096, bCapacityBlocked, &Admission));
	TestTrue(TEXT("Unreachable native layout is terminal for the current limits"), Admission == EVoxelTerrainResourceAdmission::CapacityUnachievable);
	TestFalse(TEXT("Unreachable layout does not wait on external release"), bCapacityBlocked);
	TestEqual(TEXT("Denied attempt preserves old bytes"), Encoded.Bytes, Original);
	TestEqual(TEXT("Denied attempt preserves old ownership"), Encoded.ResourceLease->Serial(), OriginalLease);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ExternalScratch;
	auto OtherConsumer = Consumer;
	++OtherConsumer.RequestSerial;
	if (!TestTrue(TEXT("外部消费者占用原账本Scratch"), Resources->Acquire(OtherConsumer, EVoxelTerrainResourcePool::Working,
		Resources->Snapshot().Limits.WorkingBytes - 64 * 1024, ExternalScratch))) return false;
	TestFalse(TEXT("暂时Scratch占用保留原输出并等待"), VoxelBinary::CompressGranted(
		Raw, Encoded, Resources, Consumer, Raw.Num(), 4096, bCapacityBlocked, &Admission));
	TestTrue(TEXT("外部占用形成CapacityBlocked而非不可达"), bCapacityBlocked && Admission == EVoxelTerrainResourceAdmission::CapacityBlocked);
	TestEqual(TEXT("Waiting preserves accepted output"), Encoded.Bytes, Original);
	ExternalScratch.Reset();
	if (!TestTrue(TEXT("Same frozen input resumes after capacity restoration"), VoxelBinary::CompressGranted(
		Raw, Encoded, Resources, Consumer, Raw.Num(), 4096, bCapacityBlocked))) return false;
	TestEqual(TEXT("Capacity restoration keeps deterministic wire content"), Encoded.Bytes, Original);
	TestFalse(TEXT("An actually insufficient wire limit is rejected"), VoxelBinary::CompressGranted(
		Raw, Encoded, Resources, Consumer, Raw.Num(), 17, bCapacityBlocked));
	TestFalse(TEXT("Wire size failure is distinct from capacity waiting"), bCapacityBlocked);
	TestEqual(TEXT("Wire failure preserves accepted output"), Encoded.Bytes, Original);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelNetworkFrozenPageCodecRetryTest,
	"WHFramework.Voxel.Network.FrozenPageCodecRetry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNetworkFrozenPageCodecRetryTest::RunTest(const FString& InParameters)
{
	const auto Config = VoxelTest::MakeGenerationConfig();
	const auto Resources = MakeShared<FVoxelTerrainResources, ESPMode::ThreadSafe>();
	const auto Consumer = FVoxelGenerationConsumerKey::Section(72, FGuid::NewGuid(), 1, {}, 1);
	const auto Registry = VoxelTest::MakeRegistry();
	FVoxelRepresentationBuildInput Input;
	Input.Request.Type = EVoxelRepresentationWireType::SurfaceProxy;
	Input.Request.Key = {FIntVector(8, -4, 0), 1};
	Input.Request.Serial = 37;
	const auto Settings = Config->Recipe->Settings;
	Input.Request.Geometry = {{EVoxelTerrainRepresentation::Surface, Input.Request.Key.Coordinate, 1},
		1, Settings.MinZ, Settings.MaxZ, 17, 23};
	Input.Revision = 19;
	Input.OverlayCapture.WorldEpoch = 72;
	if (!Input.Request.Geometry.Key.TryBounds(Settings.MinZ, Settings.MaxZ, Input.OverlayCapture.Bounds.Min, Input.OverlayCapture.Bounds.Max)) return false;
	Input.OverlayCapture.Manifest.Settings = Settings;
	Input.OverlayCapture.Registry = Registry;
	Input.OverlayCapture.ReadLeaseSet = FVoxelRegionStore::CreateOverlayReadLeaseSet(Input.OverlayCapture);
	const auto Bounds = Input.OverlayCapture.Bounds;
	const FVoxelGeometryWireHeader Header{Input.Request.Geometry, 37, 19};
	FVoxelRepresentationPageBuild Build(Resources, Consumer);
	FString Error;
	if (!TestTrue(TEXT("Frozen sparse scope initializes"), Build.Initialize(MoveTemp(Input), Error))) return false;
	FVoxelBinaryBuffer Encoded;
	bool Complete = false;
	for (int32 Step = 0; Step < 16 && !Complete; ++Step)
		if (!TestTrue(TEXT("Pinned sparse read makes progress"), Build.Advance(Encoded, Complete, Error))) return false;
	if (!TestTrue(TEXT("Empty scope is explicitly completed"), Complete && Build.IsLastPart())) return false;
	TSharedPtr<const FVoxelOverlaySnapshotSet, ESPMode::ThreadSafe> Read;
	if (!TestTrue(TEXT("Empty authority proof decodes"), FVoxelRepresentationSync::DecodeSparsePart(Encoded.Bytes,
		Header, 0, Bounds, *Registry, Read, Error, Resources, Consumer))) return false;
	TestEqual(TEXT("No generated column data over the network"), Read->Num(), 0);
	TestFalse(TEXT("Frozen result cannot be consumed twice"), Build.Advance(Encoded, Complete, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FVoxelNetworkRemoteAdmissionCapacityTest,
	"WHFramework.Voxel.Network.RemoteAdmissionCapacity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNetworkRemoteAdmissionCapacityTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	TestTrue(TEXT("A full sparse fragment fits the protocol transfer"), FVoxelRepresentationSync::MaximumRawPartBytes + 1024 < FVoxelNetworkCodec::MaxRepresentationBytes);

	const auto Resources = MakeShared<FVoxelTerrainResources, ESPMode::ThreadSafe>();
	const auto Consumer = FVoxelGenerationConsumerKey::Section(73, FGuid::NewGuid(), 1, {}, 1);
	auto OtherAttempt = Consumer;
	++OtherAttempt.RequestSerial;
	FVoxelTerrainResourceLimits Limits;
	Limits.WorkingBytes = 8 * 1024 * 1024;
	if (!Resources->Configure(Limits)) return false;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> OtherLease, OwnLease;
	if (!Resources->Acquire(OtherAttempt, EVoxelTerrainResourcePool::Working, 6 * 1024 * 1024, OtherLease) ||
		!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Working, 32768, OwnLease)) return false;
	FVoxelCoarseBuildStorage Storage(Resources, Consumer, nullptr, nullptr);
	Storage.WorkingCapacityBytes = 4 * 1024 * 1024;
	FVoxelTaskResult Result;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Working;
	TestFalse(TEXT("Real coarse capacity acquisition waits"), Storage.BeginCount(Result, Working));
	TestEqual(TEXT("Waiting is memory blocked"), uint8(Storage.BlockReason()), uint8(EVoxelTaskBlockReason::Memory));
	OwnLease.Reset();
	TestEqual(TEXT("Own cleanup cannot trigger a retry loop"), uint8(Storage.BlockReason()), uint8(EVoxelTaskBlockReason::Memory));
	OtherLease.Reset();
	TestEqual(TEXT("Another attempt on the same module wakes waiting work"), uint8(Storage.BlockReason()), uint8(EVoxelTaskBlockReason::None));
	TestTrue(TEXT("Original consumer resumes successfully"), Storage.BeginCount(Result, Working));
	return true;
}

#endif
