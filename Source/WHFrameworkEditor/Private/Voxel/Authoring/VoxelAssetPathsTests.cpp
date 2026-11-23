#include "Misc/AutomationTest.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "UObject/Package.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetPreset.h"
#include "Asset/Creator/AssetCreator.h"
#include "Voxel/Authoring/SVoxelPresetPartOptions.h"

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetManagedPathsTest, "WHFramework.VoxelAsset.ManagedPaths", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetRecoveryPathGuardTest, "WHFramework.VoxelAsset.Recovery.PathGuard", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPublicationPathTest, "WHFramework.VoxelAsset.Publication.SourceMount", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPublicationAdapterTest, "WHFramework.VoxelAsset.Publication.AdapterDispatch", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetRelocationPlanGuardTest, "WHFramework.VoxelAsset.Relocation.PlanGuard", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPresetPartOptionsTest, "WHFramework.VoxelAsset.Preset.PartOptions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAutoBindBoneFilterTest, "WHFramework.VoxelAsset.AutoBind.BoneFilter", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetAutoBindBranchTest, "WHFramework.VoxelAsset.AutoBind.BranchSegments", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetAutoBindBranchTest::RunTest(const FString& Parameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelAutoBindTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(Package, TEXT("Source"));
	Asset->InitializeNewAsset();
	auto AddBone = [Asset](const FName Name, const FGuid& Parent, const FVector& Translation)
	{
		FAnimationAuthoringBone& Bone = Asset->Data.Bones.AddDefaulted_GetRef();
		Bone.Id = FGuid::NewGuid();
		Bone.Name = Name;
		Bone.Parent = Parent;
		Bone.LocalTransform.SetTranslation(Translation);
		return Bone.Id;
	};
	const FGuid Root = AddBone(TEXT("root"), FGuid(), FVector::ZeroVector);
	const FGuid Upper = AddBone(TEXT("upper"), Root, FVector(10, 10, 0));
	const FGuid Lower = AddBone(TEXT("lower"), Root, FVector(10, -10, 0));
	AddBone(TEXT("end"), Upper, FVector(-1, -8, 0));
	const FGuid Distant = AddBone(TEXT("distant"), Lower, FVector(100, 100, 0));
	FVoxelAssetPart& Part = Asset->Data.Parts[0];
	Part.CellSizeCm = 1.f;
	for (const FIntVector Position : {FIntVector(9, 0, 0), FIntVector(5, 5, 0)})
	{
		FVoxelAssetCell& Cell = Part.Cells.AddDefaulted_GetRef();
		Cell.Position = Position;
		Cell.Palette = Asset->Data.Palette[0].Id;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::AutoBind;
	Edit.Target = Part.Id;
	Edit.Count = 1;
	FVoxelAssetData Candidate;
	FString Error;
	if (!TestTrue(TEXT("A branching skeleton can bind cells"), FVoxelAssetEditing::Stage(Asset->Data, {Edit}, Candidate, Error)))
	{
		AddError(Error);
		return false;
	}
	const FVoxelAssetCell* Between = Candidate.Parts[0].Cells.FindByPredicate([](const FVoxelAssetCell& Cell) { return Cell.Position == FIntVector(9, 0, 0); });
	const FVoxelAssetCell* OnBranch = Candidate.Parts[0].Cells.FindByPredicate([](const FVoxelAssetCell& Cell) { return Cell.Position == FIntVector(5, 5, 0); });
	if (TestNotNull(TEXT("The cell between branches remains"), Between) && TestEqual(TEXT("The cell has one influence"), Between->Weights.Num(), 1))
	{
		TestNotEqual(TEXT("No imaginary averaged segment attracts the cell"), Between->Weights[0].Bone, Root);
	}
	if (TestNotNull(TEXT("The cell on a branch remains"), OnBranch) && TestEqual(TEXT("The branch cell has one influence"), OnBranch->Weights.Num(), 1))
	{
		TestEqual(TEXT("An actual branch still influences nearby cells"), OnBranch->Weights[0].Bone, Root);
	}
	Edit.Count = 4;
	if (TestTrue(TEXT("The four closest bones can bind the part"), FVoxelAssetEditing::Stage(Asset->Data, {Edit}, Candidate, Error)))
	{
		Between = Candidate.Parts[0].Cells.FindByPredicate([](const FVoxelAssetCell& Cell) { return Cell.Position == FIntVector(9, 0, 0); });
		if (TestNotNull(TEXT("The bound cell remains"), Between) && TestEqual(TEXT("The maximum four influences are kept"), Between->Weights.Num(), 4))
		{
			TestFalse(TEXT("The distant fifth bone is excluded"), Between->Weights.ContainsByPredicate([Distant](const FVoxelAssetWeight& Weight) { return Weight.Bone == Distant; }));
			float Total = 0.f;
			for (const FVoxelAssetWeight& Weight : Between->Weights) Total += Weight.Weight;
			TestTrue(TEXT("The selected weights are normalized"), FMath::IsNearlyEqual(Total, 1.f));
		}
	}
	else
	{
		AddError(Error);
	}
	return true;
}

bool FVoxelAssetAutoBindBoneFilterTest::RunTest(const FString& Parameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelAutoBindTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(Package, TEXT("Source"));
	Asset->InitializeNewAsset();
	FAnimationAuthoringBone& Root = Asset->Data.Bones.AddDefaulted_GetRef();
	Root.Id = FGuid::NewGuid();
	Root.Name = TEXT("root");
	const FGuid RootId = Root.Id;
	FAnimationAuthoringBone& Helper = Asset->Data.Bones.AddDefaulted_GetRef();
	Helper.Id = FGuid::NewGuid();
	Helper.Name = TEXT("helper");
	Helper.Parent = RootId;
	const FGuid HelperId = Helper.Id;
	FVoxelAssetPart& Part = Asset->Data.Parts[0];
	FVoxelAssetCell& Cell = Part.Cells.AddDefaulted_GetRef();
	Cell.Palette = Asset->Data.Palette[0].Id;
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::AutoBind;
	Edit.Target = Part.Id;
	Edit.Count = 2;
	Edit.InfluenceBones.Add(RootId);
	FVoxelAssetData Candidate;
	FString Error;
	if (!TestTrue(TEXT("The selected bones can bind the part"), FVoxelAssetEditing::Stage(Asset->Data, {Edit}, Candidate, Error)))
	{
		AddError(Error);
		return false;
	}
	const TArray<FVoxelAssetWeight>& Weights = Candidate.Parts[0].Cells[0].Weights;
	if (TestEqual(TEXT("Only the selected bone is used"), Weights.Num(), 1))
	{
		TestEqual(TEXT("The helper receives no influence"), Weights[0].Bone, RootId);
	}
	Edit.InfluenceBones.Add(HelperId);
	Edit.InfluenceBones.Add(HelperId);
	TestFalse(TEXT("Duplicate selected bones are rejected"), FVoxelAssetEditing::Stage(Asset->Data, {Edit}, Candidate, Error));
	Edit.InfluenceBones = {FGuid::NewGuid()};
	TestFalse(TEXT("Unknown selected bones are rejected"), FVoxelAssetEditing::Stage(Asset->Data, {Edit}, Candidate, Error));
	return true;
}

bool FVoxelAssetPresetPartOptionsTest::RunTest(const FString& Parameters)
{
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* TemplatePackage = CreatePackage(*(TEXT("/Game/VoxelPresetTests/Template_") + Suffix));
	UPackage* TargetPackage = CreatePackage(*(TEXT("/Game/VoxelPresetTests/Target_") + Suffix));
	UVoxelAsset* Template = NewObject<UVoxelAsset>(TemplatePackage, TEXT("Template"));
	UVoxelAsset* Target = NewObject<UVoxelAsset>(TargetPackage, TEXT("Target"));
	Template->InitializeNewAsset();
	Target->InitializeNewAsset();
	for (const FName Name : {FName(TEXT("HairShort")), FName(TEXT("HairLong"))})
	{
		FVoxelAssetPart& Part = Template->Data.Parts.AddDefaulted_GetRef();
		Part.Id = FGuid::NewGuid();
		Part.Name = Name;
		FVoxelAssetCell& Cell = Part.Cells.AddDefaulted_GetRef();
		Cell.Palette = Template->Data.Palette[0].Id;
	}
	UVoxelAssetPreset* Preset = NewObject<UVoxelAssetPreset>(GetTransientPackage());
	Preset->TemplateAsset = Template;
	FVoxelPresetPartParameter& Parameter = Preset->PartParameters.AddDefaulted_GetRef();
	Parameter.Name = TEXT("Hair");
	Parameter.DefaultOption = TEXT("Short");
	FVoxelPresetPartOption& Short = Parameter.Options.AddDefaulted_GetRef();
	Short.Name = TEXT("Short");
	Short.PartNames.Add(TEXT("HairShort"));
	FVoxelPresetPartOption& Long = Parameter.Options.AddDefaulted_GetRef();
	Long.Name = TEXT("Long");
	Long.PartNames.Add(TEXT("HairLong"));

	FVoxelAssetData Candidate;
	FString Error;
	TMap<FName, FName> Choices;
	Choices.Add(TEXT("Hair"), TEXT("Long"));
	if (!TestTrue(TEXT("A valid selection generates a candidate"), FVoxelAssetEditing::BuildPresetCandidate(*Target, *Preset, {}, Candidate, Error, &Choices)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Both alternatives remain editable"), Candidate.Parts.Num(), Template->Data.Parts.Num());
	const FVoxelAssetPart* ShortPart = Candidate.Parts.FindByPredicate([](const FVoxelAssetPart& Part) { return Part.Name == TEXT("HairShort"); });
	const FVoxelAssetPart* LongPart = Candidate.Parts.FindByPredicate([](const FVoxelAssetPart& Part) { return Part.Name == TEXT("HairLong"); });
	if (!TestNotNull(TEXT("Short part remains"), ShortPart) || !TestNotNull(TEXT("Long part remains"), LongPart)) return false;
	TestFalse(TEXT("Unselected part is hidden"), ShortPart->bVisible);
	TestTrue(TEXT("Selected part is visible"), LongPart->bVisible);
	TestEqual(TEXT("Hidden part retains its cells"), ShortPart->Cells.Num(), 1);
	TestTrue(TEXT("The template remains unchanged"), Template->Data.Parts[1].bVisible && Template->Data.Parts[2].bVisible);
	Target->Data = Candidate;
	TSharedRef<SVoxelPresetPartOptions> PartOptions = SNew(SVoxelPresetPartOptions);
	PartOptions->SetPreset(Preset, false, &Target->Data);
	TestEqual(TEXT("The current part choice is selected"), PartOptions->GetChoices().FindRef(TEXT("Hair")), FName(TEXT("Long")));
	Target->Data.Parts[1].bVisible = true;
	PartOptions->SetPreset(Preset, false, &Target->Data);
	TestTrue(TEXT("A custom combination keeps its current state"), PartOptions->GetChoices().FindRef(TEXT("Hair")).IsNone());
	if (TestTrue(TEXT("Keeping a custom combination creates a candidate"), FVoxelAssetEditing::BuildPresetCandidate(*Target, *Preset, {}, Candidate, Error, &PartOptions->GetChoices(), true)))
	{
		TestTrue(TEXT("The first custom part stays visible"), Candidate.Parts[1].bVisible);
		TestTrue(TEXT("The second custom part stays visible"), Candidate.Parts[2].bVisible);
	}
	FVoxelAssetCell& HandEdit = Target->Data.Parts[0].Cells.AddDefaulted_GetRef();
	HandEdit.Palette = Target->Data.Palette[0].Id;
	HandEdit.Position = FIntVector(2, 3, 4);
	Choices[TEXT("Hair")] = TEXT("Short");
	if (TestTrue(TEXT("Parameters can be applied to the current model"), FVoxelAssetEditing::BuildPresetCandidate(*Target, *Preset, {}, Candidate, Error, &Choices, true)))
	{
		if (TestEqual(TEXT("The hand-edited cell is retained"), Candidate.Parts[0].Cells.Num(), 1))
		{
			TestEqual(TEXT("The hand-edited position is retained"), Candidate.Parts[0].Cells[0].Position, FIntVector(2, 3, 4));
		}
		const FVoxelAssetPart* NewShort = Candidate.Parts.FindByPredicate([](const FVoxelAssetPart& Part) { return Part.Name == TEXT("HairShort"); });
		if (TestNotNull(TEXT("Current model part remains"), NewShort)) TestTrue(TEXT("The new part choice is applied"), NewShort->bVisible);
	}
	Choices[TEXT("Hair")] = TEXT("Missing");
	TestFalse(TEXT("An unknown option is rejected"), FVoxelAssetEditing::BuildPresetCandidate(*Target, *Preset, {}, Candidate, Error, &Choices));
	if (TestTrue(TEXT("The configured default is accepted"), FVoxelAssetEditing::BuildPresetCandidate(*Target, *Preset, {}, Candidate, Error)))
	{
		const FVoxelAssetPart* DefaultShort = Candidate.Parts.FindByPredicate([](const FVoxelAssetPart& Part) { return Part.Name == TEXT("HairShort"); });
		const FVoxelAssetPart* DefaultLong = Candidate.Parts.FindByPredicate([](const FVoxelAssetPart& Part) { return Part.Name == TEXT("HairLong"); });
		if (TestNotNull(TEXT("Default short part exists"), DefaultShort) && TestNotNull(TEXT("Default long part exists"), DefaultLong))
		{
			TestTrue(TEXT("Default part is visible"), DefaultShort->bVisible);
			TestFalse(TEXT("Other part is hidden by default"), DefaultLong->bVisible);
		}
	}
	FVoxelPresetPartParameter& Overlap = Preset->PartParameters.AddDefaulted_GetRef();
	Overlap.Name = TEXT("Hat");
	Overlap.DefaultOption = TEXT("On");
	FVoxelPresetPartOption& On = Overlap.Options.AddDefaulted_GetRef();
	On.Name = TEXT("On");
	On.PartNames.Add(TEXT("HairLong"));
	TestFalse(TEXT("Different parameters cannot control the same part"), FVoxelAssetEditing::BuildPresetCandidate(*Target, *Preset, {}, Candidate, Error));
	return true;
}

bool FVoxelAssetRelocationPlanGuardTest::RunTest(const FString& Parameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/WHFramework/VoxelRelocationTests/") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	UVoxelAsset* Source = NewObject<UVoxelAsset>(Package, TEXT("Source"));
	Source->InitializeNewAsset();
	const FString Invalid = TEXT("/Game/Nested/__ExternalAsset__/Voxels/") + Source->Data.Id.ToString(EGuidFormats::Digits);
	Source->Data.Paths.Meshes = Invalid;
	Source->Data.Paths.Materials = Invalid;
	Source->Data.Paths.Animations = Invalid;
	Source->Data.Paths.Textures = Invalid;
	Source->Data.Paths.DataAssets = Invalid;
	Source->Data.Paths.IconSources = Invalid;
	TMap<FSoftObjectPath, FString> Destinations;
	FString Error;
	TestFalse(TEXT("An identity directory nested under an arbitrary folder is rejected"), FVoxelAssetEditing::PlanManagedRelocation(*Source, Destinations, Error));
	TestTrue(TEXT("A rejected plan contains no destinations"), Destinations.IsEmpty());
	return true;
}

bool FVoxelAssetPublicationAdapterTest::RunTest(const FString& Parameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelPublicationTests/Adapter_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	UVoxelAsset* Source = NewObject<UVoxelAsset>(Package, TEXT("Source"));
	Source->InitializeNewAsset();
	int32 Calls = 0;
	const bool bRegistered = FAssetCreator::RegisterAdapter(UVoxelAsset::StaticClass(), [&Calls](UVoxelAsset& InSource, FString& OutReport)
	{
		++Calls;
		OutReport = InSource.GenericPublication.TargetAsset ? TEXT("bound") : TEXT("unbound");
		return true;
	});
	if (!TestTrue(TEXT("Register the source adapter"), bRegistered)) return false;
	ON_SCOPE_EXIT { FAssetCreator::UnregisterAdapter(UVoxelAsset::StaticClass()); };
	TestFalse(TEXT("A second adapter cannot silently replace the first"), FAssetCreator::RegisterAdapter(UVoxelAsset::StaticClass(), [](UVoxelAsset&, FString&) { return true; }));
	FString Report;
	TestTrue(TEXT("An unbound source reaches the adapter"), FAssetCreator::Publish(*Source, Report));
	TestEqual(TEXT("Unbound state reaches the adapter"), Report, FString(TEXT("unbound")));
	Source->GenericPublication.TargetAsset = NewObject<UVoxelAssetPublication>(GetTransientPackage());
	TestTrue(TEXT("A bound source reaches the same adapter"), FAssetCreator::Publish(*Source, Report));
	TestEqual(TEXT("Bound state reaches the adapter"), Report, FString(TEXT("bound")));
	TestEqual(TEXT("Both publications were dispatched"), Calls, 2);
	return true;
}

bool FVoxelAssetPublicationPathTest::RunTest(const FString& Parameters)
{
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* ProjectPackage = CreatePackage(*(TEXT("/Game/VoxelPublicationTests/") + Id));
	UPackage* PluginPackage = CreatePackage(*(TEXT("/WHFramework/VoxelPublicationTests/") + Id));
	UVoxelAsset* Project = NewObject<UVoxelAsset>(ProjectPackage, *Id);
	UVoxelAsset* Plugin = NewObject<UVoxelAsset>(PluginPackage, *Id);
	Project->InitializeNewAsset();
	Plugin->InitializeNewAsset();
	Project->GenericPublication.AssetName = TEXT("VA_Sword");
	Plugin->GenericPublication.AssetName = TEXT("VA_Sword");
	Project->GenericPublication.RelativePath = TEXT("Weapon/Sword");
	Plugin->GenericPublication.RelativePath = TEXT("Weapon/Sword");
	const FString ProjectPath = FAssetCreator::GetTargetPackage(*Project);
	const FString PluginPath = FAssetCreator::GetTargetPackage(*Plugin);
	TestTrue(TEXT("Project target uses project content"), Project->IsPublicationPath(ProjectPath));
	TestTrue(TEXT("Plugin target uses plugin content"), Plugin->IsPublicationPath(PluginPath));
	TestTrue(TEXT("Name, relative category and prefix are applied"), PluginPath.EndsWith(TEXT("/Weapon/Sword/Sword/DA_Sword")));
	TestFalse(TEXT("Plugin target cannot be written to project content"), Plugin->IsPublicationPath(ProjectPath));
	Plugin->GenericPublication.RelativePath = TEXT("../Invalid");
	TestTrue(TEXT("Parent traversal is rejected"), FAssetCreator::GetTargetPackage(*Plugin).IsEmpty());
	Plugin->GenericPublication.TargetAsset = NewObject<UVoxelAssetPublication>(GetTransientPackage());
	UPackage* CopyPackage = CreatePackage(*(TEXT("/WHFramework/VoxelPublicationTests/Copy_") + Id));
	UVoxelAsset* Copy = DuplicateObject<UVoxelAsset>(Plugin, CopyPackage, *(TEXT("Copy_") + Id));
	TestNull(TEXT("Duplicating a source clears the original publication target"), Copy->GenericPublication.TargetAsset.Get());
	TestEqual(TEXT("Duplicating a source retains its target class"), Copy->GenericPublication.AssetClass.Get(), UVoxelAssetPublication::StaticClass());
	return true;
}

bool FVoxelAssetRecoveryPathGuardTest::RunTest(const FString& Parameters)
{
	const FString Id = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* Package = CreatePackage(*(TEXT("/Game/DataAssets/Voxel/Test/Recovery_") + Id));
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(Package, TEXT("Source"));
	Asset->InitializeNewAsset();
	FString Error;
	const FString RecoveryFilename = FPaths::ProjectSavedDir() / TEXT("Voxels") / Asset->Data.Id.ToString(EGuidFormats::Digits) / TEXT("Recovery.json");
	const FString Filename = FPaths::ProjectSavedDir() / TEXT("Automation/VoxelRecoveryPathGuard") / (Id + TEXT(".json"));
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
	TestTrue(TEXT("Write a restorable snapshot"), FVoxelAssetEditing::ExportJson(*Asset, Filename, Error));
	FString Original;
	TestTrue(TEXT("Read the original snapshot"), FFileHelper::LoadFileToString(Original, *Filename));
	const FString Materials = Asset->Data.Paths.Materials;
	Asset->Data.Paths.Materials = TEXT("/Game/Invalid");
	TestFalse(TEXT("Reject a recovery snapshot with a foreign output path"), FVoxelAssetEditing::SaveRecovery(*Asset, Error));
	TestTrue(TEXT("The failure identifies the output path problem"), Error.Contains(TEXT("source module")));
	TestFalse(TEXT("The rejected recovery was not written"), IFileManager::Get().FileExists(*RecoveryFilename));
	FString AfterFailure;
	TestTrue(TEXT("The previous snapshot remains readable"), FFileHelper::LoadFileToString(AfterFailure, *Filename));
	TestEqual(TEXT("The previous snapshot remains unchanged"), AfterFailure, Original);
	Asset->Data.Paths.Materials = Materials;
	TestTrue(TEXT("The retained snapshot remains restorable"), FVoxelAssetEditing::ImportJson(*Asset, Filename, Error));
	IFileManager::Get().Delete(*Filename);
	return true;
}

bool FVoxelAssetManagedPathsTest::RunTest(const FString& Parameters)
{
	UPackage* ProjectPackage = CreatePackage(TEXT("/Game/VoxelAssetPathTests/Source"));
	UVoxelAsset* ProjectAsset = NewObject<UVoxelAsset>(ProjectPackage, TEXT("Source"));
	ProjectAsset->Data.Id = FGuid::NewGuid();
	ProjectAsset->SetManagedPaths(ProjectAsset->Data, TEXT("Object/Furniture"));
	FString Error;
	TestTrue(TEXT("Project outputs match the source mount"), FVoxelAssetEditing::ValidateManagedPaths(*ProjectAsset, Error));
	FVoxelAssetData MissingIdentity = ProjectAsset->Data;
	MissingIdentity.Id.Invalidate();
	ProjectAsset->SetManagedPaths(MissingIdentity);
	TestFalse(TEXT("A zero GUID cannot identify a generated asset directory"), FVoxelAssetEditing::ValidateManagedPaths(*ProjectAsset, MissingIdentity, Error));
	TestEqual(TEXT("Materials use the source identity directory"), ProjectAsset->Data.Paths.Materials, FString(TEXT("/Game/__ExternalAsset__/Voxels/")) + ProjectAsset->Data.Id.ToString(EGuidFormats::Digits));
	ProjectAsset->Data.Name = TEXT("PathTest");
	ProjectAsset->Revision = FGuid::NewGuid();
	FVoxelAssetData Candidate = ProjectAsset->Data;
	Candidate.Paths.Materials = TEXT("/WHFramework/Invalid");
	const FGuid OriginalRevision = ProjectAsset->Revision;
	const FString ProjectMaterials = ProjectAsset->Data.Paths.Materials;
	TestFalse(TEXT("An edit cannot commit a foreign output path"), FVoxelAssetEditing::Commit(*ProjectAsset, OriginalRevision, Candidate, FText::FromString(TEXT("Configure Output Paths")), Error));
	TestTrue(TEXT("The rejected edit explains the managed path constraint"), Error.Contains(TEXT("source module")));
	TestEqual(TEXT("A rejected output path leaves the source unchanged"), ProjectAsset->Data.Paths.Materials, ProjectMaterials);
	TestEqual(TEXT("A rejected output path leaves the revision unchanged"), ProjectAsset->Revision, OriginalRevision);

	UPackage* PluginPackage = CreatePackage(TEXT("/WHFramework/VoxelAssetPathTests/Source"));
	UVoxelAsset* PluginAsset = NewObject<UVoxelAsset>(PluginPackage, TEXT("Source"));
	PluginAsset->Data.Id = FGuid::NewGuid();
	PluginAsset->SetManagedPaths(PluginAsset->Data);
	TestEqual(TEXT("Plugin outputs use the plugin identity directory"), PluginAsset->Data.Paths.Textures, FString(TEXT("/WHFramework/__ExternalAsset__/Voxels/")) + PluginAsset->Data.Id.ToString(EGuidFormats::Digits));
	TestTrue(TEXT("Plugin outputs validate"), FVoxelAssetEditing::ValidateManagedPaths(*PluginAsset, Error));
	TestEqual(TEXT("Project publication base uses project mount"), ProjectAsset->ResolvePublicationRoot(TEXT("/Game/DataAssets")), FString(TEXT("/Game/DataAssets")));
	TestEqual(TEXT("Plugin publication base uses plugin mount"), PluginAsset->ResolvePublicationRoot(TEXT("/Game/DataAssets")), FString(TEXT("/WHFramework/DataAssets")));
	TestTrue(TEXT("Plugin publication path is valid"), PluginAsset->IsPublicationPath(TEXT("/WHFramework/DataAssets/Example")));
	TestFalse(TEXT("Plugin source rejects project publication path"), PluginAsset->IsPublicationPath(TEXT("/Game/DataAssets/Example")));
	TestFalse(TEXT("Publication excludes external assets root"), PluginAsset->IsPublicationPath(TEXT("/WHFramework/__ExternalAsset__")));
	TestFalse(TEXT("Publication excludes external assets children"), PluginAsset->IsPublicationPath(TEXT("/WHFramework/__ExternalAsset__/Voxels/Example")));
	TestTrue(TEXT("A foreign configured root is rejected"), PluginAsset->ResolvePublicationRoot(TEXT("/Other/DataAssets")).IsEmpty());
	const FString OriginalMaterials = PluginAsset->Data.Paths.Materials;
	PluginAsset->Data.Paths.Materials += TEXT("_OtherSource");
	TestFalse(TEXT("A source identity must be a complete directory component"), FVoxelAssetEditing::ValidateManagedPaths(*PluginAsset, Error));
	PluginAsset->Data.Paths.Materials = OriginalMaterials;
	PluginAsset->Data.Paths.Materials = ProjectAsset->Data.Paths.Materials;
	TestFalse(TEXT("A project output cannot be used by a plugin source"), FVoxelAssetEditing::ValidateManagedPaths(*PluginAsset, Error));

	UPackage* CopyPackage = CreatePackage(TEXT("/Game/VoxelAssetPathTests/Copy"));
	UVoxelAsset* Copy = DuplicateObject<UVoxelAsset>(ProjectAsset, CopyPackage, TEXT("Copy"));
	TestNotEqual(TEXT("A duplicated source receives a new identity"), Copy->Data.Id, ProjectAsset->Data.Id);
	TestNotEqual(TEXT("A duplicated source receives independent output paths"), Copy->Data.Paths.Meshes, ProjectAsset->Data.Paths.Meshes);
	TestTrue(TEXT("The duplicate's paths validate"), FVoxelAssetEditing::ValidateManagedPaths(*Copy, Error));
	TestTrue(TEXT("Duplicating uses the new source identity"), Copy->Data.Paths.Meshes.EndsWith(Copy->Data.Id.ToString(EGuidFormats::Digits)));
	UPackage* CrossMountPackage = CreatePackage(TEXT("/WHFramework/VoxelAssetPathTests/CrossMount"));
	UVoxelAsset* CrossMountCopy = DuplicateObject<UVoxelAsset>(ProjectAsset, CrossMountPackage, TEXT("CrossMount"));
	TestTrue(TEXT("A cross-mount copy uses the new mount"), CrossMountCopy->Data.Paths.Materials.StartsWith(TEXT("/WHFramework/__ExternalAsset__/Voxels/")));
	TestTrue(TEXT("A cross-mount copy's paths validate"), FVoxelAssetEditing::ValidateManagedPaths(*CrossMountCopy, Error));
	return true;
}
#endif
