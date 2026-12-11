#include "Voxel/Authoring/VoxelAssetReferences.h"

#include "Common/Asset/SAssetAuthoringDetailsPanel.h"
#include "Async/Async.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "IDetailCustomization.h"
#include "IDetailGroup.h"
#include "IDetailsView.h"
#include "IDetailPropertyRow.h"
#include "IStructureDataProvider.h"
#include "PropertyHandle.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetBaker.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetSettingsFields.h"

#define LOCTEXT_NAMESPACE "VoxelAssetReferences"

FText FVoxelAssetReferences::GetProductName(const FVoxelAssetData& Data, const FVoxelAssetProduct& Product, bool bAllowAssetName)
{
	const FName Name = Product.SourceName.IsNone() ? FVoxelAssetBaker::GetProductSourceName(Data, Product) : Product.SourceName;
	if (!Name.IsNone()) return FText::FromName(Name);
	return bAllowAssetName ? FText::FromName(Data.Name) : FText::GetEmpty();
}

namespace
{
	class FVoxelAssetDetailsCustomization : public IDetailCustomization
	{
	public:
		FVoxelAssetDetailsCustomization(UVoxelAsset* InAsset, TDelegate<bool()> InCanEdit, TDelegate<void(const FText&)> InOnEdit)
			: Asset(InAsset), CanEdit(MoveTemp(InCanEdit)), OnEdit(MoveTemp(InOnEdit)) {}

		virtual void CustomizeDetails(IDetailLayoutBuilder& Builder) override
		{
			UVoxelAsset* Source = Asset.Get();
			if (!Source) return;
			const TSharedRef<IPropertyHandle> Data = Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UVoxelAsset, Data), UVoxelAsset::StaticClass());
			const TSharedRef<FStructOnScope> Fields = MakeShared<FStructOnScope>(FVoxelAssetSettingsFields::StaticStruct());
			auto& Values = *reinterpret_cast<FVoxelAssetSettingsFields*>(Fields->GetStructMemory());
			Values.LOD = Source->Data.LOD;
			Values.SourceIKRig = Source->Data.SourceIKRig;
			Values.MontageSlotGroups = Source->Data.MontageSlotGroups;
			Values.bStaticFoliageWind = Source->Data.bStaticFoliageWind;
			const auto Provider = MakeShared<FStructOnScopeStructureDataProvider>(Fields);
			const auto Revision = MakeShared<FGuid>(Source->Revision);
			const auto Bind = [Owner = Asset, Editable = CanEdit, Edited = OnEdit, Fields, Revision](IDetailPropertyRow& Row, FName Field)
			{
				const TSharedPtr<IPropertyHandle> Handle = Row.GetPropertyHandle();
				if (!Handle) return;
				const auto Changed = TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda([Owner, Editable, Edited, Fields, Revision, Field](const FPropertyChangedEvent& Event)
				{
					if ((Event.ChangeType & EPropertyChangeType::Interactive) != 0) return;
					AsyncTask(ENamedThreads::GameThread, [Owner, Editable, Edited, Fields, Revision, Field]
					{
						UVoxelAsset* Source = Owner.Get();
						if (!Source || !Editable.IsBound() || !Editable.Execute() || Source->Revision != *Revision) return;
						const auto& Values = *reinterpret_cast<const FVoxelAssetSettingsFields*>(Fields->GetStructMemory());
						FVoxelAssetData Candidate = Source->Data;
						if (Field == GET_MEMBER_NAME_CHECKED(FVoxelAssetSettingsFields, LOD)) Candidate.LOD = Values.LOD;
						else if (Field == GET_MEMBER_NAME_CHECKED(FVoxelAssetSettingsFields, SourceIKRig)) Candidate.SourceIKRig = Values.SourceIKRig;
						else if (Field == GET_MEMBER_NAME_CHECKED(FVoxelAssetSettingsFields, MontageSlotGroups)) Candidate.MontageSlotGroups = Values.MontageSlotGroups;
						else if (Candidate.Bones.IsEmpty()) Candidate.bStaticFoliageWind = Values.bStaticFoliageWind;
						FString Error;
						if (FVoxelAssetEditing::Commit(*Source, *Revision, Candidate, LOCTEXT("EditSettings", "Edit Voxel Asset Settings"), Error))
						{
							*Revision = Source->Revision;
						}
						Edited.ExecuteIfBound(FText::FromString(Error));
					});
				});
				Handle->SetOnPropertyValueChangedWithData(Changed);
				Handle->SetOnChildPropertyValueChangedWithData(Changed);
			};
			IDetailCategoryBuilder& Settings = Builder.EditCategory(TEXT("Asset"), LOCTEXT("Asset", "Asset"), ECategoryPriority::Important);
			if (const TSharedPtr<IPropertyHandle> Id = Data->GetChildHandle(GET_MEMBER_NAME_CHECKED(FVoxelAssetData, Id)); Id && Id->IsValidHandle())
			{
				Settings.AddProperty(Id);
			}
			if (const FProperty* AssetName = FindFProperty<FProperty>(Source->GetClass(), TEXT("AssetName")))
			{
				Builder.HideProperty(AssetName->GetFName(), AssetName->GetOwnerStruct());
			}
			Settings.AddProperty(Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UAssetBase, DisplayName), UAssetBase::StaticClass()));
			for (const FName Internal : {
				GET_MEMBER_NAME_CHECKED(UVoxelAsset, Data), GET_MEMBER_NAME_CHECKED(UVoxelAsset, Revision),
				GET_MEMBER_NAME_CHECKED(UVoxelAsset, History), GET_MEMBER_NAME_CHECKED(UVoxelAsset, LastBuild),
				GET_MEMBER_NAME_CHECKED(UVoxelAsset, AISettings)})
			{
				if (const FProperty* Property = FindFProperty<FProperty>(Source->GetClass(), Internal))
				{
					Builder.HideProperty(Internal, Property->GetOwnerStruct());
				}
			}
			Builder.HideCategory(TEXT("Design Images"));
			IDetailCategoryBuilder& Icon = Builder.EditCategory(TEXT("Icon"), LOCTEXT("Icon", "Icon"), ECategoryPriority::Important);
			SAssetAuthoringDetailsPanel::AddIconFraming(Builder, Icon, Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UVoxelAsset, ThumbnailFraming)));
			IDetailCategoryBuilder& Build = Builder.EditCategory(TEXT("Build"), LOCTEXT("Build", "Build"), ECategoryPriority::Important);
			if (!Source->Data.Bones.IsEmpty())
			{
				const FName RetargetField = GET_MEMBER_NAME_CHECKED(FVoxelAssetSettingsFields, SourceIKRig);
				IDetailCategoryBuilder& Animation = Builder.EditCategory(TEXT("Animation"), LOCTEXT("Animation", "Animation"), ECategoryPriority::Important);
				if (IDetailPropertyRow* Retarget = Animation.AddExternalStructureProperty(Provider, RetargetField))
				{
					Bind(*Retarget, RetargetField);
				}
				const FName SlotsField = GET_MEMBER_NAME_CHECKED(FVoxelAssetSettingsFields, MontageSlotGroups);
				if (IDetailPropertyRow* Slots = Animation.AddExternalStructureProperty(Provider, SlotsField))
				{
					Bind(*Slots, SlotsField);
				}
			}
			const FName LODField = GET_MEMBER_NAME_CHECKED(FVoxelAssetSettingsFields, LOD);
			if (IDetailPropertyRow* LODRow = Build.AddExternalStructureProperty(Provider, LODField))
			{
				LODRow->Visibility(EVisibility::Collapsed);
				Bind(*LODRow, LODField);
				if (const TSharedPtr<IPropertyHandle> LOD = LODRow->GetPropertyHandle(); LOD && LOD->IsValidHandle())
				{
					SAssetAuthoringDetailsPanel::AddLODSettings(Builder, LOD.ToSharedRef(), &Build);
				}
			}
			const FName WindField = GET_MEMBER_NAME_CHECKED(FVoxelAssetSettingsFields, bStaticFoliageWind);
			IDetailGroup& Foliage = Build.AddGroup(TEXT("Foliage"), LOCTEXT("Foliage", "Foliage"));
			IDetailPropertyRow& Wind = Foliage.AddExternalStructureProperty(Provider, WindField, EPropertyLocation::Default, FAddPropertyParams());
			Wind.DisplayName(LOCTEXT("FoliageWind", "Foliage Wind"))
				.ToolTip(LOCTEXT("FoliageWindTip", "Bake height-weighted wind into the next static mesh Build. This setting is available for voxel assets without bones."))
				.IsEnabled(TAttribute<bool>::CreateLambda([Owner = Asset, Editable = CanEdit]
				{
					const UVoxelAsset* Source = Owner.Get();
					return Source && Source->Data.Bones.IsEmpty() && Editable.IsBound() && Editable.Execute();
				}));
			Bind(Wind, WindField);
			SAssetAuthoringDetailsPanel::AddBuildReferences(Build, Source->LastBuild, Source->Data.Id,
				[Source] { return !Source->GetOutermost()->IsDirty() && Source->LastBuild.SourceHash == FVoxelAssetBaker::SourceFingerprint(*Source); },
				[Source](const FVoxelAssetProduct& Product) { return FVoxelAssetReferences::GetProductName(Source->Data, Product, false); },
				!Source->Data.Bones.IsEmpty());
		}

	private:
		TWeakObjectPtr<UVoxelAsset> Asset;
		TDelegate<bool()> CanEdit;
		TDelegate<void(const FText&)> OnEdit;
	};
}

void FVoxelAssetReferences::Register(IDetailsView& Details, UVoxelAsset* Asset, TDelegate<bool()> CanEdit,
	TDelegate<void(const FText&)> OnEdit)
{
	Details.RegisterInstancedCustomPropertyLayout(Asset->GetClass(), FOnGetDetailCustomizationInstance::CreateLambda(
		[Source = TWeakObjectPtr<UVoxelAsset>(Asset), CanEdit = MoveTemp(CanEdit), OnEdit = MoveTemp(OnEdit)]
	{
		return MakeShared<FVoxelAssetDetailsCustomization>(Source.Get(), CanEdit, OnEdit);
	}));
}

#undef LOCTEXT_NAMESPACE

#if WITH_DEV_AUTOMATION_TESTS
#include "Common/Asset/AssetAnimationSettingsTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelAnimationSettingsTest, "WHFramework.Asset.AnimationSettings.Voxel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelAnimationSettingsTest::RunTest(const FString& Parameters)
{
	FVoxelAssetData Data;
	const FString Original = FVoxelAssetEditing::Fingerprint(Data);
	Data.MontageSlotGroups.Add(TEXT("UpperBody"), TEXT("DefaultGroup"));
	Data.MontageSlotGroups.Add(TEXT("Other"), TEXT("Extra"));
	const FString Edited = FVoxelAssetEditing::Fingerprint(Data);
	TestNotEqual(TEXT("Slot edits invalidate the source fingerprint"), Original, Edited);
	Data.MontageSlotGroups.KeySort(FNameLexicalLess());
	TestEqual(TEXT("Map order does not change the fingerprint"), FVoxelAssetEditing::Fingerprint(Data), Edited);
	return AssetAnimationSettingsTest::Check<UVoxelAsset>(*this, [](IDetailsView& Details, UVoxelAsset* Source)
	{
		FVoxelAssetReferences::Register(Details, Source, {}, {});
	});
}
#endif
