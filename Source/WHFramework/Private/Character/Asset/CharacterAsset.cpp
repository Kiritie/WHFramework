#include "Character/Asset/CharacterAsset.h"

#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"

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
#if WITH_EDITORONLY_DATA
		for (FVoxelAssetProduct& Product : SharedBuildProducts)
		{
			if (Product.Source == PreviousId)
			{
				Product.Source = Id;
			}
		}
		SourceProvenance.Reset();
		PublishedAnimationSkeleton.Reset();
#endif
	}
}

#if WITH_EDITOR
void UCharacterAsset::ResetPublicationForCreation()
{
	SourceProvenance.Reset();
	SharedBuildProducts.Reset();
	PublishedAnimationSkeleton.Reset();
}

void UCharacterAsset::AppendBuildReferences(TArray<FVoxelAssetProduct>& Products) const
{
	for (const FVoxelAssetProduct& Shared : SharedBuildProducts)
	{
		if (!Products.ContainsByPredicate([&Shared](const FVoxelAssetProduct& Product)
		{
			return Product.Source == Shared.Source && Product.Kind == Shared.Kind;
		}))
		{
			Products.Add(Shared);
		}
	}
}

USkeleton* UCharacterAsset::GetPublishedAnimationSkeleton() const
{
	USkeleton* Skeleton = PublishedAnimationSkeleton.LoadSynchronous();
	return Skeleton && !Skeleton->GetOutermost()->IsDirty() ? Skeleton : nullptr;
}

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
