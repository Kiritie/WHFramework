#pragma once

#include "CoreMinimal.h"

class UAnimSequence;
class USkeletalMesh;
class USkeleton;
class UStaticMesh;
struct FAnimationAuthoringClip;
struct FAnimationAuthoringBone;
struct FCharacterSourceData;
struct FMeshDescription;
struct FSkeletalMaterial;
struct FStaticMaterial;

namespace AssetMeshSourceGeometry
{
	bool ReadMesh(USkeletalMesh& Mesh, FCharacterSourceData& Out, FString& Error);
	bool ReadMesh(UStaticMesh& Mesh, TConstArrayView<int32> MaterialSlots, FName MeshName, const FString& SourceKey,
		FCharacterSourceData& Out, FString& Error);
	void GetAuthoringBones(const FCharacterSourceData& Data, TArray<FAnimationAuthoringBone>& Bones);
	bool IsPartVisible(const FCharacterSourceData& Data, int32 Part, int32 SoloPart = INDEX_NONE);
	bool IsPartLocked(const FCharacterSourceData& Data, int32 Part);
	bool Validate(const FCharacterSourceData& Data, FString& Error);
	bool WriteMesh(const FCharacterSourceData& Data, const TArray<FSkeletalMaterial>& Materials, USkeletalMesh& Mesh,
		USkeleton& Skeleton, FString& Error, bool bVisiblePartsOnly = false, const TMap<FIntPoint, int32>* PreviewSlots = nullptr);
	bool WriteStaticMeshDescription(const FCharacterSourceData& Data, const TArray<FStaticMaterial>& Materials, FMeshDescription& Description,
		FString& Error, bool bVisiblePartsOnly = false, int32 SoloPart = INDEX_NONE);
	bool WriteMesh(const FCharacterSourceData& Data, const TArray<FStaticMaterial>& Materials, UStaticMesh& Mesh,
		FString& Error, bool bVisiblePartsOnly = false, int32 SoloPart = INDEX_NONE);
	bool WriteAnimation(const FCharacterSourceData& Data, const FAnimationAuthoringClip& Clip, USkeletalMesh& Mesh, UAnimSequence& Sequence, FString& Error);
}
