#pragma once

#include "Widgets/SCompoundWidget.h"

class SWrapBox;

class SAssetAuthoringAIPanel final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetAuthoringAIPanel)
	{
	}
		SLATE_NAMED_SLOT(FArguments, Options)
		SLATE_NAMED_SLOT(FArguments, Prompt)
		SLATE_NAMED_SLOT(FArguments, Actions)
		SLATE_NAMED_SLOT(FArguments, AfterActions)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	static TSharedRef<SWrapBox> MakeActions();
	static TSharedRef<SWidget> MakeDesignSection(const TSharedRef<SWidget>& InContent);
	static TSharedRef<SWidget> MakeModuleSection(const TSharedRef<SWidget>& InContent);
	static void AddReferencePreview(SWrapBox& InPreviews, const FString& InFilename, const FText& InLabel = FText::GetEmpty());

private:
	static TSharedRef<SWidget> MakeRequestSection(const FText& InLabel, const TSharedRef<SWidget>& InContent);
};
