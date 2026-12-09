#include "Common/Asset/AssetTransformViewportClient.h"

#include "EditorModeManager.h"
#include "Math/QuatRotationTranslationMatrix.h"
#include "UnrealWidget.h"

FAssetTransformViewportClient::FAssetTransformViewportClient(FPreviewScene& Scene, const TSharedRef<SEditorViewport>& View)
	: FEditorViewportClient(nullptr, &Scene, View)
{
	// 预览视口编辑的是大纲中的源数据，变换由视口客户端接收。
	GetModeTools()->SetSupportsViewportITF(false);
}

TOptional<FTransform> FAssetTransformViewportClient::GetSelectedWorldTransform() const
{
	const TOptional<FAssetViewportTransform> Target = ReadTransform ? ReadTransform() : TOptional<FAssetViewportTransform>();
	if (!Target)
	{
		return {};
	}
	return DragTarget && DragTarget->Id == Target->Id ? DragWorld : Target->Local * Target->Parent;
}

TOptional<FTransform> FAssetTransformViewportClient::GetPendingLocalTransform(FGuid Id) const
{
	if (DragTarget && DragTarget->Id == Id)
	{
		return DragWorld.GetRelativeTransform(DragTarget->Parent);
	}
	return {};
}

UE::Widget::EWidgetMode FAssetTransformViewportClient::GetWidgetMode() const
{
	return GetSelectedWorldTransform() ? TransformWidgetMode : UE::Widget::WM_None;
}

void FAssetTransformViewportClient::SetWidgetMode(UE::Widget::EWidgetMode Mode)
{
	if (CanSetWidgetMode(Mode))
	{
		TransformWidgetMode = Mode;
		Invalidate();
	}
}

bool FAssetTransformViewportClient::CanSetWidgetMode(UE::Widget::EWidgetMode Mode) const
{
	return Mode == UE::Widget::WM_None || Mode == UE::Widget::WM_Translate ||
		Mode == UE::Widget::WM_Rotate || Mode == UE::Widget::WM_Scale;
}

FVector FAssetTransformViewportClient::GetWidgetLocation() const
{
	return GetSelectedWorldTransform().Get(FTransform::Identity).GetLocation();
}

FMatrix FAssetTransformViewportClient::GetLocalCoordinateSystem() const
{
	return FQuatRotationMatrix(GetSelectedWorldTransform().Get(FTransform::Identity).GetRotation());
}

FMatrix FAssetTransformViewportClient::GetWidgetCoordSystem() const
{
	return GetWidgetCoordSystemSpace() == COORD_Local ? GetLocalCoordinateSystem() : FMatrix::Identity;
}

bool FAssetTransformViewportClient::IsTransformWidgetInput(const FInputKeyEventArgs& Args)
{
	if (Args.Key != EKeys::LeftMouseButton)
	{
		return false;
	}
	if (Args.Event != IE_Pressed)
	{
		return GetCurrentWidgetAxis() != EAxisList::None || IsTransformDragging();
	}
	if (GetWidgetMode() == UE::Widget::WM_None ||
		Args.Viewport->KeyState(EKeys::LeftAlt) || Args.Viewport->KeyState(EKeys::RightAlt))
	{
		return false;
	}

	// 在按下时确认轴柄，避免依赖上一帧悬停状态而把点击交给网格拾取。
	const HHitProxy* Proxy = Args.Viewport->GetHitProxy(Args.Viewport->GetMouseX(), Args.Viewport->GetMouseY());
	const HWidgetAxis* Axis = Proxy && Proxy->IsA(HWidgetAxis::StaticGetType()) ? static_cast<const HWidgetAxis*>(Proxy) : nullptr;
	SetCurrentWidgetAxis(Axis && !Axis->bDisabled ? Axis->Axis : EAxisList::None);
	return GetCurrentWidgetAxis() != EAxisList::None;
}

bool FAssetTransformViewportClient::InputWidgetDelta(FViewport*, EAxisList::Type Axis, FVector& Drag, FRotator& Rotation, FVector& Scale)
{
	if (Axis == EAxisList::None || !ReadTransform)
	{
		return false;
	}
	const TOptional<FAssetViewportTransform> Target = ReadTransform();
	if (!Target)
	{
		FinishTransform(true);
		return false;
	}
	if (!DragTarget || DragTarget->Id != Target->Id)
	{
		DragTarget = Target;
		DragWorld = Target->Local * Target->Parent;
	}
	DragWorld.AddToTranslation(Drag);
	DragWorld.SetRotation((Rotation.Quaternion() * DragWorld.GetRotation()).GetNormalized());
	if (!Scale.IsNearlyZero())
	{
		DragWorld.SetScale3D((DragWorld.GetScale3D() + Scale).ComponentMax(FVector(0.0011)));
	}
	Invalidate(false, false);
	return true;
}

void FAssetTransformViewportClient::FinishTransform(bool bCancel)
{
	if (!DragTarget)
	{
		return;
	}
	const FAssetViewportTransform Before = DragTarget.GetValue();
	DragTarget.Reset();
	if (!bCancel && ReadTransform && CommitTransform)
	{
		const TOptional<FAssetViewportTransform> Current = ReadTransform();
		const FTransform After = DragWorld.GetRelativeTransform(Before.Parent);
		if (Current && Current->Id == Before.Id && Current->Local.Equals(Before.Local) &&
			After.IsValid() && !After.Equals(Before.Local))
		{
			CommitTransform(Before.Id, After);
		}
	}
	Invalidate();
}

void FAssetTransformViewportClient::TrackingStopped()
{
	FinishTransform(false);
	FEditorViewportClient::TrackingStopped();
}
