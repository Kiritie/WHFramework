#pragma once

#include "Common/LifecycleTypes.h"
#include "Ability/Inventory/InventorySnapshotTypes.h"
#include "Ability/Inventory/InventoryCommandTypes.h"
#include "Ability/Inventory/InventoryPlanTypes.h"
#include "Ability/Inventory/InventoryArchiveFreeze.h"
#include "CoreMinimal.h"
#include "Main/Base/ModuleBase.h"
#include "Ability/Inventory/InventoryDomain.h"
#include "Ability/Inventory/InventoryPlanner.h"
#include "Ability/Inventory/InventoryJournal.h"
#include "InventoryModule.generated.h"

class UAbilityInventoryBase;
class UInventoryItemAssetCatalog;
class UInventoryNetworkComponent;
class FInventoryTransactionService;
class FInventoryCommitCoordinator;

using FInventoryAccessValidator = TFunction<EInventoryResultCode(APlayerController*, const FGuid&, bool)>;
using FInventoryMutationValidator = TFunction<EInventoryResultCode(APlayerController*, const FGuid&, const FInventorySnapshot&, const FInventorySnapshot&)>;
// Projectors prepare domain records from the complete plan before validation and commit. They must not
// publish state or perform other observable mutations; a failed transaction discards the prepared records.
using FInventorySnapshotProjector = TFunction<EInventoryResultCode(const FInventoryAuthorityContext&, const FInventoryPlan&,
    TArray<FInventoryDomainRedo>&, FString&)>;

struct WHFRAMEWORK_API FInventoryAccessBinding
{
    FGuid InventoryId;
    TWeakObjectPtr<UObject> LifetimeOwner;
    FVector Location = FVector::ZeroVector;
    float MaximumDistance = 350.f;
    bool bDistanceLimited = true;
    FInventoryAccessValidator Validator;
    FInventoryMutationValidator MutationValidator;
};

UCLASS()
class WHFRAMEWORK_API UInventoryModule : public UModuleBase
{
    GENERATED_BODY()

public:
    UInventoryModule();
    UInventoryModule(FVTableHelper& Helper);
    virtual ~UInventoryModule() override;
    virtual void OnTermination(EPhase InPhase) override;
    virtual void OnRefresh(float DeltaSeconds, bool bInEditor) override;

    static UInventoryModule* GetPtr(UWorld* InWorld);

    bool Configure(TConstArrayView<FInventoryItemDefinition> InItems, TConstArrayView<FInventoryProfileDefinition> InProfiles,
        TSharedPtr<FInventoryRuleProvider> InRules, FString& OutError);
    bool SetItemAssets(UInventoryItemAssetCatalog* InAssets);
    const UInventoryItemAssetCatalog* GetItemAssets() const;
    bool RegisterRecordDomain(FName InDomain, int32 InMaximumBytes, FInventoryRecordValidator InValidator, FString& OutError);
    bool RegisterDomainAdapter(TSharedRef<IInventoryDomainAdapter> InAdapter, FString& OutError);
    bool RegisterSnapshotProjector(FName InName, FInventorySnapshotProjector InProjector, FString& OutError);
    bool OpenStore(const FGuid& InWorldId, const FGuid& InStoreId, const FString& InDirectory, bool bInCreateNew, FString& OutError);
    // A transient store is the only store in this UWorld's lifetime. Stop external domain services before
    // closing it, then destroy the world rather than attempting to reuse its adapters or projections.
    bool OpenTransientStore(const FGuid& InWorldId, const FGuid& InStoreId, FString& OutError);
    bool IsTransientStore() const;
    bool CaptureArchiveSnapshot(FInventoryArchiveSnapshot& OutSnapshot, FString& OutError);
    bool FreezeArchive(const FGuid& InOperationId, FInventoryArchiveSnapshot& OutSnapshot, FString& OutError);
    bool ReleaseArchive(const FGuid& InOperationId, FString& OutError);
    bool AdoptArchive(const FGuid& InOperationId, FInventoryPreparedStore& InPrepared, FString& OutError);
    bool IsArchiveFrozen() const;
    TSharedPtr<FInventoryArchiveFreeze, ESPMode::ThreadSafe> GetArchiveFreeze() const { return ArchiveFreeze; }
    bool SaveCheckpoint(FString& OutError);
    bool CloseStore(bool bInCheckpoint, FString& OutError);
    bool IsReady() const;
    bool IsRuntimeBusinessOpen() const;
    bool CanRetireRuntime() const;
    bool IsQuarantined() const;
    const FString& GetFailureReason() const;
    void ReportProjectionFailure(const FString& InReason);

    FGuid GetWorldId() const;
    FGuid GetStoreId() const;
    FGuid GetWorldEpoch() const;
    const FInventoryItemRegistry& GetRegistry() const;
    const TMap<FPrimaryAssetId, FInventoryProfileDefinition>& GetProfiles() const;
    const FInventoryRuleProvider* GetRules() const;
    const FInventoryRecordStore& GetRecords() const;

    UAbilityInventoryBase* Resolve(const FGuid& InInventoryId);
    bool GetSnapshot(const FGuid& InInventoryId, FInventorySnapshot& OutSnapshot, FString& OutError) const;
    bool Retire(const FGuid& InInventoryId, FString& OutError);
    bool AcquireLease(const FGuid& InInventoryId);
    void ReleaseLease(const FGuid& InInventoryId);
    bool HasActiveLease(const FGuid& InInventoryId) const { return LeaseCounts.FindRef(InInventoryId) > 0; }
    bool SetAccessBinding(FInventoryAccessBinding InBinding);
    void RemoveAccessBinding(const FGuid& InInventoryId);
    EInventoryResultCode ValidateAccess(APlayerController* InController, const FGuid& InPlayerId,
        const FGuid& InInventoryId, bool bInWrite) const;

    FInventoryAuthorityContext MakeServerAuthority(const FGuid& InActorId, FName InReason) const;
    FInventoryCommandResult ExecuteAuthorizedBatch(const FInventoryBatchRequest& InRequest, const FInventoryAuthorityContext& InAuthority);
    void EnqueueAuthorizedBatch(FInventoryBatchRequest InRequest, FInventoryAuthorityContext InAuthority,
        TFunction<void(const FInventoryCommandResult&)> InCompletion);

    FInventoryCommitted OnCommitted;
    FInventoryRecordsCommitted OnRecordsCommitted;
    FInventoryRetired OnRetired;
    FInventoryRetired OnDeleted;
    FSimpleMulticastDelegate OnClosing;
    FSimpleMulticastDelegate OnStoreAdopted;

protected:
    virtual bool PrepareInventoryTermination(FString& OutError);
    virtual bool IsRuntimeBusinessAvailable() const { return true; }

private:
    enum class EStoreSessionHistory : uint8
    {
        None,
        PersistentOpened,
        TransientOpened
    };

    UPROPERTY(Transient)
    TMap<FGuid, TObjectPtr<UAbilityInventoryBase>> Active;

    UPROPERTY(Transient)
    TObjectPtr<UInventoryItemAssetCatalog> ItemAssets;

    struct FQueuedRequest
    {
        FInventoryBatchRequest Request;
        FInventoryAuthorityContext Authority;
        TFunction<void(const FInventoryCommandResult&)> Completion;
    };

    FInventoryItemRegistry Registry;
    TMap<FPrimaryAssetId, FInventoryProfileDefinition> Profiles;
    TSharedPtr<FInventoryRuleProvider> Rules;
    FInventoryRecordStore Records;
    TMap<FName, TSharedRef<IInventoryDomainAdapter>> Adapters;
    TMap<FName, FInventorySnapshotProjector> SnapshotProjectors;
    TMap<FGuid, TArray<uint8>> Cold;
    TMap<FGuid, FInventoryTombstone> Tombstones;
    TMap<FGuid, FGuid> InstanceOwners;
    TMap<FGuid, int32> LeaseCounts;
    TSet<FGuid> PendingRetire;
    TSet<FGuid> FailedRetireReports;
    TMap<FGuid, FInventoryAccessBinding> AccessBindings;
    TArray<FQueuedRequest> Queue;
    TUniquePtr<FInventoryTransactionService> Transactions;
    FInventoryJournal Journal;
    EStoreSessionHistory StoreSessionHistory = EStoreSessionHistory::None;
    FGuid WorldId;
    FGuid StoreId;
    FGuid WorldEpoch;
    TSharedPtr<FInventoryArchiveFreeze, ESPMode::ThreadSafe> ArchiveFreeze;
    FString FailureReason;
    bool bConfigured = false;
    bool bOpen = false;
    bool bQuarantined = false;
    bool bCommitting = false;
    bool bPublishing = false;
    bool bClosing = false;
    bool bCloseInProgress = false;
    bool bCloseNotificationSent = false;
    bool bDrainingQueue = false;

    FInventoryAuthorityContext MakeClientAuthority(APlayerController* InController, const FGuid& InActorId,
        const FGuid& InConnectionId, TConstArrayView<FGuid> InInventories) const;
    bool ValidateInstances(TConstArrayView<FInventorySnapshot> InBefore, TConstArrayView<FInventorySnapshot> InAfter, FString& OutError) const;
    bool RebuildInstanceIndex(FString& OutError);
    bool CaptureCheckpoint(FInventoryCheckpoint& OutCheckpoint, FString& OutError) const;
    bool FlushDomainState(FString& OutError);
    bool OpenStoreInternal(const FGuid& InWorldId, const FGuid& InStoreId, const FString& InDirectory,
        bool bInCreateNew, bool bInTransient, FString& OutError);
    void Quarantine(const FString& InReason);
    bool DrainQueuedRequestsForClose(FString& OutError);
    friend class FInventoryTransactionService;
    friend class FInventoryCommitCoordinator;
    friend class UInventoryNetworkComponent;
};
