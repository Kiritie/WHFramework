#include "Asset/Authoring/SAssetAuthoringAIPanel.h"

#include "ISettingsModule.h"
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
					FModuleManager::LoadModuleChecked<ISettingsModule>(TEXT("Settings")).ShowViewer(TEXT("Project"), TEXT("AI Model"), TEXT("AIModelSettings"));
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
			+ SVerticalBox::Slot().AutoHeight()[InArgs._BeforePrompt.Widget]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SBox).HeightOverride(130)[InArgs._Prompt.Widget]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)[InArgs._Actions.Widget]
			+ SVerticalBox::Slot().AutoHeight()[InArgs._AfterActions.Widget]
		]
	];
}

TSharedRef<SWrapBox> SAssetAuthoringAIPanel::MakeActions()
{
	return SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(4.0f, 4.0f));
}

#undef LOCTEXT_NAMESPACE
