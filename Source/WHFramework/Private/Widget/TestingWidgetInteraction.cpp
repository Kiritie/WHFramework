#include "Widget/TestingWidgetInteraction.h"

#include "Blueprint/DragDropOperation.h"
#include "Blueprint/UserWidget.h"
#include "Components/Button.h"
#include "Components/ComboBoxString.h"
#include "Components/EditableTextBox.h"
#include "Components/MultiLineEditableTextBox.h"
#include "Components/SizeBox.h"
#include "Dom/JsonObject.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/SlateUser.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"
#include "Layout/Clipping.h"
#include "Slate/SObjectWidget.h"
#include "Slate/UMGDragDropOp.h"
#include "Templates/UnrealTemplate.h"
#include "Widget/Common/CommonButton.h"
#include "Widget/Common/CommonInput.h"
#include "Widget/Common/CommonOptionSelector.h"
#include "Widget/Common/CommonRange.h"
#include "Widget/Common/CommonToggle.h"
#include "Widget/TestingWidgetObservation.h"
#include "Widgets/SWindow.h"

UWidget* FTestingWidgetInteraction::FindControl(APlayerController& Player, const FString& Path)
{
	if (!IsValid(&Player) || Path.IsEmpty())
	{
		return nullptr;
	}
	TArray<UUserWidget*> Screens;
	FTestingWidgetObservation::CollectPlayerScreens(Player, Screens);
	for (UUserWidget* Screen : Screens)
	{
		if (!FTestingWidgetObservation::IsControlAvailable(Screen))
		{
			continue;
		}
		TArray<UWidget*> Widgets;
		FTestingWidgetObservation::CollectWidgets(Screen->WidgetTree, Widgets);
		Widgets.AddUnique(Screen);
		for (UWidget* Widget : Widgets)
		{
			if (Widget->GetPathName() == Path && FTestingWidgetObservation::IsControlAvailable(Widget))
			{
				return Widget;
			}
		}
	}
	return nullptr;
}

TSharedRef<FJsonObject> FTestingWidgetInteraction::Activate(APlayerController& Player, const FString& WidgetPath, bool bSetText, const FString& Value)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), false);
	Result->SetStringField(TEXT("path"), WidgetPath);
	Result->SetStringField(TEXT("mode"), TEXT("control_event_only"));
	Result->SetStringField(TEXT("businessResult"), TEXT("not_observed"));
	if (!IsInGameThread())
	{
		Result->SetStringField(TEXT("error"), TEXT("控件事件只能在游戏线程执行"));
		return Result;
	}
	UWidget* Control = FindControl(Player, WidgetPath);
	if (!Control)
	{
		Result->SetStringField(TEXT("error"), TEXT("控件不可用或路径已过期"));
		return Result;
	}
	if (bSetText)
	{
		if (UCommonOptionSelector* Option = Cast<UCommonOptionSelector>(Control))
		{
			int32 Index = INDEX_NONE;
			if (LexTryParseString(Index, *Value) && Option->GetOptionNames().IsValidIndex(Index))
			{
				Option->SetOptionIndex(Index, true);
				Result->SetBoolField(TEXT("success"), true);
			}
			else Result->SetStringField(TEXT("error"), TEXT("选项索引无效"));
		}
		else if (UComboBoxString* Combo = Cast<UComboBoxString>(Control))
		{
			int32 Index = INDEX_NONE;
			if (LexTryParseString(Index, *Value) && Index >= 0 && Index < Combo->GetOptionCount())
			{
				Combo->SetSelectedIndex(Index);
				Result->SetBoolField(TEXT("success"), true);
			}
			else Result->SetStringField(TEXT("error"), TEXT("选项索引无效"));
		}
		else if (UCommonRange* Range = Cast<UCommonRange>(Control))
		{
			double Number = 0.;
			if (LexTryParseString(Number, *Value) && FMath::IsFinite(Number) && FMath::Abs(Number) <= TNumericLimits<float>::Max())
			{
				struct FCommitParameters
				{
					float Number;
					ETextCommit::Type Method;
				} Parameters{static_cast<float>(Number), ETextCommit::OnEnter};
				Range->ProcessEvent(Range->FindFunctionChecked(TEXT("HandleSpinCommitted")), &Parameters);
				Result->SetBoolField(TEXT("success"), true);
			}
			else Result->SetStringField(TEXT("error"), TEXT("数值无效"));
		}
		else if (UCommonInput* Input = Cast<UCommonInput>(Control))
		{
			const UEditableTextBox* TextBox = Cast<UEditableTextBox>(Input->GetWidgetFromName(TEXT("TxtBox_Value")));
			const UMultiLineEditableTextBox* MultiLine = Cast<UMultiLineEditableTextBox>(Input->GetWidgetFromName(TEXT("MultiLine_Value")));
			if ((TextBox && FTestingWidgetObservation::IsControlAvailable(TextBox) && !TextBox->GetIsReadOnly()) ||
				(MultiLine && FTestingWidgetObservation::IsControlAvailable(MultiLine) && !MultiLine->GetIsReadOnly()))
			{
				Input->SetText(FText::FromString(Value), true);
				if (FindControl(Player, WidgetPath) == Input)
				{
					const FText CommittedText = Input->GetText();
					Result->SetBoolField(TEXT("committedTextMatchesRequest"), CommittedText.ToString() == Value);
					Input->OnTextCommitted.Broadcast(Input, CommittedText, ETextCommit::OnEnter);
					Result->SetBoolField(TEXT("success"), true);
				}
				else Result->SetStringField(TEXT("error"), TEXT("输入框在提交前已关闭"));
			}
			else Result->SetStringField(TEXT("error"), TEXT("输入框未构建或只读"));
		}
		else if (UEditableTextBox* TextBox = Cast<UEditableTextBox>(Control); TextBox && !TextBox->GetIsReadOnly())
		{
			const FText Text = FText::FromString(Value);
			TextBox->SetText(Text);
			if (FindControl(Player, WidgetPath) == TextBox)
			{
				const FText CommittedText = TextBox->GetText();
				Result->SetBoolField(TEXT("committedTextMatchesRequest"), CommittedText.ToString() == Value);
				TextBox->OnTextCommitted.Broadcast(CommittedText, ETextCommit::OnEnter);
				Result->SetBoolField(TEXT("success"), true);
			}
			else Result->SetStringField(TEXT("error"), TEXT("输入框在提交前已关闭"));
		}
		else if (UMultiLineEditableTextBox* MultiLineBox = Cast<UMultiLineEditableTextBox>(Control); MultiLineBox && !MultiLineBox->GetIsReadOnly())
		{
			const FText Text = FText::FromString(Value);
			MultiLineBox->SetText(Text);
			if (FindControl(Player, WidgetPath) == MultiLineBox)
			{
				const FText CommittedText = MultiLineBox->GetText();
				Result->SetBoolField(TEXT("committedTextMatchesRequest"), CommittedText.ToString() == Value);
				MultiLineBox->OnTextCommitted.Broadcast(CommittedText, ETextCommit::OnEnter);
				Result->SetBoolField(TEXT("success"), true);
			}
			else Result->SetStringField(TEXT("error"), TEXT("输入框在提交前已关闭"));
		}
		else Result->SetStringField(TEXT("error"), TEXT("目标不是输入控件"));
	}
	else if (UCommonButton* Button = Cast<UCommonButton>(Control); Button && Button->NativeIsInteractable() && !Button->GetLocked())
	{
		FName Event;
		if (Value.IsEmpty() || Value == TEXT("click")) Event = TEXT("HandleButtonClicked");
		else if (Value == TEXT("press")) Event = TEXT("HandleButtonPressed");
		else if (Value == TEXT("release")) Event = TEXT("HandleButtonReleased");
		if (!Event.IsNone())
		{
			Button->ProcessEvent(Button->FindFunctionChecked(Event), nullptr);
			Result->SetBoolField(TEXT("success"), true);
		}
		else Result->SetStringField(TEXT("error"), TEXT("不支持的按钮事件"));
	}
	else if (UCommonToggle* Toggle = Cast<UCommonToggle>(Control))
	{
		Toggle->SetIsChecked(!Toggle->IsChecked(), true);
		Result->SetBoolField(TEXT("success"), true);
	}
	else if (UButton* SlateButton = Cast<UButton>(Control))
	{
		SlateButton->OnClicked.Broadcast();
		Result->SetBoolField(TEXT("success"), true);
	}
	else Result->SetStringField(TEXT("error"), TEXT("目标按钮不可交互或控件类型不支持"));
	return Result;
}

TSharedRef<FJsonObject> FTestingWidgetInteraction::Drag(APlayerController& Player, const FString& SourceControlPath, const FString& TargetControlPath)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetBoolField(TEXT("success"), false);
	Result->SetStringField(TEXT("mode"), TEXT("control_event_only"));
	Result->SetBoolField(TEXT("coversPhysicalMouse"), false);
	Result->SetBoolField(TEXT("coversHitTesting"), false);
	Result->SetBoolField(TEXT("coversDragThreshold"), false);
	Result->SetBoolField(TEXT("coversSlateRouting"), false);
	Result->SetBoolField(TEXT("coversPreviewRendering"), false);
	Result->SetBoolField(TEXT("sourcePressed"), false);
	Result->SetBoolField(TEXT("dragCreated"), false);
	Result->SetBoolField(TEXT("dropHandled"), false);
	Result->SetStringField(TEXT("sourceCleanup"), TEXT("not_needed"));
	Result->SetStringField(TEXT("businessResult"), TEXT("not_observed"));
	Result->SetStringField(TEXT("sourcePath"), SourceControlPath);
	Result->SetStringField(TEXT("targetPath"), TargetControlPath);
	const auto Fail = [&Result](const TCHAR* Error)
	{
		Result->SetStringField(TEXT("error"), Error);
		return Result;
	};

	if (!IsInGameThread()) return Fail(TEXT("控件事件只能在游戏线程执行"));
	static bool bControlDragInProgress = false;
	if (bControlDragInProgress) return Fail(TEXT("控件拖放事件正在执行"));
	TGuardValue<bool> DragGuard(bControlDragInProgress, true);
	UWorld* World = Player.GetWorld();
	if (!World) return Fail(TEXT("玩家世界已失效"));
	if (!FSlateApplication::IsInitialized()) return Fail(TEXT("Slate尚未初始化"));
	if (SourceControlPath.IsEmpty() || TargetControlPath.IsEmpty())
	{
		return Fail(TEXT("请提供当前源控件和目标控件的完整路径"));
	}
	if (SourceControlPath == TargetControlPath) return Fail(TEXT("源控件和目标控件不能相同"));
	Result->SetStringField(TEXT("world"), World->GetPathName());
	ULocalPlayer* LocalPlayer = Player.GetLocalPlayer();
	const TSharedPtr<FSlateUser> SlateUser = LocalPlayer ? LocalPlayer->GetSlateUser() : nullptr;
	if (!SlateUser) return Fail(TEXT("本地玩家的 Slate 用户不可用"));
	const uint32 UserIndex = SlateUser->GetUserIndex();
	FSlateApplication& Slate = FSlateApplication::Get();
	bool bExistingDrag = false;
	Slate.ForEachUser([&bExistingDrag](FSlateUser& User)
	{
		bExistingDrag |= User.IsDragDropping();
	}, true);
	if (bExistingDrag) return Fail(TEXT("已有Slate拖放正在进行"));

	UWidget* SourceControl = FindControl(Player, SourceControlPath);
	UWidget* TargetControl = FindControl(Player, TargetControlPath);
	if (!SourceControl || !TargetControl) return Fail(TEXT("源控件或目标控件不存在，或路径已过期"));
	if (SourceControl == TargetControl) return Fail(TEXT("源控件和目标控件不能相同"));

	const auto FindObjectWidget = [](UWidget* Control) -> TSharedPtr<SObjectWidget>
	{
		const UUserWidget* UserWidget = Cast<UUserWidget>(Control);
		const TSharedPtr<SWidget> Cached = UserWidget ? UserWidget->GetCachedWidget() : nullptr;
		if (!Cached.IsValid() || Cached->GetType() != FName(TEXT("SObjectWidget")) ||
			Cached->GetWidgetClass().GetWidgetType() != SObjectWidget::StaticWidgetClass().GetWidgetType())
		{
			return nullptr;
		}
		const TSharedPtr<SObjectWidget> ObjectWidget = StaticCastSharedPtr<SObjectWidget>(Cached);
		return ObjectWidget->GetWidgetObject() == UserWidget ? ObjectWidget : nullptr;
	};
	const TSharedPtr<SObjectWidget> SourceSlate = FindObjectWidget(SourceControl);
	const TSharedPtr<SObjectWidget> TargetSlate = FindObjectWidget(TargetControl);
	if (!SourceSlate.IsValid() || !TargetSlate.IsValid())
	{
		return Fail(TEXT("源控件和目标控件必须是已构建的标准SObjectWidget"));
	}
	const auto IsCurrent = [&](UWidget* Control, const FString& Path, const TSharedPtr<SObjectWidget>& ObjectWidget)
	{
		if (!IsValid(World) || !IsValid(Control) || Control->GetWorld() != World ||
			FindControl(Player, Path) != Control ||
			!FTestingWidgetObservation::IsControlAvailable(Control) ||
			Control->GetCachedWidget().Get() != ObjectWidget.Get())
		{
			return false;
		}
		const TSharedPtr<SWindow> Window = Slate.FindWidgetWindow(ObjectWidget.ToSharedRef());
		if (!Window.IsValid() || !Window->IsVisible() || Window->IsWindowMinimized()) return false;
		TSet<const SWidget*> Visited;
		for (TSharedPtr<SWidget> Current = ObjectWidget; Current.IsValid(); Current = Current->GetParentWidget())
		{
			if (Visited.Contains(Current.Get()) || !Current->GetVisibility().IsVisible() || !Current->IsEnabled()) return false;
			Visited.Add(Current.Get());
		}
		const FGeometry& PaintGeometry = ObjectWidget->GetPaintSpaceGeometry();
		const FVector2D PaintSize = PaintGeometry.GetLocalSize();
		const FVector2D PaintCenter = PaintGeometry.GetAbsolutePositionAtCoordinates(FVector2D(.5f));
		if (!FMath::IsFinite(PaintSize.X) || !FMath::IsFinite(PaintSize.Y) || PaintSize.X <= 0.0 || PaintSize.Y <= 0.0 ||
			!FMath::IsFinite(PaintCenter.X) || !FMath::IsFinite(PaintCenter.Y) ||
			!Window->GetClippingRectangleInWindow().ContainsPoint(PaintCenter))
		{
			return false;
		}
		const TOptional<FSlateClippingState>& Clipping = ObjectWidget->GetCurrentClippingState();
		return !Clipping.IsSet() || Clipping->IsPointInside(PaintCenter);
	};
	const auto BothCurrent = [&]()
	{
		return IsCurrent(SourceControl, SourceControlPath, SourceSlate) &&
			IsCurrent(TargetControl, TargetControlPath, TargetSlate);
	};
	if (!BothCurrent()) return Fail(TEXT("源控件或目标控件不在可见的当前玩家页面中"));

	const FGeometry SourceGeometry = SourceSlate->GetTickSpaceGeometry();
	const FGeometry TargetGeometry = TargetSlate->GetTickSpaceGeometry();
	const FVector2D SourcePosition = SourceGeometry.GetAbsolutePositionAtCoordinates(FVector2D(.5f));
	const FVector2D TargetPosition = TargetGeometry.GetAbsolutePositionAtCoordinates(FVector2D(.5f));
	const auto IsGeometryValid = [](const FGeometry& Geometry, const FVector2D& Position)
	{
		const FVector2D Size = Geometry.GetLocalSize();
		return FMath::IsFinite(Size.X) && FMath::IsFinite(Size.Y) && Size.X > 0.0 && Size.Y > 0.0 &&
			FMath::IsFinite(Position.X) && FMath::IsFinite(Position.Y);
	};
	if (!IsGeometryValid(SourceGeometry, SourcePosition) || !IsGeometryValid(TargetGeometry, TargetPosition))
	{
		return Fail(TEXT("源控件或目标控件尚无有效布局"));
	}

	const FModifierKeysState Modifiers;
	const TSet<FKey> PressedButtons{EKeys::LeftMouseButton};
	const TSet<FKey> ReleasedButtons;
	const FPointerEvent DownEvent(UserIndex, 0, SourcePosition, SourcePosition, PressedButtons, EKeys::LeftMouseButton, 0.f, Modifiers);
	const FPointerEvent DragEvent(UserIndex, 0, TargetPosition, SourcePosition, PressedButtons, FKey(), 0.f, Modifiers);
	const FPointerEvent UpEvent(UserIndex, 0, TargetPosition, SourcePosition, ReleasedButtons, EKeys::LeftMouseButton, 0.f, Modifiers);
	const FReply DownReply = SourceSlate->OnMouseButtonDown(SourceGeometry, DownEvent);
	Result->SetBoolField(TEXT("sourcePressed"), true);
	Result->SetStringField(TEXT("sourceCleanup"), TEXT("source_no_longer_current"));
	if (!DownReply.IsEventHandled() || DownReply.GetDetectDragRequest().Get() != SourceSlate.Get() ||
		DownReply.GetDetectDragRequestButton() != EKeys::LeftMouseButton)
	{
		if (IsCurrent(SourceControl, SourceControlPath, SourceSlate))
		{
			SourceSlate->OnMouseButtonUp(SourceGeometry, UpEvent);
			Result->SetStringField(TEXT("sourceCleanup"), TEXT("mouse_released"));
		}
		return Fail(TEXT("源控件未请求左键拖放"));
	}
	if (!BothCurrent())
	{
		if (IsCurrent(SourceControl, SourceControlPath, SourceSlate))
		{
			const FReply CancelReply = SourceSlate->OnDragDetected(SourceGeometry, DragEvent);
			const TSharedPtr<FDragDropOperation> CancelOperation = CancelReply.GetDragDropContent();
			if (CancelOperation.IsValid())
			{
				CancelOperation->OnDrop(false, UpEvent);
				Result->SetStringField(TEXT("sourceCleanup"), TEXT("drag_cancelled"));
			}
			else
			{
				SourceSlate->OnMouseButtonUp(SourceGeometry, UpEvent);
				Result->SetStringField(TEXT("sourceCleanup"), TEXT("mouse_released"));
			}
		}
		return Fail(TEXT("按下后源控件或目标控件已失效"));
	}

	const FReply DragReply = SourceSlate->OnDragDetected(SourceGeometry, DragEvent);
	const TSharedPtr<FDragDropOperation> Operation = DragReply.GetDragDropContent();
	if (!DragReply.IsEventHandled() || !Operation.IsValid() || !Operation->IsOfType<FUMGDragDropOp>())
	{
		if (Operation.IsValid())
		{
			Operation->OnDrop(false, UpEvent);
			Result->SetStringField(TEXT("sourceCleanup"), TEXT("drag_cancelled"));
		}
		else if (IsCurrent(SourceControl, SourceControlPath, SourceSlate))
		{
			SourceSlate->OnMouseButtonUp(SourceGeometry, UpEvent);
			Result->SetStringField(TEXT("sourceCleanup"), TEXT("mouse_released"));
		}
		return Fail(TEXT("源控件未创建有效的UMG拖放操作"));
	}
	const TSharedPtr<FUMGDragDropOp> UMGOperation = StaticCastSharedPtr<FUMGDragDropOp>(Operation);
	Result->SetBoolField(TEXT("dragCreated"), true);
	if (!IsValid(UMGOperation->GetOperation()))
	{
		Operation->OnDrop(false, UpEvent);
		Result->SetStringField(TEXT("sourceCleanup"), TEXT("drag_cancelled"));
		return Fail(TEXT("UMG拖放操作缺少载荷"));
	}
	const UDragDropOperation* DragOperation = UMGOperation->GetOperation();
	Result->SetStringField(TEXT("operationClass"), DragOperation->GetClass()->GetPathName());
	const UWidget* DragVisual = DragOperation->DefaultDragVisual.Get();
	const USizeBox* VisualSizeBox = Cast<USizeBox>(DragVisual);
	const UWidget* VisualContent = VisualSizeBox ? VisualSizeBox->GetContent() : nullptr;
	Result->SetBoolField(TEXT("dragVisualPresent"), IsValid(DragVisual));
	Result->SetStringField(TEXT("dragVisualClass"), IsValid(DragVisual) ? DragVisual->GetClass()->GetPathName() : FString());
	Result->SetStringField(TEXT("dragVisualContentClass"), IsValid(VisualContent) ? VisualContent->GetClass()->GetPathName() : FString());
	Result->SetNumberField(TEXT("sourceWidth"), SourceGeometry.GetLocalSize().X);
	Result->SetNumberField(TEXT("sourceHeight"), SourceGeometry.GetLocalSize().Y);
	if (!BothCurrent())
	{
		Operation->OnDrop(false, UpEvent);
		Result->SetStringField(TEXT("sourceCleanup"), TEXT("drag_cancelled"));
		return Fail(TEXT("创建拖放操作后源控件或目标控件已失效"));
	}

	const FGeometry CurrentTargetGeometry = TargetSlate->GetTickSpaceGeometry();
	const FVector2D CurrentTargetPosition = CurrentTargetGeometry.GetAbsolutePositionAtCoordinates(FVector2D(.5f));
	if (!IsGeometryValid(CurrentTargetGeometry, CurrentTargetPosition))
	{
		Operation->OnDrop(false, UpEvent);
		Result->SetStringField(TEXT("sourceCleanup"), TEXT("drag_cancelled"));
		return Fail(TEXT("目标控件布局已失效"));
	}
	const FPointerEvent CurrentUpEvent(UserIndex, 0, CurrentTargetPosition, SourcePosition, ReleasedButtons, EKeys::LeftMouseButton, 0.f, Modifiers);
	const FReply DropReply = TargetSlate->OnDrop(CurrentTargetGeometry, FDragDropEvent(CurrentUpEvent, Operation));
	const bool bDropHandled = DropReply.IsEventHandled();
	Operation->OnDrop(bDropHandled, CurrentUpEvent);
	Result->SetStringField(TEXT("sourceCleanup"), bDropHandled ? TEXT("drop_finished") : TEXT("drag_cancelled"));
	Result->SetBoolField(TEXT("dropHandled"), bDropHandled);
	if (!bDropHandled) return Fail(TEXT("目标控件未接受放下事件"));
	Result->SetBoolField(TEXT("success"), true);
	return Result;
}
