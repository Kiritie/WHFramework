#pragma once

#include "CoreMinimal.h"
#include "Animation/Authoring/AnimationAuthoringTypes.h"
#include "Widgets/SCompoundWidget.h"

class SBox;

// 局部候选仅由本控件持有，提交方负责源版本、锁定和事务验证。
class SAssetAnimationTimeline final : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SAssetAnimationTimeline) {}
		SLATE_ARGUMENT(TFunction<TOptional<FAnimationAuthoringClip>()>, ReadClip)
		SLATE_ARGUMENT(TFunction<FGuid()>, ReadBone)
		SLATE_ARGUMENT(TFunction<double()>, ReadFrame)
		SLATE_ARGUMENT(TFunction<FGuid()>, ReadLayer)
		SLATE_ARGUMENT(TFunction<void(FGuid)>, SelectLayer)
		SLATE_ARGUMENT(TFunction<bool()>, CanEditTrack)
		SLATE_ARGUMENT(TFunction<FTransform()>, ReadReference)
		SLATE_ARGUMENT(TFunction<FGuid()>, ReadRevision)
		SLATE_ARGUMENT(TFunction<bool(const FAnimationAuthoringClip&, const FGuid&)>, CommitClip)
		SLATE_ARGUMENT(TFunction<void(double)>, Scrub)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual int32 OnPaint(const FPaintArgs& InArgs, const FGeometry& InGeometry, const FSlateRect& InCullingRect, FSlateWindowElementList& OutElements, int32 InLayerId, const FWidgetStyle& InStyle, bool bInEnabled) const override;
	virtual FReply OnMouseButtonDown(const FGeometry& InGeometry, const FPointerEvent& InEvent) override;
	virtual FReply OnMouseButtonDoubleClick(const FGeometry& InGeometry, const FPointerEvent& InEvent) override;
	virtual FReply OnMouseWheel(const FGeometry& InGeometry, const FPointerEvent& InEvent) override;
	virtual FReply OnMouseMove(const FGeometry& InGeometry, const FPointerEvent& InEvent) override;
	virtual FReply OnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InEvent) override;
	virtual FReply OnKeyDown(const FGeometry& InGeometry, const FKeyEvent& InEvent) override;
	virtual bool SupportsKeyboardFocus() const override { return true; }
	virtual void OnMouseCaptureLost(const FCaptureLostEvent& InEvent) override;

private:
	FAnimationAuthoringTrack* Track(FAnimationAuthoringClip& InClip) const;
	const FAnimationAuthoringTrack* Track(const FAnimationAuthoringClip& InClip) const;
	FReply ChangeLayer(int32 InDirection);
	FReply AddLayer();
	FReply ToggleLayer(bool bInSolo);
	FReply MoveLayer(int32 InDirection);
	FReply EditLayerWeight(float InWeight);
	FReply ToggleBlend();
	TOptional<int32> GetRangeFrame(bool bInStart) const;
	FReply SetRange(bool bInEnabled, bool bInStart = false, int32 InFrame = 0);
	FReply EditSelected(double InValue, int32 InField);
	FText GetCaption() const;
	TOptional<double> GetSelected(int32 InField) const;
	static double Value(const FAnimationAuthoringKey& InKey, int32 InChannel);
	static void SetValue(FAnimationAuthoringKey& InKey, int32 InChannel, double InValue);
	static double Tangent(const FAnimationAuthoringKey& InKey, int32 InChannel, bool bInArrive);
	static void SetTangent(FAnimationAuthoringKey& InKey, int32 InChannel, bool bInArrive, double InValue);
	void Bounds(const FAnimationAuthoringTrack& InTrack, double& OutMin, double& OutMax) const;
	float GraphTop(const FGeometry& InGeometry) const;
	FVector2D Point(const FGeometry& InGeometry, int32 InFrame, double InValue, int32 InFrames, double InMin, double InMax) const;
	void CancelDrag();

private:
	TFunction<TOptional<FAnimationAuthoringClip>()> ReadClip;
	TFunction<FGuid()> ReadBone;
	TFunction<double()> ReadFrame;
	TFunction<FGuid()> ReadLayer;
	TFunction<void(FGuid)> SelectLayer;
	TFunction<bool()> CanEditTrack;
	TFunction<FTransform()> ReadReference;
	TFunction<FGuid()> ReadRevision;
	TFunction<bool(const FAnimationAuthoringClip&, const FGuid&)> CommitClip;
	TFunction<void(double)> Scrub;
	int32 Channel = 0;
	FGuid RangeFeedbackClip;
	FText RangeFeedback;
	bool bDragging = false;
	FGuid DragRevision;
	FGuid DragBone;
	FGuid DragLayer;
	TOptional<FAnimationAuthoringClip> DragClip;
	int32 DragKey = INDEX_NONE;
	double DragMin = -1.0;
	double DragMax = 1.0;
	TSharedPtr<SBox> GraphArea;
};
