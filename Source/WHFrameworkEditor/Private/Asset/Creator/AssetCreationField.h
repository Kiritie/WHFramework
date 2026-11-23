#pragma once

#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"

namespace AssetCreation
{
	struct FCreationField
	{
		FProperty* Property = nullptr;
		void* Value = nullptr;

		bool Find(UObject& Object, FName Name)
		{
			TArray<FString> Parts;
			Name.ToString().ParseIntoArray(Parts, TEXT("."), false);
			UStruct* Type = Object.GetClass();
			Value = &Object;
			for (int32 Index = 0; Index < Parts.Num(); ++Index)
			{
				Property = FindFProperty<FProperty>(Type, FName(*Parts[Index]));
				if (!Property) return false;
				Value = Property->ContainerPtrToValuePtr<void>(Value);
				if (Index + 1 < Parts.Num())
				{
					const FStructProperty* Struct = CastField<FStructProperty>(Property);
					if (!Struct) return false;
					Type = Struct->Struct;
				}
			}
			return Property != nullptr;
		}

		FString Read(UObject& Owner) const
		{
			FString Text;
			Property->ExportTextItem_Direct(Text, Value, nullptr, &Owner, PPF_None);
			return Text;
		}

		bool Write(UObject& Owner, const FString& Text)
		{
			const TCHAR* End = Property->ImportText_Direct(*Text, Value, &Owner, PPF_None);
			return End && FString(End).TrimStartAndEnd().IsEmpty();
		}

		bool Matches(UObject& Owner, const FString& Text) const
		{
			const FTextProperty* TextProperty = CastField<FTextProperty>(Property);
			if (!TextProperty) return Read(Owner) == Text;
			// A saved package assigns a localization namespace/key to plain authored text.
			// Compare the source text, preserving the engine's string-table and invariant-text rules.
			FText Expected;
			const TCHAR* End = TextProperty->ImportText_Direct(*Text, &Expected, &Owner, PPF_DuplicateVerbatim);
			return End && FString(End).TrimStartAndEnd().IsEmpty() &&
				FTextProperty::Identical_Implementation(TextProperty->GetPropertyValue(Value), Expected, PPF_None,
					FTextProperty::EIdenticalLexicalCompareMethod::SourceString);
		}
	};
}
