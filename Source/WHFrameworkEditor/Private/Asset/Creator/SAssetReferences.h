#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class FJsonObject;
class FJsonValue;
class IDetailsView;
class FTabManager;
class SDockTab;
class SVerticalBox;
template<typename ItemType> class SListView;

class SAssetReferences : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetReferences) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void Reload(bool bRefreshRecords = true);

private:
	void Select(const TSharedPtr<FJsonObject>& InEntry);
	TSharedRef<SWidget> CreateDockingLayout(const TSharedRef<SWidget>& Outliner, const TSharedRef<SWidget>& DetailPanel);
	TSharedRef<SWidget> BuildOutputOwnership(const TArray<TSharedPtr<FJsonValue>>& Outputs);
	FReply DeleteSelected();
	FReply SaveOwnership();

	TSharedPtr<SListView<TSharedPtr<FJsonObject>>> List;
	TArray<TSharedPtr<FJsonObject>> Entries;
	TArray<TSharedPtr<FJsonValue>> StoredEntries;
	TArray<FName> AvailableTemplates;
	TSharedPtr<SVerticalBox> Details;
	TSharedPtr<IDetailsView> RecordDetails;
	TSharedPtr<SDockTab> DockOwner;
	TSharedPtr<FTabManager> DockManager;
	TSharedPtr<FJsonObject> Selected;
	TSet<FString> SelectedOwnedOutputs;
	FName TemplateFilter;
	FString SearchText;
	FString LoadError;
};
