#pragma once

class FVoxelTerrainResourceLease;

#include "CoreMinimal.h"
#include "Voxel/Generation/VoxelGenerationRecipe.h"

using FVoxelCaveColumnSampler =
	TFunctionRef<
		bool(
			const FIntVector&,
			FVoxelColumnSample&)>;

struct WHFRAMEWORK_API FVoxelCaveSegment
{
	FIntVector Start = FIntVector::ZeroValue;
	FIntVector End = FIntVector::ZeroValue;
	int32 Radius = 2;
	// Walkable segments use Start/End as floor elevations. Wall shape is (left, right, crown) in cells.
	int32 PassageHalfWidth = 0;
	int32 PassageHeight = 0;
	FIntVector StartWallShape = FIntVector::ZeroValue;
	FIntVector EndWallShape = FIntVector::ZeroValue;
	// Signed extra walkable width at Start/End. Positive opens a chamber to the left of travel.
	FIntPoint ChamberWidths = FIntPoint::ZeroValue;

	bool IsValid() const
	{
		return Radius > 0;
	}
};

enum class EVoxelCaveCell : uint8
{
	Unchanged,
	NaturalCavity,
	PassageFloor,
	Passage
};

struct FVoxelCaveCellSample
{
	EVoxelCaveCell Kind = EVoxelCaveCell::Unchanged;
	double PassageDistanceSquared = TNumericLimits<double>::Max();

	bool IsCarved() const { return Kind == EVoxelCaveCell::Passage || Kind == EVoxelCaveCell::NaturalCavity; }
	bool IsProtected() const { return Kind == EVoxelCaveCell::Passage || Kind == EVoxelCaveCell::PassageFloor; }
};

struct WHFRAMEWORK_API FVoxelCaveEntrance
{
	FVoxelStableId Id;
	FIntVector MouthCenter = FIntVector::ZeroValue;
	FVector2D Facing = FVector2D(1.0, 0.0);
	int32 HalfWidth = 0;
	int32 Height = 0;
	int32 Clearance = 0;
	FIntVector InteriorJoin = FIntVector::ZeroValue;
};

struct WHFRAMEWORK_API FVoxelCavePlan
{
	// 原正文 grant 的共享来源；深层 backing 先析构，controller deleter 仍保活到最后 weak。
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResourceLease;
	TArray<FVoxelCaveSegment> Segments;
	TArray<FVoxelCaveEntrance> Entrances;
	TArray<FVoxelGenerationBounds> ClearVolumes;

	// 生成所属瓦片不等于内容范围，跨瓦片树冠、结构和洞穴必须计入实际影响范围。
	bool AffectsBounds(const FVoxelGenerationBounds& InBounds) const
	{
		return InfluenceBounds.IsValid && InfluenceBounds.Intersect(FBox(FVector(InBounds.Min), FVector(InBounds.Max)));
	}

	/** active 模式的可写 backing 必须属于当前 retained scope；完整跨瓦片内容不裁 owner bounds。 */
	bool Finalize(
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr);
#if WITH_DEV_AUTOMATION_TESTS
	void Finalize();
#endif
	bool Carves(const FIntVector& InCell) const;
	bool ProtectsFloor(const FIntVector& InCell) const;
	void SampleCell(const FIntVector& InCell, FVoxelCaveCellSample& InOutSample) const;
	/** 包含所有嵌套 section backing，不重复计根对象/controller。 */
	uint64 GetAllocatedBytes() const;

private:
	friend class FVoxelCaveGenerator;
	void ReleaseBacking();

	FBox InfluenceBounds = FBox(ForceInit);
	TMap<FIntVector, TArray<int32>>
		SegmentIndicesBySection;
	TMap<FIntVector, TArray<int32>>
		ClearVolumeIndicesBySection;
};

class WHFRAMEWORK_API FVoxelCaveGenerator
{
public:
	explicit FVoxelCaveGenerator(
		TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> InRecipe);

	/** active 输出只能是新正文或当前 scope 的 retained 正文；失败保持旧 OutPlan。 */
	bool BuildPlan(
		const FVoxelGenerationBounds& InBounds,
		FVoxelCaveColumnSampler InColumnSampler,
		FVoxelCavePlan& OutPlan,
		FString& OutError,
		const TAtomic<bool>* InCancel = nullptr) const;

	static int32 GetMaximumReach(const FVoxelGenerationSettings& InSettings)
	{
		const int64 ChamberReach = FMath::Max<int64>(MaximumRoomRadius, int64(InSettings.CaveMainRadius) + 1);
		const int64 PassageReach = FMath::Max<int64>(InSettings.CaveMainRadius, (int64(InSettings.CaveEntranceMinWidth) + 1) / 2) + MaximumWallExtension + ChamberReach + 1;
		const int64 NaturalReach = int64(FMath::Max(InSettings.CaveMainRadius, InSettings.CaveBranchRadius)) + MaximumRoomRadius + 8;
		return int32(FMath::Min<int64>(MAX_int32, int64(MaximumSegments) * MaximumSegmentLength +
			int64(InSettings.CaveEntranceLength) + InSettings.CaveEntranceClearance + FMath::Max(PassageReach, NaturalReach)));
	}

private:
	FIntPoint GetPassageDimensions() const;
	FVoxelCaveSegment MakePassage(const FIntVector& InStart, const FIntVector& InEnd, int32 InRadius) const;
	FIntVector GetWallShape(const FIntVector& InNode) const;

	bool TryBuildSystem(
		const FIntPoint& InAnchorGrid,
		const FVoxelGenerationBounds& InOwnerBounds,
		FVoxelCaveColumnSampler InColumnSampler,
		TArray<FVoxelCaveSegment>& OutSegments,
		TArray<FVoxelCaveEntrance>& OutEntrances,
		TArray<FVoxelGenerationBounds>& OutClearVolumes,
		FString& OutError,
		const TAtomic<bool>* InCancel) const;

	bool AddBranch(
		FRandomStream& InStream,
		const FIntVector& InStart,
		double InYaw,
		double InPitch,
		FVoxelCaveColumnSampler InColumnSampler,
		TArray<FVoxelCaveSegment>& OutSegments,
		FString& OutError,
		const TAtomic<bool>* InCancel) const;

	bool BuildEntranceCorridor(
		FRandomStream& InStream,
		const FIntPoint& InStartXY,
		const FVoxelColumnSample& InStartColumn,
		FVoxelCaveColumnSampler InColumnSampler,
		TArray<FVoxelCaveSegment>& InOutSegments,
		TArray<FVoxelGenerationBounds>& InOutClearVolumes,
		FVoxelCaveEntrance& OutEntrance,
		FIntVector& OutEnd,
		double& OutYaw,
		FString& OutError,
		const TAtomic<bool>* InCancel) const;

	bool ClampBelowSurface(
		const FIntVector& InPosition,
		FVoxelCaveColumnSampler InColumnSampler,
		FIntVector& OutPosition) const;

	bool IsDeepEnoughForInterior(
		const FIntVector& InPosition,
		FVoxelCaveColumnSampler InColumnSampler) const;

private:
	static constexpr int32 MinimumSegments = 14;
	static constexpr int32 MaximumSegments = 28;
	static constexpr int32 MinimumSegmentLength = 3;
	static constexpr int32 MaximumSegmentLength = 6;
	static constexpr int32 MaximumRoomRadius = 4;
	static constexpr int32 MaximumWallExtension = 4;

	TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> Recipe;
};
