#pragma once

#include "Widgets/SCompoundWidget.h"

class SWrapBox;

class SAssetAuthoringAIPanel final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetAuthoringAIPanel) {}
		SLATE_NAMED_SLOT(FArguments, Options)
		SLATE_NAMED_SLOT(FArguments, BeforePrompt)
		SLATE_NAMED_SLOT(FArguments, Prompt)
		SLATE_NAMED_SLOT(FArguments, Actions)
		SLATE_NAMED_SLOT(FArguments, AfterActions)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	static TSharedRef<SWrapBox> MakeActions();
};
