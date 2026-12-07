#include "Asset/Publication/ObjectAssetPublication.h"

#include "Asset/Creator/AssetCreationPlan.h"
#include "Asset/Publication/AssetPublication.h"
#include "JsonObjectConverter.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Scene/Object/Asset/ObjectAssetEditorService.h"

void FObjectAssetEditorService::RegisterPublicationTemplate()
{
	FAssetCreationTemplate Template;
	Template.Name = TEXT("Object");
	Template.Root = GetDefault<UAssetPublicationSettings>()->DataAssetRoot.Path;
	Template.DefinitionClass = UAssetPublication::StaticClass();
	Template.SourceClass = UObjectAsset::StaticClass();
	Template.bUsesBuild = true;
	Template.SourceSettingsTypes = {FObjectAssetPublicationProductOptions::StaticStruct()};
	Template.SourceSettingsFields = {GET_MEMBER_NAME_CHECKED(FObjectAssetPublicationProductOptions, bIncludeAnimations)};
	Template.ValidateSource = &FObjectAssetEditorService::ValidateSource;
	Template.NormalizeRequest = [](FAssetCreationRequest& Request, FString& Error)
	{
		if (!Request.Source.IsNull()) return true;
		Error = TEXT("Choose an object asset with a saved build.");
		return false;
	};
	Template.GeneratedFields = {TEXT("SourceId"), TEXT("BuildId"), TEXT("Products")};
	Template.ApplyGeneratedFields = [](UObject& InSource, const FAssetCreationRequest& Request, UObject& InTarget, FString& Error)
	{
		FObjectAssetPublicationProductOptions Settings;
		if (!Request.SourceParameters.IsEmpty())
		{
			const FString Parameters = Request.SourceParameters.TrimStart();
			const bool bRead = Parameters.StartsWith(TEXT("{"))
				? FJsonObjectConverter::JsonObjectStringToUStruct(Parameters, &Settings)
				: FObjectAssetPublicationProductOptions::StaticStruct()->ImportText(*Parameters, &Settings, nullptr, PPF_None, GWarn, TEXT("Object Publication")) != nullptr;
			if (!bRead)
			{
				Error = TEXT("Invalid object publication settings.");
				return false;
			}
		}

		const UObjectAsset& Source = *CastChecked<UObjectAsset>(&InSource);
		UAssetPublication& Target = *CastChecked<UAssetPublication>(&InTarget);
		Target.SourceId = Source.Id;
		Target.BuildId = Source.LastBuild.Id;
		Target.Products.Reset();
		for (const FVoxelAssetProduct& Entry : Source.LastBuild.Products)
		{
			if (!Settings.bIncludeAnimations && Entry.Kind == TEXT("Animation"))
			{
				continue;
			}
			UObject* Asset = Entry.Asset.TryLoad();
			if (!Asset)
			{
				Error = TEXT("Could not load object build product: ") + Entry.Asset.ToString();
				return false;
			}
			FAssetPublicationProduct& Product = Target.Products.AddDefaulted_GetRef();
			Product.Source = Entry.Source;
			Product.Kind = Entry.Kind;
			Product.Asset = Asset;
		}
		return true;
	};
	Template.CollectOutputs = [](const UObject& InTarget, TArray<FString>& Packages)
	{
		const UAssetPublication& Target = *CastChecked<UAssetPublication>(&InTarget);
		for (const FAssetPublicationProduct& Product : Target.Products)
		{
			if (Product.Asset) Packages.AddUnique(Product.Asset->GetOutermost()->GetName());
		}
	};
	FAssetCreationPlan::Register(MoveTemp(Template));
}
