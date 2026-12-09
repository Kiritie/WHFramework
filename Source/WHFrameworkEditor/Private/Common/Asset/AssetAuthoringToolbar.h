#pragma once

#include "Framework/MultiBox/MultiBoxBuilder.h"

namespace AssetAuthoringToolbar
{
	enum class ESection : uint8
	{
		Tools,
		Transfer,
		Preview,
		Build
	};

	void Build(FToolBarBuilder& Builder, TFunctionRef<void(FToolBarBuilder&, ESection)> Populate);
	FSlateIcon Icon(const TCHAR* Name);
	TSharedRef<SWidget> MakeToolModeMenu(const TSharedPtr<FUICommandList>& Commands, const FText& Heading,
		TFunctionRef<void(FMenuBuilder&, const FSlateIcon&)> Populate);
	void AddToolModeMenu(FToolBarBuilder& Builder, const FUIAction& Action, FOnGetContent Content,
		TAttribute<FText> Label, TAttribute<FSlateIcon> CurrentIcon);
	void AddToolSettingsMenu(FToolBarBuilder& Builder, FCanExecuteAction HasSettings, FOnGetContent Content);
	void AddCaptureMenu(FToolBarBuilder& Builder, FOnGetContent Capture);
	void AddCleanupButton(FToolBarBuilder& Builder, const FUIAction& Action);
	FText CleanupResult(bool bSuccess, const FString& Warning);
}
