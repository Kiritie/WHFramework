#pragma once

#include "CoreMinimal.h"

struct FCharacterSourceData;
struct FAnimationAuthoringClip;
struct FVoxelAssetPose;
class UPhysicsAsset;
class USkeletalMesh;
class UIKRigDefinition;

namespace AssetRigAttachments
{
	bool Validate(const FCharacterSourceData& Data, FString& Error);
	void PreserveForReimport(const FCharacterSourceData& Previous, FCharacterSourceData& Data, TArray<FString>& Warnings);
	void ReadMeshSockets(const USkeletalMesh& Mesh, FCharacterSourceData& Data);
	void ReadCollision(const UPhysicsAsset& Physics, FCharacterSourceData& Data);
	bool ApplyMeshSockets(const FCharacterSourceData& Data, USkeletalMesh& Mesh, FString& Error);
	bool ApplyCollision(const FCharacterSourceData& Data, USkeletalMesh& Mesh, UPhysicsAsset& Physics, FString& Error);
	bool ConfigureRuntimeIK(const FCharacterSourceData& Data, USkeletalMesh& Mesh, UIKRigDefinition& Rig, FString& Error);
	bool CapturePose(const FCharacterSourceData& Data, const FAnimationAuthoringClip* Clip, double Frame, FVoxelAssetPose& Pose, FString& Error);
}
