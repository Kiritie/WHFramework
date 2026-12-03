#include "Asset/Authoring/SAssetAuthoringOutliner.h"

#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetAuthoringOutliner"

void SAssetAuthoringOutliner::Construct(const FArguments& InArgs)
{
	Filters = InArgs._Filters;
	Filter = InArgs._Filter;
	OnFilterChanged = InArgs._OnFilterChanged;
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[SAssignNew(SearchBox, SSearchBox).InitialText(InArgs._Search).OnTextChanged(InArgs._OnSearchChanged)]
		+ SVerticalBox::Slot().AutoHeight().Padding(4, 0, 4, 4)
		[
			SNew(SComboButton).OnGetMenuContent(this, &SAssetAuthoringOutliner::MakeFilterMenu)
			.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("HierarchyFilter", "Filter types"))]
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[InArgs._Tree.IsValid() ? InArgs._Tree.ToSharedRef() : SNullWidget::NullWidget]
	];
}

void SAssetAuthoringOutliner::SetSearchText(const FText& Text)
{
	if (SearchBox) SearchBox->SetText(Text);
}

TSharedRef<SWidget> SAssetAuthoringOutliner::MakeFilterMenu()
{
	FMenuBuilder Menu(true, nullptr);
	for (const FAssetOutlinerFilter& Entry : Filters)
	{
		const int32 Type = Entry.Type;
		Menu.AddMenuEntry(Entry.Label, FText::GetEmpty(), FSlateIcon(), FUIAction(
			FExecuteAction::CreateSPLambda(this, [this, Type] { if (OnFilterChanged) OnFilterChanged(Type); }), FCanExecuteAction(),
			FIsActionChecked::CreateSPLambda(this, [this, Type] { return Filter.Get(0) == Type; })), NAME_None, EUserInterfaceActionType::RadioButton);
	}
	return Menu.MakeWidget();
}

const FSlateBrush* SAssetAuthoringOutliner::GetIcon(EAssetOutlinerIcon InIcon)
{
	switch (InIcon)
	{
	case EAssetOutlinerIcon::Mesh: return FAppStyle::GetBrush("ClassIcon.StaticMesh");
	case EAssetOutlinerIcon::SkeletalMesh: return FAppStyle::GetBrush("ClassIcon.SkeletalMesh");
	case EAssetOutlinerIcon::Bone: return FAppStyle::GetBrush("ClassIcon.Skeleton");
	case EAssetOutlinerIcon::Animation: return FAppStyle::GetBrush("ClassIcon.AnimSequence");
	case EAssetOutlinerIcon::Material: return FAppStyle::GetBrush("ClassIcon.Material");
	case EAssetOutlinerIcon::Socket: return FAppStyle::GetBrush("StaticMeshEditor.Tabs.SocketManager");
	case EAssetOutlinerIcon::Collision: return FAppStyle::GetBrush("ClassIcon.BoxComponent");
	case EAssetOutlinerIcon::Image: return FAppStyle::GetBrush("ClassIcon.Texture2D");
	case EAssetOutlinerIcon::Pose: return FAppStyle::GetBrush("ClassIcon.PoseAsset");
	default: return FAppStyle::GetBrush("ContentBrowser.AssetTreeFolderClosed");
	}
}

TSharedRef<SWidget> SAssetAuthoringOutliner::MakeRowContent(const FSlateBrush* Icon, const FText& Label, bool bGroup,
	const FText& Tooltip, const TSharedRef<SWidget>& Actions, TSharedPtr<SWidget> EditableLabel)
{
	const TSharedRef<SWidget> Text = EditableLabel ? EditableLabel.ToSharedRef() :
		StaticCastSharedRef<SWidget>(SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle(bGroup ? "Bold" : "Regular", 10)).Text(Label));
	return SNew(SHorizontalBox).ToolTipText(Tooltip)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
		[SNew(SBox).WidthOverride(16).HeightOverride(16)[SNew(SImage).Image(Icon)]]
		+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
		[Text]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
		[Actions];
}

TSharedRef<SInlineEditableTextBlock> SAssetAuthoringOutliner::MakeRenameEditor(const FText& Label,
	TAttribute<bool> ReadOnly, TFunction<bool(FName, FText&, bool)> Rename)
{
	const auto Request = [Rename = MoveTemp(Rename)](const FText& Text, FText& Error, bool bCommit)
	{
		const FString Name = Text.ToString().TrimStartAndEnd();
		if (Name.IsEmpty() || Name.Len() >= NAME_SIZE)
		{
			Error = LOCTEXT("InvalidName", "Enter a valid, non-empty name.");
			return false;
		}
		return Rename(FName(*Name), Error, bCommit);
	};
	return SNew(SInlineEditableTextBlock)
		.Text(Label)
		.Font(FCoreStyle::GetDefaultFontStyle("Regular", 10))
		.IsSelected_Lambda([] { return false; })
		.DelayedLeftClickEntersEditMode(false)
		.IsReadOnly(ReadOnly)
		.OnVerifyTextChanged_Lambda([Request](const FText& Text, FText& Error) { return Request(Text, Error, false); })
		.OnTextCommitted_Lambda([Request](const FText& Text, ETextCommit::Type Commit)
		{
			if (Commit == ETextCommit::OnEnter || Commit == ETextCommit::OnUserMovedFocus)
			{
				FText Error;
				Request(Text, Error, true);
			}
		});
}

void SAssetAuthoringOutliner::AddRenameAction(FMenuBuilder& Menu, const TWeakPtr<SInlineEditableTextBlock>& Editor)
{
	if (Editor.IsValid())
	{
		AddCommandAction(Menu, FGenericCommands::Get().Rename, FUIAction(FExecuteAction::CreateLambda([Editor]
			{
				if (const TSharedPtr<SInlineEditableTextBlock> Label = Editor.Pin())
				{
					Label->EnterEditingMode();
				}
			})), LOCTEXT("Rename", "Rename"), LOCTEXT("RenameTooltip", "Rename this item in the Outliner."));
	}
}

void SAssetAuthoringOutliner::AddCommandAction(FMenuBuilder& Menu, const TSharedPtr<const FUICommandInfo>& Command,
	const FUIAction& Action, const TAttribute<FText>& Label, const TAttribute<FText>& Tooltip)
{
	const TSharedRef<FUICommandList> Commands = MakeShared<FUICommandList>();
	Commands->MapAction(Command, Action);
	Menu.PushCommandList(Commands);
	Menu.AddMenuEntry(Command, NAME_None, Label, Tooltip);
	Menu.PopCommandList();
}

#undef LOCTEXT_NAMESPACE
