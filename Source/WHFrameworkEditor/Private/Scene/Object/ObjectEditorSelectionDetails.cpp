#include "Scene/Object/ObjectEditorSelectionDetails.h"

#include "Async/Async.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Common/Asset/AssetMeshSourceGeometry.h"
#include "Scene/Object/ObjectEditor.h"
#include "Scene/Object/Outliner/ObjectOutlinerReferenceDrag.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailsView.h"
#include "IPropertyTypeCustomization.h"
#include "Materials/MaterialInterface.h"
#include "PropertyHandle.h"
#include "SDropTarget.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ObjectEditorSelectionDetails"

namespace
{
	template <typename DetailsType>
	TSharedRef<FStructOnScope> ObjectMakeStructDetails(const DetailsType& Details)
	{
		UScriptStruct* Type = DetailsType::StaticStruct();
		const TSharedRef<FStructOnScope> Result = MakeShared<FStructOnScope>(Type);
		Type->CopyScriptStruct(Result->GetStructMemory(), &Details);
		return Result;
	}

	template <typename EntryType>
	FGuid ObjectGetParentId(const TArray<EntryType>& Entries, int32 Index)
	{
		return Entries.IsValidIndex(Index) ? Entries[Index].Id : FGuid();
	}

	int32 FCharacterSourceMaterial::* ObjectGetTextureField(FName Property)
	{
		if (Property == GET_MEMBER_NAME_CHECKED(FObjectMaterialDetails, BaseColorImage)) return &FCharacterSourceMaterial::BaseColorTexture;
		if (Property == GET_MEMBER_NAME_CHECKED(FObjectMaterialDetails, NormalImage)) return &FCharacterSourceMaterial::NormalTexture;
		if (Property == GET_MEMBER_NAME_CHECKED(FObjectMaterialDetails, RoughnessImage)) return &FCharacterSourceMaterial::RoughnessTexture;
		if (Property == GET_MEMBER_NAME_CHECKED(FObjectMaterialDetails, MetallicImage)) return &FCharacterSourceMaterial::MetallicTexture;
		if (Property == GET_MEMBER_NAME_CHECKED(FObjectMaterialDetails, MetallicRoughnessImage)) return &FCharacterSourceMaterial::MetallicRoughnessTexture;
		return nullptr;
	}

	TBitArray<> ObjectGetMeshBranch(const FCharacterSourceData& Data, int32 Root)
	{
		TBitArray<> Branch(false, Data.Parts.Num());
		for (int32 Index = Root; Index < Data.Parts.Num(); ++Index)
		{
			const int32 Parent = Data.Parts[Index].Parent;
			Branch[Index] = Index == Root || (Parent >= 0 && Parent < Index && Branch[Parent]);
		}
		return Branch;
	}

	int32 ObjectGetMeshMaterial(const FCharacterSourceData& Data, int32 Root)
	{
		const TBitArray<> Branch = ObjectGetMeshBranch(Data, Root);
		int32 Slot = INDEX_NONE;
		for (const FCharacterSourceFace& Face : Data.Faces)
		{
			if (!Data.Parts.IsValidIndex(Face.Part) || !Branch[Face.Part]) continue;
			if (Slot != INDEX_NONE && Slot != Face.Material) return INDEX_NONE;
			Slot = Face.Material;
		}
		return Data.Materials.IsValidIndex(Slot) ? Slot : Data.Parts[Root].Material;
	}

	class FObjectLocalReferencePicker final : public IPropertyTypeCustomization
	{
	public:
		using FCanEdit = TFunction<bool(FName, FGuid)>;
		using FSetReference = TFunction<bool(FName, FGuid, FGuid)>;

		FObjectLocalReferencePicker(TWeakObjectPtr<UObjectAsset> InSource, FCanEdit InCanEdit, FSetReference InSetReference)
			: Source(InSource), CanEdit(MoveTemp(InCanEdit)), SetReference(MoveTemp(InSetReference))
		{
		}

		void CustomizeChildren(TSharedRef<IPropertyHandle>, IDetailChildrenBuilder&, IPropertyTypeCustomizationUtils&) override {}

		void CustomizeHeader(TSharedRef<IPropertyHandle> Handle, FDetailWidgetRow& Row, IPropertyTypeCustomizationUtils&) override
		{
			TArray<void*> Values;
			Handle->AccessRawData(Values);
			if (Values.Num() != 1 || !Values[0]) return;

			const FObjectLocalReference Reference = *static_cast<const FObjectLocalReference*>(Values[0]);
			const FName Property = Handle->GetProperty()->GetFName();
			const bool bMaterial = Property == GET_MEMBER_NAME_CHECKED(FObjectMeshPartDetails, Material);
			const FCanEdit CanUpdate = CanEdit;
			const auto Set = [SetReference = SetReference, Property, Owner = Reference.Owner](FGuid Id)
			{
				return SetReference(Property, Owner, Id);
			};
			const auto Accepts = [Asset = Source, CanUpdate, Property, Owner = Reference.Owner, bMaterial](const FObjectOutlinerReferenceDrag& Drag)
			{
				if (!Asset.IsValid() || Drag.Source.Get() != Asset.Get() || !CanUpdate(Property, Owner) || !Drag.Entry.IsValid()) return false;
				const auto HasId = [Id = Drag.Entry](const auto& Entry) { return Entry.Id == Id; };
				return bMaterial
					? Drag.Kind == EObjectLocalReferenceKind::Material && Asset->Data.Materials.ContainsByPredicate(HasId)
					: Drag.Kind == EObjectLocalReferenceKind::ModelTexture && Asset->Data.Textures.ContainsByPredicate(HasId);
			};
			FText Label = bMaterial ? LOCTEXT("MixedMaterials", "Multiple Materials") : LOCTEXT("NoImage", "None");
			if (Source.IsValid() && Reference.Entry.IsValid())
			{
				const auto HasId = [Id = Reference.Entry](const auto& Entry) { return Entry.Id == Id; };
				const FName* Name = nullptr;
				if (bMaterial)
				{
					if (const auto* Entry = Source->Data.Materials.FindByPredicate(HasId)) Name = &Entry->Name;
				}
				else if (const auto* Entry = Source->Data.Textures.FindByPredicate(HasId))
				{
					Name = &Entry->Name;
				}
				if (Name) Label = FText::FromName(*Name);
			}
			Row.NameContent()[Handle->CreatePropertyNameWidget()].ValueContent().MinDesiredWidth(160.0f)
			[
				SNew(SDropTarget)
				.OnIsRecognized_Lambda([](TSharedPtr<FDragDropOperation> Operation)
				{
					return Operation && Operation->IsOfType<FObjectOutlinerReferenceDrag>();
				})
				.OnAllowDrop_Lambda([Accepts](TSharedPtr<FDragDropOperation> Operation)
				{
					return Operation && Operation->IsOfType<FObjectOutlinerReferenceDrag>() &&
						Accepts(*StaticCastSharedPtr<FObjectOutlinerReferenceDrag>(Operation));
				})
				.OnDropped_Lambda([Accepts, Set](const FGeometry&, const FDragDropEvent& Event)
				{
					const TSharedPtr<FObjectOutlinerReferenceDrag> Drag = Event.GetOperationAs<FObjectOutlinerReferenceDrag>();
					return Drag && Accepts(*Drag) && Set(Drag->Entry) ? FReply::Handled() : FReply::Unhandled();
				})
				[
					SNew(SComboButton)
					.IsEnabled_Lambda([CanUpdate, Property, Owner = Reference.Owner] { return CanUpdate(Property, Owner); })
					.ButtonContent()[SNew(STextBlock).Text(Label)]
					.OnGetMenuContent_Lambda([Asset = Source, bMaterial, Set]
					{
						FMenuBuilder Menu(true, nullptr);
						const auto Add = [&Menu, &Set](const FText& Name, FGuid Id)
						{
							Menu.AddMenuEntry(Name, FText::GetEmpty(), FSlateIcon(),
								FUIAction(FExecuteAction::CreateLambda([Set, Id] { Set(Id); })));
						};
						if (Asset.IsValid())
						{
							const auto AddEntries = [&Add](const auto& Entries)
							{
								TMap<FName, int32> Counts;
								for (const auto& Entry : Entries) ++Counts.FindOrAdd(Entry.Name);
								for (int32 Index = 0; Index < Entries.Num(); ++Index)
								{
									const auto& Entry = Entries[Index];
									if (!Entry.Id.IsValid()) continue;
									const FText Name = FText::FromName(Entry.Name);
									Add(Counts.FindChecked(Entry.Name) > 1
										? FText::Format(LOCTEXT("ReferenceWithIndex", "{0} [{1}]"), Name, FText::AsNumber(Index)) : Name, Entry.Id);
								}
							};
							if (bMaterial) AddEntries(Asset->Data.Materials);
							else
							{
								Add(LOCTEXT("ClearImage", "None"), FGuid());
								AddEntries(Asset->Data.Textures);
							}
						}
						return Menu.MakeWidget();
					})
				]
			];
		}

	private:
		TWeakObjectPtr<UObjectAsset> Source;
		FCanEdit CanEdit;
		FSetReference SetReference;
	};
}

TSharedPtr<FStructOnScope> FObjectEditor::ReadClipDetails() const
{
	const FAnimationAuthoringClip* Clip = GetActiveAnimation();
	if (!Clip) return nullptr;

	FObjectClipDetails Details;
	Details.Id = Clip->Id;
	Details.bLoop = Clip->bLoop;
	Details.bRootMotion = Clip->bRootMotion;
	Details.bIncludeInBuild = Clip->bIncludeInBuild;
	Details.FrameRate = Clip->FrameRate;
	Details.NumFrames = Clip->NumFrames;
	Details.bUsePlaybackRange = Clip->bUsePlaybackRange;
	Details.PlaybackStartFrame = Clip->PlaybackStartFrame;
	Details.PlaybackEndFrame = Clip->PlaybackEndFrame;
	Details.Markers = Clip->Markers;
	Details.Contacts = Clip->Contacts;
	return ObjectMakeStructDetails(Details);
}

bool FObjectEditor::ApplyClipDetails()
{
	const FAnimationAuthoringClip* Current = GetActiveAnimation();
	if (!Current || !AnimationDetailsData) return false;

	const auto& Details = *reinterpret_cast<const FObjectClipDetails*>(AnimationDetailsData->GetStructMemory());
	FAnimationAuthoringClip Candidate = *Current;
	Candidate.bLoop = Details.bLoop;
	Candidate.bRootMotion = Details.bRootMotion;
	Candidate.bIncludeInBuild = Details.bIncludeInBuild;
	Candidate.FrameRate = Details.FrameRate;
	Candidate.NumFrames = Details.NumFrames;
	Candidate.bUsePlaybackRange = Details.bUsePlaybackRange;
	Candidate.PlaybackStartFrame = Details.PlaybackStartFrame;
	Candidate.PlaybackEndFrame = Details.PlaybackEndFrame;
	Candidate.Markers = Details.Markers;
	Candidate.Contacts = Details.Contacts;

	TSet<FGuid> MarkerIds;
	for (FAnimationAuthoringMarker& Marker : Candidate.Markers)
	{
		if (!Marker.Id.IsValid() || MarkerIds.Contains(Marker.Id))
		{
			Marker.Id = FGuid::NewGuid();
			if (Marker.Name.IsNone())
			{
				Marker.Name = TEXT("Marker");
				Marker.Frame = FMath::Clamp(FMath::RoundToInt(GetAnimationFrame()), 0, Candidate.NumFrames);
			}
		}
		MarkerIds.Add(Marker.Id);
	}
	const FCharacterSourceBone* Selected = GetSelectedBone();
	if (!Selected && !Source->Data.Bones.IsEmpty()) Selected = &Source->Data.Bones[0];
	TSet<FGuid> ContactIds;
	for (FAnimationAuthoringContact& Contact : Candidate.Contacts)
	{
		if (!Contact.Id.IsValid() || ContactIds.Contains(Contact.Id))
		{
			Contact.Id = FGuid::NewGuid();
			if (!Contact.Bone.IsValid() && Selected)
			{
				Contact.Bone = Selected->Id;
				Contact.StartFrame = FMath::Clamp(FMath::RoundToInt(GetAnimationFrame()), 0, Candidate.NumFrames);
				Contact.EndFrame = Candidate.NumFrames;
			}
		}
		ContactIds.Add(Contact.Id);
	}
	return CommitAnimation(Candidate, AnimationRevision, LOCTEXT("EditClipDetails", "Edit Animation Properties"));
}

TSharedPtr<FStructOnScope> FObjectEditor::ReadObjectDetails() const
{
	if (!Source)
	{
		return nullptr;
	}

	const FCharacterSourceData& Data = Source->Data;
	if (const FAssetSourceTexture* Image = GetSelectedImage())
	{
		FObjectImageDetails Details;
		Details.Id = Image->Id;
		Details.ImageIndex = SelectedImageIndex;
		Details.Kind = bSelectedImageIsReference ? LOCTEXT("ReferenceImage", "Reference Image") : LOCTEXT("ModelTexture", "Model Texture");
		Details.Width = Image->Width;
		Details.Height = Image->Height;
		Details.Format = Image->Format;
		Details.bSRGB = Image->bSRGB;
		Details.Compression = Image->Compression;
		Details.bVisible = Image->bVisible;
		return ObjectMakeStructDetails(Details);
	}
	if (Data.Materials.IsValidIndex(SelectedMaterialIndex))
	{
		const FCharacterSourceMaterial& Material = Data.Materials[SelectedMaterialIndex];
		FObjectMaterialDetails Details;
		Details.Id = Material.Id;
		Details.SlotIndex = SelectedMaterialIndex;
		Details.BaseColor = Material.BaseColor;
		Details.Roughness = Material.Roughness;
		Details.Metallic = Material.Metallic;
		Details.bTwoSided = Material.bTwoSided;
		const auto* Override = Source->MaterialOverrides.Find(Material.Name);
		Details.SharedMaterial = Override ? *Override : Material.SharedMaterial;
		Details.BaseColorImage = { Material.Id, ObjectGetParentId(Data.Textures, Material.BaseColorTexture) };
		Details.NormalImage = { Material.Id, ObjectGetParentId(Data.Textures, Material.NormalTexture) };
		Details.RoughnessImage = { Material.Id, ObjectGetParentId(Data.Textures, Material.RoughnessTexture) };
		Details.MetallicImage = { Material.Id, ObjectGetParentId(Data.Textures, Material.MetallicTexture) };
		Details.MetallicRoughnessImage = { Material.Id, ObjectGetParentId(Data.Textures, Material.MetallicRoughnessTexture) };
		return ObjectMakeStructDetails(Details);
	}
	if (SelectedMeshPart.IsValid())
	{
		const int32 PartIndex = Data.Parts.IndexOfByPredicate([this](const FCharacterSourceMeshPart& Entry)
		{
			return Entry.Id == SelectedMeshPart;
		});
		if (Data.Parts.IsValidIndex(PartIndex))
		{
			const FCharacterSourceMeshPart& Part = Data.Parts[PartIndex];
			FObjectMeshPartDetails Details;
			Details.Id = Part.Id;
			Details.Parent = ObjectGetParentId(Data.Parts, Part.Parent);
			Details.Kind = Part.Kind == ECharacterSourceMeshPartKind::Section ? LOCTEXT("Section", "Section") : LOCTEXT("Mesh", "Mesh");
			Details.Material = { Part.Id, ObjectGetParentId(Data.Materials, ObjectGetMeshMaterial(Data, PartIndex)) };
			Details.Triangles = SelectedMeshFaces;
			Details.bVisible = Part.bVisible;
			return ObjectMakeStructDetails(Details);
		}
	}
	if (!GetActiveAnimation())
	{
		if (const FCharacterSourceBone* Bone = GetSelectedBone())
		{
			FObjectBoneDetails Details;
			Details.Id = Bone->Id;
			Details.Parent = ObjectGetParentId(Data.Bones, Bone->Parent);
			Details.LocalTransform = Bone->LocalTransform;
			return ObjectMakeStructDetails(Details);
		}
	}
	return nullptr;
}

bool FObjectEditor::CanEditObjectDetails() const
{
	if (!ObjectDetailsData || !Source || !GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return false;
	}
	const UStruct* Type = ObjectDetailsData->GetStruct();
	if (Type == FObjectMeshPartDetails::StaticStruct())
	{
		return Source->Data.Parts.ContainsByPredicate([this](const FCharacterSourceMeshPart& Part)
		{
			return Part.Id == SelectedMeshPart && !Part.bLocked;
		});
	}
	if (Type == FObjectBoneDetails::StaticStruct())
	{
		const FCharacterSourceBone* Bone = GetSelectedBone();
		return Bone && !Bone->bLocked;
	}
	return true;
}

void FObjectEditor::RegisterObjectReferencePicker(IDetailsView& Details)
{
	const TWeakPtr<FObjectEditor> Weak = SharedThis(this);
	const TWeakObjectPtr<UObjectAsset> Asset = Source;
	Details.RegisterInstancedCustomPropertyTypeLayout(FObjectLocalReference::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([Weak, Asset]
		{
			return MakeShared<FObjectLocalReferencePicker>(Asset,
				[Weak](FName Property, FGuid Owner)
				{
					const TSharedPtr<FObjectEditor> Editor = Weak.Pin();
					return Editor && Editor->CanEditObjectReference(Property, Owner);
				},
				[Weak](FName Property, FGuid Owner, FGuid Reference)
				{
					const TSharedPtr<FObjectEditor> Editor = Weak.Pin();
					return Editor && Editor->SetObjectReference(Property, Owner, Reference);
				});
		}));
}

bool FObjectEditor::CanEditObjectReference(FName Property, FGuid Owner) const
{
	if (!Owner.IsValid() || !CanEditObjectDetails()) return false;

	const FCharacterSourceData& Data = Source->Data;
	if (Property == GET_MEMBER_NAME_CHECKED(FObjectMeshPartDetails, Material))
	{
		if (ObjectDetailsData->GetStruct() != FObjectMeshPartDetails::StaticStruct() || SelectedMeshPart != Owner) return false;
		const int32 Root = Data.Parts.IndexOfByPredicate([Owner](const FCharacterSourceMeshPart& Part) { return Part.Id == Owner; });
		if (Root == INDEX_NONE || AssetMeshSourceGeometry::IsPartLocked(Data, Root)) return false;
		const TBitArray<> Branch = ObjectGetMeshBranch(Data, Root);
		for (TConstSetBitIterator<> It(Branch); It; ++It)
		{
			if (Data.Parts[It.GetIndex()].bLocked) return false;
		}
		return true;
	}
	if (!ObjectGetTextureField(Property) || ObjectDetailsData->GetStruct() != FObjectMaterialDetails::StaticStruct() ||
		!Data.Materials.IsValidIndex(SelectedMaterialIndex)) return false;
	const FCharacterSourceMaterial& Material = Data.Materials[SelectedMaterialIndex];
	return Material.Id == Owner && Material.SharedMaterial.IsNull() && !Source->MaterialOverrides.Contains(Material.Name);
}

bool FObjectEditor::SetObjectReference(FName Property, FGuid Owner, FGuid Reference)
{
	if (!CanEditObjectReference(Property, Owner)) return false;
	const FCharacterSourceData& Data = Source->Data;
	const auto LocateReference = [Reference](const auto& Entry) { return Entry.Id == Reference; };
	if (Property == GET_MEMBER_NAME_CHECKED(FObjectMeshPartDetails, Material))
	{
		const int32 Material = Reference.IsValid() ? Data.Materials.IndexOfByPredicate(LocateReference) : INDEX_NONE;
		if (Material == INDEX_NONE) return false;
		const int32 Root = Data.Parts.IndexOfByPredicate([Owner](const auto& Part) { return Part.Id == Owner; });
		const TBitArray<> Branch = ObjectGetMeshBranch(Data, Root);
		struct FMaterialDelta
		{
			TArray<TPair<int32, int32>> Parts;
			TArray<TPair<int32, int32>> Faces;
		};
		const TSharedRef<FMaterialDelta> Delta = MakeShared<FMaterialDelta>();
		for (TConstSetBitIterator<> It(Branch); It; ++It)
		{
			const int32 Index = It.GetIndex();
			const FCharacterSourceMeshPart& Part = Data.Parts[Index];
			if ((Part.Kind == ECharacterSourceMeshPartKind::Section || Part.Material != INDEX_NONE) && Part.Material != Material)
			{
				Delta->Parts.Emplace(Index, Part.Material);
			}
		}
		for (int32 Index = 0; Index < Data.Faces.Num(); ++Index)
		{
			const FCharacterSourceFace& Face = Data.Faces[Index];
			if (Face.Material != Material && Data.Parts.IsValidIndex(Face.Part) && Branch[Face.Part])
			{
				Delta->Faces.Emplace(Index, Face.Material);
			}
		}
		if (Delta->Parts.IsEmpty() && Delta->Faces.IsEmpty()) return true;
		const auto Write = [Delta, Material](bool bApply)
		{
			return [Delta, Material, bApply](UObjectAsset& Asset)
			{
				for (const auto& Entry : Delta->Parts) Asset.Data.Parts[Entry.Key].Material = bApply ? Material : Entry.Value;
				for (const auto& Entry : Delta->Faces) Asset.Data.Faces[Entry.Key].Material = bApply ? Material : Entry.Value;
			};
		};
		CommitObjectEdit(LOCTEXT("AssignMeshMaterial", "Assign Object Mesh Material"), Write(true), Write(false));
	}
	else
	{
		const int32 Index = Reference.IsValid() ? Data.Textures.IndexOfByPredicate(LocateReference) : INDEX_NONE;
		if (Reference.IsValid() && Index == INDEX_NONE) return false;
		const auto Field = ObjectGetTextureField(Property);
		const int32 Previous = Data.Materials[SelectedMaterialIndex].*Field;
		if (Index == Previous) return true;
		const auto Write = [Owner, Field](int32 Value)
		{
			return [Owner, Field, Value](UObjectAsset& Asset)
			{
				if (FCharacterSourceMaterial* Material = Asset.Data.Materials.FindByPredicate([Owner](const auto& Entry) { return Entry.Id == Owner; }))
				{
					Material->*Field = Value;
				}
			};
		};
		CommitObjectEdit(LOCTEXT("AssignMaterialImage", "Assign Object Material Image"), Write(Index), Write(Previous));
	}
	const bool bMeshAssignment = Property == GET_MEMBER_NAME_CHECKED(FObjectMeshPartDetails, Material);
	const int32 MaterialIndex = SelectedMaterialIndex;
	AsyncTask(ENamedThreads::GameThread, [Weak = TWeakPtr<FObjectEditor>(SharedThis(this)), bMeshAssignment, MaterialIndex]
	{
		if (const TSharedPtr<FObjectEditor> Editor = Weak.Pin())
		{
			if (bMeshAssignment) Editor->Refresh();
			else {
				Editor->RefreshMaterialPreview(TSet<int32>{MaterialIndex});
				Editor->RefreshBuildReferences();
			}
		}
	});
	return true;
}

void FObjectEditor::ApplyObjectDetails()
{
	if (!CanEditObjectDetails())
	{
		return;
	}
	const auto Commit = [this](const FText& Description, auto Locate, auto Assign, const auto& Before, const auto& After)
	{
		const auto Write = [Locate, Assign](const auto& Value)
		{
			return [Locate, Assign, Value](UObjectAsset& Asset)
			{
				if (auto* Entry = Locate(Asset)) Assign(*Entry, Value);
			};
		};
		CommitObjectEdit(Description, Write(After), Write(Before));
	};
	bool bChanged = false;
	bool bRefreshMesh = false;
	bool bRefreshReferences = !Source->GetOutermost()->IsDirty();
	bool bRefreshImage = false;
	TSet<int32> MaterialSlots;
	const UStruct* Type = ObjectDetailsData->GetStruct();
	const uint8* Memory = ObjectDetailsData->GetStructMemory();
	FCharacterSourceData& Data = Source->Data;
	if (Type == FObjectBoneDetails::StaticStruct())
	{
		const auto& Details = *reinterpret_cast<const FObjectBoneDetails*>(Memory);
		FCharacterSourceBone* Bone = Data.Bones.FindByPredicate([&Details](const FCharacterSourceBone& Entry) { return Entry.Id == Details.Id; });
		if (Bone && Details.LocalTransform.IsValid() &&
			Details.LocalTransform.GetScale3D().GetAbsMin() > UE_SMALL_NUMBER && !Bone->LocalTransform.Equals(Details.LocalTransform))
		{
			Commit(LOCTEXT("EditBone", "Edit Object Bone Transform"),
				[Id = Details.Id](UObjectAsset& Asset)
				{
					return Asset.Data.Bones.FindByPredicate([Id](const FCharacterSourceBone& Entry) { return Entry.Id == Id; });
				},
				[](FCharacterSourceBone& Entry, const FTransform& Transform) { Entry.LocalTransform = Transform; },
				Bone->LocalTransform, Details.LocalTransform);
			bChanged = bRefreshMesh = true;
		}
	}
	else if (Type == FObjectMaterialDetails::StaticStruct() && Data.Materials.IsValidIndex(SelectedMaterialIndex))
	{
		const auto& Details = *reinterpret_cast<const FObjectMaterialDetails*>(Memory);
		FCharacterSourceMaterial& Material = Data.Materials[SelectedMaterialIndex];
		const auto* Override = Source->MaterialOverrides.Find(Material.Name);
		const bool bSharedChanged = Details.SharedMaterial != (Override ? *Override : Material.SharedMaterial);
		if (Material.BaseColor != Details.BaseColor || Material.Roughness != Details.Roughness ||
			Material.Metallic != Details.Metallic || Material.bTwoSided != Details.bTwoSided || bSharedChanged)
		{
			FCharacterSourceMaterial Updated = Material;
			Updated.BaseColor = Details.BaseColor;
			Updated.Roughness = Details.Roughness;
			Updated.Metallic = Details.Metallic;
			Updated.bTwoSided = Details.bTwoSided;
			if (bSharedChanged) Updated.SharedMaterial = Details.SharedMaterial;
			const TOptional<TSoftObjectPtr<UMaterialInterface>> PreviousOverride = Override
				? TOptional<TSoftObjectPtr<UMaterialInterface>>(*Override) : TOptional<TSoftObjectPtr<UMaterialInterface>>();
			const auto Write = [Id = Material.Id, bSharedChanged](FCharacterSourceMaterial Value,
				TOptional<TSoftObjectPtr<UMaterialInterface>> SlotOverride)
			{
				return [Id, bSharedChanged, Value = MoveTemp(Value), SlotOverride](UObjectAsset& Asset)
				{
					if (auto* Entry = Asset.Data.Materials.FindByPredicate([Id](const auto& Candidate) { return Candidate.Id == Id; }))
					{
						*Entry = Value;
						if (bSharedChanged)
						{
							if (SlotOverride) Asset.MaterialOverrides.Add(Entry->Name, SlotOverride.GetValue());
							else Asset.MaterialOverrides.Remove(Entry->Name);
						}
					}
				};
			};
			CommitObjectEdit(LOCTEXT("EditMaterial", "Edit Object Material"), Write(Updated, {}), Write(Material, PreviousOverride));
			bChanged = true;
			MaterialSlots.Add(SelectedMaterialIndex);
			bRefreshReferences |= bSharedChanged;
		}
	}
	else if (Type == FObjectImageDetails::StaticStruct() && GetSelectedImage())
	{
		const auto& Details = *reinterpret_cast<const FObjectImageDetails*>(Memory);
		FAssetSourceTexture& Image = bSelectedImageIsReference ? Source->ReferenceImages[SelectedImageIndex] :
			static_cast<FAssetSourceTexture&>(Data.Textures[SelectedImageIndex]);
		if (Image.bSRGB != Details.bSRGB || Image.Compression != Details.Compression)
		{
			FObjectImageDetails Before;
			Before.bSRGB = Image.bSRGB;
			Before.Compression = Image.Compression;
			FObjectImageDetails After = Details;
			Commit(LOCTEXT("EditImage", "Edit Object Source Image"),
				[Index = SelectedImageIndex, bReference = bSelectedImageIsReference](UObjectAsset& Asset) -> FAssetSourceTexture*
				{
					if (bReference) return Asset.ReferenceImages.IsValidIndex(Index) ? &Asset.ReferenceImages[Index] : nullptr;
					return Asset.Data.Textures.IsValidIndex(Index) ? &Asset.Data.Textures[Index] : nullptr;
				},
				[](FAssetSourceTexture& Entry, const FObjectImageDetails& Value)
				{
					Entry.bSRGB = Value.bSRGB;
					Entry.Compression = Value.Compression;
				}, Before, After);
			bChanged = bRefreshImage = true;
			if (!bSelectedImageIsReference)
			{
				for (int32 Index = 0; Index < Data.Materials.Num(); ++Index)
				{
					const FCharacterSourceMaterial& Material = Data.Materials[Index];
					if (Material.BaseColorTexture == SelectedImageIndex || Material.NormalTexture == SelectedImageIndex ||
						Material.MetallicRoughnessTexture == SelectedImageIndex || Material.RoughnessTexture == SelectedImageIndex ||
						Material.MetallicTexture == SelectedImageIndex)
					{
						MaterialSlots.Add(Index);
					}
				}
			}
		}
	}

	if (!bChanged) return;
	AsyncTask(ENamedThreads::GameThread, [Weak = TWeakPtr<FObjectEditor>(SharedThis(this)), bRefreshMesh, bRefreshImage, bRefreshReferences, MaterialSlots = MoveTemp(MaterialSlots)]
	{
		if (const TSharedPtr<FObjectEditor> Editor = Weak.Pin())
		{
			if (bRefreshMesh)
			{
				Editor->Refresh();
			}
			else
			{
				Editor->RefreshMaterialPreview(MaterialSlots);
				if (bRefreshReferences) Editor->RefreshBuildReferences();
				if (bRefreshImage) Editor->RefreshImagePreview();
			}
		}
	});
}

#undef LOCTEXT_NAMESPACE
