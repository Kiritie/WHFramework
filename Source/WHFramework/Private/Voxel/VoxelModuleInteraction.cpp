#include "Voxel/VoxelModule.h"
#include "Ability/Inventory/InventorySnapshotTypes.h"
#include "Ability/Inventory/InventoryCommandTypes.h"
#include "Ability/Inventory/InventoryModule.h"
#include "Ability/Inventory/InventoryItemRegistry.h"
#include "Voxel/Interaction/VoxelInventoryDomainBridge.h"
#include "Voxel/Save/InventoryVoxelEntityCodec.h"
#include "Hash/Blake3.h"
#include "Voxel/Network/VoxelNetworkCodec.h"
#include "Voxel/Rendering/VoxelStreamingGeometry.h"
#include "Voxel/Rendering/VoxelViewLod.h"

#include "Async/Async.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderTimer.h"
#include "DynamicRHI.h"
#include <limits>
#include "Ability/AbilityModuleStatics.h"
#include "Ability/Inventory/AbilityInventoryAgentInterface.h"
#include "Ability/Inventory/AbilityInventoryBase.h"
#include "Ability/Item/AbilityItemDataBase.h"
#include "Asset/AssetModuleStatics.h"
#include "GameFramework/PlayerController.h"
#include "Main/MainModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "Voxel/Authoring/VoxelWorldGenerationProfile.h"
#include "Voxel/Authoring/VoxelViewProfile.h"
#include "Voxel/Collision/VoxelCollisionPresenter.h"
#include "Voxel/Collision/VoxelPhysicsRetirement.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Voxel/Navigation/VoxelNavigationPresenter.h"
#include "Scene/Actor/SceneActorInterface.h"
#include "Scene/Object/SceneObjectPlacement.h"
#include "Scene/Object/SceneObjectActor.h"
#include "Scene/Object/SceneObjectRecord.h"
#include "Scene/Object/Voxel/VoxelSceneObjectData.h"
#include "Scene/SceneModule.h"
#include "Scene/Object/SceneTimer.h"
#include "Scene/Object/Voxel/VoxelSceneObjectRegistry.h"
#include "Voxel/Interaction/VoxelEditTransaction.h"
#include "SaveGame/SaveGameModule.h"
#include "SaveGame/SaveGameStorage.h"
#include "Voxel/Generation/VoxelGenerationBinding.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"
#include "Voxel/Generation/VoxelBuiltinFeatures.h"
#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationPipeline.h"
#include "Voxel/Generation/VoxelGenerationPlanCache.h"
#include "Voxel/Generation/VoxelManifestCodec.h"
#include "Voxel/Geometry/VoxelShapeRegistry.h"
#include "Voxel/Agent/VoxelAgentComponent.h"
#include "Voxel/Interaction/VoxelEditTransaction.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Network/VoxelModuleNetworkComponent.h"
#include "Voxel/Network/VoxelOverlayReplica.h"
#include "Voxel/Map/VoxelMapTileCache.h"
#include "Voxel/Rendering/VoxelTerrainFrameBudget.h"
#include "Voxel/Map/VoxelMapSurfaceResolver.h"
#include "Voxel/Save/VoxelBlockEntityCodec.h"
#include "Voxel/Save/VoxelDeltaCodec.h"
#include "Voxel/Save/VoxelSceneColumnCodec.h"
#include "Voxel/Prefabs/Data/VoxelPrefabData.h"
#include "Voxel/Rendering/VoxelMaterialSet.h"
#include "Voxel/Rendering/VoxelViewManager.h"
#include "Voxel/Rendering/VoxelTerrainRenderer.h"
#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "Voxel/Rendering/VoxelFineSafety.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Runtime/VoxelFineOverlayRead.h"
#include "Voxel/Runtime/VoxelFineOverlayRead.h"
#include "Voxel/Scene/VoxelSceneRegion.h"
#include "Voxel/Serialization/VoxelBinaryCodec.h"
#include "Voxel/Streaming/VoxelEmergeManager.h"
#include "Voxel/Streaming/VoxelInterestRuntime.h"
#include "Voxel/Streaming/VoxelResidencyManager.h"
#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Voxel/Voxels/Data/VoxelData.h"
#include "Voxel/Voxels/VoxelItemBridge.h"

#include "Voxel/VoxelModuleInternal.h"

using namespace VoxelModuleInternal;

FVoxelTraceResult UVoxelModule::Trace(
	const FVector& InStart,
	const FVector& InDirection,
	const double InDistance) const
{
	if (!IsReady())
	{
		return {};
	}
	return FVoxelRaycast::Trace(
		*Runtime,
		*Registry.GetSnapshot(),
		*Shapes,
		InStart,
		InDirection,
		InDistance,
		BlockSize(),
		EVoxelTraceGeometry::Selection);
}

FVoxelTraceResult UVoxelModule::TraceCollision(const FVector& InStart, const FVector& InDirection, double InDistance) const
{
	if (!IsReady()) return {};
	return FVoxelRaycast::Trace(*Runtime, *Registry.GetSnapshot(), *Shapes, InStart, InDirection, InDistance,
		BlockSize(), EVoxelTraceGeometry::Collision);
}

bool UVoxelModule::IsActorRayClear(
	const FVector& InStart,
	const FVector& InEnd,
	AActor* InIgnore) const
{
	FCollisionQueryParams Parameters(SCENE_QUERY_STAT(VoxelActorLineOfSight), false);
	if (InIgnore)
	{
		Parameters.AddIgnoredActor(InIgnore);
	}
	FHitResult Hit;
	return !GetWorld()->LineTraceSingleByChannel(
		Hit,
		InStart,
		InEnd,
		ECC_Visibility,
		Parameters);
}

bool UVoxelModule::VerifyView(
	APlayerController* InController,
	AActor* InAuthorizedObserver,
	const FVoxelEditIntent& InIntent,
	FVoxelTraceResult& OutTrace,
	FString& OutError) const
{
	if (!IsReady() ||
		!IsAuthority() ||
		!InAuthorizedObserver ||
		InAuthorizedObserver->GetWorld() != GetWorld() ||
		InIntent.Origin.ContainsNaN() ||
		InIntent.Direction.ContainsNaN() ||
		InIntent.Direction.IsNearlyZero())
	{
		OutError = TEXT("Invalid voxel edit view");
		return false;
	}
	FVector Eye;
	FRotator Rotation;
	InAuthorizedObserver->GetActorEyesViewPoint(Eye, Rotation);
	if (InController && InAuthorizedObserver == InController && GetWorld()->GetNetMode() == NM_Standalone)
	{
		InController->GetPlayerViewPoint(Eye, Rotation);
	}
	else if (InController && InController->GetPawn() == InAuthorizedObserver)
	{
		Rotation = InController->GetControlRotation();
	}
	if (GetWorld()->GetNetMode() != NM_Standalone)
	{
		if (!InController ||
			!InController->HasAuthority() ||
			FVector::DistSquared(InIntent.Origin, Eye) > FMath::Square(500.0) ||
			FVector::DotProduct(Rotation.Vector(), InIntent.Direction.GetSafeNormal()) < 0.984807753)
		{
			OutError = TEXT("View is outside the authorized observer");
			return false;
		}
	}
	OutTrace = Trace(InIntent.Origin, InIntent.Direction, 600.0);
	if (OutTrace.Status != EVoxelTraceStatus::Hit ||
		OutTrace.Index != InIntent.ExpectedTarget ||
		FVector::Distance(OutTrace.Point, Eye) > 600.0 ||
		!IsActorRayClear(
			InIntent.Origin,
			OutTrace.Point - InIntent.Direction.GetSafeNormal() * 0.1,
			InAuthorizedObserver))
	{
		OutError = OutTrace.Status == EVoxelTraceStatus::NeedsData ?
			TEXT("Target data is not ready") :
			TEXT("Target is not visible or is too far");
		return false;
	}
	OutError.Reset();
	return true;
}

bool UVoxelModule::PlacementOverlapsActors(const FVoxelInteractionPlan& InPlan, const FInventoryBatchRequest* InBatch) const
{
	FCollisionObjectQueryParams Objects;
	Objects.AddObjectTypesToQuery(ECC_Pawn);
	Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
	FCollisionQueryParams Query;
	const USceneModule* Scene = USceneModule::GetPtr(GetWorld());
	if (InBatch && Scene)
	{
		for (const FInventoryDomainRedo& Change : InBatch->DomainChanges)
		{
			if (Change.bDelete && Change.Domain == TEXT("Scene.Object"))
			{
				Query.AddIgnoredActor(Scene->GetSceneActor(Change.EntityId.ToString(), nullptr, false));
			}
		}
	}
	for (const FVoxelCellEdit& Edit : InPlan.Cells)
	{
		if (Edit.Value.IsAir() || Edit.Value == Edit.Expected)
		{
			continue;
		}
		const FVoxelRuntimeDefinition* Definition = Registry.GetSnapshot()->Find(Edit.Value.TypeId);
		if (!Definition || !Definition->bSolid)
		{
			continue;
		}
		const FVoxelResolvedShape& Shape = Definition->GetShape(*Shapes, Edit.Value.State);
		for (const FBox& Box : Shape.CollisionBoxes)
		{
			const FTransform Placement(FQuat::Identity, FVector(Edit.Position) * BlockSize(), FVector(BlockSize()));
			if (FSceneObjectPlacement::QueryActors(*GetWorld(), Box, Placement, Objects, 0.1, Query) != ESceneObjectPlacementOverlap::Clear)
			{
				return true;
			}
		}
	}
	return false;
}

UAbilityInventoryBase* UVoxelModule::ResolveInventory(
	APlayerController* InController,
	AActor* InSource) const
{
	AActor* Owner = InController && InController->GetPawn() ? InController->GetPawn() : InSource;
	IAbilityInventoryAgentInterface* Agent = Cast<IAbilityInventoryAgentInterface>(Owner);
	return Agent ? Agent->GetInventory() : nullptr;
}

TOptional<bool> UVoxelModule::FindCommittedEdit(const FGuid& InEventId, TConstArrayView<uint8> InFingerprint) const
{
	return {};
}

namespace
{
	FGuid MakeEditEvent(const FGuid& InWorld, const FGuid& InStore, const FGuid& InOwner, const FGuid& InOperation)
	{
		FVoxelByteWriter Writer(64);
		Writer.Guid(InWorld);
		Writer.Guid(InStore);
		Writer.Guid(InOwner);
		Writer.Guid(InOperation);
		TArray<uint8> Identity;
		if (!Writer.Finish(Identity)) return {};
		const FBlake3Hash Hash = FBlake3::HashBuffer(Identity.GetData(), Identity.Num());
		FVoxelByteReader Reader(MakeArrayView(Hash.GetBytes()));
		return Reader.Guid();
	}

	bool FingerprintEdit(const FVoxelEditIntent& InIntent, TArray<uint8>& Out)
	{
		FVoxelEditIntent Identity = InIntent;
		Identity.RequestId = 1;
		Identity.bConfirmOnly = false;
		// Standalone world coordinates may exceed the 32-bit network origin. Preserve the same centimetre quantization.
		Identity.Origin = FVector::ZeroVector;
		TArray<uint8> Body;
		if (!FVoxelNetworkCodec::EncodeIntent(Identity, Body) || InIntent.Origin.ContainsNaN()) return false;
		FBlake3 Hasher;
		Hasher.Update(Body.GetData(), Body.Num());
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (FMath::Abs(InIntent.Origin[Axis]) >= double(MAX_int64)) return false;
			const int64 Centimetres = FMath::RoundToInt64(InIntent.Origin[Axis]);
			uint8 Bytes[8];
			for (int32 Index = 0; Index < 8; ++Index) Bytes[Index] = uint8(uint64(Centimetres) >> (8 * Index));
			Hasher.Update(Bytes, sizeof(Bytes));
		}
		const FBlake3Hash Hash = Hasher.Finalize();
		Out.Append(Hash.GetBytes(), sizeof(Hash.GetBytes()));
		return true;
	}
}

FVoxelEditReply UVoxelModule::ExecuteIntent(
	APlayerController* InController,
	AActor* InSource,
	const FVoxelEditIntent& InIntent,
	bool bTrustedStandaloneCreative,
	bool bConfirmOnly)
{
	FVoxelEditReply Reply;
	Reply.RequestId = InIntent.RequestId;
	Reply.OperationId = InIntent.OperationId;
	Reply.Code = EVoxelEditCode::Rejected;
	bConfirmOnly |= InIntent.bConfirmOnly;
	if (!InIntent.RequestId || !InIntent.OperationId.IsValid() || !InSource || !IsAuthority() ||
		InIntent.Action == EVoxelEditAction::None || InIntent.Action > EVoxelEditAction::Use) return Reply;
	if (IsWorldSaveSuspended() || bMutating || !IsReady())
	{
		Reply.Code = bConfirmOnly ? EVoxelEditCode::ConfirmationPending : EVoxelEditCode::Busy;
		return Reply;
	}
	UInventoryModule* System = UInventoryModule::GetPtr(GetWorld());
	if (!System || !System->IsReady() || System->IsArchiveFrozen())
	{
		Reply.Code = bConfirmOnly ? EVoxelEditCode::ConfirmationPending : EVoxelEditCode::Busy;
		Reply.Reason = TEXT("Inventory.WorldNotReadyOrSaving");
		return Reply;
	}
	if (!InIntent.InventoryStoreId.IsValid())
	{
		Reply.Code = EVoxelEditCode::Stale;
		Reply.Reason = TEXT("Inventory.StoreChanged");
		return Reply;
	}
	UAbilityInventoryBase* Inventory = ResolveInventory(InController, InSource);
	FGuid EventId;
	TArray<uint8> Fingerprint;
	if (InIntent.Action == EVoxelEditAction::Place || InIntent.Action == EVoxelEditAction::BreakPulse || InIntent.Action == EVoxelEditAction::Use)
	{
		const FGuid Owner = Inventory ? Inventory->GetOwnerId() : System->GetWorldId();
		if ((!Inventory && !(bTrustedStandaloneCreative && GetWorld()->GetNetMode() == NM_Standalone)) || !Owner.IsValid())
		{
			Reply.Code = bConfirmOnly ? EVoxelEditCode::ConfirmationPending : EVoxelEditCode::Busy;
			Reply.Reason = TEXT("Inventory.OwnerNotReady");
			return Reply;
		}
		EventId = MakeEditEvent(System->GetWorldId(), InIntent.InventoryStoreId, Owner, InIntent.OperationId);
		if (!EventId.IsValid() || !FingerprintEdit(InIntent, Fingerprint)) return Reply;
		if (const TOptional<bool> Recorded = FindCommittedEdit(EventId, Fingerprint); Recorded.IsSet())
		{
			Reply.Code = Recorded.GetValue() ? EVoxelEditCode::Accepted : EVoxelEditCode::Rejected;
			if (!Recorded.GetValue()) Reply.Reason = TEXT("Voxel.OperationIdentityMismatch");
			return Reply;
		}
		if (!bConfirmOnly && GetWorld()->GetNetMode() != NM_Standalone &&
			(!Inventory || InIntent.ExpectedInventoryId != Inventory->GetInventoryId()))
		{
			Reply.Code = EVoxelEditCode::Stale;
			Reply.Reason = TEXT("Inventory.ControlledOwnerChanged");
			return Reply;
		}
	}
	// A saved descendant may contain the original receipt. A missing receipt never authorizes a write into a different branch.
	if (InIntent.InventoryStoreId != System->GetStoreId())
	{
		Reply.Code = EVoxelEditCode::Stale;
		Reply.Reason = TEXT("Inventory.StoreChanged");
		return Reply;
	}
	if (bConfirmOnly)
	{
		Reply.Code = EVoxelEditCode::Stale;
		Reply.Reason = TEXT("Voxel.EditNotCommitted");
		return Reply;
	}
	if (InIntent.Action == EVoxelEditAction::BreakCancel)
	{
		Breaking.Remove(InSource);
		Reply.Code = EVoxelEditCode::Accepted;
		return Reply;
	}

	FVoxelTraceResult Hit;
	if (!VerifyView(InController, InSource, InIntent, Hit, Reply.Reason))
	{
		Reply.Code = Hit.Status == EVoxelTraceStatus::NeedsData ?
			EVoxelEditCode::NeedsData :
			EVoxelEditCode::Rejected;
		Breaking.Remove(InSource);
		return Reply;
	}
	const FVoxelSection* TargetSection = Runtime->FindSection(VoxelModuleToSection(Hit.Index));
	if (!TargetSection || TargetSection->CommittedRevision != InIntent.ExpectedRevision)
	{
		Reply.Code = EVoxelEditCode::Stale;
		return Reply;
	}
	if (Manifest.TerrainType == EVoxelTerrainType::Superflat &&
		Hit.Index.Z == VoxelGeneration::SuperflatSurfaceZ &&
		(InIntent.Action == EVoxelEditAction::BreakBegin || InIntent.Action == EVoxelEditAction::BreakPulse))
	{
		Breaking.Remove(InSource);
		Reply.Reason = TEXT("Voxel.SuperflatFoundationUnbreakable");
		return Reply;
	}

	const double Now = FPlatformTime::Seconds();
	if (InIntent.Action == EVoxelEditAction::BreakBegin)
	{
		FBreak Break;
		Break.InventoryStoreId = InIntent.InventoryStoreId;
		Break.Target = Hit.Index;
		Break.Expected = Hit.State;
		Break.Began = Now;
		Break.LastPulse = Now;
		Breaking.Add(InSource, Break);
		Reply.Code = EVoxelEditCode::Pending;
		return Reply;
	}
	if (InIntent.Action == EVoxelEditAction::BreakPulse)
	{
		FBreak* Break = Breaking.Find(InSource);
		if (!Break ||
			Break->InventoryStoreId != InIntent.InventoryStoreId ||
			Break->Target != Hit.Index ||
			Break->Expected != Hit.State ||
			Now - Break->LastPulse > 0.35)
		{
			Breaking.Remove(InSource);
			Reply.Code = EVoxelEditCode::Stale;
			return Reply;
		}
		Break->LastPulse = Now;
		const FVoxelRuntimeDefinition* Definition = Registry.GetSnapshot()->Find(Hit.State.TypeId);
		if (!Definition || (Now - Break->Began) * 1000.0 < Definition->BreakMilliseconds)
		{
			Reply.Code = EVoxelEditCode::Pending;
			return Reply;
		}
	}

    const UVoxelAgentComponent* Agent = InSource->FindComponentByClass<UVoxelAgentComponent>();
    bTrustedStandaloneCreative = bTrustedStandaloneCreative && GetWorld()->GetNetMode() == NM_Standalone && Agent && Agent->bCreativeInStandalone;
    if ((!Inventory && !bTrustedStandaloneCreative) || !InventoryBridge || !InventoryContribution)
    {
        Reply.Reason = TEXT("Inventory.WorldNotReady");
        return Reply;
    }
    FInventorySnapshot Snapshot;
    if (Inventory) Snapshot = Inventory->MakeSnapshot();
    else Snapshot.OwnerId = System->GetWorldId();
    uint16 PlaceType = 0;
    const FInventorySlotState* Slot = nullptr;
    if(InIntent.Action == EVoxelEditAction::Place)
    {
        FPrimaryAssetId VoxelId = InIntent.ExpectedItemID;
		if (bTrustedStandaloneCreative)
		{
			const FInventoryItemDefinition* ItemDefinition = System->GetRegistry().Find(InIntent.ExpectedItemID);
			if (!ItemDefinition || !ItemDefinition->PlaceableVoxelId.IsValid())
			{
				Reply.Reason = TEXT("Inventory.ItemNotPlaceable");
				return Reply;
			}
			VoxelId = ItemDefinition->PlaceableVoxelId;
		}
        if(!bTrustedStandaloneCreative)
        {
            const IAbilityInventoryAgentInterface* InventoryAgent = Cast<IAbilityInventoryAgentInterface>(InSource);
            Slot = Snapshot.FindSlot(InIntent.InventorySlot);
            if(!InventoryAgent || InIntent.InventorySlot != InventoryAgent->GetSelectedInventorySlot() ||
                Snapshot.InventoryId != InIntent.ExpectedInventoryId || Snapshot.Revision != InIntent.ExpectedInventoryRevision ||
                Snapshot.Generation != InIntent.ExpectedInventoryGeneration || !Slot || Slot->bLocked || Slot->Item.IsEmpty() ||
                Slot->Item.ItemId != InIntent.ExpectedItemID)
            {
                Reply.Code = EVoxelEditCode::Stale;
                Reply.Reason = TEXT("Inventory.SelectedSlotChanged");
                return Reply;
            }
            const FInventoryItemDefinition* ItemDefinition = System->GetRegistry().Find(Slot->Item.ItemId);
            if(!ItemDefinition || !ItemDefinition->PlaceableVoxelId.IsValid())
            {
                Reply.Reason = TEXT("Inventory.ItemNotPlaceable");
                return Reply;
            }
            VoxelId = ItemDefinition->PlaceableVoxelId;
        }
        const FVoxelRuntimeDefinition* Definition = Registry.GetSnapshot()->Find(VoxelId);
        if(!Definition)
        {
            Reply.Reason = TEXT("Inventory.PlaceableVoxelUnknown");
            return Reply;
        }
        PlaceType = Definition->TypeId;
    }
    FVoxelInteractionPlan Plan;
	if (InIntent.PlacementYaw > 3)
	{
		Reply.Reason = TEXT("Voxel.InvalidPlacementRotation");
		return Reply;
	}
    if(!BuildInteractionPlan(Hit, InIntent.Action, PlaceType, InIntent.PlacementYaw, InSource, Plan, Reply.Reason) ||
        !ValidateInteractionPlan(Plan, Reply.Reason))
    {
        return Reply;
    }
    Plan.Action = InIntent.Action;
    if (InIntent.Action == EVoxelEditAction::Place && Plan.ObjectAnchor != InIntent.ExpectedPlacementAnchor)
    {
        Reply.Code = EVoxelEditCode::Stale;
        Reply.Reason = TEXT("Voxel.PlacementAnchorChanged");
        return Reply;
    }
    Plan.RequestId = InIntent.RequestId;
    Plan.EventId = EventId;
    Plan.RequestFingerprint = MoveTemp(Fingerprint);
    FInventoryBatchRequest Request;
    if(Slot && Plan.Cost > 0)
    {
        FInventoryOperation Remove;
        Remove.Type = EInventoryOperationType::Remove;
        Remove.SourceInventoryId = Snapshot.InventoryId;
        Remove.SourceSlot = Slot->Key;
        Remove.Filter.bMatchSignature = true;
        Remove.Filter.Signature = Slot->Item.Signature();
        Remove.Requested = Plan.Cost;
        Remove.AmountMode = EInventoryAmountMode::Exact;
        Request.Operations.Add(MoveTemp(Remove));
        Request.ExpectedRevisions.Add({Snapshot.InventoryId, Snapshot.Revision, Snapshot.Generation});
    }
    FInventoryCommandResult Result;
    if(!ExecuteInventoryWorldEdit(Plan, InSource, Request, System->MakeServerAuthority(Snapshot.OwnerId, TEXT("Voxel.Interaction")), Result, Reply.Reason))
    {
        Reply.Code = Result.Code == EInventoryResultCode::ConfirmationPending ? EVoxelEditCode::ConfirmationPending :
            Result.Code == EInventoryResultCode::RevisionStale ? EVoxelEditCode::Stale : EVoxelEditCode::Rejected;
        return Reply;
    }
    Breaking.Remove(InSource);
    OnInteractionCommitted(Plan, InSource);
    Reply.Code = EVoxelEditCode::Accepted;
    return Reply;
}


EVoxelEditCode UVoxelModule::PreviewPlacement(const FVoxelEditIntent& InIntent, AActor* InSource, FVoxelInteractionPlan& OutPlan, FString& OutError)
{
	OutPlan = {};
	if (!IsReady() || !InSource || InSource->GetWorld() != GetWorld() || InIntent.Action != EVoxelEditAction::Place || InIntent.PlacementYaw > 3)
	{
		return EVoxelEditCode::Rejected;
	}
	const UInventoryModule* System = UInventoryModule::GetPtr(GetWorld());
	const FInventoryItemDefinition* Item = System ? System->GetRegistry().Find(InIntent.ExpectedItemID) : nullptr;
	const FVoxelRuntimeDefinition* Definition = Item ? Registry.GetSnapshot()->Find(Item->PlaceableVoxelId) : nullptr;
	if (!Definition)
	{
		OutError = TEXT("Inventory.ItemNotPlaceable");
		return EVoxelEditCode::Rejected;
	}
	const FVoxelTraceResult Hit = Trace(InIntent.Origin, InIntent.Direction);
	if (Hit.Status == EVoxelTraceStatus::NeedsData) return EVoxelEditCode::NeedsData;
	if (Hit.Status != EVoxelTraceStatus::Hit || Hit.Index != InIntent.ExpectedTarget) return EVoxelEditCode::Stale;
	if (!BuildInteractionPlan(Hit, EVoxelEditAction::Place, Definition->TypeId, InIntent.PlacementYaw, InSource, OutPlan, OutError))
	{
		return OutPlan.bNeedsData ? EVoxelEditCode::NeedsData : EVoxelEditCode::Rejected;
	}
	for (const FVoxelCellEdit& Cell : OutPlan.Cells)
	{
		for (uint8 Face = 0; Face < 6; ++Face)
		{
			FVoxelBlockState Neighbor;
			if (!Runtime->TryGetBlock(Cell.Position + VoxelCoord::Direction(Face), Neighbor)) return EVoxelEditCode::NeedsData;
		}
	}
	if (OutPlan.ObjectAnchor != InIntent.ExpectedPlacementAnchor || !ValidateInteractionPlan(OutPlan, OutError) || PlacementOverlapsActors(OutPlan))
	{
		return EVoxelEditCode::Rejected;
	}
	return EVoxelEditCode::Accepted;
}

bool UVoxelModule::BuildInteractionPlan(const FVoxelTraceResult& InHit, EVoxelEditAction InAction, uint16 InPlaceType, uint8 InPlacementYaw, AActor* InSource, FVoxelInteractionPlan& OutPlan, FString& OutError)
{
	return FVoxelEditTransaction::Build(*Runtime, *Registry.GetSnapshot(), *Shapes, InHit, InAction, InPlaceType, InPlacementYaw, BlockSize(), OutPlan, OutError);
}

void UVoxelModule::OnInteractionCommitted(const FVoxelInteractionPlan& InPlan, AActor* InSource)
{
}

bool UVoxelModule::ValidateInteractionPlan(FVoxelInteractionPlan& InOutPlan, FString& OutError)
{
	return FVoxelEditTransaction::ValidateBatch(*Runtime, *Registry.GetSnapshot(), *Shapes, InOutPlan.Cells, OutError);
}

bool UVoxelModule::AppendPrefabObjects(const FVoxelPrefabSaveData& InPrefab, const FIntVector& InOrigin,
	FInventoryBatchRequest& InOutRequest, FString& OutError)
{
	if (InPrefab.Objects.IsEmpty()) return true;
	UInventoryModule* Store = UInventoryModule::GetPtr(GetWorld());
	if (!Store || !Store->IsReady() || Store->IsArchiveFrozen())
	{
		OutError = TEXT("Prefab scene object store is unavailable");
		return false;
	}
	TMap<FGuid, FGuid> ObjectIds;
	for (const FVoxelPrefabObject& Source : InPrefab.Objects)
	{
		ObjectIds.Add(Source.SourceId, FGuid::NewGuid());
	}
	for (const FVoxelPrefabObject& Source : InPrefab.Objects)
	{
		const int64 X = int64(InOrigin.X) + Source.Offset.X;
		const int64 Y = int64(InOrigin.Y) + Source.Offset.Y;
		const int64 Z = int64(InOrigin.Z) + Source.Offset.Z;
		const UVoxelSceneObjectData* Definition = Cast<UVoxelSceneObjectData>(USceneObjectData::ResolveAsset(Source.Definition));
		const FInventoryItemDefinition* Item = Store->GetRegistry().Find(Source.Definition);
		if (!Definition || !Item || Item->UsePolicy != EInventoryUsePolicy::PlaceSceneObject ||
			Item->PlaceableSceneObject != Source.Definition ||
			X <= -int64(VoxelBlock::MaxAbsCoordinate) || X >= VoxelBlock::MaxAbsCoordinate ||
			Y <= -int64(VoxelBlock::MaxAbsCoordinate) || Y >= VoxelBlock::MaxAbsCoordinate ||
			Z < 0 || Z >= VoxelBlock::MaxAbsCoordinate)
		{
			OutError = TEXT("Prefab scene object definition, state or anchor is unsupported");
			return false;
		}
		FSceneObjectRecord Object;
		Object.Id = ObjectIds.FindChecked(Source.SourceId);
		Object.ObjectData = Source.Definition;
		Object.ActorClass = Item->SceneObjectClass;
		Object.bVoxelGrid = true;
		Object.VoxelAnchor = FIntVector(int32(X), int32(Y), int32(Z));
		Object.Transform = Source.RelativeTransform;
		Object.Transform.AddToTranslation(FVector(Object.VoxelAnchor) * BlockSize());
		Object.bActive = Source.bActive;
		Object.bLocked = Source.bLocked;
		Object.bCollisionEnabled = Source.bCollisionEnabled;
		Object.bLightVisible = Source.bLightVisible;
		Object.MotionAlpha = Source.MotionAlpha;
		if (!Definition->RestorePrefabState(*GetWorld(), Source, ObjectIds, Object, OutError)) return false;
		FInventoryDomainRedo& Change = InOutRequest.DomainChanges.AddDefaulted_GetRef();
		Change.Domain = TEXT("Scene.Object");
		Change.EntityId = Object.Id;
		Change.TargetRevision = 1;
		if (!FSceneObjectRecordCodec::Encode(Object, Change.AfterBytes, OutError)) return false;
	}
	return true;
}

bool UVoxelModule::GatherPrefabTransientObjects(TArray<FSceneObjectRecord>& OutRecords, FString& OutError) const
{
	return true;
}

double UVoxelModule::GetPrefabCaptureSeconds() const
{
	return GetWorld()->GetTimeSeconds();
}

bool UVoxelModule::ApplyPrefab(
	const FVoxelPrefabSaveData& InPrefab,
	const FIntVector& InOrigin,
	FString& OutError)
{
	FInventoryCommandResult Result;
	return ApplyPrefab(InPrefab, InOrigin, Result, OutError);
}

bool UVoxelModule::ApplyPrefab(
	const FVoxelPrefabSaveData& InPrefab,
	const FIntVector& InOrigin,
	FInventoryCommandResult& OutResult,
	FString& OutError)
{
	return CommitPrefab(InPrefab, InOrigin, nullptr, OutResult, OutError);
}

bool UVoxelModule::ReplacePrefab(const FVoxelPrefabSaveData& InPrefab, const FIntVector& InOrigin,
	TConstArrayView<FVoxelCellEdit> InWorkspaceEdits, FString& OutError)
{
	FInventoryCommandResult Result;
	return CommitPrefab(InPrefab, InOrigin, &InWorkspaceEdits, Result, OutError) || Result.IsSuccess();
}

bool UVoxelModule::CommitPrefab(const FVoxelPrefabSaveData& InPrefab, const FIntVector& InOrigin,
	const TConstArrayView<FVoxelCellEdit>* InWorkspaceEdits, FInventoryCommandResult& OutResult, FString& OutError)
{
	OutResult = FInventoryCommandResult();
	if (!IsAuthority() || !IsReady() || Manifest.TerrainType != EVoxelTerrainType::Superflat || IsWorldSaveSuspended() || bMutating ||
		(!InWorkspaceEdits && InPrefab.Cells.IsEmpty() && InPrefab.Objects.IsEmpty()))
	{
		OutError = TEXT("Invalid prefab operation");
		return false;
	}
	if (!UVoxelPrefabData::ValidateCells(InPrefab, *Registry.GetSnapshot(), OutError))
	{
		return false;
	}
	FVoxelInteractionPlan Plan;
	TSet<FIntVector> Seen;
	for (const FVoxelPrefabCell& Cell : InPrefab.Cells)
	{
		const int64 X = static_cast<int64>(InOrigin.X) + Cell.Offset.X;
		const int64 Y = static_cast<int64>(InOrigin.Y) + Cell.Offset.Y;
		const int64 Z = static_cast<int64>(InOrigin.Z) + Cell.Offset.Z;
		if (Z < 0 || FMath::Abs(X) >= VoxelBlock::MaxAbsCoordinate ||
			FMath::Abs(Y) >= VoxelBlock::MaxAbsCoordinate ||
			FMath::Abs(Z) >= VoxelBlock::MaxAbsCoordinate)
		{
			OutError = TEXT("Prefab target exceeds voxel coordinate bounds");
			return false;
		}
		FVoxelCellEdit Edit;
		Edit.Position = FIntVector(static_cast<int32>(X), static_cast<int32>(Y), static_cast<int32>(Z));
		if (Seen.Contains(Edit.Position) ||
			!Runtime->TryGetBlock(Edit.Position, Edit.Expected) ||
			(!Cell.bClear && !FVoxelItemBridge::ToBlock(*Registry.GetSnapshot(), Cell.Item, Edit.Value)))
		{
			OutError = TEXT("Prefab contains duplicate, unloaded, or invalid cells");
			return false;
		}
		if (Cell.bClear)
		{
			Edit.Value = {};
		}
		Seen.Add(Edit.Position);
		Plan.Cells.Add(Edit);
	}
    Plan.EventId = FGuid::NewGuid();
    Plan.ObjectAction = InWorkspaceEdits ? TEXT("World.ReplacePrefab") : TEXT("World.ApplyPrefab");
    UInventoryModule* System = UInventoryModule::GetPtr(GetWorld());
    if(!System)
    {
        OutError = TEXT("Inventory.WorldNotReady");
        return false;
    }
    FInventoryBatchRequest Request;
	if (InWorkspaceEdits)
	{
		for (const FVoxelCellEdit& Current : *InWorkspaceEdits)
		{
			if (Current.Position.Z >= 0 && !Current.Value.IsAir() && !Seen.Contains(Current.Position))
			{
				FVoxelCellEdit& Clear = Plan.Cells.AddDefaulted_GetRef();
				Clear.Position = Current.Position;
				Clear.Expected = Current.Value;
			}
		}
		const FName SceneObjectDomain(TEXT("Scene.Object"));
		TArray<FInventoryDomainRecord> Records;
		System->GetRecords().Enumerate(SceneObjectDomain, Records);
		for (const FInventoryDomainRecord& Record : Records)
		{
			if (Record.bDeleted) continue;
			FSceneObjectRecord Object;
			if (!FSceneObjectRecordCodec::Decode(Record.Bytes, Object, OutError) || Object.Id != Record.Key.EntityId)
			{
				if (OutError.IsEmpty()) OutError = TEXT("Prefab scene object record identity is invalid");
				return false;
			}
			if (!Object.bVoxelGrid || Object.VoxelAnchor.Z < 0) continue;

			FInventoryDomainRedo& Delete = Request.DomainChanges.AddDefaulted_GetRef();
			Delete.Domain = SceneObjectDomain;
			Delete.EntityId = Object.Id;
			Delete.ExpectedRevision = Record.Revision;
			Delete.TargetRevision = Record.Revision + 1;
			Delete.bDelete = true;
		}
	}
    if (!AppendPrefabObjects(InPrefab, InOrigin, Request, OutError)) return false;
    return ExecuteInventoryWorldEdit(Plan, nullptr, Request,
		System->MakeServerAuthority(System->GetWorldId(), Plan.ObjectAction), OutResult, OutError);
}


bool UVoxelModule::BuildPrefabFromEdits(const TArray<FVoxelCellEdit>& Edits, const FVoxelOverlaySnapshotSet& Snapshot,
	FVoxelPrefabSaveData& OutPrefab, FString& OutError) const
{
	check(IsInGameThread());
	FVoxelPrefabSaveData Prefab;
	UInventoryModule* Store = UInventoryModule::GetPtr(GetWorld());
	if (!Store || !Store->IsReady() || Store->IsArchiveFrozen())
	{
		OutError = TEXT("Prefab scene object store is unavailable");
		return false;
	}
	TArray<FInventoryDomainRecord> Records;
	Store->GetRecords().Enumerate(TEXT("Scene.Object"), Records);
	TArray<FSceneObjectRecord> Objects;
	TArray<FSceneObjectRecord> TransientObjects;
	if (!GatherPrefabTransientObjects(TransientObjects, OutError)) return false;
	const USceneModule* Scene = USceneModule::GetPtr(GetWorld());
	const USceneTimer* Timer = Scene ? Scene->GetSceneTimer() : nullptr;
	const int64 CapturedWorldTicks = Timer ? Timer->GetDateTime().GetTicks() : 0;
	for (const FInventoryDomainRecord& Record : Records)
	{
		if (Record.bDeleted) continue;
		FSceneObjectRecord Object;
		if (!FSceneObjectRecordCodec::Decode(Record.Bytes, Object, OutError) || Object.Id != Record.Key.EntityId)
		{
			if (OutError.IsEmpty()) OutError = TEXT("Prefab scene object record identity is invalid");
			return false;
		}
		if (const ASceneObjectActor* Actor = Scene ? Scene->GetSceneActor<ASceneObjectActor>(Object.Id.ToString(), false) : nullptr)
		{
			if (!Actor->GetActorTransform().Equals(Object.Transform, 0.001))
			{
				OutError = TEXT("Prefab scene object changed while being captured");
				return false;
			}
			Object.MotionAlpha = Actor->GetSceneObjectMotionAlpha();
		}
		if (Object.bVoxelGrid && Object.VoxelAnchor.Z >= 0) Objects.Add(MoveTemp(Object));
	}
	for (FSceneObjectRecord& Object : TransientObjects)
	{
		if (Object.bVoxelGrid && Object.VoxelAnchor.Z >= 0) Objects.Add(MoveTemp(Object));
	}
	Objects.Sort([](const FSceneObjectRecord& A, const FSceneObjectRecord& B) { return A.Id < B.Id; });
	if (Edits.IsEmpty() && Objects.IsEmpty())
	{
		OutPrefab = MoveTemp(Prefab);
		OutError.Reset();
		return true;
	}
	FIntVector Min = Edits.IsEmpty() ? Objects[0].VoxelAnchor : Edits[0].Position;
	FIntVector Max = Min;
	for (const FVoxelCellEdit& Edit : Edits)
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			Min[Axis] = FMath::Min(Min[Axis], Edit.Position[Axis]);
			Max[Axis] = FMath::Max(Max[Axis], Edit.Position[Axis]);
		}
	}
	for (const FSceneObjectRecord& Object : Objects)
	{
		Min = Min.ComponentMin(Object.VoxelAnchor);
		Max = Max.ComponentMax(Object.VoxelAnchor);
	}
	const FIntVector Center(
		int32(int64(Min.X) + (int64(Max.X) - Min.X + 1) / 2),
		int32(int64(Min.Y) + (int64(Max.Y) - Min.Y + 1) / 2),
		Min.Z);
	for (const FVoxelCellEdit& Edit : Edits)
	{
		const FVoxelRuntimeDefinition* Definition = Registry.GetSnapshot()->Find(Edit.Value.TypeId);
		if (!Edit.Value.IsAir() && (!Definition || !Registry.GetSnapshot()->IsValid(Edit.Value)))
		{
			OutError = TEXT("A prefab edit contains an unregistered or invalid block.");
			return false;
		}
		if (Definition && Definition->EntityKind)
		{
			const FVoxelSectionKey Key = VoxelCoord::Section(Edit.Position);
			const FVoxelOverlaySnapshot* Overlay = Snapshot.Find(FIntVector(Key.X, Key.Y, Key.Z));
			const FVoxelBlockEntityState* Entity = Overlay ? Overlay->Entities.Find(VoxelCoord::Linear(VoxelCoord::Local(Edit.Position))) : nullptr;
			FVoxelBlockEntityState Default;
			if (!Entity || !FVoxelBlockEntityCodec::MakeDefault(Definition->EntityKind, Default, Definition->EntityVariant) || !(*Entity == Default))
			{
				OutError = TEXT("Prefab export requires default block entity state.");
				return false;
			}
		}
		FVoxelPrefabCell& Cell = Prefab.Cells.AddDefaulted_GetRef();
		Cell.Offset = Edit.Position - Center;
		Cell.bClear = Edit.Value.IsAir();
		if (!Cell.bClear && !FVoxelItemBridge::ToItem(*Registry.GetSnapshot(), Edit.Value, 1, Cell.Item))
		{
			OutError = TEXT("A prefab block could not be converted to an item.");
			return false;
		}
	}
	for (const FSceneObjectRecord& Object : Objects)
	{
		FVoxelPrefabObject& Target = Prefab.Objects.AddDefaulted_GetRef();
		Target.Definition = Object.ObjectData;
		Target.SourceId = Object.Id;
		Target.Offset = Object.VoxelAnchor - Center;
		Target.RelativeTransform = Object.Transform;
		Target.RelativeTransform.AddToTranslation(-FVector(Object.VoxelAnchor) * BlockSize());
		Target.Yaw = uint8(FMath::RoundToInt(Object.Transform.Rotator().Yaw / 90.0)) & 3;
		Target.State = Object.State;
		Target.CapturedWorldTicks = CapturedWorldTicks;
		Target.CapturedWorldSeconds = GetPrefabCaptureSeconds();
		Target.bActive = Object.bActive;
		Target.bLocked = Object.bLocked;
		Target.bCollisionEnabled = Object.bCollisionEnabled;
		Target.bLightVisible = Object.bLightVisible;
		Target.MotionAlpha = Object.MotionAlpha;
	}
	if (!UVoxelPrefabData::ValidateCells(Prefab, *Registry.GetSnapshot(), OutError)) return false;
	OutPrefab = MoveTemp(Prefab);
	OutError.Reset();
	return true;
}
