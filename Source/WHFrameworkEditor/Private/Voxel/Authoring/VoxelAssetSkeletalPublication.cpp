#include "Asset/Creator/AssetCreator.h"
#include "VoxelAssetBuildMeshUpdate.h"
#include "VoxelAssetBuildProductUpdate.h"

#include "Animation/AnimSequence.h"
#include "Animation/AnimData/IAnimationDataController.h"

#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "ReferenceSkeleton.h"
#include "ScopedTransaction.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetPublication.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace VoxelSkeletalPublicationPrivate
{
	bool HasSameReferenceHierarchy(const USkeleton& Target, const USkeletalMesh& SourceMesh)
	{
		const FReferenceSkeleton& Existing = Target.GetReferenceSkeleton();
		const FReferenceSkeleton& Replacement = SourceMesh.GetRefSkeleton();
		if (Existing.GetRawBoneNum() != Replacement.GetRawBoneNum()) return false;
		for (int32 Index = 0; Index < Existing.GetRawBoneNum(); ++Index)
		{
			if (Existing.GetBoneName(Index) != Replacement.GetBoneName(Index) || Existing.GetParentIndex(Index) != Replacement.GetParentIndex(Index))
			{
				return false;
			}
		}
		return true;
	}

	bool CopyReferencePose(USkeleton& Target, const USkeletalMesh& SourceMesh, FString& OutError)
	{
		if (!HasSameReferenceHierarchy(Target, SourceMesh))
		{
			OutError = TEXT("The skeleton hierarchy changed; it requires a hierarchy-aware build commit.");
			return false;
		}
		Target.Modify();
		Target.PreEditChange(nullptr);
		Target.UpdateReferencePoseFromMesh(&SourceMesh);
		Target.ClearCacheData();
		Target.PostEditChange();
		OutError.Reset();
		return true;
	}

	bool CompatibleReferenceSkeletons(const FReferenceSkeleton& A, const FReferenceSkeleton& B)
	{
		if (A.GetRawBoneNum() != B.GetRawBoneNum()) return false;
		for (int32 Index = 0; Index < A.GetRawBoneNum(); ++Index)
		{
			if (A.GetBoneName(Index) != B.GetBoneName(Index) || A.GetParentIndex(Index) != B.GetParentIndex(Index) ||
				!A.GetRefBonePose()[Index].Equals(B.GetRefBonePose()[Index], 0.001)) return false;
		}
		return true;
	}

	bool CompatibleSkeletons(const USkeleton& Target, const USkeleton& Source)
	{
		return CompatibleReferenceSkeletons(Target.GetReferenceSkeleton(), Source.GetReferenceSkeleton());
	}

	bool UpdateSkeleton(USkeleton& Target, const USkeleton& Built, TFunctionRef<bool(USkeleton&, FString&)> Save, FString& OutReport)
	{
		if (!CompatibleSkeletons(Target, Built))
		{
			OutReport = TEXT("The bound skeleton's bone names, order, hierarchy or reference pose differ from the build; existing animation references were preserved.");
			return false;
		}
		for (const FAnimSlotGroup& Group : Built.GetSlotGroups())
		{
			for (FName Slot : Group.SlotNames)
			{
				if (!Target.ContainsSlotName(Slot) || Target.GetSlotGroupName(Slot) != Group.GroupName)
				{
					OutReport = TEXT("The bound skeleton has a missing or differently grouped animation slot: ") + Slot.ToString();
					return false;
				}
			}
		}
		const TArray<FName> OriginalNotifies = Target.AnimationNotifies;
		TArray<FName> UpdatedNotifies = OriginalNotifies;
		for (FName Notify : Built.AnimationNotifies) UpdatedNotifies.AddUnique(Notify);
		if (UpdatedNotifies == OriginalNotifies)
		{
			OutReport = TEXT("The bound skeleton is already compatible: ") + Target.GetPathName();
			return true;
		}
		FScopedTransaction Transaction(NSLOCTEXT("VoxelAssetPublisher", "PublishSkeleton", "Publish voxel skeleton"));
		Target.Modify();
		Target.AnimationNotifies = MoveTemp(UpdatedNotifies);
		Target.PostEditChange();
		if (!Save(Target, OutReport))
		{
			Target.AnimationNotifies = OriginalNotifies;
			Target.PostEditChange();
			Transaction.Cancel();
			OutReport += TEXT(" The original skeleton notify list was restored in memory.");
			return false;
		}
		OutReport = TEXT("Updated skeleton notify names and saved: ") + Target.GetPathName();
		return true;
	}

	bool CopyAnimation(UAnimSequence& Target, UAnimSequence& Source, FString& OutError, const TMap<UObject*, UObject*>* References)
	{
		if (&Target == &Source)
		{
			OutError = TEXT("Animation copying requires separate staged and existing assets.");
			return false;
		}
		USkeleton* Skeleton = Source.GetSkeleton();
		// The non-const accessor may clear and dirty an incompatible preview mesh.
		USkeletalMesh* PreviewMesh = static_cast<const UAnimSequence&>(Source).GetPreviewMesh();
		if (References)
		{
			if (UObject* const* Mapped = References->Find(Skeleton))
			{
				Skeleton = Cast<USkeleton>(*Mapped);
			}
			if (UObject* const* Mapped = References->Find(PreviewMesh))
			{
				PreviewMesh = Cast<USkeletalMesh>(*Mapped);
				if (!PreviewMesh)
				{
					OutError = TEXT("The mapped animation preview mesh has an incompatible class.");
					return false;
				}
			}
		}
		if (!Source.GetDataModel() || !Skeleton)
		{
			OutError = TEXT("The source animation model or mapped skeleton is unavailable.");
			return false;
		}
		Target.Modify();
		Target.SetSkeleton(Skeleton);
		if (!Target.CreateAnimation(&Source))
		{
			OutError = TEXT("Could not copy the animation data model.");
			return false;
		}
		Target.SetPreviewMesh(PreviewMesh, false);
		Target.bEnableRootMotion = Source.bEnableRootMotion;
		Target.bLoop = Source.bLoop;
		Target.RateScale = Source.RateScale;
		Target.Interpolation = Source.Interpolation;
		Target.AuthoredSyncMarkers = Source.AuthoredSyncMarkers;
		// ResetAnimation resets this protected reflected property to the engine default.
		if (FProperty* FrameRate = FindFProperty<FProperty>(UAnimSequence::StaticClass(), TEXT("PlatformTargetFrameRate")))
		{
			FrameRate->CopyCompleteValue_InContainer(&Target, &Source);
		}
		Target.RefreshCacheData();
		Target.PostEditChange();
		OutError.Reset();
		return true;
	}
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSkeletonPublicationUpdateTest, "WHFramework.VoxelAsset.Publication.SkeletonUpdate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAnimationBuildReferenceTest, "WHFramework.VoxelAsset.Build.AnimationReferences", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAnimationBuildReferenceTest::RunTest(const FString& Parameters)
{
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestTrue(TEXT("A skeletal fixture with a skeleton is available"), Mesh && Mesh->GetSkeleton())) return false;
	TStrongObjectPtr<USkeleton> ExistingSkeleton(DuplicateObject<USkeleton>(Mesh->GetSkeleton(), GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeleton::StaticClass())));
	TStrongObjectPtr<USkeletalMesh> ExistingMesh(DuplicateObject<USkeletalMesh>(Mesh, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeletalMesh::StaticClass())));
	if (!TestTrue(TEXT("Independent skeleton and mesh fixtures were duplicated"), ExistingSkeleton.IsValid() && ExistingMesh.IsValid())) return false;
	ExistingMesh->SetSkeleton(ExistingSkeleton.Get());
	FReferenceSkeleton ModifiedReference = ExistingMesh->GetRefSkeleton();
	if (!TestTrue(TEXT("The mesh fixture has a reference bone"), ModifiedReference.GetRawBoneNum() > 0)) return false;
	FTransform ModifiedRoot = ModifiedReference.GetRawRefBonePose()[0];
	ModifiedRoot.AddToTranslation(FVector(0.0, 0.0, 2.0));
	{
		FReferenceSkeletonModifier Modifier(ModifiedReference, ExistingSkeleton.Get());
		Modifier.UpdateRefPoseTransform(0, ModifiedRoot);
	}
	ExistingMesh->SetRefSkeleton(ModifiedReference);
	const FGuid SkeletonGuid = ExistingSkeleton->GetGuid();
	FString Error;
	TestTrue(TEXT("The existing skeleton can adopt a changed reference pose"), VoxelSkeletalPublicationPrivate::CopyReferencePose(*ExistingSkeleton.Get(), *ExistingMesh.Get(), Error));
	TestTrue(TEXT("The skeleton reference pose is updated"), ExistingSkeleton->GetReferenceSkeleton().GetRawRefBonePose()[0].Equals(ModifiedRoot));
	TestEqual(TEXT("A pose-only update retains skeleton identity"), ExistingSkeleton->GetGuid(), SkeletonGuid);
	const int32 PreviousBoneCount = ExistingSkeleton->GetReferenceSkeleton().GetRawBoneNum();
	{
		FReferenceSkeletonModifier Modifier(ModifiedReference, ExistingSkeleton.Get());
		Modifier.Add(FMeshBoneInfo(TEXT("VoxelAdditionalBone"), TEXT("VoxelAdditionalBone"), 0), FTransform::Identity);
	}
	ExistingMesh->SetRefSkeleton(ModifiedReference);
	TestFalse(TEXT("A topology change is not treated as a pose-only update"), VoxelSkeletalPublicationPrivate::CopyReferencePose(*ExistingSkeleton.Get(), *ExistingMesh.Get(), Error));
	TestEqual(TEXT("Rejecting a topology change leaves the skeleton unchanged"), ExistingSkeleton->GetReferenceSkeleton().GetRawBoneNum(), PreviousBoneCount);
	ExistingMesh->SetRefSkeleton(Mesh->GetRefSkeleton());
	TStrongObjectPtr<UAnimSequence> Source(NewObject<UAnimSequence>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UAnimSequence> Target(NewObject<UAnimSequence>(GetTransientPackage(), NAME_None, RF_Transient));
	Source->SetSkeleton(Mesh->GetSkeleton());
	Source->GetController().InitializeModel();
	Source->SetPreviewMesh(Mesh, false);
	if (!TestTrue(TEXT("The staged animation has data"), Source->CreateAnimation(Mesh))) return false;
	TestFalse(TEXT("Copying an animation onto itself is rejected"), VoxelSkeletalPublicationPrivate::CopyAnimation(*Source.Get(), *Source.Get(), Error));
	TMap<UObject*, UObject*> References;
	References.Add(Mesh->GetSkeleton(), ExistingSkeleton.Get());
	References.Add(Mesh, ExistingSkeleton.Get());
	TestFalse(TEXT("An incompatible preview mapping is rejected"), VoxelSkeletalPublicationPrivate::CopyAnimation(*Target.Get(), *Source.Get(), Error, &References));
	TestNull(TEXT("The rejected mapping does not change the target skeleton"), Target->GetSkeleton());
	Target->SetSkeleton(ExistingSkeleton.Get());
	Target->GetController().InitializeModel();
	References[Mesh] = ExistingMesh.Get();
	TestTrue(TEXT("Animation data can be copied with mapped dependencies"), VoxelSkeletalPublicationPrivate::CopyAnimation(*Target.Get(), *Source.Get(), Error, &References));
	TestEqual(TEXT("Animation uses the existing skeleton"), Target->GetSkeleton(), ExistingSkeleton.Get());
	TestEqual(TEXT("Animation uses the existing preview mesh"), Target->GetPreviewMesh(), ExistingMesh.Get());
	TStrongObjectPtr<UAnimSequence> NewAnimation(DuplicateObject<UAnimSequence>(Source.Get(), GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UAnimSequence::StaticClass())));
	if (!TestTrue(TEXT("A new animation fixture exists"), NewAnimation.IsValid())) return false;
	TestTrue(TEXT("A new animation can bind to existing dependencies"), FVoxelAssetBuildProductUpdate::RebindNew(TEXT("Animation"), *NewAnimation.Get(), References, Error));
	TestEqual(TEXT("The new animation keeps the existing skeleton"), NewAnimation->GetSkeleton(), ExistingSkeleton.Get());

	return true;
}

bool FVoxelSkeletonPublicationUpdateTest::RunTest(const FString& Parameters)
{
	USkeleton* Template = LoadObject<USkeleton>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube_Skeleton.SkeletalCube_Skeleton"));
	if (!TestNotNull(TEXT("Engine skeleton is available"), Template)) return false;
	TStrongObjectPtr<USkeleton> Target(DuplicateObject<USkeleton>(Template, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeleton::StaticClass())));
	TStrongObjectPtr<USkeleton> Built(DuplicateObject<USkeleton>(Template, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeleton::StaticClass())));
	if (!TestTrue(TEXT("Independent skeleton fixtures were duplicated"), Target.IsValid() && Built.IsValid())) return false;
	TStrongObjectPtr<UAnimSequence> Referencer(NewObject<UAnimSequence>(GetTransientPackage(), NAME_None, RF_Transient));
	Referencer->SetSkeleton(Target.Get());
	const FName Added(*(TEXT("VoxelTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	Built->AddNewAnimationNotify(Added);
	FString Error;
	int32 Saves = 0;
	auto Save = [&Saves](USkeleton&, FString&) { ++Saves; return true; };
	if (!TestTrue(TEXT("Bound skeleton update succeeds"), VoxelSkeletalPublicationPrivate::UpdateSkeleton(*Target.Get(), *Built.Get(), Save, Error))) return false;
	TestTrue(TEXT("The new notify is present"), Target->AnimationNotifies.Contains(Added));
	TestEqual(TEXT("Animation still references the same skeleton object"), Referencer->GetSkeleton(), Target.Get());
	TestTrue(TEXT("Repeated skeleton update succeeds"), VoxelSkeletalPublicationPrivate::UpdateSkeleton(*Target.Get(), *Built.Get(), Save, Error));
	TestEqual(TEXT("An unchanged update does not save again"), Saves, 1);
	const FName FailureNotify(*(TEXT("VoxelFailure_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	Built->AddNewAnimationNotify(FailureNotify);
	auto FailSave = [](USkeleton&, FString& OutError) { OutError = TEXT("Injected save failure"); return false; };
	TestFalse(TEXT("An injected save error is reported"), VoxelSkeletalPublicationPrivate::UpdateSkeleton(*Target.Get(), *Built.Get(), FailSave, Error));
	TestTrue(TEXT("Existing notify survives failure"), Target->AnimationNotifies.Contains(Added));
	TestFalse(TEXT("The failed new notify was rolled back"), Target->AnimationNotifies.Contains(FailureNotify));
	TestEqual(TEXT("Animation still references the same skeleton after rollback"), Referencer->GetSkeleton(), Target.Get());
	return true;
}
#endif
