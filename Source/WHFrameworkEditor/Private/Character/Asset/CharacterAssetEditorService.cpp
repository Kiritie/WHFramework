#include "Character/Asset/CharacterAssetEditorService.h"

#include "Character/Asset/CharacterRetargetCalibration.h"
#include "Animation/AnimSequence.h"
#include "Common/Animation/AnimationAuthoring.h"
#include "Common/Animation/AnimationAuthoringImport.h"
#include "Animation/PoseAsset.h"
#include "Animation/Skeleton.h"
#include "Animation/AnimCurveMetadata.h"
#include "Common/Asset/AssetAuthoringMeshLOD.h"
#include "Common/Asset/AssetNativeBuildCommit.h"
#include "Common/Asset/AssetAuthoringPreviewScene.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "AssetToolsModule.h"
#include "AssetCompilingManager.h"
#include "IAssetTools.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Common/Asset/AssetAnimationImportPipeline.h"
#include "Common/Animation/AssetAnimationReplace.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterTemplate.h"
#include "Common/Asset/AssetRigAttachments.h"
#include "Common/Asset/AssetMeshSourceGeometry.h"
#include "Common/Asset/AssetMeshSourceMaterials.h"
#include "Components/SkeletalMeshComponent.h"
#include "ControlRigObjectBinding.h"
#include "Dom/JsonObject.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "Rig/IKRigDefinition.h"
#include "Retargeter/IKRetargeter.h"
#include "Common/Asset/AssetAuthoringRetarget.h"
#include "Common/Asset/AssetMontageSlots.h"
#include "Common/Asset/ScopedGeneratedAssetTransaction.h"
#include "InterchangeAssetImportData.h"
#include "InterchangeManager.h"
#include "InterchangeGenericAssetsPipeline.h"
#include "InterchangeGenericAssetsPipelineSharedSettings.h"
#include "InterchangeGenericAnimationPipeline.h"
#include "InterchangeGenericMeshPipeline.h"
#include "InterchangeGenericMaterialPipeline.h"
#include "InterchangeGenericTexturePipeline.h"
#include "InterchangeResult.h"
#include "InterchangeSourceData.h"
#include "InterchangeglTFPipeline.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialInterface.h"
#include "Misc/FileHelper.h"
#include "Misc/App.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Nodes/InterchangeBaseNode.h"
#include "Nodes/InterchangeBaseNodeContainer.h"
#include "ObjectTools.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "PhysicsAssetUtils.h"
#include "PreviewScene.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rigs/FKControlRig.h"
#include "ScopedTransaction.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "String/ParseLines.h"
#include "UObject/Package.h"
#include "Voxel/Authoring/VoxelAssetAutoBinding.h"
#include "Asset/Creator/AssetBuildFiles.h"
#include "Common/Asset/AssetBuildCleanup.h"
#include "Common/Asset/ScopedExternalAssetVisibility.h"

namespace CharacterAssetEditing
{
	FString ImportedRelativePath(const FString& Package)
	{
		// A duplicated source shares the saved import graph until its next import.
		for (const TCHAR* Prefix : {TEXT("/__ExternalAsset__/Character/"), TEXT("/__ExternalAsset__/Characters/")})
		{
			const int32 CharacterPath = Package.Find(Prefix, ESearchCase::CaseSensitive);
			if (CharacterPath == INDEX_NONE) continue;
			const int32 EndOfId = Package.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, CharacterPath + FCString::Strlen(Prefix));
			const FString Import(TEXT("/Import/"));
			return EndOfId != INDEX_NONE && Package.Mid(EndOfId).StartsWith(Import)
				? Package.Mid(EndOfId + Import.Len()) : FString();
		}
		return {};
	}

	FString LegacyBuildDirectory(const UCharacterAsset& Source)
	{
		return FPaths::GetPath(FPaths::GetPath(Source.GetManagedDirectory())) / TEXT("Character") /
			Source.Id.ToString(EGuidFormats::Digits) / TEXT("Build");
	}

	void RecordRetiredProducts(const UCharacterAsset& Source, FVoxelAssetBuild& Build)
	{
		const FString Directory = Source.GetManagedDirectory();
		const FString OldDirectory = LegacyBuildDirectory(Source);
		Build.RetiredProducts = Source.LastBuild.RetiredProducts;
		for (const FVoxelAssetProduct& Previous : Source.LastBuild.Products)
		{
			const FString Package = Previous.Asset.GetLongPackageName();
			if (Previous.PackageHash.IsEmpty() || (FPaths::GetPath(Package) != Directory && !Package.StartsWith(OldDirectory + TEXT("/"))))
			{
				continue;
			}
			const auto Matches = [&Previous](const FVoxelAssetProduct& Entry) { return Entry.Asset == Previous.Asset; };
			if (!Build.Products.ContainsByPredicate(Matches) && !Build.RetiredProducts.ContainsByPredicate(Matches))
			{
				Build.RetiredProducts.Add(Previous);
			}
		}
	}

	FName Kind(const UObject& Object)
	{
		if (Object.IsA<USkeletalMesh>()) return TEXT("SkeletalMesh");
		if (Object.IsA<USkeleton>()) return TEXT("Skeleton");
		if (Object.IsA<UAnimSequence>()) return TEXT("Animation");
		if (Object.IsA<UPoseAsset>()) return TEXT("PoseAsset");
		if (Object.IsA<UIKRigDefinition>()) return TEXT("RuntimeIKRig");
		if (Object.IsA<UIKRetargeter>()) return TEXT("Retargeter");
		if (Object.IsA<UPhysicsAsset>()) return TEXT("PhysicsAsset");
		if (Object.IsA<UMaterialInterface>()) return TEXT("Material");
		if (Object.IsA<UTexture>()) return TEXT("Texture");
		return Object.GetClass()->GetFName();
	}

	bool ValidateSlots(const USkeletalMesh& Mesh, const UCharacterAsset& Source, FString& Error)
	{
		for (const auto& Override : Source.MaterialOverrides)
		{
			if (Mesh.GetMaterials().IndexOfByPredicate([&Override](const FSkeletalMaterial& Slot){ return Slot.MaterialSlotName == Override.Key; }) == INDEX_NONE || !Override.Value.LoadSynchronous())
			{
				Error = TEXT("Resolve the material override before continuing: ") + Override.Key.ToString();
				return false;
			}
		}
		return true;
	}

	bool ValidateEmbeddedSettings(const UCharacterAsset& Source, FString& Error)
	{
		for (const FCharacterSourceTexture& Texture : Source.Data.Textures)
		{
			if (!Texture.HasPixels())
			{
				Error = TEXT("Invalid embedded texture: ") + Texture.Name.ToString();
				return false;
			}
		}
		TSet<FName> MaterialSlots;
		for (const FCharacterSourceMaterial& Material : Source.Data.Materials)
		{
			if (Material.Name.IsNone() || MaterialSlots.Contains(Material.Name) ||
				(!Material.SharedMaterial.IsNull() && !Material.SharedMaterial.LoadSynchronous()))
			{
				Error = TEXT("Invalid embedded material slot: ") + Material.Name.ToString();
				return false;
			}
			MaterialSlots.Add(Material.Name);
			const int32 TextureIndices[] = { Material.BaseColorTexture, Material.NormalTexture, Material.RoughnessTexture,
				Material.MetallicTexture, Material.MetallicRoughnessTexture };
			for (const int32 Index : TextureIndices)
			{
				if (Index != INDEX_NONE && !Source.Data.Textures.IsValidIndex(Index))
				{
					Error = TEXT("Invalid texture index in material slot: ") + Material.Name.ToString();
					return false;
				}
			}
		}
		for (const auto& Override : Source.MaterialOverrides)
		{
			if (!MaterialSlots.Contains(Override.Key) || !Override.Value.LoadSynchronous())
			{
				Error = TEXT("Resolve the material override before continuing: ") + Override.Key.ToString();
				return false;
			}
		}
		TArray<FAnimationAuthoringBone> Bones;
		AssetMeshSourceGeometry::GetAuthoringBones(Source.Data, Bones);
		return FAnimationAuthoring::Validate(Bones, Source.Data.Animations, Error);
	}

	bool HasMatchingBindPose(const FReferenceSkeleton& Built, const FReferenceSkeleton& Reference)
	{
		if (Built.GetRawBoneNum() == 0 || Built.GetRawBoneNum() != Reference.GetRawBoneNum())
		{
			return false;
		}
		const TArray<FMeshBoneInfo>& BuiltBones = Built.GetRawRefBoneInfo();
		const TArray<FMeshBoneInfo>& ReferenceBones = Reference.GetRawRefBoneInfo();
		const TArray<FTransform>& BuiltPose = Built.GetRawRefBonePose();
		const TArray<FTransform>& ReferencePose = Reference.GetRawRefBonePose();
		for (int32 Index = 0; Index < BuiltBones.Num(); ++Index)
		{
			const int32 Match = Reference.FindRawBoneIndex(BuiltBones[Index].Name);
			if (Match == INDEX_NONE || !BuiltPose[Index].Equals(ReferencePose[Match], UE_KINDA_SMALL_NUMBER))
			{
				return false;
			}
			const int32 BuiltParent = Built.GetRawParentIndex(Index);
			const int32 ReferenceParent = Reference.GetRawParentIndex(Match);
			if ((BuiltParent == INDEX_NONE) != (ReferenceParent == INDEX_NONE) ||
				(BuiltParent != INDEX_NONE && BuiltBones[BuiltParent].Name != ReferenceBones[ReferenceParent].Name))
			{
				return false;
			}
		}
		return true;
	}

	bool PreservePublishedSkeleton(const UCharacterAsset& Source, USkeletalMesh& Mesh, const FString& BuildDirectory,
		FString& Error, bool bSave)
	{
		USkeleton* Skeleton = Mesh.GetSkeleton();
		USkeleton* Published = Source.GetPublishedAnimationSkeleton();
		if (!Skeleton || !Published || Skeleton == Published ||
			!HasMatchingBindPose(Skeleton->GetReferenceSkeleton(), Published->GetReferenceSkeleton()))
		{
			return true;
		}
		if (!Skeleton->GetOutermost()->GetName().StartsWith(BuildDirectory + TEXT("/")))
		{
			Error = TEXT("Import an owned skeleton before applying compatibility to a published rig.");
			return false;
		}
		Skeleton->AddCompatibleSkeletonSoft(Published);
		Published->ForEachCurveMetaData([Skeleton](FName Name, const FCurveMetaData& Curve)
		{
			Skeleton->AccumulateCurveMetaData(Name, Curve.Type.bMaterial, Curve.Type.bMorphtarget);
		});
		return !bSave || FAssetBuildFiles::Save(Skeleton, Error);
	}

	bool PreserveAnimationReference(const UCharacterAsset& Source, USkeletalMesh& Mesh, USkeletalMesh& Reference,
		const FString& BuildDirectory, FString& Error, bool bSave = true)
	{
		USkeleton* Skeleton = Mesh.GetSkeleton();
		USkeleton* Previous = Reference.GetSkeleton();
		if (!Previous || Reference.GetOutermost()->IsDirty() || Previous->GetOutermost()->IsDirty())
		{
			Error = TEXT("Save a valid reference mesh and skeleton before building.");
			return false;
		}
		if (Skeleton == Previous) return true;
		if (!Skeleton->GetOutermost()->GetName().StartsWith(BuildDirectory + TEXT("/")))
		{
			Error = TEXT("Import an owned skeleton before applying compatibility to another rig.");
			return false;
		}
		const FReferenceSkeleton& OldBones = Reference.GetRefSkeleton();
		const FReferenceSkeleton& NewBones = Mesh.GetRefSkeleton();
		for (int32 Index = 0; Index < OldBones.GetRawBoneNum(); ++Index)
		{
			const FName Name = OldBones.GetBoneName(Index);
			const int32 Match = NewBones.FindBoneIndex(Name);
			const int32 OldParent = OldBones.GetParentIndex(Index);
			const int32 NewParent = Match == INDEX_NONE ? INDEX_NONE : NewBones.GetParentIndex(Match);
			if (Match == INDEX_NONE || (OldParent == INDEX_NONE) != (NewParent == INDEX_NONE) ||
				(OldParent != INDEX_NONE && OldBones.GetBoneName(OldParent) != NewBones.GetBoneName(NewParent)))
			{
				Error = TEXT("The reference hierarchy does not match the imported mesh at bone ") + Name.ToString();
				return false;
			}
		}
		const auto PreserveCompatibleSkeleton = [Skeleton](USkeleton* Compatible)
		{
			Skeleton->AddCompatibleSkeletonSoft(Compatible);
			Compatible->ForEachCurveMetaData([Skeleton](FName Name, const FCurveMetaData& Curve)
			{
				Skeleton->AccumulateCurveMetaData(Name, Curve.Type.bMaterial, Curve.Type.bMorphtarget);
			});
		};
		PreserveCompatibleSkeleton(Previous);
		// UE 的骨架兼容不会沿同一动画参考骨架传递到已发布的动画家族。
		if (USkeleton* Published = Source.GetPublishedAnimationSkeleton(); Published && Published != Skeleton && Published != Previous &&
			HasMatchingBindPose(Skeleton->GetReferenceSkeleton(), Published->GetReferenceSkeleton()))
		{
			PreserveCompatibleSkeleton(Published);
		}
		for (const FAnimSlotGroup& Group : Previous->GetSlotGroups())
		{
			for (FName Slot : Group.SlotNames) Skeleton->SetSlotGroupName(Slot, Group.GroupName);
		}
		for (USkeletalMeshSocket* Socket : Reference.GetActiveSocketList())
		{
			if (Socket && !Mesh.FindSocket(Socket->SocketName))
			{
				Mesh.GetMeshOnlySocketList().Add(DuplicateObject<USkeletalMeshSocket>(Socket, &Mesh));
			}
		}
		Mesh.RebuildSocketMap();
		return !bSave || (FAssetBuildFiles::Save(Skeleton, Error) && FAssetBuildFiles::Save(&Mesh, Error));
	}

	bool CanEdit(const UCharacterAsset& Source, FString& Error)
	{
		if (IsInGameThread() && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor &&
			!Source.GetManagedDirectory().IsEmpty() && Source.GetOutermost() != GetTransientPackage())
		{
			return true;
		}
		Error = TEXT("Select a saved character source in a content mount and stop PIE.");
		return false;
	}

	bool ValidatePackages(const TArray<FVoxelAssetProduct>& Products, FString& Error)
	{
		for (const FVoxelAssetProduct& Entry : Products)
		{
			if (!FAssetBuildFiles::LoadUnmodifiedAsset(Entry.Asset) || !FPackageName::DoesPackageExist(Entry.Asset.GetLongPackageName()) ||
				(!Entry.PackageHash.IsEmpty() && !FAssetBuildFiles::MatchesPackageHash(Entry.Asset, Entry.PackageHash)))
			{
				Error = TEXT("A managed asset changed or is unavailable: ") + Entry.Asset.ToString();
				return false;
			}
		}
		return true;
	}

	bool ValidateMontageSlots(const UCharacterAsset& Source, const FVoxelAssetBuild& Build, FString& Error)
	{
		if (Source.MontageSlotGroups.IsEmpty()) return true;
		const FVoxelAssetProduct* Product = Build.FindProduct(Source.Id, TEXT("SkeletalMesh"));
		const USkeletalMesh* Mesh = Product ? Cast<USkeletalMesh>(Product->Asset.TryLoad()) : nullptr;
		const USkeleton* Skeleton = Mesh ? Mesh->GetSkeleton() : nullptr;
		return AssetMontageSlots::Validate(Skeleton, Source.MontageSlotGroups, Error);
	}

	bool ValidateEmbeddedProducts(const UCharacterAsset& Source, const FVoxelAssetBuild& Build, FString& Error)
	{
		if (!ValidateMontageSlots(Source, Build, Error)) return false;
		const auto LoadProduct = [&Build](const FGuid& Id, FName Kind) -> UObject*
		{
			const FVoxelAssetProduct* Entry = Build.FindProduct(Id, Kind);
			return Entry ? Entry->Asset.TryLoad() : nullptr;
		};
		USkeletalMesh* Mesh = Cast<USkeletalMesh>(LoadProduct(Source.Id, TEXT("SkeletalMesh")));
		const USkeleton* Skeleton = Cast<USkeleton>(LoadProduct(Source.Id, TEXT("Skeleton")));
		const UPhysicsAsset* Physics = Cast<UPhysicsAsset>(LoadProduct(Source.Id, TEXT("PhysicsAsset")));
		const UIKRigDefinition* Rig = Cast<UIKRigDefinition>(LoadProduct(Source.Id, TEXT("IKRig")));
		const UIKRetargeter* Retargeter = Cast<UIKRetargeter>(LoadProduct(Source.Id, TEXT("Retargeter")));
		if (!Mesh || !Skeleton || !Physics || Mesh->GetSkeleton() != Skeleton || Mesh->GetPhysicsAsset() != Physics ||
			Physics->GetPreviewMesh() != Mesh || !Rig || Rig->GetPreviewMesh() != Mesh ||
			(!Source.SourceIKRig.IsNull() && !Retargeter) ||
			(Retargeter && Retargeter->GetIKRig(ERetargetSourceOrTarget::Target) != Rig))
		{
			Error = TEXT("The built mesh, skeleton, physics asset and retarget products do not reference each other correctly.");
			return false;
		}
		for (const FCharacterSourceMaterial& Surface : Source.Data.Materials)
		{
			if (!Surface.SharedMaterial.IsNull() || Source.MaterialOverrides.Contains(Surface.Name)) continue;
			const FSkeletalMaterial* Slot = Mesh->GetMaterials().FindByPredicate([&Surface](const FSkeletalMaterial& Candidate)
			{
				return Candidate.MaterialSlotName == Surface.Name;
			});
			UMaterial* Material = Slot ? Cast<UMaterial>(Slot->MaterialInterface.Get()) : nullptr;
			const auto HasGeneratedInput = [Material](EMaterialProperty Property)
			{
				const FExpressionInput* Input = Material ? Material->GetExpressionInputForProperty(Property) : nullptr;
				return Input && Input->Expression && Input->Expression->GetOuter() == Material;
			};
			if (!HasGeneratedInput(MP_BaseColor) || !HasGeneratedInput(MP_Roughness) || !HasGeneratedInput(MP_Metallic) ||
				(Source.Data.Textures.IsValidIndex(Surface.NormalTexture) && !HasGeneratedInput(MP_Normal)))
			{
				Error = TEXT("Rebuild the character to restore its generated material graph for slot: ") + Surface.Name.ToString();
				return false;
			}
		}
		if (const FVoxelAssetProduct* WristProduct = Build.FindProduct(Source.Id, TEXT("RetargetWristIKRig")))
		{
			const UIKRigDefinition* WristRig = Cast<UIKRigDefinition>(WristProduct->Asset.TryLoad());
			const UIKRetargeterController* RetargetController = UIKRetargeterController::GetController(Retargeter);
			if (!WristRig || !RetargetController || WristRig->GetPreviewMesh() != Mesh ||
				RetargetController->GetTargetIKRigForOp(TEXT("Preserve Wrist Positions")) != WristRig)
			{
				Error = TEXT("The built retargeter must use its generated wrist rig.");
				return false;
			}
		}
		if (const FVoxelAssetProduct* Runtime = Build.FindProduct(Source.Id, TEXT("RuntimeIKRig")))
		{
			const UIKRigDefinition* RuntimeRig = Cast<UIKRigDefinition>(Runtime->Asset.TryLoad());
			if (!RuntimeRig || RuntimeRig->GetPreviewMesh() != Mesh ||
				FPackageName::GetLongPackagePath(Runtime->Asset.GetLongPackageName()) != Source.GetManagedDirectory())
			{
				Error = TEXT("Rebuild the character to bind its runtime IK rig to the current skeletal mesh.");
				return false;
			}
		}
		else if (!Source.Data.RuntimeIKChains.IsEmpty())
		{
			Error = TEXT("The built character is missing its authored runtime IK rig.");
			return false;
		}
		const TArray<UObject*> MeshObjects{Mesh};
		FAssetCompilingManager::Get().FinishCompilationForObjects(MeshObjects);
		const FSkeletalMeshRenderData* RenderData = Mesh->GetResourceForRendering();
		const int32 LODCount = Source.LOD.Levels.Num() + 1;
		if (!RenderData || RenderData->LODRenderData.Num() != LODCount || Mesh->GetLODNum() != LODCount)
		{
			Error = TEXT("The built skeletal mesh is missing the configured LOD levels.");
			return false;
		}
		for (int32 Index = 0; Index < LODCount; ++Index)
		{
			const FSkeletalMeshLODInfo* LOD = Mesh->GetLODInfo(Index);
			if (!LOD || RenderData->LODRenderData[Index].GetTotalFaces() == 0 ||
				(Index > 0 && !FMath::IsNearlyEqual(LOD->ScreenSize.Default, Source.LOD.Levels[Index - 1].ScreenSize)))
			{
				Error = FString::Printf(TEXT("The built skeletal LOD %d has missing geometry or an unexpected screen size."), Index);
				return false;
			}
		}
		if (!Source.Data.Poses.IsEmpty())
		{
			const UPoseAsset* Poses = Cast<UPoseAsset>(LoadProduct(Source.Id, TEXT("PoseAsset")));
			if (!Poses || Poses->GetSkeleton() != Skeleton || Poses->GetNumPoses() != Source.Data.Poses.Num())
			{
				Error = TEXT("The built pose asset does not contain the authored poses for this skeleton.");
				return false;
			}
			for (const FVoxelAssetPose& Pose : Source.Data.Poses)
			{
				if (!Poses->GetPoseFNames().Contains(Pose.Name))
				{
					Error = TEXT("The built pose asset is missing the authored pose: ") + Pose.Name.ToString();
					return false;
				}
			}
		}
		for (const FVoxelAssetSocket& Socket : Source.Data.Sockets)
		{
			const FCharacterSourceBone* Bone = Source.Data.Bones.FindByPredicate([&Socket](const FCharacterSourceBone& Candidate)
			{
				return Candidate.Id == Socket.Bone;
			});
			const USkeletalMeshSocket* NativeSocket = Mesh->FindSocket(Socket.Name);
			if (!Bone || !NativeSocket || NativeSocket->BoneName != Bone->Name)
			{
				Error = TEXT("The built skeletal mesh is missing the authored socket: ") + Socket.Name.ToString();
				return false;
			}
		}
		for (const FVoxelAssetCollision& Shape : Source.Data.Collision)
		{
			const FCharacterSourceBone* Bone = Source.Data.Bones.FindByPredicate([&Shape](const FCharacterSourceBone& Candidate)
			{
				return Candidate.Id == Shape.Bone;
			});
			const int32 BodyIndex = Bone ? Physics->FindBodyIndex(Bone->Name) : INDEX_NONE;
			const USkeletalBodySetup* Body = Physics->SkeletalBodySetups.IsValidIndex(BodyIndex) ? Physics->SkeletalBodySetups[BodyIndex].Get() : nullptr;
			if (!Body || !Body->AggGeom.BoxElems.ContainsByPredicate([&Shape](const FKBoxElem& Box)
			{
				return Box.GetName() == Shape.Name;
			}))
			{
				Error = TEXT("The built physics asset is missing the authored collision box: ") + Shape.Name.ToString();
				return false;
			}
		}
		for (const FAnimationAuthoringClip& Clip : Source.Data.Animations)
		{
			if (!Clip.bIncludeInBuild)
			{
				continue;
			}
			const UAnimSequence* Sequence = Cast<UAnimSequence>(LoadProduct(Clip.Id, TEXT("Animation")));
			if (!Sequence || Sequence->GetSkeleton() != Skeleton)
			{
				Error = TEXT("The built character animation is missing or references the wrong skeleton: ") + Clip.Name.ToString();
				return false;
			}
		}
		return true;
	}
	FString EmbeddedDataHash(const FCharacterSourceData& Data)
	{
		class FCharacterBuildArchive final : public FObjectAndNameAsStringProxyArchive
		{
		public:
			explicit FCharacterBuildArchive(FArchive& Inner)
				: FObjectAndNameAsStringProxyArchive(Inner, false)
			{
			}

			virtual bool ShouldSkipProperty(const FProperty* Property) const override
			{
				const UStruct* Owner = Property->GetOwnerStruct();
				const FName Name = Property->GetFName();
				return (Owner == FCharacterSourceMeshPart::StaticStruct() && (Name == TEXT("bVisible") || Name == TEXT("bLocked"))) ||
					(Owner == FCharacterSourceBone::StaticStruct() && Name == TEXT("bLocked")) ||
					(Owner == FAssetSourceTexture::StaticStruct() && (Name == TEXT("bVisible") || Name == TEXT("Id"))) ||
					(Owner == FCharacterSourceMaterial::StaticStruct() && Name == TEXT("Id")) ||
				(Owner == FVoxelAssetSocket::StaticStruct() && (Name == GET_MEMBER_NAME_CHECKED(FVoxelAssetSocket, PreviewAsset) ||
					Name == GET_MEMBER_NAME_CHECKED(FVoxelAssetSocket, PreviewSocket))) ||
					FObjectAndNameAsStringProxyArchive::ShouldSkipProperty(Property);
			}
		};
		TArray64<uint8> Bytes;
		FMemoryWriter64 Writer(Bytes, true);
		FCharacterBuildArchive Archive(Writer);
		FCharacterSourceData::StaticStruct()->SerializeItem(Archive, const_cast<FCharacterSourceData*>(&Data), nullptr);
		return FSHA1::HashBuffer(Bytes.GetData(), Bytes.Num()).ToString();
	}

	template <typename EntryType>
	void PreserveCharacterSurfaceIds(TArray<EntryType>& Entries, const TArray<EntryType>& PreviousEntries)
	{
		TSet<FGuid> ReusedIds;
		for (EntryType& Entry : Entries)
		{
			const EntryType* Previous = PreviousEntries.FindByPredicate([&Entry, &ReusedIds](const EntryType& Candidate)
			{
				return Candidate.Name == Entry.Name && Candidate.Id.IsValid() && !ReusedIds.Contains(Candidate.Id);
			});
			Entry.Id = Previous ? Previous->Id : FGuid::NewGuid();
			ReusedIds.Add(Entry.Id);
		}
	}

	bool ApplyBlenderFBXMaterials(const TMap<FName, FCharacterBlenderFBXMaterial>& Declarations,
		const TArray<UMaterialInterface*>& ImportedMaterials, int32 ImportedTextureCount, FCharacterSourceData& Data, FString& Error)
	{
		if (Declarations.IsEmpty()) return true;
		check(ImportedMaterials.Num() == Data.Materials.Num());

		TSet<int32> NativeTextureIndices;
		for (const FCharacterSourceMaterial& Surface : Data.Materials)
		{
			for (const int32 Index : {Surface.BaseColorTexture, Surface.NormalTexture, Surface.MetallicRoughnessTexture,
				Surface.RoughnessTexture, Surface.MetallicTexture})
			{
				NativeTextureIndices.Add(Index);
			}
		}

		TMap<int32, int32> LinearTextureIndices;
		const auto BindMap = [&](FName Slot, FName TextureName, FName PropertyName, FName FactorName, EMaterialProperty Property,
			UMaterialInterface& Material, int32& TextureIndex, float& Factor)
		{
			if (TextureName.IsNone() || TextureIndex != INDEX_NONE)
			{
				return true;
			}
			const UMaterial* Graph = Cast<UMaterial>(&Material);
			if (const UMaterialEditorOnlyData* EditorData = Graph ? Graph->GetEditorOnlyData() : nullptr)
			{
				const FScalarMaterialInput& Input = Property == MP_Roughness ? EditorData->Roughness : EditorData->Metallic;
				if (Input.UseConstant)
				{
					Factor = Input.Constant;
					return true;
				}
				if (Input.Expression)
				{
					if (const UMaterialExpressionConstant* Constant = Cast<UMaterialExpressionConstant>(Input.Expression))
					{
						Factor = Constant->R;
					}
					return true;
				}
			}
			float NativeFactor = 0.f;
			if (Material.GetScalarParameterValue(FMaterialParameterInfo(FactorName), NativeFactor, true) ||
				Material.GetScalarParameterValue(FMaterialParameterInfo(PropertyName), NativeFactor, true))
			{
				Factor = NativeFactor;
				return true;
			}

			int32 ImportedIndex = INDEX_NONE;
			for (int32 Index = 0; Index < ImportedTextureCount; ++Index)
			{
				if (Data.Textures[Index].Name != TextureName) continue;
				if (ImportedIndex != INDEX_NONE)
				{
					Error = FString::Printf(TEXT("FBX material slot '%s' has an ambiguous fallback texture name '%s'."),
						*Slot.ToString(), *TextureName.ToString());
					return false;
				}
				ImportedIndex = Index;
			}
			if (ImportedIndex == INDEX_NONE)
			{
				Error = FString::Printf(TEXT("FBX material slot '%s' has a missing fallback texture '%s'. Use the exact imported texture name."),
					*Slot.ToString(), *TextureName.ToString());
				return false;
			}

			if (const int32* LinearIndex = LinearTextureIndices.Find(ImportedIndex))
			{
				TextureIndex = *LinearIndex;
			}
			else
			{
				TextureIndex = ImportedIndex;
				const FCharacterSourceTexture& Imported = Data.Textures[ImportedIndex];
				if (NativeTextureIndices.Contains(ImportedIndex) && (Imported.bSRGB || Imported.Compression != TC_Masks))
				{
					// Keep native material bindings and their texture settings intact.
					FCharacterSourceTexture Linear = Imported;
					const FString NameStem = TextureName.ToString() + TEXT("_LinearMask");
					Linear.Name = FName(*NameStem);
					for (int32 Suffix = 2; Data.Textures.ContainsByPredicate([&Linear](const FCharacterSourceTexture& Texture)
						{ return Texture.Name == Linear.Name; }); ++Suffix)
					{
						Linear.Name = FName(*FString::Printf(TEXT("%s_%d"), *NameStem, Suffix));
					}
					TextureIndex = Data.Textures.Add(MoveTemp(Linear));
				}
				Data.Textures[TextureIndex].bSRGB = false;
				Data.Textures[TextureIndex].Compression = TC_Masks;
				LinearTextureIndices.Add(ImportedIndex, TextureIndex);
			}
			Factor = 1.f;
			return true;
		};

		TSet<FName> FoundSlots;
		for (int32 Index = 0; Index < Data.Materials.Num(); ++Index)
		{
			FCharacterSourceMaterial& Surface = Data.Materials[Index];
			const FCharacterBlenderFBXMaterial* Declaration = Declarations.Find(Surface.Name);
			if (!Declaration) continue;
			if (FoundSlots.Contains(Surface.Name) || !ImportedMaterials[Index] || !Surface.SharedMaterial.IsNull() ||
				(Declaration->ShininessExponentTexture.IsNone() && Declaration->ReflectionFactorTexture.IsNone()))
			{
				Error = TEXT("An FBX texture fallback requires one embedded material slot and at least one texture: ") +
					Surface.Name.ToString();
				return false;
			}
			FoundSlots.Add(Surface.Name);
			if (Surface.MetallicRoughnessTexture != INDEX_NONE) continue;
			UMaterialInterface& Material = *ImportedMaterials[Index];
			if (!BindMap(Surface.Name, Declaration->ShininessExponentTexture, TEXT("Roughness"), TEXT("RoughnessFactor"),
					MP_Roughness, Material, Surface.RoughnessTexture, Surface.Roughness) ||
				!BindMap(Surface.Name, Declaration->ReflectionFactorTexture, TEXT("Metallic"), TEXT("MetallicFactor"),
					MP_Metallic, Material, Surface.MetallicTexture, Surface.Metallic))
			{
				return false;
			}
		}
		for (const auto& Declaration : Declarations)
		{
			if (!FoundSlots.Contains(Declaration.Key))
			{
			Error = TEXT("No imported material slot matches the FBX texture fallback: ") + Declaration.Key.ToString();
				return false;
			}
		}
		return true;
	}

	bool ReadGLBJson(const FString& Filename, FString& OutJson)
	{
		TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*Filename));
		if (!Reader || Reader->TotalSize() < 20)
		{
			return false;
		}
		uint32 Magic = 0;
		uint32 Version = 0;
		uint32 Length = 0;
		uint32 ChunkLength = 0;
		uint32 ChunkType = 0;
		*Reader << Magic << Version << Length << ChunkLength << ChunkType;
		if (Magic != 0x46546C67 || Version != 2 || Length != Reader->TotalSize() || ChunkType != 0x4E4F534A ||
			ChunkLength == 0 || ChunkLength > Length - 20 || ChunkLength > MAX_int32)
		{
			return false;
		}
		TArray<UTF8CHAR> Bytes;
		Bytes.SetNumUninitialized(ChunkLength);
		Reader->Serialize(Bytes.GetData(), Bytes.Num());
		const FUTF8ToTCHAR JsonText(Bytes.GetData(), Bytes.Num());
		OutJson = FString(JsonText.Length(), JsonText.Get());
		return !Reader->IsError();
	}

	bool ReadGLTFMetadata(const FString& Filename, bool bBinary, int32& UVChannels, FString& Error)
	{
		Error = TEXT("Could not read glTF 2.0 model metadata.");
		FString Json;
		if (!(bBinary ? ReadGLBJson(Filename, Json) : FFileHelper::LoadFileToString(Json, *Filename)))
		{
			return false;
		}
		TSharedPtr<FJsonObject> Root;
		const TArray<TSharedPtr<FJsonValue>>* Meshes = nullptr;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) ||
			!Root || !Root->TryGetArrayField(TEXT("meshes"), Meshes))
		{
			return false;
		}
		UVChannels = 0;
		for (const TSharedPtr<FJsonValue>& Mesh : *Meshes)
		{
			const TSharedPtr<FJsonObject>* MeshObject = nullptr;
			const TArray<TSharedPtr<FJsonValue>>* Primitives = nullptr;
			if (!Mesh->TryGetObject(MeshObject) || !(*MeshObject)->TryGetArrayField(TEXT("primitives"), Primitives))
			{
				return false;
			}
			for (const TSharedPtr<FJsonValue>& Primitive : *Primitives)
			{
				const TSharedPtr<FJsonObject>* PrimitiveObject = nullptr;
				const TSharedPtr<FJsonObject>* Attributes = nullptr;
				if (!Primitive->TryGetObject(PrimitiveObject) || !(*PrimitiveObject)->TryGetObjectField(TEXT("attributes"), Attributes))
				{
					return false;
				}
				if ((*Attributes)->HasField(TEXT("JOINTS_0")) || (*Attributes)->HasField(TEXT("WEIGHTS_0")))
				{
					Error = TEXT("Use FBX for a rigged character. The glTF character importer accepts unrigged geometry.");
					return false;
				}
				int32 Channels = 0;
				while ((*Attributes)->HasField(FString::Printf(TEXT("TEXCOORD_%d"), Channels)))
				{
					++Channels;
				}
				UVChannels = FMath::Max(UVChannels, Channels);
			}
		}
		Error.Reset();
		return true;
	}

	bool ReadOBJUVCount(const FString& Filename, int32& UVChannels, FString& Error)
	{
		FString Contents;
		if (!FFileHelper::LoadFileToString(Contents, *Filename))
		{
			Error = TEXT("Could not read OBJ model data.");
			return false;
		}
		UVChannels = 0;
		UE::String::ParseLines(FStringView(Contents), [&UVChannels](FStringView Line)
		{
			const FStringView Trimmed = Line.TrimStart();
			if (Trimmed.Len() > 2 && Trimmed.StartsWith(TEXT("vt")) && FChar::IsWhitespace(Trimmed[2]))
			{
				UVChannels = 1;
			}
		});
		return true;
	}

	class FCharacterImport
	{
	public:
		FCharacterImport()
			: Directory(TEXT("/Game/Developers/Temp/Character") / FGuid::NewGuid().ToString(EGuidFormats::Digits))
		{
		}

		~FCharacterImport()
		{
			FAssetCompilingManager::Get().FinishCompilationForObjects(Objects);
			for (UObject* Object : Objects)
			{
				if (UAnimSequence* Animation = Cast<UAnimSequence>(Object))
				{
					Animation->WaitOnExistingCompression();
				}
				FAssetRegistryModule::AssetDeleted(Object);
				Object->ClearFlags(RF_Public | RF_Standalone);
				Object->SetFlags(RF_Transient);
				Object->GetOutermost()->SetDirtyFlag(false);
			}
		}

		bool Read(const FString& Filename, UInterchangeGenericAssetsPipeline& Pipeline, TArray<FString>& Warnings, FString& Error,
			bool bGLTFMaterials = false, UInterchangePipelineBase* AnimationImportPipeline = nullptr)
		{
			FImportAssetParameters Parameters;
			Parameters.bIsAutomated = true;
			Parameters.bReplaceExisting = false;
			Parameters.OverridePipelines.Add(FSoftObjectPath(&Pipeline));
			if (AnimationImportPipeline)
			{
				Parameters.OverridePipelines.Add(FSoftObjectPath(AnimationImportPipeline));
			}
			TStrongObjectPtr<UInterchangeGLTFPipeline> GLTFPipeline;
			if (bGLTFMaterials)
			{
				GLTFPipeline.Reset(NewObject<UInterchangeGLTFPipeline>());
				Parameters.OverridePipelines.Add(FSoftObjectPath(GLTFPipeline.Get()));
			}
			TStrongObjectPtr<UInterchangeSourceData> Data(UInterchangeManager::CreateSourceData(Filename));
			const auto Result = UInterchangeManager::GetInterchangeManager().ImportAssetWithResult(Directory, Data.Get(), Parameters);
			for (UObject* Object : Result->GetImportedObjects())
			{
				if (Object && Object->GetOutermost()->GetName().StartsWith(Directory + TEXT("/")))
				{
					Objects.AddUnique(Object);
				}
			}
			TArray<FAssetData> RegistryAssets;
			FAssetRegistryModule::GetRegistry().GetAssetsByPath(*Directory, RegistryAssets, true);
			for (const FAssetData& Entry : RegistryAssets)
			{
				if (UObject* Object = Entry.GetAsset())
				{
					Objects.AddUnique(Object);
				}
			}
			FAssetCompilingManager::Get().FinishCompilationForObjects(Objects);
			for (const UInterchangeResult* Message : Result->GetResults()->GetResults())
			{
				if (Message->GetResultType() == EInterchangeResultType::Error)
				{
					Error = Message->GetText().ToString();
					return false;
				}
				if (Message->GetResultType() == EInterchangeResultType::Warning)
				{
					Warnings.Add(Message->GetText().ToString());
				}
			}
			return true;
		}

		FString Directory;
		TArray<UObject*> Objects;
	};

	bool ReadEmbeddedClips(const FCharacterImport& Import, const USkeleton& Skeleton, const FCharacterSourceData& Rig,
		const TArray<FAnimationAuthoringClip>& Previous, TArray<FAnimationAuthoringClip>& Result, FString& Error)
	{
		TArray<FAnimationAuthoringBone> Bones;
		AssetMeshSourceGeometry::GetAuthoringBones(Rig, Bones);
		for (UObject* Object : Import.Objects)
		{
			UAnimSequence* Sequence = Cast<UAnimSequence>(Object);
			if (!Sequence)
			{
				continue;
			}
			if (Sequence->GetSkeleton() != &Skeleton)
			{
				Error = TEXT("Animation did not import against the character skeleton: ") + Sequence->GetName();
				return false;
			}
			FAnimationAuthoringClip Clip;
			const FAnimationAuthoringClip* Old = Previous.FindByPredicate([Sequence](const FAnimationAuthoringClip& Entry)
			{
				return Entry.Name == Sequence->GetFName();
			});
			if (Old)
			{
				Clip.Id = Old->Id;
			}
			if (!FAnimationAuthoringImport::ImportSequence(*Sequence, Bones, Clip, Error))
			{
				return false;
			}
			static const FName PoseCheckName(TEXT("LimbCheck"));
			Clip.bIncludeInBuild = Old ? Old->bIncludeInBuild : Clip.Name != PoseCheckName;
			if (Old) Clip.bLoop = Old->bLoop;
			Clip.bLocked = Old && Old->bLocked;
			Result.Add(MoveTemp(Clip));
		}
		Result.Sort([](const FAnimationAuthoringClip& Left, const FAnimationAuthoringClip& Right)
		{
			return Left.Name.LexicalLess(Right.Name);
		});
		return true;
	}

	bool ReadEmbeddedAnimationFile(const UCharacterAsset& Source, const FCharacterSourceData& Rig, USkeleton& Skeleton,
		FCharacterAnimationFile& File, TArray<FAnimationAuthoringClip>& Clips, TArray<FString>& Warnings, FString& Error, bool bOnlyTrackedClips = false)
	{
		const FString Absolute = FPaths::ConvertRelativePathToFull(File.Filename);
		if (!FPaths::GetExtension(Absolute).Equals(TEXT("fbx"), ESearchCase::IgnoreCase) || !FPaths::FileExists(Absolute))
		{
			Error = TEXT("Could not read the animation FBX: ") + Absolute;
			return false;
		}
		TArray<FAnimationAuthoringClip> Previous;
		for (const FAnimationAuthoringClip& Clip : Source.Data.Animations)
		{
			if (File.Clips.Contains(Clip.Id))
			{
				Previous.Add(Clip);
			}
		}
		TStrongObjectPtr<UInterchangeGenericAssetsPipeline> Pipeline(NewObject<UInterchangeGenericAssetsPipeline>());
		Pipeline->CommonSkeletalMeshesAndAnimationsProperties->bImportOnlyAnimations = true;
		Pipeline->CommonSkeletalMeshesAndAnimationsProperties->Skeleton = &Skeleton;
		Pipeline->MeshPipeline->bImportSkeletalMeshes = false;
		Pipeline->MeshPipeline->bImportStaticMeshes = false;
		Pipeline->MaterialPipeline->bImportMaterials = false;
		Pipeline->AnimationPipeline->bImportAnimations = true;
		TStrongObjectPtr<UAssetAnimationImportPipeline> AnimationImportPipeline(NewObject<UAssetAnimationImportPipeline>());
		const FCharacterSourceBone& Root = Rig.Bones[0];
		AnimationImportPipeline->SetReferenceRoot(Root.Name, Root.LocalTransform.GetScale3D());
		FCharacterImport Import;
		if (!Import.Read(Absolute, *Pipeline, Warnings, Error, false, AnimationImportPipeline.Get()) ||
			!ReadEmbeddedClips(Import, Skeleton, Rig, Previous, Clips, Error))
		{
			return false;
		}
		if (Clips.IsEmpty())
		{
			Error = TEXT("The FBX yielded no animation takes: ") + Absolute;
			return false;
		}
		if (!AssetAnimationReplace::ApplyLoopManifest(Absolute, Source.Data.Animations, Clips, Error)) return false;
		AssetAnimationReplace::PreserveEmbeddedSourceName(Source.SourceFile, Absolute, Source.Data.Animations, Clips);
		if (bOnlyTrackedClips)
		{
			Clips.RemoveAll([&File](const FAnimationAuthoringClip& Clip) { return !File.Clips.Contains(Clip.Id); });
		}
		File.Clips.Reset(Clips.Num());
		for (const FAnimationAuthoringClip& Clip : Clips)
		{
			File.Clips.Add(Clip.Id);
		}
		return true;
	}

	template <typename SlotType>
	bool ReadEmbeddedMaterials(const TArray<SlotType>& Slots, const FCharacterImport& Import, FCharacterSourceData& Data,
		TArray<UMaterialInterface*>& ImportedMaterials, FString& Error)
	{
		for (const SlotType& Slot : Slots)
		{
			if (!AssetMeshSourceMaterials::Read(Slot.MaterialSlotName, Slot.MaterialInterface, Import.Directory, Data, Error))
			{
				return false;
			}
			ImportedMaterials.Add(Slot.MaterialInterface.Get());
		}
		return true;
	}

	bool ReadStaticEmbeddedMeshes(const TArray<UObject*>& Objects, const FCharacterImport& Import, int32 UVChannels,
		FCharacterSourceData& Data, TArray<UMaterialInterface*>& ImportedMaterials, FString& Error)
	{
		struct FMeshSource
		{
			UStaticMesh* Mesh;
			FString Key;
			FName Name;
		};
		TArray<FMeshSource> Meshes;
		Meshes.Reserve(Objects.Num());
		for (UObject* Object : Objects)
		{
			UStaticMesh* Mesh = CastChecked<UStaticMesh>(Object);
			FMeshSource& Source = Meshes.Add_GetRef(FMeshSource{Mesh, Mesh->GetName(), Mesh->GetFName()});
			if (const UInterchangeAssetImportData* ImportData = Cast<UInterchangeAssetImportData>(Mesh->GetAssetImportData());
				ImportData && !ImportData->NodeUniqueID.IsEmpty())
			{
				Source.Key = ImportData->NodeUniqueID;
				if (const UInterchangeBaseNode* FactoryNode = ImportData->GetStoredNode(Source.Key))
				{
					const FString Name = FactoryNode->GetDisplayLabel();
					if (!Name.IsEmpty())
					{
						Source.Name = FName(*Name);
					}
				}
			}
		}
		Meshes.Sort([](const FMeshSource& Left, const FMeshSource& Right) { return Left.Key < Right.Key; });
		TMap<FString, int32> MaterialBindings;
		TSet<FName> UsedSlotNames;
		for (const FMeshSource& Source : Meshes)
		{
			TArray<int32> MaterialSlots;
			for (const FStaticMaterial& Slot : Source.Mesh->GetStaticMaterials())
			{
				const FString Key = Slot.MaterialSlotName.ToString() + TEXT("|") + GetPathNameSafe(Slot.MaterialInterface.Get());
				if (const int32* Existing = MaterialBindings.Find(Key))
				{
					MaterialSlots.Add(*Existing);
					continue;
				}
				if (!AssetMeshSourceMaterials::Read(Slot.MaterialSlotName, Slot.MaterialInterface, Import.Directory, Data, Error))
				{
					return false;
				}
				ImportedMaterials.Add(Slot.MaterialInterface.Get());
				FCharacterSourceMaterial& Material = Data.Materials.Last();
				const FString Name = Material.Name.ToString();
				int32 Suffix = 2;
				while (UsedSlotNames.Contains(Material.Name))
				{
					Material.Name = FName(*FString::Printf(TEXT("%s_%d"), *Name, Suffix++));
				}
				UsedSlotNames.Add(Material.Name);
				const int32 NewSlot = Data.Materials.Num() - 1;
				MaterialBindings.Add(Key, NewSlot);
				MaterialSlots.Add(NewSlot);
			}
			const int32 FirstCorner = Data.Corners.Num();
			if (!AssetMeshSourceGeometry::ReadMesh(*Source.Mesh, MaterialSlots, Source.Name, Source.Key, Data, Error))
			{
				return false;
			}
			if (UVChannels != INDEX_NONE)
			{
				for (int32 Index = FirstCorner; Index < Data.Corners.Num(); ++Index)
				{
					// The translators supply preview UVs when the file lacks UV attributes.
					TArray<FVector2f>& UVs = Data.Corners[Index].UVs;
					UVs.SetNum(FMath::Min(UVChannels, UVs.Num()), EAllowShrinking::No);
				}
			}
		}
		return true;
	}

	template <typename SlotType>
	bool WriteEmbeddedMaterials(const UCharacterAsset& Source, const FString& Directory, TArray<SlotType>& Slots,
		TArray<UObject*>& Created, FString& Error, TMap<const UObject*, FName>* SourceNames = nullptr)
	{
		TArray<UMaterialInterface*> Materials;
		if (!AssetMeshSourceMaterials::Write(Source.Data, Source.MaterialOverrides, Directory, Materials, Created, Error, SourceNames))
		{
			return false;
		}
		for (int32 Index = 0; Index < Source.Data.Materials.Num(); ++Index)
		{
			const FName Name = Source.Data.Materials[Index].Name;
			Slots.Emplace(Materials[Index], Name, Name);
		}
		return true;
	}

	template <typename AssetType>
	AssetType* NewCharacterBuildObject(const FString& Directory)
	{
		const FString Name = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		return NewObject<AssetType>(CreatePackage(*(Directory / Name)), FName(*Name), RF_Public | RF_Standalone);
	}

	FString BuildAssetStem(const UCharacterAsset& Source)
	{
		return ObjectTools::SanitizeObjectName(Source.AssetName.IsNone() ? Source.GetName() : Source.AssetName.ToString());
	}

	FBox ResolveHumanoidIconBounds(const FCharacterSourceData& Data, const USkeletalMesh& Mesh)
	{
		const FReferenceSkeleton& Skeleton = Mesh.GetRefSkeleton();
		const int32 Head = Skeleton.FindBoneIndex(TEXT("head"));
		if (Head == INDEX_NONE || Skeleton.FindBoneIndex(TEXT("pelvis")) == INDEX_NONE ||
			Skeleton.FindBoneIndex(TEXT("hand_l")) == INDEX_NONE || Skeleton.FindBoneIndex(TEXT("hand_r")) == INDEX_NONE)
		{
			return FBox(ForceInit);
		}

		FBox Bounds(ForceInit);
		const int32 SourceHead = Data.Bones.IndexOfByPredicate([](const FCharacterSourceBone& Bone) { return Bone.Name == TEXT("head"); });
		if (SourceHead != INDEX_NONE)
		{
			TBitArray<> HeadBones(false, Data.Bones.Num());
			HeadBones[SourceHead] = true;
			for (int32 Index = SourceHead + 1; Index < Data.Bones.Num(); ++Index)
			{
				const int32 Parent = Data.Bones[Index].Parent;
				HeadBones[Index] = Parent >= 0 && Parent < Index && HeadBones[Parent];
			}
			for (const FCharacterSourceVertex& Vertex : Data.Vertices)
			{
				float HeadWeight = 0.f;
				for (const FCharacterSourceWeight& Weight : Vertex.Weights)
				{
					if (HeadBones.IsValidIndex(Weight.Bone) && HeadBones[Weight.Bone])
					{
						HeadWeight += Weight.Weight;
					}
				}
				if (HeadWeight >= 0.5f)
				{
					Bounds += FVector(Vertex.Position);
				}
			}
		}

		const TArray<FTransform>& Pose = Skeleton.GetRefBonePose();
		FTransform HeadTransform = Pose[Head];
		for (int32 Parent = Skeleton.GetParentIndex(Head); Parent != INDEX_NONE; Parent = Skeleton.GetParentIndex(Parent))
		{
			HeadTransform = HeadTransform * Pose[Parent];
		}
		const FVector HeadBase = HeadTransform.GetLocation();
		const double HeadHeight = FMath::Max(1.0, Mesh.GetBounds().GetBox().Max.Z - HeadBase.Z);
		if (!Bounds.IsValid)
		{
			const FVector HalfWidth(HeadHeight * 0.55, HeadHeight * 0.55, HeadHeight * 0.5);
			const FVector Center = HeadBase + FVector(0, 0, HeadHeight * 0.5);
			return FBox(Center - HalfWidth, Center + HalfWidth);
		}
		// Hair can be weighted to the head even when it extends below the portrait.
		Bounds.Min.Z = FMath::Min(HeadBase.Z - HeadHeight * 0.15, Bounds.Max.Z - 1.0);
		return Bounds;
	}

	UTexture2D* CreateBuildIcon(const UCharacterAsset& Source, USkeletalMesh& Mesh, const FString& Directory, FString& Error)
	{
		if (!FApp::CanEverRender())
		{
			Error = TEXT("Icon rendering requires an editor RHI. Enable rendering when building from a commandlet.");
			return nullptr;
		}
		FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreatePhysicsScene(false));
		TStrongObjectPtr<UTextureCube> Environment;
		if (!AssetAuthoringPreviewScene::ConfigureIconScene(Scene, Environment, Error))
		{
			return nullptr;
		}
		USkeletalMeshComponent* Subject = AssetAuthoringPreviewScene::AddSkeletalIconSubject(Scene, Mesh);
		UPrimitiveComponent* Components[] = {Subject};
		constexpr int32 Size = 256;
		TArray<FColor> Pixels;
		FVoxelAssetThumbnailFraming Framing = Source.ThumbnailFraming;
		if (!Framing.bUseCustomBounds)
		{
			const FBox HeadBounds = ResolveHumanoidIconBounds(Source.Data, Mesh);
			if (HeadBounds.IsValid)
			{
				Framing.bUseCustomBounds = true;
				Framing.Center = HeadBounds.GetCenter();
				Framing.HalfExtent = HeadBounds.GetExtent().ComponentMax(FVector(1));
			}
		}
		if (!AssetAuthoringPreviewScene::RenderIcon(Scene, Components, Subject->Bounds.GetBox(), Framing, Size, Pixels, Error))
		{
			return nullptr;
		}
		UTexture2D* Texture = NewCharacterBuildObject<UTexture2D>(Directory);
		AssetAuthoringPreviewScene::InitializeIconTexture(*Texture, Size, Pixels);
		Texture->PostEditChange();
		return Texture;
	}

	bool CreateRetargetProducts(const UCharacterAsset& Source, USkeletalMesh& Mesh, const FString& Directory,
		FVoxelAssetBuild& Build, TArray<UObject*>& Created, FString& Error)
	{
		const FScopedExternalAssetVisibility Visibility(Directory);
		UIKRigDefinition* Rig = NewCharacterBuildObject<UIKRigDefinition>(Directory);
		Created.Add(Rig);
		if (!AssetAuthoringRetarget::ConfigureRig(*Rig, Mesh, Error))
		{
			return false;
		}
		FVoxelAssetProduct& RigProduct = Build.Products.AddDefaulted_GetRef();
		RigProduct.Source = Source.Id;
		RigProduct.Kind = TEXT("IKRig");
		RigProduct.Asset = FSoftObjectPath(Rig);
		if (Source.SourceIKRig.IsNull()) return true;
		UIKRetargeter* Retargeter = NewCharacterBuildObject<UIKRetargeter>(Directory);
		Created.Add(Retargeter);
		if (!AssetAuthoringRetarget::ConfigureRetargeter(*Retargeter, *Rig, Source.SourceIKRig, Error)) return false;
		UIKRetargeterController& Controller = *UIKRetargeterController::GetController(Retargeter);
		CharacterRetargetCalibration::FHumanoid Humanoid;
		if (CharacterRetargetCalibration::Resolve(Controller, Mesh, Humanoid))
		{
			UIKRigDefinition* WristRig = NewCharacterBuildObject<UIKRigDefinition>(Directory);
			Created.Add(WristRig);
			if (!CharacterRetargetCalibration::Configure(Controller, *Rig, *WristRig, Mesh, Humanoid))
			{
				Error = TEXT("Cannot configure humanoid retarget calibration.");
				return false;
			}
			FVoxelAssetProduct& WristProduct = Build.Products.AddDefaulted_GetRef();
			WristProduct.Source = Source.Id;
			WristProduct.Kind = TEXT("RetargetWristIKRig");
			WristProduct.Asset = FSoftObjectPath(WristRig);
		}
		FVoxelAssetProduct& RetargetProduct = Build.Products.AddDefaulted_GetRef();
		RetargetProduct.Source = Source.Id;
		RetargetProduct.Kind = TEXT("Retargeter");
		RetargetProduct.Asset = FSoftObjectPath(Retargeter);
		return true;
	}

	bool AddBuildRigProducts(const UCharacterAsset& Source, USkeletalMesh& Mesh, const FString& Directory,
		TArray<UObject*>& Created, FString& Error)
	{
		const FScopedExternalAssetVisibility Visibility(Directory);
		if (!Source.Data.RuntimeIKChains.IsEmpty())
		{
			UIKRigDefinition* Rig = NewCharacterBuildObject<UIKRigDefinition>(Directory);
			Created.Add(Rig);
			if (!AssetRigAttachments::ConfigureRuntimeIK(Source.Data, Mesh, *Rig, Error))
			{
				return false;
			}
		}
		else
		{
			TArray<FVoxelAssetProduct> SharedProducts;
			Source.AppendBuildReferences(SharedProducts);
			if (const FVoxelAssetProduct* Shared = SharedProducts.FindByPredicate([&Source](const FVoxelAssetProduct& Entry)
			{
				return Entry.Source == Source.Id && Entry.Kind == TEXT("RuntimeIKRig");
			}))
			{
				UIKRigDefinition* Original = Cast<UIKRigDefinition>(FAssetBuildFiles::LoadUnmodifiedAsset(Shared->Asset));
				if (!Original || !FPackageName::DoesPackageExist(Shared->Asset.GetLongPackageName()))
				{
					Error = TEXT("Could not read the saved migration runtime IK rig: ") + Shared->Asset.ToString();
					return false;
				}
				const FString Name = FGuid::NewGuid().ToString(EGuidFormats::Digits);
				UIKRigDefinition* Rig = DuplicateObject(Original, CreatePackage(*(Directory / Name)), FName(*Name));
				Created.Add(Rig);
				if (!UIKRigController::GetController(Rig)->SetSkeletalMesh(&Mesh))
				{
					Error = TEXT("The migrated runtime IK rig requires bones missing from the built character mesh: ") + Shared->Asset.ToString();
					return false;
				}
			}
		}
		if (!Source.Data.Poses.IsEmpty())
		{
			UPoseAsset* Poses = NewCharacterBuildObject<UPoseAsset>(Directory);
			Created.Add(Poses);
			Poses->SetSkeleton(Mesh.GetSkeleton());
			Poses->SetPreviewMesh(&Mesh);
			FPreviewScene Scene(FPreviewScene::ConstructionValues().SetCreatePhysicsScene(false));
			USkeletalMeshComponent* Subject = AssetAuthoringPreviewScene::AddSkeletalIconSubject(Scene, Mesh);
			Subject->SetComponentSpaceTransformsDoubleBuffering(false);
			TArray<FAnimationAuthoringBone> Bones;
			AssetMeshSourceGeometry::GetAuthoringBones(Source.Data, Bones);
			FAnimationAuthoringRig Rig;
			if (!FAnimationAuthoring::CompileRig(Bones, Rig, Error))
			{
				return false;
			}
			TArray<FTransform> LocalPose;
			TArray<FTransform> ComponentPose;
			for (const FVoxelAssetPose& Pose : Source.Data.Poses)
			{
				FAnimationAuthoringClip Clip;
				Clip.Id = Pose.Id;
				Clip.Name = Pose.Name;
				Clip.NumFrames = 1;
				Clip.Tracks = Pose.Tracks;
				if (!FAnimationAuthoring::Evaluate(Rig, &Clip, 0, LocalPose, ComponentPose, Error))
				{
					return false;
				}
				Subject->GetEditableComponentSpaceTransforms() = ComponentPose;
				Poses->AddOrUpdatePose(Pose.Name, Subject, false);
			}
			if (Poses->GetNumPoses() != Source.Data.Poses.Num())
			{
				Error = TEXT("The native Pose Asset did not retain all authored poses.");
				return false;
			}
		}
		return true;
	}

	bool BuildEmbeddedCharacter(UCharacterAsset& Source, const FString& Hash, FString& Error)
	{
		if (Source.Data.Bones.IsEmpty())
		{
			Error = TEXT("Add and weight a character skeleton before building native skeletal assets.");
			return false;
		}
		if (!ValidateEmbeddedSettings(Source, Error) || !AssetRigAttachments::Validate(Source.Data, Error))
		{
			return false;
		}
		FVoxelAssetBuild Build;
		Build.Id = FGuid::NewGuid();
		Build.SourceId = Source.Id;
		Build.SourceHash = Hash;
		const FString Directory = Source.GetManagedDirectory();
		TArray<UObject*> Created;
		bool bComplete = false;
		ON_SCOPE_EXIT
		{
			if (!bComplete && !Created.IsEmpty())
			{
				FAssetCompilingManager::Get().FinishCompilationForObjects(Created);
				for (UObject* Object : Created)
				{
					if (UAnimSequence* Animation = Cast<UAnimSequence>(Object))
					{
						Animation->WaitOnExistingCompression();
					}
				}
				ObjectTools::DeleteObjectsUnchecked(Created);
			}
		};
		const FScopedGeneratedAssetTransaction GeneratedAssetTransaction;
		TArray<FSkeletalMaterial> Materials;
		TMap<const UObject*, FName> SourceNames;
		if (!WriteEmbeddedMaterials(Source, Directory, Materials, Created, Error, &SourceNames))
		{
			return false;
		}
		USkeleton* Skeleton = NewCharacterBuildObject<USkeleton>(Directory);
		USkeletalMesh* Mesh = NewCharacterBuildObject<USkeletalMesh>(Directory);
		Created.Append({Skeleton, Mesh});
		if (!AssetMeshSourceGeometry::WriteMesh(Source.Data, Materials, *Mesh, *Skeleton, Error) ||
			!AssetAuthoringMeshLOD::Apply(*Mesh, Source.LOD, Error))
		{
			return false;
		}
		const TArray<UObject*> MeshObjects{Mesh};
		FAssetCompilingManager::Get().FinishCompilationForObjects(MeshObjects);
		UPhysicsAsset* Physics = NewCharacterBuildObject<UPhysicsAsset>(Directory);
		Created.Add(Physics);
		FText PhysicsError;
		const FPhysAssetCreateParams PhysicsParams;
		if (!FPhysicsAssetUtils::CreateFromSkeletalMesh(Physics, Mesh, PhysicsParams, PhysicsError, true, false) && Source.Data.Collision.IsEmpty())
		{
			Error = PhysicsError.ToString();
			return false;
		}
		Mesh->SetPhysicsAsset(Physics);
		Physics->SetPreviewMesh(Mesh);
		if (!Source.AnimationReferenceMesh.IsNull())
		{
			USkeletalMesh* Reference = Source.AnimationReferenceMesh.LoadSynchronous();
			if (!Reference)
			{
				Error = TEXT("Could not load the animation reference mesh.");
				return false;
			}
			if (!PreserveAnimationReference(Source, *Mesh, *Reference, Directory, Error, false))
			{
				return false;
			}
		}
		if (!PreservePublishedSkeleton(Source, *Mesh, Directory, Error, false)) return false;
		if (!AssetRigAttachments::ApplyMeshSockets(Source.Data, *Mesh, Error) ||
			!AssetRigAttachments::ApplyCollision(Source.Data, *Mesh, *Physics, Error) ||
			!AddBuildRigProducts(Source, *Mesh, Directory, Created, Error))
		{
			return false;
		}
		for (const auto& Slot : Source.MontageSlotGroups)
		{
			if (Slot.Key.IsNone() || Slot.Value.IsNone())
			{
				Error = TEXT("Give every montage slot and group a name.");
				return false;
			}
			Skeleton->SetSlotGroupName(Slot.Key, Slot.Value);
		}
		for (UObject* Object : Created)
		{
			FVoxelAssetProduct& Product = Build.Products.AddDefaulted_GetRef();
			Product.Source = Source.Id;
			Product.Kind = Kind(*Object);
			Product.Asset = FSoftObjectPath(Object);
			Product.SourceName = SourceNames.FindRef(Object);
		}
		if (!CreateRetargetProducts(Source, *Mesh, Directory, Build, Created, Error))
		{
			return false;
		}
		UTexture2D* Icon = CreateBuildIcon(Source, *Mesh, Directory, Error);
		if (!Icon)
		{
			return false;
		}
		Created.Add(Icon);
		FVoxelAssetProduct& IconProduct = Build.Products.AddDefaulted_GetRef();
		IconProduct.Source = Source.Id;
		IconProduct.Kind = TEXT("Icon");
		IconProduct.Asset = FSoftObjectPath(Icon);
		for (const FAnimationAuthoringClip& Clip : Source.Data.Animations)
		{
			if (!Clip.bIncludeInBuild)
			{
				continue;
			}
			UAnimSequence* Sequence = NewCharacterBuildObject<UAnimSequence>(Directory);
			Created.Add(Sequence);
			if (!AssetMeshSourceGeometry::WriteAnimation(Source.Data, Clip, *Mesh, *Sequence, Error))
			{
				return false;
			}
			for (const FAnimationAuthoringMarker& Marker : Clip.Markers)
			{
				Skeleton->AddNewAnimationNotify(Marker.Name);
			}
			FVoxelAssetProduct& Product = Build.Products.AddDefaulted_GetRef();
			Product.Source = Clip.Id;
			Product.Kind = TEXT("Animation");
			Product.Asset = FSoftObjectPath(Sequence);
			Product.SourceName = Clip.Name;
		}
		Source.AppendBuildReferences(Build.Products);
		FAssetCompilingManager::Get().FinishCompilationForObjects(Created);
		if (!ValidateEmbeddedProducts(Source, Build, Error)) return false;

		for (UObject* Object : Created)
		{
			if (UAnimSequence* Sequence = Cast<UAnimSequence>(Object))
			{
				Sequence->WaitOnExistingCompression();
			}
			FAssetRegistryModule::AssetCreated(Object);
			if (!FAssetBuildFiles::Save(Object, Error))
			{
				return false;
			}
		}
		if (!Source.AnimationReferenceMesh.IsNull())
		{
			const FString Filename = FPackageName::LongPackageNameToFilename(Skeleton->GetOutermost()->GetName(), FPackageName::GetAssetPackageExtension());
			FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({Filename}, true);
		}
		for (FVoxelAssetProduct& Product : Build.Products)
		{
			if (Product.Asset.GetLongPackageName().StartsWith(Directory + TEXT("/")))
			{
				Product.PackageHash = FAssetBuildFiles::PackageHash(Product.Asset.GetLongPackageName());
				if (Product.PackageHash.IsEmpty())
				{
					Error = TEXT("Could not read the built package: ") + Product.Asset.ToString();
					return false;
				}
			}
		}
		if (!ValidatePackages(Build.Products, Error))
		{
			return false;
		}
		RecordRetiredProducts(Source, Build);
		Build.bSaved = true;
		bComplete = FAssetNativeBuildCommit::Execute(Source, Source.LastBuild, Build, Directory,
			[&Source](const FVoxelAssetBuild& Candidate, FString& OutValidationError)
			{
				return ValidatePackages(Candidate.Products, OutValidationError) && ValidateEmbeddedProducts(Source, Candidate, OutValidationError);
			}, Error, Source.MontageSlotGroups);
		return bComplete;
	}

}

FString FCharacterAssetEditorService::Fingerprint(const UCharacterAsset& Source)
{
	FString Content = TEXT("CharacterNativeGraph17") + Source.Id.ToString() + Source.FileHash + CharacterAssetEditing::BuildAssetStem(Source);
	Content += AssetAuthoringRetarget::FingerprintSourceRig(Source.SourceIKRig);
	const FVoxelAssetThumbnailFraming& Framing = Source.ThumbnailFraming;
	Content += FString::Printf(TEXT("|%d|%s|%s|%.17g|%.17g|%.17g|"), Framing.bUseCustomBounds,
		*Framing.Center.ToString(), *Framing.HalfExtent.ToString(), Framing.DistanceScale, Framing.PitchOffset, Framing.YawOffset);
	if (!Source.Data.Vertices.IsEmpty())
	{
		Content += TEXT("EmbeddedCharacter1") + CharacterAssetEditing::EmbeddedDataHash(Source.Data);
		for (const FCharacterSourceMaterial& Material : Source.Data.Materials)
		{
			if (!Material.SharedMaterial.IsNull())
			{
				Content += FAssetBuildFiles::PackageHash(Material.SharedMaterial.ToSoftObjectPath().GetLongPackageName());
			}
		}
	}
	TArray<FVoxelAssetProduct> Products = Source.Inputs;
	Source.AppendBuildReferences(Products);
	for (const FVoxelAssetProduct& Entry : Products)
	{
		const FString Package = Entry.Asset.GetLongPackageName();
		const bool bLiveRuntimeInput = !Source.Data.Vertices.IsEmpty() && Entry.Kind == TEXT("RuntimeIKRig");
		const FString Hash = !bLiveRuntimeInput && CharacterAssetEditing::ImportedRelativePath(Package).IsEmpty()
			? Entry.PackageHash : FAssetBuildFiles::PackageHash(Package);
		Content += Entry.Source.ToString() + Entry.Kind.ToString() + Entry.Asset.ToString() + Hash;
	}
	if (!Source.AnimationReferenceMesh.IsNull())
	{
		const FSoftObjectPath Reference = Source.AnimationReferenceMesh.ToSoftObjectPath();
		Content += Reference.ToString() + FAssetBuildFiles::PackageHash(Reference.GetLongPackageName());
		FString SkeletonPackage;
		if (!Source.AnimationReferenceMesh.Get())
		{
			IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
			const FAssetData MeshData = Registry.GetAssetByObjectPath(Registry.GetRedirectedObjectPath(Reference));
			FString SkeletonTag;
			if (MeshData.GetTagValue(USkeletalMesh::GetSkeletonMemberName(), SkeletonTag))
			{
				const FSoftObjectPath SkeletonPath(FPackageName::ExportTextPathToObjectPath(SkeletonTag));
				if (SkeletonPath.IsValid())
				{
					SkeletonPackage = Registry.GetRedirectedObjectPath(SkeletonPath).GetLongPackageName();
				}
			}
		}
		if (SkeletonPackage.IsEmpty())
		{
			if (const USkeletalMesh* Mesh = Source.AnimationReferenceMesh.LoadSynchronous(); Mesh && Mesh->GetSkeleton())
			{
				SkeletonPackage = Mesh->GetSkeleton()->GetOutermost()->GetName();
			}
		}
		if (!SkeletonPackage.IsEmpty())
		{
			Content += FAssetBuildFiles::PackageHash(SkeletonPackage);
		}
	}
	if (const USkeleton* Published = Source.GetPublishedAnimationSkeleton())
	{
		Content += TEXT("|PublishedAnimationSkeleton1|") + Published->GetPathName() +
			FAssetBuildFiles::PackageHash(Published->GetOutermost()->GetName());
	}
	TArray<FName> Slots;
	Source.MontageSlotGroups.GetKeys(Slots);
	Slots.Sort(FNameLexicalLess());
	for (FName Slot : Slots) Content += Slot.ToString() + Source.MontageSlotGroups.FindChecked(Slot).ToString();
	Slots.Reset();
	Source.MaterialOverrides.GetKeys(Slots);
	Slots.Sort(FNameLexicalLess());
	for (FName Slot : Slots)
	{
		Content += Slot.ToString() + Source.MaterialOverrides.FindChecked(Slot).ToString();
	}
	if (!Source.LOD.Levels.IsEmpty())
	{
		// Preserve the fingerprint of builds made with the same legacy LOD settings.
		Content += TEXT("|SkeletalLOD1|");
		for (const FAssetMeshLODLevel& Level : Source.LOD.Levels)
		{
			Content += FString::Printf(TEXT("%.9g|"), static_cast<double>(Level.TriangleRatio));
		}
		Content += TEXT("ScreenSizes|");
		for (const FAssetMeshLODLevel& Level : Source.LOD.Levels)
		{
			Content += FString::Printf(TEXT("%.9g|"), static_cast<double>(Level.ScreenSize));
		}
	}
	const FTCHARToUTF8 Bytes(*Content);
	return FSHA1::HashBuffer(Bytes.Get(), Bytes.Length()).ToString();
}

bool FCharacterAssetEditorService::Import(UCharacterAsset& Source, const FString& Filename, FString& Error, bool bReplaceEditedInputs,
	bool* OutRequiresRigReplacementConfirmation)
{
	FCharacterPreparedImport Prepared;
	return PrepareImport(Source, Filename, Prepared, Error, bReplaceEditedInputs, OutRequiresRigReplacementConfirmation) &&
		ApplyImport(Source, MoveTemp(Prepared), Error);
}

bool FCharacterAssetEditorService::PrepareImport(const UCharacterAsset& Source, const FString& Filename,
	FCharacterPreparedImport& Prepared, FString& Error, bool bReplaceEditedInputs, bool* OutRequiresRigReplacementConfirmation)
{
	using namespace CharacterAssetEditing;
	Error.Reset();
	if (OutRequiresRigReplacementConfirmation)
	{
		*OutRequiresRigReplacementConfirmation = false;
	}
	if (!CanEdit(Source, Error)) return false;
	if (HasLocalEdits(Source) && !bReplaceEditedInputs)
	{
		Error = TEXT("Confirm replacement of edited character source data.");
		return false;
	}
	const FString Absolute = FPaths::ConvertRelativePathToFull(Filename);
	const FString Extension = FPaths::GetExtension(Absolute).ToLower();
	const bool bGLB = Extension == TEXT("glb");
	const bool bGLTF = bGLB || Extension == TEXT("gltf");
	const bool bFBX = Extension == TEXT("fbx");
	const bool bOBJ = Extension == TEXT("obj");
	const FString Hash = FAssetBuildFiles::FileHash(Absolute);
	if ((!bGLTF && !bFBX && !bOBJ) || Hash.IsEmpty())
	{
		Error = TEXT("Select a readable character FBX, GLB, glTF or OBJ file.");
		return false;
	}
	int32 ImportedUVChannels = INDEX_NONE;
	if ((bGLTF && !ReadGLTFMetadata(Absolute, bGLB, ImportedUVChannels, Error)) ||
		(bOBJ && !ReadOBJUVCount(Absolute, ImportedUVChannels, Error)))
	{
		return false;
	}
	TStrongObjectPtr<UInterchangeGenericAssetsPipeline> Pipeline(NewObject<UInterchangeGenericAssetsPipeline>());
	Pipeline->CommonMeshesProperties->bConvertStaticsWithAnimatedTransformToSkeletals = false;
	Pipeline->CommonMeshesProperties->bConvertStaticsInBoneHierarchyToSkeletals = false;
	Pipeline->CommonMeshesProperties->bKeepSectionsSeparate = true;
	Pipeline->CommonMeshesProperties->bBakeMeshes = true;
	Pipeline->MeshPipeline->bImportStaticMeshes = true;
	Pipeline->MeshPipeline->bImportSkeletalMeshes = bFBX;
	Pipeline->MeshPipeline->CombineStaticMeshesBehavior = EInterchangeCombineStaticMeshesBehavior::DoNotCombine;
	Pipeline->MeshPipeline->bCreatePhysicsAsset = false;
	Pipeline->MaterialPipeline->bReuseExistingMaterials = false;
	Pipeline->MaterialPipeline->TexturePipeline->bAllowNonPowerOfTwo = true;
	// Material inputs carry the texture role; color-based guessing can classify purple albedo as a normal map.
	Pipeline->MaterialPipeline->TexturePipeline->bDetectNormalMapTexture = false;
	Pipeline->AnimationPipeline->bImportAnimations = bFBX;
	FCharacterImport Import;
	TArray<FString> Warnings;
	if (!Import.Read(Absolute, *Pipeline, Warnings, Error, bGLTF))
	{
		return false;
	}
	FCharacterSourceData Data;
	TArray<UMaterialInterface*> ImportedMaterials;
	TArray<FCharacterAnimationFile> Files = Source.AnimationFiles;
	TArray<UObject*> Textures = Import.Objects.FilterByPredicate([](const UObject* Object) { return Object->IsA<UTexture>(); });
	Textures.Sort([](const UObject& Left, const UObject& Right) { return Left.GetPathName() < Right.GetPathName(); });
	for (UObject* Texture : Textures)
	{
		if (AssetMeshSourceMaterials::ReadTexture(CastChecked<UTexture>(Texture), Data, Error) == INDEX_NONE)
		{
			return false;
		}
	}
	const int32 ImportedTextureCount = Data.Textures.Num();
	const TArray<UObject*> RiggedMeshes = Import.Objects.FilterByPredicate([](UObject* Object) { return Object->IsA<USkeletalMesh>(); });
	const TArray<UObject*> StaticMeshes = Import.Objects.FilterByPredicate([](UObject* Object) { return Object->IsA<UStaticMesh>(); });
	if (RiggedMeshes.IsEmpty())
	{
		if (StaticMeshes.IsEmpty())
		{
			Error = TEXT("The model did not contain any unrigged mesh geometry or a skinned FBX mesh.");
			return false;
		}
		if (!ReadStaticEmbeddedMeshes(StaticMeshes, Import, ImportedUVChannels, Data, ImportedMaterials, Error))
		{
			return false;
		}
		if ((!Files.IsEmpty() || !Source.Data.Bones.IsEmpty() || !Source.Data.Animations.IsEmpty()) && !bReplaceEditedInputs)
		{
			if (OutRequiresRigReplacementConfirmation)
			{
				*OutRequiresRigReplacementConfirmation = true;
			}
			Error = TEXT("Confirm replacing the current rig and animations with unrigged geometry.");
			return false;
		}
		Files.Reset();
	}
	else
	{
		if (!bFBX || RiggedMeshes.Num() != 1)
		{
			Error = TEXT("The FBX must contain one combined skeletal mesh bound to one skeleton.");
			return false;
		}
		if (!StaticMeshes.IsEmpty())
		{
			Warnings.Add(TEXT("Standalone static meshes were omitted from the skinned FBX. Bind the character meshes to the same rig to include them."));
		}
		USkeletalMesh* Mesh = CastChecked<USkeletalMesh>(RiggedMeshes[0]);
		USkeleton* Skeleton = Mesh->GetSkeleton();
		if (!Skeleton)
		{
			Error = TEXT("The FBX skeletal mesh has no skeleton.");
			return false;
		}
		if (!AssetMeshSourceGeometry::ReadMesh(*Mesh, Data, Error) ||
			!ReadEmbeddedMaterials(Mesh->GetMaterials(), Import, Data, ImportedMaterials, Error))
		{
			return false;
		}
		for (FCharacterSourceBone& Bone : Data.Bones)
		{
			if (const FCharacterSourceBone* Previous = Source.Data.Bones.FindByPredicate([&Bone](const FCharacterSourceBone& Entry)
			{
				return Entry.Name == Bone.Name;
			}))
			{
				Bone.Id = Previous->Id;
				Bone.bLocked = Previous->bLocked;
			}
		}
		AssetRigAttachments::PreserveForReimport(Source.Data, Data, Warnings);
		AssetRigAttachments::ReadMeshSockets(*Mesh, Data);
		if (const UPhysicsAsset* Physics = Mesh->GetPhysicsAsset(); Physics && Data.Collision.IsEmpty())
		{
			AssetRigAttachments::ReadCollision(*Physics, Data);
		}
		TArray<FAnimationAuthoringClip> Previous;
		for (const FAnimationAuthoringClip& Clip : Source.Data.Animations)
		{
			if (!Files.ContainsByPredicate([&Clip](const FCharacterAnimationFile& File) { return File.Clips.Contains(Clip.Id); }))
			{
				Previous.Add(Clip);
			}
		}
		if (!ReadEmbeddedClips(Import, *Skeleton, Data, Previous, Data.Animations, Error))
		{
			return false;
		}
		for (FCharacterAnimationFile& File : Files)
		{
			TArray<FAnimationAuthoringClip> FileClips;
			if (!ReadEmbeddedAnimationFile(Source, Data, *Skeleton, File, FileClips, Warnings, Error, true))
			{
				return false;
			}
			AssetAnimationReplace::AppendTracked(Data.Animations, MoveTemp(FileClips));
		}
		AssetAnimationReplace::PruneUntrackedFiles(Files, Data.Animations);
	}
	for (FCharacterSourceMeshPart& Part : Data.Parts)
	{
		if (const FCharacterSourceMeshPart* Previous = Source.Data.Parts.FindByPredicate([&Part](const FCharacterSourceMeshPart& Entry)
		{
			return Entry.Id == Part.Id;
		}))
		{
			Part.bVisible = Previous->bVisible;
			Part.bLocked = Previous->bLocked;
		}
	}
	if (bFBX && !ApplyBlenderFBXMaterials(Source.BlenderFBXMaterials, ImportedMaterials, ImportedTextureCount, Data, Error))
	{
		return false;
	}
	AssetMeshSourceMaterials::ResolveTextureRoles(Absolute, Data, Warnings);
	PreserveCharacterSurfaceIds(Data.Textures, Source.Data.Textures);
	PreserveCharacterSurfaceIds(Data.Materials, Source.Data.Materials);
	for (const FName Slot : FindUnmatchedMaterialOverrides(Source, Data))
	{
		Warnings.Add(FString::Printf(TEXT("Material override '%s' has no matching imported slot. Resolve it in Asset Details before building."),
			*Slot.ToString()));
	}
	Prepared.Data = MoveTemp(Data);
	Prepared.AnimationFiles = MoveTemp(Files);
	Prepared.File = IFileManager::Get().ConvertToRelativePath(*Absolute);
	Prepared.Hash = Hash;
	Prepared.Warnings = FString::Join(Warnings, TEXT("\n"));
	return true;
}

TArray<FName> FCharacterAssetEditorService::FindUnmatchedMaterialOverrides(const UCharacterAsset& Source, const FCharacterSourceData& ImportedData)
{
	TArray<FName> UnmatchedSlots;
	for (const auto& Override : Source.MaterialOverrides)
	{
		if (!ImportedData.Materials.ContainsByPredicate([&Override](const FCharacterSourceMaterial& Material)
		{
			return Material.Name == Override.Key;
		}))
		{
			UnmatchedSlots.Add(Override.Key);
		}
	}
	UnmatchedSlots.Sort(FNameLexicalLess());
	return UnmatchedSlots;
}

bool FCharacterAssetEditorService::ApplyImport(UCharacterAsset& Source, FCharacterPreparedImport&& Prepared, FString& Error)
{
	using namespace CharacterAssetEditing;
	Error.Reset();
	if (!CanEdit(Source, Error)) return false;
	const FScopedTransaction Transaction(NSLOCTEXT("CharacterEditor", "Import", "Import Character Source"));
	Source.Modify();
	Source.Data = MoveTemp(Prepared.Data);
	Source.ImportedDataHash = EmbeddedDataHash(Source.Data);
	Source.Inputs.Reset();
	Source.AnimationFiles = MoveTemp(Prepared.AnimationFiles);
	Source.SourceFile = MoveTemp(Prepared.File);
	Source.FileHash = MoveTemp(Prepared.Hash);
	Source.MarkPackageDirty();
	Error = MoveTemp(Prepared.Warnings);
	return true;
}

bool FCharacterAssetEditorService::RelinkAnimationFiles(UCharacterAsset& Source, const TArray<FString>& NewFiles,
	bool bApply, FString& Report)
{
	using namespace CharacterAssetEditing;
	Report.Reset();
	if (!CanEdit(Source, Report)) return false;
	const auto Reject = [&Report](const FString& Reason) { Report = Reason; return false; };
	if (NewFiles.IsEmpty() || NewFiles.Num() > Source.AnimationFiles.Num())
		return Reject(TEXT("Specify one existing FBX copy per tracked single-take animation."));

	// File records have no historical digest. Compare both files while the originals still exist.
	TMap<FString, TArray<int32>> Tracked;
	for (int32 Index = 0; Index < Source.AnimationFiles.Num(); ++Index)
	{
		const FString Old = FPaths::ConvertRelativePathToFull(Source.AnimationFiles[Index].Filename);
		if (IFileManager::Get().FileSize(*Old) <= 0) continue;
		const FString Hash = FAssetBuildFiles::FileHash(Old);
		if (!Hash.IsEmpty()) Tracked.FindOrAdd(Hash).Add(Index);
	}

	struct FRelink
	{
		int32 FileIndex;
		int32 ClipIndex;
		FString Filename;
		FName Name;
	};
	TArray<FRelink> Changes;
	TSet<FGuid> Selected;
	TSet<FName> Names;
	const FString Model = FPaths::ConvertRelativePathToFull(Source.SourceFile);
	for (const FString& Filename : NewFiles)
	{
		const FString Absolute = FPaths::ConvertRelativePathToFull(Filename);
		const FString Stem = FPaths::GetBaseFilename(Absolute);
		if (!FPaths::GetExtension(Absolute).Equals(TEXT("fbx"), ESearchCase::IgnoreCase) ||
			Stem.IsEmpty() || Stem.Len() >= NAME_SIZE || !FName::IsValidXName(Stem, INVALID_OBJECTNAME_CHARACTERS) ||
			IFileManager::Get().FileSize(*Absolute) <= 0 || FPaths::IsSamePath(Absolute, Model))
			return Reject(TEXT("Expected an existing standalone animation FBX with a valid clip name: ") + Filename);

		const TArray<int32>* Matches = Tracked.Find(FAssetBuildFiles::FileHash(Absolute));
		if (!Matches || Matches->Num() != 1)
			return Reject(TEXT("Expected exactly one byte-matching tracked FBX. Keep the original until relinking succeeds: ") + Filename);
		const int32 FileIndex = (*Matches)[0];
		const auto& File = Source.AnimationFiles[FileIndex];
		if (File.Clips.Num() != 1 || !File.Clips[0].IsValid() ||
			FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(File.Filename), Model))
			return Reject(TEXT("Only standalone single-clip files can be relinked: ") + File.Filename);
		const FGuid Id = File.Clips[0];
		const FName Name(*Stem);
		if (Name.IsNone() || Selected.Contains(Id) || Names.Contains(Name))
			return Reject(TEXT("Duplicate clip or invalid destination name: ") + Stem);
		Selected.Add(Id);
		Names.Add(Name);
		for (const auto& Other : Source.AnimationFiles)
		{
			if (&Other != &File && (Other.Clips.Contains(Id) ||
				FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(Other.Filename), Absolute)))
				return Reject(TEXT("Ambiguous clip tracking or destination already in use: ") + Filename);
		}
		int32 ClipIndex = INDEX_NONE;
		for (int32 Index = 0; Index < Source.Data.Animations.Num(); ++Index)
		{
			const auto& Clip = Source.Data.Animations[Index];
			if (Clip.Id == Id)
			{
				if (ClipIndex != INDEX_NONE) return Reject(TEXT("Duplicate tracked clip ID: ") + Id.ToString());
				ClipIndex = Index;
			}
			else if (Clip.Name == Name) return Reject(TEXT("Clip name already in use: ") + Stem);
		}
		if (ClipIndex == INDEX_NONE) return Reject(TEXT("Missing tracked clip: ") + Id.ToString());
		const auto& Clip = Source.Data.Animations[ClipIndex];
		Report += FString::Printf(TEXT("\n%s %s -> %s loop=%d markers=%d locked=%d build=%d | %s -> %s"),
			*Id.ToString(EGuidFormats::Digits), *Clip.Name.ToString(), *Stem, Clip.bLoop, Clip.Markers.Num(),
			Clip.bLocked, Clip.bIncludeInBuild, *File.Filename, *Absolute);
		if (Clip.Name != Name || !FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(File.Filename), Absolute))
			Changes.Add(FRelink{FileIndex, ClipIndex, IFileManager::Get().ConvertToRelativePath(*Absolute), Name});
	}
	if (bApply && !Changes.IsEmpty())
	{
		const bool bEdited = HasLocalEdits(Source);
		const FScopedTransaction Transaction(NSLOCTEXT("CharacterEditor", "RelinkAnimations", "Relink Character Animation Files"));
		Source.Modify();
		for (const FRelink& Change : Changes)
		{
			Source.AnimationFiles[Change.FileIndex].Filename = Change.Filename;
			Source.Data.Animations[Change.ClipIndex].Name = Change.Name;
		}
		if (!bEdited) Source.ImportedDataHash = EmbeddedDataHash(Source.Data);
		Source.MarkPackageDirty();
	}
	Report = FString::Printf(TEXT("%s %d file(s). No files were moved or saved."),
		bApply ? TEXT("Relinked") : TEXT("Preview:"), Changes.Num()) + Report;
	return true;
}

bool FCharacterAssetEditorService::ImportAnimation(UCharacterAsset& Source, const FString& Filename, FString& Error, bool bReplaceEditedInputs)
{
	using namespace CharacterAssetEditing;
	Error.Reset();
	if (!CanEdit(Source, Error)) return false;
	if (Source.Data.Bones.IsEmpty())
	{
		Error = TEXT("Import a rigged character source before adding an FBX animation.");
		return false;
	}
	const FString Absolute = FPaths::ConvertRelativePathToFull(Filename);
	const int32 PreviousIndex = Source.AnimationFiles.IndexOfByPredicate([&Absolute](const FCharacterAnimationFile& File)
	{
		return FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(File.Filename), Absolute);
	});
	const bool bEdited = HasLocalEdits(Source);
	if (PreviousIndex != INDEX_NONE && bEdited && !bReplaceEditedInputs)
	{
		Error = TEXT("Confirm replacement of edited animation source data.");
		return false;
	}
	TStrongObjectPtr<USkeletalMesh> Mesh(CreatePreviewMesh(Source, Error));
	if (!Mesh)
	{
		return false;
	}
	FCharacterAnimationFile File;
	if (PreviousIndex != INDEX_NONE)
	{
		File = Source.AnimationFiles[PreviousIndex];
	}
	File.Filename = IFileManager::Get().ConvertToRelativePath(*Absolute);
	TArray<FAnimationAuthoringClip> Clips;
	TArray<FString> Warnings;
	if (!ReadEmbeddedAnimationFile(Source, Source.Data, *Mesh->GetSkeleton(), File, Clips, Warnings, Error))
	{
		return false;
	}
	TSet<FGuid> Replaced;
	if (!AssetAnimationReplace::Prepare(Source.Data.Animations, Source.AnimationFiles, PreviousIndex,
		File, Clips, bEdited && !bReplaceEditedInputs, Replaced, Error))
	{
		return false;
	}
	const FScopedTransaction Transaction(NSLOCTEXT("CharacterEditor", "ImportAnimation", "Import Character Animation"));
	Source.Modify();
	AssetAnimationReplace::Apply(Source.Data.Animations, Source.AnimationFiles, MoveTemp(File), MoveTemp(Clips), Replaced);
	if (!bEdited)
	{
		Source.ImportedDataHash = EmbeddedDataHash(Source.Data);
	}
	Source.MarkPackageDirty();
	Error = FString::Join(Warnings, TEXT("\n"));
	return true;
}

USkeletalMesh* FCharacterAssetEditorService::CreatePreviewMesh(UCharacterAsset& Source, FString& Error, bool bVisiblePartsOnly,
	TMap<FName, int32>* OutPreviewPartsBySlot, TMap<FName, int32>* OutPreviewMaterialsBySlot)
{
	Error.Reset();
	if (OutPreviewPartsBySlot)
	{
		OutPreviewPartsBySlot->Reset();
	}
	if (OutPreviewMaterialsBySlot) OutPreviewMaterialsBySlot->Reset();
	if (Source.Data.Vertices.IsEmpty())
	{
		USkeletalMesh* Legacy = Source.GetSourceMesh();
		return Legacy ? DuplicateObject<USkeletalMesh>(Legacy, GetTransientPackage()) : nullptr;
	}
	if (Source.Data.Bones.IsEmpty())
	{
		Error = TEXT("The character has unrigged geometry.");
		return nullptr;
	}
	TArray<FSkeletalMaterial> Materials;
	TArray<UObject*> Created;
	if (!CharacterAssetEditing::WriteEmbeddedMaterials(Source, FString(), Materials, Created, Error))
	{
		return nullptr;
	}
	TMap<FIntPoint, int32> PreviewSlots;
	if (OutPreviewPartsBySlot)
	{
		TArray<FSkeletalMaterial> PreviewMaterials;
		for (const FCharacterSourceFace& Face : Source.Data.Faces)
		{
			if (!Materials.IsValidIndex(Face.Material))
			{
				Error = TEXT("Invalid triangle material.");
				return nullptr;
			}
			const FIntPoint Key(Face.Part, Face.Material);
			if (!PreviewSlots.Contains(Key))
			{
				const int32 SlotIndex = PreviewMaterials.Add(Materials[Face.Material]);
				const FName SlotName(TEXT("CharacterPreviewSection"), SlotIndex + 1);
				PreviewMaterials[SlotIndex].MaterialSlotName = SlotName;
				PreviewMaterials[SlotIndex].ImportedMaterialSlotName = SlotName;
				PreviewSlots.Add(Key, SlotIndex);
				OutPreviewPartsBySlot->Add(SlotName, Face.Part);
				if (OutPreviewMaterialsBySlot) OutPreviewMaterialsBySlot->Add(SlotName, Face.Material);
			}
		}
		Materials = MoveTemp(PreviewMaterials);
	}
	USkeletalMesh* Mesh = NewObject<USkeletalMesh>(GetTransientPackage(), NAME_None, RF_Transient);
	USkeleton* Skeleton = NewObject<USkeleton>(GetTransientPackage(), NAME_None, RF_Transient);
	return AssetMeshSourceGeometry::WriteMesh(Source.Data, Materials, *Mesh, *Skeleton, Error, bVisiblePartsOnly,
		OutPreviewPartsBySlot ? &PreviewSlots : nullptr) ? Mesh : nullptr;
}

UStaticMesh* FCharacterAssetEditorService::CreatePreviewStaticMesh(UCharacterAsset& Source, FString& Error, bool bVisiblePartsOnly,
	int32 SoloPart, const UStaticMesh* MaterialSource)
{
	Error.Reset();
	TArray<FStaticMaterial> Materials;
	if (MaterialSource && MaterialSource->GetStaticMaterials().Num() == Source.Data.Materials.Num())
	{
		Materials = MaterialSource->GetStaticMaterials();
	}
	else
	{
		TArray<UObject*> Created;
		if (!CharacterAssetEditing::WriteEmbeddedMaterials(Source, FString(), Materials, Created, Error))
		{
			return nullptr;
		}
	}
	UStaticMesh* Mesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
	return AssetMeshSourceGeometry::WriteMesh(Source.Data, Materials, *Mesh, Error, bVisiblePartsOnly, SoloPart) ? Mesh : nullptr;
}

void FCharacterAssetEditorService::GetAuthoringBones(const UCharacterAsset& Source, TArray<FAnimationAuthoringBone>& Bones)
{
	AssetMeshSourceGeometry::GetAuthoringBones(Source.Data, Bones);
}

bool FCharacterAssetEditorService::BindUnweightedVertices(FCharacterSourceData& Data, int32& OutCount, FString& Error,
	const TArray<FGuid>& InfluenceBones)
{
	OutCount = 0;
	TArray<FAnimationAuthoringBone> Bones;
	AssetMeshSourceGeometry::GetAuthoringBones(Data, Bones);
	FVoxelAssetAutoBinding Binding;
	if (!Binding.Initialize(Bones, InfluenceBones, 4, Error))
	{
		return false;
	}
	TMap<FGuid, int32> Indices;
	for (int32 Index = 0; Index < Bones.Num(); ++Index)
	{
		Indices.Add(Bones[Index].Id, Index);
	}
	TArray<FVoxelAssetWeight> Weights;
	for (FCharacterSourceVertex& Vertex : Data.Vertices)
	{
		if (!Vertex.Weights.IsEmpty()) continue;
		Binding.BindPoint(FVector(Vertex.Position), Weights);
		for (const FVoxelAssetWeight& Weight : Weights)
		{
			FCharacterSourceWeight& Entry = Vertex.Weights.AddDefaulted_GetRef();
			Entry.Bone = Indices.FindChecked(Weight.Bone);
			Entry.Weight = Weight.Weight;
		}
		++OutCount;
	}
	return true;
}

bool FCharacterAssetEditorService::HasLocalEdits(const UCharacterAsset& Source)
{
	if (!Source.Data.Vertices.IsEmpty())
	{
		return CharacterAssetEditing::EmbeddedDataHash(Source.Data) != Source.ImportedDataHash;
	}
	const FString ImportRoot = Source.GetManagedDirectory() / TEXT("Import/");
	for (const FVoxelAssetProduct& Entry : Source.Inputs)
	{
		if (!Entry.Asset.GetLongPackageName().StartsWith(ImportRoot)) continue;
		if (const UObject* Loaded = Entry.Asset.ResolveObject(); Loaded && Loaded->GetOutermost()->IsDirty()) return true;
		if (FAssetBuildFiles::PackageHash(Entry.Asset.GetLongPackageName()) != Entry.PackageHash) return true;
	}
	return false;
}

bool FCharacterAssetEditorService::ValidateAuthoringData(UCharacterAsset& Source, FString& Error)
{
	using namespace CharacterAssetEditing;
	if (!AssetAuthoringMeshLOD::Validate(Source.LOD.Levels, Error))
	{
		return false;
	}
	if (!Source.AnimationReferenceMesh.IsNull() && !Source.AnimationReferenceMesh.LoadSynchronous())
	{
		Error = TEXT("Could not load the animation reference mesh.");
		return false;
	}
	for (const auto& Slot : Source.MontageSlotGroups)
	{
		if (Slot.Key.IsNone() || Slot.Value.IsNone())
		{
			Error = TEXT("Give every montage slot and group a name.");
			return false;
		}
	}
	if (!Source.Data.Vertices.IsEmpty() || !Source.Data.Faces.IsEmpty())
	{
		return AssetMeshSourceGeometry::Validate(Source.Data, Error) && ValidateEmbeddedSettings(Source, Error) &&
			AssetRigAttachments::Validate(Source.Data, Error);
	}
	const USkeletalMesh* Mesh = Source.GetSourceMesh();
	if (!Mesh || !Mesh->GetSkeleton())
	{
		Error = TEXT("Import a character mesh before validating.");
		return false;
	}
	return ValidateSlots(*Mesh, Source, Error);
}

bool FCharacterAssetEditorService::CleanupBuildOutputs(UCharacterAsset& Source, FString& OutWarning)
{
	return FAssetBuildCleanup::Cleanup(Source, Source.LastBuild, Source.GetManagedDirectory(), Source.Id,
		CharacterAssetEditing::LegacyBuildDirectory(Source), OutWarning);
}

bool FCharacterAssetEditorService::Build(UCharacterAsset& Source, FString& Error)
{
	using namespace CharacterAssetEditing;
	if (Source.IsA<UCharacterTemplate>())
	{
		Error = TEXT("Create a character asset from the template before building native assets.");
		return false;
	}
	if (!CanEdit(Source, Error)) return false;
	const FString ManagedDirectory = Source.GetManagedDirectory();
	if (!FAssetBuildCleanup::Recover(Source, Source.LastBuild, ManagedDirectory, Source.Id, Error)) return false;
	bool bSavedBuild = false;
	ON_SCOPE_EXIT
	{
		if (!bSavedBuild) return;
		FString Warning;
		if (!CleanupBuildOutputs(Source, Warning))
		{
			UE_LOG(LogTemp, Warning, TEXT("Build cleanup for %s: %s"), *Source.GetPathName(), *Warning);
		}
	};
	if (!AssetAuthoringMeshLOD::Validate(Source.LOD.Levels, Error)) return false;
	if (!Source.Data.Vertices.IsEmpty())
	{
		Error.Reset();
		const FString Hash = Fingerprint(Source);
		if (Source.LastBuild.IsSavedFor(Source.Id) && Source.LastBuild.SourceHash == Hash && ValidatePackages(Source.LastBuild.Products, Error) &&
			ValidateEmbeddedProducts(Source, Source.LastBuild, Error))
		{
			bSavedBuild = !Source.GetOutermost()->IsDirty() || FAssetBuildFiles::Save(&Source, Error);
			return bSavedBuild;
		}
		Error.Reset();
		bSavedBuild = BuildEmbeddedCharacter(Source, Hash, Error);
		return bSavedBuild;
	}
	for (const FVoxelAssetProduct& Input : Source.Inputs)
	{
		const UObject* Object = Input.Asset.TryLoad();
		if (!Object || Object->GetOutermost()->IsDirty())
		{
			Error = TEXT("Save or restore the character input before building: ") + Input.Asset.ToString();
			return false;
		}
	}
	USkeletalMesh* Mesh = Source.GetSourceMesh();
	if (!Mesh || !Mesh->GetSkeleton())
	{
		Error = TEXT("Import a rigged character before building.");
		return false;
	}
	if (!ValidateSlots(*Mesh, Source, Error)) return false;
	const FString Hash = Fingerprint(Source);
	if (Source.LastBuild.IsSavedFor(Source.Id) && Source.LastBuild.SourceHash == Hash && ValidatePackages(Source.LastBuild.Products, Error) &&
		ValidateMontageSlots(Source, Source.LastBuild, Error))
	{
		bSavedBuild = !Source.GetOutermost()->IsDirty() || FAssetBuildFiles::Save(&Source, Error);
		return bSavedBuild;
	}
	FVoxelAssetBuild Build;
	Build.Id = FGuid::NewGuid();
	Build.SourceId = Source.Id;
	Build.SourceHash = Hash;
	Build.Products = Source.Inputs;
	Source.AppendBuildReferences(Build.Products);
	const FString Directory = Source.GetManagedDirectory();
	TMap<FString, FString> Copies;
	for (const FVoxelAssetProduct& Input : Build.Products)
	{
		const FString Package = Input.Asset.GetLongPackageName();
		if (Copies.Contains(Package)) continue;
		const FString Relative = ImportedRelativePath(Package);
		if (Relative.IsEmpty() && Input.Asset != FSoftObjectPath(Mesh))
		{
			continue;
		}
		Copies.Add(Package, Directory / FGuid::NewGuid().ToString(EGuidFormats::Digits));
	}
	IAssetTools& Tools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();
	TArray<UObject*> Created;
	bool bComplete = false;
	ON_SCOPE_EXIT
	{
		if (!bComplete && !Created.IsEmpty())
		{
			FAssetCompilingManager::Get().FinishCompilationForObjects(Created);
			for (UObject* Item : Created)
			{
				if (UAnimSequence* Sequence = Cast<UAnimSequence>(Item)) Sequence->WaitOnExistingCompression();
			}
			ObjectTools::DeleteObjectsUnchecked(Created);
		}
	};
	const FScopedGeneratedAssetTransaction GeneratedAssetTransaction;
	// Advanced Copy consolidates packages and closes every open asset editor.
	// Duplicate just this source's native assets and fix references inside those copies.
	TMap<UObject*, UObject*> Replacements;
	for (FVoxelAssetProduct& Product : Build.Products)
	{
		const FString* Package = Copies.Find(Product.Asset.GetLongPackageName());
		if (!Package) continue;
		UObject* Original = Product.Asset.TryLoad();
		UObject* Copied = Original ? Replacements.FindRef(Original) : nullptr;
		if (Original && !Copied)
		{
			Copied = Tools.DuplicateAsset(FPackageName::GetLongPackageAssetName(*Package), FPackageName::GetLongPackagePath(*Package), Original);
			if (Copied) Created.Add(Copied);
		}
		if (!Copied || Copied->GetOutermost()->GetName() != *Package)
		{
			Error = TEXT("Could not duplicate the native asset into ") + *Package;
			return false;
		}
		Replacements.Add(Original, Copied);
		Product.Asset = FSoftObjectPath(Copied);
	}
	TArray<UObject*> CopiedAssets;
	Replacements.GenerateValueArray(CopiedAssets);
	FAssetCompilingManager::Get().FinishCompilationForObjects(CopiedAssets);
	for (const TPair<UObject*, UObject*>& Pair : Replacements)
	{
		UAnimSequence* Sequence = Cast<UAnimSequence>(Pair.Value);
		if (Sequence) Sequence->WaitOnExistingCompression();
		FArchiveReplaceObjectRef<UObject> Replace(Pair.Value, Replacements,
			EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
		if (Sequence && Sequence->GetSkeleton())
		{
			// SetSkeleton also updates the internal skeleton GUID. The sequencer model's
			// transient FK object binding is not a serialized UObject reference.
			USkeleton* Skeleton = Sequence->GetSkeleton();
			Sequence->SetSkeleton(Skeleton);
			ForEachObjectWithOuter(Sequence, [Skeleton](UObject* Object)
			{
				if (UFKControlRig* Rig = Cast<UFKControlRig>(Object))
				{
					const auto Binding = MakeShared<FControlRigObjectBinding>();
					Binding->BindToObject(Skeleton);
					Rig->SetObjectBinding(Binding);
				}
			}, EGetObjectsFlags::IncludeNestedObjects);
		}
	}
	// Saving after all references have been fixed also covers assets with no dependencies.
	for (UObject* Copied : CopiedAssets)
	{
		if (!FAssetBuildFiles::Save(Copied, Error)) return false;
	}
	FVoxelAssetProduct* Output = Build.FindProduct(Source.Id, TEXT("SkeletalMesh"));
	USkeletalMesh* BuiltMesh = CastChecked<USkeletalMesh>(Output->Asset.TryLoad());
	UObject* ExpectedSkeleton = Replacements.FindRef(Mesh->GetSkeleton(), Mesh->GetSkeleton());
	UObject* ExpectedPhysics = Replacements.FindRef(Mesh->GetPhysicsAsset(), Mesh->GetPhysicsAsset());
	if (BuiltMesh->GetSkeleton() != ExpectedSkeleton || BuiltMesh->GetPhysicsAsset() != ExpectedPhysics)
	{
		Error = TEXT("The built skeletal mesh did not resolve the expected skeleton and physics asset.");
		return false;
	}
	for (const TPair<UObject*, UObject*>& Pair : Replacements)
	{
		if (UAnimSequence* Sequence = Cast<UAnimSequence>(Pair.Value); Sequence && Sequence->GetSkeleton() != ExpectedSkeleton)
		{
			Error = TEXT("The built animation uses a different skeleton: ") + Sequence->GetPathName();
			return false;
		}
	}
	if (!Source.AnimationReferenceMesh.IsNull())
	{
		USkeletalMesh* Reference = Source.AnimationReferenceMesh.LoadSynchronous();
		if (!Reference)
		{
			Error = TEXT("Could not load the animation reference mesh.");
			return false;
		}
		if (!PreserveAnimationReference(Source, *BuiltMesh, *Reference, Directory, Error)) return false;
	}
	if (!PreservePublishedSkeleton(Source, *BuiltMesh, Directory, Error, true)) return false;
	if (!Source.MontageSlotGroups.IsEmpty() && BuiltMesh->GetSkeleton()->GetOutermost()->GetName().StartsWith(Directory + TEXT("/")))
	{
		for (const auto& Slot : Source.MontageSlotGroups)
		{
			if (Slot.Key.IsNone() || Slot.Value.IsNone())
			{
				Error = TEXT("Give every montage slot and group a name.");
				return false;
			}
			BuiltMesh->GetSkeleton()->SetSlotGroupName(Slot.Key, Slot.Value);
		}
		if (!FAssetBuildFiles::Save(BuiltMesh->GetSkeleton(), Error)) return false;
	}
	for (const auto& Override : Source.MaterialOverrides)
	{
		const int32 Slot = BuiltMesh->GetMaterials().IndexOfByPredicate([&Override](const FSkeletalMaterial& Material){ return Material.MaterialSlotName == Override.Key; });
		UMaterialInterface* Material = Override.Value.Get();
		if (UObject* Copy = Replacements.FindRef(Material))
		{
			Material = Cast<UMaterialInterface>(Copy);
			if (!Material)
			{
				Error = TEXT("Could not resolve the built material for slot ") + Override.Key.ToString();
				return false;
			}
		}
		BuiltMesh->GetMaterials()[Slot].MaterialInterface = Material;
	}
	if (!Source.MaterialOverrides.IsEmpty())
	{
		BuiltMesh->PostEditChange();
	}
	if (!AssetAuthoringMeshLOD::Apply(*BuiltMesh, Source.LOD, Error))
	{
		return false;
	}
	if (!Source.MaterialOverrides.IsEmpty() || !Source.LOD.Levels.IsEmpty())
	{
		if (!FAssetBuildFiles::Save(BuiltMesh, Error)) return false;
	}
	if (!Build.FindProduct(Source.Id, TEXT("Retargeter")))
	{
		const int32 ExistingCount = Created.Num();
		if (!CreateRetargetProducts(Source, *BuiltMesh, Directory, Build, Created, Error))
		{
			return false;
		}
		for (int32 Index = ExistingCount; Index < Created.Num(); ++Index)
		{
			FAssetRegistryModule::AssetCreated(Created[Index]);
			if (!FAssetBuildFiles::Save(Created[Index], Error))
			{
				return false;
			}
		}
	}
	UTexture2D* Icon = CreateBuildIcon(Source, *BuiltMesh, Directory, Error);
	if (!Icon)
	{
		return false;
	}
	Created.Add(Icon);
	FAssetRegistryModule::AssetCreated(Icon);
	if (!FAssetBuildFiles::Save(Icon, Error))
	{
		return false;
	}
	Build.Products.RemoveAll([](const FVoxelAssetProduct& Product) { return Product.Kind == TEXT("Icon"); });
	FVoxelAssetProduct& IconProduct = Build.Products.AddDefaulted_GetRef();
	IconProduct.Source = Source.Id;
	IconProduct.Kind = TEXT("Icon");
	IconProduct.Asset = FSoftObjectPath(Icon);
	if (!Source.AnimationReferenceMesh.IsNull() && BuiltMesh->GetSkeleton()->GetOutermost()->GetName().StartsWith(Directory + TEXT("/")))
	{
		// Reverse skeleton compatibility is checked against on-disk registry tags. Make
		// those tags available to a publication preview in the same editor session.
		const FString Filename = FPackageName::LongPackageNameToFilename(BuiltMesh->GetSkeleton()->GetOutermost()->GetName(), FPackageName::GetAssetPackageExtension());
		FAssetRegistryModule::GetRegistry().ScanFilesSynchronous({Filename}, true);
	}
	for (FVoxelAssetProduct& Product : Build.Products)
	{
		if (!Product.Asset.GetLongPackageName().StartsWith(Directory + TEXT("/"))) continue;
		Product.PackageHash = FAssetBuildFiles::PackageHash(Product.Asset.GetLongPackageName());
		if (Product.PackageHash.IsEmpty())
		{
			Error = TEXT("Could not read back the built package: ") + Product.Asset.ToString();
			return false;
		}
	}
	if (!ValidatePackages(Build.Products, Error) || !ValidateMontageSlots(Source, Build, Error)) return false;
	RecordRetiredProducts(Source, Build);
	Build.bSaved = true;
	bComplete = FAssetNativeBuildCommit::Execute(Source, Source.LastBuild, Build, Directory,
		[&Source](const FVoxelAssetBuild& Candidate, FString& OutValidationError)
		{
			return ValidatePackages(Candidate.Products, OutValidationError) && ValidateMontageSlots(Source, Candidate, OutValidationError);
		}, Error, Source.MontageSlotGroups);
	bSavedBuild = bComplete;
	return bComplete;
}

bool FCharacterAssetEditorService::ValidateSource(UObject& Object, FAssetCreationSourceState& State, FString& Error)
{
	UCharacterAsset* Source = Cast<UCharacterAsset>(&Object);
	if (!Source || !CharacterAssetEditing::CanEdit(*Source, Error)) return false;
	for (const FVoxelAssetProduct& Input : Source->Inputs)
	{
		if (const UObject* Loaded = Input.Asset.ResolveObject(); Loaded && Loaded->GetOutermost()->IsDirty())
		{
			Error = TEXT("Save the edited character input, then build again: ") + Input.Asset.ToString();
			return false;
		}
	}
	if (Source->GetOutermost()->IsDirty() || !FPackageName::DoesPackageExist(Source->GetOutermost()->GetName()) ||
		!Source->LastBuild.IsSavedFor(Source->Id) || Source->LastBuild.SourceHash != Fingerprint(*Source))
	{
		Error = TEXT("Build the current character and save its source before publishing.");
		return false;
	}
	if (!CharacterAssetEditing::ValidatePackages(Source->LastBuild.Products, Error)) return false;
	if (Source->Data.Vertices.IsEmpty() && !CharacterAssetEditing::ValidateMontageSlots(*Source, Source->LastBuild, Error)) return false;
	if (!Source->Data.Vertices.IsEmpty() && !CharacterAssetEditing::ValidateEmbeddedProducts(*Source, Source->LastBuild, Error)) return false;
	State.Build = Source->LastBuild.Id;
	State.Revision = Source->LastBuild.Id;
	State.Hash = Source->LastBuild.SourceHash;
	return true;
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterBlenderFBXMaterialsTest, "WHFramework.Character.Asset.BlenderFBXPBRMaterialSlots",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterBlenderFBXMaterialsTest::RunTest(const FString& Parameters)
{
	UMaterial* LegacyMaterial = NewObject<UMaterial>();
	UMaterial* NativeMaterial = NewObject<UMaterial>();
	NativeMaterial->GetEditorOnlyData()->Roughness.UseConstant = true;
	NativeMaterial->GetEditorOnlyData()->Roughness.Constant = 0.25f;
	const TArray<UMaterialInterface*> ImportedMaterials{LegacyMaterial, LegacyMaterial, NativeMaterial, LegacyMaterial};
	FCharacterSourceData Data;
	for (const FName Name : {FName(TEXT("MaskA")), FName(TEXT("MaskB")), FName(TEXT("Packed"))})
	{
		FCharacterSourceTexture& Texture = Data.Textures.AddDefaulted_GetRef();
		Texture.Name = Name;
		Texture.Width = Texture.Height = 1;
		Texture.Format = TSF_BGRA8;
		Texture.Pixels = {64, 128, 192, 255};
	}
	for (const FName Name : {FName(TEXT("Declared")), FName(TEXT("OrdinaryPhong")), FName(TEXT("Native")), FName(TEXT("Packed"))})
	{
		Data.Materials.AddDefaulted_GetRef().Name = Name;
	}
	Data.Materials[2].MetallicTexture = 1;
	Data.Materials[3].MetallicRoughnessTexture = 2;

	FString Error;
	TestTrue(TEXT("An empty declaration leaves the FBX alone"),
		CharacterAssetEditing::ApplyBlenderFBXMaterials({}, ImportedMaterials, 3, Data, Error));
	TestEqual(TEXT("No roughness texture from Phong alone"), Data.Materials[0].RoughnessTexture, INDEX_NONE);
	TestTrue(TEXT("No change to color space without a declaration"), Data.Textures[0].bSRGB);

	const FCharacterBlenderFBXMaterial SplitMaps{TEXT("MaskA"), TEXT("MaskB")};
	const TMap<FName, FCharacterBlenderFBXMaterial> Declarations{
		{TEXT("Declared"), SplitMaps}, {TEXT("Native"), SplitMaps}, {TEXT("Packed"), SplitMaps}};
	if (!TestTrue(TEXT("Bind only the declared FBX slot"),
		CharacterAssetEditing::ApplyBlenderFBXMaterials(Declarations, ImportedMaterials, 3, Data, Error)))
	{
		AddError(Error);
		return false;
	}
	TestEqual(TEXT("Use the explicitly declared roughness texture"), Data.Materials[0].RoughnessTexture, 0);
	TestEqual(TEXT("Preserve native roughness constant"), Data.Materials[2].Roughness, 0.25f);
	TestEqual(TEXT("Preserve native roughness without a texture"), Data.Materials[2].RoughnessTexture, INDEX_NONE);
	TestEqual(TEXT("Native metallic map wins"), Data.Materials[2].MetallicTexture, 1);
	TestEqual(TEXT("Packed PBR map wins"), Data.Materials[3].MetallicRoughnessTexture, 2);
	TestEqual(TEXT("Mapped roughness is multiplied by one"), Data.Materials[0].Roughness, 1.f);
	TestEqual(TEXT("Mapped metallic is multiplied by one"), Data.Materials[0].Metallic, 1.f);
	TestEqual(TEXT("Undeclared Phong metallic stays constant"), Data.Materials[1].MetallicTexture, INDEX_NONE);
	TestTrue(TEXT("Do not change a texture used by native PBR"), Data.Textures[1].bSRGB);
	TestFalse(TEXT("Declared roughness is linear"), Data.Textures[0].bSRGB);
	const int32 MetallicIndex = Data.Materials[0].MetallicTexture;
	if (!TestTrue(TEXT("Declared metallic gets a linear copy"), MetallicIndex != 1 && Data.Textures.IsValidIndex(MetallicIndex)))
	{
		return false;
	}
	TestFalse(TEXT("Declared metallic is linear"), Data.Textures[MetallicIndex].bSRGB);
	TestEqual(TEXT("Declared metallic uses mask compression"), Data.Textures[MetallicIndex].Compression.GetValue(), TC_Masks);

	TArray<UMaterialInterface*> BuiltMaterials;
	TArray<UObject*> Created;
	if (!TestTrue(TEXT("Generate the materials through the normal writer"),
		AssetMeshSourceMaterials::Write(Data, {}, FString(), BuiltMaterials, Created, Error)))
	{
		AddError(Error);
		return false;
	}
	const auto CheckChannel = [this, &BuiltMaterials, &Created](int32 Slot, EMaterialProperty Property, int32 TextureIndex, int32 OutputIndex)
	{
		UMaterial* Material = CastChecked<UMaterial>(BuiltMaterials[Slot]);
		const FExpressionInput* Input = Material->GetExpressionInputForProperty(Property);
		const UMaterialExpressionMultiply* Multiply = Input ? Cast<UMaterialExpressionMultiply>(Input->Expression) : nullptr;
		const UMaterialExpressionTextureSample* Sample = Multiply ? Cast<UMaterialExpressionTextureSample>(Multiply->B.Expression) : nullptr;
		return TestTrue(TEXT("Generated material uses the declared texture channel"),
			Sample && Sample->Texture.Get() == Created[TextureIndex] && Multiply->B.OutputIndex == OutputIndex);
	};
	CheckChannel(0, MP_Roughness, 0, 1);
	CheckChannel(0, MP_Metallic, MetallicIndex, 1);
	CheckChannel(3, MP_Roughness, 2, 2);
	CheckChannel(3, MP_Metallic, 2, 3);
	const UMaterialExpression* PhongMetallic = CastChecked<UMaterial>(BuiltMaterials[1])->GetExpressionInputForProperty(MP_Metallic)->Expression;
	TestTrue(TEXT("The undeclared material still builds a metallic constant"), PhongMetallic && PhongMetallic->IsA<UMaterialExpressionConstant>());

	Data.Materials[0].RoughnessTexture = INDEX_NONE;
	const TMap<FName, FCharacterBlenderFBXMaterial> InvalidDeclaration{{TEXT("Declared"), {TEXT("Unknown"), NAME_None}}};
	TestFalse(TEXT("An unknown declared name fails instead of falling back to a guess"),
		CharacterAssetEditing::ApplyBlenderFBXMaterials(InvalidDeclaration, ImportedMaterials, 3, Data, Error));
	return true;
}
#endif
