#include "Character/Outliner/SCharacterOutliner.h"

#include "Common/Asset/SAssetAuthoringOutliner.h"
#include "Common/Asset/AssetSocketModelPreview.h"
#include "Character/Asset/CharacterAsset.h"
#include "Character/Outliner/CharacterOutlinerReferenceDrag.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Styling/AppStyle.h"
#include "WHFrameworkEditorStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "CharacterOutliner"

namespace
{
	// Use a separate handle so dragging from the Outliner leaves the Details target selected.
	class SCharacterReferenceDragHandle final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SCharacterReferenceDragHandle) {}
			SLATE_ARGUMENT(TWeakObjectPtr<const UCharacterAsset>, Source)
			SLATE_ARGUMENT(ECharacterLocalReferenceKind, Kind)
			SLATE_ARGUMENT(FGuid, Entry)
			SLATE_ARGUMENT(FText, Label)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Source = InArgs._Source;
			Kind = InArgs._Kind;
			Entry = InArgs._Entry;
			Label = InArgs._Label;
			SetToolTipText(LOCTEXT("DragReference", "Drag to a matching reference field in Details"));
			SetCursor(EMouseCursor::GrabHand);
			ChildSlot
			[
				SNew(SBox).WidthOverride(18.0f).HeightOverride(16.0f).HAlign(HAlign_Center).VAlign(VAlign_Center)
				[SNew(SImage).Image(FAppStyle::GetBrush("Sequencer.SimpleView.DragHandleBoth")).Visibility(EVisibility::HitTestInvisible)]
			];
		}

		FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override
		{
			return Event.GetEffectingButton() == EKeys::LeftMouseButton
				? FReply::Handled().DetectDrag(SharedThis(this), EKeys::LeftMouseButton) : FReply::Unhandled();
		}

		FReply OnDragDetected(const FGeometry&, const FPointerEvent&) override
		{
			const UCharacterAsset* Asset = Source.Get();
			if (!Asset) return FReply::Unhandled();
			return FReply::Handled().BeginDragDrop(FCharacterOutlinerReferenceDrag::New(*Asset, Kind, Entry, Label));
		}

	private:
		TWeakObjectPtr<const UCharacterAsset> Source;
		ECharacterLocalReferenceKind Kind = ECharacterLocalReferenceKind::Material;
		FGuid Entry;
		FText Label;
	};
}

struct SCharacterOutliner::FItem
{
	EItem Type = EItem::None;
	FString Key;
	FText Label;
	FText Tooltip;
	FGuid SearchId;
	FName Bone;
	FGuid BoneId;
	FGuid MeshPart;
	FGuid Animation;
	ECharacterOutlinerAttachment Attachment = ECharacterOutlinerAttachment::None;
	FGuid AttachmentId;
	bool bLocked = false;
	int32 ImageIndex = INDEX_NONE;
	int32 MaterialIndex = INDEX_NONE;
	TWeakPtr<SInlineEditableTextBlock> RenameEditor;
	TArray<FItemPtr> Children;
};

void SCharacterOutliner::Construct(const FArguments& InArgs)
{
	ReadSelectedBone = InArgs._ReadSelectedBone;
	SelectBone = InArgs._SelectBone;
	ReadSelectedMeshPart = InArgs._ReadSelectedMeshPart;
	SelectMeshPart = InArgs._SelectMeshPart;
	SelectAnimation = InArgs._SelectAnimation;
	RemoveAnimation = InArgs._RemoveAnimation;
	NewBone = InArgs._NewBone;
	NewAnimation = InArgs._NewAnimation;
	ImportAnimation = InArgs._ImportAnimation;
	ReimportAnimation = InArgs._ReimportAnimation;
	AddReferenceImage = InArgs._AddReferenceImage;
	RemoveReferenceImage = InArgs._RemoveReferenceImage;
	SelectImage = InArgs._SelectImage;
	SelectMaterial = InArgs._SelectMaterial;
	ReadItemState = InArgs._ReadItemState;
	SetItemVisibility = InArgs._SetItemVisibility;
	RenameItem = InArgs._RenameItem;
	SelectAttachment = InArgs._SelectAttachment;
	AddAttachment = InArgs._AddAttachment;
	IsPoseUsed = InArgs._IsPoseUsed;
	PoseMenu = InArgs._PoseMenu;
	RemoveAttachment = InArgs._RemoveAttachment;

	const TSharedRef<SAssetAuthoringOutlinerTree<FItemPtr>> Hierarchy = SNew(SAssetAuthoringOutlinerTree<FItemPtr>)
		.TreeItemsSource(&Roots)
		.SelectionMode(ESelectionMode::SingleToggle)
		.ClearSelectionOnClick(true)
		.OnGenerateRow(this, &SCharacterOutliner::MakeRow)
		.OnGetChildren_Lambda([](FItemPtr Item, TArray<FItemPtr>& OutChildren) { OutChildren = Item->Children; })
		.OnSelectionChanged(this, &SCharacterOutliner::HandleSelection);
	Hierarchy->BuildMenu = [this](FItemPtr Item) { return MakeContextMenu(Item); };
	Hierarchy->MakeDeleteAction = [this](FItemPtr Item) { return MakeDeleteAction(Item); };
	Tree = Hierarchy;
	const TArray<FAssetOutlinerFilter> Filters = {
		{0, LOCTEXT("AllTypes", "All types")},
		{static_cast<int32>(EItem::MeshGroup), LOCTEXT("Meshes", "Meshes")},
		{static_cast<int32>(EItem::BoneGroup), LOCTEXT("Bones", "Bones")},
		{static_cast<int32>(EItem::AnimationGroup), LOCTEXT("Animations", "Animations")},
		{static_cast<int32>(EItem::MaterialGroup), LOCTEXT("Materials", "Materials")},
		{static_cast<int32>(EItem::SocketGroup), LOCTEXT("Sockets", "Sockets")},
		{static_cast<int32>(EItem::IKGroup), LOCTEXT("IKs", "IKs")},
		{static_cast<int32>(EItem::CollisionGroup), LOCTEXT("Collision", "Collision")},
		{static_cast<int32>(EItem::ImageGroup), LOCTEXT("Images", "Images")},
		{static_cast<int32>(EItem::PoseGroup), LOCTEXT("Poses", "Poses")}
	};
	ChildSlot
	[
		SAssignNew(OutlinerFrame, SAssetAuthoringOutliner)
			.Tree(Hierarchy)
			.Filters(Filters)
			.Search_Lambda([this] { return FText::FromString(Search); })
			.Filter_Lambda([this] { return static_cast<int32>(Filter); })
			.OnSearchChanged_Lambda([this](const FText& InText)
			{
				const FString NextSearch = InText.ToString();
				if (Search != NextSearch)
				{
					Search = NextSearch;
					if (Source) Refresh(*Source, Preview);
				}
			})
			.OnFilterChanged([this](int32 InFilter)
			{
				Filter = static_cast<EItem>(InFilter);
				if (Source) Refresh(*Source, Preview);
			})
	];
}

SCharacterOutliner::FItemPtr SCharacterOutliner::AddItem(TArray<FItemPtr>& OutItems, EItem InType, FString InKey, const FText& InLabel)
{
	FItemPtr Item = MakeShared<FItem>();
	Item->Type = InType;
	Item->Key = MoveTemp(InKey);
	Item->Label = InLabel;
	OutItems.Add(Item);
	Items.Add(Item->Key, Item);
	return Item;
}

void SCharacterOutliner::Refresh(const UCharacterAsset& InSource, const FCharacterSourceData* InPreview)
{
	const bool bSameSource = Source == &InSource;
	const bool bBeginningPreview = InPreview && !Preview;
	Source = &InSource;
	Preview = InPreview;
	const FCharacterSourceData& Data = Preview ? *Preview : Source->Data;
	if (!bSameSource)
	{
		ExpandedItems.Reset();
	}
	else if (!bTreeWasSearching)
	{
		SAssetAuthoringOutliner::VisitBranches(Roots, [this](const FItemPtr& Item)
		{
			if (!Item->Children.IsEmpty())
			{
				ExpandedItems.Add(Item->Key, Tree->IsItemExpanded(Item));
			}
		});
	}
	const TArray<FItemPtr> Selection = Tree->GetSelectedItems();
	const FString SelectedKey = bSameSource && !Selection.IsEmpty() ? Selection[0]->Key : FString();
	const bool bHadAnimationSelection = !Selection.IsEmpty() && Selection[0]->Type == EItem::Animation;
	Tree->ClearSelection();
	Tree->ClearExpandedItems();
	Roots.Reset();
	Items.Reset();

	const FItemPtr Meshes = AddItem(Roots, EItem::MeshGroup, TEXT("Meshes"), LOCTEXT("Meshes", "Meshes"));
	const FItemPtr Bones = AddItem(Roots, EItem::BoneGroup, TEXT("Bones"), LOCTEXT("Bones", "Bones"));
	if (Preview)
	{
		Meshes->Tooltip = FText::Format(LOCTEXT("PreviewGeometry", "Generated preview · {0} triangles"),
			FText::AsNumber(Data.Faces.Num()));
		Bones->Tooltip = LOCTEXT("PreviewBones", "Generated models contain geometry and materials. Add bones after applying the preview.");
	}
	const FItemPtr Animations = AddItem(Roots, EItem::AnimationGroup, TEXT("Animations"), LOCTEXT("Animations", "Animations"));
	const FItemPtr Materials = AddItem(Roots, EItem::MaterialGroup, TEXT("Materials"), LOCTEXT("Materials", "Materials"));
	const FItemPtr Sockets = AddItem(Roots, EItem::SocketGroup, TEXT("Sockets"), LOCTEXT("Sockets", "Sockets"));
	const FItemPtr IKs = AddItem(Roots, EItem::IKGroup, TEXT("IKs"), LOCTEXT("IKs", "IKs"));
	const FItemPtr Collision = AddItem(Roots, EItem::CollisionGroup, TEXT("Collision"), LOCTEXT("Collision", "Collision"));
	const FItemPtr Images = AddItem(Roots, EItem::ImageGroup, TEXT("Images"), LOCTEXT("Images", "Images"));
	const FItemPtr Poses = AddItem(Roots, EItem::PoseGroup, TEXT("Poses"), LOCTEXT("Poses", "Poses"));
	Sockets->Attachment = ECharacterOutlinerAttachment::Socket;
	IKs->Attachment = ECharacterOutlinerAttachment::IK;
	Collision->Attachment = ECharacterOutlinerAttachment::Collision;
	Poses->Attachment = ECharacterOutlinerAttachment::Pose;
	const auto AddRigItem = [this](const FItemPtr& Group, EItem Type, FGuid Id, FName Name, bool bLocked = false)
	{
		const FString Key = Group->Key + TEXT(":") + (Id.IsValid() ? Id.ToString() : FString::FromInt(Group->Children.Num()));
		const FItemPtr Item = AddItem(Group->Children, Type, Key, FText::FromName(Name));
		Item->Attachment = Group->Attachment;
		Item->AttachmentId = Id;
		Item->SearchId = Id;
		Item->bLocked = bLocked;
	};
	for (const FVoxelAssetSocket& Socket : Source->Data.Sockets) AddRigItem(Sockets, EItem::Socket, Socket.Id, Socket.Name, Socket.bLocked);
	for (const FVoxelAssetIKChain& Chain : Source->Data.RuntimeIKChains) AddRigItem(IKs, EItem::IK, Chain.Id, Chain.Goal, Chain.bLocked);
	for (const FVoxelAssetCollision& Shape : Source->Data.Collision) AddRigItem(Collision, EItem::Collision, Shape.Id, Shape.Name, Shape.bLocked);
	for (const FVoxelAssetPose& Pose : Source->Data.Poses) AddRigItem(Poses, EItem::Pose, Pose.Id, Pose.Name);
	AddMeshes(Meshes, Data);
	AddBones(Bones, Data);
	for (const FAnimationAuthoringClip& Clip : Source->Data.Animations)
	{
		const FItemPtr Item = AddItem(Animations->Children, EItem::Animation, TEXT("Animation:") + Clip.Id.ToString(), FText::FromName(Clip.Name));
		Item->Animation = Clip.Id;
		Item->SearchId = Clip.Id;
		Item->Tooltip = FText::Format(LOCTEXT("AnimationDescription", "{0} frames · {1} FPS"),
			FText::AsNumber(Clip.NumFrames), FText::AsNumber(Clip.FrameRate));
	}
	for (int32 Index = 0; Index < Data.Materials.Num(); ++Index)
	{
		const FCharacterSourceMaterial& Material = Data.Materials[Index];
		const FText Name = Material.Name.IsNone() ? LOCTEXT("UnnamedMaterial", "Unnamed Material") : FText::FromName(Material.Name);
		const FItemPtr Item = AddItem(Materials->Children, EItem::Material, FString::Printf(TEXT("Material:%d"), Index), Name);
		Item->MaterialIndex = Index;
		Item->SearchId = Material.Id;
		Item->Tooltip = FText::Format(LOCTEXT("MaterialSlot", "Material Slot {0}"), FText::AsNumber(Index));
	}
	for (int32 Index = 0; Index < Data.Textures.Num(); ++Index)
	{
		AddImage(Data.Textures[Index], Index, EItem::Texture, Images);
	}
	for (int32 Index = 0; Index < Source->ReferenceImages.Num(); ++Index)
	{
		AddImage(Source->ReferenceImages[Index], Index, EItem::Reference, Images);
	}

	SAssetAuthoringOutliner::FilterBranches(Roots, Search, static_cast<int32>(Filter),
		[](const FItemPtr& Item) { return static_cast<int32>(Item->Type); },
		[](const FItemPtr& Item) { return Item->SearchId; });
	bTreeWasSearching = !Search.IsEmpty();
	VisibleItems.Reset();
	Tree->RequestTreeRefresh();
	SAssetAuthoringOutliner::VisitBranches(Roots, [this](const FItemPtr& Item)
	{
		VisibleItems.Add(Item->Key);
		const bool* bWasExpanded = ExpandedItems.Find(Item->Key);
		if (!Item->Children.IsEmpty() && (bTreeWasSearching || (bWasExpanded && *bWasExpanded)))
		{
			Tree->SetItemExpansion(Item, true);
		}
	});
	if (bBeginningPreview && VisibleItems.Contains(Meshes->Key))
	{
		Tree->SetItemExpansion(Meshes, true);
	}
	const FGuid MeshPart = ReadSelectedMeshPart ? ReadSelectedMeshPart() : FGuid();
	const FItemPtr* Selected = Items.Find(SelectedKey);
	if (!Selected && !bHadAnimationSelection && MeshPart.IsValid()) Selected = Items.Find(TEXT("Part:") + MeshPart.ToString());
	const FName SelectedBone = ReadSelectedBone ? ReadSelectedBone() : NAME_None;
	if (!Selected && !bHadAnimationSelection && !SelectedBone.IsNone())
	{
		for (const TPair<FString, FItemPtr>& Entry : Items)
		{
			if (Entry.Value->Type == EItem::Bone && Entry.Value->Bone == SelectedBone)
			{
				Selected = &Entry.Value;
				break;
			}
		}
	}
	if (Selected && VisibleItems.Contains((*Selected)->Key))
	{
		Tree->SetSelection(*Selected, ESelectInfo::Direct);
	}
	else if (!Selection.IsEmpty())
	{
		HandleSelection(nullptr, ESelectInfo::OnMouseClick);
	}
}

void SCharacterOutliner::AddMeshes(const FItemPtr& Group, const FCharacterSourceData& Data)
{
	if (Data.Faces.IsEmpty()) return;
	if (Data.Parts.IsEmpty())
	{
		const FItemPtr Mesh = AddItem(Group->Children, EItem::Mesh, TEXT("SourceMesh"), LOCTEXT("SourceMesh", "Source Mesh"));
		TSet<int32> MaterialSlots;
		for (const FCharacterSourceFace& Face : Data.Faces)
		{
			MaterialSlots.Add(Face.Material);
		}
		TArray<int32> SortedSlots = MaterialSlots.Array();
		SortedSlots.Sort();
		for (const int32 Slot : SortedSlots)
		{
			const FText Name = Data.Materials.IsValidIndex(Slot) && !Data.Materials[Slot].Name.IsNone()
				? FText::FromName(Data.Materials[Slot].Name)
				: FText::Format(LOCTEXT("SourceSection", "Material Slot {0}"), FText::AsNumber(Slot));
			AddItem(Mesh->Children, EItem::Section, FString::Printf(TEXT("SourceSection:%d"), Slot), Name);
		}
		return;
	}

	TArray<FItemPtr> PartItems;
	PartItems.Reserve(Data.Parts.Num());
	for (int32 Index = 0; Index < Data.Parts.Num(); ++Index)
	{
		const FCharacterSourceMeshPart& Part = Data.Parts[Index];
		const bool bSection = Part.Kind == ECharacterSourceMeshPartKind::Section;
		TArray<FItemPtr>& Siblings = PartItems.IsValidIndex(Part.Parent) ? PartItems[Part.Parent]->Children : Group->Children;
		const FText Name = Part.Name.IsNone() ? (bSection ? LOCTEXT("UnnamedSection", "Unnamed Section") : LOCTEXT("UnnamedMesh", "Unnamed Mesh"))
			: FText::FromName(Part.Name);
		const FItemPtr Item = AddItem(Siblings, bSection ? EItem::Section : EItem::Mesh,
			TEXT("Part:") + (Part.Id.IsValid() ? Part.Id.ToString() : FString::FromInt(Index)), Name);
		Item->MeshPart = Part.Id;
		Item->SearchId = Part.Id;
		if (Data.Materials.IsValidIndex(Part.Material))
		{
			Item->Tooltip = FText::Format(LOCTEXT("PartMaterial", "Material · {0}"), FText::FromName(Data.Materials[Part.Material].Name));
		}
		PartItems.Add(Item);
	}
}

void SCharacterOutliner::AddBones(const FItemPtr& Group, const FCharacterSourceData& Data)
{
	TArray<FItemPtr> BoneItems;
	BoneItems.Reserve(Data.Bones.Num());
	for (const FCharacterSourceBone& Bone : Data.Bones)
	{
		TArray<FItemPtr>& Siblings = BoneItems.IsValidIndex(Bone.Parent) ? BoneItems[Bone.Parent]->Children : Group->Children;
		FItemPtr Item = AddItem(Siblings, EItem::Bone, TEXT("Bone:") + (Bone.Id.IsValid() ? Bone.Id.ToString() : Bone.Name.ToString()), FText::FromName(Bone.Name));
		Item->Bone = Bone.Name;
		Item->BoneId = Bone.Id;
		Item->SearchId = Bone.Id;
		BoneItems.Add(MoveTemp(Item));
	}
}

void SCharacterOutliner::AddImage(const FAssetSourceTexture& Image, int32 Index, EItem InType, const FItemPtr& Group)
{
	const bool bReference = InType == EItem::Reference;
	const FText Name = Image.Name.IsNone() ? LOCTEXT("UnnamedImage", "Unnamed Image") : FText::FromName(Image.Name);
	const FString Key = FString(bReference ? TEXT("Reference:") : TEXT("Texture:")) + FString::FromInt(Index);
	const FItemPtr Item = AddItem(Group->Children, InType, Key, Name);
	Item->ImageIndex = Index;
	Item->SearchId = Image.Id;
	Item->Tooltip = FText::Format(bReference ? LOCTEXT("ReferenceImage", "Reference Image · {0} × {1}") : LOCTEXT("ModelTexture", "Model Texture · {0} × {1}"),
		FText::AsNumber(Image.Width), FText::AsNumber(Image.Height));
}

TSharedRef<ITableRow> SCharacterOutliner::MakeRow(FItemPtr Item, const TSharedRef<STableViewBase>& Owner)
{
	EAssetOutlinerIcon Icon = EAssetOutlinerIcon::None;
	switch (Item->Type)
	{
	case EItem::MeshGroup:
	case EItem::Mesh:
	case EItem::Section: Icon = EAssetOutlinerIcon::Mesh; break;
	case EItem::BoneGroup:
	case EItem::Bone: Icon = EAssetOutlinerIcon::Bone; break;
	case EItem::AnimationGroup:
	case EItem::Animation: Icon = EAssetOutlinerIcon::Animation; break;
	case EItem::MaterialGroup:
	case EItem::Material: Icon = EAssetOutlinerIcon::Material; break;
	case EItem::ImageGroup:
	case EItem::Texture:
	case EItem::Reference: Icon = EAssetOutlinerIcon::Image; break;
	case EItem::SocketGroup:
	case EItem::Socket: Icon = EAssetOutlinerIcon::Socket; break;
	case EItem::CollisionGroup:
	case EItem::Collision: Icon = EAssetOutlinerIcon::Collision; break;
	case EItem::PoseGroup:
	case EItem::Pose: Icon = EAssetOutlinerIcon::Pose; break;
	default: break;
	}
	const bool bGroup = Item->Type >= EItem::MeshGroup && Item->Type <= EItem::PoseGroup;
	const FSlateBrush* Brush = Item->Attachment == ECharacterOutlinerAttachment::IK
		? FWHFrameworkEditorStyle::Get().GetBrush("VoxelAsset.IK") : SAssetAuthoringOutliner::GetIcon(Icon);
	TSharedRef<SWidget> Actions = SNullWidget::NullWidget;
	TSharedPtr<SInlineEditableTextBlock> EditableLabel;
	if (const TOptional<FCharacterOutlinerItemKey> ItemKey = GetItemKey(*Item); !Preview && ItemKey.IsSet())
	{
		const FCharacterOutlinerItemKey Key = ItemKey.GetValue();
		const bool bCanHide = SetItemVisibility &&
			(Key.Type == ECharacterOutlinerItemType::Part || Key.Type == ECharacterOutlinerItemType::ReferenceImage);
		const auto ReadState = [this, Key]
		{
			return ReadItemState ? ReadItemState(Key) : FCharacterOutlinerItemState();
		};
		const FCharacterOutlinerItemState State = ReadState();
		if (RenameItem && State.bCanEdit && !State.bLocked)
		{
			EditableLabel = SAssetAuthoringOutliner::MakeRenameEditor(Item->Label,
				TAttribute<bool>::CreateLambda([ReadState]
				{
					const FCharacterOutlinerItemState Current = ReadState();
					return !Current.bCanEdit || Current.bLocked;
				}),
				[Rename = RenameItem, Key](FName Name, FText& Error, bool bCommit) { return Rename(Key, Name, Error, bCommit); });
			Item->RenameEditor = EditableLabel;
		}
		Actions = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.Visibility(bCanHide ? EVisibility::Visible : EVisibility::Collapsed)
				.IsEnabled_Lambda([ReadState]
				{
					const FCharacterOutlinerItemState State = ReadState();
					return State.bCanEdit && !State.bLocked;
				})
				.ToolTipText_Lambda([ReadState]
				{
					return ReadState().bVisible ? LOCTEXT("HideTreeItem", "Hide") : LOCTEXT("ShowTreeItem", "Show");
				})
				.OnClicked_Lambda([this, Key, ReadState]
				{
					SetItemVisibility(Key, !ReadState().bVisible);
					return FReply::Handled();
				})
				[
					SNew(SImage).Image_Lambda([ReadState]
					{
						return FAppStyle::GetBrush(ReadState().bVisible ? "Level.VisibleIcon16x" : "Level.NotVisibleIcon16x");
					})
				]
			];
	}
	if (Source && Item->Type == EItem::Bone && Item->BoneId.IsValid())
	{
		Actions = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[MakeAssetBoneDragHandle(*Source, Item->BoneId, Item->Label)]
			+ SHorizontalBox::Slot().AutoWidth()[Actions];
	}
	else if ((Item->Type == EItem::Material || Item->Type == EItem::Texture) && Item->SearchId.IsValid())
	{
		Actions = SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SCharacterReferenceDragHandle)
				.Source(TWeakObjectPtr<const UCharacterAsset>(Source))
				.Kind(Item->Type == EItem::Material ? ECharacterLocalReferenceKind::Material : ECharacterLocalReferenceKind::ModelTexture)
				.Entry(Item->SearchId)
				.Label(Item->Label)
			]
			+ SHorizontalBox::Slot().AutoWidth()[Actions];
	}
	return SNew(SAssetAuthoringOutlinerRow<FItemPtr>, Owner, bGroup)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1)
		[
			SAssetAuthoringOutliner::MakeRowContent(Brush, Item->Label, bGroup, Item->Tooltip, Actions, EditableLabel)
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4, 0)
		[
			SNew(STextBlock).Text(LOCTEXT("PoseInUse", "In Use"))
			.Visibility_Lambda([this, Item]
			{
				return Item->Attachment == ECharacterOutlinerAttachment::Pose && Item->AttachmentId.IsValid() &&
					IsPoseUsed && IsPoseUsed(Item->AttachmentId) ? EVisibility::Visible : EVisibility::Collapsed;
			})
		]
	];
}

TOptional<FCharacterOutlinerItemKey> SCharacterOutliner::GetItemKey(const FItem& Item)
{
	FCharacterOutlinerItemKey Key;
	switch (Item.Type)
	{
	case EItem::Mesh:
	case EItem::Section:
		Key = {ECharacterOutlinerItemType::Part, Item.MeshPart};
		break;
	case EItem::Bone:
		Key = {ECharacterOutlinerItemType::Bone, Item.BoneId};
		break;
	case EItem::Animation:
		Key = {ECharacterOutlinerItemType::Animation, Item.Animation};
		break;
	case EItem::Socket:
		Key = {ECharacterOutlinerItemType::Socket, Item.AttachmentId};
		break;
	case EItem::IK:
		Key = {ECharacterOutlinerItemType::IK, Item.AttachmentId};
		break;
	case EItem::Collision:
		Key = {ECharacterOutlinerItemType::Collision, Item.AttachmentId};
		break;
	case EItem::Reference:
		Key = {ECharacterOutlinerItemType::ReferenceImage, FGuid(), Item.ImageIndex};
		break;
	case EItem::Texture:
		Key = {ECharacterOutlinerItemType::Texture, FGuid(), Item.ImageIndex};
		break;
	case EItem::Material:
		Key = {ECharacterOutlinerItemType::Material, FGuid(), Item.MaterialIndex};
		break;
	case EItem::Pose:
		Key = {ECharacterOutlinerItemType::Pose, Item.AttachmentId};
		break;
	default:
		return {};
	}
	if (Key.Id.IsValid() || Key.ImageIndex != INDEX_NONE)
	{
		return Key;
	}
	return {};
}

void SCharacterOutliner::HandleSelection(FItemPtr Item, ESelectInfo::Type Selection)
{
	if (Selection == ESelectInfo::Direct || !Source || Preview) return;
	if (Item && Item->MeshPart.IsValid() && SelectMeshPart)
	{
		SelectMeshPart(Item->MeshPart);
		return;
	}
	const bool bAnimation = Item && Item->Type == EItem::Animation;
	const bool bWasPoseSelected = bPoseSelected;
	bPoseSelected = Item && Item->Attachment == ECharacterOutlinerAttachment::Pose;
	if (!bAnimation && !bPoseSelected && !(bWasPoseSelected && !Item) && SelectAnimation)
	{
		SelectAnimation(FGuid());
	}
	if (SelectMeshPart) SelectMeshPart(FGuid());
	if (SelectAttachment) SelectAttachment(Item ? Item->Attachment : ECharacterOutlinerAttachment::None, Item ? Item->AttachmentId : FGuid());
	if (SelectImage)
	{
		const bool bReference = Item && Item->Type == EItem::Reference && Source->ReferenceImages.IsValidIndex(Item->ImageIndex);
		const bool bTexture = Item && Item->Type == EItem::Texture && Source->Data.Textures.IsValidIndex(Item->ImageIndex);
		SelectImage(bReference, bReference || bTexture ? Item->ImageIndex : INDEX_NONE);
	}
	if (bAnimation && SelectAnimation)
	{
		SelectAnimation(Item->Animation);
	}
	if (SelectMaterial)
	{
		SelectMaterial(Item ? Item->MaterialIndex : INDEX_NONE);
	}
	if (SelectBone && !bAnimation)
	{
		SelectBone(Item && Item->Type == EItem::Bone ? Item->Bone : NAME_None);
	}
}

TSharedPtr<SWidget> SCharacterOutliner::MakeContextMenu(FItemPtr Item)
{
	if (!Item || !Source || Preview) return nullptr;
	FMenuBuilder Menu(true, nullptr);
	SAssetAuthoringOutliner::AddRenameAction(Menu, Item->RenameEditor);
	if ((Item->Type == EItem::BoneGroup || Item->Type == EItem::Bone) && NewBone.ExecuteAction.IsBound())
	{
		Menu.AddMenuEntry(LOCTEXT("NewBone", "New Bone"), LOCTEXT("NewBoneTip", "Add a bone to the source skeleton."), FSlateIcon(), NewBone);
		return Menu.MakeWidget();
	}
	if (Item->Attachment != ECharacterOutlinerAttachment::None)
	{
		const bool bGroup = Item->Type >= EItem::MeshGroup && Item->Type <= EItem::PoseGroup;
		if (bGroup && AddAttachment)
		{
			FText Label;
			switch (Item->Attachment)
			{
			case ECharacterOutlinerAttachment::Socket: Label = LOCTEXT("NewSocket", "New Socket"); break;
			case ECharacterOutlinerAttachment::IK: Label = LOCTEXT("NewIK", "New IK"); break;
			case ECharacterOutlinerAttachment::Collision: Label = LOCTEXT("NewCollision", "New Collision"); break;
			case ECharacterOutlinerAttachment::Pose: Label = LOCTEXT("NewPose", "New Pose"); break;
			default: return nullptr;
			}
			Menu.AddMenuEntry(Label, FText::GetEmpty(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this, Type = Item->Attachment] { AddAttachment(Type); })));
			return Menu.MakeWidget();
		}
		if (Item->Attachment == ECharacterOutlinerAttachment::Pose && PoseMenu)
		{
			PoseMenu(Menu, Item->AttachmentId);
		}
		const FUIAction Delete = MakeDeleteAction(Item);
		if (Delete.ExecuteAction.IsBound())
		{
			SAssetAuthoringOutliner::AddCommandAction(Menu, FGenericCommands::Get().Delete, Delete);
			return Menu.MakeWidget();
		}
		return Item->RenameEditor.IsValid() ? Menu.MakeWidget() : TSharedPtr<SWidget>();
	}
	if (Item->Type == EItem::AnimationGroup)
	{
		if (NewAnimation.ExecuteAction.IsBound())
		{
			Menu.AddMenuEntry(LOCTEXT("NewAnimation", "New Animation"), LOCTEXT("NewAnimationTip", "Create an animation from the reference pose."),
				FSlateIcon(), NewAnimation);
		}
		if (ImportAnimation)
		{
			Menu.AddMenuEntry(LOCTEXT("ImportAnimation", "Import FBX Animation…"), FText::GetEmpty(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this] { ImportAnimation(); })));
		}
		if (SelectAnimation)
		{
			Menu.AddMenuEntry(LOCTEXT("ReferencePose", "Reference Pose"), FText::GetEmpty(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this]
				{
					Tree->ClearSelection();
					HandleSelection(nullptr, ESelectInfo::OnMouseClick);
				})));
		}
		return Menu.MakeWidget();
	}
	if (Item->Type == EItem::Animation)
	{
		const FCharacterAnimationFile* File = Source->AnimationFiles.FindByPredicate(
			[&Item](const FCharacterAnimationFile& Entry) { return Entry.Clips.Contains(Item->Animation); });
		if (File && ReimportAnimation)
		{
			Menu.AddMenuEntry(LOCTEXT("ReimportAnimation", "Reimport Source FBX"), FText::FromString(File->Filename), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this, Filename = File->Filename] { ReimportAnimation(Filename); })));
		}
		const FUIAction Delete = MakeDeleteAction(Item);
		if (Delete.ExecuteAction.IsBound())
		{
			SAssetAuthoringOutliner::AddCommandAction(Menu, FGenericCommands::Get().Delete, Delete, {},
				LOCTEXT("RemoveAnimationTip", "Remove this animation from the character source."));
		}
		return Menu.MakeWidget();
	}
	if (Item->Type == EItem::ImageGroup && AddReferenceImage)
	{
		Menu.AddMenuEntry(LOCTEXT("AddReferenceImage", "Add Reference Image…"), FText::GetEmpty(), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSPLambda(this, [this] { AddReferenceImage(); })));
		return Menu.MakeWidget();
	}
	if (Item->Type == EItem::Reference && RemoveReferenceImage)
	{
		const FUIAction Delete = MakeDeleteAction(Item);
		if (Delete.ExecuteAction.IsBound())
		{
			SAssetAuthoringOutliner::AddCommandAction(Menu, FGenericCommands::Get().Delete, Delete,
				LOCTEXT("RemoveReferenceImage", "Remove Reference Image"));
		}
		return Menu.MakeWidget();
	}
	return Item->RenameEditor.IsValid() ? Menu.MakeWidget() : TSharedPtr<SWidget>();
}

FUIAction SCharacterOutliner::MakeDeleteAction(FItemPtr Item)
{
	if (!Item || !Source || Preview)
	{
		return {};
	}
	const TOptional<FCharacterOutlinerItemKey> Key = GetItemKey(*Item);
	const FCharacterOutlinerItemState State = Key.IsSet() && ReadItemState
		? ReadItemState(Key.GetValue()) : FCharacterOutlinerItemState{true, Item->bLocked};
	if (!State.bCanEdit || State.bLocked)
	{
		return {};
	}
	if (Item->Attachment != ECharacterOutlinerAttachment::None && Item->AttachmentId.IsValid() && RemoveAttachment)
	{
		return FUIAction(FExecuteAction::CreateSPLambda(this, [this, Type = Item->Attachment, Id = Item->AttachmentId]
		{
			RemoveAttachment(Type, Id);
		}));
	}
	if (Item->Type == EItem::Animation && RemoveAnimation)
	{
		return FUIAction(FExecuteAction::CreateSPLambda(this, [this, Id = Item->Animation] { RemoveAnimation(Id); }));
	}
	if (Item->Type == EItem::Reference && RemoveReferenceImage && Source->ReferenceImages.IsValidIndex(Item->ImageIndex))
	{
		return FUIAction(FExecuteAction::CreateSPLambda(this, [this, Index = Item->ImageIndex]
		{
			const TArray<FItemPtr> Selection = Tree->GetSelectedItems();
			if (!Selection.IsEmpty() && Selection[0]->Type == EItem::Reference && Selection[0]->ImageIndex >= Index)
			{
				Tree->ClearSelection();
			}
			RemoveReferenceImage(Index);
		}));
	}
	return {};
}

void SCharacterOutliner::SelectReferenceImage(int32 InIndex)
{
	if (!Source || !Source->ReferenceImages.IsValidIndex(InIndex)) return;
	RevealItem(FString::Printf(TEXT("Reference:%d"), InIndex), TEXT("Images"), ESelectInfo::OnMouseClick);
}

void SCharacterOutliner::SelectAnimationClip(FGuid Id)
{
	if (Id.IsValid()) RevealItem(TEXT("Animation:") + Id.ToString(), TEXT("Animations"), ESelectInfo::OnMouseClick);
}

void SCharacterOutliner::SelectBoneInTree(FName Name)
{
	if (!Source) return;
	const TArray<FCharacterSourceBone>& Bones = Source->Data.Bones;
	const int32 Index = Bones.IndexOfByPredicate([Name](const FCharacterSourceBone& Bone) { return Bone.Name == Name; });
	if (!Bones.IsValidIndex(Index)) return;
	const auto BoneKey = [](const FCharacterSourceBone& Bone)
	{
		return TEXT("Bone:") + (Bone.Id.IsValid() ? Bone.Id.ToString() : Bone.Name.ToString());
	};
	TArray<FString> Ancestors;
	for (int32 Child = Index; Bones.IsValidIndex(Bones[Child].Parent) && Bones[Child].Parent < Child;)
	{
		Child = Bones[Child].Parent;
		Ancestors.Add(BoneKey(Bones[Child]));
	}
	RevealItem(BoneKey(Bones[Index]), TEXT("Bones"), ESelectInfo::OnMouseClick, Ancestors);
}

void SCharacterOutliner::SelectAttachmentInTree(ECharacterOutlinerAttachment Type, FGuid Id)
{
	if (!Id.IsValid()) return;
	FString Group;
	switch (Type)
	{
	case ECharacterOutlinerAttachment::Socket: Group = TEXT("Sockets"); break;
	case ECharacterOutlinerAttachment::IK: Group = TEXT("IKs"); break;
	case ECharacterOutlinerAttachment::Collision: Group = TEXT("Collision"); break;
	case ECharacterOutlinerAttachment::Pose: Group = TEXT("Poses"); break;
	default: return;
	}
	RevealItem(Group + TEXT(":") + Id.ToString(), Group, ESelectInfo::OnMouseClick);
}

void SCharacterOutliner::SelectMeshPartInTree(FGuid Id)
{
	if (Id.IsValid())
	{
		RevealItem(TEXT("Part:") + Id.ToString(), TEXT("Meshes"), ESelectInfo::Direct);
		if (!Source || !Items.Contains(TEXT("Part:") + Id.ToString())) return;
		int32 Index = Source->Data.Parts.IndexOfByPredicate([Id](const FCharacterSourceMeshPart& Part) { return Part.Id == Id; });
		while (Source->Data.Parts.IsValidIndex(Index))
		{
			const int32 Parent = Source->Data.Parts[Index].Parent;
			if (!Source->Data.Parts.IsValidIndex(Parent) || Parent >= Index) break;
			if (const FItemPtr* Item = Items.Find(TEXT("Part:") + Source->Data.Parts[Parent].Id.ToString()))
			{
				Tree->SetItemExpansion(*Item, true);
			}
			Index = Parent;
		}
	}
	else if (Tree)
	{
		Tree->ClearSelection();
	}
}

void SCharacterOutliner::RevealItem(const FString& Key, const FString& GroupKey, ESelectInfo::Type Selection, TConstArrayView<FString> Ancestors)
{
	if (!Source || !Items.Contains(Key)) return;
	if (!VisibleItems.Contains(Key))
	{
		Search.Reset();
		Filter = EItem::None;
		if (OutlinerFrame) OutlinerFrame->SetSearchText(FText::GetEmpty());
		Refresh(*Source);
	}
	const FItemPtr Item = Items.FindRef(Key);
	if (!Item) return;
	Tree->SetItemExpansion(Items.FindChecked(GroupKey), true);
	for (int32 Index = Ancestors.Num() - 1; Index >= 0; --Index)
	{
		if (const FItemPtr Ancestor = Items.FindRef(Ancestors[Index]))
		{
			Tree->SetItemExpansion(Ancestor, true);
		}
	}
	Tree->SetSelection(Item, Selection);
	Tree->RequestScrollIntoView(Item);
}

#undef LOCTEXT_NAMESPACE
