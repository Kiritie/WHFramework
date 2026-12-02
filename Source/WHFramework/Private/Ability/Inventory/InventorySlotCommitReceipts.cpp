#include "Ability/Inventory/InventorySlotCommitReceipts.h"

#include "Ability/Inventory/InventoryBinaryArchive.h"
#include "Ability/Inventory/InventoryModule.h"

namespace InventorySlotCommitReceipts
{
    static const FName Domain(TEXT("WH.InventorySlotReceipts"));

    bool Decode(TConstArrayView<uint8> Bytes, FGuid& Owner, TArray<FEntry>& Out, FString& Error)
    {
        Out.Reset();
        FInventoryBinaryReader Reader(Bytes);
        const uint8 Schema = Reader.U8();
        Owner = Reader.Guid();
        const uint8 Count = Reader.U8();
        if (Schema == 1 && Owner.IsValid() && Count > 0 && Count <= MaximumEntries && Bytes.Num() == 18 + Count * 57)
        {
            Out.Reserve(Count);
            for (uint8 Index = 0; Index < Count; ++Index)
            {
                FEntry& Entry = Out.AddDefaulted_GetRef();
                Entry.Connection = Reader.Guid();
                Entry.Result.RequestId = Reader.U64();
                Entry.Result.TransactionId = Reader.Guid();
                Entry.Result.Code = EInventoryResultCode(Reader.U8());
                const uint64 Accepted = Reader.U64();
                const uint64 Remaining = Reader.U64();
                if (!Entry.Connection.IsValid() || !Entry.Result.RequestId || !Entry.Result.TransactionId.IsValid() ||
                    (Entry.Result.Code != EInventoryResultCode::Success && Entry.Result.Code != EInventoryResultCode::Partial) ||
                    Accepted > uint64(MAX_int64) || Remaining > uint64(MAX_int64)) break;
                Entry.Result.AcceptedCount = int64(Accepted);
                Entry.Result.RemainingCount = int64(Remaining);
                if (Index + 1 == Count && Reader.AtEnd()) return true;
            }
        }
        Out.Reset();
        Error = TEXT("Inventory.InvalidSlotCommitReceipts");
        return false;
    }

    bool Register(UInventoryModule& World, FString& Error)
    {
        return World.RegisterRecordDomain(Domain, MaximumBytes, [](TConstArrayView<uint8> Bytes, FString& DecodeError)
        {
            FGuid Owner;
            TArray<FEntry> Entries;
            return Decode(Bytes, Owner, Entries, DecodeError);
        }, Error);
    }

    const FInventoryDomainRecord* Find(const UInventoryModule& World, const FGuid& Owner)
    {
        return World.GetRecords().Find(Domain, Owner);
    }

    bool Append(const UInventoryModule& World, const FInventoryAuthorityContext& Authority, const FInventoryCommandResult& Result,
        TArray<FInventoryDomainRedo>& Changes, FString& Error)
    {
        const FGuid Owner = Authority.GetActorId();
        if (!Owner.IsValid() || !Authority.GetConnectionId().IsValid() || !Result.RequestId ||
            Changes.ContainsByPredicate([&Owner](const FInventoryDomainRedo& Change) { return Change.Domain == Domain && Change.EntityId == Owner; }))
        {
            Error = TEXT("Inventory.InvalidSlotReceiptOwner");
            return false;
        }
        const FInventoryDomainRecord* Previous = Find(World, Owner);
        FGuid StoredOwner;
        TArray<FEntry> Entries;
        if (Previous && (Previous->bDeleted || Previous->Revision == MAX_uint64 ||
            !Decode(Previous->Bytes, StoredOwner, Entries, Error) || StoredOwner != Owner))
        {
            Error = TEXT("Inventory.InvalidSlotReceiptOwner");
            return false;
        }
        if (Entries.ContainsByPredicate([&](const FEntry& Entry)
        {
            return Entry.Connection == Authority.GetConnectionId() && Entry.Result.RequestId == Result.RequestId;
        }))
        {
            Error = TEXT("Inventory.SlotReceiptAlreadyRecorded");
            return false;
        }
        FInventoryBinaryWriter Writer(MaximumBytes);
        Writer.U8(1);
        Writer.Guid(Owner);
        const int32 First = Entries.Num() == MaximumEntries ? 1 : 0;
        Writer.U8(uint8(Entries.Num() - First + 1));
        const auto Write = [&Writer](const FGuid& Connection, const FInventoryCommandResult& Receipt)
        {
            Writer.Guid(Connection);
            Writer.U64(Receipt.RequestId);
            Writer.Guid(Receipt.TransactionId);
            Writer.U8(uint8(Receipt.Code));
            Writer.U64(uint64(Receipt.AcceptedCount));
            Writer.U64(uint64(Receipt.RemainingCount));
        };
        for (int32 Index = First; Index < Entries.Num(); ++Index) Write(Entries[Index].Connection, Entries[Index].Result);
        Write(Authority.GetConnectionId(), Result);
        if (!Writer.IsValid())
        {
            Error = TEXT("Inventory.SlotReceiptEncodingFailed");
            return false;
        }
        FInventoryDomainRedo& Redo = Changes.AddDefaulted_GetRef();
        Redo.Domain = Domain;
        Redo.EntityId = Owner;
        Redo.ExpectedRevision = Previous ? Previous->Revision : 0;
        Redo.TargetRevision = Redo.ExpectedRevision + 1;
        Redo.AfterBytes = Writer.TakeBytes();
        return true;
    }
}
