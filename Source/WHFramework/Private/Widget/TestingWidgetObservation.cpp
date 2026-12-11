#include "Widget/TestingWidgetObservation.h"

#include "Blueprint/UserWidget.h"
#include "Blueprint/WidgetBlueprintLibrary.h"
#include "Blueprint/WidgetTree.h"
#include "CommonAnimatedSwitcher.h"
#include "Components/ListViewBase.h"
#include "Components/ComboBoxString.h"
#include "Components/EditableTextBox.h"
#include "Components/MultiLineEditableTextBox.h"
#include "Components/ScrollBox.h"
#include "Components/TextBlock.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Widget/Common/CommonButton.h"
#include "Widget/Common/CommonInput.h"
#include "Widget/Common/CommonOptionSelector.h"
#include "Widget/Common/CommonToggle.h"
#include "Widget/Screen/UserWidgetBase.h"
#include "Widget/WidgetModuleStatics.h"

namespace
{
	bool HasPlayerViewportRoot(const UUserWidget& Screen, const APlayerController& Player)
	{
		const UWorld* World = Player.GetWorld();
		const UGameInstance* Instance = World ? World->GetGameInstance() : nullptr;
		const bool bIncludeUnowned = Instance && Instance->GetLocalPlayers().Num() == 1;
		TSet<const UWidget*> Visited;
		for (const UWidget* Current = &Screen; Current && !Visited.Contains(Current);)
		{
			Visited.Add(Current);
			if (const UUserWidget* UserWidget = Cast<UUserWidget>(Current))
			{
				const APlayerController* Owner = UserWidget->GetOwningPlayer();
				if (UserWidget->GetWorld() != World || (Owner && Owner != &Player)) return false;
				if (UserWidget->IsInViewport()) return Owner || bIncludeUnowned;
			}
			if (const UWidget* Parent = Current->GetParent())
			{
				Current = Parent;
				continue;
			}
			const UUserWidget* Container = Current->GetTypedOuter<UUserWidget>();
			Current = Container && Container->GetRootWidget() == Current ? Container : nullptr;
		}
		return false;
	}
}

void FTestingWidgetObservation::CollectPlayerScreens(APlayerController& Player, TArray<UUserWidget*>& Screens)
{
	Screens.Reset();
	UWorld* World = Player.GetWorld();
	if (!World || !Player.IsLocalController()) return;
	const UGameInstance* Instance = World->GetGameInstance();
	const bool bIncludeUnowned = Instance && Instance->GetLocalPlayers().Num() == 1;
	UWidgetBlueprintLibrary::GetAllWidgetsOfClass(World, Screens, UUserWidget::StaticClass(), true);
	Screens.RemoveAll([&Player, World, bIncludeUnowned](const UUserWidget* Screen)
	{
		const APlayerController* Owner = Screen->GetOwningPlayer();
		const UUserWidgetBase* Registered = Cast<UUserWidgetBase>(Screen);
		return !Screen->IsInViewport() || Screen->GetWorld() != World ||
			(Owner ? Owner != &Player : !bIncludeUnowned) ||
			(Registered && !Registered->IsWidgetOpened());
	});
}

void FTestingWidgetObservation::CollectWidgets(UWidgetTree* Tree, TArray<UWidget*>& Widgets)
{
	TArray<UWidgetTree*> PendingTrees;
	TSet<UWidgetTree*> Visited;
	if (Tree) PendingTrees.Add(Tree);
	while (!PendingTrees.IsEmpty())
	{
		UWidgetTree* CurrentTree = PendingTrees.Pop();
		if (Visited.Contains(CurrentTree)) continue;
		Visited.Add(CurrentTree);
		TArray<UWidget*> Children;
		CurrentTree->GetAllWidgets(Children);
		for (UWidget* Child : Children)
		{
			Widgets.AddUnique(Child);
			if (const UUserWidget* Nested = Cast<UUserWidget>(Child); Nested && Nested->WidgetTree)
			{
				PendingTrees.Add(Nested->WidgetTree);
			}
			if (const UListViewBase* List = Cast<UListViewBase>(Child); List && IsControlAvailable(List))
			{
				for (UUserWidget* Entry : List->GetDisplayedEntryWidgets())
				{
					Widgets.AddUnique(Entry);
					if (Entry->WidgetTree) PendingTrees.Add(Entry->WidgetTree);
				}
			}
		}
	}
}

bool FTestingWidgetObservation::IsControlAvailable(const UWidget* Control)
{
	TSet<const UWidget*> Visited;
	for (const UWidget* Child = Control; Child && !Visited.Contains(Child);)
	{
		Visited.Add(Child);
		if (!Child->IsVisible() || !Child->GetIsEnabled()) return false;
		if (const UUserWidgetBase* Registered = Cast<UUserWidgetBase>(Child);
			Registered && Registered->GetWidgetTag().IsValid() && !Registered->IsWidgetOpened()) return false;
		if (const UCommonButton* Button = Cast<UCommonButton>(Child);
			Button && (Button->GetLocked() || !Button->NativeIsInteractable())) return false;
		UWidget* Parent = Child->GetParent();
		if (const UCommonAnimatedSwitcher* Switcher = Cast<UCommonAnimatedSwitcher>(Parent);
			Switcher && Switcher->GetActiveWidget() != Child) return false;
		Child = Parent ? Parent : Child->GetTypedOuter<UUserWidget>();
	}
	return Control != nullptr;
}

TSharedRef<FJsonObject> FTestingWidgetObservation::Scroll(APlayerController& Player, const FString& WidgetPath, float Delta)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), false);
	if (!Player.IsLocalController() || WidgetPath.IsEmpty() || !FMath::IsFinite(Delta))
	{
		Result->SetStringField(TEXT("error"), TEXT("A local player, widget path and finite scroll delta are required."));
		return Result;
	}
	TArray<UUserWidget*> Screens;
	CollectPlayerScreens(Player, Screens);
	for (UUserWidget* Screen : Screens)
	{
		if (!IsControlAvailable(Screen)) continue;
		TArray<UWidget*> Widgets;
		CollectWidgets(Screen->WidgetTree, Widgets);
		for (UWidget* Widget : Widgets)
		{
			if (Widget->GetPathName() != WidgetPath) continue;
			UScrollBox* ScrollBox = Cast<UScrollBox>(Widget);
			if (!ScrollBox || !IsControlAvailable(ScrollBox))
			{
				Result->SetStringField(TEXT("error"), TEXT("Target is not an available scroll box."));
				return Result;
			}
			const float Before = ScrollBox->GetScrollOffset();
			const float End = ScrollBox->GetScrollOffsetOfEnd();
			const float Requested = FMath::Clamp(Before + Delta, 0.f, FMath::Max(0.f, End));
			ScrollBox->SetScrollOffset(Requested);
			Result->SetBoolField(TEXT("success"), true);
			Result->SetStringField(TEXT("path"), WidgetPath);
			Result->SetNumberField(TEXT("before"), Before);
			Result->SetNumberField(TEXT("requested"), Requested);
			Result->SetNumberField(TEXT("end"), End);
			return Result;
		}
	}
	Result->SetStringField(TEXT("error"), TEXT("Scroll box not found in current player screens."));
	return Result;
}

TSharedRef<FJsonObject> FTestingWidgetObservation::ScrollToControl(APlayerController& Player, const FString& ScrollPath, const FString& ControlPath)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), false);
	TArray<UUserWidget*> Screens;
	CollectPlayerScreens(Player, Screens);
	for (UUserWidget* Screen : Screens)
	{
		if (!IsControlAvailable(Screen)) continue;
		TArray<UWidget*> Widgets;
		CollectWidgets(Screen->WidgetTree, Widgets);
		UScrollBox* ScrollBox = nullptr;
		UWidget* Control = nullptr;
		for (UWidget* Widget : Widgets)
		{
			if (Widget->GetPathName() == ScrollPath) ScrollBox = Cast<UScrollBox>(Widget);
			if (Widget->GetPathName() == ControlPath) Control = Widget;
		}
		if (!ScrollBox || !Control || !IsControlAvailable(ScrollBox) || !IsControlAvailable(Control)) continue;
		TSet<const UWidget*> Visited;
		for (const UWidget* Child = Control; Child && !Visited.Contains(Child);)
		{
			if (Child == ScrollBox)
			{
				ScrollBox->ScrollWidgetIntoView(Control, false, EDescendantScrollDestination::Center);
				Result->SetBoolField(TEXT("success"), true);
				Result->SetStringField(TEXT("scrollPath"), ScrollPath);
				Result->SetStringField(TEXT("controlPath"), ControlPath);
				return Result;
			}
			Visited.Add(Child);
			UWidget* Parent = Child->GetParent();
			Child = Parent ? Parent : Child->GetTypedOuter<UUserWidget>();
		}
	}
	Result->SetStringField(TEXT("error"), TEXT("Available scroll box and descendant control not found in the same player screen."));
	return Result;
}

TSharedRef<FJsonObject> FTestingWidgetObservation::Capture(APlayerController& Player, const FString& WidgetTag)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), Player.IsLocalController());
	if (!Player.IsLocalController())
	{
		Result->SetStringField(TEXT("error"), TEXT("A local player controller is required."));
		return Result;
	}
	Result->SetStringField(TEXT("player"), Player.GetPathName());
	Result->SetStringField(TEXT("world"), Player.GetWorld()->GetPathName());
	Result->SetNumberField(TEXT("worldSeconds"), Player.GetWorld()->GetTimeSeconds());
	TArray<UUserWidget*> Screens;
	if (WidgetTag.IsEmpty())
	{
		CollectPlayerScreens(Player, Screens);
	}
	else
	{
		const FGameplayTag Tag = FGameplayTag::RequestGameplayTag(FName(*WidgetTag), false);
		UUserWidgetBase* Screen = Tag.IsValid() ? UWidgetModuleStatics::GetUserWidgetByTag(&Player, Tag) : nullptr;
		if (!Screen || !HasPlayerViewportRoot(*Screen, Player) || !Screen->IsWidgetOpened() || !IsControlAvailable(Screen))
		{
			Result->SetBoolField(TEXT("success"), false);
			Result->SetStringField(TEXT("error"), TEXT("Widget tag is invalid or the player screen is not available."));
			Result->SetStringField(TEXT("widgetTag"), WidgetTag);
			return Result;
		}
		Screens.Add(Screen);
	}
	TArray<TSharedPtr<FJsonValue>> ScreenRows;
	for (UUserWidget* Screen : Screens)
	{
		const TSharedRef<FJsonObject> ScreenRow = MakeShared<FJsonObject>();
		ScreenRow->SetStringField(TEXT("path"), Screen->GetPathName());
		ScreenRow->SetStringField(TEXT("class"), Screen->GetClass()->GetPathName());
		TArray<UWidget*> Widgets;
		CollectWidgets(Screen->WidgetTree, Widgets);
		Widgets.AddUnique(Screen);
		TArray<TSharedPtr<FJsonValue>> WidgetRows;
		for (UWidget* Widget : Widgets)
		{
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("path"), Widget->GetPathName());
			Row->SetStringField(TEXT("class"), Widget->GetClass()->GetPathName());
			if (const UUserWidgetBase* Registered = Cast<UUserWidgetBase>(Widget))
			{
				Row->SetStringField(TEXT("tag"), Registered->GetWidgetTag().ToString());
			}
			Row->SetBoolField(TEXT("available"), IsControlAvailable(Widget));
			Row->SetBoolField(TEXT("visible"), Widget->IsVisible());
			Row->SetBoolField(TEXT("enabled"), Widget->GetIsEnabled());
			Row->SetBoolField(TEXT("focused"), Widget->HasUserFocus(&Player));
			if (const UTextBlock* Text = Cast<UTextBlock>(Widget)) Row->SetStringField(TEXT("text"), Text->GetText().ToString());
			if (const UScrollBox* Scroll = Cast<UScrollBox>(Widget))
			{
				Row->SetNumberField(TEXT("scrollOffset"), Scroll->GetScrollOffset());
				Row->SetNumberField(TEXT("scrollEnd"), Scroll->GetScrollOffsetOfEnd());
			}
			if (const UCommonInput* Input = Cast<UCommonInput>(Widget)) Row->SetStringField(TEXT("value"), Input->GetText().ToString());
			else if (const UEditableTextBox* TextBox = Cast<UEditableTextBox>(Widget)) Row->SetStringField(TEXT("value"), TextBox->GetText().ToString());
			else if (const UMultiLineEditableTextBox* MultiLine = Cast<UMultiLineEditableTextBox>(Widget)) Row->SetStringField(TEXT("value"), MultiLine->GetText().ToString());
			if (const UCommonToggle* Toggle = Cast<UCommonToggle>(Widget)) Row->SetBoolField(TEXT("checked"), Toggle->IsChecked());
			TArray<TSharedPtr<FJsonValue>> Options;
			if (const UCommonOptionSelector* Selector = Cast<UCommonOptionSelector>(Widget))
			{
				Row->SetNumberField(TEXT("optionIndex"), Selector->GetOptionIndex());
				for (const FString& Name : Selector->GetOptionNames()) Options.Add(MakeShared<FJsonValueString>(Name));
				Row->SetArrayField(TEXT("options"), Options);
			}
			else if (const UComboBoxString* Combo = Cast<UComboBoxString>(Widget))
			{
				Row->SetNumberField(TEXT("optionIndex"), Combo->GetSelectedIndex());
				for (int32 Index = 0; Index < Combo->GetOptionCount(); ++Index) Options.Add(MakeShared<FJsonValueString>(Combo->GetOptionAtIndex(Index)));
				Row->SetArrayField(TEXT("options"), Options);
			}
			const FGeometry& Geometry = Widget->GetCachedGeometry();
			const FVector2D Position = Geometry.GetAbsolutePosition();
			const FVector2D Size = Geometry.GetAbsoluteSize();
			Row->SetNumberField(TEXT("x"), Position.X);
			Row->SetNumberField(TEXT("y"), Position.Y);
			Row->SetNumberField(TEXT("width"), Size.X);
			Row->SetNumberField(TEXT("height"), Size.Y);
			WidgetRows.Add(MakeShared<FJsonValueObject>(Row));
		}
		ScreenRow->SetArrayField(TEXT("widgets"), WidgetRows);
		ScreenRows.Add(MakeShared<FJsonValueObject>(ScreenRow));
	}
	Result->SetArrayField(TEXT("screens"), ScreenRows);
	return Result;
}
