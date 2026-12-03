#include "Asset/Authoring/SAssetAnimationTimelinePanel.h"

#include "Animation/Authoring/AnimationAuthoring.h"
#include "Asset/Authoring/SAssetAnimationTimeline.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "InputCoreTypes.h"
#include "Rendering/DrawElements.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetAnimationTimelinePanel"

namespace
{
	class SAssetKeyRuler : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SAssetKeyRuler) {}
			SLATE_ARGUMENT(TFunction<const FAnimationAuthoringClip*()>, ReadClip)
			SLATE_ARGUMENT(TFunction<double()>, ReadFrame)
			SLATE_ARGUMENT(TFunction<void(double)>, Scrub)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			ReadClip = InArgs._ReadClip;
			ReadFrame = InArgs._ReadFrame;
			Scrub = InArgs._Scrub;
			ForceVolatile(true);
		}

		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(400, 34); }
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Elements, int32 Layer, const FWidgetStyle&, bool) const override
		{
			const FAnimationAuthoringClip* Clip = ReadClip();
			if (!Clip) return Layer;
			const float Width = FMath::Max(Geometry.GetLocalSize().X - 16.f, 1.f);
			auto Position = [&](double Frame) { return 8.f + Width * FMath::Clamp(Frame / FMath::Max(Clip->NumFrames, 1), 0.0, 1.0); };
			TArray<FVector2D> Line = {FVector2D(8, 18), FVector2D(Width + 8, 18)};
			FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(), Line, ESlateDrawEffect::None, FLinearColor::Gray, true, 1.f);
			const int32 LabelCount = FMath::Max(1, FMath::FloorToInt(Width / 54.f));
			const int32 Step = FMath::Max(1, FMath::DivideAndRoundUp(Clip->NumFrames, LabelCount));
			auto DrawTick = [&](int32 Frame)
			{
				const float TickX = Position(Frame);
				const TArray<FVector2D> Tick = {FVector2D(TickX, 18), FVector2D(TickX, 23)};
				FSlateDrawElement::MakeLines(Elements, Layer + 1, Geometry.ToPaintGeometry(), Tick, ESlateDrawEffect::None, FLinearColor::Gray, true);
				const float LabelX = Frame == Clip->NumFrames ? FMath::Max(0.f, TickX - 22.f) : TickX + 3.f;
				FSlateDrawElement::MakeText(Elements, Layer + 1, Geometry.ToPaintGeometry(FVector2D(44, 14), FSlateLayoutTransform(FVector2D(LabelX, 2))),
					FString::FromInt(Frame), FCoreStyle::GetDefaultFontStyle("Regular", 8), ESlateDrawEffect::None, FLinearColor::White);
			};
			for (int32 Frame = 0; Frame < Clip->NumFrames; Frame += Step)
			{
				if (Frame == 0 || Position(Clip->NumFrames) - Position(Frame) >= 48.f)
				{
					DrawTick(Frame);
				}
			}
			DrawTick(Clip->NumFrames);
			const float X = Position(ReadFrame());
			Line = {FVector2D(X, 4), FVector2D(X, 31)};
			FSlateDrawElement::MakeLines(Elements, Layer + 2, Geometry.ToPaintGeometry(), Line, ESlateDrawEffect::None, FLinearColor(0.2f, 0.7f, 1.f), true, 2.f);
			return Layer + 2;
		}
		virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			if (Event.GetEffectingButton() != EKeys::LeftMouseButton) return FReply::Unhandled();
			const FAnimationAuthoringClip* Clip = ReadClip();
			if (!Clip) return FReply::Unhandled();
			const float X = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition()).X;
			Scrub(FMath::RoundToInt(FMath::Clamp((X - 8.f) / FMath::Max(Geometry.GetLocalSize().X - 16.f, 1.f), 0.f, 1.f) * Clip->NumFrames));
			return FReply::Handled();
		}
	private:
		TFunction<const FAnimationAuthoringClip*()> ReadClip;
		TFunction<double()> ReadFrame;
		TFunction<void(double)> Scrub;
	};

	class SAssetBoneTrack : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SAssetBoneTrack) {}
			SLATE_ARGUMENT(FGuid, Bone)
			SLATE_ARGUMENT(TFunction<const FAnimationAuthoringClip*()>, ReadClip)
			SLATE_ARGUMENT(TFunction<double()>, ReadFrame)
			SLATE_ARGUMENT(TFunction<void(FGuid, double, FGuid)>, Select)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Bone = InArgs._Bone;
			ReadClip = InArgs._ReadClip;
			ReadFrame = InArgs._ReadFrame;
			Select = InArgs._Select;
			ForceVolatile(true);
			SetToolTipText(LOCTEXT("BoneTrackTip", "Click a track or key to select this bone and frame. Gold: base keys; purple: layer keys."));
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			return FVector2D(300, 24);
		}

		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Elements, int32 Layer, const FWidgetStyle&, bool) const override
		{
			const FAnimationAuthoringClip* Clip = ReadClip();
			if (!Clip)
			{
				return Layer;
			}
			const float Width = FMath::Max(Geometry.GetLocalSize().X - 16.f, 1.f);
			auto FrameX = [&](double Frame) { return 8.f + Width * FMath::Clamp(Frame / FMath::Max(Clip->NumFrames, 1), 0.0, 1.0); };
			const TArray<FVector2D> Baseline = { FVector2D(8, 12), FVector2D(Width + 8, 12) };
			FSlateDrawElement::MakeLines(Elements, Layer, Geometry.ToPaintGeometry(), Baseline, ESlateDrawEffect::None, FLinearColor(0.19f, 0.19f, 0.19f), true, 1.f);
			auto DrawKeys = [&](const TArray<FAnimationAuthoringTrack>& Tracks, const FLinearColor& Color, float Y)
			{
				const FAnimationAuthoringTrack* Track = Tracks.FindByPredicate([this](const FAnimationAuthoringTrack& Item) { return Item.Bone == Bone; });
				if (!Track) return;
				for (const FAnimationAuthoringKey& Key : Track->Keys)
				{
					const FVector2D Point(FrameX(Key.Frame) - 3.5f, Y - 3.5f);
					FSlateDrawElement::MakeBox(Elements, Layer + 1, Geometry.ToPaintGeometry(FVector2D(7, 7), FSlateLayoutTransform(Point)), FAppStyle::GetBrush("WhiteBrush"), ESlateDrawEffect::None, Color);
				}
			};
			DrawKeys(Clip->Tracks, FLinearColor(1.f, 0.7f, 0.15f), 12.f);
			for (const FAnimationAuthoringLayer& AnimationLayer : Clip->Layers)
			{
				DrawKeys(AnimationLayer.Tracks, FLinearColor(0.7f, 0.4f, 1.f), 6.f);
			}
			const float X = FrameX(ReadFrame());
			const TArray<FVector2D> Playhead = { FVector2D(X, 0), FVector2D(X, 24) };
			FSlateDrawElement::MakeLines(Elements, Layer + 2, Geometry.ToPaintGeometry(), Playhead, ESlateDrawEffect::None, FLinearColor(0.2f, 0.7f, 1.f), true, 1.f);
			return Layer + 2;
		}

		virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			const FAnimationAuthoringClip* Clip = ReadClip();
			if (!Clip || Event.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				return FReply::Unhandled();
			}
			const FVector2D Local = Geometry.AbsoluteToLocal(Event.GetScreenSpacePosition());
			const float X = Local.X;
			const float Width = FMath::Max(Geometry.GetLocalSize().X - 16.f, 1.f);
			double Frame = FMath::RoundToInt(FMath::Clamp((X - 8.f) / Width, 0.f, 1.f) * Clip->NumFrames);
			float Distance = 7.f;
			FGuid SelectedLayer;
			auto SnapKeys = [&](const TArray<FAnimationAuthoringTrack>& Tracks, FGuid InLayer)
			{
				const FAnimationAuthoringTrack* Track = Tracks.FindByPredicate([this](const FAnimationAuthoringTrack& Item) { return Item.Bone == Bone; });
				if (!Track) return;
				for (const FAnimationAuthoringKey& Key : Track->Keys)
				{
					const float KeyX = 8.f + Width * static_cast<float>(Key.Frame) / FMath::Max(Clip->NumFrames, 1);
					if (FMath::Abs(X - KeyX) < Distance)
					{
						Distance = FMath::Abs(X - KeyX);
						Frame = Key.Frame;
						SelectedLayer = InLayer;
					}
				}
			};
			if (Local.Y < 9.f)
			{
				for (const FAnimationAuthoringLayer& AnimationLayer : Clip->Layers)
				{
					SnapKeys(AnimationLayer.Tracks, AnimationLayer.Id);
				}
			}
			else
			{
				SnapKeys(Clip->Tracks, FGuid());
			}
			if (SelectedLayer.IsValid())
			{
				TArray<const FAnimationAuthoringLayer*> MatchingLayers;
				for (const FAnimationAuthoringLayer& Layer : Clip->Layers)
				{
					const FAnimationAuthoringTrack* Track = Layer.Tracks.FindByPredicate(
						[this](const FAnimationAuthoringTrack& Item) { return Item.Bone == Bone; });
					if (Track && Track->Keys.ContainsByPredicate([Frame](const FAnimationAuthoringKey& Key) { return Key.Frame == Frame; }))
					{
						MatchingLayers.Add(&Layer);
					}
				}
				if (MatchingLayers.Num() > 1)
				{
					FMenuBuilder Menu(true, nullptr);
					for (const FAnimationAuthoringLayer* Layer : MatchingLayers)
					{
						Menu.AddMenuEntry(FText::FromName(Layer->Name), FText::GetEmpty(), FSlateIcon(),
							FUIAction(FExecuteAction::CreateSPLambda(SharedThis(this), [this, Frame, LayerId = Layer->Id]
							{
								Select(Bone, Frame, LayerId);
							})));
					}
					FSlateApplication::Get().PushMenu(AsShared(), FWidgetPath(), Menu.MakeWidget(),
						Event.GetScreenSpacePosition(), FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
					return FReply::Handled();
				}
			}
			Select(Bone, Frame, SelectedLayer);
			return FReply::Handled();
		}

	private:
		FGuid Bone;
		TFunction<const FAnimationAuthoringClip*()> ReadClip;
		TFunction<double()> ReadFrame;
		TFunction<void(FGuid, double, FGuid)> Select;
	};
}

void SAssetAnimationTimelinePanel::Construct(const FArguments& Args)
{
	Bindings = Args._Bindings;
	const TSharedRef<SWidget> Body =
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[MakePlayback()]
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[MakeKeyEditing()]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(8, 0)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(160)
				[
					SNew(SSearchBox).HintText(LOCTEXT("FilterBoneTracks", "Filter bones"))
					.OnTextChanged_Lambda([this](const FText& Text)
					{
						TrackSearch = Text.ToString();
						RefreshTracks();
					})
				]
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SAssetKeyRuler)
				.IsEnabled_Lambda([this] { return Bindings.CanControlPlayback(); })
				.ReadClip(Bindings.ReadClip)
				.ReadFrame(Bindings.ReadFrame)
				.Scrub(Bindings.Scrub)
			]
		]
		+ SVerticalBox::Slot().FillHeight(1).Padding(8, 0)
		[
			SNew(SBox).MaxDesiredHeight(160)
			[
				SNew(SScrollBox).Clipping(EWidgetClipping::ClipToBounds)
				+ SScrollBox::Slot()[SAssignNew(Tracks, SVerticalBox)]
			]
		];
	ChildSlot
	[
		SNew(SOverlay)
		+ SOverlay::Slot()
		[
			SNew(STextBlock).Text(LOCTEXT("SelectAnimationHint", "Select or create an animation in the Outliner."))
			.Visibility_Lambda([this] { return Bindings.ReadClip() ? EVisibility::Collapsed : EVisibility::Visible; })
		]
		+ SOverlay::Slot()
		[
			SNew(SBox).Clipping(EWidgetClipping::ClipToBounds)
			.IsEnabled_Lambda([] { return GEditor && !GEditor->PlayWorld; })
			.Visibility_Lambda([this] { return Bindings.ReadClip() ? EVisibility::Visible : EVisibility::Collapsed; })
			[Body]
		]
	];
	RefreshTracks();
}

TSharedRef<SWidget> SAssetAnimationTimelinePanel::MakePlayback()
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4)
		[
			SNew(STextBlock).Text_Lambda([this]
			{
				const FAnimationAuthoringClip* Clip = Bindings.ReadClip();
				return Clip ? FText::FromName(Clip->Name) : FText::GetEmpty();
			})
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(4)
		[
			SNew(SButton).IsEnabled_Lambda([this] { return Bindings.CanControlPlayback(); })
			.ToolTipText(LOCTEXT("PlayPause", "Play / Pause")).OnClicked_Lambda([this]
			{
				Bindings.TogglePlayback();
				return FReply::Handled();
			})
			[
				SNew(SImage).Image_Lambda([this]
				{
					return FAppStyle::GetBrush(Bindings.IsPlaying() ? "Animation.Pause" : "Animation.Forward");
				})
			]
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(4)
		[
			SNew(SButton).IsEnabled_Lambda([this] { return Bindings.CanControlPlayback(); })
			.ToolTipText(LOCTEXT("PreviousFrame", "Previous frame")).OnClicked_Lambda([this]
			{
				Bindings.Scrub(Bindings.ReadFrame() - 1.0);
				return FReply::Handled();
			})
			[SNew(SImage).Image(FAppStyle::GetBrush("Animation.Backward_Step"))]
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(4)
		[
			SNew(SButton).IsEnabled_Lambda([this] { return Bindings.CanControlPlayback(); })
			.ToolTipText(LOCTEXT("NextFrame", "Next frame")).OnClicked_Lambda([this]
			{
				Bindings.Scrub(Bindings.ReadFrame() + 1.0);
				return FReply::Handled();
			})
			[SNew(SImage).Image(FAppStyle::GetBrush("Animation.Forward_Step"))]
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(4)
		[
			SNew(SBox).WidthOverride(76)
			[
				SNew(SNumericEntryBox<double>).IsEnabled_Lambda([this] { return Bindings.CanControlPlayback(); }).MinValue(0.0)
				.Value_Lambda([this] { return TOptional<double>(Bindings.ReadFrame()); })
				.OnValueCommitted_Lambda([this](double Value, ETextCommit::Type) { Bindings.Scrub(Value); })
			]
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0)
		[
			SNew(STextBlock).Text_Lambda([this]
			{
				const FAnimationAuthoringClip* Clip = Bindings.ReadClip();
				const double Rate = Clip ? FMath::Max(1, Clip->FrameRate) : 1.0;
				return FText::FromString(FString::Printf(TEXT("%.2f / %.2f s"), Bindings.ReadFrame() / Rate, Clip ? Clip->NumFrames / Rate : 0.0));
			})
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(4)
		[
			SNew(SComboButton).IsEnabled_Lambda([this] { return Bindings.CanControlPlayback(); }).OnGetMenuContent_Lambda([this]
			{
				FMenuBuilder Menu(true, nullptr);
				for (const float Rate : {0.25f, 0.5f, 1.0f, 1.5f, 2.0f})
				{
					Menu.AddMenuEntry(FText::FromString(FString::Printf(TEXT("%.2gx"), Rate)), FText::GetEmpty(), FSlateIcon(),
						FUIAction(FExecuteAction::CreateSPLambda(SharedThis(this), [this, Rate] { Bindings.SetPlaybackRate(Rate); }), FCanExecuteAction(),
						FIsActionChecked::CreateSPLambda(SharedThis(this), [this, Rate] { return Bindings.ReadPlaybackRate() == Rate; })),
						NAME_None, EUserInterfaceActionType::RadioButton);
				}
				return Menu.MakeWidget();
			})
			.ButtonContent()
			[
				SNew(STextBlock).Text_Lambda([this]
				{
					return FText::FromString(FString::Printf(TEXT("%.2gx"), Bindings.ReadPlaybackRate()));
				})
			]
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(2)
		[
			SNew(SComboButton).ButtonContent()[SNew(STextBlock).Text(LOCTEXT("TimingMenu", "Timing"))]
			.MenuContent()[MakeTiming()]
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(2)
		[
			SNew(SComboButton).ButtonContent()[SNew(STextBlock).Text(LOCTEXT("KeysMenu", "Keys"))]
			.MenuContent()[SNew(SBox).WidthOverride(650)[MakeKeyRanges()]]
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(2)
		[
			SNew(SComboButton).ButtonContent()[SNew(STextBlock).Text(LOCTEXT("CurvesMenu", "Curves"))]
			.MenuContent()[SNew(SBox).WidthOverride(620).MaxDesiredHeight(440)[SNew(SScrollBox) + SScrollBox::Slot()[MakeCurves()]]]
		];
}

TSharedRef<SWidget> SAssetAnimationTimelinePanel::MakeTiming()
{
	return SNew(SHorizontalBox).IsEnabled_Lambda([this] { return Bindings.CanEditClip(); })
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4)
		[SNew(STextBlock).Text(LOCTEXT("AnimationTiming", "Animation: start 0   end"))]
		+ SHorizontalBox::Slot().AutoWidth().Padding(4)
		[
			SNew(SBox).WidthOverride(72)
			[
				SNew(SNumericEntryBox<int32>).MinValue(1).MaxValue(18000)
				.Value_Lambda([this]() -> TOptional<int32>
				{
					const FAnimationAuthoringClip* Clip = Bindings.ReadClip();
					return Clip ? TOptional<int32>(Clip->NumFrames) : TOptional<int32>();
				})
				.OnValueCommitted_Lambda([this](int32 Value, ETextCommit::Type)
				{
					const FAnimationAuthoringClip* Source = Bindings.ReadClip();
					if (!Source || !Bindings.CanEditClip() || Source->NumFrames == Value)
					{
						return;
					}
					FAnimationAuthoringClip Clip = *Source;
					FString Error;
					if (!FAnimationAuthoring::Retime(Clip, Value, Error))
					{
						Bindings.ReportError(Error);
						return;
					}
					if (Bindings.CommitClip(Clip, Bindings.ReadRevision(), LOCTEXT("RetimeClip", "Retime Animation")))
					{
						Bindings.Scrub(Bindings.ReadFrame());
					}
				})
			]
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4)
		[SNew(STextBlock).Text(LOCTEXT("FrameRateLabel", "fps"))]
		+ SHorizontalBox::Slot().AutoWidth().Padding(4)
		[
			SNew(SBox).WidthOverride(64)
			[
				SNew(SNumericEntryBox<int32>).MinValue(1).MaxValue(240)
				.Value_Lambda([this]() -> TOptional<int32>
				{
					const FAnimationAuthoringClip* Clip = Bindings.ReadClip();
					return Clip ? TOptional<int32>(Clip->FrameRate) : TOptional<int32>();
				})
				.OnValueCommitted_Lambda([this](int32 Value, ETextCommit::Type)
				{
					const FAnimationAuthoringClip* Source = Bindings.ReadClip();
					const int32 Rate = FMath::Clamp(Value, 1, 240);
					if (Source && Bindings.CanEditClip() && Source->FrameRate != Rate)
					{
						FAnimationAuthoringClip Clip = *Source;
						Clip.FrameRate = Rate;
						Bindings.CommitClip(Clip, Bindings.ReadRevision(), LOCTEXT("SetClipFrameRate", "Set Animation Frame Rate"));
					}
				})
			]
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4)
		[SNew(STextBlock).Text(LOCTEXT("RetimeHint", "Changing end retimes keys"))];
}

TSharedRef<SWidget> SAssetAnimationTimelinePanel::MakeKeyEditing()
{
	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
	Row->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)
	[
		SNew(STextBlock).Text_Lambda([this]
		{
			const FAnimationAuthoringClip* Clip = Bindings.ReadClip();
			const FGuid SelectedLayer = Bindings.ReadLayer();
			const FGuid SelectedBone = Bindings.ReadBone();
			const FAnimationAuthoringLayer* Layer = Clip ? Clip->Layers.FindByPredicate(
				[SelectedLayer](const FAnimationAuthoringLayer& Entry) { return Entry.Id == SelectedLayer; }) : nullptr;
			const FAnimationAuthoringBone* Bone = CachedBones.FindByPredicate(
				[SelectedBone](const FAnimationAuthoringBone& Entry) { return Entry.Id == SelectedBone; });
			return FText::Format(LOCTEXT("KeyEditingTarget", "{0} · {1} · Frame {2}"),
				Bone ? FText::FromName(Bone->Name) : LOCTEXT("NoKeyBone", "Select bone"),
				Layer ? FText::FromName(Layer->Name) : LOCTEXT("BaseKeyTrack", "Base track"),
				FText::AsNumber(FMath::RoundToInt(Bindings.ReadFrame())));
		})
	];
	const auto AddKeyButton = [&Row](const FText& Text, FName Icon, const TFunction<void()>& Action, const TFunction<bool()>& IsEnabled)
	{
		if (Action)
		{
			Row->AddSlot().AutoWidth().Padding(4)
			[
				SNew(SButton).ToolTipText(Text)
				.IsEnabled_Lambda([IsEnabled] { return !IsEnabled || IsEnabled(); })
				.OnClicked_Lambda([Action]
				{
					Action();
					return FReply::Handled();
				})
				[SNew(SImage).Image(FAppStyle::GetBrush(Icon))]
			];
		}
	};
	AddKeyButton(LOCTEXT("EditPose", "Edit Pose"), "Icons.Edit", Bindings.EditPose, Bindings.CanSetKey);
	AddKeyButton(LOCTEXT("SetKey", "Set Key"), "Sequencer.Outliner.AddKey", Bindings.SetKey, Bindings.CanSetKey);
	AddKeyButton(LOCTEXT("DeleteKey", "Delete Key"), "Icons.Delete", Bindings.RemoveKey, Bindings.CanRemoveKey);
	return Row;
}

TSharedRef<SWidget> SAssetAnimationTimelinePanel::MakeKeyRanges()
{
	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
	Row->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)
	[SNew(STextBlock).Text(LOCTEXT("KeyRange", "Key Range: Start / End / Offset"))];
	for (int32* Value : {&KeyFirst, &KeyLast, &KeyOffset})
	{
		Row->AddSlot().FillWidth(0.15f).Padding(4)
		[
			SNew(SNumericEntryBox<int32>)
			.Value_Lambda([Value] { return TOptional<int32>(*Value); })
			.OnValueCommitted_Lambda([Value](int32 EditedValue, ETextCommit::Type) { *Value = EditedValue; })
		];
	}
	Row->AddSlot().AutoWidth().Padding(4)
	[
		SNew(SButton).Text(LOCTEXT("MoveKeys", "Move Keys")).IsEnabled_Lambda([this] { return Bindings.CanEditTrack(); })
		.OnClicked_Lambda([this]
		{
			MoveKeys(false);
			return FReply::Handled();
		})
	];
	Row->AddSlot().AutoWidth().Padding(4)
	[
		SNew(SButton).Text(LOCTEXT("CopyKeys", "Copy Keys")).IsEnabled_Lambda([this] { return Bindings.CanEditTrack(); })
		.OnClicked_Lambda([this]
		{
			MoveKeys(true);
			return FReply::Handled();
		})
	];
	if (Bindings.SavePose)
	{
		Row->AddSlot().AutoWidth().Padding(4)
		[
			SNew(SButton).Text(LOCTEXT("NewPose", "New Pose")).OnClicked_Lambda([this]
			{
				Bindings.SavePose();
				return FReply::Handled();
			})
		];
	}
	return Row;
}

TSharedRef<SWidget> SAssetAnimationTimelinePanel::MakeCurves()
{
	return SNew(SAssetAnimationTimeline)
		.ReadClip([this]() -> TOptional<FAnimationAuthoringClip>
		{
			const FAnimationAuthoringClip* Clip = Bindings.ReadClip();
			return Clip ? TOptional<FAnimationAuthoringClip>(*Clip) : TOptional<FAnimationAuthoringClip>();
		})
		.ReadBone(Bindings.ReadBone)
		.ReadFrame(Bindings.ReadFrame)
		.ReadLayer(Bindings.ReadLayer)
		.SelectLayer(Bindings.SelectLayer)
		.CanEditTrack(Bindings.CanEditTrack)
		.ReadReference([this]
		{
			const FGuid Selected = Bindings.ReadBone();
			const FAnimationAuthoringBone* Bone = CachedBones.FindByPredicate(
				[Selected](const FAnimationAuthoringBone& Entry) { return Entry.Id == Selected; });
			return Bone ? Bone->LocalTransform : FTransform::Identity;
		})
		.ReadRevision(Bindings.ReadRevision)
		.CommitClip([this](const FAnimationAuthoringClip& Clip, const FGuid& Revision)
		{
			return Bindings.CommitClip(Clip, Revision, LOCTEXT("TimelineEdit", "Edit Animation Layers and Curves"));
		})
		.Scrub(Bindings.Scrub);
}

void SAssetAnimationTimelinePanel::MoveKeys(bool bCopy)
{
	const FAnimationAuthoringClip* Source = Bindings.ReadClip();
	if (!Source || !Bindings.CanEditTrack())
	{
		return;
	}
	FAnimationAuthoringClip Clip = *Source;
	FString Error;
	if (!FAnimationAuthoring::MoveKeys(Clip, Bindings.ReadBone(), KeyFirst, KeyLast, KeyOffset, bCopy, Error, Bindings.ReadLayer()))
	{
		Bindings.ReportError(Error);
		return;
	}
	Bindings.CommitClip(Clip, Bindings.ReadRevision(), bCopy ? LOCTEXT("CopyKeysTransaction", "Copy Keys") : LOCTEXT("MoveKeysTransaction", "Move Keys"));
}

void SAssetAnimationTimelinePanel::RefreshTracks()
{
	if (!Tracks)
	{
		return;
	}
	CachedBones.Reset();
	Bindings.ReadBones(CachedBones);
	TArray<TPair<FGuid, FName>> Bones;
	for (const FAnimationAuthoringBone& Bone : CachedBones)
	{
		if (TrackSearch.IsEmpty() || Bone.Name.ToString().Contains(TrackSearch))
		{
			Bones.Emplace(Bone.Id, Bone.Name);
		}
	}
	if (bTracksInitialized && Bones == FilteredBones)
	{
		return;
	}
	FilteredBones = MoveTemp(Bones);
	bTracksInitialized = true;
	Tracks->ClearChildren();
	if (FilteredBones.IsEmpty())
	{
		Tracks->AddSlot().AutoHeight().Padding(4)
		[SNew(STextBlock).Text(LOCTEXT("NoMatchingBones", "No matching bone tracks"))];
	}
	for (const TPair<FGuid, FName>& Bone : FilteredBones)
	{
		const FGuid BoneId = Bone.Key;
		Tracks->AddSlot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(160).HeightOverride(24)
				[
					SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.OnClicked_Lambda([this, BoneId]
					{
						Bindings.SelectBone(BoneId, Bindings.ReadFrame(), FGuid());
						return FReply::Handled();
					})
					[
						SNew(STextBlock).Text(FText::FromName(Bone.Value))
						.ColorAndOpacity_Lambda([this, BoneId]
						{
							return Bindings.ReadBone() == BoneId ? FSlateColor(FLinearColor(0.3f, 0.75f, 1.f)) : FSlateColor::UseForeground();
						})
					]
				]
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SAssetBoneTrack).Bone(BoneId)
				.ReadClip(Bindings.ReadClip)
				.ReadFrame(Bindings.ReadFrame)
				.Select(Bindings.SelectBone)
			]
		];
	}
}

#undef LOCTEXT_NAMESPACE
