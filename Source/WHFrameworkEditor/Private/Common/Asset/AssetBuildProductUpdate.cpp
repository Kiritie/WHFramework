#include "Common/Asset/AssetBuildProductUpdate.h"

#include "Animation/AnimSequence.h"
#include "Animation/PoseAsset.h"
#include "Animation/Skeleton.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionComment.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Rig/IKRigDefinition.h"
#include "Rig/Solvers/IKRigLimbSolver.h"
#include "Rig/Solvers/IKRigSetTransform.h"
#include "RigEditor/IKRigController.h"
#include "Retargeter/IKRetargeter.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "Voxel/Authoring/VoxelAssetBuildMeshUpdate.h"

namespace
{
	bool IsNativeSurfaceOrPose(FName Kind)
	{
		return Kind == TEXT("Texture") || Kind == TEXT("Material") || Kind == TEXT("PoseAsset");
	}

	void AddNativeMaterialGraphMappings(UMaterial& Source, UMaterial& Target, TMap<UObject*, UObject*>& References)
	{
		const auto AddExpression = [&Target, &References](UMaterialExpression* Expression)
		{
			if (!Expression || References.Contains(Expression)) return;
			UMaterialExpression* Copy = DuplicateObject<UMaterialExpression>(
				Expression, &Target, MakeUniqueObjectName(&Target, Expression->GetClass(), FName(TEXT("BuildExpression"))));
			Copy->ClearFlags(RF_Transient);
			Copy->Material = &Target;
			References.Add(Expression, Copy);
		};
		// 材质表达式不是 Instanced 属性，图中的引用必须显式重绑。
		const FMaterialExpressionCollection& Graph = Source.GetExpressionCollection();
		for (UMaterialExpression* Expression : Graph.Expressions) AddExpression(Expression);
		for (UMaterialExpressionComment* Comment : Graph.EditorComments) AddExpression(Comment);
		AddExpression(Graph.ExpressionExecBegin);
		AddExpression(Graph.ExpressionExecEnd);
	}

	bool HasCopiedNativeMaterialGraph(UMaterial& Source, UMaterial& Target, const TMap<UObject*, UObject*>& References)
	{
		const FMaterialExpressionCollection& From = Source.GetExpressionCollection();
		const FMaterialExpressionCollection& To = Target.GetExpressionCollection();
		if (From.Expressions.Num() != To.Expressions.Num() || From.EditorComments.Num() != To.EditorComments.Num()) return false;
		const auto Matches = [&Target, &References](UMaterialExpression* Before, UMaterialExpression* After)
		{
			return Before ? After && References.FindRef(Before) == After && After->GetOuter() == &Target &&
				!After->HasAnyFlags(RF_Transient) : !After;
		};
		for (int32 Index = 0; Index < From.Expressions.Num(); ++Index)
		{
			UMaterialExpression* FromNode = From.Expressions[Index];
			UMaterialExpression* ToNode = To.Expressions[Index];
			if (!Matches(FromNode, ToNode)) return false;
			if (!FromNode) continue;
			for (FExpressionInputIterator FromInput(FromNode); FromInput; ++FromInput)
			{
				const FExpressionInput* ToInput = ToNode->GetInput(FromInput.Index);
				if (FromInput->Expression &&
					(!ToInput || FromInput->OutputIndex != ToInput->OutputIndex || !Matches(FromInput->Expression, ToInput->Expression)))
				{
					return false;
				}
			}
		}
		for (int32 Index = 0; Index < From.EditorComments.Num(); ++Index)
		{
			if (!Matches(From.EditorComments[Index], To.EditorComments[Index])) return false;
		}
		for (int32 Index = 0; Index < MP_MAX; ++Index)
		{
			const EMaterialProperty Property = static_cast<EMaterialProperty>(Index);
			FMaterialInputDescription FromDescription;
			FMaterialInputDescription ToDescription;
			if (Source.GetExpressionInputDescription(Property, FromDescription) &&
				FromDescription.Input && FromDescription.Input->Expression &&
				(!Target.GetExpressionInputDescription(Property, ToDescription) || !ToDescription.Input ||
					FromDescription.Input->OutputIndex != ToDescription.Input->OutputIndex ||
					!Matches(FromDescription.Input->Expression, ToDescription.Input->Expression)))
			{
				return false;
			}
		}
		return Matches(From.ExpressionExecBegin, To.ExpressionExecBegin) && Matches(From.ExpressionExecEnd, To.ExpressionExecEnd);
	}

	void RebindNativeSurfaceOrPose(UObject& Asset, const TMap<UObject*, UObject*>& References)
	{
		TArray<UObject*> Objects;
		GetObjectsWithOuter(&Asset, Objects, EGetObjectsFlags::IncludeNestedObjects);
		Objects.Add(&Asset);
		for (UObject* Object : Objects)
		{
			FArchiveReplaceObjectRef<UObject> Replace(Object, References,
				EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
		}
		if (UPoseAsset* Pose = Cast<UPoseAsset>(&Asset); Pose && Pose->GetSkeleton())
		{
			Pose->SetSkeleton(Pose->GetSkeleton());
		}
	}

	bool CopyNativeMaterial(UMaterial& Source, UMaterial& Target, const TMap<UObject*, UObject*>& References, FString& OutError)
	{
		UMaterialEditorOnlyData* SourceData = Source.GetEditorOnlyData();
		UMaterialEditorOnlyData* TargetData = Target.GetEditorOnlyData();
		if (!SourceData || !TargetData || TargetData == SourceData)
		{
			OutError = TEXT("Native build materials require separate editor-only data: ") + Target.GetPathName();
			return false;
		}

		Target.Modify();
		Target.PreEditChange(nullptr);
		TMap<UObject*, UObject*> PropertyReferences = References;
		PropertyReferences.Add(SourceData, TargetData);
		UEngine::FCopyPropertiesForUnrelatedObjectsParams Params;
		Params.bDoDelta = false;
		Params.bPerformDuplication = true;
		Params.bReplaceInternalReferenceUponRead = true;
		Params.OptionalReplacementMappings = &PropertyReferences;
		UEngine::CopyPropertiesForUnrelatedObjects(&Source, &Target, Params);
		TargetData = Target.GetEditorOnlyData();
		if (!TargetData || TargetData->GetOuter() != &Target)
		{
			OutError = TEXT("Native material update lost its editor-only data: ") + Target.GetPathName();
			return false;
		}

		// 引擎通用复制会按子对象路径匹配旧节点。单独更新材质图和全部输入，保留新节点之间的连线。
		TMap<UObject*, UObject*> GraphReferences = References;
		GraphReferences.Add(&Source, &Target);
		GraphReferences.Add(SourceData, TargetData);
		AddNativeMaterialGraphMappings(Source, Target, GraphReferences);
		for (TFieldIterator<FProperty> Property(UMaterialEditorOnlyData::StaticClass(), EFieldIteratorFlags::ExcludeSuper); Property; ++Property)
		{
			Property->CopyCompleteValue_InContainer(TargetData, SourceData);
		}
		RebindNativeSurfaceOrPose(Target, GraphReferences);
		if (!HasCopiedNativeMaterialGraph(Source, Target, GraphReferences))
		{
			OutError = TEXT("The updated material graph lost nodes or inputs: ") + Target.GetPathName();
			return false;
		}
		Target.PostEditChange();
		return true;
	}
}

bool FAssetBuildProductUpdate::Supports(FName Kind, bool bNativeModel)
{
	return Kind == TEXT("StaticMesh") || Kind == TEXT("CombinedStaticMesh") || Kind == TEXT("PartMesh") ||
		Kind == TEXT("SkeletalMesh") || Kind == TEXT("Material") || Kind == TEXT("PhysicsAsset") ||
		Kind == TEXT("Animation") || Kind == TEXT("Icon") || Kind == TEXT("IKRig") || Kind == TEXT("RuntimeIKRig") ||
		Kind == TEXT("RetargetWristIKRig") || Kind == TEXT("Retargeter") ||
		(bNativeModel && IsNativeSurfaceOrPose(Kind));
}

bool FAssetBuildProductUpdate::Apply(FName Kind, UObject& Existing, UObject& Staged, const TMap<UObject*, UObject*>& References, FString& OutError, bool bNativeModel)
{
	OutError.Reset();
	if (!IsInGameThread() || &Existing == &Staged || Existing.GetClass() != Staged.GetClass() || !Supports(Kind, bNativeModel))
	{
		OutError = TEXT("The build product type, identity or update thread is invalid.");
		return false;
	}
	if (bNativeModel && IsNativeSurfaceOrPose(Kind))
	{
		if (UMaterial* SourceMaterial = Cast<UMaterial>(&Staged))
		{
			return CopyNativeMaterial(*SourceMaterial, *CastChecked<UMaterial>(&Existing), References, OutError);
		}
		Existing.Modify();
		Existing.PreEditChange(nullptr);
		TMap<UObject*, UObject*> CopyReferences = References;
		UEngine::FCopyPropertiesForUnrelatedObjectsParams Params;
		Params.bDoDelta = false;
		Params.bPerformDuplication = true;
		Params.OptionalReplacementMappings = &CopyReferences;
		UEngine::CopyPropertiesForUnrelatedObjects(&Staged, &Existing, Params);
		RebindNativeSurfaceOrPose(Existing, CopyReferences);
		Existing.PostEditChange();
		return true;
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
	else if (((Kind == TEXT("IKRig") || Kind == TEXT("RuntimeIKRig") || Kind == TEXT("RetargetWristIKRig")) && Existing.IsA<UIKRigDefinition>()) ||
		(Kind == TEXT("Retargeter") && Existing.IsA<UIKRetargeter>()))
	{
		TMap<FName, FIKRigLimbSolverSettings> LimbSettings;
		TMap<FName, FIKRigSetTransformSettings> TransformSettings;
		TMap<FName, TPair<float, float>> GoalWeights;
		TMap<FName, bool> SolverEnabled;
		if (Kind == TEXT("RuntimeIKRig") && !References.IsEmpty())
		{
			const UIKRigDefinition& Rig = *CastChecked<UIKRigDefinition>(&Existing);
			for (const UIKRigEffectorGoal* Goal : Rig.GetGoalArray())
				if (Goal) GoalWeights.Add(Goal->GoalName, TPair<float, float>(Goal->PositionAlpha, Goal->RotationAlpha));
			for (const FInstancedStruct& Solver : Rig.GetSolverStructs())
			{
				if (const FIKRigLimbSolver* Limb = Solver.GetPtr<FIKRigLimbSolver>())
				{
					if (SolverEnabled.Contains(Limb->Settings.GoalName)) { OutError = TEXT("Runtime IK has multiple solvers for one goal; refusing to overwrite custom settings."); return false; }
					LimbSettings.Add(Limb->Settings.GoalName, Limb->Settings);
					SolverEnabled.Add(Limb->Settings.GoalName, Limb->IsEnabled());
				}
				else if (const FIKRigSetTransform* Transform = Solver.GetPtr<FIKRigSetTransform>())
				{
					if (SolverEnabled.Contains(Transform->Settings.Goal)) { OutError = TEXT("Runtime IK has multiple solvers for one goal; refusing to overwrite custom settings."); return false; }
					TransformSettings.Add(Transform->Settings.Goal, Transform->Settings);
					SolverEnabled.Add(Transform->Settings.Goal, Transform->IsEnabled());
				}
				else
				{
					OutError = TEXT("Runtime IK contains a custom solver that cannot yet be merged safely.");
					return false;
				}
			}
		}
		Existing.Modify();
		Existing.PreEditChange(nullptr);
		TMap<UObject*, UObject*> CopiedSubobjects;
		if (const UIKRigDefinition* SourceRig = Cast<UIKRigDefinition>(&Staged))
		{
			// 引擎未将 IK 目标标记为 Instanced，复制时需要显式映射到目标资产。
			for (UIKRigEffectorGoal* Goal : SourceRig->GetGoalArray())
			{
				if (!Goal)
				{
					OutError = TEXT("The staged IK rig contains an invalid goal.");
					return false;
				}
				UIKRigEffectorGoal* Copy = DuplicateObject<UIKRigEffectorGoal>(Goal, &Existing);
				if (!Copy)
				{
					OutError = TEXT("Cannot copy an IK goal into the existing rig.");
					return false;
				}
				CopiedSubobjects.Add(Goal, Copy);
			}
		}
		UEngine::FCopyPropertiesForUnrelatedObjectsParams CopyParams;
		CopyParams.OptionalReplacementMappings = &CopiedSubobjects;
		UEngine::CopyPropertiesForUnrelatedObjects(&Staged, &Existing, CopyParams);
		if (const UIKRigDefinition* TargetRig = Cast<UIKRigDefinition>(&Existing))
		{
			const UIKRigDefinition* SourceRig = CastChecked<UIKRigDefinition>(&Staged);
			if (TargetRig->GetGoalArray().Num() != SourceRig->GetGoalArray().Num() ||
				TargetRig->GetGoalArray().ContainsByPredicate([&Existing](const UIKRigEffectorGoal* Goal)
				{
					return !Goal || Goal->GetOuter() != &Existing;
				}))
			{
				OutError = TEXT("The updated IK rig does not own the expected goals.");
				return false;
			}
		}
		if (Kind == TEXT("RuntimeIKRig") && !References.IsEmpty())
		{
			UIKRigDefinition& Rig = *CastChecked<UIKRigDefinition>(&Existing);
			for (UIKRigEffectorGoal* Goal : Rig.GetGoalArray())
			{
				if (!Goal) continue;
				if (const TPair<float, float>* Weights = GoalWeights.Find(Goal->GoalName))
				{
					Goal->PositionAlpha = Weights->Key;
					Goal->RotationAlpha = Weights->Value;
				}
			}
			UIKRigController* Controller = UIKRigController::GetController(&Rig);
			if (!Controller) { OutError = TEXT("Cannot restore runtime IK settings after build."); return false; }
			for (int32 Index = 0; Index < Controller->GetNumSolvers(); ++Index)
			{
				FInstancedStruct* Solver = Controller->GetSolverStructAtIndex(Index);
				if (FIKRigLimbSolver* Limb = Solver ? Solver->GetMutablePtr<FIKRigLimbSolver>() : nullptr)
				{
					if (const bool* Enabled = SolverEnabled.Find(Limb->Settings.GoalName)) Limb->SetEnabled(*Enabled);
					if (const FIKRigLimbSolverSettings* Previous = LimbSettings.Find(Limb->Settings.GoalName))
					{
						const FName Start = Limb->Settings.StartBone, End = Limb->Settings.EndBone, Goal = Limb->Settings.GoalName;
						Limb->Settings = *Previous;
						Limb->Settings.StartBone = Start; Limb->Settings.EndBone = End; Limb->Settings.GoalName = Goal;
					}
				}
				else if (FIKRigSetTransform* Transform = Solver ? Solver->GetMutablePtr<FIKRigSetTransform>() : nullptr)
				{
					if (const bool* Enabled = SolverEnabled.Find(Transform->Settings.Goal)) Transform->SetEnabled(*Enabled);
					if (const FIKRigSetTransformSettings* Previous = TransformSettings.Find(Transform->Settings.Goal))
					{
						const FName Bone = Transform->Settings.BoneToAffect, Goal = Transform->Settings.Goal;
						Transform->Settings = *Previous;
						Transform->Settings.BoneToAffect = Bone; Transform->Settings.Goal = Goal;
					}
				}
			}
		}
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

bool FAssetBuildProductUpdate::ApplySkeletonPose(USkeleton& Existing, USkeleton& Staged, const USkeletalMesh& StagedMesh, FString& OutError)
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

bool FAssetBuildProductUpdate::RebindNew(FName Kind, UObject& Staged, const TMap<UObject*, UObject*>& References, FString& OutError, bool bNativeModel)
{
	OutError.Reset();
	if (!IsInGameThread() || References.Contains(&Staged))
	{
		OutError = TEXT("Only a new staged product can have its dependencies rebound on the game thread.");
		return false;
	}
	if (bNativeModel && IsNativeSurfaceOrPose(Kind))
	{
		Staged.Modify();
		RebindNativeSurfaceOrPose(Staged, References);
		Staged.PostEditChange();
		return true;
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
	if (((Kind == TEXT("IKRig") || Kind == TEXT("RuntimeIKRig") || Kind == TEXT("RetargetWristIKRig")) && Staged.IsA<UIKRigDefinition>()) ||
		(Kind == TEXT("Retargeter") && Staged.IsA<UIKRetargeter>()))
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

#if WITH_DEV_AUTOMATION_TESTS
#include "MaterialEditingLibrary.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetNativeMaterialGraphUpdateTest, "WHFramework.Asset.NativeBuild.MaterialGraphUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAssetNativeMaterialGraphUpdateTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMaterial> Source(NewObject<UMaterial>());
	TStrongObjectPtr<UMaterial> Target(NewObject<UMaterial>());
	TStrongObjectPtr<UTexture2D> SourceTexture(NewObject<UTexture2D>());
	TStrongObjectPtr<UTexture2D> TargetTexture(NewObject<UTexture2D>());
	auto* Tint = CastChecked<UMaterialExpressionConstant3Vector>(UMaterialEditingLibrary::CreateMaterialExpression(
		Source.Get(), UMaterialExpressionConstant3Vector::StaticClass()));
	auto* Sample = CastChecked<UMaterialExpressionTextureSample>(UMaterialEditingLibrary::CreateMaterialExpression(
		Source.Get(), UMaterialExpressionTextureSample::StaticClass()));
	auto* Multiply = CastChecked<UMaterialExpressionMultiply>(UMaterialEditingLibrary::CreateMaterialExpression(
		Source.Get(), UMaterialExpressionMultiply::StaticClass()));
	auto* PreviousMultiply = CastChecked<UMaterialExpressionMultiply>(UMaterialEditingLibrary::CreateMaterialExpression(
		Target.Get(), UMaterialExpressionMultiply::StaticClass()));
	Target->GetEditorOnlyData()->BaseColor.Connect(0, PreviousMultiply);
	Tint->Constant = FLinearColor::White;
	Sample->Texture = SourceTexture.Get();
	Multiply->A.Connect(0, Tint);
	Multiply->B.Connect(0, Sample);
	Source->GetEditorOnlyData()->BaseColor.Connect(0, Multiply);
	const TMap<UObject*, UObject*> References{{SourceTexture.Get(), TargetTexture.Get()}};
	FString Error;
	if (!FAssetBuildProductUpdate::Apply(TEXT("Material"), *Target.Get(), *Source.Get(), References, Error, true))
	{
		AddError(Error);
		return false;
	}
	const auto* NewMultiply = Cast<UMaterialExpressionMultiply>(Target->GetEditorOnlyData()->BaseColor.Expression);
	if (!TestNotNull(TEXT("The existing material keeps its base color connection"), NewMultiply)) return false;
	TestTrue(TEXT("The copied material uses the new graph over the previous graph"), NewMultiply != PreviousMultiply);
	TestTrue(TEXT("The copied multiply and tint are owned by the saved material"),
		NewMultiply->GetOuter() == Target.Get() && NewMultiply->A.Expression && NewMultiply->A.Expression->GetOuter() == Target.Get());
	const auto* NewSample = Cast<UMaterialExpressionTextureSample>(NewMultiply->B.Expression);
	TestTrue(TEXT("The copied sample is owned by the material and uses the retained texture product"),
		NewSample && NewSample->GetOuter() == Target.Get() && NewSample->Texture == TargetTexture.Get());
	TestEqual(TEXT("The source graph still references its own texture"), Sample->Texture.Get(), static_cast<UTexture*>(SourceTexture.Get()));
	return true;
}
#endif
