#include "Scene/Widget/WidgetSceneMarkerItem.h"
#include "Scene/SceneMarkerTypes.h"

#include "Components/Image.h"
#include "Components/HorizontalBox.h"
#include "Components/HorizontalBoxSlot.h"
#include "Components/Overlay.h"
#include "Components/OverlaySlot.h"
#include "Components/SizeBox.h"
#include "Components/TextBlock.h"
#include "Components/VerticalBox.h"
#include "Components/VerticalBoxSlot.h"
#include "Engine/Texture2D.h"
#include "Blueprint/WidgetTree.h"
#include "Styling/CoreStyle.h"
#include "Widget/Style/CommonBrushStyle.h"
#include "Widget/Theme/WidgetThemeResolver.h"

UWidgetSceneMarkerItem::UWidgetSceneMarkerItem(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	ImgIcon = nullptr;
	TxtSymbol = nullptr;
	TxtBadge = nullptr;
	TxtName = nullptr;
	TxtDistance = nullptr;
}

TSharedRef<SWidget> UWidgetSceneMarkerItem::RebuildWidget()
{
	if(WidgetTree && !WidgetTree->RootWidget)
	{
		UHorizontalBox* Row = WidgetTree->ConstructWidget<UHorizontalBox>(UHorizontalBox::StaticClass(), TEXT("MarkerRow"));
		IconSizeBox = WidgetTree->ConstructWidget<USizeBox>(USizeBox::StaticClass(), TEXT("IconSize"));
		UOverlay* IconLayer = WidgetTree->ConstructWidget<UOverlay>(UOverlay::StaticClass(), TEXT("IconLayer"));
		ImgIcon = WidgetTree->ConstructWidget<UImage>(UImage::StaticClass(), TEXT("ImgIcon"));
		TxtSymbol = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TxtSymbol"));
		TxtBadge = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TxtBadge"));
		TxtName = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TxtName"));
		TxtDistance = WidgetTree->ConstructWidget<UTextBlock>(UTextBlock::StaticClass(), TEXT("TxtDistance"));

		WidgetTree->RootWidget = Row;
		IconSizeBox->SetWidthOverride(UWidgetSceneMarkerItem::IconSize);
		IconSizeBox->SetHeightOverride(UWidgetSceneMarkerItem::IconSize);
		IconSizeBox->AddChild(IconLayer);
		IconLayer->AddChild(ImgIcon);
		IconLayer->AddChild(TxtSymbol);
		if (UOverlaySlot* BadgeSlot = IconLayer->AddChildToOverlay(TxtBadge))
		{
			BadgeSlot->SetHorizontalAlignment(HAlign_Right);
			BadgeSlot->SetVerticalAlignment(VAlign_Top);
		}
		TxtBadge->SetFont(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 10));
		TxtSymbol->SetText(NSLOCTEXT("SceneMarker", "FallbackSymbol", "◆"));
		TxtSymbol->SetJustification(ETextJustify::Center);
		TxtSymbol->SetFont(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 18));
		TxtSymbol->SetRenderTransformPivot(FVector2D(0.5f));
		TxtName->SetFont(FCoreStyle::GetDefaultFontStyle(TEXT("Bold"), 13));
		TxtDistance->SetFont(FCoreStyle::GetDefaultFontStyle(TEXT("Regular"), 11));
		for(UTextBlock* Text : {TxtSymbol, TxtName, TxtDistance})
		{
			Text->SetColorAndOpacity(FSlateColor(FLinearColor::White));
			Text->SetShadowOffset(FVector2D(1.f));
			Text->SetShadowColorAndOpacity(FLinearColor(0.f, 0.f, 0.f, 0.85f));
		}

		if(UHorizontalBoxSlot* IconSlot = Row->AddChildToHorizontalBox(IconSizeBox))
		{
			IconSlot->SetVerticalAlignment(VAlign_Center);
			IconSlot->SetPadding(FMargin(0.f, 0.f, 5.f, 0.f));
		}
		UVerticalBox* Labels = WidgetTree->ConstructWidget<UVerticalBox>(UVerticalBox::StaticClass(), TEXT("Labels"));
		if(UHorizontalBoxSlot* LabelSlot = Row->AddChildToHorizontalBox(Labels)) LabelSlot->SetVerticalAlignment(VAlign_Center);
		if(UVerticalBoxSlot* NameSlot = Labels->AddChildToVerticalBox(TxtName)) NameSlot->SetHorizontalAlignment(HAlign_Left);
		if(UVerticalBoxSlot* DistanceSlot = Labels->AddChildToVerticalBox(TxtDistance)) DistanceSlot->SetHorizontalAlignment(HAlign_Left);
	}
	const TSharedRef<SWidget> Result = Super::RebuildWidget();
	SetMarkerView(MarkerView, bShowName, bShowDistance, IconStyleTag);
	return Result;
}

void UWidgetSceneMarkerItem::NativeConstruct()
{
	Super::NativeConstruct();
	if (!ThemeChangedHandle.IsValid())
	{
		ThemeChangedHandle = FWidgetThemeResolver::OnThemeChanged().AddUObject(this, &ThisClass::RefreshIcon);
	}
	RefreshIcon();
}

void UWidgetSceneMarkerItem::NativeDestruct()
{
	FWidgetThemeResolver::OnThemeChanged().Remove(ThemeChangedHandle);
	ThemeChangedHandle.Reset();
	Super::NativeDestruct();
}

void UWidgetSceneMarkerItem::SetMarkerView(const FSceneMarkerView& InMarkerView, bool bInShowName, bool bInShowDistance, FGameplayTag InIconStyleTag)
{
	MarkerView = InMarkerView;
	IconStyleTag = InIconStyleTag;
	bShowName = bInShowName;
	bShowDistance = bInShowDistance;
	SetToolTipText(MarkerView.Marker.Description.IsEmpty() ? MarkerView.Marker.DisplayName : MarkerView.Marker.Description);
	if (TxtBadge)
	{
		TxtBadge->SetText(MarkerView.Marker.Badge);
		TxtBadge->SetVisibility(MarkerView.Marker.Badge.IsEmpty() ? ESlateVisibility::Collapsed : ESlateVisibility::SelfHitTestInvisible);
	}
	RefreshIcon();
	if(TxtName)
	{
		TxtName->SetText(MarkerView.Marker.DisplayName);
		TxtName->SetVisibility(bInShowName && !MarkerView.bPlayer ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
	}
	if(TxtDistance)
	{
		TxtDistance->SetVisibility(bInShowDistance ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
	}
	RefreshDistance();
}

void UWidgetSceneMarkerItem::RefreshDistance()
{
	if (TxtDistance && bShowDistance)
	{
		const FText Format = MarkerView.Marker.bApproximateDistance ?
			NSLOCTEXT("SceneMarker", "ApproximateDistanceMeters", "约 {0} 米") :
			NSLOCTEXT("SceneMarker", "DistanceMeters", "{0} 米");
		TxtDistance->SetText(FText::Format(Format, FText::AsNumber(FMath::RoundToInt(MarkerView.Distance / 100.f))));
	}
}

void UWidgetSceneMarkerItem::RefreshIcon()
{
	IconExtent = FVector2D(IconSize);
	bool bStyledIcon = false;
	if(ImgIcon)
	{
		UClass* StyleClass = MarkerView.Marker.Icon.IsNull() && IconStyleTag.IsValid() ?
			FWidgetThemeResolver::ResolveClass(this, IconStyleTag, EWidgetStyleKind::Brush) : nullptr;
		const UCommonBrushStyle* Style = StyleClass ? StyleClass->GetDefaultObject<UCommonBrushStyle>() : nullptr;
		bStyledIcon = Style && Style->Brush.GetResourceObject();
		const TSoftObjectPtr<UTexture2D> DesiredIcon = MarkerView.bPlayer && MarkerView.Marker.Icon.IsNull() ? PlayerIcon : MarkerView.Marker.Icon;
		UTexture2D* DesiredTexture = bStyledIcon ? nullptr : DesiredIcon.LoadSynchronous();
		const bool bUsePlayerIcon = MarkerView.bPlayer && DesiredTexture;
		ImgIcon->SetColorAndOpacity(bStyledIcon || bUsePlayerIcon ? FLinearColor::White : MarkerView.Marker.Color);
		if (bStyledIcon)
		{
			ImgIcon->SetBrush(Style->Brush);
			if (Style->Brush.ImageSize.X > 0.f && Style->Brush.ImageSize.Y > 0.f &&
				FMath::IsFinite(Style->Brush.ImageSize.X) && FMath::IsFinite(Style->Brush.ImageSize.Y))
			{
				IconExtent = FVector2D(Style->Brush.ImageSize);
			}
		}
		else
		{
			FSlateBrush Brush;
			Brush.SetResourceObject(DesiredTexture);
			Brush.ImageSize = FVector2D(IconSize);
			ImgIcon->SetBrush(Brush);
		}
		ImgIcon->SetRenderTransformPivot(FVector2D(0.5f));
		ImgIcon->SetRenderScale(!bStyledIcon && bUsePlayerIcon ? FVector2D(0.9f) : FVector2D(1.f));
		if(!MarkerView.bPlayer) ImgIcon->SetRenderTransformAngle(0.f);
		ImgIcon->SetVisibility(bStyledIcon || DesiredTexture ? ESlateVisibility::SelfHitTestInvisible : ESlateVisibility::Collapsed);
	}
	if (IconSizeBox)
	{
		IconSizeBox->SetWidthOverride(IconExtent.X);
		IconSizeBox->SetHeightOverride(IconExtent.Y);
	}
	if(TxtSymbol)
	{
		TxtSymbol->SetText(MarkerView.bPlayer ? NSLOCTEXT("SceneMarker", "PlayerSymbol", "▲") :
			MarkerView.Marker.Symbol.IsEmpty() ? NSLOCTEXT("SceneMarker", "FallbackSymbol", "◆") : MarkerView.Marker.Symbol);
		TxtSymbol->SetColorAndOpacity(FSlateColor(MarkerView.Marker.Color));
		TxtSymbol->SetRenderScale(MarkerView.bPlayer ? FVector2D(4.f / 3.f) : FVector2D(1.f));
		if(!MarkerView.bPlayer) TxtSymbol->SetRenderTransformAngle(0.f);
		TxtSymbol->SetVisibility(ImgIcon && ImgIcon->GetBrush().GetResourceObject() ? ESlateVisibility::Collapsed : ESlateVisibility::SelfHitTestInvisible);
	}
}

void UWidgetSceneMarkerItem::UpdateMarkerState(const FSceneMarkerView& InMarkerView)
{
	MarkerView.Location = InMarkerView.Location;
	MarkerView.Distance = InMarkerView.Distance;
	MarkerView.Bearing = InMarkerView.Bearing;
	MarkerView.bTargetLoaded = InMarkerView.bTargetLoaded;
	MarkerView.bTracked = InMarkerView.bTracked;
	RefreshDistance();
}

void UWidgetSceneMarkerItem::SetPlayerRotation(float InAngle)
{
	if(MarkerView.bPlayer)
	{
		if(ImgIcon) ImgIcon->SetRenderTransformAngle(InAngle);
		if(TxtSymbol) TxtSymbol->SetRenderTransformAngle(InAngle);
	}
}
