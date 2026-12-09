#include "Common/Asset/AssetAuthoringToolbar.h"

#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "WHFrameworkEditorStyle.h"

#define LOCTEXT_NAMESPACE "AssetAuthoringToolbar"

void AssetAuthoringToolbar::Build(FToolBarBuilder& Builder, TFunctionRef<void(FToolBarBuilder&, ESection)> Populate)
{
	const TPair<const TCHAR*, ESection> Sections[] = {
		{TEXT("Modeling"), ESection::Tools},
		{TEXT("Transfer"), ESection::Transfer},
		{TEXT("Preview"), ESection::Preview},
		{TEXT("Build"), ESection::Build}
	};
	for (const auto& Section : Sections)
	{
		Builder.BeginSection(FName(Section.Key));
		Populate(Builder, Section.Value);
		Builder.EndSection();
	}
}

TSharedRef<SWidget> AssetAuthoringToolbar::MakeToolModeMenu(const TSharedPtr<FUICommandList>& Commands, const FText& Heading,
	TFunctionRef<void(FMenuBuilder&, const FSlateIcon&)> Populate)
{
	FMenuBuilder Menu(true, Commands);
	Menu.BeginSection(TEXT("EditingTools"), Heading);
	Populate(Menu, FSlateIcon(FCoreStyle::Get().GetStyleSetName(), "NoBrush"));
	Menu.EndSection();
	return Menu.MakeWidget();
}

void AssetAuthoringToolbar::AddToolModeMenu(FToolBarBuilder& Builder, const FUIAction& Action, FOnGetContent Content,
	TAttribute<FText> Label, TAttribute<FSlateIcon> CurrentIcon)
{
	Builder.AddComboButton(Action, MoveTemp(Content), MoveTemp(Label), LOCTEXT("ToolModeTip", "Choose the active editing tool."),
		MoveTemp(CurrentIcon));
}

void AssetAuthoringToolbar::AddToolSettingsMenu(FToolBarBuilder& Builder, FCanExecuteAction HasSettings, FOnGetContent Content)
{
	Builder.AddComboButton(FUIAction(FExecuteAction(), MoveTemp(HasSettings)), MoveTemp(Content),
		LOCTEXT("ToolSettings", "Tool Settings"), LOCTEXT("ToolSettingsTip", "Configure the active editing tool."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Settings"));
}

FSlateIcon AssetAuthoringToolbar::Icon(const TCHAR* Name)
{
	return FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), FName(Name));
}

void AssetAuthoringToolbar::AddCaptureMenu(FToolBarBuilder& Builder, FOnGetContent Capture)
{
	Builder.AddComboButton(FUIAction(), MoveTemp(Capture), LOCTEXT("Screenshot", "Screenshot"),
		LOCTEXT("ScreenshotTip", "Choose screenshot settings and capture the preview."), Icon(TEXT("VoxelAsset.Screenshot")));
}

void AssetAuthoringToolbar::AddCleanupButton(FToolBarBuilder& Builder, const FUIAction& Action)
{
	Builder.AddToolBarButton(Action, TEXT("CleanUpBuildOutputs"), LOCTEXT("CleanUp", "Clean Up"),
		LOCTEXT("CleanUpTip", "Remove unreferenced build products owned by this asset."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Delete"));
}

FText AssetAuthoringToolbar::CleanupResult(bool bSuccess, const FString& Warning)
{
	return bSuccess ? LOCTEXT("CleanUpComplete", "Build product cleanup completed.") : FText::FromString(Warning);
}

#undef LOCTEXT_NAMESPACE
