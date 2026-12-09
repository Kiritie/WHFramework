#include "Common/Asset/SAssetAuthoringDetailsPanel.h"

#include "Common/Asset/AssetAuthoringBuildReferenceProperties.h"
#include "Common/Asset/AssetBuild.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "ContentBrowserModule.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "IDetailGroup.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailCustomization.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "IDetailPropertyRow.h"
#include "IDetailsView.h"
#include "IAssetTools.h"
#include "IContentBrowserSingleton.h"
#include "IPropertyTypeCustomization.h"
#include "IStructureDataProvider.h"
#include "Layout/Children.h"
#include "Misc/PackageName.h"
#include "Misc/NamePermissionList.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyHandle.h"
#include "Styling/CoreStyle.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetAuthoringDetailsPanel"

namespace
{
	// Structure details in UE 5.9 owns its external scrollbar and ignores the one in FDetailsViewArgs.
	// Both native views reserve the engine's own gutter when their scrollbar reports visible.
	bool ReserveDetailsScrollbar(SWidget& Widget)
	{
		if (Widget.GetType() == TEXT("SScrollBar") && static_cast<SScrollBar&>(Widget).GetOrientation() == Orient_Vertical)
		{
			static_cast<SScrollBar&>(Widget).SetScrollbarDisabledVisibility(EVisibility::Visible);
			return true;
		}
		FChildren* Children = Widget.GetChildren();
		// The outer tree's scrollbar is in the last overlay slot, after the tree and its rows.
		for (int32 Index = Children ? Children->Num() - 1 : -1; Index >= 0; --Index)
		{
			if (ReserveDetailsScrollbar(Children->GetChildAt(Index).Get())) return true;
		}
		return false;
	}

	void SetReadOnlyValue(FDetailWidgetRow& Row, const TSharedRef<IPropertyHandle>& Property, const FText& Name,
		TAttribute<FText> Value)
	{
		Row.NameContent()[Property->CreatePropertyNameWidget(Name)]
			.ValueContent().HAlign(HAlign_Fill).MaxDesiredWidth(TOptional<float>())
			[
				SNew(SEditableTextBox).IsReadOnly(true).SelectAllTextWhenFocused(true)
				.Font(IDetailLayoutBuilder::GetDetailFont()).Text(Value)
			];
		Row.OverrideResetToDefault(FResetToDefaultOverride::Hide());
		Row.ResetToDefaultContent()[SNullWidget::NullWidget];
		Row.PasteAction(FUIAction(FExecuteAction::CreateLambda([] {}), FCanExecuteAction::CreateLambda([] { return false; })));
	}

	class FAssetAuthoringGuidCustomization final : public IPropertyTypeCustomization
	{
	public:
		void CustomizeHeader(TSharedRef<IPropertyHandle> Property, FDetailWidgetRow& Row,
			IPropertyTypeCustomizationUtils&) override
		{
			const FText Name = Property->GetProperty()->GetFName() == TEXT("Parent") ? LOCTEXT("ParentId", "Parent ID") : FText::GetEmpty();
			SetReadOnlyValue(Row, Property, Name, TAttribute<FText>::CreateLambda([Property]
			{
				void* Value = nullptr;
				const FPropertyAccess::Result Result = Property->GetValueData(Value);
				if (Result == FPropertyAccess::MultipleValues) return LOCTEXT("MultipleGuidValues", "Multiple Values");
				return Result == FPropertyAccess::Success && Value
					? FText::FromString(static_cast<const FGuid*>(Value)->ToString(EGuidFormats::DigitsWithHyphens)) : FText::GetEmpty();
			}));
		}

		void CustomizeChildren(TSharedRef<IPropertyHandle>, IDetailChildrenBuilder&, IPropertyTypeCustomizationUtils&) override {}
	};

	class FAssetMeshLODLevelCustomization final : public IPropertyTypeCustomization
	{
	public:
		void CustomizeHeader(TSharedRef<IPropertyHandle> Property, FDetailWidgetRow& Row,
			IPropertyTypeCustomizationUtils&) override
		{
			const int32 Index = Property->GetIndexInArray();
			const FText Name = Index == INDEX_NONE ? FText::GetEmpty() :
				FText::Format(LOCTEXT("NumberedLOD", "LOD {0}"), FText::AsNumber(Index + 1));
			Row.NameContent()[Property->CreatePropertyNameWidget(Name)]
				.ValueContent()[Property->CreatePropertyValueWidget()];
		}

		void CustomizeChildren(TSharedRef<IPropertyHandle> Property, IDetailChildrenBuilder& Children,
			IPropertyTypeCustomizationUtils&) override
		{
			for (const FName Name : {GET_MEMBER_NAME_CHECKED(FAssetMeshLODLevel, TriangleRatio), GET_MEMBER_NAME_CHECKED(FAssetMeshLODLevel, ScreenSize)})
			{
				if (const TSharedPtr<IPropertyHandle> Field = Property->GetChildHandle(Name)) Children.AddProperty(Field.ToSharedRef());
			}
		}
	};

	TSharedRef<SWidget> MakeBuildReferenceValue(const FSoftObjectPath& Path, const TSharedPtr<IPropertyHandle>& Asset = nullptr, bool bAvailable = true)
	{
		const bool bValidReference = bAvailable && Path.IsValid();
		const FString Folder = FPackageName::GetLongPackagePath(Path.GetLongPackageName());
		const TSharedRef<FPathPermissionList> FolderPermissions =
			FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get().GetFolderPermissionList();
		const TSharedRef<SWidget> BrowseButton = PropertyCustomizationHelpers::MakeBrowseButton(FSimpleDelegate::CreateLambda([Path]
		{
			IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
			const FAssetData AssetData = Registry.GetAssetByObjectPath(Registry.GetRedirectedObjectPath(Path));
			if (AssetData.IsValid())
			{
				FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser").Get()
					.SyncBrowserToAssets(TArray<FAssetData>{AssetData});
			}
		}));
		BrowseButton->SetVisibility(TAttribute<EVisibility>::CreateLambda([bValidReference, FolderPermissions, Folder]
		{
			return bValidReference && FolderPermissions->PassesStartsWithFilter(Folder)
				? EVisibility::Visible : EVisibility::Collapsed;
		}));
		return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
		[
			SNew(SObjectPropertyEntryBox)
			.PropertyHandle(Asset)
			.ObjectPath(Path.ToString())
			.DisplayThumbnail(false)
			.DisplayBrowse(false)
			.DisplayUseSelected(false)
			.EnableContentPicker(false)
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			BrowseButton
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.0f, 0.0f, 0.0f, 0.0f)
		[
			PropertyCustomizationHelpers::MakeEditButton(FSimpleDelegate::CreateLambda([Path]
			{
				if (UAssetEditorSubsystem* AssetEditor = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr)
				{
					AssetEditor->OpenEditorForAsset(Path);
				}
			}), LOCTEXT("OpenBuildProduct", "Open Asset"), bValidReference)
		];
	}

	class FAssetAuthoringBuildReferenceCustomization final : public IPropertyTypeCustomization
	{
	public:
		void CustomizeHeader(TSharedRef<IPropertyHandle> Struct, FDetailWidgetRow& Row,
			IPropertyTypeCustomizationUtils&) override
		{
			const TSharedPtr<IPropertyHandle> Asset = Struct->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAssetAuthoringBuildReference, Asset));
			FString AssetReference;
			if (Asset)
			{
				Asset->GetValueAsFormattedString(AssetReference);
			}
			const FSoftObjectPath Path(FPackageName::ExportTextPathToObjectPath(AssetReference));
			Row.NameContent()[Struct->CreatePropertyNameWidget()]
				.ValueContent()
				.HAlign(HAlign_Fill)
				.MaxDesiredWidth(TOptional<float>())
				[MakeBuildReferenceValue(Path, Asset)];
		}

		void CustomizeChildren(TSharedRef<IPropertyHandle>, IDetailChildrenBuilder&, IPropertyTypeCustomizationUtils&) override {}
	};

	FText GetBuildReferenceTypeName(FName Kind, bool bArray)
	{
		if (Kind == TEXT("Animation")) return LOCTEXT("Animations", "Animations");
		if (Kind == TEXT("Material")) return LOCTEXT("Materials", "Materials");
		if (Kind == TEXT("Texture")) return LOCTEXT("Textures", "Textures");
		if (Kind == TEXT("PartMesh")) return LOCTEXT("PartMeshes", "Meshes");
		if (Kind == TEXT("SkeletalMesh")) return bArray ? LOCTEXT("SkeletalMeshes", "Skeletal Meshes") : LOCTEXT("SkeletalMesh", "Skeletal Mesh");
		if (Kind == TEXT("StaticMesh")) return bArray ? LOCTEXT("StaticMeshes", "Static Meshes") : LOCTEXT("StaticMesh", "Static Mesh");
		if (Kind == TEXT("CombinedStaticMesh")) return bArray ? LOCTEXT("CombinedMeshes", "Combined Meshes") : LOCTEXT("CombinedMesh", "Combined Mesh");
		if (Kind == TEXT("IKRig")) return bArray ? LOCTEXT("IKRigs", "IK Rigs") : LOCTEXT("IKRig", "IK Rig");
		if (Kind == TEXT("Retargeter")) return bArray ? LOCTEXT("IKRetargeters", "IK Retargeters") : LOCTEXT("IKRetargeter", "IK Retargeter");
		if (Kind == TEXT("Skeleton")) return bArray ? LOCTEXT("Skeletons", "Skeletons") : LOCTEXT("Skeleton", "Skeleton");
		if (Kind == TEXT("PhysicsAsset")) return bArray ? LOCTEXT("PhysicsAssets", "Physics Assets") : LOCTEXT("PhysicsAsset", "Physics Asset");
		if (Kind == TEXT("PoseAsset")) return bArray ? LOCTEXT("PoseAssets", "Pose Assets") : LOCTEXT("PoseAsset", "Pose Asset");
		if (Kind == TEXT("Icon")) return bArray ? LOCTEXT("Icons", "Icons") : LOCTEXT("Icon", "Icon");
		const FText Type = FText::FromString(FName::NameToDisplayString(Kind.ToString(), false));
		return bArray ? FText::Format(LOCTEXT("ProductTypeAssets", "{0} Assets"), Type) : Type;
	}
}

void SAssetAuthoringDetailsPanel::Construct(const FArguments& InArgs)
{
	TSharedRef<SWidget> Body = InArgs._Body.IsValid() ? InArgs._Body.ToSharedRef() : SNullWidget::NullWidget;
	if (InArgs._ScrollBody)
	{
		Body = SNew(SScrollBox) + SScrollBox::Slot()[Body];
	}

	const TAttribute<FText> Heading = InArgs._Heading;
	const TAttribute<FText> HeadingInfo = InArgs._HeadingInfo;
	if (InArgs._Preview.IsValid())
	{
		SAssignNew(Preview, SBox)
			.Clipping(EWidgetClipping::ClipToBounds)
			.Visibility(EVisibility::Collapsed)
			[InArgs._Preview.ToSharedRef()];
		const TSharedRef<SWidget> PreviewWidget = Preview.ToSharedRef();
		Body = SNew(SSplitter)
			.Orientation(Orient_Vertical)
			.PhysicalSplitterHandleSize(3.0f)
			.HitDetectionSplitterHandleSize(8.0f)
			+ SSplitter::Slot()
			.Value(0.28f)
			.MinSize(104.0f)
			[PreviewWidget]
			+ SSplitter::Slot()
			.Value(0.72f)
			.MinSize(128.0f)
			[Body];
	}
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBox).Padding(FMargin(8.0f, 6.0f))
			.Visibility_Lambda([Heading] { return Heading.Get(FText::GetEmpty()).IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
				[SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Bold", 11)).Text(Heading)]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					.Text_Lambda([HeadingInfo] { return HeadingInfo.Get(FText::GetEmpty()); })
					.Visibility_Lambda([HeadingInfo]
					{
						return HeadingInfo.Get(FText::GetEmpty()).IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible;
					})
				]
			]
		]
		+ SVerticalBox::Slot().FillHeight(1.0f)
		[Body]
		+ SVerticalBox::Slot().AutoHeight()
		[InArgs._Footer.IsValid() ? InArgs._Footer.ToSharedRef() : SNullWidget::NullWidget]
	];
}

void SAssetAuthoringDetailsPanel::SetPreviewVisible(bool bVisible)
{
	if (Preview)
	{
		Preview->SetVisibility(bVisible ? EVisibility::Visible : EVisibility::Collapsed);
	}
}

TSharedRef<IDetailsView> SAssetAuthoringDetailsPanel::CreateDetailsView()
{
	FDetailsViewArgs Args;
	Args.bAllowSearch = true;
	Args.bHideSelectionTip = true;
	TSharedRef<IDetailsView> Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(Args);
	RegisterIdentityType(*Details);
	RegisterBuildReferenceType(*Details);
	Details->RegisterInstancedCustomPropertyTypeLayout(FAssetMeshLODLevel::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([] { return MakeShared<FAssetMeshLODLevelCustomization>(); }));
	return Details;
}

TSharedRef<IDetailsView> SAssetAuthoringDetailsPanel::CreateLODSettingsView(UObject& Options)
{
	class FLODSettingsDetails final : public IDetailCustomization
	{
	public:
		virtual void CustomizeDetails(IDetailLayoutBuilder& Builder) override
		{
			AddLODSettings(Builder, Builder.GetProperty(TEXT("LOD")));
		}
	};
	TSharedRef<IDetailsView> Details = CreateDetailsView();
	Details->RegisterInstancedCustomPropertyLayout(Options.GetClass(), FOnGetDetailCustomizationInstance::CreateLambda([]
	{
		return MakeShared<FLODSettingsDetails>();
	}));
	Details->SetObject(&Options);
	return Details;
}

void SAssetAuthoringDetailsPanel::AddIconFraming(IDetailLayoutBuilder& Builder, IDetailCategoryBuilder& Icon,
	const TSharedRef<IPropertyHandle>& Framing)
{
	if (!Framing->IsValidHandle()) return;
	Builder.HideProperty(Framing);
	IDetailGroup& Group = Icon.AddGroup(NAME_None, Framing->GetPropertyDisplayName(), false, false);
	uint32 FieldCount = 0;
	Framing->GetNumChildren(FieldCount);
	for (uint32 Index = 0; Index < FieldCount; ++Index)
	{
		if (const TSharedPtr<IPropertyHandle> Field = Framing->GetChildHandle(Index))
		{
			Group.AddPropertyRow(Field.ToSharedRef());
		}
	}
}

void SAssetAuthoringDetailsPanel::AddLODSettings(IDetailLayoutBuilder& Builder, const TSharedRef<IPropertyHandle>& Settings,
	IDetailCategoryBuilder* Build)
{
	if (!Settings->IsValidHandle()) return;
	Builder.HideProperty(Settings);
	const FText LODTitle = LOCTEXT("LOD", "LOD");
	const FText BudgetTitle = LOCTEXT("LODBudgetAnalysis", "Budget Analysis");
	// Unnamed groups start collapsed instead of restoring the editor's stored expansion state.
	IDetailGroup* LODGroup = Build ? &Build->AddGroup(NAME_None, LODTitle, false, false) : nullptr;
	IDetailGroup* BudgetGroup = nullptr;
	const auto AddField = [&](const TSharedPtr<IPropertyHandle>& Field, bool bBudget)
	{
		if (!Field || !Field->IsValidHandle()) return;
		if (Build)
		{
			if (bBudget && !BudgetGroup) BudgetGroup = &Build->AddGroup(TEXT("LODBudgetAnalysis"), BudgetTitle);
			(bBudget ? *BudgetGroup : *LODGroup).AddPropertyRow(Field.ToSharedRef());
		}
		else if (bBudget)
		{
			Builder.EditCategory(TEXT("BudgetAnalysis"), BudgetTitle).AddProperty(Field);
		}
		else
		{
			Builder.EditCategory(TEXT("LOD"), LODTitle, ECategoryPriority::Important).AddProperty(Field);
		}
	};
	AddField(Settings->GetChildHandle(GET_MEMBER_NAME_CHECKED(FAssetMeshLODSettings, Levels)), false);
	for (const FName Field : {FName(TEXT("ExpectedInstances")), FName(TEXT("TriangleBudget")), FName(TEXT("SectionBudget"))})
	{
		AddField(Settings->GetChildHandle(Field), true);
	}
}

void SAssetAuthoringDetailsPanel::RegisterIdentityType(IDetailsView& Details)
{
	ReserveDetailsScrollbar(Details);
	Details.RegisterInstancedCustomPropertyTypeLayout(TBaseStructure<FGuid>::Get()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([] { return MakeShared<FAssetAuthoringGuidCustomization>(); }));
}

void SAssetAuthoringDetailsPanel::SetReadOnlyTextRow(IDetailPropertyRow& Row)
{
	const TSharedPtr<IPropertyHandle> Property = Row.GetPropertyHandle();
	if (!Property || !Property->IsValidHandle()) return;
	SetReadOnlyValue(Row.CustomWidget(), Property.ToSharedRef(), FText::GetEmpty(), TAttribute<FText>::CreateLambda([Property]
	{
		FString Value;
		return Property->GetValue(Value) == FPropertyAccess::Success ? FText::FromString(Value) : FText::GetEmpty();
	}));
}

bool SAssetAuthoringDetailsPanel::IsGuidProperty(const FProperty& Property)
{
	const FStructProperty* Struct = CastField<FStructProperty>(&Property);
	return Struct && Struct->Struct == TBaseStructure<FGuid>::Get();
}

TSharedRef<SWidget> SAssetAuthoringDetailsPanel::MakeAssetReferenceValue(const FSoftObjectPath& Path, bool bAvailable)
{
	return MakeBuildReferenceValue(Path, nullptr, bAvailable);
}

void SAssetAuthoringDetailsPanel::RegisterBuildReferenceType(IDetailsView& Details)
{
	Details.RegisterInstancedCustomPropertyTypeLayout(FAssetAuthoringBuildReference::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([] { return MakeShared<FAssetAuthoringBuildReferenceCustomization>(); }));
}

bool SAssetAuthoringDetailsPanel::IsIdentityProperty(const FPropertyAndParent& Entry)
{
	const auto IsIdentity = [](const FProperty& Property)
	{
		const FName Name = Property.GetFName();
		return Name == TEXT("Id") || Name == TEXT("Parent") || Name == TEXT("SourceId") || Name == TEXT("DuplicateId");
	};
	if (IsIdentity(Entry.Property))
	{
		return true;
	}
	for (const FProperty* Parent : Entry.ParentProperties)
	{
		if (Parent && IsIdentity(*Parent))
		{
			return true;
		}
	}
	return false;
}

FAssetBuildReferenceStatus::FAssetBuildReferenceStatus()
{
	IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
	UpdatedOnDiskHandle = Registry.OnAssetUpdatedOnDisk().AddRaw(this, &FAssetBuildReferenceStatus::Invalidate);
	RemovedHandle = Registry.OnAssetRemoved().AddRaw(this, &FAssetBuildReferenceStatus::Invalidate);
}

FAssetBuildReferenceStatus::~FAssetBuildReferenceStatus()
{
	if (const FAssetRegistryModule* Module = FModuleManager::GetModulePtr<FAssetRegistryModule>("AssetRegistry"))
	{
		if (IAssetRegistry* Registry = Module->TryGet())
		{
			Registry->OnAssetUpdatedOnDisk().Remove(UpdatedOnDiskHandle);
			Registry->OnAssetRemoved().Remove(RemovedHandle);
		}
	}
}

void FAssetBuildReferenceStatus::Invalidate(const FAssetData& Asset)
{
	if (SavedDependencies.Contains(Asset.PackageName))
	{
		SavedStatus.Reset();
	}
}

void FAssetBuildReferenceStatus::RequestRefresh(bool bReuseSavedStatus)
{
	bReuseOnRefresh = bReuseSavedStatus;
}

bool FAssetBuildReferenceStatus::IsCurrent(const UObject& Source, const FString& BuildFingerprint,
	TFunctionRef<FString()> ReadFingerprint)
{
	const bool bReuse = bReuseOnRefresh;
	bReuseOnRefresh = false;
	const UPackage* Package = Source.GetOutermost();
	if (Package->IsDirty())
	{
		return false;
	}
	const FIoHash PackageHash = Package->GetSavedHash();
	// 只在插槽事务回到已验证的保存版本时复用 Build 状态。
	if (bReuse && SavedStatus && !PackageHash.IsZero() && SavedPackageHash == PackageHash &&
		SavedBuildFingerprint == BuildFingerprint)
	{
		return SavedStatus.GetValue();
	}
	SavedDependencies.Reset();
	IAssetRegistry& Registry = FAssetRegistryModule::GetRegistry();
	TArray<FName> PendingPackages{Package->GetFName()};
	while (!PendingPackages.IsEmpty())
	{
		const FName PackageName = PendingPackages.Pop(EAllowShrinking::No);
		bool bVisited = false;
		SavedDependencies.Add(PackageName, &bVisited);
		if (!bVisited)
		{
			TArray<FName> Dependencies;
			Registry.GetDependencies(PackageName, Dependencies, UE::AssetRegistry::EDependencyCategory::Package);
			PendingPackages.Append(MoveTemp(Dependencies));
		}
	}
	SavedPackageHash = PackageHash;
	SavedBuildFingerprint = BuildFingerprint;
	SavedStatus = BuildFingerprint == ReadFingerprint();
	return SavedStatus.GetValue();
}

void SAssetAuthoringDetailsPanel::AddBuildReferences(IDetailCategoryBuilder& Category, const FVoxelAssetBuild& Build,
	const FGuid& SourceId, TFunctionRef<bool()> IsCurrent, TFunctionRef<FText(const FVoxelAssetProduct&)> GetProductName,
	bool bHidePartMeshes)
{
	IDetailGroup& References = Category.AddGroup(NAME_None, LOCTEXT("BuildReferences", "References"), false, false);
	if (!Build.IsSavedFor(SourceId))
	{
		References.AddWidgetRow().FilterString(LOCTEXT("BuildRequiredFilter", "Build")).WholeRowContent()
			[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text(LOCTEXT("BuildRequired", "Build the current source to view its products."))];
		return;
	}
	if (!IsCurrent())
	{
		References.AddWidgetRow().FilterString(LOCTEXT("BuildOutOfDateFilter", "Build")).WholeRowContent()
			[SNew(STextBlock).Font(IDetailLayoutBuilder::GetDetailFont()).Text(LOCTEXT("BuildOutOfDate", "Showing the last build. Build again to update these references."))];
	}
	TMap<FName, TArray<const FVoxelAssetProduct*>> Groups;
	for (const FVoxelAssetProduct& Product : Build.Products)
	{
		if (bHidePartMeshes && Product.Kind == TEXT("PartMesh"))
		{
			continue;
		}
		const FName GroupKind = Product.Kind == TEXT("RuntimeIKRig") ? FName(TEXT("IKRig")) : Product.Kind;
		Groups.FindOrAdd(GroupKind).Add(&Product);
	}
	TArray<FName> Kinds;
	Groups.GetKeys(Kinds);
	const TArray<FName> PreferredOrder{
		TEXT("SkeletalMesh"), TEXT("StaticMesh"), TEXT("CombinedStaticMesh"), TEXT("PartMesh"),
		TEXT("Skeleton"), TEXT("PhysicsAsset"), TEXT("IKRig"), TEXT("Retargeter"),
		TEXT("Animation"), TEXT("PoseAsset"), TEXT("Material"), TEXT("Texture"), TEXT("Icon")
	};
	const auto Rank = [&PreferredOrder](FName Kind)
	{
		const int32 Index = PreferredOrder.IndexOfByKey(Kind);
		return Index == INDEX_NONE ? MAX_int32 : Index;
	};
	Kinds.Sort([&Rank](FName A, FName B)
	{
		const int32 RankA = Rank(A);
		const int32 RankB = Rank(B);
		return RankA == RankB ? A.LexicalLess(B) : RankA < RankB;
	});
	IDetailGroup* MeshLODs = nullptr;
	TArray<IDetailGroup*> MeshLODLevels;
	for (const FName Kind : Kinds)
	{
		const TArray<const FVoxelAssetProduct*>& Products = Groups.FindChecked(Kind);
		const bool bArray = Products.Num() > 1 || Kind == TEXT("PartMesh") || Kind == TEXT("Material") || Kind == TEXT("Animation") || Kind == TEXT("Texture");
		const auto Data = MakeShared<FStructOnScope>(FAssetAuthoringBuildReferenceProperties::StaticStruct());
		auto& Fields = *reinterpret_cast<FAssetAuthoringBuildReferenceProperties*>(Data->GetStructMemory());
		const FName Property = bArray
			? GET_MEMBER_NAME_CHECKED(FAssetAuthoringBuildReferenceProperties, Assets)
			: GET_MEMBER_NAME_CHECKED(FAssetAuthoringBuildReferenceProperties, Asset);
		if (bArray)
		{
			Fields.Assets.Reserve(Products.Num());
			for (const FVoxelAssetProduct* Product : Products)
			{
				Fields.Assets.Add({TSoftObjectPtr<UObject>(Product->Asset)});
			}
		}
		else
		{
			Fields.Asset.Asset = TSoftObjectPtr<UObject>(Products[0]->Asset);
		}
		IDetailPropertyRow& Row = References.AddExternalStructureProperty(
			MakeShared<FStructOnScopeStructureDataProvider>(Data), Property, EPropertyLocation::Default,
			FAddPropertyParams().UniqueId(Kind));
		Row.DisplayName(GetBuildReferenceTypeName(Kind, bArray));
		const TSharedPtr<IPropertyHandle> Handle = Row.GetPropertyHandle();
		if (bArray && Handle)
		{
			const TSharedPtr<IPropertyHandleArray> Elements = Handle->AsArray();
			for (int32 Index = 0; Elements && Index < Products.Num(); ++Index)
			{
				const TSharedRef<IPropertyHandle> Element = Elements->GetElement(Index);
				if (Element->IsValidHandle())
				{
					const FVoxelAssetProduct& Product = *Products[Index];
					FText Name = Product.SourceName.IsNone() ? GetProductName(Product) : FText::FromName(Product.SourceName);
					if (Name.IsEmpty() && Kind == TEXT("IKRig"))
					{
						Name = Product.Kind == TEXT("RuntimeIKRig") ? LOCTEXT("RuntimeRig", "Runtime") : LOCTEXT("RetargetRig", "Retarget");
					}
					const FText ArrayIndex = FText::AsNumber(Index);
					Element->SetPropertyDisplayName(Name.IsEmpty()
						? FText::Format(LOCTEXT("IndexOnly", "[{0}]"), ArrayIndex)
						: FText::Format(LOCTEXT("Index", "[{0}] {1}"), ArrayIndex, Name));
				}
			}
		}
		if (Kind == TEXT("SkeletalMesh") || Kind == TEXT("StaticMesh") || Kind == TEXT("CombinedStaticMesh") || Kind == TEXT("PartMesh"))
		{
			for (const FVoxelAssetProduct* Product : Products)
			{
				// UE stores LODs inside the built mesh package. Read its registry metadata without loading the mesh.
				const FAssetData Mesh = FAssetRegistryModule::GetRegistry().GetAssetByObjectPath(Product->Asset, false, false);
				int32 LODCount = 0;
				if (!Mesh.GetTagValue(TEXT("LODs"), LODCount))
				{
					const UObject* Loaded = Product->Asset.ResolveObject();
					if (const USkeletalMesh* Skeletal = Cast<USkeletalMesh>(Loaded)) LODCount = Skeletal->GetLODNum();
					else if (const UStaticMesh* Static = Cast<UStaticMesh>(Loaded)) LODCount = Static->GetNumLODs();
				}
				if (LODCount < 1) continue;
				if (!MeshLODs)
				{
					MeshLODs = &References.AddGroup(TEXT("MeshLODs"), LOCTEXT("MeshLODs", "Mesh LODs"));
					MeshLODs->SetToolTip(LOCTEXT("EmbeddedLODs", "These levels are embedded in the corresponding built mesh asset."));
				}
				const FText SourceName = Product->SourceName.IsNone() ? GetProductName(*Product) : FText::FromName(Product->SourceName);
				FText Label = LOCTEXT("PrimaryMeshLODLabel", "Primary Mesh");
				if (Kind == TEXT("CombinedStaticMesh"))
				{
					Label = LOCTEXT("CombinedMeshLODLabel", "Combined Mesh");
				}
				else if (Kind == TEXT("PartMesh"))
				{
					Label = SourceName.IsEmpty() ? LOCTEXT("IndividualMeshLODLabel", "Mesh") :
						FText::Format(LOCTEXT("NamedMeshLODLabel", "Mesh · {0}"), SourceName);
				}
				const FSoftObjectPath Path = Product->Asset;
				for (int32 Level = 0; Level < LODCount; ++Level)
				{
					const FText LevelLabel = FText::Format(LOCTEXT("MeshLODLevel", "LOD {0}"), FText::AsNumber(Level));
					if (!MeshLODLevels.IsValidIndex(Level))
					{
						const FName GroupName(*FString::Printf(TEXT("BuiltMeshLOD%d"), Level));
						MeshLODLevels.Add(&MeshLODs->AddGroup(GroupName, LevelLabel));
					}
					MeshLODLevels[Level]->AddWidgetRow()
						.FilterString(FText::Format(LOCTEXT("SearchLODs", "{0} {1}"), LevelLabel, Label))
						.NameContent()[SNew(STextBlock).Text(Label).ToolTipText(SourceName).Font(IDetailLayoutBuilder::GetDetailFont())]
						.ValueContent()
						.HAlign(HAlign_Fill)
						.MaxDesiredWidth(TOptional<float>())
						[MakeBuildReferenceValue(Path)];
				}
			}
		}
	}
}

#undef LOCTEXT_NAMESPACE
