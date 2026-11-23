#if WITH_DEV_AUTOMATION_TESTS

#include "Asset/Creator/AssetCreationPlan.h"
#include "Asset/Creator/Tests/AssetCreationPlanTestDefinition.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "ObjectTools.h"
#include "UObject/MetaData.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace AssetCreation
{
	extern FString FailNextSaveForPackage;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetCreationPartProductsTest, "WHFramework.Asset.Creator.PartProducts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAssetCreationPartProductsTest::RunTest(const FString& Parameters)
{
	UVoxelAsset* Source = NewObject<UVoxelAsset>();
	Source->Data.Id = FGuid::NewGuid();
	FVoxelAssetPart& Part = Source->Data.Parts.AddDefaulted_GetRef();
	Part.Id = FGuid::NewGuid();
	FVoxelAssetProduct& Body = Source->LastBuild.Products.AddDefaulted_GetRef();
	Body.Kind = TEXT("StaticMesh");
	Body.Source = Source->Data.Id;
	FVoxelAssetProduct& Stage = Source->LastBuild.Products.AddDefaulted_GetRef();
	Stage.Kind = TEXT("PartMesh");
	Stage.Source = Part.Id;
	FVoxelAssetProduct& Unrelated = Source->LastBuild.Products.AddDefaulted_GetRef();
	Unrelated.Kind = TEXT("PartMesh");
	Unrelated.Source = FGuid::NewGuid();
	const TArray<FVoxelAssetProduct> Products = FAssetCreationPlan::GetSlotProducts(*Source, {TEXT("StaticMesh"), TEXT("PartMesh")});
	if (!TestEqual(TEXT("Only source and current part products are selectable"), Products.Num(), 2)) return false;
	TestEqual(TEXT("Source product retains priority"), Products[0].Source, Source->Data.Id);
	TestEqual(TEXT("Part product is selectable"), Products[1].Source, Part.Id);
	FAssetCreationRequest Request;
	FString Error;
	const FString Json = TEXT("{\"template\":\"Facility\",\"slots\":{\"Mesh\":{\"managedBySourcePart\":true}}}");
	if (!TestTrue(TEXT("Read the managed part binding"), FAssetCreationPlan::Parse(Json, Request, Error))) return false;
	const FAssetCreationSlot* Binding = Request.Slots.Find(TEXT("Mesh"));
	TestTrue(TEXT("Part ownership survives request parsing"), Binding && Binding->bManagedBySourcePart);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetCreationPlanRecoveryTest, "WHFramework.Asset.Creator.PackageRecovery",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAssetCreationPlanRecoveryTest::RunTest(const FString& Parameters)
{
	const FString Root = TEXT("/Game/Automation/AssetCreator/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TArray<UObject*> Assets;
	auto NewAsset = [&](const TCHAR* Name)
	{
		UAssetCreationPlanTestDefinition* Definition = NewObject<UAssetCreationPlanTestDefinition>(
			CreatePackage(*(Root / Name)), FName(Name), RF_Public | RF_Standalone);
		FAssetRegistryModule::AssetCreated(Definition);
		Assets.Add(Definition);
		return Definition;
	};
	UAssetCreationPlanTestDefinition* Target = NewAsset(TEXT("Target"));
	Target->First = NewAsset(TEXT("First"));
	Target->Last = NewAsset(TEXT("Last"));
	const FName TemplateName(TEXT("PackageRecoveryFixture"));
	ON_SCOPE_EXIT
	{
		AssetCreation::FailNextSaveForPackage.Reset();
		FAssetCreationPlan::Unregister(TemplateName);
		ObjectTools::DeleteObjectsUnchecked(Assets);
	};
	FString Result;
	for (UObject* Asset : {Target->First.Get(), Target->Last.Get(), Target})
		if (!TestTrue(TEXT("Fixture package saved"), FVoxelEditorAssetIO::Save(Asset, Result))) return false;
	FAssetCreationTemplate Template;
	Template.Name = TemplateName;
	Template.Root = Root;
	Template.DefinitionClass = UAssetCreationPlanTestDefinition::StaticClass();
	Template.Fields = {TEXT("FirstValue"), TEXT("LastValue")};
	Template.FieldOwner = [](UObject& Object, FName Field) -> UObject*
	{
		const UAssetCreationPlanTestDefinition& Definition = *CastChecked<UAssetCreationPlanTestDefinition>(&Object);
		return Field == TEXT("FirstValue") ? Definition.First.Get() : Definition.Last.Get();
	};
	if (!TestTrue(TEXT("Fixture template registered"), FAssetCreationPlan::Register(MoveTemp(Template)))) return false;
	FAssetCreationRequest Request;
	Request.Template = TemplateName;
	Request.RequestId = FGuid::NewGuid();
	Request.Target = FSoftObjectPath(Target);
	Request.Fields.Add(TEXT("FirstValue"), TEXT("11"));
	Request.Fields.Add(TEXT("LastValue"), TEXT("22"));
	const FString FirstPackage = Target->First->GetOutermost()->GetName();
	const FString LastPackage = Target->Last->GetOutermost()->GetName();
	FAssetCreationPlan Plan;
	Request.Source = FSoftObjectPath(Root + TEXT("/Missing.Missing"));
	TestFalse(TEXT("Missing source rejected before any target write"), FAssetCreationPlan::Preview(Request, Plan, Result));
	TestTrue(TEXT("Error locates the missing source"), Result.Contains(Request.Source.ToString()));
	Request.Source.Reset();
	if (!TestTrue(TEXT("Ready to publish three packages"), FAssetCreationPlan::Preview(Request, Plan, Result))) return false;
	AssetCreation::FailNextSaveForPackage = LastPackage;
	TMap<FString, FString> Packages;
	TestFalse(TEXT("Failure of last related package rejects publication"), Plan.Execute(Result, &Packages));
	TestEqual(TEXT("Saved package retained"), Packages.FindRef(FirstPackage), FString(TEXT("Saved")));
	TestEqual(TEXT("Failure identified by package"), Packages.FindRef(LastPackage), FString(TEXT("SaveFailed")));
	TestEqual(TEXT("Failed write restores editor value"), Target->Last->LastValue, 0);
	TestEqual(TEXT("Successful write remains available for retry"), Target->First->FirstValue, 11);
	FAssetCreationRequest Reopened;
	TestFalse(TEXT("Incomplete request has no successful publication to reopen"), FAssetCreationPlan::ReadRequest(*Target, Reopened, Result));
	TestTrue(TEXT("No success record written on partial save"), Target->GetOutermost()->GetMetaData().GetValue(Target, TEXT("AssetCreatorRecord")).IsEmpty());
	if (!TestTrue(TEXT("Same request can be previewed for retry"), FAssetCreationPlan::Preview(Request, Plan, Result))) return false;
	const bool bRetried = Plan.Execute(Result, &Packages);
	if (!TestTrue(TEXT("Retry saves and independently reads all outputs: ") + Result, bRetried)) return false;
	TestEqual(TEXT("Retry reuses already saved package"), Packages.FindRef(FirstPackage), FString(TEXT("Reused")));
	TestEqual(TEXT("Retry verifies remaining package"), Packages.FindRef(LastPackage), FString(TEXT("Verified")));
	TestTrue(TEXT("Completed request can be reopened"), FAssetCreationPlan::ReadRequest(*Target, Reopened, Result));
	TestEqual(TEXT("Completed request keeps its stable identity"), Reopened.RequestId, Request.RequestId);
	return true;
}

#endif
