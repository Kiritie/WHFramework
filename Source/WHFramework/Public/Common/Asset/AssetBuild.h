#pragma once

#include "CoreMinimal.h"
#include "Serialization/Archive.h"
#include "AssetBuild.generated.h"

USTRUCT()
struct WHFRAMEWORK_API FAssetMeshLODLevel
{
	GENERATED_BODY()

	/** Target fraction of the LOD 0 triangle count. */
	UPROPERTY(EditAnywhere, Category = "LOD")
	float TriangleRatio = 0.5f;

	/** Screen-size threshold for this level. */
	UPROPERTY(EditAnywhere, Category = "LOD")
	float ScreenSize = 0.5f;

	bool operator==(const FAssetMeshLODLevel& Other) const = default;

	static void UpgradeLegacy(TArray<FAssetMeshLODLevel>& Levels, TArray<float>& Ratios, TArray<float>& Sizes)
	{
		if (Levels.IsEmpty())
		{
			const int32 Count = FMath::Max(Ratios.Num(), Sizes.Num());
			Levels.Reserve(Count);
			for (int32 Index = 0; Index < Count; ++Index)
			{
				FAssetMeshLODLevel& Level = Levels.AddDefaulted_GetRef();
				Level.TriangleRatio = Ratios.IsValidIndex(Index) ? Ratios[Index] : 0.0f;
				Level.ScreenSize = Sizes.IsValidIndex(Index) ? Sizes[Index] : 0.0f;
			}
		}
		Ratios.Reset();
		Sizes.Reset();
	}
};

USTRUCT()
struct WHFRAMEWORK_API FAssetMeshLODSettings
{
	GENERATED_BODY()

	/** Each entry adds one LOD, starting at LOD 1. Both values decrease as detail decreases. */
	UPROPERTY(EditAnywhere, Category = "LOD", meta = (DisplayName = "LOD Levels"))
	TArray<FAssetMeshLODLevel> Levels;

	void UpgradeLegacyLevels() { FAssetMeshLODLevel::UpgradeLegacy(Levels, TriangleRatios, ScreenSizes); }
	void PostSerialize(const FArchive& Ar) { if (Ar.IsLoading()) UpgradeLegacyLevels(); }

private:
	UPROPERTY()
	TArray<float> TriangleRatios;

	UPROPERTY()
	TArray<float> ScreenSizes;
};

template<>
struct TStructOpsTypeTraits<FAssetMeshLODSettings> : TStructOpsTypeTraitsBase2<FAssetMeshLODSettings>
{
	enum { WithPostSerialize = true };
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetProduct
{
	GENERATED_BODY()

	// Stable source, part or animation identity. Kind identifies the product type.
	UPROPERTY(VisibleAnywhere)
	FGuid Source;

	UPROPERTY(VisibleAnywhere)
	FName Kind;

	UPROPERTY(VisibleAnywhere)
	FSoftObjectPath Asset;

	// Hash of generated packages and sidecars; empty for reused external assets.
	UPROPERTY(VisibleAnywhere)
	FString PackageHash;

	// Authored name recorded with the build for reference display.
	UPROPERTY()
	FName SourceName;

	// A superseded staging package has a verified owner but cannot replace a published product.
	UPROPERTY()
	bool bStagedReplacement = false;
};

USTRUCT()
struct WHFRAMEWORK_API FVoxelAssetBuild
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere)
	FGuid SourceId;

	UPROPERTY(VisibleAnywhere)
	FGuid Id;

	UPROPERTY(VisibleAnywhere)
	FString SourceHash;

	UPROPERTY(VisibleAnywhere)
	TArray<FVoxelAssetProduct> Products;

	// Generated products removed from the active build retain their identity for later reuse.
	UPROPERTY()
	TArray<FVoxelAssetProduct> RetiredProducts;

	// Persistent source files relative to the project directory, including the icon PNG.
	UPROPERTY(VisibleAnywhere)
	TArray<FString> SourceFiles;

	UPROPERTY(VisibleAnywhere)
	TMap<FString, FString> SourceHashes;

	UPROPERTY(VisibleAnywhere)
	TArray<FString> Warnings;

	UPROPERTY(VisibleAnywhere)
	bool bSaved = false;

	bool IsSavedFor(const FGuid& InSourceId) const
	{
		return bSaved && Id.IsValid() && InSourceId.IsValid() && SourceId == InSourceId && !SourceHash.IsEmpty() && !Products.IsEmpty();
	}

	const FVoxelAssetProduct* FindProduct(const FGuid& InSource, FName InKind) const
	{
		return Products.FindByPredicate([&InSource, InKind](const FVoxelAssetProduct& Product)
		{
			return Product.Source == InSource && Product.Kind == InKind;
		});
	}

	FVoxelAssetProduct* FindProduct(const FGuid& InSource, FName InKind)
	{
		return const_cast<FVoxelAssetProduct*>(static_cast<const FVoxelAssetBuild*>(this)->FindProduct(InSource, InKind));
	}
};
