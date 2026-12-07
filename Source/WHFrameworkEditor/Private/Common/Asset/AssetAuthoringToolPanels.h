#pragma once

#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/SCompoundWidget.h"

class SWindow;

namespace AssetAuthoringTransfer
{
	void BeginImport(FMenuBuilder& Menu);
	void BeginExport(FMenuBuilder& Menu);
	FString ChooseImportFile(const FText& Title, const FString& Directory, const TCHAR* FileTypes);
}

class SAssetAuthoringGeometryPanel final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetAuthoringGeometryPanel) {}
		SLATE_ARGUMENT(TSharedPtr<SWidget>, Options)
		SLATE_ARGUMENT(TSharedPtr<SWidget>, Source)
		SLATE_ARGUMENT(TSharedPtr<SWidget>, Comparison)
		SLATE_ARGUMENT(TSharedPtr<SWidget>, Actions)
		SLATE_ATTRIBUTE(FText, Status)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	static void Open(const TSharedRef<SWidget>& Content, const TSharedPtr<SWindow>& Parent = nullptr);
};
