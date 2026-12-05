#pragma once

#include "Ability/Inventory/InventoryDomain.h"
#include "Scene/Object/SceneObjectRecord.h"

class ASceneObjectActor;
class UInventoryModule;
class USceneModule;
class USceneObjectData;
class FVoxelInventoryDomainBridge;
struct FVoxelPreparedInventoryCommit;
enum class EInventoryResultCode : uint8;

/** Transaction adapter for runtime-created scene objects. */
class WHFRAMEWORK_API FSceneObjectInventoryDomainBridge final : public IInventoryDomainAdapter,
	public TSharedFromThis<FSceneObjectInventoryDomainBridge>
{
public:
	explicit FSceneObjectInventoryDomainBridge(UInventoryModule& InInventory);
	bool Register(FString& OutError);
	bool AttachScene(USceneModule& InScene, FString& OutError);
	bool DetachScene(FString& OutError);
	bool IsAttached() const { return Scene.IsValid(); }
	bool HasPendingTransactions() const { return !Pending.IsEmpty(); }
	void SetProjectStateFlusher(TFunction<bool(FString&)> InFlusher) { ProjectStateFlusher = MoveTemp(InFlusher); }
	void SetResidencyFilter(TFunction<bool(const FSceneObjectRecord&)> InFilter) { ResidencyFilter = MoveTemp(InFilter); }
	bool SyncRecordResidency(const FGuid& InId, FString& OutError);
	bool ShowTransient(const FSceneObjectRecord& InRecord, FString& OutError);
	bool SuspendTransient(const FInventoryDomainRecord& InRecord, FString& OutError);
	bool HasTransient(const FGuid& InId) const { return TransientActors.FindRef(InId).IsValid(); }
	bool HasTransientDependent(const FGuid& InId) const;
	bool CanChangeMotion(const FGuid& InId, const USceneObjectData& InData) const;
	void FindTerrainDependents(const FIntVector& InCell, TArray<FGuid>& OutIds) const;
	bool FindTransientSupportRecord(const FGuid& InId, FSceneObjectRecord& OutRecord, FString& OutError) const;
	bool EnumerateTransientRecords(TArray<FSceneObjectRecord>& OutRecords, FString& OutError) const;
	bool ValidateTerrainChanges(const FGuid& InTransactionId, const FVoxelPreparedInventoryCommit& InPrepared,
		const FVoxelInventoryDomainBridge& InVoxelBridge, FString& OutError);
	void CompleteTerrainChanges(const FGuid& InTransactionId, bool bCommitted);
	void RemoveTransient(const FGuid& InId);

	virtual FName GetDomain() const override;
	virtual bool Prepare(const FGuid& InTransactionId, TConstArrayView<FInventoryDomainRedo> InChanges, FString& OutError) override;
	virtual bool ValidatePrepared(const FGuid& InTransactionId, FString& OutError) const override;
	virtual bool ApplyCommitted(const FGuid& InTransactionId, const FInventoryDomainRedo& InRedo, FString& OutError) override;
	virtual void FinalizeCommitted(const FGuid& InTransactionId) override;
	virtual bool Restore(const FInventoryDomainRecord& InRecord, FString& OutError) override;
	virtual bool FlushPersistentState(FString& OutError) override;
	virtual void Publish(const FGuid& InTransactionId) override;
	virtual void Cancel(const FGuid& InTransactionId) override;

private:
	EInventoryResultCode ProjectSupports(TArray<FInventoryDomainRedo>& InOutChanges, FString& OutError) const;
	bool FlushMotionState(FString& OutError);
	void IndexSupport(const FSceneObjectRecord& InRecord);
	void RemoveSupportIndex(const FGuid& InId);
	void BindLevelMotionGuard(ASceneObjectActor& InActor);
	void ClearLevelMotionGuards();
	struct FPrepared
	{
		TMap<FGuid, TWeakObjectPtr<ASceneObjectActor>> Created;
		TMap<FGuid, FSceneObjectRecord> CreatedRecords;
		TSet<FGuid> Adopted;
		TSet<FGuid> DormantCreated;
		TMap<FGuid, TWeakObjectPtr<ASceneObjectActor>> Updated;
		TMap<FGuid, FSceneObjectRecord> BeforeUpdates;
		TMap<FGuid, FSceneObjectRecord> AfterUpdates;
		TMap<FGuid, TWeakObjectPtr<ASceneObjectActor>> Deleted;
		TMap<FGuid, FSceneObjectRecord> BeforeDeletes;
	};

	ASceneObjectActor* PrepareActor(const FInventoryDomainRecord& InRecord, FString& OutError);
	void DestroyPrepared(FPrepared& InPrepared) const;
	TWeakObjectPtr<UInventoryModule> Inventory;
	TWeakObjectPtr<USceneModule> Scene;
	FDelegateHandle SceneActorRegisteredHandle;
	TArray<TWeakObjectPtr<ASceneObjectActor>> GuardedLevelActors;
	TMap<FGuid, FPrepared> Pending;
	TMap<FGuid, TWeakObjectPtr<ASceneObjectActor>> Actors;
	TMap<FGuid, TWeakObjectPtr<ASceneObjectActor>> TransientActors;
	// 临时对象及休眠对象保留完整记录，不写入持久领域存储。
	TMap<FGuid, FSceneObjectRecord> TransientRecords;
	struct FTransientSupportUpdate { FSceneObjectRecord Record; TArray<uint8> Bytes; };
	mutable TMap<FGuid, TMap<FGuid, FTransientSupportUpdate>> PendingTransientSupports;
	TMultiMap<FGuid, FGuid> SupportChildren;
	TMap<FGuid, TArray<TPair<FGuid, FGuid>>> SupportByChild;
	TMultiMap<FIntVector, FGuid> TerrainSupportChildren;
	TMap<FGuid, TArray<FIntVector>> TerrainSupportByChild;
	TMap<FGuid, TArray<uint8>> SuspendedTransientRecords;
	TFunction<bool(FString&)> ProjectStateFlusher;
	TFunction<bool(const FSceneObjectRecord&)> ResidencyFilter;
};
