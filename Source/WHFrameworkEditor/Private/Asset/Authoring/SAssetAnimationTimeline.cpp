#include "Asset/Authoring/SAssetAnimationTimeline.h"
#include "Animation/Authoring/AnimationAuthoring.h"
#include "InputCoreTypes.h"
#include "Rendering/DrawElements.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#define LOCTEXT_NAMESPACE "VoxelAnimationTimeline"
void SAssetAnimationTimeline::Construct(const FArguments& InArgs)
{
	ReadClip = InArgs._ReadClip;
	ReadBone = InArgs._ReadBone;
	ReadFrame = InArgs._ReadFrame;
	ReadLayer = InArgs._ReadLayer;
	SelectLayer = InArgs._SelectLayer;
	CanEditTrack = InArgs._CanEditTrack;
	ReadReference = InArgs._ReadReference;
	ReadRevision = InArgs._ReadRevision;
	CommitClip = InArgs._CommitClip;
	Scrub = InArgs._Scrub;
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox);
	auto Row = [&Body](const FText& Label)
	{
		TSharedRef<SHorizontalBox> Result = SNew(SHorizontalBox);
		Body->AddSlot().AutoHeight().Padding(2)
		[
			SNew(SExpandableArea).InitiallyCollapsed(true)
			.HeaderContent()[SNew(STextBlock).Text(Label)]
			.BodyContent()[SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[Result]]
		];
		return Result;
	};
	auto Button = [](const TSharedRef<SHorizontalBox>& InRow, const FText& InText, FOnClicked InAction)
	{
		InRow->AddSlot().AutoWidth().Padding(2)[SNew(SButton).Text(InText).OnClicked(InAction)];
	};
	TSharedRef<SHorizontalBox> Layers = Row(LOCTEXT("LayerTools", "Layers"));
	Button(Layers, LOCTEXT("PreviousLayer", "Previous Layer"), FOnClicked::CreateLambda([this]
	{
		return ChangeLayer(-1);
	}));
	Button(Layers, LOCTEXT("NextLayer", "Next Layer"), FOnClicked::CreateLambda([this]
	{
		return ChangeLayer(1);
	}));
	Button(Layers, LOCTEXT("AddLayer", "Add Layer"), FOnClicked::CreateSP(this, &SAssetAnimationTimeline::AddLayer));
	Button(Layers, LOCTEXT("Mute", "Mute"), FOnClicked::CreateLambda([this]
	{
		return ToggleLayer(false);
	}));
	Button(Layers, LOCTEXT("Solo", "Solo"), FOnClicked::CreateLambda([this]
	{
		return ToggleLayer(true);
	}));
	Button(Layers, LOCTEXT("Blend", "Override / Additive"), FOnClicked::CreateSP(this, &SAssetAnimationTimeline::ToggleBlend));
	Button(Layers, LOCTEXT("Up", "Move Up"), FOnClicked::CreateLambda([this]
	{
		return MoveLayer(-1);
	}));
	Button(Layers, LOCTEXT("Down", "Move Down"), FOnClicked::CreateLambda([this]
	{
		return MoveLayer(1);
	}));
	Layers->AddSlot().FillWidth(1).Padding(2)[SNew(SNumericEntryBox<float>).MinValue(0).MaxValue(1)
	.Value_Lambda([this]() -> TOptional<float>
	{
		auto Clip = ReadClip();
		if (Clip.IsSet())
		{
			for (const auto& Layer : Clip->Layers)
			{
				if (Layer.Id == ReadLayer())
				{
					return Layer.Weight;
				}
			}
		}
		return {};
	})
	.OnValueCommitted_Lambda([this](float InValue, ETextCommit::Type)
	{
		EditLayerWeight(InValue);
	})];
	TSharedRef<SHorizontalBox> Range = Row(LOCTEXT("PlaybackRangeTools", "Playback range and channels"));
	for (const bool bStart : {true, false})
	{
		Range->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)
		[SNew(STextBlock).Text(bStart ? LOCTEXT("PlaybackStart", "Start frame") : LOCTEXT("PlaybackEnd", "End frame"))];
		Range->AddSlot().AutoWidth().Padding(4)
		[SNew(SBox).WidthOverride(72)
		[
			SNew(SNumericEntryBox<int32>).MinValue(0)
			.Value_Lambda([this, bStart] { return GetRangeFrame(bStart); })
			.IsEnabled_Lambda([this] { const auto Clip = ReadClip(); return Clip.IsSet() && !Clip->bLocked; })
			.OnValueCommitted_Lambda([this, bStart](int32 InValue, ETextCommit::Type InCommit)
			{
				const TOptional<int32> Current = GetRangeFrame(bStart);
				if (InCommit != ETextCommit::OnCleared && Current.IsSet() && Current.GetValue() != InValue)
				{
					SetRange(true, bStart, InValue);
				}
			})
		]];
	}
	Body->AddSlot().AutoHeight().Padding(4)
	[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this] { return RangeFeedback; })
		.Visibility_Lambda([this]
		{
			const auto Clip = ReadClip();
			return Clip.IsSet() && Clip->Id == RangeFeedbackClip && !RangeFeedback.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed;
		})];

	Button(Range, LOCTEXT("AllRange", "Full Range"), FOnClicked::CreateLambda([this]
	{
		return SetRange(false);
	}));
	Button(Range, LOCTEXT("Channel", "Switch Channel"), FOnClicked::CreateLambda([this]
	{
		Channel = (Channel + 1) % 9;
		return FReply::Handled();
	}));
	TSharedRef<SHorizontalBox> Key = Row(LOCTEXT("SelectedKeyTools", "Selected key"));
	for (int32 Field = 0; Field < 3; ++Field)
	{
		Key->AddSlot().FillWidth(1).Padding(2)[SNew(SNumericEntryBox<double>).Value_Lambda([this, Field]
		{
			return GetSelected(Field);
		})
		.OnValueCommitted_Lambda([this, Field](double InValue, ETextCommit::Type)
		{
			EditSelected(InValue, Field);
		})];
	}
	Button(Key, LOCTEXT("Interpolation", "Interpolation"), FOnClicked::CreateLambda([this]
	{
		return EditSelected(0, 3);
	}));
	Button(Key, LOCTEXT("RemoveKey", "Delete Selected Key"), FOnClicked::CreateLambda([this]
	{
		return EditSelected(0, 4);
	}));
	Body->AddSlot().AutoHeight()[SNew(STextBlock).Text_Lambda([this]
	{
		return GetCaption();
	})];
	Body->AddSlot().FillHeight(1)[SAssignNew(GraphArea, SBox).MinDesiredHeight(180)];
	ChildSlot[SNew(SBox).MinDesiredHeight(340)[Body]];
}

FAnimationAuthoringTrack* SAssetAnimationTimeline::Track(FAnimationAuthoringClip& InClip) const
{
	TArray<FAnimationAuthoringTrack>* Tracks = &InClip.Tracks;
	if (ReadLayer().IsValid())
	{
		auto* Layer = InClip.Layers.FindByPredicate([this](const auto& InLayer)
		{
			return InLayer.Id == ReadLayer();
		});
		if (!Layer)
		{
			return nullptr;
		}
		Tracks = &Layer->Tracks;
	}
	const FGuid Bone = ReadBone();
	return Tracks->FindByPredicate([&Bone](const auto& InTrack)
	{
		return InTrack.Bone == Bone;
	});
}

const FAnimationAuthoringTrack* SAssetAnimationTimeline::Track(const FAnimationAuthoringClip& InClip) const
{
	const TArray<FAnimationAuthoringTrack>* Tracks = &InClip.Tracks;
	if (ReadLayer().IsValid())
	{
		const auto* Layer = InClip.Layers.FindByPredicate([this](const auto& InLayer)
		{
			return InLayer.Id == ReadLayer();
		});
		if (!Layer)
		{
			return nullptr;
		}
		Tracks = &Layer->Tracks;
	}
	const FGuid Bone = ReadBone();
	return Tracks->FindByPredicate([&Bone](const auto& InTrack)
	{
		return InTrack.Bone == Bone;
	});
}

FReply SAssetAnimationTimeline::ChangeLayer(int32 InDirection)
{
	auto Clip = ReadClip();
	if (Clip.IsSet())
	{
		int32 Index = Clip->Layers.IndexOfByPredicate([this](const auto& InLayer)
		{
			return InLayer.Id == ReadLayer();
		}) + 1;
		Index = (Index + InDirection + Clip->Layers.Num() + 1) % (Clip->Layers.Num() + 1);
		SelectLayer(Index == 0 ? FGuid() : Clip->Layers[Index - 1].Id);
	}
	return FReply::Handled();
}

FReply SAssetAnimationTimeline::AddLayer()
{
	auto Clip = ReadClip();
	if (Clip.IsSet() && !Clip->bLocked && ReadBone().IsValid())
	{
		FAnimationAuthoringLayer Layer;
		Layer.Id = FGuid::NewGuid();
		Layer.Name = FName(*FString::Printf(TEXT("Correction_%s"), *Layer.Id.ToString(EGuidFormats::Digits)));
		Layer.Blend = EAnimationAuthoringLayerBlend::Additive;
		Layer.BoneMask.Add(ReadBone());
		FAnimationAuthoringTrack NewTrack;
		NewTrack.Bone = ReadBone();
		FAnimationAuthoringKey Start;
		Start.LocalTransform = ReadReference();
		NewTrack.Keys.Add(Start);
		Start.Frame = Clip->NumFrames;
		NewTrack.Keys.Add(Start);
		Layer.Tracks.Add(NewTrack);
		Clip->Layers.Add(Layer);
		if (CommitClip(Clip.GetValue(), ReadRevision()))
		{
			SelectLayer(Layer.Id);
			Scrub(0);
		}
	}
	return FReply::Handled();
}

FReply SAssetAnimationTimeline::ToggleLayer(bool bInSolo)
{
	auto Clip = ReadClip();
	if (Clip.IsSet() && !Clip->bLocked)
	{
		for (auto& Layer : Clip->Layers)
		{
			if (Layer.Id == ReadLayer() && !Layer.bLocked)
			{
				if (bInSolo)
				{
					Layer.bSolo = !Layer.bSolo;
				}
				else
				{
					Layer.bMuted = !Layer.bMuted;
				}
				CommitClip(Clip.GetValue(), ReadRevision());
				break;
			}
		}
	}
	return FReply::Handled();
}

FReply SAssetAnimationTimeline::MoveLayer(int32 InDirection)
{
	auto Clip = ReadClip();
	if (Clip.IsSet() && !Clip->bLocked)
	{
		const int32 Index = Clip->Layers.IndexOfByPredicate([this](const auto& InLayer)
		{
			return InLayer.Id == ReadLayer();
		});
		if (Clip->Layers.IsValidIndex(Index) && Clip->Layers.IsValidIndex(Index + InDirection) && !Clip->Layers[Index].bLocked && !Clip->Layers[Index + InDirection].bLocked)
		{
			Clip->Layers.Swap(Index, Index + InDirection);
			CommitClip(Clip.GetValue(), ReadRevision());
		}
	}
	return FReply::Handled();
}

FReply SAssetAnimationTimeline::EditLayerWeight(float InWeight)
{
	auto Clip = ReadClip();
	if (Clip.IsSet() && !Clip->bLocked && FMath::IsFinite(InWeight))
	{
		for (auto& Layer : Clip->Layers)
		{
			if (Layer.Id == ReadLayer() && !Layer.bLocked)
			{
				Layer.Weight = FMath::Clamp(InWeight, 0.f, 1.f);
				CommitClip(Clip.GetValue(), ReadRevision());
				break;
			}
		}
	}
	return FReply::Handled();
}

FReply SAssetAnimationTimeline::ToggleBlend()
{
	auto Clip = ReadClip();
	if (Clip.IsSet() && !Clip->bLocked)
	{
		for (auto& Layer : Clip->Layers)
		{
			if (Layer.Id == ReadLayer() && !Layer.bLocked)
			{
				Layer.Blend = Layer.Blend == EAnimationAuthoringLayerBlend::Additive ? EAnimationAuthoringLayerBlend::Override : EAnimationAuthoringLayerBlend::Additive;
				CommitClip(Clip.GetValue(), ReadRevision());
				break;
			}
		}
	}
	return FReply::Handled();
}

TOptional<int32> SAssetAnimationTimeline::GetRangeFrame(bool bInStart) const
{
	const auto Clip = ReadClip();
	if (!Clip.IsSet())
	{
		return {};
	}
	return bInStart ? (Clip->bUsePlaybackRange ? Clip->PlaybackStartFrame : 0)
		: (Clip->bUsePlaybackRange ? Clip->PlaybackEndFrame : Clip->NumFrames);
}

FReply SAssetAnimationTimeline::SetRange(bool bInEnabled, bool bInStart, int32 InFrame)
{
	auto Clip = ReadClip();
	if (!Clip.IsSet() || (!bInEnabled && !Clip->bUsePlaybackRange))
	{
		return FReply::Handled();
	}
	const int32 Start = bInStart ? InFrame : GetRangeFrame(true).GetValue();
	const int32 End = bInStart ? GetRangeFrame(false).GetValue() : InFrame;
	RangeFeedbackClip = Clip->Id;
	FString Error;
	if (!FAnimationAuthoring::SetPlaybackRange(Clip.GetValue(), bInEnabled, Start, End, Error))
	{
		RangeFeedback = FText::FromString(Error);
	}
	else
	{
		RangeFeedback = CommitClip(Clip.GetValue(), ReadRevision()) ? FText::GetEmpty()
			: LOCTEXT("RangeCommitFailed", "The playback range could not be applied.");
	}
	return FReply::Handled();
}

FText SAssetAnimationTimeline::GetCaption() const
{
	static const TCHAR* Names[] =
	{
		TEXT("Location X"), TEXT("Location Y"), TEXT("Location Z"), TEXT("Roll"), TEXT("Pitch"), TEXT("Yaw"), TEXT("Scale X"), TEXT("Scale Y"), TEXT("Scale Z")
	};
	auto Clip = ReadClip();
	FString LayerName = TEXT("Base Track");
	if (Clip.IsSet())
	{
		for (const auto& Layer : Clip->Layers)
		{
			if (Layer.Id == ReadLayer())
			{
				LayerName = Layer.Name.ToString();
			}
		}
	}
	return FText::FromString(FString::Printf(TEXT("%s · %s · Value / arrive tangent / leave tangent. Drag a key to edit; double-click to add; Esc cancels."), *LayerName, Names[Channel]));
}

double SAssetAnimationTimeline::Value(const FAnimationAuthoringKey& InKey, int32 InChannel)
{
	if (InChannel < 3)
	{
		return InKey.LocalTransform.GetTranslation()[InChannel];
	}
	if (InChannel >= 6)
	{
		return InKey.LocalTransform.GetScale3D()[InChannel - 6];
	}
	const FRotator Rotation = InKey.LocalTransform.Rotator();
	return InChannel == 3 ? Rotation.Roll : (InChannel == 4 ? Rotation.Pitch : Rotation.Yaw);
}

void SAssetAnimationTimeline::SetValue(FAnimationAuthoringKey& InKey, int32 InChannel, double InValue)
{
	if (InChannel < 3)
	{
		FVector Components = InKey.LocalTransform.GetTranslation();
		Components[InChannel] = InValue;
		InKey.LocalTransform.SetTranslation(Components);
	}
	else if (InChannel >= 6)
	{
		FVector Components = InKey.LocalTransform.GetScale3D();
		Components[InChannel - 6] = FMath::Max(InValue, 0.001);
		InKey.LocalTransform.SetScale3D(Components);
	}
	else
	{
		FRotator Components = InKey.LocalTransform.Rotator();
		if (InChannel == 3)
		{
			Components.Roll = InValue;
		}
		else if (InChannel == 4)
		{
			Components.Pitch = InValue;
		}
		else
		{
			Components.Yaw = InValue;
		}
		InKey.LocalTransform.SetRotation(Components.Quaternion());
	}
}

double SAssetAnimationTimeline::Tangent(const FAnimationAuthoringKey& InKey, int32 InChannel, bool bInArrive)
{
	const FVector& Components = InChannel < 3 ? (bInArrive ? InKey.ArriveTranslationTangent : InKey.LeaveTranslationTangent) : InChannel < 6 ? (bInArrive ? InKey.ArriveRotationTangent : InKey.LeaveRotationTangent) : (bInArrive ? InKey.ArriveScaleTangent : InKey.LeaveScaleTangent);
	return Components[InChannel % 3];
}

void SAssetAnimationTimeline::SetTangent(FAnimationAuthoringKey& InKey, int32 InChannel, bool bInArrive, double InValue)
{
	FVector& Components = InChannel < 3 ? (bInArrive ? InKey.ArriveTranslationTangent : InKey.LeaveTranslationTangent) : InChannel < 6 ? (bInArrive ? InKey.ArriveRotationTangent : InKey.LeaveRotationTangent) : (bInArrive ? InKey.ArriveScaleTangent : InKey.LeaveScaleTangent);
	Components[InChannel % 3] = InValue;
}

TOptional<double> SAssetAnimationTimeline::GetSelected(int32 InField) const
{
	auto Clip = ReadClip();
	const auto* CurrentTrack = Clip.IsSet() ? Track(Clip.GetValue()) : nullptr;
	if (CurrentTrack)
	{
		for (const auto& Key : CurrentTrack->Keys)
		{
			if (Key.Frame == FMath::RoundToInt(ReadFrame()))
			{
				return InField == 0 ? Value(Key, Channel) : Tangent(Key, Channel, InField == 1);
			}
		}
	}
	return {};
}

FReply SAssetAnimationTimeline::EditSelected(double InValue, int32 InField)
{
	auto Clip = ReadClip();
	if (!Clip.IsSet() || !CanEditTrack() || !FMath::IsFinite(InValue))
	{
		return FReply::Handled();
	}
	if (ReadLayer().IsValid())
	{
		const auto* Layer = Clip->Layers.FindByPredicate([this](const auto& InLayer)
		{
			return InLayer.Id == ReadLayer();
		});
		if (!Layer || Layer->bLocked)
		{
			return FReply::Handled();
		}
	}
	auto* CurrentTrack = Track(Clip.GetValue());
	if (!CurrentTrack)
	{
		return FReply::Handled();
	}
	const int32 Index = CurrentTrack->Keys.IndexOfByPredicate([this](const auto& InKey)
	{
		return InKey.Frame == FMath::RoundToInt(ReadFrame());
	});
	if (Index == INDEX_NONE)
	{
		return FReply::Handled();
	}
	auto& Key = CurrentTrack->Keys[Index];
	if (InField == 0)
	{
		SetValue(Key, Channel, InValue);
	}
	else if (InField < 3)
	{
		SetTangent(Key, Channel, InField == 1, InValue);
		Key.Interpolation = EAnimationAuthoringInterpolation::CubicHermite;
	}
	else if (InField == 3)
	{
		const int32 Next = static_cast<int32>(Key.Interpolation) % 4 + 1;
		Key.Interpolation = static_cast<EAnimationAuthoringInterpolation>(Next);
	}
	else
	{
		CurrentTrack->Keys.RemoveAt(Index);
	}
	CommitClip(Clip.GetValue(), ReadRevision());
	return FReply::Handled();
}

void SAssetAnimationTimeline::Bounds(const FAnimationAuthoringTrack& InTrack, double& OutMin, double& OutMax) const
{
	OutMin = 0;
	OutMax = 0;
	for (const auto& Key : InTrack.Keys)
	{
		OutMin = FMath::Min(OutMin, Value(Key, Channel));
		OutMax = FMath::Max(OutMax, Value(Key, Channel));
	}
	const double Margin = FMath::Max(1.0, (OutMax - OutMin) * 0.2);
	OutMin -= Margin;
	OutMax += Margin;
}

float SAssetAnimationTimeline::GraphTop(const FGeometry& InGeometry) const
{
	return GraphArea.IsValid() ? InGeometry.AbsoluteToLocal(GraphArea->GetCachedGeometry().LocalToAbsolute(FVector2D::ZeroVector)).Y : 148.0f;
}

FVector2D SAssetAnimationTimeline::Point(const FGeometry& InGeometry, int32 InFrame, double InValue, int32 InFrames, double InMin, double InMax) const
{
	const FVector2D Size = InGeometry.GetLocalSize();
	const float Top = GraphTop(InGeometry);
	return FVector2D(12 + (Size.X - 24) * InFrame / FMath::Max(InFrames, 1), Top + (Size.Y - Top - 12) * (1.0 - (InValue - InMin) / (InMax - InMin)));
}

int32 SAssetAnimationTimeline::OnPaint(const FPaintArgs& InArgs, const FGeometry& InGeometry, const FSlateRect& InCullingRect, FSlateWindowElementList& OutElements, int32 InLayerId, const FWidgetStyle& InStyle, bool bInEnabled) const
{
	const int32 Layer = SCompoundWidget::OnPaint(InArgs, InGeometry, InCullingRect, OutElements, InLayerId, InStyle, bInEnabled) + 1;
	auto Clip = bDragging ? DragClip : ReadClip();
	const auto* CurrentTrack = Clip.IsSet() ? Track(Clip.GetValue()) : nullptr;
	if (!CurrentTrack || CurrentTrack->Keys.IsEmpty())
	{
		return Layer;
	}
	double Min;
	double Max;
	Bounds(*CurrentTrack, Min, Max);
	if (bDragging)
	{
		Min = DragMin;
		Max = DragMax;
	}
	TArray<FVector2D> Curve;
	for (int32 Index = 0; Index < CurrentTrack->Keys.Num(); ++Index)
	{
		const auto& StartKey = CurrentTrack->Keys[Index];
		const FVector2D KeyPosition = Point(InGeometry, StartKey.Frame, Value(StartKey, Channel), Clip->NumFrames, Min, Max);
		const FLinearColor Color = StartKey.Frame == FMath::RoundToInt(ReadFrame()) ? FLinearColor::Yellow : FLinearColor::White;
		FSlateDrawElement::MakeBox(OutElements, Layer + 1, InGeometry.ToPaintGeometry(FVector2D(7,7), FSlateLayoutTransform(KeyPosition - FVector2D(3.5,3.5))), FAppStyle::GetBrush("WhiteBrush"), ESlateDrawEffect::None, Color);
		if (Index + 1 == CurrentTrack->Keys.Num())
		{
			Curve.Add(KeyPosition);
			break;
		}
		const auto& EndKey = CurrentTrack->Keys[Index + 1];
		const double Duration = EndKey.Frame - StartKey.Frame;
		for (int32 Step = 0; Step < 16; ++Step)
		{
			const double Frame = StartKey.Frame + (Step / 16.0) * Duration;
			FAnimationAuthoringKey Sample;
			Sample.LocalTransform = FAnimationAuthoring::SampleTrack(*CurrentTrack, Frame, ReadReference());
			FVector2D Position = Point(InGeometry, 0, Value(Sample, Channel), Clip->NumFrames, Min, Max);
			Position.X = 12 + (InGeometry.GetLocalSize().X - 24) * Frame / FMath::Max(Clip->NumFrames, 1);
			Curve.Add(Position);
		}
	}
	FSlateDrawElement::MakeLines(OutElements, Layer, InGeometry.ToPaintGeometry(), Curve, ESlateDrawEffect::None, FLinearColor(0.2f,0.6f,1), true, 1.5f);
	return Layer + 1;
}

FReply SAssetAnimationTimeline::OnMouseWheel(const FGeometry& InGeometry, const FPointerEvent& InEvent)
{
	const float WheelDelta = InEvent.GetWheelDelta();
	const FVector2D Local = InGeometry.AbsoluteToLocal(InEvent.GetScreenSpacePosition());
	if (bDragging || WheelDelta == 0.0f || Local.Y < GraphTop(InGeometry))
	{
		return FReply::Unhandled();
	}

	const TOptional<FAnimationAuthoringClip> Clip = ReadClip();
	if (!Clip.IsSet())
	{
		return FReply::Unhandled();
	}

	const int32 Step = InEvent.IsShiftDown() ? 10 : 1;
	const int32 Direction = WheelDelta > 0.0f ? 1 : -1;
	const int32 Frame = FMath::Clamp(FMath::RoundToInt32(ReadFrame()) + Direction * Step, 0, Clip->NumFrames);
	Scrub(Frame);
	Invalidate(EInvalidateWidgetReason::Paint);
	return FReply::Handled();
}

FReply SAssetAnimationTimeline::OnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InEvent)
{
	const FVector2D Local = InGeometry.AbsoluteToLocal(InEvent.GetScreenSpacePosition());
	if (InEvent.GetEffectingButton() != EKeys::LeftMouseButton || Local.Y < GraphTop(InGeometry))
	{
		return FReply::Unhandled();
	}
	auto Clip = ReadClip();
	if (!Clip.IsSet())
	{
		return FReply::Unhandled();
	}
	const double Frame = FMath::Clamp((Local.X-12)/FMath::Max(1.0,InGeometry.GetLocalSize().X-24)*Clip->NumFrames,0.0,static_cast<double>(Clip->NumFrames));
	Scrub(Frame);
	auto* CurrentTrack = Track(Clip.GetValue());
	if (!CurrentTrack || !CanEditTrack())
	{
		return FReply::Handled();
	}
	if (ReadLayer().IsValid())
	{
		const auto* SelectedLayer = Clip->Layers.FindByPredicate([this](const auto& InLayer)
		{
			return InLayer.Id == ReadLayer();
		});
		if (!SelectedLayer || SelectedLayer->bLocked)
		{
			return FReply::Handled();
		}
	}
	Bounds(*CurrentTrack, DragMin, DragMax);
	for (int32 Index = 0; Index < CurrentTrack->Keys.Num(); ++Index)
	{
		const auto& Key = CurrentTrack->Keys[Index];
		if ((Point(InGeometry,Key.Frame,Value(Key,Channel),Clip->NumFrames,DragMin,DragMax)-Local).SizeSquared() < 100)
		{
			Scrub(Key.Frame);
			DragKey = Index;
			DragClip = Clip;
			DragRevision = ReadRevision();
			DragBone = ReadBone();
			DragLayer = ReadLayer();
			bDragging = true;
			return FReply::Handled().CaptureMouse(SharedThis(this)).SetUserFocus(SharedThis(this));
		}
	}
	return FReply::Handled();
}

FReply SAssetAnimationTimeline::OnMouseButtonDoubleClick(const FGeometry& InGeometry, const FPointerEvent& InEvent)
{
	const FVector2D Local = InGeometry.AbsoluteToLocal(InEvent.GetScreenSpacePosition());
	if (InEvent.GetEffectingButton() != EKeys::LeftMouseButton || Local.Y < GraphTop(InGeometry))
	{
		return FReply::Unhandled();
	}
	CancelDrag();
	const FGuid Revision = ReadRevision();
	auto Clip = ReadClip();
	if (!Clip.IsSet() || !CanEditTrack())
	{
		return FReply::Handled().ReleaseMouseCapture();
	}
	TArray<FAnimationAuthoringTrack>* Tracks = &Clip->Tracks;
	if (ReadLayer().IsValid())
	{
		auto* Layer = Clip->Layers.FindByPredicate([this](const auto& InLayer)
		{
			return InLayer.Id == ReadLayer();
		});
		if (!Layer || Layer->bLocked || (!Layer->BoneMask.IsEmpty() && !Layer->BoneMask.Contains(ReadBone())))
		{
			return FReply::Handled().ReleaseMouseCapture();
		}
		Tracks = &Layer->Tracks;
	}
	auto* CurrentTrack = Track(Clip.GetValue());
	if (!CurrentTrack)
	{
		FAnimationAuthoringTrack NewTrack;
		NewTrack.Bone = ReadBone();
		CurrentTrack = &Tracks->Add_GetRef(NewTrack);
	}
	const int32 Frame = FMath::Clamp(FMath::RoundToInt((Local.X - 12) / FMath::Max(1.0, InGeometry.GetLocalSize().X - 24) * Clip->NumFrames), 0, Clip->NumFrames);
	if (CurrentTrack->Keys.ContainsByPredicate([Frame](const auto& InKey)
	{
		return InKey.Frame == Frame;
	}))
	{
		Scrub(Frame);
		return FReply::Handled().ReleaseMouseCapture();
	}
	FAnimationAuthoringKey Key;
	Key.Frame = Frame;
	Key.LocalTransform = FAnimationAuthoring::SampleTrack(*CurrentTrack, Frame, ReadReference());
	CurrentTrack->Keys.Add(Key);
	CurrentTrack->Keys.Sort([](const auto& InLeft, const auto& InRight)
	{
		return InLeft.Frame < InRight.Frame;
	});
	if (CommitClip(Clip.GetValue(), Revision))
	{
		Scrub(Frame);
	}
	return FReply::Handled().ReleaseMouseCapture();
}

FReply SAssetAnimationTimeline::OnMouseMove(const FGeometry& InGeometry, const FPointerEvent& InEvent)
{
	if (!bDragging || !DragClip.IsSet())
	{
		return FReply::Unhandled();
	}
	const auto ActiveClip = ReadClip();
	if (ReadRevision() != DragRevision || ReadBone() != DragBone || ReadLayer() != DragLayer || !ActiveClip.IsSet() || ActiveClip->Id != DragClip->Id)
	{
		CancelDrag();
		return FReply::Handled().ReleaseMouseCapture();
	}
	auto* CurrentTrack = Track(DragClip.GetValue());
	if (!CurrentTrack || !CurrentTrack->Keys.IsValidIndex(DragKey))
	{
		CancelDrag();
		return FReply::Handled().ReleaseMouseCapture();
	}
	const FVector2D Local = InGeometry.AbsoluteToLocal(InEvent.GetScreenSpacePosition());
	auto& Key = CurrentTrack->Keys[DragKey];
	const int32 FirstFrame = DragKey > 0 ? CurrentTrack->Keys[DragKey - 1].Frame + 1 : 0;
	const int32 LastFrame = DragKey + 1 < CurrentTrack->Keys.Num() ? CurrentTrack->Keys[DragKey + 1].Frame - 1 : DragClip->NumFrames;
	Key.Frame = FMath::Clamp(FMath::RoundToInt((Local.X - 12) / FMath::Max(1.0, InGeometry.GetLocalSize().X - 24) * DragClip->NumFrames), FirstFrame, LastFrame);
	const float Top = GraphTop(InGeometry);
	SetValue(Key,Channel,DragMin+(1-(Local.Y-Top)/FMath::Max(1.0,InGeometry.GetLocalSize().Y-Top-12))*(DragMax-DragMin));
	Scrub(Key.Frame);
	return FReply::Handled();
}

FReply SAssetAnimationTimeline::OnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InEvent)
{
	if (!bDragging || InEvent.GetEffectingButton() != EKeys::LeftMouseButton)
	{
		return FReply::Unhandled();
	}
	const auto ActiveClip = ReadClip();
	if (DragClip.IsSet() && CanEditTrack() && ReadRevision() == DragRevision && ReadBone() == DragBone && ReadLayer() == DragLayer && ActiveClip.IsSet() && ActiveClip->Id == DragClip->Id)
	{
		auto* CurrentTrack = Track(DragClip.GetValue());
		if (CurrentTrack)
		{
			CurrentTrack->Keys.Sort([](const auto& StartKey, const auto& EndKey)
			{
				return StartKey.Frame < EndKey.Frame;
			});
			CommitClip(DragClip.GetValue(),DragRevision);
		}
	}
	CancelDrag();
	return FReply::Handled().ReleaseMouseCapture();
}

void SAssetAnimationTimeline::CancelDrag()
{
	bDragging = false;
	DragClip.Reset();
	DragKey = INDEX_NONE;
}

void SAssetAnimationTimeline::OnMouseCaptureLost(const FCaptureLostEvent& InEvent)
{
	CancelDrag();
	SCompoundWidget::OnMouseCaptureLost(InEvent);
}

FReply SAssetAnimationTimeline::OnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InEvent)
{
	if (InEvent.GetKey() == EKeys::Escape && bDragging)
	{
		CancelDrag();
		return FReply::Handled().ReleaseMouseCapture();
	}
	return SCompoundWidget::OnKeyDown(InGeometry,InEvent);
}
#undef LOCTEXT_NAMESPACE
