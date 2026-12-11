#include "Asset/Creator/AssetCreationPlan.h"

#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonSerializer.h"

bool FAssetCreationPlan::ExportPreset(const FAssetCreationRequest& InRequest, const FString& InPath, FString& OutError, bool bCrossSource)
{
	const FAssetCreationTemplate* Template = FindTemplate(InRequest.Template);
	if (!Template)
	{
		OutError = TEXT("Select a publication template before exporting a preset.");
		return false;
	}

	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetNumberField(TEXT("version"), 1);
	Root->SetStringField(TEXT("template"), InRequest.Template.ToString());

	FString Parameters = InRequest.SourceParameters;
	if (bCrossSource)
	{
		if (!Template->ExportCrossSourcePreset || !Template->ImportCrossSourcePreset)
		{
			OutError = TEXT("This publication template does not support cross-source presets.");
			return false;
		}
		if (!Template->ExportCrossSourcePreset(InRequest, Parameters, OutError)) return false;
		Root->SetBoolField(TEXT("crossSource"), true);
	}
	else
	{
		TSharedRef<FJsonObject> Fields = MakeShared<FJsonObject>();
		for (const auto& Field : InRequest.Fields)
		{
			if (Template->Fields.Contains(Field.Key) && !InRequest.Slots.Contains(Field.Key) &&
				(!Template->PresetFields || Template->PresetFields->Contains(Field.Key)))
			{
				Fields->SetStringField(Field.Key.ToString(), Field.Value);
			}
		}
		Root->SetObjectField(TEXT("fields"), Fields);
	}
	if (!bCrossSource && Template->ExportPresetParameters && (!InRequest.Source.IsNull() || !Parameters.IsEmpty()))
	{
		UObject* Source = InRequest.Source.TryLoad();
		if (Parameters.IsEmpty() && Source && Template->SourceDefaults)
		{
			Parameters = Template->SourceDefaults(*Source);
		}
		FString PresetParameters;
		bool bSourceBound = false;
		if (!Template->ExportPresetParameters(Source, Parameters, PresetParameters, bSourceBound, OutError))
		{
			return false;
		}
		Parameters = MoveTemp(PresetParameters);
		if (bSourceBound)
		{
			Root->SetStringField(TEXT("source"), InRequest.Source.ToString());
		}
	}
	Root->SetStringField(TEXT("parameters"), Parameters);

	FString Text;
	if (!FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Text)) || !FFileHelper::SaveStringToFile(Text, *InPath))
	{
		OutError = TEXT("Could not save the publication preset.");
		return false;
	}
	return true;
}

bool FAssetCreationPlan::ImportPreset(FAssetCreationRequest& InOutRequest, const FString& InPath, FString& OutError)
{
	const FAssetCreationTemplate* Template = FindTemplate(InOutRequest.Template);
	if (!Template)
	{
		OutError = TEXT("Select a publication template before importing a preset.");
		return false;
	}

	FString Text;
	FString Type;
	FString Parameters;
	TSharedPtr<FJsonObject> Root;
	int32 Version = 0;
	if (!FFileHelper::LoadFileToString(Text, *InPath) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) ||
		!Root.IsValid() || !Root->TryGetNumberField(TEXT("version"), Version) || Version != 1 ||
		!Root->TryGetStringField(TEXT("template"), Type) || FName(*Type) != InOutRequest.Template ||
		!Root->TryGetStringField(TEXT("parameters"), Parameters))
	{
		OutError = TEXT("Invalid or incompatible publication preset.");
		return false;
	}

	TMap<FName, FString> Fields;
	if (Root->HasField(TEXT("fields")))
	{
		const TSharedPtr<FJsonObject>* PresetFields = nullptr;
		if (!Root->TryGetObjectField(TEXT("fields"), PresetFields))
		{
			OutError = TEXT("Invalid fields in the publication preset.");
			return false;
		}
		for (const auto& Field : (*PresetFields)->Values)
		{
			const FName Name(*Field.Key);
			FString Value;
			if (!Template->Fields.Contains(Name) || !Field.Value->TryGetString(Value))
			{
				OutError = TEXT("Invalid publication preset field: ") + Name.ToString();
				return false;
			}
			Fields.Add(Name, MoveTemp(Value));
		}
	}

	if (!Parameters.IsEmpty() && InOutRequest.Source.IsNull())
	{
		OutError = TEXT("Select a source asset before importing a preset with source settings.");
		return false;
	}

	if (Root->HasField(TEXT("crossSource")))
	{
		bool bCrossSource = false;
		if (!Root->TryGetBoolField(TEXT("crossSource"), bCrossSource) || !bCrossSource ||
			Root->HasField(TEXT("source")) || !Fields.IsEmpty() || Parameters.IsEmpty() || !Template->ImportCrossSourcePreset)
		{
			OutError = TEXT("Invalid or unsupported cross-source publication preset.");
			return false;
		}
		FString Imported;
		if (!Template->ImportCrossSourcePreset(InOutRequest, Parameters, Imported, OutError)) return false;
		Parameters = MoveTemp(Imported);
	}
	else if (Root->HasField(TEXT("source")))
	{
		FString SourcePath;
		if (!Root->TryGetStringField(TEXT("source"), SourcePath) || SourcePath.IsEmpty() ||
			FSoftObjectPath(SourcePath) != InOutRequest.Source)
		{
			OutError = TEXT("This preset contains source-specific settings. Select its original source asset.");
			return false;
		}
	}
	else if (!Parameters.IsEmpty() && Template->ImportPresetParameters)
	{
		FString Imported;
		if (!Template->ImportPresetParameters(InOutRequest.Source.TryLoad(), Parameters, Imported, OutError))
		{
			return false;
		}
		Parameters = MoveTemp(Imported);
	}

	if (!Parameters.IsEmpty())
	{
		InOutRequest.SourceParameters = MoveTemp(Parameters);
	}
	for (auto& Field : Fields)
	{
		// Older files may contain target-owned fields. Leave their conflict choices intact too.
		if (Template->PresetFields && !Template->PresetFields->Contains(Field.Key)) continue;
		InOutRequest.Fields.Add(Field.Key, MoveTemp(Field.Value));
		InOutRequest.Slots.Remove(Field.Key);
		InOutRequest.KeepCurrent.Remove(Field.Key);
	}
	return true;
}
