#include "Voxel/Authoring/VoxelAssetToolkit.h"
#include "Voxel/Authoring/VoxelAssetPolygonWeightStroke.h"
#include "HAL/PlatformTime.h"

#include "Voxel/Authoring/SVoxelAnimationTimeline.h"
#include "Voxel/Authoring/SVoxelAssetGeometryTools.h"

#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "Animation/Authoring/AnimationAuthoring.h"
#include "AssetRegistry/AssetData.h"
#include "Async/Async.h"
#include "Editor.h"
#include "DesktopPlatformModule.h"
#include "IDesktopPlatform.h"
#include "FileHelpers.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Notifications/NotificationManager.h"
#include "DragAndDrop/DecoratedDragDropOp.h"
#include "HAL/PlatformApplicationMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/FileManager.h"
#include "Framework/Application/SlateApplication.h"
#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailPropertyRow.h"
#include "IDetailsView.h"
#include "IPropertyTypeCustomization.h"
#include "JsonObjectConverter.h"
#include "Misc/Paths.h"
#include "Misc/ScopedSlowTask.h"
#include "Modules/ModuleManager.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorDelegates.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "Rendering/DrawElements.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "UObject/StructOnScope.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/SVoxelAssetViewport.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetCommands.h"
#include "VoxelAssetBuildCommit.h"
#include "VoxelAssetBuildFileBackup.h"
#include "WHFrameworkEditorStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "ThumbnailRendering/ThumbnailManager.h"

#define LOCTEXT_NAMESPACE "VoxelAssetToolkit"

namespace VoxelAssetToolkitTabs
{
	const FName Objects(TEXT("VoxelAsset.Objects"));
	const FName Viewport(TEXT("VoxelAsset.Viewport"));
	const FName Operation(TEXT("VoxelAsset.Operation"));
	const FName Timeline(TEXT("VoxelAsset.Timeline"));
	const FName Output(TEXT("VoxelAsset.Output"));
	const FName Extension(TEXT("VoxelAsset.Extension"));
	const FName AI(TEXT("VoxelAsset.AI"));
}

namespace
{
	class SVoxelHierarchyTree : public STreeView<TSharedPtr<FVoxelAssetTreeItem>>
	{
	public:
		TFunction<TSharedPtr<SWidget>(const FVoxelAssetTreeItem&)> BuildMenu;

		virtual void Private_OnItemRightClicked(TSharedPtr<FVoxelAssetTreeItem> InItem, const FPointerEvent& InEvent) override
		{
			SetSelection(InItem, ESelectInfo::OnMouseClick);
			if (TSharedPtr<SWidget> Menu = BuildMenu(*InItem))
			{
				FSlateApplication::Get().PushMenu(AsShared(), FWidgetPath(), Menu.ToSharedRef(),
					InEvent.GetScreenSpacePosition(), FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
			}
		}
	};

	class SVoxelKeyRuler : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SVoxelKeyRuler) {}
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

	class SVoxelBoneTrack : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SVoxelBoneTrack) {}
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

	class FVoxelHierarchyDrag final : public FDecoratedDragDropOp
	{
	public:
		DRAG_DROP_OPERATOR_TYPE(FVoxelHierarchyDrag, FDecoratedDragDropOp)
		TSharedPtr<FVoxelAssetTreeItem> Item;

		static TSharedRef<FVoxelHierarchyDrag> New(const TSharedPtr<FVoxelAssetTreeItem>& InItem)
		{
			TSharedRef<FVoxelHierarchyDrag> Operation = MakeShared<FVoxelHierarchyDrag>();
			Operation->Item = InItem;
			Operation->DefaultHoverText = InItem->Label;
			Operation->Construct();
			return Operation;
		}
	};

	FText VoxelModeLabel(bool bInVariable)
	{
		return bInVariable ? LOCTEXT("VariableVoxelMode", "Variable Size") : LOCTEXT("FixedVoxelMode", "Fixed Grid");
	}

	TSharedRef<SWidget> MakeVoxelModeSelector(TAttribute<bool> InVariable, TDelegate<void(bool)> InApply)
	{
		const FText Fixed = VoxelModeLabel(false);
		const FText Cuboids = VoxelModeLabel(true);
		return SNew(SComboButton)
			.ButtonContent()
			[
				SNew(STextBlock).Text_Lambda([InVariable, Fixed, Cuboids] { return InVariable.Get() ? Cuboids : Fixed; })
			]
			.OnGetMenuContent_Lambda([InApply, Fixed, Cuboids]
			{
				FMenuBuilder Menu(true, nullptr, nullptr, /*bInCloseSelfOnly=*/true);
				Menu.AddMenuEntry(Fixed, FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([InApply]
				{
					InApply.ExecuteIfBound(false);
				})));
				Menu.AddMenuEntry(Cuboids, FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([InApply]
				{
					InApply.ExecuteIfBound(true);
				})));
				return Menu.MakeWidget();
			});
	}

	class FVoxelAssetIKChainDetails final : public IPropertyTypeCustomization
	{
	public:
		explicit FVoxelAssetIKChainDetails(TFunction<TArray<FAnimationAuthoringBone>()> InBones) : GetBones(MoveTemp(InBones)) {}

		void CustomizeHeader(TSharedRef<IPropertyHandle> InChain, FDetailWidgetRow& OutHeader, IPropertyTypeCustomizationUtils& InUtils) override
		{
		}

		void CustomizeChildren(TSharedRef<IPropertyHandle> InChain, IDetailChildrenBuilder& OutChildren, IPropertyTypeCustomizationUtils& InUtils) override
		{
			if (const TSharedPtr<IPropertyHandle> Id = InChain->GetChildHandle(GET_MEMBER_NAME_CHECKED(FVoxelAssetIKChain, Id)); Id && Id->IsValidHandle())
			{
				OutChildren.AddProperty(Id.ToSharedRef()).IsEnabled(false);
			}
			for (const FName Name : {GET_MEMBER_NAME_CHECKED(FVoxelAssetIKChain, Goal), GET_MEMBER_NAME_CHECKED(FVoxelAssetIKChain, Solver),
				GET_MEMBER_NAME_CHECKED(FVoxelAssetIKChain, StartBone), GET_MEMBER_NAME_CHECKED(FVoxelAssetIKChain, EndBone)})
			{
				const TSharedPtr<IPropertyHandle> Field = InChain->GetChildHandle(Name);
				if (!Field || !Field->IsValidHandle()) continue;
				if (Name != GET_MEMBER_NAME_CHECKED(FVoxelAssetIKChain, StartBone) && Name != GET_MEMBER_NAME_CHECKED(FVoxelAssetIKChain, EndBone))
				{
					OutChildren.AddProperty(Field.ToSharedRef());
					continue;
				}
				const TSharedRef<IPropertyHandle> Handle = Field.ToSharedRef();
				const auto Bones = GetBones;
				OutChildren.AddCustomRow(Handle->GetPropertyDisplayName())
				.NameContent()[Handle->CreatePropertyNameWidget()]
				.ValueContent().MinDesiredWidth(180.f)
				[
					SNew(SComboButton)
					.ButtonContent()[SNew(STextBlock).Text_Lambda([Handle, Bones]
					{
						TArray<void*> Values;
						Handle->AccessRawData(Values);
						if (Values.Num() == 1 && Values[0])
						{
							const FGuid Id = *static_cast<const FGuid*>(Values[0]);
							for (const FAnimationAuthoringBone& Bone : Bones()) if (Bone.Id == Id) return FText::FromName(Bone.Name);
						}
						return LOCTEXT("IKBoneUnset", "Select Bone");
					})]
					.OnGetMenuContent_Lambda([Handle, Bones]
					{
						FMenuBuilder Menu(true, nullptr);
						for (const FAnimationAuthoringBone& Bone : Bones())
						{
							const FGuid Id = Bone.Id;
							Menu.AddMenuEntry(FText::FromName(Bone.Name), FText(), FSlateIcon(), FUIAction(FExecuteAction::CreateLambda([Handle, Id]
							{
								Handle->SetValueFromFormattedString(Id.ToString(EGuidFormats::Digits));
							})));
						}
						return Menu.MakeWidget();
					})
				];
			}
		}
	private:
		TFunction<TArray<FAnimationAuthoringBone>()> GetBones;
	};

	class FVoxelAssetPartDetails final : public IPropertyTypeCustomization
	{
	public:
		FVoxelAssetPartDetails(TFunction<bool(FName)> InIsVisible, TFunction<TOptional<bool>()> InGetVariable, TDelegate<void(bool)> InApplyVariable)
			: IsVisible(MoveTemp(InIsVisible)), GetVariable(MoveTemp(InGetVariable)), ApplyVariable(MoveTemp(InApplyVariable))
		{
		}

		void CustomizeHeader(TSharedRef<IPropertyHandle> InPart, FDetailWidgetRow& OutHeader, IPropertyTypeCustomizationUtils& InUtils) override
		{
		}

		void CustomizeChildren(TSharedRef<IPropertyHandle> InPart, IDetailChildrenBuilder& OutChildren, IPropertyTypeCustomizationUtils& InUtils) override
		{
			const TArray<FName> LeadingFields = {
				GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Id),
				GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Parent),
				GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Name)
			};
			for (const FName Name : LeadingFields)
			{
				if (const TSharedPtr<IPropertyHandle> Field = InPart->GetChildHandle(Name); Field && Field->IsValidHandle() && IsVisible(Name))
				{
					OutChildren.AddProperty(Field.ToSharedRef());
				}
			}
			if (const TOptional<bool> Variable = GetVariable(); Variable.IsSet())
			{
				const TSharedRef<FStructOnScope> Settings = MakeShared<FStructOnScope>(FVoxelAssetPartVoxelDetails::StaticStruct());
				FVoxelAssetPartVoxelDetails* Values = reinterpret_cast<FVoxelAssetPartVoxelDetails*>(Settings->GetStructMemory());
				Values->VoxelMode = Variable.GetValue() ? EVoxelAssetPartVoxelMode::VariableSize : EVoxelAssetPartVoxelMode::FixedGrid;
				if (IDetailPropertyRow* Row = OutChildren.AddExternalStructureProperty(Settings, GET_MEMBER_NAME_CHECKED(FVoxelAssetPartVoxelDetails, VoxelMode)))
				{
					Row->GetPropertyHandle()->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda([Settings, Values, Apply = ApplyVariable]
					{
						Apply.ExecuteIfBound(Values->VoxelMode == EVoxelAssetPartVoxelMode::VariableSize);
					}));
				}
			}
			uint32 Count = 0;
			InPart->GetNumChildren(Count);
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				const TSharedPtr<IPropertyHandle> Field = InPart->GetChildHandle(Index);
				if (Field && Field->IsValidHandle())
				{
					const FName Name = Field->GetProperty()->GetFName();
					if (!LeadingFields.Contains(Name) && IsVisible(Name))
					{
						OutChildren.AddProperty(Field.ToSharedRef());
					}
				}
			}
		}

	private:
		TFunction<bool(FName)> IsVisible;
		TFunction<TOptional<bool>()> GetVariable;
		TDelegate<void(bool)> ApplyVariable;
	};
}

struct FVoxelAssetEditTask
{
	TAtomic<bool> bCancelled = false;
	TAtomic<bool> bDone = false;
	TFuture<void> Future;
	FGuid Revision;
	FVoxelAssetData Candidate;
	FText Label;
	TFunction<void()> OnCommitted;
	FString Error;
	bool bSuccess = false;
	bool bRefreshViewport = true;
	TOptional<FVoxelAssetPresentationEdit> Presentation;
};

FVoxelAssetToolkit::FVoxelAssetToolkit()
{
}

FVoxelAssetToolkit::~FVoxelAssetToolkit()
{
	FTSTicker::GetCoreTicker().RemoveTicker(TickHandle);
	PollRecovery(true);
	CancelEdits();
	if (EditTask)
	{
		EditTask->Future.Wait();
	}
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(ObjectChangedHandle);
	if (Details)
	{
		Details->OnFinishedChangingProperties().Remove(DetailsChangedHandle);
	}
	if (GEditor)
	{
		GEditor->UnregisterForUndo(this);
	}
}

void FVoxelAssetToolkit::Init(EToolkitMode::Type InMode, const TSharedPtr<IToolkitHost>& InHost, UVoxelAsset* InAsset, TSharedPtr<SWidget> InExtensionWidget, TSharedPtr<SWidget> InAIWidget)
{
	Asset = InAsset;
	RecoveryRevision = Asset->Revision;
	ExtensionWidget = InExtensionWidget;
	AIWidget = InAIWidget;
	Operation = NewObject<UVoxelAssetOperation>(GetTransientPackage(), NAME_None, RF_Transient);
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.bAllowSearch = true;
	DetailsArgs.bHideSelectionTip = true;
	Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(DetailsArgs);
	Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateSP(this, &FVoxelAssetToolkit::IsOperationPropertyVisible));
	Details->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly::CreateLambda([](const FPropertyAndParent& InProperty)
	{
		const auto IsIdentityField = [](const FProperty& InField)
		{
			return InField.GetFName() == TEXT("Id") || InField.GetFName() == TEXT("Parent");
		};
		if (IsIdentityField(InProperty.Property))
		{
			return true;
		}
		for (const FProperty* Parent : InProperty.ParentProperties)
		{
			if (IsIdentityField(*Parent))
			{
				return true;
			}
		}
		return false;
	}));
	Details->SetIsPropertyEditingEnabledDelegate(FIsPropertyEditingEnabled::CreateSPLambda(this, [this]
	{
		const FVoxelAssetIKChain* Chain = SelectedKind == EVoxelAssetTreeKind::RuntimeIK
			? Asset->Data.RuntimeIKChains.FindByPredicate([this](const FVoxelAssetIKChain& Entry) { return Entry.Id == SelectedId; }) : nullptr;
		return CanModify() && (!Chain || !Chain->bLocked);
	}));
	Details->RegisterInstancedCustomPropertyTypeLayout(FVoxelAssetIKChain::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateSPLambda(this, [this]
		{
			return MakeShared<FVoxelAssetIKChainDetails>([this] { return Asset ? Asset->Data.Bones : TArray<FAnimationAuthoringBone>(); });
		}));
	Details->RegisterInstancedCustomPropertyTypeLayout(FVoxelAssetPart::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateSPLambda(this, [this]
		{
			return MakeShared<FVoxelAssetPartDetails>([this](FName InName) { return IsPartFieldVisible(InName); },
				[this]() -> TOptional<bool>
				{
					const FVoxelAssetPart* Part = FindPart();
					if (!IsPixelMode() || !Part || Operation->Edit.Type != EVoxelAssetEdit::SetPart || Operation->Edit.Part.Id != Part->Id)
					{
						return {};
					}
					return Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty();
				}, TDelegate<void(bool)>::CreateSP(this, &FVoxelAssetToolkit::ApplyPartVoxelMode, SelectedPart));
		}));
	Details->SetObject(Operation);
	DetailsChangedHandle = Details->OnFinishedChangingProperties().AddSP(this, &FVoxelAssetToolkit::FinishOperationParameters);
	GEditor->RegisterForUndo(this);
	ObjectChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddSP(this, &FVoxelAssetToolkit::HandleObjectChanged);
	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &FVoxelAssetToolkit::Tick));
	BindCommands();
	RebuildTree();
	const TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout(TEXT("VoxelAssetEditor_Workspace_v8"))
		->AddArea(FTabManager::NewPrimaryArea()->SetOrientation(Orient_Vertical)
			->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Horizontal)
				->Split(FTabManager::NewStack()->SetSizeCoefficient(0.20f)->AddTab(VoxelAssetToolkitTabs::Objects, ETabState::OpenedTab)->SetHideTabWell(false))
				->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)->SetSizeCoefficient(0.55f)
					->Split(FTabManager::NewStack()->SetSizeCoefficient(0.68f)->AddTab(VoxelAssetToolkitTabs::Viewport, ETabState::OpenedTab)->SetHideTabWell(true))
					->Split(FTabManager::NewStack()->SetSizeCoefficient(0.32f)
						->AddTab(VoxelAssetToolkitTabs::Timeline, ETabState::OpenedTab)
						->AddTab(VoxelAssetToolkitTabs::Output, ETabState::OpenedTab)
						->SetForegroundTab(VoxelAssetToolkitTabs::Timeline)))
				->Split(FTabManager::NewSplitter()->SetOrientation(Orient_Vertical)->SetSizeCoefficient(0.25f)
					->Split(FTabManager::NewStack()->SetSizeCoefficient(0.45f)
						->AddTab(VoxelAssetToolkitTabs::Extension, ExtensionWidget.IsValid() ? ETabState::OpenedTab : ETabState::ClosedTab)
						->AddTab(VoxelAssetToolkitTabs::AI, AIWidget.IsValid() ? ETabState::OpenedTab : ETabState::ClosedTab)
						->SetForegroundTab(VoxelAssetToolkitTabs::Extension))
					->Split(FTabManager::NewStack()->SetSizeCoefficient(0.55f)
						->AddTab(VoxelAssetToolkitTabs::Operation, ETabState::OpenedTab)
						->SetForegroundTab(VoxelAssetToolkitTabs::Operation)))));
	InitAssetEditor(InMode, InHost, TEXT("VoxelAssetEditor"), Layout, true, true, Asset);
	TSharedRef<FExtender> ToolbarExtension = MakeShared<FExtender>();
	ToolbarExtension->AddToolBarExtension(TEXT("Asset"), EExtensionHook::After, GetToolkitCommands(), FToolBarExtensionDelegate::CreateSP(this, &FVoxelAssetToolkit::ExtendToolbar));
	AddToolbarExtender(ToolbarExtension);
	Refresh();
	Report(IsPixelMode()
		? LOCTEXT("EditorReady", "Ready. Left-click to draw, Ctrl-click to select, and press Esc to cancel a stroke. Changes in Details are applied explicitly.")
		: LOCTEXT("LowPolyEditorReady", "Select a part to import a polygon surface. Click a visible surface to select its part."));
	RegenerateMenusAndToolbars();
}

FName FVoxelAssetToolkit::GetToolkitFName() const
{
	return TEXT("VoxelAssetEditor");
}

FText FVoxelAssetToolkit::GetBaseToolkitName() const
{
	return LOCTEXT("Title", "Voxel Asset Editor");
}

FString FVoxelAssetToolkit::GetWorldCentricTabPrefix() const
{
	return TEXT("Voxel Asset");
}

FLinearColor FVoxelAssetToolkit::GetWorldCentricTabColorScale() const
{
	return FLinearColor(0.12f, 0.42f, 0.70f);
}

void FVoxelAssetToolkit::RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	WorkspaceMenuCategory = InTabManager->AddLocalWorkspaceMenuCategory(LOCTEXT("Workspace", "Voxel Asset"));
	FAssetEditorToolkit::RegisterTabSpawners(InTabManager);
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Objects, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnObjects)).SetDisplayName(LOCTEXT("Objects", "Outliner")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Viewport, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnViewport)).SetDisplayName(LOCTEXT("Viewport", "Viewport")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Operation, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnOperation)).SetDisplayName(LOCTEXT("Operation", "Details")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Timeline, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnTimeline)).SetDisplayName(LOCTEXT("Timeline", "Animation")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Output, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnOutput)).SetDisplayName(LOCTEXT("Output", "Log")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::Extension, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnExtension)).SetDisplayName(LOCTEXT("Extension", "Asset")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	if (AIWidget.IsValid())
	{
		InTabManager->RegisterTabSpawner(VoxelAssetToolkitTabs::AI, FOnSpawnTab::CreateSP(this, &FVoxelAssetToolkit::SpawnAI)).SetDisplayName(LOCTEXT("AI", "AI")).SetGroup(WorkspaceMenuCategory.ToSharedRef());
	}
}

void FVoxelAssetToolkit::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	for (const FName Tab : {VoxelAssetToolkitTabs::Objects, VoxelAssetToolkitTabs::Viewport, VoxelAssetToolkitTabs::Operation, VoxelAssetToolkitTabs::Timeline, VoxelAssetToolkitTabs::Output, VoxelAssetToolkitTabs::Extension, VoxelAssetToolkitTabs::AI})
	{
		InTabManager->UnregisterTabSpawner(Tab);
	}
	FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);
}

void FVoxelAssetToolkit::AddReferencedObjects(FReferenceCollector& InCollector)
{
	InCollector.AddReferencedObject(Asset);
	InCollector.AddReferencedObject(Operation);
	InCollector.AddReferencedObject(SkeletonImport);
	InCollector.AddReferencedObject(SequenceImport);
}

FString FVoxelAssetToolkit::GetReferencerName() const
{
	return TEXT("FVoxelAssetToolkit");
}

UVoxelAsset* FVoxelAssetToolkit::GetAsset() const
{
	return Asset;
}

const FVoxelAssetData& FVoxelAssetToolkit::GetDisplayedData() const
{
	if (BoneWidgetCandidate.IsSet())
	{
		return BoneWidgetCandidate.GetValue();
	}
	if (StrokeCandidate.IsSet())
	{
		return StrokeCandidate.GetValue();
	}
	return Candidate.IsSet() ? Candidate.GetValue() : Asset->Data;
}

FGuid FVoxelAssetToolkit::GetSelectedPart() const
{
	return SelectedPart;
}

FGuid FVoxelAssetToolkit::GetSelectedClip() const
{
	return SelectedClip;
}

const TArray<FIntVector>& FVoxelAssetToolkit::GetSelection() const
{
	return Selection;
}

void FVoxelAssetToolkit::BindCommands()
{
	const FVoxelAssetCommands& Commands = FVoxelAssetCommands::Get();
	const TSharedRef<FUICommandList> Bindings = GetToolkitCommands();
	auto BindTool = [this, Bindings](const TSharedPtr<FUICommandInfo>& InCommand, EVoxelAssetTool InTool)
	{
		Bindings->MapAction(InCommand, FExecuteAction::CreateSPLambda(this, [this, InTool]
		{
			EndStroke(true);
			EndBoneWidget(true);
			if (!IsPixelMode() && Tool == EVoxelAssetTool::Select && InTool == EVoxelAssetTool::Select)
			{
				return;
			}
			const bool bRefreshWeightView = (Tool == EVoxelAssetTool::Weight) != (InTool == EVoxelAssetTool::Weight) ||
				(!IsPixelMode() && (Tool == EVoxelAssetTool::Paint) != (InTool == EVoxelAssetTool::Paint));
			Tool = InTool;
			bPlaying = false;
			bAnimationPreview = false;
			if (ViewportWidget)
			{
				ViewportWidget->SetPose(FGuid(), 0.0);
				if (bRefreshWeightView)
				{
					ViewportWidget->RefreshWeights();
				}
			}
		}), FCanExecuteAction::CreateSPLambda(this, [this, InTool]
		{
			return CanModify() && (InTool == EVoxelAssetTool::Select || InTool == EVoxelAssetTool::Paint || IsPixelMode() ||
				(InTool == EVoxelAssetTool::Weight && !Asset->Data.Bones.IsEmpty()));
		}), FIsActionChecked::CreateSPLambda(this, [this, InTool] { return Tool == InTool; }));
	};
	BindTool(Commands.Select, EVoxelAssetTool::Select);
	BindTool(Commands.Add, EVoxelAssetTool::Add);
	BindTool(Commands.Erase, EVoxelAssetTool::Erase);
	BindTool(Commands.Paint, EVoxelAssetTool::Paint);
	BindTool(Commands.Fill, EVoxelAssetTool::Fill);
	BindTool(Commands.Box, EVoxelAssetTool::Box);
	BindTool(Commands.Line, EVoxelAssetTool::Line);
	BindTool(Commands.Weight, EVoxelAssetTool::Weight);
	Bindings->MapAction(Commands.NewPart, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreatePart), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.NewBone, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreateBone), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.NewClip, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CreateClip), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.SetKey, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::SetKey), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanSetAnimationKey));
	Bindings->MapAction(Commands.DeleteKey, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::RemoveKey), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanRemoveAnimationKey));
	Bindings->MapAction(Commands.Connected, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::SelectConnected), FCanExecuteAction::CreateSPLambda(this, [this] { return IsPixelMode() && CanEditPart(); }));
	Bindings->MapAction(Commands.Extrude, FExecuteAction::CreateSPLambda(this, [this] { PrepareOperation(EVoxelAssetEdit::ExtrudeCells); }), FCanExecuteAction::CreateSPLambda(this, [this] { return IsPixelMode() && CanEditPart(); }));
	Bindings->MapAction(Commands.Mirror, FExecuteAction::CreateSPLambda(this, [this] { PrepareOperation(EVoxelAssetEdit::MirrorCells); }), FCanExecuteAction::CreateSPLambda(this, [this] { return IsPixelMode() && CanEditPart(); }));
	Bindings->MapAction(Commands.Validate, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::Validate));
	Bindings->MapAction(Commands.Bake, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::Build), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(Commands.Play, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::TogglePlayback), FCanExecuteAction::CreateSPLambda(this, [this] { return !bStroke && !bBoneWidget && FindClip() != nullptr; }), FIsActionChecked::CreateSPLambda(this, [this] { return bPlaying; }));
	Bindings->MapAction(Commands.Grid, FExecuteAction::CreateSPLambda(this, [this]
	{
		bShowGrid = !bShowGrid;
		ViewportWidget->RequestRedraw();
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bShowGrid; }));
	Bindings->MapAction(Commands.Skeleton, FExecuteAction::CreateSPLambda(this, [this]
	{
		bShowSkeleton = !bShowSkeleton;
		ViewportWidget->RequestRedraw();
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bShowSkeleton; }));
	Bindings->MapAction(Commands.Collision, FExecuteAction::CreateSPLambda(this, [this]
	{
		bShowCollision = !bShowCollision;
		ViewportWidget->RequestRedraw();
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bShowCollision; }));
	Bindings->MapAction(Commands.SoloSelectedPart, FExecuteAction::CreateSPLambda(this, [this]
	{
		EndStroke(true);
		bSoloSelectedPart = !bSoloSelectedPart;
		if (ViewportWidget)
		{
			ViewportWidget->SetData(GetDisplayedData(), Asset->GetRenderMode());
		}
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bSoloSelectedPart; }));
	Bindings->MapAction(Commands.ShowWeights, FExecuteAction::CreateSPLambda(this, [this]
	{
		bShowWeights = !bShowWeights;
		ViewportWidget->RefreshWeights();
	}), FCanExecuteAction(), FIsActionChecked::CreateSPLambda(this, [this] { return bShowWeights; }));
	Bindings->MapAction(Commands.Focus, FExecuteAction::CreateSPLambda(this, [this] { ViewportWidget->FocusContent(); }));
	Bindings->MapAction(FGenericCommands::Get().Delete, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::DeleteSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify));
	Bindings->MapAction(FGenericCommands::Get().Duplicate, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::DuplicateSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanDuplicateSelection));
	Bindings->MapAction(FGenericCommands::Get().Copy, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CopySelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanCopyPartSelection));
	Bindings->MapAction(FGenericCommands::Get().Paste, FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::PasteSelection), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanPastePartSelection));
	Bindings->MapAction(FGenericCommands::Get().Undo, FExecuteAction::CreateSPLambda(this, [this]
	{
		EndStroke(true);
		EndBoneWidget(true);
		GEditor->UndoTransaction();
	}));
	Bindings->MapAction(FGenericCommands::Get().Redo, FExecuteAction::CreateSPLambda(this, [this]
	{
		EndStroke(true);
		EndBoneWidget(true);
		GEditor->RedoTransaction();
	}));
}

void FVoxelAssetToolkit::ExtendToolbar(FToolBarBuilder& InBuilder)
{
	const FVoxelAssetCommands& Commands = FVoxelAssetCommands::Get();
	InBuilder.BeginSection(TEXT("Modeling"));
	InBuilder.AddComboButton(FUIAction(), FOnGetContent::CreateSPLambda(this, [this]()
	{
		FMenuBuilder Menu(true, GetToolkitCommands());
		const FVoxelAssetCommands& ToolCommands = FVoxelAssetCommands::Get();
		Menu.BeginSection(TEXT("VoxelTools"), IsPixelMode() ? LOCTEXT("VoxelTools", "Voxel Tools") : LOCTEXT("PolygonTools", "Low Poly Tools"));
		const FSlateIcon NoIcon(FCoreStyle::Get().GetStyleSetName(), "NoBrush");
		Menu.AddMenuEntry(ToolCommands.Select, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		if (IsPixelMode())
		{
			Menu.AddMenuEntry(ToolCommands.Add, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Menu.AddMenuEntry(ToolCommands.Erase, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Menu.AddMenuEntry(ToolCommands.Paint, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Menu.AddMenuEntry(ToolCommands.Fill, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Menu.AddMenuEntry(ToolCommands.Box, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Menu.AddMenuEntry(ToolCommands.Line, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		}
		else
		{
			Menu.AddMenuEntry(ToolCommands.Paint, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		}
		Menu.AddMenuEntry(ToolCommands.Weight, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		Menu.EndSection();
		return Menu.MakeWidget();
	}), TAttribute<FText>::CreateLambda([this]
	{
		const FVoxelAssetCommands& ToolCommands = FVoxelAssetCommands::Get();
		switch (Tool)
		{
		case EVoxelAssetTool::Select: return ToolCommands.Select->GetLabel();
		case EVoxelAssetTool::Add: return ToolCommands.Add->GetLabel();
		case EVoxelAssetTool::Erase: return ToolCommands.Erase->GetLabel();
		case EVoxelAssetTool::Paint: return ToolCommands.Paint->GetLabel();
		case EVoxelAssetTool::Fill: return ToolCommands.Fill->GetLabel();
		case EVoxelAssetTool::Box: return ToolCommands.Box->GetLabel();
		case EVoxelAssetTool::Line: return ToolCommands.Line->GetLabel();
		case EVoxelAssetTool::Weight: return ToolCommands.Weight->GetLabel();
		default: return LOCTEXT("ModelingModes", "Voxel Modes");
		}
	}), IsPixelMode() ? LOCTEXT("ModelingModeTip", "Choose a voxel editing mode.") : LOCTEXT("PolygonModeTip", "Choose a low-poly editing mode."), TAttribute<FSlateIcon>::CreateLambda([this]
	{
		const FName Style = FAppStyle::GetAppStyleSetName();
		switch (Tool)
		{
		case EVoxelAssetTool::Erase: return FSlateIcon(Style, "FoliageEditMode.Erase");
		case EVoxelAssetTool::Fill: return FSlateIcon(Style, "FoliageEditMode.SetPaintBucket");
		case EVoxelAssetTool::Box: return FSlateIcon(Style, "EditorViewport.ScaleMode");
		case EVoxelAssetTool::Line: return FSlateIcon(Style, "EditorViewport.TranslateMode");
		case EVoxelAssetTool::Add:
		case EVoxelAssetTool::Weight:
		case EVoxelAssetTool::Paint: return FSlateIcon(Style, "FoliageEditMode.SetPaint");
		default: return FSlateIcon(Style, "EditorViewport.SelectMode");
		}
	}));
	InBuilder.AddComboButton(FUIAction(), FOnGetContent::CreateSP(this, &FVoxelAssetToolkit::BuildModelingSettings),
		LOCTEXT("ModelingSettings", "Tool Settings"), IsPixelMode() ? LOCTEXT("ModelingSettingsTip", "Configure the active voxel tool.") : LOCTEXT("PolygonSettingsTip", "View settings for the active low-poly tool."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Settings"));
	const bool bPixel = IsPixelMode();
	InBuilder.AddToolBarButton(FUIAction(FExecuteAction::CreateSPLambda(this, [this]
	{
		SVoxelAssetGeometryTools::Open(*Asset, FSimpleDelegate::CreateSP(this, &FVoxelAssetToolkit::Refresh, true));
	}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)), NAME_None,
		LOCTEXT("GeometryTools", "Geometry & LOD"),
		bPixel ? LOCTEXT("GeometryToolsTip", "Inspect disconnected geometry, compare candidates and configure static mesh LODs.") :
			LOCTEXT("LowPolyLODTip", "Configure optional static mesh LODs for the next build."), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Geometry"));
	InBuilder.EndSection();

	InBuilder.BeginSection(TEXT("Create"));
	InBuilder.AddToolBarButton(Commands.NewPart, NAME_None, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.NewPart"));
	InBuilder.AddToolBarButton(Commands.NewBone, NAME_None, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.NewBone"));
	InBuilder.AddToolBarButton(Commands.NewClip, NAME_None, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.NewAnimation"));
	InBuilder.EndSection();

	InBuilder.BeginSection(TEXT("Transfer"));
	InBuilder.AddComboButton(FUIAction(), FOnGetContent::CreateSP(this, &FVoxelAssetToolkit::BuildTransferMenu),
		LOCTEXT("Transfer", "Transfer"), LOCTEXT("TransferTip", "Import or export source packages and import UE skeletons or animations."),
		FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Import"));
	InBuilder.EndSection();

	InBuilder.BeginSection(TEXT("Preview"));
	InBuilder.AddComboButton(FUIAction(), FOnGetContent::CreateSPLambda(this, [this]() -> TSharedRef<SWidget>
	{
		return ViewportWidget ? ViewportWidget->BuildCaptureMenu() : SNullWidget::NullWidget;
	}), LOCTEXT("Screenshot", "Screenshot"), LOCTEXT("ScreenshotTip", "Choose screenshot settings and capture the preview."), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Screenshot"));
	InBuilder.AddComboButton(FUIAction(), FOnGetContent::CreateSPLambda(this, [this]() -> TSharedRef<SWidget>
	{
		return ViewportWidget ? ViewportWidget->BuildLightingMenu() : SNullWidget::NullWidget;
	}), LOCTEXT("Lighting", "Lighting"), LOCTEXT("LightingTip", "Adjust preview lighting."), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Lighting"));
	InBuilder.EndSection();

	InBuilder.BeginSection(TEXT("Build"));
	InBuilder.AddToolBarButton(Commands.Validate, NAME_None, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Validate"));
	InBuilder.AddToolBarButton(Commands.Bake, NAME_None, TAttribute<FText>(), TAttribute<FText>(), FSlateIcon(FWHFrameworkEditorStyle::GetStyleSetName(), "VoxelAsset.Build"));
	InBuilder.EndSection();
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnObjects(const FSpawnTabArgs& InArgs)
{
	TSharedPtr<SVoxelHierarchyTree> Hierarchy;
	const TSharedRef<SDockTab> Tab = SNew(SDockTab)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SSearchBox).OnTextChanged_Lambda([this](const FText& InText)
			{
				Search = InText.ToString();
				RebuildTree();
			})
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4, 0, 4, 4)
		[
			SNew(SComboButton).OnGetMenuContent_Lambda([this]
			{
				FMenuBuilder Menu(true, nullptr);
				for (const TPair<EVoxelAssetTreeKind, FText>& Entry : {
					TPair<EVoxelAssetTreeKind, FText>(EVoxelAssetTreeKind::None, LOCTEXT("FilterAll", "All types")),
					{EVoxelAssetTreeKind::Part, LOCTEXT("FilterParts", "Parts")}, {EVoxelAssetTreeKind::Bone, LOCTEXT("FilterBones", "Bones")},
					{EVoxelAssetTreeKind::Clip, LOCTEXT("FilterClips", "Animations")}, {EVoxelAssetTreeKind::Palette, LOCTEXT("FilterPalette", "Palette")},
					{EVoxelAssetTreeKind::Socket, LOCTEXT("FilterSockets", "Sockets")}, {EVoxelAssetTreeKind::Collision, LOCTEXT("FilterCollision", "Collision")},
					{EVoxelAssetTreeKind::RuntimeIK, LOCTEXT("FilterRuntimeIK", "IKs")},
					{EVoxelAssetTreeKind::Reference, LOCTEXT("FilterReferences", "Images")}, {EVoxelAssetTreeKind::Pose, LOCTEXT("FilterPoses", "Poses")}})
				{
					const EVoxelAssetTreeKind Kind = Entry.Key;
					Menu.AddMenuEntry(Entry.Value, FText::GetEmpty(), FSlateIcon(), FUIAction(
						FExecuteAction::CreateSPLambda(this, [this, Kind] { HierarchyFilter = Kind; RebuildTree(); }), FCanExecuteAction(),
						FIsActionChecked::CreateSPLambda(this, [this, Kind] { return HierarchyFilter == Kind; })), NAME_None, EUserInterfaceActionType::RadioButton);
				}
				return Menu.MakeWidget();
			}).ButtonContent()[SNew(STextBlock).Text(LOCTEXT("HierarchyFilter", "Filter types"))]
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[
			SAssignNew(Hierarchy, SVoxelHierarchyTree).TreeItemsSource(&Roots)
			.SelectionMode(ESelectionMode::SingleToggle)
			.ClearSelectionOnClick(true)
			.OnGenerateRow_Lambda([this](TSharedPtr<FVoxelAssetTreeItem> InItem, const TSharedRef<STableViewBase>& InOwner)
			{
				const EVoxelAssetTreeKind Kind = InItem->Kind == EVoxelAssetTreeKind::None ? InItem->GroupKind : InItem->Kind;
				const TCHAR* Icon = TEXT("ContentBrowser.AssetTreeFolderClosed");
				switch (Kind)
				{
				case EVoxelAssetTreeKind::Part: Icon = TEXT("ClassIcon.StaticMesh"); break;
				case EVoxelAssetTreeKind::Bone: Icon = TEXT("ClassIcon.Skeleton"); break;
				case EVoxelAssetTreeKind::Clip: Icon = TEXT("ClassIcon.AnimSequence"); break;
				case EVoxelAssetTreeKind::Palette: Icon = TEXT("ClassIcon.Material"); break;
				case EVoxelAssetTreeKind::Socket: Icon = TEXT("StaticMeshEditor.Tabs.SocketManager"); break;
				case EVoxelAssetTreeKind::RuntimeIK: Icon = TEXT("ClassIcon.IKRigDefinition"); break;
				case EVoxelAssetTreeKind::Collision: Icon = TEXT("ClassIcon.BoxComponent"); break;
				case EVoxelAssetTreeKind::Reference: Icon = TEXT("ClassIcon.Texture2D"); break;
				case EVoxelAssetTreeKind::Pose: Icon = TEXT("ClassIcon.PoseAsset"); break;
				default: break;
				}
				const FVoxelAssetData& Data = GetDisplayedData();
				const FVoxelAssetPart* Part = InItem->Kind == EVoxelAssetTreeKind::Part
					? Data.Parts.FindByPredicate([&](const FVoxelAssetPart& Entry) { return Entry.Id == InItem->Id; }) : nullptr;
				const FVoxelAssetReference* Reference = InItem->Kind == EVoxelAssetTreeKind::Reference
					? Data.References.FindByPredicate([&](const FVoxelAssetReference& Entry) { return Entry.Id == InItem->Id; }) : nullptr;
				const bool bVisible = Part ? Part->bVisible : Reference && Reference->bVisible;
				const bool bCanLock = InItem->Kind != EVoxelAssetTreeKind::None && InItem->Kind != EVoxelAssetTreeKind::Reference &&
					InItem->Kind != EVoxelAssetTreeKind::Pose;
				return SNew(STableRow<TSharedPtr<FVoxelAssetTreeItem>>, InOwner)
				.ShowWires(true).Padding(FMargin(5, InItem->Kind == EVoxelAssetTreeKind::None ? 5 : 2))
				.OnDragDetected_Lambda([this, InItem](const FGeometry&, const FPointerEvent& Event)
				{
					return Event.IsMouseButtonDown(EKeys::LeftMouseButton) && CanModify() && !InItem->bLocked &&
						(InItem->Kind == EVoxelAssetTreeKind::Part || InItem->Kind == EVoxelAssetTreeKind::Bone)
						? FReply::Handled().BeginDragDrop(FVoxelHierarchyDrag::New(InItem)) : FReply::Unhandled();
				})
				.OnCanAcceptDrop_Lambda([](const FDragDropEvent& Event, EItemDropZone, TSharedPtr<FVoxelAssetTreeItem> Target) -> TOptional<EItemDropZone>
				{
					const TSharedPtr<FVoxelHierarchyDrag> Drag = Event.GetOperationAs<FVoxelHierarchyDrag>();
					return Drag && Drag->Item != Target && (Drag->Item->Kind == Target->Kind || Drag->Item->Kind == Target->GroupKind) && !Target->bLocked
						? TOptional<EItemDropZone>(EItemDropZone::OntoItem) : TOptional<EItemDropZone>();
				})
				.OnAcceptDrop_Lambda([this](const FDragDropEvent& Event, EItemDropZone, TSharedPtr<FVoxelAssetTreeItem> Target)
				{
					const TSharedPtr<FVoxelHierarchyDrag> Drag = Event.GetOperationAs<FVoxelHierarchyDrag>();
					return Drag && ReparentTreeItem(Drag->Item, Target) ? FReply::Handled() : FReply::Unhandled();
				})
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 6, 0)
					[SNew(SBox).WidthOverride(16).HeightOverride(16)[SNew(SImage).Image(Kind == EVoxelAssetTreeKind::RuntimeIK ? FWHFrameworkEditorStyle::Get().GetBrush("VoxelAsset.IK") : FAppStyle::GetBrush(Icon))]]
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
					[SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle(InItem->Kind == EVoxelAssetTreeKind::None ? "Bold" : "Regular", 10))
					.Text(InItem->Label)]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[
						SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton")
						.Visibility(Part || Reference ? EVisibility::Visible : EVisibility::Collapsed)
						.IsEnabled_Lambda([this, InItem] { return CanModify() && !InItem->bLocked; })
						.ToolTipText(bVisible ? LOCTEXT("HideTreeItem", "Hide") : LOCTEXT("ShowTreeItem", "Show"))
						.OnClicked_Lambda([this, InItem]
						{
							FVoxelAssetEdit Edit;
							const FVoxelAssetData& Current = GetDisplayedData();
							if (InItem->Kind == EVoxelAssetTreeKind::Part)
							{
								const FVoxelAssetPart* Source = Current.Parts.FindByPredicate([&](const FVoxelAssetPart& Entry) { return Entry.Id == InItem->Id; });
								if (!Source) return FReply::Handled();
								Edit.Type = EVoxelAssetEdit::SetPart;
								Edit.Part = *Source;
								Edit.Part.bVisible = !Source->bVisible;
								ApplyEdits({Edit}, LOCTEXT("TogglePartVisibility", "Toggle Part Visibility"), false, {},
									FVoxelAssetPresentationEdit{Edit.Type, Source->Id, GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bVisible)});
								return FReply::Handled();
							}
							else
							{
								const FVoxelAssetReference* Source = Current.References.FindByPredicate([&](const FVoxelAssetReference& Entry) { return Entry.Id == InItem->Id; });
								if (!Source) return FReply::Handled();
								Edit.Type = EVoxelAssetEdit::SetReference;
								Edit.Reference = *Source;
								Edit.Reference.bVisible = !Source->bVisible;
							}
							ApplyEdits({Edit}, LOCTEXT("ToggleTreeVisibility", "Toggle Visibility"));
							return FReply::Handled();
						})
						[SNew(SImage).Image(FAppStyle::GetBrush(bVisible ? "Level.VisibleIcon16x" : "Level.NotVisibleIcon16x"))]
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
					[
						SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton")
						.Visibility(bCanLock ? EVisibility::Visible : EVisibility::Collapsed)
						.IsEnabled(this, &FVoxelAssetToolkit::CanModify)
						.ToolTipText(InItem->bLocked ? LOCTEXT("UnlockTreeItem", "Unlock") : LOCTEXT("LockTreeItem", "Lock"))
						.OnClicked_Lambda([this, InItem]
						{
							Tree->SetSelection(InItem, ESelectInfo::OnMouseClick);
							ToggleLock();
							return FReply::Handled();
						})
						[SNew(SImage).Image(FAppStyle::GetBrush(InItem->bLocked ? "Icons.Lock" : "Icons.Unlock"))]
					]
				];
			})
			.OnGetChildren_Lambda([](TSharedPtr<FVoxelAssetTreeItem> InItem, TArray<TSharedPtr<FVoxelAssetTreeItem>>& OutChildren) { OutChildren = InItem->Children; })
			.OnSelectionChanged(this, &FVoxelAssetToolkit::SelectItem)
		]
	];
	Tree = Hierarchy;
	Hierarchy->BuildMenu = [this](const FVoxelAssetTreeItem& Item) { return BuildObjectMenu(Item); };
	return Tab;
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnViewport(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		SNew(SOverlay)
		+ SOverlay::Slot()
		[
			SAssignNew(ViewportWidget, SVoxelAssetViewport).Toolkit(StaticCastSharedRef<FVoxelAssetToolkit>(AsShared()))
		]
		+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Top).Padding(10, 42, 10, 0)
		[
			SNew(STextBlock).ColorAndOpacity(FLinearColor::White)
			.ShadowColorAndOpacity(FLinearColor::Black).ShadowOffset(FVector2D(1, 1))
			.AutoWrapText(true).Text_Lambda([this]
			{
				const FVoxelAssetPart* Part = FindPart();
				FString Brush;
				if (Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Line)
				{
					const FVector Size = GetBrushVoxelSize();
					Brush = bVariableSizeBrush
						? FText::Format(LOCTEXT("VariableBrushSize", "Brush: Variable Size · {0} × {1} × {2} cm"),
							FText::AsNumber(Size.X), FText::AsNumber(Size.Y), FText::AsNumber(Size.Z)).ToString()
						: LOCTEXT("FixedBrushSize", "Brush: Fixed Grid").ToString();
					if (Part)
					{
						Brush += FText::Format(LOCTEXT("PartModeInViewport", " | Part: {0}"),
							VoxelModeLabel(Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty())).ToString();
					}
					Brush = TEXT("\n") + Brush;
				}
				if (!IsPixelMode())
				{
					return FText::Format(LOCTEXT("LowPolyViewportStatus", "Low Poly\n{0}"),
						FText::FromString(ViewportWidget ? ViewportWidget->GetStatus() : FString()));
				}
				return FText::FromString(FString::Printf(TEXT("%d selected | %s | %s%s\n%s"), Selection.Num(),
					bAnimationPreview ? TEXT("Animation Preview") : TEXT("Reference Pose"), Candidate.IsSet() ? TEXT("Preview") : TEXT("Source"),
					*Brush,
					ViewportWidget ? *ViewportWidget->GetStatus() : TEXT("")));
			})
		]
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnOperation(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(8, 6)
		[
			SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 11))
			.Text_Lambda([this]
			{
				const FVoxelAssetData& Data = GetDisplayedData();
				auto Describe = [this](const auto& Items, const FText& Type)
				{
					const auto* Item = Items.FindByPredicate([this](const auto& Value) { return Value.Id == SelectedId; });
					return Item ? FText::Format(LOCTEXT("SelectionHeading", "{0} · {1}"), Type, FText::FromName(Item->Name))
						: LOCTEXT("SelectObjectHeading", "Select an object in the Outliner to view its details.");
				};
				switch (SelectedKind)
				{
				case EVoxelAssetTreeKind::Part: return Describe(Data.Parts, LOCTEXT("DetailPart", "Part"));
				case EVoxelAssetTreeKind::Bone: return Describe(Data.Bones, LOCTEXT("DetailBone", "Bone"));
				case EVoxelAssetTreeKind::Clip: return Describe(Data.Clips, LOCTEXT("DetailAnimation", "Animation"));
				case EVoxelAssetTreeKind::Palette: return Describe(Data.Palette, LOCTEXT("DetailPalette", "Palette"));
				case EVoxelAssetTreeKind::Socket: return Describe(Data.Sockets, LOCTEXT("DetailSocket", "Socket"));
				case EVoxelAssetTreeKind::RuntimeIK:
					if (const FVoxelAssetIKChain* Chain = Data.RuntimeIKChains.FindByPredicate([this](const FVoxelAssetIKChain& Entry) { return Entry.Id == SelectedId; }))
						return FText::Format(LOCTEXT("DetailRuntimeIK", "IK · {0}"), FText::FromName(Chain->Goal));
					return LOCTEXT("DetailRuntimeIKEmpty", "IK");
				case EVoxelAssetTreeKind::Collision: return Describe(Data.Collision, LOCTEXT("DetailCollision", "Collision"));
				case EVoxelAssetTreeKind::Pose: return Describe(Data.Poses, LOCTEXT("DetailPose", "Pose"));
				case EVoxelAssetTreeKind::Reference:
					if (const FVoxelAssetReference* Reference = Data.References.FindByPredicate([this](const FVoxelAssetReference& Value) { return Value.Id == SelectedId; }))
					{
						return FText::Format(LOCTEXT("DetailReference", "Reference Image · {0}"), FText::FromString(Reference->Texture.GetAssetName()));
					}
					break;
				default: break;
				}
				return LOCTEXT("SelectObjectHeading", "Select an object in the Outliner to view its details.");
			})
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[
			SNew(SBox).Visibility_Lambda([this] { return Operation->Edit.Type != EVoxelAssetEdit::None ? EVisibility::Visible : EVisibility::Collapsed; })
			[Details.ToSharedRef()]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			.Visibility_Lambda([this]
			{
				return !IsPixelMode() && Operation->Edit.Type == EVoxelAssetEdit::AutoBind
					? EVisibility::Visible : EVisibility::Collapsed;
			})
			.IsEnabled(this, &FVoxelAssetToolkit::CanModify)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[
				SNew(STextBlock).Text(LOCTEXT("PolygonAutoBindInfluences", "Max Influences"))
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SNumericEntryBox<int32>).AllowSpin(true).MinValue(1).MaxValue(4).MinSliderValue(1).MaxSliderValue(4)
				.Value_Lambda([this] { return TOptional<int32>(Operation->Edit.Count); })
				.OnValueChanged_Lambda([this](int32 Value) { Operation->Edit.Count = Value; })
				.OnValueCommitted_Lambda([this](int32 Value, ETextCommit::Type) { Operation->Edit.Count = Value; })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SComboButton)
			.Visibility_Lambda([this] { return Operation->Edit.Type == EVoxelAssetEdit::AutoBind ? EVisibility::Visible : EVisibility::Collapsed; })
			.IsEnabled(this, &FVoxelAssetToolkit::CanModify)
			.OnGetMenuContent(this, &FVoxelAssetToolkit::BuildAutoBindBoneMenu)
			.ButtonContent()
			[
				SNew(STextBlock).Text_Lambda([this]
				{
					const int32 Count = Operation->Edit.InfluenceBones.Num();
					return Count == 0 ? LOCTEXT("AutoBindAllBones", "Influence Bones: All") :
						FText::Format(LOCTEXT("AutoBindBoneCount", "Influence Bones: {0} selected"), FText::AsNumber(Count));
				})
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SButton).Text(LOCTEXT("RunOperation", "Run Operation"))
				.Visibility_Lambda([this]
				{
					return Operation->Edit.Type != EVoxelAssetEdit::None && !IsEditingDetailsProperty()
						? EVisibility::Visible : EVisibility::Collapsed;
				})
				.IsEnabled_Lambda([this]
				{
					switch (Operation->Edit.Type)
					{
					case EVoxelAssetEdit::SetKey: return CanSetAnimationKey();
					case EVoxelAssetEdit::RemoveKey: return CanRemoveAnimationKey();
					case EVoxelAssetEdit::AutoBind: return IsPixelMode() ? CanModify() : CanAccessPolygonWeights(true);
					default: return CanModify();
					}
				})
				.OnClicked(this, &FVoxelAssetToolkit::ApplyOperation)
		]
	];
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildModelingSettings()
{
	if (Tool == EVoxelAssetTool::Weight)
	{
		return BuildWeightBrushSettings();
	}
	if (!IsPixelMode())
	{
		if (Tool == EVoxelAssetTool::Paint)
		{
			return BuildPolygonColorSettings();
		}
		return SNew(STextBlock).Text(LOCTEXT("PolygonSelectionSettings", "Click a polygon surface to select its part. Select has no adjustable settings."));
	}
	const bool bDrawsVoxels = Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Line;
	const bool bBrush = Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Erase ||
		Tool == EVoxelAssetTool::Paint;
	const bool bPalette = Tool != EVoxelAssetTool::Erase;
	if (Tool == EVoxelAssetTool::Select)
	{
		return SNew(STextBlock).Text(LOCTEXT("NoVoxelSettings", "No settings for the current voxel mode."));
	}

	const TSharedRef<SHorizontalBox> Dimensions = SNew(SHorizontalBox);
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const FText Label = Axis == 0 ? LOCTEXT("VoxelLength", "X") : Axis == 1 ? LOCTEXT("VoxelWidth", "Y") : LOCTEXT("VoxelHeight", "Z");
		Dimensions->AddSlot().FillWidth(1).Padding(2)
		[
			SNew(SNumericEntryBox<double>).AllowSpin(true).MinValue(0.125).MaxValue(1000.0).MinSliderValue(0.125).MaxSliderValue(25.0)
				.Label()[SNew(STextBlock).Text(Label)]
				.Value_Lambda([this, Axis]() -> TOptional<double> { return GetBrushVoxelSize()[Axis]; })
				.OnValueChanged_Lambda([this, Axis](double Value) { BrushVoxelSize[Axis] = Value; })
				.OnValueCommitted_Lambda([this, Axis](double Value, ETextCommit::Type) { BrushVoxelSize[Axis] = Value; })
		];
	}

	return SNew(SBox).WidthOverride(380)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox).Visibility(bDrawsVoxels ? EVisibility::Visible : EVisibility::Collapsed)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[
				SNew(STextBlock).Text(LOCTEXT("BrushVoxelMode", "Brush Mode"))
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				MakeVoxelModeSelector(TAttribute<bool>::CreateLambda([this] { return bVariableSizeBrush; }),
					TDelegate<void(bool)>::CreateSPLambda(this, [this](bool bVariable)
					{
						if (CanEditSettings())
						{
							bVariableSizeBrush = bVariable;
							ViewportWidget->RequestRedraw();
						}
					}))
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SVerticalBox).Visibility_Lambda([this, bDrawsVoxels]
			{
				return bDrawsVoxels && bVariableSizeBrush ? EVisibility::Visible : EVisibility::Collapsed;
			})
			+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(LOCTEXT("VoxelDimensions", "New voxel dimensions (cm)"))]
			+ SVerticalBox::Slot().AutoHeight()[Dimensions]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(STextBlock)
			.Visibility_Lambda([this, bDrawsVoxels]
			{
				return bDrawsVoxels && !bVariableSizeBrush ? EVisibility::Visible : EVisibility::Collapsed;
			})
			.Text(LOCTEXT("FixedVoxelToolSize", "Fixed Grid uses the target part's cell size."))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox).Visibility(bBrush ? EVisibility::Visible : EVisibility::Collapsed)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Brush", "Brush Radius"))]
			+ SHorizontalBox::Slot().FillWidth(1).Padding(4, 0)
			[
				SNew(SNumericEntryBox<int32>).AllowSpin(true).MinValue(0).MaxValue(16).MinSliderValue(0).MaxSliderValue(16).Value_Lambda([this] { return TOptional<int32>(BrushRadius); })
				.OnValueChanged_Lambda([this](int32 InValue) { BrushRadius = InValue; })
				.OnValueCommitted_Lambda([this](int32 InValue, ETextCommit::Type) { BrushRadius = InValue; })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[SNew(STextBlock).Text(LOCTEXT("Plane", "Draw Plane: Axis / Cell"))]
			+ SHorizontalBox::Slot().FillWidth(0.35f).Padding(4, 0)
			[
				SNew(SNumericEntryBox<int32>).MinValue(0).MaxValue(2).Value_Lambda([this] { return TOptional<int32>(PlaneAxis); })
				.OnValueChanged_Lambda([this](int32 InValue) { PlaneAxis = InValue; })
			]
			+ SHorizontalBox::Slot().FillWidth(0.65f)
			[
				SNew(SNumericEntryBox<int32>).MinValue(-FVoxelAssetLimits().MaxCoordinate).MaxValue(FVoxelAssetLimits().MaxCoordinate)
				.Value_Lambda([this] { return TOptional<int32>(PlaneCoordinate); })
				.OnValueChanged_Lambda([this](int32 InValue) { PlaneCoordinate = FMath::Clamp(InValue, -FVoxelAssetLimits().MaxCoordinate, FVoxelAssetLimits().MaxCoordinate); })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox).Visibility(bPalette ? EVisibility::Visible : EVisibility::Collapsed)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[SNew(STextBlock).Text(LOCTEXT("ToolPaletteLabel", "Palette"))]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
			SAssignNew(PalettePicker, SComboBox<TSharedPtr<FVoxelAssetTreeItem>>).OptionsSource(&PaletteOptions)
			.OnGenerateWidget_Lambda([](TSharedPtr<FVoxelAssetTreeItem> InItem) { return SNew(STextBlock).Text(InItem->Label); })
			.OnSelectionChanged_Lambda([this](TSharedPtr<FVoxelAssetTreeItem> InItem, ESelectInfo::Type)
			{
				if (InItem)
				{
					SelectedPalette = InItem->Id;
				}
			})
			[
				SNew(STextBlock).Text_Lambda([this]
				{
					const FVoxelAssetPalette* Palette = Asset->Data.Palette.FindByPredicate([this](const FVoxelAssetPalette& InValue) { return InValue.Id == SelectedPalette; });
					return Palette ? FText::FromName(Palette->Name) : LOCTEXT("ChoosePalette", "Select Palette");
				})
			]
			]
		]
	];
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildPolygonColorSettings()
{
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[SNew(STextBlock).Text(LOCTEXT("PolygonPaintPalette", "Paint Color"))]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SAssignNew(PalettePicker, SComboBox<TSharedPtr<FVoxelAssetTreeItem>>).OptionsSource(&PaletteOptions)
				.OnGenerateWidget_Lambda([](TSharedPtr<FVoxelAssetTreeItem> InItem) { return SNew(STextBlock).Text(InItem->Label); })
				.OnSelectionChanged_Lambda([this](TSharedPtr<FVoxelAssetTreeItem> InItem, ESelectInfo::Type)
				{
					if (InItem)
					{
						SelectedPalette = InItem->Id;
					}
				})
				.ToolTipText(LOCTEXT("PolygonPaletteTooltip", "The final surface color also uses the part's existing material tint."))
				[
					SNew(STextBlock).Text_Lambda([this]
					{
						const FVoxelAssetPalette* Palette = Asset->Data.Palette.FindByPredicate([this](const FVoxelAssetPalette& Entry) { return Entry.Id == SelectedPalette; });
						return Palette ? FText::FromName(Palette->Name) : LOCTEXT("ChoosePaintColor", "Select Palette");
					})
				]
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[SNew(STextBlock).Text(LOCTEXT("PolygonPaintRadius", "Radius (cm)"))]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SNumericEntryBox<double>).AllowSpin(true).MinValue(0.1).MaxValue(100.0).MinSliderValue(0.1).MaxSliderValue(25.0)
				.Value_Lambda([this] { return TOptional<double>(PolygonColorBrushRadiusCm); })
				.OnValueChanged_Lambda([this](double Value) { PolygonColorBrushRadiusCm = Value; })
				.OnValueCommitted_Lambda([this](double Value, ETextCommit::Type) { PolygonColorBrushRadiusCm = Value; })
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[SNew(STextBlock).Text(LOCTEXT("PolygonPaintStrength", "Strength"))]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SNumericEntryBox<float>).AllowSpin(true).MinValue(0.0f).MaxValue(1.0f).MinSliderValue(0.0f).MaxSliderValue(1.0f)
				.Value_Lambda([this] { return TOptional<float>(PolygonColorBrushStrength); })
				.OnValueChanged_Lambda([this](float Value) { PolygonColorBrushStrength = Value; })
				.OnValueCommitted_Lambda([this](float Value, ETextCommit::Type) { PolygonColorBrushStrength = Value; })
			]
		];
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildWeightBrushSettings()
{
	const TSharedRef<SVerticalBox> Settings = SNew(SVerticalBox);
	auto AddWeightSetting = [&Settings](const FText& Label, float& Setting)
	{
		Settings->AddSlot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)[SNew(STextBlock).Text(Label)]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SNumericEntryBox<float>).AllowSpin(true).MinValue(0).MaxValue(1).MinSliderValue(0).MaxSliderValue(1)
					.Value_Lambda([&Setting] { return TOptional<float>(Setting); })
					.OnValueChanged_Lambda([&Setting](float Value) { Setting = Value; })
					.OnValueCommitted_Lambda([&Setting](float Value, ETextCommit::Type) { Setting = Value; })
			]
		];
	};
	AddWeightSetting(LOCTEXT("WeightTarget", "Target Weight"), WeightTarget);
	AddWeightSetting(LOCTEXT("WeightStrength", "Strength"), WeightStrength);
	if (IsPixelMode())
	{
		Settings->AddSlot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[SNew(STextBlock).Text(LOCTEXT("WeightBrushRadius", "Radius (cells)"))]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SNumericEntryBox<int32>).AllowSpin(true).MinValue(0).MaxValue(16).MinSliderValue(0).MaxSliderValue(16)
					.Value_Lambda([this] { return TOptional<int32>(WeightBrushRadius); })
					.OnValueChanged_Lambda([this](int32 Value) { WeightBrushRadius = Value; })
					.OnValueCommitted_Lambda([this](int32 Value, ETextCommit::Type) { WeightBrushRadius = Value; })
			]
		];
	}
	else
	{
		Settings->AddSlot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
			[SNew(STextBlock).Text(LOCTEXT("PolygonWeightBrushRadius", "Radius (cm)"))]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SNumericEntryBox<double>).AllowSpin(true).MinValue(0.1).MaxValue(100.0).MinSliderValue(0.1).MaxSliderValue(20.0)
					.Value_Lambda([this] { return TOptional<double>(PolygonWeightBrushRadiusCm); })
					.OnValueChanged_Lambda([this](double Value) { PolygonWeightBrushRadiusCm = Value; })
					.OnValueCommitted_Lambda([this](double Value, ETextCommit::Type) { PolygonWeightBrushRadiusCm = Value; })
			]
		];
	}
	return SNew(SBox).WidthOverride(240)[Settings];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnTimeline(const FSpawnTabArgs& InArgs)
{
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox);
	TSharedRef<SHorizontalBox> Playback = SNew(SHorizontalBox);
	Playback->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)
	[SNew(STextBlock).Text_Lambda([this] { const FAnimationAuthoringClip* Clip = FindClip(); return Clip ? FText::FromName(Clip->Name) : FText::GetEmpty(); })];
	Playback->AddSlot().AutoWidth().Padding(4)[SNew(SButton).ToolTipText(LOCTEXT("PlayButton", "Play / Pause")).OnClicked_Lambda([this]
	{
		TogglePlayback();
		return FReply::Handled();
	})[SNew(SImage).Image_Lambda([this] { return FAppStyle::Get().GetBrush(bPlaying ? "Animation.Pause" : "Animation.Forward"); })]];
	Playback->AddSlot().AutoWidth().Padding(4)[SNew(SButton).ToolTipText(LOCTEXT("PreviousFrame", "Previous frame")).OnClicked_Lambda([this]
	{
		bPlaying = false;
		SetFrame(CurrentFrame - 1.0);
		return FReply::Handled();
	})[SNew(SImage).Image(FAppStyle::GetBrush("Animation.Backward_Step"))]];
	Playback->AddSlot().AutoWidth().Padding(4)[SNew(SButton).ToolTipText(LOCTEXT("NextFrame", "Next frame")).OnClicked_Lambda([this]
	{
		bPlaying = false;
		SetFrame(CurrentFrame + 1.0);
		return FReply::Handled();
	})[SNew(SImage).Image(FAppStyle::GetBrush("Animation.Forward_Step"))]];
	Playback->AddSlot().FillWidth(0.2f).Padding(4)
	[
		SNew(SNumericEntryBox<double>).MinValue(0.0).Value_Lambda([this] { return TOptional<double>(CurrentFrame); })
		.OnValueCommitted_Lambda([this](double InValue, ETextCommit::Type)
		{
			bPlaying = false;
			SetFrame(InValue);
		})
	];

	Playback->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0)
	[
		SNew(STextBlock).Text_Lambda([this]
		{
			const FAnimationAuthoringClip* Clip = FindClip();
			const double Rate = Clip && Clip->FrameRate > 0 ? Clip->FrameRate : 1.0;
			return FText::FromString(FString::Printf(TEXT("%.2f / %.2f s"), CurrentFrame / Rate, Clip ? Clip->NumFrames / Rate : 0.0));
		})
	];
	Playback->AddSlot().AutoWidth().Padding(4)
	[
		SNew(SComboButton).OnGetMenuContent_Lambda([this]
		{
			FMenuBuilder Menu(true, nullptr);
			for (const float Rate : {0.25f, 0.5f, 1.0f, 1.5f, 2.0f})
			{
				Menu.AddMenuEntry(FText::FromString(FString::Printf(TEXT("%.2gx"), Rate)), FText::GetEmpty(), FSlateIcon(),
					FUIAction(FExecuteAction::CreateSPLambda(this, [this, Rate] { PlaybackRate = Rate; }), FCanExecuteAction(),
					FIsActionChecked::CreateSPLambda(this, [this, Rate] { return PlaybackRate == Rate; })), NAME_None, EUserInterfaceActionType::RadioButton);
			}
			return Menu.MakeWidget();
		}).ButtonContent()[SNew(STextBlock).Text_Lambda([this] { return FText::FromString(FString::Printf(TEXT("%.2gx"), PlaybackRate)); })]
	];
	Body->AddSlot().AutoHeight().Padding(8, 0)
	[
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth()
		[
			SNew(SBox).WidthOverride(160)
			[
				SNew(SSearchBox).HintText(LOCTEXT("FilterBoneTracks", "Filter bones"))
				.InitialText(FText::FromString(AnimationTrackSearch))
				.OnTextChanged_Lambda([this](const FText& Text)
				{
					AnimationTrackSearch = Text.ToString();
					RebuildAnimationTracks();
				})
			]
		]
		+ SHorizontalBox::Slot().FillWidth(1)[SNew(SVoxelKeyRuler)
		.ReadClip([this] { return FindClip(); })
		.ReadFrame([this] { return CurrentFrame; })
		.Scrub([this](double Frame) { bPlaying = false; SetFrame(Frame); })]
	];
	TSharedRef<SHorizontalBox> Timing = SNew(SHorizontalBox);
	Timing->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)[SNew(STextBlock).Text(LOCTEXT("AnimationTiming", "Animation: start 0   end"))];
	Timing->AddSlot().AutoWidth().Padding(4)[SNew(SBox).WidthOverride(72)[SNew(SNumericEntryBox<int32>).MinValue(1).MaxValue(18000)
		.Value_Lambda([this]() -> TOptional<int32> { const FAnimationAuthoringClip* Clip = FindClip(); return Clip ? TOptional<int32>(Clip->NumFrames) : TOptional<int32>(); })
		.OnValueCommitted_Lambda([this](int32 Value, ETextCommit::Type)
		{
			const FAnimationAuthoringClip* Source = FindClip();
			if (!Source || !CanModify()) return;
			FAnimationAuthoringClip Clip = *Source;
			FString Error;
			if (!FAnimationAuthoring::Retime(Clip, Value, Error)) { Report(Error); return; }
			FVoxelAssetEdit Edit; Edit.Type = EVoxelAssetEdit::SetClip; Edit.Clip = MoveTemp(Clip);
			if (ApplyEdits({Edit}, LOCTEXT("RetimeClip", "Retime Animation"))) SetFrame(CurrentFrame);
		})]];
	Timing->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)[SNew(STextBlock).Text(LOCTEXT("FrameRateLabel", "fps"))];
	Timing->AddSlot().AutoWidth().Padding(4)[SNew(SBox).WidthOverride(64)[SNew(SNumericEntryBox<int32>).MinValue(1).MaxValue(240)
		.Value_Lambda([this]() -> TOptional<int32> { const FAnimationAuthoringClip* Clip = FindClip(); return Clip ? TOptional<int32>(Clip->FrameRate) : TOptional<int32>(); })
		.OnValueCommitted_Lambda([this](int32 Value, ETextCommit::Type)
		{
			const FAnimationAuthoringClip* Source = FindClip();
			if (!Source || !CanModify()) return;
			FVoxelAssetEdit Edit; Edit.Type = EVoxelAssetEdit::SetClip; Edit.Clip = *Source; Edit.Clip.FrameRate = FMath::Clamp(Value, 1, 240);
			ApplyEdits({Edit}, LOCTEXT("SetClipFrameRate", "Set Animation Frame Rate"));
		})]];
	Timing->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)[SNew(STextBlock).Text(LOCTEXT("RetimeHint", "Changing end retimes keys"))];

	TSharedRef<SHorizontalBox> KeyEditing = SNew(SHorizontalBox);
	KeyEditing->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)
	[SNew(STextBlock).Text_Lambda([this]
	{
		const FAnimationAuthoringClip* Clip = FindClip();
		const FAnimationAuthoringLayer* Layer = Clip ? Clip->Layers.FindByPredicate(
			[this](const FAnimationAuthoringLayer& Item) { return Item.Id == AnimationKeyLayer; }) : nullptr;
		const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate(
			[this](const FAnimationAuthoringBone& Item) { return Item.Id == SelectedBone; });
		return FText::Format(LOCTEXT("KeyEditingTarget", "{0} · {1} · Frame {2}"),
			Bone ? FText::FromName(Bone->Name) : LOCTEXT("NoKeyBone", "Select bone"),
			Layer ? FText::FromName(Layer->Name) : LOCTEXT("BaseKeyTrack", "Base track"),
			FText::AsNumber(FMath::RoundToInt(CurrentFrame)));
	})];
	KeyEditing->AddSlot().AutoWidth().Padding(4)
	[
		SNew(SButton).ToolTipText(LOCTEXT("EditKeyPose", "Edit Pose"))
		.IsEnabled(this, &FVoxelAssetToolkit::CanSetAnimationKey)
		.OnClicked_Lambda([this]
		{
			bPlaying = false;
			PrepareOperation(EVoxelAssetEdit::SetKey);
			if (const TSharedPtr<FTabManager> Manager = GetAssociatedTabManager())
			{
				Manager->TryInvokeTab(VoxelAssetToolkitTabs::Operation);
			}
			return FReply::Handled();
		})[SNew(SImage).Image(FAppStyle::GetBrush("Icons.Edit"))]
	];
	KeyEditing->AddSlot().AutoWidth().Padding(4)[SNew(SButton).ToolTipText(LOCTEXT("KeyButton", "Set Key")).IsEnabled(this, &FVoxelAssetToolkit::CanSetAnimationKey).OnClicked_Lambda([this]
	{
		SetKey();
		return FReply::Handled();
	})[SNew(SImage).Image(FAppStyle::GetBrush("Sequencer.Outliner.AddKey"))]];
	KeyEditing->AddSlot().AutoWidth().Padding(4)[SNew(SButton).ToolTipText(LOCTEXT("RemoveKeyButton", "Delete Key")).IsEnabled(this, &FVoxelAssetToolkit::CanRemoveAnimationKey).OnClicked_Lambda([this]
	{
		RemoveKey();
		return FReply::Handled();
	})[SNew(SImage).Image(FAppStyle::GetBrush("Icons.Delete"))]];
	TSharedRef<SHorizontalBox> KeyRange = SNew(SHorizontalBox);
	KeyRange->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(4)[SNew(STextBlock).Text(LOCTEXT("KeyRange", "Key Range: Start / End / Offset"))];
	auto AddRangeValue = [&KeyRange](TAttribute<TOptional<int32>> InValue, SNumericEntryBox<int32>::FOnValueCommitted InChanged)
	{
		KeyRange->AddSlot().FillWidth(0.15f).Padding(4)[SNew(SNumericEntryBox<int32>).Value(InValue).OnValueCommitted(InChanged)];
	};
	AddRangeValue(TAttribute<TOptional<int32>>::CreateLambda([this] { return TOptional<int32>(KeyFirst); }), SNumericEntryBox<int32>::FOnValueCommitted::CreateLambda([this](int32 InValue, ETextCommit::Type) { KeyFirst = InValue; }));
	AddRangeValue(TAttribute<TOptional<int32>>::CreateLambda([this] { return TOptional<int32>(KeyLast); }), SNumericEntryBox<int32>::FOnValueCommitted::CreateLambda([this](int32 InValue, ETextCommit::Type) { KeyLast = InValue; }));
	AddRangeValue(TAttribute<TOptional<int32>>::CreateLambda([this] { return TOptional<int32>(KeyOffset); }), SNumericEntryBox<int32>::FOnValueCommitted::CreateLambda([this](int32 InValue, ETextCommit::Type) { KeyOffset = InValue; }));
	KeyRange->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("MoveKeys", "Move Keys")).IsEnabled(this, &FVoxelAssetToolkit::CanEditAnimationTrack).OnClicked_Lambda([this]
	{
		MoveKeys(false);
		return FReply::Handled();
	})];
	KeyRange->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("CopyKeys", "Copy Keys")).IsEnabled(this, &FVoxelAssetToolkit::CanEditAnimationTrack).OnClicked_Lambda([this]
	{
		MoveKeys(true);
		return FReply::Handled();
	})];
	KeyRange->AddSlot().AutoWidth().Padding(4)[SNew(SButton).Text(LOCTEXT("CreatePoseButton", "New Pose")).OnClicked_Lambda([this]
	{
		SavePose();
		return FReply::Handled();
	})];
	const TSharedRef<SWidget> Curves =
		SNew(SVoxelAnimationTimeline)
		.ReadClip([this]() -> TOptional<FAnimationAuthoringClip>
		{
			const FAnimationAuthoringClip* Clip = FindClip();
			return Clip ? TOptional<FAnimationAuthoringClip>(*Clip) : TOptional<FAnimationAuthoringClip>();
		})
		.ReadBone([this] { return SelectedBone; })
		.ReadFrame([this] { return CurrentFrame; })
		.ReadLayer([this] { return AnimationKeyLayer; })
		.SelectLayer([this](FGuid InLayer) { AnimationKeyLayer = InLayer; })
		.CanEditTrack([this] { return CanEditAnimationTrack(); })
		.ReadReference([this]
		{
			const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
			return Bone ? Bone->LocalTransform : FTransform::Identity;
		})
		.ReadRevision([this] { return Asset->Revision; })
		.CommitClip([this](const FAnimationAuthoringClip& InClip, const FGuid& InRevision)
		{
			if (!CanModify() || InRevision != Asset->Revision)
			{
				Report(LOCTEXT("TimelineConflict", "The source changed or another edit is pending. The timeline edit was not applied."));
				return false;
			}
			FVoxelAssetEdit Edit;
			Edit.Type = EVoxelAssetEdit::SetClip;
			Edit.Clip = InClip;
			return ApplyEdits({Edit}, LOCTEXT("TimelineEdit", "Edit Animation Layers and Curves"));
		})
		.Scrub([this](double InFrame)
		{
			bPlaying = false;
			SetFrame(InFrame);
		});

	Playback->AddSlot().AutoWidth().Padding(2)
	[
		SNew(SComboButton).ButtonContent()[SNew(STextBlock).Text(LOCTEXT("AnimationTimingMenu", "Timing"))]
		.MenuContent()[Timing]
	];
	Playback->AddSlot().AutoWidth().Padding(2)
	[
		SNew(SComboButton).ButtonContent()[SNew(STextBlock).Text(LOCTEXT("KeyRangeMenu", "Keys"))]
		.MenuContent()[SNew(SBox).WidthOverride(650)[KeyRange]]
	];
	Playback->AddSlot().AutoWidth().Padding(2)
	[
		SNew(SComboButton).ButtonContent()[SNew(STextBlock).Text(LOCTEXT("CurvesMenu", "Curves"))]
		.MenuContent()[SNew(SBox).WidthOverride(620).MaxDesiredHeight(440)[SNew(SScrollBox) + SScrollBox::Slot()[Curves]]]
	];

	Body->InsertSlot(0).AutoHeight()[SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[Playback]];
	Body->InsertSlot(1).AutoHeight()[SNew(SScrollBox).Orientation(Orient_Horizontal) + SScrollBox::Slot()[KeyEditing]];
	Body->AddSlot().FillHeight(1).Padding(8, 0)
	[
		SNew(SBox).MaxDesiredHeight(160)
		[
			SNew(SScrollBox).Clipping(EWidgetClipping::ClipToBounds)
			+ SScrollBox::Slot()[SAssignNew(AnimationTracks, SVerticalBox)]
		]
	];
	AnimationTrackBones.Reset();
	RebuildAnimationTracks();
	return SNew(SDockTab)
	[
		SNew(SOverlay)
		+ SOverlay::Slot()[SNew(STextBlock).Text(LOCTEXT("SelectAnimationHint", "Select or create an animation in the Outliner."))
			.Visibility_Lambda([this] { return FindClip() ? EVisibility::Collapsed : EVisibility::Visible; })]
		+ SOverlay::Slot()[SNew(SBox).Clipping(EWidgetClipping::ClipToBounds)
			.Visibility_Lambda([this] { return FindClip() ? EVisibility::Visible : EVisibility::Collapsed; })[Body]]
	];
}

void FVoxelAssetToolkit::RebuildAnimationTracks()
{
	if (!AnimationTracks || !Asset)
	{
		return;
	}
	TArray<FGuid> Bones;
	for (const FAnimationAuthoringBone& Bone : GetDisplayedData().Bones)
	{
		if (AnimationTrackSearch.IsEmpty() || Bone.Name.ToString().Contains(AnimationTrackSearch))
		{
			Bones.Add(Bone.Id);
		}
	}
	if (Bones == AnimationTrackBones)
	{
		return;
	}
	AnimationTrackBones = Bones;
	AnimationTracks->ClearChildren();
	if (AnimationTrackBones.IsEmpty())
	{
		AnimationTracks->AddSlot().AutoHeight().Padding(4)
		[SNew(STextBlock).Text(LOCTEXT("NoMatchingBones", "No matching bone tracks"))];
	}
	for (const FGuid BoneId : AnimationTrackBones)
	{
		AnimationTracks->AddSlot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SBox).WidthOverride(160).HeightOverride(24)
				[
					SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.OnClicked_Lambda([this, BoneId] { SelectAnimationBone(BoneId, CurrentFrame); return FReply::Handled(); })
					[
						SNew(STextBlock).Text_Lambda([this, BoneId]
						{
							const FAnimationAuthoringBone* Bone = GetDisplayedData().Bones.FindByPredicate([BoneId](const FAnimationAuthoringBone& Value) { return Value.Id == BoneId; });
							return Bone ? FText::FromName(Bone->Name) : FText::GetEmpty();
						})
						.ColorAndOpacity_Lambda([this, BoneId] { return SelectedBone == BoneId ? FSlateColor(FLinearColor(0.3f, 0.75f, 1.f)) : FSlateColor::UseForeground(); })
					]
				]
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SVoxelBoneTrack).Bone(BoneId)
				.ReadClip([this] { return FindClip(); })
				.ReadFrame([this] { return CurrentFrame; })
				.Select([this](FGuid InBone, double InFrame, FGuid InLayer) { SelectAnimationBone(InBone, InFrame, InLayer); })
			]
		];
	}
}

void FVoxelAssetToolkit::SelectAnimationBone(FGuid InBone, double InFrame, FGuid InLayer)
{
	if (!FindClip() || !GetDisplayedData().Bones.ContainsByPredicate([InBone](const FAnimationAuthoringBone& Bone) { return Bone.Id == InBone; }))
	{
		return;
	}
	EndBoneWidget(true);
	bPlaying = false;
	SelectedBone = InBone;
	AnimationKeyLayer = InLayer;
	SelectedKind = EVoxelAssetTreeKind::Bone;
	SelectedId = InBone;
	PrepareOperation(InLayer.IsValid() ? EVoxelAssetEdit::SetBone : EVoxelAssetEdit::SetKey);
	SetFrame(InFrame);
	UpdateTimelineSummary();
	if (ViewportWidget)
	{
		ViewportWidget->RefreshWeights();
		ViewportWidget->RequestRedraw();
	}
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnOutput(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot().FillHeight(1)
		[
			SNew(SMultiLineEditableTextBox).IsReadOnly(true).AutoWrapText(true)
			.Text_Lambda([this] { return OutputText; })
		]
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnExtension(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		ExtensionWidget.IsValid() ? ExtensionWidget.ToSharedRef() : StaticCastSharedRef<SWidget>(SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("NoProjectExtension", "No project extension is available for this asset.")))
	];
}

TSharedRef<SDockTab> FVoxelAssetToolkit::SpawnAI(const FSpawnTabArgs& InArgs)
{
	return SNew(SDockTab)
	[
		AIWidget.IsValid() ? AIWidget.ToSharedRef() : StaticCastSharedRef<SWidget>(SNew(STextBlock).AutoWrapText(true).Text(LOCTEXT("NoAIExtension", "AI tools are not available for this asset.")))
	];
}

TSharedPtr<SWidget> FVoxelAssetToolkit::BuildObjectMenu(const FVoxelAssetTreeItem& InItem)
{
	FMenuBuilder Menu(true, GetToolkitCommands());
	const FVoxelAssetCommands& Commands = FVoxelAssetCommands::Get();
	const FGenericCommands& Generic = FGenericCommands::Get();
	const FSlateIcon NoIcon(FCoreStyle::Get().GetStyleSetName(), "NoBrush");
	auto Edit = [this, &Menu](EVoxelAssetEdit Type, FText Label)
	{
		Menu.AddMenuEntry(Label, FText(), FSlateIcon(), FUIAction(
			FExecuteAction::CreateSPLambda(this, [this, Type] { PrepareOperation(Type); })));
	};
	if (InItem.Kind == EVoxelAssetTreeKind::None)
	{
		switch (InItem.GroupKind)
		{
		case EVoxelAssetTreeKind::Part: Menu.AddMenuEntry(Commands.NewPart, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon); break;
		case EVoxelAssetTreeKind::Bone:
			Menu.AddMenuEntry(Commands.NewBone, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			break;
		case EVoxelAssetTreeKind::RuntimeIK:
			Menu.AddMenuEntry(LOCTEXT("NewRuntimeIK", "New IK"), FText(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this]
				{
					FVoxelAssetEdit Change;
					Change.Type = EVoxelAssetEdit::SetRuntimeIKChain;
					int32 Index = 1;
					FName Goal;
					do
					{
						Goal = FName(*FString::Printf(TEXT("IK%d"), Index++));
					}
					while (Asset->Data.RuntimeIKChains.ContainsByPredicate([Goal](const FVoxelAssetIKChain& Chain) { return Chain.Goal == Goal; }));
					FVoxelAssetIKChain& Chain = Change.RuntimeIKChain;
					Chain.Id = FGuid::NewGuid();
					Chain.Goal = Goal;
					Chain.Solver = EVoxelRuntimeIKSolver::BoneTransform;
					Chain.EndBone = Asset->Data.Bones[0].Id;
					const FGuid Id = Chain.Id;
					ApplyEdits({Change}, LOCTEXT("NewRuntimeIKTransaction", "New IK"), false,
						[this, Id] { SelectedKind = EVoxelAssetTreeKind::RuntimeIK; SelectedId = Id; });
				}), FCanExecuteAction::CreateSPLambda(this, [this] { return CanModify() && !Asset->Data.Bones.IsEmpty(); })));
			break;
		case EVoxelAssetTreeKind::Clip: Menu.AddMenuEntry(Commands.NewClip, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon); break;
		case EVoxelAssetTreeKind::Palette:
			Menu.AddMenuEntry(LOCTEXT("NewPalette", "New Palette"), FText(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSPLambda(this, [this]
				{
					FVoxelAssetEdit Change;
					Change.Type = EVoxelAssetEdit::SetPalette;
					Change.Palette.Id = FGuid::NewGuid();
					Change.Palette.Name = FName(*FString::Printf(TEXT("Palette_%s"), *Change.Palette.Id.ToString(EGuidFormats::Digits).Left(8)));
					const FGuid Id = Change.Palette.Id;
					ApplyEdits({Change}, LOCTEXT("NewPaletteTransaction", "New Palette"), false,
						[this, Id] { SelectedKind = EVoxelAssetTreeKind::Palette; SelectedId = Id; SelectedPalette = Id; });
				}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
			break;
		case EVoxelAssetTreeKind::Socket: Edit(EVoxelAssetEdit::SetSocket, LOCTEXT("NewSocket", "New Socket")); break;
		case EVoxelAssetTreeKind::Collision: Edit(EVoxelAssetEdit::SetCollision, LOCTEXT("NewCollision", "New Collision")); break;
		case EVoxelAssetTreeKind::Reference: Edit(EVoxelAssetEdit::SetReference, LOCTEXT("NewReference", "New Image")); break;
		case EVoxelAssetTreeKind::Pose:
			Menu.AddMenuEntry(LOCTEXT("NewPoseFromOutliner", "New Pose"), FText(), FSlateIcon(),
				FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::SavePose), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
			break;
		default: return nullptr;
		}
		return Menu.MakeWidget();
	}

	switch (InItem.Kind)
	{
	case EVoxelAssetTreeKind::Part:
		if (const FVoxelAssetPart* Part = FindPart(); IsPixelMode() && Part && Part->Cuboids.IsEmpty() && !Part->bVariableSizeVoxels)
		{
			Menu.AddMenuEntry(Generic.Copy, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Menu.AddMenuEntry(Generic.Paste, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
			Edit(EVoxelAssetEdit::PackPartCuboids, LOCTEXT("PackPartCuboids", "Merge Part Voxels"));
		}
		Menu.AddMenuEntry(Generic.Duplicate, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		if (IsPixelMode())
		{
			Edit(EVoxelAssetEdit::AddCuboid, LOCTEXT("AddCuboid", "Add Variable-Size Voxel"));
		}
		Menu.AddMenuEntry(LOCTEXT("AutoBind", "Auto Bind Part"),
			IsPixelMode() ? FText() : LOCTEXT("AutoBindPolygonTip", "Recalculate this part's vertex weights from the selected reference-pose bones."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateSPLambda(this, [this] { PrepareOperation(EVoxelAssetEdit::AutoBind); }),
				FCanExecuteAction::CreateSPLambda(this, [this] { return IsPixelMode() || CanAccessPolygonWeights(true); })));
		break;
	case EVoxelAssetTreeKind::Bone:
		Menu.AddMenuEntry(Commands.NewBone, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		break;
	case EVoxelAssetTreeKind::Clip:
		Menu.AddMenuEntry(Generic.Duplicate, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
		Edit(EVoxelAssetEdit::SetContact, LOCTEXT("AddContactConstraint", "Add Contact Constraint"));
		Edit(EVoxelAssetEdit::SetMarker, LOCTEXT("AddAnimationMarker", "Add Marker"));
		break;
	case EVoxelAssetTreeKind::Palette:
	case EVoxelAssetTreeKind::Socket:
	case EVoxelAssetTreeKind::Collision:
		break;
	case EVoxelAssetTreeKind::RuntimeIK:
		if (!InItem.bLocked) Menu.AddMenuEntry(LOCTEXT("RemoveRuntimeIKChain", "Remove IK"), FText(), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSPLambda(this, [this, Id = InItem.Id]
			{
				FVoxelAssetEdit Change;
				Change.Type = EVoxelAssetEdit::RemoveRuntimeIKChain;
				Change.Target = Id;
				ApplyEdits({Change}, LOCTEXT("RemoveRuntimeIKChainTransaction", "Remove Runtime IK Chain"), false,
					[this] { SelectedKind = EVoxelAssetTreeKind::None; SelectedId.Invalidate(); });
			}), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
		Menu.AddMenuEntry(InItem.bLocked ? LOCTEXT("UnlockIK", "Unlock") : LOCTEXT("LockIK", "Lock"), FText(), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ToggleLock), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
		return Menu.MakeWidget();
	case EVoxelAssetTreeKind::Reference:
		if (InItem.bLocked)
		{
			return nullptr;
		}
		break;
	case EVoxelAssetTreeKind::Pose:
		Menu.AddMenuEntry(LOCTEXT("UpdatePoseFromCurrent", "Update to Current Pose"), FText(), FSlateIcon(),
			FUIAction(FExecuteAction::CreateSPLambda(this, [this, Id = InItem.Id] { CapturePose(Id); }), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
		if (FindClip())
		{
			Edit(EVoxelAssetEdit::ApplyPose, LOCTEXT("ApplyPose", "Apply Pose"));
		}
		break;
	default: return nullptr;
	}
	if (!InItem.bLocked)
	{
		Menu.AddMenuEntry(Generic.Delete, NAME_None, TAttribute<FText>(), TAttribute<FText>(), NoIcon);
	}
	if (InItem.Kind != EVoxelAssetTreeKind::Reference && InItem.Kind != EVoxelAssetTreeKind::Pose)
	{
		Menu.AddMenuEntry(InItem.bLocked ? LOCTEXT("UnlockItem", "Unlock") : LOCTEXT("LockItem", "Lock"), FText(),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ToggleLock), FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify)));
	}
	return Menu.MakeWidget();
}

void FVoxelAssetToolkit::ApplyPartVoxelMode(bool bInVariable, FGuid InPart)
{
	const FVoxelAssetPart* Part = FindPart();
	if (!Part || Part->Id != InPart || (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty()) == bInVariable)
	{
		return;
	}

	FVoxelAssetEdit Edit;
	Edit.Type = bInVariable ? EVoxelAssetEdit::PackPartCuboids : EVoxelAssetEdit::UnpackPartCuboids;
	Edit.Target = Part->Id;
	if (!ApplyEdits({Edit}, LOCTEXT("ChangePartVoxelMode", "Change Part Voxel Mode")))
	{
		Details->ForceRefresh();
	}
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildAutoBindBoneMenu()
{
	FMenuBuilder Menu(false, nullptr);
	Menu.AddMenuEntry(LOCTEXT("AutoBindSelectAll", "Select All"),
		IsPixelMode() ? LOCTEXT("AutoBindSelectAllHelp", "Allow every bone to influence the selected cells.") :
			LOCTEXT("AutoBindSelectAllPolygonHelp", "Allow every bone to influence this part's vertices."), FSlateIcon(),
		FUIAction(FExecuteAction::CreateSPLambda(this, [this] { Operation->Edit.InfluenceBones.Reset(); })));
	Menu.AddSeparator();
	TArray<const FAnimationAuthoringBone*> Bones;
	for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones) Bones.Add(&Bone);
	Bones.Sort([](const FAnimationAuthoringBone& Left, const FAnimationAuthoringBone& Right)
	{
		return Left.Name.LexicalLess(Right.Name);
	});
	for (const FAnimationAuthoringBone* Bone : Bones)
	{
		const FGuid Id = Bone->Id;
		Menu.AddMenuEntry(FText::FromName(Bone->Name), FText(), FSlateIcon(), FUIAction(
			FExecuteAction::CreateSPLambda(this, [this, Id]
			{
				TArray<FGuid>& Selected = Operation->Edit.InfluenceBones;
				if (Selected.IsEmpty())
				{
					for (const FAnimationAuthoringBone& Entry : Asset->Data.Bones) Selected.Add(Entry.Id);
				}
				if (Selected.Contains(Id)) Selected.Remove(Id);
				else Selected.Add(Id);
				if (Selected.Num() == Asset->Data.Bones.Num()) Selected.Reset();
			}),
			FCanExecuteAction::CreateSPLambda(this, [this, Id]
			{
				const TArray<FGuid>& Selected = Operation->Edit.InfluenceBones;
				return CanModify() && (Selected.IsEmpty() ? Asset->Data.Bones.Num() > 1 : Selected.Num() > 1 || !Selected.Contains(Id));
			}),
			FIsActionChecked::CreateSPLambda(this, [this, Id]
			{
				return Operation->Edit.InfluenceBones.IsEmpty() || Operation->Edit.InfluenceBones.Contains(Id);
			})), NAME_None, EUserInterfaceActionType::ToggleButton);
	}
	return SNew(SBox).MaxDesiredHeight(400.f)
	[
		SNew(SScrollBox) + SScrollBox::Slot()[Menu.MakeWidget()]
	];
}

bool FVoxelAssetToolkit::ReparentTreeItem(const TSharedPtr<FVoxelAssetTreeItem>& InSource, const TSharedPtr<FVoxelAssetTreeItem>& InTarget)
{
	if (!CanModify() || !InSource || !InTarget || InSource->bLocked || InTarget->bLocked ||
		(InSource->Kind != InTarget->Kind && InSource->Kind != InTarget->GroupKind) || InSource->Id == InTarget->Id)
	{
		return false;
	}
	FVoxelAssetEdit Edit;
	FString Error;
	if (InSource->Kind == EVoxelAssetTreeKind::Part)
	{
		const FVoxelAssetPart* Source = Asset->Data.Parts.FindByPredicate([&](const FVoxelAssetPart& Part) { return Part.Id == InSource->Id; });
		const FVoxelAssetPart* Parent = Asset->Data.Parts.FindByPredicate([&](const FVoxelAssetPart& Part) { return Part.Id == InTarget->Id; });
		if (!Source || (!Parent && InTarget->Kind != EVoxelAssetTreeKind::None) || Source->Parent == InTarget->Id) return false;
		for (const FVoxelAssetPart* Ancestor = Parent; Ancestor; )
		{
			if (Ancestor->Id == Source->Id) return false;
			const FGuid Next = Ancestor->Parent;
			Ancestor = Asset->Data.Parts.FindByPredicate([Next](const FVoxelAssetPart& Part) { return Part.Id == Next; });
		}
		TMap<FGuid, FTransform> Transforms;
		if (!FVoxelAssetMesh::PartTransforms(Asset->Data, Transforms, Error)) { Report(Error); return false; }
		Edit.Type = EVoxelAssetEdit::SetPart;
		Edit.Part = *Source;
		Edit.Part.Parent = InTarget->Id;
		Edit.Part.LocalTransform = Parent ? Transforms.FindChecked(Source->Id).GetRelativeTransform(Transforms.FindChecked(Parent->Id)) : Transforms.FindChecked(Source->Id);
	}
	else if (InSource->Kind == EVoxelAssetTreeKind::Bone)
	{
		if (!Asset->Data.Clips.IsEmpty())
		{
			Report(LOCTEXT("ReparentAnimatedBone", "Reparenting bones with existing animations is unavailable because it would change animation poses."));
			return false;
		}
		const int32 SourceIndex = Asset->Data.Bones.IndexOfByPredicate([&](const FAnimationAuthoringBone& Bone) { return Bone.Id == InSource->Id; });
		const int32 ParentIndex = Asset->Data.Bones.IndexOfByPredicate([&](const FAnimationAuthoringBone& Bone) { return Bone.Id == InTarget->Id; });
		if (SourceIndex == INDEX_NONE || (ParentIndex == INDEX_NONE && InTarget->Kind != EVoxelAssetTreeKind::None) || Asset->Data.Bones[SourceIndex].Parent == InTarget->Id) return false;
		for (FGuid ParentId = InTarget->Id; ParentId.IsValid(); )
		{
			if (ParentId == InSource->Id) return false;
			const FAnimationAuthoringBone* Parent = Asset->Data.Bones.FindByPredicate([ParentId](const FAnimationAuthoringBone& Bone) { return Bone.Id == ParentId; });
			ParentId = Parent ? Parent->Parent : FGuid();
		}
		TArray<FTransform> Local;
		TArray<FTransform> Component;
		if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, nullptr, 0.0, Local, Component, Error)) { Report(Error); return false; }
		Edit.Type = EVoxelAssetEdit::SetBone;
		Edit.Bone = Asset->Data.Bones[SourceIndex];
		Edit.Bone.Parent = InTarget->Id;
		Edit.Bone.LocalTransform = ParentIndex == INDEX_NONE ? Component[SourceIndex] : Component[SourceIndex].GetRelativeTransform(Component[ParentIndex]);
	}
	else return false;
	return ApplyEdits({Edit}, LOCTEXT("ReparentHierarchy", "Reparent hierarchy item"));
}

void FVoxelAssetToolkit::RebuildTree()
{
	auto ExpansionKey = [](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
	{
		return InItem->Kind == EVoxelAssetTreeKind::None
			? InItem->Label.ToString()
			: FString::Printf(TEXT("%d:%s"), static_cast<int32>(InItem->Kind), *InItem->Id.ToString(EGuidFormats::Digits));
	};
	if (Tree && bTreeExpansionInitialized && !bTreeWasSearching)
	{
		ExpandedTreeItems.Reset();
		TFunction<void(const TSharedPtr<FVoxelAssetTreeItem>&)> Capture = [this, &Capture, &ExpansionKey](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
		{
			if (Tree->IsItemExpanded(InItem))
			{
				ExpandedTreeItems.Add(ExpansionKey(InItem));
			}
			for (const TSharedPtr<FVoxelAssetTreeItem>& Child : InItem->Children)
			{
				Capture(Child);
			}
		};
		for (const TSharedPtr<FVoxelAssetTreeItem>& Root : Roots)
		{
			Capture(Root);
		}
	}
	Roots.Reset();
	PaletteOptions.Reset();
	auto Group = [this](const FText& InLabel)
	{
		TSharedPtr<FVoxelAssetTreeItem> Item = MakeShared<FVoxelAssetTreeItem>();
		Item->Label = InLabel;
		Roots.Add(Item);
		return Item;
	};
	auto Add = [this](const TSharedPtr<FVoxelAssetTreeItem>& InParent, EVoxelAssetTreeKind InKind, const FGuid& InId, FName InName, bool bInLocked)
	{
		TSharedPtr<FVoxelAssetTreeItem> Item = MakeShared<FVoxelAssetTreeItem>();
		Item->Kind = InKind;
		Item->Id = InId;
		Item->Label = FText::FromName(InName);
		Item->bLocked = bInLocked;
		if (Search.IsEmpty() || InName.ToString().Contains(Search))
		{
			InParent->Children.Add(Item);
		}
		return Item;
	};
	const TSharedPtr<FVoxelAssetTreeItem> Parts = Group(LOCTEXT("Parts", "Parts"));
	TMap<FGuid, TSharedPtr<FVoxelAssetTreeItem>> PartItems;
	for (const FVoxelAssetPart& Part : Asset->Data.Parts)
	{
		PartItems.Add(Part.Id, Add(Parts, EVoxelAssetTreeKind::Part, Part.Id, Part.Name, Part.bLocked));
	}
	if (Search.IsEmpty())
	{
		for (const FVoxelAssetPart& Part : Asset->Data.Parts)
		{
			if (const TSharedPtr<FVoxelAssetTreeItem>* Parent = PartItems.Find(Part.Parent))
			{
				Parts->Children.Remove(PartItems[Part.Id]);
				(*Parent)->Children.Add(PartItems[Part.Id]);
			}
		}
	}
	const TSharedPtr<FVoxelAssetTreeItem> Bones = Group(LOCTEXT("Bones", "Bones"));
	TMap<FGuid, TSharedPtr<FVoxelAssetTreeItem>> BoneItems;
	for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones)
	{
		BoneItems.Add(Bone.Id, Add(Bones, EVoxelAssetTreeKind::Bone, Bone.Id, Bone.Name, Bone.bLocked));
	}
	if (Search.IsEmpty())
	{
		for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones)
		{
			if (const TSharedPtr<FVoxelAssetTreeItem>* Parent = BoneItems.Find(Bone.Parent))
			{
				Bones->Children.Remove(BoneItems[Bone.Id]);
				(*Parent)->Children.Add(BoneItems[Bone.Id]);
			}
		}
	}
	const TSharedPtr<FVoxelAssetTreeItem> Clips = Group(LOCTEXT("Clips", "Animations"));
	const FVoxelAssetData& Displayed = GetDisplayedData();
	for (const FAnimationAuthoringClip& Clip : Displayed.Clips)
	{
		Add(Clips, EVoxelAssetTreeKind::Clip, Clip.Id, Clip.Name, Clip.bLocked);
	}
	const TSharedPtr<FVoxelAssetTreeItem> Palette = Group(LOCTEXT("Palette", "Palette"));
	for (const FVoxelAssetPalette& Entry : Asset->Data.Palette)
	{
		PaletteOptions.Add(Add(Palette, EVoxelAssetTreeKind::Palette, Entry.Id, Entry.Name, Entry.bLocked));
	}
	const TSharedPtr<FVoxelAssetTreeItem> Sockets = Group(LOCTEXT("Sockets", "Sockets"));
	for (const FVoxelAssetSocket& Socket : Asset->Data.Sockets)
	{
		Add(Sockets, EVoxelAssetTreeKind::Socket, Socket.Id, Socket.Name, Socket.bLocked);
	}
	const TSharedPtr<FVoxelAssetTreeItem> RuntimeIK = Group(LOCTEXT("RuntimeIK", "IKs"));
	for (const FVoxelAssetIKChain& Chain : Asset->Data.RuntimeIKChains)
	{
		Add(RuntimeIK, EVoxelAssetTreeKind::RuntimeIK, Chain.Id, Chain.Goal, Chain.bLocked);
	}
	const TSharedPtr<FVoxelAssetTreeItem> Collision = Group(LOCTEXT("Collision", "Collision"));
	for (const FVoxelAssetCollision& Shape : Asset->Data.Collision)
	{
		Add(Collision, EVoxelAssetTreeKind::Collision, Shape.Id, Shape.Name, Shape.bLocked);
	}
	const TSharedPtr<FVoxelAssetTreeItem> References = Group(LOCTEXT("References", "Images"));
	for (const FVoxelAssetReference& Reference : Asset->Data.References)
	{
		Add(References, EVoxelAssetTreeKind::Reference, Reference.Id, FName(*Reference.Texture.GetAssetName()), false);
	}
	const TSharedPtr<FVoxelAssetTreeItem> Poses = Group(LOCTEXT("Poses", "Poses"));
	for (const FVoxelAssetPose& Pose : Asset->Data.Poses)
	{
		Add(Poses, EVoxelAssetTreeKind::Pose, Pose.Id, Pose.Name, false);
	}
	Parts->GroupKind = EVoxelAssetTreeKind::Part;
	Bones->GroupKind = EVoxelAssetTreeKind::Bone;
	Palette->GroupKind = EVoxelAssetTreeKind::Palette;
	Poses->GroupKind = EVoxelAssetTreeKind::Pose;
	Clips->GroupKind = EVoxelAssetTreeKind::Clip;
	Sockets->GroupKind = EVoxelAssetTreeKind::Socket;
	RuntimeIK->GroupKind = EVoxelAssetTreeKind::RuntimeIK;
	Collision->GroupKind = EVoxelAssetTreeKind::Collision;
	References->GroupKind = EVoxelAssetTreeKind::Reference;
	if (HierarchyFilter != EVoxelAssetTreeKind::None)
	{
		const TSharedPtr<FVoxelAssetTreeItem> Filtered = HierarchyFilter == EVoxelAssetTreeKind::Part ? Parts :
			HierarchyFilter == EVoxelAssetTreeKind::Bone ? Bones : HierarchyFilter == EVoxelAssetTreeKind::Clip ? Clips :
			HierarchyFilter == EVoxelAssetTreeKind::Palette ? Palette : HierarchyFilter == EVoxelAssetTreeKind::Socket ? Sockets :
			HierarchyFilter == EVoxelAssetTreeKind::RuntimeIK ? RuntimeIK : HierarchyFilter == EVoxelAssetTreeKind::Collision ? Collision : HierarchyFilter == EVoxelAssetTreeKind::Reference ? References : Poses;
		Roots.RemoveAll([&Filtered](const TSharedPtr<FVoxelAssetTreeItem>& Item) { return Item != Filtered; });
	}
	if (SelectedKind == EVoxelAssetTreeKind::Part && PartItems.Contains(SelectedId))
	{
		SelectedPart = SelectedId;
	}
	if (SelectedKind == EVoxelAssetTreeKind::Bone && BoneItems.Contains(SelectedId))
	{
		SelectedBone = SelectedId;
	}
	if (SelectedKind == EVoxelAssetTreeKind::Clip && Displayed.Clips.ContainsByPredicate([this](const FAnimationAuthoringClip& InClip) { return InClip.Id == SelectedId; }))
	{
		SelectedClip = SelectedId;
	}
	if (SelectedKind == EVoxelAssetTreeKind::Palette && Asset->Data.Palette.ContainsByPredicate([this](const FVoxelAssetPalette& InPalette) { return InPalette.Id == SelectedId; }))
	{
		SelectedPalette = SelectedId;
	}
	if (!PartItems.Contains(SelectedPart))
	{
		SelectedPart = Asset->Data.Parts.IsEmpty() ? FGuid() : Asset->Data.Parts[0].Id;
		Selection.Reset();
	}
	if (!Asset->Data.Palette.ContainsByPredicate([this](const FVoxelAssetPalette& InPalette) { return InPalette.Id == SelectedPalette; }))
	{
		SelectedPalette = Asset->Data.Palette.IsEmpty() ? FGuid() : Asset->Data.Palette[0].Id;
	}
	if (!BoneItems.Contains(SelectedBone))
	{
		SelectedBone = Asset->Data.Bones.IsEmpty() ? FGuid() : Asset->Data.Bones[0].Id;
	}
	if (SelectedClip.IsValid() && !Displayed.Clips.ContainsByPredicate([this](const FAnimationAuthoringClip& InClip) { return InClip.Id == SelectedClip; }))
	{
		ClearAnimationPreview();
	}
	if (PalettePicker)
	{
		PalettePicker->RefreshOptions();
	}
	if (Tree)
	{
		Tree->RequestTreeRefresh();
		TFunction<void(const TSharedPtr<FVoxelAssetTreeItem>&)> Expand = [this, &Expand, &ExpansionKey](const TSharedPtr<FVoxelAssetTreeItem>& InItem)
		{
			const bool bExpand = !Search.IsEmpty() || ExpandedTreeItems.Contains(ExpansionKey(InItem)) ||
				(!bTreeExpansionInitialized && InItem->Kind == EVoxelAssetTreeKind::None);
			Tree->SetItemExpansion(InItem, bExpand);
			if (InItem->Kind == SelectedKind && InItem->Id == SelectedId)
			{
				Tree->SetSelection(InItem, ESelectInfo::Direct);
			}
			for (const TSharedPtr<FVoxelAssetTreeItem>& Child : InItem->Children)
			{
				Expand(Child);
			}
		};
		for (const TSharedPtr<FVoxelAssetTreeItem>& Root : Roots)
		{
			Expand(Root);
		}
		bTreeExpansionInitialized = true;
		bTreeWasSearching = !Search.IsEmpty();
	}
}

void FVoxelAssetToolkit::RememberSelection()
{
	PreferredSelection = Selection;
	PreferredSelectionPart = SelectedPart;
}

void FVoxelAssetToolkit::SelectItem(TSharedPtr<FVoxelAssetTreeItem> InItem, ESelectInfo::Type InSelectInfo)
{
	if (InSelectInfo == ESelectInfo::Direct)
	{
		return;
	}
	EndStroke(true);
	EndBoneWidget(true);
	SelectedKind = InItem ? InItem->Kind : EVoxelAssetTreeKind::None;
	AnimationKeyLayer.Invalidate();
	SelectedId = InItem ? InItem->Id : FGuid();
	if (SelectedKind != EVoxelAssetTreeKind::Clip && SelectedKind != EVoxelAssetTreeKind::Pose && !(InItem && InItem->GroupKind == EVoxelAssetTreeKind::Pose))
	{
		ClearAnimationPreview();
	}
	switch (SelectedKind)
	{
	case EVoxelAssetTreeKind::Part:
		SelectedPart = SelectedId;
		Selection.Reset();
		RememberSelection();
		PrepareOperation(EVoxelAssetEdit::SetPart);
		break;
	case EVoxelAssetTreeKind::Bone:
		SelectedBone = SelectedId;
		ViewportWidget->RefreshWeights();
		PrepareOperation(EVoxelAssetEdit::SetBone);
		UpdatePoseParameters();
		break;
	case EVoxelAssetTreeKind::Clip:
		bPlaying = false;
		SelectedClip = SelectedId;
		PrepareOperation(EVoxelAssetEdit::SetClip);
		SetFrame(0.0);
		if (const TSharedPtr<FTabManager> Manager = GetAssociatedTabManager())
		{
			Manager->TryInvokeTab(VoxelAssetToolkitTabs::Timeline);
		}
		break;
	case EVoxelAssetTreeKind::Palette:
		SelectedPalette = SelectedId;
		PrepareOperation(EVoxelAssetEdit::SetPalette);
		break;
	case EVoxelAssetTreeKind::Socket:
		PrepareOperation(EVoxelAssetEdit::SetSocket);
		break;
	case EVoxelAssetTreeKind::RuntimeIK:
		PrepareOperation(EVoxelAssetEdit::SetRuntimeIKChain);
		break;
	case EVoxelAssetTreeKind::Collision:
		PrepareOperation(EVoxelAssetEdit::SetCollision);
		break;
	case EVoxelAssetTreeKind::Reference:
		PrepareOperation(EVoxelAssetEdit::SetReference);
		break;
	case EVoxelAssetTreeKind::Pose:
		PrepareOperation(EVoxelAssetEdit::SetPose);
		break;
	default:
		PrepareOperation(EVoxelAssetEdit::None);
		break;
	}
	UpdateTimelineSummary();
	if (ViewportWidget)
	{
		if (bSoloSelectedPart && SelectedKind == EVoxelAssetTreeKind::Part)
		{
			ViewportWidget->SetData(GetDisplayedData(), Asset->GetRenderMode());
		}
		ViewportWidget->RequestRedraw();
	}
}

void FVoxelAssetToolkit::PrepareOperation(EVoxelAssetEdit InType)
{
	if (!FVoxelAssetEditing::SupportsEdit(Asset->GetRenderMode(), InType))
	{
		return;
	}
	if (Operation && Operation->Edit.Type == EVoxelAssetEdit::SetKey && InType != EVoxelAssetEdit::SetKey && ViewportWidget)
	{
		ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
	}
	FVoxelAssetEdit Edit;
	Edit.Type = InType;
	Edit.Target = SelectedPart;
	Edit.Secondary = SelectedPalette;
	Edit.Cuboid.Palette = SelectedPalette;
	Edit.Selection = Selection;
	if (InType == EVoxelAssetEdit::AutoBind && !IsPixelMode())
	{
		Edit.Count = 4;
	}
	Edit.Frame = FMath::RoundToInt(CurrentFrame);
	Edit.Key.Frame = Edit.Frame;
	Edit.Part.Id = FGuid::NewGuid();
	Edit.Part.Name = FName(*FString::Printf(TEXT("Part_%s"), *Edit.Part.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Palette.Id = FGuid::NewGuid();
	Edit.Palette.Name = FName(*FString::Printf(TEXT("Color_%s"), *Edit.Palette.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Bone.Id = FGuid::NewGuid();
	Edit.Bone.Name = FName(*FString::Printf(TEXT("Bone_%s"), *Edit.Bone.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Bone.Parent = SelectedBone;
	Edit.Clip.Id = FGuid::NewGuid();
	Edit.Clip.Name = FName(*FString::Printf(TEXT("Motion_%s"), *Edit.Clip.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Contact.Id = FGuid::NewGuid();
	Edit.Contact.Bone = SelectedBone;
	Edit.Contact.StartFrame = Edit.Frame;
	Edit.Marker.Id = FGuid::NewGuid();
	Edit.Marker.Name = TEXT("Footstep");
	Edit.Marker.Frame = Edit.Frame;
	Edit.Socket.Id = FGuid::NewGuid();
	Edit.Socket.Name = FName(*FString::Printf(TEXT("Socket_%s"), *Edit.Socket.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Socket.Part = SelectedPart;
	Edit.Collision.Id = FGuid::NewGuid();
	int32 CollisionIndex = 1;
	do
	{
		Edit.Collision.Name = FName(*FString::Printf(TEXT("Collision_%02d"), CollisionIndex++));
	}
	while (Asset->Data.Collision.ContainsByPredicate([&Edit](const FVoxelAssetCollision& Shape)
	{
		return Shape.Name == Edit.Collision.Name;
	}));
	Edit.Collision.Part = SelectedPart;
	Edit.Reference.Id = FGuid::NewGuid();
	Edit.Pose.Id = FGuid::NewGuid();
	Edit.Pose.Name = FName(*FString::Printf(TEXT("Pose_%s"), *Edit.Pose.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Paths = Asset->Data.Paths;
	Edit.Skeleton = Asset->Data.Skeleton;
	if (const FVoxelAssetPart* Part = FindPart())
	{
		Edit.Cuboid.SizeCm = FVector(Part->CellSizeCm);
		if (!Selection.IsEmpty()) Edit.Cuboid.MinimumCm = FVector(Selection[0]) * Part->CellSizeCm;
		if (InType == EVoxelAssetEdit::ReplaceCuboid && Selection.Num() == 1)
		{
			const FVector GridMin = FVector(Selection[0]) * Part->CellSizeCm;
			const FVector GridMax = GridMin + FVector(Part->CellSizeCm);
			const FVoxelAssetCuboid* SelectedVoxel = nullptr;
			for (const FVoxelAssetCuboid& Voxel : Part->Cuboids)
			{
				const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
				if (GridMin.X < End.X && GridMax.X > Voxel.MinimumCm.X && GridMin.Y < End.Y && GridMax.Y > Voxel.MinimumCm.Y && GridMin.Z < End.Z && GridMax.Z > Voxel.MinimumCm.Z)
				{
					if (SelectedVoxel) { SelectedVoxel = nullptr; break; }
					SelectedVoxel = &Voxel;
				}
			}
			if (!SelectedVoxel)
			{
				Report(LOCTEXT("SelectOneCuboid", "Select a grid cell intersecting exactly one variable-size voxel."));
				return;
			}
			Edit.Cuboid = *SelectedVoxel;
			Edit.OriginalCuboidMinimumCm = SelectedVoxel->MinimumCm;
		}
		else if (InType == EVoxelAssetEdit::ReplaceCuboid)
		{
			Report(LOCTEXT("SelectOneCuboidCell", "Select one grid cell to edit its variable-size voxel."));
			return;
		}
		if (InType == EVoxelAssetEdit::SetPart)
		{
			Edit.Part.Id = Part->Id;
			Edit.Part.Parent = Part->Parent;
			Edit.Part.Name = Part->Name;
			Edit.Part.LocalTransform = Part->LocalTransform;
			Edit.Part.PivotCm = Part->PivotCm;
			Edit.Part.CellSizeCm = Part->CellSizeCm;
			Edit.Part.bVisible = Part->bVisible;
			Edit.Part.bSeparateMesh = Part->bSeparateMesh;
			Edit.Part.bSmoothWeights = Part->bSmoothWeights;
			Edit.Part.bLocked = Part->bLocked;
			Edit.Part.bVariableSizeVoxels = Part->bVariableSizeVoxels;
		}
		else if (InType == EVoxelAssetEdit::ResamplePart)
		{
			Edit.Part.CellSizeCm = Part->CellSizeCm;
		}
		if (!Selection.IsEmpty())
		{
			Edit.Minimum = Selection[0];
			Edit.Maximum = Selection[0];
			for (const FIntVector& Cell : Selection)
			{
				Edit.Minimum.X = FMath::Min(Edit.Minimum.X, Cell.X);
				Edit.Minimum.Y = FMath::Min(Edit.Minimum.Y, Cell.Y);
				Edit.Minimum.Z = FMath::Min(Edit.Minimum.Z, Cell.Z);
				Edit.Maximum.X = FMath::Max(Edit.Maximum.X, Cell.X);
				Edit.Maximum.Y = FMath::Max(Edit.Maximum.Y, Cell.Y);
				Edit.Maximum.Z = FMath::Max(Edit.Maximum.Z, Cell.Z);
			}
		}
	}
	else if (InType == EVoxelAssetEdit::ReplaceCuboid)
	{
		Report(LOCTEXT("SelectCuboidPart", "Select the part containing the variable-size voxel first."));
		return;
	}
	if (const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; }))
	{
		if (InType == EVoxelAssetEdit::SetBone)
		{
			Edit.Bone = *Bone;
		}
		Edit.Key.LocalTransform = Bone->LocalTransform;
		FVoxelAssetWeight Weight;
		Weight.Bone = Bone->Id;
		Edit.Weights.Add(Weight);
	}
	if (const FAnimationAuthoringClip* Clip = Asset->Data.Clips.FindByPredicate([this](const FAnimationAuthoringClip& InClip)
	{
		return InClip.Id == SelectedClip;
	}))
	{
		if (InType == EVoxelAssetEdit::SetClip)
		{
			Edit.Clip.Id = Clip->Id;
			Edit.Clip.Name = Clip->Name;
			Edit.Clip.FrameRate = Clip->FrameRate;
			Edit.Clip.NumFrames = Clip->NumFrames;
			Edit.Clip.bLoop = Clip->bLoop;
			Edit.Clip.bRootMotion = Clip->bRootMotion;
			Edit.Clip.bIncludeInBuild = Clip->bIncludeInBuild;
			Edit.Clip.bLocked = Clip->bLocked;
			Edit.Clip.Layers = Clip->Layers;
			Edit.Clip.bUsePlaybackRange = Clip->bUsePlaybackRange;
			Edit.Clip.PlaybackStartFrame = Clip->PlaybackStartFrame;
			Edit.Clip.PlaybackEndFrame = Clip->PlaybackEndFrame;
			Edit.Clip.Contacts = Clip->Contacts;
			Edit.Clip.Markers = Clip->Markers;
		}
		Edit.Contact.EndFrame = Clip->NumFrames;
		if (InType == EVoxelAssetEdit::RetimeClip)
		{
			Edit.Count = Clip->NumFrames;
		}
	}
	if (const FVoxelAssetPalette* Palette = Asset->Data.Palette.FindByPredicate([this](const FVoxelAssetPalette& InPalette) { return InPalette.Id == SelectedPalette; }))
	{
		Edit.Palette = *Palette;
	}
	switch (InType)
	{
	case EVoxelAssetEdit::SetBone:
	case EVoxelAssetEdit::RemoveBone:
		Edit.Target = SelectedBone;
		break;
	case EVoxelAssetEdit::SetPalette:
	case EVoxelAssetEdit::RemovePalette:
		Edit.Target = SelectedPalette;
		break;
	case EVoxelAssetEdit::SetClip:
	case EVoxelAssetEdit::RemoveClip:
	case EVoxelAssetEdit::SetKey:
	case EVoxelAssetEdit::RemoveKey:
	case EVoxelAssetEdit::RetimeClip:
	case EVoxelAssetEdit::MoveKeys:
	case EVoxelAssetEdit::CopyKeys:
	case EVoxelAssetEdit::MirrorPose:
	case EVoxelAssetEdit::SetContact:
	case EVoxelAssetEdit::RemoveContact:
	case EVoxelAssetEdit::SetMarker:
	case EVoxelAssetEdit::RemoveMarker:
		Edit.Target = SelectedClip;
		Edit.Secondary = SelectedBone;
		break;
	case EVoxelAssetEdit::ApplyPose:
		Edit.Target = SelectedClip;
		Edit.Secondary = SelectedKind == EVoxelAssetTreeKind::Pose ? SelectedId : FGuid();
		break;
	case EVoxelAssetEdit::SetSocket:
	case EVoxelAssetEdit::RemoveSocket:
		if (SelectedKind == EVoxelAssetTreeKind::Socket)
		{
			if (const FVoxelAssetSocket* Value = Asset->Data.Sockets.FindByPredicate([this](const FVoxelAssetSocket& InValue) { return InValue.Id == SelectedId; }))
			{
				Edit.Socket = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	case EVoxelAssetEdit::SetCollision:
	case EVoxelAssetEdit::RemoveCollision:
		if (SelectedKind == EVoxelAssetTreeKind::Collision)
		{
			if (const FVoxelAssetCollision* Value = Asset->Data.Collision.FindByPredicate([this](const FVoxelAssetCollision& InValue) { return InValue.Id == SelectedId; }))
			{
				Edit.Collision = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	case EVoxelAssetEdit::SetReference:
	case EVoxelAssetEdit::RemoveReference:
		if (SelectedKind == EVoxelAssetTreeKind::Reference)
		{
			if (const FVoxelAssetReference* Value = Asset->Data.References.FindByPredicate([this](const FVoxelAssetReference& InValue) { return InValue.Id == SelectedId; }))
			{
				Edit.Reference = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	case EVoxelAssetEdit::SetPose:
	case EVoxelAssetEdit::RemovePose:
		if (SelectedKind == EVoxelAssetTreeKind::Pose)
		{
			if (const FVoxelAssetPose* Value = Asset->Data.Poses.FindByPredicate([this](const FVoxelAssetPose& InValue) { return InValue.Id == SelectedId; }))
			{
				Edit.Pose = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	case EVoxelAssetEdit::SetRuntimeIKChain:
		if (SelectedKind == EVoxelAssetTreeKind::RuntimeIK)
		{
			if (const FVoxelAssetIKChain* Value = Asset->Data.RuntimeIKChains.FindByPredicate([this](const FVoxelAssetIKChain& Entry) { return Entry.Id == SelectedId; }))
			{
				Edit.RuntimeIKChain = *Value;
				Edit.Target = Value->Id;
			}
		}
		break;
	default:
		break;
	}
	Operation->Edit = MoveTemp(Edit);
	OperationRevision = Asset->Revision;
	if (InType == EVoxelAssetEdit::SetKey)
	{
		UpdatePoseParameters();
	}
	Details->ForceRefresh();
	if (!bRefreshing)
	{
		UpdateTimelineSummary();
	}
}

bool FVoxelAssetToolkit::IsPartFieldVisible(FName InName) const
{
	const bool bCellSize = InName == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, CellSizeCm);
	if (!IsPixelMode() && (bCellSize || InName == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bSmoothWeights)))
	{
		return false;
	}
	if (Operation->Edit.Type == EVoxelAssetEdit::ResamplePart)
	{
		return bCellSize;
	}
	if (bCellSize)
	{
		const FVoxelAssetPart* Part = FindPart();
		return !Part || (!Part->bVariableSizeVoxels && Part->Cuboids.IsEmpty() && Part->Cells.IsEmpty());
	}
	return InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, PolygonSurface) &&
		InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Cells) && InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, Cuboids) &&
		InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bVisible) && InName != GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bLocked);
}

bool FVoxelAssetToolkit::IsOperationPropertyVisible(const FPropertyAndParent& InProperty) const
{
	auto IsHiddenCollection = [this](const FProperty& InField)
	{
		const FName Name = InField.GetFName();
		const UStruct* Owner = InField.GetOwnerStruct();
		return (Owner == FVoxelAssetPart::StaticStruct() && !IsPartFieldVisible(Name)) ||
			(Owner == FVoxelAssetReference::StaticStruct() && Name == GET_MEMBER_NAME_CHECKED(FVoxelAssetReference, bVisible)) ||
			(Name == TEXT("bLocked") && (Owner == FAnimationAuthoringBone::StaticStruct() || Owner == FAnimationAuthoringClip::StaticStruct() ||
				Owner == FVoxelAssetSocket::StaticStruct() || Owner == FVoxelAssetCollision::StaticStruct() || Owner == FVoxelAssetPalette::StaticStruct())) ||
			(Operation->Edit.Type == EVoxelAssetEdit::SetClip && InField.GetOwnerStruct() == FAnimationAuthoringClip::StaticStruct() &&
			InField.GetFName() == GET_MEMBER_NAME_CHECKED(FAnimationAuthoringClip, Tracks));
	};
	if (IsHiddenCollection(InProperty.Property))
	{
		return false;
	}
	const FProperty* Field = InProperty.Property.GetOwnerStruct() == FVoxelAssetEdit::StaticStruct() ? &InProperty.Property : nullptr;
	for (const FProperty* Parent : InProperty.ParentProperties)
	{
		if (IsHiddenCollection(*Parent))
		{
			return false;
		}
		if (Parent->GetOwnerStruct() == FVoxelAssetEdit::StaticStruct())
		{
			Field = Parent;
		}
	}
	if (!Field)
	{
		return true;
	}
	if (Field->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetEdit, Type)) return false;
	const FName Name = Field->GetFName();
	switch (Operation->Edit.Type)
	{
	case EVoxelAssetEdit::SetPart:
		return Name == TEXT("Part");
	case EVoxelAssetEdit::SetPartLock:
		return Name == TEXT("Target") || Name == TEXT("bValue");
	case EVoxelAssetEdit::PackPartCuboids:
		return Name == TEXT("Target");
	case EVoxelAssetEdit::AddCuboid:
	case EVoxelAssetEdit::EraseCuboidRegion:
	case EVoxelAssetEdit::PaintCuboidRegion:
	case EVoxelAssetEdit::BindCuboidRegion:
		return Name == TEXT("Target") || Name == TEXT("Cuboid");
	case EVoxelAssetEdit::ReplaceCuboid:
		return Name == TEXT("Target") || Name == TEXT("OriginalCuboidMinimumCm") || Name == TEXT("Cuboid");
	case EVoxelAssetEdit::FillBox:
	case EVoxelAssetEdit::DrawLine:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Minimum") || Name == TEXT("Maximum") || Name == TEXT("Weights") || (Operation->Edit.Type == EVoxelAssetEdit::DrawLine && Name == TEXT("Count"));
	case EVoxelAssetEdit::EraseBox:
		return Name == TEXT("Target") || Name == TEXT("Minimum") || Name == TEXT("Maximum");
	case EVoxelAssetEdit::PaintBox:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Minimum") || Name == TEXT("Maximum");
	case EVoxelAssetEdit::SetCells:
		return Name == TEXT("Target") || Name == TEXT("Cells");
	case EVoxelAssetEdit::EraseCells:
		return Name == TEXT("Target") || Name == TEXT("Selection");
	case EVoxelAssetEdit::FloodPaint:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Minimum");
	case EVoxelAssetEdit::ResamplePart:
		return Name == TEXT("Target") || Name == TEXT("bValue") || (Name == TEXT("Part") && (&InProperty.Property == Field || InProperty.Property.GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, CellSizeCm)));
	case EVoxelAssetEdit::TransformCells:
	case EVoxelAssetEdit::CopyCells:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Transform") || Name == TEXT("bValue") || (Operation->Edit.Type == EVoxelAssetEdit::CopyCells && Name == TEXT("Count"));
	case EVoxelAssetEdit::ExtrudeCells:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Minimum") || Name == TEXT("Count") || Name == TEXT("bValue");
	case EVoxelAssetEdit::MirrorCells:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Axis") || Name == TEXT("bValue");
	case EVoxelAssetEdit::SetPalette:
		return Name == TEXT("Palette");
	case EVoxelAssetEdit::SetBone:
		return Name == TEXT("Bone");
	case EVoxelAssetEdit::BindCells:
		return Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Weights");
	case EVoxelAssetEdit::AutoBind:
		return IsPixelMode() && (Name == TEXT("Target") || Name == TEXT("Selection") || Name == TEXT("Count"));
	case EVoxelAssetEdit::SetClip:
		return Name == TEXT("Clip");
	case EVoxelAssetEdit::SetKey:
		return Name == TEXT("Key");
	case EVoxelAssetEdit::RemoveKey:
		return false;
	case EVoxelAssetEdit::ApplyPose:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Frame");
	case EVoxelAssetEdit::RetimeClip:
		return Name == TEXT("Target") || Name == TEXT("Count");
	case EVoxelAssetEdit::MoveKeys:
	case EVoxelAssetEdit::CopyKeys:
		return Name == TEXT("Target") || Name == TEXT("Secondary") || Name == TEXT("Minimum") || Name == TEXT("Maximum") || Name == TEXT("Count");
	case EVoxelAssetEdit::MirrorPose:
		return Name == TEXT("Target") || Name == TEXT("BonePairs") || Name == TEXT("Frame");
	case EVoxelAssetEdit::SetContact:
		return Name == TEXT("Target") || Name == TEXT("Contact");
	case EVoxelAssetEdit::SetMarker:
		return Name == TEXT("Target") || Name == TEXT("Marker");
	case EVoxelAssetEdit::RemoveContact:
	case EVoxelAssetEdit::RemoveMarker:
		return Name == TEXT("Target") || Name == TEXT("Secondary");
	case EVoxelAssetEdit::SetSocket:
		return Name == TEXT("Socket");
	case EVoxelAssetEdit::SetCollision:
		return Name == TEXT("Collision");
	case EVoxelAssetEdit::SetReference:
		return Name == TEXT("Reference");
	case EVoxelAssetEdit::SetPose:
		return Name == TEXT("Pose");
	case EVoxelAssetEdit::SetPaths:
		return Name == TEXT("Paths");
	case EVoxelAssetEdit::SetSkeleton:
		return Name == TEXT("Skeleton");
	case EVoxelAssetEdit::SetRuntimeIKChain:
		return Name == TEXT("RuntimeIKChain");
	case EVoxelAssetEdit::RemovePart:
	case EVoxelAssetEdit::RemovePalette:
	case EVoxelAssetEdit::RemoveBone:
	case EVoxelAssetEdit::RemoveClip:
	case EVoxelAssetEdit::RemoveSocket:
	case EVoxelAssetEdit::RemoveCollision:
	case EVoxelAssetEdit::RemoveReference:
	case EVoxelAssetEdit::RemovePose:
		return Name == TEXT("Target");
	default:
		return false;
	}
}

void FVoxelAssetToolkit::FinishOperationParameters(const FPropertyChangedEvent& InEvent)
{
	if (InEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetEdit, Type))
	{
		PrepareOperation(Operation->Edit.Type);
		return;
	}
	const FProperty* Property = InEvent.Property;
	if (bRefreshing || OperationRevision != Asset->Revision || !Property ||
		Property->GetOwnerStruct() == FVoxelAssetPartVoxelDetails::StaticStruct() || !IsEditingDetailsProperty())
	{
		return;
	}

	if (Operation->Edit.Type == EVoxelAssetEdit::SetKey)
	{
		SetKey();
	}
	else
	{
		FVoxelAssetEdit Edit = Operation->Edit;
		// The details panel excludes geometry and base tracks. Keep their current values on commit.
		if (Edit.Type == EVoxelAssetEdit::SetPart)
		{
			const FVoxelAssetPart* Part = FindPart();
			if (!Part || Part->Id != Edit.Target)
			{
				return;
			}
			Edit.Part.Cells = Part->Cells;
			Edit.Part.Cuboids = Part->Cuboids;
			Edit.Part.PolygonSurface = Part->PolygonSurface;
		}
		else if (Edit.Type == EVoxelAssetEdit::SetClip)
		{
			const FAnimationAuthoringClip* Clip = FindClip();
			if (!Clip || Clip->Id != Edit.Target)
			{
				return;
			}
			Edit.Clip.Tracks = Clip->Tracks;
		}
		TOptional<FVoxelAssetPresentationEdit> Presentation;
		if (FVoxelAssetEditing::IsPresentationProperty(Edit.Type, *Property))
		{
			Presentation.Emplace(FVoxelAssetPresentationEdit{Edit.Type, Edit.Target, Property->GetFName()});
		}
		if (!ApplyEdits({Edit}, LOCTEXT("EditDetailProperty", "Edit Voxel Asset Property"), false,
			{}, Presentation))
		{
			PrepareOperation(Operation->Edit.Type);
		}
	}
}

bool FVoxelAssetToolkit::IsEditingDetailsProperty() const
{
	const FVoxelAssetEdit& Edit = Operation->Edit;
	switch (Edit.Type)
	{
	case EVoxelAssetEdit::SetPart:
	case EVoxelAssetEdit::SetBone:
	case EVoxelAssetEdit::SetClip:
	case EVoxelAssetEdit::SetPalette:
	case EVoxelAssetEdit::SetSocket:
	case EVoxelAssetEdit::SetCollision:
	case EVoxelAssetEdit::SetReference:
	case EVoxelAssetEdit::SetPose:
		return Edit.Target.IsValid();
	case EVoxelAssetEdit::SetKey:
	case EVoxelAssetEdit::SetPaths:
	case EVoxelAssetEdit::SetSkeleton:
		return true;
	case EVoxelAssetEdit::SetRuntimeIKChain:
		return SelectedKind == EVoxelAssetTreeKind::RuntimeIK;
	default:
		return false;
	}
}

FReply FVoxelAssetToolkit::ApplyOperation()
{
	switch (Operation->Edit.Type)
	{
	case EVoxelAssetEdit::SetKey: SetKey(); break;
	case EVoxelAssetEdit::RemoveKey: RemoveKey(); break;
	case EVoxelAssetEdit::SetPart:
	case EVoxelAssetEdit::SetClip:
		// These are committed by FinishOperationParameters.
		break;
	default: ApplyEdits({Operation->Edit}, LOCTEXT("ApplyTransaction", "Edit Voxel Asset")); break;
	}
	return FReply::Handled();
}

bool FVoxelAssetToolkit::ApplyEdits(const TArray<FVoxelAssetEdit>& InEdits, const FText& InLabel, bool bInAllowUnlock,
	TFunction<void()> InOnCommitted, TOptional<FVoxelAssetPresentationEdit> InPresentation)
{
	const bool bRefreshViewport = !InPresentation || InPresentation->Field == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bVisible);
	if (!CanModify())
	{
		Report(LOCTEXT("FinishCurrentOperation", "Finish the current stroke, background edit or candidate preview first."));
		return false;
	}
	if (InEdits.ContainsByPredicate([this](const FVoxelAssetEdit& Edit) { return !FVoxelAssetEditing::SupportsEdit(Asset->GetRenderMode(), Edit.Type); }))
	{
		Report(LOCTEXT("ModeEditMismatch", "This edit is unavailable in the asset's creation mode."));
		return false;
	}
	int64 SourceElementCount = 0;
	for (const FVoxelAssetPart& Part : Asset->Data.Parts)
	{
		SourceElementCount += int64(Part.Cells.Num()) + Part.Cuboids.Num() + Part.PolygonSurface.Vertices.Num();
	}
	const bool bLargeOperation = SourceElementCount >= 10000 || InEdits.ContainsByPredicate([](const FVoxelAssetEdit& InEdit)
	{
		const FVector Extent = FVector(InEdit.Maximum) - FVector(InEdit.Minimum) + FVector::OneVector;
		return InEdit.Type == EVoxelAssetEdit::AutoBind || InEdit.Type == EVoxelAssetEdit::ResamplePart || InEdit.Cells.Num() >= 10000 || Extent.X * Extent.Y * Extent.Z >= 10000.0;
	});
	if (bLargeOperation)
	{
		EditTask = MakeShared<FVoxelAssetEditTask, ESPMode::ThreadSafe>();
		EditTask->Revision = Asset->Revision;
		EditTask->Label = InLabel;
		EditTask->bRefreshViewport = bRefreshViewport;
		EditTask->Presentation = InPresentation;
		EditTask->OnCommitted = MoveTemp(InOnCommitted);
		const TSharedPtr<FVoxelAssetEditTask, ESPMode::ThreadSafe> Task = EditTask;
		FVoxelAssetData FrozenData = Asset->Data;
		TArray<FVoxelAssetEdit> FrozenEdits = InEdits;
		Task->Future = Async(EAsyncExecution::ThreadPool, [Task, FrozenData = MoveTemp(FrozenData), FrozenEdits = MoveTemp(FrozenEdits), bInAllowUnlock]() mutable
		{
			Task->bSuccess = FVoxelAssetEditing::Stage(FrozenData, FrozenEdits, Task->Candidate, Task->Error, bInAllowUnlock, &Task->bCancelled);
			Task->bDone.Store(true);
		});
		Report(LOCTEXT("BackgroundEditStarted", "Computing the edit in the background. Press Esc to cancel."));
		return true;
	}
	FVoxelAssetData Result;
	FString Error;
	if (!FVoxelAssetEditing::Stage(Asset->Data, InEdits, Result, Error, bInAllowUnlock))
	{
		Report(Error);
		return false;
	}
	bool bCommitted = false;
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		bCommitted = InPresentation
			? FVoxelAssetEditing::CommitStagedPresentation(*Asset, Asset->Revision, Result, *InPresentation, InLabel, Error)
			: FVoxelAssetEditing::Commit(*Asset, Asset->Revision, Result, InLabel, Error);
	}
	if (!bCommitted)
	{
		Report(Error);
		return false;
	}
	if (InOnCommitted)
	{
		InOnCommitted();
	}
	Refresh(bRefreshViewport);
	Report(InLabel.ToString());
	SaveRecovery();
	return true;
}

void FVoxelAssetToolkit::PollEdits()
{
	if (!EditTask || !EditTask->bDone.Load())
	{
		return;
	}
	const TSharedPtr<FVoxelAssetEditTask, ESPMode::ThreadSafe> Completed = EditTask;
	Completed->Future.Wait();
	EditTask.Reset();
	if (Completed->bCancelled.Load())
	{
		OperationRevision.Invalidate();
		Refresh(false);
		Report(LOCTEXT("BackgroundEditCancelled", "Edit cancelled. The source was not changed."));
		return;
	}
	if (!Completed->bSuccess)
	{
		OperationRevision.Invalidate();
		Refresh(false);
		Report(Completed->Error);
		return;
	}
	FString Error;
	bool bCommitted = false;
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		bCommitted = Completed->Presentation
			? FVoxelAssetEditing::CommitStagedPresentation(*Asset, Completed->Revision, Completed->Candidate, *Completed->Presentation, Completed->Label, Error)
			: FVoxelAssetEditing::Commit(*Asset, Completed->Revision, Completed->Candidate, Completed->Label, Error);
	}
	if (!bCommitted)
	{
		Report(Error);
		return;
	}
	if (Completed->OnCommitted)
	{
		Completed->OnCommitted();
	}
	Refresh(Completed->bRefreshViewport);
	Report(Completed->Label.ToString());
	SaveRecovery();
}

void FVoxelAssetToolkit::CancelEdits()
{
	if (EditTask)
	{
		EditTask->bCancelled.Store(true);
	}
}

bool FVoxelAssetToolkit::Tick(float InDeltaSeconds)
{
	PollEdits();
	PollRecovery();
	if (PolygonWeightStroke && bPolygonWeightPreviewPending && ViewportWidget)
	{
		const double Now = FPlatformTime::Seconds();
		if (Now - LastPolygonWeightPreviewAt >= (1.0 / 30.0))
		{
			bPolygonWeightPreviewPending = false;
			LastPolygonWeightPreviewAt = Now;
			ViewportWidget->PreviewPolygonWeights(PolygonWeightStroke->Part, PolygonWeightStroke->GetWeights(), PolygonWeightStroke->Bone);
		}
	}
	if (PolygonColorStroke && bPolygonColorPreviewPending && ViewportWidget && FPlatformTime::Seconds() - LastPolygonColorPreviewAt >= (1.0 / 30.0))
	{
		bPolygonColorPreviewPending = false;
		LastPolygonColorPreviewAt = FPlatformTime::Seconds();
		ViewportWidget->PreviewPolygonColors(PolygonColorStroke->Part, PolygonColorStroke->GetColors());
	}
	return true;
}

void FVoxelAssetToolkit::CreatePart()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetPart;
	Edit.Part.Id = FGuid::NewGuid();
	Edit.Part.Name = FName(*FString::Printf(TEXT("Part_%s"), *Edit.Part.Id.ToString(EGuidFormats::Digits).Left(8)));
	ApplyEdits({Edit}, LOCTEXT("CreatePart", "Create Part"), false, [this, Id = Edit.Part.Id]()
	{
		SelectedPart = Id;
		SelectedKind = EVoxelAssetTreeKind::Part;
		SelectedId = SelectedPart;
		Selection.Reset();
		RememberSelection();
		PrepareOperation(EVoxelAssetEdit::SetPart);
	});
}

void FVoxelAssetToolkit::CreateBone()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetBone;
	Edit.Bone.Id = FGuid::NewGuid();
	Edit.Bone.Parent = SelectedBone;
	Edit.Bone.Name = Asset->Data.Bones.IsEmpty() ? FName(TEXT("root")) : FName(*FString::Printf(TEXT("bone_%s"), *Edit.Bone.Id.ToString(EGuidFormats::Digits).Left(8)));
	Edit.Bone.LocalTransform.SetTranslation(Asset->Data.Bones.IsEmpty() ? FVector::ZeroVector : FVector(0.0, 0.0, 10.0));
	ApplyEdits({Edit}, LOCTEXT("CreateBone", "Create Bone"), false, [this, Id = Edit.Bone.Id]()
	{
		SelectedBone = Id;
		SelectedKind = EVoxelAssetTreeKind::Bone;
		SelectedId = SelectedBone;
		PrepareOperation(EVoxelAssetEdit::SetBone);
	});
}

void FVoxelAssetToolkit::CreateClip()
{
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetClip;
	Edit.Clip.Id = FGuid::NewGuid();
	Edit.Clip.Name = FName(*FString::Printf(TEXT("Motion_%s"), *Edit.Clip.Id.ToString(EGuidFormats::Digits).Left(8)));
	for (const FAnimationAuthoringBone& Bone : Asset->Data.Bones)
	{
		FAnimationAuthoringTrack Track;
		Track.Bone = Bone.Id;
		FAnimationAuthoringKey Start;
		Start.LocalTransform = Bone.LocalTransform;
		Track.Keys.Add(Start);
		FAnimationAuthoringKey End = Start;
		End.Frame = Edit.Clip.NumFrames;
		Track.Keys.Add(End);
		Edit.Clip.Tracks.Add(Track);
	}
	ApplyEdits({Edit}, LOCTEXT("CreateClip", "Create Animation"), false, [this, Id = Edit.Clip.Id]()
	{
		SelectedClip = Id;
		SelectedKind = EVoxelAssetTreeKind::Clip;
		SelectedId = SelectedClip;
		PrepareOperation(EVoxelAssetEdit::SetClip);
		SetFrame(0.0);
		if (const TSharedPtr<FTabManager> Manager = GetAssociatedTabManager())
		{
			Manager->TryInvokeTab(VoxelAssetToolkitTabs::Timeline);
		}
	});
}

void FVoxelAssetToolkit::DeleteSelection()
{
	FVoxelAssetEdit Edit;
	Edit.Target = SelectedId;
	switch (SelectedKind)
	{
	case EVoxelAssetTreeKind::Part:
		Edit.Target = SelectedPart;
		if (!Selection.IsEmpty())
		{
			const FVoxelAssetPart* Part = FindPart();
			if (Part && (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty()))
			{
				if (Selection.Num() > FVoxelAssetLimits().MaxOperations)
				{
					Report(LOCTEXT("DeleteCuboidSelectionBudget", "The selection exceeds the voxel region operation limit."));
					return;
				}
				TArray<FVoxelAssetEdit> Regions;
				for (const FIntVector& Position : Selection)
				{
					FVoxelAssetEdit& Region = Regions.AddDefaulted_GetRef();
					Region.Type = EVoxelAssetEdit::EraseCuboidRegion;
					Region.Target = SelectedPart;
					Region.Cuboid.MinimumCm = FVector(Position) * Part->CellSizeCm;
					Region.Cuboid.SizeCm = FVector(Part->CellSizeCm);
				}
				ApplyEdits(Regions, LOCTEXT("DeleteCuboidSelection", "Delete Voxel Selection"));
				return;
			}
		}
		Edit.Type = Selection.IsEmpty() ? EVoxelAssetEdit::RemovePart : EVoxelAssetEdit::EraseCells;
		Edit.Selection = Selection;
		break;
	case EVoxelAssetTreeKind::Bone:
		Edit.Type = EVoxelAssetEdit::RemoveBone;
		break;
	case EVoxelAssetTreeKind::Clip:
		Edit.Type = EVoxelAssetEdit::RemoveClip;
		break;
	case EVoxelAssetTreeKind::Palette:
		Edit.Type = EVoxelAssetEdit::RemovePalette;
		break;
	case EVoxelAssetTreeKind::Socket:
		Edit.Type = EVoxelAssetEdit::RemoveSocket;
		break;
	case EVoxelAssetTreeKind::Collision:
		Edit.Type = EVoxelAssetEdit::RemoveCollision;
		break;
	case EVoxelAssetTreeKind::Reference:
		Edit.Type = EVoxelAssetEdit::RemoveReference;
		break;
	case EVoxelAssetTreeKind::Pose:
		Edit.Type = EVoxelAssetEdit::RemovePose;
		break;
	default:
		Report(LOCTEXT("ChooseDeletion", "Select an item to delete."));
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("RemoveContent", "Delete Selection"));
}

bool FVoxelAssetToolkit::CanCopyPartSelection() const
{
	const FVoxelAssetPart* Part = SelectedKind == EVoxelAssetTreeKind::Part && SelectedId == SelectedPart ? FindPart() : nullptr;
	return IsPixelMode() && Part && !Part->bVariableSizeVoxels && Part->Cuboids.IsEmpty();
}

bool FVoxelAssetToolkit::CanPastePartSelection() const
{
	return CanCopyPartSelection() && CanEditPart();
}

bool FVoxelAssetToolkit::CanDuplicateSelection() const
{
	if (!CanModify())
	{
		return false;
	}
	if (SelectedKind == EVoxelAssetTreeKind::Clip)
	{
		return SelectedId == SelectedClip && FindClip();
	}
	const FVoxelAssetPart* Part = SelectedKind == EVoxelAssetTreeKind::Part && SelectedId == SelectedPart ? FindPart() : nullptr;
	return Part && (Selection.IsEmpty() || CanCopyPartSelection());
}

void FVoxelAssetToolkit::DuplicateSelection()
{
	if (!CanDuplicateSelection())
	{
		return;
	}
	FVoxelAssetEdit Edit;
	if (SelectedKind == EVoxelAssetTreeKind::Clip && FindClip())
	{
		Edit.Type = EVoxelAssetEdit::SetClip;
		Edit.Clip = *FindClip();
		Edit.Clip.Id = FGuid::NewGuid();
		Edit.Clip.Name = FName(*(Edit.Clip.Name.ToString() + TEXT("_") + Edit.Clip.Id.ToString(EGuidFormats::Digits).Left(8)));
		Edit.Clip.bLocked = false;
		for (FAnimationAuthoringContact& Contact : Edit.Clip.Contacts)
		{
			Contact.Id = FGuid::NewGuid();
		}
		for (FAnimationAuthoringMarker& Marker : Edit.Clip.Markers)
		{
			Marker.Id = FGuid::NewGuid();
		}
	}
	else if (const FVoxelAssetPart* Part = FindPart())
	{
		if (!Selection.IsEmpty() && !Part->Cuboids.IsEmpty())
		{
			Report(LOCTEXT("DuplicateCuboidSelectionUnsupported", "Duplicating a voxel grid selection is not available for variable-size voxels yet."));
			return;
		}
		Edit.Type = EVoxelAssetEdit::SetPart;
		Edit.Part = *Part;
		Edit.Part.Id = FGuid::NewGuid();
		Edit.Part.Name = FName(*(Part->Name.ToString() + TEXT("_") + Edit.Part.Id.ToString(EGuidFormats::Digits).Left(8)));
		Edit.Part.bLocked = false;
		if (!Selection.IsEmpty())
		{
			TSet<FIntVector> Selected;
			for (const FIntVector& Position : Selection)
			{
				Selected.Add(Position);
			}
			Edit.Part.Cells.RemoveAll([&Selected](const FVoxelAssetCell& InCell) { return !Selected.Contains(InCell.Position); });
		}
	}
	else
	{
		Report(LOCTEXT("DuplicateSupportedTypes", "Duplicate supports parts, cells and animations. Use Details to create other items."));
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("Duplicate", "Duplicate"));
}

void FVoxelAssetToolkit::CopySelection()
{
	if (!CanCopyPartSelection())
	{
		return;
	}
	const FVoxelAssetPart* Part = FindPart();
	if (!Part)
	{
		Report(LOCTEXT("ChoosePartOrCells", "Select a part or cells first."));
		return;
	}
	if (!Part->Cuboids.IsEmpty())
	{
		Report(LOCTEXT("CopyCuboidsUnsupported", "Copying variable-size voxel selections is not available yet."));
		return;
	}
	FVoxelAssetEdit Copy;
	Copy.Type = EVoxelAssetEdit::SetCells;
	TSet<FIntVector> Selected;
	for (const FIntVector& Position : Selection)
	{
		Selected.Add(Position);
	}
	for (const FVoxelAssetCell& Cell : Part->Cells)
	{
		if (Selected.IsEmpty() || Selected.Contains(Cell.Position))
		{
			Copy.Cells.Add(Cell);
		}
	}
	FString Json;
	if (FJsonObjectConverter::UStructToJsonObjectString(Copy, Json))
	{
		FPlatformApplicationMisc::ClipboardCopy(*Json);
		FString RoundTrip;
		FPlatformApplicationMisc::ClipboardPaste(RoundTrip);
		Report(RoundTrip == Json ? LOCTEXT("CellsCopied", "Cells copied. Pasting between sources requires compatible palette and bone references.") : LOCTEXT("ClipboardUnavailable", "The system clipboard is unavailable. The source was not changed."));
	}
}

void FVoxelAssetToolkit::PasteSelection()
{
	if (!CanPastePartSelection())
	{
		return;
	}
	FString Json;
	FPlatformApplicationMisc::ClipboardPaste(Json);
	FVoxelAssetEdit Paste;
	if (Json.IsEmpty() || Json.Len() > 8 * 1024 * 1024 || !FJsonObjectConverter::JsonObjectStringToUStruct(Json, &Paste, 0, 0) || Paste.Type != EVoxelAssetEdit::SetCells)
	{
		Report(LOCTEXT("InvalidClipboard", "The clipboard does not contain valid voxel cells."));
		return;
	}
	Paste.Target = SelectedPart;
	ApplyEdits({Paste}, LOCTEXT("PasteCells", "Paste Cells"));
}

void FVoxelAssetToolkit::ToggleLock()
{
	FVoxelAssetEdit Edit;
	switch (SelectedKind)
	{
	case EVoxelAssetTreeKind::Part:
		if (const FVoxelAssetPart* Part = FindPart())
		{
			Edit.Type = EVoxelAssetEdit::SetPartLock;
			Edit.Target = Part->Id;
			Edit.bValue = !Part->bLocked;
		}
		break;
	case EVoxelAssetTreeKind::Bone:
		PrepareOperation(EVoxelAssetEdit::SetBone);
		Edit = Operation->Edit;
		Edit.Bone.bLocked = !Edit.Bone.bLocked;
		break;
	case EVoxelAssetTreeKind::Clip:
		PrepareOperation(EVoxelAssetEdit::SetClip);
		Edit = Operation->Edit;
		Edit.Clip.bLocked = !Edit.Clip.bLocked;
		break;
	case EVoxelAssetTreeKind::Palette:
		PrepareOperation(EVoxelAssetEdit::SetPalette);
		Edit = Operation->Edit;
		Edit.Palette.bLocked = !Edit.Palette.bLocked;
		break;
	case EVoxelAssetTreeKind::Socket:
		PrepareOperation(EVoxelAssetEdit::SetSocket);
		Edit = Operation->Edit;
		Edit.Socket.bLocked = !Edit.Socket.bLocked;
		break;
	case EVoxelAssetTreeKind::Collision:
		PrepareOperation(EVoxelAssetEdit::SetCollision);
		Edit = Operation->Edit;
		Edit.Collision.bLocked = !Edit.Collision.bLocked;
		break;
	case EVoxelAssetTreeKind::RuntimeIK:
	{
		Edit.Type = EVoxelAssetEdit::SetRuntimeIKChain;
		const FVoxelAssetIKChain* Chain = Asset->Data.RuntimeIKChains.FindByPredicate([this](const FVoxelAssetIKChain& Entry) { return Entry.Id == SelectedId; });
		if (!Chain) return;
		Edit.RuntimeIKChain = *Chain;
		Edit.RuntimeIKChain.bLocked = !Chain->bLocked;
		ApplyEdits({Edit}, LOCTEXT("ToggleIKLock", "Toggle IK Lock"), true);
		return;
	}
	default:
		Report(LOCTEXT("NoLockField", "The selected item has no lock state."));
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("ToggleLock", "Toggle Lock"), true, {},
		FVoxelAssetPresentationEdit{Edit.Type, Edit.Target, GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, bLocked)});
}

void FVoxelAssetToolkit::SelectConnected()
{
	const FVoxelAssetPart* Part = FindPart();
	if (!Part || Selection.IsEmpty())
	{
		Report(LOCTEXT("ChooseConnectedSeed", "Select a cell in the viewport first."));
		return;
	}
	FString Error;
	TArray<FIntVector> Connected;
	if (FVoxelAssetEditing::SelectConnected(*Part, Selection[0], Connected, Error))
	{
		Selection = MoveTemp(Connected);
		RememberSelection();
		Operation->Edit.Selection = Selection;
		Details->ForceRefresh();
		ViewportWidget->RequestRedraw();
	}
	else
	{
		Report(Error);
	}
}

bool FVoxelAssetToolkit::CanEditAnimationTrack() const
{
	const FAnimationAuthoringClip* Clip = FindClip();
	if (!CanModify() || bPlaying || !Clip || Clip->bLocked || !Asset->Data.Bones.ContainsByPredicate(
		[this](const FAnimationAuthoringBone& Bone) { return Bone.Id == SelectedBone && !Bone.bLocked; }))
	{
		return false;
	}
	return !AnimationKeyLayer.IsValid() || Clip->Layers.ContainsByPredicate([this](const FAnimationAuthoringLayer& Layer)
	{
		return Layer.Id == AnimationKeyLayer && !Layer.bLocked && (Layer.BoneMask.IsEmpty() || Layer.BoneMask.Contains(SelectedBone));
	});
}

bool FVoxelAssetToolkit::CanSetAnimationKey() const
{
	return CanEditAnimationTrack() && !AnimationKeyLayer.IsValid() && FindClip()->Layers.IsEmpty() && FindClip()->Contacts.IsEmpty();
}

bool FVoxelAssetToolkit::CanRemoveAnimationKey() const
{
	if (!CanEditAnimationTrack())
	{
		return false;
	}
	const FAnimationAuthoringClip* Clip = FindClip();
	const TArray<FAnimationAuthoringTrack>* Tracks = &Clip->Tracks;
	if (AnimationKeyLayer.IsValid())
	{
		const FAnimationAuthoringLayer* Layer = Clip->Layers.FindByPredicate(
			[this](const FAnimationAuthoringLayer& Item) { return Item.Id == AnimationKeyLayer; });
		if (!Layer || Layer->bLocked)
		{
			return false;
		}
		Tracks = &Layer->Tracks;
	}
	const FAnimationAuthoringTrack* Track = Tracks->FindByPredicate(
		[this](const FAnimationAuthoringTrack& Item) { return Item.Bone == SelectedBone; });
	const int32 Frame = FMath::RoundToInt(CurrentFrame);
	return Track && Track->Keys.ContainsByPredicate([Frame](const FAnimationAuthoringKey& Key) { return Key.Frame == Frame; });
}

void FVoxelAssetToolkit::SetKey()
{
	if (!CanSetAnimationKey())
	{
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetKey;
	Edit.Target = SelectedClip;
	Edit.Secondary = SelectedBone;
	Edit.Key = Operation->Edit.Key;
	Edit.Key.Frame = FMath::RoundToInt(CurrentFrame);
	ApplyEdits({Edit}, LOCTEXT("SetKey", "Set Animation Key"));
}

void FVoxelAssetToolkit::RemoveKey()
{
	if (!CanRemoveAnimationKey())
	{
		return;
	}
	FVoxelAssetEdit Edit;
	if (AnimationKeyLayer.IsValid())
	{
		Edit.Type = EVoxelAssetEdit::SetClip;
		Edit.Clip = *FindClip();
		FString Error;
		if (FAnimationAuthoring::RemoveLayerKey(Edit.Clip, AnimationKeyLayer, SelectedBone, FMath::RoundToInt(CurrentFrame), Error))
		{
			ApplyEdits({Edit}, LOCTEXT("RemoveLayerKey", "Delete Animation Layer Key"));
		}
		else
		{
			Report(Error);
		}
		return;
	}
	Edit.Type = EVoxelAssetEdit::RemoveKey;
	Edit.Target = SelectedClip;
	Edit.Secondary = SelectedBone;
	Edit.Frame = FMath::RoundToInt(CurrentFrame);
	ApplyEdits({Edit}, LOCTEXT("RemoveKey", "Delete Animation Key"));
}

void FVoxelAssetToolkit::MoveKeys(bool bInCopy)
{
	if (!CanEditAnimationTrack())
	{
		return;
	}
	const FText Label = bInCopy ? LOCTEXT("CopyKeysTransaction", "Copy Keys") : LOCTEXT("MoveKeysTransaction", "Move Keys");
	FVoxelAssetEdit Edit;
	if (AnimationKeyLayer.IsValid())
	{
		Edit.Type = EVoxelAssetEdit::SetClip;
		Edit.Clip = *FindClip();
		FString Error;
		if (!FAnimationAuthoring::MoveKeys(Edit.Clip, SelectedBone, KeyFirst, KeyLast, KeyOffset, bInCopy, Error, AnimationKeyLayer))
		{
			Report(Error);
			return;
		}
	}
	else
	{
		Edit.Type = bInCopy ? EVoxelAssetEdit::CopyKeys : EVoxelAssetEdit::MoveKeys;
		Edit.Target = SelectedClip;
		Edit.Secondary = SelectedBone;
		Edit.Minimum.X = KeyFirst;
		Edit.Maximum.X = KeyLast;
		Edit.Count = KeyOffset;
	}
	ApplyEdits({Edit}, Label);
}

void FVoxelAssetToolkit::SavePose()
{
	CapturePose(FGuid());
}

void FVoxelAssetToolkit::CapturePose(const FGuid& InPose)
{
	if (!CanModify())
	{
		return;
	}
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	FString Error;
	if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, FindClip(), CurrentFrame, Local, Component, Error))
	{
		Report(Error);
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetPose;
	if (InPose.IsValid())
	{
		const FVoxelAssetPose* Existing = Asset->Data.Poses.FindByPredicate([InPose](const FVoxelAssetPose& Pose) { return Pose.Id == InPose; });
		if (!Existing) return;
		Edit.Pose = *Existing;
		Edit.Pose.Tracks.Reset();
	}
	else
	{
		Edit.Pose.Id = FGuid::NewGuid();
		Edit.Pose.Name = FName(*FString::Printf(TEXT("Pose_%s"), *Edit.Pose.Id.ToString(EGuidFormats::Digits).Left(8)));
	}
	for (int32 BoneIndex = 0; BoneIndex < Asset->Data.Bones.Num(); ++BoneIndex)
	{
		FAnimationAuthoringTrack Track;
		Track.Bone = Asset->Data.Bones[BoneIndex].Id;
		FAnimationAuthoringKey Key;
		Key.LocalTransform = Local[BoneIndex];
		Track.Keys.Add(Key);
		Edit.Pose.Tracks.Add(Track);
	}
	ApplyEdits({Edit}, InPose.IsValid() ? LOCTEXT("UpdatePoseTransaction", "Update Pose") : LOCTEXT("NewPoseTransaction", "New Pose"));
}

void FVoxelAssetToolkit::ClearAnimationPreview()
{
	if (!SelectedClip.IsValid() && !bAnimationPreview)
	{
		return;
	}
	SelectedClip.Invalidate();
	AnimationKeyLayer.Invalidate();
	bPlaying = false;
	bAnimationPreview = false;
	CurrentFrame = 0.0;
	if (ViewportWidget)
	{
		ViewportWidget->SetPose(FGuid(), 0.0);
	}
}

void FVoxelAssetToolkit::SetFrame(double InFrame)
{
	bAnimationPreview = true;
	const FAnimationAuthoringClip* Clip = FindClip();
	CurrentFrame = Clip ? FMath::Clamp(InFrame, 0.0, static_cast<double>(Clip->NumFrames)) : 0.0;
	if (ViewportWidget)
	{
		ViewportWidget->SetPose(SelectedClip, CurrentFrame);
	}
	if (!bPlaying)
	{
		UpdatePoseParameters();
	}
}

void FVoxelAssetToolkit::AdvancePreview(float InDeltaSeconds)
{
	PollEdits();
	const FAnimationAuthoringClip* Clip = FindClip();
	if (!bPlaying || !Clip)
	{
		return;
	}
	const double EndFrame = Clip->bUsePlaybackRange ? Clip->PlaybackEndFrame : Clip->NumFrames;
	const double RequestedFrame = CurrentFrame + static_cast<double>(InDeltaSeconds) * Clip->FrameRate * PlaybackRate;
	const double NextFrame = FAnimationAuthoring::MapPlaybackFrame(*Clip, RequestedFrame);
	if (!Clip->bLoop && RequestedFrame >= EndFrame)
	{
		bPlaying = false;
	}
	SetFrame(NextFrame);
}

void FVoxelAssetToolkit::TogglePlayback()
{
	if (FindClip() && !bStroke && !bBoneWidget)
	{
		bPlaying = !bPlaying;
		const FAnimationAuthoringClip* Clip = FindClip();
		if (bPlaying && Clip)
		{
			const double StartFrame = Clip->bUsePlaybackRange ? Clip->PlaybackStartFrame : 0;
			const double EndFrame = Clip->bUsePlaybackRange ? Clip->PlaybackEndFrame : Clip->NumFrames;
			if (CurrentFrame < StartFrame || CurrentFrame >= EndFrame)
			{
				SetFrame(StartFrame);
			}
		}
		if (!bPlaying)
		{
			UpdatePoseParameters();
		}
	}
}

void FVoxelAssetToolkit::UpdatePoseParameters()
{
	if (!Operation || !SelectedBone.IsValid() || Candidate.IsSet())
	{
		return;
	}
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	FString Error;
	const int32 BoneIndex = Asset->Data.Bones.IndexOfByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
	if (BoneIndex != INDEX_NONE && FAnimationAuthoring::Evaluate(Asset->Data.Bones, FindClip(), CurrentFrame, Local, Component, Error))
	{
		Operation->Edit.Key.Frame = FMath::RoundToInt(CurrentFrame);
		Operation->Edit.Key.LocalTransform = Local[BoneIndex];
		Operation->Edit.Frame = Operation->Edit.Key.Frame;
		Details->ForceRefresh();
	}
}

void FVoxelAssetToolkit::UpdateTimelineSummary()
{
	const FAnimationAuthoringClip* Clip = FindClip();
	if (!Clip)
	{
		TimelineSummary = LOCTEXT("CreateAnimationHelp", "Create a skeleton and animation, then select a bone. Edit its pose and set a key to save it.");
		return;
	}
	FString Keys;
	int32 KeyCount = 0;
	if (const FAnimationAuthoringTrack* Track = Clip->Tracks.FindByPredicate([this](const FAnimationAuthoringTrack& InTrack)
	{
		return InTrack.Bone == SelectedBone;
	}))
	{
		KeyCount = Track->Keys.Num();
		for (int32 KeyIndex = 0; KeyIndex < FMath::Min(KeyCount, 128); ++KeyIndex)
		{
			Keys += FString::Printf(TEXT("%d "), Track->Keys[KeyIndex].Frame);
		}
		if (KeyCount > 128)
		{
			Keys += TEXT("…");
		}
	}
	FNumberFormattingOptions Seconds;
	Seconds.MinimumFractionalDigits = 2;
	Seconds.MaximumFractionalDigits = 2;
	TimelineSummary = FText::Format(LOCTEXT("TimelineSummary", "{0} fps · frames 0–{1} · {2} s · {3} | {4} bone keys (up to 128 shown): {5}"),
		FText::AsNumber(Clip->FrameRate), FText::AsNumber(Clip->NumFrames), FText::AsNumber(double(Clip->NumFrames) / Clip->FrameRate, &Seconds),
		Clip->bRootMotion ? LOCTEXT("RootMotion", "Root Motion") : LOCTEXT("InPlaceMotion", "In Place"), FText::AsNumber(KeyCount), FText::FromString(Keys));
}

void FVoxelAssetToolkit::Validate()
{
	FString Error;
	const bool bValid = FVoxelAssetEditing::ValidateForMode(Asset->Data, Asset->GetRenderMode(), Error) && FVoxelAssetEditing::ValidateManagedPaths(*Asset, Error);
	Report(bValid ? LOCTEXT("SourceValidated", "Source validation passed.") : FText::FromString(Error));
}

void FVoxelAssetToolkit::Build()
{
	if (!CanModify())
	{
		return;
	}
	FString PathError;
	if (!FVoxelAssetEditing::ValidateManagedPaths(*Asset, PathError) || !FVoxelAssetEditing::ValidateUniqueIdentity(*Asset, PathError))
	{
		Report(FText::FromString(PathError));
		return;
	}
	if (!FVoxelAssetBuildFileBackup::CheckNoPending(*Asset, PathError))
	{
		Report(FText::FromString(PathError));
		return;
	}
	// The product transaction saves its source manifest with the updated
	// packages. Save pending source edits first so rollback has an unambiguous
	// on-disk starting point.
	if (Asset->GetOutermost()->IsDirty())
	{
		SaveAsset_Execute();
		if (Asset->GetOutermost()->IsDirty())
		{
			Report(LOCTEXT("BuildSourceSaveRequired", "The source could not be saved; build was not started."));
			return;
		}
	}
	TGuardValue<bool> Guard(bBuilding, true);
	const FGuid Revision = Asset->Revision;
	const FString Hash = FVoxelAssetBaker::SourceFingerprint(*Asset);
	FScopedSlowTask Progress(1.0f, LOCTEXT("BuildProgress", "Building Voxel Assets"));
	Progress.MakeDialog(true);
	FVoxelAssetBuild BuildResult;
	FString Error;
	if (!FVoxelAssetBaker::Build(Asset->Data, Hash, FGuid::NewGuid(), [&Progress] { return Progress.ShouldCancel(); },
		BuildResult, Error, Asset->GetRenderMode(), Asset->ThumbnailFraming))
	{
		Report(FText::Format(LOCTEXT("BuildIncomplete", "Build did not complete: {0}"), FText::FromString(Error)));
		for (const FVoxelAssetProduct& Product : BuildResult.Products)
		{
			Report(FText::Format(LOCTEXT("BuildPartialProduct", "Created product: {0}"), FText::FromString(Product.Asset.ToString())));
		}
		return;
	}
	if (Revision != Asset->Revision || Hash != FVoxelAssetBaker::SourceFingerprint(*Asset))
	{
		Report(LOCTEXT("BuildSourceChanged", "Products were saved, but the source changed during the build. Rebuild before publishing."));
		for (const FVoxelAssetProduct& Product : BuildResult.Products)
		{
			Report(Product.Asset.ToString());
		}
		return;
	}
	if (!FVoxelAssetBaker::ValidateProducts(BuildResult, Error, Asset))
	{
		Report(FText::Format(LOCTEXT("BuildProductsInvalid", "The saved build products failed validation; the previous build record was retained: {0}"), FText::FromString(Error)));
		return;
	}
	FVoxelAssetBuild Committed;
	if (!FVoxelAssetBuildCommit::Execute(*Asset, BuildResult, [&Progress] { return Progress.ShouldCancel(); }, Committed, Error))
	{
		Report(FText::Format(LOCTEXT("BuildCommitFailed", "Build products could not be committed: {0}"), FText::FromString(Error)));
		return;
	}
	FString CleanupWarning;
	if (!FVoxelAssetBuildCommit::CleanupStaged(*Asset, BuildResult, Committed, CleanupWarning))
	{
		Report(FText::FromString(CleanupWarning));
	}
	if (!FVoxelAssetBuildCommit::CleanupRetired(*Asset, CleanupWarning))
	{
		Report(FText::FromString(CleanupWarning));
	}
	SaveRecovery();
	Report(LOCTEXT("BuildCompleted", "Products and source build manifest saved."));
	for (const FString& Warning : Asset->LastBuild.Warnings)
	{
		Report(Warning);
	}
}

void FVoxelAssetToolkit::SaveAsset_Execute()
{
	if (bBuilding)
	{
		Report(LOCTEXT("BuildPendingSave", "Build is still running; save was not performed."));
		return;
	}
	EndStroke(false);
	EndBoneWidget(true);
	if (EditTask)
	{
		Report(LOCTEXT("EditPendingSave", "Background edit is still running; save was not performed."));
		return;
	}
	FString Error;
	if (!FVoxelAssetEditing::ValidateForMode(Asset->Data, Asset->GetRenderMode(), Error))
	{
		Report(Error);
		return;
	}
	const bool bBuildMatchesSource = Asset->LastBuild.SourceHash == FVoxelAssetBaker::SourceFingerprint(*Asset);
	bool bProductsSaved = !Asset->LastBuild.Products.IsEmpty();
	if (bProductsSaved && !bBuildMatchesSource)
	{
		Report(LOCTEXT("BuildNeedsRefresh", "The source changed; rebuild before publishing."));
	}
	// 新构建在源包保存前尚未提交；校验产物时使用候选清单，不能提前更改资产的持久状态。
	FVoxelAssetBuild CandidateBuild = Asset->LastBuild;
	CandidateBuild.bSaved = true;
	if (bProductsSaved && !FVoxelAssetBaker::ValidateProducts(CandidateBuild, Error, Asset))
	{
		bProductsSaved = false;
		Report(Error);
	}
	for (const FVoxelAssetProduct& Product : Asset->LastBuild.Products)
	{
		UObject* Object = Product.Asset.ResolveObject();
		if (!Object)
		{
			Object = Product.Asset.TryLoad();
		}
		if (!Object)
		{
			bProductsSaved = false;
			Report(FText::Format(LOCTEXT("MissingBuildProduct", "A build product is missing: {0}"), FText::FromString(Product.Asset.ToString())));
			continue;
		}
		if (Object->GetOutermost()->IsDirty())
		{
			bProductsSaved = false;
			Report(FText::Format(LOCTEXT("DirtyBuildProduct", "A product or referenced asset has unsaved changes. Resolve them and rebuild: {0}"), FText::FromString(Product.Asset.ToString())));
		}
	}
	TArray<UPackage*> Failed;
	const bool bPreviouslySaved = Asset->LastBuild.bSaved;
	Asset->LastBuild.bSaved = bProductsSaved;
	Asset->MarkPackageDirty();
	TArray<UPackage*> SourcePackages = {Asset->GetOutermost()};
	if (FEditorFileUtils::PromptForCheckoutAndSave(SourcePackages, true, false, &Failed, false, false) == FEditorFileUtils::PR_Success)
	{
		Report(bProductsSaved && bBuildMatchesSource ? LOCTEXT("SourceAndBuildSaved", "Source and build manifest saved.") : LOCTEXT("SourceSavedOnly", "Source saved; rebuild before publishing."));
		if (bRecoveryWritten || bRecoveryPending || RecoveryWrite.IsValid())
		{
			SaveRecovery();
		}
	}
	else
	{
		Asset->LastBuild.bSaved = bPreviouslySaved;
		Asset->MarkPackageDirty();
		Report(LOCTEXT("SourceSaveIncomplete", "Source save failed or was cancelled. You can continue editing and retry."));
	}
}

void FVoxelAssetToolkit::SaveAssetAs_Execute()
{
	EndStroke(false);
	EndBoneWidget(true);
	if (!CanModify())
	{
		Report(LOCTEXT("SaveAsPending", "Finish the background edit or close the candidate preview before saving a copy."));
		return;
	}
	FString Error;
	if (!FVoxelAssetEditing::ValidateForMode(Asset->Data, Asset->GetRenderMode(), Error))
	{
		Report(Error);
		return;
	}
	FAssetEditorToolkit::SaveAssetAs_Execute();
}

bool FVoxelAssetToolkit::CanSaveAsset() const
{
	return Asset && !bBuilding && !EditTask;
}

bool FVoxelAssetToolkit::CanSaveAssetAs() const
{
	return CanModify();
}

bool FVoxelAssetToolkit::IsSaveAssetAsVisible() const
{
	return true;
}

void FVoxelAssetToolkit::ImportSkeleton()
{
	if (!SkeletonImport || !CanModify())
	{
		Report(LOCTEXT("ChooseImportSkeleton", "Select a Skeleton asset to import."));
		return;
	}
	if (!Asset->Data.Bones.IsEmpty())
	{
		Report(LOCTEXT("ImportNeedsEmptySkeleton", "Skeleton import requires an empty source skeleton. Edit existing bones and dependencies individually."));
		return;
	}
	TArray<FAnimationAuthoringBone> Bones;
	FString Error;
	if (!FVoxelAssetBaker::ImportSkeleton(*SkeletonImport, Bones, Error))
	{
		Report(Error);
		return;
	}
	TArray<FVoxelAssetEdit> Edits;
	for (const FAnimationAuthoringBone& Bone : Bones)
	{
		FVoxelAssetEdit Edit;
		Edit.Type = EVoxelAssetEdit::SetBone;
		Edit.Bone = Bone;
		Edits.Add(Edit);
	}
	FVoxelAssetEdit SkeletonEdit;
	SkeletonEdit.Type = EVoxelAssetEdit::SetSkeleton;
	SkeletonEdit.Skeleton = SkeletonImport;
	Edits.Add(SkeletonEdit);
	ApplyEdits(Edits, LOCTEXT("ImportSkeletonTransaction", "Import Skeleton"));
}

void FVoxelAssetToolkit::ImportSequence()
{
	if (!SequenceImport || !CanModify())
	{
		Report(LOCTEXT("ChooseImportSequence", "Select an animation to import as an editable copy."));
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Type = EVoxelAssetEdit::SetClip;
	FString Error;
	if (!FVoxelAssetBaker::ImportSequence(*SequenceImport, Asset->Data.Bones, Edit.Clip, Error))
	{
		Report(Error);
		return;
	}
	ApplyEdits({Edit}, LOCTEXT("ImportAnimationTransaction", "Import Animation"));
}

bool FVoxelAssetToolkit::CanAccessPolygonWeights(bool bInModify) const
{
	const FVoxelAssetPart* Part = FindPart();
	return !IsPixelMode() && SelectedKind == EVoxelAssetTreeKind::Part && Part && !Part->PolygonSurface.Indices.IsEmpty() &&
		!Asset->Data.Bones.IsEmpty() && (!bInModify || CanEditPart());
}

TSharedRef<SWidget> FVoxelAssetToolkit::BuildTransferMenu()
{
	FMenuBuilder Menu(true, nullptr);
	const FCanExecuteAction CanEdit = FCanExecuteAction::CreateSP(this, &FVoxelAssetToolkit::CanModify);
	
	Menu.AddMenuEntry(LOCTEXT("ImportPackage", "Import Package…"), LOCTEXT("ImportPackageTip", "Choose a folder containing manifest.json."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ImportTransfer, true), CanEdit));
	const FVoxelAssetPart* Part = SelectedKind == EVoxelAssetTreeKind::Part ? FindPart() : nullptr;
	if (Part && (IsPixelMode() ? !Part->Cells.IsEmpty() || !Part->Cuboids.IsEmpty() : !Part->PolygonSurface.Indices.IsEmpty()))
	{
		Menu.AddMenuEntry(LOCTEXT("ExportPartPackage", "Export Selected Part…"), LOCTEXT("ExportPartPackageTip", "Write a package for this part in its local coordinates."),
			FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ExportTransfer, false)));
	}
	Menu.AddMenuEntry(LOCTEXT("ExportWholePackage", "Export Whole Asset…"), LOCTEXT("ExportWholePackageTip", "Write a package containing the asset's authoring data."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ExportTransfer, true)));
	Menu.AddMenuEntry(LOCTEXT("ImportLegacyFile", "Import Legacy File…"),
		LOCTEXT("ImportLegacyFileTip", "Read an older source file, or a surface or weight file for the selected part."),
		FSlateIcon(), FUIAction(FExecuteAction::CreateSP(this, &FVoxelAssetToolkit::ImportTransfer, false), CanEdit));

	Menu.BeginSection(TEXT("UEAssets"), LOCTEXT("ImportUEAssets", "UE Assets"));
	Menu.AddWidget(
		SNew(SBox).MinDesiredWidth(480.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					SNew(SObjectPropertyEntryBox).AllowedClass(USkeleton::StaticClass())
					.ObjectPath_Lambda([this] { return GetPathNameSafe(SkeletonImport); })
					.OnObjectChanged_Lambda([this](const FAssetData& InAssetData) { SkeletonImport = Cast<USkeleton>(InAssetData.GetAsset()); })
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0, 0, 0)
				[
					SNew(SButton).Text(LOCTEXT("ImportSkeleton", "Import Skeleton"))
					.IsEnabled(this, &FVoxelAssetToolkit::CanModify)
					.OnClicked_Lambda([this]
					{
						ImportSkeleton();
						return FReply::Handled();
					})
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f)
				[
					SNew(SObjectPropertyEntryBox).AllowedClass(UAnimSequence::StaticClass())
					.ObjectPath_Lambda([this] { return GetPathNameSafe(SequenceImport); })
					.OnObjectChanged_Lambda([this](const FAssetData& InAssetData) { SequenceImport = Cast<UAnimSequence>(InAssetData.GetAsset()); })
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(6, 0, 0, 0)
				[
					SNew(SButton).Text(LOCTEXT("ImportSequence", "Import Animation"))
					.IsEnabled(this, &FVoxelAssetToolkit::CanModify)
					.OnClicked_Lambda([this]
					{
						ImportSequence();
						return FReply::Handled();
					})
				]
			]
		], FText::GetEmpty());
	Menu.EndSection();
	return Menu.MakeWidget();
}

void FVoxelAssetToolkit::ImportTransfer(bool bInPackage)
{
	if (!CanModify())
	{
		return;
	}
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	if (!Desktop)
	{
		Report(LOCTEXT("TransferDialogUnavailable", "File dialog is unavailable."));
		return;
	}
	const FGuid Revision = Asset->Revision;
	const FGuid Part = SelectedKind == EVoxelAssetTreeKind::Part ? SelectedId : FGuid();
	const FString Directory = GetTransferDirectory();
	const void* Parent = FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr);
	FString Input;
	if (bInPackage)
	{
		if (!Desktop->OpenDirectoryDialog(Parent, LOCTEXT("ChooseTransferPackage", "Choose a package folder").ToString(), Directory, Input))
		{
			return;
		}
	}
	else
	{
		TArray<FString> Files;
		if (!Desktop->OpenFileDialog(Parent, LOCTEXT("ChooseLegacyFile", "Choose an older source or part file").ToString(),
			Directory, FString(), TEXT("Older voxel files (*.json;*.vxsnap)|*.json;*.vxsnap"), 0, Files) || Files.IsEmpty())
		{
			return;
		}
		Input = Files[0];
	}
	if (!CanModify())
	{
		return;
	}
	FString Error;
	const bool bImported = bInPackage ? FVoxelAssetEditing::ImportTransferPackage(*Asset, Revision, Input, Error)
		: FVoxelAssetEditing::ImportTransferFile(*Asset, Revision, Part, Input, Error);
	if (!bImported)
	{
		Report(Error);
		return;
	}
	LastTransferDirectory = FPaths::GetPath(FPaths::ConvertRelativePathToFull(Input));
	if (Revision != Asset->Revision)
	{
		SaveRecovery();
	}
	Report(LOCTEXT("TransferImported", "Source data imported. Save the asset to keep it."));
}

void FVoxelAssetToolkit::ExportTransfer(bool bInWholeAsset)
{
	IDesktopPlatform* Desktop = FDesktopPlatformModule::Get();
	if (!Desktop)
	{
		Report(LOCTEXT("TransferDialogUnavailable", "File dialog is unavailable."));
		return;
	}
	const FVoxelAssetPart* Part = !bInWholeAsset && SelectedKind == EVoxelAssetTreeKind::Part ? FindPart() : nullptr;
	if (!bInWholeAsset && (!Part || (IsPixelMode() ? Part->Cells.IsEmpty() && Part->Cuboids.IsEmpty() : Part->PolygonSurface.Indices.IsEmpty())))
	{
		return;
	}
	const FGuid PartId = Part ? Part->Id : FGuid();
	const FString Name = Part ? Asset->Data.Name.ToString() + TEXT("-") + Part->Name.ToString() : Asset->Data.Name.ToString();
	FString ParentDirectory;
	if (!Desktop->OpenDirectoryDialog(FSlateApplication::Get().FindBestParentWindowHandleForDialogs(nullptr),
		LOCTEXT("ChooseTransferDestination", "Choose where to create the package").ToString(), GetTransferDirectory(), ParentDirectory))
	{
		return;
	}
	FString Base = FPaths::MakeValidFileName(Name);
	if (Base.IsEmpty())
	{
		Base = TEXT("VoxelAsset");
	}
	FString Directory = ParentDirectory / Base;
	if (IFileManager::Get().DirectoryExists(*Directory) || IFileManager::Get().FileExists(*Directory))
	{
		Directory += TEXT("-") + FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);
	}
	FString Error;
	if (!FVoxelAssetEditing::ExportTransferPackage(*Asset, PartId, Directory, Error))
	{
		Report(Error);
		return;
	}
	LastTransferDirectory = ParentDirectory;
	Report(FText::Format(LOCTEXT("TransferExported", "Package exported to {0}."), FText::FromString(Directory)));
}

FString FVoxelAssetToolkit::GetTransferDirectory() const
{
	return LastTransferDirectory.IsEmpty() ? FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir()) : LastTransferDirectory;
}

void FVoxelAssetToolkit::Refresh(bool bInRefreshViewport)
{
	if (!Asset || bRefreshing)
	{
		return;
	}
	TGuardValue<bool> Guard(bRefreshing, true);
	if (Candidate.IsSet() && CandidateSourceRevision != Asset->Revision)
	{
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
	}
	RebuildTree();
	RebuildAnimationTracks();
	Selection = PreferredSelectionPart == SelectedPart ? PreferredSelection : TArray<FIntVector>();
	if (const FVoxelAssetPart* Part = FindPart())
	{
		TSet<FIntVector> Existing;
		for (const FVoxelAssetCell& Cell : Part->Cells)
		{
			Existing.Add(Cell.Position);
		}
		Selection.RemoveAll([&Existing, Part](const FIntVector& InCell)
		{
			if (Existing.Contains(InCell)) return false;
			const FVector Minimum = FVector(InCell) * Part->CellSizeCm;
			const FVector Maximum = Minimum + FVector(Part->CellSizeCm);
			return !Part->Cuboids.ContainsByPredicate([&](const FVoxelAssetCuboid& Voxel)
			{
				const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
				return Minimum.X < End.X && Maximum.X > Voxel.MinimumCm.X && Minimum.Y < End.Y && Maximum.Y > Voxel.MinimumCm.Y &&
					Minimum.Z < End.Z && Maximum.Z > Voxel.MinimumCm.Z;
			});
		});
	}
	if (OperationRevision != Asset->Revision)
	{
		PrepareOperation(Operation->Edit.Type);
	}
	UpdateTimelineSummary();
	if (ViewportWidget && bInRefreshViewport)
	{
		ViewportWidget->SetData(GetDisplayedData(), Asset->GetRenderMode());
		ViewportWidget->RefreshWeights();
		ViewportWidget->SetPose(bAnimationPreview ? SelectedClip : FGuid(), bAnimationPreview ? CurrentFrame : 0.0);
	}
}

void FVoxelAssetToolkit::SaveRecovery()
{
	bRecoveryPending = true;
	RecoveryRequestedAt = FPlatformTime::Seconds();
	RecoveryRevision = Asset->Revision;
}

void FVoxelAssetToolkit::PollRecovery(bool bInFlush)
{
	auto FinishWrite = [this]()
	{
		const FString Error = RecoveryWrite.Get();
		if (Error.IsEmpty())
		{
			bRecoveryWritten = true;
		}
		else
		{
			Report(FText::Format(LOCTEXT("RecoveryWriteFailed", "Could not write the recovery snapshot: {0}"), FText::FromString(Error)));
		}
		RecoveryWrite.Reset();
	};
	if (RecoveryWrite.IsValid())
	{
		if (!bInFlush && !RecoveryWrite.IsReady())
		{
			return;
		}
		FinishWrite();
	}
	if (!Asset || !bRecoveryPending || (!bInFlush && FPlatformTime::Seconds() - RecoveryRequestedAt < 0.25))
	{
		return;
	}
	bRecoveryPending = false;
	FString PrepareError;
	TUniqueFunction<bool(FString&)> Writer = FVoxelAssetEditing::PrepareRecoveryWrite(*Asset, PrepareError);
	if (!Writer)
	{
		Report(FText::Format(LOCTEXT("RecoveryPrepareFailed", "Could not prepare the recovery snapshot: {0}"), FText::FromString(PrepareError)));
		return;
	}
	RecoveryWrite = Async(EAsyncExecution::ThreadPool, [Writer = MoveTemp(Writer)]() mutable
	{
		FString Error;
		if (!Writer(Error) && Error.IsEmpty())
		{
			Error = TEXT("Snapshot output failed.");
		}
		return Error;
	});
	if (bInFlush)
	{
		FinishWrite();
	}
}

void FVoxelAssetToolkit::SourceChanged()
{
	Refresh();
	if (Asset && RecoveryRevision != Asset->Revision)
	{
		SaveRecovery();
	}
}

void FVoxelAssetToolkit::PreviewCandidate(const FVoxelAssetData& InCandidate, FName InOwner)
{
	if (!Asset) return;
	EndStroke(true);
	EndBoneWidget(true);
	FString Error;
	if (!FVoxelAssetEditing::Validate(InCandidate, Error))
	{
		Report(Error);
		return;
	}
	Candidate = InCandidate;
	CandidateOwner = InOwner;
	CandidateSourceRevision = Asset->Revision;
	bPlaying = false;
	Refresh();
}

void FVoxelAssetToolkit::ClearCandidate()
{
	if (Candidate.IsSet())
	{
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
		OperationRevision.Invalidate();
		Refresh();
	}
}

void FVoxelAssetToolkit::ClearCandidateIfOwnedBy(FName InOwner)
{
	if (!InOwner.IsNone() && Candidate.IsSet() && CandidateOwner == InOwner)
	{
		ClearCandidate();
	}
}

void FVoxelAssetToolkit::PostUndo(bool bInSuccess)
{
	if (bInSuccess)
	{
		CancelEdits();
		EndStroke(true);
		EndBoneWidget(true);
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
		bPlaying = false;
		SourceChanged();
		if (Asset) UThumbnailManager::Get().GetOnThumbnailDirtied().Broadcast(FSoftObjectPath(Asset.Get()));
	}
}

void FVoxelAssetToolkit::PostRedo(bool bInSuccess)
{
	PostUndo(bInSuccess);
}

void FVoxelAssetToolkit::HandleObjectChanged(UObject* InObject, FPropertyChangedEvent& InEvent)
{
	if (InObject == Asset && !bRefreshing)
	{
		EndStroke(true);
		EndBoneWidget(true);
		Candidate.Reset();
		CandidateOwner = NAME_None;
		CandidateSourceRevision.Invalidate();
		Refresh();
	}
}

void FVoxelAssetToolkit::Report(const FString& InMessage)
{
	Output += InMessage + TEXT("\n");
	if (Output.Len() > 60000)
	{
		Output.RightInline(40000);
	}
	OutputText = FText::FromString(Output);
}

void FVoxelAssetToolkit::Report(const FText& InMessage)
{
	Report(InMessage.ToString());
}

bool FVoxelAssetToolkit::CanTransformBone() const
{
	if (!Asset || bStroke || bBuilding || Candidate.IsSet() || EditTask || bPlaying)
	{
		return false;
	}
	const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
	const FAnimationAuthoringClip* Clip = FindClip();
	// 多层/接触约束的合成结果不可反写基础键；请在曲线面板编辑其源层。
	return Bone && !Bone->bLocked && Tool == EVoxelAssetTool::Select && (!bAnimationPreview || (Clip && !Clip->bLocked && Clip->Layers.IsEmpty() && Clip->Contacts.IsEmpty()));
}

bool FVoxelAssetToolkit::GetBoneWidgetTransform(FTransform& OutTransform) const
{
	if (!CanTransformBone())
	{
		return false;
	}
	if (bBoneWidget)
	{
		OutTransform = BoneWidgetTransform;
		return true;
	}
	TArray<FTransform> Local;
	TArray<FTransform> Component;
	FString Error;
	const int32 BoneIndex = Asset->Data.Bones.IndexOfByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
	if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, bAnimationPreview ? FindClip() : nullptr, CurrentFrame, Local, Component, Error))
	{
		return false;
	}
	OutTransform = Component[BoneIndex];
	return true;
}

bool FVoxelAssetToolkit::ApplyBoneWidgetDelta(const FVector& InDrag, const FRotator& InRotation, const FVector& InScale)
{
	if (!CanTransformBone())
	{
		EndBoneWidget(true);
		return false;
	}
	if (!bBoneWidget)
	{
		if (bAnimationPreview)
		{
			SetFrame(FMath::RoundToDouble(CurrentFrame));
		}
		TArray<FTransform> Local;
		TArray<FTransform> Component;
		FString Error;
		const int32 BoneIndex = Asset->Data.Bones.IndexOfByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
		const FAnimationAuthoringClip* Clip = bAnimationPreview ? FindClip() : nullptr;
		if (!FAnimationAuthoring::Evaluate(Asset->Data.Bones, Clip, CurrentFrame, Local, Component, Error))
		{
			Report(Error);
			return false;
		}
		BoneWidgetBone = SelectedBone;
		BoneWidgetClip = Clip ? Clip->Id : FGuid();
		BoneWidgetRevision = Asset->Revision;
		BoneWidgetTransform = Component[BoneIndex];
		const FAnimationAuthoringBone& Bone = Asset->Data.Bones[BoneIndex];
		const int32 ParentIndex = Asset->Data.Bones.IndexOfByPredicate([&Bone](const FAnimationAuthoringBone& InBone) { return InBone.Id == Bone.Parent; });
		BoneWidgetParent = ParentIndex == INDEX_NONE ? FTransform::Identity : Component[ParentIndex];
		BoneWidgetEdit = FVoxelAssetEdit();
		BoneWidgetEdit.Type = Clip ? EVoxelAssetEdit::SetKey : EVoxelAssetEdit::SetBone;
		BoneWidgetEdit.Target = BoneWidgetClip;
		BoneWidgetEdit.Secondary = SelectedBone;
		BoneWidgetEdit.Bone = Bone;
		BoneWidgetEdit.Key.Frame = FMath::RoundToInt(CurrentFrame);
		if (Clip)
		{
			const FAnimationAuthoringTrack* Track = Clip->Tracks.FindByPredicate([this](const FAnimationAuthoringTrack& InTrack) { return InTrack.Bone == SelectedBone; });
			const FAnimationAuthoringKey* Existing = Track ? Track->Keys.FindByPredicate([this](const FAnimationAuthoringKey& InKey) { return InKey.Frame == BoneWidgetEdit.Key.Frame; }) : nullptr;
			if (Existing)
			{
				BoneWidgetEdit.Key = *Existing;
			}
		}
		BoneWidgetEdit.Key.LocalTransform = Local[BoneIndex];
		bBoneWidget = true;
	}
	if (Asset->Revision != BoneWidgetRevision || SelectedBone != BoneWidgetBone || (bAnimationPreview && SelectedClip != BoneWidgetClip))
	{
		EndBoneWidget(true);
		return false;
	}
	FTransform NextTransform = BoneWidgetTransform;
	NextTransform.AddToTranslation(InDrag);
	NextTransform.SetRotation((InRotation.Quaternion() * NextTransform.GetRotation()).GetNormalized());
	NextTransform.SetScale3D((NextTransform.GetScale3D() + InScale).ComponentMax(FVector(0.001)));
	const FTransform LocalTransform = NextTransform.GetRelativeTransform(BoneWidgetParent);
	if (BoneWidgetEdit.Type == EVoxelAssetEdit::SetKey)
	{
		BoneWidgetEdit.Key.LocalTransform = LocalTransform;
	}
	else
	{
		BoneWidgetEdit.Bone.LocalTransform = LocalTransform;
	}
	FVoxelAssetData Preview;
	FString Error;
	if (!FVoxelAssetEditing::Stage(Asset->Data, {BoneWidgetEdit}, Preview, Error))
	{
		Report(Error);
		return false;
	}
	BoneWidgetTransform = NextTransform;
	BoneWidgetCandidate = MoveTemp(Preview);
	ViewportWidget->SetData(BoneWidgetCandidate.GetValue(), Asset->GetRenderMode());
	ViewportWidget->SetPose(BoneWidgetClip, CurrentFrame);
	return true;
}

void FVoxelAssetToolkit::EndBoneWidget(bool bInCancel)
{
	if (!bBoneWidget)
	{
		return;
	}
	bBoneWidget = false;
	if (!bInCancel && BoneWidgetCandidate.IsSet())
	{
		TGuardValue<bool> Guard(bRefreshing, true);
		FString Error;
		if (!FVoxelAssetEditing::Commit(*Asset, BoneWidgetRevision, BoneWidgetCandidate.GetValue(), LOCTEXT("BoneWidgetTransaction", "Manipulate Bone"), Error))
		{
			Report(Error);
		}
		else
		{
			SaveRecovery();
		}
	}
	BoneWidgetCandidate.Reset();
	Refresh();
}

bool FVoxelAssetToolkit::CanModify() const
{
	return Asset && !bStroke && !bBoneWidget && !bBuilding && !Candidate.IsSet() && !EditTask;
}

bool FVoxelAssetToolkit::CanEditSettings() const
{
	return Asset && !bStroke && !bBoneWidget && !bBuilding && !EditTask;
}

bool FVoxelAssetToolkit::IsPixelMode() const
{
	return Asset && Asset->GetRenderMode() == EVoxelAssetRenderMode::Pixel;
}

bool FVoxelAssetToolkit::CanEditPart() const
{
	const FVoxelAssetPart* Part = FindPart();
	return CanModify() && Part && !Part->bLocked;
}

const FVoxelAssetPart* FVoxelAssetToolkit::FindPart() const
{
	return Asset ? Asset->Data.Parts.FindByPredicate([this](const FVoxelAssetPart& InPart) { return InPart.Id == SelectedPart; }) : nullptr;
}

const FAnimationAuthoringClip* FVoxelAssetToolkit::FindClip() const
{
	return Asset ? GetDisplayedData().Clips.FindByPredicate([this](const FAnimationAuthoringClip& InClip) { return InClip.Id == SelectedClip; }) : nullptr;
}

bool FVoxelAssetToolkit::ResolveCell(const FVector& InOrigin, const FVector& InDirection, FIntVector& OutCell, FIntVector& OutNormal, FGuid& OutPart) const
{
	if (ViewportWidget->Raycast(InOrigin, InDirection, OutPart, OutCell, OutNormal))
	{
		return true;
	}
	const FVoxelAssetPart* Part = FindPart();
	if (!Part)
	{
		return false;
	}
	FTransform Transform;
	if (!ViewportWidget->GetPartTransform(SelectedPart, Transform))
	{
		return false;
	}
	const FVector LocalOrigin = Transform.InverseTransformPosition(InOrigin);
	const FVector LocalDirection = Transform.InverseTransformVector(InDirection);
	if (FMath::IsNearlyZero(LocalDirection[PlaneAxis]))
	{
		return false;
	}
	const double Distance = (PlaneCoordinate * Part->CellSizeCm - LocalOrigin[PlaneAxis]) / LocalDirection[PlaneAxis];
	if (Distance < 0.0)
	{
		return false;
	}
	const FVector Position = (LocalOrigin + LocalDirection * Distance) / Part->CellSizeCm;
	if (Position.ContainsNaN() || Position.GetAbsMax() > FVoxelAssetLimits().MaxCoordinate + 0.999)
	{
		return false;
	}
	OutCell = FIntVector(FMath::FloorToInt(Position.X), FMath::FloorToInt(Position.Y), FMath::FloorToInt(Position.Z));
	OutCell[PlaneAxis] = PlaneCoordinate;
	OutNormal = FIntVector::ZeroValue;
	OutPart = SelectedPart;
	return true;
}

void FVoxelAssetToolkit::BeginStroke(const FVector& InOrigin, const FVector& InDirection, bool bInBoxSelect)
{
	if (!CanModify() || !ViewportWidget->IsReady())
	{
		return;
	}
	bPlaying = false;
	if (Tool == EVoxelAssetTool::Select && bShowSkeleton && !bInBoxSelect)
	{
		const FGuid Bone = ViewportWidget->PickBone(InOrigin, InDirection);
		if (Bone.IsValid())
		{
			SelectedBone = Bone;
			SelectedKind = EVoxelAssetTreeKind::Bone;
			SelectedId = Bone;
			PrepareOperation(SelectedClip.IsValid() ? EVoxelAssetEdit::SetKey : EVoxelAssetEdit::SetBone);
			ViewportWidget->RefreshWeights();
			return;
		}
	}
	if (!IsPixelMode())
	{
		if (Tool == EVoxelAssetTool::Weight || Tool == EVoxelAssetTool::Paint)
		{
			if (!bInBoxSelect)
			{
				if (Tool == EVoxelAssetTool::Weight)
				{
					BeginPolygonWeightStroke(InOrigin, InDirection);
				}
				else
				{
					BeginPolygonColorStroke(InOrigin, InDirection);
				}
			}
			return;
		}
		const FGuid Part = ViewportWidget->PickPolygonSurface(InOrigin, InDirection).Part;
		if (Part.IsValid())
		{
			SelectedPart = Part;
			SelectedKind = EVoxelAssetTreeKind::Part;
			SelectedId = Part;
			AnimationKeyLayer.Invalidate();
			Selection.Reset();
			RememberSelection();
			RebuildTree();
			PrepareOperation(EVoxelAssetEdit::SetPart);
			ViewportWidget->RequestRedraw();
		}
		return;
	}
	if (bAnimationPreview)
	{
		Report(LOCTEXT("AnimationPreviewModeling", "Animation preview is active. Select a modeling tool to edit voxels in the reference pose."));
		return;
	}
	FGuid PartId;
	FIntVector Cell;
	FIntVector Normal;
	if (!ResolveCell(InOrigin, InDirection, Cell, Normal, PartId))
	{
		return;
	}
	if (!bInBoxSelect && (Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Line))
	{
		const FVoxelAssetPart* Target = Asset->Data.Parts.FindByPredicate([PartId](const FVoxelAssetPart& Part)
		{
			return Part.Id == PartId;
		});
		if (!Target)
		{
			return;
		}
		const bool bTargetVariable = Target->bVariableSizeVoxels || !Target->Cuboids.IsEmpty();
		if (bVariableSizeBrush != bTargetVariable)
		{
			const FText Message = FText::Format(LOCTEXT("BrushPartModeMismatch", "The brush uses {0}. Part {1} uses {2}. Change the brush mode to draw on this part."),
				VoxelModeLabel(bVariableSizeBrush), FText::FromName(Target->Name), VoxelModeLabel(bTargetVariable));
			Report(Message);
			FNotificationInfo Notification(Message);
			Notification.ExpireDuration = 4.0f;
			FSlateNotificationManager::Get().AddNotification(Notification);
			return;
		}
	}
	if (SelectedPart != PartId)
	{
		SelectedPart = PartId;
		Selection.Reset();
		RememberSelection();
	}
	SelectedKind = EVoxelAssetTreeKind::Part;
	SelectedId = SelectedPart;
	const FVoxelAssetPart* Part = FindPart();
	if (!Part)
	{
		return;
	}
	if (Tool == EVoxelAssetTool::Select && !bInBoxSelect)
	{
		Selection = {Cell};
		RememberSelection();
		PrepareOperation(EVoxelAssetEdit::SetPart);
		ViewportWidget->RequestRedraw();
		return;
	}
	if (Tool == EVoxelAssetTool::Weight)
	{
		if (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty())
		{
			Report(LOCTEXT("WeightRequiresFixedGrid", "Weight Paint requires a fixed-grid part."));
			return;
		}
		const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& InBone) { return InBone.Id == SelectedBone; });
		if (!Bone || Bone->bLocked)
		{
			Report(LOCTEXT("WeightBoneLocked", "Select an unlocked bone before painting weights."));
			return;
		}
	}
	if (Part->bLocked && !bInBoxSelect)
	{
		Report(LOCTEXT("PartLocked", "The part is locked. Unlock it before editing."));
		return;
	}
	bStroke = true;
	bBoxSelect = bInBoxSelect;
	bStrokeValid = false;
	StrokeRevision = Asset->Revision;
	StrokeCells.Reset();
	StrokeWeightFalloff.Reset();
	StrokeSourceCells.Reset();
	for (const FVoxelAssetCell& SourceCell : Part->Cells)
	{
		StrokeSourceCells.Add(SourceCell.Position, SourceCell);
	}
	StrokeEdits.Reset();
	StrokeCandidate.Reset();
	StrokeStart = Cell + ((Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Box || Tool == EVoxelAssetTool::Line) && !bBoxSelect ? Normal : FIntVector::ZeroValue);
	StrokeEnd = StrokeStart;
	if (!bBoxSelect)
	{
		AppendBrush(StrokeStart);
		StageStroke();
	}
	ViewportWidget->RequestRedraw();
}

void FVoxelAssetToolkit::ContinueStroke(const FVector& InOrigin, const FVector& InDirection)
{
	if (!bStroke || Asset->Revision != StrokeRevision)
	{
		EndStroke(true);
		return;
	}
	if (PolygonWeightStroke)
	{
		ContinuePolygonWeightStroke(InOrigin, InDirection);
		return;
	}
	if (PolygonColorStroke)
	{
		bPolygonColorPreviewPending |= PolygonColorStroke->Paint(ViewportWidget->PickPolygonSurface(InOrigin, InDirection));
		return;
	}
	FGuid PartId;
	FIntVector Cell;
	FIntVector Normal;
	if (!ResolveCell(InOrigin, InDirection, Cell, Normal, PartId) || PartId != SelectedPart)
	{
		return;
	}
	Cell += (Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Box || Tool == EVoxelAssetTool::Line) && !bBoxSelect ? Normal : FIntVector::ZeroValue;
	if (Cell == StrokeEnd)
	{
		return;
	}
	const FIntVector Previous = StrokeEnd;
	StrokeEnd = Cell;
	if (!bBoxSelect && Tool != EVoxelAssetTool::Box && Tool != EVoxelAssetTool::Line && Tool != EVoxelAssetTool::Fill)
	{
		const FIntVector Delta = Cell - Previous;
		const int32 Steps = FMath::Max3(FMath::Abs(Delta.X), FMath::Abs(Delta.Y), FMath::Abs(Delta.Z));
		if (Steps > 8192)
		{
			Report(LOCTEXT("StrokeSpanExceeded", "The stroke exceeds the permitted span. Finish it before continuing."));
			EndStroke(true);
			return;
		}
		for (int32 Step = 1; Step <= Steps; ++Step)
		{
			const FVector Position = FMath::Lerp(FVector(Previous), FVector(Cell), static_cast<double>(Step) / FMath::Max(Steps, 1));
			AppendBrush(FIntVector(FMath::RoundToInt(Position.X), FMath::RoundToInt(Position.Y), FMath::RoundToInt(Position.Z)));
		}
	}
	if (!bBoxSelect)
	{
		StageStroke();
	}
	ViewportWidget->RequestRedraw();
}

FVector FVoxelAssetToolkit::GetBrushVoxelSize() const
{
	return BrushVoxelSize.BoundToBox(FVector(0.125), FVector(1000.0));
}

void FVoxelAssetToolkit::AppendBrush(const FIntVector& InCell)
{
	const int32 Radius = Tool == EVoxelAssetTool::Weight ? WeightBrushRadius : BrushRadius;
	for (int32 OffsetZ = -Radius; OffsetZ <= Radius; ++OffsetZ)
	{
		for (int32 OffsetY = -Radius; OffsetY <= Radius; ++OffsetY)
		{
			for (int32 OffsetX = -Radius; OffsetX <= Radius; ++OffsetX)
			{
				const FIntVector Position = InCell + FIntVector(OffsetX, OffsetY, OffsetZ);
				if (Tool == EVoxelAssetTool::Weight)
				{
					const double Distance = FVector(OffsetX, OffsetY, OffsetZ).Size();
					if (Distance > Radius + 0.5) { continue; }
					float& Falloff = StrokeWeightFalloff.FindOrAdd(Position);
					Falloff = FMath::Max(Falloff, static_cast<float>(1.0 - Distance / (Radius + 1.0)));
				}
				StrokeCells.Add(Position);
			}
		}
	}
}

void FVoxelAssetToolkit::StageStroke(bool bInFinal)
{
	const FVoxelAssetPart* Part = FindPart();
	if (!Part || StrokeCells.Num() > FVoxelAssetLimits().MaxCells)
	{
		bStrokeValid = false;
		Report(LOCTEXT("StrokeBudgetExceeded", "The stroke exceeds the cell limit. Cancel it and use a smaller area."));
		return;
	}
	if (Part->bVariableSizeVoxels || !Part->Cuboids.IsEmpty())
	{
		const bool bAdding = Tool == EVoxelAssetTool::Add || Tool == EVoxelAssetTool::Line;
		if (!bAdding && Tool != EVoxelAssetTool::Erase && Tool != EVoxelAssetTool::Paint)
		{
			bStrokeValid = false;
			Report(LOCTEXT("CuboidBrushUnsupported", "Use the voxel region operations for this tool until variable-size brush support is available."));
			return;
		}
		const FVector Size = bAdding ? GetBrushVoxelSize() : FVector(Part->CellSizeCm);
		auto ToBrushCell = [&](const FIntVector& InPosition)
		{
			const FVector Position = FVector(InPosition) * Part->CellSizeCm / Size;
			return FIntVector(FMath::FloorToInt(Position.X + UE_DOUBLE_SMALL_NUMBER),
				FMath::FloorToInt(Position.Y + UE_DOUBLE_SMALL_NUMBER), FMath::FloorToInt(Position.Z + UE_DOUBLE_SMALL_NUMBER));
		};
		TSet<FIntVector> Positions;
		const int32 Limit = FVoxelAssetLimits().MaxOperations;
		if (Tool == EVoxelAssetTool::Line)
		{
			const FIntVector Start = ToBrushCell(StrokeStart);
			const FIntVector End = ToBrushCell(StrokeEnd);
			const FIntVector Delta = End - Start;
			const int32 Steps = FMath::Max3(FMath::Abs(Delta.X), FMath::Abs(Delta.Y), FMath::Abs(Delta.Z));
			if (Steps >= Limit)
			{
				bStrokeValid = false;
				Report(LOCTEXT("CuboidLineBudget", "The line exceeds the operation limit."));
				return;
			}
			for (int32 Step = 0; Step <= Steps; ++Step)
			{
				const FVector Point = FMath::Lerp(FVector(Start), FVector(End), double(Step) / FMath::Max(Steps, 1));
				Positions.Add(FIntVector(FMath::RoundToInt(Point.X), FMath::RoundToInt(Point.Y), FMath::RoundToInt(Point.Z)));
			}
		}
		else
		{
			for (const FIntVector& Position : StrokeCells)
			{
				Positions.Add(bAdding ? ToBrushCell(Position) : Position);
			}
		}
		if (Positions.Num() > Limit)
		{
			bStrokeValid = false;
			Report(LOCTEXT("CuboidBrushBudget", "The variable-size voxel stroke exceeds the operation limit."));
			return;
		}
		StrokeEdits.Reset();
		for (const FIntVector& Position : Positions)
		{
			const FVector Minimum = FVector(Position) * Size;
			const FVector Maximum = FVector(Position + FIntVector(1)) * Size;
			if (bAdding && Part->Cuboids.ContainsByPredicate([&](const FVoxelAssetCuboid& Voxel)
			{
				const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
				return Minimum.X < End.X && Maximum.X > Voxel.MinimumCm.X && Minimum.Y < End.Y && Maximum.Y > Voxel.MinimumCm.Y && Minimum.Z < End.Z && Maximum.Z > Voxel.MinimumCm.Z;
			})) continue;
			FVoxelAssetEdit& Region = StrokeEdits.AddDefaulted_GetRef();
			Region.Type = bAdding ? EVoxelAssetEdit::AddCuboid : Tool == EVoxelAssetTool::Erase ? EVoxelAssetEdit::EraseCuboidRegion : EVoxelAssetEdit::PaintCuboidRegion;
			Region.Target = SelectedPart;
			Region.Cuboid.MinimumCm = Minimum;
			Region.Cuboid.SizeCm = Size;
			Region.Cuboid.Palette = SelectedPalette;
			if (bAdding && SelectedBone.IsValid())
			{
				FVoxelAssetWeight& Weight = Region.Cuboid.Weights.AddDefaulted_GetRef();
				Weight.Bone = SelectedBone;
			}
		}
		if (StrokeEdits.IsEmpty()) { bStrokeValid = false; return; }
		FVoxelAssetData Preview;
		FString Error;
		bStrokeValid = FVoxelAssetEditing::Stage(Asset->Data, StrokeEdits, Preview, Error);
		if (bStrokeValid)
		{
			StrokeCandidate = MoveTemp(Preview);
			ViewportWidget->SetData(StrokeCandidate.GetValue(), Asset->GetRenderMode());
		}
		else Report(FText::FromString(Error));
		return;
	}
	int64 CellCount = 0;
	for (const FVoxelAssetPart& SourcePart : Asset->Data.Parts)
	{
		CellCount += SourcePart.Cells.Num();
	}
	if (!bInFinal && (CellCount >= 10000 || StrokeCells.Num() >= 10000))
	{
		bStrokeValid = true;
		return;
	}
	FVoxelAssetEdit Edit;
	Edit.Target = SelectedPart;
	Edit.Secondary = SelectedPalette;
	Edit.Minimum = FIntVector(FMath::Min(StrokeStart.X, StrokeEnd.X), FMath::Min(StrokeStart.Y, StrokeEnd.Y), FMath::Min(StrokeStart.Z, StrokeEnd.Z));
	Edit.Maximum = FIntVector(FMath::Max(StrokeStart.X, StrokeEnd.X), FMath::Max(StrokeStart.Y, StrokeEnd.Y), FMath::Max(StrokeStart.Z, StrokeEnd.Z));
	if (SelectedBone.IsValid())
	{
		FVoxelAssetWeight Weight;
		Weight.Bone = SelectedBone;
		Edit.Weights.Add(Weight);
	}
	if (Tool == EVoxelAssetTool::Box)
	{
		Edit.Type = EVoxelAssetEdit::FillBox;
	}
	else if (Tool == EVoxelAssetTool::Line)
	{
		Edit.Type = EVoxelAssetEdit::DrawLine;
		Edit.Minimum = StrokeStart;
		Edit.Maximum = StrokeEnd;
	}
	else if (Tool == EVoxelAssetTool::Fill)
	{
		Edit.Type = EVoxelAssetEdit::FloodPaint;
		Edit.Minimum = StrokeStart;
	}
	else if (Tool == EVoxelAssetTool::Erase)
	{
		Edit.Type = EVoxelAssetEdit::EraseCells;
		Edit.Selection = StrokeCells.Array();
	}
	else
	{
		Edit.Type = EVoxelAssetEdit::SetCells;
		for (const FIntVector& Position : StrokeCells)
		{
			const FVoxelAssetCell* Previous = StrokeSourceCells.Find(Position);
			if ((Tool == EVoxelAssetTool::Paint || Tool == EVoxelAssetTool::Weight) && !Previous)
			{
				continue;
			}
			if (Tool == EVoxelAssetTool::Add && Previous)
			{
				continue;
			}
			FVoxelAssetCell Cell;
			if (Previous)
			{
				Cell = *Previous;
			}
			else
			{
				Cell.Position = Position;
				Cell.Weights = Edit.Weights;
			}
			if (Tool == EVoxelAssetTool::Weight)
			{
				// A stroke interpolates from its frozen source, not repeatedly from a preview.
				const bool bHasLockedInfluence = Cell.Weights.ContainsByPredicate([this](const FVoxelAssetWeight& InWeight)
				{
					const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([&InWeight](const FAnimationAuthoringBone& InBone) { return InBone.Id == InWeight.Bone; });
					return Bone && Bone->bLocked;
				});
				if (bHasLockedInfluence)
				{
					continue;
				}
				float OldWeight = 0.0f;
				for (const FVoxelAssetWeight& Weight : Cell.Weights)
				{
					if (Weight.Bone == SelectedBone)
					{
						OldWeight += Weight.Weight;
					}
				}
				const float NewWeight = FMath::Lerp(OldWeight, WeightTarget, WeightStrength * StrokeWeightFalloff.FindRef(Position));
				Cell.Weights.RemoveAll([this](const FVoxelAssetWeight& InWeight) { return InWeight.Bone == SelectedBone; });
				Cell.Weights.Sort([](const FVoxelAssetWeight& Left, const FVoxelAssetWeight& Right)
				{
					return Left.Weight == Right.Weight ? Left.Bone.ToString() < Right.Bone.ToString() : Left.Weight > Right.Weight;
				});
				if (Cell.Weights.Num() > 3)
				{
					Cell.Weights.SetNum(3);
				}
				float OtherTotal = 0.0f;
				for (const FVoxelAssetWeight& Weight : Cell.Weights)
				{
					OtherTotal += Weight.Weight;
				}
				if (OtherTotal <= UE_SMALL_NUMBER)
				{
					// No second influence exists to receive removed weight. Preserve a valid binding.
					Cell.Weights.Reset();
					FVoxelAssetWeight Weight;
					Weight.Bone = SelectedBone;
					Weight.Weight = 1.0f;
					Cell.Weights.Add(Weight);
				}
				else
				{
					for (FVoxelAssetWeight& Weight : Cell.Weights)
					{
						Weight.Weight *= (1.0f - NewWeight) / OtherTotal;
					}
					Cell.Weights.RemoveAll([](const FVoxelAssetWeight& InWeight) { return InWeight.Weight <= UE_SMALL_NUMBER; });
					if (NewWeight > UE_SMALL_NUMBER)
					{
						FVoxelAssetWeight Weight;
						Weight.Bone = SelectedBone;
						Weight.Weight = NewWeight;
						Cell.Weights.Add(Weight);
					}
				}
			}
			else
			{
				Cell.Palette = SelectedPalette;
			}
			Edit.Cells.Add(Cell);
		}
	}
	StrokeEdits = {MoveTemp(Edit)};
	const FVector BoxSize = FVector(StrokeEdits[0].Maximum) - FVector(StrokeEdits[0].Minimum) + FVector::OneVector;
	if (CellCount >= 10000 || StrokeCells.Num() >= 10000 || FMath::Abs(BoxSize.X * BoxSize.Y * BoxSize.Z) >= 10000.0)
	{
		// 大范围笔划仅画编辑边界，松开后通过后台 Stage 计算完整候选。
		StrokeCandidate.Reset();
		bStrokeValid = true;
		return;
	}
	FVoxelAssetData Preview;
	FString Error;
	bStrokeValid = FVoxelAssetEditing::Stage(Asset->Data, StrokeEdits, Preview, Error);
	if (bStrokeValid)
	{
		StrokeCandidate = MoveTemp(Preview);
		ViewportWidget->SetData(StrokeCandidate.GetValue(), Asset->GetRenderMode());
	}
	else
	{
		StrokeCandidate.Reset();
		Report(Error);
	}
}

void FVoxelAssetToolkit::EndStroke(bool bInCancel)
{
	if (!bStroke)
	{
		return;
	}
	if (PolygonWeightStroke)
	{
		EndPolygonWeightStroke(bInCancel);
		return;
	}
	if (PolygonColorStroke)
	{
		EndPolygonColorStroke(bInCancel);
		return;
	}
	if (!bInCancel && !bBoxSelect && Asset && Asset->Revision == StrokeRevision)
	{
		StageStroke(true);
	}
	bStroke = false;
	const bool bRevisionMatches = Asset && Asset->Revision == StrokeRevision;
	if (!bInCancel && bRevisionMatches && bBoxSelect)
	{
		Selection.Reset();
		if (const FVoxelAssetPart* Part = FindPart())
		{
			const FIntVector Minimum(FMath::Min(StrokeStart.X, StrokeEnd.X), FMath::Min(StrokeStart.Y, StrokeEnd.Y), FMath::Min(StrokeStart.Z, StrokeEnd.Z));
			const FIntVector Maximum(FMath::Max(StrokeStart.X, StrokeEnd.X), FMath::Max(StrokeStart.Y, StrokeEnd.Y), FMath::Max(StrokeStart.Z, StrokeEnd.Z));
			for (const FVoxelAssetCell& Cell : Part->Cells)
			{
				if (Cell.Position.X >= Minimum.X && Cell.Position.Y >= Minimum.Y && Cell.Position.Z >= Minimum.Z && Cell.Position.X <= Maximum.X && Cell.Position.Y <= Maximum.Y && Cell.Position.Z <= Maximum.Z)
				{
					Selection.Add(Cell.Position);
				}
			}
			if (!Part->Cuboids.IsEmpty())
			{
				const FIntVector Span = Maximum - Minimum + FIntVector(1);
				const double Volume = double(Span.X) * Span.Y * Span.Z;
				if (Volume > FVoxelAssetLimits().MaxCells)
				{
					Report(LOCTEXT("CuboidSelectionBudget", "The selected region exceeds the editing grid selection limit."));
				}
				else
				{
					TSet<FIntVector> Occupied;
					for (const FVoxelAssetCuboid& Voxel : Part->Cuboids)
					{
						const FVector End = Voxel.MinimumCm + Voxel.SizeCm;
						FIntVector First, Last;
						for (int32 Axis = 0; Axis < 3; ++Axis)
						{
							First[Axis] = FMath::Max(Minimum[Axis], FMath::FloorToInt(Voxel.MinimumCm[Axis] / Part->CellSizeCm));
							Last[Axis] = FMath::Min(Maximum[Axis], FMath::CeilToInt(End[Axis] / Part->CellSizeCm) - 1);
						}
						for (int32 X = First.X; X <= Last.X; ++X)
							for (int32 Y = First.Y; Y <= Last.Y; ++Y)
								for (int32 Z = First.Z; Z <= Last.Z; ++Z)
								{
									const FVector CellMin = FVector(X, Y, Z) * Part->CellSizeCm;
									const FVector CellMax = CellMin + FVector(Part->CellSizeCm);
									if (CellMin.X < End.X && CellMax.X > Voxel.MinimumCm.X && CellMin.Y < End.Y && CellMax.Y > Voxel.MinimumCm.Y && CellMin.Z < End.Z && CellMax.Z > Voxel.MinimumCm.Z)
										Occupied.Add(FIntVector(X, Y, Z));
								}
					}
					Selection = Occupied.Array();
					Selection.Sort([](const FIntVector& A, const FIntVector& B)
					{
						return A.X != B.X ? A.X < B.X : A.Y != B.Y ? A.Y < B.Y : A.Z < B.Z;
					});
				}
			}
		}
		RememberSelection();
		Operation->Edit.Selection = Selection;
		Details->ForceRefresh();
	}
	else if (!bInCancel && bRevisionMatches && bStrokeValid)
	{
		if (StrokeCandidate.IsSet())
		{
			FString Error;
			bool bCommitted = false;
			{
				TGuardValue<bool> Guard(bRefreshing, true);
				bCommitted = FVoxelAssetEditing::Commit(*Asset, StrokeRevision, StrokeCandidate.GetValue(), LOCTEXT("BrushStroke", "Voxel Stroke"), Error);
			}
			if (!bCommitted)
			{
				Report(Error);
			}
			else
			{
				SaveRecovery();
			}
		}
		else
		{
			ApplyEdits(StrokeEdits, LOCTEXT("BrushStroke", "Voxel Stroke"));
		}
	}
	else if (!bInCancel && !bRevisionMatches)
	{
		Report(LOCTEXT("StrokeSourceChanged", "The source changed; the stroke was discarded."));
	}
	StrokeCandidate.Reset();
	StrokeEdits.Reset();
	StrokeCells.Reset();
	StrokeWeightFalloff.Reset();
	StrokeSourceCells.Reset();
	bStrokeValid = false;
	bBoxSelect = false;
	if (ViewportWidget && Asset)
	{
		ViewportWidget->SetData(GetDisplayedData(), Asset->GetRenderMode());
		ViewportWidget->RefreshWeights();
		ViewportWidget->RequestRedraw();
	}
	RebuildTree();
}

void FVoxelAssetToolkit::BeginPolygonWeightStroke(const FVector& InOrigin, const FVector& InDirection)
{
	if (bAnimationPreview)
	{
		Report(LOCTEXT("PolygonBrushReferencePose", "Choose Weight Paint again to return to the reference pose before painting."));
		return;
	}
	const FVoxelAssetPart* Part = FindPart();
	if (!Part || Part->bLocked || Part->PolygonSurface.Indices.IsEmpty())
	{
		Report(LOCTEXT("PolygonBrushPart", "Select an unlocked polygon part before painting vertex weights."));
		return;
	}
	const FAnimationAuthoringBone* Bone = Asset->Data.Bones.FindByPredicate([this](const FAnimationAuthoringBone& Entry) { return Entry.Id == SelectedBone; });
	if (!Bone || Bone->bLocked)
	{
		Report(LOCTEXT("WeightBoneLocked", "Select an unlocked bone before painting weights."));
		return;
	}
	const FVoxelAssetPolygonHit Hit = ViewportWidget->PickPolygonSurface(InOrigin, InDirection);
	FTransform PartTransform;
	if (Hit.Part != Part->Id || !ViewportWidget->GetPartTransform(Part->Id, PartTransform))
	{
		return;
	}
	TSet<FGuid> LockedBones;
	for (const FAnimationAuthoringBone& Entry : Asset->Data.Bones)
	{
		if (Entry.bLocked)
		{
			LockedBones.Add(Entry.Id);
		}
	}
	PolygonWeightStroke = MakeUnique<FVoxelAssetPolygonWeightStroke>(Part->PolygonSurface, PartTransform, Part->Id, Bone->Id,
		MoveTemp(LockedBones), PolygonWeightBrushRadiusCm, WeightTarget, WeightStrength);
	bStroke = true;
	StrokeRevision = Asset->Revision;
	LastPolygonWeightPreviewAt = 0.0;
	bPolygonWeightPreviewPending = PolygonWeightStroke->Paint(Hit);
}

void FVoxelAssetToolkit::ContinuePolygonWeightStroke(const FVector& InOrigin, const FVector& InDirection)
{
	const FVoxelAssetPolygonHit Hit = ViewportWidget->PickPolygonSurface(InOrigin, InDirection);
	bPolygonWeightPreviewPending |= PolygonWeightStroke->Paint(Hit);
}

void FVoxelAssetToolkit::EndPolygonWeightStroke(bool bInCancel)
{
	TUniquePtr<FVoxelAssetPolygonWeightStroke> Stroke = MoveTemp(PolygonWeightStroke);
	bStroke = false;
	bPolygonWeightPreviewPending = false;
	if (!bInCancel && Asset && Asset->Revision == StrokeRevision && !Stroke->GetWeights().IsEmpty())
	{
		FVoxelAssetData CandidateData = Asset->Data;
		FVoxelAssetPart* Part = CandidateData.Parts.FindByPredicate([&Stroke](const FVoxelAssetPart& Entry) { return Entry.Id == Stroke->Part; });
		if (Part)
		{
			Stroke->Apply(Part->PolygonSurface);
			Stroke.Reset();
			FString Error;
			bool bCommitted = false;
			{
				TGuardValue<bool> Guard(bRefreshing, true);
				bCommitted = FVoxelAssetEditing::Commit(*Asset, StrokeRevision, CandidateData, LOCTEXT("PolygonWeightStroke", "Paint Vertex Weights"), Error);
			}
			if (bCommitted)
			{
				SaveRecovery();
				Refresh();
				return;
			}
			Report(Error);
		}
	}
	if (ViewportWidget)
	{
		ViewportWidget->RefreshWeights();
	}
}

void FVoxelAssetToolkit::BeginPolygonColorStroke(const FVector& InOrigin, const FVector& InDirection)
{
	if (bAnimationPreview)
	{
		Report(LOCTEXT("PolygonColorReferencePose", "Choose Paint again to return to the reference pose before painting."));
		return;
	}
	const FVoxelAssetPart* Part = FindPart();
	if (!Part || Part->bLocked || Part->PolygonSurface.Indices.IsEmpty())
	{
		Report(LOCTEXT("PolygonColorPart", "Select an unlocked polygon part before painting colors."));
		return;
	}
	const FVoxelAssetPalette* Palette = Asset->Data.Palette.FindByPredicate([this](const FVoxelAssetPalette& Entry) { return Entry.Id == SelectedPalette; });
	if (!Palette)
	{
		Report(LOCTEXT("PolygonColorMissingPalette", "Select a paint color in Tool Settings."));
		return;
	}
	const FVoxelAssetPolygonHit Hit = ViewportWidget->PickPolygonSurface(InOrigin, InDirection);
	FTransform Transform;
	if (Hit.Part != Part->Id || !ViewportWidget->GetPartTransform(Part->Id, Transform))
	{
		return;
	}
	PolygonColorStroke = MakeUnique<FVoxelAssetPolygonColorStroke>(Part->PolygonSurface, Transform, Part->Id,
		PolygonColorBrushRadiusCm, PolygonColorBrushStrength, Palette->Color);
	bStroke = true;
	StrokeRevision = Asset->Revision;
	LastPolygonColorPreviewAt = 0.0;
	bPolygonColorPreviewPending = PolygonColorStroke->Paint(Hit);
}

void FVoxelAssetToolkit::EndPolygonColorStroke(bool bInCancel)
{
	TUniquePtr<FVoxelAssetPolygonColorStroke> Stroke = MoveTemp(PolygonColorStroke);
	bStroke = false;
	bPolygonColorPreviewPending = false;
	if (!bInCancel && Asset && Asset->Revision == StrokeRevision && !Stroke->GetColors().IsEmpty())
	{
		FString Error;
		bool bCommitted;
		{
			TGuardValue<bool> Guard(bRefreshing, true);
			bCommitted = FVoxelAssetEditing::CommitPolygonColors(*Asset, StrokeRevision, Stroke->Part,
				Stroke->GetColors(), LOCTEXT("PolygonColorStroke", "Paint Vertex Colors"), Error);
		}
		if (bCommitted)
		{
			SaveRecovery();
			Refresh();
			if (ViewportWidget)
			{
				ViewportWidget->PreviewPolygonColors(Stroke->Part, Stroke->GetColors());
			}
			return;
		}
		Report(Error);
	}
	if (ViewportWidget)
	{
		ViewportWidget->RefreshWeights();
	}
}

#undef LOCTEXT_NAMESPACE

