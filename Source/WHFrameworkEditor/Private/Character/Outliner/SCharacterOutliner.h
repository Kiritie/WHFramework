#pragma once

#include "CoreMinimal.h"
#include "Framework/Commands/UIAction.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/STreeView.h"

class FMenuBuilder;
class UCharacterAsset;
class SAssetAuthoringOutliner;
struct FAssetSourceTexture;
struct FCharacterSourceData;

enum class ECharacterOutlinerAttachment : uint8
{
	None,
	Socket,
	IK,
	Collision,
	Pose
};

enum class ECharacterOutlinerItemType : uint8
{
	Part,
	Bone,
	Animation,
	Socket,
	IK,
	Collision,
	ReferenceImage,
	Texture,
	Material,
	Pose
};

struct FCharacterOutlinerItemKey
{
	ECharacterOutlinerItemType Type = ECharacterOutlinerItemType::Part;
	FGuid Id;
	int32 ImageIndex = INDEX_NONE;
};

struct FCharacterOutlinerItemState
{
	bool bVisible = true;
	bool bLocked = false;
	bool bCanEdit = true;
};

class SCharacterOutliner final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SCharacterOutliner) {}
		SLATE_ARGUMENT(TFunction<FName()>, ReadSelectedBone)
		SLATE_ARGUMENT(TFunction<void(FName)>, SelectBone)
		SLATE_ARGUMENT(TFunction<FGuid()>, ReadSelectedMeshPart)
		SLATE_ARGUMENT(TFunction<void(FGuid)>, SelectMeshPart)
		SLATE_ARGUMENT(TFunction<void(FGuid)>, SelectAnimation)
		SLATE_ARGUMENT(TFunction<void(FGuid)>, RemoveAnimation)
		SLATE_ARGUMENT(FUIAction, NewBone)
		SLATE_ARGUMENT(FUIAction, NewAnimation)
		SLATE_ARGUMENT(TFunction<void()>, ImportAnimation)
		SLATE_ARGUMENT(TFunction<void(const FString&)>, ReimportAnimation)
		SLATE_ARGUMENT(TFunction<void()>, AddReferenceImage)
		SLATE_ARGUMENT(TFunction<void(int32)>, RemoveReferenceImage)
		SLATE_ARGUMENT(TFunction<void(bool, int32)>, SelectImage)
		SLATE_ARGUMENT(TFunction<void(int32)>, SelectMaterial)
		SLATE_ARGUMENT(TFunction<FCharacterOutlinerItemState(const FCharacterOutlinerItemKey&)>, ReadItemState)
		SLATE_ARGUMENT(TFunction<void(const FCharacterOutlinerItemKey&, bool)>, SetItemVisibility)
		SLATE_ARGUMENT(TFunction<bool(const FCharacterOutlinerItemKey&, FName, FText&, bool)>, RenameItem)
		SLATE_ARGUMENT(TFunction<void(ECharacterOutlinerAttachment, FGuid)>, SelectAttachment)
		SLATE_ARGUMENT(TFunction<void(ECharacterOutlinerAttachment)>, AddAttachment)
		SLATE_ARGUMENT(TFunction<bool(FGuid)>, IsPoseUsed)
		SLATE_ARGUMENT(TFunction<void(FMenuBuilder&, FGuid)>, PoseMenu)
		SLATE_ARGUMENT(TFunction<void(ECharacterOutlinerAttachment, FGuid)>, RemoveAttachment)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void Refresh(const UCharacterAsset& InSource, const FCharacterSourceData* InPreview = nullptr);
	void SelectReferenceImage(int32 InIndex);
	void SelectAnimationClip(FGuid Id);
	void SelectBoneInTree(FName Name);
	void SelectMeshPartInTree(FGuid Id);
	void SelectAttachmentInTree(ECharacterOutlinerAttachment Type, FGuid Id);

private:
	enum class EItem : uint8
	{
		None = 0,
		MeshGroup,
		BoneGroup,
		AnimationGroup,
		MaterialGroup,
		SocketGroup,
		IKGroup,
		CollisionGroup,
		ImageGroup,
		PoseGroup,
		Mesh,
		Section,
		Bone,
		Animation,
		Material,
		Texture,
		Reference,
		Socket,
		IK,
		Collision,
		Pose
	};

	struct FItem;
	using FItemPtr = TSharedPtr<FItem>;

	FItemPtr AddItem(TArray<FItemPtr>& OutItems, EItem InType, FString InKey, const FText& InLabel);
	void AddMeshes(const FItemPtr& Group, const FCharacterSourceData& Data);
	void AddBones(const FItemPtr& Group, const FCharacterSourceData& Data);
	void AddImage(const FAssetSourceTexture& Image, int32 Index, EItem InType, const FItemPtr& Group);
	static TOptional<FCharacterOutlinerItemKey> GetItemKey(const FItem& Item);
	TSharedRef<ITableRow> MakeRow(FItemPtr Item, const TSharedRef<STableViewBase>& Owner);
	void HandleSelection(FItemPtr Item, ESelectInfo::Type Selection);
	TSharedPtr<SWidget> MakeContextMenu(FItemPtr Item);
	FUIAction MakeDeleteAction(FItemPtr Item);
	void RevealItem(const FString& Key, const FString& GroupKey, ESelectInfo::Type Selection, TConstArrayView<FString> Ancestors = {});

	const UCharacterAsset* Source = nullptr;
	const FCharacterSourceData* Preview = nullptr;
	TArray<FItemPtr> Roots;
	TMap<FString, FItemPtr> Items;
	TMap<FString, bool> ExpandedItems;
	TSet<FString> VisibleItems;
	FString Search;
	EItem Filter = EItem::None;
	bool bTreeWasSearching = false;
	TSharedPtr<STreeView<FItemPtr>> Tree;
	TSharedPtr<SAssetAuthoringOutliner> OutlinerFrame;
	TFunction<FName()> ReadSelectedBone;
	TFunction<void(FName)> SelectBone;
	TFunction<FGuid()> ReadSelectedMeshPart;
	TFunction<void(FGuid)> SelectMeshPart;
	TFunction<void(FGuid)> SelectAnimation;
	TFunction<void(FGuid)> RemoveAnimation;
	FUIAction NewBone;
	FUIAction NewAnimation;
	TFunction<void()> ImportAnimation;
	TFunction<void(const FString&)> ReimportAnimation;
	TFunction<void()> AddReferenceImage;
	TFunction<void(int32)> RemoveReferenceImage;
	TFunction<void(bool, int32)> SelectImage;
	TFunction<void(int32)> SelectMaterial;
	TFunction<FCharacterOutlinerItemState(const FCharacterOutlinerItemKey&)> ReadItemState;
	TFunction<void(const FCharacterOutlinerItemKey&, bool)> SetItemVisibility;
	TFunction<bool(const FCharacterOutlinerItemKey&, FName, FText&, bool)> RenameItem;
	TFunction<void(ECharacterOutlinerAttachment, FGuid)> SelectAttachment;
	TFunction<void(ECharacterOutlinerAttachment)> AddAttachment;
	bool bPoseSelected = false;
	TFunction<bool(FGuid)> IsPoseUsed;
	TFunction<void(FMenuBuilder&, FGuid)> PoseMenu;
	TFunction<void(ECharacterOutlinerAttachment, FGuid)> RemoveAttachment;
};
