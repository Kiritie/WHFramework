#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetCuboids.h"

#include "Animation/Authoring/AnimationAuthoring.h"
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
#include "Misc/FileHelper.h"
#include "Misc/Compression.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Modules/ModuleManager.h"
#include "ScopedTransaction.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "Serialization/JsonSerializer.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetPreset.h"
#include "Voxel/Authoring/VoxelAssetMesh.h"
#include "Voxel/Authoring/VoxelAssetGeometryTools.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace VoxelAssetEditingPrivate
{
	constexpr int32 MaxSockets = 256;
	constexpr int32 MaxHistory = 2048;
	constexpr int64 MaxHistoryBytes = 32ll * 1024ll * 1024ll;
	constexpr int64 MaxSourceJsonBytes = 256ll * 1024ll * 1024ll;
	constexpr uint8 SnapshotMagic[] = {'V', 'X', 'S', 'N', 'A', 'P', '0', '1'};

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

FString FVoxelAssetEditing::Fingerprint(const FVoxelAssetData& InData)
{
	FVoxelAssetData Normalized = InData;
	Normalize(Normalized);
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes, true);
	FObjectAndNameAsStringProxyArchive Archive(Writer, false);
	FVoxelAssetData::StaticStruct()->SerializeItem(Archive, &Normalized, nullptr);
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
		InData.Sockets.Num() > MaxSockets || InData.Collision.Num() > 256 || InData.References.Num() > 16 || InData.Poses.Num() > 128)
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
		if (!IsTransformValid(Part.LocalTransform) || Part.PivotCm.ContainsNaN() || Part.PivotCm.GetAbsMax() > 1000000.0 ||
			!FMath::IsFinite(Part.CellSizeCm) || Part.CellSizeCm < 0.125 || Part.CellSizeCm > 25.0 || TotalCells > Limits.MaxCells ||
			(!Part.Cells.IsEmpty() && (Part.bVariableSizeVoxels || !Part.Cuboids.IsEmpty())))
		{
			OutError = TEXT("Invalid part transform, local cell size or cell budget");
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

bool FVoxelAssetEditing::BuildPresetCandidate(const UVoxelAsset& InAsset, const UVoxelAssetPreset& InPreset, const TMap<FName, FLinearColor>& InColors, FVoxelAssetData& OutCandidate, FString& OutError, const TMap<FName, FName>* InPartChoices, bool bUseCurrentSource)
{
	const UVoxelAsset* Template = bUseCurrentSource ? &InAsset : InPreset.TemplateAsset.LoadSynchronous();
	if (!Template || (!bUseCurrentSource && (Template == &InAsset || Template->GetOutermost()->IsDirty())))
	{
		OutError = TEXT("Choose a saved preset with a different, saved voxel source asset.");
		return false;
	}
	FVoxelAssetData Candidate = Template->Data;
	Candidate.Id = InAsset.Data.Id;
	Candidate.Name = InAsset.Data.Name;
	InAsset.SetManagedPaths(Candidate);
	TSet<FName> ParameterNames;
	TSet<FName> PaletteNames;
	for (const FVoxelPresetColorParameter& Parameter : InPreset.ColorParameters)
	{
		FVoxelAssetPalette* Palette = Candidate.Palette.FindByPredicate([&](const FVoxelAssetPalette& Entry) { return Entry.Name == Parameter.PaletteName; });
		const FLinearColor* Color = InColors.Find(Parameter.Name);
		const int32 MatchingPalettes = Candidate.Palette.FilterByPredicate([&](const FVoxelAssetPalette& Entry) { return Entry.Name == Parameter.PaletteName; }).Num();
		if (Parameter.Name.IsNone() || Parameter.PaletteName.IsNone() || MatchingPalettes > 1 || ParameterNames.Contains(Parameter.Name) || PaletteNames.Contains(Parameter.PaletteName))
		{
			OutError = TEXT("Preset color parameters must have unique names and refer to distinct palettes in the candidate model.");
			return false;
		}
		ParameterNames.Add(Parameter.Name);
		PaletteNames.Add(Parameter.PaletteName);
		if (bUseCurrentSource && MatchingPalettes == 0) continue;
		if (!Palette || !Color)
		{
			OutError = TEXT("Preset color parameters must have unique names and refer to distinct palettes in the candidate model.");
			return false;
		}
		Palette->Color = *Color;
	}
	TSet<FName> PartParameterNames;
	TSet<FName> ControlledParts;
	for (const FVoxelPresetPartParameter& Parameter : InPreset.PartParameters)
	{
		if (Parameter.Name.IsNone() || PartParameterNames.Contains(Parameter.Name) || Parameter.Options.IsEmpty())
		{
			OutError = TEXT("Preset part parameters must have unique names and at least one option.");
			return false;
		}
		PartParameterNames.Add(Parameter.Name);
		const FName* Choice = InPartChoices ? InPartChoices->Find(Parameter.Name) : nullptr;
		const FName Selected = Choice ? *Choice : Parameter.DefaultOption;
		if (bUseCurrentSource && Selected.IsNone())
		{
			continue;
		}
		TSet<FName> OptionNames;
		TSet<FName> GroupParts;
		TSet<FName> SelectedParts;
		bool bFoundSelection = false;
		for (const FVoxelPresetPartOption& Option : Parameter.Options)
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
					OutError = TEXT("Preset part options must reference uniquely named candidate parts, without overlap between parameters.");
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

bool FVoxelAssetEditing::ExportJson(const UVoxelAsset& InAsset, const FString& InFilename, FString& OutError, bool bCompress)
{
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("format"), 2);
	Root->SetStringField(TEXT("class"), InAsset.GetClass()->GetPathName());
	Root->SetStringField(TEXT("asset"), InAsset.GetPathName());
	Root->SetStringField(TEXT("hash"), Fingerprint(InAsset.Data));
	Root->SetObjectField(TEXT("data"), FJsonObjectConverter::UStructToJsonObject(InAsset.Data));
	TArray<TSharedPtr<FJsonValue>> History;
	for (const FVoxelAssetGenerationRecord& Record : InAsset.History)
	{
		History.Add(MakeShared<FJsonValueObject>(FJsonObjectConverter::UStructToJsonObject(Record)));
	}
	Root->SetArrayField(TEXT("history"), History);
	TSharedRef<FJsonObject> Extensions = MakeShared<FJsonObject>();
	for (const FName Name : InAsset.GetRecoveryProperties())
	{
		FProperty* Property = InAsset.GetClass()->FindPropertyByName(Name);
		if (!Property || Property->HasAnyPropertyFlags(CPF_Transient))
		{
			OutError = TEXT("Recovery property contract is invalid");
			return false;
		}
		const TSharedPtr<FJsonValue> Value = FJsonObjectConverter::UPropertyToJsonValue(Property, Property->ContainerPtrToValuePtr<void>(&InAsset), 0, 0);
		if (!Value.IsValid())
		{
			OutError = TEXT("Recovery property serialization failed");
			return false;
		}
		Extensions->SetField(Name.ToString(), Value);
	}
	Root->SetObjectField(TEXT("extensions"), Extensions);
	TSharedRef<FJsonObject> Rendering = MakeShared<FJsonObject>();
	Rendering->SetStringField(TEXT("mode"), StaticEnum<EVoxelAssetRenderMode>()->GetNameStringByValue(static_cast<int64>(InAsset.RenderMode)));
	TArray<FGuid> PixelParts = InAsset.PixelRenderParts.Array();
	PixelParts.Sort();
	TArray<TSharedPtr<FJsonValue>> PartValues;
	for (const FGuid& Part : PixelParts)
	{
		PartValues.Add(MakeShared<FJsonValueString>(Part.ToString(EGuidFormats::Digits)));
	}
	Rendering->SetArrayField(TEXT("pixelParts"), MoveTemp(PartValues));
	Root->SetObjectField(TEXT("rendering"), Rendering);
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

bool FVoxelAssetEditing::ImportJson(UVoxelAsset& InAsset, const FString& InFilename, FString& OutError)
{
	if (!IsInGameThread())
	{
		OutError = TEXT("Source import requires the editor game thread");
		return false;
	}
	OutError.Reset();
	const int64 Size = IFileManager::Get().FileSize(*InFilename);
	if (Size < 0 || Size > VoxelAssetEditingPrivate::MaxSourceJsonBytes)
	{
		OutError = TEXT("Source JSON missing or exceeds 256 MiB");
		return false;
	}
	FString Json;
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *InFilename))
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
	else if (!FFileHelper::LoadFileToString(Json, *InFilename))
	{
		OutError = TEXT("Source JSON could not be read");
		return false;
	}
	TSharedPtr<FJsonObject> Root;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) || !Root.IsValid())
	{
		OutError = TEXT("Source JSON is invalid");
		return false;
	}
	double Format = 0.0;
	const TSharedPtr<FJsonObject>* DataObject = nullptr;
	FString Hash;
	FVoxelAssetData Candidate;
	if (!Root->TryGetNumberField(TEXT("format"), Format) || (Format != 1.0 && Format != 2.0) || !Root->TryGetObjectField(TEXT("data"), DataObject) ||
		!FJsonObjectConverter::JsonObjectToUStruct(DataObject->ToSharedRef(), FVoxelAssetData::StaticStruct(), &Candidate, 0, 0) ||
		!Root->TryGetStringField(TEXT("hash"), Hash) || Hash != Fingerprint(Candidate) || Candidate.Id != InAsset.Data.Id)
	{
		OutError = TEXT("Source version, identity or checksum mismatch");
		return false;
	}
	if (Format == 2.0)
	{
		FString ExpectedSnapshotHash;
		FString ActualSnapshotHash;
		if (!Root->TryGetStringField(TEXT("snapshot_hash"), ExpectedSnapshotHash) ||
			!VoxelAssetEditingPrivate::RecoveryChecksum(Root.ToSharedRef(), ActualSnapshotHash) || ExpectedSnapshotHash != ActualSnapshotHash)
		{
			OutError = TEXT("Complete recovery snapshot checksum mismatch (including history and extensions)");
			return false;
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
	const bool bHasRendering = Format == 2.0 && Root->HasField(TEXT("rendering"));
	if (bHasRendering)
	{
		const TSharedPtr<FJsonObject>* Rendering = nullptr;
		FString Mode;
		const TArray<TSharedPtr<FJsonValue>>* Parts = nullptr;
		if (!Root->TryGetObjectField(TEXT("rendering"), Rendering) || !(*Rendering)->TryGetStringField(TEXT("mode"), Mode) ||
			!(*Rendering)->TryGetArrayField(TEXT("pixelParts"), Parts))
		{
			OutError = TEXT("Recovery rendering settings are invalid");
			return false;
		}
		const int64 ModeValue = StaticEnum<EVoxelAssetRenderMode>()->GetValueByNameString(Mode);
		if (ModeValue != static_cast<int64>(EVoxelAssetRenderMode::Pixel) && ModeValue != static_cast<int64>(EVoxelAssetRenderMode::LowPoly))
		{
			OutError = TEXT("Recovery render mode is invalid");
			return false;
		}
		Staged->RenderMode = static_cast<EVoxelAssetRenderMode>(ModeValue);
		for (const TSharedPtr<FJsonValue>& Value : *Parts)
		{
			FString Id;
			FGuid Part;
			if (!Value->TryGetString(Id) || !FGuid::ParseExact(Id, EGuidFormats::Digits, Part) || !Part.IsValid() || Staged->PixelRenderParts.Contains(Part))
			{
				OutError = TEXT("Recovery part render mode has an invalid or duplicate part identifier");
				return false;
			}
			Staged->PixelRenderParts.Add(Part);
		}
		bExtensionsMatch = Staged->RenderMode == InAsset.RenderMode && Staged->PixelRenderParts.Num() == InAsset.PixelRenderParts.Num() &&
			Staged->PixelRenderParts.Includes(InAsset.PixelRenderParts);
	}
	if (Format == 2.0)
	{
		FString SourceClass;
		const TSharedPtr<FJsonObject>* Extensions = nullptr;
		const TArray<FName> Names = InAsset.GetRecoveryProperties();
		if (!Root->TryGetStringField(TEXT("class"), SourceClass) || SourceClass != InAsset.GetClass()->GetPathName() ||
			!Root->TryGetObjectField(TEXT("extensions"), Extensions) || (*Extensions)->Values.Num() != Names.Num())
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
	if (!Validate(Candidate, OutError) || !ValidateManagedPaths(InAsset, Candidate, OutError) || !CheckLocks(InAsset.Data, Candidate, false, OutError))
	{
		return false;
	}
	bool bHistoryMatches = InAsset.History.Num() == History.Num();
	for (int32 RecordIndex = 0; bHistoryMatches && RecordIndex < History.Num(); ++RecordIndex)
	{
		bHistoryMatches = VoxelAssetEditingPrivate::Text(InAsset.History[RecordIndex]) == VoxelAssetEditingPrivate::Text(History[RecordIndex]);
	}
	if (bExtensionsMatch && bHistoryMatches && Hash == Fingerprint(InAsset.Data))
	{
		return true;
	}
	FScopedTransaction Transaction(NSLOCTEXT("VoxelAsset", "Import", "Import authoring source"));
	InAsset.Modify();
	InAsset.Data = MoveTemp(Candidate);
	InAsset.History = MoveTemp(History);
	if (bHasRendering)
	{
		InAsset.RenderMode = Staged->RenderMode;
		InAsset.PixelRenderParts = MoveTemp(Staged->PixelRenderParts);
	}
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
	case EVoxelAssetEdit::PackPartCuboids:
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
	case EVoxelAssetEdit::AutoBind:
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
