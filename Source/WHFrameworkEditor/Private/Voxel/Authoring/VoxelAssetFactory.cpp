#include "Voxel/Authoring/VoxelAssetFactory.h"

#include "AssetToolsModule.h"
#include "IAssetTools.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Voxel/Authoring/VoxelAsset.h"

UVoxelAssetFactory::UVoxelAssetFactory(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SupportedClass = UVoxelAsset::StaticClass();
	ParentClass = UVoxelAsset::StaticClass();
	PickedClass = nullptr;
	ClassPickerTitle = NSLOCTEXT("VoxelAssetFactory", "PickClass", "Select Voxel Asset Class");
	bCreateNew = true;
	bEditAfterNew = true;
}

bool UVoxelAssetFactory::ConfigureProperties()
{
	if (!Super::ConfigureProperties())
	{
		return false;
	}
	InitialRenderMode = EVoxelAssetRenderMode::None;
	const TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(NSLOCTEXT("VoxelAssetFactory", "ChooseMode", "Choose Asset Mode"))
		.SizingRule(ESizingRule::Autosized)
		.SupportsMaximize(false)
		.SupportsMinimize(false);
	const TWeakPtr<SWindow> WeakWindow = Window;
	auto Choose = [this, WeakWindow](EVoxelAssetRenderMode InMode)
	{
		InitialRenderMode = InMode;
		if (const TSharedPtr<SWindow> Modal = WeakWindow.Pin())
		{
			Modal->RequestDestroyWindow();
		}
		return FReply::Handled();
	};
	Window->SetContent(SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(12)
		[
			SNew(STextBlock).Text(NSLOCTEXT("VoxelAssetFactory", "ModeImmutable", "Choose the type of geometry this asset will edit. The mode is fixed after creation."))
		]
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(12, 0, 12, 12)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[
				SNew(SButton).Text(NSLOCTEXT("VoxelAssetFactory", "PixelMode", "Pixel"))
				.OnClicked_Lambda([Choose] { return Choose(EVoxelAssetRenderMode::Pixel); })
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(2)
			[
				SNew(SButton).Text(NSLOCTEXT("VoxelAssetFactory", "LowPolyMode", "Low Poly"))
				.OnClicked_Lambda([Choose] { return Choose(EVoxelAssetRenderMode::LowPoly); })
			]
		]);
	FSlateApplication::Get().AddModalWindow(Window, FSlateApplication::Get().GetActiveTopLevelWindow());
	return InitialRenderMode != EVoxelAssetRenderMode::None;
}

uint32 UVoxelAssetFactory::GetMenuCategories() const
{
	return FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().FindAdvancedAssetCategory(TEXT("WHFramework"));
}

FText UVoxelAssetFactory::GetDisplayName() const
{
	return SupportedClass ? SupportedClass->GetDisplayNameText() : UVoxelAsset::StaticClass()->GetDisplayNameText();
}

FString UVoxelAssetFactory::GetDefaultNewAssetName() const
{
	return TEXT("VA_NewVoxelAsset");
}

UObject* UVoxelAssetFactory::FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags InFlags, UObject* InContext, FFeedbackContext* InWarn)
{
	UClass* AssetClass = PickedClass ? PickedClass.Get() : InClass;
	if (!AssetClass || !AssetClass->IsChildOf(SupportedClass))
	{
		return nullptr;
	}
	if (!InName.ToString().StartsWith(TEXT("VA_"), ESearchCase::CaseSensitive))
	{
		UE_LOG(LogTemp, Error, TEXT("Voxel asset names must start with VA_: %s"), *InName.ToString());
		return nullptr;
	}
	UVoxelAsset* Asset = NewObject<UVoxelAsset>(InParent, AssetClass, InName, InFlags | RF_Transactional);
	Asset->InitializeNewAsset(InitialRenderMode);
	return Asset;
}
