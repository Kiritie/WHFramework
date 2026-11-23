#pragma once

#include "CoreMinimal.h"

class USkeletalMesh;
class UStaticMesh;
class UAnimSequence;
class UMaterial;
class UPhysicsAsset;
class UTexture2D;
class USkeleton;

// These operations update an existing object in place. The caller owns the
// mapping and the transaction across all affected build products.
namespace VoxelStaticMeshPublicationPrivate
{
	bool CopyMesh(UStaticMesh& Target, const UStaticMesh& Source, FString& Error, const TMap<UObject*, UObject*>* References = nullptr);
	bool UpdateMesh(UStaticMesh& Target, const UStaticMesh& BuiltMesh, TFunctionRef<bool(UStaticMesh&, FString&)> Save, FString& OutReport, const TMap<UObject*, UObject*>* References = nullptr);
}

namespace VoxelSkeletalMeshPublicationPrivate
{
	bool Update(USkeletalMesh& Target, USkeletalMesh& Built, TFunctionRef<bool(USkeletalMesh&, FString&)> Save, FString& OutReport, const TMap<UObject*, UObject*>* References = nullptr);
}

namespace VoxelSkeletalPublicationPrivate
{
	bool HasSameReferenceHierarchy(const USkeleton& Target, const USkeletalMesh& SourceMesh);
	bool CopyReferencePose(USkeleton& Target, const USkeletalMesh& SourceMesh, FString& OutError);
	bool CopyAnimation(UAnimSequence& Target, UAnimSequence& Source, FString& OutError, const TMap<UObject*, UObject*>* References = nullptr);
}

namespace VoxelMaterialBuildPrivate
{
	bool CopyMaterial(UMaterial& Target, const UMaterial& Source, FString& OutError);
}

namespace VoxelPhysicsBuildPrivate
{
	bool CopyPhysics(UPhysicsAsset& Target, const UPhysicsAsset& Source, FString& OutError, const TMap<UObject*, UObject*>* References = nullptr);
}

namespace VoxelTextureBuildPrivate
{
	bool CopyIcon(UTexture2D& Target, UTexture2D& Source, FString& OutError);
}
