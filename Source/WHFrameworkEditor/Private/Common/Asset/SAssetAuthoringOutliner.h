#pragma once

#include "CoreMinimal.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/SlateDelegates.h"
#include "Layout/WidgetPath.h"
#include "InputCoreTypes.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/SInlineEditableTextBlock.h"
#include "Widgets/Views/STreeView.h"

class SSearchBox;

enum class EAssetOutlinerIcon : uint8
{
	None = 0,
	Mesh,
	SkeletalMesh,
	Bone,
	Animation,
	Material,
	Socket,
	Collision,
	Image,
	Pose
};

struct FAssetOutlinerFilter
{
	int32 Type = 0;
	FText Label;
};

template <typename ItemType>
class SAssetAuthoringOutlinerTree : public STreeView<ItemType>
{
public:
	TFunction<TSharedPtr<SWidget>(ItemType)> BuildMenu;
	TFunction<FUIAction(ItemType)> MakeDeleteAction;

	virtual FReply OnKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override
	{
		const TArray<ItemType> Selected = this->GetSelectedItems();
		if (!Event.IsRepeat() && !FSlateApplication::Get().IsDragDropping() && Selected.Num() == 1)
		{
			const FGenericCommands& Commands = FGenericCommands::Get();
			const FInputChord Chord(Event.GetKey(), EModifierKey::FromBools(
				Event.IsControlDown(), Event.IsAltDown(), Event.IsShiftDown(), Event.IsCommandDown()));
			if (Commands.Rename->HasActiveChord(Chord))
			{
				if (const TSharedPtr<SInlineEditableTextBlock> Editor = Selected[0]->RenameEditor.Pin())
				{
					Editor->EnterEditingMode();
					return FReply::Handled();
				}
			}
			if (MakeDeleteAction && Commands.Delete->HasActiveChord(Chord))
			{
				const FUIAction Action = MakeDeleteAction(Selected[0]);
				if (Action.ExecuteAction.IsBound() && Action.CanExecute())
				{
					Action.Execute();
					return FReply::Handled();
				}
			}
		}
		return STreeView<ItemType>::OnKeyDown(Geometry, Event);
	}

	virtual void Private_OnItemRightClicked(ItemType Item, const FPointerEvent& Event) override
	{
		this->SetSelection(Item, ESelectInfo::OnMouseClick);
		if (BuildMenu)
		{
			if (TSharedPtr<SWidget> Menu = BuildMenu(Item))
			{
				FSlateApplication::Get().PushMenu(this->AsShared(), FWidgetPath(), Menu.ToSharedRef(),
					Event.GetScreenSpacePosition(), FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
			}
		}
	}
};

template <typename ItemType>
class SAssetAuthoringOutlinerRow : public STableRow<ItemType>
{
public:
	using FArguments = typename STableRow<ItemType>::FArguments;

	void Construct(const FArguments& InArgs, const TSharedRef<STableViewBase>& Owner, bool bGroup)
	{
		FArguments Args = InArgs;
		Args.ShowWires(true).Padding(FMargin(5.0f, bGroup ? 5.0f : 2.0f));
		STableRow<ItemType>::Construct(Args, Owner);
	}
};

class SAssetAuthoringOutliner final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetAuthoringOutliner) {}
		SLATE_ARGUMENT(TSharedPtr<SWidget>, Tree)
		SLATE_ARGUMENT(TArray<FAssetOutlinerFilter>, Filters)
		SLATE_ATTRIBUTE(FText, Search)
		SLATE_ATTRIBUTE(int32, Filter)
		SLATE_EVENT(FOnTextChanged, OnSearchChanged)
		SLATE_ARGUMENT(TFunction<void(int32)>, OnFilterChanged)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void SetSearchText(const FText& Text);
	static const FSlateBrush* GetIcon(EAssetOutlinerIcon InIcon);
	static TSharedRef<SWidget> MakeRowContent(const FSlateBrush* Icon, const FText& Label, bool bGroup,
		const FText& Tooltip = FText::GetEmpty(), const TSharedRef<SWidget>& Actions = SNullWidget::NullWidget,
		TSharedPtr<SWidget> EditableLabel = nullptr);
	static TSharedRef<SInlineEditableTextBlock> MakeRenameEditor(const FText& Label, TAttribute<bool> ReadOnly,
		TFunction<bool(FName, FText&, bool)> Rename);
	static void AddRenameAction(class FMenuBuilder& Menu, const TWeakPtr<SInlineEditableTextBlock>& Editor);
	static void AddCommandAction(class FMenuBuilder& Menu, const TSharedPtr<const FUICommandInfo>& Command,
		const FUIAction& Action, const TAttribute<FText>& Label = {}, const TAttribute<FText>& Tooltip = {});

	template <typename ItemType, typename VisitorType>
	static void VisitBranches(const TArray<ItemType>& Items, const VisitorType& Visit)
	{
		for (const ItemType& Item : Items)
		{
			Visit(Item);
			VisitBranches(Item->Children, Visit);
		}
	}

	// Keep matching descendants attached to their parents so search never hides the path to a result.
	template <typename ItemType, typename GroupType, typename IdentityType>
	static void FilterBranches(TArray<ItemType>& Roots, const FString& Search, int32 Filter, GroupType GetGroupType, IdentityType GetIdentity)
	{
		if (Filter != 0)
		{
			Roots.RemoveAll([&GetGroupType, Filter](const ItemType& Item) { return GetGroupType(Item) != Filter; });
		}
		if (Search.IsEmpty()) return;

		FGuid SearchedId;
		const bool bSearchById = FGuid::Parse(Search.TrimStartAndEnd(), SearchedId) && SearchedId.IsValid();
		const auto Prune = [&Search, &GetIdentity, bSearchById, SearchedId](const auto& Self, const ItemType& Item) -> bool
		{
			if ((bSearchById && GetIdentity(Item) == SearchedId) || Item->Label.ToString().Contains(Search)) return true;
			Item->Children.RemoveAll([&Self](const ItemType& Child) { return !Self(Self, Child); });
			return !Item->Children.IsEmpty();
		};
		for (const ItemType& Root : Roots)
		{
			Prune(Prune, Root);
		}
	}

private:
	TSharedPtr<SSearchBox> SearchBox;
	TSharedRef<SWidget> MakeFilterMenu();
	TArray<FAssetOutlinerFilter> Filters;
	TAttribute<int32> Filter;
	TFunction<void(int32)> OnFilterChanged;
};
