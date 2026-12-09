#include "Common/Asset/AssetPoseImport.h"

#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "Asset/Creator/AssetCreationPlan.h"
#include "AssetRegistry/AssetData.h"
#include "Common/Animation/AnimationAuthoring.h"
#include "Common/Asset/AssetBuild.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Misc/PackageName.h"
#include "PropertyCustomizationHelpers.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetPoseImport"

namespace
{
	bool ReadFrame(const UAnimSequence& Animation, const USkeleton& Skeleton, TConstArrayView<FAnimationAuthoringBone> Bones,
		int32 Frame, FVoxelAssetPose& Pose, FText& Error)
	{
		if (Animation.GetSkeleton() != &Skeleton)
		{
			Error = FText::Format(LOCTEXT("WrongSkeleton", "The animation uses {0}. The current Build mesh requires {1}."),
			FText::FromString(GetPathNameSafe(Animation.GetSkeleton())), FText::FromString(Skeleton.GetPathName()));
			return false;
		}
		const IAnimationDataModel* Model = Animation.GetDataModel();
		if (!Model || Model->GetNumberOfKeys() == 0)
		{
			Error = LOCTEXT("NoAnimationData", "The animation has no editable frame data.");
			return false;
		}
		const FReferenceSkeleton& Reference = Skeleton.GetReferenceSkeleton();
		TMap<FGuid, FName> SourceNames;
		for (const FAnimationAuthoringBone& Bone : Bones)
		{
			SourceNames.Add(Bone.Id, Bone.Name);
		}
		TArray<FAnimationAuthoringTrack> Tracks;
		Tracks.Reserve(Bones.Num());
		for (const FAnimationAuthoringBone& Bone : Bones)
		{
			const int32 Index = Reference.FindRawBoneIndex(Bone.Name);
			if (Index == INDEX_NONE)
			{
				Error = FText::Format(LOCTEXT("MissingBone", "The Build Skeleton lacks {0}. Build the current model again."), FText::FromName(Bone.Name));
				return false;
			}
			const int32 Parent = Reference.GetRawParentIndex(Index);
			const FName ParentName = Parent == INDEX_NONE ? NAME_None : Reference.GetRawRefBoneInfo()[Parent].Name;
			if (ParentName != SourceNames.FindRef(Bone.Parent))
			{
				Error = FText::Format(LOCTEXT("WrongParent", "The parent of {0} differs from the Build Skeleton. Build the current model again."), FText::FromName(Bone.Name));
				return false;
			}
			const FTransform Local = Model->IsValidBoneTrackName(Bone.Name)
				? Model->GetBoneTrackTransform(Bone.Name, FFrameNumber(Frame)) : Reference.GetRawRefBonePose()[Index];
			if (!FAnimationAuthoring::IsFiniteTransform(Local))
			{
				Error = FText::Format(LOCTEXT("InvalidTransform", "The selected frame has an invalid transform for {0}."), FText::FromName(Bone.Name));
				return false;
			}
			FAnimationAuthoringTrack& Track = Tracks.AddDefaulted_GetRef();
			Track.Bone = Bone.Id;
			Track.Keys.AddDefaulted_GetRef().LocalTransform = Local;
		}
		Pose.Tracks = MoveTemp(Tracks);
		return true;
	}

	struct FPoseFramePicker
	{
		TWeakPtr<SWindow> Window;
		TStrongObjectPtr<USkeleton> Skeleton;
		TStrongObjectPtr<UAnimSequence> Animation;
		TArray<FAnimationAuthoringBone> Bones;
		FSoftObjectPath AnimationPath;
		FVoxelAssetPose Candidate;
		FText Error;
		TFunction<void(const FVoxelAssetPose&)> Preview;
		TFunction<void()> Restore;
		TFunction<bool(FVoxelAssetPose)> Import;
		int32 Frame = 0;
		int32 LastFrame = 0;
		bool bValid = false;
		bool bPreviewed = false;

		bool CanImport() const
		{
			return bValid && GEditor && !GEditor->PlayWorld && !GEditor->bIsSimulatingInEditor;
		}

		void UpdatePreview()
		{
			Error = FText::GetEmpty();
			bValid = Skeleton.IsValid() && Animation.IsValid() &&
				ReadFrame(*Animation.Get(), *Skeleton.Get(), Bones, Frame, Candidate, Error);
			if (CanImport())
			{
				Preview(Candidate);
				bPreviewed = true;
			}
			else if (bPreviewed)
			{
				Restore();
				bPreviewed = false;
			}
		}
	};
}

FAnimationAuthoringClip AssetPoseImport::MakePreviewClip(const FVoxelAssetPose& Pose)
{
	FAnimationAuthoringClip Clip;
	Clip.Id = Pose.Id;
	Clip.Name = Pose.Name;
	Clip.NumFrames = 1;
	Clip.Tracks = Pose.Tracks;
	return Clip;
}

void AssetPoseImport::AddMenuEntries(FMenuBuilder& Menu, bool bUsed, bool bCanImport, FSimpleDelegate Toggle, FSimpleDelegate Import)
{
	Menu.AddMenuEntry(bUsed ? LOCTEXT("UnusePose", "Unuse Pose") : LOCTEXT("UsePose", "Use Pose"),
		FText::GetEmpty(), FSlateIcon(), FUIAction(MoveTemp(Toggle)));
	Menu.AddMenuEntry(LOCTEXT("ImportAnimationFrame", "Import from UE Animation..."), FText::GetEmpty(), FSlateIcon(),
		FUIAction(MoveTemp(Import), FCanExecuteAction::CreateLambda([bCanImport] { return bCanImport; })));
}

void AssetPoseImport::CloseFramePicker(TWeakPtr<SWindow>& Picker)
{
	if (const TSharedPtr<SWindow> Window = Picker.Pin(); Window && FSlateApplication::IsInitialized())
	{
		Window->RequestDestroyWindow();
	}
}

void AssetPoseImport::OpenFramePicker(TWeakPtr<SWindow>& Picker, const UObject& Source, const FVoxelAssetBuild& Build, FGuid SourceId,
	TArray<FAnimationAuthoringBone> Bones, FVoxelAssetPose Pose, TFunction<void(const FVoxelAssetPose&)> Preview,
	TFunction<void()> Restore, TFunction<bool(FVoxelAssetPose)> Import)
{
	if (!GEditor || GEditor->PlayWorld || GEditor->bIsSimulatingInEditor)
	{
		return;
	}
	if (const TSharedPtr<SWindow> Existing = Picker.Pin())
	{
		Existing->BringToFront();
		return;
	}

	const TArray<FVoxelAssetProduct> Products = FAssetCreationPlan::GetSlotProducts(Source, {TEXT("SkeletalMesh")});
	const bool bHasMesh = Build.IsSavedFor(SourceId) && !Products.IsEmpty() &&
		FPackageName::DoesPackageExist(Products[0].Asset.GetLongPackageName());
	USkeletalMesh* Mesh = bHasMesh ? Cast<USkeletalMesh>(Products[0].Asset.TryLoad()) : nullptr;
	const TSharedRef<FPoseFramePicker> State = MakeShared<FPoseFramePicker>();
	State->Skeleton.Reset(Mesh ? Mesh->GetSkeleton() : nullptr);
	State->Bones = MoveTemp(Bones);
	State->Candidate = MoveTemp(Pose);
	State->Preview = MoveTemp(Preview);
	State->Restore = MoveTemp(Restore);
	State->Import = MoveTemp(Import);
	const bool bCanSelect = State->Skeleton.IsValid() && !State->Bones.IsEmpty();
	if (!bCanSelect)
	{
		State->Error = LOCTEXT("BuildFirst", "Build the current model and verify its Skeletal Mesh and Skeleton products before importing a pose.");
	}

	const auto SetFrame = [State](int32 Value)
	{
		const int32 NextFrame = FMath::Clamp(Value, 0, State->LastFrame);
		if (State->Frame != NextFrame)
		{
			State->Frame = NextFrame;
			State->UpdatePreview();
		}
	};
	FSlateApplication& Slate = FSlateApplication::Get();
	const TSharedPtr<SWindow> ParentWindow = Slate.GetActiveTopLevelRegularWindow();
	const FVector2D Position = ParentWindow ? FVector2D(ParentWindow->GetPositionInScreen()) + FVector2D(24.0, 72.0) : FVector2D::ZeroVector;
	const TSharedRef<SWindow> Window = SNew(SWindow).Title(LOCTEXT("Title", "Import Pose from UE Animation"))
		.AutoCenter(ParentWindow ? EAutoCenter::None : EAutoCenter::PreferredWorkArea).ScreenPosition(Position)
		.SizingRule(ESizingRule::Autosized).SupportsMaximize(false).SupportsMinimize(false);
	State->Window = Window;
	Picker = Window;
	Window->SetOnWindowClosed(FOnWindowClosed::CreateLambda([State](const TSharedRef<SWindow>&)
	{
		if (State->bPreviewed)
		{
			State->Restore();
		}
	}));
	Window->SetContent(
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().Padding(12, 10).AutoHeight()
		[
			SNew(SObjectPropertyEntryBox).AllowedClass(UAnimSequence::StaticClass()).AllowClear(true)
			.IsEnabled(bCanSelect)
			.ObjectPath_Lambda([State] { return State->AnimationPath.ToString(); })
			.OnObjectChanged_Lambda([State](const FAssetData& Asset)
			{
				State->AnimationPath = Asset.GetSoftObjectPath();
				State->Animation.Reset(Cast<UAnimSequence>(Asset.GetAsset()));
				const IAnimationDataModel* Model = State->Animation.IsValid() ? State->Animation->GetDataModel() : nullptr;
				State->LastFrame = Model ? FMath::Max(0, Model->GetNumberOfKeys() - 1) : 0;
				State->Frame = 0;
				State->UpdatePreview();
			})
		]
		+ SVerticalBox::Slot().Padding(12, 0).AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[SNew(STextBlock).Text(LOCTEXT("Frame", "Frame"))]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SSpinBox<int32>).MinValue(0).MaxValue_Lambda([State] { return State->LastFrame; })
				.MinSliderValue(0).MaxSliderValue_Lambda([State] { return State->LastFrame; })
				.Value_Lambda([State] { return State->Frame; }).IsEnabled_Lambda([State] { return State->LastFrame > 0; })
				.OnValueChanged_Lambda(SetFrame)
				.OnValueCommitted_Lambda([SetFrame](int32 Value, ETextCommit::Type) { SetFrame(Value); })
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8, 0, 0, 0)
			[
				SNew(STextBlock).Text_Lambda([State]
				{
					const IAnimationDataModel* Model = State->Animation.IsValid() ? State->Animation->GetDataModel() : nullptr;
					return Model ? FText::Format(LOCTEXT("Time", "{0} s"),
						FText::AsNumber(Model->GetFrameRate().AsSeconds(FFrameTime(FFrameNumber(State->Frame))))) : FText::GetEmpty();
				})
			]
		]
		+ SVerticalBox::Slot().Padding(12, 4).AutoHeight()
		[SNew(STextBlock).WrapTextAt(340.f).Text_Lambda([State] { return State->Error; })]
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(12, 8)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0, 0, 8, 0)
			[
				SNew(SButton).Text(LOCTEXT("Import", "Import")).IsEnabled_Lambda([State] { return State->CanImport(); })
				.OnClicked_Lambda([State]
				{
					if (State->CanImport())
					{
						State->Restore();
						State->bPreviewed = false;
						if (State->Import(State->Candidate))
						{
							CloseFramePicker(State->Window);
						}
						else
						{
							State->bValid = false;
							State->Error = LOCTEXT("TargetUnavailable", "The target pose is no longer editable with this Build. Close this window and open Import again.");
						}
					}
					return FReply::Handled();
				})
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SButton).Text(LOCTEXT("Cancel", "Cancel")).OnClicked_Lambda([State]
				{
					CloseFramePicker(State->Window);
					return FReply::Handled();
				})
			]
		]);
	if (ParentWindow)
	{
		Slate.AddWindowAsNativeChild(Window, ParentWindow.ToSharedRef());
	}
	else
	{
		Slate.AddWindow(Window);
	}
}

#undef LOCTEXT_NAMESPACE
