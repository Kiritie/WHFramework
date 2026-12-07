#pragma once

#include "Common/Asset/AssetDefinitionBase.h"
#include "Common/Asset/AssetFactoryBase.h"
#include "ObjectAssetDefinition.generated.h"

class UObjectAsset;

UCLASS()
class UObjectAssetDefinition : public UAssetDefinitionBase
{
	GENERATED_BODY()

public:
	UObjectAssetDefinition();
	using UAssetDefinitionBase::GetAssetDisplayName;
	virtual FText GetAssetDisplayName(const FAssetData& AssetData) const override;
	virtual EAssetCommandResult OpenAssets(const FAssetOpenArgs& OpenArgs) const override;
	virtual bool CanImport() const override { return false; }
	static void RegisterTemplateMenu();
};

UCLASS()
class UObjectTemplateDefinition : public UObjectAssetDefinition
{
	GENERATED_BODY()

public:
	UObjectTemplateDefinition();
};

UCLASS()
class UObjectAssetFactory : public UAssetFactoryBase
{
	GENERATED_BODY()

public:
	UObjectAssetFactory(const FObjectInitializer& ObjectInitializer);
	virtual bool ConfigureProperties() override;
	virtual FString GetDefaultNewAssetName() const override;
	virtual UObject* FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;

private:
	UPROPERTY(Transient)
	TObjectPtr<UObjectAsset> Starter;
};

UCLASS()
class UObjectTemplateFactory : public UFactory
{
	GENERATED_BODY()

public:
	UObjectTemplateFactory();
	virtual bool ConfigureProperties() override;
	virtual FString GetDefaultNewAssetName() const override;
	virtual UObject* FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
	bool ConfigureFromSource(UObjectAsset& Source);

private:
	UPROPERTY(Transient)
	TObjectPtr<UObjectAsset> Starter;

	UPROPERTY(Transient)
	TSubclassOf<UObjectAsset> TargetType;

	FSoftObjectPath Origin;
};
