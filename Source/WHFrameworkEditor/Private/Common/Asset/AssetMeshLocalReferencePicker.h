#pragma once

#include "DetailWidgetRow.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IPropertyTypeCustomization.h"
#include "PropertyHandle.h"
#include "SDropTarget.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetMeshLocalReferencePicker"

template <typename AssetType, typename ReferenceType, typename DragType, typename ReferenceKind>
class FAssetMeshLocalReferencePicker final : public IPropertyTypeCustomization
{
public:
	using FCanEdit = TFunction<bool(FName, FGuid)>;
	using FSetReference = TFunction<bool(FName, FGuid, FGuid)>;

	FAssetMeshLocalReferencePicker(TWeakObjectPtr<AssetType> InSource, FCanEdit InCanEdit, FSetReference InSetReference)
		: Source(InSource), CanEdit(MoveTemp(InCanEdit)), SetReference(MoveTemp(InSetReference))
	{
	}

	void CustomizeChildren(TSharedRef<IPropertyHandle>, IDetailChildrenBuilder&, IPropertyTypeCustomizationUtils&) override {}

	void CustomizeHeader(TSharedRef<IPropertyHandle> Handle, FDetailWidgetRow& Row, IPropertyTypeCustomizationUtils&) override
	{
		void* Memory = nullptr;
		if (Handle->GetValueData(Memory) != FPropertyAccess::Success || !Memory) return;

		const FGuid Owner = static_cast<const ReferenceType*>(Memory)->Owner;
		const FName Property = Handle->GetProperty()->GetFName();
		const bool bMaterial = Property == TEXT("Material");
		const auto ReadProjection = [Handle, Owner]() -> ReferenceType*
		{
			void* Value = nullptr;
			if (Handle->GetValueData(Value) != FPropertyAccess::Success || !Value) return nullptr;
			auto* Reference = static_cast<ReferenceType*>(Value);
			return Reference->Owner == Owner ? Reference : nullptr;
		};
		const auto Set = [Write = SetReference, Property, Owner, ReadProjection](FGuid Id)
		{
			if (!Write(Property, Owner, Id)) return false;
			// Only the transient Details projection is updated here. The source write already owns the transaction.
			if (ReferenceType* Reference = ReadProjection()) Reference->Entry = Id;
			return true;
		};
		const auto CanUpdate = [CanEdit = CanEdit, Property, Owner] { return CanEdit(Property, Owner); };
		const auto Accepts = [Asset = Source, CanUpdate, bMaterial](const DragType& Drag)
		{
			const AssetType* Object = Asset.Get();
			if (!Object || Drag.Source.Get() != Object || !CanUpdate() || !Drag.Entry.IsValid()) return false;
			const auto HasId = [Id = Drag.Entry](const auto& Entry) { return Entry.Id == Id; };
			return bMaterial
				? Drag.Kind == ReferenceKind::Material && Object->Data.Materials.ContainsByPredicate(HasId)
				: Drag.Kind == ReferenceKind::ModelTexture && Object->Data.Textures.ContainsByPredicate(HasId);
		};
		const auto ReadLabel = [Asset = Source, bMaterial, ReadProjection]
		{
			const FText Empty = bMaterial ? LOCTEXT("MixedMaterials", "Multiple Materials") : LOCTEXT("NoImage", "None");
			const ReferenceType* Reference = ReadProjection();
			const AssetType* Object = Asset.Get();
			if (!Reference || !Object || !Reference->Entry.IsValid()) return Empty;

			const auto HasId = [Id = Reference->Entry](const auto& Entry) { return Entry.Id == Id; };
			if (bMaterial)
			{
				const auto* Entry = Object->Data.Materials.FindByPredicate(HasId);
				return Entry ? FText::FromName(Entry->Name) : Empty;
			}
			const auto* Entry = Object->Data.Textures.FindByPredicate(HasId);
			return Entry ? FText::FromName(Entry->Name) : Empty;
		};
		Row.NameContent()[Handle->CreatePropertyNameWidget()].ValueContent().MinDesiredWidth(160.0f)
		[
			SNew(SDropTarget)
			.OnIsRecognized_Lambda([](TSharedPtr<FDragDropOperation> Operation)
			{
				return Operation && Operation->IsOfType<DragType>();
			})
			.OnAllowDrop_Lambda([Accepts](TSharedPtr<FDragDropOperation> Operation)
			{
				return Operation && Operation->IsOfType<DragType>() && Accepts(*StaticCastSharedPtr<DragType>(Operation));
			})
			.OnDropped_Lambda([Accepts, Set](const FGeometry&, const FDragDropEvent& Event)
			{
				const TSharedPtr<DragType> Drag = Event.GetOperationAs<DragType>();
				return Drag && Accepts(*Drag) && Set(Drag->Entry) ? FReply::Handled() : FReply::Unhandled();
			})
			[
				SNew(SComboButton)
				.IsEnabled_Lambda(CanUpdate)
				.ButtonContent()[SNew(STextBlock).Text_Lambda(ReadLabel)]
				.OnGetMenuContent_Lambda([Asset = Source, bMaterial, Set]
				{
					FMenuBuilder Menu(true, nullptr);
					const auto Add = [&Menu, &Set](const FText& Name, FGuid Id)
					{
						Menu.AddMenuEntry(Name, FText::GetEmpty(), FSlateIcon(),
							FUIAction(FExecuteAction::CreateLambda([Set, Id] { Set(Id); })));
					};
					if (const AssetType* Object = Asset.Get())
					{
						const auto AddEntries = [&Add](const auto& Entries)
						{
							TMap<FName, int32> Counts;
							for (const auto& Entry : Entries) ++Counts.FindOrAdd(Entry.Name);
							for (int32 Index = 0; Index < Entries.Num(); ++Index)
							{
								const auto& Entry = Entries[Index];
								if (!Entry.Id.IsValid()) continue;
								const FText Name = FText::FromName(Entry.Name);
								Add(Counts.FindChecked(Entry.Name) > 1
									? FText::Format(LOCTEXT("ReferenceWithIndex", "{0} [{1}]"), Name, FText::AsNumber(Index)) : Name, Entry.Id);
							}
						};
						if (bMaterial) AddEntries(Object->Data.Materials);
						else
						{
							Add(LOCTEXT("ClearImage", "None"), FGuid());
							AddEntries(Object->Data.Textures);
						}
					}
					return Menu.MakeWidget();
				})
			]
		];
	}

private:
	TWeakObjectPtr<AssetType> Source;
	FCanEdit CanEdit;
	FSetReference SetReference;
};

#undef LOCTEXT_NAMESPACE
