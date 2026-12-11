#include "Common/Animation/AssetAnimationReplace.h"

#include "Dom/JsonObject.h"
#include "Misc/FileHelper.h"
#include "Serialization/JsonSerializer.h"

bool AssetAnimationReplace::ApplyLoopManifest(const FString& Filename, const TArray<FAnimationAuthoringClip>& Existing,
	TArray<FAnimationAuthoringClip>& Imported, FString& Error)
{
	const FString Manifest = FPaths::GetPath(Filename) / TEXT("manifest.json");
	if (!FPaths::FileExists(Manifest)) return true;
	FString Text;
	TSharedPtr<FJsonObject> Root;
	const TSharedPtr<FJsonObject>* Loops = nullptr;
	double Version = 0;
	if (!FFileHelper::LoadFileToString(Text, *Manifest) ||
		!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root ||
		!Root->TryGetNumberField(TEXT("version"), Version) || Version != 1 ||
		!Root->TryGetObjectField(TEXT("loops"), Loops))
	{
		Error = TEXT("Expected animation manifest version 1 with a loops object: ") + Manifest;
		return false;
	}
	for (FAnimationAuthoringClip& Clip : Imported)
	{
		const FString Key = Imported.Num() == 1 ? FPaths::GetBaseFilename(Filename) : Clip.Name.ToString();
		const TSharedPtr<FJsonValue> Value = (*Loops)->TryGetField(Key);
		if (!Value || Value->Type != EJson::Boolean)
		{
			Error = FString::Printf(TEXT("%s: missing or invalid boolean loops.%s"), *Manifest, *Key);
			return false;
		}
		const auto* Old = Existing.FindByPredicate([&](const auto& Item)
		{
			return Item.Id == Clip.Id || Item.Name == Clip.Name;
		});
		Clip.bLoop = Old ? Old->bLoop : Value->AsBool();
	}
	return true;
}
