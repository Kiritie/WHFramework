#include "VoxelAssetBuildMeshUpdate.h"

#include "Engine/SkeletalMesh.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"

namespace VoxelPhysicsBuildPrivate
{
	bool CopyPhysics(UPhysicsAsset& Target, const UPhysicsAsset& Source, FString& OutError, const TMap<UObject*, UObject*>* References)
	{
		OutError.Reset();
		if (&Target == &Source || !Source.ConstraintSetup.IsEmpty() || !Source.CollisionDisableTable.IsEmpty())
		{
			OutError = TEXT("Physics update requires a separate generated asset without constraints or disabled collision pairs.");
			return false;
		}
		USkeletalMesh* Preview = Source.GetPreviewMesh();
		if (References)
		{
			if (UObject* const* Mapped = References->Find(Preview))
			{
				Preview = Cast<USkeletalMesh>(*Mapped);
				if (!Preview)
				{
					OutError = TEXT("The mapped physics preview mesh has an incompatible class.");
					return false;
				}
			}
		}
		TArray<TObjectPtr<USkeletalBodySetup>> Bodies;
		TSet<FName> BoneNames;
		for (USkeletalBodySetup* Body : Source.SkeletalBodySetups)
		{
			if (!Body || Body->BoneName.IsNone() || BoneNames.Contains(Body->BoneName))
			{
				OutError = TEXT("The generated physics asset contains an invalid or repeated body.");
				return false;
			}
			USkeletalBodySetup* Copy = DuplicateObject<USkeletalBodySetup>(Body, &Target, MakeUniqueObjectName(&Target, USkeletalBodySetup::StaticClass()));
			if (!Copy)
			{
				OutError = TEXT("Cannot duplicate a generated collision body.");
				return false;
			}
			BoneNames.Add(Body->BoneName);
			Bodies.Add(Copy);
		}
		Target.Modify();
		Target.PreEditChange(nullptr);
		Target.SkeletalBodySetups = MoveTemp(Bodies);
		Target.ConstraintSetup.Reset();
		Target.CollisionDisableTable.Reset();
		for (USkeletalBodySetup* Body : Target.SkeletalBodySetups)
		{
			Body->InvalidatePhysicsData();
			Body->CreatePhysicsMeshes();
		}
		Target.UpdateBodySetupIndexMap();
		Target.UpdateBoundsBodiesArray();
		Target.SetPreviewMesh(Preview, false);
		Target.PostEditChange();
		return true;
	}
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelBuildPhysicsCopyTest, "WHFramework.VoxelAsset.Build.PhysicsUpdate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBuildPhysicsCopyTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UPhysicsAsset> Source(NewObject<UPhysicsAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UPhysicsAsset> Target(NewObject<UPhysicsAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	USkeletalMesh* Template = LoadObject<USkeletalMesh>(nullptr, TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube"));
	if (!TestTrue(TEXT("A mesh fixture with a root bone is available"), Template && Template->GetRefSkeleton().GetRawBoneNum() > 0)) return false;
	TStrongObjectPtr<USkeletalMesh> StagedMesh(DuplicateObject<USkeletalMesh>(Template, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeletalMesh::StaticClass())));
	TStrongObjectPtr<USkeletalMesh> ExistingMesh(DuplicateObject<USkeletalMesh>(Template, GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), USkeletalMesh::StaticClass())));
	if (!TestTrue(TEXT("The mesh fixtures are available"), StagedMesh.IsValid() && ExistingMesh.IsValid())) return false;
	Source->SetPreviewMesh(StagedMesh.Get(), false);
	TMap<UObject*, UObject*> References;
	References.Add(StagedMesh.Get(), ExistingMesh.Get());
	USkeletalBodySetup* Body = NewObject<USkeletalBodySetup>(Source.Get());
	Body->BoneName = Template->GetRefSkeleton().GetBoneName(0);
	FKBoxElem& Box = Body->AggGeom.BoxElems.AddDefaulted_GetRef();
	Box.X = 12.0f;
	Box.Y = 14.0f;
	Box.Z = 16.0f;
	Source->SkeletalBodySetups.Add(Body);
	FString Error;
	if (!TestTrue(TEXT("Generated collision bodies can update an existing asset"), VoxelPhysicsBuildPrivate::CopyPhysics(*Target.Get(), *Source.Get(), Error, &References))) return false;
	if (!TestEqual(TEXT("One collision body was copied"), Target->SkeletalBodySetups.Num(), 1)) return false;
	USkeletalBodySetup* Copied = Target->SkeletalBodySetups[0];
	TestTrue(TEXT("The copied body belongs to the existing asset"), Copied && Copied != Body && Copied->GetOuter() == Target.Get());
	TestEqual(TEXT("Collision box dimensions are retained"), Copied->AggGeom.BoxElems[0].X, 12.0f);
	TestEqual(TEXT("The body index is refreshed"), Target->FindBodyIndex(Body->BoneName), 0);
	TestEqual(TEXT("The preview references the existing mesh"), Target->GetPreviewMesh(), ExistingMesh.Get());
	Source->SkeletalBodySetups.Add(Body);
	TestFalse(TEXT("Repeated bone bodies are rejected"), VoxelPhysicsBuildPrivate::CopyPhysics(*Target.Get(), *Source.Get(), Error));
	TestEqual(TEXT("A rejected update preserves the existing body"), Target->SkeletalBodySetups[0].Get(), Copied);
	return true;
}
#endif
