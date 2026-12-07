#include "Scene/Object/Asset/ObjectAssetDefinition.h"

#include "Animation/AnimSequence.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "Asset/Creator/AssetCreator.h"
#include "Common/Animation/AnimationAuthoringImport.h"
#include "Common/Asset/AssetTemplateDialog.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Common/Asset/AssetRigAttachments.h"
#include "Common/Asset/AssetMeshSourceGeometry.h"
#include "Common/Asset/AssetMeshSourceMaterials.h"
#include "Scene/Object/Asset/ObjectTemplate.h"
#include "Scene/Object/ObjectEditor.h"
#include "ContentBrowserMenuContexts.h"
#include "Common/Asset/FrameworkAssetCategories.h"
#include "Engine/SkeletalMesh.h"
#include "IAssetTools.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "ToolMenus.h"
#include "UObject/StrongObjectPtr.h"

#define LOCTEXT_NAMESPACE "ObjectTemplates"

namespace
{
	void GetObjectTemplates(const FAssetTemplateType& Type, TArray<FAssetTemplate>& Templates, FName&)
	{
		TArray<FAssetData> SavedTemplates;
		FAssetRegistryModule::GetRegistry().GetAssetsByClass(UObjectTemplate::StaticClass()->GetClassPathName(), SavedTemplates);
		SavedTemplates.Sort([](const FAssetData& A, const FAssetData& B) { return A.AssetName.LexicalLess(B.AssetName); });
		for (const FAssetData& Template : SavedTemplates)
		{
			FString TargetClassPath;
			Template.GetTagValue(GET_MEMBER_NAME_CHECKED(UObjectTemplate, TargetType), TargetClassPath);
			if (!TargetClassPath.IsEmpty() && TargetClassPath != TEXT("None") &&
				FPackageName::ExportTextPathToObjectPath(TargetClassPath) != Type.AssetClass->GetPathName())
			{
				continue;
			}
			const FSoftObjectPath Path = Template.GetSoftObjectPath();
			Templates.Add({FName(*Path.ToString()), FText::FromName(Template.AssetName),
				LOCTEXT("SavedTemplateDescription", "Copy the editable source from this template."), Path});
		}
	}

	bool ObjectReadStarterMesh(USkeletalMesh& Mesh, const FString& EmbeddedMaterialsRoot, UObjectAsset& Starter, FString& Error)
	{
		if (!AssetMeshSourceGeometry::ReadMesh(Mesh, Starter.Data, Error))
		{
			return false;
		}
		for (const FSkeletalMaterial& Material : Mesh.GetMaterials())
		{
			if (!AssetMeshSourceMaterials::Read(Material.MaterialSlotName, Material.MaterialInterface, EmbeddedMaterialsRoot, Starter.Data, Error))
			{
				return false;
			}
		}
		AssetRigAttachments::ReadMeshSockets(Mesh, Starter.Data);
		if (const UPhysicsAsset* Physics = Mesh.GetPhysicsAsset())
		{
			AssetRigAttachments::ReadCollision(*Physics, Starter.Data);
		}
		return true;
	}

	bool ObjectReadLegacyStarter(const UObjectAsset& Source, UObjectAsset& Starter, FString& Error)
	{
		USkeletalMesh* Mesh = Source.GetSourceMesh();
		if (!Mesh)
		{
			Error = TEXT("The object has no readable source mesh.");
			return false;
		}
		if (!ObjectReadStarterMesh(*Mesh, Source.GetManagedDirectory(), Starter, Error))
		{
			return false;
		}
		TArray<FAnimationAuthoringBone> Bones;
		AssetMeshSourceGeometry::GetAuthoringBones(Starter.Data, Bones);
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

	bool ObjectShowStarterError(const FString& Error)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
		return false;
	}

	bool SelectObjectStarter(const FText& Title, FAssetTemplateType& Type, FAssetTemplate& Template, TObjectPtr<UObjectAsset>& Starter)
	{
		UClass* AssetClass = UObjectAsset::StaticClass();
		const TArray<FAssetTemplateType> Types = {{AssetClass, NAME_None, AssetClass->GetDisplayNameText()}};
		Starter = nullptr;
		if (!FAssetTemplateDialog::Pick(Title, Types, GetObjectTemplates, Type, Template))
		{
			return false;
		}
		if (Template.Key.IsNone())
		{
			return true;
		}
		if (UObjectTemplate* Saved = Cast<UObjectTemplate>(Template.Source.TryLoad()))
		{
			Starter = Saved;
			return true;
		}
		return ObjectShowStarterError(FString::Printf(TEXT("Could not load object template %s"), *Template.Source.ToString()));
	}

	void ObjectCopyStarterSource(UObjectAsset& Asset, const UObjectAsset& Source)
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
		Asset.SourceIKRig = Source.SourceIKRig;
		if (!Source.AnimationReferenceMesh.ToSoftObjectPath().ToString().Contains(TEXT("/__ExternalAsset__/")))
		{
			Asset.AnimationReferenceMesh = Source.AnimationReferenceMesh;
		}
	}

	void InitializeObjectSource(UObjectAsset& Asset, const UObjectAsset* Starter)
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
			ObjectCopyStarterSource(Asset, *Starter);
		}
		else
		{
			Asset.Data = FCharacterSourceData();
			Asset.ReferenceImages.Reset();
		}
	}
}

UObjectAssetDefinition::UObjectAssetDefinition()
{
	AssetDisplayName = NSLOCTEXT("ObjectEditor", "AssetType", "Object Asset");
	AssetClass = UObjectAsset::StaticClass();
	AssetCategories = {FrameworkAssetCategories::Path(FrameworkAssetCategories::Scene())};
	AssetColor = FLinearColor(FColor(115, 155, 202));
}

UObjectTemplateDefinition::UObjectTemplateDefinition()
{
	AssetDisplayName = LOCTEXT("TemplateType", "Object Template");
	AssetClass = UObjectTemplate::StaticClass();
}

FText UObjectAssetDefinition::GetAssetDisplayName(const FAssetData& AssetData) const
{
	if (const UClass* ActualClass = AssetData.GetClass();
		ActualClass && ActualClass != UObjectAsset::StaticClass() && ActualClass->IsChildOf(UObjectAsset::StaticClass()))
	{
		return ActualClass->GetDisplayNameText();
	}
	return UAssetDefinitionBase::GetAssetDisplayName();
}

EAssetCommandResult UObjectAssetDefinition::OpenAssets(const FAssetOpenArgs& OpenArgs) const
{
	for (UObjectAsset* Source : OpenArgs.LoadObjects<UObjectAsset>())
	{
		MakeShared<FObjectEditor>()->Open(*Source, OpenArgs.GetToolkitMode(), OpenArgs.ToolkitHost);
	}
	return EAssetCommandResult::Handled;
}

void UObjectAssetDefinition::RegisterTemplateMenu()
{
	UToolMenu* Menu = UToolMenus::Get()->ExtendMenu(TEXT("ContentBrowser.AssetContextMenu.ObjectAsset"));
	Menu->FindOrAddSection(TEXT("GetAssetActions")).AddDynamicEntry(TEXT("ObjectTemplateActions"),
		FNewToolMenuSectionDelegate::CreateLambda([](FToolMenuSection& Section)
		{
			const auto* Selection = UContentBrowserAssetContextMenuContext::FindContextWithAssets(Section);
			if (!Selection || Selection->SelectedAssets.Num() != 1)
			{
				return;
			}
			const FAssetData Source = Selection->SelectedAssets[0];
			if (Source.AssetClassPath == UObjectTemplate::StaticClass()->GetClassPathName())
			{
				return;
			}
			Section.AddMenuEntry(TEXT("PublishObjectAsset"), LOCTEXT("Publish", "Publish with Asset Creator…"),
				LOCTEXT("PublishHelp", "Publish the saved object build and its products."), FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([Source]
				{
					FAssetCreationRequest Request;
					Request.Template = TEXT("Object");
					Request.Source = Source.GetSoftObjectPath();
					Request.Name = Source.AssetName.ToString();
					Request.Name.RemoveFromStart(TEXT("OA_"));
					Request.RelativePath = TEXT("Object");
					FAssetCreator::OpenWindow(&Request);
				})));
			Section.AddMenuEntry(TEXT("CreateObjectTemplate"), LOCTEXT("CreateTemplate", "Create Template…"),
				LOCTEXT("CreateTemplateHelp", "Copy the current object source into an editable template."),
				FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Source]
				{
					UObjectAsset* Object = Cast<UObjectAsset>(Source.GetAsset());
					if (!Object)
					{
						return;
					}
					TStrongObjectPtr<UObjectTemplateFactory> Factory(NewObject<UObjectTemplateFactory>());
					if (!Factory->ConfigureFromSource(*Object))
					{
						return;
					}
					FString BaseName = Object->GetName();
					BaseName.RemoveFromStart(TEXT("OA_"));
					FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().CreateAssetWithDialog(
						TEXT("OT_") + BaseName, FPackageName::GetLongPackagePath(Source.PackageName.ToString()),
						UObjectTemplate::StaticClass(), Factory.Get(), NAME_None, false);
				})));
		}));
}

UObjectAssetFactory::UObjectAssetFactory(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SupportedClass = UObjectAsset::StaticClass();
	ParentClass = SupportedClass;
	PickedClass = nullptr;
}

bool UObjectAssetFactory::ConfigureProperties()
{
	FAssetTemplateType Type;
	FAssetTemplate Template;
	PickedClass = nullptr;
	if (!SelectObjectStarter(LOCTEXT("NewObject", "Create Object Asset"), Type, Template, Starter))
	{
		return false;
	}
	PickedClass = Type.AssetClass;
	return true;
}

FString UObjectAssetFactory::GetDefaultNewAssetName() const
{
	return TEXT("OA_NewObject");
}

UObject* UObjectAssetFactory::FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn)
{
	UObjectAsset* Asset = CastChecked<UObjectAsset>(Super::FactoryCreateNew(Class, Parent, Name, Flags, Context, Warn));
	InitializeObjectSource(*Asset, Starter.Get());
	return Asset;
}

UObjectTemplateFactory::UObjectTemplateFactory()
{
	SupportedClass = UObjectTemplate::StaticClass();
	bCreateNew = true;
	bEditAfterNew = true;
}

bool UObjectTemplateFactory::ConfigureProperties()
{
	FAssetTemplateType Type;
	FAssetTemplate Template;
	if (!SelectObjectStarter(LOCTEXT("NewObjectTemplate", "Create Object Template"), Type, Template, Starter))
	{
		return false;
	}
	TargetType = Type.AssetClass;
	Origin = Template.Source;
	return true;
}

bool UObjectTemplateFactory::ConfigureFromSource(UObjectAsset& Source)
{
	TargetType = Source.GetClass();
	Origin = FSoftObjectPath(&Source);
	Starter = &Source;
	if (Source.Data.Vertices.IsEmpty() && !Source.Inputs.IsEmpty())
	{
		Starter = NewObject<UObjectAsset>();
		ObjectCopyStarterSource(*Starter, Source);
		FString Error;
		if (!ObjectReadLegacyStarter(Source, *Starter, Error))
		{
			return ObjectShowStarterError(FString::Printf(TEXT("Could not read existing object source %s\n%s"), *Source.GetPathName(), *Error));
		}
	}
	return true;
}

FString UObjectTemplateFactory::GetDefaultNewAssetName() const
{
	return TEXT("OT_NewObjectTemplate");
}

UObject* UObjectTemplateFactory::FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn)
{
	UObjectTemplate* Asset = NewObject<UObjectTemplate>(Parent, Class, Name, Flags | RF_Transactional);
	InitializeObjectSource(*Asset, Starter.Get());
	Asset->TargetType = TargetType.Get();
	Asset->Origin = Origin;
	return Asset;
}

#undef LOCTEXT_NAMESPACE
