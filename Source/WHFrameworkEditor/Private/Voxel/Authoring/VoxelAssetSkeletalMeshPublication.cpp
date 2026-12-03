#include "Asset/Creator/AssetCreator.h"
#include "VoxelAssetBuildMeshUpdate.h"

#include "Animation/Skeleton.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Materials/MaterialInterface.h"
#include "MeshDescription.h"
#include "Misc/AutomationTest.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "ReferenceSkeleton.h"
#include "Rendering/SkeletalMeshModel.h"
#include "ScopedTransaction.h"
#include "UObject/StrongObjectPtr.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace VoxelSkeletalMeshPublicationPrivate
{
	struct FSnapshot
	{
		struct FLOD
		{
			TUniquePtr<FSkeletalMeshLODModel> Model;
			TOptional<FMeshDescription> Description;
			FSkeletalMeshLODInfo Info;
		};

		TArray<FLOD> LODs;
		TArray<FInlineReductionCacheData> ReductionCache;
		TArray<FSkeletalMaterial> Materials;
		FReferenceSkeleton ReferenceSkeleton;
		TArray<TObjectPtr<USkeletalMeshSocket>> Sockets;
		USkeleton* Skeleton = nullptr;
		UPhysicsAsset* Physics = nullptr;
		FBoxSphereBounds Bounds;
		bool bVertexColors = false;
		FGuid VertexColorGuid;
	};

	bool Capture(USkeletalMesh& Mesh, FSnapshot& Out, FString& Error)
	{
		FSkeletalMeshModel* Model = Mesh.GetImportedModel();
		if (!Model || !Mesh.GetSkeleton() || Mesh.GetLODNum() == 0 || Model->LODModels.Num() != Mesh.GetLODNum() || !Mesh.GetLODInfo(0) ||
			!Mesh.GetMorphTargets().IsEmpty() || !Mesh.GetMeshClothingAssets().IsEmpty() || !Mesh.GetSkinWeightProfiles().IsEmpty() ||
			Mesh.GetLODInfo(0)->bHasBeenSimplified || !Mesh.HasMeshDescription(0))
		{
			Error = TEXT("Skeletal mesh update requires a skeleton and an unsimplified editable base LOD without morph targets, clothing or alternate skin weights.");
			return false;
		}
		for (int32 Index = 0; Index < Mesh.GetLODNum(); ++Index)
		{
			const FSkeletalMeshLODInfo* Info = Mesh.GetLODInfo(Index);
			if (!Info || (Index > 0 && (!Info->bHasBeenSimplified || Info->ReductionSettings.BaseLOD != 0 || !Info->SourceImportFilename.IsEmpty())))
			{
				Error = FString::Printf(TEXT("Skeletal mesh update cannot replace independently authored LOD %d."), Index);
				return false;
			}
			FSnapshot::FLOD& LOD = Out.LODs.AddDefaulted_GetRef();
			LOD.Model.Reset(FSkeletalMeshLODModel::CreateCopy(&Model->LODModels[Index]));
			if (!LOD.Model)
			{
				Error = FString::Printf(TEXT("Could not capture skeletal LOD %d."), Index);
				return false;
			}
			if (Mesh.HasMeshDescription(Index) && !Mesh.CloneMeshDescription(Index, LOD.Description.Emplace()))
			{
				Error = FString::Printf(TEXT("Could not capture the mesh description for skeletal LOD %d."), Index);
				return false;
			}
			LOD.Info = *Info;
		}
		Out.ReductionCache = Model->InlineReductionCacheDatas;
		Out.Materials = Mesh.GetMaterials();
		Out.ReferenceSkeleton = Mesh.GetRefSkeleton();
		Out.Sockets = Mesh.GetMeshOnlySocketList();
		Out.Skeleton = Mesh.GetSkeleton();
		Out.Physics = Mesh.GetPhysicsAsset();
		Out.Bounds = Mesh.GetImportedBounds();
		Out.bVertexColors = Mesh.GetHasVertexColors();
		Out.VertexColorGuid = Mesh.GetVertexColorGuid();
		return true;
	}

	bool Apply(USkeletalMesh& Target, const FSnapshot& Snapshot, FString& Error)
	{
		TArray<TUniquePtr<FSkeletalMeshLODModel>> Models;
		Models.Reserve(Snapshot.LODs.Num());
		for (const FSnapshot::FLOD& LOD : Snapshot.LODs)
		{
			TUniquePtr<FSkeletalMeshLODModel>& Model = Models.Emplace_GetRef(FSkeletalMeshLODModel::CreateCopy(LOD.Model.Get()));
			if (!Model)
			{
				Error = TEXT("Could not copy the skeletal mesh LOD.");
				return false;
			}
		}
		TArray<TObjectPtr<USkeletalMeshSocket>> Sockets;
		for (USkeletalMeshSocket* Socket : Snapshot.Sockets)
		{
			if (!Socket) continue;
			if (Socket->GetOuter() == &Target) Sockets.Add(Socket);
			else
			{
				USkeletalMeshSocket* Copy = DuplicateObject<USkeletalMeshSocket>(Socket, &Target, MakeUniqueObjectName(&Target, USkeletalMeshSocket::StaticClass()));
				if (!Copy)
				{
					Error = TEXT("Could not copy a skeletal socket.");
					return false;
				}
				Sockets.Add(Copy);
			}
		}
		Target.Modify();
		Target.PreEditChange(nullptr);
		FSkeletalMeshModel* Imported = Target.GetImportedModel();
		Imported->LODModels.Empty();
		for (TUniquePtr<FSkeletalMeshLODModel>& Model : Models)
		{
			Imported->LODModels.Add(Model.Release());
		}
		while (Target.GetLODNum() > Snapshot.LODs.Num())
		{
			Target.RemoveSourceModel(Target.GetLODNum() - 1);
		}
		for (int32 Index = 0; Index < Snapshot.LODs.Num(); ++Index)
		{
			const FSnapshot::FLOD& LOD = Snapshot.LODs[Index];
			if (FSkeletalMeshLODInfo* Info = Target.GetLODInfo(Index))
			{
				*Info = LOD.Info;
			}
			else
			{
				Target.AddLODInfo(LOD.Info);
			}
			if (LOD.Description.IsSet())
			{
				FMeshDescription Description(LOD.Description.GetValue());
				if (!Target.CreateMeshDescription(Index, MoveTemp(Description)) || !Target.CommitMeshDescription(Index))
				{
					Target.PostEditChange();
					Error = FString::Printf(TEXT("Could not commit the mesh description for skeletal LOD %d."), Index);
					return false;
				}
			}
			else if (Target.HasMeshDescription(Index))
			{
				Target.ClearMeshDescriptionAndBulkData(Index);
			}
		}
		Imported->InlineReductionCacheDatas = Snapshot.ReductionCache;
		Imported->GenerateNewGUID();
		Target.SetMaterials(Snapshot.Materials);
		Target.SetSkeleton(Snapshot.Skeleton);
		Target.SetRefSkeleton(Snapshot.ReferenceSkeleton);
		// UE only recomputes these matrices when their count differs from the
		// reference bone count; a changed pose can retain the same bone count.
		Target.GetRefBasesInvMatrix().Reset();
		Target.CalculateInvRefMatrices();
		Target.GetMeshOnlySocketList() = MoveTemp(Sockets);
		Target.SetPhysicsAsset(Snapshot.Physics);
		Target.SetImportedBounds(Snapshot.Bounds);
		Target.SetHasVertexColors(Snapshot.bVertexColors);
		Target.SetVertexColorGuid(Snapshot.VertexColorGuid);
		Target.PostEditChange();
		return true;
	}

	bool Update(USkeletalMesh& Target, USkeletalMesh& Built, TFunctionRef<bool(USkeletalMesh&, FString&)> Save, FString& OutReport, const TMap<UObject*, UObject*>* References)
	{
		if (&Target == &Built)
		{
			OutReport = TEXT("Skeletal mesh copying requires separate staged and existing assets.");
			return false;
		}
		FSnapshot Original;
		FSnapshot Replacement;
		if (!Capture(Target, Original, OutReport) || !Capture(Built, Replacement, OutReport)) return false;
		if (References)
		{
			if (UObject* const* Entry = References->Find(Replacement.Skeleton))
			{
				Replacement.Skeleton = Cast<USkeleton>(*Entry);
				if (!Replacement.Skeleton)
				{
					OutReport = TEXT("A mapped skeletal mesh skeleton is missing or has an incompatible class.");
					return false;
				}
			}
			for (FSkeletalMaterial& Material : Replacement.Materials)
			{
				if (UObject* const* Entry = References->Find(Material.MaterialInterface.Get()))
				{
					UMaterialInterface* Mapped = Cast<UMaterialInterface>(*Entry);
					if (!Mapped)
					{
						OutReport = TEXT("A mapped skeletal mesh material is missing or has an incompatible class.");
						return false;
					}
					Material.MaterialInterface = Mapped;
				}
			}
			if (UObject* const* Entry = References->Find(Replacement.Physics))
			{
				Replacement.Physics = Cast<UPhysicsAsset>(*Entry);
				if (!Replacement.Physics)
				{
					OutReport = TEXT("A mapped physics asset is missing or has an incompatible class.");
					return false;
				}
			}
		}
		FScopedTransaction Transaction(NSLOCTEXT("VoxelAssetPublisher", "PublishSkeletalMesh", "Publish voxel skeletal mesh"));
		if (!Apply(Target, Replacement, OutReport) || !Save(Target, OutReport))
		{
			const FString Failure = OutReport;
			FString RestoreError;
			const bool bRestored = Apply(Target, Original, RestoreError);
			Transaction.Cancel();
			OutReport = Failure + (bRestored ? TEXT(" The prior skeletal mesh data was restored in memory.") : TEXT(" Restoration failed; do not save the target. ") + RestoreError);
			return false;
		}
		OutReport = TEXT("Updated and saved: ") + Target.GetPathName();
		return true;
	}
}

bool FAssetCreator::UpdateSkeletalMesh(USkeletalMesh& InTarget, USkeletalMesh& InBuilt, FString& OutReport)
{
	return VoxelSkeletalMeshPublicationPrivate::Update(InTarget, InBuilt, [](USkeletalMesh& Mesh, FString& Error) { return FVoxelEditorAssetIO::Save(&Mesh, Error); }, OutReport);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSkeletalMeshPublicationGuardTest, "WHFramework.VoxelAsset.Publication.SkeletalMeshGuard", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelSkeletalMeshPublicationUpdateTest, "WHFramework.VoxelAsset.Publication.SkeletalMeshUpdate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelSkeletalMeshPublicationUpdateTest::RunTest(const FString& Parameters)
{
	USkeletalMesh* Template = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestNotNull(TEXT("Engine skeletal mesh fixture is available"), Template)) return false;
	TStrongObjectPtr<USkeletalMesh> Target(DuplicateObject<USkeletalMesh>(Template, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeletalMesh::StaticClass())));
	TStrongObjectPtr<USkeletalMesh> Built(DuplicateObject<USkeletalMesh>(Template, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeletalMesh::StaticClass())));
	if (!TestTrue(TEXT("Independent mesh fixtures were duplicated"), Target.IsValid() && Built.IsValid() && Target->GetLODInfo(0) && Built->GetLODInfo(0))) return false;
	TStrongObjectPtr<USkeletalMeshComponent> Referencer(NewObject<USkeletalMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient));
	Referencer->SetSkeletalMesh(Target.Get());
	USkeleton* OriginalSkeleton = Target->GetSkeleton();
	if (!TestTrue(TEXT("The fixture has a reference bone"), OriginalSkeleton && Built->GetRefSkeleton().GetRawBoneNum() > 0)) return false;
	FReferenceSkeleton BuiltReference = Built->GetRefSkeleton();
	FTransform UpdatedPose = BuiltReference.GetRawRefBonePose()[0];
	UpdatedPose.AddToTranslation(FVector(0.0, 0.0, 3.0));
	{
		FReferenceSkeletonModifier Modifier(BuiltReference, OriginalSkeleton);
		Modifier.UpdateRefPoseTransform(0, UpdatedPose);
	}
	Built->SetRefSkeleton(BuiltReference);
	TStrongObjectPtr<UPhysicsAsset> OriginalPhysics(NewObject<UPhysicsAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UPhysicsAsset> NewPhysics(NewObject<UPhysicsAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UPhysicsAsset> FailedPhysics(NewObject<UPhysicsAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	Target->SetPhysicsAsset(OriginalPhysics.Get());
	Built->SetPhysicsAsset(NewPhysics.Get());
	Built->GetLODInfo(0)->ScreenSize.Default = 0.75f;
	FString Error;
	int32 Saves = 0;
	auto Save = [&Saves](USkeletalMesh&, FString&) { ++Saves; return true; };
	if (!TestTrue(TEXT("Bound mesh update succeeds"), VoxelSkeletalMeshPublicationPrivate::Update(*Target.Get(), *Built.Get(), Save, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Existing component still references the target object"), Referencer->GetSkeletalMeshAsset(), Target.Get());
	TestEqual(TEXT("Target skeleton reference is preserved"), Target->GetSkeleton(), OriginalSkeleton);
	TestEqual(TEXT("Updated physics dependency is installed"), Target->GetPhysicsAsset(), NewPhysics.Get());
	TestTrue(TEXT("Updated reference pose is copied"), Target->GetRefSkeleton().GetRawRefBonePose()[0].Equals(UpdatedPose));
	if (TestTrue(TEXT("The updated inverse reference matrix exists"), !Target->GetRefBasesInvMatrix().IsEmpty()))
	{
		TestTrue(TEXT("The inverse reference matrix follows the updated pose"), Target->GetRefBasesInvMatrix()[0].Equals(FMatrix44f(UpdatedPose.ToInverseMatrixWithScale()), 0.001f));
	}
	TestEqual(TEXT("LOD setting is updated"), Target->GetLODInfo(0)->ScreenSize.Default, 0.75f);
	TestTrue(TEXT("Repeated mesh update succeeds"), VoxelSkeletalMeshPublicationPrivate::Update(*Target.Get(), *Built.Get(), Save, Error));
	TestEqual(TEXT("Repeated updates invoke the save callback"), Saves, 2);
	Built->SetPhysicsAsset(FailedPhysics.Get());
	FTransform FailedPose = UpdatedPose;
	FailedPose.AddToTranslation(FVector(0.0, 0.0, 5.0));
	{
		FReferenceSkeletonModifier Modifier(BuiltReference, OriginalSkeleton);
		Modifier.UpdateRefPoseTransform(0, FailedPose);
	}
	Built->SetRefSkeleton(BuiltReference);
	Built->GetLODInfo(0)->ScreenSize.Default = 0.5f;
	auto FailSave = [](USkeletalMesh&, FString& OutError) { OutError = TEXT("Injected save failure"); return false; };
	TestFalse(TEXT("An injected save error is reported"), VoxelSkeletalMeshPublicationPrivate::Update(*Target.Get(), *Built.Get(), FailSave, Error));
	TestEqual(TEXT("Previous LOD setting is restored"), Target->GetLODInfo(0)->ScreenSize.Default, 0.75f);
	TestEqual(TEXT("Previous physics dependency is restored"), Target->GetPhysicsAsset(), NewPhysics.Get());
	TestTrue(TEXT("Previous reference pose is restored"), Target->GetRefSkeleton().GetRawRefBonePose()[0].Equals(UpdatedPose));
	if (TestTrue(TEXT("The restored inverse reference matrix exists"), !Target->GetRefBasesInvMatrix().IsEmpty()))
	{
		TestTrue(TEXT("The inverse reference matrix follows the restored pose"), Target->GetRefBasesInvMatrix()[0].Equals(FMatrix44f(UpdatedPose.ToInverseMatrixWithScale()), 0.001f));
	}
	TestEqual(TEXT("Component reference survives rollback"), Referencer->GetSkeletalMeshAsset(), Target.Get());
	TestEqual(TEXT("Skeleton reference survives rollback"), Target->GetSkeleton(), OriginalSkeleton);
	TMap<UObject*, UObject*> References;
	References.Add(FailedPhysics.Get(), OriginalPhysics.Get());
	TestTrue(TEXT("A staged physics asset maps to the existing asset"), VoxelSkeletalMeshPublicationPrivate::Update(*Target.Get(), *Built.Get(), Save, Error, &References));
	TestEqual(TEXT("The target uses the mapped physics asset"), Target->GetPhysicsAsset(), OriginalPhysics.Get());
	References[FailedPhysics.Get()] = Target.Get();
	TestFalse(TEXT("An incompatible physics mapping is rejected"), VoxelSkeletalMeshPublicationPrivate::Update(*Target.Get(), *Built.Get(), Save, Error, &References));
	TestEqual(TEXT("An invalid mapping leaves the target physics asset untouched"), Target->GetPhysicsAsset(), OriginalPhysics.Get());
	TStrongObjectPtr<USkeleton> MappedSkeleton(DuplicateObject<USkeleton>(OriginalSkeleton, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeleton::StaticClass())));
	if (!TestTrue(TEXT("A replacement skeleton fixture is available"), MappedSkeleton.IsValid())) return false;
	References.Reset();
	References.Add(OriginalSkeleton, MappedSkeleton.Get());
	TestTrue(TEXT("A staged skeleton can map to an existing skeleton"), VoxelSkeletalMeshPublicationPrivate::Update(*Target.Get(), *Built.Get(), Save, Error, &References));
	TestEqual(TEXT("The mesh references the mapped skeleton"), Target->GetSkeleton(), MappedSkeleton.Get());
	return true;
}

bool FVoxelSkeletalMeshPublicationGuardTest::RunTest(const FString& Parameters)
{
	USkeletalMesh* Empty = NewObject<USkeletalMesh>(GetTransientPackage());
	VoxelSkeletalMeshPublicationPrivate::FSnapshot Snapshot;
	FString Error;
	TestFalse(TEXT("A mesh without an editable imported LOD is rejected before mutation"), VoxelSkeletalMeshPublicationPrivate::Capture(*Empty, Snapshot, Error));
	TestTrue(TEXT("The rejection explains the LOD requirements"), Error.Contains(TEXT("LOD")));
	return true;
}
#endif
