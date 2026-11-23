#include "Voxel/Authoring/SVoxelPresetPartOptions.h"

#include "Voxel/Authoring/VoxelAssetPreset.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

void SVoxelPresetPartOptions::Construct(const FArguments& InArgs)
{
	OnChanged = InArgs._OnChanged;
	ChildSlot[SAssignNew(RowsWidget, SVerticalBox)];
}

void SVoxelPresetPartOptions::SetPreset(const UVoxelAssetPreset* InPreset, bool bPreserveChoices, const FVoxelAssetData* InCurrentData)
{
	const TMap<FName, FName> PreviousChoices = bPreserveChoices ? Choices : TMap<FName, FName>();
	RowsWidget->ClearChildren();
	Rows.Reset();
	Choices.Reset();
	if (!InPreset) return;
	for (const FVoxelPresetPartParameter& Parameter : InPreset->PartParameters)
	{
		TSharedPtr<FRow> Row = MakeShared<FRow>();
		Row->Parameter = Parameter.Name;
		TSharedPtr<FName> Default;
		TSharedPtr<FName> Previous;
		TSharedPtr<FName> Current;
		const FName* PreviousName = PreviousChoices.Find(Parameter.Name);
		TSet<FName> ControlledParts;
		for (const FVoxelPresetPartOption& Option : Parameter.Options)
		{
			for (const FName PartName : Option.PartNames) ControlledParts.Add(PartName);
		}
		if (InCurrentData)
		{
			Row->Options.Add(MakeShared<FName>(NAME_None));
			Current = Row->Options.Last();
		}
		for (const FVoxelPresetPartOption& Option : Parameter.Options)
		{
			TSharedPtr<FName> Name = MakeShared<FName>(Option.Name);
			Row->Options.Add(Name);
			if (Option.Name == Parameter.DefaultOption) Default = Name;
			if (PreviousName && Option.Name == *PreviousName) Previous = Name;
			if (InCurrentData)
			{
				bool bMatches = true;
				for (const FName PartName : ControlledParts)
				{
					const FVoxelAssetPart* Part = InCurrentData->Parts.FindByPredicate([PartName](const FVoxelAssetPart& Entry) { return Entry.Name == PartName; });
					if (!Part || Part->bVisible != Option.PartNames.Contains(PartName))
					{
						bMatches = false;
						break;
					}
				}
				if (bMatches) Current = Name;
			}
		}
		if (PreviousName && PreviousName->IsNone() && InCurrentData) Previous = Row->Options[0];
		const TSharedPtr<FName> Selected = Previous.IsValid() ? Previous : (InCurrentData ? Current : Default);
		Choices.Add(Parameter.Name, Selected.IsValid() ? *Selected : Parameter.DefaultOption);
		Rows.Add(Row);
		RowsWidget->AddSlot().AutoHeight().Padding(4)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[
				SNew(STextBlock).Text(FText::FromName(Parameter.Name))
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SComboBox<TSharedPtr<FName>>)
				.OptionsSource(&Row->Options)
				.InitiallySelectedItem(Selected)
				.OnGenerateWidget_Lambda([](TSharedPtr<FName> Item)
				{
					return SNew(STextBlock).Text(Item.IsValid() && Item->IsNone() ? NSLOCTEXT("VoxelAssetPreset", "KeepCurrentPart", "Keep current") : Item.IsValid() ? FText::FromName(*Item) : FText::GetEmpty());
				})
				.OnSelectionChanged_Lambda([this, Row](TSharedPtr<FName> Item, ESelectInfo::Type)
				{
					if (Item.IsValid())
					{
						Choices.Add(Row->Parameter, *Item);
						OnChanged.ExecuteIfBound();
					}
				})
				[
					SNew(STextBlock).Text_Lambda([this, Row]()
					{
						const FName* Choice = Choices.Find(Row->Parameter);
						return Choice && Choice->IsNone() ? NSLOCTEXT("VoxelAssetPreset", "KeepCurrentPart", "Keep current") : Choice ? FText::FromName(*Choice) : FText::GetEmpty();
					})
				]
			]
		];
	}
}
