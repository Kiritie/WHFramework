#pragma once

#include "Asset/Creator/AssetCreationPlan.h"
#include "Widgets/SCompoundWidget.h"
#include "UObject/StrongObjectPtr.h"

class SVerticalBox;
class SWindow;
class IStructureDetailsView;

class SAssetCreator : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetCreator) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void SetRequest(const FAssetCreationRequest& InRequest, bool bInRepublish = false);
	void CloseIconGenerator();

private:
	void Rebuild();
	void InvalidatePlan();
	void AddDefinitionFields(const FAssetCreationTemplate& Template);
	static bool IsAssetField(FName InField);
	void AddAssetField(int32 InRowIndex, FName InField, const TArray<FName>* InBuildKinds);
	FString GetAssetFieldPath(FName InField, const FSoftObjectPath& InBuildAsset) const;
	void SetAssetField(FName InField, UObject* InAsset);
	FReply GenerateIcon();
	void OnIconGenerated(const FSoftObjectPath& InTexture, const FText& InStatus);
	void AddSourceSettings(const FAssetCreationTemplate& Template);
	void AddSlot(FName Field, const TArray<FName>& Kinds);
	TSharedRef<SWidget> MakeSlotPicker(FName Field, const TArray<FName>& Kinds);
	void ShowPreview(const FAssetCreationPlan& Candidate);
	FReply Preview();
	FReply Execute();
	FReply ExportPreset(bool bCrossSource);
	FReply ImportPreset();

	FAssetCreationRequest Request;
	TOptional<FAssetCreationPlan> Plan;
	TSharedPtr<SVerticalBox> Form;
	TSharedPtr<SVerticalBox> Results;
	TArray<TStrongObjectPtr<UObject>> FieldOwners;
	TMap<FName, TWeakObjectPtr<UObject>> FieldDrafts;
	TArray<TSharedPtr<IStructureDetailsView>> SourceSettingsViews;
	TWeakPtr<SWindow> IconGeneratorWindow;
	FText Report;
	bool bRepublish = false;
};

