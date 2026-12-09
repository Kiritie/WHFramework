#include "Voxel/Authoring/VoxelAssetSelectionDetails.h"

#include "Common/Asset/SAssetAuthoringDetailsPanel.h"
#include "Common/Asset/AssetSocketModelPreview.h"
#include "Async/Async.h"
#include "DetailWidgetRow.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailsView.h"
#include "IPropertyTypeCustomization.h"
#include "IStructureDetailsView.h"
#include "Misc/ScopeExit.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VoxelAssetSelectionDetails"

namespace
{
	struct FSelectionBinding
	{
		const UScriptStruct* DomainType = nullptr;
		const UScriptStruct* ViewType = nullptr;
		const void* Source = nullptr;
		void* Command = nullptr;
		EVoxelAssetEdit Kind = EVoxelAssetEdit::None;
		bool bLocked = false;
	};

	template<typename T>
	FSelectionBinding Bind(const TArray<T>& Items, FGuid Id, const UScriptStruct* View, EVoxelAssetEdit Kind, T* Command)
	{
		const T* Item = Items.FindByPredicate([Id](const T& Value) { return Value.Id == Id; });
		bool bLocked = false;
		if constexpr (requires { Item->bLocked; }) bLocked = Item && Item->bLocked;
		return {T::StaticStruct(), View, Item, Command, Kind, bLocked};
	}

	FSelectionBinding Resolve(const FVoxelAssetData& Data, EVoxelAssetTreeKind Kind, FGuid Id, FVoxelAssetEdit* Edit = nullptr)
	{
		if (!Id.IsValid()) return {};
		switch (Kind)
		{
		case EVoxelAssetTreeKind::Part:
			return Bind(Data.Parts, Id, FVoxelSelectedPartDetails::StaticStruct(), EVoxelAssetEdit::SetPart, Edit ? &Edit->Part : nullptr);
		case EVoxelAssetTreeKind::Bone:
			return Bind(Data.Bones, Id, FVoxelSelectedBoneDetails::StaticStruct(), EVoxelAssetEdit::SetBone, Edit ? &Edit->Bone : nullptr);
		case EVoxelAssetTreeKind::Clip:
			return Bind(Data.Clips, Id, FVoxelSelectedClipDetails::StaticStruct(), EVoxelAssetEdit::SetClip, Edit ? &Edit->Clip : nullptr);
		case EVoxelAssetTreeKind::Palette:
			return Bind(Data.Palette, Id, FVoxelSelectedPaletteDetails::StaticStruct(), EVoxelAssetEdit::SetPalette, Edit ? &Edit->Palette : nullptr);
		case EVoxelAssetTreeKind::Socket:
			return Bind(Data.Sockets, Id, FVoxelSelectedSocketDetails::StaticStruct(), EVoxelAssetEdit::SetSocket, Edit ? &Edit->Socket : nullptr);
		case EVoxelAssetTreeKind::Collision:
			return Bind(Data.Collision, Id, FVoxelSelectedCollisionDetails::StaticStruct(), EVoxelAssetEdit::SetCollision, Edit ? &Edit->Collision : nullptr);
		case EVoxelAssetTreeKind::Reference:
			return Bind(Data.References, Id, FVoxelSelectedReferenceDetails::StaticStruct(), EVoxelAssetEdit::SetReference, Edit ? &Edit->Reference : nullptr);
		case EVoxelAssetTreeKind::Pose:
			return Bind(Data.Poses, Id, FVoxelSelectedPoseDetails::StaticStruct(), EVoxelAssetEdit::SetPose, Edit ? &Edit->Pose : nullptr);
		case EVoxelAssetTreeKind::RuntimeIK:
			return Bind(Data.RuntimeIKChains, Id, FVoxelSelectedIKDetails::StaticStruct(), EVoxelAssetEdit::SetRuntimeIKChain, Edit ? &Edit->RuntimeIKChain : nullptr);
		default: return {};
		}
	}

	// Match native property types by name. Presentation structs deliberately omit hidden authoring payloads.
	void CopyFields(const UScriptStruct& ViewType, void* View, const UScriptStruct& DomainType, void* Domain, bool bRead)
	{
		for (TFieldIterator<FProperty> It(&ViewType); It; ++It)
		{
			const FProperty* ViewField = *It;
			const FProperty* DomainField = DomainType.FindPropertyByName(ViewField->GetFName());
			if (!DomainField || !DomainField->SameType(ViewField) ||
				(&DomainType == FAnimationAuthoringClip::StaticStruct() && ViewField->GetFName() == GET_MEMBER_NAME_CHECKED(FAnimationAuthoringClip, Layers))) continue;
			void* ViewValue = ViewField->ContainerPtrToValuePtr<void>(View);
			void* DomainValue = DomainField->ContainerPtrToValuePtr<void>(Domain);
			if (bRead) ViewField->CopyCompleteValue(ViewValue, DomainValue);
			else if (!ViewField->HasAnyPropertyFlags(CPF_EditConst) && ViewField->GetFName() != TEXT("Id") && ViewField->GetFName() != TEXT("Parent"))
				DomainField->CopyCompleteValue(DomainValue, ViewValue);
		}
	}

	void CopyLayerSettings(const FAnimationAuthoringLayer& From, FAnimationAuthoringLayer& To)
	{
		To.Id = From.Id;
		To.Name = From.Name;
		To.Blend = From.Blend;
		To.Weight = From.Weight;
		To.bMuted = From.bMuted;
		To.bSolo = From.bSolo;
		To.bLocked = From.bLocked;
		To.BoneMask = From.BoneMask;
	}

	class FSelectedBindingPicker final : public IPropertyTypeCustomization
	{
	public:
		explicit FSelectedBindingPicker(TWeakObjectPtr<UVoxelAsset> InAsset) : Asset(InAsset) {}

		void CustomizeChildren(TSharedRef<IPropertyHandle>, IDetailChildrenBuilder&, IPropertyTypeCustomizationUtils&) override {}

		void CustomizeHeader(TSharedRef<IPropertyHandle> Handle, FDetailWidgetRow& Row, IPropertyTypeCustomizationUtils&) override
		{
			const bool bAttachment = Handle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FVoxelSelectedAttachment, Target)).IsValid();
			const TSharedPtr<IPropertyHandle> Value = Handle->GetChildHandle(bAttachment ?
				GET_MEMBER_NAME_CHECKED(FVoxelSelectedAttachment, Target) : GET_MEMBER_NAME_CHECKED(FVoxelSelectedBoneReference, Bone));
			if (!Value) return;
			const TSharedRef<SWidget> Selector =
				SNew(SComboButton)
				.ButtonContent()[SNew(STextBlock).Text_Lambda([Value, Owner = Asset, bAttachment]
				{
					TArray<void*> Values;
					Value->AccessRawData(Values);
					if (Owner.IsValid() && Values.Num() == 1 && Values[0])
					{
						const FGuid Id = *static_cast<const FGuid*>(Values[0]);
						for (const auto& Bone : Owner->Data.Bones) if (Bone.Id == Id) return FText::FromName(Bone.Name);
						if (bAttachment)
						{
							for (const auto& Mesh : Owner->Data.Parts) if (Mesh.Id == Id) return FText::FromName(Mesh.Name);
							return LOCTEXT("NoAttachment", "None");
						}
					}
					return LOCTEXT("PickBone", "Select Bone");
				})]
				.OnGetMenuContent_Lambda([Value, Owner = Asset, bAttachment]
				{
					FMenuBuilder Menu(true, nullptr);
					if (Owner.IsValid())
					{
						const auto Add = [&Menu, &Value](FName Name, FGuid Id)
						{
							Menu.AddMenuEntry(FText::FromName(Name), FText(), FSlateIcon(),
								FUIAction(FExecuteAction::CreateLambda([Value, Id]
								{
									Value->SetValueFromFormattedString(Id.ToString(EGuidFormats::Digits));
								})));
						};
						if (bAttachment)
						{
							Add(NAME_None, FGuid());
							Menu.BeginSection(TEXT("Meshes"), LOCTEXT("Meshes", "Meshes"));
							for (const auto& Mesh : Owner->Data.Parts) Add(Mesh.Name, Mesh.Id);
							Menu.EndSection();
						}
						Menu.BeginSection(TEXT("Bones"), LOCTEXT("Bones", "Bones"));
						for (const auto& Bone : Owner->Data.Bones) Add(Bone.Name, Bone.Id);
						Menu.EndSection();
					}
					return Menu.MakeWidget();
				});
			Row.NameContent()[Handle->CreatePropertyNameWidget()].ValueContent().MinDesiredWidth(180)
			[
				MakeAssetBoneDropTarget(TWeakObjectPtr<const UObject>(Asset.Get()), Selector,
					[Owner = Asset, Value](FGuid Id)
					{
						return Owner.IsValid() && Value->IsValidHandle() && !Value->IsEditConst() &&
							Owner->Data.Bones.ContainsByPredicate([Id](const FAnimationAuthoringBone& Bone) { return Bone.Id == Id; });
					},
					[Value](FGuid Id)
					{
						return Value->SetValueFromFormattedString(Id.ToString(EGuidFormats::Digits)) == FPropertyAccess::Success;
					})
			];
		}
	private:
		TWeakObjectPtr<UVoxelAsset> Asset;
	};
}

void FVoxelAssetToolkit::CreateSelectionDetails()
{
	FDetailsViewArgs Args;
	Args.bHideSelectionTip = true;
	Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	SelectionDetails = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor")
		.CreateStructureDetailView(Args, FStructureDetailsViewArgs(), TSharedPtr<FStructOnScope>());
	IDetailsView* View = SelectionDetails->GetDetailsView();
	SAssetAuthoringDetailsPanel::RegisterIdentityType(*View);
	View->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly::CreateSPLambda(this, [this](const FPropertyAndParent& P)
	{
		return !SAssetAuthoringDetailsPanel::IsGuidProperty(P.Property) &&
			(!CanEditSelectionDetails() || SAssetAuthoringDetailsPanel::IsIdentityProperty(P));
	}));
	View->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateSPLambda(this, [this](const FPropertyAndParent& P)
	{
		auto Visible = [this](const FProperty& Field)
		{
			if (Field.GetOwnerStruct() == FVoxelSelectedPartDetails::StaticStruct() && Field.GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelSelectedPartDetails, CellSizeCm))
			{
				const FVoxelAssetPart* Part = FindPart();
				return Part && Part->Cells.IsEmpty() && Part->Cuboids.IsEmpty() && !Part->bVariableSizeVoxels;
			}
			return !(Field.GetOwnerStruct() == FAnimationAuthoringLayer::StaticStruct() && Field.GetFName() == GET_MEMBER_NAME_CHECKED(FAnimationAuthoringLayer, Tracks));
		};
		if (!Visible(P.Property)) return false;
		for (const FProperty* Parent : P.ParentProperties) if (!Visible(*Parent)) return false;
		return true;
	}));
	const auto Picker = FOnGetPropertyTypeCustomizationInstance::CreateSPLambda(this, [this] { return MakeShared<FSelectedBindingPicker>(Asset.Get()); });
	View->RegisterInstancedCustomPropertyTypeLayout(FVoxelSelectedBoneReference::StaticStruct()->GetFName(), Picker);
	View->RegisterInstancedCustomPropertyTypeLayout(FVoxelSelectedAttachment::StaticStruct()->GetFName(), Picker);
	SelectionDetails->GetOnFinishedChangingPropertiesDelegate().AddSP(this, &FVoxelAssetToolkit::CommitSelectionDetails);
}

bool FVoxelAssetToolkit::PrepareSelectionOperation(EVoxelAssetEdit Type)
{
	const auto Binding = Resolve(Asset->Data, SelectedKind, SelectedId);
	const bool bKey = Type == EVoxelAssetEdit::SetKey;
	if (Type != EVoxelAssetEdit::None && !bKey && (!Binding.Source || Binding.Kind != Type)) return false;
	FVoxelAssetEdit Edit;
	Edit.Type = Type;
	Edit.Target = bKey ? SelectedClip : SelectedId;
	Edit.Secondary = bKey ? SelectedBone : FGuid();
	Edit.Frame = FMath::RoundToInt(CurrentFrame);
	Edit.Key.Frame = Edit.Frame;
	Operation->Edit = MoveTemp(Edit);
	OperationRevision = Asset->Revision;
	if (bKey) UpdatePoseParameters();
	RefreshSelectionDetails();
	if (!bRefreshing) UpdateTimelineSummary();
	return true;
}

bool FVoxelAssetToolkit::CanEditSelectionDetails() const
{
	if (!CanModify() || !SelectionProjection || SelectionDetailsRevision != Asset->Revision) return false;
	if (SelectionProjection->GetStruct() == FAnimationAuthoringKey::StaticStruct()) return CanSetAnimationKey();
	return SelectionDetailsKind == SelectedKind && SelectionDetailsId == SelectedId && !bSelectionDetailsLocked;
}

void FVoxelAssetToolkit::RefreshSelectionDetails()
{
	if (!SelectionDetails || !Asset) return;
	if (bApplyingSelectionDetails)
	{
		bSelectionDetailsRefreshPending = true;
		return;
	}
	const bool bKey = Operation->Edit.Type == EVoxelAssetEdit::SetKey && FindClip() && SelectedBone.IsValid();
	const auto Binding = Resolve(Asset->Data, SelectedKind, SelectedId);
	if (!bKey && !Binding.Source)
	{
		if (SelectionProjection)
		{
			SelectionProjection.Reset();
			SelectionDetails->SetStructureData(nullptr);
			RefreshSelectionPreview();
		}
		return;
	}
	const UScriptStruct* Type = bKey ? FAnimationAuthoringKey::StaticStruct() : Binding.ViewType;
	const FGuid Id = bKey ? SelectedBone : SelectedId;
	const bool bSame = SelectionProjection && SelectionProjection->GetStruct() == Type &&
		SelectionDetailsKind == SelectedKind && SelectionDetailsId == Id && SelectionDetailsRevision == Asset->Revision;
	if (bSame)
	{
		if (bKey) *reinterpret_cast<FAnimationAuthoringKey*>(SelectionProjection->GetStructMemory()) = Operation->Edit.Key;
		return;
	}
	SelectionProjection = MakeShared<FStructOnScope>(Type);
	SelectionDetailsKind = SelectedKind;
	SelectionDetailsId = Id;
	SelectionDetailsRevision = Asset->Revision;
	bSelectionDetailsLocked = Binding.bLocked;
	void* View = SelectionProjection->GetStructMemory();
	if (bKey) *static_cast<FAnimationAuthoringKey*>(View) = Operation->Edit.Key;
	else
	{
		CopyFields(*Type, View, *Binding.DomainType, const_cast<void*>(Binding.Source), true);
		if (SelectedKind == EVoxelAssetTreeKind::Socket)
		{
			const auto& Socket = *static_cast<const FVoxelAssetSocket*>(Binding.Source);
			static_cast<FVoxelSelectedSocketDetails*>(View)->Attachment.Target = Socket.Bone.IsValid() ? Socket.Bone : Socket.Part;
		}
		else if (SelectedKind == EVoxelAssetTreeKind::Collision)
		{
			const auto& Shape = *static_cast<const FVoxelAssetCollision*>(Binding.Source);
			static_cast<FVoxelSelectedCollisionDetails*>(View)->Attachment.Target = Shape.Bone.IsValid() ? Shape.Bone : Shape.Part;
		}
		else if (SelectedKind == EVoxelAssetTreeKind::Part)
		{
			const auto& Part = *static_cast<const FVoxelAssetPart*>(Binding.Source);
			static_cast<FVoxelSelectedPartDetails*>(View)->VoxelMode = Part.bVariableSizeVoxels || !Part.Cuboids.IsEmpty() ?
				EVoxelAssetPartVoxelMode::VariableSize : EVoxelAssetPartVoxelMode::FixedGrid;
		}
		else if (SelectedKind == EVoxelAssetTreeKind::Clip)
		{
			auto& Layers = static_cast<FVoxelSelectedClipDetails*>(View)->Layers;
			for (const auto& Layer : static_cast<const FAnimationAuthoringClip*>(Binding.Source)->Layers)
				CopyLayerSettings(Layer, Layers.AddDefaulted_GetRef());
		}
		else if (SelectedKind == EVoxelAssetTreeKind::RuntimeIK)
		{
			const auto& Chain = *static_cast<const FVoxelAssetIKChain*>(Binding.Source);
			auto& Model = *static_cast<FVoxelSelectedIKDetails*>(View);
			Model.StartBone.Bone = Chain.StartBone;
			Model.EndBone.Bone = Chain.EndBone;
		}
	}
	SelectionDetails->SetStructureData(SelectionProjection);
	RefreshSelectionPreview();
}

void FVoxelAssetToolkit::CommitSelectionDetails(const FPropertyChangedEvent& Event)
{
	if (!CanEditSelectionDetails() || bRefreshing || bApplyingSelectionDetails || !Event.Property) return;
	const TGuardValue<bool> Applying(bApplyingSelectionDetails, true);
	// Replacing structure data detaches the current property nodes. Let Slate finish the edit first.
	ON_SCOPE_EXIT
	{
		if (bSelectionDetailsRefreshPending)
		{
			bSelectionDetailsRefreshPending = false;
			AsyncTask(ENamedThreads::GameThread, [Weak = TWeakPtr<FVoxelAssetToolkit>(SharedThis(this))]
			{
				if (const auto Editor = Weak.Pin()) Editor->RefreshSelectionDetails();
			});
		}
	};
	void* View = SelectionProjection->GetStructMemory();
	if (SelectionProjection->GetStruct() == FAnimationAuthoringKey::StaticStruct())
	{
		Operation->Edit.Key = *static_cast<const FAnimationAuthoringKey*>(View);
		SetKey();
		return;
	}
	if (SelectionDetailsKind != SelectedKind || SelectionDetailsId != SelectedId) return;
	const FName FieldName = Event.MemberProperty ? Event.MemberProperty->GetFName() : Event.Property->GetFName();
	if (SelectedKind == EVoxelAssetTreeKind::Part && FieldName == GET_MEMBER_NAME_CHECKED(FVoxelSelectedPartDetails, VoxelMode))
	{
		ApplyPartVoxelMode(static_cast<const FVoxelSelectedPartDetails*>(View)->VoxelMode == EVoxelAssetPartVoxelMode::VariableSize, SelectedId);
		return;
	}
	FVoxelAssetEdit Edit;
	const auto Binding = Resolve(Asset->Data, SelectedKind, SelectedId, &Edit);
	if (!Binding.Source || SelectionProjection->GetStruct() != Binding.ViewType) return;
	Edit.Type = Binding.Kind;
	Edit.Target = SelectedId;
	Binding.DomainType->CopyScriptStruct(Binding.Command, Binding.Source);
	CopyFields(*Binding.ViewType, View, *Binding.DomainType, Binding.Command, false);
	if (SelectedKind == EVoxelAssetTreeKind::Socket || SelectedKind == EVoxelAssetTreeKind::Collision)
	{
		const bool bSocket = SelectedKind == EVoxelAssetTreeKind::Socket;
		const FGuid Target = bSocket ? static_cast<const FVoxelSelectedSocketDetails*>(View)->Attachment.Target :
			static_cast<const FVoxelSelectedCollisionDetails*>(View)->Attachment.Target;
		const bool bBone = Asset->Data.Bones.ContainsByPredicate([Target](const auto& Bone) { return Bone.Id == Target; });
		(bSocket ? Edit.Socket.Bone : Edit.Collision.Bone) = bBone ? Target : FGuid();
		(bSocket ? Edit.Socket.Part : Edit.Collision.Part) = bBone ? FGuid() : Target;
	}
	else if (SelectedKind == EVoxelAssetTreeKind::RuntimeIK)
	{
		const auto& Model = *static_cast<const FVoxelSelectedIKDetails*>(View);
		Edit.RuntimeIKChain.StartBone = Model.StartBone.Bone;
		Edit.RuntimeIKChain.EndBone = Model.EndBone.Bone;
	}
	else if (SelectedKind == EVoxelAssetTreeKind::Clip)
	{
		TArray<FAnimationAuthoringLayer> Previous = MoveTemp(Edit.Clip.Layers);
		for (const auto& Metadata : static_cast<const FVoxelSelectedClipDetails*>(View)->Layers)
		{
			auto& Layer = Edit.Clip.Layers.AddDefaulted_GetRef();
			if (auto* Old = Previous.FindByPredicate([&Metadata](const auto& Item) { return Item.Id == Metadata.Id; }))
				Layer.Tracks = MoveTemp(Old->Tracks);
			CopyLayerSettings(Metadata, Layer);
		}
	}
	else if (SelectedKind == EVoxelAssetTreeKind::Reference && !Edit.Reference.Texture.IsNull() &&
		Edit.Reference.Texture != static_cast<const FVoxelAssetReference*>(Binding.Source)->Texture)
	{
		Edit.Reference.EmbeddedTexture = FAssetSourceTexture();
	}
	if (SelectedKind == EVoxelAssetTreeKind::Socket)
	{
		const FGuid PreviousRevision = Asset->Revision;
		const bool bWasDirty = Asset->GetOutermost()->IsDirty();
		const TGuardValue<bool> Guard(bRefreshing, true);
		FString Error;
		if (!FVoxelAssetEditing::CommitSocketDetails(*Asset, Edit.Socket, LOCTEXT("EditSocket", "Edit Voxel Socket"), Error))
		{
			Report(Error);
			SelectionDetailsRevision.Invalidate();
			bSelectionDetailsRefreshPending = true;
			return;
		}
		if (Asset->Revision != PreviousRevision)
		{
			SelectionDetailsRevision = Asset->Revision;
			if (OperationRevision == PreviousRevision)
			{
				OperationRevision = Asset->Revision;
				if (Operation->Edit.Socket.Id == Edit.Socket.Id)
				{
					Operation->Edit.Socket = Edit.Socket;
				}
			}
			if (!bWasDirty && AssetDetails)
			{
				AssetDetails->RequestForceRefresh();
			}
			SaveRecovery();
		}
		return;
	}
	TOptional<FVoxelAssetPresentationEdit> Presentation;
	if (const FProperty* Field = Binding.DomainType->FindPropertyByName(FieldName); Field && FVoxelAssetEditing::IsPresentationProperty(Edit.Type, *Field))
		Presentation.Emplace(FVoxelAssetPresentationEdit{Edit.Type, SelectedId, FieldName});
	// Scalar preview edits do not change the outliner or the shape of the selected Details structure.
	const bool bReuseDetails = FieldName == TEXT("LocalTransform") || FieldName == TEXT("Roughness") ||
		FieldName == TEXT("Metallic") || FieldName == TEXT("Emissive") || FieldName == TEXT("Color") ||
		FieldName == TEXT("ExtentCm") || FieldName == TEXT("SizeCm") || FieldName == TEXT("Solver") ||
		FieldName == TEXT("bIncludeInBuild");
	TFunction<void()> SyncSelectedField;
	if (bReuseDetails)
	{
		SyncSelectedField = [this, Kind = SelectedKind, Id = SelectedId, FieldName]
		{
			if (SelectedKind != Kind || SelectedId != Id || !SelectionProjection) return;
			const auto Current = Resolve(Asset->Data, Kind, Id);
			const FProperty* DomainField = Current.DomainType ? Current.DomainType->FindPropertyByName(FieldName) : nullptr;
			const FProperty* ViewField = SelectionProjection->GetStruct()->FindPropertyByName(FieldName);
			if (Current.Source && DomainField && ViewField && ViewField->SameType(DomainField))
			{
				ViewField->CopyCompleteValue(ViewField->ContainerPtrToValuePtr<void>(SelectionProjection->GetStructMemory()),
					DomainField->ContainerPtrToValuePtr<void>(Current.Source));
				SelectionDetailsRevision = Asset->Revision;
			}
		};
	}
	if (!ApplyEdits({MoveTemp(Edit)}, LOCTEXT("Commit", "Edit Voxel Asset Property"), false, MoveTemp(SyncSelectedField), Presentation, !bReuseDetails))
	{
		SelectionDetailsRevision.Invalidate();
		RefreshSelectionDetails();
	}
}

#undef LOCTEXT_NAMESPACE
