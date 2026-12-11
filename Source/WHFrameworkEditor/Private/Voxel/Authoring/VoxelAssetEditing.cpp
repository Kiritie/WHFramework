#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetAutoBinding.h"
#include "Voxel/Authoring/VoxelAssetCuboids.h"

#include "Common/Animation/AnimationAuthoring.h"
#include "Common/Asset/AssetRigAttachments.h"
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Containers/StringConv.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "JsonObjectConverter.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "Misc/Base64.h"
#include "Misc/FileHelper.h"
#include "Misc/Compression.h"
#include "Misc/Change.h"
#include "Misc/ITransaction.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "ScopedTransaction.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonWriter.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelTemplate.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"
#include "Voxel/Authoring/VoxelAssetGeometryTools.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace VoxelAssetEditingPrivate
{
	constexpr int32 MaxSockets = 256;
	constexpr int32 MaxHistory = 2048;
	constexpr int64 MaxHistoryBytes = 32ll * 1024ll * 1024ll;
	constexpr int64 MaxSourceJsonBytes = 256ll * 1024ll * 1024ll;
	constexpr int64 MaxPartJsonBytes = 128ll * 1024ll * 1024ll;
	constexpr int64 MaxManifestBytes = 1024ll * 1024ll;
	constexpr int64 MaxReferencePixelsBytes = 128ll * 1024ll * 1024ll;
	constexpr const TCHAR* TransferManifestFilename = TEXT("manifest.json");
	constexpr uint8 SnapshotMagic[] = {'V', 'X', 'S', 'N', 'A', 'P', '0', '1'};
	constexpr int32 PortablePackageFormat = 3;

	bool IsSourceTexturePixels(const FProperty& Property)
	{
		return Property.GetOwnerStruct() == FAssetSourceTexture::StaticStruct() &&
			Property.GetFName() == GET_MEMBER_NAME_CHECKED(FAssetSourceTexture, Pixels);
	}

	const FJsonObjectConverter::CustomExportCallback ExportReferencePixels = FJsonObjectConverter::CustomExportCallback::CreateLambda(
		[](FProperty* Property, const void* Value) -> TSharedPtr<FJsonValue>
		{
			if (IsSourceTexturePixels(*Property))
			{
				const TArray<uint8>& Pixels = *static_cast<const TArray<uint8>*>(Value);
				return MakeShared<FJsonValueString>(FBase64::Encode(Pixels));
			}
			return nullptr;
		});

	const FJsonObjectConverter::CustomImportCallback ImportReferencePixels = FJsonObjectConverter::CustomImportCallback::CreateLambda(
		[](const TSharedPtr<FJsonValue>& JsonValue, FProperty* Property, void* Value)
		{
			const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
			const TSharedPtr<FJsonObject>* TextureObject = nullptr;
			if (!StructProperty || StructProperty->Struct != FAssetSourceTexture::StaticStruct() ||
				!JsonValue->TryGetObject(TextureObject) || !TextureObject || !TextureObject->IsValid())
			{
				return false;
			}

			FString Encoded;
			if (!(*TextureObject)->TryGetStringField(TEXT("pixels"), Encoded))
			{
				return false;
			}

			FAssetSourceTexture Texture;
			if (Encoded.Len() > ((MaxReferencePixelsBytes + 2) / 3) * 4 ||
				(!Encoded.IsEmpty() && !FBase64::Decode(Encoded, Texture.Pixels)) ||
				Texture.Pixels.Num() > MaxReferencePixelsBytes)
			{
				return false;
			}

			// The converter checks for a JSON array before calling an import callback on an array property.
			TMap<FJsonObject::FStringType, TSharedPtr<FJsonValue>> Fields = (*TextureObject)->Values;
			Fields.Remove(TEXT("pixels"));
			if (!FJsonObjectConverter::JsonAttributesToUStruct(Fields, FAssetSourceTexture::StaticStruct(), &Texture))
			{
				return false;
			}
			*static_cast<FAssetSourceTexture*>(Value) = MoveTemp(Texture);
			return true;
		});

	// Weight-file v1 uses signed fixed-point coordinates and explicit little-endian integers.
	int64 QuantizeBindingValue(double InValue)
	{
		const int64 Magnitude = FMath::FloorToInt64(FMath::Abs(InValue) * 10000.0 + 0.5);
		return InValue < 0.0 ? -Magnitude : Magnitude;
	}

	void WriteBindingVector(FArchive& InWriter, const FVector& InVector)
	{
		int64 X = QuantizeBindingValue(InVector.X);
		int64 Y = QuantizeBindingValue(InVector.Y);
		int64 Z = QuantizeBindingValue(InVector.Z);
		InWriter << X << Y << Z;
	}

	void WriteBindingName(FArchive& InWriter, const FString& InName)
	{
		FTCHARToUTF8 Name(*InName);
		uint32 NumBytes = Name.Length();
		InWriter << NumBytes;
		InWriter.Serialize(const_cast<ANSICHAR*>(Name.Get()), NumBytes);
	}

	FString BindingDigest(const TArray<uint8>& InBytes)
	{
		FMD5 Digest;
		Digest.Update(InBytes.GetData(), InBytes.Num());
		uint8 Result[16];
		Digest.Final(Result);
		return BytesToHex(Result, UE_ARRAY_COUNT(Result));
	}

	FString RigBindingFingerprint(const TArray<FAnimationAuthoringBone>& InBones)
	{
		TMap<FGuid, FString> Names;
		TArray<const FAnimationAuthoringBone*> SortedBones;
		for (const FAnimationAuthoringBone& Bone : InBones)
		{
			Names.Add(Bone.Id, Bone.Name.ToString());
			SortedBones.Add(&Bone);
		}
		SortedBones.Sort([&Names](const FAnimationAuthoringBone& A, const FAnimationAuthoringBone& B)
		{
			return Names.FindChecked(A.Id).Compare(Names.FindChecked(B.Id), ESearchCase::CaseSensitive) < 0;
		});
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes, true);
		uint32 BoneCount = InBones.Num();
		Writer << BoneCount;
		for (const FAnimationAuthoringBone* Bone : SortedBones)
		{
			WriteBindingName(Writer, Names.FindChecked(Bone->Id));
			WriteBindingName(Writer, Names.FindRef(Bone->Parent));
			const FTransform& Transform = Bone->LocalTransform;
			WriteBindingVector(Writer, Transform.GetTranslation());
			const FQuat Rotation = Transform.GetRotation();
			int64 RotationValues[] = {QuantizeBindingValue(Rotation.X), QuantizeBindingValue(Rotation.Y),
				QuantizeBindingValue(Rotation.Z), QuantizeBindingValue(Rotation.W)};
			bool bNegate = false;
			for (const int64 Component : RotationValues)
			{
				if (Component != 0)
				{
					bNegate = Component < 0;
					break;
				}
			}
			for (int64 Component : RotationValues)
			{
				Component = bNegate ? -Component : Component;
				Writer << Component;
			}
			WriteBindingVector(Writer, Transform.GetScale3D());
		}
		return BindingDigest(Bytes);
	}

	// 对象键排序后编码，数组保序；摘要与 JSON 空白或对象字段排列无关。
	TSharedPtr<FJsonValue> CanonicalRecoveryValue(const TSharedPtr<FJsonValue>& InValue, int32 InDepth)
	{
		if (!InValue.IsValid() || InDepth > 64)
		{
			return nullptr;
		}
		if (InValue->Type == EJson::Object)
		{
			const TSharedPtr<FJsonObject> Source = InValue->AsObject();
			TArray<FString> Keys;
			for (const auto& Entry : Source->Values) Keys.Add(FString(Entry.Key));
			Keys.Sort();
			TSharedRef<FJsonObject> Sorted = MakeShared<FJsonObject>();
			for (const FString& Key : Keys)
			{
				TSharedPtr<FJsonValue> Value = CanonicalRecoveryValue(Source->TryGetField(Key), InDepth + 1);
				if (!Value.IsValid())
				{
					return nullptr;
				}
				Sorted->SetField(Key, Value);
			}
			return MakeShared<FJsonValueObject>(Sorted);
		}
		if (InValue->Type == EJson::Array)
		{
			TArray<TSharedPtr<FJsonValue>> Sorted;
			for (const TSharedPtr<FJsonValue>& Item : InValue->AsArray())
			{
				TSharedPtr<FJsonValue> Value = CanonicalRecoveryValue(Item, InDepth + 1);
				if (!Value.IsValid())
				{
					return nullptr;
				}
				Sorted.Add(Value);
			}
			return MakeShared<FJsonValueArray>(Sorted);
		}
		return InValue;
	}

	bool RecoveryChecksum(const TSharedRef<FJsonObject>& InRoot, FString& OutHash)
	{
		TSharedRef<FJsonObject> Payload = MakeShared<FJsonObject>();
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : InRoot->Values)
		{
			if (Field.Key != TEXT("snapshot_hash"))
			{
				Payload->SetField(Field.Key, Field.Value);
			}
		}
		const TSharedPtr<FJsonValue> Canonical = CanonicalRecoveryValue(MakeShared<FJsonValueObject>(Payload), 0);
		if (!Canonical.IsValid())
		{
			return false;
		}
		FString Json;
		if (!FJsonSerializer::Serialize(Canonical->AsObject().ToSharedRef(), TJsonWriterFactory<>::Create(&Json)))
		{
			return false;
		}
		const FTCHARToUTF8 Utf8(*Json);
		FMD5 Digest;
		Digest.Update(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		uint8 Bytes[16];
		Digest.Final(Bytes);
		OutHash = BytesToHex(Bytes, 16);
		return true;
	}

	int64 HistoryRecordBytes(const FVoxelAssetGenerationRecord& InRecord)
	{
		int64 Result = sizeof(FVoxelAssetGenerationRecord) + int64(InRecord.Selection.Num()) * sizeof(FIntVector);
		for (const FString* Value : {&InRecord.ToolVersion, &InRecord.ServiceEndpoint, &InRecord.Prompt, &InRecord.Model,
			&InRecord.RequestId, &InRecord.InputHash, &InRecord.OutputHash, &InRecord.OperationsJson})
		{
			Result += int64(Value->Len()) * sizeof(TCHAR);
		}
		return Result;
	}

	template<typename EntryType>
	FString Text(const EntryType& InEntry)
	{
		FString Result;
		FJsonObjectConverter::UStructToJsonObjectString(EntryType::StaticStruct(), &InEntry, Result, 0, 0);
		return Result;
	}

	template<typename EntryType>
	bool SameLockedEntry(const EntryType& InBefore, const EntryType* InAfter, bool bInAllowUnlock)
	{
		if (!InAfter)
		{
			return false;
		}
		if (Text(InBefore) == Text(*InAfter))
		{
			return true;
		}
		if (!bInAllowUnlock || !InBefore.bLocked || InAfter->bLocked)
		{
			return false;
		}
		EntryType Unlocked = *InAfter;
		Unlocked.bLocked = InBefore.bLocked;
		return Text(InBefore) == Text(Unlocked);
	}

	template<typename EntryType>
	const EntryType* Find(const TArray<EntryType>& InArray, const FGuid& InId)
	{
		return InArray.FindByPredicate([&InId](const EntryType& Entry) { return Entry.Id == InId; });
	}

	template<typename EntryType>
	EntryType* Find(TArray<EntryType>& InArray, const FGuid& InId)
	{
		return InArray.FindByPredicate([&InId](const EntryType& Entry) { return Entry.Id == InId; });
	}

	template<typename EntryType>
	bool Put(TArray<EntryType>& InOutArray, const EntryType& InEntry, FString& OutError)
	{
		if (!InEntry.Id.IsValid())
		{
			OutError = TEXT("Entry needs a stable GUID");
			return false;
		}
		if (EntryType* Existing = Find(InOutArray, InEntry.Id))
		{
			*Existing = InEntry;
		}
		else
		{
			InOutArray.Add(InEntry);
		}
		return true;
	}

	template<typename EntryType>
	bool Remove(TArray<EntryType>& InOutArray, const FGuid& InId, FString& OutError)
	{
		const int32 Removed = InOutArray.RemoveAll([&InId](const EntryType& Entry) { return Entry.Id == InId; });
		if (Removed == 0)
		{
			OutError = TEXT("Referenced entry was not found");
			return false;
		}
		return true;
	}

	bool IsTransformValid(const FTransform& InTransform)
	{
		return !InTransform.ContainsNaN() && InTransform.GetRotation().IsNormalized() &&
			InTransform.GetScale3D().GetMin() > 0.001 && InTransform.GetScale3D().GetMax() < 1000.0 &&
			InTransform.GetTranslation().GetAbsMax() < 1000000.0;
	}

	bool SamePosition(const FIntVector& InLeft, const FIntVector& InRight)
	{
		if (InLeft.X != InRight.X)
		{
			return InLeft.X < InRight.X;
		}
		if (InLeft.Y != InRight.Y)
		{
			return InLeft.Y < InRight.Y;
		}
		return InLeft.Z < InRight.Z;
	}

	template<typename EntryType>
	void SortIds(TArray<EntryType>& InOutArray)
	{
		InOutArray.Sort([](const EntryType& Left, const EntryType& Right) { return Left.Id.ToString() < Right.Id.ToString(); });
	}

	bool IsWithin(const FIntVector& InPosition, const FIntVector& InMin, const FIntVector& InMax)
	{
		return InPosition.X >= InMin.X && InPosition.Y >= InMin.Y && InPosition.Z >= InMin.Z &&
			InPosition.X <= InMax.X && InPosition.Y <= InMax.Y && InPosition.Z <= InMax.Z;
	}

	FString RecoveryPath(const UVoxelAsset& InAsset)
	{
		return FPaths::ProjectSavedDir() / TEXT("Voxels") / InAsset.Data.Id.ToString(EGuidFormats::Digits) / TEXT("Recovery.json");
	}
}

FString FVoxelAssetEditing::ManagedRoot(const UVoxelAsset& InAsset)
{
	return InAsset.GetManagedRoot();
}

void FVoxelAssetEditing::SetManagedPaths(const UVoxelAsset& InAsset, FVoxelAssetData& InOutData, const FString& InDomain)
{
	InAsset.SetManagedPaths(InOutData, InDomain);
}

bool FVoxelAssetEditing::ValidateManagedPaths(const UVoxelAsset& InAsset, FString& OutError)
{
	return ValidateManagedPaths(InAsset, InAsset.Data, OutError);
}

bool FVoxelAssetEditing::FindIdentityAssets(const FGuid& InId, TArray<FSoftObjectPath>& OutAssets, FString& OutError)
{
	OutAssets.Reset();
	if (!InId.IsValid())
	{
		OutError = TEXT("The voxel asset has no valid GUID.");
		return false;
	}
	TSet<FSoftObjectPath> LoadedPaths;
	for (TObjectIterator<UVoxelAsset> It; It; ++It)
	{
		const UVoxelAsset* Asset = *It;
		if (IsValid(Asset) && Asset->IsAsset())
		{
			const FSoftObjectPath Path(Asset);
			LoadedPaths.Add(Path);
			if (Asset->Data.Id == InId) OutAssets.AddUnique(Path);
		}
	}
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	Registry.WaitForCompletion();
	FARFilter Filter;
	Filter.ClassPaths.Add(UVoxelAsset::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	TArray<FAssetData> Matches;
	if (!Registry.GetAssets(Filter, Matches, false))
	{
		OutError = TEXT("Could not enumerate voxel assets to verify GUID ownership.");
		return false;
	}
	for (const FAssetData& Match : Matches)
	{
		if (LoadedPaths.Contains(Match.GetSoftObjectPath())) continue;
		FString IndexedId;
		const bool bHasIndexedId = Match.GetTagValue(TEXT("VoxelAssetGuid"), IndexedId);
		FGuid OtherId;
		if (Match.IsAssetLoaded() || !bHasIndexedId || !FGuid::Parse(IndexedId, OtherId))
		{
			// Assets saved before GUID tags were introduced have to be loaded to
			// prove uniqueness. Loaded assets may also have newer, unsaved IDs.
			const UVoxelAsset* Other = Cast<UVoxelAsset>(Match.GetAsset());
			if (!Other)
			{
				OutError = TEXT("Could not verify the voxel GUID of ") + Match.GetObjectPathString();
				return false;
			}
			OtherId = Other->Data.Id;
		}
		if (OtherId == InId)
		{
			OutAssets.AddUnique(Match.GetSoftObjectPath());
		}
	}
	return true;
}

bool FVoxelAssetEditing::ValidateUniqueIdentity(const UVoxelAsset& InAsset, FString& OutError)
{
	TArray<FSoftObjectPath> Matches;
	if (!FindIdentityAssets(InAsset.Data.Id, Matches, OutError)) return false;
	const FSoftObjectPath CurrentPath(&InAsset);
	for (const FSoftObjectPath& Match : Matches)
	{
		if (Match != CurrentPath)
		{
			OutError = TEXT("The voxel GUID is also used by ") + Match.ToString();
			return false;
		}
	}
	return true;
}

bool FVoxelAssetEditing::ValidateManagedPaths(const UVoxelAsset& InAsset, const FVoxelAssetData& InData, FString& OutError)
{
	if (!InData.Id.IsValid())
	{
		OutError = TEXT("Generated resources require a valid voxel asset GUID.");
		return false;
	}
	const FString Root = ManagedRoot(InAsset);
	const FString Identity = InData.Id.ToString(EGuidFormats::Digits);
	const FVoxelAssetPaths& Paths = InData.Paths;
	const FString Directory = Root / Identity;
	for (const FString* Entry : {&Paths.Meshes, &Paths.Materials, &Paths.Animations, &Paths.Textures, &Paths.DataAssets, &Paths.IconSources})
	{
		if (Root.IsEmpty() || *Entry != Directory || !FPackageName::IsValidLongPackageName(*Entry))
		{
			OutError = TEXT("Generated resources must use the source module's voxel identity directory: ") + *Entry;
			return false;
		}
	}
	return true;
}

void FVoxelAssetEditing::Normalize(FVoxelAssetData& InOutData)
{
	using namespace VoxelAssetEditingPrivate;
	SortIds(InOutData.Palette);
	SortIds(InOutData.Parts);
	SortIds(InOutData.Bones);
	SortIds(InOutData.Clips);
	SortIds(InOutData.Poses);
	SortIds(InOutData.Sockets);
	SortIds(InOutData.Collision);
	SortIds(InOutData.References);
	for (FVoxelAssetPart& Part : InOutData.Parts)
	{
		Part.Cells.Sort([](const FVoxelAssetCell& Left, const FVoxelAssetCell& Right) { return SamePosition(Left.Position, Right.Position); });
		Part.Cuboids.Sort([](const FVoxelAssetCuboid& Left, const FVoxelAssetCuboid& Right)
		{
			if (Left.MinimumCm.X != Right.MinimumCm.X) return Left.MinimumCm.X < Right.MinimumCm.X;
			if (Left.MinimumCm.Y != Right.MinimumCm.Y) return Left.MinimumCm.Y < Right.MinimumCm.Y;
			return Left.MinimumCm.Z < Right.MinimumCm.Z;
		});
		for (FVoxelAssetCell& Cell : Part.Cells)
		{
			Cell.Weights.Sort([](const FVoxelAssetWeight& Left, const FVoxelAssetWeight& Right) { return Left.Bone.ToString() < Right.Bone.ToString(); });
		}
		for (FVoxelAssetCuboid& Voxel : Part.Cuboids)
		{
			Voxel.Weights.Sort([](const FVoxelAssetWeight& Left, const FVoxelAssetWeight& Right) { return Left.Bone.ToString() < Right.Bone.ToString(); });
		}
	}
	for (FAnimationAuthoringClip& Clip : InOutData.Clips)
	{
		Clip.Tracks.Sort([](const FAnimationAuthoringTrack& Left, const FAnimationAuthoringTrack& Right) { return Left.Bone.ToString() < Right.Bone.ToString(); });
		for (FAnimationAuthoringTrack& Track : Clip.Tracks)
		{
			Track.Keys.Sort([](const FAnimationAuthoringKey& Left, const FAnimationAuthoringKey& Right) { return Left.Frame < Right.Frame; });
		}
		// 层顺序参与混合，不能按 GUID 排序；仅规范层内部无序集合。
		for (FAnimationAuthoringLayer& Layer : Clip.Layers)
		{
			Layer.BoneMask.Sort([](const FGuid& Left, const FGuid& Right) { return Left.ToString() < Right.ToString(); });
			Layer.Tracks.Sort([](const FAnimationAuthoringTrack& Left, const FAnimationAuthoringTrack& Right) { return Left.Bone.ToString() < Right.Bone.ToString(); });
			for (FAnimationAuthoringTrack& Track : Layer.Tracks)
			{
				Track.Keys.Sort([](const FAnimationAuthoringKey& Left, const FAnimationAuthoringKey& Right) { return Left.Frame < Right.Frame; });
			}
		}
		SortIds(Clip.Contacts);
		SortIds(Clip.Markers);
	}
}

FString FVoxelAssetEditing::Fingerprint(const FVoxelAssetData& InData, bool bIncludeEmbeddedImages, bool bIncludeStaticFoliageWind)
{
	FVoxelAssetData Normalized = InData;
	if (!bIncludeEmbeddedImages)
	{
		Normalized.References.RemoveAll([](const FVoxelAssetReference& Reference) { return Reference.EmbeddedTexture.HasPixels(); });
	}
	Normalize(Normalized);
	// Preserve the serialized LOD representation used by saved build and recovery checksums.
	Normalized.LOD.PrepareLegacyFingerprint();
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes, true);
	class FSourceFingerprintArchive final : public FObjectAndNameAsStringProxyArchive
	{
	public:
		FSourceFingerprintArchive(FArchive& InInner, bool bInHasPolygonData, bool bInStaticFoliageWind, bool bInHasEmbeddedImages, bool bInHasRetargetSource)
			: FObjectAndNameAsStringProxyArchive(InInner, false), bHasPolygonData(bInHasPolygonData), bStaticFoliageWind(bInStaticFoliageWind), bHasEmbeddedImages(bInHasEmbeddedImages), bHasRetargetSource(bInHasRetargetSource)
		{
		}

		virtual bool ShouldSkipProperty(const FProperty* InProperty) const override
		{
			// 空的多边形字段不改变既有像素源及快照的指纹。
			return (InProperty->GetOwnerStruct() == FVoxelAssetLOD::StaticStruct() &&
				InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetLOD, Levels)) ||
				(InProperty->GetOwnerStruct() == FVoxelAssetData::StaticStruct() &&
				InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetData, MontageSlotGroups)) ||
				(!bHasRetargetSource && InProperty->GetOwnerStruct() == FVoxelAssetData::StaticStruct() &&
				InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetData, SourceIKRig)) ||
				(!bHasPolygonData && InProperty->GetOwnerStruct() == FVoxelAssetPart::StaticStruct() &&
				InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, PolygonSurface)) ||
				(!bStaticFoliageWind && InProperty->GetOwnerStruct() == FVoxelAssetData::StaticStruct() &&
				InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetData, bStaticFoliageWind)) ||
				(!bHasEmbeddedImages && InProperty->GetOwnerStruct() == FVoxelAssetReference::StaticStruct() &&
					InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetReference, EmbeddedTexture)) ||
				(InProperty->GetOwnerStruct() == FVoxelAssetSocket::StaticStruct() &&
					(InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetSocket, PreviewAsset) ||
						InProperty->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetSocket, PreviewSocket))) ||
				FObjectAndNameAsStringProxyArchive::ShouldSkipProperty(InProperty);
		}

	private:
		bool bHasPolygonData;
		bool bStaticFoliageWind;
		bool bHasEmbeddedImages;
		bool bHasRetargetSource;
	};
	const bool bHasPolygonData = Normalized.Parts.ContainsByPredicate([](const FVoxelAssetPart& Part)
	{
		return Part.PolygonSurface.Palette.IsValid() || !Part.PolygonSurface.Vertices.IsEmpty() || !Part.PolygonSurface.Indices.IsEmpty();
	});
	const bool bHasEmbeddedImages = Normalized.References.ContainsByPredicate([](const FVoxelAssetReference& Reference)
	{
		return !Reference.EmbeddedTexture.Pixels.IsEmpty();
	});
	FSourceFingerprintArchive Archive(Writer, bHasPolygonData, bIncludeStaticFoliageWind && Normalized.bStaticFoliageWind, bHasEmbeddedImages, !Normalized.SourceIKRig.IsNull());
	FVoxelAssetData::StaticStruct()->SerializeItem(Archive, &Normalized, nullptr);
	// Keep legacy fingerprints for empty maps and ignore insertion order.
	if (!Normalized.MontageSlotGroups.IsEmpty())
	{
		Normalized.MontageSlotGroups.KeySort(FNameLexicalLess());
		Archive << Normalized.MontageSlotGroups;
	}
	FMD5 Digest;
	Digest.Update(Bytes.GetData(), Bytes.Num());
	uint8 Result[16];
	Digest.Final(Result);
	return BytesToHex(Result, 16);
}

bool FVoxelAssetEditing::Validate(const FVoxelAssetData& InData, FString& OutError, const TAtomic<bool>* InCancel)
{
	using namespace VoxelAssetEditingPrivate;
	const FVoxelAssetLimits Limits;
	OutError.Reset();
	if (!FVoxelAssetGeometryTools::ValidateLOD(InData.LOD, OutError))
	{
		return false;
	}
	if (!InData.Id.IsValid() || InData.Name.IsNone() || InData.Parts.Num() > Limits.MaxParts ||
		InData.Palette.Num() > Limits.MaxPalette || InData.Bones.Num() > Limits.MaxBones || InData.Clips.Num() > Limits.MaxClips ||
		InData.Sockets.Num() > MaxSockets || InData.RuntimeIKChains.Num() > Limits.MaxBones || InData.Collision.Num() > 256 || InData.References.Num() > 16 || InData.Poses.Num() > 128)
	{
		OutError = TEXT("Invalid source identity or authoring capacity exceeded");
		return false;
	}
	TSet<FGuid> Ids;
	Ids.Add(InData.Id);
	auto Unique = [&Ids, &OutError](const FGuid& Id)
	{
		if (!Id.IsValid() || Ids.Contains(Id))
		{
			OutError = TEXT("Missing or duplicate stable GUID");
			return false;
		}
		Ids.Add(Id);
		return true;
	};
	TSet<FGuid> PaletteIds;
	for (const FVoxelAssetPalette& Entry : InData.Palette)
	{
		if (!Unique(Entry.Id))
		{
			return false;
		}
		const bool bKnownSurface = Entry.Surface == EVoxelAssetSurface::Opaque || Entry.Surface == EVoxelAssetSurface::Metal ||
			Entry.Surface == EVoxelAssetSurface::Emissive || Entry.Surface == EVoxelAssetSurface::Translucent;
		if (!bKnownSurface || !FMath::IsFinite(Entry.Color.R) || !FMath::IsFinite(Entry.Color.G) || !FMath::IsFinite(Entry.Color.B) || !FMath::IsFinite(Entry.Color.A) ||
			!FMath::IsFinite(Entry.Roughness) || !FMath::IsFinite(Entry.Metallic) || !FMath::IsFinite(Entry.Emissive) ||
			Entry.Roughness < 0.0f || Entry.Roughness > 1.0f || Entry.Metallic < 0.0f || Entry.Metallic > 1.0f ||
			Entry.Emissive < 0.0f || Entry.Emissive > 100.0f || Entry.Color.A < 0.0f || Entry.Color.A > 1.0f)
		{
			OutError = TEXT("Invalid palette surface or color");
			return false;
		}
		PaletteIds.Add(Entry.Id);
	}
	TSet<FGuid> BoneIds;
	for (const FAnimationAuthoringBone& Bone : InData.Bones)
	{
		if (!Unique(Bone.Id))
		{
			return false;
		}
		BoneIds.Add(Bone.Id);
	}
	TSet<FName> IKGoals;
	for (const FVoxelAssetIKChain& Chain : InData.RuntimeIKChains)
	{
		if (!Unique(Chain.Id) || Chain.Goal.IsNone() || IKGoals.Contains(Chain.Goal) || !BoneIds.Contains(Chain.EndBone) ||
			(Chain.Solver != EVoxelRuntimeIKSolver::Limb && Chain.Solver != EVoxelRuntimeIKSolver::BoneTransform) ||
			(Chain.Solver == EVoxelRuntimeIKSolver::Limb && (!BoneIds.Contains(Chain.StartBone) || Chain.StartBone == Chain.EndBone)))
		{
			OutError = TEXT("Runtime IK goals require valid bones and a supported solver; limb chains also require distinct start and end bones.");
			return false;
		}
		IKGoals.Add(Chain.Goal);
		if (Chain.Solver == EVoxelRuntimeIKSolver::BoneTransform) continue;
		const FAnimationAuthoringBone* End = InData.Bones.FindByPredicate([&Chain](const FAnimationAuthoringBone& Bone) { return Bone.Id == Chain.EndBone; });
		FGuid Parent = End->Parent;
		int32 Depth = 0;
		while (Parent.IsValid() && Parent != Chain.StartBone && Depth++ < InData.Bones.Num())
		{
			const FAnimationAuthoringBone* Bone = InData.Bones.FindByPredicate([&Parent](const FAnimationAuthoringBone& Entry) { return Entry.Id == Parent; });
			Parent = Bone ? Bone->Parent : FGuid();
		}
		if (Parent != Chain.StartBone || Depth < 1)
		{
			OutError = TEXT("Runtime limb IK requires at least three bones from start to end.");
			return false;
		}
	}
	int64 TotalCells = 0;
	TSet<FGuid> PartIds;
	for (const FVoxelAssetPart& Part : InData.Parts)
	{
		if (!Unique(Part.Id))
		{
			return false;
		}
		PartIds.Add(Part.Id);
		TotalCells += int64(Part.Cells.Num()) + Part.Cuboids.Num();
		const TCHAR* PartError = nullptr;
		if (!IsTransformValid(Part.LocalTransform))
		{
			PartError = TEXT("invalid local transform");
		}
		else if (Part.PivotCm.ContainsNaN() || Part.PivotCm.GetAbsMax() > 1000000.0)
		{
			PartError = TEXT("invalid pivot");
		}
		else if (!FMath::IsFinite(Part.CellSizeCm) || Part.CellSizeCm < 0.125 || Part.CellSizeCm > 25.0)
		{
			PartError = TEXT("local cell size is outside 0.125–25 cm");
		}
		else if (TotalCells > Limits.MaxCells)
		{
			PartError = TEXT("source cell budget exceeded");
		}
		else if (!Part.Cells.IsEmpty() && (Part.bVariableSizeVoxels || !Part.Cuboids.IsEmpty()))
		{
			PartError = TEXT("grid cells cannot be combined with variable-size voxels");
		}
		if (PartError)
		{
			OutError = FString::Printf(TEXT("Part '%s': %s (cell size %.6g cm, source cells %lld/%d)"),
				*Part.Name.ToString(), PartError, Part.CellSizeCm, static_cast<long long>(TotalCells), Limits.MaxCells);
			return false;
		}
		const FVoxelAssetPolygonSurface& Surface = Part.PolygonSurface;
		if (!Surface.Vertices.IsEmpty() || !Surface.Indices.IsEmpty() || Surface.Palette.IsValid())
		{
			OutError = TEXT("This legacy polygon source cannot build voxel geometry. Migrate its published mesh or import an FBX into a Character Asset.");
			return false;
		}
		TArray<const FVoxelAssetCuboid*> SortedCuboids;
		for (const FVoxelAssetCuboid& Voxel : Part.Cuboids)
		{
			if (Voxel.MinimumCm.ContainsNaN() || Voxel.SizeCm.ContainsNaN() || Voxel.SizeCm.GetMin() <= 0.0 ||
				Voxel.MinimumCm.GetAbsMax() > 1000000.0 || (Voxel.MinimumCm + Voxel.SizeCm).GetAbsMax() > 1000000.0 ||
				!PaletteIds.Contains(Voxel.Palette) || Voxel.Weights.Num() > 4)
			{
				OutError = TEXT("Invalid variable-size voxel bounds, palette or influence count");
				return false;
			}
			float Sum = 0.0f;
			TSet<FGuid> WeightedBones;
			for (const FVoxelAssetWeight& Influence : Voxel.Weights)
			{
				if (!BoneIds.Contains(Influence.Bone) || WeightedBones.Contains(Influence.Bone) || !FMath::IsFinite(Influence.Weight) || Influence.Weight <= 0.0f)
				{
					OutError = TEXT("Invalid voxel skin influence");
					return false;
				}
				WeightedBones.Add(Influence.Bone);
				Sum += Influence.Weight;
			}
			if (!Voxel.Weights.IsEmpty() && !FMath::IsNearlyEqual(Sum, 1.0f, 0.001f))
			{
				OutError = TEXT("Voxel skin weights must sum to one");
				return false;
			}
			SortedCuboids.Add(&Voxel);
		}
		// Sweep along the axis with the fewest candidate pairs; thin walls and slabs
		// often overlap heavily along one axis but are disjoint along another.
		int32 SweepAxis = 0;
		int64 FewestPairs = MAX_int64;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			SortedCuboids.Sort([Axis](const FVoxelAssetCuboid& A, const FVoxelAssetCuboid& B) { return A.MinimumCm[Axis] < B.MinimumCm[Axis]; });
			TArray<double> Ends;
			Ends.Reserve(SortedCuboids.Num());
			for (const FVoxelAssetCuboid* Voxel : SortedCuboids) Ends.Add(Voxel->MinimumCm[Axis] + Voxel->SizeCm[Axis]);
			Ends.Sort();
			int32 Expired = 0;
			int64 Pairs = 0;
			for (int32 Index = 0; Index < SortedCuboids.Num(); ++Index)
			{
				while (Expired < Index && Ends[Expired] <= SortedCuboids[Index]->MinimumCm[Axis]) ++Expired;
				Pairs += Index - Expired;
			}
			if (Pairs < FewestPairs) { FewestPairs = Pairs; SweepAxis = Axis; }
		}
		SortedCuboids.Sort([SweepAxis](const FVoxelAssetCuboid& A, const FVoxelAssetCuboid& B) { return A.MinimumCm[SweepAxis] < B.MinimumCm[SweepAxis]; });
		const int32 UAxis = (SweepAxis + 1) % 3;
		const int32 VAxis = (SweepAxis + 2) % 3;
		for (int32 First = 0; First < SortedCuboids.Num(); ++First)
		{
			if (InCancel && InCancel->Load()) { OutError = TEXT("Source validation cancelled"); return false; }
			const FVoxelAssetCuboid& A = *SortedCuboids[First];
			for (int32 Next = First + 1; Next < SortedCuboids.Num() && SortedCuboids[Next]->MinimumCm[SweepAxis] < A.MinimumCm[SweepAxis] + A.SizeCm[SweepAxis]; ++Next)
			{
				const FVoxelAssetCuboid& B = *SortedCuboids[Next];
				if (FVoxelAssetCuboids::Overlaps(A.MinimumCm[SweepAxis], A.MinimumCm[SweepAxis] + A.SizeCm[SweepAxis], B.MinimumCm[SweepAxis], B.MinimumCm[SweepAxis] + B.SizeCm[SweepAxis]) &&
					FVoxelAssetCuboids::Overlaps(A.MinimumCm[UAxis], A.MinimumCm[UAxis] + A.SizeCm[UAxis], B.MinimumCm[UAxis], B.MinimumCm[UAxis] + B.SizeCm[UAxis]) &&
					FVoxelAssetCuboids::Overlaps(A.MinimumCm[VAxis], A.MinimumCm[VAxis] + A.SizeCm[VAxis], B.MinimumCm[VAxis], B.MinimumCm[VAxis] + B.SizeCm[VAxis]))
				{
					OutError = TEXT("Variable-size voxels overlap");
					return false;
				}
			}
		}
		TSet<FIntVector> Occupied;
		for (const FVoxelAssetCell& Cell : Part.Cells)
		{
			if (InCancel && InCancel->Load())
			{
				OutError = TEXT("Source validation cancelled");
				return false;
			}
			if (Occupied.Contains(Cell.Position) || !PaletteIds.Contains(Cell.Palette) ||
				FMath::Abs(int64(Cell.Position.X)) > Limits.MaxCoordinate || FMath::Abs(int64(Cell.Position.Y)) > Limits.MaxCoordinate ||
				FMath::Abs(int64(Cell.Position.Z)) > Limits.MaxCoordinate || Cell.Weights.Num() > 4)
			{
				OutError = TEXT("Duplicate cell, invalid palette, coordinate or influence count");
				return false;
			}
			Occupied.Add(Cell.Position);
			float Sum = 0.0f;
			TSet<FGuid> WeightedBones;
			for (const FVoxelAssetWeight& Influence : Cell.Weights)
			{
				if (!BoneIds.Contains(Influence.Bone) || WeightedBones.Contains(Influence.Bone) || !FMath::IsFinite(Influence.Weight) || Influence.Weight <= 0.0f)
				{
					OutError = TEXT("Invalid skin influence");
					return false;
				}
				WeightedBones.Add(Influence.Bone);
				Sum += Influence.Weight;
			}
			if (!Cell.Weights.IsEmpty() && !FMath::IsNearlyEqual(Sum, 1.0f, 0.001f))
			{
				OutError = TEXT("Skin weights must sum to one");
				return false;
			}
		}
	}
	TMap<FGuid, FTransform> PartTransforms;
	if (!FVoxelAssetMesh::PartTransforms(InData, PartTransforms, OutError) || !FAnimationAuthoring::Validate(InData.Bones, InData.Clips, OutError))
	{
		return false;
	}
	for (const FAnimationAuthoringClip& Clip : InData.Clips)
	{
		if (!Unique(Clip.Id) || Clip.NumFrames > Limits.MaxFrames)
		{
			OutError = TEXT("Duplicate clip identity or frame budget exceeded");
			return false;
		}
		for (const FAnimationAuthoringContact& Contact : Clip.Contacts)
		{
			if (!Unique(Contact.Id))
			{
				return false;
			}
		}
		for (const FAnimationAuthoringMarker& Marker : Clip.Markers)
		{
			if (!Unique(Marker.Id))
			{
				return false;
			}
		}
	}
	TSet<FName> SocketNames;
	for (const FVoxelAssetSocket& Socket : InData.Sockets)
	{
		if (!Unique(Socket.Id))
		{
			return false;
		}
		if (Socket.Name.IsNone() || SocketNames.Contains(Socket.Name) || !IsTransformValid(Socket.LocalTransform) ||
			(Socket.Bone.IsValid() && !BoneIds.Contains(Socket.Bone)) || (Socket.Part.IsValid() && !PartIds.Contains(Socket.Part)) ||
			(Socket.Bone.IsValid() && Socket.Part.IsValid()))
		{
			OutError = TEXT("Invalid socket identity or attachment");
			return false;
		}
		SocketNames.Add(Socket.Name);
	}
	for (const FVoxelAssetCollision& Box : InData.Collision)
	{
		if (!Unique(Box.Id))
		{
			return false;
		}
		if (Box.Name.IsNone() || !IsTransformValid(Box.LocalTransform) || Box.ExtentCm.ContainsNaN() || Box.ExtentCm.GetMin() <= 0.0 || Box.ExtentCm.GetMax() > 100000.0 ||
			(Box.Bone.IsValid() && !BoneIds.Contains(Box.Bone)) || (Box.Part.IsValid() && !PartIds.Contains(Box.Part)) || (Box.Bone.IsValid() && Box.Part.IsValid()))
		{
			OutError = TEXT("Invalid collision name, attachment or extent");
			return false;
		}
	}
	int64 EmbeddedImageBytes = 0;
	for (const FVoxelAssetReference& Reference : InData.References)
	{
		if (!Unique(Reference.Id))
		{
			return false;
		}
		if (!IsTransformValid(Reference.LocalTransform) || Reference.SizeCm.ContainsNaN() || Reference.SizeCm.X <= 0.0 || Reference.SizeCm.Y <= 0.0 ||
			Reference.SizeCm.X > 100000.0 || Reference.SizeCm.Y > 100000.0)
		{
			OutError = TEXT("Invalid reference image transform");
			return false;
		}
		const FAssetSourceTexture& Texture = Reference.EmbeddedTexture;
		EmbeddedImageBytes += Texture.Pixels.Num();
		const bool bHasEmbeddedSource = Texture.HasPixels() || Texture.Width != 0 || Texture.Height != 0 || Texture.Format != TSF_Invalid;
		const bool bInvalidPixels = bHasEmbeddedSource && (Texture.Format != TSF_BGRA8 ||
			Texture.Width <= 0 || Texture.Width > 16384 || Texture.Height <= 0 || Texture.Height > 16384 ||
			static_cast<int64>(Texture.Width) * Texture.Height * sizeof(FColor) != Texture.Pixels.Num() || !Reference.Texture.IsNull());
		if (bInvalidPixels || EmbeddedImageBytes > MaxReferencePixelsBytes)
		{
			OutError = TEXT("Invalid embedded reference image or the reference images exceed the 128 MiB total pixel limit.");
			return false;
		}
	}
	for (const FVoxelAssetPose& Pose : InData.Poses)
	{
		if (!Unique(Pose.Id))
		{
			return false;
		}
		TSet<FGuid> Tracks;
		for (const FAnimationAuthoringTrack& Track : Pose.Tracks)
		{
			if (!BoneIds.Contains(Track.Bone) || Tracks.Contains(Track.Bone) || Track.Keys.Num() != 1 || !IsTransformValid(Track.Keys[0].LocalTransform))
			{
				OutError = TEXT("Pose needs exactly one valid key per distinct bone");
				return false;
			}
			Tracks.Add(Track.Bone);
		}
	}
	for (const FString* Path : {&InData.Paths.Meshes, &InData.Paths.Materials, &InData.Paths.Animations, &InData.Paths.Textures, &InData.Paths.DataAssets})
	{
		if (!Path->IsEmpty() && (!FPackageName::IsValidLongPackageName(*Path) || Path->Contains(TEXT(".."))))
		{
			OutError = TEXT("Invalid output package root");
			return false;
		}
	}
	if (!InData.Paths.IconSources.IsEmpty() && InData.Paths.IconSources.Contains(TEXT("..")))
	{
		OutError = TEXT("Icon source must not contain parent directory components");
		return false;
	}
	return true;
}

bool FVoxelAssetEditing::CheckLocks(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter, bool bInAllowUnlock, FString& OutError)
{
	using namespace VoxelAssetEditingPrivate;
	TSet<FGuid> RequiredParts;
	TSet<FGuid> RequiredBones;
	TSet<FGuid> RequiredPalette;
	for (const FVoxelAssetIKChain& Chain : InBefore.RuntimeIKChains)
	{
		if (!Chain.bLocked) continue;
		const FVoxelAssetIKChain* After = InAfter.RuntimeIKChains.FindByPredicate([&Chain](const FVoxelAssetIKChain& Entry) { return Entry.Id == Chain.Id; });
		if (!SameLockedEntry(Chain, After, bInAllowUnlock))
		{
			OutError = TEXT("A locked IK would change; unlocking must only change its lock flag");
			return false;
		}
		if (After->bLocked)
		{
			if (Chain.StartBone.IsValid()) RequiredBones.Add(Chain.StartBone);
			RequiredBones.Add(Chain.EndBone);
		}
	}
	for (const FVoxelAssetPart& Part : InBefore.Parts)
	{
		const FVoxelAssetPart* After = Find(InAfter.Parts, Part.Id);
		if (Part.bLocked)
		{
			if (!SameLockedEntry(Part, After, bInAllowUnlock))
			{
				OutError = TEXT("A locked part would change; unlocking must be a separate change of its lock flag");
				return false;
			}
			if (!After->bLocked)
			{
				continue;
			}
			RequiredParts.Add(Part.Id);
			for (const FVoxelAssetCell& Cell : Part.Cells)
			{
				RequiredPalette.Add(Cell.Palette);
				for (const FVoxelAssetWeight& Weight : Cell.Weights)
				{
					RequiredBones.Add(Weight.Bone);
				}
			}
			for (const FVoxelAssetCuboid& Voxel : Part.Cuboids)
			{
				RequiredPalette.Add(Voxel.Palette);
				for (const FVoxelAssetWeight& Weight : Voxel.Weights) RequiredBones.Add(Weight.Bone);
			}
		}
	}
	for (const FAnimationAuthoringBone& Bone : InBefore.Bones)
	{
		if (Bone.bLocked)
		{
			const FAnimationAuthoringBone* After = Find(InAfter.Bones, Bone.Id);
			if (!SameLockedEntry(Bone, After, bInAllowUnlock))
			{
				OutError = TEXT("A locked bone would change; unlocking must only change its lock flag");
				return false;
			}
			if (After->bLocked)
			{
				RequiredBones.Add(Bone.Id);
			}
		}
	}
	for (const FAnimationAuthoringClip& Clip : InBefore.Clips)
	{
		if (Clip.bLocked)
		{
			const FAnimationAuthoringClip* After = Find(InAfter.Clips, Clip.Id);
			if (!SameLockedEntry(Clip, After, bInAllowUnlock))
			{
				OutError = TEXT("A locked animation would change");
				return false;
			}
			if (After->bLocked)
			{
				// Untracked bones also contribute their reference pose to a locked clip.
				for (const FAnimationAuthoringBone& Bone : InBefore.Bones)
				{
					RequiredBones.Add(Bone.Id);
				}
				for (const FAnimationAuthoringTrack& Track : Clip.Tracks)
				{
					RequiredBones.Add(Track.Bone);
				}
				for (const FAnimationAuthoringContact& Contact : Clip.Contacts)
				{
					RequiredBones.Add(Contact.Bone);
				}
			}
		}
	}
	// SetClip/import/AI 都走同一验证，不能通过整体替换绕开层锁。
	for (const FAnimationAuthoringClip& Clip : InBefore.Clips)
	{
		const FAnimationAuthoringClip* After = Find(InAfter.Clips, Clip.Id);
		for (int32 Index = 0; Index < Clip.Layers.Num(); ++Index)
		{
			const FAnimationAuthoringLayer& Layer = Clip.Layers[Index];
			if (!Layer.bLocked)
			{
				continue;
			}
			const FAnimationAuthoringLayer* AfterLayer = After ? Find(After->Layers, Layer.Id) : nullptr;
			if (!SameLockedEntry(Layer, AfterLayer, bInAllowUnlock) ||
				(AfterLayer->bLocked && (!After->Layers.IsValidIndex(Index) || After->Layers[Index].Id != Layer.Id)))
			{
				OutError = TEXT("A locked animation layer would change or move");
				return false;
			}
			if (AfterLayer->bLocked)
			{
				for (const FAnimationAuthoringTrack& Track : Layer.Tracks)
				{
					RequiredBones.Add(Track.Bone);
				}
			}
		}
	}
	for (const FVoxelAssetSocket& Socket : InBefore.Sockets)
	{
		if (Socket.bLocked)
		{
			const FVoxelAssetSocket* After = Find(InAfter.Sockets, Socket.Id);
			if (!SameLockedEntry(Socket, After, bInAllowUnlock))
			{
				OutError = TEXT("A locked socket would change");
				return false;
			}
			if (!After->bLocked)
			{
				continue;
			}
			if (Socket.Part.IsValid())
			{
				RequiredParts.Add(Socket.Part);
			}
			if (Socket.Bone.IsValid())
			{
				RequiredBones.Add(Socket.Bone);
			}
		}
	}
	for (const FVoxelAssetCollision& Box : InBefore.Collision)
	{
		if (Box.bLocked)
		{
			const FVoxelAssetCollision* After = Find(InAfter.Collision, Box.Id);
			if (!SameLockedEntry(Box, After, bInAllowUnlock))
			{
				OutError = TEXT("A locked collision body would change");
				return false;
			}
			if (!After->bLocked)
			{
				continue;
			}
			if (Box.Part.IsValid())
			{
				RequiredParts.Add(Box.Part);
			}
			if (Box.Bone.IsValid())
			{
				RequiredBones.Add(Box.Bone);
			}
		}
	}
	// 骨骼锁也保护对应动画轨道；新增层不能绕过既有骨骼锁。
	for (const FAnimationAuthoringBone& Bone : InBefore.Bones)
	{
		const FAnimationAuthoringBone* AfterBone = Find(InAfter.Bones, Bone.Id);
		if (!Bone.bLocked || !AfterBone || !AfterBone->bLocked)
		{
			continue;
		}
		auto BoneAnimation = [&Bone](const FVoxelAssetData& InData)
		{
			FString Result;
			for (const FAnimationAuthoringClip& Clip : InData.Clips)
			{
				for (const FAnimationAuthoringTrack& Track : Clip.Tracks)
				{
					if (Track.Bone == Bone.Id)
					{
						Result += Clip.Id.ToString() + Text(Track);
					}
				}
				for (const FAnimationAuthoringLayer& Layer : Clip.Layers)
				{
					FAnimationAuthoringLayer Filtered = Layer;
					Filtered.Tracks.RemoveAll([&Bone](const FAnimationAuthoringTrack& Track) { return Track.Bone != Bone.Id; });
					if (!Filtered.Tracks.IsEmpty())
					{
						Result += Clip.Id.ToString() + Text(Filtered);
					}
				}
			}
			return Result;
		};
		if (BoneAnimation(InBefore) != BoneAnimation(InAfter))
		{
			OutError = TEXT("Animation tracks or layer settings for a locked bone would change");
			return false;
		}
	}
	for (const FGuid& Id : RequiredParts)
	{
		const FVoxelAssetPart* Before = Find(InBefore.Parts, Id);
		while (Before)
		{
			const FVoxelAssetPart* After = Find(InAfter.Parts, Before->Id);
			if (!After || Before->Parent != After->Parent || !Before->LocalTransform.Equals(After->LocalTransform) || Before->bVisible != After->bVisible)
			{
				OutError = TEXT("An ancestor transform would affect locked content");
				return false;
			}
			Before = Before->Parent.IsValid() ? Find(InBefore.Parts, Before->Parent) : nullptr;
		}
	}
	for (const FGuid& Id : RequiredBones)
	{
		const FAnimationAuthoringBone* Before = Find(InBefore.Bones, Id);
		while (Before)
		{
			const FAnimationAuthoringBone* After = Find(InAfter.Bones, Before->Id);
			if (!After)
			{
				OutError = TEXT("A bone dependency would affect locked content");
				return false;
			}
			FAnimationAuthoringBone Dependency = *After;
			Dependency.bLocked = Before->bLocked;
			if (Text(*Before) != Text(Dependency))
			{
				OutError = TEXT("A bone dependency would affect locked content even if the bone itself is unlocked");
				return false;
			}
			Before = Before->Parent.IsValid() ? Find(InBefore.Bones, Before->Parent) : nullptr;
		}
	}
	for (const FVoxelAssetPalette& Palette : InBefore.Palette)
	{
		const FVoxelAssetPalette* After = Find(InAfter.Palette, Palette.Id);
		if (Palette.bLocked && !SameLockedEntry(Palette, After, bInAllowUnlock))
		{
			OutError = TEXT("A locked palette would change; unlocking must only change its lock flag");
			return false;
		}
		if (RequiredPalette.Contains(Palette.Id))
		{
			if (!After)
			{
				OutError = TEXT("A palette change would affect locked content");
				return false;
			}
			FVoxelAssetPalette Dependency = *After;
			Dependency.bLocked = Palette.bLocked;
			if (Text(Palette) != Text(Dependency))
			{
				OutError = TEXT("A palette dependency would affect locked content even if the palette itself is unlocked");
				return false;
			}
		}
	}
	if (!RequiredBones.IsEmpty() && InBefore.Skeleton != InAfter.Skeleton)
	{
		OutError = TEXT("Skeleton substitution would affect locked content");
		return false;
	}
	return true;
}

bool FVoxelAssetEditing::SelectConnected(const FVoxelAssetPart& InPart, const FIntVector& InSeed, TArray<FIntVector>& OutSelection, FString& OutError)
{
	OutSelection.Reset();
	TSet<FIntVector> Occupied;
	for (const FVoxelAssetCell& Cell : InPart.Cells)
	{
		Occupied.Add(Cell.Position);
	}
	if (!Occupied.Contains(InSeed))
	{
		OutError = TEXT("Connected selection seed is empty");
		return false;
	}
	const FIntVector Directions[] = {FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0), FIntVector(0, 0, 1), FIntVector(0, 0, -1)};
	OutSelection.Add(InSeed);
	Occupied.Remove(InSeed);
	for (int32 Cursor = 0; Cursor < OutSelection.Num(); ++Cursor)
	{
		for (const FIntVector& Direction : Directions)
		{
			const FIntVector Neighbor = OutSelection[Cursor] + Direction;
			if (Occupied.Remove(Neighbor) > 0)
			{
				OutSelection.Add(Neighbor);
			}
		}
	}
	OutError.Reset();
	return true;
}

bool FVoxelAssetEditing::Stage(const FVoxelAssetData& InData, const TArray<FVoxelAssetEdit>& InEdits, FVoxelAssetData& OutCandidate, FString& OutError, bool bInAllowUnlock, const TAtomic<bool>* InCancel)
{
	if (InEdits.Num() > FVoxelAssetLimits().MaxOperations || !Validate(InData, OutError, InCancel))
	{
		if (OutError.IsEmpty())
		{
			OutError = TEXT("Operation capacity exceeded");
		}
		return false;
	}
	FVoxelAssetData Candidate = InData;
	for (const FVoxelAssetEdit& Edit : InEdits)
	{
		if (InCancel && InCancel->Load())
		{
			OutError = TEXT("Authoring operation cancelled");
			return false;
		}
		if (!Apply(Candidate, Edit, bInAllowUnlock, OutError, InCancel))
		{
			return false;
		}
	}
	Normalize(Candidate);
	if (!Validate(Candidate, OutError, InCancel) || !CheckLocks(InData, Candidate, bInAllowUnlock, OutError))
	{
		return false;
	}
	OutCandidate = MoveTemp(Candidate);
	return true;
}

bool FVoxelAssetEditing::BuildTemplateCandidate(const UVoxelAsset& InAsset, const UVoxelTemplate& InTemplate, const TMap<FName, FLinearColor>& InColors, FVoxelAssetData& OutCandidate, FString& OutError, const TMap<FName, FName>* InPartChoices)
{
	if (&InTemplate == &InAsset || InTemplate.GetOutermost()->IsDirty())
	{
		OutError = TEXT("Choose a different, saved voxel template.");
		return false;
	}
	FVoxelAssetData Candidate = InTemplate.Data;
	Candidate.Id = InAsset.Data.Id;
	Candidate.Name = InAsset.Data.Name;
	InAsset.SetManagedPaths(Candidate);
	TSet<FName> ParameterNames;
	TSet<FName> PaletteNames;
	for (const FVoxelTemplateColorParameter& Parameter : InTemplate.ColorParameters)
	{
		FVoxelAssetPalette* Palette = Candidate.Palette.FindByPredicate([&](const FVoxelAssetPalette& Entry) { return Entry.Name == Parameter.PaletteName; });
		const FLinearColor* Color = InColors.Find(Parameter.Name);
		const int32 MatchingPalettes = Candidate.Palette.FilterByPredicate([&](const FVoxelAssetPalette& Entry) { return Entry.Name == Parameter.PaletteName; }).Num();
		if (Parameter.Name.IsNone() || Parameter.PaletteName.IsNone() || MatchingPalettes > 1 || ParameterNames.Contains(Parameter.Name) || PaletteNames.Contains(Parameter.PaletteName))
		{
			OutError = TEXT("Template color parameters must have unique names and refer to distinct palettes in the candidate model.");
			return false;
		}
		ParameterNames.Add(Parameter.Name);
		PaletteNames.Add(Parameter.PaletteName);
		if (!Palette || !Color)
		{
			OutError = TEXT("Template color parameters must have unique names and refer to distinct palettes in the candidate model.");
			return false;
		}
		Palette->Color = *Color;
	}
	TSet<FName> PartParameterNames;
	TSet<FName> ControlledParts;
	for (const FVoxelTemplatePartParameter& Parameter : InTemplate.PartParameters)
	{
		if (Parameter.Name.IsNone() || PartParameterNames.Contains(Parameter.Name) || Parameter.Options.IsEmpty())
		{
			OutError = TEXT("Template part parameters must have unique names and at least one option.");
			return false;
		}
		PartParameterNames.Add(Parameter.Name);
		const FName* Choice = InPartChoices ? InPartChoices->Find(Parameter.Name) : nullptr;
		const FName Selected = Choice ? *Choice : Parameter.DefaultOption;
		TSet<FName> OptionNames;
		TSet<FName> GroupParts;
		TSet<FName> SelectedParts;
		bool bFoundSelection = false;
		for (const FVoxelTemplatePartOption& Option : Parameter.Options)
		{
			if (Option.Name.IsNone() || OptionNames.Contains(Option.Name))
			{
				OutError = TEXT("Each preset part option must have a unique, nonempty name.");
				return false;
			}
			OptionNames.Add(Option.Name);
			const bool bSelected = Option.Name == Selected;
			bFoundSelection |= bSelected;
			for (const FName PartName : Option.PartNames)
			{
				const int32 Matches = Candidate.Parts.FilterByPredicate([PartName](const FVoxelAssetPart& Part) { return Part.Name == PartName; }).Num();
				if (PartName.IsNone() || Matches != 1 || ControlledParts.Contains(PartName))
				{
					OutError = TEXT("Template part options must reference uniquely named candidate parts, without overlap between parameters.");
					return false;
				}
				GroupParts.Add(PartName);
				if (bSelected) SelectedParts.Add(PartName);
			}
		}
		if (!bFoundSelection || !OptionNames.Contains(Parameter.DefaultOption))
		{
			OutError = TEXT("Choose a valid preset part option and configure a valid default.");
			return false;
		}
		for (FVoxelAssetPart& Part : Candidate.Parts)
		{
			if (GroupParts.Contains(Part.Name)) Part.bVisible = SelectedParts.Contains(Part.Name);
		}
		for (const FName PartName : GroupParts) ControlledParts.Add(PartName);
	}
	if (InPartChoices)
	{
		for (const TPair<FName, FName>& Choice : *InPartChoices)
		{
			if (!PartParameterNames.Contains(Choice.Key))
			{
				OutError = TEXT("The preset contains an unknown part parameter selection.");
				return false;
			}
		}
	}
	if (!Validate(Candidate, OutError) || !ValidateManagedPaths(InAsset, Candidate, OutError) || !CheckLocks(InAsset.Data, Candidate, false, OutError)) return false;
	OutCandidate = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}

bool FVoxelAssetEditing::Commit(UVoxelAsset& InAsset, const FGuid& InExpectedRevision, const FVoxelAssetData& InCandidate, const FText& InLabel, FString& OutError, const FVoxelAssetGenerationRecord* InRecord)
{
	if (!IsInGameThread())
	{
		OutError = TEXT("Asset changes require the editor game thread");
		return false;
	}
	if (InExpectedRevision != InAsset.Revision || InCandidate.Id != InAsset.Data.Id)
	{
		OutError = TEXT("The source changed; create a new candidate against the current revision");
		return false;
	}
	if (!Validate(InCandidate, OutError) || !ValidateManagedPaths(InAsset, InCandidate, OutError) || !CheckLocks(InAsset.Data, InCandidate, true, OutError))
	{
		return false;
	}
	if (Fingerprint(InCandidate) == Fingerprint(InAsset.Data))
	{
		OutError.Reset();
		return true;
	}
	if (InRecord && (InAsset.History.Num() >= VoxelAssetEditingPrivate::MaxHistory || !InRecord->Id.IsValid() ||
		InAsset.History.ContainsByPredicate([InRecord](const FVoxelAssetGenerationRecord& Record)
		{
			return Record.Id == InRecord->Id;
		})))
	{
		OutError = TEXT("Generation history capacity exceeded or its record identity is invalid");
		return false;
	}
	if (InRecord)
	{
		int64 HistoryBytes = VoxelAssetEditingPrivate::HistoryRecordBytes(*InRecord);
		for (const FVoxelAssetGenerationRecord& Record : InAsset.History)
		{
			HistoryBytes += VoxelAssetEditingPrivate::HistoryRecordBytes(Record);
		}
		if (HistoryBytes > VoxelAssetEditingPrivate::MaxHistoryBytes)
		{
			OutError = TEXT("Generation history exceeds its 32 MiB source payload budget");
			return false;
		}
	}
	FScopedTransaction Transaction(InLabel);
	InAsset.Modify();
	InAsset.Data = InCandidate;
	InAsset.Revision = FGuid::NewGuid();
	if (InRecord)
	{
		InAsset.History.Add(*InRecord);
	}
	InAsset.MarkPackageDirty();
	InAsset.PostEditChange();
	OutError.Reset();
	return true;
}

namespace VoxelAssetEditingPrivate
{
	const UScriptStruct* PresentationStruct(EVoxelAssetEdit InType)
	{
		switch (InType)
		{
		case EVoxelAssetEdit::SetPart:
		case EVoxelAssetEdit::SetPartLock: return FVoxelAssetPart::StaticStruct();
		case EVoxelAssetEdit::SetBone: return FAnimationAuthoringBone::StaticStruct();
		case EVoxelAssetEdit::SetClip: return FAnimationAuthoringClip::StaticStruct();
		case EVoxelAssetEdit::SetPalette: return FVoxelAssetPalette::StaticStruct();
		case EVoxelAssetEdit::SetSocket: return FVoxelAssetSocket::StaticStruct();
		case EVoxelAssetEdit::SetCollision: return FVoxelAssetCollision::StaticStruct();
		default: return nullptr;
		}
	}

	const void* PresentationObject(const FVoxelAssetData& InData, const FVoxelAssetPresentationEdit& InEdit)
	{
		switch (InEdit.Type)
		{
		case EVoxelAssetEdit::SetPart:
		case EVoxelAssetEdit::SetPartLock: return Find(InData.Parts, InEdit.Target);
		case EVoxelAssetEdit::SetBone: return Find(InData.Bones, InEdit.Target);
		case EVoxelAssetEdit::SetClip: return Find(InData.Clips, InEdit.Target);
		case EVoxelAssetEdit::SetPalette: return Find(InData.Palette, InEdit.Target);
		case EVoxelAssetEdit::SetSocket: return Find(InData.Sockets, InEdit.Target);
		case EVoxelAssetEdit::SetCollision: return Find(InData.Collision, InEdit.Target);
		default: return nullptr;
		}
	}

	FProperty* PresentationProperty(const FVoxelAssetPresentationEdit& InEdit)
	{
		const UScriptStruct* Type = PresentationStruct(InEdit.Type);
		FProperty* Property = Type ? Type->FindPropertyByName(InEdit.Field) : nullptr;
		return Property && FVoxelAssetEditing::IsPresentationProperty(InEdit.Type, *Property) ? Property : nullptr;
	}

	struct FPresentationValue
	{
		FName Name;
		bool bFlag = false;
		bool operator==(const FPresentationValue&) const = default;
	};

	FPresentationValue ReadPresentation(const FProperty& InProperty, const void* InObject)
	{
		if (const FNameProperty* Name = CastField<FNameProperty>(&InProperty))
		{
			return {Name->GetPropertyValue_InContainer(InObject), false};
		}
		return {NAME_None, CastFieldChecked<FBoolProperty>(&InProperty)->GetPropertyValue_InContainer(InObject)};
	}

	class FPresentationChange : public FCommandChange
	{
	public:
		FPresentationChange(const FVoxelAssetPresentationEdit& InEdit, FPresentationValue InBefore, FPresentationValue InAfter)
			: Edit(InEdit), Before(InBefore), After(InAfter)
		{
		}

		virtual void Apply(UObject* InObject) override { Set(CastChecked<UVoxelAsset>(InObject), After); }
		virtual void Revert(UObject* InObject) override { Set(CastChecked<UVoxelAsset>(InObject), Before); }
		virtual FString ToString() const override { return TEXT("Voxel asset presentation property"); }
		virtual SIZE_T GetSize() const override { return sizeof(*this); }

		void Set(UVoxelAsset* InAsset, FPresentationValue InValue) const
		{
			FProperty* Property = PresentationProperty(Edit);
			void* Object = const_cast<void*>(PresentationObject(InAsset->Data, Edit));
			if (!Property || !Object)
			{
				return;
			}
			if (const FNameProperty* Name = CastField<FNameProperty>(Property))
			{
				Name->SetPropertyValue_InContainer(Object, InValue.Name);
			}
			else
			{
				CastFieldChecked<FBoolProperty>(Property)->SetPropertyValue_InContainer(Object, InValue.bFlag);
			}
			InAsset->Revision = FGuid::NewGuid();
		}

	private:
		FVoxelAssetPresentationEdit Edit;
		FPresentationValue Before;
		FPresentationValue After;
	};

	void CommitPresentationChange(UVoxelAsset& Asset, const FVoxelAssetPresentationEdit& Edit,
		FPresentationValue Before, FPresentationValue After, const FText& Label)
	{
		const FScopedTransaction Transaction(Label);
		auto Change = MakeUnique<FPresentationChange>(Edit, Before, After);
		Change->Apply(&Asset);
		if (GUndo && Asset.HasAnyFlags(RF_Transactional))
		{
			GUndo->StoreUndo(&Asset, MoveTemp(Change));
		}
		Asset.MarkPackageDirty();
		Asset.PostEditChange();
	}
}

bool FVoxelAssetEditing::IsPresentationProperty(EVoxelAssetEdit InType, const FProperty& InProperty)
{
	const FName Field = InProperty.GetFName();
	return VoxelAssetEditingPrivate::PresentationStruct(InType) == InProperty.GetOwnerStruct() &&
		((CastField<FNameProperty>(&InProperty) && Field == TEXT("Name")) ||
		 (CastField<FBoolProperty>(&InProperty) && (Field == TEXT("bLocked") ||
			(InType == EVoxelAssetEdit::SetPart && Field == TEXT("bVisible")) ||
			(InType == EVoxelAssetEdit::SetClip && Field == TEXT("bIncludeInBuild")))));
}

bool FVoxelAssetEditing::CommitStagedPresentation(UVoxelAsset& InAsset, const FGuid& InExpectedRevision, const FVoxelAssetData& InCandidate,
	const FVoxelAssetPresentationEdit& InEdit, const FText& InLabel, FString& OutError)
{
	using namespace VoxelAssetEditingPrivate;
	if (!IsInGameThread() || InExpectedRevision != InAsset.Revision || InCandidate.Id != InAsset.Data.Id)
	{
		OutError = TEXT("The source changed or a presentation edit was attempted outside of the editor thread.");
		return false;
	}
	const FProperty* Property = PresentationProperty(InEdit);
	const void* Existing = PresentationObject(InAsset.Data, InEdit);
	const void* Updated = PresentationObject(InCandidate, InEdit);
	if (!Property || !Existing || !Updated)
	{
		OutError = TEXT("The edited property or object is no longer available.");
		return false;
	}
	if (!ValidateManagedPaths(InAsset, InCandidate, OutError))
	{
		return false;
	}
	const FPresentationValue Before = ReadPresentation(*Property, Existing);
	const FPresentationValue After = ReadPresentation(*Property, Updated);
	if (!(Before == After))
	{
		CommitPresentationChange(InAsset, InEdit, Before, After, InLabel);
	}
	OutError.Reset();
	return true;
}

bool FVoxelAssetEditing::SetPartVisibility(UVoxelAsset& Asset, const FGuid& PartId, bool bVisible, const FText& Label)
{
	using namespace VoxelAssetEditingPrivate;
	if (!IsInGameThread()) return false;
	const FVoxelAssetPart* Part = Asset.Data.Parts.FindByPredicate([&PartId](const FVoxelAssetPart& Entry) { return Entry.Id == PartId; });
	if (!Part || Part->bLocked || Part->bVisible == bVisible) return false;
	const FVoxelAssetPresentationEdit Edit{EVoxelAssetEdit::SetPart, PartId, GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bVisible)};
	CommitPresentationChange(Asset, Edit, {NAME_None, Part->bVisible}, {NAME_None, bVisible}, Label);
	return true;
}

bool FVoxelAssetEditing::CommitSocketDetails(UVoxelAsset& Asset, const FVoxelAssetSocket& Edited, const FText& Label, FString& Error)
{
	using namespace VoxelAssetEditingPrivate;
	if (!IsTransformValid(Edited.LocalTransform) ||
		(Edited.Bone.IsValid() && (!Find(Asset.Data.Bones, Edited.Bone) || Edited.Part.IsValid())) ||
		(Edited.Part.IsValid() && !Find(Asset.Data.Parts, Edited.Part)))
	{
		Error = TEXT("Invalid socket transform or attachment.");
		return false;
	}
	if (AssetRigAttachments::CommitSocketEdit(Asset, Edited, Label))
	{
		Asset.PostEditChange();
	}
	return true;
}

bool FVoxelAssetEditing::RenameMesh(UVoxelAsset& Asset, const FGuid& Id, FName Name, bool bCommit, const FText& Label, FText& Error)
{
	using namespace VoxelAssetEditingPrivate;
	const FVoxelAssetPart* Mesh = Find(Asset.Data.Parts, Id);
	if (!IsInGameThread() || !Mesh || Mesh->bLocked || Name.IsNone())
	{
		Error = NSLOCTEXT("VoxelAssetEditing", "CannotRenameMesh", "This mesh cannot be renamed.");
		return false;
	}
	if (Asset.Data.Parts.ContainsByPredicate([Id, Name](const FVoxelAssetPart& Other) { return Other.Id != Id && Other.Name == Name; }))
	{
		Error = NSLOCTEXT("VoxelAssetEditing", "DuplicateMeshName", "Choose a unique mesh name.");
		return false;
	}
	if (bCommit && Mesh->Name != Name)
	{
		// Mesh attachments, locked descendants and generated products identify this mesh by GUID.
		const FVoxelAssetPresentationEdit Edit{EVoxelAssetEdit::SetPart, Id, GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Name)};
		CommitPresentationChange(Asset, Edit, {Mesh->Name, false}, {Name, false}, Label);
	}
	return true;
}

namespace VoxelAssetEditingPrivate
{
	bool ReadTransferFile(const FString& InDirectory, FString InRelativePath, FString& OutPath)
	{
		FPaths::NormalizeFilename(InRelativePath);
		if (InRelativePath.IsEmpty() || !FPaths::IsRelative(InRelativePath) || InRelativePath.Contains(TEXT(":")))
		{
			return false;
		}
		TArray<FString> Segments;
		InRelativePath.ParseIntoArray(Segments, TEXT("/"), false);
		if (Segments.ContainsByPredicate([](const FString& InSegment)
		{
			return InSegment.IsEmpty() || (InSegment != TEXT(".") && InSegment.EndsWith(TEXT("."))) || InSegment.EndsWith(TEXT(" "));
		}))
		{
			return false;
		}
		OutPath = FPaths::ConvertRelativePathToFull(InDirectory, InRelativePath);
		return FPaths::IsUnderDirectory(OutPath, InDirectory);
	}

	bool ReadPixelGeometryFile(const FString& InFilename, FVoxelAssetPart& OutPart, FString& OutError)
	{
		const int64 Bytes = IFileManager::Get().FileSize(*InFilename);
		FString Json;
		TSharedPtr<FJsonObject> Object;
		if (Bytes <= 0 || Bytes > MaxSourceJsonBytes || !FFileHelper::LoadFileToString(Json, *InFilename) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Object) || !Object.IsValid() ||
			!FJsonObjectConverter::JsonObjectToUStruct(Object.ToSharedRef(), FVoxelAssetPart::StaticStruct(), &OutPart, 0, 0) ||
			(OutPart.Cells.IsEmpty() && OutPart.Cuboids.IsEmpty()))
		{
			OutError = TEXT("Read a voxel part geometry JSON file with cells or cuboids within 256 MiB.");
			return false;
		}
		if (OutPart.PolygonSurface.Palette.IsValid() || !OutPart.PolygonSurface.Vertices.IsEmpty() || !OutPart.PolygonSurface.Indices.IsEmpty())
		{
			OutError = TEXT("Legacy polygon geometry requires migration to a Character Asset.");
			return false;
		}
		return true;
	}

	template <typename EntryType>
	bool ReadTransferRecords(const FJsonObject& InManifest, const FString& InDirectory, const TCHAR* InFileField,
		const TCHAR* InArrayField, int32 InLimit, TArray<EntryType>& OutEntries, FString& OutError, int64 InMaxBytes = MaxPartJsonBytes)
	{
		FString Path;
		FString Json;
		TSharedPtr<FJsonObject> Object;
		const TArray<TSharedPtr<FJsonValue>>* Records = nullptr;
		const bool bValidPath = InManifest.TryGetStringField(InFileField, Path) && ReadTransferFile(InDirectory, Path, Path);
		const int64 Bytes = bValidPath ? IFileManager::Get().FileSize(*Path) : INDEX_NONE;
		if (Bytes <= 0 || Bytes > InMaxBytes ||
			!FFileHelper::LoadFileToString(Json, *Path) ||
			!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Object) || !Object.IsValid() ||
			!Object->TryGetArrayField(InArrayField, Records) || Records->Num() > InLimit)
		{
			OutError = FString::Printf(TEXT("Read '%s' as a relative JSON file with a valid '%s' array."), InFileField, InArrayField);
			return false;
		}
		TArray<EntryType> Entries;
		Entries.Reserve(Records->Num());
		for (const TSharedPtr<FJsonValue>& Record : *Records)
		{
			const TSharedPtr<FJsonObject>* Entry = nullptr;
			if (!Record->TryGetObject(Entry) ||
				!FJsonObjectConverter::JsonObjectToUStruct(Entry->ToSharedRef(), EntryType::StaticStruct(), &Entries.AddDefaulted_GetRef(),
					0, 0, false, nullptr, &ImportReferencePixels))
			{
				OutError = FString::Printf(TEXT("The '%s' file contains an invalid '%s' record."), InFileField, InArrayField);
				return false;
			}
		}
		OutEntries = MoveTemp(Entries);
		return true;
	}
}

bool FVoxelAssetEditing::ImportTransferManifest(UVoxelAsset& InAsset, const FGuid& InRevision, const FString& InFilename,
	const FJsonObject& InManifest, FString& OutError)
{
	using namespace VoxelAssetEditingPrivate;
	const TCHAR* ExpectedFormat = TEXT("WHVoxelPixelSource");
	const TCHAR* GeometryField = TEXT("voxels");
	const FVoxelAssetLimits Limits;
	FString Format;
	FString Units;
	FString Scope = TEXT("assembly");
	if (InManifest.TryGetStringField(TEXT("format"), Format) && Format == TEXT("WHVoxelPolygonAssembly"))
	{
		OutError = TEXT("Migrate the legacy polygon assembly's published mesh or import its FBX into a Character Asset.");
		return false;
	}
	double Version = 0;
	const TArray<TSharedPtr<FJsonValue>>* Parts = nullptr;
	if (!InManifest.TryGetStringField(TEXT("format"), Format) || Format != ExpectedFormat ||
		!InManifest.TryGetNumberField(TEXT("version"), Version) || (Version != 1.0 && Version != 2.0) ||
		!InManifest.TryGetStringField(TEXT("units"), Units) || Units != TEXT("cm") ||
		!InManifest.TryGetArrayField(TEXT("parts"), Parts) || Parts->Num() > Limits.MaxParts)
	{
		OutError = FString::Printf(TEXT("Expected %s v1 or v2 in centimeters with at most %d parts."), ExpectedFormat, Limits.MaxParts);
		return false;
	}
	if ((InManifest.HasField(TEXT("scope")) && !InManifest.TryGetStringField(TEXT("scope"), Scope)) ||
		(Scope != TEXT("assembly") && Scope != TEXT("part")) ||
		(Scope == TEXT("part") && (Parts->Num() != 1 || InManifest.HasField(TEXT("animations")))))
	{
		OutError = TEXT("A part package must contain exactly one part and cannot replace asset animations.");
		return false;
	}
	const bool bPartScope = Scope == TEXT("part");
	bool bComplete = false;
	const TSharedPtr<FJsonObject>* AssetObject = nullptr;
	if ((InManifest.HasField(TEXT("complete")) && !InManifest.TryGetBoolField(TEXT("complete"), bComplete)) ||
		(InManifest.HasField(TEXT("asset")) && !InManifest.TryGetObjectField(TEXT("asset"), AssetObject)) ||
		(bComplete && !AssetObject) || (bPartScope && (bComplete || AssetObject || InManifest.HasField(TEXT("history")) || InManifest.HasField(TEXT("authoring")))))
	{
		OutError = TEXT("Complete packages require asset metadata. Part packages cannot replace asset metadata.");
		return false;
	}
	if (!bComplete && Parts->IsEmpty())
	{
		OutError = TEXT("A geometry update package must contain at least one part.");
		return false;
	}

	const FString Directory = FPaths::GetPath(FPaths::ConvertRelativePathToFull(InFilename));
	FVoxelAssetData Candidate = InAsset.Data;
	if (bComplete)
	{
		for (const TCHAR* Field : {TEXT("palette"), TEXT("skeleton"), TEXT("animations"), TEXT("poses"), TEXT("history")})
		{
			if (!InManifest.HasField(Field))
			{
				OutError = FString::Printf(TEXT("The complete package is missing its '%s' file."), Field);
				return false;
			}
		}
		Candidate.Parts.Reset();
		Candidate.Palette.Reset();
	}
	bool bSameSource = false;
	if (AssetObject)
	{
		FVoxelAssetData Metadata;
		if (!FJsonObjectConverter::JsonObjectToUStruct(AssetObject->ToSharedRef(), FVoxelAssetData::StaticStruct(), &Metadata, 0, 0) ||
			!Metadata.Id.IsValid() || Metadata.Name.IsNone())
		{
			OutError = TEXT("Assembly asset metadata requires a valid origin identity and name.");
			return false;
		}
		Metadata.LOD.UpgradeLegacyLevels();
		bSameSource = Metadata.Id == InAsset.Data.Id;
		Candidate.Name = Metadata.Name;
		Candidate.LOD = MoveTemp(Metadata.LOD);
		Candidate.Sockets = MoveTemp(Metadata.Sockets);
		Candidate.Collision = MoveTemp(Metadata.Collision);
		Candidate.References = MoveTemp(Metadata.References);
		if (bSameSource)
		{
			Candidate.Paths = MoveTemp(Metadata.Paths);
			Candidate.Skeleton = MoveTemp(Metadata.Skeleton);
		}
	}
	const bool bHasImagesFile = InManifest.HasField(TEXT("images"));
	if (bHasImagesFile != (Version == 2.0))
	{
		OutError = TEXT("A version 2 package must contain an images file.");
		return false;
	}
	if (bHasImagesFile)
	{
		if (bPartScope || !bComplete || !AssetObject || !Candidate.References.IsEmpty())
		{
			OutError = TEXT("An images file requires a complete package with no inline references.");
			return false;
		}
		if (!ReadTransferRecords(InManifest, Directory, TEXT("images"), TEXT("references"), 16, Candidate.References, OutError, MaxSourceJsonBytes))
		{
			return false;
		}
	}
	TMap<FGuid, FGuid> BoneRemap;
	if (InManifest.HasField(TEXT("skeleton")))
	{
		TArray<FAnimationAuthoringBone> Bones;
		if (!ReadTransferRecords(InManifest, Directory, TEXT("skeleton"), TEXT("bones"), Limits.MaxBones, Bones, OutError) ||
			!FAnimationAuthoring::Validate(Bones, {}, OutError))
		{
			return false;
		}
		if (bPartScope && !Candidate.Bones.IsEmpty())
		{
			if (RigBindingFingerprint(Candidate.Bones) != RigBindingFingerprint(Bones))
			{
				OutError = TEXT("The part package rig does not match the destination skeleton.");
				return false;
			}
			for (const FAnimationAuthoringBone& Bone : Bones)
			{
				const FAnimationAuthoringBone* Existing = Candidate.Bones.FindByPredicate([&Bone](const FAnimationAuthoringBone& InEntry)
				{
					return InEntry.Name == Bone.Name;
				});
				if (Existing)
				{
					BoneRemap.Add(Bone.Id, Existing->Id);
				}
			}
		}
		else
		{
			// 骨架数据可独立导入。有不同骨架时不能继续绑定旧的 UE Skeleton 资源。
			if (!bSameSource && !Candidate.Skeleton.IsNull() && RigBindingFingerprint(Candidate.Bones) != RigBindingFingerprint(Bones))
			{
				Candidate.Skeleton.Reset();
			}
			Candidate.Bones = MoveTemp(Bones);
		}
	}
	if (InManifest.HasField(TEXT("animations")) &&
		!ReadTransferRecords(InManifest, Directory, TEXT("animations"), TEXT("clips"), Limits.MaxClips, Candidate.Clips, OutError))
	{
		return false;
	}
	if (InManifest.HasField(TEXT("poses")) &&
		(bPartScope || !ReadTransferRecords(InManifest, Directory, TEXT("poses"), TEXT("poses"), 128, Candidate.Poses, OutError)))
	{
		if (bPartScope) OutError = TEXT("A part package cannot replace asset poses.");
		return false;
	}
	if (InManifest.HasField(TEXT("palette")))
	{
		TArray<FVoxelAssetPalette> Palette;
		if (!ReadTransferRecords(InManifest, Directory, TEXT("palette"), TEXT("palette"), Limits.MaxPalette, Palette, OutError))
		{
			return false;
		}
		TSet<FGuid> Seen;
		for (const FVoxelAssetPalette& Entry : Palette)
		{
			if (!Entry.Id.IsValid() || Seen.Contains(Entry.Id))
			{
				OutError = TEXT("The voxel package palette contains a missing or repeated identity.");
				return false;
			}
			Seen.Add(Entry.Id);
			if (FVoxelAssetPalette* Existing = Find(Candidate.Palette, Entry.Id))
			{
				*Existing = Entry;
			}
			else
			{
				Candidate.Palette.Add(Entry);
			}
		}
	}
	TSet<FName> PartNames;
	TSet<FGuid> ImportedPartIds;
	TMap<FGuid, FGuid> PartIdRemap;
	TMap<FGuid, FVector> DeclaredOffsets;
	int64 ImportedCells = 0;
	for (const TSharedPtr<FJsonValue>& Entry : *Parts)
	{
		const TSharedPtr<FJsonObject>* PartObject = nullptr;
		FString NameText;
		FString SurfacePath;
		const TArray<TSharedPtr<FJsonValue>>* Offset = nullptr;
		if (!Entry->TryGetObject(PartObject) || !(*PartObject)->TryGetStringField(TEXT("name"), NameText) ||
			NameText.IsEmpty() || NameText.Len() >= NAME_SIZE || NameText.TrimStartAndEnd() != NameText ||
			!(*PartObject)->TryGetArrayField(TEXT("offsetCm"), Offset) || Offset->Num() != 3)
		{
			OutError = TEXT("Each assembly part requires a name, relative surface file and three offsetCm coordinates.");
			return false;
		}
		const FName Name(*NameText);
		if (Name.IsNone() || PartNames.Contains(Name))
		{
			OutError = FString::Printf(TEXT("Invalid or duplicate assembly part name '%s'."), *NameText);
			return false;
		}
		PartNames.Add(Name);
		FVoxelAssetPart Metadata;
		const TSharedPtr<FJsonObject>* MetadataObject = nullptr;
		const bool bHasMetadata = (*PartObject)->HasField(TEXT("metadata"));
		const bool bHasSurface = (*PartObject)->HasField(GeometryField);
		if ((bHasMetadata && (!(*PartObject)->TryGetObjectField(TEXT("metadata"), MetadataObject) ||
			!FJsonObjectConverter::JsonObjectToUStruct(MetadataObject->ToSharedRef(), FVoxelAssetPart::StaticStruct(), &Metadata, 0, 0) ||
			!Metadata.Id.IsValid() || Metadata.Name != Name || PartIdRemap.Contains(Metadata.Id) ||
			!Metadata.Cells.IsEmpty() || !Metadata.Cuboids.IsEmpty() || !Metadata.PolygonSurface.Vertices.IsEmpty() ||
			!Metadata.PolygonSurface.Indices.IsEmpty() || Metadata.PolygonSurface.Palette.IsValid())) ||
			(bComplete && !bHasMetadata) || (!bHasSurface && (!bComplete || (*PartObject)->HasField(TEXT("weights")))) ||
			((*PartObject)->HasField(TEXT("weights")) || (*PartObject)->HasField(TEXT("surface"))) ||
			(bHasSurface && (!(*PartObject)->TryGetStringField(GeometryField, SurfacePath) ||
				!ReadTransferFile(Directory, SurfacePath, SurfacePath))))
		{
			OutError = FString::Printf(TEXT("Part '%s' has invalid metadata or surface file."), *NameText);
			return false;
		}

		FVector Translation = FVector::ZeroVector;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if ((*Offset)[Axis]->Type != EJson::Number || !(*Offset)[Axis]->TryGetNumber(Translation[Axis]) ||
				!FMath::IsFinite(Translation[Axis]) || FMath::Abs(Translation[Axis]) >= 1000000.0)
			{
				OutError = FString::Printf(TEXT("Part '%s' has an invalid offsetCm."), *NameText);
				return false;
			}
		}
		if (bPartScope && !Translation.IsZero())
		{
			OutError = TEXT("A part package uses zero offset and keeps the destination part placement.");
			return false;
		}

		FVoxelAssetPart* Target = bComplete && bHasMetadata ? Find(Candidate.Parts, Metadata.Id) : nullptr;
		for (FVoxelAssetPart& Existing : Candidate.Parts)
		{
			if ((!bComplete || !bHasMetadata) && Existing.Name == Name)
			{
				if (Target || (!bPartScope && !bHasMetadata && Existing.Parent.IsValid()) || (!bComplete && Existing.bLocked))
				{
					OutError = FString::Printf(TEXT("Part '%s' matches a duplicate, nested or locked source part."), *NameText);
					return false;
				}
				Target = &Existing;
			}
		}
		if (!Target)
		{
			if (Candidate.Parts.Num() >= Limits.MaxParts)
			{
				OutError = TEXT("The assembly exceeds the source part limit.");
				return false;
			}
			Target = &Candidate.Parts.AddDefaulted_GetRef();
			Target->Id = bHasMetadata ? Metadata.Id : FGuid::NewGuid();
			Target->Name = Name;
		}
		ImportedPartIds.Add(Target->Id);
		Target->Name = Name;
		if (bHasMetadata)
		{
			PartIdRemap.Add(Metadata.Id, Target->Id);
			Target->CellSizeCm = Metadata.CellSizeCm;
			Target->bVisible = Metadata.bVisible;
			Target->bSeparateMesh = Metadata.bSeparateMesh;
			Target->bSmoothWeights = Metadata.bSmoothWeights;
			Target->bLocked = Metadata.bLocked;
			if (!bPartScope)
			{
				Target->PivotCm = Metadata.PivotCm;
				Target->Parent = Metadata.Parent;
				Target->LocalTransform = Metadata.LocalTransform;
				DeclaredOffsets.Add(Target->Id, Translation);
			}
		}
		else if (!bPartScope)
		{
			Target->LocalTransform = FTransform(Translation);
		}
		FVoxelAssetPart Geometry;
		if (bHasSurface && !ReadPixelGeometryFile(SurfacePath, Geometry, OutError))
		{
			OutError = FString::Printf(TEXT("Part '%s': %s"), *NameText, *OutError);
			return false;
		}
		ImportedCells += int64(Geometry.Cells.Num()) + Geometry.Cuboids.Num();
		if (ImportedCells > Limits.MaxCells)
		{
			OutError = TEXT("The package exceeds the source cell budget.");
			return false;
		}
		auto RemapWeights = [&BoneRemap](auto& InOutVoxels)
		{
			for (auto& Voxel : InOutVoxels)
			{
				for (FVoxelAssetWeight& Weight : Voxel.Weights)
				{
					if (const FGuid* Bone = BoneRemap.Find(Weight.Bone)) Weight.Bone = *Bone;
				}
			}
		};
		if (!BoneRemap.IsEmpty())
		{
			RemapWeights(Geometry.Cells);
			RemapWeights(Geometry.Cuboids);
		}
		Target->Cells = MoveTemp(Geometry.Cells);
		Target->Cuboids = MoveTemp(Geometry.Cuboids);
		Target->bVariableSizeVoxels = bHasMetadata ? Metadata.bVariableSizeVoxels : Geometry.bVariableSizeVoxels;
	}
	auto RemapPart = [&PartIdRemap](FGuid& InOutId)
	{
		if (const FGuid* Id = PartIdRemap.Find(InOutId)) InOutId = *Id;
	};
	if (!bPartScope && !PartIdRemap.IsEmpty())
	{
		for (FVoxelAssetPart& Part : Candidate.Parts)
		{
			if (ImportedPartIds.Contains(Part.Id)) RemapPart(Part.Parent);
		}
		if (AssetObject)
		{
			for (FVoxelAssetSocket& Socket : Candidate.Sockets) RemapPart(Socket.Part);
			for (FVoxelAssetCollision& Shape : Candidate.Collision) RemapPart(Shape.Part);
		}
	}
	if (!DeclaredOffsets.IsEmpty())
	{
		TMap<FGuid, FTransform> Transforms;
		if (!FVoxelAssetMesh::PartTransforms(Candidate, Transforms, OutError))
		{
			return false;
		}
		for (const TPair<FGuid, FVector>& Offset : DeclaredOffsets)
		{
			if (!Transforms.FindChecked(Offset.Key).GetTranslation().Equals(Offset.Value, 0.0001))
			{
				OutError = TEXT("A part offsetCm disagrees with its authored transform and hierarchy.");
				return false;
			}
		}
	}
	return CommitTransferAssembly(InAsset, InRevision, InManifest, Directory, bSameSource, MoveTemp(Candidate), OutError);
}

bool FVoxelAssetEditing::CommitTransferAssembly(UVoxelAsset& InAsset, const FGuid& InRevision, const FJsonObject& InManifest,
	const FString& InDirectory, bool bInSameSource, FVoxelAssetData&& InCandidate, FString& OutError)
{
	using namespace VoxelAssetEditingPrivate;
	const FText Label = NSLOCTEXT("VoxelAsset", "ImportTransferPackage", "Import Source Package");
	const TSharedPtr<FJsonObject>* Extensions = nullptr;
	if (InManifest.HasField(TEXT("authoring")) && !InManifest.TryGetObjectField(TEXT("authoring"), Extensions))
	{
		OutError = TEXT("Assembly authoring settings must be an object.");
		return false;
	}
	const bool bHasHistory = InManifest.HasField(TEXT("history"));
	if (!bHasHistory && !Extensions)
	{
		return Commit(InAsset, InRevision, InCandidate, Label, OutError);
	}
	TArray<FVoxelAssetGenerationRecord> History;
	if (bHasHistory)
	{
		if (!ReadTransferRecords(InManifest, InDirectory, TEXT("history"), TEXT("history"), MaxHistory, History, OutError))
		{
			return false;
		}
		TSet<FGuid> RecordIds;
		int64 HistoryBytes = 0;
		for (const FVoxelAssetGenerationRecord& Record : History)
		{
			HistoryBytes += HistoryRecordBytes(Record);
			if (!Record.Id.IsValid() || RecordIds.Contains(Record.Id) || HistoryBytes > MaxHistoryBytes)
			{
				OutError = TEXT("Assembly generation history contains duplicate identities or exceeds capacity.");
				return false;
			}
			RecordIds.Add(Record.Id);
		}
	}

	TStrongObjectPtr<UVoxelAsset> Staged(NewObject<UVoxelAsset>(GetTransientPackage(), InAsset.GetClass()));
	TArray<FProperty*> Properties;
	bool bSettingsChanged = false;
	if (Extensions)
	{
		for (const FName Name : InAsset.GetRecoveryProperties())
		{
			if (Name == GET_MEMBER_NAME_CHECKED(UVoxelAsset, LastBuild) ||
				(!bInSameSource && Name != GET_MEMBER_NAME_CHECKED(UVoxelAsset, ThumbnailFraming)))
			{
				continue;
			}
			const TSharedPtr<FJsonValue>* Value = (*Extensions)->Values.Find(UE::FSharedString(Name.ToString()));
			if (!Value)
			{
				continue;
			}
			FProperty* Property = InAsset.GetClass()->FindPropertyByName(Name);
			if (!Property || Property->HasAnyPropertyFlags(CPF_Transient) || !Value->IsValid() ||
				!FJsonObjectConverter::JsonValueToUProperty(*Value, Property, Property->ContainerPtrToValuePtr<void>(Staged.Get()), 0, 0))
			{
				OutError = FString::Printf(TEXT("Cannot decode assembly authoring setting '%s'."), *Name.ToString());
				return false;
			}
			bSettingsChanged |= !Property->Identical_InContainer(&InAsset, Staged.Get());
			Properties.Add(Property);
		}
	}
	if (InAsset.Revision != InRevision || InCandidate.Id != InAsset.Data.Id)
	{
		OutError = TEXT("The source revision changed while preparing the package.");
		return false;
	}
	InCandidate.ClearLegacyOutlinerLocks();
	if (!Validate(InCandidate, OutError) || !ValidateManagedPaths(InAsset, InCandidate, OutError) ||
		!CheckLocks(InAsset.Data, InCandidate, true, OutError))
	{
		return false;
	}
	bool bHistoryChanged = bHasHistory && InAsset.History.Num() != History.Num();
	for (int32 Index = 0; bHasHistory && !bHistoryChanged && Index < History.Num(); ++Index)
	{
		bHistoryChanged |= Text(InAsset.History[Index]) != Text(History[Index]);
	}
	if (!bSettingsChanged && !bHistoryChanged && Fingerprint(InAsset.Data) == Fingerprint(InCandidate))
	{
		return true;
	}
	FScopedTransaction Transaction(Label);
	InAsset.Modify();
	InAsset.Data = MoveTemp(InCandidate);
	if (bHasHistory)
	{
		InAsset.History = MoveTemp(History);
	}
	for (FProperty* Property : Properties)
	{
		Property->CopyCompleteValue_InContainer(&InAsset, Staged.Get());
	}
	InAsset.Revision = FGuid::NewGuid();
	InAsset.MarkPackageDirty();
	InAsset.PostEditChange();
	OutError.Reset();
	return true;
}

static TSharedPtr<FJsonObject> CaptureVoxelSnapshotHeader(const UVoxelAsset& InAsset, FString& OutError)
{
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("format"), 2);
	Root->SetStringField(TEXT("class"), InAsset.GetClass()->GetPathName());
	Root->SetStringField(TEXT("asset"), InAsset.GetPathName());
	TSharedRef<FJsonObject> Extensions = MakeShared<FJsonObject>();
	for (const FName Name : InAsset.GetRecoveryProperties())
	{
		FProperty* Property = InAsset.GetClass()->FindPropertyByName(Name);
		if (!Property || Property->HasAnyPropertyFlags(CPF_Transient))
		{
			OutError = TEXT("Recovery property contract is invalid");
			return nullptr;
		}
		const TSharedPtr<FJsonValue> Value = FJsonObjectConverter::UPropertyToJsonValue(Property, Property->ContainerPtrToValuePtr<void>(&InAsset), 0, 0);
		if (!Value.IsValid())
		{
			OutError = TEXT("Recovery property serialization failed");
			return nullptr;
		}
		Extensions->SetField(Name.ToString(), Value);
	}
	Root->SetObjectField(TEXT("extensions"), Extensions);
	return Root;
}

void FVoxelAssetEditing::RemoveLegacyLODFields(FJsonObject& SourceObject)
{
	const TSharedPtr<FJsonObject>* LOD;
	if (SourceObject.TryGetObjectField(FJsonObjectConverter::StandardizeCase(TEXT("LOD")), LOD))
	{
		(*LOD)->RemoveField(TEXT("staticTriangleRatios"));
		(*LOD)->RemoveField(TEXT("staticScreenSizes"));
	}
}

static bool WriteVoxelSnapshot(const TSharedRef<FJsonObject>& Root, const FVoxelAssetData& InData,
	const TArray<FVoxelAssetGenerationRecord>& InHistory, const FString& InFilename, FString& OutError, bool bCompress)
{
	Root->SetStringField(TEXT("hash"), FVoxelAssetEditing::Fingerprint(InData));
	const TSharedPtr<FJsonObject> Data = FJsonObjectConverter::UStructToJsonObject(InData, 0, 0, &VoxelAssetEditingPrivate::ExportReferencePixels);
	if (!Data)
	{
		OutError = TEXT("Could not serialize voxel source data.");
		return false;
	}
	FVoxelAssetEditing::RemoveLegacyLODFields(*Data);
	Root->SetObjectField(TEXT("data"), Data);
	TArray<TSharedPtr<FJsonValue>> History;
	for (const FVoxelAssetGenerationRecord& Record : InHistory)
	{
		History.Add(MakeShared<FJsonValueObject>(FJsonObjectConverter::UStructToJsonObject(Record)));
	}
	Root->SetArrayField(TEXT("history"), History);
	FString SnapshotHash;
	if (!VoxelAssetEditingPrivate::RecoveryChecksum(Root, SnapshotHash))
	{
		OutError = TEXT("Could not encode the complete recovery snapshot checksum");
		return false;
	}
	Root->SetStringField(TEXT("snapshot_hash"), SnapshotHash);
	FString Json;
	FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Json));
	const FTCHARToUTF8 Utf8(*Json);
	if (Utf8.Length() > VoxelAssetEditingPrivate::MaxSourceJsonBytes)
	{
		OutError = TEXT("Source JSON exceeds the 256 MiB recovery/import budget; save the source asset package instead");
		return false;
	}
	if (bCompress)
	{
		const int32 InputSize = Utf8.Length();
		const int32 Bound = FCompression::CompressMemoryBound(NAME_Zlib, InputSize);
		TArray<uint8> Bytes;
		Bytes.SetNumUninitialized(12 + Bound);
		FMemory::Memcpy(Bytes.GetData(), VoxelAssetEditingPrivate::SnapshotMagic, 8);
		for (int32 Index = 0; Index < 4; ++Index) Bytes[8 + Index] = static_cast<uint8>(static_cast<uint32>(InputSize) >> (Index * 8));
		int32 CompressedSize = Bound;
		if (!FCompression::CompressMemory(NAME_Zlib, Bytes.GetData() + 12, CompressedSize, Utf8.Get(), InputSize))
		{
			OutError = TEXT("Snapshot compression failed");
			return false;
		}
		Bytes.SetNum(12 + CompressedSize);
		if (!FVoxelEditorAssetIO::SaveBytesAtomically(Bytes, InFilename, OutError)) return false;
	}
	else if (!FVoxelEditorAssetIO::SaveTextAtomically(Json, InFilename, OutError))
	{
		return false;
	}
	OutError.Reset();
	return true;
}
bool FVoxelAssetEditing::ExportJson(const UVoxelAsset& InAsset, const FString& InFilename, FString& OutError, bool bCompress)
{
	const TSharedPtr<FJsonObject> Header = CaptureVoxelSnapshotHeader(InAsset, OutError);
	return Header && WriteVoxelSnapshot(Header.ToSharedRef(), InAsset.Data, InAsset.History, InFilename, OutError, bCompress);
}

bool FVoxelAssetEditing::ExportWholeAssetPackage(const UVoxelAsset& InAsset, const FString& InFilename, FString& OutError)
{
	if (!IsInGameThread() || !FPaths::GetExtension(InFilename).Equals(TEXT("voxelpkg"), ESearchCase::IgnoreCase))
	{
		OutError = TEXT("Export from the editor game thread to a .voxelpkg file.");
		return false;
	}
	if (!Validate(InAsset.Data, OutError))
	{
		return false;
	}
	FVoxelAssetData Data = InAsset.Data;
	Data.Paths = FVoxelAssetPaths{};
	Data.Skeleton.Reset();
	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("format"), VoxelAssetEditingPrivate::PortablePackageFormat);
	const TSharedRef<FJsonObject> Authoring = MakeShared<FJsonObject>();
	Authoring->SetObjectField(GET_MEMBER_NAME_CHECKED(UVoxelAsset, ThumbnailFraming).ToString(),
		FJsonObjectConverter::UStructToJsonObject(InAsset.ThumbnailFraming));
	Authoring->SetStringField(GET_MEMBER_NAME_CHECKED(UAssetBase, DisplayName).ToString(), InAsset.DisplayName.ToString());
	Root->SetObjectField(TEXT("extensions"), Authoring);
	return WriteVoxelSnapshot(Root, Data, InAsset.History, InFilename, OutError, true);
}

bool FVoxelAssetEditing::ExportTransferPackage(const UVoxelAsset& InAsset, const FGuid& InPart, const FString& InDirectory, FString& OutError)
{
	using namespace VoxelAssetEditingPrivate;
	OutError.Reset();
	if (!IsInGameThread() || InDirectory.IsEmpty())
	{
		OutError = TEXT("Export from the editor game thread to a new package folder.");
		return false;
	}
	if (!Validate(InAsset.Data, OutError))
	{
		return false;
	}
	const FVoxelAssetPart* Selected = InPart.IsValid() ? Find(InAsset.Data.Parts, InPart) : nullptr;
	if (InPart.IsValid() && (!Selected || (Selected->Cells.IsEmpty() && Selected->Cuboids.IsEmpty())))
	{
		OutError = TEXT("Select a part with geometry for a part package.");
		return false;
	}
	TMap<FGuid, FTransform> PartTransforms;
	if (!Selected && !FVoxelAssetMesh::PartTransforms(InAsset.Data, PartTransforms, OutError))
	{
		return false;
	}
	const FString Directory = FPaths::ConvertRelativePathToFull(InDirectory);
	IFileManager& Files = IFileManager::Get();
	if (Files.DirectoryExists(*Directory) || !Files.MakeDirectory(*Directory, false))
	{
		OutError = TEXT("Choose a new package folder in an existing directory.");
		return false;
	}
	TArray<FString> Written;
	bool bPublished = false;
	ON_SCOPE_EXIT
	{
		if (!bPublished)
		{
			for (const FString& Path : Written)
			{
				Files.Delete(*Path);
			}
			Files.DeleteDirectory(*Directory, false, false);
		}
	};
	auto WriteObject = [&](const TSharedRef<FJsonObject>& InObject, const FString& InName, int64 InLimit)
	{
		FString Json;
		const bool bSerialized = FJsonSerializer::Serialize(InObject, TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Json));
		if (!bSerialized || FTCHARToUTF8(*Json).Length() > InLimit)
		{
			OutError = FString::Printf(TEXT("Package file '%s' cannot be serialized within its size limit."), *InName);
			return false;
		}
		const FString Path = Directory / InName;
		Written.Add(Path);
		return FVoxelEditorAssetIO::SaveTextAtomically(Json, Path, OutError);
	};
	const TSharedRef<FJsonObject> Manifest = MakeShared<FJsonObject>();
	FVoxelAssetData Metadata;
	Metadata.Id = InAsset.Data.Id;
	Metadata.Name = InAsset.Data.Name;
	Metadata.LOD = InAsset.Data.LOD;
	Metadata.Paths = InAsset.Data.Paths;
	Metadata.Skeleton = InAsset.Data.Skeleton;
	Metadata.Sockets = InAsset.Data.Sockets;
	Metadata.Collision = InAsset.Data.Collision;
	const bool bHasEmbeddedImages = InAsset.Data.References.ContainsByPredicate([](const FVoxelAssetReference& Reference)
	{
		return Reference.EmbeddedTexture.HasPixels();
	});
	Manifest->SetNumberField(TEXT("version"), !Selected && bHasEmbeddedImages ? 2 : 1);
	if (!bHasEmbeddedImages) Metadata.References = InAsset.Data.References;
	if (!Selected)
	{
		const TSharedPtr<FJsonObject> AssetObject = FJsonObjectConverter::UStructToJsonObject(Metadata);
		const TSharedPtr<FJsonObject> Header = CaptureVoxelSnapshotHeader(InAsset, OutError);
		if (!AssetObject || !Header)
		{
			return false;
		}
		RemoveLegacyLODFields(*AssetObject);
		for (const TCHAR* Field : {TEXT("parts"), TEXT("palette"), TEXT("bones"), TEXT("clips"), TEXT("poses")})
		{
			AssetObject->RemoveField(Field);
		}
		Manifest->SetObjectField(TEXT("asset"), AssetObject);
		const TSharedPtr<FJsonObject> Authoring = Header->GetObjectField(TEXT("extensions"));
		Authoring->RemoveField(GET_MEMBER_NAME_CHECKED(UVoxelAsset, LastBuild).ToString());
		Manifest->SetObjectField(TEXT("authoring"), Authoring);
	}

	{
		Manifest->SetStringField(TEXT("format"), TEXT("WHVoxelPixelSource"));
		Manifest->SetStringField(TEXT("units"), TEXT("cm"));
		Manifest->SetStringField(TEXT("scope"), Selected ? TEXT("part") : TEXT("assembly"));
		Manifest->SetBoolField(TEXT("complete"), !Selected);
		auto WriteRecords = [&Manifest, &WriteObject, &OutError](const TCHAR* InField, const TCHAR* InFilename, const TCHAR* InArray,
			const auto& InRecords, int64 InMaxBytes)
		{
			const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
			TArray<TSharedPtr<FJsonValue>> Records;
			Records.Reserve(InRecords.Num());
			for (const auto& Entry : InRecords)
			{
				const TSharedPtr<FJsonObject> Record = FJsonObjectConverter::UStructToJsonObject(Entry, 0, 0, &ExportReferencePixels);
				if (!Record)
				{
					OutError = FString::Printf(TEXT("Could not serialize the '%s' package record."), InField);
					return false;
				}
				Records.Add(MakeShared<FJsonValueObject>(Record));
			}
			Object->SetArrayField(InArray, MoveTemp(Records));
			Manifest->SetStringField(InField, InFilename);
			return WriteObject(Object, InFilename, InMaxBytes);
		};
		if (!Selected && bHasEmbeddedImages && !WriteRecords(TEXT("images"), TEXT("Images.json"), TEXT("references"), InAsset.Data.References, MaxSourceJsonBytes))
		{
			return false;
		}
		TArray<TSharedPtr<FJsonValue>> Parts;
		TSet<FName> PartNames;
		bool bNeedsRig = !Selected;
		TSet<FGuid> UsedMaterials;
		for (const FVoxelAssetPart& Part : InAsset.Data.Parts)
		{
			if (Selected && &Part != Selected)
			{
				continue;
			}
			if (Part.Name.IsNone() || PartNames.Contains(Part.Name))
			{
				OutError = TEXT("Packages require distinct, nonempty part names.");
				return false;
			}
			PartNames.Add(Part.Name);
			const TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("name"), Part.Name.ToString());
			const FVector Offset = Selected ? FVector::ZeroVector : PartTransforms.FindChecked(Part.Id).GetTranslation();
			Entry->SetArrayField(TEXT("offsetCm"), {MakeShared<FJsonValueNumber>(Offset.X), MakeShared<FJsonValueNumber>(Offset.Y), MakeShared<FJsonValueNumber>(Offset.Z)});
			FVoxelAssetPart PartMetadata;
			PartMetadata.Id = Part.Id;
			PartMetadata.Parent = Part.Parent;
			PartMetadata.Name = Part.Name;
			PartMetadata.LocalTransform = Part.LocalTransform;
			PartMetadata.PivotCm = Part.PivotCm;
			PartMetadata.CellSizeCm = Part.CellSizeCm;
			PartMetadata.bVisible = Part.bVisible;
			PartMetadata.bSeparateMesh = Part.bSeparateMesh;
			PartMetadata.bSmoothWeights = Part.bSmoothWeights;
			PartMetadata.bLocked = Part.bLocked;
			PartMetadata.bVariableSizeVoxels = Part.bVariableSizeVoxels;
			const TSharedPtr<FJsonObject> PartObject = FJsonObjectConverter::UStructToJsonObject(PartMetadata);
			if (!PartObject)
			{
				OutError = TEXT("Could not serialize part metadata.");
				return false;
			}
			PartObject->RemoveField(TEXT("cells"));
			PartObject->RemoveField(TEXT("cuboids"));
			PartObject->RemoveField(TEXT("polygonSurface"));
			Entry->SetObjectField(TEXT("metadata"), PartObject);
			if (!Part.Cells.IsEmpty() || !Part.Cuboids.IsEmpty())
			{
				FVoxelAssetPart Geometry;
				Geometry.Cells = Part.Cells;
				Geometry.Cuboids = Part.Cuboids;
				const TSharedPtr<FJsonObject> Full = FJsonObjectConverter::UStructToJsonObject(Geometry);
				if (!Full)
				{
					OutError = TEXT("Could not encode the Pixel part geometry.");
					return false;
				}
				const TSharedRef<FJsonObject> Data = MakeShared<FJsonObject>();
				for (const TCHAR* Field : {TEXT("cells"), TEXT("cuboids")})
				{
					if (const TSharedPtr<FJsonValue> Value = Full->TryGetField(Field))
					{
						Data->SetField(Field, Value);
					}
				}
				const FString Name = FString::Printf(TEXT("%03d-%s.voxels.json"), Parts.Num() + 1, *FPaths::MakeValidFileName(Part.Name.ToString()));
				if (!WriteObject(Data, Name, MaxSourceJsonBytes))
				{
					return false;
				}
				Entry->SetStringField(TEXT("voxels"), Name);
				for (const FVoxelAssetCell& Cell : Part.Cells)
				{
					UsedMaterials.Add(Cell.Palette);
					bNeedsRig |= !Cell.Weights.IsEmpty();
				}
				for (const FVoxelAssetCuboid& Cuboid : Part.Cuboids)
				{
					UsedMaterials.Add(Cuboid.Palette);
					bNeedsRig |= !Cuboid.Weights.IsEmpty();
				}
			}
			Parts.Add(MakeShared<FJsonValueObject>(Entry));
		}
		Manifest->SetArrayField(TEXT("parts"), MoveTemp(Parts));
		const TArray<FVoxelAssetPalette> Palette = Selected
			? InAsset.Data.Palette.FilterByPredicate([&UsedMaterials](const FVoxelAssetPalette& InEntry) { return UsedMaterials.Contains(InEntry.Id); })
			: InAsset.Data.Palette;
		if (!WriteRecords(TEXT("palette"), TEXT("Palette.json"), TEXT("palette"), Palette, MaxPartJsonBytes) ||
			(bNeedsRig && !WriteRecords(TEXT("skeleton"), TEXT("Rig.json"), TEXT("bones"), InAsset.Data.Bones, MaxPartJsonBytes)) ||
			(!Selected && (!WriteRecords(TEXT("animations"), TEXT("Animations.json"), TEXT("clips"), InAsset.Data.Clips, MaxPartJsonBytes) ||
				!WriteRecords(TEXT("poses"), TEXT("Poses.json"), TEXT("poses"), InAsset.Data.Poses, MaxPartJsonBytes) ||
				!WriteRecords(TEXT("history"), TEXT("History.json"), TEXT("history"), InAsset.History, MaxPartJsonBytes))))
		{
			return false;
		}
	}
	bPublished = WriteObject(Manifest, TransferManifestFilename, MaxManifestBytes);
	return bPublished;
}

bool FVoxelAssetEditing::ImportTransferPackage(UVoxelAsset& InAsset, const FGuid& InRevision, const FString& InDirectory, FString& OutError)
{
	using namespace VoxelAssetEditingPrivate;
	OutError.Reset();
	if (!IsInGameThread() || InAsset.Revision != InRevision)
	{
		OutError = TEXT("Import a transfer package on the editor game thread at the current source revision.");
		return false;
	}
	const FString Directory = FPaths::ConvertRelativePathToFull(InDirectory);
	const FString Filename = Directory / TransferManifestFilename;
	const int64 Size = IFileManager::Get().FileSize(*Filename);
	FString Json;
	TSharedPtr<FJsonObject> Manifest;
	FString Format;
	double Version = 0.0;
	if (InDirectory.IsEmpty() || Size <= 0 || Size > MaxManifestBytes || !FFileHelper::LoadFileToString(Json, *Filename) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Manifest) || !Manifest.IsValid() ||
		!Manifest->TryGetStringField(TEXT("format"), Format) || !Manifest->TryGetNumberField(TEXT("version"), Version) || (Version != 1.0 && Version != 2.0))
	{
		OutError = TEXT("Select a package directory containing a valid version 1 or 2 manifest.json.");
		return false;
	}
	return ImportTransferManifest(InAsset, InRevision, Filename, *Manifest, OutError);
}

static bool ReadVoxelSourceDocument(const FString& InFilename, TSharedPtr<FJsonObject>& OutRoot, FString& OutError)
{
	OutError.Reset();
	const int64 Size = IFileManager::Get().FileSize(*InFilename);
	if (Size <= 0 || Size > VoxelAssetEditingPrivate::MaxSourceJsonBytes)
	{
		OutError = TEXT("Source JSON missing or exceeds 256 MiB");
		return false;
	}
	FString Json;
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *InFilename) || Bytes.IsEmpty() || Bytes.Num() > VoxelAssetEditingPrivate::MaxSourceJsonBytes)
	{
		OutError = TEXT("Snapshot could not be read");
		return false;
	}
	const bool bCompressed = Bytes.Num() >= 8 && FMemory::Memcmp(Bytes.GetData(), VoxelAssetEditingPrivate::SnapshotMagic, 8) == 0;
	if (bCompressed)
	{
		if (Bytes.Num() < 13)
		{
			OutError = TEXT("Compressed snapshot header is invalid");
			return false;
		}
		uint32 UncompressedSize = 0;
		for (int32 Index = 0; Index < 4; ++Index) UncompressedSize |= static_cast<uint32>(Bytes[8 + Index]) << (Index * 8);
		if (UncompressedSize == 0 || UncompressedSize > VoxelAssetEditingPrivate::MaxSourceJsonBytes)
		{
			OutError = TEXT("Compressed snapshot size is invalid or exceeds the import budget");
			return false;
		}
		TArray<uint8> Raw;
		Raw.SetNumUninitialized(UncompressedSize);
		if (!FCompression::UncompressMemory(NAME_Zlib, Raw.GetData(), UncompressedSize, Bytes.GetData() + 12, Bytes.Num() - 12))
		{
			OutError = TEXT("Compressed snapshot could not be decompressed");
			return false;
		}
		const FUTF8ToTCHAR Decoded(reinterpret_cast<const ANSICHAR*>(Raw.GetData()), Raw.Num());
		Json = FString(Decoded.Length(), Decoded.Get());
	}
	else
	{
		FFileHelper::BufferToString(Json, Bytes.GetData(), Bytes.Num());
	}
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), OutRoot) || !OutRoot.IsValid())
	{
		OutError = TEXT("Source JSON is invalid");
		return false;
	}
	return true;
}

bool FVoxelAssetEditing::ImportTransferFile(UVoxelAsset& InAsset, const FGuid& InRevision, const FString& InFilename, FString& OutError)
{
	using namespace VoxelAssetEditingPrivate;
	if (!IsInGameThread() || InAsset.Revision != InRevision)
	{
		OutError = TEXT("Import a source file on the editor game thread at the current source revision.");
		return false;
	}
	TSharedPtr<FJsonObject> Object;
	if (!ReadVoxelSourceDocument(InFilename, Object, OutError))
	{
		return false;
	}
	FString Format;
	if (Object->TryGetStringField(TEXT("format"), Format) && Format == TEXT("WHVoxelPixelSource"))
	{
		if (IFileManager::Get().FileSize(*InFilename) > MaxManifestBytes)
		{
			OutError = TEXT("The assembly main file exceeds 1 MiB.");
			return false;
		}
		return ImportTransferManifest(InAsset, InRevision, InFilename, *Object, OutError);
	}
	if (Object->HasField(TEXT("data")) && Object->HasField(TEXT("hash")))
	{
		return ImportSnapshotObject(InAsset, Object.ToSharedRef(), OutError, true);
	}
	OutError = TEXT("Select a .voxelpkg file, a legacy voxel snapshot, or a voxel transfer manifest. For a polygon character, import its FBX into a Character Asset.");
	return false;
}

bool FVoxelAssetEditing::ImportJson(UVoxelAsset& InAsset, const FString& InFilename, FString& OutError)
{
	if (!IsInGameThread())
	{
		OutError = TEXT("Source import requires the editor game thread");
		return false;
	}
	TSharedPtr<FJsonObject> Root;
	return ReadVoxelSourceDocument(InFilename, Root, OutError) && ImportSnapshotObject(InAsset, Root.ToSharedRef(), OutError);
}

bool FVoxelAssetEditing::ImportSnapshotObject(UVoxelAsset& InAsset, const TSharedRef<FJsonObject>& Root, FString& OutError, bool bInTransfer)
{
	double Format = 0.0;
	const TSharedPtr<FJsonObject>* DataObject = nullptr;
	const TSharedPtr<FJsonObject>* Rendering = nullptr;
	FString LegacyMode;
	if (Root->TryGetObjectField(TEXT("rendering"), Rendering) && (*Rendering)->TryGetStringField(TEXT("creationMode"), LegacyMode) &&
		LegacyMode.Equals(TEXT("LowPoly"), ESearchCase::IgnoreCase))
	{
		OutError = TEXT("Migrate this legacy polygon snapshot's published mesh or import its FBX into a Character Asset.");
		return false;
	}
	FString Hash;
	FVoxelAssetData Candidate;
	if (!Root->TryGetNumberField(TEXT("format"), Format) ||
		(Format != 1.0 && Format != 2.0 && (!bInTransfer || Format != VoxelAssetEditingPrivate::PortablePackageFormat)) ||
		!Root->TryGetObjectField(TEXT("data"), DataObject) ||
		!FJsonObjectConverter::JsonObjectToUStruct(DataObject->ToSharedRef(), FVoxelAssetData::StaticStruct(), &Candidate,
			0, 0, false, nullptr, &VoxelAssetEditingPrivate::ImportReferencePixels) ||
		!Root->TryGetStringField(TEXT("hash"), Hash) ||
		!Candidate.Id.IsValid() || (!bInTransfer && Candidate.Id != InAsset.Data.Id))
	{
		OutError = TEXT("Source version, identity or checksum mismatch");
		return false;
	}
	Candidate.LOD.UpgradeLegacyLevels();
	if (Hash != Fingerprint(Candidate))
	{
		OutError = TEXT("Voxel source checksum mismatch");
		return false;
	}
	if (Format != 1.0)
	{
		FString ExpectedSnapshotHash;
		FString ActualSnapshotHash;
		if (!Root->TryGetStringField(TEXT("snapshot_hash"), ExpectedSnapshotHash) ||
			!VoxelAssetEditingPrivate::RecoveryChecksum(Root, ActualSnapshotHash) || ExpectedSnapshotHash != ActualSnapshotHash)
		{
			OutError = TEXT("Complete voxel source checksum mismatch (including history and extensions)");
			return false;
		}
	}
	if (bInTransfer)
	{
		Candidate.Id = InAsset.Data.Id;
		Candidate.Paths = InAsset.Data.Paths;
		Candidate.Skeleton = InAsset.Data.Skeleton;
		if (!Candidate.Skeleton.IsNull() &&
			VoxelAssetEditingPrivate::RigBindingFingerprint(InAsset.Data.Bones) != VoxelAssetEditingPrivate::RigBindingFingerprint(Candidate.Bones))
		{
			Candidate.Skeleton.Reset();
		}
	}
	const TArray<TSharedPtr<FJsonValue>>* Records = nullptr;
	TArray<FVoxelAssetGenerationRecord> History;
	if (Root->TryGetArrayField(TEXT("history"), Records))
	{
		if (Records->Num() > VoxelAssetEditingPrivate::MaxHistory)
		{
			OutError = TEXT("Generation history capacity exceeded");
			return false;
		}
		TSet<FGuid> RecordIds;
		int64 HistoryBytes = 0;
		for (const TSharedPtr<FJsonValue>& Value : *Records)
		{
			FVoxelAssetGenerationRecord Record;
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (!Value.IsValid() || !Value->TryGetObject(Object) || !FJsonObjectConverter::JsonObjectToUStruct(Object->ToSharedRef(), FVoxelAssetGenerationRecord::StaticStruct(), &Record, 0, 0) ||
				!Record.Id.IsValid() || RecordIds.Contains(Record.Id))
			{
				OutError = TEXT("Generation history is invalid");
				return false;
			}
			RecordIds.Add(Record.Id);
			HistoryBytes += VoxelAssetEditingPrivate::HistoryRecordBytes(Record);
			if (HistoryBytes > VoxelAssetEditingPrivate::MaxHistoryBytes)
			{
				OutError = TEXT("Generation history exceeds its source payload budget");
				return false;
			}
			History.Add(MoveTemp(Record));
		}
	}
	// 在临时同类实例上完整解析，任何字段失败均不能部分更改当前资产。
	TStrongObjectPtr<UVoxelAsset> Staged(NewObject<UVoxelAsset>(GetTransientPackage(), InAsset.GetClass()));
	TArray<FProperty*> ExtensionProperties;
	bool bExtensionsMatch = true;
	if (Format != 1.0)
	{
		FString SourceClass;
		const TSharedPtr<FJsonObject>* Extensions = nullptr;
		const FName DisplayName = GET_MEMBER_NAME_CHECKED(UAssetBase, DisplayName);
		TArray<FName> Names = bInTransfer
			? TArray<FName>{GET_MEMBER_NAME_CHECKED(UVoxelAsset, ThumbnailFraming), DisplayName}
			: InAsset.GetRecoveryProperties();
		if (!Root->TryGetObjectField(TEXT("extensions"), Extensions))
		{
			OutError = TEXT("Recovery class or extension schema mismatch");
			return false;
		}
		if (!(*Extensions)->HasField(DisplayName.ToString()))
		{
			Names.Remove(DisplayName);
		}
		// Full snapshots written before Asset Creator took ownership may still contain this extension.
		const int32 LegacyExtensions = (*Extensions)->HasField(TEXT("GenericPublication")) ? 1 : 0;
		if (!bInTransfer && (!Root->TryGetStringField(TEXT("class"), SourceClass) ||
			SourceClass != InAsset.GetClass()->GetPathName() || (*Extensions)->Values.Num() != Names.Num() + LegacyExtensions))
		{
			OutError = TEXT("Recovery class or extension schema mismatch");
			return false;
		}
		for (const FName Name : Names)
		{
			FProperty* Property = InAsset.GetClass()->FindPropertyByName(Name);
			const TSharedPtr<FJsonValue>* Value = (*Extensions)->Values.Find(UE::FSharedString(Name.ToString()));
			if (!Property || Property->HasAnyPropertyFlags(CPF_Transient) || !Value || !Value->IsValid() ||
				!FJsonObjectConverter::JsonValueToUProperty(*Value, Property, Property->ContainerPtrToValuePtr<void>(Staged.Get()), 0, 0))
			{
				OutError = TEXT("Recovery extension could not be decoded");
				return false;
			}
			bExtensionsMatch &= Property->Identical_InContainer(&InAsset, Staged.Get());
			ExtensionProperties.Add(Property);
		}
	}
	Candidate.ClearLegacyOutlinerLocks();
	if (!Validate(Candidate, OutError) || !ValidateManagedPaths(InAsset, Candidate, OutError) || !CheckLocks(InAsset.Data, Candidate, false, OutError))
	{
		return false;
	}
	bool bHistoryMatches = InAsset.History.Num() == History.Num();
	for (int32 RecordIndex = 0; bHistoryMatches && RecordIndex < History.Num(); ++RecordIndex)
	{
		bHistoryMatches = VoxelAssetEditingPrivate::Text(InAsset.History[RecordIndex]) == VoxelAssetEditingPrivate::Text(History[RecordIndex]);
	}
	if (bExtensionsMatch && bHistoryMatches && Fingerprint(Candidate) == Fingerprint(InAsset.Data))
	{
		return true;
	}
	FScopedTransaction Transaction(bInTransfer
		? NSLOCTEXT("VoxelAsset", "ImportPackage", "Import Source Package")
		: NSLOCTEXT("VoxelAsset", "Import", "Import authoring source"));
	InAsset.Modify();
	InAsset.Data = MoveTemp(Candidate);
	InAsset.History = MoveTemp(History);
	for (FProperty* Property : ExtensionProperties)
	{
		Property->CopyCompleteValue_InContainer(&InAsset, Staged.Get());
	}
	InAsset.Revision = FGuid::NewGuid();
	InAsset.MarkPackageDirty();
	InAsset.PostEditChange();
	return true;
}

bool FVoxelAssetEditing::SaveRecovery(const UVoxelAsset& InAsset, FString& OutError)
{
	if (!ValidateManagedPaths(InAsset, OutError))
	{
		return false;
	}
	return ExportJson(InAsset, VoxelAssetEditingPrivate::RecoveryPath(InAsset), OutError);
}

TUniqueFunction<bool(FString&)> FVoxelAssetEditing::PrepareRecoveryWrite(const UVoxelAsset& InAsset, FString& OutError)
{
	check(IsInGameThread());
	if (!ValidateManagedPaths(InAsset, OutError))
	{
		return {};
	}
	const TSharedPtr<FJsonObject> Header = CaptureVoxelSnapshotHeader(InAsset, OutError);
	if (!Header)
	{
		return {};
	}
	// Extension properties belong to the asset UObject. Capture them on the editor thread; the writer
	// owns detached source structs and never reads or modifies the live asset.
	return [Root = Header.ToSharedRef(), Data = InAsset.Data, History = InAsset.History,
		Filename = VoxelAssetEditingPrivate::RecoveryPath(InAsset)](FString& WriteError)
	{
		return WriteVoxelSnapshot(Root, Data, History, Filename, WriteError, false);
	};
}

bool FVoxelAssetEditing::LoadRecovery(UVoxelAsset& InAsset, FString& OutError)
{
	FString Filename = VoxelAssetEditingPrivate::RecoveryPath(InAsset);
	if (!IFileManager::Get().FileExists(*Filename))
	{
		Filename = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelAsset/Recovery") / (InAsset.Data.Id.ToString(EGuidFormats::Digits) + TEXT(".json"));
	}
	return ImportJson(InAsset, Filename, OutError);
}

bool FVoxelAssetEditing::Apply(FVoxelAssetData& InOutData, const FVoxelAssetEdit& InEdit, bool bInAllowUnlock, FString& OutError, const TAtomic<bool>* InCancel)
{
	using namespace VoxelAssetEditingPrivate;
	const FVoxelAssetLimits Limits;
	switch (InEdit.Type)
	{
	case EVoxelAssetEdit::SetPart:
		if (int64(InEdit.Part.Cells.Num()) + InEdit.Part.Cuboids.Num() > Limits.MaxCells || (!Find(InOutData.Parts, InEdit.Part.Id) && InOutData.Parts.Num() >= Limits.MaxParts))
		{
			OutError = TEXT("Part capacity exceeded");
			return false;
		}
		return Put(InOutData.Parts, InEdit.Part, OutError);
	case EVoxelAssetEdit::RemovePart:
		return Remove(InOutData.Parts, InEdit.Target, OutError);
	case EVoxelAssetEdit::SetPartLock:
	{
		FVoxelAssetPart* Part = Find(InOutData.Parts, InEdit.Target);
		if (!Part || (!InEdit.bValue && !bInAllowUnlock))
		{
			OutError = TEXT("Explicit manual unlock is required");
			return false;
		}
		Part->bLocked = InEdit.bValue;
		return true;
	}
	case EVoxelAssetEdit::AutoBind:
		return EditCells(InOutData, InEdit, OutError, InCancel);
	case EVoxelAssetEdit::PackPartCuboids:
	case EVoxelAssetEdit::UnpackPartCuboids:
	case EVoxelAssetEdit::AddCuboid:
	case EVoxelAssetEdit::ReplaceCuboid:
	case EVoxelAssetEdit::EraseCuboidRegion:
	case EVoxelAssetEdit::PaintCuboidRegion:
	case EVoxelAssetEdit::BindCuboidRegion:
	{
		FVoxelAssetPart* Part = Find(InOutData.Parts, InEdit.Target);
		if (!Part || Part->bLocked)
		{
			OutError = TEXT("The target part is missing or locked");
			return false;
		}
		if (InEdit.Type == EVoxelAssetEdit::PackPartCuboids)
		{
			if (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty()) { OutError = TEXT("The part already uses variable-size voxels"); return false; }
			TArray<FVoxelAssetCuboid> Packed;
			if (!FVoxelAssetCuboids::PackLegacy(*Part, Packed, OutError)) return false;
			Part->Cuboids = MoveTemp(Packed);
			Part->Cells.Reset();
			Part->bVariableSizeVoxels = true;
		}
		else if (InEdit.Type == EVoxelAssetEdit::UnpackPartCuboids)
		{
			if (!Part->bVariableSizeVoxels && Part->Cuboids.IsEmpty())
			{
				return true;
			}
			TArray<FVoxelAssetCell> Cells;
			if (!FVoxelAssetCuboids::ExpandToLegacy(Part->Cuboids, Part->CellSizeCm, Limits.MaxCells, Cells, OutError))
			{
				return false;
			}
			Part->Cells = MoveTemp(Cells);
			Part->Cuboids.Reset();
			Part->bVariableSizeVoxels = false;
		}
		else if (InEdit.Type == EVoxelAssetEdit::AddCuboid || InEdit.Type == EVoxelAssetEdit::ReplaceCuboid)
		{
			if (!Part->Cells.IsEmpty()) { OutError = TEXT("Convert legacy cells before adding a variable-size voxel"); return false; }
			Part->bVariableSizeVoxels = true;
			if (InEdit.Type == EVoxelAssetEdit::ReplaceCuboid)
			{
				FVoxelAssetCuboid* Existing = Part->Cuboids.FindByPredicate([&](const FVoxelAssetCuboid& Voxel) { return Voxel.MinimumCm == InEdit.OriginalCuboidMinimumCm; });
				if (!Existing) { OutError = TEXT("The voxel to replace no longer exists at its original position"); return false; }
				*Existing = InEdit.Cuboid;
			}
			else
			{
				if (Part->Cuboids.Num() >= Limits.MaxCells) { OutError = TEXT("Voxel capacity exceeded"); return false; }
				Part->Cuboids.Add(InEdit.Cuboid);
			}
		}
		else
		{
			if (!Part->Cells.IsEmpty()) { OutError = TEXT("Convert legacy cells before editing variable-size voxels"); return false; }
			TArray<FVoxelAssetCuboid> Edited;
			const FBox Region(InEdit.Cuboid.MinimumCm, InEdit.Cuboid.MinimumCm + InEdit.Cuboid.SizeCm);
			const FGuid* Paint = InEdit.Type == EVoxelAssetEdit::PaintCuboidRegion ? &InEdit.Cuboid.Palette : nullptr;
			const TArray<FVoxelAssetWeight>* Weights = InEdit.Type == EVoxelAssetEdit::BindCuboidRegion ? &InEdit.Cuboid.Weights : nullptr;
			if (!FVoxelAssetCuboids::EditRegion(Part->Cuboids, Region, Paint, Limits.MaxCells, Edited, OutError, Weights)) return false;
			FVoxelAssetCuboids::MergeAdjacent(Edited);
			Part->Cuboids = MoveTemp(Edited);
		}
		return true;
	}
	case EVoxelAssetEdit::FillBox:
	case EVoxelAssetEdit::EraseBox:
	case EVoxelAssetEdit::PaintBox:
	case EVoxelAssetEdit::SetCells:
	case EVoxelAssetEdit::EraseCells:
	case EVoxelAssetEdit::FloodPaint:
	case EVoxelAssetEdit::DrawLine:
	case EVoxelAssetEdit::ResamplePart:
	case EVoxelAssetEdit::TransformCells:
	case EVoxelAssetEdit::CopyCells:
	case EVoxelAssetEdit::ExtrudeCells:
	case EVoxelAssetEdit::MirrorCells:
	case EVoxelAssetEdit::BindCells:
		return EditCells(InOutData, InEdit, OutError, InCancel);
	case EVoxelAssetEdit::SetPalette:
		return Put(InOutData.Palette, InEdit.Palette, OutError);
	case EVoxelAssetEdit::RemovePalette:
		return Remove(InOutData.Palette, InEdit.Target, OutError);
	case EVoxelAssetEdit::SetBone:
		return Put(InOutData.Bones, InEdit.Bone, OutError);
	case EVoxelAssetEdit::RemoveBone:
		return Remove(InOutData.Bones, InEdit.Target, OutError);
	case EVoxelAssetEdit::SetClip:
		return Put(InOutData.Clips, InEdit.Clip, OutError);
	case EVoxelAssetEdit::RemoveClip:
		return Remove(InOutData.Clips, InEdit.Target, OutError);
	case EVoxelAssetEdit::SetSocket:
		return Put(InOutData.Sockets, InEdit.Socket, OutError);
	case EVoxelAssetEdit::RemoveSocket:
		return Remove(InOutData.Sockets, InEdit.Target, OutError);
	case EVoxelAssetEdit::SetCollision:
		return Put(InOutData.Collision, InEdit.Collision, OutError);
	case EVoxelAssetEdit::RemoveCollision:
		return Remove(InOutData.Collision, InEdit.Target, OutError);
	case EVoxelAssetEdit::SetReference:
		if (!InEdit.Reference.EmbeddedTexture.HasPixels() && InEdit.Reference.Texture.IsNull())
		{
			if (const FVoxelAssetReference* Existing = Find(InOutData.References, InEdit.Reference.Id); Existing && Existing->EmbeddedTexture.HasPixels())
			{
				FVoxelAssetReference Updated = InEdit.Reference;
				Updated.EmbeddedTexture = Existing->EmbeddedTexture;
				return Put(InOutData.References, Updated, OutError);
			}
		}
		return Put(InOutData.References, InEdit.Reference, OutError);
	case EVoxelAssetEdit::RemoveReference:
		return Remove(InOutData.References, InEdit.Target, OutError);
	case EVoxelAssetEdit::SetPose:
		return Put(InOutData.Poses, InEdit.Pose, OutError);
	case EVoxelAssetEdit::RemovePose:
		return Remove(InOutData.Poses, InEdit.Target, OutError);
	case EVoxelAssetEdit::SetPaths:
		InOutData.Paths = InEdit.Paths;
		return true;
	case EVoxelAssetEdit::SetSkeleton:
		InOutData.Skeleton = InEdit.Skeleton;
		return true;
	case EVoxelAssetEdit::SetRuntimeIKChains:
		InOutData.RuntimeIKChains = InEdit.RuntimeIKChains;
		return true;
	case EVoxelAssetEdit::SetRuntimeIKChain:
		return Put(InOutData.RuntimeIKChains, InEdit.RuntimeIKChain, OutError);
	case EVoxelAssetEdit::RemoveRuntimeIKChain:
		return Remove(InOutData.RuntimeIKChains, InEdit.Target, OutError);
	default:
		break;
	}
	FAnimationAuthoringClip* Clip = Find(InOutData.Clips, InEdit.Target);
	if (!Clip)
	{
		OutError = TEXT("Operation is unknown or target animation does not exist");
		return false;
	}
	if (Clip->bLocked)
	{
		OutError = TEXT("Unlock the animation before editing it");
		return false;
	}
	switch (InEdit.Type)
	{
	case EVoxelAssetEdit::SetKey:
		return FAnimationAuthoring::SetKey(*Clip, InEdit.Secondary, InEdit.Key, OutError);
	case EVoxelAssetEdit::RemoveKey:
		return FAnimationAuthoring::RemoveKey(*Clip, InEdit.Secondary, InEdit.Frame, OutError);
	case EVoxelAssetEdit::RetimeClip:
		return FAnimationAuthoring::Retime(*Clip, InEdit.Count, OutError);
	case EVoxelAssetEdit::MoveKeys:
	case EVoxelAssetEdit::CopyKeys:
		return FAnimationAuthoring::MoveKeys(*Clip, InEdit.Secondary, InEdit.Minimum.X, InEdit.Maximum.X, InEdit.Count, InEdit.Type == EVoxelAssetEdit::CopyKeys, OutError);
	case EVoxelAssetEdit::SetContact:
		return Put(Clip->Contacts, InEdit.Contact, OutError);
	case EVoxelAssetEdit::RemoveContact:
		return Remove(Clip->Contacts, InEdit.Secondary, OutError);
	case EVoxelAssetEdit::SetMarker:
		return Put(Clip->Markers, InEdit.Marker, OutError);
	case EVoxelAssetEdit::RemoveMarker:
		return Remove(Clip->Markers, InEdit.Secondary, OutError);
	case EVoxelAssetEdit::ApplyPose:
	{
		const FVoxelAssetPose* Pose = Find(InOutData.Poses, InEdit.Secondary);
		if (!Pose)
		{
			OutError = TEXT("Pose preset does not exist");
			return false;
		}
		for (const FAnimationAuthoringTrack& Track : Pose->Tracks)
		{
			if (Track.Keys.Num() != 1)
			{
				OutError = TEXT("Pose preset is invalid");
				return false;
			}
			FAnimationAuthoringKey Key = Track.Keys[0];
			Key.Frame = InEdit.Frame;
			if (!FAnimationAuthoring::SetKey(*Clip, Track.Bone, Key, OutError))
			{
				return false;
			}
		}
		return true;
	}
	case EVoxelAssetEdit::MirrorPose:
	{
		FAnimationAuthoringRig Rig;
		TArray<FTransform> Local;
		TArray<FTransform> Component;
		TArray<FTransform> Mirrored;
		if (!FAnimationAuthoring::CompileRig(InOutData.Bones, Rig, OutError) ||
			!FAnimationAuthoring::Evaluate(Rig, Clip, InEdit.Frame, Local, Component, OutError) ||
			!FAnimationAuthoring::MirrorPose(Rig, InEdit.BonePairs, Local, Mirrored, OutError))
		{
			return false;
		}
		for (int32 BoneIndex = 0; BoneIndex < Rig.Bones.Num(); ++BoneIndex)
		{
			FAnimationAuthoringKey Key;
			Key.Frame = InEdit.Frame;
			Key.LocalTransform = Mirrored[BoneIndex];
			if (!FAnimationAuthoring::SetKey(*Clip, Rig.Bones[BoneIndex].Id, Key, OutError))
			{
				return false;
			}
		}
		return true;
	}
	default:
		OutError = TEXT("Unsupported authoring operation");
		return false;
	}
}
