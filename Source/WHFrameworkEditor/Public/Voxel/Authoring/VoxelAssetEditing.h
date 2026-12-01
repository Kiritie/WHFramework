#pragma once

#include "CoreMinimal.h"
#include "Templates/Atomic.h"
#include "Voxel/Authoring/VoxelAssetTypes.h"
#include "VoxelAssetEditing.generated.h"

class UVoxelAsset;
class UVoxelAssetPreset;

UENUM()
enum class EVoxelAssetEdit : uint8
{
	None = 0,
	SetPart,
	RemovePart,
	SetPartLock,
	FillBox,
	EraseBox,
	PaintBox,
	SetCells,
	EraseCells,
	FloodPaint,
	DrawLine,
	ResamplePart,
	TransformCells,
	CopyCells,
	ExtrudeCells,
	MirrorCells,
	SetPalette,
	RemovePalette,
	SetBone,
	RemoveBone,
	BindCells,
	AutoBind,
	SetClip,
	RemoveClip,
	SetKey,
	RemoveKey,
	RetimeClip,
	MoveKeys,
	CopyKeys,
	MirrorPose,
	SetContact,
	RemoveContact,
	SetMarker,
	RemoveMarker,
	SetSocket,
	RemoveSocket,
	SetCollision,
	RemoveCollision,
	SetReference,
	RemoveReference,
	SetPose,
	RemovePose,
	ApplyPose,
	SetPaths,
	SetSkeleton,
	PackPartCuboids,
	AddCuboid,
	ReplaceCuboid,
	EraseCuboidRegion,
	PaintCuboidRegion,
	BindCuboidRegion,
	UnpackPartCuboids,
	SetRuntimeIKChains,
	SetRuntimeIKChain,
	RemoveRuntimeIKChain
};

USTRUCT()
struct WHFRAMEWORKEDITOR_API FVoxelAssetEdit
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere)
	EVoxelAssetEdit Type = EVoxelAssetEdit::None;

	UPROPERTY(EditAnywhere)
	FGuid Target;

	UPROPERTY(EditAnywhere)
	FGuid Secondary;

	UPROPERTY(EditAnywhere)
	FIntVector Minimum = FIntVector::ZeroValue;

	UPROPERTY(EditAnywhere)
	FIntVector Maximum = FIntVector::ZeroValue;

	UPROPERTY(EditAnywhere)
	TArray<FIntVector> Selection;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetCell> Cells;

	UPROPERTY(EditAnywhere)
	FVoxelAssetCuboid Cuboid;

	UPROPERTY(EditAnywhere)
	FVector OriginalCuboidMinimumCm = FVector::ZeroVector;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetWeight> Weights;

	/** Bones eligible for automatic binding. Empty uses the entire skeleton. */
	UPROPERTY(EditAnywhere)
	TArray<FGuid> InfluenceBones;

	UPROPERTY(EditAnywhere)
	TMap<FGuid, FGuid> BonePairs;

	UPROPERTY(EditAnywhere)
	TArray<FVoxelAssetIKChain> RuntimeIKChains;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FVoxelAssetIKChain RuntimeIKChain;

	UPROPERTY(EditAnywhere)
	FTransform Transform = FTransform::Identity;

	UPROPERTY(EditAnywhere)
	int32 Frame = 0;

	UPROPERTY(EditAnywhere)
	int32 Count = 1;

	UPROPERTY(EditAnywhere)
	int32 Axis = 0;

	UPROPERTY(EditAnywhere)
	bool bValue = false;

	UPROPERTY(EditAnywhere)
	FVoxelAssetPart Part;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FVoxelAssetPalette Palette;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FAnimationAuthoringBone Bone;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FAnimationAuthoringClip Clip;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FAnimationAuthoringKey Key;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FAnimationAuthoringContact Contact;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FAnimationAuthoringMarker Marker;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FVoxelAssetSocket Socket;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FVoxelAssetCollision Collision;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FVoxelAssetReference Reference;

	UPROPERTY(EditAnywhere, meta = (ShowOnlyInnerProperties))
	FVoxelAssetPose Pose;

	UPROPERTY(EditAnywhere)
	FVoxelAssetPaths Paths;

	UPROPERTY(EditAnywhere)
	TSoftObjectPtr<USkeleton> Skeleton;
};

UCLASS()
class WHFRAMEWORKEDITOR_API UVoxelAssetOperation : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "NoCategory", meta = (ShowOnlyInnerProperties))
	FVoxelAssetEdit Edit;
};

UENUM()
enum class EVoxelAssetPartVoxelMode : uint8
{
	FixedGrid UMETA(DisplayName = "Fixed Grid"),
	VariableSize UMETA(DisplayName = "Variable Size")
};

USTRUCT()
struct FVoxelAssetPartVoxelDetails
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, NonTransactional)
	EVoxelAssetPartVoxelMode VoxelMode = EVoxelAssetPartVoxelMode::FixedGrid;
};

struct WHFRAMEWORKEDITOR_API FVoxelAssetLimits
{
	int32 MaxCells = 500000;
	int32 MaxParts = 256;
	int32 MaxPalette = 64;
	int32 MaxBones = 256;
	int32 MaxClips = 128;
	int32 MaxFrames = 18000;
	int32 MaxCoordinate = 4096;
	int32 MaxVertices = 4000000;
	int32 MaxOperations = 4096;
};

struct FVoxelAssetPresentationEdit
{
	EVoxelAssetEdit Type = EVoxelAssetEdit::None;
	FGuid Target;
	FName Field;
};

class WHFRAMEWORKEDITOR_API FVoxelAssetEditing
{
public:
	static bool BuildPresetCandidate(const UVoxelAsset& InAsset, const UVoxelAssetPreset& InPreset, const TMap<FName, FLinearColor>& InColors, FVoxelAssetData& OutCandidate, FString& OutError, const TMap<FName, FName>* InPartChoices = nullptr, bool bUseCurrentSource = false);
	// 派生资产归源资产所在的内容挂载点；源资产本身仍由用户选择位置。
	static FString ManagedRoot(const UVoxelAsset& InAsset);
	static void SetManagedPaths(const UVoxelAsset& InAsset, FVoxelAssetData& InOutData, const FString& InDomain = FString());
	static bool ValidateManagedPaths(const UVoxelAsset& InAsset, FString& OutError);
	static bool ValidateManagedPaths(const UVoxelAsset& InAsset, const FVoxelAssetData& InData, FString& OutError);
	static bool FindIdentityAssets(const FGuid& InId, TArray<FSoftObjectPath>& OutAssets, FString& OutError);
	static bool ValidateUniqueIdentity(const UVoxelAsset& InAsset, FString& OutError);
	/** Read-only inventory for an explicit cross-mount relocation; does not rename assets. */
	static bool PlanManagedRelocation(const UVoxelAsset& InAsset, TMap<FSoftObjectPath, FString>& OutDestinations, FString& OutError);
	/** Explicit, journaled relocation. Calling again resumes an interrupted operation. */
	static bool ExecuteManagedRelocation(UVoxelAsset& InAsset, FString& OutReport);
	static bool Validate(const FVoxelAssetData& InData, FString& OutError, const TAtomic<bool>* InCancel = nullptr);
	static bool ValidateForMode(const FVoxelAssetData& InData, EVoxelAssetRenderMode InMode, FString& OutError, const TAtomic<bool>* InCancel = nullptr);
	static bool SupportsEdit(EVoxelAssetRenderMode InMode, EVoxelAssetEdit InEdit);
	static bool ImportPolygonSurface(UVoxelAsset& InAsset, const FGuid& InRevision, const FGuid& InPart, const FString& InFilename, const FGuid& InPalette, FString& OutError);
	static bool ImportPolygonAssembly(UVoxelAsset& InAsset, const FGuid& InRevision, const FString& InFilename, FString& OutError);
	static bool ExportPolygonSurface(const UVoxelAsset& InAsset, const FGuid& InPart, const FString& InFilename, FString& OutError);
	static bool ImportPolygonWeights(UVoxelAsset& InAsset, const FGuid& InRevision, const FGuid& InPart, const FString& InFilename, FString& OutError);
	static bool ExportPolygonWeights(const UVoxelAsset& InAsset, const FGuid& InPart, const FString& InFilename, FString& OutError);
	static bool ImportTransferPackage(UVoxelAsset& InAsset, const FGuid& InRevision, const FString& InDirectory, FString& OutError);
	static bool ImportTransferFile(UVoxelAsset& InAsset, const FGuid& InRevision, const FGuid& InPart, const FString& InFilename, FString& OutError);
	static bool ExportTransferPackage(const UVoxelAsset& InAsset, const FGuid& InPart, const FString& InDirectory, FString& OutError);
	static bool CommitPolygonColors(UVoxelAsset& InAsset, const FGuid& InRevision, const FGuid& InPart,
		const TMap<int32, FColor>& InColors, const FText& InLabel, FString& OutError);
	/** Check that a candidate preserves locked content and its dependencies. */
	static bool CheckLocks(const FVoxelAssetData& InBefore, const FVoxelAssetData& InAfter, bool bInAllowUnlock, FString& OutError);
	static FString Fingerprint(const FVoxelAssetData& InData);
	static bool Stage(const FVoxelAssetData& InData, const TArray<FVoxelAssetEdit>& InEdits, FVoxelAssetData& OutCandidate, FString& OutError, bool bInAllowUnlock = false, const TAtomic<bool>* InCancel = nullptr);
	static bool Commit(UVoxelAsset& InAsset, const FGuid& InExpectedRevision, const FVoxelAssetData& InCandidate, const FText& InLabel, FString& OutError, const FVoxelAssetGenerationRecord* InRecord = nullptr);
	static bool IsPresentationProperty(EVoxelAssetEdit InType, const FProperty& InProperty);
	static bool SelectConnected(const FVoxelAssetPart& InPart, const FIntVector& InSeed, TArray<FIntVector>& OutSelection, FString& OutError);
	static bool SaveRecovery(const UVoxelAsset& InAsset, FString& OutError);
	static TUniqueFunction<bool(FString&)> PrepareRecoveryWrite(const UVoxelAsset& InAsset, FString& OutError);
	static bool LoadRecovery(UVoxelAsset& InAsset, FString& OutError);
	static bool ExportJson(const UVoxelAsset& InAsset, const FString& InFilename, FString& OutError, bool bCompress = false);
	static bool ImportJson(UVoxelAsset& InAsset, const FString& InFilename, FString& OutError);

private:
	static bool ImportTransferManifest(UVoxelAsset& InAsset, const FGuid& InRevision, const FString& InFilename,
		const class FJsonObject& InManifest, FString& OutError);
	static bool ImportSnapshotObject(UVoxelAsset& InAsset, const TSharedRef<class FJsonObject>& InRoot, FString& OutError);
	static bool CommitTransferAssembly(UVoxelAsset& InAsset, const FGuid& InRevision, const FJsonObject& InManifest,
		const FString& InDirectory, bool bInSameSource, FVoxelAssetData&& InCandidate, FString& OutError);
	friend class FVoxelAssetToolkit;
	friend class FVoxelAssetRecoveryBackgroundTest;
	static bool CommitStagedPresentation(UVoxelAsset& InAsset, const FGuid& InExpectedRevision, const FVoxelAssetData& InCandidate,
		const FVoxelAssetPresentationEdit& InEdit, const FText& InLabel, FString& OutError);
	static bool Apply(FVoxelAssetData& InOutData, const FVoxelAssetEdit& InEdit, bool bInAllowUnlock, FString& OutError, const TAtomic<bool>* InCancel);
	static bool EditCells(FVoxelAssetData& InOutData, const FVoxelAssetEdit& InEdit, FString& OutError, const TAtomic<bool>* InCancel);
	static void Normalize(FVoxelAssetData& InOutData);
};
