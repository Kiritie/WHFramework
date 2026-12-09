#pragma once

#include "EditorViewportClient.h"

struct FAssetViewportTransform
{
	FGuid Id;
	FTransform Local;
	FTransform Parent;
};

class FAssetTransformViewportClient : public FEditorViewportClient
{
public:
	FAssetTransformViewportClient(FPreviewScene& Scene, const TSharedRef<SEditorViewport>& View);

	TFunction<TOptional<FAssetViewportTransform>()> ReadTransform;
	TFunction<void(FGuid, const FTransform&)> CommitTransform;

	TOptional<FTransform> GetPendingLocalTransform(FGuid Id) const;
	bool IsTransformDragging() const { return DragTarget.IsSet(); }
	void FinishTransform(bool bCancel);

	UE::Widget::EWidgetMode GetWidgetMode() const override;
	void SetWidgetMode(UE::Widget::EWidgetMode Mode) override;
	bool CanSetWidgetMode(UE::Widget::EWidgetMode Mode) const override;
	FVector GetWidgetLocation() const override;
	FMatrix GetWidgetCoordSystem() const override;
	FMatrix GetLocalCoordinateSystem() const override;
	bool InputWidgetDelta(FViewport* Viewport, EAxisList::Type Axis, FVector& Drag, FRotator& Rotation, FVector& Scale) override;
	void TrackingStopped() override;

protected:
	TOptional<FTransform> GetSelectedWorldTransform() const;
	bool IsTransformWidgetInput(const FInputKeyEventArgs& Args);
	UE::Widget::EWidgetMode TransformWidgetMode = UE::Widget::WM_Translate;

private:
	TOptional<FAssetViewportTransform> DragTarget;
	FTransform DragWorld = FTransform::Identity;
};
