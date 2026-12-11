#if WITH_DEV_AUTOMATION_TESTS

#include "Asset/Creator/AssetCreationPlan.h"
#include "Asset/Creator/Tests/AssetCreationPlanTestDefinition.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "HAL/FileManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "ObjectTools.h"
#include "UObject/MetaData.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/VoxelEditorAssetIO.h"

namespace AssetCreation
{
	extern FString FailNextSaveForPackage;
	void CleanupRetiredOutputs(const FGuid& PublicationId, const TArray<FString>& ActivePackages,
		TArray<FString>& OwnedPackages, FString& OutWarning);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetCreationRetiredOutputsTest, "WHFramework.Asset.Creator.RetiredOutputs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAssetCreationRetiredOutputsTest::RunTest(const FString& Parameters)
{
	const FString Root = TEXT("/Game/Automation/AssetCreator/") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	TArray<TWeakObjectPtr<UObject>> Fixtures;
	auto NewAsset = [&](const TCHAR* Name)
	{
		UAssetCreationPlanTestDefinition* Asset = NewObject<UAssetCreationPlanTestDefinition>(
			CreatePackage(*(Root / Name)), FName(Name), RF_Public | RF_Standalone);
		FAssetRegistryModule::AssetCreated(Asset);
		Fixtures.Add(Asset);
		return Asset;
	};
	UAssetCreationPlanTestDefinition* Active = NewAsset(TEXT("Active"));
	UAssetCreationPlanTestDefinition* Retired = NewAsset(TEXT("Retired"));
	UAssetCreationPlanTestDefinition* Referenced = NewAsset(TEXT("Referenced"));
	UAssetCreationPlanTestDefinition* Owner = NewAsset(TEXT("Owner"));
	Owner->First = Referenced;
	ON_SCOPE_EXIT
	{
		TArray<UObject*> Remaining;
		for (const TWeakObjectPtr<UObject>& Fixture : Fixtures) if (Fixture.IsValid()) Remaining.Add(Fixture.Get());
		ObjectTools::DeleteObjectsUnchecked(Remaining);
	};
	FString Error;
	for (const TWeakObjectPtr<UObject>& Fixture : Fixtures)
		if (!TestTrue(TEXT("Fixture saved"), FVoxelEditorAssetIO::Save(Fixture.Get(), Error))) return false;
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TArray<FString> Files;
	for (const TWeakObjectPtr<UObject>& Fixture : Fixtures)
		Files.Add(FPackageName::LongPackageNameToFilename(Fixture->GetOutermost()->GetName(), FPackageName::GetAssetPackageExtension()));
	Registry.ScanModifiedAssetFiles(Files);
	const FString ActivePackage = Active->GetOutermost()->GetName();
	const FString RetiredPackage = Retired->GetOutermost()->GetName();
	const FString ReferencedPackage = Referenced->GetOutermost()->GetName();
	TArray<FString> Owned = {ActivePackage, RetiredPackage, ReferencedPackage};
	AssetCreation::CleanupRetiredOutputs(FGuid::NewGuid(), {ActivePackage}, Owned, Error);
	TestTrue(TEXT("Active output remains"), FPackageName::DoesPackageExist(ActivePackage));
	TestTrue(TEXT("Referenced output remains"), FPackageName::DoesPackageExist(ReferencedPackage));
	TestFalse(TEXT("Unreferenced retired output is deleted"), FPackageName::DoesPackageExist(RetiredPackage));
	TestTrue(TEXT("Active output retains ownership"), Owned.Contains(ActivePackage));
	TestTrue(TEXT("Referenced output retains ownership for retry"), Owned.Contains(ReferencedPackage));
	TestFalse(TEXT("Deleted output is removed from ownership"), Owned.Contains(RetiredPackage));
	return true;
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
	UAssetCreationPlanTestDefinition* Collision = NewObject<UAssetCreationPlanTestDefinition>(
		CreatePackage(*(Root / TEXT("Collision/DA_Collision"))), TEXT("DA_Collision"), RF_Public | RF_Standalone);
	FAssetRegistryModule::AssetCreated(Collision);
	Assets.Add(Collision);
	const FName TemplateName(TEXT("PackageRecoveryFixture"));
	FGuid FixturePublicationId;
	ON_SCOPE_EXIT
	{
		AssetCreation::FailNextSaveForPackage.Reset();
		if (FixturePublicationId.IsValid())
		{
			FString CleanupError;
			const bool bRemoved = FAssetCreationPlan::RemoveReference(FixturePublicationId, CleanupError);
			TestTrue(TEXT("Remove the fixture publication: ") + CleanupError, bRemoved);
		}
		FAssetCreationPlan::Unregister(TemplateName);
		ObjectTools::DeleteObjectsUnchecked(Assets);
	};
	FString Result;
	for (UObject* Asset : {Target->First.Get(), Target->Last.Get(), Target, Collision})
		if (!TestTrue(TEXT("Fixture package saved"), FVoxelEditorAssetIO::Save(Asset, Result))) return false;
	FAssetCreationTemplate Template;
	Template.Name = TemplateName;
	Template.Root = Root;
	Template.DefinitionClass = UAssetCreationPlanTestDefinition::StaticClass();
	Template.Fields = {TEXT("FirstValue"), TEXT("LastValue")};
	Template.CollectOutputs = [](const UObject& Object, TArray<FString>& Outputs)
	{
		const auto& Definition = *CastChecked<UAssetCreationPlanTestDefinition>(&Object);
		if (Definition.First) Outputs.AddUnique(Definition.First->GetOutermost()->GetName());
	};
	Template.FieldOwner = [](UObject& Object, FName Field) -> UObject*
	{
		const UAssetCreationPlanTestDefinition& Definition = *CastChecked<UAssetCreationPlanTestDefinition>(&Object);
		return Field == TEXT("FirstValue") ? Definition.First.Get() : Definition.Last.Get();
	};
	if (!TestTrue(TEXT("Fixture template registered"), FAssetCreationPlan::Register(MoveTemp(Template)))) return false;
	FAssetCreationRequest CollisionRequest;
	CollisionRequest.Template = TemplateName;
	CollisionRequest.Name = TEXT("Collision");
	CollisionRequest.RelativePath = TEXT("Collision");
	FAssetCreationPlan CollisionPlan;
	TestFalse(TEXT("A new publication cannot reuse an occupied target path"), FAssetCreationPlan::Preview(CollisionRequest, CollisionPlan, Result));
	TestTrue(TEXT("Collision reports the occupied path"), Result.Contains(TEXT("Create target name conflicts")));
	FAssetCreationRequest Request;
	Request.Template = TemplateName;
	Request.RequestId = FGuid::NewGuid();
	Request.Target = FSoftObjectPath(Target);
	Request.Fields.Add(TEXT("FirstValue"), TEXT("11"));
	Request.Fields.Add(TEXT("LastValue"), TEXT("22"));
	Request.Overwrite = {TEXT("FirstValue"), TEXT("LastValue")};
	const FString FirstPackage = Target->First->GetOutermost()->GetName();
	const FString LastPackage = Target->Last->GetOutermost()->GetName();
	FAssetCreationPlan Plan;
	Request.Source = FSoftObjectPath(Root + TEXT("/Missing.Missing"));
	TestFalse(TEXT("Missing source rejected before any target write"), FAssetCreationPlan::Preview(Request, Plan, Result));
	TestTrue(TEXT("Error locates the missing source"), Result.Contains(Request.Source.ToString()));
	Request.Source.Reset();
	const bool bReady = FAssetCreationPlan::Preview(Request, Plan, Result);
	if (!TestTrue(TEXT("Ready to publish three packages: ") + Result, bReady)) return false;
	FixturePublicationId = Plan.Request.PublicationId;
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
	// A normal UE move updates native references but leaves the original package in string metadata.
	FMetaData& Metadata = Target->GetOutermost()->GetMetaData();
	const FName OutputKey(TEXT("AssetCreatorOutputPackages"));
	Metadata.SetValue(Target, OutputKey, *(Root / TEXT("Old/Unknown")));
	TestFalse(TEXT("Missing historical output is rejected at preview"), FAssetCreationPlan::Preview(Request, Plan, Result));
	const FString Old = Root / TEXT("Old/First");
	Metadata.SetValue(Target, OutputKey, *Old);
	if (!FVoxelEditorAssetIO::Save(Target, Result)) { AddError(Result); return false; }
	if (!FAssetCreationPlan::Preview(Request, Plan, Result)) { AddError(Result); return false; }
	TestTrue(TEXT("Preview maps only the moved output"), Plan.bRepairOutputMetadata &&
		Plan.HistoricalOutputs.Contains(FirstPackage) && !Plan.HistoricalOutputs.Contains(Old));
	TestEqual(TEXT("Preview leaves metadata unchanged"), Metadata.GetValue(Target, OutputKey), Old);
	Packages.Reset();
	if (!Plan.Execute(Result, &Packages)) { AddError(Result); return false; }
	TestTrue(TEXT("Only current path is cold read"), Packages.Contains(FirstPackage) && !Packages.Contains(Old));
	TestEqual(TEXT("Repaired output metadata"), Metadata.GetValue(Target, OutputKey), FirstPackage);
	TestTrue(TEXT("Retry no longer needs migration"), FAssetCreationPlan::Preview(Request, Plan, Result) && !Plan.bRepairOutputMetadata);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetPublicationPresetTest, "WHFramework.Asset.Creator.PresetRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FAssetPublicationPresetTest::RunTest(const FString& Parameters)
{
	const FName TemplateName(TEXT("PublicationPresetTest"));
	const FName FieldName(TEXT("Label"));
	FAssetCreationTemplate Template;
	Template.Name = TemplateName;
	Template.Root = TEXT("/Game/Automation");
	Template.DefinitionClass = UAssetCreationPlanTestDefinition::StaticClass();
	Template.Fields = {FieldName};
	if (!TestTrue(TEXT("Register fixture publication template"), FAssetCreationPlan::Register(MoveTemp(Template))))
	{
		return false;
	}

	const FString Path = FPaths::CreateTempFilename(*FPaths::ProjectSavedDir(), TEXT("PublicationPreset"), TEXT(".json"));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().Delete(*Path);
		FAssetCreationPlan::Unregister(TemplateName);
	};

	FAssetCreationRequest Source;
	Source.Template = TemplateName;
	Source.Name = TEXT("Original");
	Source.Fields.Add(FieldName, TEXT("Preset value"));
	FAssetCreationRequest Destination;
	Destination.Template = TemplateName;
	Destination.Name = TEXT("Destination");
	Destination.RelativePath = TEXT("Existing/Folder");
	Destination.Slots.Add(FieldName);
	Destination.KeepCurrent.Add(FieldName);
	const TArray<FName> RegisteredTemplates = FAssetCreationPlan::GetTemplates();
	FString Error;
	if (!TestTrue(TEXT("Export field-only preset without a source"), FAssetCreationPlan::ExportPreset(Source, Path, Error)) ||
		!TestTrue(TEXT("Import field-only preset without a source"), FAssetCreationPlan::ImportPreset(Destination, Path, Error)))
	{
		AddError(Error);
		return false;
	}

	TestEqual(TEXT("Apply the saved field"), Destination.Fields.FindRef(FieldName), FString(TEXT("Preset value")));
	TestFalse(TEXT("Remove the conflicting product binding"), Destination.Slots.Contains(FieldName));
	TestFalse(TEXT("Remove the conflicting keep-current override"), Destination.KeepCurrent.Contains(FieldName));
	TestEqual(TEXT("Keep the destination name"), Destination.Name, FString(TEXT("Destination")));
	TestEqual(TEXT("Keep the destination directory"), Destination.RelativePath, FString(TEXT("Existing/Folder")));
	TestTrue(TEXT("Preset does not add a publication template"), FAssetCreationPlan::GetTemplates() == RegisteredTemplates);

	Source.SourceParameters = TEXT("{\"bIncludeAnimations\":false}");
	Destination.Source = FSoftObjectPath(TEXT("/Game/Automation/OtherSource.OtherSource"));
	if (!TestTrue(TEXT("Export source parameters with fields"), FAssetCreationPlan::ExportPreset(Source, Path, Error)) ||
		!TestTrue(TEXT("Import source parameters with fields"), FAssetCreationPlan::ImportPreset(Destination, Path, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Round-trip source parameters"), Destination.SourceParameters, Source.SourceParameters);
	return true;
}

#endif
