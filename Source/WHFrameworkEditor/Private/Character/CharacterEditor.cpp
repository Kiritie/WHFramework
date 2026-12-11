#include "Character/CharacterEditor.h"
#include "Common/Asset/AssetRigAttachments.h"
#include "Common/Asset/AssetMeshMaterialEdits.h"
#include "Misc/ITransaction.h"
#include "Character/CharacterEditorSelectionDetails.h"

#include "AdvancedPreviewScene.h"
#include "Common/Animation/AnimationAuthoring.h"
#include "Async/Async.h"
#include "Common/Asset/AssetAuthoringPreviewScene.h"
#include "Common/Asset/AssetSocketModelPreview.h"
#include "Common/Asset/AssetTransformViewportClient.h"
#include "Common/Asset/AssetTransformDetails.h"
#include "Common/Asset/AssetPoseImport.h"
#include "Common/Asset/AssetAuthoringToolbar.h"
#include "Common/Asset/AssetAuthoringWorkspace.h"
#include "Common/Asset/AssetSourceTextureEditor.h"
#include "Common/Asset/AssetAuthoringToolPanels.h"
#include "Common/Asset/SAssetAnimationTimelinePanel.h"
#include "Common/Asset/SAssetAuthoringDetailsPanel.h"
#include "Common/Asset/SAssetSourceImagePreview.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Asset/CharacterTemplate.h"
#include "Character/CharacterGeometryTools.h"
#include "Character/Asset/CharacterAssetEditorService.h"
#include "Common/Asset/AssetMeshSourceGeometry.h"
#include "Common/Asset/AssetMeshSourceMaterials.h"
#include "Common/Asset/AssetSkinWeightStroke.h"
#include "Character/Generation/SCharacterGenerationPanel.h"
#include "Character/Outliner/SCharacterOutliner.h"
#include "Components/MeshComponent.h"
#include "Components/PoseableMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DesktopPlatformModule.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "Editor.h"
#include "EditorViewportClient.h"
#include "EditorViewportCommands.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/TextureCube.h"
#include "Framework/Application/SlateApplication.h"
#include "IDetailCustomization.h"
#include "IDetailsView.h"
#include "IStructureDetailsView.h"
#include "InputCoreTypes.h"
#include "PropertyHandle.h"
#include "Materials/MaterialInterface.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "ScopedTransaction.h"
#include "PreviewScene.h"
#include "PrimitiveDrawingUtils.h"
#include "PropertyEditorModule.h"
#include "SceneManagement.h"
#include "SEditorViewport.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateBrush.h"
#include "ToolMenus.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"
#include "UObject/StrongObjectPtr.h"
#include "ViewportToolbar/UnrealEdViewportToolbarContext.h"
#include "Viewports.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"

#define LOCTEXT_NAMESPACE "CharacterEditor"

namespace
{
	const FAssetAuthoringWorkspaceTabs CharacterTabs{
		TEXT("CharacterEditor.Outliner"), TEXT("CharacterEditor.Viewport"), TEXT("CharacterEditor.Timeline"),
		TEXT("CharacterEditor.Log"), TEXT("CharacterEditor.Asset"), TEXT("CharacterEditor.AI"),
		TEXT("CharacterEditor.Details"), TEXT("CharacterEditor.World")
	};

	class FCharacterAssetDetailsCustomization final : public IDetailCustomization
	{
		static TMap<FSoftObjectPath, FName> GetLegacySurfaceNames(const UCharacterAsset& Asset)
		{
			// Older embedded builds saved one product per texture and non-shared material in source order.
			TArray<const FVoxelAssetProduct*> Textures;
			TArray<const FVoxelAssetProduct*> Materials;
			const FString Directory = Asset.GetManagedDirectory();
			for (const FVoxelAssetProduct& Product : Asset.LastBuild.Products)
			{
				if (Product.Source != Asset.Id || FPaths::GetPath(Product.Asset.GetLongPackageName()) != Directory)
				{
					continue;
				}
				if (Product.Kind == TEXT("Texture"))
				{
					Textures.Add(&Product);
				}
				else if (Product.Kind == TEXT("Material"))
				{
					Materials.Add(&Product);
				}
			}
			TMap<FSoftObjectPath, FName> Names;
			if (Textures.Num() == Asset.Data.Textures.Num())
			{
				for (int32 Index = 0; Index < Textures.Num(); ++Index)
				{
					Names.Add(Textures[Index]->Asset, Asset.Data.Textures[Index].Name);
				}
			}
			TArray<FName> GeneratedMaterialNames;
			for (const FCharacterSourceMaterial& Material : Asset.Data.Materials)
			{
				if (Material.SharedMaterial.IsNull())
				{
					GeneratedMaterialNames.Add(Material.Name);
				}
			}
			if (Materials.Num() == GeneratedMaterialNames.Num())
			{
				for (int32 Index = 0; Index < Materials.Num(); ++Index)
				{
					Names.Add(Materials[Index]->Asset, GeneratedMaterialNames[Index]);
				}
			}
			return Names;
		}

	public:
		explicit FCharacterAssetDetailsCustomization(TSharedRef<FAssetBuildReferenceStatus> InStatus)
			: BuildStatus(MoveTemp(InStatus))
		{
		}

		virtual void CustomizeDetails(IDetailLayoutBuilder& Builder) override
		{
			TArray<TWeakObjectPtr<UObject>> Objects;
			Builder.GetObjectsBeingCustomized(Objects);
			UCharacterAsset* Asset = Objects.Num() == 1 ? Cast<UCharacterAsset>(Objects[0].Get()) : nullptr;
			if (!Asset)
			{
				return;
			}

			Builder.HideProperty(Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UCharacterAsset, LastBuild)));
			Builder.HideProperty(Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UCharacterAsset, GenerationSettings)));
			Builder.HideCategory(TEXT("Design Images"));
			Builder.HideCategory(TEXT("Source"));
			const USkeletalMesh* ImportedMesh = Asset->Data.Vertices.IsEmpty() && Asset->Data.Bones.IsEmpty() ? Asset->GetSourceMesh() : nullptr;
			const bool bHasBones = !Asset->Data.Bones.IsEmpty() || (ImportedMesh && ImportedMesh->GetRefSkeleton().GetRawBoneNum() > 0);
			if (!bHasBones)
			{
				Builder.HideProperty(Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UCharacterAsset, SourceIKRig)));
				Builder.HideProperty(Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UCharacterAsset, MontageSlotGroups)));
			}
			if (Asset->MaterialOverrides.IsEmpty() || (!Asset->Data.Materials.IsEmpty() &&
				FCharacterAssetEditorService::FindUnmatchedMaterialOverrides(*Asset, Asset->Data).IsEmpty()))
			{
				Builder.HideProperty(Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UCharacterAsset, MaterialOverrides)));
			}
			IDetailCategoryBuilder& Settings = Builder.EditCategory(TEXT("Asset"), LOCTEXT("AssetSettings", "Asset"), ECategoryPriority::Important);
			Settings.AddProperty(Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UCharacterAsset, Id)));
			Settings.AddProperty(Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UAssetBase, DisplayName), UAssetBase::StaticClass()));
			IDetailCategoryBuilder& Icon = Builder.EditCategory(TEXT("Icon"), LOCTEXT("AssetIcon", "Icon"), ECategoryPriority::Important);
			SAssetAuthoringDetailsPanel::AddIconFraming(Builder, Icon, Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UCharacterAsset, ThumbnailFraming)));
			IDetailCategoryBuilder& Build = Builder.EditCategory(TEXT("Build"), LOCTEXT("AssetBuild", "Build"), ECategoryPriority::Important);
			SAssetAuthoringDetailsPanel::AddLODSettings(Builder, Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UCharacterAsset, LOD)), &Build);
			TMap<FSoftObjectPath, FName> LegacySurfaceNames;
			SAssetAuthoringDetailsPanel::AddBuildReferences(Build, Asset->LastBuild, Asset->Id,
				[this, Asset, &LegacySurfaceNames]
				{
					const bool bCurrent = BuildStatus->IsCurrent(*Asset, Asset->LastBuild.SourceHash, [Asset]
					{
						return FCharacterAssetEditorService::Fingerprint(*Asset);
					});
					if (bCurrent && !Asset->Data.Vertices.IsEmpty() && Asset->LastBuild.Products.ContainsByPredicate([](const FVoxelAssetProduct& Product)
					{
						return Product.SourceName.IsNone() && (Product.Kind == TEXT("Texture") || Product.Kind == TEXT("Material"));
					}))
					{
						LegacySurfaceNames = GetLegacySurfaceNames(*Asset);
					}
					return bCurrent;
				},
				[Asset, &LegacySurfaceNames](const FVoxelAssetProduct& Product)
				{
					if (const FName* Name = LegacySurfaceNames.Find(Product.Asset); Name && !Name->IsNone())
					{
						return FText::FromName(*Name);
					}
					if (Product.Kind == TEXT("Animation"))
					{
						const FAnimationAuthoringClip* Clip = Asset->Data.Animations.FindByPredicate(
							[&Product](const FAnimationAuthoringClip& Entry) { return Entry.Id == Product.Source; });
						if (Clip)
						{
							return FText::FromName(Clip->Name);
						}
					}
					return FText::GetEmpty();
				});
		}

	private:
		TSharedRef<FAssetBuildReferenceStatus> BuildStatus;
	};

	FText CharacterModeLabel(ECharacterAuthoringMode Mode)
	{
		switch (Mode)
		{
		case ECharacterAuthoringMode::Select: return LOCTEXT("ModeModel", "Select");
		case ECharacterAuthoringMode::Weights: return LOCTEXT("ModeWeights", "Weight Paint");
		default: return FText::GetEmpty();
		}
	}

	struct FCharacterViewportInteraction
	{
		TFunction<bool()> IsEditing;
		TFunction<bool(const FVector&, const FVector&, bool)> Begin;
		TFunction<void(const FVector&, const FVector&)> Continue;
		TFunction<void(bool)> End;
		TFunction<void(float)> AdvanceAnimation;
		TFunction<void()> UpdateSocketModels;
		TFunction<TOptional<FAssetViewportTransform>()> ReadTransform;
		TFunction<void(FGuid, const FTransform&)> CommitTransform;
		TFunction<void(FPrimitiveDrawInterface&)> Draw;
		TFunction<void()> RefreshWeights;
		TFunction<void()> ToggleSoloPart;
		TFunction<bool()> IsSoloPart;
		TFunction<bool()> CanSoloPart;
	};
}

class FCharacterPreviewClient : public FAssetTransformViewportClient
{
public:
	FCharacterPreviewClient(FAdvancedPreviewScene& Scene, const TSharedRef<SEditorViewport>& View, bool bInSkyCapturePending,
		const FCharacterViewportInteraction& InInteraction)
		: FAssetTransformViewportClient(Scene, View)
		, Interaction(InInteraction)
		, bSkyCapturePending(bInSkyCapturePending)
	{
		SetViewLocation(EditorViewportDefs::DefaultPerspectiveViewLocation);
		SetViewRotation(EditorViewportDefs::DefaultPerspectiveViewRotation);
		SetRealtime(true);
		SetViewMode(VMI_Lit);
		DrawHelper.bDrawGrid = false;
		EngineShowFlags.SetSelectionOutline(true);
		EngineShowFlags.SetModeWidgets(true);
		ReadTransform = Interaction.ReadTransform;
		CommitTransform = Interaction.CommitTransform;
	}

	virtual void Tick(float DeltaSeconds) override
	{
		FEditorViewportClient::Tick(DeltaSeconds);
		if (bSkyCapturePending)
		{
			static_cast<FAdvancedPreviewScene*>(GetPreviewScene())->UpdateCaptureContents();
			bSkyCapturePending = false;
		}
		Interaction.AdvanceAnimation(DeltaSeconds);
		GetPreviewScene()->GetWorld()->Tick(LEVELTICK_All, DeltaSeconds);
		Interaction.UpdateSocketModels();
	}

	virtual bool InputKey(const FInputKeyEventArgs& Args) override
	{
		if (Args.Key == EKeys::Escape && Args.Event == IE_Pressed && IsTransformDragging())
		{
			FinishTransform(true);
			return FEditorViewportClient::InputKey(Args);
		}
		if (Args.Event == IE_Pressed && GetSelectedWorldTransform() && !IsFlightCameraActive() &&
			(Args.Key == EKeys::W || Args.Key == EKeys::E || Args.Key == EKeys::R))
		{
			SetWidgetMode(Args.Key == EKeys::W ? UE::Widget::WM_Translate :
				(Args.Key == EKeys::E ? UE::Widget::WM_Rotate : UE::Widget::WM_Scale));
			return true;
		}
		if (!bDragging && IsTransformWidgetInput(Args))
		{
			return FEditorViewportClient::InputKey(Args);
		}
		if (bDragging && Args.Key == EKeys::Escape && Args.Event == IE_Pressed)
		{
			EndInteraction(*Args.Viewport, true);
			return true;
		}
		if (Args.Key == EKeys::LeftMouseButton && Args.Event == IE_Released && bDragging)
		{
			EndInteraction(*Args.Viewport, false);
			return true;
		}
		if (Args.Key == EKeys::LeftMouseButton && Args.Event == IE_Pressed &&
			!Args.Viewport->KeyState(EKeys::LeftAlt) && !Args.Viewport->KeyState(EKeys::RightAlt))
		{
			FVector Origin, Direction;
			if (AssetAuthoringPreviewScene::MakeCursorRay(*this, *Args.Viewport, Args.Viewport->GetMouseX(),
				Args.Viewport->GetMouseY(), Origin, Direction))
			{
				const bool bErase = Args.Viewport->KeyState(EKeys::LeftControl) || Args.Viewport->KeyState(EKeys::RightControl);
				bDragging = Interaction.Begin(Origin, Direction, bErase);
				Args.Viewport->CaptureMouse(bDragging);
				Invalidate();
			}
			return true;
		}
		return FEditorViewportClient::InputKey(Args);
	}

	virtual void CapturedMouseMove(FViewport* InViewport, int32 MouseX, int32 MouseY) override
	{
		if (!bDragging)
		{
			FEditorViewportClient::CapturedMouseMove(InViewport, MouseX, MouseY);
			return;
		}
		FVector Origin, Direction;
		if (AssetAuthoringPreviewScene::MakeCursorRay(*this, *InViewport, MouseX, MouseY, Origin, Direction))
		{
			Interaction.Continue(Origin, Direction);
			Invalidate();
		}
	}

	virtual void MouseMove(FViewport* InViewport, int32 MouseX, int32 MouseY) override
	{
		if (bDragging)
		{
			CapturedMouseMove(InViewport, MouseX, MouseY);
		}
		else
		{
			FEditorViewportClient::MouseMove(InViewport, MouseX, MouseY);
		}
	}

	virtual void LostFocus(FViewport* InViewport) override
	{
		if (bDragging)
		{
			EndInteraction(*InViewport, true);
		}
		FEditorViewportClient::LostFocus(InViewport);
	}

	virtual void Draw(const FSceneView* View, FPrimitiveDrawInterface* DrawInterface) override
	{
		FEditorViewportClient::Draw(View, DrawInterface);
		if (DrawInterface && !bCapturingSubject) Interaction.Draw(*DrawInterface);
	}

	bool bCapturingSubject = false;

private:
	void EndInteraction(FViewport& InViewport, bool bCancel)
	{
		bDragging = false;
		InViewport.CaptureMouse(false);
		Interaction.End(bCancel);
		Invalidate();
	}

	FCharacterViewportInteraction Interaction;
	bool bSkyCapturePending;
	bool bDragging = false;
};

class SCharacterViewport : public SEditorViewport
{
public:
	SLATE_BEGIN_ARGS(SCharacterViewport) {}
		SLATE_ARGUMENT(FCharacterViewportInteraction, Interaction)
	SLATE_END_ARGS()

	virtual ~SCharacterViewport() override
	{
		if (Mesh && Scene) Scene->RemoveComponent(Mesh);
		if (StaticMesh && Scene) Scene->RemoveComponent(StaticMesh);
		if (Client.IsValid()) Client->Viewport = nullptr;
	}

	void Construct(const FArguments& InArgs)
	{
		Interaction = InArgs._Interaction;
		Scene = MakeShared<FAdvancedPreviewScene>(FPreviewScene::ConstructionValues());
		SocketModels = MakeShared<FAssetSocketModelPreview>(*Scene);
		bSkyCapturePending = AssetAuthoringPreviewScene::ConfigureLighting(*Scene, NeutralSky);
		Mesh = NewObject<UPoseableMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		StaticMesh = NewObject<UStaticMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		StaticMesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		Scene->AddComponent(Mesh, FTransform::Identity);
		Scene->AddComponent(StaticMesh, FTransform::Identity);
		SEditorViewport::Construct(SEditorViewport::FArguments());
	}

	bool Refresh(UCharacterAsset& Source, FString& OutError, FGuid SoloPart = FGuid(), bool bReuseStaticMaterials = false)
	{
		USkeletalMesh* SkeletalAsset = nullptr;
		UStaticMesh* StaticAsset = nullptr;
		const bool bRigged = !Source.Data.Bones.IsEmpty() && !Source.Data.Faces.IsEmpty() &&
			!Source.Data.Vertices.ContainsByPredicate([](const FCharacterSourceVertex& Vertex) { return Vertex.Weights.IsEmpty(); });
		PartByMaterial.Reset();
		SourceMaterialBySlot.Reset();
		const int32 SoloIndex = ResolveSoloPart(Source.Data, SoloPart);
		const bool bShowMesh = bRigged || Source.Data.Faces.IsEmpty() || Source.Data.Faces.ContainsByPredicate([&Source, SoloIndex](const FCharacterSourceFace& Face)
		{
			return AssetMeshSourceGeometry::IsPartVisible(Source.Data, Face.Part, SoloIndex);
		});
		if (!bShowMesh && StaticMesh->GetStaticMesh())
		{
			Mesh->SetVisibility(false);
			StaticMesh->SetVisibility(false);
			return true;
		}
		if (!Source.Data.Faces.IsEmpty())
		{
			if (!bRigged)
			{
				const UStaticMesh* MaterialSource = bReuseStaticMaterials ? StaticMesh->GetStaticMesh() : nullptr;
				StaticAsset = FCharacterAssetEditorService::CreatePreviewStaticMesh(Source, OutError, bShowMesh, SoloIndex, MaterialSource);
			}
			else
			{
				SkeletalAsset = FCharacterAssetEditorService::CreatePreviewMesh(Source, OutError, false, &PartByMaterial, &SourceMaterialBySlot);
			}
		}
		else if (Source.GetSourceMesh())
		{
			SkeletalAsset = FCharacterAssetEditorService::CreatePreviewMesh(Source, OutError);
		}
		if (SkeletalAsset != GetMesh())
		{
			Mesh->BoneSpaceTransforms.Reset();
			Mesh->SetSkinnedAssetAndUpdate(SkeletalAsset);
		}
		StaticMesh->SetStaticMesh(StaticAsset);
		Mesh->SetVisibility(bShowMesh);
		StaticMesh->SetVisibility(bShowMesh);
		Mesh->EmptyOverrideMaterials();
		StaticMesh->EmptyOverrideMaterials();
		if (!SkeletalAsset && !StaticAsset) return false;
		ApplyPartVisibility(Source.Data, SoloPart);
		if (SkeletalAsset && Source.Data.Faces.IsEmpty())
		{
			for (const auto& Override : Source.MaterialOverrides)
			{
				const int32 Index = Mesh->GetMaterialIndex(Override.Key);
				if (Index != INDEX_NONE) Mesh->SetMaterial(Index, Override.Value.LoadSynchronous());
			}
		}
		if (!bInitialContentFocused)
		{
			FocusContent();
			bInitialContentFocused = true;
		}
		return true;
	}

	bool RefreshMaterials(const UCharacterAsset& Source, const TSet<int32>& Slots, FString& Error)
	{
		if (Slots.IsEmpty()) return true;
		const USkeletalMesh* Skeletal = GetMesh();
		UStaticMesh* Static = StaticMesh->GetStaticMesh();
		if ((!Skeletal || SourceMaterialBySlot.IsEmpty()) && !Static) return true;
		TArray<UMaterialInterface*> Materials;
		TArray<UObject*> Created;
		if (!AssetMeshSourceMaterials::Write(Source.Data, Source.MaterialOverrides, FString(), Materials, Created, Error, nullptr, &Slots))
		{
			return false;
		}
		if (Skeletal)
		{
			const TArray<FSkeletalMaterial>& Existing = Skeletal->GetMaterials();
			for (int32 Slot = 0; Slot < Existing.Num(); ++Slot)
			{
				const int32* Index = SourceMaterialBySlot.Find(Existing[Slot].ImportedMaterialSlotName);
				if (Index && Materials.IsValidIndex(*Index) && Materials[*Index]) Mesh->SetMaterial(Slot, Materials[*Index]);
			}
		}
		if (Static)
		{
			TArray<FStaticMaterial>& Existing = Static->GetStaticMaterials();
			for (int32 Slot = 0; Slot < Existing.Num(); ++Slot)
			{
				const int32 Index = Source.Data.Materials.IndexOfByPredicate([&Existing, Slot](const FCharacterSourceMaterial& Surface)
				{
					return Surface.Name == Existing[Slot].MaterialSlotName;
				});
				if (Materials.IsValidIndex(Index) && Materials[Index])
				{
					// Retain the material if the transient static preview is rebuilt for part visibility.
					Existing[Slot].MaterialInterface = Materials[Index];
					StaticMesh->SetMaterial(Slot, Materials[Index]);
				}
			}
		}
		Invalidate();
		return true;
	}

	void ShowGeneratedModel(UStaticMesh* Preview)
	{
		Mesh->SetVisibility(false);
		StaticMesh->SetStaticMesh(Preview);
		StaticMesh->EmptyOverrideMaterials();
		StaticMesh->SetVisibility(true);
	}

	void FocusContent()
	{
		const USkeletalMesh* Skeletal = GetMesh();
		const UStaticMesh* Static = StaticMesh->GetStaticMesh();
		const FBox Bounds = Skeletal ? Skeletal->GetBounds().GetBox()
			: Static ? Static->GetBounds().GetBox() : FBox(ForceInit);
		Client->FocusViewportOnBox(Bounds.IsValid ? Bounds : FBox(FVector(-50.0), FVector(50.0)));
	}

	bool ApplyPartVisibility(const FCharacterSourceData& Data, FGuid SoloPart = FGuid())
	{
		const USkeletalMesh* Skeletal = GetMesh();
		if (PartByMaterial.IsEmpty() || !Skeletal)
		{
			return false;
		}
		const int32 SoloIndex = ResolveSoloPart(Data, SoloPart);
		bool bAnyVisible = false;
		const TArray<FSkeletalMaterial>& Materials = Skeletal->GetMaterials();
		for (int32 Index = 0; Index < Materials.Num(); ++Index)
		{
			const int32* Part = PartByMaterial.Find(Materials[Index].ImportedMaterialSlotName);
			if (!Part) continue;
			const bool bVisible = AssetMeshSourceGeometry::IsPartVisible(Data, *Part, SoloIndex);
			bAnyVisible |= bVisible;
			if (Mesh->IsMaterialSectionShown(Index, 0) != bVisible)
			{
				Mesh->ShowMaterialSection(Index, INDEX_NONE, bVisible, 0);
			}
		}
		Mesh->SetVisibility(bAnyVisible);
		return true;
	}

	static int32 ResolveSoloPart(const FCharacterSourceData& Data, FGuid SoloPart)
	{
		if (SoloPart.IsValid())
		{
			return Data.Parts.IndexOfByPredicate([SoloPart](const FCharacterSourceMeshPart& Part)
			{
				return Part.Id == SoloPart;
			});
		}
		return INDEX_NONE;
	}
	void ShowReferencePose()
	{
		if (const USkeletalMesh* Skeletal = GetMesh())
		{
			Mesh->BoneSpaceTransforms = Skeletal->GetRefSkeleton().GetRefBonePose();
			Mesh->RefreshBoneTransforms();
		}
	}

	void ShowPose(const FAnimationAuthoringRig& Rig, TConstArrayView<FTransform> LocalPose)
	{
		const USkeletalMesh* Skeletal = GetMesh();
		if (!Skeletal || Rig.Bones.Num() != LocalPose.Num())
		{
			return;
		}
		const FReferenceSkeleton& Skeleton = Skeletal->GetRefSkeleton();
		if (Mesh->BoneSpaceTransforms.Num() != Skeleton.GetNum())
		{
			Mesh->BoneSpaceTransforms = Skeleton.GetRefBonePose();
		}
		for (int32 Index = 0; Index < Rig.Bones.Num(); ++Index)
		{
			const int32 Bone = Skeleton.FindBoneIndex(Rig.Bones[Index].Name);
			if (Mesh->BoneSpaceTransforms.IsValidIndex(Bone))
			{
				Mesh->BoneSpaceTransforms[Bone] = LocalPose[Index];
			}
		}
		Mesh->RefreshBoneTransforms();
	}

	USkeletalMesh* GetMesh() const
	{
		return Cast<USkeletalMesh>(Mesh->GetSkinnedAsset());
	}

	TSharedRef<SWidget> MakeWorldSettings()
	{
		return MakeAssetAuthoringWorldSettings(Scene.ToSharedRef());
	}

	TSharedRef<SWidget> MakeCaptureMenu(TFunction<void(const FText&)> Report)
	{
		return AssetAuthoringPreviewScene::BuildCaptureMenu(CaptureOptions,
			[Weak = TWeakPtr<SCharacterViewport>(SharedThis(this)), Report = MoveTemp(Report)](const FAssetPreviewCaptureOptions& Settings)
		{
			const TSharedPtr<SCharacterViewport> View = Weak.Pin();
			if (!View) return;
			UMeshComponent* Subject = View->GetMesh() ? static_cast<UMeshComponent*>(View->Mesh) :
				(View->StaticMesh->GetStaticMesh() ? View->StaticMesh : nullptr);
			if (!Subject)
			{
				Report(LOCTEXT("CaptureRequiresCharacter", "The preview has no visible character mesh."));
				return;
			}
			FString Path, Error;
			TGuardValue<bool> Guard(View->PreviewClient->bCapturingSubject, true);
			const bool bCaptured = View->SocketModels->WithModelsHidden([&]
			{
				return AssetAuthoringPreviewScene::CaptureSubject(*View->PreviewClient, *View->Scene, *Subject,
					Subject->Bounds.GetBox(), View->NeutralSky, Settings.Scale, Settings.Angle, Settings.Background,
					FPaths::ProjectSavedDir() / TEXT("Automation/CharacterPreview"), Path, Error);
			});
			Report(FText::FromString(bCaptured ? Path : Error));
		});
	}

protected:
	virtual void OnFocusViewportToSelection() override
	{
		FocusContent();
	}

	virtual TSharedPtr<SWidget> BuildViewportToolbar() override
	{
		return AssetAuthoringPreviewScene::BuildViewportToolbar(TEXT("WHFramework.CharacterEditor.ViewportToolbar"), SharedThis(this),
			[](UToolMenu* Menu)
			{
				const TSharedPtr<SEditorViewport> EditorViewport = UUnrealEdViewportToolbarContext::GetEditorViewport(Menu->Context);
				if (!EditorViewport) return;
				const TWeakPtr<SCharacterViewport> Weak = StaticCastSharedPtr<SCharacterViewport>(EditorViewport);
				const auto Overlay = [Weak](FName Name, const FText& Label, const FText& Tooltip, bool SCharacterViewport::*Flag,
					const FSlateIcon& Icon = FSlateIcon())
				{
					return FToolMenuEntry::InitMenuEntry(Name, Label, Tooltip, Icon, FUIAction(FExecuteAction::CreateLambda([Weak, Flag]
					{
						if (const TSharedPtr<SCharacterViewport> View = Weak.Pin())
						{
							SCharacterViewport& Viewport = *View;
							Viewport.*Flag = !(Viewport.*Flag);
							if (Flag == &SCharacterViewport::bShowWeights)
							{
								Viewport.Interaction.RefreshWeights();
							}
							Viewport.PreviewClient->Invalidate();
						}
					}), FCanExecuteAction::CreateLambda([Weak, Flag]
					{
						const TSharedPtr<SCharacterViewport> View = Weak.Pin();
						return View && (Flag != &SCharacterViewport::bShowWeights || View->Interaction.IsEditing());
					}), FIsActionChecked::CreateLambda([Weak, Flag]
					{
						const TSharedPtr<SCharacterViewport> View = Weak.Pin();
						return View && ((*View).*Flag);
					})), EUserInterfaceActionType::ToggleButton);
				};
				const FToolMenuEntry Solo = FToolMenuEntry::InitMenuEntry(TEXT("SoloSelectedPart"), LOCTEXT("SoloSelectedPart", "Show selected mesh only"),
					LOCTEXT("SoloSelectedPartTip", "Hide all meshes except the selected mesh."), FSlateIcon(),
					FUIAction(FExecuteAction::CreateLambda([Weak]
					{
						if (const TSharedPtr<SCharacterViewport> View = Weak.Pin()) View->Interaction.ToggleSoloPart();
					}), FCanExecuteAction::CreateLambda([Weak]
					{
						const TSharedPtr<SCharacterViewport> View = Weak.Pin();
						return View && View->Interaction.CanSoloPart();
					}), FIsActionChecked::CreateLambda([Weak]
					{
						const TSharedPtr<SCharacterViewport> View = Weak.Pin();
						return View && View->Interaction.IsSoloPart();
					})), EUserInterfaceActionType::ToggleButton);
				AssetAuthoringPreviewScene::AddShowOptions(*Menu, LOCTEXT("MeshesDisplay", "Meshes"),
					Overlay(TEXT("Grid"), LOCTEXT("Grid", "Grid"), LOCTEXT("GridTip", "Show the local editing grid and scale reference."), &SCharacterViewport::bShowGrid),
					Overlay(TEXT("Skeleton"), LOCTEXT("ShowSkeleton", "Skeleton"), LOCTEXT("ShowSkeletonTip", "Show the skeleton and current selection."),
						&SCharacterViewport::bShowSkeleton, FSlateIcon(FAppStyle::GetAppStyleSetName(), "ClassIcon.Skeleton")),
					Overlay(TEXT("Collision"), LOCTEXT("ShowCollision", "Collision"), LOCTEXT("ShowCollisionTip", "Show collision, sockets and IK chains."), &SCharacterViewport::bShowCollision),
					Overlay(TEXT("ShowWeights"), LOCTEXT("ShowWeights", "Show Weights"), LOCTEXT("ShowWeightsTip", "Display the selected bone’s skin weights in the reference pose."), &SCharacterViewport::bShowWeights), Solo,
					EAssetPreviewGrid::Character);
			});
	}

	virtual TSharedRef<FEditorViewportClient> MakeEditorViewportClient() override
	{
		PreviewClient = MakeShared<FCharacterPreviewClient>(*Scene, SharedThis(this), bSkyCapturePending, Interaction);
		return PreviewClient.ToSharedRef();
	}
public:
	bool ShowsGrid() const { return bShowGrid; }
	bool ShowsSkeleton() const { return bShowSkeleton; }
	bool ShowsCollision() const { return bShowCollision; }
	bool ShowsWeights() const { return bShowWeights; }
	void ShowSkeletonForEditing()
	{
		bShowSkeleton = true;
		PreviewClient->Invalidate();
	}

	FAssetSocketModelPreview& GetSocketModels() const { return *SocketModels; }
	FAssetTransformViewportClient& GetTransformClient() const { return *PreviewClient; }

	FTransform GetPreviewBoneTransform(FName Name, const FTransform& Reference) const
	{
		const int32 Index = Mesh->GetBoneIndex(Name);
		return Index == INDEX_NONE ? Reference : Mesh->GetBoneTransform(Index);
	}

private:
	TSharedPtr<FAdvancedPreviewScene> Scene;
	TSharedPtr<FAssetSocketModelPreview> SocketModels;
	TMap<FName, int32> PartByMaterial;
	TMap<FName, int32> SourceMaterialBySlot;
	TSharedPtr<FCharacterPreviewClient> PreviewClient;
	TSharedRef<FAssetPreviewCaptureOptions> CaptureOptions = MakeShared<FAssetPreviewCaptureOptions>();
	FCharacterViewportInteraction Interaction;
	TStrongObjectPtr<UTextureCube> NeutralSky;
	UPoseableMeshComponent* Mesh = nullptr;
	UStaticMeshComponent* StaticMesh = nullptr;
	bool bSkyCapturePending = false;
	bool bInitialContentFocused = false;
	bool bShowGrid = false;
	bool bShowSkeleton = false;
	bool bShowCollision = false;
	bool bShowWeights = false;
};

FCharacterEditor::FCharacterEditor() = default;

FCharacterEditor::~FCharacterEditor()
{
	AssetPoseImport::CloseFramePicker(PoseFramePicker);
	UPackage::PackageDirtyStateChangedEvent.Remove(SourcePackageDirtyHandle);
	if (GEditor) GEditor->UnregisterForUndo(this);
}

FText FCharacterEditor::GetBaseToolkitName() const
{
	return LOCTEXT("EditorTitle", "Character Editor");
}

void FCharacterEditor::RegisterTabSpawners(const TSharedRef<FTabManager>& Manager)
{
	FAssetEditorToolkit::RegisterTabSpawners(Manager);
	const auto Group = Manager->AddLocalWorkspaceMenuCategory(LOCTEXT("Workspace", "Character Asset"));
	const auto Register = [this, &Manager, &Group](FName Tab, const FText& Label)
	{
		Manager->RegisterTabSpawner(Tab, FOnSpawnTab::CreateLambda(
			[this, Tab](const FSpawnTabArgs&) { return SpawnTab(Tab); }))
			.SetDisplayName(Label).SetGroup(Group);
	};
	Register(CharacterTabs.Outliner, LOCTEXT("Outliner", "Outliner"));
	Register(CharacterTabs.Viewport, LOCTEXT("Viewport", "Viewport"));
	Register(CharacterTabs.Timeline, LOCTEXT("Timeline", "Animation"));
	Register(CharacterTabs.Log, LOCTEXT("Log", "Log"));
	Register(CharacterTabs.Asset, LOCTEXT("AssetParameters", "Asset"));
	Register(CharacterTabs.AI, LOCTEXT("AI", "AI"));
	Register(CharacterTabs.Details, LOCTEXT("Details", "Details"));
	Register(CharacterTabs.World, LOCTEXT("World", "World"));
}

void FCharacterEditor::UnregisterTabSpawners(const TSharedRef<FTabManager>& Manager)
{
	for (FName Tab : {CharacterTabs.Outliner, CharacterTabs.Viewport, CharacterTabs.Timeline,
		CharacterTabs.Log, CharacterTabs.Asset, CharacterTabs.AI, CharacterTabs.Details, CharacterTabs.World})
	{
		Manager->UnregisterTabSpawner(Tab);
	}
	FAssetEditorToolkit::UnregisterTabSpawners(Manager);
}

void FCharacterEditor::Open(UCharacterAsset& InSource, EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& Host)
{
	Source = &InSource;
	const TGuardValue<bool> InitializingGuard(bInitializing, true);
	const TWeakPtr<FCharacterEditor> Editor = SharedThis(this);
	FCharacterViewportInteraction Interaction;
	Interaction.IsEditing = [Editor]
	{
		const TSharedPtr<FCharacterEditor> Owner = Editor.Pin();
		return Owner && !Owner->GetActiveAnimation();
	};
	Interaction.Begin = [Editor](const FVector& Origin, const FVector& Direction, bool bErase)
	{
		const TSharedPtr<FCharacterEditor> Owner = Editor.Pin();
		return Owner && Owner->BeginViewportInteraction(Origin, Direction, bErase);
	};
	Interaction.Continue = [Editor](const FVector& Origin, const FVector& Direction)
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin())
		{
			Owner->ContinueViewportInteraction(Origin, Direction);
		}
	};
	Interaction.End = [Editor](bool bCancel)
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin())
		{
			Owner->EndViewportInteraction(bCancel);
		}
	};
	Interaction.AdvanceAnimation = [Editor](float DeltaSeconds)
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin()) Owner->AdvanceAnimation(DeltaSeconds);
	};
	Interaction.UpdateSocketModels = [Editor]
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin(); Owner && Owner->Source)
		{
			const auto& Sockets = Owner->Source->Data.Sockets;
			Owner->Viewport->GetSocketModels().Update([&](FGuid Id) -> TOptional<FTransform>
			{
				const FVoxelAssetSocket* Socket = Sockets.FindByPredicate([Id](const FVoxelAssetSocket& Value) { return Value.Id == Id; });
				return Socket ? Owner->GetViewportSocketTransform(*Socket) : TOptional<FTransform>();
			});
		}
	};
	Interaction.Draw = [Editor](FPrimitiveDrawInterface& Draw)
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin())
		{
			Owner->DrawViewportOverlay(Draw);
		}
	};
	Interaction.RefreshWeights = [Editor]
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin()) Owner->RefreshViewportWeights();
	};
	Interaction.ToggleSoloPart = [Editor]
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin())
		{
			if (!Owner->bSoloSelectedPart && (!Owner->SelectedMeshPart.IsValid() || Owner->GetActiveAnimation()))
			{
				return;
			}
			Owner->bSoloSelectedPart = !Owner->bSoloSelectedPart;
			Owner->RefreshPartVisibility();
		}
	};
	Interaction.IsSoloPart = [Editor]
	{
		const TSharedPtr<FCharacterEditor> Owner = Editor.Pin();
		return Owner && Owner->bSoloSelectedPart;
	};
	Interaction.CanSoloPart = [Editor]
	{
		const TSharedPtr<FCharacterEditor> Owner = Editor.Pin();
		return Owner && (Owner->bSoloSelectedPart || (Owner->SelectedMeshPart.IsValid() && !Owner->GetActiveAnimation()));
	};
	Interaction.ReadTransform = [Editor]() -> TOptional<FAssetViewportTransform>
	{
		const TSharedPtr<FCharacterEditor> Owner = Editor.Pin();
		return Owner ? Owner->ReadViewportTransform() : TOptional<FAssetViewportTransform>();
	};
	Interaction.CommitTransform = [Editor](FGuid Id, const FTransform& Local)
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin())
		{
			Owner->CommitViewportTransform(Id, Local);
		}
	};
	SAssignNew(Viewport, SCharacterViewport).Interaction(Interaction);
	Viewport->GetSocketModels().BindSockets(*Source, Source->Data.Sockets);
	GetToolkitCommands()->MapAction(FEditorViewportCommands::Get().FocusViewportToSelection,
		FExecuteAction::CreateSP(Viewport.ToSharedRef(), &SCharacterViewport::FocusContent));
	const auto Layout = MakeAssetAuthoringWorkspace(TEXT("WHCharacterEditor_Workspace_v4"), CharacterTabs, true, true);
	GEditor->RegisterForUndo(this);
	SourcePackageDirtyHandle = UPackage::PackageDirtyStateChangedEvent.AddSPLambda(this, [this](UPackage* Package)
	{
		if (Package == Source->GetOutermost())
		{
			RefreshBuildReferences();
		}
	});
	InitAssetEditor(Mode, Host, TEXT("CharacterEditor"), Layout, true, true, Source);
	const TSharedRef<FExtender> ToolbarExtension = MakeShared<FExtender>();
	ToolbarExtension->AddToolBarExtension(TEXT("Asset"), EExtensionHook::After, GetToolkitCommands(),
		FToolBarExtensionDelegate::CreateSP(this, &FCharacterEditor::ExtendToolbar));
	AddToolbarExtender(ToolbarExtension);
	Refresh();
	RegenerateMenusAndToolbars();
}

bool FCharacterEditor::Refresh(FString* OutPreviewError)
{
	EndViewportInteraction(true);
	PreviewRig.Reset();
	UpdateReferencePose();
	const double Frame = GetAnimationFrame();
	const bool bPlaying = bPlayingAnimation;
	FString Error;
	const bool bShowingGenerated = Viewport.IsValid() && GeneratedPreviewMesh.IsValid() && CanGenerateModel();
	if (bShowingGenerated)
	{
		Viewport->ShowGeneratedModel(GeneratedPreviewMesh.Get());
	}
	const bool bPreviewReady = bShowingGenerated ||
		(Viewport.IsValid() && Viewport->Refresh(*Source, Error, bSoloSelectedPart ? SelectedMeshPart : FGuid()));
	if (!Error.IsEmpty()) Status = FText::FromString(Error);
	if (OutPreviewError) *OutPreviewError = MoveTemp(Error);
	RefreshSourcePanels();
	RefreshImagePreview();
	RefreshViewportWeights();
	AnimationRevision = FGuid::NewGuid();
	if (bPreviewReady && (UsedPose.IsValid() || GetActiveAnimation()))
	{
		LoadAnimationPreview(Frame, bPlaying);
	}
	return bPreviewReady;
}

void FCharacterEditor::RefreshMaterialPreview(const TSet<int32>& Slots)
{
	if (Viewport && !(GeneratedPreviewMesh.IsValid() && CanGenerateModel()))
	{
		FString Error;
		if (!Viewport->RefreshMaterials(*Source, Slots, Error))
		{
			Status = FText::FromString(Error);
		}
	}
}

void FCharacterEditor::RefreshPartVisibility()
{
	EndViewportInteraction(true);
	if (!Viewport)
	{
		return;
	}
	const FGuid SoloPart = bSoloSelectedPart ? SelectedMeshPart : FGuid();
	if (!Viewport->ApplyPartVisibility(Source->Data, SoloPart))
	{
		FString Error;
		Viewport->Refresh(*Source, Error, SoloPart, true);
		if (!Error.IsEmpty())
		{
			Status = FText::FromString(Error);
		}
	}
	RefreshViewportWeights();
	RefreshSelectionDetails();
}

void FCharacterEditor::RefreshSourcePanels()
{
	if (Outliner)
	{
		Outliner->Refresh(*Source, GeneratedImport && CanGenerateModel() ? &GeneratedImport->Data : nullptr);
	}
	SelectMeshPart(SelectedMeshPart);
	if (TimelinePanel) TimelinePanel->RefreshTracks();
	RefreshBuildReferences();
	RefreshSelectionDetails();
}

void FCharacterEditor::RefreshBuildReferences(bool bReuseSavedStatus)
{
	if (bInitializing)
	{
		return;
	}
	if (const TSharedPtr<IDetailsView> Details = AssetDetails.Pin())
	{
		BuildReferenceStatus->RequestRefresh(bReuseSavedStatus);
		Details->RequestForceRefresh();
	}
}

void FCharacterEditor::AddReferenceImage()
{
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	TArray<FString> Files;
	if (!Desktop || !Desktop->OpenFileDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		LOCTEXT("SelectReferenceImage", "Select Reference Image").ToString(), FPaths::GetPath(Source->SourceFile), TEXT(""),
		TEXT("PNG / JPEG (*.png;*.jpg;*.jpeg)|*.png;*.jpg;*.jpeg"), 0, Files) || Files.IsEmpty())
	{
		return;
	}
	FAssetSourceTexture Texture;
	FString Error;
	if (!AssetSourceTextureEditor::ReadImageFile(Files[0], Texture, Error))
	{
		Status = FText::FromString(Error);
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("AddImageTransaction", "Add Character Reference Image"));
	Source->Modify();
	Texture.Id = FGuid::NewGuid();
	const int32 Index = Source->ReferenceImages.Add(MoveTemp(Texture));
	Source->MarkPackageDirty();
	RefreshSourcePanels();
	if (Outliner)
	{
		Outliner->SelectReferenceImage(Index);
	}
}

void FCharacterEditor::RemoveReferenceImage(int32 Index)
{
	if (!Source->ReferenceImages.IsValidIndex(Index))
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("RemoveImageTransaction", "Remove Character Reference Image"));
	Source->Modify();
	Source->ReferenceImages.RemoveAt(Index);
	if (bSelectedImageIsReference && SelectedImageIndex >= Index)
	{
		SelectImage(false, INDEX_NONE);
	}
	Source->MarkPackageDirty();
	RefreshSourcePanels();
}

bool FCharacterEditor::MatchesContext(const FTransactionContext& InContext,
	const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjects) const
{
	return AssetRigAttachments::MatchUndoContext(Source, InContext, TransactionObjects, bUndoRedoSocketEdit) &&
		InContext.Context != AssetMeshMaterialEdits::TransactionContext;
}

void FCharacterEditor::PostUndo(bool bSuccess)
{
	const bool bSocketEdit = bUndoRedoSocketEdit;
	bUndoRedoSocketEdit = false;
	if (!bSuccess)
	{
		return;
	}
	if (bSocketEdit)
	{
		RefreshBuildReferences(true);
		RefreshSelectionDetails();
		return;
	}
	Refresh();
}

void FCharacterEditor::PostRedo(bool bSuccess)
{
	PostUndo(bSuccess);
}

void FCharacterEditor::OpenSourceImport(bool bAnimation)
{
	const FText Title = bAnimation ? LOCTEXT("SelectFbxAnimation", "Select FBX Animation") : LOCTEXT("SelectCharacterModel", "Select Character Model");
	const TCHAR* Filters = bAnimation ? TEXT("FBX (*.fbx)|*.fbx") :
		TEXT("All Character Models (*.glb;*.gltf;*.fbx;*.obj)|*.glb;*.gltf;*.fbx;*.obj|GLB (*.glb)|*.glb|glTF (*.gltf)|*.gltf|FBX (*.fbx)|*.fbx|OBJ (*.obj)|*.obj");
	FString Directory = Source->SourceFile.IsEmpty() ? FPaths::ProjectDir() :
		FPaths::GetPath(FPaths::ConvertRelativePathToFull(Source->SourceFile));
	if (bAnimation && !Source->SourceFile.IsEmpty() && FPaths::DirectoryExists(Directory / TEXT("Animations")))
	{
		Directory /= TEXT("Animations");
	}
	const FString Filename = AssetAuthoringTransfer::ChooseImportFile(Title, Directory, Filters);
	if (Filename.IsEmpty() || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return;
	}
	if (bAnimation) ImportAnimation(Filename);
	else Import(Filename);
}

bool FCharacterEditor::RefreshAfterModelImport(const FString& Report)
{
	ActiveAnimation.Invalidate();
	AnimationLayer.Invalidate();
	UsedPose.Invalidate();
	PreviewFrame = 0.0;
	bPlayingAnimation = false;
	bEditingAnimationKey = false;
	Status = Report.IsEmpty() ? LOCTEXT("Imported", "Character model imported.") : FText::FromString(Report);
	return Refresh();
}

void FCharacterEditor::Import(const FString& Filename)
{
	FString Report;
	const bool bEdited = FCharacterAssetEditorService::HasLocalEdits(*Source);
	if (bEdited && FMessageDialog::Open(EAppMsgType::YesNo, LOCTEXT("ReplaceEditedInputs",
		"This import will replace the model and animations edited in Unreal. Existing build outputs and material overrides remain available. Continue importing?")) != EAppReturnType::Yes)
	{
		return;
	}
	bool bRequiresRigReplacementConfirmation = false;
	bool bSuccess = FCharacterAssetEditorService::Import(*Source, Filename, Report, bEdited, &bRequiresRigReplacementConfirmation);
	if (bRequiresRigReplacementConfirmation)
	{
		if (FMessageDialog::Open(EAppMsgType::YesNo, LOCTEXT("ReplaceRigWithStaticModel",
			"This model has no skeleton. Importing it will replace the character's current skeleton, skin weights, and animations. Continue importing?")) != EAppReturnType::Yes)
		{
			return;
		}
		bSuccess = FCharacterAssetEditorService::Import(*Source, Filename, Report, true);
	}
	if (bSuccess)
	{
		if (RefreshAfterModelImport(Report) && Report.IsEmpty())
		{
			return;
		}
	}
	else
	{
		Status = Report.IsEmpty() ? LOCTEXT("ImportFailed", "Could not import the character model.") : FText::FromString(Report);
	}
	GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Log));
}

bool FCharacterEditor::CanGenerateModel() const
{
	return Source && Source->Data.Bones.IsEmpty() && Source->Data.Animations.IsEmpty() && Source->AnimationFiles.IsEmpty() &&
		!Source->Inputs.ContainsByPredicate([](const FVoxelAssetProduct& Input)
		{
			return Input.Kind == TEXT("SkeletalMesh") || Input.Kind == TEXT("StaticMesh");
		});
}

bool FCharacterEditor::PreviewGeneratedModel(const FString& Filename, const FCharacterGenerationSettings& Settings, FString& OutError)
{
	if (!CanGenerateModel() || !Viewport)
	{
		OutError = LOCTEXT("GenerationNeedsUnriggedMesh", "Open a character without a skeleton or imported mesh references to preview the generated model.").ToString();
		return false;
	}
	TUniquePtr<FCharacterPreparedImport> Prepared = MakeUnique<FCharacterPreparedImport>();
	if (!FCharacterAssetEditorService::PrepareImport(*Source, Filename, *Prepared, OutError))
	{
		return false;
	}
	FBox3f Bounds(ForceInit);
	for (const FCharacterSourceVertex& Vertex : Prepared->Data.Vertices)
	{
		Bounds += Vertex.Position;
	}
	const float Height = Bounds.GetSize().Z;
	if (!Bounds.IsValid || !FMath::IsFinite(Height) || Height <= UE_SMALL_NUMBER)
	{
		OutError = LOCTEXT("InvalidGeneratedBounds", "The generated mesh must have a valid vertical size.").ToString();
		return false;
	}
	float Scale = 1.f;
	if (Settings.Size == ECharacterGenerationSize::TargetHeight)
	{
		if (!FMath::IsFinite(Settings.TargetHeightCm) || Settings.TargetHeightCm < 1.f)
		{
			OutError = LOCTEXT("InvalidGeneratedHeight", "The target height must be at least one centimeter.").ToString();
			return false;
		}
		Scale = Settings.TargetHeightCm / Height;
	}
	if (Settings.Orientation == ECharacterGenerationOrientation::Default)
	{
		// Both Tripo sources produce a +X-facing native GLB in Unreal coordinates.
		const FQuat4f Rotation(FVector3f::UpVector, UE_HALF_PI);
		for (FCharacterSourceVertex& Vertex : Prepared->Data.Vertices)
		{
			Vertex.Position = Rotation.RotateVector(Vertex.Position);
		}
		for (FCharacterSourceCorner& Corner : Prepared->Data.Corners)
		{
			Corner.Normal = Rotation.RotateVector(Corner.Normal);
			Corner.Tangent = Rotation.RotateVector(Corner.Tangent);
		}
	}
	for (FCharacterSourceVertex& Vertex : Prepared->Data.Vertices)
	{
		Vertex.Position.Z -= Bounds.Min.Z;
		Vertex.Position *= Scale;
	}
	TStrongObjectPtr<UCharacterAsset> PreviewSource(NewObject<UCharacterAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	PreviewSource->MaterialOverrides = Source->MaterialOverrides;
	Swap(PreviewSource->Data, Prepared->Data);
	UStaticMesh* Preview = FCharacterAssetEditorService::CreatePreviewStaticMesh(*PreviewSource, OutError);
	Swap(PreviewSource->Data, Prepared->Data);
	if (!Preview)
	{
		return false;
	}
	GeneratedImport = MoveTemp(Prepared);
	GeneratedPreviewMesh.Reset(Preview);
	Viewport->ShowGeneratedModel(Preview);
	Viewport->FocusContent();
	RefreshSourcePanels();
	return true;
}

bool FCharacterEditor::ApplyGeneratedModel(FString& OutError)
{
	if (!GeneratedImport || !CanGenerateModel() || FCharacterAssetEditorService::HasLocalEdits(*Source))
	{
		OutError = LOCTEXT("GeneratedPreviewStale", "The character changed since this preview was made. Discard the preview.").ToString();
		return false;
	}
	FString Report;
	if (!FCharacterAssetEditorService::ApplyImport(*Source, MoveTemp(*GeneratedImport), Report))
	{
		OutError = MoveTemp(Report);
		return false;
	}
	DiscardGeneratedModel();
	if (!Report.IsEmpty())
	{
		Status = FText::FromString(Report);
	}
	return true;
}

void FCharacterEditor::DiscardGeneratedModel()
{
	GeneratedImport.Reset();
	GeneratedPreviewMesh.Reset();
	Refresh();
}

void FCharacterEditor::Build()
{
	FString Error;
	if (FCharacterAssetEditorService::Build(*Source, Error))
	{
		Status = LOCTEXT("Built", "Build completed.");
		RefreshSourcePanels();
	}
	else
	{
		Status = Error.IsEmpty() ? LOCTEXT("BuildFailed", "The character build failed.") : FText::FromString(Error);
	}
	GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Log));
}

void FCharacterEditor::CleanUpBuildOutputs()
{
	FString Warning;
	const bool bSuccess = FCharacterAssetEditorService::CleanupBuildOutputs(*Source, Warning);
	Status = AssetAuthoringToolbar::CleanupResult(bSuccess, Warning);
	GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Log));
}

void FCharacterEditor::ImportAnimation(FString Filename)
{
	FString Error;
	bool bSuccess = FCharacterAssetEditorService::ImportAnimation(*Source, Filename, Error);
	if (!bSuccess && Error.StartsWith(TEXT("Confirm replacement")) && FMessageDialog::Open(EAppMsgType::YesNo,
		LOCTEXT("ReplaceAnimation", "Replace this animation's Unreal edits with the FBX animation?")) == EAppReturnType::Yes)
	{
		bSuccess = FCharacterAssetEditorService::ImportAnimation(*Source, Filename, Error, true);
	}
	if (!bSuccess)
	{
		Status = Error.IsEmpty() ? LOCTEXT("AnimationImportFailed", "Could not import the animation.") : FText::FromString(Error);
		GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Log));
		return;
	}
	RefreshAfterAnimationImport(Filename, Error, true);
}

void FCharacterEditor::RefreshAfterAnimationImport(const FString& Filename, const FString& Report, bool bSelectImportedClip)
{
	Status = Report.IsEmpty() ? LOCTEXT("AnimationImported", "Animation imported.") : FText::FromString(Report);
	const bool bHasPreview = Viewport && Viewport->GetMesh();
	if (bHasPreview)
	{
		RefreshSourcePanels();
	}
	const bool bPreviewReady = bHasPreview || Refresh();
	if (bSelectImportedClip && (!bPreviewReady || !Report.IsEmpty()))
	{
		GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Log));
	}
	if (bHasPreview && ActiveAnimation.IsValid() && !GetActiveAnimation())
	{
		SelectAnimation(FGuid());
	}
	const FString Absolute = FPaths::ConvertRelativePathToFull(Filename);
	const FCharacterAnimationFile* Imported = Source->AnimationFiles.FindByPredicate([&Absolute](const FCharacterAnimationFile& File)
	{
		return FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(File.Filename), Absolute);
	});
	if (Imported && !Imported->Clips.IsEmpty())
	{
		if (!bSelectImportedClip)
		{
			if (bHasPreview && Imported->Clips.Contains(ActiveAnimation))
			{
				AnimationRevision = FGuid::NewGuid();
				LoadAnimationPreview(PreviewFrame, bPlayingAnimation);
			}
			return;
		}
		const FGuid Clip = Imported->Clips.Contains(ActiveAnimation) ? ActiveAnimation : Imported->Clips[0];
		const bool bReplacedActiveClip = bHasPreview && ActiveAnimation == Clip;
		SelectAnimationInOutliner(Clip);
		if (bReplacedActiveClip && ActiveAnimation == Clip)
		{
			SelectAnimation(Clip, true);
		}
	}
}

void FCharacterEditor::OpenAnimationImport()
{
	OpenSourceImport(true);
}

void FCharacterEditor::AutoBindUnweightedVertices()
{
	if (GetActiveAnimation())
	{
		return;
	}
	FScopedTransaction Transaction(LOCTEXT("AutoBindTransaction", "Auto Bind Unweighted Vertices"));
	Source->Modify(false);
	int32 BoundCount = 0;
	FString Error;
	if (!FCharacterAssetEditorService::BindUnweightedVertices(Source->Data, BoundCount, Error) || BoundCount == 0)
	{
		Transaction.Cancel();
		Status = Error.IsEmpty() ? LOCTEXT("NoUnbound", "There are no unweighted vertices.") : FText::FromString(Error);
		return;
	}
	Source->MarkPackageDirty();
	Refresh();
}

FText FCharacterEditor::GetAuthoringModeLabel() const
{
	return CharacterModeLabel(AuthoringMode);
}

void FCharacterEditor::SetAuthoringMode(ECharacterAuthoringMode InMode)
{
	if (InMode == AuthoringMode || GetActiveAnimation() || UsedPose.IsValid())
	{
		return;
	}
	EndViewportInteraction(true);
	AuthoringMode = InMode;
	if (InMode == ECharacterAuthoringMode::Weights)
	{
		Viewport->ShowReferencePose();
		Viewport->ShowSkeletonForEditing();
	}
}

void FCharacterEditor::UpdateReferencePose()
{
	ReferencePose.Reset(Source->Data.Bones.Num());
	for (const FCharacterSourceBone& Bone : Source->Data.Bones)
	{
		ReferencePose.Add(ReferencePose.IsValidIndex(Bone.Parent) ?
			Bone.LocalTransform * ReferencePose[Bone.Parent] : Bone.LocalTransform);
	}
}

bool FCharacterEditor::BeginViewportInteraction(const FVector& Origin, const FVector& Direction, bool bErase)
{
	if (AuthoringMode == ECharacterAuthoringMode::Select || GetActiveAnimation())
	{
		if (!Viewport->ShowsSkeleton() || !SelectBoneUnderCursor(Origin, Direction))
		{
			SelectMeshUnderCursor(Origin, Direction);
		}
		return false;
	}
	const FCharacterSourceBone* Bone = GetSelectedBone();
	if (AuthoringMode != ECharacterAuthoringMode::Weights || GetActiveAnimation() || !Bone || Bone->bLocked || Source->Data.Faces.IsEmpty() ||
		!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return false;
	}
	const int32 Index = static_cast<int32>(Bone - Source->Data.Bones.GetData());
	WeightStroke = MakeUnique<FAssetSkinWeightStroke>(Source->Data, Index, WeightRadius, WeightStrength, bErase);
	FCharacterSkinWeightHit Hit;
	if (!WeightStroke->FindHit(Origin, Direction, Hit))
	{
		WeightStroke.Reset();
		return false;
	}
	WeightStroke->Paint(Hit);
	return true;
}

bool FCharacterEditor::SelectBoneUnderCursor(const FVector& Origin, const FVector& Direction)
{
	constexpr double MaxDistanceSquared = 9.0;
	double BestDepth = TNumericLimits<double>::Max();
	FName BoneName;
	for (int32 Index = 0; Index < ReferencePose.Num(); ++Index)
	{
		const FCharacterSourceBone& Bone = Source->Data.Bones[Index];
		const FVector Delta = Viewport->GetPreviewBoneTransform(Bone.Name, ReferencePose[Index]).GetLocation() - Origin;
		const double Depth = FVector::DotProduct(Delta, Direction);
		if (Depth > 0.0 && Depth < BestDepth && (Delta - Direction * Depth).SizeSquared() <= MaxDistanceSquared)
		{
			BestDepth = Depth;
			BoneName = Bone.Name;
		}
	}
	if (BoneName.IsNone()) return false;
	if (Outliner)
	{
		Outliner->SelectBoneInTree(BoneName);
	}
	else
	{
		SelectAnimation(FGuid());
		SelectMeshPart(FGuid());
		SelectMaterial(INDEX_NONE);
		SelectImage(false, INDEX_NONE);
		SelectBone(BoneName);
	}
	GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Details));
	return true;
}

void FCharacterEditor::SelectBone(FName Name)
{
	if (SelectedBone == Name && !bEditingAnimationKey) return;
	SelectedBone = Name;
	bEditingAnimationKey = false;
	if (!Name.IsNone() && SelectedAttachment.IsValid())
	{
		SelectRigAttachment(ECharacterOutlinerAttachment::None, FGuid());
	}
	RefreshViewportWeights();
	RefreshSelectionDetails();
}

void FCharacterEditor::SelectMeshUnderCursor(const FVector& Origin, const FVector& Direction)
{
	const FCharacterSourceData& Data = Source->Data;
	FCharacterSkinWeightHit Hit;
	if (!Data.Parts.IsEmpty())
	{
		TArray<FVector> PreviewPositions;
		if ((GetActiveAnimation() || UsedPose.IsValid()) &&
			Viewport->GetMesh() && ReferencePose.Num() == Data.Bones.Num())
		{
			TArray<FMatrix> SkinMatrices;
			SkinMatrices.Reserve(Data.Bones.Num());
			for (int32 BoneIndex = 0; BoneIndex < Data.Bones.Num(); ++BoneIndex)
			{
				const FTransform& Reference = ReferencePose[BoneIndex];
				const FTransform Preview = Viewport->GetPreviewBoneTransform(Data.Bones[BoneIndex].Name, Reference);
				SkinMatrices.Add(Reference.ToInverseMatrixWithScale() * Preview.ToMatrixWithScale());
			}
			PreviewPositions.Reserve(Data.Vertices.Num());
			for (const FCharacterSourceVertex& Vertex : Data.Vertices)
			{
				const FVector Position(Vertex.Position);
				FVector WeightedPosition = FVector::ZeroVector;
				double TotalWeight = 0.0;
				for (const FCharacterSourceWeight& Weight : Vertex.Weights)
				{
					if (SkinMatrices.IsValidIndex(Weight.Bone) && FMath::IsFinite(Weight.Weight) && Weight.Weight > 0.0f)
					{
						WeightedPosition += FVector(SkinMatrices[Weight.Bone].TransformPosition(Position)) * Weight.Weight;
						TotalWeight += Weight.Weight;
					}
				}
				PreviewPositions.Add(TotalWeight > 0.0 ? WeightedPosition / TotalWeight : Position);
			}
		}
		const int32 SoloPart = SCharacterViewport::ResolveSoloPart(Data, bSoloSelectedPart ? SelectedMeshPart : FGuid());
		const FAssetSkinWeightStroke Surface(Data, INDEX_NONE, 0.0, 0.0f, false, PreviewPositions, SoloPart);
		Surface.FindHit(Origin, Direction, Hit);
	}
	const FGuid Id = Data.Parts.IsValidIndex(Hit.Part) ? Data.Parts[Hit.Part].Id : FGuid();
	if (!Id.IsValid() && GetActiveAnimation())
	{
		return;
	}
	if (Outliner)
	{
		Outliner->SelectMeshPartInTree(Id);
	}
	SelectMeshObject(Id);
}

void FCharacterEditor::ContinueViewportInteraction(const FVector& Origin, const FVector& Direction)
{
	FCharacterSkinWeightHit Hit;
	if (WeightStroke && WeightStroke->FindHit(Origin, Direction, Hit))
	{
		WeightStroke->Paint(Hit);
	}
}

void FCharacterEditor::EndViewportInteraction(bool bCancel)
{
	TUniquePtr<FAssetSkinWeightStroke> Stroke = MoveTemp(WeightStroke);
	if (bCancel || !Stroke || Stroke->GetWeights().IsEmpty())
	{
		return;
	}
	FScopedTransaction Transaction(LOCTEXT("PaintBoneWeights", "Paint Character Skin Weights"));
	Source->Modify();
	if (Stroke->Apply(Source->Data))
	{
		Source->MarkPackageDirty();
		Refresh();
	}
	else
	{
		Transaction.Cancel();
	}
}

TOptional<FTransform> FCharacterEditor::GetViewportSocketTransform(const FVoxelAssetSocket& Socket) const
{
	const FTransform Local = Viewport->GetTransformClient().GetPendingLocalTransform(Socket.Id).Get(Socket.LocalTransform);
	if (!Socket.Bone.IsValid())
	{
		return Local;
	}
	const int32 Bone = Source->Data.Bones.IndexOfByPredicate([&Socket](const FCharacterSourceBone& Value) { return Value.Id == Socket.Bone; });
	if (!ReferencePose.IsValidIndex(Bone))
	{
		return {};
	}
	return Local * Viewport->GetPreviewBoneTransform(Source->Data.Bones[Bone].Name, ReferencePose[Bone]);
}

TOptional<FAssetViewportTransform> FCharacterEditor::ReadViewportTransform() const
{
	if (!Source || !Viewport || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return {};
	}
	const auto GetBoneWorld = [this](int32 Index)
	{
		return ReferencePose.IsValidIndex(Index)
			? Viewport->GetPreviewBoneTransform(Source->Data.Bones[Index].Name, ReferencePose[Index])
			: FTransform::Identity;
	};
	const auto Attachment = [this, &GetBoneWorld](const auto& Entries) -> TOptional<FAssetViewportTransform>
	{
		const auto* Entry = Entries.FindByPredicate([this](const auto& Candidate) { return Candidate.Id == SelectedAttachment; });
		if (!Entry || Entry->bLocked)
		{
			return {};
		}
		const int32 Bone = Source->Data.Bones.IndexOfByPredicate([Entry](const FCharacterSourceBone& Candidate)
		{
			return Candidate.Id == Entry->Bone;
		});
		return FAssetViewportTransform{Entry->Id, Entry->LocalTransform, GetBoneWorld(Bone)};
	};
	switch (SelectedAttachmentKind)
	{
	case ECharacterOutlinerAttachment::Socket: return Attachment(Source->Data.Sockets);
	case ECharacterOutlinerAttachment::Collision: return Attachment(Source->Data.Collision);
	default: break;
	}
	if (const FCharacterSourceBone* Bone = GetSelectedBone(); Bone && !Bone->bLocked && !UsedPose.IsValid())
	{
		if (const FAnimationAuthoringClip* Clip = GetActiveAnimation())
		{
			// Only write an uncomposed local key. A composed layer or contact pose
			// need not match the position of any individual source key.
			if (!Clip->bLocked && Clip->Layers.IsEmpty() && Clip->Contacts.IsEmpty() && bEditingAnimationKey &&
				AnimationDetailsData && AnimationDetailsData->GetStruct() == FAnimationAuthoringKey::StaticStruct())
			{
				const auto& Key = *reinterpret_cast<const FAnimationAuthoringKey*>(AnimationDetailsData->GetStructMemory());
				if (FMath::IsNearlyEqual(GetAnimationFrame(), double(Key.Frame)))
				{
					return FAssetViewportTransform{Bone->Id, Key.LocalTransform, GetBoneWorld(Bone->Parent)};
				}
			}
		}
		else if (ObjectDetailsData && ObjectDetailsData->GetStruct() == FCharacterBoneDetails::StaticStruct())
		{
			return FAssetViewportTransform{Bone->Id, Bone->LocalTransform, GetBoneWorld(Bone->Parent)};
		}
	}
	return {};
}

void FCharacterEditor::CommitViewportTransform(FGuid Id, const FTransform& Local)
{
	const TOptional<FAssetViewportTransform> Target = ReadViewportTransform();
	if (!Target || Target->Id != Id)
	{
		return;
	}
	if (RigAttachmentDetailsData && SelectedAttachment == Id)
	{
		if (const FStructProperty* Property = FindFProperty<FStructProperty>(RigAttachmentDetailsData->GetStruct(), TEXT("LocalTransform")))
		{
			*Property->ContainerPtrToValuePtr<FTransform>(RigAttachmentDetailsData->GetStructMemory()) = Local;
			ApplyRigAttachmentDetails();
		}
	}
	else if (bEditingAnimationKey && AnimationDetailsData && AnimationDetailsData->GetStruct() == FAnimationAuthoringKey::StaticStruct())
	{
		reinterpret_cast<FAnimationAuthoringKey*>(AnimationDetailsData->GetStructMemory())->LocalTransform = Local;
		OnAnimationDetailsEdited();
	}
	else if (ObjectDetailsData && ObjectDetailsData->GetStruct() == FCharacterBoneDetails::StaticStruct())
	{
		reinterpret_cast<FCharacterBoneDetails*>(ObjectDetailsData->GetStructMemory())->LocalTransform = Local;
		ApplyObjectDetails();
	}
}

void FCharacterEditor::DrawViewportOverlay(FPrimitiveDrawInterface& Draw) const
{
	const bool bAnimationSelected = GetActiveAnimation() != nullptr;
	if (Viewport->ShowsGrid())
	{
		AssetAuthoringPreviewScene::DrawGrid(Draw, EAssetPreviewGrid::Character);
	}
	if (SelectedMeshBounds.IsValid && !bAnimationSelected)
	{
		DrawWireBox(&Draw, SelectedMeshBounds, FLinearColor(1.f, 0.57f, 0.08f), SDPG_Foreground);
	}
	const auto BoneTransform = [this](int32 Index)
	{
		return Viewport->GetPreviewBoneTransform(Source->Data.Bones[Index].Name, ReferencePose[Index]);
	};
	if (Viewport->ShowsSkeleton())
	{
		for (int32 Index = 0; Index < ReferencePose.Num(); ++Index)
		{
			const FCharacterSourceBone& Bone = Source->Data.Bones[Index];
			const bool bSelected = SelectedBone == Bone.Name;
			const FLinearColor Color = bSelected ? FLinearColor::Yellow : FLinearColor(0.3f, 0.8f, 1.0f);
			const FVector Position = BoneTransform(Index).GetLocation();
			if (ReferencePose.IsValidIndex(Bone.Parent))
			{
				Draw.DrawLine(BoneTransform(Bone.Parent).GetLocation(), Position, Color, SDPG_Foreground, 1.5f);
			}
			Draw.DrawPoint(Position, Color, 7.0f, SDPG_Foreground);
		}
	}
	if (Viewport->ShowsCollision())
	{
		const auto FindBone = [this](FGuid Id)
		{
			return Source->Data.Bones.IndexOfByPredicate([Id](const FCharacterSourceBone& Bone) { return Bone.Id == Id; });
		};
		for (const FVoxelAssetCollision& Shape : Source->Data.Collision)
		{
			const int32 Bone = FindBone(Shape.Bone);
			if (ReferencePose.IsValidIndex(Bone))
			{
				const FTransform Local = Viewport->GetTransformClient().GetPendingLocalTransform(Shape.Id).Get(Shape.LocalTransform);
				AssetAuthoringPreviewScene::DrawCollisionBox(Draw, Local * BoneTransform(Bone), Shape.ExtentCm);
			}
		}
		for (const FVoxelAssetSocket& Socket : Source->Data.Sockets)
		{
			if (const TOptional<FTransform> Transform = GetViewportSocketTransform(Socket))
			{
				AssetAuthoringPreviewScene::DrawSocket(Draw, Transform.GetValue());
			}
		}
		for (const FVoxelAssetIKChain& Chain : Source->Data.RuntimeIKChains)
		{
			const int32 End = FindBone(Chain.EndBone);
			if (ReferencePose.IsValidIndex(End))
			{
				const FLinearColor GoalColor(0.0f, 1.0f, 1.0f);
				const FVector Goal = BoneTransform(End).GetLocation();
				const int32 Start = FindBone(Chain.StartBone);
				if (ReferencePose.IsValidIndex(Start) && Start != End)
				{
					Draw.DrawLine(BoneTransform(Start).GetLocation(), Goal, GoalColor, SDPG_Foreground, 1.5f);
				}
				Draw.DrawPoint(Goal, GoalColor, 9.0f, SDPG_Foreground);
			}
		}
	}
	if (!bAnimationSelected && SelectedAttachmentKind != ECharacterOutlinerAttachment::Pose && Viewport->ShowsWeights())
	{
		for (const TPair<FVector, FLinearColor>& Sample : ViewportWeights)
		{
			Draw.DrawPoint(Sample.Key, Sample.Value, 3.0f, SDPG_World);
		}
	}
	if (WeightStroke)
	{
		for (const TPair<int32, TArray<FCharacterSourceWeight>>& Entry : WeightStroke->GetWeights())
		{
			Draw.DrawPoint(FVector(Source->Data.Vertices[Entry.Key].Position), FLinearColor(1.0f, 0.42f, 0.1f), 3.f, SDPG_Foreground);
		}
	}
}

void FCharacterEditor::RefreshViewportWeights()
{
	ViewportWeights.Reset();
	if (!Viewport || !Viewport->ShowsWeights() || !Source)
	{
		return;
	}
	const FCharacterSourceData& Data = Source->Data;
	const int32 BoneIndex = Data.Bones.IndexOfByPredicate([this](const FCharacterSourceBone& Bone) { return Bone.Name == SelectedBone; });
	if (BoneIndex == INDEX_NONE || Data.Vertices.IsEmpty())
	{
		return;
	}
	const int32 Solo = bSoloSelectedPart ? Data.Parts.IndexOfByPredicate([this](const FCharacterSourceMeshPart& Part)
	{
		return Part.Id == SelectedMeshPart;
	}) : INDEX_NONE;
	const bool bFilterParts = Solo != INDEX_NONE || Data.Parts.ContainsByPredicate([](const FCharacterSourceMeshPart& Part) { return !Part.bVisible; });
	TBitArray<> VisibleVertices;
	if (bFilterParts)
	{
		VisibleVertices.Init(false, Data.Vertices.Num());
		for (const FCharacterSourceFace& Face : Data.Faces)
		{
			if (AssetMeshSourceGeometry::IsPartVisible(Data, Face.Part, Solo))
			{
				for (int32 CornerIndex : {Face.Corners.X, Face.Corners.Y, Face.Corners.Z})
				{
					const int32 Vertex = Data.Corners.IsValidIndex(CornerIndex) ? Data.Corners[CornerIndex].Vertex : INDEX_NONE;
					if (Data.Vertices.IsValidIndex(Vertex)) VisibleVertices[Vertex] = true;
				}
			}
		}
	}
	constexpr int32 MaxSamples = 8192;
	const int32 Stride = FMath::DivideAndRoundUp(Data.Vertices.Num(), MaxSamples);
	for (int32 Index = 0; Index < Data.Vertices.Num(); Index += Stride)
	{
		if (bFilterParts && !VisibleVertices[Index]) continue;
		const FCharacterSourceVertex& Vertex = Data.Vertices[Index];
		float Weight = 0.0f;
		for (const FCharacterSourceWeight& Influence : Vertex.Weights)
		{
			if (Influence.Bone == BoneIndex) Weight += Influence.Weight;
		}
		ViewportWeights.Emplace(FVector(Vertex.Position), AssetAuthoringPreviewScene::GetWeightColor(Weight));
	}
}

void FCharacterEditor::SelectMeshObject(FGuid Id)
{
	SelectAnimation(FGuid());
	SelectRigAttachment(ECharacterOutlinerAttachment::None, FGuid());
	SelectMaterial(INDEX_NONE);
	SelectImage(false, INDEX_NONE);
	SelectBone(NAME_None);
	SelectMeshPart(Id);
	if (SelectedMeshPart.IsValid())
	{
		GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Details));
	}
	RefreshSelectionDetails();
}

void FCharacterEditor::SelectMeshPart(FGuid Id)
{
	const FGuid PreviousPart = SelectedMeshPart;
	ON_SCOPE_EXIT
	{
		if (PreviousPart != SelectedMeshPart)
		{
			if (bSoloSelectedPart)
			{
				bSoloSelectedPart = SelectedMeshPart.IsValid();
				RefreshPartVisibility();
			}
			else
			{
				RefreshSelectionDetails();
			}
		}
	};
	if (Id.IsValid())
	{
		SelectRigAttachment(ECharacterOutlinerAttachment::None, FGuid());
	}
	SelectedMeshPart = Id;
	SelectedMeshPartName = NAME_None;
	SelectedMeshFaces = 0;
	SelectedMeshBounds.Init();
	if (!Id.IsValid())
	{
		return;
	}
	const int32 SelectedIndex = Source->Data.Parts.IndexOfByPredicate([Id](const FCharacterSourceMeshPart& Part) { return Part.Id == Id; });
	if (SelectedIndex == INDEX_NONE)
	{
		SelectedMeshPart.Invalidate();
		return;
	}
	SelectedMeshPartName = Source->Data.Parts[SelectedIndex].Name;
	for (const FCharacterSourceFace& Face : Source->Data.Faces)
	{
		int32 Index = Face.Part;
		while (Source->Data.Parts.IsValidIndex(Index) && Index != SelectedIndex)
		{
			const int32 Parent = Source->Data.Parts[Index].Parent;
			Index = Parent < Index ? Parent : INDEX_NONE;
		}
		if (Index != SelectedIndex)
		{
			continue;
		}
		++SelectedMeshFaces;
		for (int32 CornerIndex : {Face.Corners.X, Face.Corners.Y, Face.Corners.Z})
		{
			if (Source->Data.Corners.IsValidIndex(CornerIndex))
			{
				const int32 Vertex = Source->Data.Corners[CornerIndex].Vertex;
				if (Source->Data.Vertices.IsValidIndex(Vertex))
				{
					SelectedMeshBounds += FVector(Source->Data.Vertices[Vertex].Position);
				}
			}
		}
	}
}

bool FCharacterEditor::CanAddBone() const
{
	return !GetActiveAnimation() && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor && !Source->Data.Vertices.IsEmpty();
}

void FCharacterEditor::AddBone()
{
	if (!CanAddBone())
	{
		return;
	}
	TArray<FCharacterSourceBone>& Bones = Source->Data.Bones;
	const FCharacterSourceBone* Parent = GetSelectedBone();
	const int32 ParentIndex = Bones.IsEmpty() ? INDEX_NONE : Parent ? static_cast<int32>(Parent - Bones.GetData()) : 0;
	FName Name = Bones.IsEmpty() ? FName(TEXT("root")) : FName(TEXT("Bone"));
	for (int32 Index = 1; Bones.ContainsByPredicate([Name](const FCharacterSourceBone& Entry) { return Entry.Name == Name; }); ++Index)
	{
		Name = FName(*FString::Printf(TEXT("Bone_%d"), Index));
	}
	const FScopedTransaction Transaction(LOCTEXT("AddBone", "Add Character Bone"));
	Source->Modify();
	FCharacterSourceBone& Bone = Bones.AddDefaulted_GetRef();
	Bone.Name = Name;
	Bone.Id = FGuid::NewGuid();
	Bone.Parent = ParentIndex;
	if (ParentIndex != INDEX_NONE)
	{
		Bone.LocalTransform.SetTranslation(FVector(0, 0, 10));
	}
	Source->MarkPackageDirty();
	Refresh();
	if (Outliner) Outliner->SelectBoneInTree(Name);
	else SelectBone(Name);
}

void FCharacterEditor::SelectAnimation(FGuid Clip, bool bReload)
{
	if (ActiveAnimation == Clip && !bReload)
	{
		return;
	}
	EndViewportInteraction(true);
	ActiveAnimation = Clip;
	bEditingAnimationKey = false;
	AnimationLayer.Invalidate();
	AnimationRevision = FGuid::NewGuid();
	if (Clip.IsValid())
	{
		SelectedAttachmentKind = ECharacterOutlinerAttachment::None;
		SelectedAttachment.Invalidate();
		GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Timeline));
	}
	LoadAnimationPreview(0.0, false);
	if (TimelinePanel)
	{
		TimelinePanel->RefreshTracks();
	}
	RefreshSelectionDetails();
}

void FCharacterEditor::SelectAnimationInOutliner(FGuid Clip)
{
	GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Outliner));
	if (Outliner)
	{
		Outliner->SelectAnimationClip(Clip);
	}
}

bool FCharacterEditor::CanCreateAnimation() const
{
	return GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor && !Source->Data.Bones.IsEmpty();
}

void FCharacterEditor::CreateAnimation()
{
	if (!CanCreateAnimation()) return;
	TArray<FAnimationAuthoringBone> Bones;
	FCharacterAssetEditorService::GetAuthoringBones(*Source, Bones);
	FAnimationAuthoringClip Clip = FAnimationAuthoring::MakeReferenceClip(Bones);
	const FGuid Id = Clip.Id;
	const FScopedTransaction Transaction(LOCTEXT("CreateAnimation", "Create Animation"));
	Source->Modify();
	Source->Data.Animations.Add(MoveTemp(Clip));
	Source->MarkPackageDirty();
	RefreshSourcePanels();
	SelectAnimationInOutliner(Id);
}

void FCharacterEditor::RemoveAnimation(FGuid Id)
{
	if (!Source || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor) return;
	const int32 Index = Source->Data.Animations.IndexOfByPredicate([Id](const FAnimationAuthoringClip& Clip) { return Clip.Id == Id; });
	if (Index == INDEX_NONE || Source->Data.Animations[Index].bLocked) return;

	const FScopedTransaction Transaction(LOCTEXT("RemoveAnimation", "Delete Animation"));
	Source->Modify();
	Source->Data.Animations.RemoveAt(Index);
	for (FCharacterAnimationFile& File : Source->AnimationFiles)
	{
		File.Clips.Remove(Id);
	}
	Source->AnimationFiles.RemoveAll([](const FCharacterAnimationFile& File) { return File.Clips.IsEmpty(); });
	Source->MarkPackageDirty();
	if (ActiveAnimation == Id)
	{
		SelectAnimation(FGuid());
	}
	RefreshSourcePanels();
}

void FCharacterEditor::EditAnimationKey(bool bRemove)
{
	const FCharacterSourceBone* Bone = GetSelectedBone();
	const FAnimationAuthoringClip* Current = GetActiveAnimation();
	if (!Bone || Bone->bLocked || !Current || Current->bLocked) return;

	FAnimationAuthoringClip Clip = *Current;
	const int32 Frame = FMath::RoundToInt(GetAnimationFrame());
	FString Error;
	bool bChanged = false;
	if (bRemove)
	{
		bChanged = AnimationLayer.IsValid() ? FAnimationAuthoring::RemoveLayerKey(Clip, AnimationLayer, Bone->Id, Frame, Error)
			: FAnimationAuthoring::RemoveKey(Clip, Bone->Id, Frame, Error);
	}
	else
	{
		FAnimationAuthoringKey Key;
		if (!ReadAnimationKey(Key)) return;
		bChanged = AnimationLayer.IsValid() ? FAnimationAuthoring::SetLayerKey(Clip, AnimationLayer, Bone->Id, Key, Error)
			: FAnimationAuthoring::SetKey(Clip, Bone->Id, Key, Error);
	}
	if (bChanged)
	{
		CommitAnimation(Clip, AnimationRevision, bRemove ? LOCTEXT("RemoveKey", "Delete Animation Key") : LOCTEXT("SetKey", "Set Animation Key"));
	}
	else if (!Error.IsEmpty())
	{
		Status = FText::FromString(Error);
	}
}

bool FCharacterEditor::ReadAnimationKey(FAnimationAuthoringKey& Key) const
{
	const FCharacterSourceBone* Bone = GetSelectedBone();
	const FAnimationAuthoringClip* Clip = GetActiveAnimation();
	if (!Bone || !Clip) return false;
	const TArray<FAnimationAuthoringTrack>* Tracks = &Clip->Tracks;
	if (AnimationLayer.IsValid())
	{
		const FAnimationAuthoringLayer* Layer = Clip->Layers.FindByPredicate([this](const FAnimationAuthoringLayer& Entry)
		{
			return Entry.Id == AnimationLayer;
		});
		if (!Layer || Layer->bLocked) return false;
		Tracks = &Layer->Tracks;
	}
	const FAnimationAuthoringTrack* Track = Tracks->FindByPredicate([Bone](const FAnimationAuthoringTrack& Entry)
	{
		return Entry.Bone == Bone->Id;
	});
	Key.Frame = FMath::RoundToInt(GetAnimationFrame());
	if (const FAnimationAuthoringKey* Existing = Track ? Track->Keys.FindByPredicate([&Key](const FAnimationAuthoringKey& Entry)
	{
		return Entry.Frame == Key.Frame;
	}) : nullptr)
	{
		Key = *Existing;
	}
	else
	{
		Key.LocalTransform = Track ? FAnimationAuthoring::SampleTrack(*Track, Key.Frame, Bone->LocalTransform) : Bone->LocalTransform;
	}
	return true;
}

void FCharacterEditor::OpenAnimationKeyDetails()
{
	FAnimationAuthoringKey Key;
	if (!ReadAnimationKey(Key)) return;
	bEditingAnimationKey = true;
	ScrubAnimation(Key.Frame);
	GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Details));
	RefreshSelectionDetails();
}

const FAnimationAuthoringClip* FCharacterEditor::GetActiveAnimation() const
{
	return ActiveAnimation.IsValid() ? Source->Data.Animations.FindByPredicate(
		[this](const FAnimationAuthoringClip& Clip) { return Clip.Id == ActiveAnimation; }) : nullptr;
}

const FCharacterSourceBone* FCharacterEditor::GetSelectedBone() const
{
	return Source->Data.Bones.FindByPredicate([this](const FCharacterSourceBone& Bone) { return Bone.Name == SelectedBone; });
}

double FCharacterEditor::GetAnimationFrame() const
{
	return GetActiveAnimation() ? PreviewFrame : 0.0;
}

void FCharacterEditor::AdvanceAnimation(float DeltaSeconds)
{
	if (!bPlayingAnimation) return;
	if (GEditor && GEditor->PlayWorld)
	{
		bPlayingAnimation = false;
		return;
	}
	const FAnimationAuthoringClip* Clip = GetActiveAnimation();
	if (!Clip)
	{
		bPlayingAnimation = false;
		return;
	}
	PreviewFrame = FAnimationAuthoring::AdvancePlayback(*Clip, PreviewFrame, DeltaSeconds, PlaybackRate, bPlayingAnimation);
	if (!ApplyPreviewPose(*Clip, PreviewFrame))
	{
		bPlayingAnimation = false;
	}
}

void FCharacterEditor::ScrubAnimation(double Frame)
{
	if (UsedPose.IsValid()) return;
	bPlayingAnimation = false;
	const FAnimationAuthoringClip* Clip = GetActiveAnimation();
	PreviewFrame = Clip ? FMath::Clamp(Frame, 0.0, static_cast<double>(Clip->NumFrames)) : 0.0;
	if (Clip)
	{
		ApplyPreviewPose(*Clip, PreviewFrame);
	}
}

void FCharacterEditor::LoadAnimationPreview(double Frame, bool bPlay)
{
	if (UsedPose.IsValid())
	{
		RefreshUsedPose();
		if (UsedPose.IsValid()) return;
	}
	const FAnimationAuthoringClip* Clip = GetActiveAnimation();
	bPlayingAnimation = false;
	PreviewFrame = Clip ? FMath::Clamp(Frame, 0.0, static_cast<double>(Clip->NumFrames)) : 0.0;
	if (!Clip)
	{
		Viewport->ShowReferencePose();
		return;
	}
	bPlayingAnimation = ApplyPreviewPose(*Clip, PreviewFrame) && bPlay;
}

bool FCharacterEditor::ApplyPreviewPose(const FAnimationAuthoringClip& Clip, double Frame)
{
	if (!Viewport || !Viewport->GetMesh())
	{
		return false;
	}
	FString Error;
	if (!PreviewRig)
	{
		TArray<FAnimationAuthoringBone> Bones;
		FCharacterAssetEditorService::GetAuthoringBones(*Source, Bones);
		auto Rig = MakeUnique<FAnimationAuthoringRig>();
		if (!FAnimationAuthoring::CompileRig(Bones, *Rig, Error))
		{
			Status = FText::FromString(Error);
			return false;
		}
		PreviewRig = MoveTemp(Rig);
	}
	if (!FAnimationAuthoring::Evaluate(*PreviewRig, &Clip, Frame, PreviewLocalPose, PreviewComponentPose, Error))
	{
		Status = FText::FromString(Error);
		return false;
	}
	Viewport->ShowPose(*PreviewRig, PreviewLocalPose);
	return true;
}

bool FCharacterEditor::CommitAnimation(const FAnimationAuthoringClip& Clip, const FGuid& Revision, const FText& Description)
{
	FAnimationAuthoringClip* Current = Source->Data.Animations.FindByPredicate(
		[this](const FAnimationAuthoringClip& Entry) { return Entry.Id == ActiveAnimation; });
	if (Revision != AnimationRevision || !Current || Current->bLocked || Clip.Id != Current->Id)
	{
		return false;
	}
	FString Error;
	TArray<FAnimationAuthoringBone> Bones;
	FCharacterAssetEditorService::GetAuthoringBones(*Source, Bones);
	if (!FAnimationAuthoring::Validate(Bones, TArray<FAnimationAuthoringClip>{Clip}, Error))
	{
		Status = FText::FromString(Error);
		return false;
	}
	// These fields affect publication, markers or subsequent playback, not the currently sampled frame.
	FAnimationAuthoringClip PreviousMotion = *Current;
	PreviousMotion.bLoop = Clip.bLoop;
	PreviousMotion.bRootMotion = Clip.bRootMotion;
	PreviousMotion.bIncludeInBuild = Clip.bIncludeInBuild;
	PreviousMotion.bLocked = Clip.bLocked;
	PreviousMotion.bUsePlaybackRange = Clip.bUsePlaybackRange;
	PreviousMotion.PlaybackStartFrame = Clip.PlaybackStartFrame;
	PreviousMotion.PlaybackEndFrame = Clip.PlaybackEndFrame;
	PreviousMotion.Markers = Clip.Markers;
	const bool bPoseChanged = !FAnimationAuthoringClip::StaticStruct()->CompareScriptStruct(&PreviousMotion, &Clip, 0);
	const bool bNameChanged = Current->Name != Clip.Name;
	const double Frame = GetAnimationFrame();
	const auto WriteClip = [](const FAnimationAuthoringClip& Value)
	{
		return [Value](UCharacterAsset& Asset)
		{
			if (FAnimationAuthoringClip* Entry = Asset.Data.Animations.FindByPredicate(
				[&Value](const FAnimationAuthoringClip& Candidate) { return Candidate.Id == Value.Id; }))
			{
				*Entry = Value;
			}
		};
	};
	CommitObjectEdit(Description, WriteClip(Clip), WriteClip(*Current));
	AnimationRevision = FGuid::NewGuid();
	if (bPoseChanged) LoadAnimationPreview(Frame, false);
	if (bNameChanged && Outliner) Outliner->Refresh(*Source);
	if (TimelinePanel) TimelinePanel->RefreshTracks();
	RefreshBuildReferences();
	if (!bApplyingAnimationDetails) RefreshSelectionDetails();
	return true;
}

TSharedRef<SWidget> FCharacterEditor::MakeTimelinePanel()
{
	FAssetAnimationTimelineBindings Bindings;
	Bindings.ReadClip = [this] { return GetActiveAnimation(); };
	Bindings.ReadBones = [this](TArray<FAnimationAuthoringBone>& Bones)
	{
		if (GetActiveAnimation())
		{
			FCharacterAssetEditorService::GetAuthoringBones(*Source, Bones);
		}
	};
	Bindings.ReadBone = [this] { const FCharacterSourceBone* Bone = GetSelectedBone(); return Bone ? Bone->Id : FGuid(); };
	Bindings.ReadFrame = [this] { return GetAnimationFrame(); };
	Bindings.ReadLayer = [this] { return AnimationLayer; };
	Bindings.ReadRevision = [this] { return AnimationRevision; };
	Bindings.SelectBone = [this](FGuid Id, double Frame, FGuid Layer)
	{
		if (!GetActiveAnimation())
		{
			return;
		}
		if (const FCharacterSourceBone* Bone = Source->Data.Bones.FindByPredicate([Id](const FCharacterSourceBone& Entry) { return Entry.Id == Id; }))
		{
			SelectedBone = Bone->Name;
		}
		AnimationLayer = Layer;
		ScrubAnimation(Frame);
		if (bEditingAnimationKey)
		{
			bEditingAnimationKey = false;
			RefreshSelectionDetails();
		}
	};
	Bindings.SelectLayer = [this](FGuid Layer)
	{
		AnimationLayer = Layer;
		if (bEditingAnimationKey) RefreshSelectionDetails();
	};
	Bindings.Scrub = [this](double Frame)
	{
		ScrubAnimation(Frame);
		if (bEditingAnimationKey)
		{
			bEditingAnimationKey = false;
			RefreshSelectionDetails();
		}
	};
	Bindings.IsPlaying = [this] { return bPlayingAnimation; };
	const auto CanControlPlayback = [this]
	{
		return GEditor && !GEditor->PlayWorld && GetActiveAnimation() && Viewport && Viewport->GetMesh();
	};
	Bindings.CanControlPlayback = CanControlPlayback;
	Bindings.TogglePlayback = [this, CanControlPlayback]
	{
		if (CanControlPlayback())
		{
			if (bEditingAnimationKey)
			{
				bEditingAnimationKey = false;
				RefreshSelectionDetails();
			}
			if (bPlayingAnimation)
			{
				bPlayingAnimation = false;
			}
			else
			{
				if (const FAnimationAuthoringClip* Clip = GetActiveAnimation())
				{
					LoadAnimationPreview(FAnimationAuthoring::GetPlaybackStartFrame(*Clip, PreviewFrame), true);
				}
			}
		}
	};
	Bindings.ReadPlaybackRate = [this] { return PlaybackRate; };
	Bindings.SetPlaybackRate = [this](float Rate) { PlaybackRate = Rate; };
	Bindings.CanEditClip = [this] { return GetActiveAnimation() && !GetActiveAnimation()->bLocked && GEditor && !GEditor->PlayWorld; };
	Bindings.CanEditTrack = [this]
	{
		const FCharacterSourceBone* Bone = GetSelectedBone();
		const FAnimationAuthoringClip* Clip = GetActiveAnimation();
		return Bone && !Bone->bLocked && Clip && !Clip->bLocked && GEditor && !GEditor->PlayWorld;
	};
	Bindings.CanSetKey = Bindings.CanEditTrack;
	Bindings.CanRemoveKey = Bindings.CanEditTrack;
	Bindings.EditPose = [this] { OpenAnimationKeyDetails(); };
	Bindings.SetKey = [this] { EditAnimationKey(false); };
	Bindings.RemoveKey = [this] { EditAnimationKey(true); };
	Bindings.CommitClip = [this](const FAnimationAuthoringClip& Clip, const FGuid& Revision, const FText& Description)
	{
		return CommitAnimation(Clip, Revision, Description);
	};
	Bindings.ReportError = [this](const FString& Error) { Status = FText::FromString(Error); };
	SAssignNew(TimelinePanel, SAssetAnimationTimelinePanel).Bindings(MoveTemp(Bindings));
	return TimelinePanel.ToSharedRef();
}

TSharedRef<SWidget> FCharacterEditor::MakeDetails()
{
	auto Details = SAssetAuthoringDetailsPanel::CreateDetailsView();
	const TSharedRef<FAssetBuildReferenceStatus> BuildStatus = MakeShared<FAssetBuildReferenceStatus>();
	BuildReferenceStatus = BuildStatus;
	Details->RegisterInstancedCustomPropertyLayout(UCharacterAsset::StaticClass(),
		FOnGetDetailCustomizationInstance::CreateLambda([BuildStatus] { return MakeShared<FCharacterAssetDetailsCustomization>(BuildStatus); }));
	AssetDetails = Details;
	Details->SetObject(Source);
	Details->OnFinishedChangingProperties().AddSPLambda(this, [this](const FPropertyChangedEvent& Event)
	{
		if (Event.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UCharacterAsset, MaterialOverrides))
		{
			Refresh();
		}
		else
		{
			RefreshBuildReferences();
		}
	});
	return SNew(SAssetAuthoringDetailsPanel).Body(Details);
}

FText FCharacterEditor::GetSelectionHeading() const
{
	if (const FAssetSourceTexture* Image = GetSelectedImage())
	{
		return FText::FromName(Image->Name);
	}
	if (Source && Source->Data.Materials.IsValidIndex(SelectedMaterialIndex))
	{
		const FName Name = Source->Data.Materials[SelectedMaterialIndex].Name;
		return Name.IsNone() ? LOCTEXT("SelectedMaterial", "Material") : FText::FromName(Name);
	}
	if (SelectedAttachment.IsValid())
	{
		const FName Name = ReadRigAttachmentName();
		if (!Name.IsNone())
		{
			return FText::FromName(Name);
		}
		switch (SelectedAttachmentKind)
		{
		case ECharacterOutlinerAttachment::Socket: return LOCTEXT("SelectedSocket", "Socket");
		case ECharacterOutlinerAttachment::IK: return LOCTEXT("SelectedIK", "IK Goal");
		case ECharacterOutlinerAttachment::Collision: return LOCTEXT("SelectedCollision", "Collision");
		case ECharacterOutlinerAttachment::Pose: return LOCTEXT("SelectedPose", "Pose");
		default: break;
		}
	}
	if (!SelectedMeshPartName.IsNone())
	{
		return FText::Format(LOCTEXT("SelectedMeshPart", "Mesh · {0} · {1} triangles"),
			FText::FromName(SelectedMeshPartName), FText::AsNumber(SelectedMeshFaces));
	}
	if (const FAnimationAuthoringClip* Clip = GetActiveAnimation())
	{
		if (bEditingAnimationKey && !SelectedBone.IsNone())
		{
			return FText::Format(LOCTEXT("SelectedKey", "Key · {0} · Frame {1}"), FText::FromName(SelectedBone),
				FText::AsNumber(FMath::RoundToInt(GetAnimationFrame())));
		}
		return FText::Format(LOCTEXT("SelectedAnimation", "Animation · {0}"), FText::FromName(Clip->Name));
	}
	if (const FCharacterSourceBone* Bone = GetSelectedBone())
	{
		return FText::Format(LOCTEXT("SelectedBone", "Bone · {0}"), FText::FromName(Bone->Name));
	}
	return LOCTEXT("SelectOutlinerObject", "Select an object in the Outliner to view its details.");
}

TSharedRef<SWidget> FCharacterEditor::MakeSelectionDetails()
{
	FDetailsViewArgs Options;
	Options.bHideSelectionTip = true;
	Options.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	const FStructureDetailsViewArgs StructureOptions;
	SelectionDetails = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor")
		.CreateStructureDetailView(Options, StructureOptions, TSharedPtr<FStructOnScope>());
	SAssetAuthoringDetailsPanel::RegisterIdentityType(*SelectionDetails->GetDetailsView());
	AssetTransformDetails::Register(*SelectionDetails->GetDetailsView(), [this]
	{
		if (const TOptional<FAssetViewportTransform> Target = ReadViewportTransform())
		{
			return Target->Parent;
		}
		if (const FCharacterSourceBone* Bone = GetSelectedBone(); Viewport && Bone && ReferencePose.IsValidIndex(Bone->Parent))
		{
			return Viewport->GetPreviewBoneTransform(Source->Data.Bones[Bone->Parent].Name, ReferencePose[Bone->Parent]);
		}
		return FTransform::Identity;
	});
	RegisterObjectReferencePicker(*SelectionDetails->GetDetailsView());
	Viewport->GetSocketModels().RegisterDetails(*SelectionDetails->GetDetailsView(), FVoxelAssetSocket::StaticStruct(),
		TAttribute<FGuid>::CreateLambda([this]
	{
		return SelectedAttachmentKind == ECharacterOutlinerAttachment::Socket && RigAttachmentDetailsData.IsValid() ? SelectedAttachment : FGuid();
	}), TAttribute<bool>::CreateLambda([this]
	{
		return GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor &&
			SelectedAttachmentKind == ECharacterOutlinerAttachment::Socket && RigAttachmentDetailsData.IsValid() &&
			!IsRigAttachmentLocked(SelectedAttachmentKind, SelectedAttachment);
	}), [this]() -> TConstArrayView<FCharacterSourceBone>
	{
		return Source->Data.Bones;
	});
	SelectionDetails->GetDetailsView()->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly::CreateSPLambda(this, [this](const FPropertyAndParent& Entry)
	{
		if (SAssetAuthoringDetailsPanel::IsGuidProperty(Entry.Property))
		{
			return false;
		}
		if (SAssetAuthoringDetailsPanel::IsIdentityProperty(Entry) ||
			(Entry.Property.GetOwnerStruct() == FAnimationAuthoringKey::StaticStruct() &&
				Entry.Property.GetFName() == GET_MEMBER_NAME_CHECKED(FAnimationAuthoringKey, Frame)))
		{
			return true;
		}
		if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
		{
			return true;
		}
		if (SelectedAttachment.IsValid())
		{
			return IsRigAttachmentLocked(SelectedAttachmentKind, SelectedAttachment);
		}
		if (ObjectDetailsData)
		{
			return !CanEditObjectDetails();
		}
		const FAnimationAuthoringClip* Clip = GetActiveAnimation();
		const FCharacterSourceBone* Bone = GetSelectedBone();
		return !Clip || Clip->bLocked || (bEditingAnimationKey && (!Bone || Bone->bLocked));
	}));
	SelectionDetails->GetDetailsView()->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateSPLambda(this, [this](const FPropertyAndParent& Entry)
	{
		const FName Name = Entry.Property.GetFName();
		const bool bTopLevel = Entry.ParentProperties.IsEmpty();
		return Name != TEXT("bLocked") && Name != TEXT("bVisible") &&
			(!bTopLevel || (Name != TEXT("Name") && Name != TEXT("Goal"))) &&
			(!SelectedAttachment.IsValid() || Name != TEXT("Part"));
	}));
	SelectionDetails->GetOnFinishedChangingPropertiesDelegate().AddSPLambda(this, [this](const FPropertyChangedEvent&)
	{
		if (SelectedAttachment.IsValid())
		{
			ApplyRigAttachmentDetails();
		}
		else if (ObjectDetailsData)
		{
			ApplyObjectDetails();
		}
		else
		{
			OnAnimationDetailsEdited();
		}
	});
	RefreshSelectionDetails();
	SAssignNew(ImagePreview, SAssetSourceImagePreview).ShowDescription(false);
	TSharedRef<SAssetAuthoringDetailsPanel> Panel = SNew(SAssetAuthoringDetailsPanel)
		.Heading(this, &FCharacterEditor::GetSelectionHeading)
		.HeadingInfo(ImagePreview.ToSharedRef(), &SAssetSourceImagePreview::GetDescription)
		.Preview(ImagePreview)
		.Body(SNew(SBox).Visibility_Lambda([this]
		{
			return (ObjectDetailsData.IsValid() || RigAttachmentDetailsData.IsValid() || AnimationDetailsData.IsValid())
				? EVisibility::Visible : EVisibility::Collapsed;
		})
		[
			SelectionDetails->GetWidget().ToSharedRef()
		]);
	SelectionDetailsPanel = Panel;
	RefreshImagePreview();
	return Panel;
}

void FCharacterEditor::OnAnimationDetailsEdited()
{
	const FAnimationAuthoringClip* Current = GetActiveAnimation();
	if (!AnimationDetailsData || !Current) return;

	const TGuardValue<bool> Guard(bApplyingAnimationDetails, true);
	bool bCommitted = false;
	const bool bClipProperties = AnimationDetailsData->GetStruct() == FCharacterClipDetails::StaticStruct();
	if (bClipProperties)
	{
		bCommitted = ApplyClipDetails();
	}
	else if (const FCharacterSourceBone* Bone = GetSelectedBone())
	{
		const auto& Key = *reinterpret_cast<const FAnimationAuthoringKey*>(AnimationDetailsData->GetStructMemory());
		FAnimationAuthoringClip Clip = *Current;
		FString Error;
		const bool bSet = AnimationLayer.IsValid() ? FAnimationAuthoring::SetLayerKey(Clip, AnimationLayer, Bone->Id, Key, Error)
			: FAnimationAuthoring::SetKey(Clip, Bone->Id, Key, Error);
		if (bSet) bCommitted = CommitAnimation(Clip, AnimationRevision, LOCTEXT("EditKeyProperties", "Edit Animation Key"));
		else Status = FText::FromString(Error);
	}
	if (!bCommitted || bClipProperties)
	{
		AsyncTask(ENamedThreads::GameThread, [Weak = TWeakPtr<FCharacterEditor>(SharedThis(this))]
		{
			if (const TSharedPtr<FCharacterEditor> Editor = Weak.Pin()) Editor->RefreshSelectionDetails();
		});
	}
}

void FCharacterEditor::RefreshSelectionDetails()
{
	if (Viewport) Viewport->GetTransformClient().Invalidate();
	if (!SelectionDetails) return;
	const bool bHadStructure = AnimationDetailsData.IsValid() || RigAttachmentDetailsData.IsValid() || ObjectDetailsData.IsValid();
	ObjectDetailsData.Reset();
	RigAttachmentDetailsData = ReadRigAttachmentDetails();
	if (RigAttachmentDetailsData)
	{
		AnimationDetailsData.Reset();
		SelectionDetails->SetStructureData(RigAttachmentDetailsData);
		return;
	}
	FAnimationAuthoringKey Key;
	if (bEditingAnimationKey && ReadAnimationKey(Key))
	{
		AnimationDetailsData = MakeShared<FStructOnScope>(FAnimationAuthoringKey::StaticStruct());
		FAnimationAuthoringKey::StaticStruct()->CopyScriptStruct(AnimationDetailsData->GetStructMemory(), &Key);
	}
	else
	{
		bEditingAnimationKey = false;
		AnimationDetailsData.Reset();
		ObjectDetailsData = ReadObjectDetails();
		if (!ObjectDetailsData) AnimationDetailsData = ReadClipDetails();
	}
	if (AnimationDetailsData || ObjectDetailsData || bHadStructure)
	{
		SelectionDetails->SetStructureData(AnimationDetailsData ? AnimationDetailsData : ObjectDetailsData);
	}
}

const FAssetSourceTexture* FCharacterEditor::GetSelectedImage() const
{
	if (!Source)
	{
		return nullptr;
	}
	if (bSelectedImageIsReference)
	{
		return Source->ReferenceImages.IsValidIndex(SelectedImageIndex) ? &Source->ReferenceImages[SelectedImageIndex] : nullptr;
	}
	return Source->Data.Textures.IsValidIndex(SelectedImageIndex) ? &Source->Data.Textures[SelectedImageIndex] : nullptr;
}

void FCharacterEditor::SelectImage(bool bReferenceImage, int32 Index)
{
	if (bSelectedImageIsReference == bReferenceImage && SelectedImageIndex == Index)
	{
		return;
	}
	bSelectedImageIsReference = bReferenceImage;
	SelectedImageIndex = Index;
	RefreshSelectionDetails();
	RefreshImagePreview();
	if (GetSelectedImage())
	{
		GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Details));
	}
}

void FCharacterEditor::SelectMaterial(int32 Index)
{
	if (SelectedMaterialIndex == Index)
	{
		return;
	}
	SelectedMaterialIndex = Index;
	const bool bSelected = Source && Source->Data.Materials.IsValidIndex(Index);
	RefreshSelectionDetails();
	RefreshImagePreview();
	if (bSelected)
	{
		GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Details));
	}
}

void FCharacterEditor::RefreshImagePreview()
{
	const TSharedPtr<SAssetAuthoringDetailsPanel> Panel = SelectionDetailsPanel.Pin();
	if (!Panel || !ImagePreview)
	{
		return;
	}
	const FAssetSourceTexture* Image = GetSelectedImage();
	if (Image && bSelectedImageIsReference && !Image->bVisible)
	{
		ImagePreview->SetImage(nullptr);
		Panel->SetPreviewVisible(false);
		return;
	}
	const bool bMaterial = !Image && Source && Source->Data.Materials.IsValidIndex(SelectedMaterialIndex);
	if (bMaterial)
	{
		const FCharacterSourceMaterial& Material = Source->Data.Materials[SelectedMaterialIndex];
		Image = Source->Data.Textures.IsValidIndex(Material.BaseColorTexture)
			? &Source->Data.Textures[Material.BaseColorTexture] : nullptr;
		const auto* Override = Source->MaterialOverrides.Find(Material.Name);
		ImagePreview->SetImage(Image, Material.BaseColor, (Override ? *Override : Material.SharedMaterial).ToSoftObjectPath());
	}
	else
	{
		ImagePreview->SetImage(Image);
	}
	Panel->SetPreviewVisible(Image || bMaterial);
}

void FCharacterEditor::SelectRigAttachment(ECharacterOutlinerAttachment Kind, FGuid Id)
{
	if (!Id.IsValid())
	{
		Kind = ECharacterOutlinerAttachment::None;
	}
	if (Kind == SelectedAttachmentKind && Id == SelectedAttachment)
	{
		return;
	}
	if (Id.IsValid())
	{
		SelectMeshPart(FGuid());
	}
	SelectedAttachmentKind = Kind;
	SelectedAttachment = Id;
	bEditingAnimationKey = false;
	RefreshSelectionDetails();
	if (Id.IsValid())
	{
		GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Details));
	}
}

void FCharacterEditor::RefreshUsedPose()
{
	if (!Viewport || !UsedPose.IsValid())
	{
		return;
	}
	const FVoxelAssetPose* Pose = Source->Data.Poses.FindByPredicate([this](const FVoxelAssetPose& Entry) { return Entry.Id == UsedPose; });
	if (!Pose)
	{
		UsedPose.Invalidate();
		Viewport->ShowReferencePose();
		return;
	}
	bPlayingAnimation = false;
	ApplyPreviewPose(AssetPoseImport::MakePreviewClip(*Pose), 0.0);
}

void FCharacterEditor::ToggleUsedPose(FGuid Id)
{
	if (UsedPose == Id)
	{
		UsedPose.Invalidate();
		ActiveAnimation.Invalidate();
		PreviewFrame = 0.0;
		bPlayingAnimation = false;
		Viewport->ShowReferencePose();
	}
	else
	{
		UsedPose = Id;
		RefreshUsedPose();
	}
}

void FCharacterEditor::ImportPoseFromAnimation(FGuid Id)
{
	const FVoxelAssetPose* Existing = Source->Data.Poses.FindByPredicate([Id](const FVoxelAssetPose& Pose) { return Pose.Id == Id; });
	if (!Existing)
	{
		return;
	}
	TArray<FAnimationAuthoringBone> Bones;
	FCharacterAssetEditorService::GetAuthoringBones(*Source, Bones);
	const TWeakPtr<FCharacterEditor> Weak = SharedThis(this);
	const double PreviousFrame = PreviewFrame;
	const bool bWasPlaying = bPlayingAnimation;
	const FGuid BuildId = Source->LastBuild.Id;
	AssetPoseImport::OpenFramePicker(PoseFramePicker, *Source, Source->LastBuild, Source->Id, MoveTemp(Bones), *Existing,
		[Weak](const FVoxelAssetPose& Sample)
		{
			if (const TSharedPtr<FCharacterEditor> Editor = Weak.Pin())
			{
				Editor->bPlayingAnimation = false;
				Editor->ApplyPreviewPose(AssetPoseImport::MakePreviewClip(Sample), 0.0);
			}
		},
		[Weak, PreviousFrame, bWasPlaying]
		{
			if (const TSharedPtr<FCharacterEditor> Editor = Weak.Pin())
			{
				Editor->LoadAnimationPreview(PreviousFrame, bWasPlaying);
			}
		},
		[Weak, Id, BuildId, Original = *Existing](FVoxelAssetPose Sample)
		{
			const TSharedPtr<FCharacterEditor> Editor = Weak.Pin();
			if (!Editor || Editor->Source->LastBuild.Id != BuildId)
			{
				return false;
			}
			FVoxelAssetPose* Target = Editor->Source->Data.Poses.FindByPredicate([Id](const FVoxelAssetPose& Pose) { return Pose.Id == Id; });
			if (!Target || !FVoxelAssetPose::StaticStruct()->CompareScriptStruct(Target, &Original, 0))
			{
				return false;
			}
			const FScopedTransaction Transaction(LOCTEXT("ImportPose", "Import Pose from UE Animation"));
			Editor->Source->Modify();
			Target->Tracks = MoveTemp(Sample.Tracks);
			Editor->Source->MarkPackageDirty();
			Editor->RefreshSourcePanels();
			Editor->RefreshUsedPose();
			return true;
		});
}

FText FCharacterEditor::GetViewportSummary() const
{
	return FText::Format(LOCTEXT("ViewportSummary", "{0} selected | {1} | Source\n{2} triangles · {3} vertices · {4} material sections · {5} bones"),
		FText::AsNumber(SelectedMeshPart.IsValid() || !SelectedBone.IsNone() ? 1 : 0),
		UsedPose.IsValid() ? LOCTEXT("PreviewPose", "Pose Preview") :
			GetActiveAnimation() ? LOCTEXT("PreviewAnimation", "Animation Preview") : LOCTEXT("PreviewReference", "Reference Pose"),
		FText::AsNumber(Source->Data.Faces.Num()), FText::AsNumber(Source->Data.Vertices.Num()),
		FText::AsNumber(Source->Data.Materials.Num()), FText::AsNumber(Source->Data.Bones.Num()));
}

TSharedRef<SWidget> FCharacterEditor::MakeModeMenu()
{
	return AssetAuthoringToolbar::MakeToolModeMenu(GetToolkitCommands(), LOCTEXT("CharacterTools", "Character Tools"),
		[this](FMenuBuilder& Menu, const FSlateIcon& NoIcon)
		{
			for (ECharacterAuthoringMode Mode : {ECharacterAuthoringMode::Select, ECharacterAuthoringMode::Weights})
			{
				Menu.AddMenuEntry(CharacterModeLabel(Mode), FText(), NoIcon,
					FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::SetAuthoringMode, Mode),
						FCanExecuteAction::CreateLambda([this] { return !GetActiveAnimation(); }),
						FIsActionChecked::CreateLambda([this, Mode] { return AuthoringMode == Mode; })),
					NAME_None, EUserInterfaceActionType::RadioButton);
			}
		});
}

TSharedRef<SWidget> FCharacterEditor::MakeModeTools()
{
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(6)
		[SNew(STextBlock).Visibility_Lambda([this]
		{
			return ObjectDetailsData.IsValid() ? EVisibility::Collapsed : EVisibility::Visible;
		}).Text_Lambda([this]
		{
			if (!SelectedMeshPartName.IsNone())
			{
				return FText::Format(LOCTEXT("SelectedMeshPart", "{0} · {1} triangles"),
					FText::FromName(SelectedMeshPartName), FText::AsNumber(SelectedMeshFaces));
			}
			return SelectedBone.IsNone() ? GetAuthoringModeLabel() : FText::FromName(SelectedBone);
		})]
		+ SVerticalBox::Slot().AutoHeight().Padding(6, 2)
		[
			SNew(SVerticalBox)
			.Visibility_Lambda([this] { return AuthoringMode == ECharacterAuthoringMode::Weights ? EVisibility::Visible : EVisibility::Collapsed; })
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
			[SNew(SNumericEntryBox<float>).Label()[SNew(STextBlock).Text(LOCTEXT("BrushRadius", "Radius (cm)"))]
				.MinValue(0.1f).MaxValue(100.f).Value_Lambda([this] { return TOptional<float>(WeightRadius); })
				.OnValueChanged_Lambda([this](float Value) { WeightRadius = Value; })]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
			[SNew(SNumericEntryBox<float>).Label()[SNew(STextBlock).Text(LOCTEXT("BrushStrength", "Strength"))]
				.MinValue(0.01f).MaxValue(1.f).Value_Lambda([this] { return TOptional<float>(WeightStrength); })
				.OnValueChanged_Lambda([this](float Value) { WeightStrength = Value; })]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 2)
			[SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("PaintModifier", "Select a bone and paint on the mesh. Hold Ctrl to erase."))]
			+ SVerticalBox::Slot().AutoHeight()
			[SNew(SButton).Text(LOCTEXT("AutoBindUnweighted", "Auto Bind Unweighted Vertices")).IsEnabled_Lambda([this] { return !Source->Data.Bones.IsEmpty(); })
				.OnClicked_Lambda([this] { AutoBindUnweightedVertices(); return FReply::Handled(); })]
		];
}

void FCharacterEditor::ExtendToolbar(FToolBarBuilder& Builder)
{
	using namespace AssetAuthoringToolbar;
	const auto Action = [this](void (FCharacterEditor::*Execute)())
	{
		return FUIAction(FExecuteAction::CreateSP(this, Execute));
	};
	AssetAuthoringToolbar::Build(Builder, [this, &Action](FToolBarBuilder& SectionBuilder, ESection Section)
	{
		switch (Section)
		{
		case ESection::Tools:
		{
			const FUIAction EditReferencePose(FExecuteAction(), FCanExecuteAction::CreateLambda([this] { return !GetActiveAnimation(); }));
			AddToolModeMenu(SectionBuilder, EditReferencePose, FOnGetContent::CreateSP(this, &FCharacterEditor::MakeModeMenu),
				TAttribute<FText>::CreateSP(this, &FCharacterEditor::GetAuthoringModeLabel),
				TAttribute<FSlateIcon>::CreateLambda([this]
				{
					const FName Style = FAppStyle::GetAppStyleSetName();
					return AuthoringMode == ECharacterAuthoringMode::Weights ? FSlateIcon(Style, "FoliageEditMode.SetPaint") :
						FSlateIcon(Style, "EditorViewport.SelectMode");
				}));
			AddToolSettingsMenu(SectionBuilder, FCanExecuteAction::CreateLambda([this]
			{
				return !GetActiveAnimation() && AuthoringMode == ECharacterAuthoringMode::Weights;
			}), FOnGetContent::CreateSP(this, &FCharacterEditor::MakeModeTools));
			SectionBuilder.AddToolBarButton(Action(&FCharacterEditor::OpenGeometryTools), NAME_None, LOCTEXT("Geometry", "Geometry & LOD"),
				LOCTEXT("GeometryTip", "Inspect source geometry and configure skeletal mesh LODs."), Icon(TEXT("VoxelAsset.Geometry")));
			break;
		}
		case ESection::Transfer:
			SectionBuilder.AddComboButton(FUIAction(), FOnGetContent::CreateSP(this, &FCharacterEditor::MakeTransferMenu),
				LOCTEXT("Transfer", "Transfer"), LOCTEXT("TransferTip", "Import or export models, animations and images."), Icon(TEXT("VoxelAsset.Import")));
			break;
		case ESection::Preview:
			AddCaptureMenu(SectionBuilder,
				FOnGetContent::CreateSPLambda(this, [this]
				{
					return Viewport->MakeCaptureMenu([Weak = TWeakPtr<FCharacterEditor>(SharedThis(this))](const FText& Report)
					{
						if (const TSharedPtr<FCharacterEditor> Owner = Weak.Pin()) Owner->Status = Report;
					});
				}));
			break;
		case ESection::Build:
			SectionBuilder.AddToolBarButton(Action(&FCharacterEditor::Validate), NAME_None, LOCTEXT("Validate", "Validate"),
				LOCTEXT("ValidateTip", "Validate the current source data."), Icon(TEXT("VoxelAsset.Validate")));
			if (!Source->IsA<UCharacterTemplate>())
			{
				SectionBuilder.AddToolBarButton(Action(&FCharacterEditor::Build), NAME_None, LOCTEXT("BuildAsset", "Build"),
					LOCTEXT("BuildTip", "Build UE skeletal assets from the current source."), Icon(TEXT("VoxelAsset.Build")));
				AddCleanupButton(SectionBuilder, Action(&FCharacterEditor::CleanUpBuildOutputs));
			}
			break;
		}
	});
}

TSharedRef<SWidget> FCharacterEditor::MakeTransferMenu()
{
	FMenuBuilder Menu(true, GetToolkitCommands());
	const FCanExecuteAction CanImport = FCanExecuteAction::CreateLambda([] { return GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor; });
	AssetAuthoringTransfer::BeginImport(Menu);
	Menu.AddMenuEntry(LOCTEXT("ImportCharacterPackage", "Import Package…"),
		LOCTEXT("ImportCharacterPackageTip", "Open an editable Character Asset source package."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::TransferSourcePackage, true), CanImport));
	Menu.AddMenuEntry(LOCTEXT("ImportModel", "Import Model…"), LOCTEXT("ImportModelFormats", "Select a GLB, glTF, FBX, or OBJ model."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::OpenSourceImport, false), CanImport));
	Menu.AddMenuEntry(LOCTEXT("ImportAnimationFile", "Import Animation…"), LOCTEXT("ImportAnimationFormat", "Select an FBX animation."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::OpenSourceImport, true), CanImport));
	Menu.AddMenuEntry(LOCTEXT("ImportImageCategory", "Import Image…"), LOCTEXT("ImportImageFormats", "Import a PNG or JPEG reference image."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::AddReferenceImage), CanImport));
	Menu.AddMenuEntry(LOCTEXT("ReimportModel", "Reimport Model"), FText::GetEmpty(), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSPLambda(this, [this] { Import(Source->SourceFile); }),
			FCanExecuteAction::CreateSPLambda(this, [this, CanImport] { return CanImport.Execute() && !Source->SourceFile.IsEmpty(); })));
	Menu.EndSection();

	AssetAuthoringTransfer::BeginExport(Menu);
	Menu.AddMenuEntry(LOCTEXT("ExportCharacterPackage", "Export Whole Asset…"),
		LOCTEXT("ExportCharacterPackageTip", "Save the editable source, animations, and images as a Character Asset package."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::TransferSourcePackage, false)));
	Menu.AddMenuEntry(LOCTEXT("ExportBuiltMesh", "Export Built Mesh…"),
		LOCTEXT("ExportBuiltMeshTip", "Export the skeletal mesh from the last saved build as FBX."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::ExportBuiltProduct, false),
			FCanExecuteAction::CreateSP(this, &FCharacterEditor::CanExportBuiltProduct, false)));
	Menu.AddMenuEntry(LOCTEXT("ExportBuiltAnimation", "Export Selected Built Animation…"),
		LOCTEXT("ExportBuiltAnimationTip", "Select an animation with a saved build product to export it as FBX."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::ExportBuiltProduct, true),
			FCanExecuteAction::CreateSP(this, &FCharacterEditor::CanExportBuiltProduct, true)));
	Menu.AddMenuEntry(LOCTEXT("ExportSelectedImage", "Export Selected Image…"),
		LOCTEXT("ExportSelectedImageTip", "Export the selected non-HDR source texture or reference image as PNG."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::ExportSelectedImage),
			FCanExecuteAction::CreateSP(this, &FCharacterEditor::CanExportSelectedImage)));
	Menu.EndSection();
	return Menu.MakeWidget();
}

void FCharacterEditor::OpenGeometryTools()
{
	const TWeakPtr<FCharacterEditor> Editor = SharedThis(this);
	const auto ApplyLOD = TDelegate<void(const FAssetMeshLODSettings&)>::CreateLambda([Editor](const FAssetMeshLODSettings& LOD)
	{
		if (const TSharedPtr<FCharacterEditor> Owner = Editor.Pin())
		{
			const FAssetMeshLODSettings Previous = Owner->Source->LOD;
			Owner->CommitObjectEdit(LOCTEXT("EditCharacterLOD", "Edit Character LOD Settings"),
				[LOD](UCharacterAsset& Asset) { Asset.LOD = LOD; },
				[Previous](UCharacterAsset& Asset) { Asset.LOD = Previous; });
			Owner->RefreshBuildReferences();
		}
	});
	SAssetAuthoringGeometryPanel::Open(MakeCharacterGeometryTools(*Source, ApplyLOD),
		FSlateApplication::Get().FindWidgetWindow(Viewport.ToSharedRef()));
}

void FCharacterEditor::Validate()
{
	FString Error;
	const bool bValid = FCharacterAssetEditorService::ValidateAuthoringData(*Source, Error);
	Status = bValid ? LOCTEXT("ValidationPassed", "Character source validation passed.") : FText::FromString(Error);
	GetTabManager()->TryInvokeTab(FTabId(CharacterTabs.Log));
}

TSharedRef<SDockTab> FCharacterEditor::SpawnTab(FName Tab)
{
	if (Tab == CharacterTabs.Viewport)
	{
		return SNew(SDockTab)[AssetAuthoringPreviewScene::MakeViewportPanel(Viewport.ToSharedRef(),
			TAttribute<FText>::CreateSP(this, &FCharacterEditor::GetViewportSummary))];
	}
	if (Tab == CharacterTabs.World) return SNew(SDockTab)[Viewport->MakeWorldSettings()];
	if (Tab == CharacterTabs.Details) return SNew(SDockTab)[MakeSelectionDetails()];
	if (Tab == CharacterTabs.Log)
	{
		return SNew(SDockTab)[SNew(SMultiLineEditableTextBox).IsReadOnly(true).AutoWrapText(true)
			.Text_Lambda([this] { return Status; })];
	}
	if (Tab == CharacterTabs.Asset)
	{
		return SNew(SDockTab)[MakeDetails()];
	}
	if (Tab == CharacterTabs.AI)
	{
		if (!GenerationPanel)
		{
			const TWeakPtr<FCharacterEditor> WeakEditor = SharedThis(this);
			SAssignNew(GenerationPanel, SCharacterGenerationPanel)
				.SourceAsset(Source)
				.CanGenerate([WeakEditor]
				{
					const TSharedPtr<FCharacterEditor> Editor = WeakEditor.Pin();
					return Editor && Editor->CanGenerateModel();
				})
				.PreviewModel([WeakEditor](const FString& Filename, const FCharacterGenerationSettings& Settings, FString& OutError)
				{
					if (const TSharedPtr<FCharacterEditor> Editor = WeakEditor.Pin())
					{
						return Editor->PreviewGeneratedModel(Filename, Settings, OutError);
					}
					OutError = LOCTEXT("GenerationEditorClosed", "The Character Editor is closed.").ToString();
					return false;
				})
				.ApplyModel([WeakEditor](FString& OutError)
				{
					if (const TSharedPtr<FCharacterEditor> Editor = WeakEditor.Pin())
					{
						return Editor->ApplyGeneratedModel(OutError);
					}
					OutError = LOCTEXT("GenerationEditorClosed", "The Character Editor is closed.").ToString();
					return false;
				})
				.DiscardModel([WeakEditor]
				{
					if (const TSharedPtr<FCharacterEditor> Editor = WeakEditor.Pin())
					{
						Editor->DiscardGeneratedModel();
					}
				});
		}
		return SNew(SDockTab)[GenerationPanel.ToSharedRef()];
	}
	if (Tab == CharacterTabs.Timeline)
	{
		return SNew(SDockTab)[MakeTimelinePanel()];
	}
	check(Tab == CharacterTabs.Outliner);
	SAssignNew(Outliner, SCharacterOutliner)
		.ReadSelectedBone([this] { return SelectedBone; })
		.SelectBone([this](FName Bone) { SelectBone(Bone); })
		.ReadSelectedMeshPart([this] { return SelectedMeshPart; })
		.SelectMeshPart([this](FGuid Id)
		{
			if (Id.IsValid()) SelectMeshObject(Id);
			else SelectMeshPart(FGuid());
		})
		.SelectAnimation([this](FGuid Id) { SelectAnimation(Id); })
		.RemoveAnimation([this](FGuid Id) { RemoveAnimation(Id); })
		.NewBone(FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::AddBone),
			FCanExecuteAction::CreateSP(this, &FCharacterEditor::CanAddBone)))
		.NewAnimation(FUIAction(FExecuteAction::CreateSP(this, &FCharacterEditor::CreateAnimation),
			FCanExecuteAction::CreateSP(this, &FCharacterEditor::CanCreateAnimation)))
		.ImportAnimation([this] { OpenAnimationImport(); })
		.ReimportAnimation([this](const FString& Filename) { ImportAnimation(Filename); })
		.AddReferenceImage([this] { AddReferenceImage(); })
		.RemoveReferenceImage([this](int32 Index) { RemoveReferenceImage(Index); })
		.SelectImage([this](bool bReferenceImage, int32 Index) { SelectImage(bReferenceImage, Index); })
		.SelectMaterial([this](int32 Index) { SelectMaterial(Index); })
		.ReadItemState([this](const FCharacterOutlinerItemKey& Item) { return ReadOutlinerItemState(Item); })
		.RenameItem([this](const FCharacterOutlinerItemKey& Item, FName Name, FText& Error, bool bCommit)
		{
			return RenameOutlinerItem(Item, Name, Error, bCommit);
		})
		.SetItemVisibility([this](const FCharacterOutlinerItemKey& Item, bool bVisible) { SetOutlinerItemVisibility(Item, bVisible); })
		.SelectAttachment([this](ECharacterOutlinerAttachment Kind, FGuid Id) { SelectRigAttachment(Kind, Id); })
		.AddAttachment([this](ECharacterOutlinerAttachment Kind) { AddRigAttachment(Kind); })
		.IsPoseUsed([this](FGuid Id) { return UsedPose == Id; })
		.PoseMenu([this](FMenuBuilder& Menu, FGuid Id)
		{
			AssetPoseImport::AddMenuEntries(Menu, UsedPose == Id, !IsRigAttachmentLocked(ECharacterOutlinerAttachment::Pose, Id),
				FSimpleDelegate::CreateSP(this, &FCharacterEditor::ToggleUsedPose, Id),
				FSimpleDelegate::CreateSP(this, &FCharacterEditor::ImportPoseFromAnimation, Id));
		})
		.RemoveAttachment([this](ECharacterOutlinerAttachment Kind, FGuid Id) { RemoveRigAttachment(Kind, Id); });
	RefreshSourcePanels();
	if (ActiveAnimation.IsValid())
	{
		Outliner->SelectAnimationClip(ActiveAnimation);
	}
	return SNew(SDockTab)[Outliner.ToSharedRef()];
}

#undef LOCTEXT_NAMESPACE

#if WITH_DEV_AUTOMATION_TESTS
#include "Common/Asset/AssetAnimationSettingsTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCharacterAnimationSettingsTest, "WHFramework.Asset.AnimationSettings.Character",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCharacterAnimationSettingsTest::RunTest(const FString& Parameters)
{
	return AssetAnimationSettingsTest::Check<UCharacterAsset>(*this, [](IDetailsView& Details, UCharacterAsset* Source)
	{
		Details.RegisterInstancedCustomPropertyLayout(UCharacterAsset::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateLambda([] { return MakeShared<FCharacterAssetDetailsCustomization>(MakeShared<FAssetBuildReferenceStatus>()); }));
	});
}
#endif
