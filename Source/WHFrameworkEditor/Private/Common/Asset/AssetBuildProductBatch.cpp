#include "Common/Asset/AssetBuildProductBatch.h"

#include "Common/Asset/AssetBuildProductUpdate.h"
#include "Voxel/Authoring/VoxelAssetBuildMeshUpdate.h"
#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

bool FAssetBuildProductBatch::Capture(const FAssetBuildProductPlan& Plan, FString& OutError)
{
	if (bCaptured || bStarted)
	{
		OutError = TEXT("A build product batch cannot be captured twice.");
		return false;
	}
	if (!Plan.ResolveReferences(References, KeepAlive, OutError)) return false;
	bNativeModel = Plan.bNativeModel;
	TArray<TUniquePtr<FEntry>> Captured;
	for (const FAssetBuildProductReplacement& Replacement : Plan.Replacements)
	{
		if (Replacement.Kind != TEXT("Skeleton") && !FAssetBuildProductUpdate::Supports(Replacement.Kind, bNativeModel))
		{
			OutError = TEXT("The build requires a product update that this batch cannot yet handle: ") + Replacement.Kind.ToString();
			References.Reset();
			KeepAlive.Reset();
			return false;
		}
		UObject* Staged = Replacement.Staged.ResolveObject();
		UObject* Existing = Staged ? References.FindRef(Staged) : nullptr;
		if (!Existing || Existing->GetClass() != Staged->GetClass())
		{
			OutError = TEXT("A build product changed identity during snapshot capture.");
			References.Reset();
			KeepAlive.Reset();
			return false;
		}
		UObject* Backup = Replacement.Kind == TEXT("Skeleton") ? nullptr : DuplicateObject<UObject>(Existing, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), Existing->GetClass()));
		if (!Backup && Replacement.Kind != TEXT("Skeleton"))
		{
			OutError = TEXT("Cannot snapshot an existing build product: ") + Existing->GetPathName();
			References.Reset();
			KeepAlive.Reset();
			return false;
		}
		TUniquePtr<FEntry> Entry = MakeUnique<FEntry>();
		Entry->Source = Replacement.Source;
		Entry->Kind = Replacement.Kind;
		Entry->Existing.Reset(Existing);
		Entry->Staged.Reset(Staged);
		Entry->Backup.Reset(Backup);
		Captured.Add(MoveTemp(Entry));
	}
	for (const FVoxelAssetProduct& Product : Plan.NewProducts)
	{
		// Shared external assets are never mutated by the voxel builder. The
		// remaining kinds have no generated-product dependencies to remap.
		if (Product.PackageHash.IsEmpty() || Product.Kind == TEXT("Icon") || Product.Kind == TEXT("Skeleton") ||
			(!bNativeModel && Product.Kind == TEXT("Material"))) continue;
		UObject* Staged = Product.Asset.TryLoad();
		if (!Staged || !FAssetBuildProductUpdate::Supports(Product.Kind, bNativeModel) || References.Contains(Staged) || Staged->GetOutermost()->IsDirty())
		{
			OutError = TEXT("A new generated product is missing, dirty or cannot be rebound: ") + Product.Asset.ToString();
			References.Reset();
			KeepAlive.Reset();
			return false;
		}
		UObject* Backup = DuplicateObject<UObject>(Staged, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), Staged->GetClass()));
		if (!Backup)
		{
			OutError = TEXT("Cannot snapshot a new staged product before rebinding: ") + Staged->GetPathName();
			References.Reset();
			KeepAlive.Reset();
			return false;
		}
		TUniquePtr<FEntry> Entry = MakeUnique<FEntry>();
		Entry->Source = Product.Source;
		Entry->Kind = Product.Kind;
		Entry->Existing.Reset(Staged);
		Entry->Backup.Reset(Backup);
		Entry->bNew = true;
		Captured.Add(MoveTemp(Entry));
	}
	for (const TUniquePtr<FEntry>& Entry : Captured)
	{
		if (Entry->Kind != TEXT("Skeleton")) continue;
		const TUniquePtr<FEntry>* MeshEntry = Captured.FindByPredicate([&Entry](const TUniquePtr<FEntry>& Candidate)
		{
			return Candidate->Kind == TEXT("SkeletalMesh") && Candidate->Source == Entry->Source;
		});
		USkeleton* TargetSkeleton = Cast<USkeleton>(Entry->Existing.Get());
		USkeleton* StagedSkeleton = Cast<USkeleton>(Entry->Staged.Get());
		USkeletalMesh* StagedMesh = MeshEntry ? Cast<USkeletalMesh>((*MeshEntry)->bNew ? (*MeshEntry)->Existing.Get() : (*MeshEntry)->Staged.Get()) : nullptr;
		USkeletalMesh* OldMesh = MeshEntry && !(*MeshEntry)->bNew ? Cast<USkeletalMesh>((*MeshEntry)->Existing.Get()) : nullptr;
		if (!TargetSkeleton || !StagedSkeleton || !StagedMesh ||
			StagedMesh->GetSkeleton() != StagedSkeleton || (OldMesh && OldMesh->GetSkeleton() != TargetSkeleton))
		{
			OutError = TEXT("Skeleton and mesh products do not have consistent ownership.");
			References.Reset();
			KeepAlive.Reset();
			return false;
		}
		Entry->SkeletonSnapshot = MakeUnique<FVoxelAssetSkeletonSnapshot>();
		if (!Entry->SkeletonSnapshot->Capture(*TargetSkeleton, OutError))
		{
			References.Reset();
			KeepAlive.Reset();
			return false;
		}
		Entry->StagedMesh.Reset(StagedMesh);
	}
	auto DependencyOrder = [](FName Kind)
	{
		if (Kind == TEXT("Material")) return 0;
		if (Kind == TEXT("Skeleton")) return 1;
		if (Kind == TEXT("PhysicsAsset")) return 2;
		if (Kind == TEXT("StaticMesh") || Kind == TEXT("CombinedStaticMesh") || Kind == TEXT("PartMesh") || Kind == TEXT("SkeletalMesh")) return 3;
		if (Kind == TEXT("IKRig") || Kind == TEXT("RuntimeIKRig") || Kind == TEXT("RetargetWristIKRig")) return 4;
		if (Kind == TEXT("Retargeter")) return 5;
		if (Kind == TEXT("Animation")) return 6;
		return 8;
	};
	Captured.StableSort([&DependencyOrder](const TUniquePtr<FEntry>& A, const TUniquePtr<FEntry>& B)
	{
		return DependencyOrder(A->Kind) < DependencyOrder(B->Kind);
	});
	Entries = MoveTemp(Captured);
	bCaptured = true;
	OutError.Reset();
	return true;
}

bool FAssetBuildProductBatch::Apply(TFunctionRef<bool()> IsCancelled, FString& OutError, const TMap<FName, FName>& MontageSlotGroups)
{
	if (!IsInGameThread() || !bCaptured || bStarted)
	{
		OutError = TEXT("A build product batch can only be applied once on the game thread.");
		return false;
	}
	bStarted = true;
	for (const TUniquePtr<FEntry>& Entry : Entries)
	{
		if (IsCancelled())
		{
			OutError = TEXT("Build product update cancelled.");
			FString RestoreError;
			if (!Restore(RestoreError)) OutError += TEXT(" ") + RestoreError;
			return false;
		}
		// Mark before applying: an update can fail after changing its target.
		Entry->bNeedsRestore = true;
		const bool bApplied = Entry->bNew
			? FAssetBuildProductUpdate::RebindNew(Entry->Kind, *Entry->Existing.Get(), References, OutError, bNativeModel)
			: Entry->Kind == TEXT("Skeleton")
			? FAssetBuildProductUpdate::ApplySkeletonPose(*CastChecked<USkeleton>(Entry->Existing.Get()), *CastChecked<USkeleton>(Entry->Staged.Get()), *Entry->StagedMesh.Get(), OutError)
			: FAssetBuildProductUpdate::Apply(Entry->Kind, *Entry->Existing.Get(), *Entry->Staged.Get(), References, OutError, bNativeModel);
		if (bApplied && !Entry->bNew && Entry->Kind == TEXT("Skeleton"))
		{
			USkeleton* Skeleton = CastChecked<USkeleton>(Entry->Existing.Get());
			for (const auto& Slot : MontageSlotGroups)
			{
				Entry->PreviousSlotGroups.Add(Slot.Key, Skeleton->ContainsSlotName(Slot.Key) ? Skeleton->GetSlotGroupName(Slot.Key) : NAME_None);
				Skeleton->SetSlotGroupName(Slot.Key, Slot.Value);
			}
		}
		if (!bApplied)
		{
			const FString Failure = OutError;
			FString RestoreError;
			OutError = Failure;
			if (!Restore(RestoreError)) OutError += TEXT(" ") + RestoreError;
			return false;
		}
	}
	OutError.Reset();
	return true;
}

bool FAssetBuildProductBatch::Save(TFunctionRef<bool(UObject&, FString&)> SaveProduct, TFunctionRef<bool()> IsCancelled, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || !bCaptured || !bStarted)
	{
		OutError = TEXT("An applied build product batch is required on the game thread.");
		return false;
	}
	for (const TUniquePtr<FEntry>& Entry : Entries)
	{
		if (!Entry->bNeedsRestore)
		{
			OutError = TEXT("The product batch has already been restored or was not fully applied.");
			return false;
		}
	}
	for (const TUniquePtr<FEntry>& Entry : Entries)
	{
		if (IsCancelled())
		{
			OutError = TEXT("Build product saving cancelled.");
			return false;
		}
		if (!SaveProduct(*Entry->Existing.Get(), OutError))
		{
			if (OutError.IsEmpty()) OutError = TEXT("Could not save build product: ") + Entry->Existing->GetPathName();
			return false;
		}
	}
	return true;
}

bool FAssetBuildProductBatch::Restore(FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread())
	{
		OutError = TEXT("Build product restoration requires the game thread.");
		return false;
	}
	bool bRestored = true;
	const TMap<UObject*, UObject*> NoReferences;
	for (int32 Index = Entries.Num() - 1; Index >= 0; --Index)
	{
		FEntry& Entry = *Entries[Index];
		if (!Entry.bNeedsRestore) continue;
		FString Error;
		// UE's runtime slot lookup is not serialized in the skeleton snapshot.
		for (const auto& Slot : Entry.PreviousSlotGroups)
		{
			USkeleton* Skeleton = CastChecked<USkeleton>(Entry.Existing.Get());
			if (Slot.Value.IsNone()) Skeleton->RemoveSlotName(Slot.Key);
			else Skeleton->SetSlotGroupName(Slot.Key, Slot.Value);
		}
		const bool bEntryRestored = Entry.Kind == TEXT("Skeleton")
			? Entry.SkeletonSnapshot && Entry.SkeletonSnapshot->Restore(Error)
			: FAssetBuildProductUpdate::Apply(Entry.Kind, *Entry.Existing.Get(), *Entry.Backup.Get(), NoReferences, Error, bNativeModel);
		if (!bEntryRestored)
		{
			bRestored = false;
			OutError += TEXT(" Failed to restore ") + Entry.Existing->GetPathName() + TEXT(": ") + Error;
		}
		else
		{
			Entry.bNeedsRestore = false;
		}
	}
	return bRestored;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Engine/Texture2D.h"
#include "Misc/AutomationTest.h"
#include "ReferenceSkeleton.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetBuildProductBatchTest, "WHFramework.VoxelAsset.Build.ProductBatch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAssetBuildProductBatchTest::RunTest(const FString& Parameters)
{
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* OldPackage = CreatePackage(*(TEXT("/Game/VoxelBuildBatch/Old_") + Id));
	UPackage* NewPackage = CreatePackage(*(TEXT("/Game/VoxelBuildBatch/New_") + Id));
	TStrongObjectPtr<UTexture2D> Old(NewObject<UTexture2D>(OldPackage, TEXT("Icon"), RF_Public | RF_Standalone));
	TStrongObjectPtr<UTexture2D> New(NewObject<UTexture2D>(NewPackage, TEXT("Icon"), RF_Public | RF_Standalone));
	const uint8 OldPixel[] = {1, 2, 3, 255};
	const uint8 NewPixel[] = {4, 5, 6, 255};
	Old->PreEditChange(nullptr);
	Old->Source.Init(1, 1, 1, 1, TSF_BGRA8, OldPixel);
	Old->PostEditChange();
	New->PreEditChange(nullptr);
	New->Source.Init(1, 1, 1, 1, TSF_BGRA8, NewPixel);
	New->PostEditChange();
	OldPackage->SetDirtyFlag(false);
	NewPackage->SetDirtyFlag(false);
	FAssetBuildProductPlan Plan;
	FAssetBuildProductReplacement& Entry = Plan.Replacements.AddDefaulted_GetRef();
	Entry.Kind = TEXT("Icon");
	Entry.Staged = FSoftObjectPath(New.Get());
	Entry.Existing = FSoftObjectPath(Old.Get());
	FAssetBuildProductBatch Batch;
	FString Error;
	if (!TestTrue(TEXT("An existing product can be snapshotted"), Batch.Capture(Plan, Error))) return false;
	if (!TestTrue(TEXT("A staged product can update the existing object"), Batch.Apply([] { return false; }, Error))) return false;
	TArray64<uint8> Pixels;
	TestTrue(TEXT("The updated image can be read"), Old->Source.GetMipData(Pixels, 0));
	TestTrue(TEXT("The staged pixels were applied"), Pixels.Num() == sizeof(NewPixel) && FMemory::Memcmp(Pixels.GetData(), NewPixel, sizeof(NewPixel)) == 0);
	int32 SavedCount = 0;
	TestTrue(TEXT("Applied products can be visited for saving"), Batch.Save([&SavedCount, &Old](UObject& Object, FString& SaveError)
	{
		++SavedCount;
		return &Object == Old.Get();
	}, [] { return false; }, Error));
	TestEqual(TEXT("The existing product is saved once"), SavedCount, 1);
	TestFalse(TEXT("Save cancellation is reported"), Batch.Save([](UObject&, FString&) { return true; }, [] { return true; }, Error));
	if (!TestTrue(TEXT("The applied product can be restored"), Batch.Restore(Error))) return false;
	Pixels.Reset();
	TestTrue(TEXT("The restored image can be read"), Old->Source.GetMipData(Pixels, 0));
	TestTrue(TEXT("The original pixels were restored"), Pixels.Num() == sizeof(OldPixel) && FMemory::Memcmp(Pixels.GetData(), OldPixel, sizeof(OldPixel)) == 0);
	TestFalse(TEXT("A completed batch cannot be applied twice"), Batch.Apply([] { return false; }, Error));
	TestFalse(TEXT("A restored batch cannot be saved"), Batch.Save([](UObject&, FString&) { return true; }, [] { return false; }, Error));
	OldPackage->SetDirtyFlag(false);
	NewPackage->SetDirtyFlag(false);
	UPackage* SecondOldPackage = CreatePackage(*(TEXT("/Game/VoxelBuildBatch/Old2_") + Id));
	UPackage* SecondNewPackage = CreatePackage(*(TEXT("/Game/VoxelBuildBatch/New2_") + Id));
	TStrongObjectPtr<UTexture2D> SecondOld(NewObject<UTexture2D>(SecondOldPackage, TEXT("Icon"), RF_Public | RF_Standalone));
	TStrongObjectPtr<UTexture2D> SecondNew(NewObject<UTexture2D>(SecondNewPackage, TEXT("Icon"), RF_Public | RF_Standalone));
	SecondOld->PreEditChange(nullptr);
	SecondOld->Source.Init(1, 1, 1, 1, TSF_BGRA8, OldPixel);
	SecondOld->PostEditChange();
	SecondNew->PreEditChange(nullptr);
	SecondNew->Source.Init(1, 1, 1, 1, TSF_BGRA8, NewPixel);
	SecondNew->PostEditChange();
	SecondOldPackage->SetDirtyFlag(false);
	SecondNewPackage->SetDirtyFlag(false);
	FAssetBuildProductReplacement& Second = Plan.Replacements.AddDefaulted_GetRef();
	Second.Kind = TEXT("Icon");
	Second.Staged = FSoftObjectPath(SecondNew.Get());
	Second.Existing = FSoftObjectPath(SecondOld.Get());
	FAssetBuildProductBatch CancelledBatch;
	if (!TestTrue(TEXT("A two-product batch can be snapshotted"), CancelledBatch.Capture(Plan, Error))) return false;
	int32 CancellationChecks = 0;
	TestFalse(TEXT("Cancellation between products stops the batch"), CancelledBatch.Apply([&CancellationChecks] { return ++CancellationChecks == 2; }, Error));
	Pixels.Reset();
	TestTrue(TEXT("The first product remains readable after cancellation"), Old->Source.GetMipData(Pixels, 0));
	TestTrue(TEXT("Cancellation restores the previously updated product"), Pixels.Num() == sizeof(OldPixel) && FMemory::Memcmp(Pixels.GetData(), OldPixel, sizeof(OldPixel)) == 0);
	OldPackage->SetDirtyFlag(false);
	SecondOldPackage->SetDirtyFlag(false);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetBuildSkeletonPlanTest, "WHFramework.VoxelAsset.Build.SkeletonPlan", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetBuildSkeletonPlanTest::RunTest(const FString& Parameters)
{
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* OldSkeletonPackage = CreatePackage(*(TEXT("/Game/VoxelBuildBatch/SkeletonOld_") + Id));
	UPackage* NewSkeletonPackage = CreatePackage(*(TEXT("/Game/VoxelBuildBatch/SkeletonNew_") + Id));
	UPackage* OldMeshPackage = CreatePackage(*(TEXT("/Game/VoxelBuildBatch/MeshOld_") + Id));
	UPackage* NewMeshPackage = CreatePackage(*(TEXT("/Game/VoxelBuildBatch/MeshNew_") + Id));
	USkeletalMesh* Template = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestTrue(TEXT("A complete skeletal mesh fixture is available"), Template && Template->GetSkeleton() && Template->GetRefSkeleton().GetRawBoneNum() > 0)) return false;
	TStrongObjectPtr<USkeleton> OldSkeleton(DuplicateObject<USkeleton>(Template->GetSkeleton(), OldSkeletonPackage, TEXT("Skeleton")));
	TStrongObjectPtr<USkeleton> NewSkeleton(DuplicateObject<USkeleton>(Template->GetSkeleton(), NewSkeletonPackage, TEXT("Skeleton")));
	TStrongObjectPtr<USkeletalMesh> OldMesh(DuplicateObject<USkeletalMesh>(Template, OldMeshPackage, TEXT("Mesh")));
	TStrongObjectPtr<USkeletalMesh> NewMesh(DuplicateObject<USkeletalMesh>(Template, NewMeshPackage, TEXT("Mesh")));
	if (!TestTrue(TEXT("The skeletal fixtures can be duplicated"), OldSkeleton.IsValid() && NewSkeleton.IsValid() && OldMesh.IsValid() && NewMesh.IsValid())) return false;
	FReferenceSkeleton OldReference = OldMesh->GetRefSkeleton();
	OldMesh->SetSkeleton(OldSkeleton.Get());
	FReferenceSkeleton NewReference = NewMesh->GetRefSkeleton();
	{
		FReferenceSkeletonModifier Modifier(NewReference, NewSkeleton.Get());
		Modifier.Add(FMeshBoneInfo(TEXT("VoxelTestNewBone"), TEXT("VoxelTestNewBone"), 0), FTransform::Identity);
	}
	NewMesh->SetRefSkeleton(NewReference);
	if (!TestTrue(TEXT("The staged skeleton can be initialized"), NewSkeleton->RecreateBoneTree(NewMesh.Get()))) return false;
	NewMesh->SetSkeleton(NewSkeleton.Get());
	{
		FReferenceSkeletonModifier Modifier(OldReference, OldSkeleton.Get());
		Modifier.UpdateRefPoseTransform(0, FTransform(FVector(0, 0, 2)));
	}
	OldMesh->SetRefSkeleton(OldReference);
	for (UPackage* Package : {OldSkeletonPackage, NewSkeletonPackage, OldMeshPackage, NewMeshPackage}) Package->SetDirtyFlag(false);
	const FGuid SourceId = FGuid::NewGuid();
	FAssetBuildProductPlan Plan;
	FAssetBuildProductReplacement& Skeleton = Plan.Replacements.AddDefaulted_GetRef();
	Skeleton.Source = SourceId;
	Skeleton.Kind = TEXT("Skeleton");
	Skeleton.Existing = FSoftObjectPath(OldSkeleton.Get());
	Skeleton.Staged = FSoftObjectPath(NewSkeleton.Get());
	FAssetBuildProductReplacement& Mesh = Plan.Replacements.AddDefaulted_GetRef();
	Mesh.Source = SourceId;
	Mesh.Kind = TEXT("SkeletalMesh");
	Mesh.Existing = FSoftObjectPath(OldMesh.Get());
	Mesh.Staged = FSoftObjectPath(NewMesh.Get());
	FString Error;
	FAssetBuildProductBatch ExistingMeshBatch;
	TestTrue(TEXT("Different old poses and a changed hierarchy can be captured"), ExistingMeshBatch.Capture(Plan, Error));
	Plan.Replacements.Pop();
	FVoxelAssetProduct& AddedMesh = Plan.NewProducts.AddDefaulted_GetRef();
	AddedMesh.Source = SourceId;
	AddedMesh.Kind = TEXT("SkeletalMesh");
	AddedMesh.Asset = FSoftObjectPath(NewMesh.Get());
	AddedMesh.PackageHash = TEXT("generated");
	FAssetBuildProductBatch NewMeshBatch;
	TestTrue(TEXT("An existing skeleton can be paired with a new mesh"), NewMeshBatch.Capture(Plan, Error));
	const FName Slot(TEXT("TestUpperBody"));
	const TMap<FName, FName> Slots{{Slot, FName(TEXT("TestGroup"))}};
	if (!TestTrue(TEXT("Apply authored slots to the retained skeleton"), NewMeshBatch.Apply([] { return false; }, Error, Slots))) return false;
	TestTrue(TEXT("The retained skeleton contains the new slot"), OldSkeleton->ContainsSlotName(Slot));
	TestEqual(TEXT("The authored group is preserved"), OldSkeleton->GetSlotGroupName(Slot), FName(TEXT("TestGroup")));
	TestTrue(TEXT("Rollback restores the original skeleton"), NewMeshBatch.Restore(Error));
	TestFalse(TEXT("Rollback removes the new runtime slot mapping"), OldSkeleton->ContainsSlotName(Slot));
	return true;
}
#endif
