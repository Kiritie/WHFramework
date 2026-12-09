#include "Common/Asset/AssetTransformDetails.h"

#include "DetailWidgetRow.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailsView.h"
#include "IPropertyTypeCustomization.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "SAdvancedTransformInputBox.h"
#include "UObject/UnrealType.h"

namespace
{
	struct FAssetTransformDisplay
	{
		TFunction<FTransform()> ReadParent;
		TSharedPtr<bool> ScaleLocked = MakeShared<bool>(false);
		bool bRelativeLocation = true;
		bool bRelativeRotation = true;
		bool bRelativeScale = true;

		bool& IsRelative(ESlateTransformComponent::Type Component)
		{
			switch (Component)
			{
			case ESlateTransformComponent::Location: return bRelativeLocation;
			case ESlateTransformComponent::Rotation: return bRelativeRotation;
			default: return bRelativeScale;
			}
		}

		FTransform ToDisplay(const FTransform& Local, const FTransform& Parent) const
		{
			const FTransform World = Local * Parent;
			return FTransform(bRelativeRotation ? Local.GetRotation() : World.GetRotation(),
				bRelativeLocation ? Local.GetTranslation() : World.GetTranslation(),
				bRelativeScale ? Local.GetScale3D() : World.GetScale3D());
		}
	};

	class FAssetLocalTransformIdentifier final : public IPropertyTypeIdentifier
	{
	public:
		bool IsPropertyTypeCustomized(const IPropertyHandle& Property) const override
		{
			return Property.GetProperty() && Property.GetProperty()->GetFName() == TEXT("LocalTransform");
		}
	};

	class FAssetLocalTransformDetails final : public IPropertyTypeCustomization
	{
	public:
		explicit FAssetLocalTransformDetails(TSharedRef<FAssetTransformDisplay> InDisplay)
			: Display(InDisplay)
		{
		}

		void CustomizeHeader(TSharedRef<IPropertyHandle> Property, FDetailWidgetRow& Row, IPropertyTypeCustomizationUtils&) override
		{
			Row.ShouldAutoExpand()
				.NameContent()
				[
					Property->CreatePropertyNameWidget()
				];
		}

		void CustomizeChildren(TSharedRef<IPropertyHandle> Property, IDetailChildrenBuilder& Children, IPropertyTypeCustomizationUtils&) override
		{
			const auto ReadLocal = [Property]() -> TOptional<FTransform>
			{
				TArray<void*> Values;
				Property->AccessRawData(Values);
				return Values.Num() == 1 && Values[0] ? TOptional<FTransform>(*static_cast<const FTransform*>(Values[0])) : TOptional<FTransform>();
			};
			const auto State = Display;
			const auto ReadDisplay = [ReadLocal, State]() -> TOptional<FTransform>
			{
				const TOptional<FTransform> Local = ReadLocal();
				return Local ? TOptional<FTransform>(State->ToDisplay(*Local, State->ReadParent())) : TOptional<FTransform>();
			};
			const auto Write = [Property, ReadLocal, State](const FTransform& Value)
			{
				const TOptional<FTransform> Before = ReadLocal();
				if (!Before || !Property->IsEditable())
				{
					return;
				}
				const FTransform Parent = State->ReadParent();
				const FTransform Shown = State->ToDisplay(*Before, Parent);
				FTransform Local = *Before;
				if (!Shown.GetTranslation().Equals(Value.GetTranslation()))
				{
					Local.SetTranslation(State->bRelativeLocation ? Value.GetTranslation() : Parent.InverseTransformPosition(Value.GetTranslation()));
				}
				if (!Shown.GetRotation().Equals(Value.GetRotation()))
				{
					const FQuat Rotation = State->bRelativeRotation ? Value.GetRotation() : Parent.GetRotation().Inverse() * Value.GetRotation();
					Local.SetRotation(Rotation.GetNormalized());
				}
				if (!Shown.GetScale3D().Equals(Value.GetScale3D()))
				{
					Local.SetScale3D(State->bRelativeScale ? Value.GetScale3D() : Value.GetScale3D() * FTransform::GetSafeScaleReciprocal(Parent.GetScale3D()));
				}
				if (Local.IsValid() && Local.GetScale3D().GetAbsMin() > UE_SMALL_NUMBER && !Local.Equals(*Before))
				{
					FString Text;
					Property->GetProperty()->ExportTextItem_Direct(Text, &Local, nullptr, nullptr, PPF_None);
					Property->SetValueFromFormattedString(Text);
				}
			};
			using FInput = SAdvancedTransformInputBox<FTransform>;
			const FInput::FArguments Input = FInput::FArguments()
				.IsEnabled_Lambda([Property] { return Property->IsEditable(); })
				.AllowSpin(true)
				.AllowEditRotationRepresentation(false)
				.DisplayRelativeWorld(true)
				.DisplayScaleLock(true)
				.IsScaleLocked(State->ScaleLocked)
				.Transform_Lambda(ReadDisplay)
				.OnGetIsComponentRelative_Lambda([State](ESlateTransformComponent::Type Component)
				{
					return State->IsRelative(Component);
				})
				.OnIsComponentRelativeChanged_Lambda([State](ESlateTransformComponent::Type Component, bool bRelative)
				{
					State->IsRelative(Component) = bRelative;
				})
				.OnTransformCommitted_Lambda([Write](FTransform Value, ETextCommit::Type Type)
				{
					if (Type != ETextCommit::OnCleared)
					{
						Write(Value);
					}
				});

			// Location has no vector constraint, so the numeric input commits one axis at a time.
			FInput::FArguments LocationInput = Input;
			LocationInput.OnNumericValueCommitted_Lambda(
				[ReadDisplay, Write](ESlateTransformComponent::Type, ESlateRotationRepresentation::Type,
					ESlateTransformSubComponent::Type Axis, FVector::FReal Value, ETextCommit::Type Type)
				{
					TOptional<FTransform> Shown = ReadDisplay();
					if (Shown && Type != ETextCommit::OnCleared && Axis <= ESlateTransformSubComponent::Z)
					{
						FVector Location = Shown->GetLocation();
						Location[static_cast<int32>(Axis)] = Value;
						Shown->SetLocation(Location);
						Write(*Shown);
					}
				});
			FInput::ConfigureComponentWidgetRow(Children.AddCustomRow(INVTEXT("Location")), ESlateTransformComponent::Location, LocationInput);
			FInput::ConfigureComponentWidgetRow(Children.AddCustomRow(INVTEXT("Rotation")), ESlateTransformComponent::Rotation, Input);
			FInput::ConfigureComponentWidgetRow(Children.AddCustomRow(INVTEXT("Scale")), ESlateTransformComponent::Scale, Input);
		}

	private:
		TSharedRef<FAssetTransformDisplay> Display;
	};
}

void AssetTransformDetails::Register(IDetailsView& View, TFunction<FTransform()> ReadParent)
{
	const auto Display = MakeShared<FAssetTransformDisplay>();
	Display->ReadParent = MoveTemp(ReadParent);
	View.RegisterInstancedCustomPropertyTypeLayout(TBaseStructure<FTransform>::Get()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([Display] { return MakeShared<FAssetLocalTransformDetails>(Display); }),
		MakeShared<FAssetLocalTransformIdentifier>());
}
