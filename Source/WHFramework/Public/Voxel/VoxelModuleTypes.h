#pragma once
#include "UObject/PrimaryAssetId.h"
#include "Voxel/VoxelAuthoringTypes.h"
#include "CoreMinimal.h"
#include "SaveGame/SaveGameModuleTypes.h"
#include "Voxel/Generation/VoxelGenerationTypes.h"
#include "VoxelModuleTypes.generated.h"

class UVoxelWorldGenerationProfile;
UENUM(BlueprintType)
enum class EVoxelWorldState:uint8{None,Initializing,Running,Closing,Failed};
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelItem:public FSaveData
{
    GENERATED_BODY()
    UPROPERTY(EditAnywhere,BlueprintReadWrite) FPrimaryAssetId VoxelAssetID;
    UPROPERTY(EditAnywhere,BlueprintReadWrite,meta=(ClampMin="0",ClampMax="65535")) int32 State=0;
    UPROPERTY(EditAnywhere,BlueprintReadWrite,meta=(ClampMin="1")) int32 Count=1;
    FVoxelItem()=default;
    FVoxelItem(const FPrimaryAssetId& ID,int32 S=0,int32 N=1):VoxelAssetID(ID),State(S),Count(N){}
    virtual bool IsValid()const override;
};
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelHitResult
{
    GENERATED_BODY()
    UPROPERTY(BlueprintReadOnly) bool bHit=false;
    UPROPERTY(BlueprintReadOnly) bool bNeedsData=false;
    UPROPERTY(BlueprintReadOnly) FIntVector Index=FIntVector::ZeroValue;
    UPROPERTY(BlueprintReadOnly) FIntVector PlacementIndex=FIntVector::ZeroValue;
    UPROPERTY(BlueprintReadOnly) FVector Point=FVector::ZeroVector;
    UPROPERTY(BlueprintReadOnly) FVector Normal=FVector::ZeroVector;
    UPROPERTY(BlueprintReadOnly) FVoxelItem VoxelItem;
    bool IsValid()const{return bHit&&VoxelItem.IsValid();}
};
USTRUCT(BlueprintType)
  struct WHFRAMEWORK_API FVoxelPrefabCell
  {
      GENERATED_BODY()
      UPROPERTY(EditAnywhere,BlueprintReadWrite) FIntVector Offset=FIntVector::ZeroValue;
      UPROPERTY(EditAnywhere,BlueprintReadWrite) FVoxelItem Item;
      UPROPERTY(EditAnywhere,BlueprintReadWrite) bool bClear=false;
  };
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelPrefabObject
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    FPrimaryAssetId Definition;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    FGuid SourceId;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    FIntVector Offset = FIntVector::ZeroValue;

    /** 相对于锚点的完整物体变换；平移以厘米计。 */
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    FTransform RelativeTransform = FTransform::Identity;

    UPROPERTY(EditAnywhere, BlueprintReadWrite, meta=(ClampMin="0", ClampMax="3"))
    uint8 Yaw = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    TArray<uint8> State;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    int64 CapturedWorldTicks = 0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    double CapturedWorldSeconds = 0.0;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    bool bActive = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    bool bLocked = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    bool bCollisionEnabled = true;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    bool bLightVisible = false;

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    float MotionAlpha = 0.f;
};

USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelPrefabSaveData : public FSaveData
{
    GENERATED_BODY()

    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    TArray<FVoxelPrefabCell> Cells;
    UPROPERTY(EditAnywhere, BlueprintReadWrite)
    TArray<FVoxelPrefabObject> Objects;
};
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelWorldSaveData :
	public FSaveData
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (ToolTip = "世界使用的共享地形生成配方。"))
	TSoftObjectPtr<UVoxelWorldGenerationProfile> GenerationProfile;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (ToolTip = "世界生成种子；自动生成世界时设为零会选择随机正种子。"))
	int32 Seed = 1;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, meta = (ToolTip = "世界的地形类型；超平坦模式在零高度提供一层草地。"))
	EVoxelTerrainType TerrainType = EVoxelTerrainType::Default;

	UPROPERTY()
	TArray<uint8> ManifestBytes;
};
USTRUCT(BlueprintType)
struct WHFRAMEWORK_API FVoxelModuleSaveData :
	public FVoxelWorldSaveData
{
	GENERATED_BODY()
};
