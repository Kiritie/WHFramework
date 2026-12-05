#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/Streaming/VoxelInterest.h"
#include "Voxel/Task/VoxelTaskScheduler.h"

class UVoxelModule;
class UVoxelCollisionComponent;
struct FVoxelSectionCollisionResult;
struct FVoxelFineShardGeometry;
struct FVoxelCollisionEvidenceNode;
struct FVoxelSection;
struct FVoxelFineOverlayVersionProof;
struct FVoxelFineShardKey;

struct WHFRAMEWORK_API FVoxelPhysicsReceipt
{
	uint64 WorldEpoch = 0;
	FGuid SceneEpoch;
	int32 PhysicsStep = INDEX_NONE;
	FIntVector Section = FIntVector::ZeroValue;
	uint64 SectionToken = 0;
	uint64 DataRevision = 0;
	uint64 ContentRevision = 0;
	uint64 RegistryRevision = 0;
	uint64 ShapeRevision = 0;
	uint64 BodyGeneration = 0;
	uint64 SectionIncarnation = 0;
	FGuid PresenterOwnerId;
	uint64 NeighborRevision = 0;

	bool MatchesInput(const FVoxelTaskStamp& InInput, const FGuid& InSceneEpoch) const;
};

// 物理线程执行同步标记后形成的不可变证据根，供安全范围读者保持。
struct WHFRAMEWORK_API FVoxelCollisionCoverageSnapshot
{
	TSharedPtr<const FVoxelCollisionEvidenceNode, ESPMode::ThreadSafe> Root;
	uint64 WorldEpoch = 0;
	uint64 Serial = 0;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
	const FVoxelPhysicsReceipt* Find(const FIntVector& InSection) const;
};

class WHFRAMEWORK_API FVoxelCollisionPresenter
{
public:
	FVoxelCollisionPresenter(UVoxelModule& InModule, FVoxelTaskScheduler& InScheduler, uint64 InWorldEpoch);
	void Tick(const TMap<FIntVector, FVoxelExactDemand>& InDemand, uint64 InInterestRevision);
	bool OnTask(FVoxelTaskResult&& InResult);
	void InvalidateSection(const FIntVector& InSection);
	void InvalidateNeighbors(const FIntVector& InSection);
	void NotifySectionDataReady(const FIntVector& InSection);
	void NotifyFineGeometryReady(const FVoxelFineShardKey& InKey);
	bool EnsureNavigationDemand(
		const FIntVector& InSection);
	bool IsReady(const FIntVector& InSection) const;
	bool HasCurrentCollisionFailure(const FIntVector& InSection) const;
#if !UE_BUILD_SHIPPING
	FString DescribePendingCollision(const FIntVector& InSection) const;
#endif
	bool IsReadyEmpty(const FIntVector& InSection) const;
	bool CaptureCurrentReceipt(const FIntVector& InSection, FVoxelPhysicsReceipt& OutReceipt) const;
	TSharedPtr<const FVoxelCollisionCoverageSnapshot, ESPMode::ThreadSafe> CaptureSnapshot() const;
	void Reset();

private:
#if WITH_DEV_AUTOMATION_TESTS
	friend class FVoxelNavigationNativeTileTest;
	friend class FVoxelNavigationResidencyTest;
#endif

	struct FPhysicsSync
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
		TAtomic<bool> bComplete{false};
		TAtomic<bool> bCommitted{false};
		TAtomic<int32> Step{INDEX_NONE};
	};
	struct FPhysicsSyncCommand;
	struct FControlState;
	struct FBodyRecord
	{
		TStrongObjectPtr<UVoxelCollisionComponent> Component;
		TStrongObjectPtr<UVoxelCollisionComponent> PreparingComponent;
		TStrongObjectPtr<UVoxelCollisionComponent> RetiringComponent;
		TSharedPtr<FVoxelSectionCollisionResult, ESPMode::ThreadSafe> Prepared;
		TSharedPtr<FVoxelSectionCollisionResult, ESPMode::ThreadSafe> SyncPrepared;
		TSharedPtr<const FVoxelFineOverlayVersionProof, ESPMode::ThreadSafe> InstalledOverlayVersion;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InstalledLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> PreparingLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> RetiringLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> EvidenceLease;
		TSharedPtr<FPhysicsSync, ESPMode::ThreadSafe> Sync;
		FVoxelTaskStamp PreparedStamp;
		FVoxelTaskStamp InstalledStamp;
		FVoxelTaskStamp RequestedStamp;
		FVoxelTaskStamp FailedStamp;
		FVoxelPhysicsReceipt Receipt;
		FIntVector Section = FIntVector::ZeroValue;
		FBodyRecord* Previous = nullptr;
		FBodyRecord* Next = nullptr;
		FBodyRecord* ActivePrevious = nullptr;
		FBodyRecord* ActiveNext = nullptr;
		uint64 QueueSerial = 0;
		double QueuedAt = 0.0;
		bool bInstalled = false;
		bool bInstalledFromFineGeometry = false;
		bool bRetiring = false;
		bool bHasFailure = false;
		bool bActive = false;
		bool bInstalledEmpty = false;
		uint8 RequestedUnknownHaloMask = 0;
		uint8 InstalledUnknownHaloMask = 0;
		uint8 OcclusionRefreshMask = 0;
		FVoxelGenerationConsumerKey AdmissionConsumer;
		FVoxelGenerationConsumerKey CapacityConsumer;
		uint64 CapacityVersion = 0;
		bool bCapacityBlocked = false;
		TOptional<FIntVector> GroupAnchor;
		FGuid RejectedGroupGeometry;
		bool bGroupInvalidated = false;
	};
	FBodyRecord* FindBody(const FIntVector& InSection) const;
	const FVoxelExactDemand* FindCollisionDemand(const FIntVector& InSection,
		const TMap<FIntVector, FVoxelExactDemand>& InPlanned) const;
	bool HasCollisionGroupDemand(const FIntVector& InAnchor, const TMap<FIntVector, FVoxelExactDemand>& InPlanned) const;
	const FVoxelSection* FindSectionForCollision(const FIntVector& InSection, bool bAllowMovementAllocation);
	void QueueReadySection(const FIntVector& InSection);
	FBodyRecord* FindOrAddBody(const FVoxelGenerationConsumerKey& InConsumer);
	void RemoveBody(FBodyRecord& InBody);
	void RequestCollision(const FIntVector& InSection, uint64 InRevision, const FVoxelExactDemand& InDemand,
		const TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe>& InReadyGeometry = nullptr);
	bool TryPrepareGroup(const FIntVector& InSection,
		const TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe>& InGeometry,
		const FVoxelExactDemand& InDemand);
	bool IsGroupCurrent(const FBodyRecord& InOwner) const;
	bool ReserveGroupEvidence(const FBodyRecord& InOwner);
	void ApplyGroupReceipts(FBodyRecord& InOwner, bool bInCurrent);
	void ResetGroup(FBodyRecord& InOwner, const FGuid& InRejectedGeometry = {});
	void SetReceipt(FBodyRecord& InBody, int32 InPhysicsStep);
	FVoxelTaskStamp CaptureInputStamp(const FIntVector& InSection) const;
	TSharedPtr<FPhysicsSync, ESPMode::ThreadSafe> PreparePhysicsSync(const FIntVector& InSection);
	void AdvanceBody(const FIntVector& InSection, FBodyRecord& InBody,
		TSharedPtr<FPhysicsSync, ESPMode::ThreadSafe>& InOutEmptySync);
	void InstallEvidence(const FIntVector& InSection, FBodyRecord& InBody, bool bInRetired);
	bool IsDemanded(const FIntVector& InSection) const;
	void BeginRetirement(FBodyRecord& InBody);
	bool IsReady(const FIntVector& InSection, const FVoxelSection* InData, const FBodyRecord* InBody) const;

private:
	UVoxelModule& Module;
	FVoxelTaskScheduler& Scheduler;
	uint64 WorldEpoch = 0;
	FGuid OwnerId = FGuid::NewGuid();
	FGuid SceneEpoch = FGuid::NewGuid();
	uint64 NextBodyGeneration = 0;
	uint64 NextBodyQueueSerial = 0;
	uint64 NextLeaseSerial = 0;
	uint64 CoverageSerial = 0;
	int32 DemandCursor = 0;
	int32 CriticalDemandCursor = 0;
	TOptional<uint64> StandaloneDemandRevision;
	int32 StandaloneDiscoveryRemaining = 0;
	TSharedPtr<FControlState, ESPMode::ThreadSafe> Control;
	TSharedPtr<const FVoxelCollisionCoverageSnapshot, ESPMode::ThreadSafe> Coverage;
	FVoxelTerrainWorkSelection Selection;
	double StepCostMicroseconds = 20.0;
#if !UE_BUILD_SHIPPING
	double NextActiveDiagnostic = 0.0;
	uint64 EmptyBuilds = 0;
	uint64 NonemptyBuilds = 0;
	uint64 SharedMeshBuilds = 0;
	uint64 EmptyReceipts = 0;
	uint64 NonemptyReceipts = 0;
#endif
};
