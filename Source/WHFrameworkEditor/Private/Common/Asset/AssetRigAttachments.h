#pragma once

#include "CoreMinimal.h"

struct FCharacterSourceData;
struct FTransactionContext;
class FTransactionObjectEvent;
struct FAnimationAuthoringClip;
struct FVoxelAssetPose;
struct FVoxelAssetSocket;
class UPhysicsAsset;
class USkeletalMesh;
class UIKRigDefinition;

namespace AssetRigAttachments
{
	bool CommitSocketEdit(UObject& Source, const FVoxelAssetSocket& Edited, const FText& Label);
	bool MatchUndoContext(const UObject* Source, const FTransactionContext& Context,
		const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjects, bool& bOutSocketEdit);
	bool Validate(const FCharacterSourceData& Data, FString& Error);
	void PreserveForReimport(const FCharacterSourceData& Previous, FCharacterSourceData& Data, TArray<FString>& Warnings);
	void ReadMeshSockets(const USkeletalMesh& Mesh, FCharacterSourceData& Data);
	void ReadCollision(const UPhysicsAsset& Physics, FCharacterSourceData& Data);
	bool ApplyMeshSockets(const FCharacterSourceData& Data, USkeletalMesh& Mesh, FString& Error);
	bool ApplyCollision(const FCharacterSourceData& Data, USkeletalMesh& Mesh, UPhysicsAsset& Physics, FString& Error);
	bool ConfigureRuntimeIK(const FCharacterSourceData& Data, USkeletalMesh& Mesh, UIKRigDefinition& Rig, FString& Error);
	bool CapturePose(const FCharacterSourceData& Data, const FAnimationAuthoringClip* Clip, double Frame, FVoxelAssetPose& Pose, FString& Error);
}
