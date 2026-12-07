#include "VoxelAssetBuildMeshUpdate.h"

#include "Materials/Material.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionShadowReplace.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTime.h"
#include "Materials/MaterialExpressionVertexColor.h"
#include "Materials/MaterialExpressionWorldPosition.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"

namespace VoxelMaterialBuildPrivate
{
	bool CopyMaterial(UMaterial& Target, const UMaterial& Source, FString& OutError)
	{
		OutError.Reset();
		if (&Target == &Source || !Target.GetEditorOnlyData() || !Source.GetEditorOnlyData())
		{
			OutError = TEXT("Material update requires separate editable source and target materials.");
			return false;
		}
		const FMaterialExpressionCollection& Collection = Source.GetExpressionCollection();
		if (!Collection.EditorComments.IsEmpty() || Collection.ExpressionExecBegin || Collection.ExpressionExecEnd)
		{
			OutError = TEXT("The material contains editor graph data outside the generated voxel material format.");
			return false;
		}
		TMap<const UMaterialExpression*, UMaterialExpression*> Copies;
		TArray<UMaterialExpression*> Expressions;
		TSet<UClass*> ExpressionClasses;
		for (UMaterialExpression* Original : Collection.Expressions)
		{
			if (!Original || (!Original->IsA<UMaterialExpressionVertexColor>() &&
				!Original->IsA<UMaterialExpressionScalarParameter>() && !Original->IsA<UMaterialExpressionMultiply>() &&
				!Original->IsA<UMaterialExpressionTextureCoordinate>() && !Original->IsA<UMaterialExpressionTime>() &&
				!Original->IsA<UMaterialExpressionWorldPosition>() && !Original->IsA<UMaterialExpressionCustom>() &&
				!Original->IsA<UMaterialExpressionConstant3Vector>() && !Original->IsA<UMaterialExpressionShadowReplace>()))
			{
				OutError = TEXT("The material contains an expression outside the generated voxel material format.");
				return false;
			}
			if (Copies.Contains(Original) || ExpressionClasses.Contains(Original->GetClass()))
			{
				OutError = TEXT("The generated material graph contains a repeated expression type.");
				return false;
			}
			ExpressionClasses.Add(Original->GetClass());
			UMaterialExpression* Copy = DuplicateObject<UMaterialExpression>(Original, &Target, MakeUniqueObjectName(&Target, Original->GetClass()));
			if (!Copy)
			{
				OutError = TEXT("Cannot duplicate a voxel material expression.");
				return false;
			}
			Copy->Material = &Target;
			// Keep parameter identities stable for material instances referring to
			// an existing generated graph. The baker creates at most one of each type.
			for (UMaterialExpression* Existing : Target.GetExpressionCollection().Expressions)
			{
				if (!Existing || Existing->GetClass() != Original->GetClass()) continue;
				const UMaterialExpressionScalarParameter* OldParameter = Cast<UMaterialExpressionScalarParameter>(Existing);
				const UMaterialExpressionScalarParameter* NewParameter = Cast<UMaterialExpressionScalarParameter>(Original);
				if (!OldParameter || (NewParameter && OldParameter->ParameterName == NewParameter->ParameterName))
				{
					Copy->MaterialExpressionGuid = Existing->MaterialExpressionGuid;
					if (OldParameter && NewParameter)
					{
						Copy->GetParameterExpressionId() = Existing->GetParameterExpressionId();
					}
					break;
				}
			}
			Copies.Add(Original, Copy);
			Expressions.Add(Copy);
		}
		auto Remap = [&Copies, &OutError](FExpressionInput& Input)
		{
			if (!Input.Expression) return true;
			UMaterialExpression* const* Copy = Copies.Find(Input.Expression);
			if (!Copy)
			{
				OutError = TEXT("A material input references an expression outside the generated graph.");
				return false;
			}
			Input.Expression = *Copy;
			return true;
		};
		for (UMaterialExpression* Expression : Expressions)
		{
			if (UMaterialExpressionMultiply* Multiply = Cast<UMaterialExpressionMultiply>(Expression))
			{
				if (!Remap(Multiply->A) || !Remap(Multiply->B)) return false;
			}
			if (UMaterialExpressionCustom* Custom = Cast<UMaterialExpressionCustom>(Expression))
			{
				for (FCustomInput& Input : Custom->Inputs)
				{
					if (!Remap(Input.Input)) return false;
				}
			}
			if (auto* ShadowPass = Cast<UMaterialExpressionShadowReplace>(Expression))
			{
				if (!Remap(ShadowPass->Default) || !Remap(ShadowPass->Shadow)) return false;
			}
		}
		auto BaseColor = Source.GetEditorOnlyData()->BaseColor;
		auto Roughness = Source.GetEditorOnlyData()->Roughness;
		auto Metallic = Source.GetEditorOnlyData()->Metallic;
		auto Emissive = Source.GetEditorOnlyData()->EmissiveColor;
		auto Opacity = Source.GetEditorOnlyData()->Opacity;
		auto WorldPositionOffset = Source.GetEditorOnlyData()->WorldPositionOffset;
		if (!Remap(BaseColor) || !Remap(Roughness) || !Remap(Metallic) || !Remap(Emissive) ||
			!Remap(Opacity) || !Remap(WorldPositionOffset)) return false;
		Target.Modify();
		Target.PreEditChange(nullptr);
		Target.GetExpressionCollection().Empty();
		for (UMaterialExpression* Expression : Expressions) Target.GetExpressionCollection().AddExpression(Expression);
		Target.GetEditorOnlyData()->BaseColor = BaseColor;
		Target.GetEditorOnlyData()->Roughness = Roughness;
		Target.GetEditorOnlyData()->Metallic = Metallic;
		Target.GetEditorOnlyData()->EmissiveColor = Emissive;
		Target.GetEditorOnlyData()->Opacity = Opacity;
		Target.GetEditorOnlyData()->WorldPositionOffset = WorldPositionOffset;
		Target.BlendMode = Source.BlendMode;
		Target.TwoSided = Source.TwoSided;
		if (Source.GetUsageByFlag(MATUSAGE_SkeletalMesh))
		{
			Target.SetUsageByFlag(MATUSAGE_SkeletalMesh, true);
		}
		if (Source.GetUsageByFlag(MATUSAGE_InstancedStaticMeshes))
		{
			Target.SetUsageByFlag(MATUSAGE_InstancedStaticMeshes, true);
		}
		Target.PostEditChange();
		return true;
	}
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Materials/MaterialExpressionConstant.h"
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelBuildMaterialCopyTest, "WHFramework.VoxelAsset.Build.MaterialUpdate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelBuildMaterialCopyTest::RunTest(const FString& Parameters)
{
	FVoxelAssetPalette Palette;
	Palette.Surface = EVoxelAssetSurface::Emissive;
	Palette.Emissive = 3.0f;
	Palette.Roughness = 0.25f;
	FString Error;
	TStrongObjectPtr<UMaterial> Source(Cast<UMaterial>(FVoxelAssetBaker::CreateMaterial(Palette, GetTransientPackage(), NAME_None, false, Error)));
	Palette.Surface = EVoxelAssetSurface::Translucent;
	Palette.Emissive = 0.0f;
	TStrongObjectPtr<UMaterial> Target(Cast<UMaterial>(FVoxelAssetBaker::CreateMaterial(Palette, GetTransientPackage(), NAME_None, false, Error)));
	if (!TestTrue(TEXT("Generated material fixtures are available"), Source.IsValid() && Target.IsValid())) return false;
	TestTrue(TEXT("Generated material supports skeletal meshes"), Source->GetUsageByFlag(MATUSAGE_SkeletalMesh));
	TestTrue(TEXT("Generated material supports instanced static meshes"), Source->GetUsageByFlag(MATUSAGE_InstancedStaticMeshes));
	Target->SetUsageByFlag(MATUSAGE_SkeletalMesh, false);
	Target->SetUsageByFlag(MATUSAGE_InstancedStaticMeshes, false);
	const FGuid PreviousColorGuid = Target->GetEditorOnlyData()->BaseColor.Expression->MaterialExpressionGuid;
	if (!TestTrue(TEXT("A generated material can update an existing object"), VoxelMaterialBuildPrivate::CopyMaterial(*Target.Get(), *Source.Get(), Error))) return false;
	TestTrue(TEXT("Updated material supports skeletal meshes"), Target->GetUsageByFlag(MATUSAGE_SkeletalMesh));
	TestTrue(TEXT("Updated material supports instanced static meshes"), Target->GetUsageByFlag(MATUSAGE_InstancedStaticMeshes));
	TestEqual(TEXT("The material blend mode is updated"), Target->BlendMode, Source->BlendMode);
	TestEqual(TEXT("The roughness setting is updated"), Target->GetEditorOnlyData()->Roughness.Constant, Source->GetEditorOnlyData()->Roughness.Constant);
	TestTrue(TEXT("Base color references a copied expression owned by the target"), Target->GetEditorOnlyData()->BaseColor.Expression && Target->GetEditorOnlyData()->BaseColor.Expression->GetOuter() == Target.Get());
	TestEqual(TEXT("The existing expression identity is preserved"), Target->GetEditorOnlyData()->BaseColor.Expression->MaterialExpressionGuid, PreviousColorGuid);
	TestTrue(TEXT("The emissive graph references a copied expression"), Target->GetEditorOnlyData()->EmissiveColor.Expression && Target->GetEditorOnlyData()->EmissiveColor.Expression->GetOuter() == Target.Get());
	UMaterialExpressionMultiply* Emission = Cast<UMaterialExpressionMultiply>(Target->GetEditorOnlyData()->EmissiveColor.Expression);
	if (TestNotNull(TEXT("The copied emissive graph contains its multiply expression"), Emission))
	{
		TestTrue(TEXT("Multiply inputs reference expressions owned by the target"), Emission->A.Expression && Emission->B.Expression &&
			Emission->A.Expression->GetOuter() == Target.Get() && Emission->B.Expression->GetOuter() == Target.Get());
	}
	UMaterialExpressionScalarParameter* PreviousParameter = Emission ? Cast<UMaterialExpressionScalarParameter>(Emission->B.Expression) : nullptr;
	if (TestNotNull(TEXT("The emissive intensity parameter exists"), PreviousParameter))
	{
		const FGuid PreviousParameterId = PreviousParameter->GetParameterExpressionId();
		if (TestTrue(TEXT("A second generated update succeeds"), VoxelMaterialBuildPrivate::CopyMaterial(*Target.Get(), *Source.Get(), Error)))
		{
			UMaterialExpressionMultiply* UpdatedEmission = Cast<UMaterialExpressionMultiply>(Target->GetEditorOnlyData()->EmissiveColor.Expression);
			UMaterialExpressionScalarParameter* UpdatedParameter = UpdatedEmission ? Cast<UMaterialExpressionScalarParameter>(UpdatedEmission->B.Expression) : nullptr;
			if (TestNotNull(TEXT("The updated intensity parameter exists"), UpdatedParameter))
			{
				TestEqual(TEXT("The material parameter identity is retained"), UpdatedParameter->GetParameterExpressionId(), PreviousParameterId);
			}
		}
	}
	Source->GetExpressionCollection().AddExpression(NewObject<UMaterialExpressionConstant>(Source.Get()));
	const EBlendMode PreviousBlend = Target->BlendMode;
	TestFalse(TEXT("Unexpected expression types are rejected"), VoxelMaterialBuildPrivate::CopyMaterial(*Target.Get(), *Source.Get(), Error));
	TestEqual(TEXT("A rejected material does not change the target"), Target->BlendMode, PreviousBlend);
	return true;
}
#endif
