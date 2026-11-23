#pragma once

#include "AssetTypeActions_Base.h"

class FVoxelAssetActions final : public FAssetTypeActions_Base
{
public:
	FVoxelAssetActions();
	virtual ~FVoxelAssetActions() override;

	virtual FText GetName() const override;
	virtual FColor GetTypeColor() const override;
	virtual UClass* GetSupportedClass() const override;
	virtual uint32 GetCategories() override;
	virtual void OpenAssetEditor(const TArray<UObject*>& InAssets, TSharedPtr<IToolkitHost> InHost) override;
};
