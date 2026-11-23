#include "VoxelAssetSkeletonSnapshot.h"

#include "Animation/AnimationAsset.h"
#include "Animation/Skeleton.h"
#include "Animation/SkeletonRemappingRegistry.h"
#include "AssetCompilingManager.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectIterator.h"

bool FVoxelAssetSkeletonSnapshot::Capture(USkeleton& Skeleton, FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || Target.IsValid())
	{
		OutError = TEXT("A skeleton snapshot can only be captured once on the game thread.");
		return false;
	}
	TArray<UObject*> Roots;
	Roots.Add(&Skeleton);
	TArray<UAnimationAsset*> Animations;
	for (TObjectIterator<UAnimationAsset> It; It; ++It)
	{
		if (It->GetSkeleton() == &Skeleton && !It->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
		{
			Animations.AddUnique(*It);
		}
	}
	// ReplaceSkeleton can also touch animations referenced by a loaded asset.
	for (int32 Index = 0; Index < Animations.Num(); ++Index)
	{
		TArray<UAnimationAsset*> Referenced;
		Animations[Index]->GetAllAnimationSequencesReferred(Referenced, false);
		for (UAnimationAsset* Animation : Referenced)
		{
			if (Animation) Animations.AddUnique(Animation);
		}
	}
	for (UAnimationAsset* Animation : Animations) Roots.AddUnique(Animation);
	FAssetCompilingManager::Get().FinishCompilationForObjects(Roots);
	TArray<UObject*> AllObjects = Roots;
	for (UObject* Root : Roots)
	{
		TArray<UObject*> Children;
		GetObjectsWithOuter(Root, Children, true);
		for (UObject* Child : Children)
		{
			if (Child && !Child->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)) AllObjects.AddUnique(Child);
		}
	}
	TArray<TUniquePtr<FObjectState>> Captured;
	for (UObject* Object : AllObjects)
	{
		TUniquePtr<FObjectState> State = MakeUnique<FObjectState>();
		State->Object.Reset(Object);
		FObjectWriter Writer(Object, State->Bytes, false, false, false);
		if (Writer.IsError())
		{
			OutError = TEXT("Cannot snapshot an object affected by skeleton changes: ") + Object->GetPathName();
			return false;
		}
		Captured.Add(MoveTemp(State));
	}
	Target.Reset(&Skeleton);
	Objects = MoveTemp(Captured);
	return true;
}

bool FVoxelAssetSkeletonSnapshot::Restore(FString& OutError)
{
	OutError.Reset();
	if (!IsInGameThread() || !Target.IsValid() || Objects.IsEmpty())
	{
		OutError = TEXT("A captured skeleton snapshot is required on the game thread.");
		return false;
	}
	TArray<UObject*> Affected;
	for (const TUniquePtr<FObjectState>& State : Objects)
	{
		if (State->Object.IsValid()) Affected.Add(State->Object.Get());
	}
	FAssetCompilingManager::Get().FinishCompilationForObjects(Affected);
	for (const TUniquePtr<FObjectState>& State : Objects)
	{
		if (!State->Object.IsValid())
		{
			OutError = TEXT("An object required for skeleton rollback is unavailable.");
			return false;
		}
		FObjectReader Reader(State->Object.Get(), State->Bytes);
		if (Reader.IsError())
		{
			OutError = TEXT("Cannot restore an object affected by skeleton changes: ") + State->Object->GetPathName();
			return false;
		}
	}
	Target->ClearCacheData();
	UE::Anim::FSkeletonRemappingRegistry::Get().RefreshMappings(Target.Get());
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimSequence.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/AutomationTest.h"
#include "ReferenceSkeleton.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetSkeletonSnapshotTest, "WHFramework.VoxelAsset.Build.SkeletonSnapshot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetSkeletonSnapshotTest::RunTest(const FString& Parameters)
{
	USkeletalMesh* Template = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestTrue(TEXT("A skeletal fixture is available"), Template && Template->GetSkeleton() && Template->GetRefSkeleton().GetRawBoneNum() > 0)) return false;
	TStrongObjectPtr<USkeleton> Skeleton(DuplicateObject<USkeleton>(Template->GetSkeleton(), GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeleton::StaticClass())));
	TStrongObjectPtr<USkeletalMesh> Mesh(DuplicateObject<USkeletalMesh>(Template, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeletalMesh::StaticClass())));
	if (!TestTrue(TEXT("The skeletal fixtures can be duplicated"), Skeleton.IsValid() && Mesh.IsValid())) return false;
	FReferenceSkeleton Reference = Mesh->GetRefSkeleton();
	const int32 OriginalBoneCount = Reference.GetRawBoneNum();
	Mesh->SetSkeleton(Skeleton.Get());
	TStrongObjectPtr<UAnimSequence> Animation(NewObject<UAnimSequence>(GetTransientPackage()));
	Animation->SetSkeleton(Skeleton.Get());
	Animation->GetController().InitializeModel();
	if (!TestTrue(TEXT("An animation can be created for the skeleton"), Animation->CreateAnimation(Mesh.Get()))) return false;
	const FGuid OriginalGuid = Skeleton->GetGuid();
	const FGuid OriginalAnimationGuid = Animation->GetSkeletonGuid();
	FVoxelAssetSkeletonSnapshot Snapshot;
	FString Error;
	if (!TestTrue(TEXT("The skeleton can be snapshotted"), Snapshot.Capture(*Skeleton.Get(), Error))) return false;
	{
		FReferenceSkeletonModifier Modifier(Reference, Skeleton.Get());
		Modifier.Add(FMeshBoneInfo(TEXT("VoxelTestNewBone"), TEXT("VoxelTestNewBone"), 0), FTransform::Identity);
	}
	Mesh->SetRefSkeleton(Reference);
	if (!TestTrue(TEXT("The hierarchy can be rebuilt"), Skeleton->RecreateBoneTree(Mesh.Get()))) return false;
	TestEqual(TEXT("The rebuild includes the new bone"), Skeleton->GetReferenceSkeleton().GetRawBoneNum(), OriginalBoneCount + 1);
	if (!TestTrue(TEXT("The snapshot can restore the original hierarchy"), Snapshot.Restore(Error))) return false;
	TestEqual(TEXT("The original bone count is restored"), Skeleton->GetReferenceSkeleton().GetRawBoneNum(), OriginalBoneCount);
	TestEqual(TEXT("The original skeleton GUID is restored"), Skeleton->GetGuid(), OriginalGuid);
	TestEqual(TEXT("The animation skeleton GUID is restored"), Animation->GetSkeletonGuid(), OriginalAnimationGuid);
	TestTrue(TEXT("The animation retains its skeleton"), Animation->GetSkeleton() == Skeleton.Get());
	return true;
}
#endif
