#include "Character/Asset/CharacterAssetDefinition.h"

#include "Animation/AnimSequence.h"
#include "Animation/Authoring/AnimationAuthoringImport.h"
#include "Asset/Authoring/AssetStartingTemplateDialog.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterRigAttachments.h"
#include "Character/Asset/CharacterSourceGeometry.h"
#include "Character/Asset/CharacterSourceMaterials.h"
#include "Character/Asset/CharacterStartingTemplate.h"
#include "Character/Asset/CharacterStartingTemplateSettings.h"
#include "Character/CharacterEditor.h"
#include "ContentBrowserMenuContexts.h"
#include "Common/Asset/FrameworkAssetCategories.h"
#include "Engine/SkeletalMesh.h"
#include "IAssetTools.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "ToolMenus.h"
#include "UObject/StrongObjectPtr.h"

#define LOCTEXT_NAMESPACE "CharacterStartingTemplates"

namespace
{
	const FName HumanStarter(TEXT("Human"));

	void GetCharacterTemplates(const FAssetStartingTemplateType& Type, TArray<FAssetStartingTemplate>& Templates, FName& DefaultKey)
	{
		const UCharacterStartingTemplateSettings& Settings = *GetDefault<UCharacterStartingTemplateSettings>();
		if (!Settings.HumanMesh.IsNull())
		{
			Templates.Add({HumanStarter, LOCTEXT("Human", "Human"), LOCTEXT("HumanDescription", "Editable mesh and rig from the configured human skeletal mesh."), Settings.HumanMesh.ToSoftObjectPath()});
			DefaultKey = HumanStarter;
		}

		TArray<FAssetData> SavedTemplates;
		FAssetRegistryModule::GetRegistry().GetAssetsByClass(UCharacterStartingTemplate::StaticClass()->GetClassPathName(), SavedTemplates);
		SavedTemplates.Sort([](const FAssetData& A, const FAssetData& B) { return A.AssetName.LexicalLess(B.AssetName); });
		for (const FAssetData& Template : SavedTemplates)
		{
			FString TargetClassPath;
			Template.GetTagValue(GET_MEMBER_NAME_CHECKED(UCharacterStartingTemplate, TargetType), TargetClassPath);
			if (!TargetClassPath.IsEmpty() && TargetClassPath != TEXT("None") &&
				FPackageName::ExportTextPathToObjectPath(TargetClassPath) != Type.AssetClass->GetPathName())
			{
				continue;
			}
			const FSoftObjectPath Path = Template.GetSoftObjectPath();
			Templates.Add({FName(*Path.ToString()), FText::FromName(Template.AssetName),
				LOCTEXT("SavedTemplateDescription", "Copy the editable source from this starting template."), Path});
		}
	}

	bool ReadStarterMesh(USkeletalMesh& Mesh, const FString& EmbeddedMaterialsRoot, UCharacterAsset& Starter, FString& Error)
	{
		if (!CharacterGeometry::ReadMesh(Mesh, Starter.Data, Error))
		{
			return false;
		}
		for (const FSkeletalMaterial& Material : Mesh.GetMaterials())
		{
			if (!CharacterMaterials::Read(Material.MaterialSlotName, Material.MaterialInterface, EmbeddedMaterialsRoot, Starter.Data, Error))
			{
				return false;
			}
		}
		CharacterRigAttachments::ReadMeshSockets(Mesh, Starter.Data);
		if (const UPhysicsAsset* Physics = Mesh.GetPhysicsAsset())
		{
			CharacterRigAttachments::ReadCollision(*Physics, Starter.Data);
		}
		return true;
	}

	void AddHumanoidSockets(FCharacterSourceData& Data)
	{
		const TPair<FName, FName> Attachments[] = {
			{TEXT("Hand_L"), TEXT("hand_l")}, {TEXT("Hand_R"), TEXT("hand_r")}, {TEXT("Head"), TEXT("head")}
		};
		for (const TPair<FName, FName>& Attachment : Attachments)
		{
			const FCharacterSourceBone* Bone = Data.Bones.FindByPredicate([&Attachment](const FCharacterSourceBone& Entry)
			{
				return Entry.Name == Attachment.Value;
			});
			if (!Bone || Data.Sockets.ContainsByPredicate([&Attachment](const FVoxelAssetSocket& Entry)
			{
				return Entry.Name == Attachment.Key;
			}))
			{
				continue;
			}
			FVoxelAssetSocket& Socket = Data.Sockets.AddDefaulted_GetRef();
			Socket.Id = FGuid::NewGuid();
			Socket.Name = Attachment.Key;
			Socket.Bone = Bone->Id;
		}
	}

	bool ReadLegacyStarter(const UCharacterAsset& Source, UCharacterAsset& Starter, FString& Error)
	{
		USkeletalMesh* Mesh = Source.GetSourceMesh();
		if (!Mesh)
		{
			Error = TEXT("The character has no readable source mesh.");
			return false;
		}
		if (!ReadStarterMesh(*Mesh, Source.GetManagedDirectory(), Starter, Error))
		{
			return false;
		}
		TArray<FAnimationAuthoringBone> Bones;
		CharacterGeometry::GetAuthoringBones(Starter.Data, Bones);
		for (const FVoxelAssetProduct& Input : Source.Inputs)
		{
			if (Input.Source != Source.Id || Input.Kind != TEXT("Animation"))
			{
				continue;
			}
			const UAnimSequence* Sequence = Cast<UAnimSequence>(Input.Asset.TryLoad());
			if (!Sequence)
			{
				Error = TEXT("Could not read the source animation: ") + Input.Asset.ToString();
				return false;
			}
			FAnimationAuthoringClip& Clip = Starter.Data.Animations.AddDefaulted_GetRef();
			if (!FAnimationAuthoringImport::ImportSequence(*Sequence, Bones, Clip, Error))
			{
				return false;
			}
		}
		return true;
	}

	bool ShowStarterError(const FString& Error)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
		return false;
	}

	bool SelectCharacterStarter(const FText& Title, FAssetStartingTemplateType& Type, FAssetStartingTemplate& Template, TObjectPtr<UCharacterAsset>& Starter)
	{
		TArray<FAssetStartingTemplateType> Types;
		FAssetStartingTemplateDialog::GetSourceTypes(UCharacterAsset::StaticClass(), Types);
		Types.RemoveAll([](const FAssetStartingTemplateType& Item)
		{
			return Item.AssetClass->IsChildOf(UCharacterStartingTemplate::StaticClass());
		});
		Starter = nullptr;
		if (!FAssetStartingTemplateDialog::Pick(Title, Types, GetCharacterTemplates, Type, Template))
		{
			return false;
		}
		if (Template.Key.IsNone())
		{
			return true;
		}
		UObject* Selected = Template.Source.TryLoad();
		if (Template.Key == HumanStarter)
		{
			if (USkeletalMesh* Mesh = Cast<USkeletalMesh>(Selected))
			{
				Starter = NewObject<UCharacterAsset>();
				FString Error;
			if (!ReadStarterMesh(*Mesh, TEXT("/Transient/CharacterStarter"), *Starter, Error))
				{
					return ShowStarterError(FString::Printf(TEXT("Could not read starter mesh %s\n%s"), *Template.Source.ToString(), *Error));
				}
				Starter->AnimationReferenceMesh = Mesh;
				return true;
			}
			AddHumanoidSockets(Starter->Data);
		}
		else if (UCharacterStartingTemplate* Saved = Cast<UCharacterStartingTemplate>(Selected))
		{
			Starter = Saved;
			return true;
		}
		return ShowStarterError(FString::Printf(TEXT("Could not load character starting template %s"), *Template.Source.ToString()));
	}

	void CopyStarterSource(UCharacterAsset& Asset, const UCharacterAsset& Source)
	{
		Asset.Data = Source.Data;
		Asset.ReferenceImages = Source.ReferenceImages;
		Asset.MaterialOverrides = Source.MaterialOverrides;
		for (const TPair<FName, FName>& Slot : Source.MontageSlotGroups)
		{
			Asset.MontageSlotGroups.Add(Slot.Key, Slot.Value);
		}
		Asset.ThumbnailFraming = Source.ThumbnailFraming;
		Asset.LOD = Source.LOD;
		if (!Source.AnimationReferenceMesh.ToSoftObjectPath().ToString().Contains(TEXT("/__ExternalAsset__/")))
		{
			Asset.AnimationReferenceMesh = Source.AnimationReferenceMesh;
		}
	}

	void InitializeCharacterSource(UCharacterAsset& Asset, const UCharacterAsset* Starter)
	{
		Asset.ResetPublicationForCreation();
		Asset.Id = FGuid::NewGuid();
		Asset.SourceFile.Reset();
		Asset.FileHash.Reset();
		Asset.ImportedDataHash.Reset();
		Asset.Inputs.Reset();
		Asset.AnimationFiles.Reset();
		Asset.LastBuild = FVoxelAssetBuild();
		Asset.AnimationReferenceMesh.Reset();
		if (Starter)
		{
			CopyStarterSource(Asset, *Starter);
		}
		else
		{
			Asset.Data = FCharacterSourceData();
			Asset.ReferenceImages.Reset();
		}
	}
}

UCharacterAssetDefinition::UCharacterAssetDefinition()
{
	AssetDisplayName = NSLOCTEXT("CharacterEditor", "AssetType", "Character Asset");
	AssetClass = UCharacterAsset::StaticClass();
	AssetCategories = {FrameworkAssetCategories::Path(FrameworkAssetCategories::Character())};
	AssetColor = FLinearColor(FColor(115, 155, 202));
}

UCharacterStartingTemplateDefinition::UCharacterStartingTemplateDefinition()
{
	AssetDisplayName = LOCTEXT("TemplateType", "Character Starting Template");
	AssetClass = UCharacterStartingTemplate::StaticClass();
}

FText UCharacterAssetDefinition::GetAssetDisplayName(const FAssetData& AssetData) const
{
	if (const UClass* ActualClass = AssetData.GetClass();
		ActualClass && ActualClass != UCharacterAsset::StaticClass() && ActualClass->IsChildOf(UCharacterAsset::StaticClass()))
	{
		return ActualClass->GetDisplayNameText();
	}
	return UAssetDefinitionBase::GetAssetDisplayName();
}

EAssetCommandResult UCharacterAssetDefinition::OpenAssets(const FAssetOpenArgs& OpenArgs) const
{
	for (UCharacterAsset* Source : OpenArgs.LoadObjects<UCharacterAsset>())
	{
		MakeShared<FCharacterEditor>()->Open(*Source, OpenArgs.GetToolkitMode(), OpenArgs.ToolkitHost);
	}
	return EAssetCommandResult::Handled;
}

void UCharacterAssetDefinition::RegisterStartingTemplateMenu()
{
	UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(TEXT("ContentBrowser.AssetContextMenu.CharacterAsset"));
	Menu->FindOrAddSection(TEXT("GetAssetActions")).AddDynamicEntry(TEXT("CharacterStartingTemplateActions"),
		FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& Section)
		{
			const auto* Selection = UContentBrowserAssetContextMenuContext::FindContextWithAssets(Section);
			if (!Selection || Selection->SelectedAssets.Num() != 1)
			{
				return;
			}
			const FAssetData Source = Selection->SelectedAssets[0];
			if (Source.AssetClassPath == UCharacterStartingTemplate::StaticClass()->GetClassPathName())
			{
				return;
			}
			Section.AddMenuEntry(TEXT("CreateCharacterStartingTemplate"), LOCTEXT("CreateTemplate", "Create Starting Template…"),
				LOCTEXT("CreateTemplateHelp", "Copy the current character source into an editable starting template."),
				FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Source]
				{
					UCharacterAsset* Character = Cast<UCharacterAsset>(Source.GetAsset());
					if (!Character)
					{
						return;
					}
					TStrongObjectPtr<UCharacterStartingTemplateFactory> Factory(NewObject<UCharacterStartingTemplateFactory>());
					if (!Factory->ConfigureFromSource(*Character))
					{
						return;
					}
					FString BaseName = Character->GetName();
					BaseName.RemoveFromStart(TEXT("CA_"));
					FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().CreateAssetWithDialog(
						TEXT("CT_") + BaseName, FPackageName::GetLongPackagePath(Source.PackageName.ToString()),
						UCharacterStartingTemplate::StaticClass(), Factory.Get(), NAME_None, false);
				})));
		}));
}

UCharacterAssetFactory::UCharacterAssetFactory(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SupportedClass = UCharacterAsset::StaticClass();
	ParentClass = SupportedClass;
	PickedClass = nullptr;
}

bool UCharacterAssetFactory::ConfigureProperties()
{
	FAssetStartingTemplateType Type;
	FAssetStartingTemplate Template;
	PickedClass = nullptr;
	if (!SelectCharacterStarter(LOCTEXT("NewCharacter", "Create Character Asset"), Type, Template, Starter))
	{
		return false;
	}
	PickedClass = Type.AssetClass;
	return true;
}

FString UCharacterAssetFactory::GetDefaultNewAssetName() const
{
	return TEXT("CA_NewCharacter");
}

UObject* UCharacterAssetFactory::FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn)
{
	UCharacterAsset* Asset = CastChecked<UCharacterAsset>(Super::FactoryCreateNew(Class, Parent, Name, Flags, Context, Warn));
	InitializeCharacterSource(*Asset, Starter.Get());
	return Asset;
}

UCharacterStartingTemplateFactory::UCharacterStartingTemplateFactory()
{
	SupportedClass = UCharacterStartingTemplate::StaticClass();
	bCreateNew = true;
	bEditAfterNew = true;
}

bool UCharacterStartingTemplateFactory::ConfigureProperties()
{
	FAssetStartingTemplateType Type;
	FAssetStartingTemplate Template;
	if (!SelectCharacterStarter(LOCTEXT("NewCharacterTemplate", "Create Character Starting Template"), Type, Template, Starter))
	{
		return false;
	}
	TargetType = Type.AssetClass;
	Origin = Template.Source;
	return true;
}

bool UCharacterStartingTemplateFactory::ConfigureFromSource(UCharacterAsset& Source)
{
	TargetType = Source.GetClass();
	Origin = FSoftObjectPath(&Source);
	Starter = &Source;
	if (Source.Data.Vertices.IsEmpty() && !Source.Inputs.IsEmpty())
	{
		Starter = NewObject<UCharacterAsset>();
		CopyStarterSource(*Starter, Source);
		FString Error;
		if (!ReadLegacyStarter(Source, *Starter, Error))
		{
			return ShowStarterError(FString::Printf(TEXT("Could not read existing character source %s\n%s"), *Source.GetPathName(), *Error));
		}
	}
	return true;
}

FString UCharacterStartingTemplateFactory::GetDefaultNewAssetName() const
{
	return TEXT("CT_NewCharacterTemplate");
}

UObject* UCharacterStartingTemplateFactory::FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn)
{
	UCharacterStartingTemplate* Asset = NewObject<UCharacterStartingTemplate>(Parent, Class, Name, Flags | RF_Transactional);
	InitializeCharacterSource(*Asset, Starter.Get());
	Asset->TargetType = TargetType.Get();
	Asset->Origin = Origin;
	return Asset;
}

#undef LOCTEXT_NAMESPACE
