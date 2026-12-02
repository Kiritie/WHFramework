#pragma once

#include "Ability/Inventory/InventoryDomain.h"

class UInventoryModule;

// 网络背包已经确认的最近一批格操作，按持久角色保存并与库存一起进日志。
namespace InventorySlotCommitReceipts
{
    constexpr int32 MaximumEntries = 64;
    constexpr int32 MaximumBytes = 18 + MaximumEntries * 57;
    struct FEntry
    {
        FGuid Connection;
        FInventoryCommandResult Result;
    };

    bool Register(UInventoryModule& World, FString& Error);
    bool Append(const UInventoryModule& World, const FInventoryAuthorityContext& Authority,
        const FInventoryCommandResult& Result, TArray<FInventoryDomainRedo>& Changes, FString& Error);
    const FInventoryDomainRecord* Find(const UInventoryModule& World, const FGuid& Owner);
    bool Decode(TConstArrayView<uint8> Bytes, FGuid& Owner, TArray<FEntry>& Out, FString& Error);
}
