#include "Ability/Attributes/TestingAttributeObservation.h"

#include "Ability/Attributes/AttributeSetBase.h"
#include "Dom/JsonObject.h"

TSharedRef<FJsonObject> FTestingAttributeObservation::Capture(UAttributeSetBase& Attributes)
{
	const TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	for (const FGameplayAttribute& Attribute : Attributes.GetAllAttributes())
	{
		Result->SetNumberField(Attribute.GetName(), Attributes.GetAttributeValue(Attribute));
	}
	return Result;
}
