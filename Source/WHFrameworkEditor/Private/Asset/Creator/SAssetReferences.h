#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class FJsonObject;
class SVerticalBox;
template<typename ItemType> class SListView;

class SAssetReferences : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetReferences) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void Reload();

private:
	void Select(const TSharedPtr<FJsonObject>& InEntry);
	FReply DeleteSelected();
	FReply SaveOwnership();

	TSharedPtr<SListView<TSharedPtr<FJsonObject>>> List;
	TArray<TSharedPtr<FJsonObject>> Entries;
	TArray<FName> AvailableTemplates;
	TSharedPtr<SVerticalBox> Details;
	TSharedPtr<FJsonObject> Selected;
	TSet<FString> SelectedOwnedOutputs;
	FName TemplateFilter;
	FString SearchText;
};
