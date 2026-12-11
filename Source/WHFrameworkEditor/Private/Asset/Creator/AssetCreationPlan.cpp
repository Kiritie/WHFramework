#include "Asset/Creator/AssetCreationPlan.h"
#include "Algo/AnyOf.h"
#include "AssetRegistry/ARFilter.h"
#include "UObject/CoreRedirects.h"

#include "Asset/Creator/AssetCreator.h"
#include "Asset/Creator/AssetBuildFiles.h"
#include "Common/Asset/AssetBuild.h"
#include "Asset/Creator/AssetCreationField.h"
#include "Asset/Creator/AssetPublicationRecord.h"
#include "AssetDeleteModel.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimSequenceBase.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/DataAsset.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "Misc/NamePermissionList.h"
#include "Misc/FileHelper.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Templates/UnrealTemplate.h"
#include "Voxel/Rendering/VoxelMaterialSet.h"
#endif
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/SecureHash.h"
#include "Misc/ScopeExit.h"
#include "ObjectTools.h"
#include "ScopedTransaction.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Linker.h"
#include "UObject/LinkerInstancingContext.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/TextProperty.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace AssetCreation
{
	TMap<FName, FAssetCreationTemplate> Templates;
	TMap<const UClass*, FAssetCreationSource> Sources;

	const FAssetCreationSource* FindSource(const UClass* Class)
	{
		for (; Class; Class = Class->GetSuperClass())
		{
			if (const FAssetCreationSource* Source = Sources.Find(Class))
			{
				return Source;
			}
		}
		return nullptr;
	}

	const FName RecordKey(TEXT("AssetCreatorRecord"));
	const FName PreparedKey(TEXT("AssetCreatorPrepared"));
	const FName ReservationKey(TEXT("AssetCreatorReservation"));
	const FName OutputsKey(TEXT("AssetCreatorOutputPackages"));
	const FName OwnedOutputsKey(TEXT("AssetCreatorOwnedOutputPackages"));
	const FName OwnershipKey(TEXT("AssetCreatorOutputOwnership"));
	const FName PendingKey(TEXT("AssetCreatorPending"));

	void AppendRequestIdentityPart(FString& InOutIdentity, const FString& InValue)
	{
		InOutIdentity += FString::Printf(TEXT("%d:"), InValue.Len());
		InOutIdentity += InValue;
	}

	bool CreateStableRequestId(const FAssetCreationRequest& InRequest, FGuid& OutRequestId)
	{
		FString Identity;
		AppendRequestIdentityPart(Identity, TEXT("AssetCreation.Create.v1"));
		AppendRequestIdentityPart(Identity, InRequest.Template.ToString());
		AppendRequestIdentityPart(Identity, InRequest.PublicationId.ToString());
		AppendRequestIdentityPart(Identity, InRequest.Name);
		AppendRequestIdentityPart(Identity, InRequest.RelativePath);
		AppendRequestIdentityPart(Identity, InRequest.Source.ToString());
		AppendRequestIdentityPart(Identity, InRequest.SourceParameters);
		AppendRequestIdentityPart(Identity, InRequest.Build.ToString());

		TArray<FName> FieldNames;
		InRequest.Fields.GetKeys(FieldNames);
		FieldNames.Sort(FNameLexicalLess());
		for (const FName FieldName : FieldNames)
		{
			AppendRequestIdentityPart(Identity, TEXT("Field"));
			AppendRequestIdentityPart(Identity, FieldName.ToString());
			AppendRequestIdentityPart(Identity, InRequest.Fields.FindChecked(FieldName));
		}

		TArray<FName> SlotNames;
		InRequest.Slots.GetKeys(SlotNames);
		SlotNames.Sort(FNameLexicalLess());
		for (const FName SlotName : SlotNames)
		{
			const FAssetCreationSlot& Slot = InRequest.Slots.FindChecked(SlotName);
			AppendRequestIdentityPart(Identity, TEXT("Slot"));
			AppendRequestIdentityPart(Identity, SlotName.ToString());
			AppendRequestIdentityPart(Identity, Slot.Source.ToString());
			AppendRequestIdentityPart(Identity, Slot.Product.ToString());
			AppendRequestIdentityPart(Identity, Slot.Build.ToString());
			AppendRequestIdentityPart(Identity, Slot.SourceHash);
			AppendRequestIdentityPart(Identity, Slot.bManagedBySourcePart ? TEXT("1") : TEXT("0"));
		}

		TArray<FName> KeepCurrent = InRequest.KeepCurrent;
		KeepCurrent.Sort(FNameLexicalLess());
		for (const FName FieldName : KeepCurrent)
		{
			AppendRequestIdentityPart(Identity, TEXT("Keep"));
			AppendRequestIdentityPart(Identity, FieldName.ToString());
		}

		TArray<FName> Overwrite = InRequest.Overwrite;
		Overwrite.Sort(FNameLexicalLess());
		for (const FName FieldName : Overwrite)
		{
			AppendRequestIdentityPart(Identity, TEXT("Overwrite"));
			AppendRequestIdentityPart(Identity, FieldName.ToString());
		}

		return FGuid::ParseExact(FMD5::HashAnsiString(*Identity), EGuidFormats::Digits, OutRequestId) && OutRequestId.IsValid();
	}

	bool SameCreateRequest(const FAssetCreationRequest& A, const FAssetCreationRequest& B)
	{
		if (A.Template != B.Template || A.RequestId != B.RequestId || A.PublicationId != B.PublicationId ||
			A.Name != B.Name || A.RelativePath != B.RelativePath || A.Source != B.Source ||
			A.SourceParameters != B.SourceParameters || !A.Fields.OrderIndependentCompareEqual(B.Fields) ||
			A.KeepCurrent != B.KeepCurrent || A.Overwrite != B.Overwrite || A.Slots.Num() != B.Slots.Num())
		{
			return false;
		}

		for (const auto& Entry : A.Slots)
		{
			const FAssetCreationSlot* Other = B.Slots.Find(Entry.Key);
			if (!Other || Entry.Value.Source != Other->Source || Entry.Value.Product != Other->Product ||
				Entry.Value.bManagedBySourcePart != Other->bManagedBySourcePart)
			{
				return false;
			}
		}
		return true;
	}

	FString Json(const TSharedRef<FJsonObject>& Object)
	{
		FString Result;
		FJsonSerializer::Serialize(Object, TJsonWriterFactory<>::Create(&Result));
		return Result;
	}

	bool MatchesRecord(const FString& Stored, const TSharedRef<FJsonObject>& Expected)
	{
		TSharedPtr<FJsonObject> Parsed;
		return !Stored.IsEmpty() && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Stored), Parsed) && Parsed.IsValid() &&
			FJsonValue::CompareEqual(FJsonValueObject(Parsed), FJsonValueObject(Expected));
	}

	TSharedRef<FJsonObject> RequestJson(const FAssetCreationRequest& Request)
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("template"), Request.Template.ToString());
		if (Request.RequestId.IsValid()) Object->SetStringField(TEXT("requestId"), Request.RequestId.ToString());
		if (Request.PublicationId.IsValid()) Object->SetStringField(TEXT("publicationId"), Request.PublicationId.ToString());
		Object->SetStringField(TEXT("name"), Request.Name);
		Object->SetStringField(TEXT("relativePath"), Request.RelativePath);
		Object->SetStringField(TEXT("target"), Request.Target.ToString());
		Object->SetStringField(TEXT("source"), Request.Source.ToString());
		TSharedPtr<FJsonObject> Parameters;
		if (Request.SourceParameters.StartsWith(TEXT("{")) &&
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Request.SourceParameters), Parameters) && Parameters.IsValid())
		{
			Object->SetObjectField(TEXT("sourceParameters"), Parameters);
		}
		else Object->SetStringField(TEXT("sourceParameters"), Request.SourceParameters);
		Object->SetStringField(TEXT("build"), Request.Build.IsValid() ? Request.Build.ToString() : FString());
		TSharedRef<FJsonObject> Fields = MakeShared<FJsonObject>();
		for (const auto& Field : Request.Fields) Fields->SetStringField(Field.Key.ToString(), Field.Value);
		Object->SetObjectField(TEXT("fields"), Fields);
		if (!Request.Slots.IsEmpty())
		{
			TSharedRef<FJsonObject> Slots = MakeShared<FJsonObject>();
			for (const auto& Entry : Request.Slots)
			{
				TSharedRef<FJsonObject> Slot = MakeShared<FJsonObject>();
				Slot->SetStringField(TEXT("source"), Entry.Value.Source.ToString());
				Slot->SetStringField(TEXT("product"), Entry.Value.Product.ToString());
				if (Entry.Value.Build.IsValid()) Slot->SetStringField(TEXT("build"), Entry.Value.Build.ToString());
				Slot->SetStringField(TEXT("sourceHash"), Entry.Value.SourceHash);
				if (Entry.Value.bManagedBySourcePart) Slot->SetBoolField(TEXT("managedBySourcePart"), true);
				Slots->SetObjectField(Entry.Key.ToString(), Slot);
			}
			Object->SetObjectField(TEXT("slots"), Slots);
		}
		TArray<TSharedPtr<FJsonValue>> KeepCurrent;
		for (const FName Field : Request.KeepCurrent) KeepCurrent.Add(MakeShared<FJsonValueString>(Field.ToString()));
		Object->SetArrayField(TEXT("keepCurrent"), KeepCurrent);
		TArray<TSharedPtr<FJsonValue>> Overwrite;
		for (const FName Field : Request.Overwrite) Overwrite.Add(MakeShared<FJsonValueString>(Field.ToString()));
		Object->SetArrayField(TEXT("overwrite"), Overwrite);
		return Object;
	}


	const FString CatalogId(TEXT("C3930E8E65334E6C807EC59229099BF0"));

#if WITH_DEV_AUTOMATION_TESTS
	FString TestPublicationRoot;
#endif

	const FString& PublicationRoot()
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (!TestPublicationRoot.IsEmpty()) return TestPublicationRoot;
#endif
		static const FString Root(TEXT("/Game/__ExternalAsset__/Publications"));
		return Root;
	}

	FString CatalogPackage()
	{
		return PublicationRoot() / CatalogId;
	}

	const FName PublicationFolderPermissionOwner(TEXT("AssetCreatorPublications"));

	IAssetRegistry& PublicationRegistry()
	{
		return FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	}

	FSoftObjectPath CanonicalReference(const FSoftObjectPath& Path)
	{
		return Path.IsNull() ? Path : PublicationRegistry().GetRedirectedObjectPath(Path);
	}

	UAssetPublicationCatalog* GetPublicationCatalog()
	{
		const FString ObjectPath = CatalogPackage() + TEXT(".") + CatalogId;
		if (!FPackageName::DoesPackageExist(CatalogPackage())) return nullptr;
		return LoadObject<UAssetPublicationCatalog>(nullptr, *ObjectPath);
	}

	bool FindPublicationAssets(TMap<FGuid, UAssetPublicationRecord*>& OutRecords, FString& OutError)
	{
		TArray<FAssetData> Assets;
		FARFilter Filter;
		Filter.PackagePaths.Add(FName(*PublicationRoot()));
		const FTopLevelAssetPath RecordClass = UAssetPublicationRecord::StaticClass()->GetClassPathName();
		Filter.ClassPaths.Add(RecordClass);
		TArray<FCoreRedirectObjectName> PreviousNames;
		FCoreRedirects::FindPreviousNames(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(RecordClass), PreviousNames);
		for (const FCoreRedirectObjectName& Name : PreviousNames)
		{
			Filter.ClassPaths.Emplace(Name.PackageName, Name.ObjectName);
		}
		PublicationRegistry().GetAssets(Filter, Assets);
		for (const FAssetData& Asset : Assets)
		{
			if (!FPackageName::DoesPackageExist(Asset.PackageName.ToString())) continue;
			UAssetPublicationRecord* Record = Cast<UAssetPublicationRecord>(Asset.GetAsset());
			if (!Record || !Record->Request.PublicationId.IsValid())
			{
				OutError = TEXT("Invalid publication record: ") + Asset.GetObjectPathString();
				return false;
			}
			if (OutRecords.Contains(Record->Request.PublicationId))
			{
				OutError = TEXT("Duplicate publication ID: ") + Record->Request.PublicationId.ToString();
				return false;
			}
			OutRecords.Add(Record->Request.PublicationId, Record);
		}
		return true;
	}

	TSharedRef<FJsonObject> RecordJson(const UAssetPublicationRecord& Asset)
	{
		FAssetCreationRequest Request = Asset.Request;
		Request.Source = CanonicalReference(Request.Source);
		Request.Target = CanonicalReference(Request.Target);
		for (auto& Entry : Request.Slots)
		{
			Entry.Value.Source = CanonicalReference(Entry.Value.Source);
			Entry.Value.Product = CanonicalReference(Entry.Value.Product);
		}
		TSharedRef<FJsonObject> Object = RequestJson(Request);
		Object->SetNumberField(TEXT("version"), Asset.TemplateVersion);
		Object->SetStringField(TEXT("identity"), Asset.Identity);
		if (!Asset.SourceHash.IsEmpty()) Object->SetStringField(TEXT("sourceHash"), Asset.SourceHash);
		if (!Asset.InputHash.IsEmpty()) Object->SetStringField(TEXT("inputHash"), Asset.InputHash);
		Object->SetBoolField(TEXT("ownershipKnown"), Asset.bOwnershipKnown);
		const auto WriteOutputs = [&Object](const TCHAR* Key, const TArray<TSoftObjectPtr<UObject>>& Outputs)
		{
			TArray<TSharedPtr<FJsonValue>> Values;
			for (const TSoftObjectPtr<UObject>& Output : Outputs)
			{
				Values.Add(MakeShared<FJsonValueString>(CanonicalReference(Output.ToSoftObjectPath()).ToString()));
			}
			Object->SetArrayField(Key, MoveTemp(Values));
		};
		WriteOutputs(TEXT("outputs"), Asset.Outputs);
		WriteOutputs(TEXT("ownedOutputs"), Asset.OwnedOutputs);
		TSharedRef<FJsonObject> Managed = MakeShared<FJsonObject>();
		for (const auto& Entry : Asset.ManagedFields) Managed->SetStringField(Entry.Key.ToString(), Entry.Value);
		Object->SetObjectField(TEXT("managed"), Managed);
		return Object;
	}

	bool SavePublicationRecord(const TSharedRef<FJsonObject>& Object, TMap<FGuid, UAssetPublicationRecord*>& Records, FString& OutError)
	{
		FAssetCreationRequest Request;
		if (!FAssetCreationPlan::Parse(Json(Object), Request, OutError)) return false;
		if (!Request.PublicationId.IsValid() || Request.Target.IsNull())
		{
			OutError = TEXT("Publication record requires a valid ID and target.");
			return false;
		}
		UAssetPublicationRecord* Asset = Records.FindRef(Request.PublicationId);
		if (!Asset)
		{
			const FString Package = PublicationRoot() / Request.PublicationId.ToString(EGuidFormats::Digits);
			Asset = Cast<UAssetPublicationRecord>(FVoxelEditorAssetIO::LoadOrCreate(UAssetPublicationRecord::StaticClass(), Package, OutError));
			if (!Asset) return false;
		}
		const TSharedRef<FJsonObject> Previous = RecordJson(*Asset);
		const auto Fill = [Asset](const TSharedRef<FJsonObject>& Data, FAssetCreationRequest InRequest)
		{
			Asset->Request = MoveTemp(InRequest);
			Data->TryGetNumberField(TEXT("version"), Asset->TemplateVersion);
			Data->TryGetStringField(TEXT("identity"), Asset->Identity);
			Asset->SourceHash.Reset();
			Asset->InputHash.Reset();
			Data->TryGetStringField(TEXT("sourceHash"), Asset->SourceHash);
			Data->TryGetStringField(TEXT("inputHash"), Asset->InputHash);
			Asset->bOwnershipKnown = false;
			Data->TryGetBoolField(TEXT("ownershipKnown"), Asset->bOwnershipKnown);
			const auto ReadOutputs = [&Data](const TCHAR* Key, TArray<TSoftObjectPtr<UObject>>& Dest)
			{
				TArray<FString> Paths;
				Data->TryGetStringArrayField(Key, Paths);
				Dest.Reset(Paths.Num());
				for (const FString& Path : Paths) Dest.AddUnique(TSoftObjectPtr<UObject>(CanonicalReference(FSoftObjectPath(Path))));
			};
			ReadOutputs(TEXT("outputs"), Asset->Outputs);
			ReadOutputs(TEXT("ownedOutputs"), Asset->OwnedOutputs);
			Asset->ManagedFields.Reset();
			const TSharedPtr<FJsonObject>* Managed = nullptr;
			if (Data->TryGetObjectField(TEXT("managed"), Managed))
			{
				for (const auto& Entry : (*Managed)->Values) Asset->ManagedFields.Add(FName(*Entry.Key), Entry.Value->AsString());
			}
		};
		const bool bWasDirty = Asset->GetOutermost()->IsDirty();
		const FAssetCreationRequest PreviousRequest = Asset->Request;
		Request.Source = CanonicalReference(Request.Source);
		Request.Target = CanonicalReference(Request.Target);
		for (auto& Entry : Request.Slots)
		{
			Entry.Value.Source = CanonicalReference(Entry.Value.Source);
			Entry.Value.Product = CanonicalReference(Entry.Value.Product);
		}
		Fill(Object, MoveTemp(Request));
		if (!FVoxelEditorAssetIO::Save(Asset, OutError))
		{
			Fill(Previous, PreviousRequest);
			Asset->GetOutermost()->SetDirtyFlag(bWasDirty);
			return false;
		}
		Records.Add(Asset->Request.PublicationId, Asset);
		return true;
	}

	bool SavePublicationCatalog(const TMap<FGuid, UAssetPublicationRecord*>& Records, FString& OutError)
	{
		UAssetPublicationCatalog* Catalog = GetPublicationCatalog();
		if (!Catalog)
		{
			Catalog = Cast<UAssetPublicationCatalog>(FVoxelEditorAssetIO::LoadOrCreate(UAssetPublicationCatalog::StaticClass(), CatalogPackage(), OutError));
			if (!Catalog) return false;
		}
		TArray<TSoftObjectPtr<UAssetPublicationRecord>> References;
		for (const auto& Entry : Records) References.Add(Entry.Value);
		References.Sort([](const auto& Left, const auto& Right)
		{
			return Left.ToString() < Right.ToString();
		});
		if (References == Catalog->Records && FPackageName::DoesPackageExist(CatalogPackage())) return true;
		TArray<TSoftObjectPtr<UAssetPublicationRecord>> Previous = MoveTemp(Catalog->Records);
		const bool bWasDirty = Catalog->GetOutermost()->IsDirty();
		Catalog->Records = MoveTemp(References);
		if (FVoxelEditorAssetIO::Save(Catalog, OutError)) return true;
		Catalog->Records = MoveTemp(Previous);
		Catalog->GetOutermost()->SetDirtyFlag(bWasDirty);
		return false;
	}

	bool LoadPublicationAssets(TMap<FGuid, UAssetPublicationRecord*>& Records, FString& OutError)
	{
		if (!FindPublicationAssets(Records, OutError)) return false;
		if (GetPublicationCatalog()) return true;
		return SavePublicationCatalog(Records, OutError);
	}

	bool LoadReferences(TArray<TSharedPtr<FJsonValue>>& Entries, FString& OutError)
	{
		TMap<FGuid, UAssetPublicationRecord*> Records;
		if (!LoadPublicationAssets(Records, OutError)) return false;
		for (const auto& Entry : Records)
		{
			TSharedRef<FJsonObject> Data = RecordJson(*Entry.Value);
			Data->SetStringField(TEXT("recordAsset"), Entry.Value->GetPathName());
			Entries.Add(MakeShared<FJsonValueObject>(Data));
		}
		return true;
	}

	void SetReferenceOutputs(const TSharedRef<FJsonObject>& Record,
		const TArray<FString>& ProductPackages, const TArray<FString>& OwnedPackages, bool bOwnershipKnown)
	{
		const auto WritePackages = [&Record](const TCHAR* Key, const TArray<FString>& Packages)
		{
			TArray<TSharedPtr<FJsonValue>> Outputs;
			for (const FString& Package : Packages)
			{
				Outputs.Add(MakeShared<FJsonValueString>(Package + TEXT(".") + FPackageName::GetLongPackageAssetName(Package)));
			}
			Record->SetArrayField(Key, MoveTemp(Outputs));
		};
		WritePackages(TEXT("outputs"), ProductPackages);
		WritePackages(TEXT("ownedOutputs"), OwnedPackages);
		Record->SetBoolField(TEXT("ownershipKnown"), bOwnershipKnown);
	}

	bool UpdateReferences(const TSharedRef<FJsonObject>& Record, const TArray<FString>& ProductPackages,
		const TArray<FString>& OwnedPackages, bool bOwnershipKnown, FString& OutError)
	{
		TMap<FGuid, UAssetPublicationRecord*> Records;
		if (!LoadPublicationAssets(Records, OutError)) return false;
		SetReferenceOutputs(Record, ProductPackages, OwnedPackages, bOwnershipKnown);
		return SavePublicationRecord(Record, Records, OutError) && SavePublicationCatalog(Records, OutError);
	}

	bool RetireMigratedSourceRequests(const FAssetCreationTemplate& Template, const FAssetCreationRequest& Request, FString& OutError)
	{
		UAssetPublicationCatalog* Catalog = GetPublicationCatalog();
		if (!Catalog || !Template.CanMigrateSource) return true;

		TArray<FAssetCreationRequest> Remaining = Catalog->SourceRequests;
		if (Remaining.RemoveAll([&](const FAssetCreationRequest& Draft)
		{
			return Draft.Source != Request.Source && Draft.Template == Request.Template && Draft.Target == Request.Target &&
				(!Draft.PublicationId.IsValid() || Draft.PublicationId == Request.PublicationId) &&
				Template.CanMigrateSource(Draft, Request);
		}) == 0)
		{
			return true;
		}

		const bool bWasDirty = Catalog->GetOutermost()->IsDirty();
		Swap(Catalog->SourceRequests, Remaining);
		if (FVoxelEditorAssetIO::Save(Catalog, OutError)) return true;
		Swap(Catalog->SourceRequests, Remaining);
		Catalog->GetOutermost()->SetDirtyFlag(bWasDirty);
		return false;
	}

	bool Fail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		return false;
	}

	bool HasPublicationAsset(const FSoftObjectPath& Path)
	{
		return !Path.IsNull() && (Path.ResolveObject() || FPackageName::DoesPackageExist(Path.GetLongPackageName()) ||
			PublicationRegistry().GetAssetByObjectPath(Path).IsValid());
	}

	bool PlanOrphanedSourceRequests(const FSoftObjectPath& Source, TSet<FName> PendingTemplates,
		const TArray<FAssetCreationRequest>& Requests, const TMap<FGuid, UAssetPublicationRecord*>& Records,
		TArray<int32>& OutIndices, FString& OutError)
	{
		for (const auto& Entry : Records)
		{
			const FAssetCreationRequest& Active = Entry.Value->Request;
			const bool bUsedBySlot = Algo::AnyOf(Active.Slots, [&Source](const TPair<FName, FAssetCreationSlot>& Slot)
			{
				return CanonicalReference(Slot.Value.Source) == Source || CanonicalReference(Slot.Value.Product) == Source;
			});
			const auto IsSource = [&Source](const TSoftObjectPtr<UObject>& Output)
			{
				return CanonicalReference(Output.ToSoftObjectPath()) == Source;
			};
			if (CanonicalReference(Active.Source) == Source || CanonicalReference(Active.Target) == Source || bUsedBySlot ||
				Algo::AnyOf(Entry.Value->Outputs, IsSource) || Algo::AnyOf(Entry.Value->OwnedOutputs, IsSource))
			{
				return Fail(OutError, TEXT("The source is still referenced by publication: ") + Entry.Key.ToString());
			}
		}

		TSet<FName> SelectedTemplates;
		for (int32 Index = 0; Index < Requests.Num(); ++Index)
		{
			const FAssetCreationRequest& Draft = Requests[Index];
			if (Draft.Source != Source) continue;
			if (!PendingTemplates.Remove(Draft.Template))
			{
				if (SelectedTemplates.Contains(Draft.Template))
				{
					return Fail(OutError, TEXT("Duplicate source configuration for template: ") + Draft.Template.ToString());
				}
				continue;
			}
			const FSoftObjectPath Target = CanonicalReference(Draft.Target);
			if (Records.Contains(Draft.PublicationId) || (!Draft.Target.IsNull() &&
				(!FPackageName::IsValidObjectPath(Draft.Target.ToString()) || HasPublicationAsset(Target))))
			{
				return Fail(OutError, TEXT("The source configuration still has a live publication or target: ") + Draft.Template.ToString());
			}
			for (const auto& Entry : Records)
			{
				const FAssetCreationRequest& Active = Entry.Value->Request;
				if ((Draft.RequestId.IsValid() && Draft.RequestId == Active.RequestId) ||
					(!Target.IsNull() && Target == CanonicalReference(Active.Target)))
				{
					return Fail(OutError, TEXT("The source configuration still matches publication: ") + Entry.Key.ToString());
				}
			}
			SelectedTemplates.Add(Draft.Template);
			OutIndices.Add(Index);
		}
		if (!PendingTemplates.IsEmpty())
		{
			TArray<FName> Missing = PendingTemplates.Array();
			Missing.Sort(FNameLexicalLess());
			return Fail(OutError, TEXT("No source configuration for template: ") + Missing[0].ToString());
		}
		return true;
	}

	// Read the package file into a separate linker namespace; cached editor objects cannot satisfy this check.
	class FPackageReadback
	{
	public:
		explicit FPackageReadback(const TArray<FString>& Packages)
		{
			Root = TEXT("/Temp/AssetCreatorReadback/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
			for (const FString& Name : Packages)
			{
				UPackage* Instance = CreatePackage(*(Root + Name));
				Instances.Add(Name, Instance);
				Context.AddPackageMapping(FName(*Name), Instance->GetFName());
			}
		}

		~FPackageReadback()
		{
			for (const auto& Entry : Instances)
			{
				ResetLoaders(Entry.Value);
				ForEachObjectWithOuter(Entry.Value, [](UObject* Object) { Object->ClearFlags(RF_Standalone); });
				Entry.Value->ClearFlags(RF_Standalone);
			}
		}

		UObject* Read(const FString& Name)
		{
			FPackagePath Disk;
			if (!FPackagePath::TryFromPackageName(FName(*Name), Disk)) return nullptr;
			UPackage* Instance = Instances.FindChecked(Name);
			if (LoadPackage(Instance, Disk, LOAD_DisableCompileOnLoad, nullptr, &Context) != Instance) return nullptr;
			return FindObject<UObject>(Instance, *FPackageName::GetLongPackageAssetName(Name));
		}

		FString Root;

	private:
		FLinkerInstancingContext Context;
		TMap<FString, UPackage*> Instances;
	};

#if WITH_DEV_AUTOMATION_TESTS
	FString FailNextSaveForPackage;
#endif

	bool SaveOutput(UObject& Asset, FString& Error)
	{
#if WITH_DEV_AUTOMATION_TESTS
		if (!FailNextSaveForPackage.IsEmpty() && Asset.GetOutermost()->GetName() == FailNextSaveForPackage)
		{
			FailNextSaveForPackage.Reset();
			return Fail(Error, TEXT("Injected save failure: ") + Asset.GetPathName());
		}
#endif
		return FVoxelEditorAssetIO::Save(&Asset, Error);
	}

	void CleanupRetiredOutputs(const FGuid& PublicationId, const TArray<FString>& ActivePackages,
		TArray<FString>& OwnedPackages, FString& OutWarning)
	{
		TArray<TSharedPtr<FJsonValue>> Records;
		FString Error;
		if (!LoadReferences(Records, Error))
		{
			OutWarning = TEXT("Could not inspect other publications: ") + Error;
			return;
		}
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.SearchAllAssets(true);
		TSet<FName> Candidates;
		TArray<FString> Missing;
		TArray<FString> Retained;
		for (const FString& Package : OwnedPackages)
		{
			if (ActivePackages.Contains(Package)) continue;
			if (!FPackageName::IsValidLongPackageName(Package))
			{
				Retained.Add(Package + TEXT(": invalid publication output path"));
				continue;
			}
			if (!FPackageName::DoesPackageExist(Package) && !FindPackage(nullptr, *Package))
			{
				Missing.Add(Package);
				continue;
			}
			bool bUsedByPublication = false;
			for (const TSharedPtr<FJsonValue>& Value : Records)
			{
				const TSharedPtr<FJsonObject> Record = Value.IsValid() ? Value->AsObject() : nullptr;
				if (!Record) continue;
				FString IdText;
				FGuid Id;
				if (Record->TryGetStringField(TEXT("publicationId"), IdText) && FGuid::Parse(IdText, Id) && Id == PublicationId) continue;
				FString Text;
				FJsonSerializer::Serialize(Record.ToSharedRef(), TJsonWriterFactory<>::Create(&Text));
				if (Text.Contains(Package + TEXT(".")))
				{
					bUsedByPublication = true;
					break;
				}
			}
			if (bUsedByPublication) Retained.Add(Package + TEXT(": used by another publication"));
			else Candidates.Add(FName(*Package));
		}
		bool bChanged;
		do
		{
			bChanged = false;
			for (auto It = Candidates.CreateIterator(); It; ++It)
			{
				TArray<FName> Referencers;
				Registry.GetReferencers(*It, Referencers);
				if (Referencers.ContainsByPredicate([&Candidates](FName Name) { return !Candidates.Contains(Name); }))
				{
					Retained.Add(It->ToString() + TEXT(": still referenced"));
					It.RemoveCurrent();
					bChanged = true;
				}
			}
		} while (bChanged);
		TArray<UObject*> Objects;
		TArray<FAssetData> Assets;
		TSet<FString> DeletedPackages;
		for (FName Package : Candidates)
		{
			const FString Name = Package.ToString();
			UObject* Object = FSoftObjectPath(Name + TEXT(".") + FPackageName::GetLongPackageAssetName(Name)).TryLoad();
			if (!Object || Object->GetOutermost()->GetName() != Name || Object->GetOutermost()->IsDirty())
			{
				Retained.Add(Name + TEXT(": unavailable or modified"));
				continue;
			}
			Objects.Add(Object);
			Assets.Add(FAssetData(Object));
		}
		if (!Objects.IsEmpty())
		{
			FAssetDeleteModel DeleteModel(Objects);
			while (DeleteModel.GetState() != FAssetDeleteModel::Finished) DeleteModel.Tick(0.0f);
			if (DeleteModel.CanDelete() && !DeleteModel.IsAnythingReferencedInMemoryByUndo())
			{
				ObjectTools::DeleteAssets(Assets, false);
				for (const FAssetData& Asset : Assets)
				{
					const FString Package = Asset.PackageName.ToString();
					if (!FPackageName::DoesPackageExist(Package))
					{
						DeletedPackages.Add(Package);
					}
					else
					{
						Retained.Add(Package + TEXT(": deletion did not complete"));
					}
				}
			}
			else Retained.Add(TEXT("Some retired outputs are open or referenced in memory"));
		}
		OwnedPackages.RemoveAll([&](const FString& Package)
		{
			return Missing.Contains(Package) || DeletedPackages.Contains(Package);
		});
		if (!Retained.IsEmpty()) OutWarning = TEXT("Retired publication outputs retained:\n") + FString::Join(Retained, TEXT("\n"));
	}
}

void FAssetCreationPlan::SetPublicationFolderHidden(bool bHidden)
{
	if (IsRunningCommandlet())
	{
		return;
	}
	if (bHidden)
	{
		FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().GetFolderPermissionList()
			->AddDenyListItem(AssetCreation::PublicationFolderPermissionOwner, *AssetCreation::PublicationRoot());
	}
	else if (FModuleManager::Get().IsModuleLoaded(TEXT("AssetTools")))
	{
		FModuleManager::GetModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().GetFolderPermissionList()
			->UnregisterOwner(AssetCreation::PublicationFolderPermissionOwner);
	}
}

bool FAssetCreationPlan::Register(FAssetCreationTemplate InTemplate)
{
	if (InTemplate.Name.IsNone() || !InTemplate.DefinitionClass || !InTemplate.DefinitionClass->IsChildOf(UDataAsset::StaticClass()) ||
		InTemplate.Version < 1 || !FPackageName::IsValidLongPackageName(InTemplate.Root) ||
		AssetCreation::Templates.Contains(InTemplate.Name))
	{
		return false;
	}
	const FName Name = InTemplate.Name;
	AssetCreation::Templates.Add(Name, MoveTemp(InTemplate));
	return true;
}

void FAssetCreationPlan::Unregister(FName InName)
{
	AssetCreation::Templates.Remove(InName);
}

TArray<FName> FAssetCreationPlan::GetTemplates()
{
	TArray<FName> Names;
	AssetCreation::Templates.GetKeys(Names);
	Names.Sort(FNameLexicalLess());
	return Names;
}

const FAssetCreationTemplate* FAssetCreationPlan::FindTemplate(FName InName)
{
	return AssetCreation::Templates.Find(InName);
}

bool FAssetCreationPlan::RegisterSource(UClass* InClass, FAssetCreationSource InSource)
{
	if (!InClass || !InSource.GetId || !InSource.GetBuild || !InSource.Validate || AssetCreation::Sources.Contains(InClass))
	{
		return false;
	}
	AssetCreation::Sources.Add(InClass, MoveTemp(InSource));
	return true;
}

void FAssetCreationPlan::UnregisterSource(UClass* InClass)
{
	AssetCreation::Sources.Remove(InClass);
}

bool FAssetCreationPlan::IsBuildSource(const UClass* InClass)
{
	return AssetCreation::FindSource(InClass) != nullptr;
}

bool FAssetCreationPlan::CleanUpSourceBuild(UObject& Source, FString& OutWarning)
{
	const FAssetCreationSource* Adapter = AssetCreation::FindSource(Source.GetClass());
	if (!Adapter || !Adapter->CleanupBuildOutputs)
	{
		OutWarning = TEXT("This asset has no build product cleanup handler.");
		return false;
	}
	return Adapter->CleanupBuildOutputs(Source, OutWarning);
}

bool FAssetCreationPlan::HasSourcePublication(const FSoftObjectPath& InSource)
{
	const UAssetPublicationCatalog* Catalog = AssetCreation::GetPublicationCatalog();
	if (!Catalog || InSource.IsNull()) return false;
	if (Catalog->SourceRequests.ContainsByPredicate([&](const FAssetCreationRequest& Request)
	{
		return Request.Source == InSource && !Request.Target.IsNull();
	}))
	{
		return true;
	}
	return Catalog->Records.ContainsByPredicate([&](const TSoftObjectPtr<UAssetPublicationRecord>& Reference)
	{
		const UAssetPublicationRecord* Record = Reference.LoadSynchronous();
		return Record && Record->Request.Source == InSource && !Record->Request.Target.IsNull();
	});
}

bool FAssetCreationPlan::ReadSourceRequest(const FSoftObjectPath& InSource, FName InTemplate, FAssetCreationRequest& OutRequest)
{
	const UAssetPublicationCatalog* Catalog = AssetCreation::GetPublicationCatalog();
	if (!Catalog) return false;
	const int32 Index = Catalog->SourceRequests.FindLastByPredicate([&](const FAssetCreationRequest& Request)
	{
		return Request.Source == InSource && (InTemplate.IsNone() || Request.Template == InTemplate);
	});
	if (Index == INDEX_NONE) return false;
	OutRequest = Catalog->SourceRequests[Index];
	return true;
}

bool FAssetCreationPlan::SaveSourceRequests(const TArray<FAssetCreationRequest>& InRequests, FString& OutError)
{
	using namespace AssetCreation;
	if (InRequests.IsEmpty()) return true;
	for (const FAssetCreationRequest& Request : InRequests)
	{
		if (Request.Source.IsNull() || !FindTemplate(Request.Template))
		{
			return Fail(OutError, TEXT("Invalid source publication configuration: ") + Request.Source.ToString());
		}
	}
	TMap<FGuid, UAssetPublicationRecord*> Records;
	if (!LoadPublicationAssets(Records, OutError)) return false;
	UAssetPublicationCatalog* Catalog = GetPublicationCatalog();
	if (!Catalog) return Fail(OutError, TEXT("The publication catalog is unavailable."));
	TArray<FAssetCreationRequest> Previous = Catalog->SourceRequests;
	const bool bWasDirty = Catalog->GetOutermost()->IsDirty();
	for (const FAssetCreationRequest& Request : InRequests)
	{
		Catalog->SourceRequests.RemoveAll([&](const FAssetCreationRequest& Entry)
		{
			return Entry.Source == Request.Source && Entry.Template == Request.Template;
		});
		Catalog->SourceRequests.Add(Request);
	}
	if (FVoxelEditorAssetIO::Save(Catalog, OutError)) return true;
	Catalog->SourceRequests = MoveTemp(Previous);
	Catalog->GetOutermost()->SetDirtyFlag(bWasDirty);
	return false;
}

bool FAssetCreationPlan::RetireOrphanedSourceRequests(const FSoftObjectPath& InSource, const TArray<FName>& InTemplates, bool bExecute,
	const FString& ExpectedPreflightHash, FString& OutPreflightHash, TArray<FAssetCreationRequest>& OutRequests, FString& OutError)
{
	using namespace AssetCreation;
	OutError.Reset();
	OutPreflightHash.Reset();
	OutRequests.Reset();
	if (!IsInGameThread() || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return Fail(OutError, TEXT("Retire source configurations from the editor outside PIE."));
	}
	if (!FPackageName::IsValidObjectPath(InSource.ToString()) || !InSource.GetSubPathString().IsEmpty())
	{
		return Fail(OutError, TEXT("Specify the deleted source's exact top-level object path."));
	}
	TSet<FName> TemplatesToRetire;
	for (const FName Template : InTemplates) TemplatesToRetire.Add(Template);
	if (TemplatesToRetire.IsEmpty() || TemplatesToRetire.Contains(NAME_None) || TemplatesToRetire.Num() != InTemplates.Num())
	{
		return Fail(OutError, TEXT("Specify unique template names explicitly."));
	}

	IAssetRegistry& Registry = PublicationRegistry();
	if (Registry.IsLoadingAssets())
	{
		return Fail(OutError, TEXT("Wait for the Asset Registry scan to complete before retiring source configurations."));
	}
	Registry.ScanPathsSynchronous({PublicationRoot(), FPackageName::GetLongPackagePath(InSource.GetLongPackageName())}, true);
	if (CanonicalReference(InSource) != InSource || HasPublicationAsset(InSource))
	{
		return Fail(OutError, TEXT("The source path still resolves to an asset or redirector: ") + InSource.ToString());
	}
	UAssetPublicationCatalog* Catalog = GetPublicationCatalog();
	if (!Catalog || Catalog->GetOutermost()->IsDirty())
	{
		return Fail(OutError, TEXT("A saved, unmodified publication catalog is required."));
	}
	const FString CatalogHash = FAssetBuildFiles::PackageHash(CatalogPackage());
	if (CatalogHash.IsEmpty())
	{
		return Fail(OutError, TEXT("The saved publication catalog could not be fingerprinted."));
	}
	const auto CatalogMatchesDisk = [Catalog]()
	{
		FPackageReadback Disk({CatalogPackage()});
		const UAssetPublicationCatalog* Saved = Cast<UAssetPublicationCatalog>(Disk.Read(CatalogPackage()));
		if (!Saved || Saved->Records != Catalog->Records || Saved->SourceRequests.Num() != Catalog->SourceRequests.Num()) return false;
		for (int32 Index = 0; Index < Saved->SourceRequests.Num(); ++Index)
		{
			if (!FAssetCreationRequest::StaticStruct()->CompareScriptStruct(&Saved->SourceRequests[Index], &Catalog->SourceRequests[Index], 0))
			{
				return false;
			}
		}
		return true;
	};
	if (!CatalogMatchesDisk())
	{
		return Fail(OutError, TEXT("The loaded publication catalog does not match its saved package."));
	}
	TMap<FGuid, UAssetPublicationRecord*> Records;
	// LoadPublicationAssets can create a missing catalog. Preflight must stay read-only.
	if (!FindPublicationAssets(Records, OutError)) return false;
	TSet<FSoftObjectPath> IndexedRecords;
	for (const auto& Entry : Records)
	{
		if (Entry.Value->GetOutermost()->IsDirty())
		{
			return Fail(OutError, TEXT("An active publication record has unsaved changes: ") + Entry.Value->GetPathName());
		}
		IndexedRecords.Add(FSoftObjectPath(Entry.Value));
	}
	for (const TSoftObjectPtr<UAssetPublicationRecord>& Reference : Catalog->Records)
	{
		const FSoftObjectPath Path = CanonicalReference(Reference.ToSoftObjectPath());
		if (!IndexedRecords.Contains(Path) && HasPublicationAsset(Path))
		{
			return Fail(OutError, TEXT("The catalog references an unverified publication record: ") + Path.ToString());
		}
	}

	TArray<int32> Indices;
	if (!PlanOrphanedSourceRequests(InSource, MoveTemp(TemplatesToRetire), Catalog->SourceRequests, Records, Indices, OutError))
	{
		return false;
	}
	TSharedRef<FJsonObject> Preflight = MakeShared<FJsonObject>();
	Preflight->SetStringField(TEXT("catalogHash"), CatalogHash);
	Preflight->SetStringField(TEXT("source"), InSource.ToString());
	TArray<TSharedPtr<FJsonValue>> TemplateNames;
	for (const int32 Index : Indices)
	{
		TemplateNames.Add(MakeShared<FJsonValueString>(Catalog->SourceRequests[Index].Template.ToString()));
	}
	Preflight->SetArrayField(TEXT("templates"), MoveTemp(TemplateNames));
	const FTCHARToUTF8 PreflightBytes(*Json(Preflight));
	OutPreflightHash = FSHA1::HashBuffer(PreflightBytes.Get(), PreflightBytes.Length()).ToString();
	if (bExecute && (ExpectedPreflightHash != OutPreflightHash || CatalogHash != FAssetBuildFiles::PackageHash(CatalogPackage()) ||
		Catalog->GetOutermost()->IsDirty()))
	{
		return Fail(OutError, TEXT("The retirement requires a matching preflight for this catalog, source and template selection."));
	}
	for (const int32 Index : Indices) OutRequests.Add(Catalog->SourceRequests[Index]);
	if (!bExecute) return true;

	const TArray<FAssetCreationRequest> Before = Catalog->SourceRequests;
	for (int32 Index = Indices.Num() - 1; Index >= 0; --Index)
	{
		Catalog->SourceRequests.RemoveAt(Indices[Index], 1, EAllowShrinking::No);
	}
	if (!SaveOutput(*Catalog, OutError))
	{
		Catalog->SourceRequests = Before;
		Catalog->GetOutermost()->SetDirtyFlag(false);
		return false;
	}
	if (!CatalogMatchesDisk())
	{
		Catalog->SourceRequests = Before;
		FString RestoreError;
		if (!SaveOutput(*Catalog, RestoreError) || !CatalogMatchesDisk())
		{
			return Fail(OutError, TEXT("The retirement could not be verified and the catalog could not be restored. ") + RestoreError);
		}
		return Fail(OutError, TEXT("The retirement could not be verified. The original catalog was restored."));
	}
	const FString Filename = FPackageName::LongPackageNameToFilename(CatalogPackage(), FPackageName::GetAssetPackageExtension());
	Registry.ScanModifiedAssetFiles({Filename});
	return true;
}

TArray<FVoxelAssetProduct> FAssetCreationPlan::GetSlotProducts(const UObject& Source, const TArray<FName>& Kinds)
{
	TArray<FVoxelAssetProduct> Products;
	const FAssetCreationSource* Adapter = AssetCreation::FindSource(Source.GetClass());
	if (!Adapter) return Products;
	const FVoxelAssetBuild& Build = Adapter->GetBuild(Source);
	const FGuid Id = Adapter->GetId(Source);
	for (FName Kind : Kinds)
	{
		for (const FVoxelAssetProduct& Product : Build.Products)
		{
			if (Product.Kind == Kind && (Product.Source == Id || (Adapter->IsPartProduct && Adapter->IsPartProduct(Source, Product))))
			{
				Products.Add(Product);
			}
		}
	}
	return Products;
}

FString FAssetCreationPlan::ResolveTargetRoot(const FAssetCreationTemplate& InTemplate, const FSoftObjectPath& InSource)
{
	const UObject* Source = InSource.TryLoad();
	const FAssetCreationSource* Adapter = Source ? AssetCreation::FindSource(Source->GetClass()) : nullptr;
	return Adapter && Adapter->ResolveRoot ? Adapter->ResolveRoot(*Source, InTemplate.Root) : InTemplate.Root;
}

namespace AssetCreation
{
	bool NormalizeCreationRequest(const FAssetCreationTemplate& Template, bool bInitial, FAssetCreationRequest& Request, FString& OutError)
	{
		if (bInitial && Request.SourceParameters.IsEmpty())
		{
			FAssetCreationRequest Stored;
			Request.SourceParameters = FAssetCreationPlan::ReadSourceRequest(Request.Source, Request.Template, Stored)
				? Stored.SourceParameters : Template.DefaultSourceParameters;
		}
		if (Template.NormalizeRequest && !Template.NormalizeRequest(Request, OutError)) return false;
		if (bInitial)
		{
			for (const auto& Default : Template.Defaults)
			{
				if (!Request.Fields.Contains(Default.Key)) Request.Fields.Add(Default.Key, Default.Value);
			}
		}
		return true;
	}

	bool ResolveCreationPackage(const FAssetCreationTemplate& Template, const FAssetCreationRequest& Request,
		FString& OutPackage, FString& OutError)
	{
		const FString& Name = Request.Name;
		const FString& Relative = Request.RelativePath;
		if (Name.IsEmpty() || Name.Contains(TEXT("/")) || Name.Contains(TEXT("\\")) || Relative.StartsWith(TEXT("/")) ||
			Relative.Contains(TEXT("\\")) || Relative.Contains(TEXT("..")))
		{
			return Fail(OutError, TEXT("Invalid asset name or relative path."));
		}
		OutPackage = FAssetCreationPlan::ResolveTargetRoot(Template, Request.Source) / Relative / (TEXT("DA_") + Name);
		return FPackageName::IsValidLongPackageName(OutPackage) || Fail(OutError, TEXT("Invalid target package: ") + OutPackage);
	}

	bool MatchFailedCreation(const FAssetCreationTemplate& Template, const FAssetCreationRequest& Failed,
		const FAssetCreationRequest& Replacement, const FString& Pending, FGuid& OutId,
		FAssetCreationRequest& OutVerified, FString& OutError)
	{
		if (!Failed.Target.IsNull() || Failed.RequestId.IsValid() || Failed.Template != Replacement.Template ||
			Failed.Source.IsNull() || Failed.Source != Replacement.Source || Failed.Name != Replacement.Name ||
			Failed.RelativePath != Replacement.RelativePath)
		{
			return Fail(OutError, TEXT("Provide the original create request and keep its template, source, name and relative path."));
		}
		OutVerified = Failed;
		if (!CreateStableRequestId(OutVerified, OutId) || Pending != OutId.ToString())
		{
			if (!NormalizeCreationRequest(Template, true, OutVerified, OutError)) return false;
			if (!CreateStableRequestId(OutVerified, OutId)) return Fail(OutError, TEXT("Could not derive the original request ID."));
		}
		if (Pending != OutId.ToString() || (Replacement.RequestId.IsValid() && Replacement.RequestId != OutId) ||
			(Replacement.PublicationId.IsValid() && Replacement.PublicationId != (Failed.PublicationId.IsValid() ? Failed.PublicationId : OutId)))
		{
			return Fail(OutError, TEXT("The original create request does not match the reserved request or publication ID."));
		}
		return true;
	}

	bool CanRecoverReservation(UObject& Target, const FAssetCreationRequest& Request, FString& OutError)
	{
		const FSoftObjectPath Path(&Target);
		IAssetRegistry& Registry = PublicationRegistry();
		if (Registry.IsLoadingAssets()) return Fail(OutError, TEXT("Wait for the Asset Registry scan before recovering a publication."));
		Registry.ScanPathsSynchronous({PublicationRoot(), FPackageName::GetLongPackagePath(Path.GetLongPackageName())}, true);
		const UAssetPublicationCatalog* Catalog = GetPublicationCatalog();
		if (!Catalog || Catalog->GetOutermost()->IsDirty()) return Fail(OutError, TEXT("Recovery requires a saved publication catalog."));
		TArray<FName> Referencers;
		Registry.GetReferencers(Target.GetOutermost()->GetFName(), Referencers);
		if (!Referencers.IsEmpty()) return Fail(OutError, TEXT("The reserved target is referenced by ") + Referencers[0].ToString());
		TMap<FGuid, UAssetPublicationRecord*> Records;
		if (!FindPublicationAssets(Records, OutError)) return false;
		for (const auto& Entry : Records)
		{
			const UAssetPublicationRecord& Record = *Entry.Value;
			const auto MatchesTarget = [&Path](const TSoftObjectPtr<UObject>& Output)
			{
				return CanonicalReference(Output.ToSoftObjectPath()) == Path;
			};
			if (Entry.Key == Request.PublicationId || Record.Request.RequestId == Request.RequestId ||
				Record.Identity == Target.GetPrimaryAssetId().ToString() || CanonicalReference(Record.Request.Target) == Path ||
				CanonicalReference(Record.Request.Source) == Path || Algo::AnyOf(Record.Outputs, MatchesTarget) ||
				Algo::AnyOf(Record.OwnedOutputs, MatchesTarget) || Algo::AnyOf(Record.Request.Slots, [&Path](const auto& Slot)
				{
					return CanonicalReference(Slot.Value.Source) == Path || CanonicalReference(Slot.Value.Product) == Path;
				}))
			{
				return Fail(OutError, TEXT("The reserved target or publication identity is already registered: ") + Record.GetPathName());
			}
		}
		return !HasPublicationAsset(FSoftObjectPath(PublicationRoot() / Request.PublicationId.ToString(EGuidFormats::Digits) +
			TEXT(".") + Request.PublicationId.ToString(EGuidFormats::Digits))) ||
			Fail(OutError, TEXT("The publication record path is already occupied."));
	}
}

bool FAssetCreationPlan::Preview(const FAssetCreationRequest& InRequest, FAssetCreationPlan& OutPlan, FString& OutError)
{
	return PreviewInternal(InRequest, nullptr, OutPlan, OutError);
}

bool FAssetCreationPlan::PreviewReservationRecovery(const FAssetCreationRequest& InFailedCreation,
	const FAssetCreationRequest& InReplacement, FAssetCreationPlan& OutPlan, FString& OutError)
{
	return PreviewInternal(InReplacement, &InFailedCreation, OutPlan, OutError);
}

namespace AssetCreation
{
	void CollectPublicationOutputs(const FAssetCreationTemplate& InTemplate, UObject& InTarget, TArray<FString>& OutPackages);

	TSharedRef<FJsonObject> CompletionRecord(const FAssetCreationPlan& Plan)
	{
		TSharedRef<FJsonObject> Record = RequestJson(Plan.Request);
		Record->SetNumberField(TEXT("version"), Plan.Version);
		if (!Plan.Request.Source.IsNull()) Record->SetStringField(TEXT("sourceHash"), Plan.SourceHash);
		if (!Plan.InputHash.IsEmpty()) Record->SetStringField(TEXT("inputHash"), Plan.InputHash);
		Record->SetStringField(TEXT("identity"), Plan.Identity.ToString());
		Record->SetStringField(TEXT("target"), Plan.Package + TEXT(".") + FPackageName::GetLongPackageAssetName(Plan.Package));
		TSharedRef<FJsonObject> ManagedFields = MakeShared<FJsonObject>();
		for (const auto& Entry : Plan.Managed) ManagedFields->SetStringField(Entry.Key.ToString(), Entry.Value);
		Record->SetObjectField(TEXT("managed"), ManagedFields);
		return Record;
	}

	// UE moves fix native soft references, but not the newline-delimited package names in target metadata.
	bool PlanHistoricalOutputs(FAssetCreationPlan& Plan, const FAssetCreationTemplate& Template, UObject& Target,
		const UAssetPublicationRecord* Previous, FString& Error)
	{
		FMetaData& Metadata = Target.GetOutermost()->GetMetaData();
		const auto Record = CompletionRecord(Plan);
		const bool bReuse = (!Plan.bFieldsChanged && MatchesRecord(Plan.PreviousRecord, Record) &&
			Metadata.GetValue(&Target, PendingKey).IsEmpty()) || MatchesRecord(Metadata.GetValue(&Target, PreparedKey), Record);
		Metadata.GetValue(&Target, OwnedOutputsKey).ParseIntoArrayLines(Plan.HistoricalOwned);
		TArray<FString> Stored;
		Metadata.GetValue(&Target, OutputsKey).ParseIntoArrayLines(Stored);
		TArray<FString> Live;
		if (Previous && Previous->Request.PublicationId == Plan.Request.PublicationId &&
			Previous->Request.Template == Plan.Request.Template && Previous->Identity == Plan.Identity.ToString() &&
			CanonicalReference(Previous->Request.Target) == FSoftObjectPath(&Target) &&
			CanonicalReference(Previous->Request.Source) == CanonicalReference(Plan.Request.Source))
		{
			CollectPublicationOutputs(Template, Target, Live);
		}
		TArray<FString> Moved;
		for (const FString& Old : Stored)
		{
			const FString Leaf = FPackageName::GetLongPackageAssetName(Old);
			const FSoftObjectPath Path(Old + TEXT(".") + Leaf);
			const FString Redirect = CanonicalReference(Path).GetLongPackageName();
			if (Redirect == Old && FPackageName::DoesPackageExist(Old))
			{
				if (bReuse) Plan.HistoricalOutputs.AddUnique(Old);
				continue;
			}
			// After redirector fixup require a unique, same-name destination in BOTH the publication
			// record and the saved definition's dependency graph. Never adopt a global name match.
			TArray<FString> Matches;
			if (!Live.IsEmpty() && !Previous->GetOutermost()->IsDirty())
			{
				for (const auto& Output : Previous->Outputs)
				{
					const FString Candidate = CanonicalReference(Output.ToSoftObjectPath()).GetLongPackageName();
					if ((Redirect != Old ? Candidate == Redirect : FPackageName::GetLongPackageAssetName(Candidate) == Leaf) &&
						Live.Contains(Candidate) && !Stored.Contains(Candidate) && FPackageName::DoesPackageExist(Candidate) &&
						(!Plan.HistoricalOwned.Contains(Old) || (Previous->bOwnershipKnown && Plan.PreviousOwnedPackages.Contains(FName(*Candidate)))))
						Matches.AddUnique(Candidate);
				}
			}
			if (Matches.Num() != 1 || Moved.Contains(Matches[0]))
			{
				if (bReuse || !Matches.IsEmpty() || Redirect != Old)
					return Fail(Error, TEXT("Cannot verify a unique published destination for historical output: ") + Old);
				continue; // A changed request may regenerate a missing output.
			}
			const FString& Destination = Matches[0];
			Moved.Add(Destination);
			if (bReuse) Plan.HistoricalOutputs.AddUnique(Destination);
			if (Plan.HistoricalOwned.Remove(Old)) Plan.HistoricalOwned.AddUnique(Destination);
			Plan.Steps.Add(TEXT("Resolve moved output ") + Old + TEXT(" -> ") + Destination);
		}
		if (bReuse) CollectPublicationOutputs(Template, Target, Plan.HistoricalOutputs);
		Plan.bRepairOutputMetadata = bReuse && !Moved.IsEmpty();
		if (!Moved.IsEmpty())
		{
			FPackageReadback Disk(Moved);
			for (const FString& Name : Moved)
			{
				UObject* Output = Disk.Read(Name);
				UObject* Current = FSoftObjectPath(Name + TEXT(".") + FPackageName::GetLongPackageAssetName(Name)).TryLoad();
				if (!Output || !Current || Current->GetOutermost()->IsDirty() || Output->GetClass() != Current->GetClass())
					return Fail(Error, TEXT("Cannot independently verify moved publication output: ") + Name);
			}
		}
		return true;
	}
}

bool FAssetCreationPlan::PreviewInternal(const FAssetCreationRequest& InRequest, const FAssetCreationRequest* InFailedCreation,
	FAssetCreationPlan& OutPlan, FString& OutError)
{
	using namespace AssetCreation;
	OutPlan = {};
	OutError.Reset();
	const FAssetCreationTemplate* Template = FindTemplate(InRequest.Template);
	if (!Template) return Fail(OutError, TEXT("Unknown template: ") + InRequest.Template.ToString());
	if (!IsInGameThread() || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return Fail(OutError, TEXT("Stop PIE before creating assets."));
	}
	OutPlan.Request = InRequest;
	OutPlan.bExplicitPublicationId = InRequest.PublicationId.IsValid();
	OutPlan.bCreate = InRequest.Target.IsNull();
	if (InFailedCreation && (OutPlan.bCreate || !Template->PrepareProducts ||
		!FPackageName::IsValidObjectPath(InRequest.Target.ToString()) || !InRequest.Target.GetSubPathString().IsEmpty()))
	{
		return Fail(OutError, TEXT("Recovery requires a product-producing template and the existing top-level target."));
	}
	if (!NormalizeCreationRequest(*Template, OutPlan.bCreate || InFailedCreation, OutPlan.Request, OutError)) return false;
	if (!OutPlan.Request.RequestId.IsValid() && !InFailedCreation)
	{
		if (OutPlan.bCreate)
		{
			if (!CreateStableRequestId(OutPlan.Request, OutPlan.Request.RequestId))
				return Fail(OutError, TEXT("Could not derive a stable request ID for asset creation."));
		}
		else OutPlan.Request.RequestId = FGuid::NewGuid();
	}
	if (!OutPlan.Request.PublicationId.IsValid() && !InFailedCreation) OutPlan.Request.PublicationId = OutPlan.Request.RequestId;
	OutPlan.Version = Template->Version;
	UObject* Existing = nullptr;
	bool bResumingPreparedRequest = false;
	FAssetCreationRequest PreparedRequest;
	auto ReadExistingRequest = [](UObject& InAsset, FAssetCreationRequest& OutRequest, FString& OutError, bool& bOutPrepared)
	{
		bOutPrepared = false;
		FMetaData& Metadata = InAsset.GetOutermost()->GetMetaData();
		const FString Pending = Metadata.GetValue(&InAsset, AssetCreation::PendingKey);
		if (Pending.IsEmpty()) return FAssetCreationPlan::ReadRequest(InAsset, OutRequest, OutError);
		const FString& Prepared = Metadata.GetValue(&InAsset, AssetCreation::PreparedKey);
		TSharedPtr<FJsonObject> Record;
		if (Prepared.IsEmpty() || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Prepared), Record) || !Record.IsValid())
			return AssetCreation::Fail(OutError, TEXT("The pending publication has no readable prepared request: ") + InAsset.GetPathName());
		bOutPrepared = true;
		return FAssetCreationPlan::Parse(AssetCreation::Json(Record.ToSharedRef()), OutRequest, OutError);
	};
	if (OutPlan.bCreate)
	{
		if (!ResolveCreationPackage(*Template, OutPlan.Request, OutPlan.Package, OutError)) return false;
		if (FPackageName::DoesPackageExist(OutPlan.Package) || FindPackage(nullptr, *OutPlan.Package))
		{
			const FSoftObjectPath Target(OutPlan.Package + TEXT(".") + FPackageName::GetLongPackageAssetName(OutPlan.Package));
			if (const UObject* Ready = Target.TryLoad(); Ready && Ready->GetOutermost()->GetMetaData().GetValue(Ready, PendingKey) == OutPlan.Request.RequestId.ToString())
			{
				FAssetCreationRequest Retry = OutPlan.Request;
				Retry.Target = Target;
				return Preview(Retry, OutPlan, OutError);
			}
			return Fail(OutError, TEXT("Create target name conflicts with an existing asset: ") + OutPlan.Package);
		}
	}
	else
	{
		Existing = InRequest.Target.TryLoad();
		if (!Existing || !Existing->IsAsset() || !Existing->IsA(Template->DefinitionClass) || Existing->GetOutermost()->IsDirty())
		{
			return Fail(OutError, TEXT("Update requires a saved definition of this template's type: ") + InRequest.Target.ToString());
		}
		OutPlan.Package = Existing->GetOutermost()->GetName();
		FMetaData& Metadata = Existing->GetOutermost()->GetMetaData();
		const FString Pending = Metadata.GetValue(Existing, PendingKey);
		if (InFailedCreation)
		{
			FString OriginalPackage;
			FGuid OriginalId;
			if (Pending.IsEmpty() || !Metadata.GetValue(Existing, PreparedKey).IsEmpty() ||
				!Metadata.GetValue(Existing, RecordKey).IsEmpty() || !Metadata.GetValue(Existing, OutputsKey).IsEmpty() ||
				!Metadata.GetValue(Existing, OwnedOutputsKey).IsEmpty() || !Metadata.GetValue(Existing, OwnershipKey).IsEmpty())
			{
				return Fail(OutError, TEXT("The target must be a reservation without prepared, completed or owned outputs."));
			}
			if (InRequest.Target != FSoftObjectPath(Existing) || Existing->GetClass() != Template->DefinitionClass ||
				!ResolveCreationPackage(*Template, *InFailedCreation, OriginalPackage, OutError) ||
				OriginalPackage != OutPlan.Package || !Existing->GetPrimaryAssetId().IsValid() ||
				Existing->GetPrimaryAssetId().PrimaryAssetName != Existing->GetFName())
			{
				return Fail(OutError, TEXT("The reserved target does not have the original package and primary asset identity."));
			}
			if (!MatchFailedCreation(*Template, *InFailedCreation, OutPlan.Request, Pending, OriginalId,
				OutPlan.FailedCreationRequest, OutError)) return false;
			OutPlan.Request.RequestId = OriginalId;
			OutPlan.Request.PublicationId = InFailedCreation->PublicationId.IsValid() ? InFailedCreation->PublicationId : OriginalId;
			if (!CanRecoverReservation(*Existing, OutPlan.Request, OutError)) return false;
			OutPlan.VerifiedFailedCreateJson = Json(RequestJson(OutPlan.FailedCreationRequest));
			OutPlan.bExplicitPublicationId = true;
			OutPlan.bResumeReservation = true;
		}
		else if (!Pending.IsEmpty() && Metadata.GetValue(Existing, PreparedKey).IsEmpty() &&
			!Metadata.GetValue(Existing, ReservationKey).IsEmpty())
		{
			FString OriginalPackage;
			if (Pending != OutPlan.Request.RequestId.ToString() ||
				!Parse(Metadata.GetValue(Existing, ReservationKey), PreparedRequest, OutError) ||
				PreparedRequest.RequestId != OutPlan.Request.RequestId || PreparedRequest.PublicationId != OutPlan.Request.PublicationId ||
				!ResolveCreationPackage(*Template, PreparedRequest, OriginalPackage, OutError) || OriginalPackage != OutPlan.Package ||
				!Metadata.GetValue(Existing, RecordKey).IsEmpty())
				return Fail(OutError, TEXT("Another request owns the reserved publication: ") + OutPlan.Package);
			OutPlan.bResumeReservation = true;
		}
		else if (!Pending.IsEmpty())
		{
			bool bPrepared = false;
			if (Pending != OutPlan.Request.RequestId.ToString() || !ReadExistingRequest(*Existing, PreparedRequest, OutError, bPrepared) ||
				!bPrepared || PreparedRequest.RequestId != OutPlan.Request.RequestId || !SameCreateRequest(PreparedRequest, OutPlan.Request))
				return Fail(OutError, TEXT("A different or unreadable publication is pending for ") + OutPlan.Package);
			bResumingPreparedRequest = true;
		}
		if (!OutPlan.bResumeReservation && !InRequest.PublicationId.IsValid())
		{
			FAssetCreationRequest Stored;
			FString Error;
			if (!bResumingPreparedRequest && ReadRequest(*Existing, Stored, Error))
			{
				if (Stored.Template == OutPlan.Request.Template && Stored.Source == OutPlan.Request.Source)
				{
					OutPlan.Request.RelativePath = Stored.RelativePath;
				}
				OutPlan.Request.PublicationId = Stored.PublicationId.IsValid() ? Stored.PublicationId : Stored.RequestId;
				if (!OutPlan.Request.PublicationId.IsValid()) OutPlan.Request.PublicationId = FGuid::NewGuid();
			}
		}
		else if (!OutPlan.bResumeReservation && bResumingPreparedRequest)
		{
			const FGuid ExistingId = PreparedRequest.PublicationId.IsValid() ? PreparedRequest.PublicationId : PreparedRequest.RequestId;
			if (!ExistingId.IsValid() || ExistingId != OutPlan.Request.PublicationId)
				return Fail(OutError, TEXT("The pending publication ID does not match the selected target."));
		}
		else if (!OutPlan.bResumeReservation)
		{
			FAssetCreationRequest Stored;
			FString Error;
			if (!ReadRequest(*Existing, Stored, Error))
				return Fail(OutError, TEXT("Republishing requires a readable publication record: ") + Error);

			const FGuid ExistingId = Stored.PublicationId.IsValid() ? Stored.PublicationId : Stored.RequestId;
			if (!ExistingId.IsValid() || ExistingId != InRequest.PublicationId)
				return Fail(OutError, TEXT("The publication GUID does not match the selected target."));
			if (Stored.Template != InRequest.Template || Stored.Name != InRequest.Name ||
				Stored.RelativePath != InRequest.RelativePath)
				return Fail(OutError, TEXT("The template, asset name and relative path cannot change when republishing."));
			if (Stored.Source != InRequest.Source &&
				(!Template->CanMigrateSource || !Template->CanMigrateSource(Stored, InRequest)))
				return Fail(OutError, TEXT("The source cannot change without a verified publication migration."));
		}
		if (!Pending.IsEmpty() && Pending != OutPlan.Request.RequestId.ToString())
			return Fail(OutError, TEXT("Another publication is pending for ") + OutPlan.Package);
	}
	const FName AssetName(*FPackageName::GetLongPackageAssetName(OutPlan.Package));
	TStrongObjectPtr<UObject> Candidate(Existing ? DuplicateObject<UObject>(Existing, GetTransientPackage()) :
		NewObject<UObject>(GetTransientPackage(), Template->DefinitionClass));
	UObject* Baseline = Existing ? Existing : Template->DefinitionClass->GetDefaultObject();
	OutPlan.Identity = Baseline->GetPrimaryAssetId();
	if (!Existing && OutPlan.Identity.PrimaryAssetType.IsValid())
	{
		OutPlan.Identity.PrimaryAssetName = AssetName;
	}
	if (!OutPlan.Identity.IsValid() && Template->DefinitionClass->IsChildOf(UPrimaryDataAsset::StaticClass())) return Fail(OutError, TEXT("Definition has no valid primary asset identity."));
	if (!Existing && OutPlan.Identity.IsValid())
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.SearchAllAssets(true);
		TArray<FAssetData> Definitions;
		Registry.GetAssetsByClass(UDataAsset::StaticClass()->GetClassPathName(), Definitions, true);
		for (const FAssetData& Entry : Definitions)
		{
			if (Entry.GetPrimaryAssetId() == OutPlan.Identity)
			{
				return Fail(OutError, TEXT("Primary asset ID already belongs to ") + Entry.GetObjectPathString());
			}
		}
	}
	const UAssetPublicationRecord* PreviousPublication = nullptr;
	TSharedPtr<FJsonObject> Record;
	if (Existing)
	{
		OutPlan.PreviousRecord = Existing->GetOutermost()->GetMetaData().GetValue(Existing, RecordKey);
		if (!OutPlan.PreviousRecord.IsEmpty() && !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(OutPlan.PreviousRecord), Record))
		{
			return Fail(OutError, TEXT("Unreadable creation record: ") + OutPlan.Package);
		}
		if (Record)
		{
			FGuid PreviousId;
			FString Id;
			if (Record->TryGetStringField(TEXT("publicationId"), Id) && FGuid::Parse(Id, PreviousId))
			{
				TMap<FGuid, UAssetPublicationRecord*> Publications;
				if (GetPublicationCatalog() && !FindPublicationAssets(Publications, OutError)) return false;
				if (const UAssetPublicationRecord* Previous = Publications.FindRef(PreviousId))
				{
					PreviousPublication = Previous;
					OutPlan.PreviousPublicationRecordPackage = Previous->GetOutermost()->GetFName();
					for (const auto& Output : Previous->OwnedOutputs)
					{
						if (Previous->bOwnershipKnown)
						{
							OutPlan.PreviousOwnedPackages.Add(CanonicalReference(Output.ToSoftObjectPath()).GetLongPackageFName());
						}
					}
				}
				else if (!GetPublicationCatalog() && Existing->GetOutermost()->GetMetaData().GetValue(Existing, OwnershipKey) == TEXT("1"))
				{
					TArray<FString> Owned;
					Existing->GetOutermost()->GetMetaData().GetValue(Existing, OwnedOutputsKey).ParseIntoArrayLines(Owned);
					for (const FString& Output : Owned) OutPlan.PreviousOwnedPackages.Add(FName(*Output));
				}
			}
		}
		if (bResumingPreparedRequest)
		{
			const FString& Prepared = Existing->GetOutermost()->GetMetaData().GetValue(Existing, PreparedKey);
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Prepared), Record) || !Record.IsValid())
				return Fail(OutError, TEXT("Unreadable prepared creation record: ") + OutPlan.Package);
		}
	}
	const TSharedPtr<FJsonObject>* PreviousFields = nullptr;
	if (Record && Record->TryGetObjectField(TEXT("managed"), PreviousFields))
	{
		for (const auto& Value : (*PreviousFields)->Values) OutPlan.Managed.Add(FName(*Value.Key), Value.Value->AsString());
	}
	TMap<FSoftObjectPath, FAssetCreationSourceState> ValidatedSources;
	if (!InRequest.Source.IsNull())
	{
		UObject* Source = InRequest.Source.TryLoad();
		if (!Source || (Template->SourceClass && !Source->IsA(Template->SourceClass) && !(Template->AlternateSourceClass && Source->IsA(Template->AlternateSourceClass))) || !Template->ValidateSource)
			return Fail(OutError, TEXT("The selected source is missing or unsupported by the template: ") + InRequest.Source.ToString());
		FAssetCreationSourceState State;
		if (!Template->ValidateSource(*Source, State, OutError))
			return Fail(OutError, InRequest.Source.ToString() + TEXT(": ") + OutError);
		if (!State.Revision.IsValid() && State.Hash.IsEmpty())
			return Fail(OutError, TEXT("The source adapter did not provide a revision or content hash."));
		ValidatedSources.Add(InRequest.Source, State);
		if (InRequest.Build.IsValid() && InRequest.Build != State.Build) return Fail(OutError, TEXT("Selected source build is stale."));
		OutPlan.Request.Build = State.Build;
		OutPlan.SourceRevision = State.Revision;
		OutPlan.SourceHash = State.Hash;
		if ((OutPlan.bCreate || OutPlan.bResumeReservation) && Template->InitializeSourceFields &&
			!Template->InitializeSourceFields(*Source, OutPlan.Request, OutError)) return false;
		if (Template->InspectSource && !Template->InspectSource(*Source, OutPlan.Request, OutPlan.Steps, OutError)) return false;
		if (Template->FingerprintInputs && !Template->FingerprintInputs(*Source, OutPlan.Request, OutPlan.InputHash, OutError)) return false;
	}
	TMap<FName, FString> Fields = OutPlan.Request.Fields;
	for (const auto& Input : OutPlan.Request.Slots)
	{
		if (!Template->ProductSlots.Contains(Input.Key)) return Fail(OutError, TEXT("Unknown product slot: ") + Input.Key.ToString());
	}
	for (const auto& Slot : Template->ProductSlots)
	{
		const FAssetCreationSlot* Bound = OutPlan.Request.Slots.Find(Slot.Key);
		if (Fields.Contains(Slot.Key))
		{
			if (Bound) return Fail(OutError, TEXT("Choose either a direct value or a source binding for ") + Slot.Key.ToString());
			continue;
		}
		const FSoftObjectPath SourcePath = Bound && !Bound->Source.IsNull() ? Bound->Source : InRequest.Source;
		if (SourcePath.IsNull() && !Bound) continue;
		UObject* Source = SourcePath.TryLoad();
		const FAssetCreationSource* Adapter = Source ? FindSource(Source->GetClass()) : nullptr;
		if (!Adapter)
		{
			if (!Bound) continue;
			return Fail(OutError, TEXT("Missing or unsupported build source: ") + SourcePath.ToString());
		}
		FAssetCreationSourceState* State = ValidatedSources.Find(SourcePath);
		if (!State)
		{
			FAssetCreationSourceState SlotState;
			if (!Adapter->Validate(*Source, SlotState, OutError)) return false;
			State = &ValidatedSources.Add(SourcePath, SlotState);
		}
		const FGuid SourceId = Adapter->GetId(*Source);
		if (Bound && Bound->Build.IsValid() && Bound->Build != State->Build)
			return Fail(OutError, TEXT("Selected build is stale for ") + Slot.Key.ToString());
		const TArray<FVoxelAssetProduct> Products = GetSlotProducts(*Source, Slot.Value);
		const FVoxelAssetProduct* Selected = nullptr;
		if (Bound && !Bound->Product.IsNull())
		{
			Selected = Products.FindByPredicate([Bound](const FVoxelAssetProduct& Entry) { return Entry.Asset == Bound->Product; });
			if (!Selected) return Fail(OutError, TEXT("Selected product is unavailable or incompatible for ") + Slot.Key.ToString());
		}
		else
		{
			// Part meshes are explicit choices; they are not a default for the whole asset.
			const TArray<FVoxelAssetProduct> Defaults = Products.FilterByPredicate([SourceId](const FVoxelAssetProduct& Product)
			{
				return Product.Source == SourceId;
			});
			if (Defaults.Num() > 1 && Defaults[1].Kind == Defaults[0].Kind)
			{
				OutPlan.Conflicts.Add(Slot.Key, TEXT("Select one compatible product"));
				continue;
			}
			if (!Defaults.IsEmpty())
			{
				Selected = Products.FindByPredicate([&Defaults](const FVoxelAssetProduct& Product)
				{
					return Product.Asset == Defaults[0].Asset;
				});
			}
		}
		if (Bound && !Selected) return Fail(OutError, TEXT("No compatible product for ") + Slot.Key.ToString());
		if (Selected)
		{
			if (!Template->SourceOnlySlots.Contains(Slot.Key)) Fields.Add(Slot.Key, Selected->Asset.ToString());
			OutPlan.Steps.Add(FString::Printf(TEXT("Bind %s  %s  [%s]"), *Slot.Key.ToString(), *Selected->Asset.ToString(), *Selected->Kind.ToString()));
		}
		if (Bound)
		{
			OutPlan.SlotRevisions.Add(Slot.Key, State->Revision);
			FAssetCreationSlot& Resolved = OutPlan.Request.Slots.FindChecked(Slot.Key);
			Resolved.Build = State->Build;
			Resolved.SourceHash = State->Hash;
		}
	}
	TMap<UObject*, TStrongObjectPtr<UObject>> Copies;
	for (const auto& Entry : Fields)
	{
		UObject* Owner = Template->FieldOwner ? Template->FieldOwner(*Baseline, Entry.Key) : Baseline;
		UObject* Draft = Candidate.Get();
		if (Owner != Baseline)
		{
			if (Owner->GetOutermost()->IsDirty()) return Fail(OutError, TEXT("Unsaved related definition: ") + Owner->GetPathName());
			TStrongObjectPtr<UObject>& Copy = Copies.FindOrAdd(Owner);
			if (!Copy.IsValid()) Copy.Reset(DuplicateObject<UObject>(Owner, GetTransientPackage()));
			Draft = Copy.Get();
			OutPlan.RelatedOwners.Add(Entry.Key, FSoftObjectPath(Owner));
		}
		FCreationField BeforeField;
		FCreationField AfterField;
		if (!Template->Fields.Contains(Entry.Key) || !BeforeField.Find(*Owner, Entry.Key) || !AfterField.Find(*Draft, Entry.Key))
		{
			return Fail(OutError, TEXT("Unknown template field: ") + Entry.Key.ToString());
		}
		const FString CurrentValue = BeforeField.Read(*Owner);
		if (!AfterField.Write(*Draft, Entry.Value)) return Fail(OutError, TEXT("Invalid value for ") + Entry.Key.ToString());
		const FString ManagedValue = CastField<FTextProperty>(AfterField.Property) ? Entry.Value : AfterField.Read(*Draft);
		const bool bMatchesCurrent = BeforeField.Matches(*Owner, ManagedValue);
		FString ProposedValue = bMatchesCurrent ? CurrentValue : ManagedValue;
		bool bPreserved = false;
		const TSharedPtr<FJsonObject>* ManagedFields = nullptr;
		FString Previous;
		const bool bHasManagedBaseline = Record && Record->TryGetObjectField(TEXT("managed"), ManagedFields) &&
			(*ManagedFields)->TryGetStringField(Entry.Key.ToString(), Previous);
		const bool bCurrentDiffersFromPrevious = bHasManagedBaseline && !BeforeField.Matches(*Owner, Previous);
		const bool bProposalDiffersFromPrevious = bHasManagedBaseline && !AfterField.Matches(*Draft, Previous);
		if (!bMatchesCurrent)
		{
			if (InRequest.KeepCurrent.Contains(Entry.Key) ||
				(bCurrentDiffersFromPrevious && !bProposalDiffersFromPrevious && !InRequest.Overwrite.Contains(Entry.Key)))
			{
				bPreserved = true;
				ProposedValue = CurrentValue;
				AfterField.Write(*Draft, ProposedValue);
			}
			else if (!InRequest.Overwrite.Contains(Entry.Key) &&
				((!OutPlan.bCreate && !OutPlan.bResumeReservation && !bHasManagedBaseline) || bCurrentDiffersFromPrevious))
			{
				OutPlan.Conflicts.Add(Entry.Key, bHasManagedBaseline
					? TEXT("Manual edit conflicts with the requested update")
					: TEXT("The prior managed value is unknown; choose whether to keep or replace the current value"));
			}
		}
		if (!bPreserved) OutPlan.Managed.Add(Entry.Key, ManagedValue);
		OutPlan.bFieldsChanged |= !bPreserved && !bMatchesCurrent;
		OutPlan.Before.Add(Entry.Key, CurrentValue);
		OutPlan.After.Add(Entry.Key, ProposedValue);
		const TCHAR* Status = OutPlan.Conflicts.Contains(Entry.Key) ? TEXT("Conflict") : bPreserved ? TEXT("Keep") : bMatchesCurrent ? TEXT("Reuse") : TEXT("Update");
		OutPlan.Steps.Add(FString::Printf(TEXT("%s %s  %s -> %s"), Status, *Entry.Key.ToString(), *CurrentValue, *ProposedValue));
	}
	if (!OutPlan.Conflicts.IsEmpty())
	{
		TArray<FString> Messages;
		for (const auto& Conflict : OutPlan.Conflicts) Messages.Add(Conflict.Value + TEXT(": ") + Conflict.Key.ToString());
		return Fail(OutError, FString::Join(Messages, TEXT("\n")));
	}
	for (FName Name : Template->RequiredSlots)
	{
		FCreationField Field;
		if (!Field.Find(*Candidate, Name) || Field.Read(*Candidate).IsEmpty() || Field.Read(*Candidate) == TEXT("None"))
		{
			return Fail(OutError, TEXT("Missing required slot: ") + Name.ToString());
		}
	}
	// Validate the same generated data that Execute will write, on the transient
	// candidate. Existing definitions may not yet contain a published model.
	if (Template->ApplyGeneratedFields && !OutPlan.Request.Source.IsNull())
	{
		UObject* GeneratedSource = InRequest.Source.TryLoad();
		if (!GeneratedSource || !Template->ApplyGeneratedFields(*GeneratedSource, OutPlan.Request, *Candidate, OutError)) return false;
	}
	if (Template->ValidatePreview)
	{
		if (!Template->ValidatePreview(*Candidate, OutPlan.Request, OutError)) return false;
	}
	if (OutPlan.bResumeReservation && !InFailedCreation && !SameCreateRequest(PreparedRequest, OutPlan.Request))
	{
		return Fail(OutError, TEXT("The reserved publication must be resumed with its original request."));
	}
	if (InFailedCreation)
	{
		if (!OutPlan.RelatedOwners.IsEmpty())
			return Fail(OutError, TEXT("A reserved publication cannot write fields on other assets."));
		const FString Filename = FPackageName::LongPackageNameToFilename(OutPlan.Package, FPackageName::GetAssetPackageExtension());
		for (const TCHAR* Extension : {TEXT("uexp"), TEXT("ubulk"), TEXT("uptnl"), TEXT("m.ubulk"), TEXT("upayload")})
		{
			if (IFileManager::Get().FileExists(*FPaths::ChangeExtension(Filename, Extension)))
				return Fail(OutError, TEXT("Reservation recovery requires a definition in a single package file."));
		}
		const FString TargetHash = FAssetBuildFiles::PackageHash(OutPlan.Package);
		if (TargetHash.IsEmpty()) return Fail(OutError, TEXT("The reserved package could not be read from disk."));
		FString Inputs;
		AppendRequestIdentityPart(Inputs, TargetHash);
		AppendRequestIdentityPart(Inputs, OutPlan.Identity.ToString());
		AppendRequestIdentityPart(Inputs, OutPlan.SourceHash);
		AppendRequestIdentityPart(Inputs, OutPlan.InputHash);
		AppendRequestIdentityPart(Inputs, Json(RequestJson(OutPlan.Request)));
		const FTCHARToUTF8 Bytes(*Inputs);
		OutPlan.ReservationRecoveryHash = FSHA1::HashBuffer(Bytes.Get(), Bytes.Length()).ToString();
	}
	else if (Template->Validate && !Template->Validate(*Candidate, OutError)) return false;
	if (Existing && !PlanHistoricalOutputs(OutPlan, *Template, *Existing, PreviousPublication, OutError)) return false;
	OutPlan.Steps.Insert((Existing ? TEXT("Update ") : TEXT("Create ")) + OutPlan.Package + TEXT("  ") + OutPlan.Identity.ToString(), 0);
	return true;
}

void FAssetCreationPlan::MarkReservedTarget(UObject& Target) const
{
	using namespace AssetCreation;
	FMetaData& Metadata = Target.GetOutermost()->GetMetaData();
	Metadata.SetValue(&Target, PendingKey, *Request.RequestId.ToString());
	Metadata.SetValue(&Target, ReservationKey, *Json(RequestJson(Request)));
}

namespace AssetCreation
{
	void CollectPublicationOutputs(const FAssetCreationTemplate& InTemplate, UObject& InTarget, TArray<FString>& OutPackages)
	{
		if (InTemplate.CollectOutputs)
		{
			InTemplate.CollectOutputs(InTarget, OutPackages);
		}
		if (!InTemplate.Fields.Contains(TEXT("Icon")))
		{
			return;
		}
		FCreationField Icon;
		if (Icon.Find(InTarget, TEXT("Icon")))
		{
			const FObjectPropertyBase* Property = CastField<FObjectPropertyBase>(Icon.Property);
			const UTexture2D* Texture = Property ? Cast<UTexture2D>(Property->GetObjectPropertyValue(Icon.Value)) : nullptr;
			if (Texture && Texture->GetOutermost() != InTarget.GetOutermost())
			{
				const FString Package = Texture->GetOutermost()->GetName();
				const FString IconRoot = FPackageName::GetPackageMountPoint(InTarget.GetOutermost()->GetName(), false).ToString() / TEXT("Textures/Icon/");
				if (Package.StartsWith(IconRoot) && FPackageName::DoesPackageExist(Package))
				{
					OutPackages.AddUnique(Package);
				}
			}
		}
	}
}

bool FAssetCreationPlan::Execute(FString& OutResult, TMap<FString, FString>* OutPackages) const
{
	using namespace AssetCreation;
	TMap<FString, FString> Packages;
	Packages.Add(Package, TEXT("Pending"));
	for (const auto& Related : RelatedOwners) Packages.Add(Related.Value.GetLongPackageName(), TEXT("Pending"));
	ON_SCOPE_EXIT
	{
		if (OutPackages) *OutPackages = Packages;
		TArray<FString> Names;
		Packages.GetKeys(Names);
		Names.Sort();
		for (const FString& Name : Names) OutResult += TEXT("\n  ") + Packages[Name] + TEXT(" ") + Name;
	};
	auto Reject = [&](const FString& Name, const FString& Reason)
	{
		Packages.Add(Name, TEXT("Failed"));
		return Fail(OutResult, Reason);
	};
	FAssetCreationPlan Current;
	FAssetCreationRequest RecheckRequest = Request;
	if (!bExplicitPublicationId) RecheckRequest.PublicationId.Invalidate();
	const bool bRecovering = !ReservationRecoveryHash.IsEmpty();
	if (!PreviewInternal(RecheckRequest, bRecovering ? &FailedCreationRequest : nullptr, Current, OutResult)) return false;
	if (Current.SourceRevision != SourceRevision || Current.SourceHash != SourceHash || Current.InputHash != InputHash || Current.Version != Version ||
		Current.Package != Package || Current.Identity != Identity || Current.PreviousRecord != PreviousRecord ||
		Current.PreviousPublicationRecordPackage != PreviousPublicationRecordPackage ||
		Current.HistoricalOutputs != HistoricalOutputs || Current.HistoricalOwned != HistoricalOwned ||
		Current.bRepairOutputMetadata != bRepairOutputMetadata ||
		Current.bResumeReservation != bResumeReservation || Current.ReservationRecoveryHash != ReservationRecoveryHash ||
		!Current.SlotRevisions.OrderIndependentCompareEqual(SlotRevisions) ||
		!Current.RelatedOwners.OrderIndependentCompareEqual(RelatedOwners) || !Current.Before.OrderIndependentCompareEqual(Before) ||
		!Current.After.OrderIndependentCompareEqual(After))
		return Reject(Package, TEXT("Inputs or target changed since preview. Preview again."));

	const FAssetCreationTemplate* Template = FindTemplate(Request.Template);
	const FName AssetName(*FPackageName::GetLongPackageAssetName(Package));
	TSharedRef<FJsonObject> Record = CompletionRecord(*this);
	const FString NewRecord = Json(Record);
	UObject* Target = Request.Target.ResolveObject();
	FString ReservedFilename;
	TArray64<uint8> ReservedFile;
	TArray<uint8> ReservedObject;
	TMap<FName, FString> ReservedMetadata;
	TArray<FString> NewRecoveryOutputs;
	bool bRecoveryCommitted = false;
	if (bRecovering)
	{
		ReservedFilename = FPackageName::LongPackageNameToFilename(Package, FPackageName::GetAssetPackageExtension());
		if (!Target || !FFileHelper::LoadFileToArray(ReservedFile, *ReservedFilename))
			return Reject(Package, TEXT("Could not snapshot the reserved package."));
		FObjectWriter Writer(Target, ReservedObject);
		if (const TMap<FName, FString>* Values = FMetaData::GetMapForObject(Target)) ReservedMetadata = *Values;
	}
	ON_SCOPE_EXIT
	{
		if (bRecovering && !bRecoveryCommitted && Target)
		{
			FString Error;
			TArray64<uint8> CurrentFile;
			const bool bUnchanged = FFileHelper::LoadFileToArray(CurrentFile, *ReservedFilename) && CurrentFile == ReservedFile;
			if (!bUnchanged && !FVoxelEditorAssetIO::SaveBytesAtomically(ReservedFile, ReservedFilename, Error))
			{
				const FString Backup = FPaths::ProjectSavedDir() / TEXT("Automation/AssetCreator/Recovery") /
					(FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".uasset"));
				FString BackupError;
				OutResult += TEXT("\nCould not restore the original package: ") + Error;
				OutResult += FVoxelEditorAssetIO::SaveBytesAtomically(ReservedFile, Backup, BackupError)
					? TEXT("\nOriginal package backup: ") + Backup : TEXT("\nCould not save the recovery backup: ") + BackupError;
				Packages.Add(Package, TEXT("RecoveryRequired"));
			}
			else
			{
				FObjectReader Reader(Target, ReservedObject);
				FMetaData& Metadata = Target->GetOutermost()->GetMetaData();
				Metadata.SetObjectValues(Target, MoveTemp(ReservedMetadata));
				Target->GetOutermost()->SetDirtyFlag(false);
				Packages.Add(Package, TEXT("Restored"));

				const FString RecordPackage = PublicationRoot() / Request.PublicationId.ToString(EGuidFormats::Digits);
				NewRecoveryOutputs.AddUnique(RecordPackage);
				TArray<FAssetData> Assets;
				for (const FString& Name : NewRecoveryOutputs)
				{
					const FSoftObjectPath Path(Name + TEXT(".") + FPackageName::GetLongPackageAssetName(Name));
					if (UObject* Output = Path.ResolveObject()) Assets.Emplace(Output);
				}
				if (!Assets.IsEmpty() && ObjectTools::DeleteAssets(Assets, false) != Assets.Num())
					OutResult += TEXT("\nSome new recovery outputs could not be removed safely; review the listed packages.");
			}
		}
	};
	const bool bCompleted = Target && !bFieldsChanged && MatchesRecord(PreviousRecord, Record) &&
		Target->GetOutermost()->GetMetaData().GetValue(Target, PendingKey).IsEmpty();
	const bool bPrepared = Target && MatchesRecord(Target->GetOutermost()->GetMetaData().GetValue(Target, PreparedKey), Record);
	TArray<FString> ProductPackages = HistoricalOutputs;
	TArray<FString> OwnedPackages = HistoricalOwned;
	if (!bCompleted && !bPrepared && Template->PrepareProducts && !Request.Source.IsNull())
	{
		UObject* Source = Request.Source.ResolveObject();
		TMap<FString, FString> Products;
		const bool bReady = Template->PrepareProducts(*Source, *this, Products, OwnedPackages, OutResult);
		if (bRecovering && bReady) NewRecoveryOutputs = OwnedPackages;
		for (const auto& Entry : Products)
		{
			Packages.Add(Entry.Key, Entry.Value);
			if (bReady && Entry.Key != Package) ProductPackages.AddUnique(Entry.Key);
		}
		if (!bReady) return false;
		if (!Target && FPackageName::DoesPackageExist(Package))
		{
			Target = FSoftObjectPath(Package + TEXT(".") + AssetName.ToString()).TryLoad();
			if (!Target || !Target->IsA(Template->DefinitionClass) || Target->GetPrimaryAssetId() != Identity)
				return Reject(Package, TEXT("Source binding produced an unexpected definition: ") + Package);
		}
	}
	OwnedPackages.RemoveAll([this](const FString& Name)
	{
		return !CanOwnPublicationOutput(FSoftObjectPath(Name + TEXT(".") + FPackageName::GetLongPackageAssetName(Name)), Request.Source);
	});
	const bool bNew = !Target;
	if (!Target)
	{
		Target = NewObject<UObject>(CreatePackage(*Package), Template->DefinitionClass, AssetName, RF_Public | RF_Standalone | RF_Transactional);
		FAssetRegistryModule::AssetCreated(Target);
	}
	for (const FString& Name : ProductPackages) Packages.FindOrAdd(Name, TEXT("Pending"));
	UPackage* TargetPackage = Target->GetOutermost();
	FMetaData& Metadata = TargetPackage->GetMetaData();
	if (!bCompleted)
	{
		TMap<FString, TArray<FName>> Writes;
		Writes.FindOrAdd(Package);
		for (const auto& Entry : After)
		{
			const FSoftObjectPath* Related = RelatedOwners.Find(Entry.Key);
			Writes.FindOrAdd(Related ? Related->GetLongPackageName() : Package).Add(Entry.Key);
		}
		TArray<FString> Names;
		Writes.GetKeys(Names);
		Names.Sort();
		// Persist the request identity with the target before changing other packages.
		Names.Remove(Package);
		Names.Insert(Package, 0);
		for (const FString& Name : Names)
		{
			FScopedTransaction Transaction(NSLOCTEXT("AssetCreator", "ApplyPackage", "Apply asset creation package"));
			UObject* Top = Name == Package ? Target : nullptr;
			TMap<FName, FString> Originals;
			TSet<UObject*> Changed;
			TStrongObjectPtr<UObject> GeneratedSnapshot;
			auto UndoFields = [&]()
			{
				for (const auto& Original : Originals)
				{
					UObject* Owner = Template->FieldOwner ? Template->FieldOwner(*Target, Original.Key) : Target;
					FCreationField Field;
					if (Owner && Field.Find(*Owner, Original.Key)) Field.Write(*Owner, Original.Value);
				}
				if (GeneratedSnapshot.IsValid())
				{
					for (const FName FieldName : Template->GeneratedFields)
					{
						if (FProperty* Property = FindFProperty<FProperty>(Target->GetClass(), FieldName))
							Property->CopyCompleteValue_InContainer(Target, GeneratedSnapshot.Get());
					}
				}
				for (UObject* Owner : Changed) Owner->PostEditChange();
				Transaction.Cancel();
			};
			for (FName Key : Writes[Name])
			{
				UObject* Owner = Template->FieldOwner ? Template->FieldOwner(*Target, Key) : Target;
				FCreationField Field;
				if (!Owner || Owner->GetOutermost()->GetName() != Name || !Field.Find(*Owner, Key))
				{
					UndoFields();
					return Reject(Name, TEXT("Cannot resolve field owner: ") + Key.ToString());
				}
				if (!Top)
				{
					Top = Owner;
					while (!Top->GetOuter()->IsA<UPackage>()) Top = Top->GetOuter();
				}
				if (Field.Matches(*Owner, After[Key])) continue;
				Originals.Add(Key, Field.Read(*Owner));
				if (!Changed.Contains(Owner))
				{
					Owner->Modify();
					Changed.Add(Owner);
				}
				if (!Field.Write(*Owner, After[Key]))
				{
					UndoFields();
					return Reject(Name, TEXT("Could not apply ") + Key.ToString());
				}
			}
			const bool bStage = Name == Package && !bPrepared;
			if (bStage && Template->ApplyGeneratedFields && !Request.Source.IsNull())
			{
				UObject* Source = Request.Source.ResolveObject();
				GeneratedSnapshot.Reset(DuplicateObject<UObject>(Target, GetTransientPackage()));
				if (!Changed.Contains(Target))
				{
					Target->Modify();
					Changed.Add(Target);
				}
				if (!Source || !Template->ApplyGeneratedFields(*Source, Request, *Target, OutResult))
				{
					UndoFields();
					if (bNew)
					{
						FAssetRegistryModule::AssetDeleted(Target);
						Target->ClearFlags(RF_Public | RF_Standalone);
						Target->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
						TargetPackage->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/FailedAssetCreation")).ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
					}
					TargetPackage->SetDirtyFlag(false);
					return false;
				}
			}
			if (Name == Package && Template->Validate && !Template->Validate(*Target, OutResult))
			{
				UndoFields();
				Packages.Add(Name, TEXT("ValidationFailed"));
				if (bNew)
				{
					FAssetRegistryModule::AssetDeleted(Target);
					Target->ClearFlags(RF_Public | RF_Standalone);
					Target->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
					TargetPackage->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/FailedAssetCreation")).ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
				}
				TargetPackage->SetDirtyFlag(false);
				return false;
			}
			if (!bStage && Changed.IsEmpty())
			{
				Transaction.Cancel();
				continue;
			}
			const FString OldPending = Metadata.GetValue(Target, PendingKey);
			const FString OldPrepared = Metadata.GetValue(Target, PreparedKey);
			const FString OldOutputs = Metadata.GetValue(Target, OutputsKey);
			const FString OldOwnedOutputs = Metadata.GetValue(Target, OwnedOutputsKey);
			const FString OldOwnership = Metadata.GetValue(Target, OwnershipKey);
			if (bStage)
			{
				if (!Changed.Contains(Target)) Target->Modify();
				CollectPublicationOutputs(*Template, *Target, ProductPackages);
				for (const FString& Product : ProductPackages) Packages.FindOrAdd(Product, TEXT("Pending"));
				ProductPackages.Sort();
				Metadata.SetValue(Target, PendingKey, *Request.RequestId.ToString());
				Metadata.SetValue(Target, PreparedKey, *NewRecord);
				Metadata.SetValue(Target, OutputsKey, *FString::Join(ProductPackages, TEXT("\n")));
				Metadata.SetValue(Target, OwnedOutputsKey, *FString::Join(OwnedPackages, TEXT("\n")));
				if (bCreate || bResumeReservation || OldOwnership == TEXT("1")) Metadata.SetValue(Target, OwnershipKey, TEXT("1"));
			}
			for (UObject* Owner : Changed) Owner->PostEditChange();
			if (!SaveOutput(*Top, OutResult))
			{
				UndoFields();
				if (bStage)
				{
					Metadata.SetValue(Target, PendingKey, *OldPending);
					Metadata.SetValue(Target, PreparedKey, *OldPrepared);
					Metadata.SetValue(Target, OutputsKey, *OldOutputs);
					Metadata.SetValue(Target, OwnedOutputsKey, *OldOwnedOutputs);
					Metadata.SetValue(Target, OwnershipKey, *OldOwnership);
				}
				Top->GetOutermost()->SetDirtyFlag(false);
				if (bNew && Name == Package)
				{
					FAssetRegistryModule::AssetDeleted(Target);
					Target->ClearFlags(RF_Public | RF_Standalone);
					Target->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
					TargetPackage->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), TEXT("/Temp/FailedAssetCreation")).ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
				}
				Packages.Add(Name, TEXT("SaveFailed"));
				return false;
			}
			Packages.Add(Name, TEXT("Saved"));
		}
	}
	TArray<FString> Names;
	Packages.GetKeys(Names);
	Names.Sort();
	{
		FPackageReadback Disk(Names);
		UObject* Saved = nullptr;
		for (const FString& Name : Names)
		{
			UObject* Output = Disk.Read(Name);
			UObject* Original = FSoftObjectPath(Name + TEXT(".") + FPackageName::GetLongPackageAssetName(Name)).TryLoad();
			if (!Output || !Original || Output->GetClass() != Original->GetClass())
				return Reject(Name, TEXT("Cannot independently read output: ") + Name);
			if (Name == Package) Saved = Output;
		}
		if (!Saved || Saved->GetPrimaryAssetId() != Identity)
			return Reject(Package, TEXT("Saved definition identity differs: ") + Package);
		for (const FName FieldName : Template->GeneratedFields)
		{
			const FProperty* Property = FindFProperty<FProperty>(Target->GetClass(), FieldName);
			if (!Property)
			{
				return Reject(Package, TEXT("Saved generated field differs: ") + FieldName.ToString());
			}
			if (!Property->Identical_InContainer(Target, Saved))
			{
				FString Expected;
				FString Actual;
				Property->ExportText_InContainer(0, Expected, Target, nullptr, Target, PPF_None);
				Property->ExportText_InContainer(0, Actual, Saved, nullptr, Saved, PPF_None);
				if (Actual.Replace(*Disk.Root, TEXT("")) != Expected)
				{
					return Reject(Package, TEXT("Saved generated field differs: ") + FieldName.ToString());
				}
			}
		}
		if (Template->Validate && !Template->Validate(*Saved, OutResult))
		{
			Packages.Add(Package, TEXT("ValidationFailed"));
			return false;
		}
		for (const auto& Entry : After)
		{
			const FSoftObjectPath* Related = RelatedOwners.Find(Entry.Key);
			const FString Name = Related ? Related->GetLongPackageName() : Package;
			UObject* Owner = Template->FieldOwner ? Template->FieldOwner(*Saved, Entry.Key) : Saved;
			FCreationField Field;
			if (!Owner || Owner->GetOutermost()->GetName() != Disk.Root + Name || !Field.Find(*Owner, Entry.Key) ||
				(!Field.Matches(*Owner, Entry.Value) && Field.Read(*Owner).Replace(*Disk.Root, TEXT("")) != Entry.Value))
				return Reject(Name, TEXT("Saved field differs from plan: ") + Entry.Key.ToString());
		}
		if (bCompleted && !MatchesRecord(Saved->GetOutermost()->GetMetaData().GetValue(Saved, RecordKey), Record))
			return Reject(Package, TEXT("Saved creation record differs: ") + Package);
	}
	for (auto& Entry : Packages)
	{
		Entry.Value = Entry.Value == TEXT("Saved") ? TEXT("Verified") : TEXT("Reused");
	}
	if (!bCompleted)
	{
		// Publish the completion record only after the definition and every dependent output passed disk readback.
		const FString Pending = Metadata.GetValue(Target, PendingKey);
		const FString Reservation = Metadata.GetValue(Target, ReservationKey);
		Metadata.SetValue(Target, RecordKey, *NewRecord);
		Metadata.RemoveValue(Target, PendingKey);
		Metadata.RemoveValue(Target, PreparedKey);
		Metadata.RemoveValue(Target, ReservationKey);
		if (!SaveOutput(*Target, OutResult))
		{
			Metadata.SetValue(Target, RecordKey, *PreviousRecord);
			Metadata.SetValue(Target, PendingKey, *Pending);
			Metadata.SetValue(Target, PreparedKey, *NewRecord);
			if (!Reservation.IsEmpty()) Metadata.SetValue(Target, ReservationKey, *Reservation);
			TargetPackage->SetDirtyFlag(false);
			Packages.Add(Package, TEXT("RecordSaveFailed"));
			return false;
		}
		bool bVerified;
		{
			FPackageReadback Disk({Package});
			UObject* Saved = Disk.Read(Package);
			bVerified = Saved && MatchesRecord(Saved->GetOutermost()->GetMetaData().GetValue(Saved, RecordKey), Record);
		}
		if (!bVerified)
		{
			Metadata.SetValue(Target, RecordKey, *PreviousRecord);
			Metadata.SetValue(Target, PendingKey, *Pending);
			Metadata.SetValue(Target, PreparedKey, *NewRecord);
			if (!Reservation.IsEmpty()) Metadata.SetValue(Target, ReservationKey, *Reservation);
			if (!SaveOutput(*Target, OutResult))
			{
				Packages.Add(Package, TEXT("RecoveryRequired"));
				return false;
			}
			return Reject(Package, TEXT("Creation record readback failed: ") + Package);
		}
		Packages.Add(Package, TEXT("Verified"));
	}
	if (bRepairOutputMetadata)
	{
		// Only persist the resolved list after every output has passed independent readback.
		const FString OldProducts = Metadata.GetValue(Target, OutputsKey);
		const FString OldOwned = Metadata.GetValue(Target, OwnedOutputsKey);
		const FString Products = FString::Join(ProductPackages, TEXT("\n"));
		const FString Owned = FString::Join(OwnedPackages, TEXT("\n"));
		Metadata.SetValue(Target, OutputsKey, *Products);
		Metadata.SetValue(Target, OwnedOutputsKey, *Owned);
		bool bVerified = SaveOutput(*Target, OutResult);
		if (bVerified)
		{
			FPackageReadback Disk({Package});
			UObject* Saved = Disk.Read(Package);
			bVerified = Saved && Saved->GetOutermost()->GetMetaData().GetValue(Saved, OutputsKey) == Products &&
				Saved->GetOutermost()->GetMetaData().GetValue(Saved, OwnedOutputsKey) == Owned &&
				MatchesRecord(Saved->GetOutermost()->GetMetaData().GetValue(Saved, RecordKey), Record);
		}
		if (!bVerified)
		{
			Metadata.SetValue(Target, OutputsKey, *OldProducts);
			Metadata.SetValue(Target, OwnedOutputsKey, *OldOwned);
			FString RestoreError;
			if (!SaveOutput(*Target, RestoreError)) return Reject(Package, TEXT("Output metadata recovery required: ") + RestoreError);
			return Reject(Package, TEXT("Moved publication metadata could not be verified: ") + Package);
		}
		Packages.Add(Package, TEXT("Verified"));
	}
	const bool bOwnershipKnown = Metadata.GetValue(Target, OwnershipKey) == TEXT("1");
	FString OutputCleanupWarning;
	// Update the active native references before removing products retired by this publication.
	if (!UpdateReferences(Record, ProductPackages, OwnedPackages, bOwnershipKnown, OutResult)) return false;
	bRecoveryCommitted = true;
	if (bOwnershipKnown)
	{
		const TArray<FString> OwnedBeforeCleanup = OwnedPackages;
		CleanupRetiredOutputs(Request.PublicationId, ProductPackages, OwnedPackages, OutputCleanupWarning);
		if (OwnedPackages != OwnedBeforeCleanup)
		{
			Metadata.SetValue(Target, OwnedOutputsKey, *FString::Join(OwnedPackages, TEXT("\n")));
			if (!SaveOutput(*Target, OutResult))
			{
				Metadata.SetValue(Target, OwnedOutputsKey, *FString::Join(OwnedBeforeCleanup, TEXT("\n")));
				TargetPackage->SetDirtyFlag(false);
				return false;
			}
			if (!UpdateReferences(Record, ProductPackages, OwnedPackages, bOwnershipKnown, OutResult)) return false;
		}
	}
	FAssetCreator::RefreshReferences();
	OutResult = (bCompleted ? TEXT("Reused ") : TEXT("Saved ")) + Target->GetPathName();
	if (!OutputCleanupWarning.IsEmpty()) OutResult += TEXT("; ") + OutputCleanupWarning;
	FString DraftCleanupWarning;
	if (!RetireMigratedSourceRequests(*Template, Request, DraftCleanupWarning))
	{
		OutResult += TEXT("; could not retire the previous source settings: ") + DraftCleanupWarning;
	}
	if (UObject* Source = Request.Source.ResolveObject())
	{
		FString CleanupWarning;
		if (IsBuildSource(Source->GetClass()) && !CleanUpSourceBuild(*Source, CleanupWarning))
		{
			OutResult += TEXT("; ") + CleanupWarning;
		}
	}
	return true;
}

bool FAssetCreationPlan::CanOwnPublicationOutput(const FSoftObjectPath& InPath, const FSoftObjectPath& InSource)
{
	if (!InPath.IsValid() || !InPath.GetSubPathString().IsEmpty())
	{
		return false;
	}
	const FSoftObjectPath Path = AssetCreation::CanonicalReference(InPath);
	const FString Package = Path.GetLongPackageName();
	if (InPath.GetLongPackageName().Contains(TEXT("/__ExternalAsset__/"), ESearchCase::IgnoreCase) ||
		Package.Contains(TEXT("/__ExternalAsset__/"), ESearchCase::IgnoreCase) ||
		(!InSource.IsNull() && Package == AssetCreation::CanonicalReference(InSource).GetLongPackageName()))
	{
		return false;
	}
	const FAssetData Asset = FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(Path);
	const UClass* Class = Asset.GetClass();
	return !IsBuildSource(Class);
}

bool FAssetCreationPlan::SetPublicationOwnership(const FGuid& InPublicationId, const TArray<FString>& InOwnedOutputs, FString& OutError)
{
	using namespace AssetCreation;
	TArray<TSharedPtr<FJsonValue>> Entries;
	if (!LoadReferences(Entries, OutError)) return false;
	TSharedPtr<FJsonObject> Record;
	for (const TSharedPtr<FJsonValue>& Value : Entries)
	{
		const TSharedPtr<FJsonObject> Entry = Value.IsValid() ? Value->AsObject() : nullptr;
		FString Text;
		FGuid Id;
		if (Entry && Entry->TryGetStringField(TEXT("publicationId"), Text) && FGuid::Parse(Text, Id) && Id == InPublicationId)
		{
			Record = Entry;
			break;
		}
	}
	FString TargetPath;
	bool bKnown = false;
	if (!Record || !Record->TryGetStringField(TEXT("target"), TargetPath) || !FSoftObjectPath(TargetPath).IsValid())
		return Fail(OutError, TEXT("The publication or its target is invalid. Refresh the list and try again."));
	if (Record->TryGetBoolField(TEXT("ownershipKnown"), bKnown) && bKnown)
		return Fail(OutError, TEXT("This publication already has recorded ownership. Refresh the list."));
	const TArray<TSharedPtr<FJsonValue>>* Outputs = nullptr;
	if (!Record->TryGetArrayField(TEXT("outputs"), Outputs)) return Fail(OutError, TEXT("The publication has no output list."));
	TSet<FString> Available;
	for (const TSharedPtr<FJsonValue>& Value : *Outputs)
	{
		FString Path;
		if (Value.IsValid() && Value->TryGetString(Path)) Available.Add(Path);
	}
	TArray<FString> OwnedPackages;
	FString SourcePath;
	Record->TryGetStringField(TEXT("source"), SourcePath);
	const FSoftObjectPath Source(SourcePath);
	for (const FString& Path : InOwnedOutputs)
	{
		const FSoftObjectPath Output(Path);
		if (!Available.Contains(Path) || !CanOwnPublicationOutput(Output, Source) || Path == TargetPath)
			return Fail(OutError, TEXT("A selected output is invalid or no longer belongs to the publication list: ") + Path);
		for (const TSharedPtr<FJsonValue>& Value : Entries)
		{
			const TSharedPtr<FJsonObject> Other = Value.IsValid() ? Value->AsObject() : nullptr;
			if (!Other || Other == Record) continue;
			FString OtherText;
			FJsonSerializer::Serialize(Other.ToSharedRef(), TJsonWriterFactory<>::Create(&OtherText));
			if (OtherText.Contains(Path)) return Fail(OutError, TEXT("Another publication references the selected output: ") + Path);
		}
		OwnedPackages.AddUnique(Output.GetLongPackageName());
	}
	UObject* Target = FSoftObjectPath(TargetPath).TryLoad();
	if (!Target || Target->GetOutermost()->IsDirty()) return Fail(OutError, TEXT("Save the publication target before recording ownership."));
	FMetaData& Metadata = Target->GetOutermost()->GetMetaData();
	if (Metadata.GetValue(Target, OwnershipKey) == TEXT("1")) return Fail(OutError, TEXT("Ownership has already changed. Sync the publication list."));
	const FString OldOwned = Metadata.GetValue(Target, OwnedOutputsKey);
	const FString OldKnown = Metadata.GetValue(Target, OwnershipKey);
	Metadata.SetValue(Target, OwnedOutputsKey, *FString::Join(OwnedPackages, TEXT("\n")));
	Metadata.SetValue(Target, OwnershipKey, TEXT("1"));
	if (!FVoxelEditorAssetIO::Save(Target, OutError))
	{
		Metadata.SetValue(Target, OwnedOutputsKey, *OldOwned);
		Metadata.SetValue(Target, OwnershipKey, *OldKnown);
		return false;
	}
	TArray<FString> Products;
	Metadata.GetValue(Target, OutputsKey).ParseIntoArrayLines(Products);
	if (!UpdateReferences(Record.ToSharedRef(), Products, OwnedPackages, true, OutError))
	{
		Metadata.SetValue(Target, OwnedOutputsKey, *OldOwned);
		Metadata.SetValue(Target, OwnershipKey, *OldKnown);
		FString RestoreError;
		if (!FVoxelEditorAssetIO::Save(Target, RestoreError)) OutError += TEXT("; failed to restore target metadata: ") + RestoreError;
		return false;
	}
	return true;
}

bool FAssetCreationPlan::DeletePublication(const FGuid& InPublicationId, bool bExecute, TArray<FString>& OutPaths, FString& OutError, bool bRemoveSourceSettings)
{
	using namespace AssetCreation;
	OutPaths.Reset();
	OutError.Reset();
	TArray<TSharedPtr<FJsonValue>> Entries;
	if (!LoadReferences(Entries, OutError))
	{
		return false;
	}
	TSharedPtr<FJsonObject> Record;
	for (const TSharedPtr<FJsonValue>& Value : Entries)
	{
		const TSharedPtr<FJsonObject> Entry = Value.IsValid() ? Value->AsObject() : nullptr;
		FString IdText;
		FGuid Id;
		if (Entry && Entry->TryGetStringField(TEXT("publicationId"), IdText) && FGuid::Parse(IdText, Id) && Id == InPublicationId)
		{
			Record = Entry;
			break;
		}
	}
	bool bOwnershipKnown = false;
	FString Target;
	if (!Record)
	{
		OutError = TEXT("The publication record no longer exists. Refresh the list and try again.");
		return false;
	}
	if (!Record->TryGetStringField(TEXT("target"), Target) || !FSoftObjectPath(Target).IsValid())
	{
		OutError = TEXT("The publication target is invalid. The record and its outputs have not been deleted.");
		return false;
	}
	FString SourcePath;
	Record->TryGetStringField(TEXT("source"), SourcePath);
	const FSoftObjectPath SourceAssetPath(SourcePath);
	if (!CanOwnPublicationOutput(FSoftObjectPath(Target), SourceAssetPath))
	{
		return Fail(OutError, TEXT("The publication target is a source asset or a Build product."));
	}
	if (!Record->TryGetBoolField(TEXT("ownershipKnown"), bOwnershipKnown) || !bOwnershipKnown)
	{
		OutError = TEXT("This older publication does not record which outputs it owns. Some outputs may be shared by other assets, so the publication and its outputs have not been deleted.");
		return false;
	}
	OutPaths = {Target};
	const TArray<TSharedPtr<FJsonValue>>* Owned = nullptr;
	if (Record->TryGetArrayField(TEXT("ownedOutputs"), Owned))
	{
		for (const TSharedPtr<FJsonValue>& Value : *Owned)
		{
			FString Path;
			if (!Value.IsValid() || !Value->TryGetString(Path) || !FSoftObjectPath(Path).IsValid())
			{
				OutError = TEXT("The publication has an invalid owned output; the record was retained.");
				return false;
			}
			if (CanOwnPublicationOutput(FSoftObjectPath(Path), SourceAssetPath))
			{
				OutPaths.AddUnique(Path);
			}
		}
	}
	TArray<FString> ReferencedPaths = OutPaths;
	TArray<FAssetData> Assets;
	TArray<UObject*> Objects;
	TMap<UObject*, TWeakObjectPtr<UAnimSequenceBase>> AnimationControllers;
	FString RecordPath;
	Record->TryGetStringField(TEXT("recordAsset"), RecordPath);
	UAssetPublicationRecord* NativeRecord = Cast<UAssetPublicationRecord>(FSoftObjectPath(RecordPath).TryLoad());
	if (!NativeRecord || NativeRecord->GetOutermost()->IsDirty())
	{
		return Fail(OutError, TEXT("Save or restore the publication record before deleting its outputs."));
	}
	for (const FString& Path : OutPaths)
	{
		const FSoftObjectPath AssetPath(Path);
		if (!AssetPath.IsValid() || !AssetPath.GetSubPathString().IsEmpty())
		{
			OutError = TEXT("The publication has an invalid output path; the record was retained: ") + Path;
			return false;
		}
		UObject* Asset = AssetPath.TryLoad();
		if (!Asset)
		{
			const FString Package = AssetPath.GetLongPackageName();
			if (Package.IsEmpty() || FPackageName::DoesPackageExist(Package) || FindPackage(nullptr, *Package))
			{
				OutError = TEXT("The publication output could not be loaded; the record was retained: ") + Path;
				return false;
			}
			// A prior partial deletion may already have removed this package.
			continue;
		}
		if (IsBuildSource(Asset->GetClass()))
		{
			return Fail(OutError, TEXT("A source asset cannot be deleted by its publication: ") + Path);
		}
		ReferencedPaths.AddUnique(Asset->GetPathName());
		Assets.AddUnique(FAssetData(Asset));
		Objects.AddUnique(Asset);
		if (UAnimSequenceBase* Sequence = Cast<UAnimSequenceBase>(Asset))
		{
			if (!GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->FindEditorsForAssetAndSubObjects(Sequence).IsEmpty())
			{
				OutError = FString::Printf(TEXT("Close the editor for %s before deleting its publication."), *Path);
				return false;
			}
			AnimationControllers.Add(Cast<UObject>(&Sequence->GetController()), Sequence);
		}
	}
	Objects.Add(NativeRecord);
	Assets.Add(FAssetData(NativeRecord));
	for (const TSharedPtr<FJsonValue>& Value : Entries)
	{
		const TSharedPtr<FJsonObject> Entry = Value.IsValid() ? Value->AsObject() : nullptr;
		if (!Entry || Entry == Record)
		{
			continue;
		}
		FString OtherRecord;
		FJsonSerializer::Serialize(Entry.ToSharedRef(), TJsonWriterFactory<>::Create(&OtherRecord));
		for (const FString& Path : ReferencedPaths)
		{
			if (OtherRecord.Contains(Path))
			{
				OutError = FString::Printf(TEXT("Another publication references %s."), *Path);
				return false;
			}
		}
	}
	FString TemplateName;
	Record->TryGetStringField(TEXT("template"), TemplateName);
	UAssetPublicationCatalog* Catalog = GetPublicationCatalog();
	TArray<FAssetCreationRequest> DraftsBefore;
	TArray<FAssetCreationRequest> DetachedDrafts;
	bool bDetachDraft = false;
	bool bOtherDraftReferences = false;
	if (Catalog)
	{
		DetachedDrafts = Catalog->SourceRequests;
		if (bRemoveSourceSettings && !SourceAssetPath.IsNull())
		{
			bDetachDraft = DetachedDrafts.RemoveAll([&](const FAssetCreationRequest& Draft)
			{
				return Draft.Source == SourceAssetPath && Draft.Template == FName(*TemplateName);
			}) > 0;
		}
		const FSoftObjectPath TargetPath(Target);
		TSet<FSoftObjectPath> DeletedOutputs;
		for (const FString& Path : OutPaths) DeletedOutputs.Add(CanonicalReference(FSoftObjectPath(Path)));
		for (FAssetCreationRequest& Draft : DetachedDrafts)
		{
			if (Draft.Source == SourceAssetPath && Draft.Template == FName(*TemplateName) && CanonicalReference(Draft.Target) == CanonicalReference(TargetPath))
			{
				Draft.Target.Reset();
				Draft.PublicationId.Invalidate();
				Draft.RequestId.Invalidate();
				for (auto Slot = Draft.Slots.CreateIterator(); Slot; ++Slot)
				{
					if (DeletedOutputs.Contains(CanonicalReference(Slot.Value().Product))) Slot.RemoveCurrent();
				}
				bDetachDraft = true;
			}
			else
			{
				bOtherDraftReferences |= DeletedOutputs.Contains(CanonicalReference(Draft.Target));
				for (const TPair<FName, FAssetCreationSlot>& Slot : Draft.Slots)
				{
					bOtherDraftReferences |= DeletedOutputs.Contains(CanonicalReference(Slot.Value.Product));
				}
			}
		}
	}
	bool bDraftsChanged = false;
	bool bKeepDraftChanges = false;
	ON_SCOPE_EXIT
	{
		if (bDraftsChanged && !bKeepDraftChanges)
		{
			Catalog->SourceRequests = MoveTemp(DraftsBefore);
			FString RestoreError;
			if (!FVoxelEditorAssetIO::Save(Catalog, RestoreError)) OutError += TEXT("; failed to restore publication settings: ") + RestoreError;
		}
	};
	if (bExecute && Catalog && bDetachDraft)
	{
		if (Catalog->GetOutermost()->IsDirty()) return Fail(OutError, TEXT("Save the publication catalog before deleting its outputs."));
		DraftsBefore = MoveTemp(Catalog->SourceRequests);
		Catalog->SourceRequests = MoveTemp(DetachedDrafts);
		bDraftsChanged = true;
		if (!FVoxelEditorAssetIO::Save(Catalog, OutError)) return false;
		const FString Filename = FPackageName::LongPackageNameToFilename(Catalog->GetOutermost()->GetName(), FPackageName::GetAssetPackageExtension());
		FAssetRegistryModule::GetRegistry().ScanModifiedAssetFiles({Filename});
	}
	// 动画控制器由序列持有。引用检查前断开内部回指，预检或删除失败后恢复。
	for (const TPair<UObject*, TWeakObjectPtr<UAnimSequenceBase>>& Pair : AnimationControllers)
	{
		CastChecked<IAnimationDataController>(Pair.Key)->SetModel(nullptr);
	}
	bool bDeleted = false;
	ON_SCOPE_EXIT
	{
		if (!bDeleted)
		{
			for (const TPair<UObject*, TWeakObjectPtr<UAnimSequenceBase>>& Pair : AnimationControllers)
			{
				if (UAnimSequenceBase* Sequence = Pair.Value.Get(); Sequence && Sequence->IsAsset())
				{
					CastChecked<IAnimationDataController>(Pair.Key)->SetModel(Sequence->GetDataModelInterface());
				}
			}
		}
	};
	if (!Objects.IsEmpty())
	{
		FAssetDeleteModel DeleteModel(Objects);
		while (DeleteModel.GetState() != FAssetDeleteModel::Finished)
		{
			DeleteModel.Tick(0);
		}
		if (!DeleteModel.CanDelete())
		{
			TArray<FString> References;
			for (const TSharedPtr<FPendingDelete>& Pending : *DeleteModel.GetPendingDeletedAssets())
			{
				for (const FReferencerInformation& Reference : Pending->MemoryReferences.ExternalReferences)
				{
					const TWeakObjectPtr<UAnimSequenceBase>* Owner = AnimationControllers.Find(Reference.Referencer);
					if (Reference.Referencer && !DeleteModel.IsObjectInPendingDeletes(Reference.Referencer) &&
						(!Owner || Owner->Get() != Pending->GetObject()))
					{
						References.AddUnique(FString::Printf(TEXT("%s <- %s"), *Pending->GetObject()->GetPathName(), *Reference.Referencer->GetPathName()));
					}
				}
			}
			for (const FName Reference : DeleteModel.GetAssetReferences())
			{
				if (!bExecute && Catalog && bDetachDraft && !bOtherDraftReferences && Reference == Catalog->GetOutermost()->GetFName()) continue;
				References.AddUnique(Reference.ToString());
			}
			if (References.IsEmpty())
			{
				if (!bExecute && bDetachDraft && !bOtherDraftReferences) return true;
				OutError = TEXT("Unreal Editor refused to delete the outputs; the publication record was retained.");
			}
			else
			{
				OutError = TEXT("Outputs are still referenced; the publication record was retained.\n") + FString::Join(References, TEXT("\n"));
			}
			return false;
		}
	}
	if (!bExecute)
	{
		return true;
	}
	const int32 DeletedCount = Assets.IsEmpty() ? 0 : ObjectTools::DeleteAssets(Assets, false);
	if (DeletedCount > 0) bKeepDraftChanges = true;
	if (DeletedCount != Assets.Num())
	{
		OutError = FString::Printf(TEXT("Deleted %d of %d loaded outputs. The publication record was retained; refresh and retry deletion.\n\n%s"),
			DeletedCount, Assets.Num(), *FString::Join(OutPaths, TEXT("\n")));
		if (!FPackageName::DoesPackageExist(FSoftObjectPath(RecordPath).GetLongPackageName()))
		{
			TMap<FGuid, UAssetPublicationRecord*> Publications;
			FString RecoveryError;
			if (!FindPublicationAssets(Publications, RecoveryError) ||
				!SavePublicationRecord(Record.ToSharedRef(), Publications, RecoveryError) ||
				!SavePublicationCatalog(Publications, RecoveryError))
			{
				OutError += TEXT("\nCould not restore the publication record: ") + RecoveryError;
			}
		}
		return false;
	}
	bDeleted = true;
	bKeepDraftChanges = true;
	return RemoveReference(InPublicationId, OutError);
}

bool FAssetCreationPlan::RemoveReference(const FGuid& InPublicationId, FString& OutError)
{
	using namespace AssetCreation;
	TMap<FGuid, UAssetPublicationRecord*> Records;
	if (!LoadPublicationAssets(Records, OutError)) return false;
	if (const UAssetPublicationRecord* Record = Records.FindRef(InPublicationId))
	{
		if (Record->GetOutermost()->IsDirty() || ObjectTools::DeleteAssets({FAssetData(Record)}, false) != 1)
			return Fail(OutError, TEXT("The publication record could not be removed."));
		Records.Remove(InPublicationId);
	}
	return SavePublicationCatalog(Records, OutError);
}

bool FAssetCreationPlan::ReadPublicationReferences(TArray<TSharedPtr<FJsonValue>>& OutEntries, FString& OutError)
{
	return AssetCreation::LoadReferences(OutEntries, OutError);
}

bool FAssetCreationPlan::SyncReferences(FString& OutError)
{
	using namespace AssetCreation;
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	Registry.SearchAllAssets(true);
	const bool bMigrated = GetPublicationCatalog() != nullptr;
	TMap<FGuid, UAssetPublicationRecord*> Publications;
	if (!LoadPublicationAssets(Publications, OutError)) return false;
	if (bMigrated) return SavePublicationCatalog(Publications, OutError);
	TSet<FSoftObjectPath> Seen;
	for (const auto& Entry : Templates)
	{
		if (!Entry.Value.DefinitionClass) continue;
		TArray<FAssetData> Assets;
		Registry.GetAssetsByClass(Entry.Value.DefinitionClass->GetClassPathName(), Assets, true);
		for (const FAssetData& Asset : Assets)
		{
			if (Seen.Contains(Asset.GetSoftObjectPath())) continue;
			Seen.Add(Asset.GetSoftObjectPath());
			UObject* Target = Asset.GetAsset();
			if (!Target || Target->GetOutermost()->IsDirty()) continue;
			FMetaData& Metadata = Target->GetOutermost()->GetMetaData();
			if (!Metadata.GetValue(Target, PendingKey).IsEmpty()) continue;
			TSharedPtr<FJsonObject> Record;
			const FString& Stored = Metadata.GetValue(Target, RecordKey);
			if (Stored.IsEmpty() || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Stored), Record) || !Record) continue;
			FString PublicationId;
			if (!Record->TryGetStringField(TEXT("publicationId"), PublicationId))
			{
				FGuid ParsedId;
				if (!Record->TryGetStringField(TEXT("requestId"), PublicationId) || !FGuid::Parse(PublicationId, ParsedId)) continue;
				Record->SetStringField(TEXT("publicationId"), PublicationId);
			}
			FGuid ParsedId;
			if (!FGuid::Parse(PublicationId, ParsedId) || Publications.Contains(ParsedId) ||
				Target->GetPathName().StartsWith(TEXT("/Game/Automation/"))) continue;
			Record->SetStringField(TEXT("target"), Target->GetPathName());
			FAssetCreationRequest Parsed;
			FString ParseError;
			if (Parse(Json(Record.ToSharedRef()), Parsed, ParseError)) Record->SetStringField(TEXT("relativePath"), Parsed.RelativePath);
			TArray<FString> Products;
			Metadata.GetValue(Target, OutputsKey).ParseIntoArrayLines(Products);
			TArray<FString> Owned;
			Metadata.GetValue(Target, OwnedOutputsKey).ParseIntoArrayLines(Owned);
			SetReferenceOutputs(Record.ToSharedRef(), Products, Owned, Metadata.GetValue(Target, OwnershipKey) == TEXT("1"));
			if (!SavePublicationRecord(Record.ToSharedRef(), Publications, OutError)) return false;
		}
	}
	return SavePublicationCatalog(Publications, OutError);
}

bool FAssetCreationPlan::Parse(const FString& InJson, FAssetCreationRequest& OutRequest, FString& OutError, bool bNormalizeTargetRelativePath)
{
	TSharedPtr<FJsonObject> Object;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(InJson), Object) || !Object)
	{
		return AssetCreation::Fail(OutError, TEXT("Expected a JSON object."));
	}
	OutRequest = {};
	FString Name;
	Object->TryGetStringField(TEXT("template"), Name);
	OutRequest.Template = FName(*Name);
	FString RequestId;
	if (Object->TryGetStringField(TEXT("requestId"), RequestId) && !FGuid::Parse(RequestId, OutRequest.RequestId))
	{
		return AssetCreation::Fail(OutError, TEXT("Invalid requestId."));
	}
	FString PublicationId;
	if (Object->TryGetStringField(TEXT("publicationId"), PublicationId) && !FGuid::Parse(PublicationId, OutRequest.PublicationId))
	{
		return AssetCreation::Fail(OutError, TEXT("Invalid publication ID."));
	}
	Object->TryGetStringField(TEXT("name"), OutRequest.Name);
	Object->TryGetStringField(TEXT("relativePath"), OutRequest.RelativePath);
	FString Source;
	FString Target;
	FString Build;
	Object->TryGetStringField(TEXT("source"), Source);
	const TSharedPtr<FJsonObject>* SourceParameters = nullptr;
	if (Object->TryGetObjectField(TEXT("sourceParameters"), SourceParameters))
	{
		OutRequest.SourceParameters = AssetCreation::Json((*SourceParameters).ToSharedRef());
	}
	else Object->TryGetStringField(TEXT("sourceParameters"), OutRequest.SourceParameters);
	Object->TryGetStringField(TEXT("target"), Target);
	Object->TryGetStringField(TEXT("build"), Build);
	OutRequest.Source = FSoftObjectPath(Source);
	OutRequest.Target = FSoftObjectPath(Target);
	if (!Build.IsEmpty() && !FGuid::Parse(Build, OutRequest.Build)) return AssetCreation::Fail(OutError, TEXT("Invalid build ID."));
	const TSharedPtr<FJsonObject>* Fields = nullptr;
	if (Object->TryGetObjectField(TEXT("fields"), Fields))
	{
		for (const auto& Entry : (*Fields)->Values)
		{
			FString Value;
			if (!Entry.Value->TryGetString(Value)) return AssetCreation::Fail(OutError, FString::Printf(TEXT("Expected field text: %s"), *Entry.Key));
			OutRequest.Fields.Add(FName(*Entry.Key), Value);
		}
	}
	const TSharedPtr<FJsonObject>* Slots = nullptr;
	if (Object->TryGetObjectField(TEXT("slots"), Slots))
	{
		for (const auto& Entry : (*Slots)->Values)
		{
			const TSharedPtr<FJsonObject>* Slot = nullptr;
			if (!Entry.Value->TryGetObject(Slot)) return AssetCreation::Fail(OutError, FString::Printf(TEXT("Invalid source binding: %s"), *Entry.Key));
			FAssetCreationSlot& Binding = OutRequest.Slots.Add(FName(*Entry.Key));
			FString Value;
			if ((*Slot)->TryGetStringField(TEXT("source"), Value)) Binding.Source = FSoftObjectPath(Value);
			if ((*Slot)->TryGetStringField(TEXT("product"), Value)) Binding.Product = FSoftObjectPath(Value);
			if ((*Slot)->TryGetStringField(TEXT("build"), Value) && !FGuid::Parse(Value, Binding.Build))
				return AssetCreation::Fail(OutError, FString::Printf(TEXT("Invalid slot build: %s"), *Entry.Key));
			(*Slot)->TryGetStringField(TEXT("sourceHash"), Binding.SourceHash);
			(*Slot)->TryGetBoolField(TEXT("managedBySourcePart"), Binding.bManagedBySourcePart);
		}
	}
	TArray<FString> Values;
	if (Object->TryGetStringArrayField(TEXT("keepCurrent"), Values))
	{
		for (const FString& Field : Values) OutRequest.KeepCurrent.Add(FName(*Field));
	}
	Values.Reset();
	if (Object->TryGetStringArrayField(TEXT("overwrite"), Values))
	{
		for (const FString& Field : Values) OutRequest.Overwrite.Add(FName(*Field));
	}
	// 已有发布记录以目标资产的实际目录为准，兼容模板根目录调整前保存的相对路径。
	if (bNormalizeTargetRelativePath && !OutRequest.Target.IsNull())
	{
		const FAssetCreationTemplate* Template = FindTemplate(OutRequest.Template);
		const FString TargetPackage = OutRequest.Target.GetLongPackageName();
		if (Template && !TargetPackage.IsEmpty())
		{
			FString Root = Template->Root;
			if (Root.StartsWith(TEXT("/Game/")))
			{
				FString Mount;
				FString Path;
				FString PackageName;
				if (FPackageName::SplitLongPackageName(TargetPackage, Mount, Path, PackageName)) Root = Mount.LeftChop(1) + Root.Mid(5);
			}
			const FString Directory = FPackageName::GetLongPackagePath(TargetPackage);
			if (Directory == Root) OutRequest.RelativePath.Empty();
			else if (Directory.StartsWith(Root + TEXT("/"))) OutRequest.RelativePath = Directory.Mid(Root.Len() + 1);
		}
	}
	return true;
}

bool FAssetCreationPlan::ReadRequest(UObject& InTarget, FAssetCreationRequest& OutRequest, FString& OutError)
{
	using namespace AssetCreation;
	if (!InTarget.GetOutermost()->GetMetaData().GetValue(&InTarget, AssetCreation::PendingKey).IsEmpty())
		return AssetCreation::Fail(OutError, TEXT("Publication has not completed: ") + InTarget.GetPathName());
	const FString& Record = InTarget.GetOutermost()->GetMetaData().GetValue(&InTarget, AssetCreation::RecordKey);
	if (GetPublicationCatalog())
	{
		TMap<FGuid, UAssetPublicationRecord*> Publications;
		if (!FindPublicationAssets(Publications, OutError)) return false;
		for (const auto& Entry : Publications)
		{
			if (CanonicalReference(Entry.Value->Request.Target) == FSoftObjectPath(&InTarget))
				return Parse(Json(RecordJson(*Entry.Value)), OutRequest, OutError);
		}
	}
	return Parse(Record, OutRequest, OutError);
}

FString FAssetCreationPlan::RunBatch(const FString& InJson, bool bExecute, bool* OutSucceeded, FString* OutJson)
{
	if (OutSucceeded) *OutSucceeded = false;
	TArray<TSharedPtr<FJsonValue>> Jobs;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(InJson), Jobs))
	{
		if (OutJson) *OutJson = TEXT("{\"succeeded\":false,\"error\":\"Expected a JSON array of asset creation requests.\"}");
		return TEXT("Error: expected a JSON array of asset creation requests.");
	}
	bool bComplete = !Jobs.IsEmpty();
	TArray<FString> Reports;
	TArray<TSharedPtr<FJsonValue>> Entries;
	for (int32 Index = 0; Index < Jobs.Num(); ++Index)
	{
		FString Result;
		FAssetCreationRequest JobRequest;
		FAssetCreationPlan Plan;
		const TSharedPtr<FJsonObject>* Object = nullptr;
		bool bSuccess = false;
		TMap<FString, FString> Packages;
		if (!Jobs[Index]->TryGetObject(Object)) Result = TEXT("Expected a request object.");
		else if (Parse(AssetCreation::Json((*Object).ToSharedRef()), JobRequest, Result) && Preview(JobRequest, Plan, Result))
		{
			if (!bExecute)
			{
				Result = FString::Join(Plan.Steps, TEXT("\n"));
				bSuccess = true;
			}
			else bSuccess = Plan.Execute(Result, &Packages);
		}
		bComplete &= bSuccess;
		Reports.Add(FString::Printf(TEXT("[%d] %s %s"), Index, bSuccess ? TEXT("OK") : TEXT("FAILED"), *Result));
		if (OutJson)
		{
			TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
			Report->SetNumberField(TEXT("index"), Index);
			Report->SetBoolField(TEXT("succeeded"), bSuccess);
			Report->SetStringField(TEXT("target"), Plan.Package);
			Report->SetStringField(TEXT("message"), Result);
			TSharedRef<FJsonObject> States = MakeShared<FJsonObject>();
			for (const auto& Package : Packages) States->SetStringField(Package.Key, Package.Value);
			Report->SetObjectField(TEXT("packages"), States);
			Entries.Add(MakeShared<FJsonValueObject>(Report));
		}
	}
	if (OutJson)
	{
		TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
		Report->SetBoolField(TEXT("succeeded"), bComplete);
		Report->SetArrayField(TEXT("requests"), Entries);
		*OutJson = AssetCreation::Json(Report);
	}
	if (OutSucceeded) *OutSucceeded = bComplete;
	return FString::Join(Reports, TEXT("\n"));
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FReservedPublicationRecoveryTest, "WHFramework.Asset.Creator.ReservedPublicationRecovery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FReservedPublicationRecoveryTest::RunTest(const FString& Parameters)
{
	using namespace AssetCreation;
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Root = TEXT("/Game/Automation/Recovery_") + Suffix;
	const TGuardValue<FString> UseFixturePublications(TestPublicationRoot, Root / TEXT("Publications"));
	const FName TemplateName(*(TEXT("Recovery_") + Suffix));
	const FGuid Revision = FGuid::NewGuid();
	bool bRejectReadback = false;
	FAssetCreationTemplate Template;
	Template.Name = TemplateName;
	Template.Root = Root;
	Template.DefinitionClass = UVoxelMaterialSet::StaticClass();
	Template.SourceClass = UVoxelMaterialSet::StaticClass();
	Template.ValidateSource = [Revision](UObject&, FAssetCreationSourceState& State, FString&)
	{
		State.Revision = Revision;
		return true;
	};
	Template.PrepareProducts = [](UObject&, const FAssetCreationPlan&, TMap<FString, FString>&, TArray<FString>&, FString&)
	{
		return true;
	};
	Template.Validate = [&bRejectReadback](UObject& Target, FString& Error)
	{
		return !bRejectReadback || !Target.GetOutermost()->GetName().StartsWith(TEXT("/Temp/AssetCreatorReadback/")) ||
			Fail(Error, TEXT("Injected independent readback failure."));
	};
	if (!TestTrue(TEXT("Register fixture template"), FAssetCreationPlan::Register(MoveTemp(Template)))) return false;
	FString Error;
	UObject* Source = FVoxelEditorAssetIO::LoadOrCreate(UVoxelMaterialSet::StaticClass(), Root / TEXT("Source"), Error);
	FAssetCreationRequest Failed;
	Failed.Template = TemplateName;
	Failed.Name = TEXT("Fixture");
	Failed.Source = FSoftObjectPath(Source);
	Failed.SourceParameters = TEXT("Original settings");
	const FString PackageName = Root / TEXT("DA_Fixture");
	const FString ObjectPath = PackageName + TEXT(".DA_Fixture");
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
	FGuid ReservedId;
	TestTrue(TEXT("Derive the initial request ID"), CreateStableRequestId(Failed, ReservedId));
	FAssetCreationPlan Plan;
	UObject* Fixture = FVoxelEditorAssetIO::LoadOrCreate(UVoxelMaterialSet::StaticClass(), PackageName, Error);
	ON_SCOPE_EXIT
	{
		FAssetCreationPlan::Unregister(TemplateName);
		TMap<FGuid, UAssetPublicationRecord*> Records;
		FString CleanupError;
		if (FindPublicationAssets(Records, CleanupError) && Records.Contains(ReservedId))
		{
			if (!FAssetCreationPlan::RemoveReference(ReservedId, CleanupError)) AddError(CleanupError);
		}
		if (UAssetPublicationCatalog* Catalog = GetPublicationCatalog())
		{
			if (ObjectTools::DeleteAssets({FAssetData(Catalog)}, false) != 1) AddError(TEXT("Could not remove the recovery fixture catalog."));
		}
		if (Fixture && ObjectTools::DeleteAssets({FAssetData(Fixture)}, false) != 1) AddError(TEXT("Could not remove the recovery fixture."));
		if (Source && ObjectTools::DeleteAssets({FAssetData(Source)}, false) != 1) AddError(TEXT("Could not remove the recovery fixture source."));
	};
	if (!TestNotNull(TEXT("Create fixture source"), Source)) return false;
	if (!TestTrue(TEXT("Save fixture source"), SaveOutput(*Source, Error))) { AddError(Error); return false; }
	if (!TestTrue(TEXT("Seed the fixture catalog"), SavePublicationCatalog({}, Error))) { AddError(Error); return false; }
	if (!TestNotNull(TEXT("Create fixture"), Fixture)) return false;
	FMetaData& Metadata = Fixture->GetOutermost()->GetMetaData();
	Metadata.SetValue(Fixture, PendingKey, *ReservedId.ToString());
	if (!TestTrue(TEXT("Save the legacy reservation fixture"), SaveOutput(*Fixture, Error))) { AddError(Error); return false; }
	const FString OriginalHash = FAssetBuildFiles::FileHash(Filename);
	FAssetCreationRequest Replacement = Failed;
	Replacement.SourceParameters = TEXT("Corrected settings");
	Replacement.Target = FSoftObjectPath(ObjectPath);
	FAssetCreationPlan Reservation;
	Reservation.Request = Failed;
	Reservation.Request.RequestId = ReservedId;
	Reservation.Request.PublicationId = ReservedId;
	Reservation.MarkReservedTarget(*Fixture);
	TestTrue(TEXT("A newly reserved target accepts its original create request"), FAssetCreationPlan::Preview(Failed, Plan, Error));
	TestTrue(TEXT("The reservation still requires product generation"), Plan.bResumeReservation);
	TestFalse(TEXT("An ordinary retry cannot change the reserved request"), FAssetCreationPlan::Preview(Replacement, Plan, Error));
	Metadata.RemoveValue(Fixture, ReservationKey);
	FAssetCreationRequest Wrong = Failed;
	Wrong.SourceParameters = TEXT("A different failed request");
	TestFalse(TEXT("Reject a different request claiming the target"), FAssetCreationPlan::PreviewReservationRecovery(Wrong, Replacement, Plan, Error));
	Metadata.SetValue(Fixture, RecordKey, TEXT("completed"));
	TestFalse(TEXT("Reject completed metadata"), FAssetCreationPlan::PreviewReservationRecovery(Failed, Replacement, Plan, Error));
	Metadata.RemoveValue(Fixture, RecordKey);
	Metadata.SetValue(Fixture, OwnedOutputsKey, TEXT("/Game/Shared"));
	TestFalse(TEXT("Reject an output-bearing reservation"), FAssetCreationPlan::PreviewReservationRecovery(Failed, Replacement, Plan, Error));
	Metadata.RemoveValue(Fixture, OwnedOutputsKey);
	if (!TestTrue(TEXT("Preview original-path recovery"), FAssetCreationPlan::PreviewReservationRecovery(Failed, Replacement, Plan, Error))) { AddError(Error); return false; }
	TestEqual(TEXT("Preview preserves the original file"), FAssetBuildFiles::FileHash(Filename), OriginalHash);
	TestEqual(TEXT("Preview preserves the original publication ID"), Plan.Request.PublicationId, ReservedId);
	bRejectReadback = true;
	TestFalse(TEXT("An independent readback error fails recovery"), Plan.Execute(Error));
	TestTrue(TEXT("The injected failure was exercised"), Error.Contains(TEXT("Injected independent readback failure")));
	TestEqual(TEXT("Failed recovery restores the exact file"), FAssetBuildFiles::FileHash(Filename), OriginalHash);
	TestEqual(TEXT("Failed recovery restores pending metadata"), FString(Metadata.GetValue(Fixture, PendingKey)), ReservedId.ToString());
	TestTrue(TEXT("Failed recovery removes the staged metadata"), Metadata.GetValue(Fixture, PreparedKey).IsEmpty());
	bRejectReadback = false;
	if (!TestTrue(TEXT("Retry the verified recovery"), Plan.Execute(Error))) { AddError(Error); return false; }
	FAssetCreationRequest Saved;
	TestTrue(TEXT("Read the completed record through the normal entry"), FAssetCreationPlan::ReadRequest(*Fixture, Saved, Error));
	TestEqual(TEXT("Keep the target path"), Saved.Target, FSoftObjectPath(Fixture));
	TestEqual(TEXT("Keep the original publication ID"), Saved.PublicationId, ReservedId);
	TestFalse(TEXT("A completed target cannot be adopted a second time"), FAssetCreationPlan::PreviewReservationRecovery(Failed, Replacement, Plan, Error));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOrphanedPublicationSourceSettingsTest, "WHFramework.Asset.Creator.OrphanedSourceSettings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOrphanedPublicationSourceSettingsTest::RunTest(const FString& Parameters)
{
	const FSoftObjectPath Source(TEXT("/Game/Automation/RetiredSource.Asset"));
	const FSoftObjectPath OtherSource(TEXT("/Game/Automation/OtherSource.Asset"));
	const FName Raw(TEXT("Raw"));
	const FName Character(TEXT("Character"));
	TArray<FAssetCreationRequest> Drafts;
	for (const FName Template : {Raw, Character, FName(TEXT("Unselected"))})
	{
		FAssetCreationRequest& Draft = Drafts.AddDefaulted_GetRef();
		Draft.Source = Source;
		Draft.Template = Template;
	}
	FAssetCreationRequest& OtherDraft = Drafts.AddDefaulted_GetRef();
	OtherDraft.Source = OtherSource;
	OtherDraft.Template = Raw;

	TMap<FGuid, UAssetPublicationRecord*> Records;
	TArray<int32> Indices;
	FString Error;
	const auto Plan = [&]()
	{
		Indices.Reset();
		Error.Reset();
		return AssetCreation::PlanOrphanedSourceRequests(Source, {Raw, Character}, Drafts, Records, Indices, Error);
	};
	TestTrue(TEXT("Select exactly the two retired source configurations"), Plan());
	const TArray<int32> Expected{0, 1};
	TestTrue(TEXT("Keep other templates and the other source's Raw settings"), Indices == Expected);

	UAssetPublicationRecord* Record = NewObject<UAssetPublicationRecord>();
	Record->Request.PublicationId = FGuid::NewGuid();
	Record->Request.Source = Source;
	Records.Add(Record->Request.PublicationId, Record);
	TestFalse(TEXT("A publication using the source blocks retirement even under another template"), Plan());
	Record->Request.Source = OtherSource;
	Record->Request.Slots.FindOrAdd(TEXT("Body")).Source = Source;
	TestFalse(TEXT("A live publication using the retired source in a slot blocks retirement"), Plan());
	Record->Request.Slots.Reset();
	Drafts[0].PublicationId = Record->Request.PublicationId;
	TestFalse(TEXT("A live publication ID blocks a selected configuration"), Plan());
	Drafts[0].PublicationId.Invalidate();
	Record->Outputs.Add(TSoftObjectPtr<UObject>(Source));
	TestFalse(TEXT("A live publication output still referring to the source blocks retirement"), Plan());
	Records.Reset();

	const FString TargetPackage = TEXT("/Game/Automation/AssetCreator/") / FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* TargetOuter = CreatePackage(*TargetPackage);
	UObject* LoadedTarget = NewObject<UAssetPublicationCatalog>(TargetOuter, TEXT("ExistingTarget"), RF_Transient);
	Drafts[0].Target = FSoftObjectPath(LoadedTarget);
	TestTrue(TEXT("The target is discoverable without a saved package"),
		FPackageName::IsValidObjectPath(Drafts[0].Target.ToString()) && Drafts[0].Target.ResolveObject() == LoadedTarget);
	TestFalse(TEXT("A loaded target blocks retirement even without a publication record"), Plan());
	Drafts[0].Target.Reset();

	const FAssetCreationRequest Duplicate = Drafts[0];
	Drafts.Add(Duplicate);
	TestFalse(TEXT("Duplicate matching settings make the selection ambiguous"), Plan());
	Drafts.Pop(EAllowShrinking::No);
	Drafts.RemoveAt(1);
	TestFalse(TEXT("A missing template prevents partial cleanup of the other template"), Plan());
	return true;
}
#endif
