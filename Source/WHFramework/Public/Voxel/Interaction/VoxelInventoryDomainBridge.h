#pragma once

#include "Ability/Inventory/InventoryPlanTypes.h"
#include "CoreMinimal.h"
#include "Ability/Inventory/InventoryDomain.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"

class UInventoryModule;
class FInventoryItemRegistry;
struct FInventoryProfileDefinition;

class WHFRAMEWORK_API FVoxelInventoryDomainBridge final : public IInventoryDomainAdapter,
    public TSharedFromThis<FVoxelInventoryDomainBridge>
{
public:
    explicit FVoxelInventoryDomainBridge(UInventoryModule& InSystem);
    virtual ~FVoxelInventoryDomainBridge() override;
    bool Register(FString& OutError);
    bool AttachRuntime(FVoxelWorldRuntime& InRuntime, FString& OutError);
    void DetachRuntime();
    void SetPublisher(TFunction<void(const FVoxelEditBatch&)> InPublisher);
    void SetPreparedValidator(TFunction<bool(const FGuid&, const FVoxelPreparedInventoryCommit&, FString&)> InValidator);
    void SetPreparedCompletion(TFunction<void(const FGuid&, bool)> InCompletion);
    bool BindContainer(const FGuid& InInventoryId, const FIntVector& InAnchor);
    void UnbindContainer(const FGuid& InInventoryId);
    FGuid FindInventoryAt(const FIntVector& InAnchor) const;
    bool AppendEdit(const TArray<FVoxelCellEdit>& InCells, const TArray<FVoxelEntityEdit>& InEntities,
        TArray<FInventoryDomainRedo>& InOutChanges, FString& OutError);
    bool ReadPreparedBlock(const FGuid& InTransactionId, const FIntVector& InPosition, FVoxelBlockState& OutState) const;
    EVoxelCustomSourceQuery GatherPreparedCustomSources(const FGuid& InTransactionId, const FBox& InBounds,
        double InBlockSize, FVoxelCustomSourceResults& OutResults, FString& OutError) const;
    bool PrepareProjection(TConstArrayView<FInventoryDomainRedo> InChanges, FVoxelPreparedInventoryCommit& OutPrepared, FString& OutError) const;
    void CancelProjection(FVoxelPreparedInventoryCommit& InPrepared) const;
    bool ReadProjectedBlock(const FVoxelPreparedInventoryCommit& InPrepared, const FIntVector& InPosition, FVoxelBlockState& OutState) const;
    EVoxelCustomSourceQuery GatherProjectedCustomSources(const FVoxelPreparedInventoryCommit& InPrepared, const FBox& InBounds,
        double InBlockSize, FVoxelCustomSourceResults& OutResults, FString& OutError) const;

    // 迁移检查点内的体素区块，并核对容器与迁移后的主库存保持一致。

    virtual FName GetDomain() const override;
    virtual bool Prepare(const FGuid& InTransactionId, TConstArrayView<FInventoryDomainRedo> InChanges, FString& OutError) override;
    virtual bool ValidatePrepared(const FGuid& InTransactionId, FString& OutError) const override;
    virtual bool ApplyCommitted(const FGuid& InTransactionId, const FInventoryDomainRedo& InRedo, FString& OutError) override;
    virtual void FinalizeCommitted(const FGuid& InTransactionId) override;
    virtual bool Restore(const FInventoryDomainRecord& InRecord, FString& OutError) override;
    virtual void Publish(const FGuid& InTransactionId) override;
    virtual void Cancel(const FGuid& InTransactionId) override;

private:
    struct FPending
    {
        FVoxelPreparedInventoryCommit Prepared;
        FVoxelEditBatch Committed;
        TArray<FGuid> EntityIds;
        bool bApplied = false;
    };

    UInventoryModule& System;
    FVoxelWorldRuntime* Runtime = nullptr;
    TMap<FGuid, FIntVector> ContainerAnchors;
    TMap<FGuid, TSharedPtr<FPending>> Pending;
    TFunction<void(const FVoxelEditBatch&)> Publisher;
    TFunction<bool(const FGuid&, const FVoxelPreparedInventoryCommit&, FString&)> PreparedValidator;
    TFunction<void(const FGuid&, bool)> PreparedCompletion;

    bool ProjectInventories(const FInventoryPlan& InPlan, TArray<FInventoryDomainRedo>& InOutChanges, FString& OutError);
    bool ReadCurrent(const FIntVector& InSection, FVoxelInventorySectionTarget& OutTarget, FString& OutError) const;
    bool PutTarget(const FVoxelInventorySectionTarget& InTarget, TArray<FInventoryDomainRedo>& InOutChanges, FString& OutError) const;
    bool ValidateRecord(TConstArrayView<uint8> InBytes, FString& OutError) const;
    bool RestoreBindings(const FVoxelPersistentSection& InSection, FString& OutError);
    FGuid SectionId(const FIntVector& InSection) const;
};
