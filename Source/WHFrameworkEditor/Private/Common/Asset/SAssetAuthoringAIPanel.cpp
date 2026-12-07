#include "Common/Asset/SAssetAuthoringAIPanel.h"

#include "AI/Generation/AIModelSettings.h"
#include "Common/Asset/AssetSourceTexture.h"
#include "Common/Asset/AssetSourceTextureEditor.h"
#include "Common/Asset/SAssetSourceImagePreview.h"
#include "ISettingsModule.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetAuthoringAIPanel"

void SAssetAuthoringAIPanel::Construct(const FArguments& InArgs)
{
	ChildSlot
	[
		SNew(SScrollBox)
		+ SScrollBox::Slot()
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SButton).Text(LOCTEXT("OpenAISettings", "Open AI project settings"))
				.OnClicked_Lambda([]
				{
					const UAIModelSettings* ModelSettings = GetDefault<UAIModelSettings>();
					FModuleManager::LoadModuleChecked<ISettingsModule>(TEXT("Settings")).ShowViewer(ModelSettings->GetContainerName(), ModelSettings->GetCategoryName(), ModelSettings->GetSectionName());
					return FReply::Handled();
				})
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SExpandableArea)
				.InitiallyCollapsed(true)
				.HeaderContent()[SNew(STextBlock).Text(LOCTEXT("RequestOptions", "Request-specific options"))]
				.BodyContent()[InArgs._Options.Widget]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SBox).HeightOverride(130)[InArgs._Prompt.Widget]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)[InArgs._Actions.Widget]
			+ SVerticalBox::Slot().AutoHeight()[InArgs._AfterActions.Widget]
		]
	];
}

TSharedRef<SWidget> SAssetAuthoringAIPanel::MakeRequestSection(const FText& InLabel, const TSharedRef<SWidget>& InContent)
{
	return SNew(SExpandableArea)
		.InitiallyCollapsed(true)
		.HeaderContent()[SNew(STextBlock).Text(InLabel)]
		.BodyContent()[InContent];
}

TSharedRef<SWidget> SAssetAuthoringAIPanel::MakeDesignSection(const TSharedRef<SWidget>& InContent)
{
	return MakeRequestSection(LOCTEXT("DesignSection", "Design"), InContent);
}

TSharedRef<SWidget> SAssetAuthoringAIPanel::MakeModuleSection(const TSharedRef<SWidget>& InContent)
{
	return MakeRequestSection(LOCTEXT("ModuleSection", "Module"), InContent);
}

TSharedRef<SWrapBox> SAssetAuthoringAIPanel::MakeActions()
{
	return SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0f, 4.0f));
}

void SAssetAuthoringAIPanel::AddReferencePreview(SWrapBox& InPreviews, const FString& InFilename, const FText& InLabel)
{
	if (InFilename.IsEmpty()) return;
	const FString Filename = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir(), InFilename);
	FAssetSourceTexture Image;
	FString Error;
	const bool bLoaded = AssetSourceTextureEditor::ReadImageFile(Filename, Image, Error);
	const TSharedRef<SAssetSourceImagePreview> Preview = SNew(SAssetSourceImagePreview).ShowDescription(false);
	if (bLoaded) Preview->SetImage(&Image);
	InPreviews.AddSlot().Padding(4)
	[
		SNew(SBox).WidthOverride(110.0f)
		.ToolTipText(FText::FromString(Filename))
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SBox).HeightOverride(94.0f)
				[
					bLoaded ? StaticCastSharedRef<SWidget>(Preview) :
						StaticCastSharedRef<SWidget>(SNew(STextBlock).AutoWrapText(true).Text(FText::FromString(Error)))
				]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(STextBlock).Text(InLabel.IsEmpty() ? FText::FromString(FPaths::GetCleanFilename(Filename)) : InLabel)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
		]
	];
}

#undef LOCTEXT_NAMESPACE
