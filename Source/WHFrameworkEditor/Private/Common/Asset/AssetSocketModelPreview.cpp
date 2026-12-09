#include "Common/Asset/AssetSocketModelPreview.h"

#include "Asset/Creator/AssetCreationPlan.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Common/Asset/AssetAuthoringTypes.h"
#include "Common/Asset/AssetBuild.h"
#include "Common/Asset/AssetMeshSourceData.h"
#include "Components/PoseableMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "DragAndDrop/DecoratedDragDropOp.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "IDetailCustomization.h"
#include "IDetailsView.h"
#include "Misc/PackageName.h"
#include "PreviewScene.h"
#include "PropertyHandle.h"
#include "SDropTarget.h"
#include "Styling/AppStyle.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetSocketModelPreview"

namespace
{
	class FAssetBoneDrag final : public FDecoratedDragDropOp
	{
	public:
		DRAG_DROP_OPERATOR_TYPE(FAssetBoneDrag, FDecoratedDragDropOp)
		TWeakObjectPtr<const UObject> Source;
		FGuid Bone;

		static TSharedRef<FAssetBoneDrag> New(const UObject& Source, FGuid Bone, const FText& Name)
		{
			const TSharedRef<FAssetBoneDrag> Drag = MakeShared<FAssetBoneDrag>();
			Drag->Source = &Source;
			Drag->Bone = Bone;
			Drag->DefaultHoverText = Name;
			Drag->Construct();
			return Drag;
		}
	};

	class SAssetBoneDragHandle final : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SAssetBoneDragHandle) {}
			SLATE_ARGUMENT(TWeakObjectPtr<const UObject>, Source)
			SLATE_ARGUMENT(FGuid, Bone)
			SLATE_ARGUMENT(FText, Name)
		SLATE_END_ARGS()

		void Construct(const FArguments& Args)
		{
			Source = Args._Source;
			Bone = Args._Bone;
			Name = Args._Name;
			SetToolTipText(LOCTEXT("DragBone", "Drag this bone to a binding in Details."));
			SetCursor(EMouseCursor::GrabHand);
			ChildSlot
			[
				SNew(SBox).WidthOverride(18.f).HeightOverride(16.f).HAlign(HAlign_Center).VAlign(VAlign_Center)
				[SNew(SImage).Image(FAppStyle::GetBrush("Sequencer.SimpleView.DragHandleBoth")).Visibility(EVisibility::HitTestInvisible)]
			];
		}

		FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override
		{
			return Event.GetEffectingButton() == EKeys::LeftMouseButton
				? FReply::Handled().DetectDrag(SharedThis(this), EKeys::LeftMouseButton) : FReply::Unhandled();
		}

		FReply OnDragDetected(const FGeometry&, const FPointerEvent&) override
		{
			const UObject* Asset = Source.Get();
			return Asset ? FReply::Handled().BeginDragDrop(FAssetBoneDrag::New(*Asset, Bone, Name)) : FReply::Unhandled();
		}

	private:
		TWeakObjectPtr<const UObject> Source;
		FGuid Bone;
		FText Name;
	};

	class FSocketPreviewDetails final : public IDetailCustomization
	{
	public:
		FSocketPreviewDetails(const UScriptStruct* InSocketDetailsType, TAttribute<FGuid> InSelectedSocket,
			TWeakObjectPtr<const UObject> InSource, TAttribute<bool> InCanEdit, FAssetSocketModelPreview::FReadBones InReadBones,
			TFunction<FText(FGuid)> InReadStatus, TFunction<TArray<FName>(FGuid)> InReadModelSockets)
			: SocketDetailsType(InSocketDetailsType), SelectedSocket(InSelectedSocket), Source(InSource), CanEdit(InCanEdit),
			ReadBones(MoveTemp(InReadBones)), ReadStatus(MoveTemp(InReadStatus)), ReadModelSockets(MoveTemp(InReadModelSockets)) {}

		void CustomizeDetails(IDetailLayoutBuilder& Builder) override
		{
			const FGuid Socket = SelectedSocket.Get();
			if (!Socket.IsValid())
			{
				return;
			}
			Builder.EditCategory("Default", FText::GetEmpty(), ECategoryPriority::Important);
			if (ReadBones)
			{
				CustomizeBone(Builder);
			}
			CustomizeModelSocket(Builder, Socket);
			Builder.EditCategory("Socket").AddCustomRow(LOCTEXT("PreviewStatus", "Preview status"))
				.Visibility(TAttribute<EVisibility>::CreateLambda([Socket, ReadStatus = ReadStatus]
				{
					return ReadStatus(Socket).IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
				}))
				.WholeRowContent()
				[
					SNew(STextBlock).AutoWrapText(true)
					.Text_Lambda([Socket, ReadStatus = ReadStatus] { return ReadStatus(Socket); })
				];
		}

	private:
		void CustomizeModelSocket(IDetailLayoutBuilder& Builder, FGuid Socket)
		{
			const TSharedRef<IPropertyHandle> Property = Builder.GetProperty(
				GET_MEMBER_NAME_CHECKED(FVoxelAssetSocket, PreviewSocket), SocketDetailsType);
			IDetailPropertyRow* Row = Builder.EditDefaultProperty(Property);
			if (!Row)
			{
				return;
			}
			Row->CustomWidget()
			.NameContent()[Property->CreatePropertyNameWidget()]
			.ValueContent().MinDesiredWidth(180.f)
			[
				SNew(SComboButton)
				.IsEnabled(CanEdit)
				.ButtonContent()
				[
					SNew(STextBlock).Text_Lambda([Property]
					{
						FName Name;
						Property->GetValue(Name);
						return Name.IsNone() ? LOCTEXT("ModelOrigin", "None (Model Origin)") : FText::FromName(Name);
					})
				]
				.OnGetMenuContent_Lambda([Property, Socket, ReadModelSockets = ReadModelSockets]
				{
					FMenuBuilder Menu(true, nullptr);
					const auto Add = [&Menu, &Property](FName Name, const FText& Label)
					{
						Menu.AddMenuEntry(Label, FText::GetEmpty(), FSlateIcon(),
							FUIAction(FExecuteAction::CreateLambda([Property, Name] { Property->SetValue(Name); })));
					};
					Add(NAME_None, LOCTEXT("ModelOrigin", "None (Model Origin)"));
					for (const FName Name : ReadModelSockets(Socket))
					{
						Add(Name, FText::FromName(Name));
					}
					return Menu.MakeWidget();
				})
			];
		}

		void CustomizeBone(IDetailLayoutBuilder& Builder)
		{
			const TSharedRef<IPropertyHandle> Bone = Builder.GetProperty(
				GET_MEMBER_NAME_CHECKED(FVoxelAssetSocket, Bone), FVoxelAssetSocket::StaticStruct());
			IDetailPropertyRow* BoneRow = Builder.EditDefaultProperty(Bone);
			if (!BoneRow)
			{
				return;
			}
			const auto Bind = [Bone, CanEdit = CanEdit](FGuid Id)
			{
				return CanEdit.Get() && Bone->SetValueFromFormattedString(Id.ToString(EGuidFormats::Digits)) == FPropertyAccess::Success;
			};
			const auto Accept = [CanEdit = CanEdit, ReadBones = ReadBones](FGuid Id)
			{
				return CanEdit.Get() && ReadBones().ContainsByPredicate([Id](const FCharacterSourceBone& Entry) { return Id == Entry.Id; });
			};
			BoneRow->CustomWidget()
			.NameContent()[Bone->CreatePropertyNameWidget()]
			.ValueContent().MinDesiredWidth(180.f)
			[
				MakeAssetBoneDropTarget(Source,
					SNew(SComboButton).IsEnabled(CanEdit)
					.ButtonContent()
					[
						SNew(STextBlock).Text_Lambda([Bone, ReadBones = ReadBones]
						{
							TArray<void*> Values;
							Bone->AccessRawData(Values);
							const FGuid Id = Values.Num() == 1 && Values[0] ? *static_cast<const FGuid*>(Values[0]) : FGuid();
							if (!Id.IsValid())
							{
								return LOCTEXT("NoSocketBone", "None");
							}
							for (const FCharacterSourceBone& Entry : ReadBones())
							{
								if (Entry.Id == Id)
								{
									return FText::FromName(Entry.Name);
								}
							}
							return LOCTEXT("MissingSocketBone", "Missing Bone");
						})
					]
					.OnGetMenuContent_Lambda([ReadBones = ReadBones, Bind]
					{
						FMenuBuilder Menu(true, nullptr);
						const auto Add = [&Menu, &Bind](const FText& Label, FGuid Id)
						{
							Menu.AddMenuEntry(Label, FText::GetEmpty(), FSlateIcon(),
								FUIAction(FExecuteAction::CreateLambda([Bind, Id] { Bind(Id); })));
						};
						Add(LOCTEXT("ClearSocketBone", "None"), FGuid());
						for (const FCharacterSourceBone& Entry : ReadBones())
						{
							Add(FText::FromName(Entry.Name), Entry.Id);
						}
						return Menu.MakeWidget();
					}), Accept, Bind)
			];
		}

		const UScriptStruct* SocketDetailsType;
		TAttribute<FGuid> SelectedSocket;
		TWeakObjectPtr<const UObject> Source;
		TAttribute<bool> CanEdit;
		FAssetSocketModelPreview::FReadBones ReadBones;
		TFunction<FText(FGuid)> ReadStatus;
		TFunction<TArray<FName>(FGuid)> ReadModelSockets;
	};
}

TSharedRef<SWidget> MakeAssetBoneDragHandle(const UObject& Source, FGuid Bone, const FText& Name)
{
	return SNew(SAssetBoneDragHandle).Source(TWeakObjectPtr<const UObject>(&Source)).Bone(Bone).Name(Name);
}

TSharedRef<SWidget> MakeAssetBoneDropTarget(TWeakObjectPtr<const UObject> Source, TSharedRef<SWidget> Content,
	TFunction<bool(FGuid)> CanBind, TFunction<bool(FGuid)> Bind)
{
	const auto Accept = [Source, CanBind = MoveTemp(CanBind)](const FAssetBoneDrag& Drag)
	{
		return Source.IsValid() && Source.Get() == Drag.Source.Get() && Drag.Bone.IsValid() && CanBind(Drag.Bone);
	};
	return SNew(SDropTarget)
		.OnIsRecognized_Lambda([](TSharedPtr<FDragDropOperation> Operation)
		{
			return Operation && Operation->IsOfType<FAssetBoneDrag>();
		})
		.OnAllowDrop_Lambda([Accept](TSharedPtr<FDragDropOperation> Operation)
		{
			return Operation && Operation->IsOfType<FAssetBoneDrag>() && Accept(*StaticCastSharedPtr<FAssetBoneDrag>(Operation));
		})
		.OnDropped_Lambda([Accept, Bind = MoveTemp(Bind)](const FGeometry&, const FDragDropEvent& Event)
		{
			const TSharedPtr<FAssetBoneDrag> Drag = Event.GetOperationAs<FAssetBoneDrag>();
			return Drag && Accept(*Drag) && Bind(Drag->Bone) ? FReply::Handled() : FReply::Unhandled();
		})
		[Content];
}

FAssetSocketModelPreview::FAssetSocketModelPreview(FPreviewScene& InScene)
	: Scene(InScene)
{
}

FAssetSocketModelPreview::~FAssetSocketModelPreview()
{
	for (TPair<FGuid, FModel>& Entry : Models)
	{
		RemoveComponent(Entry.Value);
	}
}

void FAssetSocketModelPreview::BindSockets(UObject& Source, const TArray<FVoxelAssetSocket>& Sockets)
{
	AuthoringAsset = &Source;
	SourceSockets = &Sockets;
	SyncModels();
}

void FAssetSocketModelPreview::RegisterDetails(IDetailsView& Details, const UScriptStruct* SocketDetailsType, TAttribute<FGuid> SelectedSocket,
	TAttribute<bool> CanEdit, FReadBones ReadBones)
{
	const TWeakPtr<FAssetSocketModelPreview> Weak = AsShared();
	const TWeakObjectPtr<const UObject> Asset = AuthoringAsset.Get();
	Details.SetGenericLayoutDetailsDelegate(FOnGetDetailCustomizationInstance::CreateLambda([Weak, SocketDetailsType, SelectedSocket, CanEdit, Asset, ReadBones = MoveTemp(ReadBones)]
	{
		return MakeShared<FSocketPreviewDetails>(SocketDetailsType, SelectedSocket, Asset, CanEdit, ReadBones, [Weak](FGuid Socket)
		{
			const TSharedPtr<FAssetSocketModelPreview> Preview = Weak.Pin();
			const FModel* Model = Preview ? Preview->Models.Find(Socket) : nullptr;
			if (Model && Model->Component && !Model->SocketName.IsNone() && !Model->SocketInModel)
			{
				return FText::Format(LOCTEXT("MissingModelSocket", "Model socket {0} is unavailable. Preview uses the model origin."),
					FText::FromName(Model->SocketName));
			}
			return Model ? Model->Status : FText::GetEmpty();
		}, [Weak](FGuid Socket)
		{
			const TSharedPtr<FAssetSocketModelPreview> Preview = Weak.Pin();
			const FModel* Model = Preview ? Preview->Models.Find(Socket) : nullptr;
			return Model ? Model->SocketNames : TArray<FName>();
		});
	}));
}

void FAssetSocketModelPreview::RemoveComponent(FModel& Model)
{
	if (Model.Component)
	{
		Scene.RemoveComponent(Model.Component);
		Model.Component = nullptr;
	}
}

void FAssetSocketModelPreview::SyncModels()
{
	if (!AuthoringAsset.IsValid())
	{
		return;
	}
	TSet<FGuid> ActiveSockets;
	for (const FVoxelAssetSocket& Socket : *SourceSockets)
	{
		if (Socket.PreviewAsset.IsNull())
		{
			continue;
		}
		ActiveSockets.Add(Socket.Id);
		FModel& Model = Models.FindOrAdd(Socket.Id);
		const FSoftObjectPath& Path = Socket.PreviewAsset.ToSoftObjectPath();
		if (Model.SourcePath == Path)
		{
			if (Model.SocketName != Socket.PreviewSocket)
			{
				Model.SocketName = Socket.PreviewSocket;
				RefreshModelSocket(Model);
			}
			continue;
		}
		RemoveComponent(Model);
		Model = FModel();
		Model.SourcePath = Path;
		Model.SocketName = Socket.PreviewSocket;
		Model.Source.Reset(Socket.PreviewAsset.LoadSynchronous());
		RefreshModel(Model);
	}
	for (auto It = Models.CreateIterator(); It; ++It)
	{
		if (!ActiveSockets.Contains(It.Key()))
		{
			RemoveComponent(It.Value());
			It.RemoveCurrent();
		}
	}
}

void FAssetSocketModelPreview::RefreshModel(FModel& Model)
{
	const UObject* Source = Model.Source.Get();
	const UObjectAsset* Object = Cast<UObjectAsset>(Source);
	const UVoxelAsset* Voxel = Cast<UVoxelAsset>(Source);
	const FVoxelAssetBuild* Build = Object ? &Object->LastBuild : Voxel ? &Voxel->LastBuild : nullptr;
	const bool bSavedBuild = Build && Build->IsSavedFor(Object ? Object->Id : Voxel->Data.Id);
	if (bSavedBuild && Model.Component && Model.BuildId == Build->Id && Model.Product.IsValid() &&
		Model.Product.Get() == Model.ProductPath.ResolveObject() &&
		FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(Model.ProductPath, true).IsValid())
	{
		return;
	}
	static const TArray<FName> MeshKinds{TEXT("SkeletalMesh"), TEXT("CombinedStaticMesh"), TEXT("StaticMesh")};
	const TArray<FVoxelAssetProduct> Products = bSavedBuild
		? FAssetCreationPlan::GetSlotProducts(*Source, MeshKinds) : TArray<FVoxelAssetProduct>();
	const FSoftObjectPath ProductPath = Products.IsEmpty() ? FSoftObjectPath() : Products[0].Asset;
	const bool bProductExists = !ProductPath.IsNull() && FPackageName::DoesPackageExist(ProductPath.GetLongPackageName());
	if (bProductExists && Model.Component && Model.BuildId == Build->Id && ProductPath == Model.ProductPath &&
		Model.Product.IsValid() && Model.Product.Get() == ProductPath.ResolveObject())
	{
		return;
	}

	RemoveComponent(Model);
	Model.SocketNames.Reset();
	Model.SocketInModel.Reset();
	Model.ProductPath = ProductPath;
	Model.BuildId = bSavedBuild ? Build->Id : FGuid();
	Model.Product.Reset();
	if (!bProductExists)
	{
		Model.Status = !Object && !Voxel ? LOCTEXT("InvalidSource", "The selected Object or Voxel Asset could not be loaded.")
			: !bSavedBuild ? LOCTEXT("Unbuilt", "Build the selected asset to preview it.")
			: LOCTEXT("MissingProduct", "The current Build mesh is missing. Rebuild the selected asset.");
		return;
	}

	UObject* Asset = ProductPath.TryLoad();
	Model.Product = Asset;
	if (UStaticMesh* StaticMesh = Cast<UStaticMesh>(Asset))
	{
		UStaticMeshComponent* Component = NewObject<UStaticMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		Component->SetStaticMesh(StaticMesh);
		Model.Component = Component;
	}
	else if (USkeletalMesh* SkeletalMesh = Cast<USkeletalMesh>(Asset))
	{
		UPoseableMeshComponent* Component = NewObject<UPoseableMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
		Component->SetSkinnedAssetAndUpdate(SkeletalMesh);
		Model.Component = Component;
	}
	if (!Model.Component)
	{
		Model.Status = LOCTEXT("InvalidProduct", "The current Build mesh could not be loaded.");
		return;
	}

	Model.Status = FText::GetEmpty();
	Model.Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Model.Component->bSelectable = false;
	Model.Component->SetVisibility(false);
	Scene.AddComponent(Model.Component, FTransform::Identity);
	TArray<FComponentSocketDescription> Sockets;
	Model.Component->QuerySupportedSockets(Sockets);
	for (const FComponentSocketDescription& Socket : Sockets)
	{
		if (Socket.Type == EComponentSocketType::Socket)
		{
			Model.SocketNames.AddUnique(Socket.Name);
		}
	}
	Model.SocketNames.Sort(FNameLexicalLess());
	RefreshModelSocket(Model);
}

void FAssetSocketModelPreview::RefreshModelSocket(FModel& Model)
{
	Model.SocketInModel.Reset();
	if (Model.Component && Model.SocketNames.Contains(Model.SocketName))
	{
		Model.SocketInModel = Model.Component->GetSocketTransform(Model.SocketName, RTS_Component);
	}
}

void FAssetSocketModelPreview::Update(TFunctionRef<TOptional<FTransform>(FGuid)> ResolveSocket)
{
	const double Now = FPlatformTime::Seconds();
	const bool bRefresh = Now >= NextRefreshTime;
	if (bRefresh)
	{
		NextRefreshTime = Now + 0.5;
		SyncModels();
	}
	for (TPair<FGuid, FModel>& Entry : Models)
	{
		FModel& Model = Entry.Value;
		if (bRefresh)
		{
			RefreshModel(Model);
		}
		if (Model.Component)
		{
			const TOptional<FTransform> Transform = ResolveSocket(Entry.Key);
			if (Transform)
			{
				FTransform World = Transform.GetValue();
				if (Model.SocketInModel)
				{
					const FTransform& Anchor = Model.SocketInModel.GetValue();
					// 求组件的变换，让模型挂点的位置和方向与目标插槽重合。
					const FQuat Rotation = World.GetRotation() * Anchor.GetRotation().Inverse();
					const FVector Scale = World.GetScale3D() * FTransform::GetSafeScaleReciprocal(Anchor.GetScale3D());
					World = FTransform(Rotation, World.GetLocation() - Rotation.RotateVector(Scale * Anchor.GetLocation()), Scale);
				}
				if (!Model.Component->GetComponentTransform().Equals(World))
				{
					Model.Component->SetWorldTransform(World);
				}
			}
			if (Model.Component->IsVisible() != Transform.IsSet())
			{
				Model.Component->SetVisibility(Transform.IsSet());
			}
		}
	}
}

bool FAssetSocketModelPreview::WithModelsHidden(TFunctionRef<bool()> Capture) const
{
	TArray<UMeshComponent*> VisibleModels;
	for (const TPair<FGuid, FModel>& Entry : Models)
	{
		if (Entry.Value.Component && Entry.Value.Component->IsVisible())
		{
			VisibleModels.Add(Entry.Value.Component);
			Entry.Value.Component->SetVisibility(false);
		}
	}
	const bool bCaptured = Capture();
	for (UMeshComponent* Component : VisibleModels)
	{
		Component->SetVisibility(true);
	}
	return bCaptured;
}

#undef LOCTEXT_NAMESPACE
