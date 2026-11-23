#include "VoxelAssetBuildProductUpdate.h"

#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Materials/Material.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Rig/IKRigDefinition.h"
#include "Retargeter/IKRetargeter.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "UObject/UObjectHash.h"
#include "VoxelAssetBuildMeshUpdate.h"

bool FVoxelAssetBuildProductUpdate::Supports(FName Kind)
{
	return Kind == TEXT("StaticMesh") || Kind == TEXT("CombinedStaticMesh") || Kind == TEXT("PartMesh") ||
		Kind == TEXT("SkeletalMesh") || Kind == TEXT("Material") || Kind == TEXT("PhysicsAsset") ||
		Kind == TEXT("Animation") || Kind == TEXT("Icon") || Kind == TEXT("IKRig") || Kind == TEXT("Retargeter");
}

bool FVoxelAssetBuildProductUpdate::Apply(FName Kind, UObject& Existing, UObject& Staged, const TMap<UObject*, UObject*>& References, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || &Existing == &Staged || Existing.GetClass() != Staged.GetClass() || !Supports(Kind))
	{
		OutError = TEXT("The build product type, identity or update thread is invalid.");
		return false;
	}
	if (Kind == TEXT("StaticMesh") || Kind == TEXT("CombinedStaticMesh") || Kind == TEXT("PartMesh"))
	{
		if (UStaticMesh* Target = Cast<UStaticMesh>(&Existing))
		{
			return VoxelStaticMeshPublicationPrivate::CopyMesh(*Target, *CastChecked<UStaticMesh>(&Staged), OutError, &References);
		}
	}
	else if (Kind == TEXT("SkeletalMesh"))
	{
		if (USkeletalMesh* Target = Cast<USkeletalMesh>(&Existing))
		{
			return VoxelSkeletalMeshPublicationPrivate::Update(*Target, *CastChecked<USkeletalMesh>(&Staged),
				[](USkeletalMesh&, FString&) { return true; }, OutError, &References);
		}
	}
	else if (Kind == TEXT("Material"))
	{
		if (UMaterial* Target = Cast<UMaterial>(&Existing)) return VoxelMaterialBuildPrivate::CopyMaterial(*Target, *CastChecked<UMaterial>(&Staged), OutError);
	}
	else if (Kind == TEXT("PhysicsAsset"))
	{
		if (UPhysicsAsset* Target = Cast<UPhysicsAsset>(&Existing)) return VoxelPhysicsBuildPrivate::CopyPhysics(*Target, *CastChecked<UPhysicsAsset>(&Staged), OutError, &References);
	}
	else if (Kind == TEXT("Animation"))
	{
		if (UAnimSequence* Target = Cast<UAnimSequence>(&Existing)) return VoxelSkeletalPublicationPrivate::CopyAnimation(*Target, *CastChecked<UAnimSequence>(&Staged), OutError, &References);
	}
	else if (Kind == TEXT("Icon"))
	{
		if (UTexture2D* Target = Cast<UTexture2D>(&Existing)) return VoxelTextureBuildPrivate::CopyIcon(*Target, *CastChecked<UTexture2D>(&Staged), OutError);
	}
	else if ((Kind == TEXT("IKRig") && Existing.IsA<UIKRigDefinition>()) || (Kind == TEXT("Retargeter") && Existing.IsA<UIKRetargeter>()))
	{
		Existing.Modify();
		Existing.PreEditChange(nullptr);
		UEngine::CopyPropertiesForUnrelatedObjects(&Staged, &Existing);
		TArray<UObject*> Objects;
		GetObjectsWithOuter(&Existing, Objects, EGetObjectsFlags::IncludeNestedObjects);
		Objects.Add(&Existing);
		for (UObject* Object : Objects)
		{
			FArchiveReplaceObjectRef<UObject> Replace(Object, References, EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
		}
		Existing.PostEditChange();
		return true;
	}
	OutError = TEXT("The product kind does not match the asset class.");
	return false;
}

bool FVoxelAssetBuildProductUpdate::ApplySkeletonPose(USkeleton& Existing, USkeleton& Staged, const USkeletalMesh& StagedMesh, FString& OutError)
{
	if (!IsInGameThread() || &Existing == &Staged || StagedMesh.GetSkeleton() != &Staged)
	{
		OutError = TEXT("The staged mesh and skeleton do not form a valid build product pair.");
		return false;
	}
	if (!VoxelSkeletalPublicationPrivate::HasSameReferenceHierarchy(Existing, StagedMesh))
	{
		Existing.Modify();
		Existing.PreEditChange(nullptr);
		if (!Existing.RecreateBoneTree(const_cast<USkeletalMesh*>(&StagedMesh)))
		{
			OutError = TEXT("The updated skeleton hierarchy could not be created.");
			return false;
		}
		Existing.UpdateReferencePoseFromMesh(&StagedMesh);
		Existing.PostEditChange();
		OutError.Reset();
		return true;
	}
	return VoxelSkeletalPublicationPrivate::CopyReferencePose(Existing, StagedMesh, OutError);
}

bool FVoxelAssetBuildProductUpdate::RebindNew(FName Kind, UObject& Staged, const TMap<UObject*, UObject*>& References, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || References.Contains(&Staged))
	{
		OutError = TEXT("Only a new staged product can have its dependencies rebound on the game thread.");
		return false;
	}
	auto Resolve = [&References, &OutError](UObject* Object, UClass* Expected) -> UObject*
	{
		if (UObject* const* Replacement = References.Find(Object))
		{
			if (!*Replacement || !(*Replacement)->IsA(Expected))
			{
				OutError = TEXT("A staged product dependency has an incompatible replacement.");
				return nullptr;
			}
			return *Replacement;
		}
		return Object;
	};
	if ((Kind == TEXT("IKRig") && Staged.IsA<UIKRigDefinition>()) || (Kind == TEXT("Retargeter") && Staged.IsA<UIKRetargeter>()))
	{
		Staged.Modify();
		TArray<UObject*> Objects;
		GetObjectsWithOuter(&Staged, Objects, EGetObjectsFlags::IncludeNestedObjects);
		Objects.Add(&Staged);
		for (UObject* Object : Objects)
		{
			FArchiveReplaceObjectRef<UObject> Replace(Object, References, EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
		}
		Staged.PostEditChange();
		return true;
	}
	if (Kind == TEXT("StaticMesh") || Kind == TEXT("CombinedStaticMesh") || Kind == TEXT("PartMesh"))
	{
		UStaticMesh* Mesh = Cast<UStaticMesh>(&Staged);
		if (!Mesh) { OutError = TEXT("Static mesh product class mismatch."); return false; }
		TArray<FStaticMaterial> Materials = Mesh->GetStaticMaterials();
		for (FStaticMaterial& Material : Materials)
		{
			UMaterialInterface* Original = Material.MaterialInterface.Get();
			Material.MaterialInterface = Cast<UMaterialInterface>(Resolve(Original, UMaterialInterface::StaticClass()));
			if (!OutError.IsEmpty()) return false;
		}
		Mesh->Modify();
		Mesh->SetStaticMaterials(Materials);
		Mesh->PostEditChange();
		return true;
	}
	if (Kind == TEXT("SkeletalMesh"))
	{
		USkeletalMesh* Mesh = Cast<USkeletalMesh>(&Staged);
		if (!Mesh) { OutError = TEXT("Skeletal mesh product class mismatch."); return false; }
		USkeleton* Skeleton = Cast<USkeleton>(Resolve(Mesh->GetSkeleton(), USkeleton::StaticClass()));
		UPhysicsAsset* Physics = Cast<UPhysicsAsset>(Resolve(Mesh->GetPhysicsAsset(), UPhysicsAsset::StaticClass()));
		TArray<FSkeletalMaterial> Materials = Mesh->GetMaterials();
		for (FSkeletalMaterial& Material : Materials)
		{
			Material.MaterialInterface = Cast<UMaterialInterface>(Resolve(Material.MaterialInterface.Get(), UMaterialInterface::StaticClass()));
		}
		if (!OutError.IsEmpty() || !Skeleton) { if (OutError.IsEmpty()) OutError = TEXT("A skeletal mesh requires a skeleton."); return false; }
		Mesh->Modify();
		Mesh->PreEditChange(nullptr);
		Mesh->SetSkeleton(Skeleton);
		Mesh->SetPhysicsAsset(Physics);
		Mesh->SetMaterials(Materials);
		Mesh->PostEditChange();
		return true;
	}
	if (Kind == TEXT("PhysicsAsset"))
	{
		UPhysicsAsset* Physics = Cast<UPhysicsAsset>(&Staged);
		if (!Physics) { OutError = TEXT("Physics asset product class mismatch."); return false; }
		USkeletalMesh* Preview = Cast<USkeletalMesh>(Resolve(Physics->GetPreviewMesh(), USkeletalMesh::StaticClass()));
		if (!OutError.IsEmpty()) return false;
		Physics->Modify();
		Physics->SetPreviewMesh(Preview, false);
		Physics->PostEditChange();
		return true;
	}
	if (Kind == TEXT("Animation"))
	{
		UAnimSequence* Animation = Cast<UAnimSequence>(&Staged);
		if (!Animation)
		{
			OutError = TEXT("Animation product class mismatch.");
			return false;
		}
		USkeleton* Skeleton = Cast<USkeleton>(Resolve(Animation->GetSkeleton(), USkeleton::StaticClass()));
		USkeletalMesh* Preview = Cast<USkeletalMesh>(Resolve(static_cast<const UAnimationAsset*>(Animation)->GetPreviewMesh(), USkeletalMesh::StaticClass()));
		if (!OutError.IsEmpty() || !Skeleton) { if (OutError.IsEmpty()) OutError = TEXT("An animation requires a skeleton."); return false; }
		Animation->Modify();
		Animation->SetSkeleton(Skeleton);
		Animation->SetPreviewMesh(Preview, false);
		Animation->PostEditChange();
		return true;
	}
	if ((Kind == TEXT("Material") && Staged.IsA<UMaterial>()) || (Kind == TEXT("Icon") && Staged.IsA<UTexture2D>()) || (Kind == TEXT("Skeleton") && Staged.IsA<USkeleton>())) return true;
	OutError = TEXT("The new build product kind or class is unsupported.");
	return false;
}
