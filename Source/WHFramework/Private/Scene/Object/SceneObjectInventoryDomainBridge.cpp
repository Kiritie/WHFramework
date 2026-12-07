#include "Scene/Object/SceneObjectInventoryDomainBridge.h"

#include "Ability/Inventory/InventoryModule.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/World.h"
#include "Scene/Actor/SceneActorInterface.h"
#include "Scene/Object/SceneObjectActor.h"
#include "Scene/Object/SceneObjectData.h"
#include "Scene/Object/SceneObjectRecord.h"
#include "Scene/Object/SceneObjectSupportGeometry.h"
#include "Scene/Object/Voxel/VoxelSceneObjectData.h"
#include "Scene/SceneModule.h"
#include "Voxel/Interaction/VoxelInventoryDomainBridge.h"
#include "Voxel/Interaction/VoxelRaycast.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/VoxelModule.h"
#include "UObject/Package.h"
#include "Misc/ScopeExit.h"

namespace
{
	bool SceneActorMatchesRecord(const ASceneObjectActor& Actor, const FSceneObjectRecord& Record)
	{
		return ISceneActorInterface::Execute_GetActorID(&Actor) == Record.Id && FSoftClassPath(Actor.GetClass()) == Record.ActorClass &&
			Actor.GetSceneObjectData() && Actor.GetSceneObjectData()->GetPrimaryAssetId() == Record.ObjectData && Actor.GetActorTransform().Equals(Record.Transform, 0.001) &&
			Actor.IsSceneObjectCollisionEnabled() == Record.bCollisionEnabled && Actor.IsSceneObjectActive() == Record.bActive &&
			Actor.IsSceneObjectLightVisible() == Record.bLightVisible && Actor.IsVoxelGridAnchored() == Record.bVoxelGrid;
	}

	bool IsMovingSupportPart(const USceneObjectData& InData, const FGuid& InPartId)
	{
		const FSceneObjectVisualPart* Part = InData.FindVisualPartById(InPartId);
		return !Part || !Part->ClosedOffset.Equals(Part->OpenOffset) || !Part->ClosedRotation.Equals(Part->OpenRotation);
	}
}

FSceneObjectInventoryDomainBridge::FSceneObjectInventoryDomainBridge(UInventoryModule& InInventory)
	: Inventory(&InInventory)
{
}

FName FSceneObjectInventoryDomainBridge::GetDomain() const
{
	return TEXT("Scene.Object");
}

bool FSceneObjectInventoryDomainBridge::Register(FString& OutError)
{
	UInventoryModule* System = Inventory.Get();
	return System && System->RegisterRecordDomain(GetDomain(), FSceneObjectRecordCodec::MaximumRecordBytes, [](TConstArrayView<uint8> Bytes, FString& Error)
	{
		FSceneObjectRecord Record;
		return FSceneObjectRecordCodec::Decode(Bytes, Record, Error);
	}, OutError) && System->RegisterDomainAdapter(AsShared(), OutError) &&
		System->RegisterSnapshotProjector(TEXT("Scene.Object.Supports"),
		[Weak = TWeakPtr<FSceneObjectInventoryDomainBridge>(AsShared())](const FInventoryAuthorityContext&, const FInventoryPlan&,
			TArray<FInventoryDomainRedo>& Changes, FString& Error)
		{
			const TSharedPtr<FSceneObjectInventoryDomainBridge> Bridge = Weak.Pin();
			return Bridge ? Bridge->ProjectSupports(Changes, Error) : EInventoryResultCode::SourcePreparationFailed;
		}, OutError);
}

EInventoryResultCode FSceneObjectInventoryDomainBridge::ProjectSupports(TArray<FInventoryDomainRedo>& InOutChanges, FString& OutError) const
{
	UInventoryModule* System = Inventory.Get();
	USceneModule* SceneModule = Scene.Get();
	if (!System) return EInventoryResultCode::SourcePreparationFailed;
	const bool bHasSceneChanges = InOutChanges.ContainsByPredicate([this](const FInventoryDomainRedo& Redo) { return Redo.Domain == GetDomain(); });
	const bool bHasVoxelChanges = InOutChanges.ContainsByPredicate([](const FInventoryDomainRedo& Redo) { return Redo.Domain == TEXT("Inventory.VoxelSection"); });
	if (!bHasSceneChanges && !bHasVoxelChanges) return EInventoryResultCode::Success;
	if (!bHasSceneChanges && TerrainSupportChildren.IsEmpty()) return EInventoryResultCode::Success;
	if (!SceneModule) { OutError = TEXT("SceneObject.SceneUnavailable"); return EInventoryResultCode::SourcePreparationFailed; }
	const UVoxelModule* Voxels = UVoxelModule::GetPtr(SceneModule->GetWorld());
	const TSharedPtr<FVoxelInventoryDomainBridge> VoxelBridge = Voxels ? Voxels->GetInventoryBridge() : nullptr;
	FVoxelPreparedInventoryCommit Projection;
	if (bHasVoxelChanges && (!VoxelBridge || !VoxelBridge->PrepareProjection(InOutChanges, Projection, OutError))) return EInventoryResultCode::SourcePreparationFailed;
	ON_SCOPE_EXIT { if (bHasVoxelChanges && VoxelBridge) VoxelBridge->CancelProjection(Projection); };
	TSet<FGuid> Affected;
	TSet<FGuid> Deleted;
	TSet<FGuid> Replaced;
	TArray<FSceneObjectCandidateSupport> Candidates;
	for (const FInventoryDomainRedo& Redo : InOutChanges)
	{
		if (Redo.Domain != GetDomain()) continue;
		Replaced.Add(Redo.EntityId);
		if (Redo.bDelete) { Deleted.Add(Redo.EntityId); continue; }
		FSceneObjectRecord Record;
		if (!FSceneObjectRecordCodec::Decode(Redo.AfterBytes, Record, OutError) || Record.Id != Redo.EntityId) return EInventoryResultCode::SourcePreparationFailed;
		Affected.Add(Record.Id);
		if (!Record.bCollisionEnabled || (ResidencyFilter && !ResidencyFilter(Record))) continue;
		const USceneObjectData* Data = USceneObjectData::ResolveAsset(Record.ObjectData);
		TArray<FSceneObjectCollisionBox> Boxes;
		if (!Data || !Data->GetPlacementCollisionBoxes(Record.Transform, Record.MotionAlpha, Record.State, Boxes) ||
			Candidates.Num() + Boxes.Num() > FSceneObjectRecordCodec::MaximumSupportContacts)
		{ OutError = TEXT("SceneObject.CandidateSupportGeometryUnavailable"); return EInventoryResultCode::SourcePreparationFailed; }
		for (const FSceneObjectCollisionBox& Box : Boxes) Candidates.Add({Record.Id, Box, Data});
	}
	for (const FGuid& Id : Replaced)
	{
		TArray<FGuid> Dependents;
		SupportChildren.MultiFind(Id, Dependents);
		for (const FGuid& Dependent : Dependents) if (!Deleted.Contains(Dependent)) Affected.Add(Dependent);
	}
	for (const FVoxelPreparedInventorySection& Section : Projection.Sections)
	{
		const FVoxelSectionKey Key{Section.Section.X, Section.Section.Y, Section.Section.Z};
		for (const FVoxelSectionCellEdit& Edit : Section.Data.Patch.Edits)
		{
			if (Edit.CellIndex < 0 || Edit.CellIndex >= VoxelBlock::Volume) return EInventoryResultCode::SourcePreparationFailed;
			const FIntVector Cell = VoxelCoord::Origin(Key) + VoxelCoord::Unlinear(uint16(Edit.CellIndex));
			TArray<FGuid> Dependents;
			FindTerrainDependents(Cell, Dependents);
			for (const FGuid& Id : Dependents) if (!Deleted.Contains(Id)) Affected.Add(Id);
		}
	}
	TArray<FGuid> Ordered = Affected.Array();
	Ordered.Sort();
	for (const FGuid& Id : Ordered)
	{
		int32 RedoIndex = InOutChanges.IndexOfByPredicate([&](const FInventoryDomainRedo& Redo) { return Redo.Domain == GetDomain() && Redo.EntityId == Id; });
		const FInventoryDomainRecord* Stored = System->GetRecords().Find(GetDomain(), Id);
		FSceneObjectRecord Record;
		if (RedoIndex != INDEX_NONE)
		{
			if (!FSceneObjectRecordCodec::Decode(InOutChanges[RedoIndex].AfterBytes, Record, OutError)) return EInventoryResultCode::SourcePreparationFailed;
		}
		else if (!Stored && TransientRecords.Contains(Id)) continue;
		else if (!Stored || Stored->bDeleted || !FSceneObjectRecordCodec::Decode(Stored->Bytes, Record, OutError))
		{ OutError = TEXT("SceneObject.SupportRecordUnavailable"); return EInventoryResultCode::SourcePreparationFailed; }
		const UVoxelSceneObjectData* Data = Cast<UVoxelSceneObjectData>(USceneObjectData::ResolveAsset(Record.ObjectData));
		if (!Data) continue;
		auto Read = [&](const FIntVector& Cell, FVoxelBlockState& State)
		{
			return VoxelBridge && VoxelBridge->ReadProjectedBlock(Projection, Cell, State);
		};
		const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> ReadRef(Read);
		auto Gather = [&](const FBox& Bounds, FVoxelCustomSourceResults& Results, FString& Error)
		{
			return VoxelBridge && Voxels ? VoxelBridge->GatherProjectedCustomSources(Projection, Bounds, Voxels->BlockSize(), Results, Error) : EVoxelCustomSourceQuery::Invalid;
		};
		const FVoxelCustomSourceGather GatherRef(Gather);
		const AActor* Actor = SceneModule->GetSceneActor(Id.ToString(), nullptr, false);
		const ESceneObjectSupportQuery Support = FSceneObjectSupportGeometry::CollectPlacement(*SceneModule->GetWorld(), *Data, Record, Actor,
			Record.bVoxelGrid ? &ReadRef : nullptr, Record.bVoxelGrid ? &GatherRef : nullptr, OutError, Candidates, &Replaced);
		if (Support == ESceneObjectSupportQuery::NeedsData) return EInventoryResultCode::WorldNotReady;
		if (Support != ESceneObjectSupportQuery::Ready)
		{
			OutError = FString::Printf(TEXT("%s: %s at %s (yaw %.0f)"), *OutError, *Record.ObjectData.ToString(),
				*Record.VoxelAnchor.ToString(), Record.Transform.Rotator().Yaw);
			return EInventoryResultCode::SourcePreparationFailed;
		}
		TArray<uint8> Bytes;
		if (!FSceneObjectRecordCodec::Encode(Record, Bytes, OutError)) return EInventoryResultCode::SourcePreparationFailed;
		if (RedoIndex == INDEX_NONE && Stored && Bytes == Stored->Bytes && !bHasSceneChanges) continue;
		if (RedoIndex == INDEX_NONE)
		{
			if (!Stored || Stored->Revision == MAX_uint64 || InOutChanges.Num() >= 256) { OutError = TEXT("SceneObject.SupportRedoCapacity"); return EInventoryResultCode::SourcePreparationFailed; }
			FInventoryDomainRedo& Redo = InOutChanges.AddDefaulted_GetRef();
			Redo.Domain = GetDomain(); Redo.EntityId = Id; Redo.ExpectedRevision = Stored->Revision; Redo.TargetRevision = Stored->Revision + 1;
			Redo.AfterBytes = MoveTemp(Bytes);
		}
		else InOutChanges[RedoIndex].AfterBytes = MoveTemp(Bytes);
	}
	return EInventoryResultCode::Success;
}

ASceneObjectActor* FSceneObjectInventoryDomainBridge::PrepareActor(const FInventoryDomainRecord& InRecord, FString& OutError)
{
	USceneModule* Module = Scene.Get();
	FSceneObjectRecord Record;
	if (!Module || InRecord.bDeleted || !FSceneObjectRecordCodec::Decode(InRecord.Bytes, Record, OutError) ||
		Record.Id != InRecord.Key.EntityId || Module->GetSceneActor(Record.Id.ToString(), nullptr, false))
	{
		OutError = TEXT("SceneObject.InvalidOrDuplicateIdentity");
		return nullptr;
	}
	UClass* ActorClass = Record.ActorClass.TryLoadClass<ASceneObjectActor>();
	USceneObjectData* Data = USceneObjectData::ResolveAsset(Record.ObjectData);
	if (!ActorClass || ActorClass->HasAnyClassFlags(CLASS_Abstract) || !Data)
	{
		OutError = TEXT("SceneObject.TemplateUnavailable");
		return nullptr;
	}
	ASceneObjectActor* Actor = Module->GetWorld()->SpawnActorDeferred<ASceneObjectActor>(ActorClass, Record.Transform, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
	if (!Actor) { OutError = TEXT("SceneObject.SpawnFailed"); return nullptr; }
	if (!Actor->UseExternalPersistence() || !ISceneActorInterface::Execute_SetActorID(Actor, Record.Id))
	{
		Actor->Destroy();
		OutError = TEXT("SceneObject.IdentityReservationFailed");
		return nullptr;
	}
	Actor->SetReplicates(false);
	Actor->bMotionVoxelGrid = Record.bVoxelGrid;
	const TWeakObjectPtr<UInventoryModule> WeakInventory = Inventory;
	const TWeakPtr<FSceneObjectInventoryDomainBridge> WeakBridge = AsShared();
	const TWeakObjectPtr<ASceneObjectActor> WeakActor = Actor;
	Actor->CanAdvanceMotion = [WeakInventory, WeakBridge, WeakActor, Id = Record.Id]()
	{
		const UInventoryModule* System = WeakInventory.Get();
		const TSharedPtr<FSceneObjectInventoryDomainBridge> Bridge = WeakBridge.Pin();
		const ASceneObjectActor* Object = WeakActor.Get();
		const USceneObjectData* Data = Object ? Object->GetSceneObjectData() : nullptr;
		return System && System->IsReady() && !System->IsArchiveFrozen() && Bridge && Data && Bridge->CanChangeMotion(Id, *Data);
	};
	Actor->CommitMotion = [WeakBridge]()
	{
		const TSharedPtr<FSceneObjectInventoryDomainBridge> Bridge = WeakBridge.Pin();
		FString Error;
		if (Bridge && Bridge->FlushMotionState(Error)) return true;
		UE_LOG(LogTemp, Error, TEXT("Scene object motion could not be saved: %s"), *Error);
		return false;
	};
	Actor->SetActorHiddenInGame(true);
	Actor->SetActorEnableCollision(false);
	Actor->ConfigureSceneObject(Data, Record.bCollisionEnabled);
	Actor->RefreshSceneObjectState(Record.bActive, Record.bLightVisible);
	Actor->FinishSpawning(Record.Transform);
	Actor->ApplySceneObjectPayload(Record.State);
	Actor->RestoreSceneObjectMotion(Record.MotionAlpha);
	Actor->SetActorHiddenInGame(true);
	Actor->SetActorEnableCollision(false);
	if (!IsValid(Actor) || Module->GetSceneActor(Record.Id.ToString(), nullptr, false) != Actor)
	{
		if (IsValid(Actor)) Actor->Destroy();
		OutError = TEXT("SceneObject.RegistrationFailed");
		return nullptr;
	}
	return Actor;
}

bool FSceneObjectInventoryDomainBridge::AttachScene(USceneModule& InScene, FString& OutError)
{
	UInventoryModule* System = Inventory.Get();
	if (!System || !System->IsReady() || Scene.IsValid() || !Actors.IsEmpty() || !Pending.IsEmpty() || InScene.GetWorld() != System->GetWorld())
	{
		OutError = TEXT("SceneObject.AttachUnavailable");
		return false;
	}
	TArray<FInventoryDomainRecord> Records;
	System->GetRecords().Enumerate(GetDomain(), Records);
	Scene = &InScene;
	const TWeakPtr<FSceneObjectInventoryDomainBridge> WeakBridge = AsShared();
	SceneActorRegisteredHandle = InScene.OnSceneActorRegistered.AddLambda([WeakBridge](AActor* InActor)
	{
		const TSharedPtr<FSceneObjectInventoryDomainBridge> Bridge = WeakBridge.Pin();
		ASceneObjectActor* Object = Cast<ASceneObjectActor>(InActor);
		if (Bridge && Object) Bridge->BindLevelMotionGuard(*Object);
	});
	for (const FInventoryDomainRecord& Record : Records)
	{
		if (Record.bDeleted) continue;
		FSceneObjectRecord Object;
		if (!FSceneObjectRecordCodec::Decode(Record.Bytes, Object, OutError))
		{
			for (const auto& Entry : Actors) if (ASceneObjectActor* Existing = Entry.Value.Get()) Existing->Destroy();
			Actors.Reset();
			SupportChildren.Reset();
			SupportByChild.Reset();
			TerrainSupportChildren.Reset();
			TerrainSupportByChild.Reset();
			ClearLevelMotionGuards();
			Scene.Reset();
			return false;
		}
		IndexSupport(Object);
		if (ResidencyFilter && !ResidencyFilter(Object)) continue;
		ASceneObjectActor* Actor = PrepareActor(Record, OutError);
		if (!Actor)
		{
			for (const auto& Entry : Actors) if (ASceneObjectActor* Existing = Entry.Value.Get()) Existing->Destroy();
			Actors.Reset();
			SupportChildren.Reset();
			SupportByChild.Reset();
			TerrainSupportChildren.Reset();
			TerrainSupportByChild.Reset();
			ClearLevelMotionGuards();
			Scene.Reset();
			return false;
		}
		Actors.Add(Record.Key.EntityId, Actor);
	}
	for (const auto& Entry : Actors)
	{
		ASceneObjectActor* Actor = Entry.Value.Get();
		Actor->SetReplicates(true);
		Actor->RefreshSceneObjectState(Actor->IsSceneObjectActive(), Actor->IsSceneObjectLightVisible());
		Actor->SetActorEnableCollision(true);
		Actor->SetActorHiddenInGame(false);
	}
	return true;
}

bool FSceneObjectInventoryDomainBridge::SyncRecordResidency(const FGuid& InId, FString& OutError)
{
	UInventoryModule* System = Inventory.Get();
	const FInventoryDomainRecord* Stored = System ? System->GetRecords().Find(GetDomain(), InId) : nullptr;
	if (!Scene.IsValid() || !Stored || Stored->bDeleted || !Pending.IsEmpty())
	{
		OutError = TEXT("SceneObject.ResidencyUnavailable");
		return false;
	}
	FSceneObjectRecord Record;
	if (!FSceneObjectRecordCodec::Decode(Stored->Bytes, Record, OutError)) return false;
	const bool bResident = !ResidencyFilter || ResidencyFilter(Record);
	ASceneObjectActor* Actor = Actors.FindRef(InId).Get();
	if (!bResident)
	{
		if (Actor && !Actor->Destroy())
		{
			OutError = TEXT("SceneObject.ResidencyReleaseFailed");
			return false;
		}
		Actors.Remove(InId);
		return true;
	}
	if (Actor) return true;
	Actor = PrepareActor(*Stored, OutError);
	if (!Actor) return false;
	Actors.Add(InId, Actor);
	Actor->SetReplicates(true);
	Actor->RefreshSceneObjectState(Actor->IsSceneObjectActive(), Actor->IsSceneObjectLightVisible());
	Actor->SetActorEnableCollision(true);
	Actor->SetActorHiddenInGame(false);
	return true;
}

bool FSceneObjectInventoryDomainBridge::DetachScene(FString& OutError)
{
	if (!Pending.IsEmpty()) { OutError = TEXT("SceneObject.TransactionsPending"); return false; }
	ClearLevelMotionGuards();
	for (const auto& Entry : TransientActors) if (ASceneObjectActor* Actor = Entry.Value.Get()) Actor->Destroy();
	TransientActors.Reset();
	TransientRecords.Reset();
	PendingTransientSupports.Reset();
	SupportChildren.Reset();
	SupportByChild.Reset();
	TerrainSupportChildren.Reset();
	TerrainSupportByChild.Reset();
	SuspendedTransientRecords.Reset();
	for (const auto& Entry : Actors) if (ASceneObjectActor* Actor = Entry.Value.Get()) Actor->Destroy();
	Actors.Reset();
	Scene.Reset();
	return true;
}

bool FSceneObjectInventoryDomainBridge::ShowTransient(const FSceneObjectRecord& InRecord, FString& OutError)
{
	FInventoryDomainRecord Record;
	Record.Key.Domain = GetDomain();
	Record.Key.EntityId = InRecord.Id;
	if (!FSceneObjectRecordCodec::Encode(InRecord, Record.Bytes, OutError)) return false;
	ASceneObjectActor* Actor = PrepareActor(Record, OutError);
	if (!Actor) return false;
	FCollisionObjectQueryParams Objects;
	Objects.AddObjectTypesToQuery(ECC_Pawn);
	Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
	Objects.AddObjectTypesToQuery(ECC_WorldStatic);
	const USceneObjectData* Data = Actor->GetSceneObjectData();
	if (!Data || Data->QueryPlacement(*Actor->GetWorld(), InRecord.Transform, Objects,
		FCollisionQueryParams::DefaultQueryParam, InRecord.MotionAlpha, InRecord.bVoxelGrid, InRecord.State) != ESceneObjectPlacementOverlap::Clear)
	{
		Actor->Destroy();
		OutError = TEXT("SceneObject.PlacementObstructed");
		return false;
	}
	TransientActors.Add(InRecord.Id, Actor);
	TransientRecords.Add(InRecord.Id, InRecord);
	IndexSupport(InRecord);
	SuspendedTransientRecords.Remove(InRecord.Id);
	Actor->SetReplicates(true);
	Actor->RefreshSceneObjectState(Actor->IsSceneObjectActive(), Actor->IsSceneObjectLightVisible());
	Actor->SetActorEnableCollision(true);
	Actor->SetActorHiddenInGame(false);
	return true;
}

bool FSceneObjectInventoryDomainBridge::SuspendTransient(const FInventoryDomainRecord& InRecord, FString& OutError)
{
	if (const TArray<uint8>* Suspended = SuspendedTransientRecords.Find(InRecord.Key.EntityId))
	{
		FSceneObjectRecord Requested;
		const FSceneObjectRecord* Current = TransientRecords.Find(InRecord.Key.EntityId);
		TArray<uint8> Canonical;
		if (!Current || !FSceneObjectRecordCodec::Decode(InRecord.Bytes, Requested, OutError)) return false;
		Requested.Supports = Current->Supports;
		return FSceneObjectRecordCodec::Encode(Requested, Canonical, OutError) && *Suspended == Canonical;
	}
	FSceneObjectRecord Record;
	ASceneObjectActor* Actor = TransientActors.FindRef(InRecord.Key.EntityId).Get();
	const FSceneObjectRecord* Current = TransientRecords.Find(InRecord.Key.EntityId);
	if (InRecord.Key.Domain != GetDomain() || InRecord.bDeleted || InRecord.Revision != 0 || !Actor ||
		!Current || !FSceneObjectRecordCodec::Decode(InRecord.Bytes, Record, OutError) || Record.Id != InRecord.Key.EntityId || !SceneActorMatchesRecord(*Actor, Record))
	{
		OutError = TEXT("SceneObject.TransientSuspendFailed");
		return false;
	}
	Record.Supports = Current->Supports;
	TArray<uint8> CanonicalBytes;
	if (!FSceneObjectRecordCodec::Encode(Record, CanonicalBytes, OutError)) return false;
	if (!Actor->Destroy()) { OutError = TEXT("SceneObject.TransientSuspendFailed"); return false; }
	TransientActors.Remove(InRecord.Key.EntityId);
	TransientRecords.Add(InRecord.Key.EntityId, Record);
	IndexSupport(Record);
	SuspendedTransientRecords.Add(InRecord.Key.EntityId, MoveTemp(CanonicalBytes));
	return true;
}

bool FSceneObjectInventoryDomainBridge::HasTransientDependent(const FGuid& InId) const
{
	for (const auto& Entry : TransientRecords)
	{
		if (Entry.Value.Supports.ContainsByPredicate([&InId](const FSceneObjectSupportContact& Contact)
			{ return Contact.Kind == ESceneObjectSupportKind::SceneObject && Contact.ObjectId == InId; })) return true;
	}
	return false;
}

void FSceneObjectInventoryDomainBridge::RemoveSupportIndex(const FGuid& InId)
{
	TArray<TPair<FGuid, FGuid>> Previous;
	if (SupportByChild.RemoveAndCopyValue(InId, Previous))
	{
		for (const TPair<FGuid, FGuid>& Entry : Previous) SupportChildren.RemoveSingle(Entry.Key, InId);
	}
	TArray<FIntVector> PreviousCells;
	if (TerrainSupportByChild.RemoveAndCopyValue(InId, PreviousCells))
		for (const FIntVector& Cell : PreviousCells) TerrainSupportChildren.RemoveSingle(Cell, InId);
}

void FSceneObjectInventoryDomainBridge::IndexSupport(const FSceneObjectRecord& InRecord)
{
	RemoveSupportIndex(InRecord.Id);
	for (const FSceneObjectSupportContact& Contact : InRecord.Supports)
	{
		if (Contact.Kind == ESceneObjectSupportKind::Voxel)
		{
			TerrainSupportByChild.FindOrAdd(InRecord.Id).AddUnique(Contact.VoxelCell);
			TerrainSupportChildren.AddUnique(Contact.VoxelCell, InRecord.Id);
			continue;
		}
		if (Contact.Kind != ESceneObjectSupportKind::SceneObject) continue;
		SupportByChild.FindOrAdd(InRecord.Id).AddUnique(TPair<FGuid, FGuid>(Contact.ObjectId, Contact.PartId));
		SupportChildren.AddUnique(Contact.ObjectId, InRecord.Id);
		ASceneObjectActor* Support = Scene.IsValid() ? Scene->GetSceneActor<ASceneObjectActor>(Contact.ObjectId.ToString(), false) : nullptr;
		if (Support) BindLevelMotionGuard(*Support);
	}
}

void FSceneObjectInventoryDomainBridge::FindTerrainDependents(const FIntVector& InCell, TArray<FGuid>& OutIds) const
{
	OutIds.Reset();
	TerrainSupportChildren.MultiFind(InCell, OutIds);
}

bool FSceneObjectInventoryDomainBridge::EnumerateTransientRecords(TArray<FSceneObjectRecord>& OutRecords, FString& OutError) const
{
	check(IsInGameThread());
	TArray<FSceneObjectRecord> Records;
	TSet<FGuid> Ids;
	for (const auto& Entry : TransientRecords)
	{
		Ids.Add(Entry.Key);
		FSceneObjectRecord Record = Entry.Value;
		if (const ASceneObjectActor* Actor = TransientActors.FindRef(Entry.Key).Get())
		{
			if (!SceneActorMatchesRecord(*Actor, Record))
			{
				OutError = TEXT("SceneObject.TransientCaptureChanged");
				return false;
			}
			Record.MotionAlpha = Actor->GetSceneObjectMotionAlpha();
		}
		else if (!SuspendedTransientRecords.Contains(Entry.Key))
		{
			OutError = TEXT("SceneObject.TransientCaptureUnavailable");
			return false;
		}
		Records.Add(MoveTemp(Record));
	}
	for (const auto& Entry : SuspendedTransientRecords)
	{
		if (Ids.Contains(Entry.Key)) continue;
		FSceneObjectRecord Record;
		if (!FSceneObjectRecordCodec::Decode(Entry.Value, Record, OutError) || Record.Id != Entry.Key) return false;
		Records.Add(MoveTemp(Record));
	}
	OutRecords = MoveTemp(Records);
	return true;
}

bool FSceneObjectInventoryDomainBridge::FindTransientSupportRecord(const FGuid& InId, FSceneObjectRecord& OutRecord, FString& OutError) const
{
	const FSceneObjectRecord* Record = TransientRecords.Find(InId);
	if (!Record) return false;
	OutRecord = *Record;
	return true;
}

bool FSceneObjectInventoryDomainBridge::ValidateTerrainChanges(const FGuid& InTransactionId,
	const FVoxelPreparedInventoryCommit& InPrepared, const FVoxelInventoryDomainBridge& InVoxelBridge, FString& OutError)
{
	const UInventoryModule* System = Inventory.Get();
	if (!System)
	{
		OutError = TEXT("SceneObject.TerrainSupportUnavailable");
		return false;
	}
	const FPrepared* Candidate = Pending.Find(InTransactionId);
	TMap<FGuid, FTransientSupportUpdate> StagedTransient;
	TArray<FSceneObjectCandidateSupport> CandidateSupports;
	TSet<FGuid> ReplacedActors;
	auto AddCandidate = [&](const FSceneObjectRecord& Record)
	{
		ReplacedActors.Add(Record.Id);
		if (!Record.bCollisionEnabled || (ResidencyFilter && !ResidencyFilter(Record))) return true;
		const USceneObjectData* Data = USceneObjectData::ResolveAsset(Record.ObjectData);
		TArray<FSceneObjectCollisionBox> Boxes;
		if (!Data || !Data->GetPlacementCollisionBoxes(Record.Transform, Record.MotionAlpha, Record.State, Boxes) ||
			CandidateSupports.Num() + Boxes.Num() > FSceneObjectRecordCodec::MaximumSupportContacts) return false;
		for (const FSceneObjectCollisionBox& Box : Boxes) CandidateSupports.Add({Record.Id, Box, Data});
		return true;
	};
	if (Candidate)
	{
		for (const auto& Entry : Candidate->CreatedRecords) if (!AddCandidate(Entry.Value)) return false;
		for (const auto& Entry : Candidate->AfterUpdates) if (!AddCandidate(Entry.Value)) return false;
		for (const auto& Entry : Candidate->Deleted) ReplacedActors.Add(Entry.Key);
	}
	for (const FVoxelPreparedInventorySection& Section : InPrepared.Sections)
	{
		const FVoxelSectionKey Key{Section.Section.X, Section.Section.Y, Section.Section.Z};
		for (const FVoxelSectionCellEdit& Edit : Section.Data.Patch.Edits)
		{
			if (Edit.CellIndex < 0 || Edit.CellIndex >= VoxelBlock::Volume)
			{
				OutError = TEXT("SceneObject.InvalidTerrainEdit");
				return false;
			}
			const FIntVector Cell = VoxelCoord::Origin(Key) + VoxelCoord::Unlinear(uint16(Edit.CellIndex));
			const UVoxelModule* CellVoxels = Scene.IsValid() ? UVoxelModule::GetPtr(Scene->GetWorld()) : nullptr;
			FVoxelBlockState Before;
			FVoxelBlockState After;
			if (CellVoxels && CellVoxels->GetRuntime() && CellVoxels->GetRuntime()->TryGetBlock(Cell, Before) &&
				InVoxelBridge.ReadPreparedBlock(InTransactionId, Cell, After) && Before == After) continue;
			TArray<FGuid> Dependents;
			FindTerrainDependents(Cell, Dependents);
			for (const FGuid& Id : Dependents)
			{
				if (Candidate && Candidate->Deleted.Contains(Id)) continue;
				if (Candidate && Candidate->AfterUpdates.Contains(Id)) continue;
				const UVoxelModule* Voxels = Scene.IsValid() ? UVoxelModule::GetPtr(Scene->GetWorld()) : nullptr;
				if (!Voxels || !Voxels->GetRegistry() || !Voxels->GetShapes())
				{
					OutError = TEXT("SceneObject.TerrainSupportUnavailable");
					return false;
				}
				FSceneObjectRecord StoredObject;
				const FSceneObjectRecord* Object = Candidate ? Candidate->AfterUpdates.Find(Id) : nullptr;
				if (!Object)
				{
					const FInventoryDomainRecord* Stored = System->GetRecords().Find(GetDomain(), Id);
					if (Stored && !Stored->bDeleted)
					{
						if (!FSceneObjectRecordCodec::Decode(Stored->Bytes, StoredObject, OutError)) return false;
					}
					else if (Stored || !FindTransientSupportRecord(Id, StoredObject, OutError))
					{
						OutError = TEXT("SceneObject.TerrainSupportRecordUnavailable");
						return false;
					}
					Object = &StoredObject;
				}
				for (const FSceneObjectSupportContact& Contact : Object->Supports)
				{
					if (Contact.Kind != ESceneObjectSupportKind::Voxel || Contact.VoxelCell != Cell) continue;
					const UVoxelSceneObjectData* Data = Cast<UVoxelSceneObjectData>(USceneObjectData::ResolveAsset(Object->ObjectData));
					if (!Data || !Scene.IsValid()) { OutError = TEXT("SceneObject.TerrainSupportRebuildRequired"); return false; }
					FSceneObjectRecord Recalculated = *Object;
					auto Read = [&](const FIntVector& Position, FVoxelBlockState& State)
					{ return InVoxelBridge.ReadPreparedBlock(InTransactionId, Position, State); };
					const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> ReadRef(Read);
					auto Gather = [&](const FBox& Bounds, FVoxelCustomSourceResults& Results, FString& Error)
					{ return InVoxelBridge.GatherPreparedCustomSources(InTransactionId, Bounds, Voxels->BlockSize(), Results, Error); };
					const FVoxelCustomSourceGather GatherRef(Gather);
					const AActor* Actor = Scene->GetSceneActor(Id.ToString(), nullptr, false);
					if (FSceneObjectSupportGeometry::CollectPlacement(*Scene->GetWorld(), *Data, Recalculated, Actor,
						&ReadRef, &GatherRef, OutError, CandidateSupports, &ReplacedActors) != ESceneObjectSupportQuery::Ready) return false;
					if (TransientRecords.Contains(Id))
					{
						FTransientSupportUpdate Update;
						if (!FSceneObjectRecordCodec::Encode(Recalculated, Update.Bytes, OutError)) return false;
						Update.Record = MoveTemp(Recalculated);
						StagedTransient.Add(Id, MoveTemp(Update));
						break;
					}
					if (Recalculated.Supports.Num() != Object->Supports.Num()) return false;
					for (const FSceneObjectSupportContact& Rebuilt : Recalculated.Supports)
						if (!Object->Supports.Contains(Rebuilt)) { OutError = TEXT("SceneObject.TerrainSupportRebuildRequired"); return false; }
					break;
				}
			}
		}
	}
	for (const auto& Entry : StagedTransient)
	{
		TArray<FGuid> Stack;
		TSet<FGuid> Seen;
		for (const FSceneObjectSupportContact& Contact : Entry.Value.Record.Supports)
			if (Contact.Kind == ESceneObjectSupportKind::SceneObject) Stack.Add(Contact.ObjectId);
		while (!Stack.IsEmpty())
		{
			const FGuid Id = Stack.Pop(EAllowShrinking::No);
			if (Id == Entry.Key) { OutError = TEXT("SceneObject.SupportCycle"); return false; }
			if (Seen.Contains(Id)) continue;
			Seen.Add(Id);
			if (Seen.Num() > FSceneObjectRecordCodec::MaximumSupportContacts)
			{ OutError = TEXT("SceneObject.SupportGraphCapacity"); return false; }
			const FSceneObjectRecord* Record = nullptr;
			if (const FTransientSupportUpdate* Staged = StagedTransient.Find(Id)) Record = &Staged->Record;
			if (!Record && Candidate) Record = Candidate->AfterUpdates.Find(Id);
			if (!Record && Candidate) Record = Candidate->CreatedRecords.Find(Id);
			if (!Record) Record = TransientRecords.Find(Id);
			FSceneObjectRecord StoredRecord;
			if (!Record)
			{
				const FInventoryDomainRecord* Stored = System->GetRecords().Find(GetDomain(), Id);
				if (Stored && !Stored->bDeleted)
				{
					if (!FSceneObjectRecordCodec::Decode(Stored->Bytes, StoredRecord, OutError)) return false;
					Record = &StoredRecord;
				}
			}
			if (Record)
				for (const FSceneObjectSupportContact& Contact : Record->Supports)
					if (Contact.Kind == ESceneObjectSupportKind::SceneObject) Stack.Add(Contact.ObjectId);
		}
	}
	if (!StagedTransient.IsEmpty()) PendingTransientSupports.Add(InTransactionId, MoveTemp(StagedTransient));
	return true;
}

void FSceneObjectInventoryDomainBridge::CompleteTerrainChanges(const FGuid& InTransactionId, bool bCommitted)
{
	TMap<FGuid, FTransientSupportUpdate> Staged;
	if (!PendingTransientSupports.RemoveAndCopyValue(InTransactionId, Staged) || !bCommitted) return;
	for (const auto& Entry : Staged)
	{
		if (!TransientRecords.Contains(Entry.Key)) continue;
		TransientRecords.Add(Entry.Key, Entry.Value.Record);
		if (TArray<uint8>* Suspended = SuspendedTransientRecords.Find(Entry.Key))
		{
			*Suspended = Entry.Value.Bytes;
		}
		IndexSupport(Entry.Value.Record);
	}
}

void FSceneObjectInventoryDomainBridge::BindLevelMotionGuard(ASceneObjectActor& InActor)
{
	if (InActor.IsExternallyPersisted()) return;
	const TWeakPtr<FSceneObjectInventoryDomainBridge> WeakBridge = AsShared();
	const TWeakObjectPtr<UInventoryModule> WeakInventory = Inventory;
	const TWeakObjectPtr<ASceneObjectActor> WeakActor = &InActor;
	InActor.CanAdvanceMotion = [WeakBridge, WeakInventory, WeakActor]()
	{
		const TSharedPtr<FSceneObjectInventoryDomainBridge> Bridge = WeakBridge.Pin();
		const UInventoryModule* System = WeakInventory.Get();
		const ASceneObjectActor* Actor = WeakActor.Get();
		const USceneObjectData* Data = Actor ? Actor->GetSceneObjectData() : nullptr;
		return Bridge && System && System->IsReady() && !System->IsArchiveFrozen() && Actor && Data &&
			Bridge->CanChangeMotion(ISceneActorInterface::Execute_GetActorID(Actor), *Data);
	};
	GuardedLevelActors.AddUnique(TWeakObjectPtr<ASceneObjectActor>(&InActor));
}

void FSceneObjectInventoryDomainBridge::ClearLevelMotionGuards()
{
	if (USceneModule* Module = Scene.Get()) Module->OnSceneActorRegistered.Remove(SceneActorRegisteredHandle);
	SceneActorRegisteredHandle.Reset();
	for (const TWeakObjectPtr<ASceneObjectActor>& Entry : GuardedLevelActors)
	{
		if (ASceneObjectActor* Actor = Entry.Get()) Actor->CanAdvanceMotion = nullptr;
	}
	GuardedLevelActors.Reset();
}

bool FSceneObjectInventoryDomainBridge::CanChangeMotion(const FGuid& InId, const USceneObjectData& InData) const
{
	TArray<FGuid> Children;
	SupportChildren.MultiFind(InId, Children);
	for (const FGuid& Child : Children)
	{
		const TArray<TPair<FGuid, FGuid>>* Supports = SupportByChild.Find(Child);
		if (!Supports) continue;
		for (const TPair<FGuid, FGuid>& Support : *Supports)
			if (Support.Key == InId && Support.Value.IsValid() && IsMovingSupportPart(InData, Support.Value)) return false;
	}
	return true;
}

void FSceneObjectInventoryDomainBridge::RemoveTransient(const FGuid& InId)
{
	SuspendedTransientRecords.Remove(InId);
	const bool bWasTransient = TransientRecords.Remove(InId) != 0;
	if (bWasTransient) RemoveSupportIndex(InId);
	TWeakObjectPtr<ASceneObjectActor> Actor;
	if (TransientActors.RemoveAndCopyValue(InId, Actor) && Actor.IsValid()) Actor->Destroy();
}

bool FSceneObjectInventoryDomainBridge::Prepare(const FGuid& InTransactionId, TConstArrayView<FInventoryDomainRedo> InChanges, FString& OutError)
{
	if (!Scene.IsValid() || Pending.Contains(InTransactionId)) { OutError = TEXT("SceneObject.PrepareUnavailable"); return false; }
	FPrepared Candidate;
	for (const FInventoryDomainRedo& Change : InChanges)
	{
		if (Change.Domain != GetDomain() || Candidate.Created.Contains(Change.EntityId) || Candidate.DormantCreated.Contains(Change.EntityId) || Candidate.Deleted.Contains(Change.EntityId) || Candidate.Updated.Contains(Change.EntityId))
		{
			OutError = TEXT("SceneObject.InvalidChange");
			DestroyPrepared(Candidate);
			return false;
		}
		if (Change.bDelete)
		{
			ASceneObjectActor* Actor = Actors.FindRef(Change.EntityId).Get();
			UInventoryModule* System = Inventory.Get();
			const FInventoryDomainRecord* Existing = System ? System->GetRecords().Find(GetDomain(), Change.EntityId) : nullptr;
			FSceneObjectRecord Before;
			if (!IsValid(Actor) || !Existing || Existing->bDeleted || Existing->Revision != Change.ExpectedRevision ||
				!FSceneObjectRecordCodec::Decode(Existing->Bytes, Before, OutError) || Before.Id != Change.EntityId || !SceneActorMatchesRecord(*Actor, Before))
			{
				OutError = TEXT("SceneObject.InvalidDeletion");
				DestroyPrepared(Candidate);
				return false;
			}
			Candidate.Deleted.Add(Change.EntityId, Actor);
			Candidate.BeforeDeletes.Add(Change.EntityId, MoveTemp(Before));
			continue;
		}
		if (Change.ExpectedRevision != 0)
		{
			UInventoryModule* System = Inventory.Get();
			const FInventoryDomainRecord* Existing = System ? System->GetRecords().Find(GetDomain(), Change.EntityId) : nullptr;
			ASceneObjectActor* Actor = Actors.FindRef(Change.EntityId).Get();
			FSceneObjectRecord Before;
			FSceneObjectRecord After;
			if (!Existing || Existing->bDeleted || Existing->Revision != Change.ExpectedRevision || !IsValid(Actor) ||
				!FSceneObjectRecordCodec::Decode(Existing->Bytes, Before, OutError) || !FSceneObjectRecordCodec::Decode(Change.AfterBytes, After, OutError) ||
				Before.Id != Change.EntityId || After.Id != Change.EntityId || Before.ActorClass != After.ActorClass ||
				!SceneActorMatchesRecord(*Actor, Before) || !USceneObjectData::ResolveAsset(After.ObjectData, Actor->GetSceneObjectData()))
			{
				OutError = TEXT("SceneObject.InvalidUpdate");
				DestroyPrepared(Candidate);
				return false;
			}
			Candidate.Updated.Add(Change.EntityId, Actor);
			Candidate.BeforeUpdates.Add(Change.EntityId, MoveTemp(Before));
			Candidate.AfterUpdates.Add(Change.EntityId, MoveTemp(After));
			continue;
		}
		FInventoryDomainRecord Record;
		Record.Key.Domain = Change.Domain;
		Record.Key.EntityId = Change.EntityId;
		Record.Bytes = Change.AfterBytes;
		FSceneObjectRecord Expected;
		if (!FSceneObjectRecordCodec::Decode(Record.Bytes, Expected, OutError) || Expected.Id != Change.EntityId)
		{
			OutError = TEXT("SceneObject.InvalidIdentity");
			DestroyPrepared(Candidate);
			return false;
		}
		if (const TArray<uint8>* Suspended = SuspendedTransientRecords.Find(Change.EntityId))
		{
			FSceneObjectRecord Before;
			TArray<uint8> Comparable;
			if (!FSceneObjectRecordCodec::Decode(*Suspended, Before, OutError)) return false;
			Before.Supports = Expected.Supports;
			if (!FSceneObjectRecordCodec::Encode(Before, Comparable, OutError) || Comparable != Record.Bytes || !ResidencyFilter || ResidencyFilter(Expected))
			{
				OutError = TEXT("SceneObject.SuspendedTransientChanged");
				DestroyPrepared(Candidate);
				return false;
			}
			Candidate.DormantCreated.Add(Change.EntityId);
			Candidate.CreatedRecords.Add(Change.EntityId, MoveTemp(Expected));
			continue;
		}
		ASceneObjectActor* Actor = TransientActors.FindRef(Change.EntityId).Get();
		if (Actor)
		{
			if (!SceneActorMatchesRecord(*Actor, Expected))
			{
				OutError = TEXT("SceneObject.TransientIdentityChanged");
				DestroyPrepared(Candidate);
				return false;
			}
			Actor->SetActorHiddenInGame(true);
			Actor->SetActorEnableCollision(false);
			Candidate.Adopted.Add(Change.EntityId);
		}
		else Actor = PrepareActor(Record, OutError);
		if (!Actor) { DestroyPrepared(Candidate); return false; }
		Candidate.Created.Add(Change.EntityId, Actor);
		Candidate.CreatedRecords.Add(Change.EntityId, MoveTemp(Expected));
	}
	Pending.Add(InTransactionId, MoveTemp(Candidate));
	return true;
}

bool FSceneObjectInventoryDomainBridge::ValidatePrepared(const FGuid& InTransactionId, FString& OutError) const
{
	const FPrepared* Candidate = Pending.Find(InTransactionId);
	if (!Scene.IsValid() || !Candidate) { OutError = TEXT("SceneObject.PreparedMissing"); return false; }
	for (const FGuid& Id : Candidate->DormantCreated)
	{
		const FSceneObjectRecord* Record = Candidate->CreatedRecords.Find(Id);
		if (!Record || !SuspendedTransientRecords.Contains(Id) || !ResidencyFilter || ResidencyFilter(*Record))
		{
			OutError = TEXT("SceneObject.SuspendedTransientChanged");
			return false;
		}
	}
	FCollisionObjectQueryParams Objects;
	Objects.AddObjectTypesToQuery(ECC_Pawn);
	Objects.AddObjectTypesToQuery(ECC_WorldDynamic);
	Objects.AddObjectTypesToQuery(ECC_WorldStatic);
	FCollisionQueryParams Query(SCENE_QUERY_STAT(SceneObjectPlacement), false);
	const UVoxelModule* Voxels = UVoxelModule::GetPtr(Scene->GetWorld());
	const TSharedPtr<FVoxelInventoryDomainBridge> VoxelBridge = Voxels ? Voxels->GetInventoryBridge() : nullptr;
	TArray<FSceneObjectCandidateSupport> CandidateSupports;
	TSet<FGuid> ReplacedActors;
	auto AddCandidateSupport = [&](const FSceneObjectRecord& Record)
	{
		ReplacedActors.Add(Record.Id);
		if (!Record.bCollisionEnabled || (ResidencyFilter && !ResidencyFilter(Record))) return true;
		const USceneObjectData* Data = USceneObjectData::ResolveAsset(Record.ObjectData);
		TArray<FSceneObjectCollisionBox> Boxes;
		if (!Data || !Data->GetPlacementCollisionBoxes(Record.Transform, Record.MotionAlpha, Record.State, Boxes)) return false;
		if (CandidateSupports.Num() + Boxes.Num() > FSceneObjectRecordCodec::MaximumSupportContacts) return false;
		for (const FSceneObjectCollisionBox& Box : Boxes) CandidateSupports.Add({Record.Id, Box, Data});
		return true;
	};
	for (const auto& Entry : Candidate->CreatedRecords) if (!AddCandidateSupport(Entry.Value))
	{ OutError = TEXT("SceneObject.CandidateSupportGeometryUnavailable"); return false; }
	for (const auto& Entry : Candidate->AfterUpdates) if (!AddCandidateSupport(Entry.Value))
	{ OutError = TEXT("SceneObject.CandidateSupportGeometryUnavailable"); return false; }
	for (const auto& Entry : Candidate->Deleted) ReplacedActors.Add(Entry.Key);
	auto QueryPlacement = [&](const USceneObjectData& Data, const FTransform& Transform, float Alpha,
		bool bVoxelGrid, TConstArrayView<uint8> State)
	{
		if (!bVoxelGrid || !VoxelBridge)
			return Data.QueryPlacement(*Scene->GetWorld(), Transform, Objects, Query, Alpha, bVoxelGrid, State);
		auto Gather = [&](const FBox& Bounds, FVoxelCustomSourceResults& Results, FString& Error)
		{
			return VoxelBridge->GatherPreparedCustomSources(InTransactionId, Bounds, Voxels->BlockSize(), Results, Error);
		};
		const FVoxelCustomSourceGather GatherRef(Gather);
		return Data.QueryPlacementWithBlockReader(*Scene->GetWorld(), Transform, Objects, Query, Alpha, State,
			[&](const FIntVector& Position, FVoxelBlockState& Block)
			{
				return VoxelBridge->ReadPreparedBlock(InTransactionId, Position, Block);
			}, &GatherRef, &OutError);
	};
	auto ValidateSupportGeometry = [&](const USceneObjectData& Data, const FSceneObjectRecord& Record, const AActor* Ignore)
	{
		const UVoxelSceneObjectData* PlacementData = Cast<UVoxelSceneObjectData>(&Data);
		if (!PlacementData) return true;
		FSceneObjectRecord Recalculated = Record;
		auto Read = [&](const FIntVector& Position, FVoxelBlockState& Block)
		{
			return VoxelBridge && VoxelBridge->ReadPreparedBlock(InTransactionId, Position, Block);
		};
		const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> ReadRef(Read);
		auto Gather = [&](const FBox& Bounds, FVoxelCustomSourceResults& Results, FString& Error)
		{
			return VoxelBridge && Voxels ? VoxelBridge->GatherPreparedCustomSources(InTransactionId, Bounds, Voxels->BlockSize(), Results, Error) : EVoxelCustomSourceQuery::Invalid;
		};
		const FVoxelCustomSourceGather GatherRef(Gather);
		const ESceneObjectSupportQuery Status = FSceneObjectSupportGeometry::CollectPlacement(*Scene->GetWorld(), *PlacementData,
			Recalculated, Ignore, Record.bVoxelGrid ? &ReadRef : nullptr, Record.bVoxelGrid ? &GatherRef : nullptr, OutError,
			CandidateSupports, &ReplacedActors);
		if (Status != ESceneObjectSupportQuery::Ready)
		{
			if (OutError.IsEmpty()) OutError = Status == ESceneObjectSupportQuery::NeedsData ? TEXT("SceneObject.SupportNeedsData") : TEXT("SceneObject.InvalidSupportGeometry");
			return false;
		}
		if (Recalculated.Supports.Num() != Record.Supports.Num()) { OutError = TEXT("SceneObject.SupportChanged"); return false; }
		for (const FSceneObjectSupportContact& Contact : Recalculated.Supports)
			if (!Record.Supports.Contains(Contact)) { OutError = TEXT("SceneObject.SupportChanged"); return false; }
		return true;
	};
	for (const auto& Entry : Candidate->Updated)
	{
		const FSceneObjectRecord* Before = Candidate->BeforeUpdates.Find(Entry.Key);
		const FSceneObjectRecord* After = Candidate->AfterUpdates.Find(Entry.Key);
		if (Before && After)
		{
			if (AActor* Actor = Entry.Value.Get()) Query.AddIgnoredActor(Actor);
		}
	}
	for (const auto& Entry : Candidate->Deleted) if (AActor* Actor = Entry.Value.Get()) Query.AddIgnoredActor(Actor);
	struct FPlacementCandidate { TArray<FSceneObjectCollisionBox> Boxes; };
	TArray<FPlacementCandidate> Placements;
	Placements.Reserve(Candidate->Created.Num() + Candidate->Updated.Num());
	for (const auto& Entry : Candidate->Created)
	{
		ASceneObjectActor* Actor = Entry.Value.Get();
		const USceneObjectData* Data = Actor ? Actor->GetSceneObjectData() : nullptr;
		const FSceneObjectRecord* Expected = Candidate->CreatedRecords.Find(Entry.Key);
		if (!Actor || !Data || !Expected || ISceneActorInterface::Execute_GetActorID(Actor) != Entry.Key ||
			Scene->GetSceneActor(Entry.Key.ToString(), nullptr, false) != Actor)
		{
			OutError = TEXT("SceneObject.PreparedActorLost");
			return false;
		}
		if (FSoftClassPath(Actor->GetClass()) != Expected->ActorClass || Data->GetPrimaryAssetId() != Expected->ObjectData ||
			!Actor->GetActorTransform().Equals(Expected->Transform, 0.001) || Actor->IsSceneObjectCollisionEnabled() != Expected->bCollisionEnabled ||
			Actor->IsSceneObjectActive() != Expected->bActive || Actor->IsSceneObjectLightVisible() != Expected->bLightVisible ||
			!Actor->IsHidden() || Actor->GetActorEnableCollision())
		{
			OutError = TEXT("SceneObject.PreparedActorChanged");
			return false;
		}
		const ESceneObjectPlacementOverlap PlacementResult = QueryPlacement(*Data, Actor->GetActorTransform(), Expected->MotionAlpha, Expected->bVoxelGrid, Expected->State);
		if (PlacementResult != ESceneObjectPlacementOverlap::Clear)
		{
			if (OutError.IsEmpty()) OutError = PlacementResult == ESceneObjectPlacementOverlap::NeedsData ? TEXT("SceneObject.PlacementNeedsData") : TEXT("SceneObject.PlacementObstructed");
			OutError = FString::Printf(TEXT("%s: %s at %s (yaw %.0f)"), *OutError, *Expected->ObjectData.ToString(),
				*Expected->VoxelAnchor.ToString(), Expected->Transform.Rotator().Yaw);
			return false;
		}
		if (!ValidateSupportGeometry(*Data, *Expected, Actor)) return false;
		FPlacementCandidate& Placement = Placements.AddDefaulted_GetRef();
		if (!Data->GetPlacementCollisionBoxes(Actor->GetActorTransform(), Expected->MotionAlpha, Expected->State, Placement.Boxes))
		{
			OutError = TEXT("SceneObject.CollisionUnavailable");
			return false;
		}
	}
	for (const auto& Entry : Candidate->Updated)
	{
		ASceneObjectActor* Actor = Entry.Value.Get();
		const FSceneObjectRecord* Before = Candidate->BeforeUpdates.Find(Entry.Key);
		const FSceneObjectRecord* After = Candidate->AfterUpdates.Find(Entry.Key);
		const USceneObjectData* Data = After ? USceneObjectData::ResolveAsset(After->ObjectData, Actor ? Actor->GetSceneObjectData() : nullptr) : nullptr;
		if (!Actor || !Before || !After || !Data || Actors.FindRef(Entry.Key) != Entry.Value || !SceneActorMatchesRecord(*Actor, *Before))
		{
			OutError = TEXT("SceneObject.ActorChanged");
			return false;
		}
		if (!ValidateSupportGeometry(*Data, *After, Actor)) return false;
		if (Before->Transform.Equals(After->Transform, 0.001) && Before->ObjectData == After->ObjectData &&
			Before->bCollisionEnabled == After->bCollisionEnabled && Before->bVoxelGrid == After->bVoxelGrid &&
			Before->Supports == After->Supports && !Data->HasPlacementCollisionChanged(Before->State, After->State))
		{
			continue;
		}
		const ESceneObjectPlacementOverlap PlacementResult = QueryPlacement(*Data, After->Transform, Actor->GetSceneObjectMotionAlpha(), After->bVoxelGrid, After->State);
		if (PlacementResult != ESceneObjectPlacementOverlap::Clear)
		{
			if (OutError.IsEmpty()) OutError = PlacementResult == ESceneObjectPlacementOverlap::NeedsData ? TEXT("SceneObject.PlacementNeedsData") : TEXT("SceneObject.PlacementObstructed");
			return false;
		}
		FPlacementCandidate& Placement = Placements.AddDefaulted_GetRef();
		if (!Data->GetPlacementCollisionBoxes(After->Transform, Actor->GetSceneObjectMotionAlpha(), After->State, Placement.Boxes))
		{
			OutError = TEXT("SceneObject.CollisionUnavailable");
			return false;
		}
	}
	for (int32 First = 0; First < Placements.Num(); ++First)
	{
		for (int32 Second = First + 1; Second < Placements.Num(); ++Second)
		{
			for (const FSceneObjectCollisionBox& FirstBox : Placements[First].Boxes)
			{
				for (const FSceneObjectCollisionBox& SecondBox : Placements[Second].Boxes)
				{
					if (FSceneObjectPlacement::QueryBoxes(FirstBox.Bounds, FirstBox.Transform, SecondBox.Bounds, SecondBox.Transform) != ESceneObjectPlacementOverlap::Clear)
					{
						OutError = TEXT("SceneObject.BatchPlacementObstructed");
						return false;
					}
				}
			}
		}
	}
	for (const auto& Entry : Candidate->Deleted)
	{
		ASceneObjectActor* Actor = Entry.Value.Get();
		const FSceneObjectRecord* Before = Candidate->BeforeDeletes.Find(Entry.Key);
		if (!Actor || !Before || Actors.FindRef(Entry.Key) != Entry.Value || !SceneActorMatchesRecord(*Actor, *Before))
		{
			OutError = TEXT("SceneObject.ActorChanged");
			return false;
		}
	}
	// 新增或变更的支撑关系必须指向存在的对象，且不能形成环。
	const UInventoryModule* System = Inventory.Get();
	if (!System)
	{
		OutError = TEXT("SceneObject.InventoryUnavailable");
		return false;
	}
	auto ValidateSupportChain = [&](const FSceneObjectRecord& InRecord)
	{
		TSet<FGuid> Path;
		TSet<FGuid> Finished;
		Path.Add(InRecord.Id);
		TFunction<bool(const FGuid&)> Visit = [&](const FGuid& SupportId)
		{
			if (Finished.Contains(SupportId)) return true;
			if (Path.Contains(SupportId) || Candidate->Deleted.Contains(SupportId))
			{
				OutError = TEXT("SceneObject.InvalidSupport");
				return false;
			}
			Path.Add(SupportId);
			const FSceneObjectRecord* Support = Candidate->CreatedRecords.Find(SupportId);
			if (!Support) Support = Candidate->AfterUpdates.Find(SupportId);
			if (!Support)
				if (const TMap<FGuid, FTransientSupportUpdate>* Updates = PendingTransientSupports.Find(InTransactionId))
					if (const FTransientSupportUpdate* Update = Updates->Find(SupportId)) Support = &Update->Record;
			FSceneObjectRecord StoredSupport;
			const TArray<FSceneObjectSupportContact>* Contacts = nullptr;
			if (!Support)
			{
				const FInventoryDomainRecord* Stored = System->GetRecords().Find(GetDomain(), SupportId);
				if (Stored && !Stored->bDeleted)
				{
					if (!FSceneObjectRecordCodec::Decode(Stored->Bytes, StoredSupport, OutError)) return false;
					if (StoredSupport.Id != SupportId)
					{
						OutError = TEXT("SceneObject.InvalidSupport");
						return false;
					}
					Support = &StoredSupport;
				}
				else if (!Stored && TransientRecords.Contains(SupportId)) Contacts = &TransientRecords.FindChecked(SupportId).Supports;
				else if (!Stored && Scene->GetSceneActor(SupportId.ToString(), nullptr, false))
				{
					Path.Remove(SupportId);
					Finished.Add(SupportId);
					return true;
				}
				else
				{
					OutError = TEXT("SceneObject.InvalidSupport");
					return false;
				}
			}
			if (Support) Contacts = &Support->Supports;
			for (const FSceneObjectSupportContact& Contact : *Contacts)
				if (Contact.Kind == ESceneObjectSupportKind::SceneObject && !Visit(Contact.ObjectId)) return false;
			Path.Remove(SupportId);
			Finished.Add(SupportId);
			return true;
		};
		for (const FSceneObjectSupportContact& Contact : InRecord.Supports)
			if (Contact.Kind == ESceneObjectSupportKind::SceneObject && !Visit(Contact.ObjectId)) return false;
		return true;
	};
	for (const auto& Entry : Candidate->CreatedRecords)
	{
		if (!ValidateSupportChain(Entry.Value)) return false;
	}
	for (const auto& Entry : Candidate->AfterUpdates)
	{
		const FSceneObjectRecord* Before = Candidate->BeforeUpdates.Find(Entry.Key);
		if (Before && Before->Supports != Entry.Value.Supports && !ValidateSupportChain(Entry.Value)) return false;
	}
	auto ValidateSupportPart = [&](const FSceneObjectRecord& ChildRecord, const FSceneObjectSupportContact& Child)
	{
		if (Child.Kind == ESceneObjectSupportKind::World)
		{
			FSoftObjectPath Path = Child.WorldComponent;
			UWorld* World = Scene->GetWorld();
			if (World->GetPackage()->HasAnyPackageFlags(PKG_PlayInEditor)) Path.FixupForPIE(World->GetPackage()->GetPIEInstanceID());
			UPrimitiveComponent* Component = Cast<UPrimitiveComponent>(Path.ResolveObject());
			if (!Component || Component->GetWorld() != World || Component->GetMobility() != EComponentMobility::Static ||
				Component->GetCollisionResponseToChannel(ECC_Visibility) != ECR_Block || !Child.bHasGeometry)
			{
				OutError = TEXT("SceneObject.WorldSupportUnavailable");
				return false;
			}
			const FVector Point = ChildRecord.Transform.TransformPosition(Child.LocalPoint);
			const FVector Normal = ChildRecord.Transform.TransformVectorNoScale(Child.LocalNormal / ChildRecord.Transform.GetScale3D()).GetSafeNormal();
			FHitResult Hit;
			FCollisionQueryParams SurfaceQuery(SCENE_QUERY_STAT(SceneObjectWorldSupport), false);
			if (!Component->LineTraceComponent(Hit, Point + Normal * 0.1, Point - Normal * 0.1, SurfaceQuery) ||
				FVector::DistSquared(Hit.ImpactPoint, Point) > FMath::Square(0.01) || FVector::DotProduct(Hit.ImpactNormal, Normal) < 0.999)
			{
				OutError = TEXT("SceneObject.WorldSupportChanged");
				return false;
			}
			return true;
		}
		if (Child.Kind != ESceneObjectSupportKind::SceneObject || !Child.PartId.IsValid()) return true;
		const ASceneObjectActor* Support = Scene->GetSceneActor<ASceneObjectActor>(Child.ObjectId.ToString(), false);
		const FSceneObjectRecord* SupportRecord = Candidate->AfterUpdates.Find(Child.ObjectId);
		if (!SupportRecord) SupportRecord = Candidate->CreatedRecords.Find(Child.ObjectId);
		FSceneObjectRecord StoredSupport;
		if (!SupportRecord)
		{
			const FInventoryDomainRecord* Stored = System->GetRecords().Find(GetDomain(), Child.ObjectId);
			if (Stored && !Stored->bDeleted)
			{
				if (!FSceneObjectRecordCodec::Decode(Stored->Bytes, StoredSupport, OutError)) return false;
				SupportRecord = &StoredSupport;
			}
		}
		const USceneObjectData* Data = SupportRecord ? USceneObjectData::ResolveAsset(SupportRecord->ObjectData) :
			Support ? Support->GetSceneObjectData() : nullptr;
		if (!Data || !Data->FindVisualPartById(Child.PartId))
		{
			OutError = TEXT("SceneObject.InvalidSupportPart");
			return false;
		}
		const float MotionAlpha = SupportRecord ? SupportRecord->MotionAlpha : Support->GetSceneObjectMotionAlpha();
		const bool bActive = SupportRecord ? SupportRecord->bActive : Support->IsSceneObjectActive();
		if (IsMovingSupportPart(*Data, Child.PartId) && !FMath::IsNearlyEqual(MotionAlpha, bActive ? 1.f : 0.f))
		{
			OutError = TEXT("SceneObject.SupportPartMoving");
			return false;
		}
		return true;
	};
	for (const auto& Entry : Candidate->CreatedRecords)
	{
		for (const FSceneObjectSupportContact& Contact : Entry.Value.Supports) if (!ValidateSupportPart(Entry.Value, Contact)) return false;
	}
	for (const auto& Entry : Candidate->AfterUpdates)
	{
		const FSceneObjectRecord* Before = Candidate->BeforeUpdates.Find(Entry.Key);
		if (Before && Before->Supports != Entry.Value.Supports)
			for (const FSceneObjectSupportContact& Contact : Entry.Value.Supports) if (!ValidateSupportPart(Entry.Value, Contact)) return false;
	}
	TMap<FGuid, const USceneObjectData*> ChangingPartSupports;
	for (const auto& Entry : Candidate->AfterUpdates)
	{
		const FSceneObjectRecord* Before = Candidate->BeforeUpdates.Find(Entry.Key);
		if (!Before || Before->bActive == Entry.Value.bActive) continue;
		const USceneObjectData* Data = USceneObjectData::ResolveAsset(Entry.Value.ObjectData);
		if (Data) ChangingPartSupports.Add(Entry.Key, Data);
	}
	if (!ChangingPartSupports.IsEmpty())
	{
		for (const auto& Entry : Candidate->CreatedRecords)
		{
			for (const FSceneObjectSupportContact& Contact : Entry.Value.Supports)
			{
				const USceneObjectData* const* Data = ChangingPartSupports.Find(Contact.ObjectId);
				if (Data && Contact.PartId.IsValid() && IsMovingSupportPart(**Data, Contact.PartId))
				{
					OutError = TEXT("SceneObject.SupportInUse");
					return false;
				}
			}
		}
		TArray<FInventoryDomainRecord> Records;
		System->GetRecords().Enumerate(GetDomain(), Records);
		for (const FInventoryDomainRecord& Stored : Records)
		{
			if (Stored.bDeleted || Candidate->Deleted.Contains(Stored.Key.EntityId)) continue;
			FSceneObjectRecord Current;
			if (!FSceneObjectRecordCodec::Decode(Stored.Bytes, Current, OutError)) return false;
			const FSceneObjectRecord* Child = Candidate->AfterUpdates.Find(Stored.Key.EntityId);
			if (!Child) Child = &Current;
			for (const FSceneObjectSupportContact& Contact : Child->Supports)
			{
				const USceneObjectData* const* Data = ChangingPartSupports.Find(Contact.ObjectId);
				if (Data && Contact.PartId.IsValid() && IsMovingSupportPart(**Data, Contact.PartId))
				{
					OutError = TEXT("SceneObject.SupportInUse");
					return false;
				}
			}
		}
		for (const auto& Entry : TransientRecords)
		{
			for (const FSceneObjectSupportContact& Contact : Entry.Value.Supports)
			{
				const USceneObjectData* const* Data = ChangingPartSupports.Find(Contact.ObjectId);
				if (Data && Contact.PartId.IsValid() && IsMovingSupportPart(**Data, Contact.PartId))
				{
					OutError = TEXT("SceneObject.SupportInUse");
					return false;
				}
			}
		}
	}
	TSet<FGuid> MovedSupports;
	for (const auto& Entry : Candidate->AfterUpdates)
	{
		const FSceneObjectRecord* Before = Candidate->BeforeUpdates.Find(Entry.Key);
		if (Before && !Before->Transform.Equals(Entry.Value.Transform, 0.001)) MovedSupports.Add(Entry.Key);
	}
	// 承托物被删除或移动时，事务必须同时处理依赖物。
	if (!Candidate->Deleted.IsEmpty() || !MovedSupports.IsEmpty())
	{
		TArray<FInventoryDomainRecord> Records;
		System->GetRecords().Enumerate(GetDomain(), Records);
		for (const FInventoryDomainRecord& Stored : Records)
		{
			if (Stored.bDeleted || Candidate->Deleted.Contains(Stored.Key.EntityId)) continue;
			FSceneObjectRecord Current;
			if (!FSceneObjectRecordCodec::Decode(Stored.Bytes, Current, OutError)) return false;
			const FSceneObjectRecord* After = Candidate->AfterUpdates.Find(Stored.Key.EntityId);
			if (!After) After = &Current;
			for (const FSceneObjectSupportContact& Contact : After->Supports)
			{
				if (Contact.Kind != ESceneObjectSupportKind::SceneObject) continue;
				if (Candidate->Deleted.Contains(Contact.ObjectId))
				{
					OutError = TEXT("SceneObject.SupportInUse");
					return false;
				}
				if (!MovedSupports.Contains(Contact.ObjectId)) continue;
				if (!Current.HasSupportObject(Contact.ObjectId))
				{
					OutError = TEXT("SceneObject.SupportInUse");
					return false;
				}
				const FSceneObjectRecord& SupportBefore = Candidate->BeforeUpdates.FindChecked(Contact.ObjectId);
				const FSceneObjectRecord& SupportAfter = Candidate->AfterUpdates.FindChecked(Contact.ObjectId);
				if (!Current.Transform.GetRelativeTransform(SupportBefore.Transform).Equals(
					After->Transform.GetRelativeTransform(SupportAfter.Transform), 0.001))
				{
					OutError = TEXT("SceneObject.SupportInUse");
					return false;
				}
			}
		}
		for (const auto& Entry : TransientRecords)
		{
			if (Candidate->CreatedRecords.Contains(Entry.Key) &&
				!Candidate->Adopted.Contains(Entry.Key) && !Candidate->DormantCreated.Contains(Entry.Key)) continue;
			const bool bAffected = Entry.Value.Supports.ContainsByPredicate([&](const FSceneObjectSupportContact& Contact)
			{
				return Contact.Kind == ESceneObjectSupportKind::SceneObject &&
					(Candidate->Deleted.Contains(Contact.ObjectId) || MovedSupports.Contains(Contact.ObjectId));
			});
			if (!bAffected) continue;
			if (Candidate->CreatedRecords.Contains(Entry.Key)) continue;
			const UVoxelSceneObjectData* Data = Cast<UVoxelSceneObjectData>(USceneObjectData::ResolveAsset(Entry.Value.ObjectData));
			if (!Data) { OutError = TEXT("SceneObject.SupportInUse"); return false; }
			FSceneObjectRecord Recalculated = Entry.Value;
			auto Read = [&](const FIntVector& Position, FVoxelBlockState& Block)
			{ return VoxelBridge && VoxelBridge->ReadPreparedBlock(InTransactionId, Position, Block); };
			const TFunctionRef<bool(const FIntVector&, FVoxelBlockState&)> ReadRef(Read);
			auto Gather = [&](const FBox& Bounds, FVoxelCustomSourceResults& Results, FString& Error)
			{ return VoxelBridge && Voxels ? VoxelBridge->GatherPreparedCustomSources(InTransactionId, Bounds, Voxels->BlockSize(), Results, Error) : EVoxelCustomSourceQuery::Invalid; };
			const FVoxelCustomSourceGather GatherRef(Gather);
			const AActor* Actor = Scene->GetSceneActor(Entry.Key.ToString(), nullptr, false);
			if (FSceneObjectSupportGeometry::CollectPlacement(*Scene->GetWorld(), *Data, Recalculated, Actor,
				Recalculated.bVoxelGrid ? &ReadRef : nullptr, Recalculated.bVoxelGrid ? &GatherRef : nullptr,
				OutError, CandidateSupports, &ReplacedActors) != ESceneObjectSupportQuery::Ready) return false;
			for (const FSceneObjectSupportContact& Contact : Recalculated.Supports)
				if (Contact.Kind == ESceneObjectSupportKind::SceneObject && Contact.ObjectId == Entry.Key)
				{ OutError = TEXT("SceneObject.SupportCycle"); return false; }
			FTransientSupportUpdate Update;
			if (!FSceneObjectRecordCodec::Encode(Recalculated, Update.Bytes, OutError)) return false;
			Update.Record = MoveTemp(Recalculated);
			PendingTransientSupports.FindOrAdd(InTransactionId).Add(Entry.Key, MoveTemp(Update));
		}
	}
	if (const TMap<FGuid, FTransientSupportUpdate>* Updates = PendingTransientSupports.Find(InTransactionId))
	{
		for (const auto& Entry : *Updates) if (!ValidateSupportChain(Entry.Value.Record)) return false;
		for (const auto& Entry : Candidate->CreatedRecords) if (!ValidateSupportChain(Entry.Value)) return false;
		for (const auto& Entry : Candidate->AfterUpdates) if (!ValidateSupportChain(Entry.Value)) return false;
	}
	return true;
}

void FSceneObjectInventoryDomainBridge::FinalizeCommitted(const FGuid& InTransactionId)
{
	CompleteTerrainChanges(InTransactionId, true);
}

bool FSceneObjectInventoryDomainBridge::ApplyCommitted(const FGuid& InTransactionId, const FInventoryDomainRedo& InRedo, FString& OutError)
{
	FPrepared* Candidate = Pending.Find(InTransactionId);
	if (!Candidate) { OutError = TEXT("SceneObject.PreparedMissing"); return false; }
	if (Candidate->DormantCreated.Contains(InRedo.EntityId))
	{
		SuspendedTransientRecords.Remove(InRedo.EntityId);
		TransientRecords.Remove(InRedo.EntityId);
		return true;
	}
	if (InRedo.bDelete)
	{
		ASceneObjectActor* Actor = Candidate->Deleted.FindRef(InRedo.EntityId).Get();
		if (!IsValid(Actor) || !Actor->Destroy()) { OutError = TEXT("SceneObject.DestroyFailed"); return false; }
		Actors.Remove(InRedo.EntityId);
		RemoveSupportIndex(InRedo.EntityId);
		return true;
	}
	if (const FSceneObjectRecord* After = Candidate->AfterUpdates.Find(InRedo.EntityId))
	{
		ASceneObjectActor* Actor = Candidate->Updated.FindRef(InRedo.EntityId).Get();
		USceneObjectData* Data = USceneObjectData::ResolveAsset(After->ObjectData, Actor ? Actor->GetSceneObjectData() : nullptr);
		if (!IsValid(Actor) || !Data || !Actor->SetActorTransform(After->Transform))
		{
			OutError = TEXT("SceneObject.UpdateFailed");
			return false;
		}
		if (Actor->GetSceneObjectData() != Data || Actor->IsSceneObjectCollisionEnabled() != After->bCollisionEnabled)
		{
			Actor->ConfigureSceneObject(Data, After->bCollisionEnabled);
		}
		Actor->bMotionVoxelGrid = After->bVoxelGrid;
		Actor->ApplySceneObjectPayload(After->State);
		Actor->RefreshSceneObjectState(After->bActive, After->bLightVisible);
		IndexSupport(*After);
		Actor->ForceNetUpdate();
		return true;
	}
	ASceneObjectActor* Actor = Candidate->Created.FindRef(InRedo.EntityId).Get();
	if (!IsValid(Actor)) { OutError = TEXT("SceneObject.PreparedActorLost"); return false; }
	if (Candidate->Adopted.Contains(InRedo.EntityId))
	{
		Actor->ApplySceneObjectPayload(Candidate->CreatedRecords.FindChecked(InRedo.EntityId).State);
		TransientActors.Remove(InRedo.EntityId);
		TransientRecords.Remove(InRedo.EntityId);
	}
	Actors.Add(InRedo.EntityId, Actor);
	IndexSupport(Candidate->CreatedRecords.FindChecked(InRedo.EntityId));
	return true;
}

bool FSceneObjectInventoryDomainBridge::Restore(const FInventoryDomainRecord& InRecord, FString& OutError)
{
	FSceneObjectRecord Record;
	return InRecord.Key.Domain == GetDomain() && (InRecord.bDeleted ||
		(FSceneObjectRecordCodec::Decode(InRecord.Bytes, Record, OutError) && Record.Id == InRecord.Key.EntityId));
}

bool FSceneObjectInventoryDomainBridge::FlushPersistentState(FString& OutError)
{
	if (ProjectStateFlusher && !ProjectStateFlusher(OutError)) return false;
	return FlushMotionState(OutError);
}

bool FSceneObjectInventoryDomainBridge::FlushMotionState(FString& OutError)
{
	if (!Scene.IsValid()) return true;
	UInventoryModule* System = Inventory.Get();
	if (!System || !Pending.IsEmpty())
	{
		OutError = TEXT("SceneObject.MotionSaveUnavailable");
		return false;
	}
	FInventoryBatchRequest Batch;
	for (const auto& Entry : Actors)
	{
		const ASceneObjectActor* Actor = Entry.Value.Get();
		const FInventoryDomainRecord* Stored = System->GetRecords().Find(GetDomain(), Entry.Key);
		FSceneObjectRecord Record;
		if (!Actor || !Stored || Stored->bDeleted || !FSceneObjectRecordCodec::Decode(Stored->Bytes, Record, OutError))
		{
			OutError = TEXT("SceneObject.MotionRecordUnavailable");
			return false;
		}
		if (FMath::IsNearlyEqual(Record.MotionAlpha, Actor->GetSceneObjectMotionAlpha())) continue;
		Record.MotionAlpha = Actor->GetSceneObjectMotionAlpha();
		FInventoryDomainRedo& Change = Batch.DomainChanges.AddDefaulted_GetRef();
		Change.Domain = GetDomain();
		Change.EntityId = Entry.Key;
		Change.ExpectedRevision = Stored->Revision;
		Change.TargetRevision = Stored->Revision + 1;
		if (!FSceneObjectRecordCodec::Encode(Record, Change.AfterBytes, OutError)) return false;
	}
	if (Batch.DomainChanges.IsEmpty()) return true;
	if (!System->ExecuteAuthorizedBatch(Batch, System->MakeServerAuthority(System->GetWorldId(), TEXT("SceneObject.Motion"))).IsSuccess())
	{
		OutError = TEXT("SceneObject.MotionCommitFailed");
		return false;
	}
	return true;
}

void FSceneObjectInventoryDomainBridge::Publish(const FGuid& InTransactionId)
{
	FPrepared Candidate;
	if (!Pending.RemoveAndCopyValue(InTransactionId, Candidate)) return;
	for (const auto& Entry : Candidate.Created)
	{
		if (ASceneObjectActor* Actor = Entry.Value.Get())
		{
			Actor->SetReplicates(true);
			Actor->RefreshSceneObjectState(Actor->IsSceneObjectActive(), Actor->IsSceneObjectLightVisible());
			Actor->SetActorEnableCollision(true);
			Actor->SetActorHiddenInGame(false);
			Actor->ForceNetUpdate();
		}
	}
}

void FSceneObjectInventoryDomainBridge::DestroyPrepared(FPrepared& InPrepared) const
{
	for (const auto& Entry : InPrepared.Created)
	{
		if (ASceneObjectActor* Actor = Entry.Value.Get())
		{
			if (InPrepared.Adopted.Contains(Entry.Key))
			{
				Actor->SetActorEnableCollision(true);
				Actor->SetActorHiddenInGame(false);
			}
			else Actor->Destroy();
		}
	}
}

void FSceneObjectInventoryDomainBridge::Cancel(const FGuid& InTransactionId)
{
	CompleteTerrainChanges(InTransactionId, false);
	FPrepared Candidate;
	if (Pending.RemoveAndCopyValue(InTransactionId, Candidate)) DestroyPrepared(Candidate);
}
