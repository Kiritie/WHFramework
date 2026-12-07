#include "Voxel/Authoring/VoxelAssetAIContract.h"

#include "Common/Asset/AssetDesignImages.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Modules/ModuleManager.h"
#include "Dom/JsonValue.h"
#include "JsonObjectConverter.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/UnrealType.h"
#include "Voxel/Authoring/VoxelAsset.h"

namespace VoxelAssetAIContractLimits
{
	constexpr int32 MaxGroups = 32;
	constexpr int32 MaxOperations = 256;
	constexpr int32 MaxArrayItems = 4096;
	constexpr int32 MaxStringLength = 4096;
	constexpr double MaxNumberMagnitude = 2147483647.0;
}

namespace
{
	const FJsonObjectConverter::CustomExportCallback OmitEmbeddedReferenceTexture = FJsonObjectConverter::CustomExportCallback::CreateLambda(
		[](FProperty* Property, const void*) -> TSharedPtr<FJsonValue>
	{
		if (Property->GetOwnerStruct() == FVoxelAssetReference::StaticStruct() &&
			Property->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetReference, EmbeddedTexture))
		{
			return MakeShared<FJsonValueNull>();
		}
		return nullptr;
	});
}

TSharedRef<FJsonObject> FVoxelAssetAIContract::MakeType(const FString& InType)
{
	const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
	Schema->SetStringField(TEXT("type"), InType);
	return Schema;
}

TSharedRef<FJsonObject> FVoxelAssetAIContract::MakeObject(const TArray<TPair<FString, TSharedPtr<FJsonObject>>>& InFields)
{
	const TSharedRef<FJsonObject> Schema = MakeType(TEXT("object"));
	const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
	TArray<TSharedPtr<FJsonValue>> Required;
	for (const TPair<FString, TSharedPtr<FJsonObject>>& Field : InFields)
	{
		Properties->SetObjectField(Field.Key, Field.Value);
		Required.Add(MakeShared<FJsonValueString>(Field.Key));
	}
	Schema->SetObjectField(TEXT("properties"), Properties);
	Schema->SetArrayField(TEXT("required"), Required);
	Schema->SetBoolField(TEXT("additionalProperties"), false);
	return Schema;
}

TSharedRef<FJsonObject> FVoxelAssetAIContract::MakeStruct(UScriptStruct* InStruct, TSharedRef<FJsonObject> InDefinitions)
{
	if (InStruct == TBaseStructure<FGuid>::Get())
	{
		const TSharedRef<FJsonObject> Guid = MakeType(TEXT("string"));
		Guid->SetStringField(TEXT("description"), TEXT("Stable GUID string; use the existing value, or a new UUID for a new object. Zero GUID means no parent/binding."));
		return Guid;
	}
	const FString DefinitionName = InStruct->GetName();
	if (!InDefinitions->HasField(DefinitionName))
	{
		// 先占位避免递归定义重复展开；协议只允许本工具的值类型。
		InDefinitions->SetObjectField(DefinitionName, MakeShared<FJsonObject>());
		TArray<TPair<FString, TSharedPtr<FJsonObject>>> Fields;
		for (TFieldIterator<FProperty> Property(InStruct); Property; ++Property)
		{
			if (Property->GetFName() == TEXT("bLocked") ||
				(InStruct == FVoxelAssetPart::StaticStruct() && Property->GetFName() == GET_MEMBER_NAME_CHECKED(FVoxelAssetPart, PolygonSurface)))
			{
				continue;
			}
			if (TSharedPtr<FJsonObject> Field = MakeProperty(*Property, InDefinitions))
			{
				Fields.Emplace(Property->GetName(), Field);
			}
		}
		InDefinitions->SetObjectField(DefinitionName, MakeObject(Fields));
	}
	const TSharedRef<FJsonObject> Reference = MakeShared<FJsonObject>();
	Reference->SetStringField(TEXT("$ref"), TEXT("#/$defs/") + DefinitionName);
	return Reference;
}

TSharedPtr<FJsonObject> FVoxelAssetAIContract::MakeProperty(FProperty* InProperty, TSharedRef<FJsonObject> InDefinitions)
{
	UEnum* Enum = nullptr;
	if (FEnumProperty* EnumProperty = CastField<FEnumProperty>(InProperty))
	{
		Enum = EnumProperty->GetEnum();
	}
	else if (FByteProperty* ByteProperty = CastField<FByteProperty>(InProperty))
	{
		Enum = ByteProperty->Enum;
	}
	if (Enum)
	{
		const TSharedRef<FJsonObject> Schema = MakeType(TEXT("string"));
		TArray<TSharedPtr<FJsonValue>> Values;
		for (int32 Index = 0; Index < Enum->NumEnums(); ++Index)
		{
			const FString Name = Enum->GetNameStringByIndex(Index);
			if (!Name.EndsWith(TEXT("_MAX")) && !Enum->HasMetaData(TEXT("Hidden"), Index))
			{
				Values.Add(MakeShared<FJsonValueString>(Name));
			}
		}
		Schema->SetArrayField(TEXT("enum"), Values);
		return Schema;
	}
	if (CastField<FBoolProperty>(InProperty))
	{
		return MakeType(TEXT("boolean"));
	}
	if (FNumericProperty* Number = CastField<FNumericProperty>(InProperty))
	{
		return MakeType(Number->IsInteger() ? TEXT("integer") : TEXT("number"));
	}
	if (CastField<FStrProperty>(InProperty) || CastField<FNameProperty>(InProperty) || CastField<FTextProperty>(InProperty))
	{
		return MakeType(TEXT("string"));
	}
	if (FStructProperty* Struct = CastField<FStructProperty>(InProperty))
	{
		return MakeStruct(Struct->Struct, InDefinitions);
	}
	if (FArrayProperty* Array = CastField<FArrayProperty>(InProperty))
	{
		const TSharedPtr<FJsonObject> Item = MakeProperty(Array->Inner, InDefinitions);
		if (!Item.IsValid())
		{
			return nullptr;
		}
		const TSharedRef<FJsonObject> Schema = MakeType(TEXT("array"));
		Schema->SetObjectField(TEXT("items"), Item);
		return Schema;
	}
	// 不授予路径、UObject、类或任意反射执行能力；软引用也不能由模型写入。
	return nullptr;
}

TSharedPtr<FJsonObject> FVoxelAssetAIContract::DescribeSourceData(const FVoxelAssetData& Data)
{
	const TSharedPtr<FJsonObject> Json = FJsonObjectConverter::UStructToJsonObject(Data, 0, 0, &OmitEmbeddedReferenceTexture);
	if (Json) FVoxelAssetEditing::RemoveLegacyLODFields(*Json);
	const TArray<TSharedPtr<FJsonValue>>* Parts = nullptr;
	if (Json && Json->TryGetArrayField(TEXT("parts"), Parts))
	{
		for (const TSharedPtr<FJsonValue>& Part : *Parts)
		{
			Part->AsObject()->RemoveField(TEXT("polygonSurface"));
		}
	}
	const TArray<TSharedPtr<FJsonValue>>* References = nullptr;
	if (Json && Json->TryGetArrayField(TEXT("references"), References))
	{
		for (const TSharedPtr<FJsonValue>& Reference : *References)
		{
			Reference->AsObject()->RemoveField(TEXT("embeddedTexture"));
		}
	}
	return Json;
}

FString FVoxelAssetAIContract::BuildSchema()
{
	const TSharedRef<FJsonObject> Definitions = MakeShared<FJsonObject>();
	TArray<TSharedPtr<FJsonValue>> Variants;
	auto Add = [&Definitions, &Variants](EVoxelAssetEdit InType, const TArray<FName>& InFields)
	{
		const TSharedRef<FJsonObject> Type = MakeType(TEXT("string"));
		Type->SetArrayField(TEXT("enum"), {MakeShared<FJsonValueString>(StaticEnum<EVoxelAssetEdit>()->GetNameStringByValue(static_cast<int64>(InType)))});
		TArray<TPair<FString, TSharedPtr<FJsonObject>>> Fields;
		Fields.Emplace(TEXT("Type"), Type);
		for (FName Name : InFields)
		{
			FProperty* Property = FindFProperty<FProperty>(FVoxelAssetEdit::StaticStruct(), Name);
			if (Property)
			{
				Fields.Emplace(Name.ToString(), MakeProperty(Property, Definitions));
			}
		}
		Variants.Add(MakeShared<FJsonValueObject>(MakeObject(Fields)));
	};
	Add(EVoxelAssetEdit::SetPart, {TEXT("Part")});
	Add(EVoxelAssetEdit::RemovePart, {TEXT("Target")});
	Add(EVoxelAssetEdit::PackPartCuboids, {TEXT("Target")});
	Add(EVoxelAssetEdit::AddCuboid, {TEXT("Target"), TEXT("Cuboid")});
	Add(EVoxelAssetEdit::ReplaceCuboid, {TEXT("Target"), TEXT("OriginalCuboidMinimumCm"), TEXT("Cuboid")});
	Add(EVoxelAssetEdit::EraseCuboidRegion, {TEXT("Target"), TEXT("Cuboid")});
	Add(EVoxelAssetEdit::PaintCuboidRegion, {TEXT("Target"), TEXT("Cuboid")});
	Add(EVoxelAssetEdit::BindCuboidRegion, {TEXT("Target"), TEXT("Cuboid")});
	Add(EVoxelAssetEdit::FillBox, {TEXT("Target"), TEXT("Secondary"), TEXT("Minimum"), TEXT("Maximum")});
	Add(EVoxelAssetEdit::EraseBox, {TEXT("Target"), TEXT("Minimum"), TEXT("Maximum")});
	Add(EVoxelAssetEdit::PaintBox, {TEXT("Target"), TEXT("Secondary"), TEXT("Minimum"), TEXT("Maximum")});
	Add(EVoxelAssetEdit::SetCells, {TEXT("Target"), TEXT("Cells")});
	Add(EVoxelAssetEdit::EraseCells, {TEXT("Target"), TEXT("Selection")});
	Add(EVoxelAssetEdit::FloodPaint, {TEXT("Target"), TEXT("Secondary"), TEXT("Minimum")});
	Add(EVoxelAssetEdit::DrawLine, {TEXT("Target"), TEXT("Secondary"), TEXT("Minimum"), TEXT("Maximum"), TEXT("Count")});
	Add(EVoxelAssetEdit::TransformCells, {TEXT("Target"), TEXT("Selection"), TEXT("Transform")});
	Add(EVoxelAssetEdit::CopyCells, {TEXT("Target"), TEXT("Selection"), TEXT("Transform"), TEXT("Count")});
	Add(EVoxelAssetEdit::ExtrudeCells, {TEXT("Target"), TEXT("Selection"), TEXT("Axis"), TEXT("Count")});
	Add(EVoxelAssetEdit::MirrorCells, {TEXT("Target"), TEXT("Selection"), TEXT("Axis")});
	Add(EVoxelAssetEdit::SetPalette, {TEXT("Palette")});
	Add(EVoxelAssetEdit::RemovePalette, {TEXT("Target")});
	Add(EVoxelAssetEdit::SetBone, {TEXT("Bone")});
	Add(EVoxelAssetEdit::SetRuntimeIKChain, {TEXT("RuntimeIKChain")});
	Add(EVoxelAssetEdit::RemoveRuntimeIKChain, {TEXT("Target")});
	Add(EVoxelAssetEdit::RemoveBone, {TEXT("Target")});
	Add(EVoxelAssetEdit::BindCells, {TEXT("Target"), TEXT("Selection"), TEXT("Weights")});
	Add(EVoxelAssetEdit::AutoBind, {TEXT("Target"), TEXT("Selection"), TEXT("Count"), TEXT("InfluenceBones")});
	Add(EVoxelAssetEdit::SetClip, {TEXT("Clip")});
	Add(EVoxelAssetEdit::RemoveClip, {TEXT("Target")});
	Add(EVoxelAssetEdit::SetKey, {TEXT("Target"), TEXT("Secondary"), TEXT("Key")});
	Add(EVoxelAssetEdit::RemoveKey, {TEXT("Target"), TEXT("Secondary"), TEXT("Frame")});
	Add(EVoxelAssetEdit::RetimeClip, {TEXT("Target"), TEXT("Count")});
	Add(EVoxelAssetEdit::MoveKeys, {TEXT("Target"), TEXT("Secondary"), TEXT("Minimum"), TEXT("Maximum"), TEXT("Count")});
	Add(EVoxelAssetEdit::CopyKeys, {TEXT("Target"), TEXT("Secondary"), TEXT("Minimum"), TEXT("Maximum"), TEXT("Count")});
	Add(EVoxelAssetEdit::SetContact, {TEXT("Target"), TEXT("Contact")});
	Add(EVoxelAssetEdit::RemoveContact, {TEXT("Target"), TEXT("Secondary")});
	Add(EVoxelAssetEdit::SetMarker, {TEXT("Target"), TEXT("Marker")});
	Add(EVoxelAssetEdit::RemoveMarker, {TEXT("Target"), TEXT("Secondary")});
	Add(EVoxelAssetEdit::SetSocket, {TEXT("Socket")});
	Add(EVoxelAssetEdit::RemoveSocket, {TEXT("Target")});
	Add(EVoxelAssetEdit::SetCollision, {TEXT("Collision")});
	Add(EVoxelAssetEdit::RemoveCollision, {TEXT("Target")});
	Add(EVoxelAssetEdit::SetPose, {TEXT("Pose")});
	Add(EVoxelAssetEdit::RemovePose, {TEXT("Target")});
	Add(EVoxelAssetEdit::ApplyPose, {TEXT("Target"), TEXT("Secondary"), TEXT("Frame")});

	const TSharedRef<FJsonObject> Choice = MakeShared<FJsonObject>();
	Choice->SetArrayField(TEXT("anyOf"), Variants);
	const TSharedRef<FJsonObject> Edits = MakeType(TEXT("array"));
	Edits->SetObjectField(TEXT("items"), Choice);
	Edits->SetStringField(TEXT("description"), TEXT("At least one operation per group; at most 256 operations across all groups."));
	const TSharedRef<FJsonObject> Group = MakeObject({{TEXT("Summary"), MakeType(TEXT("string"))}, {TEXT("Edits"), Edits}});
	const TSharedRef<FJsonObject> Groups = MakeType(TEXT("array"));
	Groups->SetObjectField(TEXT("items"), Group);
	Groups->SetStringField(TEXT("description"), TEXT("Between 1 and 32 nonempty command groups."));
	const TSharedRef<FJsonObject> Root = MakeObject({{TEXT("Summary"), MakeType(TEXT("string"))}, {TEXT("Groups"), Groups}});
	Root->SetObjectField(TEXT("$defs"), Definitions);
	FString Json;
	FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Json));
	return Json;
}

bool FVoxelAssetAIContract::ValidateJson(const TSharedPtr<FJsonValue>& InValue, const TSharedPtr<FJsonObject>& InSchema, const TSharedPtr<FJsonObject>& InRoot, FString& OutError, int32 InDepth)
{
	if (!InValue.IsValid() || !InSchema.IsValid() || InDepth > 32)
	{
		OutError = TEXT("JSON is too deeply nested or contains invalid values.");
		return false;
	}
	FString Reference;
	if (InSchema->TryGetStringField(TEXT("$ref"), Reference))
	{
		const TSharedPtr<FJsonObject>* Definitions = nullptr;
		const TSharedPtr<FJsonObject>* Definition = nullptr;
		if (!Reference.RemoveFromStart(TEXT("#/$defs/")) || !InRoot->TryGetObjectField(TEXT("$defs"), Definitions) || !(*Definitions)->TryGetObjectField(Reference, Definition))
		{
			OutError = TEXT("Invalid JSON Schema reference.");
			return false;
		}
		return ValidateJson(InValue, *Definition, InRoot, OutError, InDepth + 1);
	}
	const TArray<TSharedPtr<FJsonValue>>* Variants = nullptr;
	if (InSchema->TryGetArrayField(TEXT("anyOf"), Variants))
	{
		for (const TSharedPtr<FJsonValue>& Variant : *Variants)
		{
			FString VariantError;
			if (ValidateJson(InValue, Variant->AsObject(), InRoot, VariantError, InDepth + 1))
			{
				return true;
			}
		}
		OutError = TEXT("The candidate contains an unsupported command or missing fields.");
		return false;
	}
	FString Type;
	if (!InSchema->TryGetStringField(TEXT("type"), Type))
	{
		OutError = TEXT("JSON Schema is missing a type.");
		return false;
	}
	if (Type == TEXT("object"))
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		const TSharedPtr<FJsonObject>* Properties = nullptr;
		if (!InValue->TryGetObject(Object) || !InSchema->TryGetObjectField(TEXT("properties"), Properties) || (*Object)->Values.Num() != (*Properties)->Values.Num())
		{
			OutError = TEXT("Object fields do not match the schema.");
			return false;
		}
		for (const auto& Field : (*Properties)->Values)
		{
			const TSharedPtr<FJsonValue>* Value = (*Object)->Values.Find(Field.Key);
			if (!Value || !ValidateJson(*Value, Field.Value->AsObject(), InRoot, OutError, InDepth + 1))
			{
				OutError = FString(Field.Key) + TEXT(": ") + OutError;
				return false;
			}
		}
		return true;
	}
	if (Type == TEXT("array"))
	{
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		const TSharedPtr<FJsonObject>* Item = nullptr;
		if (!InValue->TryGetArray(Values) || Values->Num() > VoxelAssetAIContractLimits::MaxArrayItems || !InSchema->TryGetObjectField(TEXT("items"), Item))
		{
			OutError = TEXT("The array is invalid or exceeds 4096 items. Split the request.");
			return false;
		}
		for (const TSharedPtr<FJsonValue>& Value : *Values)
		{
			if (!ValidateJson(Value, *Item, InRoot, OutError, InDepth + 1))
			{
				return false;
			}
		}
		return true;
	}
	if (Type == TEXT("string"))
	{
		FString Value;
		if (!InValue->TryGetString(Value) || Value.Len() > VoxelAssetAIContractLimits::MaxStringLength)
		{
			OutError = TEXT("The string is invalid or too long.");
			return false;
		}
		const TArray<TSharedPtr<FJsonValue>>* EnumValues = nullptr;
		if (InSchema->TryGetArrayField(TEXT("enum"), EnumValues) && !EnumValues->ContainsByPredicate([&Value](const TSharedPtr<FJsonValue>& Entry) { return Entry->AsString() == Value; }))
		{
			OutError = TEXT("The enum value is invalid for its type.");
			return false;
		}
		return true;
	}
	if (Type == TEXT("boolean"))
	{
		bool Value = false;
		if (InValue->TryGetBool(Value))
		{
			return true;
		}
	}
	if (Type == TEXT("number") || Type == TEXT("integer"))
	{
		double Value = 0.0;
		if (InValue->TryGetNumber(Value) && FMath::IsFinite(Value) && FMath::Abs(Value) <= VoxelAssetAIContractLimits::MaxNumberMagnitude && (Type != TEXT("integer") || Value == FMath::FloorToDouble(Value)))
		{
			return true;
		}
	}
	OutError = TEXT("Invalid JSON value type or numeric range.");
	return false;
}

bool FVoxelAssetAIContract::BuildInput(const UVoxelAsset& InAsset, const UVoxelAssetAIOptions& InOptions, const FString& InPrompt, FAIRequestInput& OutInput, FString& OutError)
{
	OutInput = FAIRequestInput();
	TArray<TSharedPtr<FJsonValue>> DesignDirections;
	for (const auto& Direction : UE::WHFramework::AssetDesignImages::Directions<FVoxelAssetAISettings>)
	{
		const FString Path = (InAsset.AISettings.*Direction.Path).FilePath.TrimStartAndEnd();
		if (Path.IsEmpty())
		{
			continue;
		}
		IImageWrapperModule* Images = FModuleManager::LoadModulePtr<IImageWrapperModule>(TEXT("ImageWrapper"));
		const FString Filename = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir(), Path);
		const FString Extension = FPaths::GetExtension(Filename).ToLower();
		const EImageFormat Format = Extension == TEXT("png") ? EImageFormat::PNG : (Extension == TEXT("jpg") || Extension == TEXT("jpeg")) ? EImageFormat::JPEG : EImageFormat::Invalid;
		const int64 Size = IFileManager::Get().FileSize(*Filename);
		if (!Images || Format == EImageFormat::Invalid || Size <= 0 || Size > 2 * 1024 * 1024)
		{
			OutError = FString::Printf(TEXT("The %s design image must be a readable PNG or JPEG file of at most 2 MiB."), Direction.Key);
			return false;
		}
		FAIRequestImage Image;
		Image.DisplayName = FPaths::GetCleanFilename(Filename);
		Image.MimeType = Format == EImageFormat::PNG ? TEXT("image/png") : TEXT("image/jpeg");
		const TSharedPtr<IImageWrapper> Wrapper = Images->CreateImageWrapper(Format);
		if (!FFileHelper::LoadFileToArray(Image.Bytes, *Filename) || Image.Bytes.Num() > 2 * 1024 * 1024 ||
			!Wrapper.IsValid() || !Wrapper->SetCompressed(Image.Bytes.GetData(), Image.Bytes.Num()) ||
			Wrapper->GetWidth() <= 0 || Wrapper->GetHeight() <= 0 || Wrapper->GetWidth() > 4096 || Wrapper->GetHeight() > 4096)
		{
			OutError = FString::Printf(TEXT("The %s design image could not be decoded or exceeds 4096 x 4096 pixels."), Direction.Key);
			return false;
		}
		OutInput.Images.Add(MoveTemp(Image));
		DesignDirections.Add(MakeShared<FJsonValueString>(Direction.Key));
	}
	if (InOptions.Scope == EVoxelAssetAIScope::None || (InOptions.Scope != EVoxelAssetAIScope::Content && !InOptions.ScopeId.IsValid()))
	{
		OutError = TEXT("Specify the editable scope and object GUID.");
		return false;
	}
	if (!FVoxelAssetEditing::Validate(InAsset.Data, OutError) || !CheckScope(InAsset.Data, InAsset.Data, InOptions.Scope, InOptions.ScopeId, OutError, InOptions.Selection))
	{
		return false;
	}
	FVoxelAssetData Context;
	Context.Id = InAsset.Data.Id;
	Context.Name = InAsset.Data.Name;
	Context.Palette = InAsset.Data.Palette;
	Context.Bones = InAsset.Data.Bones;
	for (FVoxelAssetPalette& Palette : Context.Palette)
	{
		Palette.Material.Reset();
	}
	TSet<FGuid> Branch;
	if (InOptions.Scope == EVoxelAssetAIScope::Part)
	{
		CollectPartBranch(InAsset.Data, InOptions.ScopeId, Branch);
	}
	TSet<FIntVector> SelectedCells;
	TSet<FGuid> SelectionMetadata;
	if (InOptions.Scope == EVoxelAssetAIScope::Selection)
	{
		for (const FIntVector& Coordinate : InOptions.Selection)
		{
			SelectedCells.Add(Coordinate);
		}
		FGuid Parent = InOptions.ScopeId;
		while (Parent.IsValid())
		{
			const FVoxelAssetPart* Part = InAsset.Data.Parts.FindByPredicate([&Parent](const FVoxelAssetPart& Value) { return Value.Id == Parent; });
			if (!Part || SelectionMetadata.Contains(Parent))
			{
				OutError = TEXT("A selected part has an invalid parent reference.");
				return false;
			}
			SelectionMetadata.Add(Parent);
			Parent = Part->Parent;
		}
	}
	for (const FVoxelAssetPart& SourcePart : InAsset.Data.Parts)
	{
		if (InOptions.Scope == EVoxelAssetAIScope::Selection && !SelectionMetadata.Contains(SourcePart.Id))
		{
			continue;
		}
		FVoxelAssetPart& Part = Context.Parts.AddDefaulted_GetRef();
		// 局部上下文不先复制全源体素再删除，避免局部选区触发无关大数组的深拷贝。
		for (TFieldIterator<FProperty> Property(FVoxelAssetPart::StaticStruct()); Property; ++Property)
		{
			if (Property->GetFName() != TEXT("Cells") && Property->GetFName() != TEXT("Cuboids") && Property->GetFName() != TEXT("PolygonSurface"))
			{
				Property->CopyCompleteValue_InContainer(&Part, &SourcePart);
			}
		}
		if (InOptions.Scope == EVoxelAssetAIScope::Content || Branch.Contains(SourcePart.Id))
		{
			Part.Cells = SourcePart.Cells;
			Part.Cuboids = SourcePart.Cuboids;
		}
		else if (InOptions.Scope == EVoxelAssetAIScope::Selection && SourcePart.Id == InOptions.ScopeId)
		{
			for (const FVoxelAssetCell& Cell : SourcePart.Cells)
			{
				if (SelectedCells.Contains(Cell.Position))
				{
					Part.Cells.Add(Cell);
				}
			}
		}
	}
	if (InOptions.Scope == EVoxelAssetAIScope::Content)
	{
		Context.Clips = InAsset.Data.Clips;
		Context.Poses = InAsset.Data.Poses;
		Context.RuntimeIKChains = InAsset.Data.RuntimeIKChains;
		Context.Sockets = InAsset.Data.Sockets;
		Context.Collision = InAsset.Data.Collision;
	}
	else if (InOptions.Scope == EVoxelAssetAIScope::Clip)
	{
		for (const FAnimationAuthoringClip& Clip : InAsset.Data.Clips)
		{
			if (Clip.Id == InOptions.ScopeId)
			{
				Context.Clips.Add(Clip);
			}
		}
	}
	const TSharedRef<FJsonObject> ContextObject = MakeShared<FJsonObject>();
	const TSharedPtr<FJsonObject> Data = DescribeSourceData(Context);
	if (!Data)
	{
		OutError = TEXT("Could not serialize the source snapshot.");
		return false;
	}
	ContextObject->SetObjectField(TEXT("Data"), Data);
	ContextObject->SetStringField(TEXT("Revision"), InAsset.Revision.ToString(EGuidFormats::DigitsWithHyphens));
	ContextObject->SetStringField(TEXT("Scope"), StaticEnum<EVoxelAssetAIScope>()->GetNameStringByValue(static_cast<int64>(InOptions.Scope)));
	ContextObject->SetStringField(TEXT("ScopeId"), InOptions.ScopeId.ToString(EGuidFormats::DigitsWithHyphens));
	if (InOptions.Scope == EVoxelAssetAIScope::Selection)
	{
		TArray<TSharedPtr<FJsonValue>> Coordinates;
		for (const FIntVector& Coordinate : InOptions.Selection)
		{
			const TSharedRef<FJsonObject> Position = MakeShared<FJsonObject>();
			Position->SetNumberField(TEXT("X"), Coordinate.X);
			Position->SetNumberField(TEXT("Y"), Coordinate.Y);
			Position->SetNumberField(TEXT("Z"), Coordinate.Z);
			Coordinates.Add(MakeShared<FJsonValueObject>(Position));
		}
		ContextObject->SetArrayField(TEXT("Selection"), Coordinates);
		ContextObject->SetStringField(TEXT("SelectionRule"), TEXT("Only the selected part's cell records at exactly these original local grid coordinates may change. Other parts, part metadata, palettes, bones, animations, sockets, and collision are immutable. Empty selected positions may be filled; omitted positions cannot be changed."));
	}

	ContextObject->SetBoolField(TEXT("HasExternalSkeleton"), !InAsset.Data.Skeleton.IsNull());
	if (!DesignDirections.IsEmpty())
	{
		ContextObject->SetArrayField(TEXT("AttachedDesignImageDirections"), MoveTemp(DesignDirections));
	}
	ContextObject->SetStringField(TEXT("OmittedData"), TEXT("Asset, image and material paths are omitted. Partial scopes omit unrelated cells, clips, poses, sockets and collision, rather than emptying the actual source. Selection scope includes only selected cell records and selected part/ancestor metadata, existing palettes and bone metadata. Do not overwrite omitted data."));
	FJsonSerializer::Serialize(ContextObject, TJsonWriterFactory<>::Create(&OutInput.ContextJson));
	OutInput.FunctionName = TEXT("propose_content_edits");
	OutInput.FunctionDescription = TEXT("Propose independently reviewable groups of typed edits to an editable voxel source. This creates a candidate only; the user accepts it locally.");
	OutInput.ParametersSchemaJson = BuildSchema();
	OutInput.Prompt = InPrompt;
	OutInput.Instructions = TEXT("Produce editable voxel geometry, bones, or animation keyframes by calling the supplied function exactly once. Do not generate code, file paths, shell commands, game rules, damage, abilities, or asset loading instructions. Respect the provided scope and all locally locked parts, bones, clips, layers and palette. Layers are ordered; never remove or reorder a locked layer. CubicHermite tangents are derivatives per frame, rotation tangent components are Roll/Pitch/Yaw degrees per frame. Layer keys use rig-reference-relative additive composition, not an arbitrary identity delta. Keep stable GUIDs for existing objects; use new UUIDs for additions. Names are display labels. Group dependent operations together: creating a part and filling it is one group. Preserve parent transforms and unrelated cells. FTransform fields are Rotation quaternion, Translation in cm, Scale3D; use unit quaternions and positive scale. SetKey Target is clip GUID and Secondary is bone GUID; Key.Frame is the frame. Box min/max are inclusive. RetimeClip Count is the new number of frames. Never change paths, unlock data, or replace an external skeleton. For external skeletons preserve every bone reference pose. Never claim a model is animated unless clips contain the required tracks. For Selection scope only change the selected part's cells at the original Selection coordinates; do not add parts, alter part transforms, create or edit palettes, or change bones. Local validation may reject the proposal; provide a concise summary and no claim of successful publication.");
	OutInput.Instructions += TEXT(" DrawLine uses Target as the part, Secondary as the palette, Minimum and Maximum as inclusive endpoints, and Count as brush width. MoveKeys and CopyKeys use Target as clip, Secondary as bone, Minimum.X and Maximum.X as inclusive frame bounds, and Count as the signed frame offset.");
	if (!OutInput.Images.IsEmpty())
	{
		OutInput.Instructions += TEXT(" AttachedDesignImageDirections lists the viewing direction of each attached design image in attachment order.");
	}
	OutInput.Instructions += TEXT(" Follow the user's requested voxel mode. Fixed grid, uniform-grid voxels, 固定格子, and 固定尺寸体素 mean use fixed-size Cells. For a new or empty part, use SetPart with Part.bVariableSizeVoxels false and set Part.CellSizeCm to the requested cube edge in centimeters before filling it. Preserve the part's GUID, parent, transform, and other metadata. Use positive CellSizeCm between 0.125 and 25, and grid coordinates as integers at that cell size. FillBox uses inclusive grid endpoints. Do not change the cell size of an occupied part unless the user asks to.");
	OutInput.Instructions += TEXT(" Variable-size voxels, cuboids, 可变长宽高, and 不等尺寸体素 mean use Cuboids. Use this mode for new geometry on a new or empty part when no mode is specified. AddCuboid works directly on an empty part. Target is the part; Cuboid.MinimumCm and Cuboid.SizeCm give its part-local position and independent positive X/Y/Z dimensions in centimeters. Use large non-overlapping cuboids, one per continuous solid where shape, material and weights allow.");
	OutInput.Instructions += TEXT(" Preserve the representation of occupied parts unless the user requests conversion. PackPartCuboids converts occupied grid cells without changing their geometry, palette or weights. Do not mix Cells and Cuboids in one part. Exact grid-selection scope can only edit the original fixed-grid cell selection.");
	OutInput.Instructions += TEXT(" Honor requested colors. When editing an existing part without a color request, match its nearby materials. For a new subject without a color request, choose colors appropriate to the described object and materials. Reuse a matching palette entry or use SetPalette to add a new entry with normalized linear RGBA values, then assign its GUID to the affected cells or cuboids. Preserve existing palette entries and unrelated materials unless the user asks to recolor them.");
	OutInput.Instructions += TEXT(" EraseCuboidRegion and PaintCuboidRegion use Cuboid.MinimumCm and Cuboid.SizeCm as a part-local box; PaintCuboidRegion changes only occupied space to Cuboid.Palette while retaining skin weights. These operations split intersected voxels and preserve the unaffected volume.");
	OutInput.Instructions += TEXT(" BindCuboidRegion replaces skin weights only inside the specified occupied box using Cuboid.Weights. Influences must reference existing bones, have positive finite weights, and sum to one.");
	OutInput.Instructions += TEXT(" ReplaceCuboid identifies an existing voxel by its exact OriginalCuboidMinimumCm and replaces it with Cuboid; all resulting voxels must remain non-overlapping.");
	OutInput.Instructions += TEXT(" For a newly created model with a discernible front, use model-space +Y as forward and +Z as up. For a new humanoid rig, use an identity root reference rotation, place the character's left limbs on +X and right limbs on -X, and point both feet toward +Y. Check the face, feet, bone positions and skin weights together in model space. Bone rotations are local to their parents; do not rotate the root independently to match a different skeleton or animation. Preserve the established orientation and existing animation poses when editing a model unless the user explicitly requests a change. Shared skeleton reference poses must not be altered; use an explicit retarget pose for different animation coordinate systems.");
	OutInput.Instructions += FString::Printf(TEXT(" Output limits: use 1 to %d groups, each with at least one edit, and at most %d edits across all groups. Every array may contain at most %d items; every string may contain at most %d UTF-16 code units. Every number must be finite and between -2147483647 and 2147483647 inclusive; integer fields require whole numbers. Additional operation-specific geometry, reference, lock and scope limits are validated locally."),
		VoxelAssetAIContractLimits::MaxGroups, VoxelAssetAIContractLimits::MaxOperations, VoxelAssetAIContractLimits::MaxArrayItems, VoxelAssetAIContractLimits::MaxStringLength);
	return true;
}

bool FVoxelAssetAIContract::Parse(const FString& InJson, TArray<TSharedPtr<FVoxelAssetAIGroup>>& OutGroups, FString& OutSummary, FString& OutError)
{
	OutGroups.Reset();
	TSharedPtr<FJsonObject> Root;
	TSharedPtr<FJsonObject> Schema;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(InJson), Root) || !Root.IsValid() || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(BuildSchema()), Schema) || !Schema.IsValid())
	{
		OutError = TEXT("The candidate or local schema is invalid.");
		return false;
	}
	if (!ValidateJson(MakeShared<FJsonValueObject>(Root), Schema, Schema, OutError))
	{
		return false;
	}
	OutSummary = Root->GetStringField(TEXT("Summary"));
	const TArray<TSharedPtr<FJsonValue>>& Groups = Root->GetArrayField(TEXT("Groups"));
	if (Groups.Num() < 1 || Groups.Num() > VoxelAssetAIContractLimits::MaxGroups)
	{
		OutError = TEXT("A candidate must contain 1 to 32 command groups.");
		return false;
	}
	int32 OperationCount = 0;
	for (const TSharedPtr<FJsonValue>& Value : Groups)
	{
		const TSharedPtr<FJsonObject> Object = Value->AsObject();
		const TSharedRef<FVoxelAssetAIGroup> Group = MakeShared<FVoxelAssetAIGroup>();
		Group->Summary = Object->GetStringField(TEXT("Summary"));
		const TArray<TSharedPtr<FJsonValue>>& Edits = Object->GetArrayField(TEXT("Edits"));
		if (Edits.IsEmpty() || OperationCount + Edits.Num() > VoxelAssetAIContractLimits::MaxOperations)
		{
			OutError = TEXT("Command groups cannot be empty; a candidate may contain at most 256 operations.");
			return false;
		}
		for (const TSharedPtr<FJsonValue>& EditValue : Edits)
		{
			FVoxelAssetEdit Edit;
			FText Reason;
			if (!FJsonObjectConverter::JsonObjectToUStruct(EditValue->AsObject().ToSharedRef(), FVoxelAssetEdit::StaticStruct(), &Edit, 0, 0, false, &Reason))
			{
				OutError = Reason.ToString();
				return false;
			}
			Group->Edits.Add(MoveTemp(Edit));
		}
		OperationCount += Edits.Num();
		OutGroups.Add(Group);
	}
	return true;
}

template<class T>
void FVoxelAssetAIContract::AppendChanges(FName InDomain, const TArray<T>& InBefore, const TArray<T>& InAfter, TArray<FChange>& OutChanges)
{
	TMap<FGuid, const T*> Previous;
	for (const T& Value : InBefore)
	{
		Previous.Add(Value.Id, &Value);
	}
	for (const T& Value : InAfter)
	{
		const T** Found = Previous.Find(Value.Id);
		if (!Found || !T::StaticStruct()->CompareScriptStruct(*Found, &Value, 0))
		{
			FChange& Change = OutChanges.AddDefaulted_GetRef();
			Change.Domain = InDomain;
			Change.Id = Value.Id;
			Change.bAdded = !Found;
		}
		Previous.Remove(Value.Id);
	}
	for (const auto& Removed : Previous)
	{
		FChange& Change = OutChanges.AddDefaulted_GetRef();
		Change.Domain = InDomain;
		Change.Id = Removed.Key;
		Change.bRemoved = true;
	}
}

void FVoxelAssetAIContract::CollectChanges(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter, TArray<FChange>& OutChanges)
{
	OutChanges.Reset();
	AppendChanges<FVoxelAssetPart>(TEXT("Part"), InBefore.Parts, InAfter.Parts, OutChanges);
	AppendChanges<FVoxelAssetPalette>(TEXT("Palette"), InBefore.Palette, InAfter.Palette, OutChanges);
	AppendChanges<FAnimationAuthoringBone>(TEXT("Bone"), InBefore.Bones, InAfter.Bones, OutChanges);
	AppendChanges<FAnimationAuthoringClip>(TEXT("Clip"), InBefore.Clips, InAfter.Clips, OutChanges);
	AppendChanges<FVoxelAssetPose>(TEXT("Pose"), InBefore.Poses, InAfter.Poses, OutChanges);
	AppendChanges<FVoxelAssetSocket>(TEXT("Socket"), InBefore.Sockets, InAfter.Sockets, OutChanges);
	AppendChanges<FVoxelAssetCollision>(TEXT("Collision"), InBefore.Collision, InAfter.Collision, OutChanges);
	AppendChanges<FVoxelAssetReference>(TEXT("Reference"), InBefore.References, InAfter.References, OutChanges);
	AppendChanges<FVoxelAssetIKChain>(TEXT("IK"), InBefore.RuntimeIKChains, InAfter.RuntimeIKChains, OutChanges);
}

void FVoxelAssetAIContract::CollectPartBranch(const FVoxelAssetData& InData, const FGuid& InRoot, TSet<FGuid>& OutParts)
{
	OutParts.Add(InRoot);
	bool bAdded = true;
	while (bAdded)
	{
		bAdded = false;
		for (const FVoxelAssetPart& Part : InData.Parts)
		{
			if (OutParts.Contains(Part.Parent) && !OutParts.Contains(Part.Id))
			{
				OutParts.Add(Part.Id);
				bAdded = true;
			}
		}
	}
}

void FVoxelAssetAIContract::CollectBoneBranch(const FVoxelAssetData& InData, const FGuid& InRoot, TSet<FGuid>& OutBones)
{
	OutBones.Add(InRoot);
	bool bAdded = true;
	while (bAdded)
	{
		bAdded = false;
		for (const FAnimationAuthoringBone& Bone : InData.Bones)
		{
			if (OutBones.Contains(Bone.Parent) && !OutBones.Contains(Bone.Id))
			{
				OutBones.Add(Bone.Id);
				bAdded = true;
			}
		}
	}
}

bool FVoxelAssetAIContract::CheckScope(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter, EVoxelAssetAIScope InScope, const FGuid& InId, FString& OutError, const TArray<FIntVector>& InSelection)
{
	if (!FVoxelAssetLOD::StaticStruct()->CompareScriptStruct(&InBefore.LOD, &InAfter.LOD, 0) ||
		InBefore.Id != InAfter.Id || InBefore.Name != InAfter.Name || InBefore.Skeleton.ToSoftObjectPath() != InAfter.Skeleton.ToSoftObjectPath() || !FVoxelAssetPaths::StaticStruct()->CompareScriptStruct(&InBefore.Paths, &InAfter.Paths, 0))
	{
		OutError = TEXT("AI cannot change the source identity, name, skeleton asset, LOD settings or output paths.");
		return false;
	}
	if (InScope == EVoxelAssetAIScope::Selection)
	{
		return CheckSelectionScope(InBefore, InAfter, InId, InSelection, OutError);
	}
	TSet<FGuid> Allowed;
	FName Domain;
	if (InScope == EVoxelAssetAIScope::Part)
	{
		if (!InBefore.Parts.ContainsByPredicate([&InId](const FVoxelAssetPart& Part) { return Part.Id == InId; }))
		{
			OutError = TEXT("The selected part does not exist.");
			return false;
		}
		Domain = TEXT("Part");
		CollectPartBranch(InBefore, InId, Allowed);
		TSet<FGuid> AfterBranch;
		CollectPartBranch(InAfter, InId, AfterBranch);
		for (const FGuid& Id : AfterBranch)
		{
			if (!InBefore.Parts.ContainsByPredicate([&Id](const FVoxelAssetPart& Part) { return Part.Id == Id; }))
			{
				Allowed.Add(Id);
			}
		}
	}
	else if (InScope == EVoxelAssetAIScope::Bone)
	{
		if (!InBefore.Bones.ContainsByPredicate([&InId](const FAnimationAuthoringBone& Bone) { return Bone.Id == InId; }))
		{
			OutError = TEXT("The selected bone does not exist.");
			return false;
		}
		Domain = TEXT("Bone");
		CollectBoneBranch(InBefore, InId, Allowed);
		TSet<FGuid> AfterBranch;
		CollectBoneBranch(InAfter, InId, AfterBranch);
		for (const FGuid& Id : AfterBranch)
		{
			if (!InBefore.Bones.ContainsByPredicate([&Id](const FAnimationAuthoringBone& Bone) { return Bone.Id == Id; }))
			{
				Allowed.Add(Id);
			}
		}
	}
	else if (InScope == EVoxelAssetAIScope::Clip)
	{
		if (!InBefore.Clips.ContainsByPredicate([&InId](const FAnimationAuthoringClip& Clip) { return Clip.Id == InId; }))
		{
			OutError = TEXT("The selected animation does not exist.");
			return false;
		}
		Domain = TEXT("Clip");
		Allowed.Add(InId);
	}
	else if (InScope == EVoxelAssetAIScope::Palette)
	{
		if (!InBefore.Palette.ContainsByPredicate([&InId](const FVoxelAssetPalette& Palette) { return Palette.Id == InId; }))
		{
			OutError = TEXT("The selected palette entry does not exist.");
			return false;
		}
		Domain = TEXT("Palette");
		Allowed.Add(InId);
	}
	else if (InScope != EVoxelAssetAIScope::Content)
	{
		OutError = TEXT("No editable scope was specified.");
		return false;
	}
	TArray<FChange> Changes;
	CollectChanges(InBefore, InAfter, Changes);
	for (const FChange& Change : Changes)
	{
		if (Change.Domain == TEXT("Bone") && !InBefore.Skeleton.IsNull())
		{
			OutError = TEXT("AI cannot change the assigned external skeleton. Animations may be edited without changing the reference skeleton.");
			return false;
		}
		if (Change.Domain == TEXT("Reference"))
		{
			OutError = TEXT("Reference assets may only be changed through the asset picker.");
			return false;
		}
		if (InScope == EVoxelAssetAIScope::Content || (Change.Domain == Domain && Allowed.Contains(Change.Id)))
		{
			continue;
		}
		if (InScope == EVoxelAssetAIScope::Part && Change.Domain == TEXT("Palette"))
		{
			bool bUsedOutside = false;
			for (const FVoxelAssetData* Data : {&InBefore, &InAfter})
			{
				for (const FVoxelAssetPart& Part : Data->Parts)
				{
					if (!Allowed.Contains(Part.Id) && (Part.Cells.ContainsByPredicate([&Change](const FVoxelAssetCell& Cell) { return Cell.Palette == Change.Id; }) ||
						Part.Cuboids.ContainsByPredicate([&Change](const FVoxelAssetCuboid& Voxel) { return Voxel.Palette == Change.Id; })))
					{
						bUsedOutside = true;
					}
				}
			}
			if (!bUsedOutside)
			{
				continue;
			}
		}
		OutError = FString::Printf(TEXT("Candidate exceeds the permitted scope: %s %s."), *Change.Domain.ToString(), *Change.Id.ToString(EGuidFormats::DigitsWithHyphens));
		return false;
	}
	return true;
}

bool FVoxelAssetAIContract::CheckSelectionScope(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter, const FGuid& InPart, const TArray<FIntVector>& InSelection, FString& OutError)
{
	if (InSelection.IsEmpty() || InSelection.Num() > MaxSelectionCells)
	{
		OutError = TEXT("An exact selection must contain 1 to 8192 original cell coordinates.");
		return false;
	}
	const FVoxelAssetPart* Before = InBefore.Parts.FindByPredicate([&InPart](const FVoxelAssetPart& Part) { return Part.Id == InPart; });
	const FVoxelAssetPart* After = InAfter.Parts.FindByPredicate([&InPart](const FVoxelAssetPart& Part) { return Part.Id == InPart; });
	if (!Before || !After)
	{
		OutError = TEXT("The exact selection's source part is missing, or the candidate attempts to delete it.");
		return false;
	}
	if (Before->bVariableSizeVoxels || After->bVariableSizeVoxels || !Before->Cuboids.IsEmpty() || !After->Cuboids.IsEmpty())
	{
		OutError = TEXT("Grid-coordinate AI selection does not support variable-size voxels yet.");
		return false;
	}
	TSet<FIntVector> Allowed;
	const int32 Limit = FVoxelAssetLimits().MaxCoordinate;
	for (const FIntVector& Coordinate : InSelection)
	{
		if (Coordinate.X < -Limit || Coordinate.X > Limit || Coordinate.Y < -Limit || Coordinate.Y > Limit || Coordinate.Z < -Limit || Coordinate.Z > Limit)
		{
			OutError = TEXT("An exact selection coordinate is outside the source grid.");
			return false;
		}
		Allowed.Add(Coordinate);
	}
	if (&InBefore == &InAfter)
	{
		return true;
	}
	TArray<FChange> Changes;
	CollectChanges(InBefore, InAfter, Changes);
	for (const FChange& Change : Changes)
	{
		if (Change.Domain != TEXT("Part") || Change.Id != InPart || Change.bAdded || Change.bRemoved)
		{
			OutError = TEXT("An exact cell selection cannot modify other parts, palette entries, bones, animations or auxiliary data.");
			return false;
		}
	}
	for (TFieldIterator<FProperty> Property(FVoxelAssetPart::StaticStruct()); Property; ++Property)
	{
		if (Property->GetFName() != TEXT("Cells") && !Property->Identical_InContainer(Before, After))
		{
			OutError = TEXT("An exact cell selection cannot modify part metadata, including its name, parent, transform, resolution or lock.");
			return false;
		}
	}
	TMap<FIntVector, const FVoxelAssetCell*> Previous;
	Previous.Reserve(Before->Cells.Num());
	for (const FVoxelAssetCell& Cell : Before->Cells)
	{
		Previous.Add(Cell.Position, &Cell);
	}
	for (const FVoxelAssetCell& Cell : After->Cells)
	{
		const FVoxelAssetCell* const* Original = Previous.Find(Cell.Position);
		if ((!Original || !FVoxelAssetCell::StaticStruct()->CompareScriptStruct(*Original, &Cell, 0)) && !Allowed.Contains(Cell.Position))
		{
			OutError = FString::Printf(TEXT("Candidate changed a cell outside the original selection: %s."), *Cell.Position.ToString());
			return false;
		}
		Previous.Remove(Cell.Position);
	}
	for (const auto& Removed : Previous)
	{
		if (!Allowed.Contains(Removed.Key))
		{
			OutError = FString::Printf(TEXT("Candidate removed a cell outside the original selection: %s."), *Removed.Key.ToString());
			return false;
		}
	}
	return true;
}

void FVoxelAssetAIContract::PreserveProtectedFields(const FVoxelAssetData& InSource, TArray<FVoxelAssetEdit>& InOutEdits)
{
	for (FVoxelAssetEdit& Edit : InOutEdits)
	{
		if (const FVoxelAssetPart* Part = InSource.Parts.FindByPredicate([&Edit](const FVoxelAssetPart& Value) { return Value.Id == Edit.Part.Id; }))
		{
			Edit.Part.bLocked = Part->bLocked;
		}
		if (const FVoxelAssetPalette* Palette = InSource.Palette.FindByPredicate([&Edit](const FVoxelAssetPalette& Value) { return Value.Id == Edit.Palette.Id; }))
		{
			Edit.Palette.bLocked = Palette->bLocked;
			Edit.Palette.Material = Palette->Material;
		}
		if (const FAnimationAuthoringBone* Bone = InSource.Bones.FindByPredicate([&Edit](const FAnimationAuthoringBone& Value) { return Value.Id == Edit.Bone.Id; }))
		{
			Edit.Bone.bLocked = Bone->bLocked;
		}
		if (const FVoxelAssetIKChain* Chain = InSource.RuntimeIKChains.FindByPredicate([&Edit](const FVoxelAssetIKChain& Value) { return Value.Id == Edit.RuntimeIKChain.Id; }))
		{
			Edit.RuntimeIKChain.bLocked = Chain->bLocked;
		}
		if (const FAnimationAuthoringClip* Clip = InSource.Clips.FindByPredicate([&Edit](const FAnimationAuthoringClip& Value) { return Value.Id == Edit.Clip.Id; }))
		{
			Edit.Clip.bLocked = Clip->bLocked;
			for (FAnimationAuthoringLayer& Layer : Edit.Clip.Layers)
			{
				const FAnimationAuthoringLayer* Original = Clip->Layers.FindByPredicate([&Layer](const FAnimationAuthoringLayer& Value) { return Value.Id == Layer.Id; });
				Layer.bLocked = Original && Original->bLocked;
			}
		}
		if (const FVoxelAssetSocket* Socket = InSource.Sockets.FindByPredicate([&Edit](const FVoxelAssetSocket& Value) { return Value.Id == Edit.Socket.Id; }))
		{
			Edit.Socket.bLocked = Socket->bLocked;
		}
		if (const FVoxelAssetCollision* Collision = InSource.Collision.FindByPredicate([&Edit](const FVoxelAssetCollision& Value) { return Value.Id == Edit.Collision.Id; }))
		{
			Edit.Collision.bLocked = Collision->bLocked;
		}
	}
}

FString FVoxelAssetAIContract::SerializeEdits(const TArray<FVoxelAssetEdit>& InEdits)
{
	TArray<TSharedPtr<FJsonValue>> Edits;
	for (const FVoxelAssetEdit& Edit : InEdits)
	{
		const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		FJsonObjectConverter::UStructToJsonObject(FVoxelAssetEdit::StaticStruct(), &Edit, Object, 0, 0, &OmitEmbeddedReferenceTexture);
		const TSharedPtr<FJsonObject>* Part = nullptr;
		if (Object->TryGetObjectField(TEXT("part"), Part))
		{
			(*Part)->RemoveField(TEXT("polygonSurface"));
		}
		const TSharedPtr<FJsonObject>* Reference = nullptr;
		if (Object->TryGetObjectField(TEXT("reference"), Reference))
		{
			(*Reference)->RemoveField(TEXT("embeddedTexture"));
		}
		Edits.Add(MakeShared<FJsonValueObject>(Object));
	}
	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetArrayField(TEXT("Edits"), Edits);
	FString Json;
	FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Json));
	return Json;
}

FString FVoxelAssetAIContract::DescribeChanges(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter)
{
	TArray<FChange> Changes;
	CollectChanges(InBefore, InAfter, Changes);
	FString Result;
	for (const FChange& Change : Changes)
	{
		Result += FString::Printf(TEXT("%s %s %s\n"), Change.bAdded ? TEXT("+") : Change.bRemoved ? TEXT("-") : TEXT("~"), *Change.Domain.ToString(), *Change.Id.ToString(EGuidFormats::DigitsWithHyphens));
	}
	return Result;
}
