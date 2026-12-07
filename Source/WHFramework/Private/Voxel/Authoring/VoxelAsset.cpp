#include "Voxel/Authoring/VoxelAsset.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "UObject/UnrealType.h"

void FVoxelAssetData::ClearLegacyOutlinerLocks()
{
	const auto Clear = [](auto& Entries)
	{
		for (auto& Entry : Entries) Entry.bLocked = false;
	};
	Clear(Parts);
	Clear(Bones);
	Clear(Clips);
	Clear(Palette);
	Clear(Sockets);
	Clear(RuntimeIKChains);
	Clear(Collision);
}

UVoxelAsset::UVoxelAsset(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	SetFlags(RF_Transactional);
}

bool UVoxelAsset::IsEditorOnly() const
{
	return true;
}

void UVoxelAsset::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);
	if (Data.Id.IsValid())
	{
		Context.AddTag(FAssetRegistryTag(TEXT("VoxelAssetGuid"), Data.Id.ToString(EGuidFormats::Digits), FAssetRegistryTag::TT_Alphabetical));
	}
}

void UVoxelAsset::PostLoad()
{
	Super::PostLoad();
#if WITH_EDITORONLY_DATA
	if (!AISettings.ReferenceImages_DEPRECATED.IsEmpty())
	{
		// The old generator stored images in front, back, left, right order.
		FFilePath* LegacyOrder[] = {&AISettings.Front, &AISettings.Back, &AISettings.Left, &AISettings.Right};
		const int32 Count = FMath::Min(AISettings.ReferenceImages_DEPRECATED.Num(), static_cast<int32>(UE_ARRAY_COUNT(LegacyOrder)));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			if (LegacyOrder[Index]->FilePath.IsEmpty())
			{
				*LegacyOrder[Index] = MoveTemp(AISettings.ReferenceImages_DEPRECATED[Index]);
			}
		}
		AISettings.ReferenceImages_DEPRECATED.Reset();
	}
#endif
	Data.ClearLegacyOutlinerLocks();
	Revision = FGuid::NewGuid();
}

void UVoxelAsset::PostDuplicate(EDuplicateMode::Type InMode)
{
	Super::PostDuplicate(InMode);
	if (InMode == EDuplicateMode::Normal)
	{
		Data.Id = FGuid::NewGuid();
		Data.Name = GetFName();
		Revision = FGuid::NewGuid();
		LastBuild = FVoxelAssetBuild();
#if WITH_EDITOR
		SetManagedPaths(Data);
#endif
	}
}

#if WITH_EDITOR
void UVoxelAsset::InitializeNewAsset()
{
	if (Data.Id.IsValid())
	{
		return;
	}
	Data.Id = FGuid::NewGuid();
	Data.Name = GetFName();
	SetManagedPaths(Data);
	Revision = FGuid::NewGuid();
	FVoxelAssetPalette Palette;
	Palette.Id = FGuid::NewGuid();
	Palette.Name = TEXT("White");
	Data.Palette.Add(Palette);
	FVoxelAssetPart Part;
	Part.Id = FGuid::NewGuid();
	Part.Name = TEXT("Body");
	Data.Parts.Add(Part);
}

FString UVoxelAsset::GetContentMount() const
{
	const FString Package = GetOutermost()->GetName();
	const int32 End = Package.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1);
	return Package.StartsWith(TEXT("/")) && End != INDEX_NONE ? Package.Left(End) : FString();
}

FString UVoxelAsset::GetPublicationName(FName InAssetName) const
{
	FString Name = InAssetName.IsNone() ? GetName() : InAssetName.ToString();
	Name.TrimStartAndEndInline();
	if (!Name.RemoveFromStart(TEXT("VA_"), ESearchCase::IgnoreCase)) Name.RemoveFromStart(TEXT("DA_"), ESearchCase::IgnoreCase);
	FString Result;
	for (const TCHAR Character : Name)
	{
		Result.AppendChar(Character >= 0x80 || FChar::IsAlnum(Character) || Character == TEXT('_') ? Character : TEXT('_'));
	}
	return Result.IsEmpty() ? TEXT("Asset") : Result;
}

FString UVoxelAsset::GetManagedRoot() const
{
	const FString Mount = GetContentMount();
	return Mount.IsEmpty() ? FString() : Mount / TEXT("__ExternalAsset__/Voxels");
}

FString UVoxelAsset::ResolvePublicationRoot(const FString& InConfiguredRoot) const
{
	FString RelativeRoot = InConfiguredRoot;
	if (!RelativeRoot.RemoveFromStart(TEXT("/Game/"))) return FString();
	const FString Mount = GetContentMount();
	if (Mount.IsEmpty()) return FString();
	const FString Root = Mount / RelativeRoot;
	return IsPublicationPath(Root) ? Root : FString();
}

bool UVoxelAsset::IsPublicationPath(const FString& InPackageName) const
{
	const FString Mount = GetContentMount();
	return !Mount.IsEmpty() && InPackageName.StartsWith(Mount + TEXT("/")) &&
		!InPackageName.Equals(Mount / TEXT("__ExternalAsset__")) &&
		!InPackageName.StartsWith(Mount / TEXT("__ExternalAsset__") + TEXT("/")) &&
		FPackageName::IsValidLongPackageName(InPackageName);
}

void UVoxelAsset::SetManagedPaths(FVoxelAssetData& InOutData, const FString& InDomain) const
{
	const FString Root = GetManagedRoot();
	const FString Directory = Root / InOutData.Id.ToString(EGuidFormats::Digits);
	InOutData.Paths.Meshes = Directory;
	InOutData.Paths.Materials = Directory;
	InOutData.Paths.Animations = Directory;
	InOutData.Paths.Textures = Directory;
	InOutData.Paths.DataAssets = Directory;
	InOutData.Paths.IconSources = Directory;
}

TArray<FName> UVoxelAsset::GetRecoveryProperties() const
{
	return {GET_MEMBER_NAME_CHECKED(UVoxelAsset, LastBuild),
		GET_MEMBER_NAME_CHECKED(UVoxelAsset, ThumbnailFraming), GET_MEMBER_NAME_CHECKED(UVoxelAsset, AISettings),
		GET_MEMBER_NAME_CHECKED(UAssetBase, DisplayName)};
}

void UVoxelAsset::PostEditChangeProperty(FPropertyChangedEvent& InEvent)
{
	if (InEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UVoxelAsset, ThumbnailFraming))
	{
		Revision = FGuid::NewGuid();
	}
	Super::PostEditChangeProperty(InEvent);
}

void UVoxelAsset::PostEditUndo()
{
	Super::PostEditUndo();
	// Undo 回到相同内容也不能重新接纳旧异步结果。
	Revision = FGuid::NewGuid();
}
#endif
