#include "Common/Asset/AssetBuildCleanup.h"

#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimSequenceBase.h"
#include "Animation/SkeletalMeshActor.h"
#include "Asset/Creator/AssetBuildFiles.h"
#include "AssetDeleteModel.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Common/Asset/AssetBuild.h"
#include "Common/Asset/AssetBuildFileBackup.h"
#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Editor.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Rig/IKRigDefinition.h"
#include "RigEditor/IKRigController.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace
{
	bool HasAnyPackageFile(const FString& InAssetFilename)
	{
		if (IFileManager::Get().FileExists(*InAssetFilename)) return true;
		for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")})
		{
			if (IFileManager::Get().FileExists(*FPaths::ChangeExtension(InAssetFilename, Extension))) return true;
		}
		return false;
	}

	FString RetiredCleanupJournal(const FString& Directory, const FGuid& Id)
	{
		return FPaths::ProjectSavedDir() / FPaths::GetCleanFilename(FPaths::GetPath(Directory)) / Id.ToString(EGuidFormats::Digits) / TEXT("RetiredCleanup.json");
	}

	bool WriteRetiredCleanupJournal(const UObject& Source, const FVoxelAssetBuild& Build, const FString& Directory, const FGuid& Id, FString& OutError)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("state"), TEXT("Pending"));
		Root->SetStringField(TEXT("source"), Source.GetPathName());
		Root->SetStringField(TEXT("sourceId"), Id.ToString(EGuidFormats::Digits));
		Root->SetStringField(TEXT("buildId"), Build.Id.ToString(EGuidFormats::Digits));
		Root->SetStringField(TEXT("sourceHash"), Build.SourceHash);
		TArray<TSharedPtr<FJsonValue>> Products;
		for (const FVoxelAssetProduct& Product : Build.RetiredProducts)
		{
			TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("sourceId"), Product.Source.ToString(EGuidFormats::Digits));
			Entry->SetStringField(TEXT("kind"), Product.Kind.ToString());
			Entry->SetStringField(TEXT("sourceName"), Product.SourceName.ToString());
			Entry->SetBoolField(TEXT("stagedReplacement"), Product.bStagedReplacement);
			Entry->SetStringField(TEXT("asset"), Product.Asset.ToString());
			Entry->SetStringField(TEXT("hash"), Product.PackageHash);
			Products.Add(MakeShared<FJsonValueObject>(Entry));
		}
		Root->SetArrayField(TEXT("products"), Products);
		FString Json;
		if (!FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Json)))
		{
			OutError = TEXT("Could not encode the retired-product recovery journal.");
			return false;
		}
		return FVoxelEditorAssetIO::SaveTextAtomically(Json, RetiredCleanupJournal(Directory, Id), OutError);
	}

	bool RecoverRetiredCleanupJournal(UObject& Source, FVoxelAssetBuild& Build, const FString& Directory, const FGuid& Id, FString& OutError)
	{
		const FString Filename = RetiredCleanupJournal(Directory, Id);
		if (!IFileManager::Get().FileExists(*Filename)) return true;
		FString Json, State, Owner, SourceId, BuildId, SourceHash;
		TSharedPtr<FJsonObject> Root;
		const TArray<TSharedPtr<FJsonValue>>* Products = nullptr;
		const int64 Size = IFileManager::Get().FileSize(*Filename);
		if (Size <= 0 || Size > 16 * 1024 * 1024 || !FFileHelper::LoadFileToString(Json, *Filename) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid() ||
			!Root->TryGetStringField(TEXT("state"), State) || State != TEXT("Pending") ||
			!Root->TryGetStringField(TEXT("source"), Owner) || Owner != Source.GetPathName() ||
			!Root->TryGetStringField(TEXT("sourceId"), SourceId) || SourceId != Id.ToString(EGuidFormats::Digits) ||
			!Root->TryGetStringField(TEXT("buildId"), BuildId) || BuildId != Build.Id.ToString(EGuidFormats::Digits) ||
			!Root->TryGetStringField(TEXT("sourceHash"), SourceHash) || SourceHash != Build.SourceHash ||
			!Root->TryGetArrayField(TEXT("products"), Products))
		{
			OutError = TEXT("Retired-product recovery journal is invalid or belongs to a different build: ") + Filename;
			return false;
		}
		TArray<FVoxelAssetProduct> Restored = Build.RetiredProducts;
		for (const TSharedPtr<FJsonValue>& Value : *Products)
		{
			const TSharedPtr<FJsonObject> Entry = Value.IsValid() ? Value->AsObject() : nullptr;
			FString ProductSourceId, Kind, Asset, Hash, SourceName;
			FVoxelAssetProduct Product;
			if (!Entry || !Entry->TryGetStringField(TEXT("sourceId"), ProductSourceId) || !FGuid::ParseExact(ProductSourceId, EGuidFormats::Digits, Product.Source) ||
				!Entry->TryGetStringField(TEXT("kind"), Kind) || !Entry->TryGetStringField(TEXT("asset"), Asset) ||
				!Entry->TryGetStringField(TEXT("hash"), Hash))
			{
				OutError = TEXT("Retired-product recovery journal contains an invalid product: ") + Filename;
				return false;
			}
			Product.Kind = FName(*Kind);
			const bool bHasSourceName = Entry->TryGetStringField(TEXT("sourceName"), SourceName);
			Product.SourceName = FName(*SourceName);
			const bool bHasStagedReplacement = Entry->TryGetBoolField(TEXT("stagedReplacement"), Product.bStagedReplacement);
			Product.Asset = FSoftObjectPath(Asset);
			Product.PackageHash = Hash;
			const FVoxelAssetProduct* Existing = Restored.FindByPredicate([&](const FVoxelAssetProduct& Item) { return Item.Asset == Product.Asset; });
			if (Existing && (Existing->Source != Product.Source || Existing->Kind != Product.Kind || Existing->PackageHash != Product.PackageHash ||
				(bHasSourceName && Existing->SourceName != Product.SourceName) ||
				(bHasStagedReplacement && Existing->bStagedReplacement != Product.bStagedReplacement)))
			{
				OutError = TEXT("Retired-product recovery conflicts with the current manifest: ") + Asset;
				return false;
			}
			if (!Existing) Restored.Add(MoveTemp(Product));
		}
		if (Restored.Num() != Build.RetiredProducts.Num())
		{
			const TArray<FVoxelAssetProduct> Original = Build.RetiredProducts;
			Source.Modify();
			Build.RetiredProducts = MoveTemp(Restored);
			Source.MarkPackageDirty();
			if (!FAssetBuildFiles::Save(&Source, OutError))
			{
				Build.RetiredProducts = Original;
				Source.MarkPackageDirty();
				return false;
			}
		}
		if (!IFileManager::Get().Delete(*Filename, false, false, true))
		{
			OutError = TEXT("Could not remove the recovered retired-product journal: ") + Filename;
			return false;
		}
		return true;
	}
}

bool FAssetBuildCleanup::Recover(UObject& Source, FVoxelAssetBuild& Build, const FString& Directory, const FGuid& Id, FString& OutError)
{
	OutError.Reset();
	if (!IFileManager::Get().FileExists(*RetiredCleanupJournal(Directory, Id))) return true;
	if (!IsInGameThread() || Directory.IsEmpty() || !Id.IsValid() || Source.GetOutermost()->IsDirty())
	{
		OutError = TEXT("A clean source with a valid identity is required for retired-product recovery.");
		return false;
	}
	return RecoverRetiredCleanupJournal(Source, Build, Directory, Id, OutError);
}

bool FAssetBuildCleanup::Cleanup(UObject& Source, FVoxelAssetBuild& Build, const FString& Directory, const FGuid& Id, const FString& LegacyDirectory, FString& OutWarning)
{
	OutWarning.Reset();
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	const bool bEmptyBuild = !Build.Id.IsValid() && Build.Products.IsEmpty() && Build.RetiredProducts.IsEmpty();
	if (!IsInGameThread() || !GEditor || GEditor->PlayWorld || !Id.IsValid() || (!bEmptyBuild && !Build.IsSavedFor(Id)) ||
		Source.GetOutermost()->IsDirty() || Registry.IsLoadingAssets() ||
		!FPaths::GetCleanFilename(Directory).Equals(Id.ToString(EGuidFormats::Digits), ESearchCase::IgnoreCase))
	{
		OutWarning = TEXT("Could not inspect build products: the source, managed directory or asset registry is not ready.");
		return false;
	}
	if (!Recover(Source, Build, Directory, Id, OutWarning)) return false;
	TSet<FName> KnownPackages;
	for (const FVoxelAssetProduct& Product : Build.Products) KnownPackages.Add(Product.Asset.GetLongPackageFName());
	for (const FVoxelAssetProduct& Product : Build.RetiredProducts) KnownPackages.Add(Product.Asset.GetLongPackageFName());
	TMap<FName, FVoxelAssetProduct> Candidates;
	TSet<FSoftObjectPath> Missing;
	TArray<FString> Files;
	TArray<FString> RemainingReasons;
	for (const FVoxelAssetProduct& Product : Build.RetiredProducts)
	{
		const FString Package = Product.Asset.GetLongPackageName();
		FGuid ProductId;
		FString Filename;
		if (Build.Products.ContainsByPredicate([&Product](const FVoxelAssetProduct& Active) { return Active.Asset == Product.Asset; }))
		{
			RemainingReasons.Add(Product.Asset.ToString() + TEXT(": still present in the current build"));
			continue;
		}
		if (Product.PackageHash.IsEmpty() || !Product.Asset.GetSubPathString().IsEmpty() || ((FPaths::GetPath(Package) != Directory ||
			!FGuid::ParseExact(FPackageName::GetLongPackageAssetName(Package), EGuidFormats::Digits, ProductId) || !ProductId.IsValid()) &&
			(LegacyDirectory.IsEmpty() || !Package.StartsWith(LegacyDirectory + TEXT("/")))) ||
			Product.Asset.GetAssetName() != FPackageName::GetLongPackageAssetName(Package) ||
			!FPackageName::TryConvertLongPackageNameToFilename(Package, Filename, FPackageName::GetAssetPackageExtension()))
		{
			RemainingReasons.Add(Product.Asset.ToString() + TEXT(": invalid managed build identity"));
			continue;
		}
		if (!FPackageName::DoesPackageExist(Package) && !HasAnyPackageFile(Filename) && !FindPackage(nullptr, *Package))
		{
			Missing.Add(Product.Asset);
			continue;
		}
		if (Product.PackageHash != FAssetBuildFiles::PackageHash(Package))
		{
			RemainingReasons.Add(Product.Asset.ToString() + TEXT(": package changed or cannot be read"));
			continue;
		}
		Candidates.Add(FName(*Package), Product);
		Files.Add(Filename);
	}
	FString DirectoryFilename;
	if (!FPackageName::TryConvertLongPackageNameToFilename(Directory, DirectoryFilename))
	{
		OutWarning = TEXT("Could not resolve the managed build directory: ") + Directory;
		return false;
	}
	TArray<FString> ProductFilenames;
	IFileManager::Get().FindFiles(ProductFilenames, *(DirectoryFilename / TEXT("*.uasset")), true, false);
	for (const FString& Filename : ProductFilenames)
	{
		const FString Name = FPaths::GetBaseFilename(Filename);
		const FString Package = Directory / Name;
		const FName PackageName(*Package);
		FGuid ProductId;
		if (KnownPackages.Contains(PackageName) || !FGuid::ParseExact(Name, EGuidFormats::Digits, ProductId) || !ProductId.IsValid()) continue;
		RemainingReasons.Add(Package + TEXT(": no current or retired build ownership record"));
	}
	FString SourceFile;
	if (FPackageName::TryConvertLongPackageNameToFilename(Source.GetOutermost()->GetName(), SourceFile, FPackageName::GetAssetPackageExtension())) Files.Add(SourceFile);
	Registry.ScanModifiedAssetFiles(Files);
	bool bChanged;
	do
	{
		bChanged = false;
		for (auto It = Candidates.CreateIterator(); It; ++It)
		{
			TArray<FAssetData> Assets;
			TArray<FName> Referencers;
			Registry.GetReferencers(It.Key(), Referencers);
			if (!Registry.GetAssetsByPackageName(It.Key(), Assets) || Assets.IsEmpty() || Referencers.ContainsByPredicate([&](FName Name)
			{
				return Name != Source.GetOutermost()->GetFName() && !Candidates.Contains(Name);
			}))
			{
				RemainingReasons.Add(It.Key().ToString() + TEXT(": referenced or absent from the asset registry"));
				It.RemoveCurrent();
				bChanged = true;
			}
		}
	} while (bChanged);
	if (Candidates.IsEmpty() && Missing.IsEmpty())
	{
		if (RemainingReasons.IsEmpty()) return true;
		OutWarning = TEXT("Build products were retained:\n") + FString::Join(RemainingReasons, TEXT("\n"));
		return false;
	}
	const TArray<FVoxelAssetProduct> Original = Build.RetiredProducts;
	if (!WriteRetiredCleanupJournal(Source, Build, Directory, Id, OutWarning)) return false;
	Source.Modify();
	Build.RetiredProducts.RemoveAll([&](const FVoxelAssetProduct& Product)
	{
		return Missing.Contains(Product.Asset) || Candidates.Contains(FName(*Product.Asset.GetLongPackageName()));
	});
	Source.MarkPackageDirty();
	FString Error;
	if (!FAssetBuildFiles::Save(&Source, Error))
	{
		Build.RetiredProducts = Original;
		Source.MarkPackageDirty();
		OutWarning = TEXT("Could not save retired-product cleanup: ") + Error;
		return false;
	}
	Registry.ScanModifiedAssetFiles({SourceFile});
	if (Candidates.IsEmpty())
	{
		if (!IFileManager::Get().Delete(*RetiredCleanupJournal(Directory, Id), false, false, true))
		{
			OutWarning = TEXT("Could not remove the completed retired-product journal.");
			return false;
		}
		if (RemainingReasons.IsEmpty()) return true;
		OutWarning = TEXT("Build products were retained:\n") + FString::Join(RemainingReasons, TEXT("\n"));
		return false;
	}
	// References from the source may have been more than just manifest entries.
	// Keep any live input and its dependencies before passing the batch to UE.
	TSet<FName> DeletablePackages;
	for (const auto& Entry : Candidates) DeletablePackages.Add(Entry.Key);
	do
	{
		bChanged = false;
		for (auto It = DeletablePackages.CreateIterator(); It; ++It)
		{
			TArray<FName> Referencers;
			Registry.GetReferencers(*It, Referencers);
			if (Referencers.ContainsByPredicate([&](FName Name) { return !DeletablePackages.Contains(Name); }))
			{
				It.RemoveCurrent();
				bChanged = true;
			}
		}
	} while (bChanged);
	// Runtime IK can hold a mesh through its transient skeleton cache.
	// Keep those links in the same deletion group as the saved dependencies.
	TMultiMap<FName, FName> MemoryLinks;
	for (FName Package : DeletablePackages)
	{
		UObject* Asset = Candidates.FindChecked(Package).Asset.ResolveObject();
		if (!Asset) continue;
		TArray<UObject*> Objects;
		GetObjectsWithOuter(Asset, Objects, EGetObjectsFlags::IncludeNestedObjects);
		Objects.Add(Asset);
		TArray<UObject*> References;
		FReferenceFinder Finder(References, nullptr, false, true);
		for (UObject* Object : Objects) Finder.FindReferences(Object);
		for (const UObject* Reference : References)
		{
			const FName Dependency = Reference->GetOutermost()->GetFName();
			if (Dependency != Package && DeletablePackages.Contains(Dependency))
			{
				MemoryLinks.AddUnique(Package, Dependency);
				MemoryLinks.AddUnique(Dependency, Package);
			}
		}
	}
	TSet<FName> RemainingPackages = DeletablePackages;
	TMap<FSoftObjectPath, FString> RetentionReasons;
	while (!RemainingPackages.IsEmpty())
	{
		// Keep each connected set together for dependency checks and avoid
		// loading every historical generation of a large mesh at once.
		const FName First = *RemainingPackages.CreateConstIterator();
		RemainingPackages.Remove(First);
		TArray<FName> Group{First};
		for (int32 Index = 0; Index < Group.Num(); ++Index)
		{
			TArray<FName> Neighbors;
			Registry.GetReferencers(Group[Index], Neighbors);
			TArray<FName> Dependencies;
			Registry.GetDependencies(Group[Index], Dependencies);
			Neighbors.Append(Dependencies);
			MemoryLinks.MultiFind(Group[Index], Neighbors, false);
			for (FName Neighbor : Neighbors)
			{
				if (RemainingPackages.Remove(Neighbor) > 0) Group.Add(Neighbor);
			}
		}
		TArray<UObject*> Objects;
		for (FName Package : Group)
		{
			if (UObject* Object = FAssetBuildFiles::LoadUnmodifiedAsset(Candidates.FindChecked(Package).Asset)) Objects.Add(Object);
			else break;
		}
		if (Objects.Num() == Group.Num())
		{
			DeleteProducts(Objects, &RetentionReasons);
		}
		else
		{
			for (FName Package : Group)
				RetentionReasons.Add(Candidates.FindChecked(Package).Asset, TEXT("could not load every product in its deletion group"));
		}
	}
	for (const FVoxelAssetProduct& Product : Original)
	{
		FString Filename;
		if (Candidates.Contains(FName(*Product.Asset.GetLongPackageName())) &&
			FPackageName::TryConvertLongPackageNameToFilename(Product.Asset.GetLongPackageName(), Filename, FPackageName::GetAssetPackageExtension()) &&
			HasAnyPackageFile(Filename))
		{
			Build.RetiredProducts.Add(Product);
			const FString* Reason = RetentionReasons.Find(Product.Asset);
			RemainingReasons.Add(Product.Asset.ToString() + TEXT(": ") + (Reason ? *Reason
				: DeletablePackages.Contains(Product.Asset.GetLongPackageFName()) ? TEXT("editor deletion did not complete")
				: TEXT("still referenced after saving the source")));
		}
	}
	if (!Build.RetiredProducts.IsEmpty())
	{
		Source.MarkPackageDirty();
		if (!FAssetBuildFiles::Save(&Source, Error)) OutWarning = TEXT("Could not save remaining retired products: ") + Error + TEXT("\n") + FString::Join(RemainingReasons, TEXT("\n"));
		else if (!IFileManager::Get().Delete(*RetiredCleanupJournal(Directory, Id), false, false, true)) OutWarning = TEXT("Could not remove the completed retired-product journal.");
		else OutWarning = TEXT("Retired products were retained for a later build:\n") + FString::Join(RemainingReasons, TEXT("\n"));
		return false;
	}
	if (!IFileManager::Get().Delete(*RetiredCleanupJournal(Directory, Id), false, false, true))
	{
		OutWarning = TEXT("Could not remove the completed retired-product journal.");
		return false;
	}
	if (!RemainingReasons.IsEmpty())
	{
		OutWarning = TEXT("Build products were retained:\n") + FString::Join(RemainingReasons, TEXT("\n"));
		return false;
	}
	return true;
}

void FAssetBuildCleanup::DeleteProducts(const TArray<UObject*>& Objects, TMap<FSoftObjectPath, FString>* OutReasons)
{
	if (Objects.IsEmpty() || !GEditor) return;

	TSet<FString> PackageFiles;
	for (UObject* Object : Objects)
	{
		if (!FAssetBuildFileBackup::AddPackageFiles(Object->GetOutermost()->GetName(), PackageFiles)) return;
	}
	// UE's safe delete can prompt to unlock read-only files. Leave those products for a later cleanup.
	for (const FString& File : PackageFiles)
	{
		if (IFileManager::Get().IsReadOnly(*File)) return;
	}

	FCanDeleteAssetResult CanDelete;
	FEditorDelegates::OnAssetsCanDelete.Broadcast(Objects, CanDelete);
	if (!CanDelete.Get()) return;

	FOnPreDestructiveAssetActionArgs PreDelete(Objects, EDestructiveAssetActions::AssetDelete);
	FEditorDelegates::OnPreDestructiveAssetActionWithArgs.Broadcast(PreDelete);
	if (!PreDelete.Result.bSuccess) return;

	FEditorDelegates::OnAssetsPreDelete.Broadcast(Objects);
	TSet<const UObject*> Retiring;
	for (const UObject* Object : Objects) Retiring.Add(Object);
	for (TObjectIterator<ASkeletalMeshActor> Actor; Actor; ++Actor)
	{
		const UWorld* World = Actor->GetWorld();
		if (!Actor->HasAnyFlags(RF_Transient) || !World || World->WorldType != EWorldType::EditorPreview) continue;
		USkeletalMeshComponent* Component = Actor->GetSkeletalMeshComponent();
		if (!Component) continue;
		// Cached thumbnail actors can keep replaced build assets alive in editor preview worlds.
		if (Retiring.Contains(Component->GetSkeletalMeshAsset()))
		{
			Component->ClearAnimScriptInstance();
			Component->SetSkeletalMesh(nullptr);
		}
		if (Retiring.Contains(Component->GetPhysicsAsset())) Component->SetPhysicsAsset(nullptr);
	}
	TMap<UObject*, TWeakObjectPtr<UAnimSequenceBase>> DetachedControllers;
	TMap<TWeakObjectPtr<UIKRigDefinition>, TWeakObjectPtr<UIKRigController>> DetachedRigControllers;
	for (UObject* Object : Objects)
	{
		if (UAnimSequenceBase* Sequence = Cast<UAnimSequenceBase>(Object); Sequence && Sequence->GetDataModelInterface())
		{
			// A sequence owns its controller. The transient back-reference must not block deletion.
			IAnimationDataController& Controller = Sequence->GetController();
			DetachedControllers.Add(Cast<UObject>(&Controller), Sequence);
			Controller.SetModel(nullptr);
		}
		if (UIKRigDefinition* Rig = Cast<UIKRigDefinition>(Object))
		{
			if (UIKRigController* Controller = Cast<UIKRigController>(Rig->Controller); Controller && Controller->GetAsset() == Rig)
			{
				DetachedRigControllers.Add(Rig, Controller);
				Controller->GetAssetPtr() = nullptr;
			}
		}
	}
	ON_SCOPE_EXIT
	{
		for (const auto& Entry : DetachedRigControllers)
		{
			UIKRigDefinition* Rig = Entry.Key.Get();
			if (UIKRigController* Controller = Entry.Value.Get(); Rig && Rig->IsAsset() && Controller)
			{
				Controller->GetAssetPtr() = Rig;
			}
		}
		for (const TPair<UObject*, TWeakObjectPtr<UAnimSequenceBase>>& Entry : DetachedControllers)
		{
			if (UAnimSequenceBase* Sequence = Entry.Value.Get(); Sequence && Sequence->IsAsset())
			{
				CastChecked<IAnimationDataController>(Entry.Key)->SetModel(Sequence->GetDataModelInterface());
			}
		}
	};

	FAssetDeleteModel DeleteModel(Objects);
	while (DeleteModel.GetState() != FAssetDeleteModel::Finished) DeleteModel.Tick(0.0f);
	if (!DeleteModel.IsAnythingReferencedInMemoryByUndo() && DeleteModel.CanDelete())
	{
		DeleteModel.DoDelete();
		return;
	}
	for (const TSharedPtr<FPendingDelete>& Pending : *DeleteModel.GetPendingDeletedAssets())
	{
		if (OutReasons)
		{
			TArray<FString> Reasons;
			if (Pending->IsReferencedInMemoryByUndo()) Reasons.Add(TEXT("retained by the editor undo history"));
			if (Pending->RemainingDiskReferences > 0) Reasons.Add(TEXT("referenced by another saved package"));
			if (Pending->RemainingMemoryReferences > 0)
			{
				TArray<FString> Referencers;
				for (const FReferencerInformation& Item : Pending->MemoryReferences.ExternalReferences)
				{
					if (Item.Referencer && !DeleteModel.IsObjectInPendingDeletes(Item.Referencer))
					{
						Referencers.AddUnique(Item.Referencer->GetPathName());
						if (Referencers.Num() == 8) break;
					}
				}
				Reasons.Add(TEXT("live referencers: ") + FString::Join(Referencers, TEXT(", ")));
			}
			if (!Reasons.IsEmpty()) OutReasons->Add(FSoftObjectPath(Pending->GetObject()), FString::Join(Reasons, TEXT(", ")));
		}
		if (Pending->IsReferencedInMemoryByUndo() || Pending->RemainingDiskReferences > 0 || Pending->RemainingMemoryReferences > 0)
		{
			UE_LOG(LogTemp, Warning, TEXT("Build product %s was retained: undo reference=%d, disk references=%d, memory references=%d."),
				*Pending->GetObject()->GetPathName(), Pending->IsReferencedInMemoryByUndo(),
				Pending->RemainingDiskReferences, Pending->RemainingMemoryReferences);
		}
		for (const FReferencerInformation& Item : Pending->MemoryReferences.ExternalReferences)
		{
			if (Item.Referencer && !DeleteModel.IsObjectInPendingDeletes(Item.Referencer))
			{
				UE_LOG(LogTemp, Verbose, TEXT("Build product %s is still referenced in memory by %s."),
					*Pending->GetObject()->GetPathName(), *Item.Referencer->GetPathName());
			}
		}
	}
}
