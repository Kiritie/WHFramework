#include "Character/Asset/CharacterAsset.h"
#include "Asset/Creator/SAssetCreator.h"

#include "Asset/Creator/AssetCreationField.h"
#include "AssetRegistry/AssetData.h"
#include "DetailsViewArgs.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailsView.h"
#include "IStructureDetailsView.h"
#include "JsonObjectConverter.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorModule.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"
#include "Voxel/Authoring/VoxelAssetReferences.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AssetCreatorFields"

namespace
{
	bool ExplicitSourceFields(const FString& Text, TSet<FString>& OutFields)
	{
		if (Text.IsEmpty()) return true;
		if (Text.TrimStart().StartsWith(TEXT("{")))
		{
			TSharedPtr<FJsonObject> Object;
			if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Object) || !Object.IsValid()) return false;
			for (const auto& Field : Object->Values) OutFields.Add(FString(*Field.Key).ToLower());
			return true;
		}
		int32 Depth = 0;
		int32 Start = INDEX_NONE;
		bool bQuoted = false;
		bool bEscape = false;
		bool bOpened = false;
		for (int32 Index = 0; Index < Text.Len(); ++Index)
		{
			const TCHAR C = Text[Index];
			if (bQuoted)
			{
				if (bEscape) bEscape = false;
				else if (C == TEXT('\\')) bEscape = true;
				else if (C == TEXT('"')) bQuoted = false;
				continue;
			}
			if (C == TEXT('"')) bQuoted = true;
			else if (C == TEXT('('))
			{
				if (++Depth == 1) { Start = Index + 1; bOpened = true; }
			}
			else if (C == TEXT(')'))
			{
				if (--Depth < 0) return false;
			}
			else if (Depth == 1 && C == TEXT(',')) Start = Index + 1;
			else if (Depth == 1 && C == TEXT('=') && Start != INDEX_NONE)
			{
				OutFields.Add(Text.Mid(Start, Index - Start).TrimStartAndEnd().ToLower());
				Start = INDEX_NONE;
			}
		}
		return bOpened && Depth == 0 && !bQuoted;
	}

	FDetailsViewArgs FieldViewArgs()
	{
		FDetailsViewArgs Args;
		Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
		Args.bAllowSearch = false;
		Args.bShowOptions = false;
		Args.bShowScrollBar = false;
		Args.bUpdatesFromSelection = false;
		return Args;
	}

	FIsPropertyVisible VisibleFields(TArray<FName> Allowed)
	{
		return FIsPropertyVisible::CreateLambda([Allowed = MoveTemp(Allowed)](const FPropertyAndParent& Row)
		{
			FString Path;
			for (int32 Index = Row.ParentProperties.Num() - 1; Index >= 0; --Index)
			{
				Path += Row.ParentProperties[Index]->GetName() + TEXT(".");
			}
			Path += Row.Property.GetName();
			for (FName Field : Allowed)
			{
				const FString Name = Field.ToString();
				if (Path == Name || Path.StartsWith(Name + TEXT(".")) || Name.StartsWith(Path + TEXT("."))) return true;
			}
			return false;
		});
	}
}

void SAssetCreator::AddDefinitionFields(const FAssetCreationTemplate& Template)
{
	UObject* Target = Request.Target.TryLoad();
	UObject* Baseline = Target ? Target : Template.DefinitionClass->GetDefaultObject();
	TMap<UObject*, TArray<FName>> Groups;
	for (FName Name : Template.Fields)
	{
		UObject* Owner = Template.FieldOwner ? Template.FieldOwner(*Baseline, Name) : Baseline;
		if (Owner) Groups.FindOrAdd(Owner).Add(Name);
	}
	FPropertyEditorModule& Editor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
	for (const auto& Group : Groups)
	{
		UObject* Draft = NewObject<UObject>(GetTransientPackage(), Group.Key->GetClass(), NAME_None, RF_Transient, Group.Key);
		FieldOwners.Emplace(Draft);
		TMap<FName, FString> Values;
		for (FName Name : Group.Value)
		{
			AssetCreation::FCreationField Field;
			if (!Field.Find(*Draft, Name)) continue;
			if (const FString* Override = Request.Fields.Find(Name)) Field.Write(*Draft, *Override);
			Values.Add(Name, Field.Read(*Draft));
			FieldDrafts.Add(Name, Draft);
		}
		TSharedRef<IDetailsView> View = Editor.CreateDetailView(FieldViewArgs());
		View->SetDisableCustomDetailLayouts(true);
		View->SetIsPropertyVisibleDelegate(VisibleFields(Group.Value));
		View->SetObject(Draft);
		View->OnFinishedChangingProperties().AddLambda([this, Draft, Values = MoveTemp(Values)](const FPropertyChangedEvent&) mutable
		{
			for (auto& Entry : Values)
			{
				AssetCreation::FCreationField Field;
				if (!Field.Find(*Draft, Entry.Key) || Field.Matches(*Draft, Entry.Value)) continue;
				Entry.Value = Field.Read(*Draft);
				Request.Fields.Add(Entry.Key, Entry.Value);
				Request.Slots.Remove(Entry.Key);
				InvalidatePlan();
			}
		});
		Form->AddSlot().AutoHeight()[View];
	}
	{
		Form->AddSlot().AutoHeight().HAlign(HAlign_Left)
		[
			SNew(SComboButton).Visibility_Lambda([this]() { return Request.Fields.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("RemoveOverride", "Remove a field override"))]
			.OnGetMenuContent_Lambda([this]()
			{
				FMenuBuilder Menu(true, nullptr);
				for (const auto& Field : Request.Fields)
				{
					Menu.AddMenuEntry(FText::FromName(Field.Key), FText(), FSlateIcon(),
						FUIAction(FExecuteAction::CreateLambda([this, Name = Field.Key]()
						{
							Request.Fields.Remove(Name);
							InvalidatePlan();
							Rebuild();
						})));
				}
				return Menu.MakeWidget();
			})
		];
	}
}

void SAssetCreator::AddSourceSettings(const FAssetCreationTemplate& Template)
{
	UScriptStruct* Type = Template.SourceSettingsType;
	if (!Type) return;
	TSharedRef<FStructOnScope> Data = MakeShared<FStructOnScope>(Type);
	if (const UObject* Source = Request.Source.TryLoad())
	{
		const FString Defaults = Template.SourceDefaults(*Source);
		if (!Defaults.IsEmpty()) Type->ImportText(*Defaults, Data->GetStructMemory(), nullptr, PPF_None, GWarn, TEXT("Asset Creator"));
	}
	const FString& Text = Request.SourceParameters;
	if (!Text.IsEmpty())
	{
		TSharedPtr<FJsonObject> Settings;
		const bool bLoaded = Text.TrimStart().StartsWith(TEXT("{"))
			? FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Settings) && Settings.IsValid() &&
				FJsonObjectConverter::JsonObjectToUStruct(Settings.ToSharedRef(), Type, Data->GetStructMemory())
			: Type->ImportText(*Text, Data->GetStructMemory(), nullptr, PPF_None, GWarn, TEXT("Asset Creator")) != nullptr;
		if (!bLoaded) Report = LOCTEXT("InvalidParameters", "The saved source settings cannot be read. Select the source again to restore its defaults.");
	}
	if (!Template.SourcePartFields.IsEmpty() && Template.NormalizeRequest)
	{
		FString Error;
		if (!Template.NormalizeRequest(Request, Error)) Report = FText::FromString(Error);
	}
	FPropertyEditorModule& Editor = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
	SourceSettingsView = Editor.CreateStructureDetailView(FieldViewArgs(), FStructureDetailsViewArgs(), Data,
		LOCTEXT("SourceSettings", "Source settings"));
	TArray<FName> DetailFields = Template.SourceSettingsFields;
	for (FName Field : Template.SourcePartFields) DetailFields.Remove(Field);
	SourceSettingsView->GetDetailsView()->SetIsPropertyVisibleDelegate(VisibleFields(DetailFields));
	SourceSettingsView->GetDetailsView()->ForceRefresh();
	auto SaveSettings = [this, Data, Type, Allowed = Template.SourceSettingsFields, Normalize = Template.NormalizeRequest,
		bNormalizeParts = !Template.SourcePartFields.IsEmpty()]()
	{
		TSet<FString> Explicit;
		if (!ExplicitSourceFields(Request.SourceParameters, Explicit))
		{
			Report = LOCTEXT("InvalidEditedParameters", "The existing source settings cannot be preserved.");
			return;
		}
		TSharedRef<FJsonObject> Settings = MakeShared<FJsonObject>();
		if (!FJsonObjectConverter::UStructToJsonObject(Type, Data->GetStructMemory(), Settings, 0, 0)) return;
		for (const FString& Name : Explicit)
		{
			bool bFound = false;
			for (const auto& Field : Settings->Values)
			{
				if (FString(*Field.Key).ToLower() == Name) { bFound = true; break; }
			}
			if (!bFound)
			{
				Report = LOCTEXT("UnknownEditedParameter", "An existing source setting cannot be preserved.");
				return;
			}
		}
		for (auto It = Settings->Values.CreateIterator(); It; ++It)
		{
			if (!Explicit.Contains(FString(*It.Key()).ToLower()) &&
				!Allowed.ContainsByPredicate([&It](FName Name) { return FJsonObjectConverter::StandardizeCase(Name.ToString()) == FString(*It.Key()); }))
			{
				It.RemoveCurrent();
			}
		}
		FString Value;
		if (!FJsonSerializer::Serialize(Settings, TJsonWriterFactory<>::Create(&Value))) return;
		Request.SourceParameters = MoveTemp(Value);
		InvalidatePlan();
		FString Error;
		if (bNormalizeParts && Normalize && !Normalize(Request, Error)) Report = FText::FromString(Error);
	};
	SourceSettingsView->GetOnFinishedChangingPropertiesDelegate().AddLambda([SaveSettings](const FPropertyChangedEvent&) { SaveSettings(); });
	const UVoxelAsset* Voxel = Cast<UVoxelAsset>(Request.Source.TryLoad());
	for (FName Field : Template.SourcePartFields)
	{
		if (FArrayProperty* Array = FindFProperty<FArrayProperty>(Type, Field))
		{
			FStructProperty* Element = CastField<FStructProperty>(Array->Inner);
			if (!Element || Element->Struct != TBaseStructure<FGuid>::Get()) continue;
			TArray<FGuid>* Values = Array->ContainerPtrToValuePtr<TArray<FGuid>>(Data->GetStructMemory());
			TArray<TPair<FGuid, FName>> Parts;
			if (Voxel)
			{
				for (const FVoxelAssetPart& Part : Voxel->Data.Parts)
					if (Part.bVisible && Part.bSeparateMesh) Parts.Emplace(Part.Id, Part.Name);
			}
			Form->AddSlot().AutoHeight().Padding(0, 2)[SNew(STextBlock).Text(Array->GetDisplayNameText())];
			for (int32 Index = 0; Index < Values->Num(); ++Index)
			{
				const TPair<FGuid, FName>* Part = Parts.FindByPredicate([Values, Index](const TPair<FGuid, FName>& Entry) { return Entry.Key == (*Values)[Index]; });
				const FText Label = Part ? FText::FromName(Part->Value) : LOCTEXT("MissingStagePart", "Missing part");
				Form->AddSlot().AutoHeight().Padding(0, 2)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1)[SNew(STextBlock).Text(Label)]
					+ SHorizontalBox::Slot().AutoWidth()
					[
						SNew(SButton).Text(LOCTEXT("RemoveStagePart", "Remove"))
						.OnClicked_Lambda([this, Values, Index, SaveSettings]()
						{
							Values->RemoveAt(Index);
							SaveSettings();
							Rebuild();
							return FReply::Handled();
						})
					]
				];
			}
			Form->AddSlot().AutoHeight().Padding(0, 2)
			[
				SNew(SComboButton)
				.ButtonContent()[SNew(STextBlock).Text(LOCTEXT("AddStagePart", "Add stage"))]
				.OnGetMenuContent_Lambda([this, Values, Parts, SaveSettings]()
				{
					FMenuBuilder Menu(true, nullptr);
					for (const TPair<FGuid, FName>& Part : Parts)
					{
						if (Values->Contains(Part.Key)) continue;
						Menu.AddMenuEntry(FText::FromName(Part.Value), FText(), FSlateIcon(),
							FUIAction(FExecuteAction::CreateLambda([this, Values, Id = Part.Key, SaveSettings]()
							{
								Values->Add(Id);
								SaveSettings();
								Rebuild();
							})));
					}
					return Menu.MakeWidget();
				})
			];
			continue;
		}
		FStructProperty* Property = FindFProperty<FStructProperty>(Type, Field);
		if (!Property || Property->Struct != TBaseStructure<FGuid>::Get()) continue;
		FGuid* Value = Property->ContainerPtrToValuePtr<FGuid>(Data->GetStructMemory());
		TArray<TPair<FGuid, FName>> Parts;
		if (Voxel)
		{
			for (const FVoxelAssetPart& Part : Voxel->Data.Parts)
			{
				if (Part.bVisible && Part.bSeparateMesh) Parts.Emplace(Part.Id, Part.Name);
			}
		}
		Form->AddSlot().AutoHeight().Padding(0, 2)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(Property->GetDisplayNameText())]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SComboButton)
				.ButtonContent()[SNew(STextBlock).Text_Lambda([Value, Parts]()
				{
					if (!Value->IsValid()) return LOCTEXT("WholeObject", "Whole object");
					const TPair<FGuid, FName>* Part = Parts.FindByPredicate([Value](const TPair<FGuid, FName>& Entry) { return Entry.Key == *Value; });
					return Part ? FText::FromName(Part->Value) : LOCTEXT("MissingPart", "Missing part");
				})]
				.OnGetMenuContent_Lambda([this, Value, Parts, SaveSettings]()
				{
					FMenuBuilder Menu(true, nullptr);
					Menu.AddMenuEntry(LOCTEXT("WholeObject", "Whole object"), FText(), FSlateIcon(),
						FUIAction(FExecuteAction::CreateLambda([this, Value, SaveSettings]() { Value->Invalidate(); SaveSettings(); Rebuild(); })));
					for (const TPair<FGuid, FName>& Part : Parts)
					{
						Menu.AddMenuEntry(FText::FromName(Part.Value), FText(), FSlateIcon(),
							FUIAction(FExecuteAction::CreateLambda([this, Value, Id = Part.Key, SaveSettings]() { *Value = Id; SaveSettings(); Rebuild(); })));
					}
					return Menu.MakeWidget();
				})
			]
		];
	}
	Form->AddSlot().AutoHeight()[SourceSettingsView->GetWidget().ToSharedRef()];
}

void SAssetCreator::AddSlot(FName Field, const TArray<FName>& Kinds)
{
	const FAssetCreationSlot* Binding = Request.Slots.Find(Field);
	const FSoftObjectPath ParentSource = Binding && !Binding->Source.IsNull() ? Binding->Source : Request.Source;
	const UObject* Source = ParentSource.TryLoad();
	const TWeakObjectPtr<const UVoxelAsset> SourceWeak(Cast<UVoxelAsset>(Source));
	const TArray<FVoxelAssetProduct> Products = Source ? FAssetCreationPlan::GetSlotProducts(*Source, Kinds) : TArray<FVoxelAssetProduct>();
	TArray<FString> Names;
	for (FName Kind : Kinds) Names.Add(Kind.ToString());
	const FText Label = FText::Format(LOCTEXT("Slot", "{0} · {1}"), FText::FromName(Field), FText::FromString(FString::Join(Names, TEXT(", "))));
	Form->AddSlot().AutoHeight().Padding(0, 2)
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(Label)]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SHorizontalBox)
			.IsEnabled_Lambda([this, Field]()
			{
				const FAssetCreationSlot* Selected = Request.Slots.Find(Field);
				return !Selected || !Selected->bManagedBySourcePart;
			})
			.ToolTipText_Lambda([this, Field]()
			{
				const FAssetCreationSlot* Selected = Request.Slots.Find(Field);
				return Selected && Selected->bManagedBySourcePart
					? LOCTEXT("SlotManagedByPart", "This mesh is selected by the source part. Choose Whole object to select a different mesh.")
					: FText::GetEmpty();
			})
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SObjectPropertyEntryBox).AllowedClass(UDataAsset::StaticClass())
				.OnShouldFilterAsset_Lambda([](const FAssetData& Entry){ return !Entry.IsInstanceOf(UVoxelAsset::StaticClass()) && !Entry.IsInstanceOf(UCharacterAsset::StaticClass()); })
				.ToolTipText(LOCTEXT("SlotSource", "Choose a source for this slot. An empty selection uses the main source."))
				.ObjectPath(ParentSource.ToString())
				.OnObjectChanged_Lambda([this, Field](const FAssetData& Asset)
				{
					Request.Fields.Remove(Field);
					Request.Slots.Remove(Field);
					if (Asset.IsValid() && Asset.GetSoftObjectPath() != Request.Source)
						Request.Slots.Add(Field).Source = Asset.GetSoftObjectPath();
					InvalidatePlan();
					Rebuild();
				})
			]
			+ SHorizontalBox::Slot().FillWidth(1)
			[
				SNew(SComboButton).ButtonContent()[SNew(STextBlock).Text_Lambda([this, Field, Products, SourceWeak]()
				{
					if (Request.Fields.Contains(Field)) return LOCTEXT("Direct", "Direct field value");
					const FAssetCreationSlot* Selected = Request.Slots.Find(Field);
					if (!Selected || Selected->Product.IsNull()) return LOCTEXT("Automatic", "Automatic binding");
					const FVoxelAssetProduct* Product = Products.FindByPredicate([Selected](const FVoxelAssetProduct& Entry) { return Entry.Asset == Selected->Product; });
					if (Product && SourceWeak.IsValid()) return FVoxelAssetReferences::GetProductName(SourceWeak->Data, *Product);
					return FText::FromString(Selected->Product.GetAssetName());
				})]
				.OnGetMenuContent_Lambda([this, Field, Products, SourceWeak]()
				{
					FMenuBuilder Menu(true, nullptr);
					auto Select = [this, Field](const FSoftObjectPath& Product)
					{
						Request.Fields.Remove(Field);
						FAssetCreationSlot& Slot = Request.Slots.FindOrAdd(Field);
						Slot.Product = Product;
						Slot.Build.Invalidate();
						Slot.SourceHash.Reset();
						Slot.bManagedBySourcePart = false;
						if (Product.IsNull() && Slot.Source.IsNull()) Request.Slots.Remove(Field);
						InvalidatePlan();
						Rebuild();
					};
					Menu.AddMenuEntry(LOCTEXT("Latest", "Use latest compatible build"), FText(), FSlateIcon(),
						FUIAction(FExecuteAction::CreateLambda([Select]() { Select(FSoftObjectPath()); })));
					for (const FVoxelAssetProduct& Product : Products)
					{
						const FText Name = SourceWeak.IsValid() ? FVoxelAssetReferences::GetProductName(SourceWeak->Data, Product) : FText::FromString(Product.Asset.GetAssetName());
						const FText Choice = FText::Format(LOCTEXT("Choice", "{0} · {1}"), FText::FromName(Product.Kind), Name);
						Menu.AddMenuEntry(Choice, FText::FromString(Product.Asset.ToString()), FSlateIcon(),
							FUIAction(FExecuteAction::CreateLambda([Select, Path = Product.Asset]() { Select(Path); })));
					}
					return Menu.MakeWidget();
				})
			]
		]
	];
}

void SAssetCreator::ShowPreview(const FAssetCreationPlan& Candidate)
{
	Results->ClearChildren();
	for (const FString& Step : Candidate.Steps)
	{
		Results->AddSlot().AutoHeight()[SNew(STextBlock).AutoWrapText(true).Text(FText::FromString(Step))];
	}
	for (const auto& Conflict : Candidate.Conflicts)
	{
		if (!Candidate.Before.Contains(Conflict.Key)) continue;
		auto Resolve = [this, Field = Conflict.Key](bool bOverwrite)
		{
			Request.KeepCurrent.Remove(Field);
			Request.Overwrite.Remove(Field);
			(bOverwrite ? Request.Overwrite : Request.KeepCurrent).Add(Field);
			return Preview();
		};
		Results->AddSlot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1)[SNew(STextBlock).Text(FText::FromName(Conflict.Key))]
			+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(LOCTEXT("Keep", "Keep current")).OnClicked_Lambda([Resolve]() { return Resolve(false); })]
			+ SHorizontalBox::Slot().AutoWidth()[SNew(SButton).Text(LOCTEXT("Replace", "Use proposed")).OnClicked_Lambda([Resolve]() { return Resolve(true); })]
		];
	}
}

#undef LOCTEXT_NAMESPACE
