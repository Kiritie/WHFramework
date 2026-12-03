#pragma once

#include "Common/Asset/AssetDefinitionBase.h"
#include "Common/Asset/AssetFactoryBase.h"
#include "CharacterAssetDefinition.generated.h"

class UCharacterAsset;

UCLASS()
class UCharacterAssetDefinition : public UAssetDefinitionBase
{
	GENERATED_BODY()

public:
	UCharacterAssetDefinition();
	using UAssetDefinitionBase::GetAssetDisplayName;
	virtual FText GetAssetDisplayName(const FAssetData& AssetData) const override;
	virtual EAssetCommandResult OpenAssets(const FAssetOpenArgs& OpenArgs) const override;
	virtual bool CanImport() const override { return false; }
	static void RegisterStartingTemplateMenu();
};

UCLASS()
class UCharacterStartingTemplateDefinition : public UCharacterAssetDefinition
{
	GENERATED_BODY()

public:
	UCharacterStartingTemplateDefinition();
};

UCLASS()
class UCharacterAssetFactory : public UAssetFactoryBase
{
	GENERATED_BODY()

public:
	UCharacterAssetFactory(const FObjectInitializer& ObjectInitializer);
	virtual bool ConfigureProperties() override;
	virtual FString GetDefaultNewAssetName() const override;
	virtual UObject* FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;

private:
	UPROPERTY(Transient)
	TObjectPtr<UCharacterAsset> Starter;
};

UCLASS()
class UCharacterStartingTemplateFactory : public UFactory
{
	GENERATED_BODY()

public:
	UCharacterStartingTemplateFactory();
	virtual bool ConfigureProperties() override;
	virtual FString GetDefaultNewAssetName() const override;
	virtual UObject* FactoryCreateNew(UClass* Class, UObject* Parent, FName Name, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
	bool ConfigureFromSource(UCharacterAsset& Source);

private:
	UPROPERTY(Transient)
	TObjectPtr<UCharacterAsset> Starter;

	UPROPERTY(Transient)
	TSubclassOf<UCharacterAsset> TargetType;

	FSoftObjectPath Origin;
};
