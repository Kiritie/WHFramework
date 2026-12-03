#pragma once

#include "CoreMinimal.h"
#include "Common/Asset/AssetFactoryBase.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "VoxelAssetFactory.generated.h"

UCLASS()
class WHFRAMEWORKEDITOR_API UVoxelAssetFactory : public UAssetFactoryBase
{
	GENERATED_BODY()

public:
	UVoxelAssetFactory(const FObjectInitializer& ObjectInitializer);

	virtual uint32 GetMenuCategories() const override;
	virtual TArray<FAssetCategoryPath> GetAssetMenuPathsForCategory(FName InCategory) const override;
	virtual FText GetDisplayName() const override;
	virtual FString GetDefaultNewAssetName() const override;
	virtual bool ConfigureProperties() override;
	virtual UObject* FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags InFlags, UObject* InContext, FFeedbackContext* InWarn) override;

private:
	/** Materialized before package creation. The final asset supplies its own identity and output paths. */
	UPROPERTY(Transient)
	FVoxelAssetData StartingData;
};

UCLASS()
class WHFRAMEWORKEDITOR_API UVoxelStartingTemplateFactory : public UFactory
{
	GENERATED_BODY()

public:
	UVoxelStartingTemplateFactory();
	virtual uint32 GetMenuCategories() const override;
	virtual TArray<FAssetCategoryPath> GetAssetMenuPathsForCategory(FName InCategory) const override;
	virtual FText GetDisplayName() const override;
	virtual FString GetDefaultNewAssetName() const override;
	virtual UObject* FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
};
