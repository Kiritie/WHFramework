#include "Character/Asset/CharacterAsset.h"

#include "Engine/SkeletalMesh.h"
#include "Misc/PackageName.h"

namespace
{
	template <typename EntryType>
	void AssignLegacyCharacterItemIds(TArray<EntryType>& Entries, const FString& Namespace)
	{
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			if (!Entries[Index].Id.IsValid())
			{
				Entries[Index].Id = FGuid::NewDeterministicGuid(Namespace / FString::FromInt(Index));
			}
		}
	}
}

void FCharacterSourceData::ClearLegacyOutlinerLocks()
{
	const auto Clear = [](auto& Entries)
	{
		for (auto& Entry : Entries) Entry.bLocked = false;
	};
	Clear(Parts);
	Clear(Bones);
	Clear(Animations);
	Clear(Sockets);
	Clear(RuntimeIKChains);
	Clear(Collision);
}

bool UCharacterAsset::IsEditorOnly() const
{
	return true;
}

void UCharacterAsset::PostLoad()
{
	Super::PostLoad();
	Data.ClearLegacyOutlinerLocks();
	const FString Owner = Id.IsValid() ? Id.ToString(EGuidFormats::Digits) : GetPathName();
	AssignLegacyCharacterItemIds(ReferenceImages, Owner / TEXT("ReferenceImages"));
	AssignLegacyCharacterItemIds(Data.Textures, Owner / TEXT("Textures"));
	AssignLegacyCharacterItemIds(Data.Materials, Owner / TEXT("Materials"));
}

void UCharacterAsset::PostDuplicate(EDuplicateMode::Type InMode)
{
	Super::PostDuplicate(InMode);
	if (InMode == EDuplicateMode::Normal)
	{
		const FGuid PreviousId = Id;
		Id = FGuid::NewGuid();
		for (FVoxelAssetProduct& Input : Inputs)
		{
			if (Input.Source == PreviousId)
			{
				Input.Source = Id;
			}
		}
		LastBuild = FVoxelAssetBuild();
	}
}

#if WITH_EDITOR
FString UCharacterAsset::ResolvePublicationRoot(const FString& ConfiguredRoot) const
{
	FString Relative = ConfiguredRoot;
	if (!Relative.RemoveFromStart(TEXT("/Game/"))) return {};
	const FString Path = TEXT("/") / FPackageName::GetPackageMountPoint(GetOutermost()->GetName()).ToString() / Relative;
	return IsPublicationPath(Path) ? Path : FString();
}

bool UCharacterAsset::IsPublicationPath(const FString& Path) const
{
	const FString Mount = TEXT("/") / FPackageName::GetPackageMountPoint(GetOutermost()->GetName()).ToString();
	const FString Hidden = Mount / TEXT("__ExternalAsset__");
	return FPackageName::IsValidLongPackageName(Path) && Path.StartsWith(Mount + TEXT("/")) &&
		Path != Hidden && !Path.StartsWith(Hidden + TEXT("/"));
}

FString UCharacterAsset::GetManagedDirectory() const
{
	const FString Mount = FPackageName::GetPackageMountPoint(GetOutermost()->GetName()).ToString();
	return Id.IsValid() && !Mount.IsEmpty() && Mount != TEXT("None")
		? TEXT("/") / Mount / TEXT("__ExternalAsset__/Characters") / Id.ToString(EGuidFormats::Digits)
		: FString();
}

USkeletalMesh* UCharacterAsset::GetSourceMesh() const
{
	for (const FVoxelAssetProduct& Input : Inputs)
	{
		if (Input.Kind == TEXT("SkeletalMesh") && Input.Source == Id)
		{
			return Cast<USkeletalMesh>(Input.Asset.TryLoad());
		}
	}
	return nullptr;
}
#endif
