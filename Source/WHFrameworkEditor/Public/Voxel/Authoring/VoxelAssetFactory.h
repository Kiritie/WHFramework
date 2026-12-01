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

	virtual bool ConfigureProperties() override;
	virtual uint32 GetMenuCategories() const override;
	virtual FText GetDisplayName() const override;
	virtual FString GetDefaultNewAssetName() const override;
	virtual UObject* FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags InFlags, UObject* InContext, FFeedbackContext* InWarn) override;

	EVoxelAssetRenderMode InitialRenderMode = EVoxelAssetRenderMode::Pixel;
};
