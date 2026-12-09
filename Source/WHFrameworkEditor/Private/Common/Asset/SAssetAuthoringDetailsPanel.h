#pragma once

#include "IO/IoHash.h"
#include "Widgets/SCompoundWidget.h"

class IDetailsView;
class IDetailCategoryBuilder;
class IDetailLayoutBuilder;
class IDetailPropertyRow;
class IPropertyHandle;
class FProperty;
struct FVoxelAssetBuild;
struct FVoxelAssetProduct;
struct FPropertyAndParent;

class FAssetBuildReferenceStatus
{
public:
	FAssetBuildReferenceStatus();
	~FAssetBuildReferenceStatus();

	void RequestRefresh(bool bReuseSavedStatus);
	bool IsCurrent(const UObject& Source, const FString& BuildFingerprint, TFunctionRef<FString()> ReadFingerprint);

private:
	void Invalidate(const struct FAssetData&);

	FDelegateHandle UpdatedOnDiskHandle;
	FDelegateHandle RemovedHandle;
	TSet<FName> SavedDependencies;
	FIoHash SavedPackageHash;
	FString SavedBuildFingerprint;
	TOptional<bool> SavedStatus;
	bool bReuseOnRefresh = false;
};

class SAssetAuthoringDetailsPanel final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetAuthoringDetailsPanel) : _ScrollBody(false) {}
		SLATE_ATTRIBUTE(FText, Heading)
		SLATE_ATTRIBUTE(FText, HeadingInfo)
		SLATE_ARGUMENT(TSharedPtr<SWidget>, Preview)
		SLATE_ARGUMENT(TSharedPtr<SWidget>, Body)
		SLATE_ARGUMENT(TSharedPtr<SWidget>, Footer)
		SLATE_ARGUMENT(bool, ScrollBody)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	void SetPreviewVisible(bool bVisible);
	static TSharedRef<IDetailsView> CreateDetailsView();
	static TSharedRef<IDetailsView> CreateLODSettingsView(UObject& Options);
	static void AddIconFraming(IDetailLayoutBuilder& Builder, IDetailCategoryBuilder& Icon, const TSharedRef<IPropertyHandle>& Framing);
	static void AddLODSettings(IDetailLayoutBuilder& Builder, const TSharedRef<IPropertyHandle>& Settings,
		IDetailCategoryBuilder* Build = nullptr);
	static bool IsIdentityProperty(const FPropertyAndParent& Entry);
	static bool IsGuidProperty(const FProperty& Property);
	static void RegisterIdentityType(IDetailsView& Details);
	static void SetReadOnlyTextRow(IDetailPropertyRow& Row);
	static void RegisterBuildReferenceType(IDetailsView& Details);
	static TSharedRef<SWidget> MakeAssetReferenceValue(const FSoftObjectPath& Path, bool bAvailable);
	static void AddBuildReferences(IDetailCategoryBuilder& Category, const FVoxelAssetBuild& Build,
		const FGuid& SourceId, TFunctionRef<bool()> IsCurrent, TFunctionRef<FText(const FVoxelAssetProduct&)> GetProductName,
		bool bHidePartMeshes = false);

private:
	TSharedPtr<SWidget> Preview;
};
