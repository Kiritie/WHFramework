#pragma once

#include "Asset/Creator/AssetCreationPlan.h"
#include "Widgets/SCompoundWidget.h"
#include "UObject/StrongObjectPtr.h"

class SVerticalBox;
class IStructureDetailsView;

class SAssetCreator : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetCreator) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void SetRequest(const FAssetCreationRequest& InRequest, bool bInRepublish = false);

private:
	void Rebuild();
	void InvalidatePlan();
	void AddDefinitionFields(const FAssetCreationTemplate& Template);
	void AddSourceSettings(const FAssetCreationTemplate& Template);
	void AddSlot(FName Field, const TArray<FName>& Kinds);
	void ShowPreview(const FAssetCreationPlan& Candidate);
	FReply Preview();
	FReply Execute();

	FAssetCreationRequest Request;
	TOptional<FAssetCreationPlan> Plan;
	TSharedPtr<SVerticalBox> Form;
	TSharedPtr<SVerticalBox> Results;
	TArray<TStrongObjectPtr<UObject>> FieldOwners;
	TMap<FName, TWeakObjectPtr<UObject>> FieldDrafts;
	TSharedPtr<IStructureDetailsView> SourceSettingsView;
	FText Report;
	FString NewTemplateName;
	bool bRepublish = false;
};

