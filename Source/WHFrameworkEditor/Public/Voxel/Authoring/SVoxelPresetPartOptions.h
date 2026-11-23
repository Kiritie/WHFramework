#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class UVoxelAssetPreset;
class SVerticalBox;
struct FVoxelAssetData;

/** Shows the alternatives declared by the selected preset. */
class WHFRAMEWORKEDITOR_API SVoxelPresetPartOptions : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVoxelPresetPartOptions) {}
		SLATE_EVENT(FSimpleDelegate, OnChanged)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void SetPreset(const UVoxelAssetPreset* InPreset, bool bPreserveChoices = false, const FVoxelAssetData* InCurrentData = nullptr);
	const TMap<FName, FName>& GetChoices() const { return Choices; }

private:
	struct FRow
	{
		FName Parameter;
		TArray<TSharedPtr<FName>> Options;
	};

	TSharedPtr<SVerticalBox> RowsWidget;
	TArray<TSharedPtr<FRow>> Rows;
	TMap<FName, FName> Choices;
	FSimpleDelegate OnChanged;
};
