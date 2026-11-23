#include "Voxel/Authoring/SVoxelAssetPreset.h"

#include "Editor.h"
#include "IDetailsView.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetPreset.h"
#include "Voxel/Authoring/VoxelAssetPresetCreation.h"
#include "Voxel/Authoring/SVoxelPresetPartOptions.h"
#include "Asset/Creator/AssetCreator.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "Voxel/Authoring/VoxelAssetReferences.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Text/STextBlock.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "UObject/Package.h"
#endif

#define LOCTEXT_NAMESPACE "VoxelAssetPreset"

TArray<UClass*> UVoxelAssetPresetOptions::GetPublicationAssetClasses() const
{
	return FAssetCreator::GetPublicationAssetClasses();
}

void SVoxelAssetPreset::Construct(const FArguments& InArgs)
{
	Asset = InArgs._Asset;
	GEditor->RegisterForUndo(this);
	OnSourceChanged = InArgs._OnSourceChanged;
	OnPreviewPreset = InArgs._OnPreviewPreset;
	CanEditAsset = InArgs._CanEditAsset;
	Options.Reset(NewObject<UVoxelAssetPresetOptions>(GetTransientPackage(), NAME_None, RF_Transient));
	if (Asset.IsValid())
	{
		LoadedPublication = Asset->GenericPublication;
		Options->Publication = LoadedPublication;
	}
	FDetailsViewArgs DetailArgs;
	DetailArgs.bHideSelectionTip = true;
	Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(DetailArgs);
	FVoxelAssetReferences::Register(*Details, UVoxelAssetPresetOptions::StaticClass(), Asset.Get());
	Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateSP(this, &SVoxelAssetPreset::IsPropertyVisible));
	Details->SetObject(Options.Get());
	ChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddSP(this, &SVoxelAssetPreset::HandleChanged);
	Status = LOCTEXT("Ready", "Choose a preset or open Asset Creator for the saved build.");
	ChildSlot
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot()[SNew(SBox).IsEnabled(this, &SVoxelAssetPreset::CanEdit)[Details.ToSharedRef()]]
		+ SScrollBox::Slot()
		[
			SNew(SBox).IsEnabled(this, &SVoxelAssetPreset::CanEdit)
			[
				SAssignNew(PartOptions, SVoxelPresetPartOptions)
				.OnChanged(FSimpleDelegate::CreateLambda([this]() { OnPreviewPreset.ExecuteIfBound(nullptr); }))
			]
		]
		+ SScrollBox::Slot().Padding(4)
		[
			SNew(SButton).Text(LOCTEXT("CreatePreset", "Create Preset From Source"))
			.IsEnabled(this, &SVoxelAssetPreset::CanEdit)
			.OnClicked(this, &SVoxelAssetPreset::CreatePreset)
		]
		+ SScrollBox::Slot().Padding(4)
		[
			SNew(SCheckBox)
			.IsChecked_Lambda([this]() { return bApplyToCurrentModel ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
			.OnCheckStateChanged_Lambda([this](ECheckBoxState State)
			{
				bApplyToCurrentModel = State == ECheckBoxState::Checked;
				OnPreviewPreset.ExecuteIfBound(nullptr);
				RefreshPresetOptions(false);
			})
			.ToolTipText(LOCTEXT("CurrentModelHelp", "Apply only the preset's declared parameters to matching parts and colors in the current model."))
			[SNew(STextBlock).Text(LOCTEXT("CurrentModel", "Keep Current Model"))]
		]
		+ SScrollBox::Slot().Padding(4)
		[
			SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]() { return bApplyToCurrentModel ? LOCTEXT("KeepModelHint", "Only matching preset parameters will change.") : LOCTEXT("ReplaceModelHint", "Applying the preset replaces the edited voxel content."); })
		]
		+ SScrollBox::Slot().Padding(4)
		[
			SNew(SButton).Text(LOCTEXT("PreviewPreset", "Preview Preset"))
			.IsEnabled(this, &SVoxelAssetPreset::CanEdit)
			.OnClicked(this, &SVoxelAssetPreset::Preview)
		]
		+ SScrollBox::Slot().Padding(4)
		[
			SNew(SButton).Text(LOCTEXT("ClearPresetPreview", "Clear Preset Preview"))
			.OnClicked(this, &SVoxelAssetPreset::ClearPreview)
		]
		+ SScrollBox::Slot().Padding(4)
		[
			SNew(SButton).Text_Lambda([this]() { return bApplyToCurrentModel ? LOCTEXT("ApplyParameters", "Apply Parameters") : LOCTEXT("Apply", "Apply Preset"); })
			.IsEnabled(this, &SVoxelAssetPreset::CanEdit)
			.OnClicked(this, &SVoxelAssetPreset::Apply)
		]
		+ SScrollBox::Slot().Padding(4)
		[
			SNew(SButton).Text(LOCTEXT("OpenAssetCreator", "Asset Creator"))
			.IsEnabled(this, &SVoxelAssetPreset::CanEdit)
			.OnClicked(this, &SVoxelAssetPreset::Publish)
		]
		+ SScrollBox::Slot().Padding(4)
		[
			SNew(STextBlock).AutoWrapText(true).Text_Lambda([this]() { return Status; })
		]
	];
}

SVoxelAssetPreset::~SVoxelAssetPreset()
{
	OnPreviewPreset.ExecuteIfBound(nullptr);
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(ChangedHandle);
	if (GEditor) GEditor->UnregisterForUndo(this);
}

void SVoxelAssetPreset::PostUndo(bool bSuccess)
{
	if (bSuccess) RefreshBuildReferences();
	if (bSuccess && Options.IsValid() && Options->Preset.Get())
	{
		OnPreviewPreset.ExecuteIfBound(nullptr);
		RefreshPresetOptions(true);
	}
	if (bSuccess && Asset.IsValid() && (!HasPendingPublication() ||
		FVoxelAssetPublicationSettings::StaticStruct()->CompareScriptStruct(&Asset->GenericPublication, &Options->Publication, 0)))
	{
		LoadedPublication = Asset->GenericPublication;
		Options->Publication = LoadedPublication;
		Details->ForceRefresh();
	}
}

void SVoxelAssetPreset::PostRedo(bool bSuccess)
{
	PostUndo(bSuccess);
}

void SVoxelAssetPreset::HandleChanged(UObject* InObject, FPropertyChangedEvent& InEvent)
{
	if (InObject == Asset.Get()) RefreshBuildReferences();
	const UVoxelAssetPreset* Preset = Options->Preset.Get();
	if (Preset && InObject == Preset)
	{
		OnPreviewPreset.ExecuteIfBound(nullptr);
		RefreshPresetOptions(true);
		Status = LOCTEXT("PresetChanged", "The preset changed; review its options and preview again.");
		return;
	}
	if (Preset && InObject == Preset->TemplateAsset.Get())
	{
		OnPreviewPreset.ExecuteIfBound(nullptr);
		Status = LOCTEXT("TemplateChanged", "The preset source changed; save it and preview again.");
	}
	if (InObject == Options.Get() && (Options->Preset != SelectedPreset || InEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UVoxelAssetPresetOptions, Colors) ||
		InEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UVoxelAssetPresetOptions, Colors)))
	{
		OnPreviewPreset.ExecuteIfBound(nullptr);
	}
	if (InObject == Asset.Get() && !HasPendingPublication())
	{
		LoadedPublication = Asset->GenericPublication;
		Options->Publication = LoadedPublication;
		Details->ForceRefresh();
		return;
	}
	if (InObject == Options.Get() && Options->Preset != SelectedPreset)
	{
		SelectedPreset = Options->Preset;
		RefreshPresetOptions(false);
		return;
	}
	if (InObject == Options.Get() && (InEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetPublicationSettings, TargetAsset) ||
		InEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetPublicationSettings, AssetClass)))
	{
		Details->ForceRefresh();
		if (HasPendingPublication()) ApplyPublication();
		return;
	}
	if (InObject == Options.Get() && HasPendingPublication() &&
		(InEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UVoxelAssetPresetOptions, Publication) ||
		 (InEvent.Property && InEvent.Property->GetOwnerStruct() == FVoxelAssetPublicationSettings::StaticStruct())))
	{
		ApplyPublication();
		return;
	}
}

void SVoxelAssetPreset::RefreshBuildReferences()
{
	if (Details.IsValid()) Details->ForceRefresh();
}

void SVoxelAssetPreset::RefreshPresetOptions(bool bPreserveChoices)
{
	const TMap<FName, FLinearColor> Previous = bPreserveChoices ? Options->Colors : TMap<FName, FLinearColor>();
	Options->Colors.Reset();
	const UVoxelAssetPreset* Preset = Options->Preset.LoadSynchronous();
	if (Preset)
	{
		for (const FVoxelPresetColorParameter& Parameter : Preset->ColorParameters)
		{
			if (Parameter.Name.IsNone()) continue;
			const FLinearColor* Existing = Previous.Find(Parameter.Name);
			const FVoxelAssetPalette* Palette = bApplyToCurrentModel && Asset.IsValid() ?
				Asset->Data.Palette.FindByPredicate([&Parameter](const FVoxelAssetPalette& Entry) { return Entry.Name == Parameter.PaletteName; }) : nullptr;
			if (bApplyToCurrentModel && !Palette) continue;
			Options->Colors.Add(Parameter.Name, Existing ? *Existing : Palette ? Palette->Color : Parameter.DefaultColor);
		}
	}
	if (PartOptions.IsValid()) PartOptions->SetPreset(Preset, bPreserveChoices, bApplyToCurrentModel && Asset.IsValid() ? &Asset->Data : nullptr);
	if (!bPreserveChoices && bApplyToCurrentModel && Asset.IsValid())
	{
		SynchronizedColors = Options->Colors;
		SynchronizedPartChoices = PartOptions->GetChoices();
		SynchronizedRevision = Asset->Revision;
	}
	Details->ForceRefresh();
}

bool SVoxelAssetPreset::SynchronizeCurrentOptions()
{
	if (!bApplyToCurrentModel || SynchronizedRevision == Asset->Revision) return true;
	if (Options->Colors.OrderIndependentCompareEqual(SynchronizedColors) &&
		PartOptions->GetChoices().OrderIndependentCompareEqual(SynchronizedPartChoices))
	{
		RefreshPresetOptions(false);
		return true;
	}
	Status = LOCTEXT("CurrentOptionsConflict", "The model changed while preset parameters were being edited. Review the model, then toggle Keep Current Model to reload parameters.");
	OnPreviewPreset.ExecuteIfBound(nullptr);
	return false;
}

bool SVoxelAssetPreset::IsPropertyVisible(const FPropertyAndParent& InProperty) const
{
	if (InProperty.Property.GetFName() != GET_MEMBER_NAME_CHECKED(FVoxelAssetPublicationSettings, AnimationName) ||
		InProperty.Property.GetOwnerStruct() != FVoxelAssetPublicationSettings::StaticStruct()) return true;
	return false;
}

bool SVoxelAssetPreset::CanEdit() const
{
	return Asset.IsValid() && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor &&
		(!CanEditAsset.IsBound() || CanEditAsset.Execute());
}

FReply SVoxelAssetPreset::CreatePreset()
{
	if (!CanEdit()) return FReply::Handled();
	FString Message;
	FVoxelAssetPresetCreation::CreateWithDialog(*Asset.Get(), Message);
	Status = FText::FromString(Message);
	return FReply::Handled();
}

FReply SVoxelAssetPreset::Preview()
{
	return PreviewModel(bApplyToCurrentModel);
}

FReply SVoxelAssetPreset::PreviewModel(bool bUseCurrentSource)
{
	if (!CanEdit()) return FReply::Handled();
	if (bUseCurrentSource && !SynchronizeCurrentOptions()) return FReply::Handled();
	const UVoxelAssetPreset* Preset = Options->Preset.LoadSynchronous();
	if (!Preset)
	{
		Status = LOCTEXT("MissingPreview", "Choose a preset first.");
		return FReply::Handled();
	}
	FVoxelAssetData Candidate;
	FString Error;
	if (!FVoxelAssetEditing::BuildPresetCandidate(*Asset.Get(), *Preset, Options->Colors, Candidate, Error, &PartOptions->GetChoices(), bUseCurrentSource))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	OnPreviewPreset.ExecuteIfBound(&Candidate);
	Status = bUseCurrentSource ? LOCTEXT("PreviewingParameters", "Previewing parameters on the current model. Apply parameters or clear the preview.") :
		LOCTEXT("PreviewingPreset", "Previewing the preset. Apply it to replace the source, or clear the preview.");
	return FReply::Handled();
}

FReply SVoxelAssetPreset::ClearPreview()
{
	OnPreviewPreset.ExecuteIfBound(nullptr);
	Status = LOCTEXT("PreviewCleared", "Preset preview cleared.");
	return FReply::Handled();
}

FReply SVoxelAssetPreset::ApplyParameters()
{
	if (!CanEdit()) return FReply::Handled();
	if (!SynchronizeCurrentOptions()) return FReply::Handled();
	const UVoxelAssetPreset* Preset = Options->Preset.LoadSynchronous();
	if (!Preset)
	{
		Status = LOCTEXT("MissingParameters", "Choose a preset first.");
		return FReply::Handled();
	}
	FVoxelAssetData Candidate;
	FString Error;
	const FGuid ExpectedRevision = Asset->Revision;
	if (!FVoxelAssetEditing::BuildPresetCandidate(*Asset.Get(), *Preset, Options->Colors, Candidate, Error, &PartOptions->GetChoices(), true) ||
		!FVoxelAssetEditing::Commit(*Asset.Get(), ExpectedRevision, Candidate, LOCTEXT("ApplyParametersTransaction", "Apply voxel preset parameters"), Error))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	OnPreviewPreset.ExecuteIfBound(nullptr);
	RefreshPresetOptions(false);
	OnSourceChanged.ExecuteIfBound();
	Status = LOCTEXT("ParametersApplied", "Preset parameters applied to the current model.");
	return FReply::Handled();
}

FReply SVoxelAssetPreset::Apply()
{
	if (bApplyToCurrentModel) return ApplyParameters();
	if (!CanEdit()) return FReply::Handled();
	if (HasPendingPublication())
	{
		Status = LOCTEXT("PendingPreset", "Reload the conflicting publication settings before applying a preset.");
		return FReply::Handled();
	}
	const UVoxelAssetPreset* Preset = Options->Preset.LoadSynchronous();
	if (!Preset)
	{
		Status = LOCTEXT("Missing", "Choose a preset first.");
		return FReply::Handled();
	}
	FVoxelAssetData Candidate;
	FString Error;
	const FGuid ExpectedRevision = Asset->Revision;
	if (!FVoxelAssetEditing::BuildPresetCandidate(*Asset.Get(), *Preset, Options->Colors, Candidate, Error, &PartOptions->GetChoices()))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	if (FVoxelAssetEditing::Fingerprint(Candidate) == FVoxelAssetEditing::Fingerprint(Asset->Data))
	{
		OnPreviewPreset.ExecuteIfBound(nullptr);
		Status = LOCTEXT("Unchanged", "The preset does not change this source.");
		return FReply::Handled();
	}
	if (!FVoxelAssetEditing::Commit(*Asset.Get(), ExpectedRevision, Candidate, LOCTEXT("ApplyTransaction", "Apply voxel preset"), Error))
	{
		Status = FText::FromString(Error);
		return FReply::Handled();
	}
	OnSourceChanged.ExecuteIfBound();
	OnPreviewPreset.ExecuteIfBound(nullptr);
	Status = LOCTEXT("Applied", "Preset applied. Review the model, then save and build.");
	return FReply::Handled();
}

bool SVoxelAssetPreset::HasPendingPublication() const
{
	return !FVoxelAssetPublicationSettings::StaticStruct()->CompareScriptStruct(&Options->Publication, &LoadedPublication, 0);
}

FReply SVoxelAssetPreset::ApplyPublication()
{
	if (!CanEdit()) return FReply::Handled();
	if (!HasPendingPublication())
	{
		Status = LOCTEXT("NoSettingsChanges", "Publication settings are unchanged.");
		return FReply::Handled();
	}
	if (!FVoxelAssetPublicationSettings::StaticStruct()->CompareScriptStruct(&Asset->GenericPublication, &LoadedPublication, 0))
	{
		Status = LOCTEXT("SettingsChanged", "Source settings changed; reload them before applying new values.");
		return FReply::Handled();
	}
	{
		const FScopedTransaction Transaction(LOCTEXT("PublicationTransaction", "Configure voxel publication"));
		Asset->Modify();
		Asset->GenericPublication = Options->Publication;
		Asset->Revision = FGuid::NewGuid();
		Asset->MarkPackageDirty();
		LoadedPublication = Asset->GenericPublication;
		Asset->PostEditChange();
	}
	OnSourceChanged.ExecuteIfBound();
	Status = LOCTEXT("SettingsApplied", "Settings applied. Save the source before publishing.");
	return FReply::Handled();
}

FReply SVoxelAssetPreset::ReloadPublication()
{
	if (!CanEdit()) return FReply::Handled();
	LoadedPublication = Asset->GenericPublication;
	Options->Publication = LoadedPublication;
	Details->ForceRefresh();
	Status = LOCTEXT("SettingsReloaded", "Reloaded publication settings from the source.");
	return FReply::Handled();
}

FReply SVoxelAssetPreset::Publish()
{
	if (!CanEdit()) return FReply::Handled();
	const FAssetCreationRequest Request = FAssetCreator::RequestForVoxel(*Asset.Get());
	FAssetCreator::OpenWindow(&Request);
	return FReply::Handled();
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPresetCurrentOptionsTest, "WHFramework.VoxelAsset.Editor.CurrentPresetOptions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetPresetCurrentOptionsTest::RunTest(const FString& Parameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelPresetTests/Current_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	TStrongObjectPtr<UVoxelAsset> Asset(NewObject<UVoxelAsset>(Package, TEXT("Source"), RF_Transactional));
	Asset->InitializeNewAsset();
	Asset->Data.Palette[0].Name = TEXT("Skin");
	Asset->Data.Palette[0].Color = FLinearColor::Blue;
	UVoxelAssetPreset* Preset = NewObject<UVoxelAssetPreset>(GetTransientPackage());
	FVoxelPresetColorParameter& Color = Preset->ColorParameters.AddDefaulted_GetRef();
	Color.Name = TEXT("SkinColor");
	Color.PaletteName = TEXT("Skin");
	Color.DefaultColor = FLinearColor::Red;
	FVoxelPresetColorParameter& MissingColor = Preset->ColorParameters.AddDefaulted_GetRef();
	MissingColor.Name = TEXT("HairColor");
	MissingColor.PaletteName = TEXT("Hair");
	TSharedRef<SVoxelAssetPreset> Panel = SNew(SVoxelAssetPreset).Asset(Asset.Get());
	Panel->Options->Preset = Preset;
	Panel->bApplyToCurrentModel = true;
	Panel->RefreshPresetOptions(false);
	TestEqual(TEXT("Current palette color is used"), Panel->Options->Colors.FindRef(TEXT("SkinColor")), FLinearColor::Blue);
	TestFalse(TEXT("Unmatched colors are not exposed for the current model"), Panel->Options->Colors.Contains(TEXT("HairColor")));
	FVoxelAssetData Candidate;
	FString Error;
	TestTrue(TEXT("Unmatched colors do not prevent editing the current model"), FVoxelAssetEditing::BuildPresetCandidate(*Asset.Get(), *Preset, Panel->Options->Colors, Candidate, Error, nullptr, true));
	Asset->Data.Palette[0].Color = FLinearColor::Green;
	Asset->Revision = FGuid::NewGuid();
	TestTrue(TEXT("Unchanged options follow a newer source"), Panel->SynchronizeCurrentOptions());
	TestEqual(TEXT("The latest source color is retained"), Panel->Options->Colors.FindRef(TEXT("SkinColor")), FLinearColor::Green);
	Panel->Options->Colors[TEXT("SkinColor")] = FLinearColor::Yellow;
	Asset->Data.Palette[0].Color = FLinearColor::Black;
	Asset->Revision = FGuid::NewGuid();
	TestFalse(TEXT("A source change does not silently overwrite a pending choice"), Panel->SynchronizeCurrentOptions());
	TestEqual(TEXT("The pending choice remains available for review"), Panel->Options->Colors.FindRef(TEXT("SkinColor")), FLinearColor::Yellow);
	TestEqual(TEXT("The newer source remains unchanged"), Asset->Data.Palette[0].Color, FLinearColor::Black);
	Panel->bApplyToCurrentModel = false;
	Panel->RefreshPresetOptions(false);
	TestEqual(TEXT("Replacement uses preset default"), Panel->Options->Colors.FindRef(TEXT("SkinColor")), FLinearColor::Red);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAssetPublicationUndoTest, "WHFramework.VoxelAsset.Editor.PublicationUndo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAssetPublicationUndoTest::RunTest(const FString& Parameters)
{
	UPackage* Package = CreatePackage(*(TEXT("/Game/VoxelAssetRecoveryTests/Framework_") + FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	TStrongObjectPtr<UVoxelAsset> Asset(NewObject<UVoxelAsset>(Package, TEXT("Source"), RF_Transactional));
	Asset->InitializeNewAsset();
	TSharedRef<SVoxelAssetPreset> Panel = SNew(SVoxelAssetPreset).Asset(Asset.Get());
	TSharedRef<SVoxelAssetPreset> OtherPanel = SNew(SVoxelAssetPreset).Asset(Asset.Get());
	UObject* Target = NewObject<UVoxelAssetPublication>(GetTransientPackage());
	Panel->Options->Publication.TargetAsset = Target;
	FProperty* Property = FindFProperty<FProperty>(FVoxelAssetPublicationSettings::StaticStruct(), GET_MEMBER_NAME_CHECKED(FVoxelAssetPublicationSettings, TargetAsset));
	if (!TestNotNull(TEXT("Publication target property exists"), Property)) return false;
	FPropertyChangedEvent Changed(Property);
	const FGuid PreviousRevision = Asset->Revision;
	Package->SetDirtyFlag(false);
	{
		const FScopedTransaction PropertyTransaction(LOCTEXT("PublicationUndoTestTransaction", "Change publication target"));
		Panel->HandleChanged(Panel->Options.Get(), Changed);
	}
	TestTrue(TEXT("Changing the target marks the source dirty"), Package->IsDirty());
	const FGuid ChangedRevision = Asset->Revision;
	TestTrue(TEXT("Changing the target advances the source revision"), ChangedRevision != PreviousRevision);
	TestEqual(TEXT("The target is applied to the source"), Asset->GenericPublication.TargetAsset.Get(), Target);
	TestEqual(TEXT("A second panel observes the target change"), OtherPanel->Options->Publication.TargetAsset.Get(), Target);
	// The details object's own transaction may already have restored its value
	// before the source object's undo notification reaches this panel.
	Panel->Options->Publication.TargetAsset = nullptr;
	GEditor->UndoTransaction();
	TestNull(TEXT("Undo clears the source target"), Asset->GenericPublication.TargetAsset.Get());
	const FGuid UndoRevision = Asset->Revision;
	TestTrue(TEXT("Undo invalidates the edited revision"), UndoRevision.IsValid() && UndoRevision != ChangedRevision);
	TestNull(TEXT("Undo refreshes the panel target"), Panel->Options->Publication.TargetAsset.Get());
	TestNull(TEXT("Undo refreshes the second panel target"), OtherPanel->Options->Publication.TargetAsset.Get());
	GEditor->RedoTransaction();
	TestEqual(TEXT("Redo restores the source target"), Asset->GenericPublication.TargetAsset.Get(), Target);
	TestTrue(TEXT("Redo invalidates the undo revision"), Asset->Revision.IsValid() && Asset->Revision != UndoRevision);
	TestEqual(TEXT("Redo refreshes the panel target"), Panel->Options->Publication.TargetAsset.Get(), Target);
	TestEqual(TEXT("Redo refreshes the second panel target"), OtherPanel->Options->Publication.TargetAsset.Get(), Target);
	UObject* DraftTarget = NewObject<UVoxelAssetPublication>(GetTransientPackage());
	Panel->Options->Publication.TargetAsset = DraftTarget;
	GEditor->UndoTransaction();
	TestNull(TEXT("Undo still restores the source when a panel has a conflicting draft"), Asset->GenericPublication.TargetAsset.Get());
	TestEqual(TEXT("Undo preserves a conflicting publication draft"), Panel->Options->Publication.TargetAsset.Get(), DraftTarget);
	TestNull(TEXT("The panel without a draft follows undo"), OtherPanel->Options->Publication.TargetAsset.Get());
	return true;
}
#endif

#undef LOCTEXT_NAMESPACE
