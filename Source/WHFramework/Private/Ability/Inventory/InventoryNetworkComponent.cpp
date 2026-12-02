#include "Ability/Inventory/InventoryNetworkComponent.h"
#include "Ability/Inventory/InventoryItemTypes.h"
#include "Ability/Inventory/InventorySnapshotTypes.h"
#include "Ability/Inventory/InventoryCommandTypes.h"

#include "Ability/Inventory/InventorySnapshotCodec.h"
#include "Ability/Inventory/InventorySlotCommitReceipts.h"
#include "Ability/Inventory/InventoryTransactionService.h"
#include "Ability/Inventory/InventoryModule.h"
#include "Engine/World.h"
#include "Engine/LocalPlayer.h"
#include "GameFramework/PlayerController.h"
#include "Gameplay/WHGameInstance.h"
#include "HAL/PlatformTime.h"
#include "Misc/Crc.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryWriter.h"

namespace InventoryNetworkFormat
{
    constexpr int32 ChunkBytes = 8192;
    constexpr int32 MaximumParticipants = 8;

    bool SerializeName(FArchive& InArchive, FName& InOutName)
    {
        uint16 ByteCount = 0;
        if(InArchive.IsSaving())
        {
            const FString Value = InOutName.ToString();
            if(Value.Len() > 128)
            {
                return false;
            }
            const FTCHARToUTF8 Utf8(*Value);
            if(Utf8.Length() > 512)
            {
                return false;
            }
            ByteCount = static_cast<uint16>(Utf8.Length());
            InArchive << ByteCount;
            InArchive.Serialize(const_cast<ANSICHAR*>(Utf8.Get()), ByteCount);
            return !InArchive.IsError();
        }
        InArchive << ByteCount;
        if(InArchive.IsError() || ByteCount == 0 || ByteCount > 512)
        {
            return false;
        }
        ANSICHAR Bytes[513] = {};
        InArchive.Serialize(Bytes, ByteCount);
        if(InArchive.IsError())
        {
            return false;
        }
        for(uint16 ByteIndex = 0; ByteIndex < ByteCount; ++ByteIndex)
        {
            if(Bytes[ByteIndex] == 0)
            {
                return false;
            }
        }
        const FUTF8ToTCHAR Converted(Bytes, ByteCount);
        if(Converted.Length() > 128)
        {
            return false;
        }
        const FString Value(Converted.Length(), Converted.Get());
        const FTCHARToUTF8 RoundTrip(*Value);
        if(RoundTrip.Length() != ByteCount || FMemory::Memcmp(RoundTrip.Get(), Bytes, ByteCount) != 0)
        {
            return false;
        }
        InOutName = FName(*Value);
        return true;
    }

    bool SerializeAsset(FArchive& InArchive, FPrimaryAssetId& InOutId)
    {
        FName Type = InOutId.PrimaryAssetType.GetName();
        FName Name = InOutId.PrimaryAssetName;
        if(!SerializeName(InArchive, Type) || !SerializeName(InArchive, Name))
        {
            return false;
        }
        if(InArchive.IsLoading())
        {
            InOutId = FPrimaryAssetId(FPrimaryAssetType(Type), Name);
        }
        return true;
    }

    bool SerializeTag(FArchive& InArchive, FGameplayTag& InOutTag)
    {
        FName Name = InOutTag.GetTagName();
        if(!SerializeName(InArchive, Name))
        {
            return false;
        }
        if(InArchive.IsLoading())
        {
            InOutTag = Name.IsNone() ? FGameplayTag() : FGameplayTag::RequestGameplayTag(Name, false);
            if(!Name.IsNone() && !InOutTag.IsValid())
            {
                return false;
            }
        }
        return true;
    }

    bool SerializeSlot(FArchive& InArchive, FInventorySlotKey& InOutSlot)
    {
        if(!SerializeTag(InArchive, InOutSlot.Group))
        {
            return false;
        }
        InArchive << InOutSlot.Index;
        return !InArchive.IsError() && InOutSlot.Index >= INDEX_NONE && InOutSlot.Index < FInventorySnapshotCodec::MaximumSlots;
    }

    bool SerializeSignature(FArchive& InArchive, FInventoryStackSignature& InOutSignature)
    {
        if(!SerializeAsset(InArchive, InOutSignature.ItemId))
        {
            return false;
        }
        InArchive << InOutSignature.Level;
        InArchive << InOutSignature.InstanceId;
        if(InOutSignature.Properties.Num() > FInventorySnapshotCodec::MaximumProperties)
        {
            return false;
        }
        uint8 Count = static_cast<uint8>(InOutSignature.Properties.Num());
        InArchive << Count;
        if(Count > FInventorySnapshotCodec::MaximumProperties)
        {
            return false;
        }
        if(InArchive.IsLoading())
        {
            InOutSignature.Properties.SetNum(Count);
        }
        for(FInventoryItemProperty& Property : InOutSignature.Properties)
        {
            if(InArchive.IsLoading())
            {
                Property = FInventoryItemProperty();
            }
            if(!SerializeName(InArchive, Property.Key))
            {
                return false;
            }
            InArchive << Property.SchemaVersion;
            uint8 Type = static_cast<uint8>(Property.Type);
            InArchive << Type;
            Property.Type = static_cast<EInventoryPropertyType>(Type);
            switch(Property.Type)
            {
                case EInventoryPropertyType::Integer:
                    InArchive << Property.IntValue;
                    break;
                case EInventoryPropertyType::Boolean:
                    InArchive << Property.BoolValue;
                    break;
                case EInventoryPropertyType::Guid:
                    InArchive << Property.GuidValue;
                    break;
                case EInventoryPropertyType::Name:
                    if(!SerializeName(InArchive, Property.NameValue))
                    {
                        return false;
                    }
                    break;
                default:
                    return false;
            }
            if(!Property.HasCanonicalFields())
            {
                return false;
            }
        }
        return !InArchive.IsError();
    }

    bool IsClientOperation(EInventoryOperationType InType)
    {
        return InType == EInventoryOperationType::Move || InType == EInventoryOperationType::Split ||
            InType == EInventoryOperationType::Merge || InType == EInventoryOperationType::Swap ||
            InType == EInventoryOperationType::Transfer || InType == EInventoryOperationType::Sort ||
            InType == EInventoryOperationType::QuickStack || InType == EInventoryOperationType::SetFavorite;
    }
}

bool FInventoryClientRequest::NetSerialize(FArchive& InArchive, UPackageMap* InMap, bool& bOutSuccess)
{
    bOutSuccess = false;
    InArchive << RequestId;
    InArchive << ConnectionId;
    InArchive << StoreId;
    InArchive << WorldEpoch;
    if(!InventoryNetworkFormat::SerializeName(InArchive, DomainAction))
    {
        return true;
    }
    uint8 OperationValue = static_cast<uint8>(Operation);
    InArchive << OperationValue;
    Operation = static_cast<EInventoryOperationType>(OperationValue);
    InArchive << SourceInventoryId;
    InArchive << TargetInventoryId;
    if(TargetInventories.Num() > InventoryNetworkFormat::MaximumParticipants)
    {
        return true;
    }
    uint8 TargetCount = static_cast<uint8>(TargetInventories.Num());
    InArchive << TargetCount;
    if(TargetCount > InventoryNetworkFormat::MaximumParticipants)
    {
        return true;
    }
    if(InArchive.IsLoading())
    {
        TargetInventories.SetNum(TargetCount);
    }
    for(FGuid& InventoryId : TargetInventories)
    {
        InArchive << InventoryId;
    }
    if(!InventoryNetworkFormat::SerializeSlot(InArchive, SourceSlot) || !InventoryNetworkFormat::SerializeSlot(InArchive, TargetSlot) ||
       !InventoryNetworkFormat::SerializeTag(InArchive, SourceGroup) || !InventoryNetworkFormat::SerializeTag(InArchive, TargetGroup))
    {
        return true;
    }
    InArchive << Quantity;
    InArchive << bAllowPartial;
    InArchive << bFavorite;
    InArchive << bAutomatic;
    if(!InventoryNetworkFormat::SerializeAsset(InArchive, DefinitionId))
    {
        return true;
    }
    InArchive << TargetEntityId;
    uint8 HasInstance = TargetInstanceId.IsValid() ? 1 : 0;
    InArchive.SerializeBits(&HasInstance, 1);
    if (HasInstance) InArchive << TargetInstanceId;
    else if (InArchive.IsLoading()) TargetInstanceId.Invalidate();
    InArchive << TargetLocation;
    InArchive << PlacementYaw;
    if(TargetLocation.ContainsNaN() || !FMath::IsFinite(PlacementYaw) || !InventoryNetworkFormat::SerializeSignature(InArchive, ExpectedSignature) ||
       Participants.Num() > InventoryNetworkFormat::MaximumParticipants)
    {
        return true;
    }
    uint8 ParticipantCount = static_cast<uint8>(Participants.Num());
    InArchive << ParticipantCount;
    if(ParticipantCount > InventoryNetworkFormat::MaximumParticipants)
    {
        return true;
    }
    if(InArchive.IsLoading())
    {
        Participants.SetNum(ParticipantCount);
    }
    for(FInventoryClientParticipant& Participant : Participants)
    {
        InArchive << Participant.InventoryId;
        InArchive << Participant.SessionId;
        InArchive << Participant.Revision;
        InArchive << Participant.Generation;
    }
    bOutSuccess = !InArchive.IsError();
    return true;
}

bool FInventorySnapshotChunk::NetSerialize(FArchive& InArchive, UPackageMap* InMap, bool& bOutSuccess)
{
    bOutSuccess = false;
    InArchive << ConnectionId;
    InArchive << StoreId;
    InArchive << WorldEpoch;
    InArchive << SessionId;
    InArchive << InventoryId;
    InArchive << TransferId;
    InArchive << Revision;
    InArchive << Generation;
    InArchive << Index;
    InArchive << Count;
    InArchive << TotalBytes;
    InArchive << Checksum;
    if(TotalBytes < 1 || TotalBytes > FInventorySnapshotCodec::MaximumBytes || Count < 1 ||
       Count != FMath::DivideAndRoundUp(TotalBytes, InventoryNetworkFormat::ChunkBytes) || Index < 0 || Index >= Count)
    {
        return true;
    }
    int32 ByteCount = Bytes.Num();
    InArchive << ByteCount;
    const int32 Expected = FMath::Min(InventoryNetworkFormat::ChunkBytes, TotalBytes - Index * InventoryNetworkFormat::ChunkBytes);
    if(ByteCount != Expected || ByteCount < 1 || ByteCount > InventoryNetworkFormat::ChunkBytes)
    {
        return true;
    }
    if(InArchive.IsLoading())
    {
        Bytes.SetNumUninitialized(ByteCount);
    }
    InArchive.Serialize(Bytes.GetData(), ByteCount);
    bOutSuccess = !InArchive.IsError();
    return true;
}

UInventoryNetworkComponent::UInventoryNetworkComponent()
{
    SetIsReplicatedByDefault(true);
    PrimaryComponentTick.bCanEverTick = true;
}

void UInventoryNetworkComponent::BeginPlay()
{
    Super::BeginPlay();
    APlayerController* Controller = Cast<APlayerController>(GetOwner());
    if(!Controller)
    {
        SetComponentTickEnabled(false);
        return;
    }
    InventoryModule = UInventoryModule::GetPtr(GetWorld());
	if (ULocalPlayer* LocalPlayer = Controller->GetLocalPlayer())
	{
		if (UWHGameInstance* Instance = GetWorld() ? Cast<UWHGameInstance>(GetWorld()->GetGameInstance()) : nullptr)
		{
			ClientReceiptLedger = Instance->GetInventoryReceiptLedger(LocalPlayer);
			bClientReceiptLedgerSessionOwned = ClientReceiptLedger.IsValid();
		}
	}
    if(UInventoryModule* World = InventoryModule.Get())
    {
        if(GetOwner()->HasAuthority())
        {
            CommitHandle = World->OnCommitted.AddUObject(this, &UInventoryNetworkComponent::HandleCommit);
            DeleteHandle = World->OnDeleted.AddUObject(this, &UInventoryNetworkComponent::HandleDeleted);
            ClosingHandle = World->OnClosing.AddUObject(this, &UInventoryNetworkComponent::HandleClosing);
            AdoptedHandle = World->OnStoreAdopted.AddUObject(this, &UInventoryNetworkComponent::HandleStoreAdopted);
        }
    }
	ApplyDeferredClientBegins();
}

void UInventoryNetworkComponent::EndPlay(const EEndPlayReason::Type InEndPlayReason)
{
    HandleClosing();
	bClientResetDeliveryClosed = true;
	if (!Pending.IsEmpty() && ConnectionId.IsValid())
		ClientReset_Implementation(ConnectionId, EInventoryResultCode::WorldNotReady);
    if(UInventoryModule* World = InventoryModule.Get())
    {
        World->OnCommitted.Remove(CommitHandle);
        World->OnDeleted.Remove(DeleteHandle);
        World->OnClosing.Remove(ClosingHandle);
        World->OnStoreAdopted.Remove(AdoptedHandle);
        if(World->Transactions)
        {
            World->Transactions->ForgetConnection(ConnectionId);
        }
    }
    Actions.Reset();
	// 已接纳请求由原连接批次持有；不能在回调重入时静默丢弃。
    if (!Pending.IsEmpty()) UE_LOG(LogTemp, Error, TEXT("Inventory connection still owns pending requests at EndPlay."));
    Views.Reset();
    Assemblies.Reset();
    Super::EndPlay(InEndPlayReason);
}

void UInventoryNetworkComponent::TickComponent(float InDeltaTime, ELevelTick InTickType, FActorComponentTickFunction* InTickFunction)
{
    Super::TickComponent(InDeltaTime, InTickType, InTickFunction);
    UInventoryModule* World = InventoryModule.Get();
    APlayerController* Controller = Cast<APlayerController>(GetOwner());
    if(!World || !Controller)
    {
        return;
    }
	if (!World->IsRuntimeBusinessOpen()) return;
	const int32 NotificationCount = QueuedRequestNotifications.Num();
	for (int32 Index = 0; Index < NotificationCount && !QueuedRequestNotifications.IsEmpty(); ++Index)
	{
		const uint64 RequestId = QueuedRequestNotifications[0];
		QueuedRequestNotifications.RemoveAt(0);
		const FPendingRequest* PendingEntry = Pending.Find(RequestId);
		if (!PendingEntry || PendingEntry->Request.ConnectionId != ConnectionId) continue;
		const FInventoryClientRequest Notification = PendingEntry->Request;
		OnRequestQueued.Broadcast(Notification);
	}
    if(Controller->HasAuthority())
    {
        SessionCheckAccumulator += InDeltaTime;
        if(SessionCheckAccumulator >= .25f)
        {
            SessionCheckAccumulator = 0;
            TArray<FGuid> InventoryIds;
            Sessions.GetKeys(InventoryIds);
            for(const FGuid& InventoryId : InventoryIds)
            {
                const EInventoryResultCode Access = World->ValidateAccess(Controller, PlayerId, InventoryId, false);
                if(Access != EInventoryResultCode::Success)
                {
                    CloseServerSession(InventoryId, Access);
                }
            }
        }
    }
    if(Controller->IsLocalController())
    {
        const double Now = FPlatformTime::Seconds();
        if (OwnerSnapshotSessionToRefresh.IsValid() && ConnectionId.IsValid() && OwnerInventoryId.IsValid() &&
            !World->GetProfiles().IsEmpty() && Now >= NextOwnerSnapshotRefresh)
        {
            NextOwnerSnapshotRefresh = Now + 2.0;
            ServerResync(OwnerInventoryId, OwnerSnapshotSessionToRefresh);
        }
        TArray<uint64> RequestIds;
        Pending.GetKeys(RequestIds);
        RequestIds.Sort();
        for(uint64 RequestId : RequestIds)
        {
            FPendingRequest* Entry = Pending.Find(RequestId);
            if(!Entry || (Entry->Attempts > 0 && Now - Entry->SentAt < 2.0))
            {
                continue;
            }
            if(Entry->Attempts >= 4)
            {
                if (Entry->bUnconfirmed)
                {
                    if (Now - Entry->SentAt >= 10.0)
                    {
                        Entry->SentAt = Now;
                        const FInventoryClientRequest Request = Entry->Request;
                        ServerSubmit(Request);
                    }
                    continue;
                }
                Entry->bUnconfirmed = true;
                FInventoryCommandResult Result;
                Result.RequestId = RequestId;
                Result.Code = EInventoryResultCode::ConfirmationPending;
                const TArray<FInventoryClientParticipant> Participants = Entry->Request.Participants;
                const FGuid OriginalConnection = ConnectionId;
				if (!PublishClientResult(OriginalConnection, Result)) return;
                for(const FInventoryClientParticipant& Participant : Participants)
                {
                    if (ConnectionId != OriginalConnection || !Pending.Contains(RequestId)) break;
                    ResyncInventory(Participant.InventoryId);
                }
                continue;
            }
            ++Entry->Attempts;
            Entry->SentAt = Now;
            const FInventoryClientRequest Request = Entry->Request;
            ServerSubmit(Request);
        }
        TArray<FGuid> ExpiredAssemblies;
        for(const TPair<FGuid, FAssembly>& Pair : Assemblies)
        {
            if(Now - Pair.Value.StartedAt > 10.0)
            {
                ExpiredAssemblies.Add(Pair.Key);
            }
        }
        for(const FGuid& TransferId : ExpiredAssemblies)
        {
            const FAssembly* Assembly = Assemblies.Find(TransferId);
            if(Assembly)
            {
                ServerResync(Assembly->Header.InventoryId, Assembly->Header.SessionId);
                Assemblies.Remove(TransferId);
            }
        }
    }
}

bool UInventoryNetworkComponent::BindOwner(const FGuid& InPlayerId, const FGuid& InInventoryId)
{
    UInventoryModule* World = InventoryModule.Get();
    if(bResettingConnection || !World || !GetOwner() || !GetOwner()->HasAuthority() || !World->IsReady() || !InPlayerId.IsValid())
    {
        return false;
    }
    FInventorySnapshot Snapshot;
    FString Error;
    if(!World->GetSnapshot(InInventoryId, Snapshot, Error) || Snapshot.OwnerId != InPlayerId)
    {
        return false;
    }
    if (!UnbindOwner() || ConnectionId.IsValid() || !ClientResetBatches.IsEmpty() || !DeferredClientBegins.IsEmpty()) return false;
    PlayerId = InPlayerId;
    OwnerInventoryId = InInventoryId;
    ConnectionId = FGuid::NewGuid();
    WorldEpoch = World->GetWorldEpoch();
    ConnectionWorldId = World->GetWorldId();
    ConnectionStoreId = World->GetStoreId();
    BudgetUpdatedAt = FPlatformTime::Seconds();
    Tokens = 40;
    Receipts.Reset();
    RequestHighWaterMark = 0;
    ClientBegin(ConnectionId, ConnectionWorldId, ConnectionStoreId, WorldEpoch, OwnerInventoryId);
    ServerOpen_Implementation(ConnectionId, ConnectionStoreId, InInventoryId, Snapshot.Generation);
    return Sessions.Contains(InInventoryId);
}

bool UInventoryNetworkComponent::RegisterAction(FName InAction, FInventoryClientActionHandler InHandler)
{
    UInventoryModule* World = InventoryModule.Get();
    if(!World || !World->IsRuntimeBusinessOpen() || InAction.IsNone() || !InHandler || Actions.Contains(InAction) || !GetOwner() || !GetOwner()->HasAuthority())
    {
        return false;
    }
    Actions.Add(InAction, MoveTemp(InHandler));
    return true;
}

void UInventoryNetworkComponent::UnregisterAction(FName InAction)
{
    Actions.Remove(InAction);
}

uint64 UInventoryNetworkComponent::SubmitRequest(FInventoryClientRequest InRequest)
{
    const UInventoryModule* World = InventoryModule.Get();
    if (!World || !World->IsRuntimeBusinessOpen()) return 0;
    if(!ConnectionId.IsValid() || !ConnectionStoreId.IsValid() || !WorldEpoch.IsValid() || NextRequestId == MAX_uint64 || Pending.Num() >= 64 ||
       (GetOwner() && GetOwner()->HasAuthority() && World && World->IsArchiveFrozen()))
    {
        return 0;
    }
    InRequest.ConnectionId = ConnectionId;
    InRequest.StoreId = ConnectionStoreId;
    InRequest.WorldEpoch = WorldEpoch;
    InRequest.RequestId = NextRequestId++;
    InRequest.Participants.Reset();
    TSet<FGuid> ParticipantIds;
    if(InRequest.SourceInventoryId.IsValid())
    {
        ParticipantIds.Add(InRequest.SourceInventoryId);
    }
    if(InRequest.TargetInventoryId.IsValid())
    {
        ParticipantIds.Add(InRequest.TargetInventoryId);
    }
    for(const FGuid& InventoryId : InRequest.TargetInventories)
    {
        ParticipantIds.Add(InventoryId);
    }
    if(ParticipantIds.Num() > InventoryNetworkFormat::MaximumParticipants)
    {
        return 0;
    }
    TArray<FGuid> SortedIds = ParticipantIds.Array();
    SortedIds.Sort(InventoryOrder::GuidLess);
    for(const FGuid& InventoryId : SortedIds)
    {
        const FClientView* View = Views.Find(InventoryId);
        if(!View)
        {
            return 0;
        }
        FInventoryClientParticipant Participant;
        Participant.InventoryId = InventoryId;
        Participant.SessionId = View->SessionId;
        Participant.Revision = View->Snapshot.Revision;
        Participant.Generation = View->Snapshot.Generation;
        InRequest.Participants.Add(Participant);
    }
    if(InRequest.SourceSlot.IsValid())
    {
        const FInventorySnapshot* Source = FindView(InRequest.SourceInventoryId);
        const FInventorySlotState* Slot = Source ? Source->FindSlot(InRequest.SourceSlot) : nullptr;
        if(!Slot)
        {
            return 0;
        }
        InRequest.ExpectedSignature = Slot->Item.Signature();
    }
    FPendingRequest Entry;
    Entry.Request = MoveTemp(InRequest);
    Entry.Attempts = 0;
    const uint64 RequestId = Entry.Request.RequestId;
    Pending.Add(RequestId, MoveTemp(Entry));
	QueuedRequestNotifications.Add(RequestId);
    return RequestId;
}

TArray<FInventoryClientRequest> UInventoryNetworkComponent::GetPendingRequests() const
{
    TArray<FInventoryClientRequest> Requests;
    Requests.Reserve(Pending.Num());
    for (const TPair<uint64, FPendingRequest>& Entry : Pending)
    {
        Requests.Add(Entry.Value.Request);
    }
    Requests.Sort([](const FInventoryClientRequest& First, const FInventoryClientRequest& Second)
    {
        return First.RequestId < Second.RequestId;
    });
    return Requests;
}

bool UInventoryNetworkComponent::GetPendingRequest(uint64 InRequestId, FInventoryClientRequest& OutRequest) const
{
    OutRequest = FInventoryClientRequest();
    const FPendingRequest* Entry = Pending.Find(InRequestId);
    if (!Entry || !ConnectionId.IsValid() || Entry->Request.ConnectionId != ConnectionId ||
        Entry->Request.StoreId != ConnectionStoreId || Entry->Request.WorldEpoch != WorldEpoch) return false;
    OutRequest = Entry->Request;
    return true;
}

bool UInventoryNetworkComponent::IsRequestUnconfirmed(uint64 InRequestId) const
{
    FInventoryClientRequest Request;
    const FPendingRequest* Entry = Pending.Find(InRequestId);
    return Entry && Entry->bUnconfirmed && GetPendingRequest(InRequestId, Request);
}

bool UInventoryNetworkComponent::RetryRequest(uint64 InRequestId)
{
    const APlayerController* Controller = Cast<APlayerController>(GetOwner());
    FInventoryClientRequest Request;
    FPendingRequest* Entry = Pending.Find(InRequestId);
    const double Now = FPlatformTime::Seconds();
    if (!Controller || !Controller->IsLocalController() || !Entry || !Entry->bUnconfirmed ||
        Now - Entry->SentAt < 2.0 || !GetPendingRequest(InRequestId, Request)) return false;
    Entry->SentAt = Now;
    ServerSubmit(Request);
    return true;
}

void UInventoryNetworkComponent::OpenInventory(const FGuid& InInventoryId, uint32 InGeneration)
{
    if(ConnectionId.IsValid())
    {
        ServerOpen(ConnectionId, ConnectionStoreId, InInventoryId, InGeneration);
    }
}

void UInventoryNetworkComponent::CloseInventory(const FGuid& InInventoryId)
{
    if(InInventoryId == OwnerInventoryId)
    {
        return;
    }
    const FGuid SessionId = GetSessionId(InInventoryId);
    if(SessionId.IsValid())
    {
        LocallyClosedSessions.Add(SessionId);
        ServerClose(SessionId);
    }
}

void UInventoryNetworkComponent::ResyncInventory(const FGuid& InInventoryId)
{
    const FGuid SessionId = GetSessionId(InInventoryId);
    if(SessionId.IsValid())
    {
        ServerResync(InInventoryId, SessionId);
    }
}

const FInventorySnapshot* UInventoryNetworkComponent::FindView(const FGuid& InInventoryId) const
{
    const FClientView* View = Views.Find(InInventoryId);
    return View && !LocallyClosedSessions.Contains(View->SessionId) ? &View->Snapshot : nullptr;
}

FGuid UInventoryNetworkComponent::GetOwnerInventoryId() const
{
    return OwnerInventoryId;
}

FGuid UInventoryNetworkComponent::GetWorldId() const
{
    return ConnectionWorldId;
}

FGuid UInventoryNetworkComponent::GetWorldEpoch() const
{
    return WorldEpoch;
}

FGuid UInventoryNetworkComponent::GetStoreId() const
{
    return ConnectionStoreId;
}

FGuid UInventoryNetworkComponent::GetSessionId(const FGuid& InInventoryId) const
{
    const FClientView* View = Views.Find(InInventoryId);
    return View && !LocallyClosedSessions.Contains(View->SessionId) ? View->SessionId : FGuid();
}

bool UInventoryNetworkComponent::ConsumeBudget(double InCost)
{
    const double Now = FPlatformTime::Seconds();
    Tokens = FMath::Min(40.0, Tokens + FMath::Max(0.0, Now - BudgetUpdatedAt) * 20.0);
    BudgetUpdatedAt = Now;
    if(Tokens < InCost)
    {
        return false;
    }
    Tokens -= InCost;
    return true;
}

void UInventoryNetworkComponent::ServerOpen_Implementation(FGuid InConnectionId, FGuid InStoreId, FGuid InInventoryId, uint32 InGeneration)
{
    UInventoryModule* World = InventoryModule.Get();
    APlayerController* Controller = Cast<APlayerController>(GetOwner());
    if(!World || !InConnectionId.IsValid() || InConnectionId != ConnectionId || InStoreId != ConnectionStoreId ||
       InStoreId != World->GetStoreId() || WorldEpoch != World->GetWorldEpoch())
    {
        return;
    }
    if(!PlayerId.IsValid() || !ConsumeBudget(4.0))
    {
        ClientClosed(ConnectionId, InInventoryId, FGuid(), EInventoryResultCode::RateLimited);
        return;
    }
    const EInventoryResultCode Access = World->ValidateAccess(Controller, PlayerId, InInventoryId, false);
    if(Access != EInventoryResultCode::Success)
    {
        ClientClosed(ConnectionId, InInventoryId, FGuid(), Access);
        return;
    }
    FInventorySnapshot Snapshot;
    FString Error;
    if(!World->GetSnapshot(InInventoryId, Snapshot, Error) || Snapshot.Generation != InGeneration)
    {
        ClientClosed(ConnectionId, InInventoryId, FGuid(), EInventoryResultCode::GenerationChanged);
        return;
    }
    if(const FServerSession* Existing = Sessions.Find(InInventoryId))
    {
        SendSnapshot(*Existing);
        return;
    }
    if(Sessions.Num() >= InventoryNetworkFormat::MaximumParticipants || !World->AcquireLease(InInventoryId))
    {
        ClientClosed(ConnectionId, InInventoryId, FGuid(), EInventoryResultCode::RateLimited);
        return;
    }
    FServerSession Session;
    Session.InventoryId = InInventoryId;
    Session.SessionId = FGuid::NewGuid();
    Session.Generation = Snapshot.Generation;
    Sessions.Add(InInventoryId, Session);
    SendSnapshot(Session);
}

void UInventoryNetworkComponent::ServerClose_Implementation(FGuid InSessionId)
{
    TArray<FGuid> InventoryIds;
    Sessions.GetKeys(InventoryIds);
    for(const FGuid& InventoryId : InventoryIds)
    {
        const FServerSession* Session = Sessions.Find(InventoryId);
        if(Session && Session->SessionId == InSessionId && InventoryId != OwnerInventoryId)
        {
            CloseServerSession(InventoryId, EInventoryResultCode::Success);
            return;
        }
    }
}

void UInventoryNetworkComponent::ServerResync_Implementation(FGuid InInventoryId, FGuid InSessionId)
{
    UInventoryModule* World = InventoryModule.Get();
    const FServerSession* Session = Sessions.Find(InInventoryId);
    if(!World || !Session || Session->SessionId != InSessionId || !ConsumeBudget(4.0))
    {
        return;
    }
    SendSnapshot(*Session);
}

void UInventoryNetworkComponent::ServerRecoverSlotReceipts_Implementation(FGuid InConnectionId, FGuid InStoreId, FGuid InOwnerSessionId)
{
    UInventoryModule* World = InventoryModule.Get();
    const FServerSession* Session = Sessions.Find(OwnerInventoryId);
    APlayerController* Controller = Cast<APlayerController>(GetOwner());
    if (!World || !World->IsReady() || !Controller || !Controller->HasAuthority() || !PlayerId.IsValid() ||
        !InConnectionId.IsValid() || InConnectionId != ConnectionId || InStoreId != ConnectionStoreId || InStoreId != World->GetStoreId() ||
        !Session || InOwnerSessionId != Session->SessionId || World->ValidateAccess(Controller, PlayerId, OwnerInventoryId, false) != EInventoryResultCode::Success ||
        !ConsumeBudget(1.0)) return;
    if (const FInventoryDomainRecord* Record = InventorySlotCommitReceipts::Find(*World, PlayerId); Record && !Record->bDeleted)
        ClientRecoverSlotReceipts(ConnectionId, InStoreId, Record->Bytes);
}

void UInventoryNetworkComponent::ClientRecoverSlotReceipts_Implementation(FGuid InConnectionId, FGuid InStoreId, const TArray<uint8>& InReceipts)
{
    const FInventorySnapshot* View = FindView(OwnerInventoryId);
    if (InConnectionId != ConnectionId || InStoreId != ConnectionStoreId || !View || !ClientReceiptLedger ||
        InReceipts.Num() > InventorySlotCommitReceipts::MaximumBytes) return;
    FGuid OwnerId;
    FString Error;
    TArray<InventorySlotCommitReceipts::FEntry> Entries;
    if (!InventorySlotCommitReceipts::Decode(InReceipts, OwnerId, Entries, Error) || OwnerId != View->OwnerId) return;
    for (const auto& Entry : Entries)
    {
        if (InConnectionId != ConnectionId || InStoreId != ConnectionStoreId) return;
        FInventoryClientRequestReceipt Retired;
        if (Entry.Connection == ConnectionId || !ClientReceiptLedger->Find(Entry.Connection, Entry.Result.RequestId, Retired) ||
            Retired.StoreId != InStoreId || !Retired.DomainAction.IsNone() || Retired.Result.Code != EInventoryResultCode::ConfirmationPending) continue;
        Retired.Result = Entry.Result;
        ClientReceiptLedger->Record(Retired);
        OnRetiredSlotRequestConfirmed.Broadcast(Retired);
    }
}

bool UInventoryNetworkComponent::BuildIdentity(const FInventoryClientRequest& InRequest, TArray<uint8>& OutBytes) const
{
    OutBytes.Reset();
    FMemoryWriter Writer(OutBytes, true);
    FInventoryClientRequest Copy = InRequest;
    bool bSuccess = false;
    Copy.NetSerialize(Writer, nullptr, bSuccess);
    return bSuccess && OutBytes.Num() <= 65536;
}

void UInventoryNetworkComponent::ServerSubmit_Implementation(const FInventoryClientRequest& InRequest)
{
    // 旧分支请求在更新限流和请求水位之前拒绝，不能占用新连接的回执编号。
    const UInventoryModule* World = InventoryModule.Get();
    if(!World || !InRequest.ConnectionId.IsValid() || InRequest.ConnectionId != ConnectionId ||
       InRequest.StoreId != ConnectionStoreId || InRequest.StoreId != World->GetStoreId() ||
       InRequest.WorldEpoch != WorldEpoch || InRequest.WorldEpoch != World->GetWorldEpoch())
    {
        FInventoryCommandResult Rejected;
        Rejected.RequestId = InRequest.RequestId;
        Rejected.Code = EInventoryResultCode::GenerationChanged;
        ClientResult(InRequest.ConnectionId, Rejected);
        return;
    }
    FInventoryCommandResult Result;
    Result.RequestId = InRequest.RequestId;
    Result.Code = EInventoryResultCode::InvalidRequest;
    TArray<uint8> Identity;
    if(InRequest.RequestId == 0 || !BuildIdentity(InRequest, Identity))
    {
        DeliverResult(Result);
        return;
    }
    if(InRequest.RequestId <= RequestHighWaterMark)
    {
        for(const FActionReceipt& Receipt : Receipts)
        {
            if(Receipt.RequestId == InRequest.RequestId)
            {
                DeliverResult(Receipt.Identity == Identity ? Receipt.Result : Result);
                return;
            }
        }
        Result.Code = EInventoryResultCode::ConfirmationPending;
        DeliverResult(Result);
        return;
    }
    RequestHighWaterMark = InRequest.RequestId;
    const FGuid RequestConnection = ConnectionId;
    if (ConsumeBudget(1.0))
    {
        Result = ExecuteRequest(InRequest, Identity);
    }
    else
    {
        Result.Code = EInventoryResultCode::RateLimited;
    }
    if(ConnectionId != RequestConnection)
    {
        return;
    }
    Result.RequestId = InRequest.RequestId;
    Result.ChangedSlots.Reset();
    Result.FinalRevisions.RemoveAll([this](const FInventoryRevision& Revision)
    {
        return !Sessions.Contains(Revision.InventoryId);
    });
    FActionReceipt Receipt;
    Receipt.RequestId = InRequest.RequestId;
    Receipt.Identity = MoveTemp(Identity);
    Receipt.Result = Result;
    Receipts.Add(MoveTemp(Receipt));
    if(Receipts.Num() > 256)
    {
        Receipts.RemoveAt(0, Receipts.Num() - 256, EAllowShrinking::No);
    }
    DeliverResult(Result);
    if(Result.Code == EInventoryResultCode::RevisionStale)
    {
        for(const FInventoryClientParticipant& Participant : InRequest.Participants)
        {
            if(const FServerSession* Session = Sessions.Find(Participant.InventoryId))
            {
                SendSnapshot(*Session);
            }
        }
    }
}

FInventoryCommandResult UInventoryNetworkComponent::ExecuteRequest(const FInventoryClientRequest& InRequest, TConstArrayView<uint8> InIdentity)
{
    FInventoryCommandResult Result;
    Result.RequestId = InRequest.RequestId;
    Result.Code = EInventoryResultCode::InvalidRequest;
    UInventoryModule* World = InventoryModule.Get();
    APlayerController* Controller = Cast<APlayerController>(GetOwner());
    if(!World || !World->IsReady() || World->IsArchiveFrozen() || InRequest.ConnectionId != ConnectionId ||
       InRequest.StoreId != ConnectionStoreId || InRequest.StoreId != World->GetStoreId() ||
       InRequest.WorldEpoch != World->GetWorldEpoch() || InRequest.WorldEpoch != WorldEpoch ||
       !PlayerId.IsValid() || InRequest.Quantity < 0 || InRequest.Quantity > 1000000 || InRequest.Participants.Num() > InventoryNetworkFormat::MaximumParticipants)
    {
        Result.Code = EInventoryResultCode::WorldNotReady;
        return Result;
    }
    TArray<FGuid> Allowed;
    FInventoryBatchRequest Batch;
    Batch.RequestId = InRequest.RequestId;
    Batch.RequestIdentity.Append(InIdentity.GetData(), InIdentity.Num());
    for(const FInventoryClientParticipant& Participant : InRequest.Participants)
    {
        const FServerSession* Session = Sessions.Find(Participant.InventoryId);
        if(!Session || Session->SessionId != Participant.SessionId || Session->Generation != Participant.Generation || Allowed.Contains(Participant.InventoryId))
        {
            Result.Code = EInventoryResultCode::GenerationChanged;
            return Result;
        }
        const EInventoryResultCode Access = World->ValidateAccess(Controller, PlayerId, Participant.InventoryId, true);
        if(Access != EInventoryResultCode::Success)
        {
            Result.Code = Access;
            return Result;
        }
        FInventorySnapshot Snapshot;
        FString Error;
        if(!World->GetSnapshot(Participant.InventoryId, Snapshot, Error) || Snapshot.Revision != Participant.Revision)
        {
            Result.Code = EInventoryResultCode::RevisionStale;
            return Result;
        }
        Allowed.Add(Participant.InventoryId);
        Batch.ExpectedRevisions.Add(FInventoryExpectedRevision{Participant.InventoryId, Participant.Revision, Participant.Generation});
    }
    if((InRequest.SourceInventoryId.IsValid() && !Allowed.Contains(InRequest.SourceInventoryId)) ||
       (InRequest.TargetInventoryId.IsValid() && !Allowed.Contains(InRequest.TargetInventoryId)))
    {
        Result.Code = EInventoryResultCode::Unauthorized;
        return Result;
    }
    for(const FGuid& TargetId : InRequest.TargetInventories)
    {
        if(!Allowed.Contains(TargetId))
        {
            Result.Code = EInventoryResultCode::Unauthorized;
            return Result;
        }
    }
    if(InRequest.SourceSlot.IsValid())
    {
        FInventorySnapshot Source;
        FString Error;
        if(!World->GetSnapshot(InRequest.SourceInventoryId, Source, Error))
        {
            Result.Code = EInventoryResultCode::InventoryGone;
            return Result;
        }
        const FInventorySlotState* Slot = Source.FindSlot(InRequest.SourceSlot);
        if(!Slot || Slot->Item.Signature() != InRequest.ExpectedSignature)
        {
            Result.Code = EInventoryResultCode::RevisionStale;
            return Result;
        }
    }
    const FInventoryAuthorityContext Authority = World->MakeClientAuthority(Controller, PlayerId, ConnectionId, Allowed);
    if(!InRequest.DomainAction.IsNone())
    {
        const FInventoryClientActionHandler* Handler = Actions.Find(InRequest.DomainAction);
        if(!Handler || InRequest.SourceInventoryId != OwnerInventoryId || !Allowed.Contains(OwnerInventoryId))
        {
            Result.Code = EInventoryResultCode::Unauthorized;
            return Result;
        }
        const FInventoryClientActionHandler Callback = *Handler;
        return Callback(InRequest, Authority);
    }
    if(!InventoryNetworkFormat::IsClientOperation(InRequest.Operation))
    {
        Result.Code = EInventoryResultCode::Unauthorized;
        return Result;
    }
    FInventoryOperation Operation;
    Operation.Type = InRequest.Operation;
    Operation.AmountMode = InRequest.bAllowPartial ? EInventoryAmountMode::UpTo : EInventoryAmountMode::Exact;
    Operation.SourceInventoryId = InRequest.SourceInventoryId;
    Operation.TargetInventoryId = InRequest.TargetInventoryId;
    Operation.TargetInventories = InRequest.TargetInventories;
    Operation.SourceSlot = InRequest.SourceSlot;
    Operation.TargetSlot = InRequest.TargetSlot;
    if(InRequest.SourceGroup.IsValid())
    {
        Operation.SourceGroups.Add(InRequest.SourceGroup);
    }
    if(InRequest.TargetGroup.IsValid())
    {
        Operation.TargetGroups.Add(InRequest.TargetGroup);
    }
    Operation.Requested = InRequest.Quantity;
    Operation.bFavorite = InRequest.bFavorite;
    Operation.bAutomatic = InRequest.bAutomatic || InRequest.Operation == EInventoryOperationType::QuickStack || InRequest.Operation == EInventoryOperationType::Sort;
    Operation.Filter.bMatchSignature = InRequest.SourceSlot.IsValid();
    Operation.Filter.Signature = InRequest.ExpectedSignature;
    Batch.Operations.Add(MoveTemp(Operation));
    return World->ExecuteAuthorizedBatch(Batch, Authority);
}

void UInventoryNetworkComponent::DeliverResult(FInventoryCommandResult InResult)
{
    InResult.ChangedSlots.Reset();
    InResult.FinalRevisions.RemoveAll([this](const FInventoryRevision& Revision)
    {
        return !Sessions.Contains(Revision.InventoryId);
    });
    ClientResult(ConnectionId, InResult);
}

void UInventoryNetworkComponent::SendSnapshot(const FServerSession& InSession)
{
    const FServerSession Session = InSession;
    UInventoryModule* World = InventoryModule.Get();
    if(!World)
    {
        return;
    }
    const EInventoryResultCode Access = World->ValidateAccess(Cast<APlayerController>(GetOwner()), PlayerId, Session.InventoryId, false);
    const FServerSession* Current = Sessions.Find(Session.InventoryId);
    if(!Current || Current->SessionId != Session.SessionId)
    {
        return;
    }
    if(Access != EInventoryResultCode::Success)
    {
        CloseServerSession(Session.InventoryId, Access);
        return;
    }
    FInventorySnapshot Snapshot;
    TArray<uint8> Bytes;
    FString Error;
    if(!World->GetSnapshot(Session.InventoryId, Snapshot, Error) || Snapshot.Generation != Session.Generation ||
       !FInventorySnapshotCodec::Encode(Snapshot, World->GetRegistry(), World->GetProfiles(), Bytes, Error))
    {
        UE_LOG(LogTemp, Warning, TEXT("Inventory snapshot encode rejected: owner=%s inventory=%s profile=%s error=%s"),
            *GetPathNameSafe(GetOwner()), *Session.InventoryId.ToString(), *Snapshot.ProfileId.ToString(), *Error);
        CloseServerSession(Session.InventoryId, EInventoryResultCode::InvalidState);
        return;
    }
    FInventorySnapshotChunk Chunk;
    Chunk.ConnectionId = ConnectionId;
    Chunk.StoreId = ConnectionStoreId;
    Chunk.WorldEpoch = WorldEpoch;
    Chunk.SessionId = Session.SessionId;
    Chunk.InventoryId = Session.InventoryId;
    Chunk.TransferId = FGuid::NewGuid();
    Chunk.Revision = Snapshot.Revision;
    Chunk.Generation = Snapshot.Generation;
    Chunk.TotalBytes = Bytes.Num();
    Chunk.Count = FMath::DivideAndRoundUp(Bytes.Num(), InventoryNetworkFormat::ChunkBytes);
    Chunk.Checksum = FCrc::MemCrc32(Bytes.GetData(), Bytes.Num());
    for(int32 ChunkIndex = 0; ChunkIndex < Chunk.Count; ++ChunkIndex)
    {
        Chunk.Index = ChunkIndex;
        const int32 Offset = ChunkIndex * InventoryNetworkFormat::ChunkBytes;
        const int32 Count = FMath::Min(InventoryNetworkFormat::ChunkBytes, Bytes.Num() - Offset);
        Chunk.Bytes.Reset(Count);
        Chunk.Bytes.Append(Bytes.GetData() + Offset, Count);
        ClientSnapshot(Chunk);
    }
}

void UInventoryNetworkComponent::CloseServerSession(const FGuid& InInventoryId, EInventoryResultCode InReason)
{
    const FGuid InventoryId = InInventoryId;
    const FServerSession* Existing = Sessions.Find(InventoryId);
    if(!Existing)
    {
        return;
    }
    const FGuid SessionId = Existing->SessionId;
    Sessions.Remove(InventoryId);
    if(UInventoryModule* World = InventoryModule.Get())
    {
        World->ReleaseLease(InventoryId);
    }
    ClientClosed(ConnectionId, InventoryId, SessionId, InReason);
}

void UInventoryNetworkComponent::HandleCommit(const FInventoryChangeSet& InChanges)
{
    UInventoryModule* World = InventoryModule.Get();
    if(!World)
    {
        return;
    }
    for(const FInventoryRevision& Revision : InChanges.Revisions)
    {
        const FServerSession* Session = Sessions.Find(Revision.InventoryId);
        if(!Session)
        {
            continue;
        }
        const FServerSession CommittedSession = *Session;
        const EInventoryResultCode Access = World->ValidateAccess(Cast<APlayerController>(GetOwner()), PlayerId, Revision.InventoryId, false);
        const FServerSession* CurrentSession = Sessions.Find(Revision.InventoryId);
        if(!CurrentSession || CurrentSession->SessionId != CommittedSession.SessionId)
        {
            continue;
        }
        if(Access != EInventoryResultCode::Success)
        {
            CloseServerSession(Revision.InventoryId, Access);
            continue;
        }
        FInventoryDelta Delta;
        Delta.ConnectionId = ConnectionId;
        Delta.StoreId = ConnectionStoreId;
        Delta.WorldEpoch = WorldEpoch;
        Delta.SessionId = CommittedSession.SessionId;
        Delta.InventoryId = Revision.InventoryId;
        Delta.Generation = CommittedSession.Generation;
        Delta.TransactionId = InChanges.TransactionId;
        Delta.FromRevision = Revision.Before;
        Delta.ToRevision = Revision.After;
        for(const FInventoryChangedSlot& Slot : InChanges.ChangedSlots)
        {
            if(Slot.InventoryId == Revision.InventoryId)
            {
                Delta.Slots.Add(Slot.After);
            }
        }
        if(Delta.Slots.Num() > 128)
        {
            SendSnapshot(CommittedSession);
        }
        else
        {
            ClientDelta(Delta);
        }
    }
}

void UInventoryNetworkComponent::HandleDeleted(const FGuid& InInventoryId)
{
    CloseServerSession(InInventoryId, EInventoryResultCode::InventoryGone);
}

bool UInventoryNetworkComponent::UnbindOwner()
{
    if(bResettingConnection)
    {
        return false;
    }
    ON_SCOPE_EXIT { ApplyDeferredClientBegins(); };
    TGuardValue<bool> ResetGuard(bResettingConnection, true);
    const FGuid OldConnection = ConnectionId;
    UInventoryModule* World = InventoryModule.Get();
    const EInventoryResultCode Reason = World && World->IsQuarantined() ? EInventoryResultCode::ConfirmationPending : EInventoryResultCode::WorldNotReady;
    TArray<FGuid> InventoryIds;
    Sessions.GetKeys(InventoryIds);
    for(const FGuid& InventoryId : InventoryIds)
    {
        CloseServerSession(InventoryId, Reason);
    }
    if(World && World->Transactions && OldConnection.IsValid())
    {
        World->Transactions->ForgetConnection(OldConnection);
    }
    if(GetOwner() && GetOwner()->HasAuthority())
    {
        ClientReset(OldConnection, Reason);
    }
    else
    {
        ClientReset_Implementation(OldConnection, Reason);
    }
    PlayerId.Invalidate();
    OwnerInventoryId.Invalidate();
    ConnectionId.Invalidate();
    WorldEpoch.Invalidate();
    ConnectionWorldId.Invalidate();
    ConnectionStoreId.Invalidate();
    Receipts.Reset();
    RequestHighWaterMark = 0;
    NextRequestId = 1;
    SessionCheckAccumulator = 0;
    return true;
}

void UInventoryNetworkComponent::HandleClosing()
{
    UnbindOwner();
}

void UInventoryNetworkComponent::HandleStoreAdopted()
{
    if(!GetOwner() || !GetOwner()->HasAuthority() || !PlayerId.IsValid() || !OwnerInventoryId.IsValid()) return;
    const FGuid BoundPlayer = PlayerId;
    const FGuid BoundInventory = OwnerInventoryId;
    if(!BindOwner(BoundPlayer, BoundInventory)) UnbindOwner();
}

void UInventoryNetworkComponent::ClientReset_Implementation(FGuid InConnectionId, EInventoryResultCode InReason)
{
    if(!InConnectionId.IsValid() || InConnectionId != ConnectionId)
    {
        return;
    }
    FClientResetBatch Batch;
    Batch.Connection = InConnectionId;
    Batch.Store = ConnectionStoreId;
    Batch.Epoch = WorldEpoch;
    Batch.Reason = InReason;
    Views.GetKeys(Batch.ClosedInventories);
	TArray<uint64> CapturedRequests;
    for (const TPair<uint64, FPendingRequest>& Pair : Pending)
    {
		if (Pair.Value.Request.RequestId != Pair.Key || Pair.Value.Request.ConnectionId != InConnectionId ||
			Pair.Value.Request.StoreId != Batch.Store || Pair.Value.Request.WorldEpoch != Batch.Epoch)
		{
			UE_LOG(LogTemp, Error, TEXT("Inventory request %llu has a different original identity; retaining it for explicit retirement."), Pair.Key);
			continue;
		}
        FInventoryCommandResult Result;
        Result.RequestId = Pair.Key;
        Result.Code = Pair.Value.Attempts > 0 ? EInventoryResultCode::ConfirmationPending : InReason;
		if (!Pair.Value.bUnconfirmed) Batch.Results.Add(Result);
		RecordClientReceipt(Pair.Value.Request, Result);
		CapturedRequests.Add(Pair.Key);
    }
    ++ClientContextRevision;
	for (uint64 RequestId : CapturedRequests)
	{
		Pending.Remove(RequestId);
		QueuedRequestNotifications.Remove(RequestId);
	}
    Views.Reset();
    OwnerSnapshotSessionToRefresh.Invalidate();
    NextOwnerSnapshotRefresh = 0.0;
    LocallyClosedSessions.Reset();
    Assemblies.Reset();
    ConnectionId.Invalidate();
    ConnectionWorldId.Invalidate();
    ConnectionStoreId.Invalidate();
    WorldEpoch.Invalidate();
    OwnerInventoryId.Invalidate();
    NextRequestId = 1;
    ClientResetBatches.Add(MoveTemp(Batch));
    if (bDrainingClientResets || ActiveClientResultNotifications != 0) return;
    FString Error;
    if (DrainClientResets(Error)) ApplyDeferredClientBegins();
}

void UInventoryNetworkComponent::RecordClientReceipt(const FInventoryClientRequest& InRequest, const FInventoryCommandResult& InResult)
{
	if (!bClientReceiptLedgerSessionOwned)
	{
		APlayerController* Controller = Cast<APlayerController>(GetOwner());
		ULocalPlayer* LocalPlayer = Controller ? Controller->GetLocalPlayer() : nullptr;
		UWorld* OriginalWorld = GetWorld();
		UWHGameInstance* Instance = OriginalWorld ? Cast<UWHGameInstance>(OriginalWorld->GetGameInstance()) : nullptr;
		if (Instance && LocalPlayer)
		{
			const auto SessionLedger = Instance->GetInventoryReceiptLedger(LocalPlayer);
			if (SessionLedger)
			{
				if (ClientReceiptLedger)
					for (const FInventoryClientRequestReceipt& Receipt : ClientReceiptLedger->GetReceipts()) SessionLedger->Record(Receipt);
				ClientReceiptLedger = SessionLedger;
				bClientReceiptLedgerSessionOwned = true;
			}
		}
	}
	if (!ClientReceiptLedger)
	{
		UE_LOG(LogTemp, Error, TEXT("Inventory receipt has no local player session owner; retaining it on the original component."));
		ClientReceiptLedger = MakeShared<FInventoryClientReceiptLedger, ESPMode::ThreadSafe>();
	}
	FInventoryClientRequestReceipt Receipt;
	Receipt.ConnectionId = InRequest.ConnectionId;
	Receipt.StoreId = InRequest.StoreId;
	Receipt.WorldEpoch = InRequest.WorldEpoch;
	Receipt.SourceInventoryId = InRequest.SourceInventoryId;
	Receipt.DomainAction = InRequest.DomainAction;
	Receipt.Result = InResult;
	ClientReceiptLedger->Record(Receipt);
}

bool UInventoryNetworkComponent::PublishClientResult(const FGuid& InConnectionId, const FInventoryCommandResult& InResult)
{
	{
		TGuardValue<int32> Publishing(ActiveClientResultNotifications, ActiveClientResultNotifications + 1);
		TGuardValue<FGuid> Notifying(DispatchingResultConnectionId, InConnectionId);
		OnResult.Broadcast(InResult);
	}
	if (ActiveClientResultNotifications == 0 && !bDrainingClientResets && !ClientResetBatches.IsEmpty())
	{
		FString Error;
		if (!DrainClientResets(Error)) return false;
	}
	ApplyDeferredClientBegins();
	return !bClientResetDeliveryClosed;
}

bool UInventoryNetworkComponent::DrainClientResets(FString& OutError)
{
    if (bDrainingClientResets)
    {
        OutError = TEXT("Inventory connection reset callbacks are still executing");
        return false;
    }
    TGuardValue<bool> Draining(bDrainingClientResets, true);
    while (!ClientResetBatches.IsEmpty())
    {
        FClientResetBatch& Batch = ClientResetBatches[0];
        if (Batch.NextResult < Batch.Results.Num())
        {
			const FGuid ResultConnection = Batch.Connection;
            const FInventoryCommandResult Result = Batch.Results[Batch.NextResult++];
			TGuardValue<FGuid> Notifying(DispatchingRetiredResultConnectionId, ResultConnection);
			TGuardValue<FGuid> NotifyingResult(DispatchingResultConnectionId, ResultConnection);
            OnResult.Broadcast(Result);
        }
        else if (!Batch.bResetBroadcast)
        {
			const FGuid ResetConnection = Batch.Connection;
            const FGuid Store = Batch.Store;
            const FGuid Epoch = Batch.Epoch;
            const EInventoryResultCode Reason = Batch.Reason;
            Batch.bResetBroadcast = true;
			TGuardValue<FGuid> Notifying(DispatchingResetConnectionId, ResetConnection);
            OnConnectionReset.Broadcast(Store, Epoch, Reason);
        }
        else if (Batch.NextInventory < Batch.ClosedInventories.Num())
        {
            const FGuid InventoryId = Batch.ClosedInventories[Batch.NextInventory++];
            const EInventoryResultCode Reason = Batch.Reason;
            OnSessionClosed.Broadcast(InventoryId, Reason);
        }
        else
        {
            ClientResetBatches.RemoveAt(0);
            continue;
        }
    }
    if (!ConnectionId.IsValid() && !Pending.IsEmpty())
    {
        OutError = TEXT("Inventory component retains requests without a matching reset connection");
        return false;
    }
    OutError.Reset();
    return true;
}

void UInventoryNetworkComponent::ApplyDeferredClientBegins()
{
    if (bApplyingDeferredClientBegins || bDrainingClientResets || bResettingConnection || ActiveClientResultNotifications != 0) return;
    TGuardValue<bool> Applying(bApplyingDeferredClientBegins, true);
    while (!DeferredClientBegins.IsEmpty())
    {
        UInventoryModule* const Module = InventoryModule.Get();
        if (bClientResetDeliveryClosed || (Module && !Module->IsRuntimeBusinessOpen()))
        {
            DeferredClientBegins.Reset();
            return;
        }
		if (!Module) return;
        if (ConnectionId.IsValid()) ClientReset_Implementation(ConnectionId, EInventoryResultCode::GenerationChanged);
        if (!ClientResetBatches.IsEmpty())
        {
            FString Error;
            if (!DrainClientResets(Error)) return;
        }
        const FDeferredClientBegin Begin = DeferredClientBegins[0];
        DeferredClientBegins.RemoveAt(0);
        ++ClientContextRevision;
        ConnectionId = Begin.Connection;
        ConnectionWorldId = Begin.World;
        ConnectionStoreId = Begin.Store;
        WorldEpoch = Begin.Epoch;
        OwnerInventoryId = Begin.OwnerInventory;
        OwnerSnapshotSessionToRefresh = Begin.EarlyOwnerSnapshotSession;
        NextOwnerSnapshotRefresh = 0.0;
        bCheckedRetiredSlotRequests = false;
        NextRequestId = 1;
    }
}

void UInventoryNetworkComponent::ClientBegin_Implementation(FGuid InConnectionId, FGuid InWorldId, FGuid InStoreId, FGuid InWorldEpoch, FGuid InOwnerInventoryId)
{
    if (bClientResetDeliveryClosed || !InConnectionId.IsValid()) return;
    DeferredClientBegins.Add({InConnectionId, InWorldId, InStoreId, InWorldEpoch, InOwnerInventoryId, {}});
    ApplyDeferredClientBegins();
}

bool UInventoryNetworkComponent::GetRecordedRequestResult(const FGuid& InConnectionId, uint64 InRequestId, FInventoryCommandResult& OutResult) const
{
	check(IsInGameThread());
    FInventoryClientRequestReceipt Receipt;
    if (!ClientReceiptLedger || !ClientReceiptLedger->Find(InConnectionId, InRequestId, Receipt)) return false;
    OutResult = Receipt.Result;
    return true;
}

bool UInventoryNetworkComponent::ConsumeRecordedRequestResult(const FGuid& InConnectionId, uint64 InRequestId, FInventoryCommandResult& OutResult)
{
	check(IsInGameThread());
    FInventoryClientRequestReceipt Receipt;
    if (!ClientReceiptLedger || !ClientReceiptLedger->Consume(InConnectionId, InRequestId, Receipt)) return false;
    OutResult = Receipt.Result;
    return true;
}

void UInventoryNetworkComponent::ClientSnapshot_Implementation(const FInventorySnapshotChunk& InChunk)
{
    UInventoryModule* World = InventoryModule.Get();
    if (InChunk.ConnectionId.IsValid() && InChunk.SessionId.IsValid())
    {
        // 连接控制和快照的可靠 RPC 可早于本地模块 BeginPlay 或目录配置。仅保存当前连接的受权会话。
        if (FDeferredClientBegin* Begin = DeferredClientBegins.FindByPredicate([&InChunk](const FDeferredClientBegin& Entry)
        {
            return Entry.Connection == InChunk.ConnectionId && Entry.Store == InChunk.StoreId &&
                Entry.Epoch == InChunk.WorldEpoch && Entry.OwnerInventory == InChunk.InventoryId;
        }))
        {
            Begin->EarlyOwnerSnapshotSession = InChunk.SessionId;
            return;
        }
        if ((!World || World->GetProfiles().IsEmpty()) && InChunk.ConnectionId == ConnectionId &&
            InChunk.StoreId == ConnectionStoreId && InChunk.WorldEpoch == WorldEpoch && InChunk.InventoryId == OwnerInventoryId)
        {
            OwnerSnapshotSessionToRefresh = InChunk.SessionId;
            return;
        }
    }
    if(!World || !ConnectionId.IsValid() || InChunk.ConnectionId != ConnectionId || InChunk.StoreId != ConnectionStoreId ||
       InChunk.WorldEpoch != WorldEpoch || !InChunk.SessionId.IsValid() || LocallyClosedSessions.Contains(InChunk.SessionId) || !InChunk.TransferId.IsValid() ||
       InChunk.TotalBytes < 1 || InChunk.TotalBytes > FInventorySnapshotCodec::MaximumBytes || InChunk.Count < 1 ||
       InChunk.Count != FMath::DivideAndRoundUp(InChunk.TotalBytes, InventoryNetworkFormat::ChunkBytes) ||
       InChunk.Index < 0 || InChunk.Index >= InChunk.Count)
    {
        UE_LOG(LogTemp, Warning, TEXT("Inventory snapshot ingress rejected: owner=%s begunPlay=%d world=%d connectionValid=%d connectionMatches=%d storeMatches=%d epochMatches=%d sessionValid=%d sessionClosed=%d transferValid=%d bytes=%d count=%d index=%d"),
            *GetPathNameSafe(GetOwner()), HasBegunPlay(), World != nullptr, ConnectionId.IsValid(), InChunk.ConnectionId == ConnectionId,
            InChunk.StoreId == ConnectionStoreId, InChunk.WorldEpoch == WorldEpoch, InChunk.SessionId.IsValid(),
            LocallyClosedSessions.Contains(InChunk.SessionId), InChunk.TransferId.IsValid(), InChunk.TotalBytes, InChunk.Count, InChunk.Index);
        return;
    }
    const int32 Offset = InChunk.Index * InventoryNetworkFormat::ChunkBytes;
    const int32 Expected = FMath::Min(InventoryNetworkFormat::ChunkBytes, InChunk.TotalBytes - Offset);
    if(InChunk.Bytes.Num() != Expected)
    {
        return;
    }
    if(const FClientView* View = Views.Find(InChunk.InventoryId))
    {
        if(View->SessionId == InChunk.SessionId && View->Snapshot.Revision > InChunk.Revision)
        {
            return;
        }
    }
    FAssembly* Assembly = Assemblies.Find(InChunk.TransferId);
    if(!Assembly)
    {
        TArray<FGuid> Replaced;
        for(const TPair<FGuid, FAssembly>& Pair : Assemblies)
        {
            if(Pair.Value.Header.InventoryId == InChunk.InventoryId)
            {
                Replaced.Add(Pair.Key);
            }
        }
        for(const FGuid& TransferId : Replaced)
        {
            Assemblies.Remove(TransferId);
        }
        if(Assemblies.Num() >= InventoryNetworkFormat::MaximumParticipants)
        {
            return;
        }
        FAssembly NewAssembly;
        NewAssembly.Header = InChunk;
        NewAssembly.Header.Bytes.Reset();
        NewAssembly.Bytes.SetNumUninitialized(InChunk.TotalBytes);
        NewAssembly.Received.Init(false, InChunk.Count);
        NewAssembly.StartedAt = FPlatformTime::Seconds();
        Assembly = &Assemblies.Add(InChunk.TransferId, MoveTemp(NewAssembly));
    }
    const FInventorySnapshotChunk& Header = Assembly->Header;
    if(Header.ConnectionId != InChunk.ConnectionId || Header.StoreId != InChunk.StoreId ||
       Header.SessionId != InChunk.SessionId || Header.InventoryId != InChunk.InventoryId || Header.Revision != InChunk.Revision ||
       Header.Generation != InChunk.Generation || Header.Count != InChunk.Count || Header.TotalBytes != InChunk.TotalBytes || Header.Checksum != InChunk.Checksum)
    {
        Assemblies.Remove(InChunk.TransferId);
        return;
    }
    if(!Assembly->Received[InChunk.Index])
    {
        FMemory::Memcpy(Assembly->Bytes.GetData() + Offset, InChunk.Bytes.GetData(), InChunk.Bytes.Num());
        Assembly->Received[InChunk.Index] = true;
        ++Assembly->ReceivedCount;
    }
    if(Assembly->ReceivedCount != InChunk.Count)
    {
        return;
    }
    FInventorySnapshot Snapshot;
    FString Error;
    const bool bDecoded = FCrc::MemCrc32(Assembly->Bytes.GetData(), Assembly->Bytes.Num()) == InChunk.Checksum &&
        FInventorySnapshotCodec::Decode(Assembly->Bytes, World->GetRegistry(), World->GetProfiles(), Snapshot, Error) &&
        Snapshot.WorldId == ConnectionWorldId && Snapshot.InventoryId == InChunk.InventoryId && Snapshot.Revision == InChunk.Revision &&
        Snapshot.Generation == InChunk.Generation;
    Assemblies.Remove(InChunk.TransferId);
    if(!bDecoded)
    {
        UE_LOG(LogTemp, Warning, TEXT("Inventory snapshot decode rejected: owner=%s inventory=%s profile=%s profiles=%d error=%s decodedWorld=%s expectedWorld=%s"),
            *GetPathNameSafe(GetOwner()), *InChunk.InventoryId.ToString(), *Snapshot.ProfileId.ToString(), World->GetProfiles().Num(), *Error,
            *Snapshot.WorldId.ToString(), *ConnectionWorldId.ToString());
        ClientClosed_Implementation(InChunk.ConnectionId, InChunk.InventoryId, InChunk.SessionId, EInventoryResultCode::InvalidItem);
        return;
    }
    FInventoryDelta AppliedView;
    FInventoryChangeSet AppliedChanges;
    if(const FClientView* Previous = Views.Find(InChunk.InventoryId); Previous && Previous->SessionId == InChunk.SessionId &&
       Previous->Snapshot.Generation == Snapshot.Generation && Previous->Snapshot.ProfileId == Snapshot.ProfileId &&
       Snapshot.Revision > Previous->Snapshot.Revision)
    {
        AppliedView.ConnectionId = InChunk.ConnectionId;
        AppliedView.StoreId = InChunk.StoreId;
        AppliedView.WorldEpoch = InChunk.WorldEpoch;
        AppliedView.SessionId = InChunk.SessionId;
        AppliedView.InventoryId = InChunk.InventoryId;
        AppliedView.Generation = Snapshot.Generation;
        AppliedView.FromRevision = Previous->Snapshot.Revision;
        AppliedView.ToRevision = Snapshot.Revision;
        AppliedChanges.Revisions.Add({InChunk.InventoryId, Previous->Snapshot.Revision, Snapshot.Revision});
        for(const FInventorySlotState& After : Snapshot.Slots)
        {
            const FInventorySlotState* Before = Previous->Snapshot.FindSlot(After.Key);
            if(!Before || *Before == After) continue;
            FInventoryChangedSlot& Change = AppliedChanges.ChangedSlots.AddDefaulted_GetRef();
            Change.InventoryId = Snapshot.InventoryId;
            Change.Key = After.Key;
            Change.Before = *Before;
            Change.After = After;
        }
    }
    FClientView View;
    View.SessionId = InChunk.SessionId;
    View.Snapshot = MoveTemp(Snapshot);
    Views.Add(InChunk.InventoryId, MoveTemp(View));
    if (InChunk.InventoryId == OwnerInventoryId && InChunk.SessionId == OwnerSnapshotSessionToRefresh)
        OwnerSnapshotSessionToRefresh.Invalidate();
    const FInventorySnapshot Published = Views.FindChecked(InChunk.InventoryId).Snapshot;
    OnSnapshot.Broadcast(Published);
    if (ConnectionId == InChunk.ConnectionId && ConnectionStoreId == InChunk.StoreId && InChunk.InventoryId == OwnerInventoryId &&
        GetSessionId(OwnerInventoryId) == InChunk.SessionId && !bCheckedRetiredSlotRequests && ClientReceiptLedger)
    {
        bCheckedRetiredSlotRequests = true;
        if (GetWorld()->GetNetMode() != NM_Standalone && ClientReceiptLedger->HasUnconfirmedSlotRequest(ConnectionStoreId, ConnectionId))
            ServerRecoverSlotReceipts(ConnectionId, ConnectionStoreId, InChunk.SessionId);
    }
    if(AppliedView.ConnectionId.IsValid() && ConnectionId == AppliedView.ConnectionId && ConnectionStoreId == AppliedView.StoreId &&
       WorldEpoch == AppliedView.WorldEpoch && GetSessionId(AppliedView.InventoryId) == AppliedView.SessionId)
    {
        OnAppliedChanges.Broadcast(AppliedView, AppliedChanges);
    }
}

void UInventoryNetworkComponent::ClientDelta_Implementation(const FInventoryDelta& InDelta)
{
    if(!ConnectionId.IsValid() || InDelta.ConnectionId != ConnectionId || InDelta.StoreId != ConnectionStoreId || InDelta.WorldEpoch != WorldEpoch || LocallyClosedSessions.Contains(InDelta.SessionId))
    {
        return;
    }
    UInventoryModule* World = InventoryModule.Get();
    FClientView* View = Views.Find(InDelta.InventoryId);
    if(!World || !View || View->SessionId != InDelta.SessionId || View->Snapshot.Generation != InDelta.Generation)
    {
        ServerResync(InDelta.InventoryId, InDelta.SessionId);
        return;
    }
    if(InDelta.ToRevision <= View->Snapshot.Revision)
    {
        return;
    }
    if(InDelta.FromRevision != View->Snapshot.Revision || InDelta.FromRevision == MAX_uint64 ||
       InDelta.ToRevision != InDelta.FromRevision + 1 || InDelta.Slots.Num() > 128)
    {
        ServerResync(InDelta.InventoryId, InDelta.SessionId);
        return;
    }
    FInventorySnapshot Snapshot = View->Snapshot;
    FInventoryChangeSet AppliedChanges;
    AppliedChanges.TransactionId = InDelta.TransactionId;
    AppliedChanges.Revisions.Add({InDelta.InventoryId, InDelta.FromRevision, InDelta.ToRevision});
    TSet<FInventorySlotKey> Keys;
    for(const FInventorySlotState& Changed : InDelta.Slots)
    {
        FInventorySlotState* Target = Snapshot.Slots.FindByPredicate([&Changed](const FInventorySlotState& Candidate)
        {
            return Candidate.Key == Changed.Key;
        });
        if(!Target || Keys.Contains(Changed.Key))
        {
            ServerResync(InDelta.InventoryId, InDelta.SessionId);
            return;
        }
        Keys.Add(Changed.Key);
        FInventoryChangedSlot& Applied = AppliedChanges.ChangedSlots.AddDefaulted_GetRef();
        Applied.InventoryId = InDelta.InventoryId;
        Applied.Key = Changed.Key;
        Applied.Before = *Target;
        Applied.After = Changed;
        *Target = Changed;
    }
    Snapshot.Revision = InDelta.ToRevision;
    FString Error;
    const FInventoryProfileDefinition* Profile = World->GetProfiles().Find(Snapshot.ProfileId);
    if(!Profile || !Profile->ValidateState(Snapshot, World->GetRegistry(), Error))
    {
        ServerResync(InDelta.InventoryId, InDelta.SessionId);
        return;
    }
    View->Snapshot = MoveTemp(Snapshot);
    OnDelta.Broadcast(InDelta);
    if(ConnectionId == InDelta.ConnectionId && ConnectionStoreId == InDelta.StoreId && WorldEpoch == InDelta.WorldEpoch &&
       GetSessionId(InDelta.InventoryId) == InDelta.SessionId)
    {
        OnAppliedChanges.Broadcast(InDelta, AppliedChanges);
    }
}

void UInventoryNetworkComponent::ClientResult_Implementation(FGuid InConnectionId, const FInventoryCommandResult& InResult)
{
    FPendingRequest* Entry = Pending.Find(InResult.RequestId);
    if(InConnectionId == ConnectionId && Entry && Entry->Request.ConnectionId == InConnectionId &&
		Entry->Request.StoreId == ConnectionStoreId && Entry->Request.WorldEpoch == WorldEpoch)
    {
        if (InResult.Code == EInventoryResultCode::ConfirmationPending)
        {
            if (Entry->bUnconfirmed) return;
            Entry->bUnconfirmed = true;
            Entry->Attempts = 4;
        }
		RecordClientReceipt(Entry->Request, InResult);
		if (InResult.Code != EInventoryResultCode::ConfirmationPending) Pending.Remove(InResult.RequestId);
		PublishClientResult(InConnectionId, InResult);
    }
}

void UInventoryNetworkComponent::ClientClosed_Implementation(FGuid InConnectionId, FGuid InInventoryId, FGuid InSessionId, EInventoryResultCode InReason)
{
    if(!ConnectionId.IsValid() || InConnectionId != ConnectionId) return;
    if (InInventoryId == OwnerInventoryId && OwnerSnapshotSessionToRefresh.IsValid() && InSessionId == OwnerSnapshotSessionToRefresh)
        OwnerSnapshotSessionToRefresh.Invalidate();
    if(InInventoryId == OwnerInventoryId && InReason != EInventoryResultCode::Success)
    {
        UE_LOG(LogTemp, Warning, TEXT("Owner inventory session closed: owner=%s inventory=%s session=%s reason=%d"),
            *GetPathNameSafe(GetOwner()), *InInventoryId.ToString(), *InSessionId.ToString(), int32(InReason));
    }
    const uint64 ContextRevision = ClientContextRevision;
    const bool bLocallyClosed = LocallyClosedSessions.Remove(InSessionId) > 0;
    const FClientView* View = Views.Find(InInventoryId);
    if(View && (!InSessionId.IsValid() || View->SessionId != InSessionId))
    {
        return;
    }
    Views.Remove(InInventoryId);
    TArray<FGuid> RemovedAssemblies;
    for(const TPair<FGuid, FAssembly>& Pair : Assemblies)
    {
        if(Pair.Value.Header.InventoryId == InInventoryId)
        {
            RemovedAssemblies.Add(Pair.Key);
        }
    }
    for(const FGuid& TransferId : RemovedAssemblies)
    {
        Assemblies.Remove(TransferId);
    }
    TArray<uint64> Cancelled;
    for(const TPair<uint64, FPendingRequest>& Pair : Pending)
    {
        if(Pair.Value.Request.Participants.ContainsByPredicate([&InInventoryId, &InSessionId](const FInventoryClientParticipant& Participant)
        {
            return Participant.InventoryId == InInventoryId && Participant.SessionId == InSessionId;
        }))
        {
            Cancelled.Add(Pair.Key);
        }
    }
    for(uint64 RequestId : Cancelled)
    {
        if (ConnectionId != InConnectionId || ClientContextRevision != ContextRevision) return;
        FPendingRequest* Request = Pending.Find(RequestId);
        if (!Request || Request->Request.ConnectionId != InConnectionId) continue;
        const bool bSent = Request->Attempts > 0;
        if (bSent)
        {
            if (Request->bUnconfirmed) continue;
            Request->bUnconfirmed = true;
            Request->Attempts = FMath::Max(4, Request->Attempts);
        }
        else
        {
            Pending.Remove(RequestId);
        }
        FInventoryCommandResult Result;
        Result.RequestId = RequestId;
        Result.Code = bSent ? EInventoryResultCode::ConfirmationPending : InReason;
        if (!bSent && Result.IsSuccess()) Result.Code = EInventoryResultCode::InvalidState;
		if (!PublishClientResult(InConnectionId, Result)) return;
    }
    if (ConnectionId == InConnectionId && ClientContextRevision == ContextRevision && !bLocallyClosed) OnSessionClosed.Broadcast(InInventoryId, InReason);
}
