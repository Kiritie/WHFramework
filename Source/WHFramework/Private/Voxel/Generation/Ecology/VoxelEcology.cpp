#include "Voxel/Generation/Ecology/VoxelEcology.h"

#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Misc/StringBuilder.h"

#include "Voxel/Generation/VoxelGenerationMath.h"
#include "Voxel/Generation/VoxelGenerationAllocation.h"

namespace
{
	constexpr uint64 TreeSalt = 0x62CEBFAD38B9C4D1ull;
	constexpr uint64 GrassSalt = 0x1987D4A6723FE901ull;
	constexpr uint64 TreeHeightSalt = 0x04C2A27F81DE930Bull;
	constexpr uint64 GrassFillSalt = 0x8D923F7415B7CA61ull;
	constexpr uint64 FlowerSalt = 0x464C4F5745525041ull;
	constexpr uint64 FlowerFillSalt = 0x464C4F5745524649ull;
	constexpr uint64 FlowerTypeSalt = 0x464C4F5745525459ull;
	constexpr uint8 GrassPriority = 1;
	constexpr uint8 FlowerPriority = 2;
	constexpr uint8 LeafPriority = 2;
	constexpr uint8 TrunkPriority = 3;
}

bool FVoxelEcologyPlan::Reserve(const int32 InWriteCount, FString& OutError)
{
	return VoxelGenerationAllocation::RetainArray(Writes, InWriteCount, OutError) &&
		VoxelGenerationAllocation::RetainMap(ResolvedWrites, InWriteCount, OutError);
}

bool FVoxelEcologyPlan::Finalize(FString* OutError)
{
	FString LocalError;
	if (!VoxelGenerationAllocation::RetainMap(ResolvedWrites, Writes.Num(), OutError ? *OutError : LocalError))
	{
		return false;
	}
	Writes.RemoveAll([](const FVoxelEcologyPlanWrite& Write)
	{
		return !VoxelGeneration::IsWorldCell(Write.Position.X) ||
			!VoxelGeneration::IsWorldCell(Write.Position.Y) ||
			!VoxelGeneration::IsWorldCell(Write.Position.Z);
	});
	InfluenceBounds.Init();
	ResolvedWrites.Reset();

	for (const FVoxelEcologyPlanWrite& Write : Writes)
	{
		InfluenceBounds += FVector(Write.Position);
		InfluenceBounds += FVector(Write.Position) + FVector(1.0);
		FVoxelEcologyPlanWrite* Existing = ResolvedWrites.Find(Write.Position);
		if (!Existing || Write.Priority > Existing->Priority ||
			(Write.Priority == Existing->Priority && Existing->OwnerId < Write.OwnerId))
		{
			ResolvedWrites.Add(Write.Position, Write);
		}
	}
	if (OutError)
	{
		OutError->Reset();
	}
	return true;
}

bool FVoxelEcologyPlan::Sample(const FIntVector& InPosition, uint32& OutValue) const
{
	const FVoxelEcologyPlanWrite* Write = ResolvedWrites.Find(InPosition);
	if (!Write)
	{
		return false;
	}
	OutValue = Write->Value;
	return true;
}

const FVoxelEcologyPlanWrite* FVoxelEcologyPlan::FindWrite(const FIntVector& InPosition) const
{
	return ResolvedWrites.Find(InPosition);
}

uint64 FVoxelEcologyPlan::GetAllocatedBytes() const
{
	return VoxelGenerationAllocation::AllocatedBytes(Writes) +
		VoxelGenerationAllocation::AllocatedBytes(ResolvedWrites);
}

FVoxelEcologyGenerator::FVoxelEcologyGenerator(
	TSharedRef<const FVoxelGenerationRecipe, ESPMode::ThreadSafe> InRecipe)
	: Recipe(InRecipe)
{
}

int32 FVoxelEcologyGenerator::EffectiveChance(
	const int32 InChancePermille,
	const int32 InDensityPermille)
{
	const int64 Scaled = static_cast<int64>(InChancePermille) * static_cast<int64>(InDensityPermille);
	return FMath::Clamp(static_cast<int32>(Scaled / 1000), 0, 1000);
}

FVoxelEcologySample FVoxelEcologyGenerator::Sample(const FVoxelColumnSample& InColumn) const
{
	FVoxelEcologySample Result;
	Result.BiomeIndex = InColumn.BiomeIndex;
	if (!Recipe->Biomes.IsValidIndex(InColumn.BiomeIndex))
	{
		Result.TreeRejectReason = EVoxelEcologyRejectReason::Biome;
		Result.FlowerRejectReason = EVoxelEcologyRejectReason::Biome;
		return Result;
	}
	const FVoxelBiomeEcologyModifier& Modifier = Recipe->Biomes[InColumn.BiomeIndex].Ecology;
	const FVoxelTreeGenerationSettings& Tree = Recipe->Settings.Ecology.Tree;
	const FVoxelGrassGenerationSettings& Grass = Recipe->Settings.Ecology.Grass;
	const FVoxelFlowerGenerationSettings& Flower = Recipe->Settings.Ecology.Flower;
	const bool bRiverBed = InColumn.RiverZone == EVoxelRiverSurfaceZone::ChannelBed;
	const bool bWetMargin = InColumn.RiverZone == EVoxelRiverSurfaceZone::WetMargin;
	const bool bDryBank = InColumn.RiverZone == EVoxelRiverSurfaceZone::DryBank;
	if (!Modifier.bAllowTrees || Modifier.TreeDensityScalePermille == 0)
	{
		Result.TreeRejectReason = EVoxelEcologyRejectReason::Biome;
	}
	else if (InColumn.bOcean || InColumn.bLake || bRiverBed || bWetMargin || bDryBank ||
		(!Tree.bAllowNearWater &&
		(InColumn.bRiver || InColumn.bLake || InColumn.bCoast)))
	{
		Result.TreeRejectReason = EVoxelEcologyRejectReason::Water;
	}
	else if (InColumn.SlopePermille > Tree.MaxSlopePermille)
	{
		Result.TreeRejectReason = EVoxelEcologyRejectReason::Slope;
	}
	else if (!Tree.Temperature.Contains(InColumn.Climate.TemperatureQ15))
	{
		Result.TreeRejectReason = EVoxelEcologyRejectReason::Temperature;
	}
	else if (!Tree.Moisture.Contains(InColumn.Climate.MoistureQ15))
	{
		Result.TreeRejectReason = EVoxelEcologyRejectReason::Moisture;
	}
	else
	{
		Result.bTreeAllowed = Tree.bEnabled;
		Result.TreeDensity = static_cast<uint16>(FMath::Clamp(
			static_cast<int64>(EffectiveChance(Tree.ChancePermille, Tree.DensityPermille)) *
			Modifier.TreeDensityScalePermille / 1000, 0ll, 1000ll));
	}
	Result.bGrassAllowed = Grass.bEnabled && Modifier.bAllowGrass &&
		Modifier.GrassDensityScalePermille > 0 && !InColumn.bOcean &&
		!InColumn.bLake && !bRiverBed &&
		(InColumn.SurfaceMaterial == Recipe->Palette.Grass || InColumn.SurfaceMaterial == Recipe->Biomes[InColumn.BiomeIndex].DefaultSurface ||
			((bWetMargin || bDryBank) && Recipe->Ecology.NaturalDecorations.Contains(TEXT("Reed")))) &&
		InColumn.SlopePermille <= Grass.MaxSlopePermille &&
		Grass.Temperature.Contains(InColumn.Climate.TemperatureQ15) &&
		Grass.Moisture.Contains(InColumn.Climate.MoistureQ15) &&
		(Grass.bAllowNearWater || (!InColumn.bRiver && !InColumn.bLake && !InColumn.bCoast));
	if (Result.bGrassAllowed)
	{
		Result.GrassDensity = static_cast<uint16>(FMath::Clamp(
			static_cast<int64>(EffectiveChance(Grass.ChancePermille, Grass.DensityPermille)) *
			Modifier.GrassDensityScalePermille *
			(bWetMargin || bDryBank ? 1 : 2) / 2000, 0ll, 1000ll));
	}
	if (!Flower.bEnabled || !Modifier.bAllowFlowers ||
		Modifier.FlowerDensityScalePermille == 0)
	{
		Result.FlowerRejectReason = EVoxelEcologyRejectReason::Biome;
	}
	else if (InColumn.bOcean || InColumn.bLake || InColumn.bRiver || InColumn.bCoast ||
		bRiverBed || bWetMargin)
	{
		Result.FlowerRejectReason = EVoxelEcologyRejectReason::Water;
	}
	else if (InColumn.SlopePermille > Flower.MaxSlopePermille)
	{
		Result.FlowerRejectReason = EVoxelEcologyRejectReason::Slope;
	}
	else if (!Flower.Temperature.Contains(InColumn.Climate.TemperatureQ15))
	{
		Result.FlowerRejectReason = EVoxelEcologyRejectReason::Temperature;
	}
	else if (!Flower.Moisture.Contains(InColumn.Climate.MoistureQ15))
	{
		Result.FlowerRejectReason = EVoxelEcologyRejectReason::Moisture;
	}
	else if (InColumn.SurfaceMaterial == Recipe->Palette.Air ||
		InColumn.SurfaceMaterial == Recipe->Palette.Sand ||
		InColumn.SurfaceMaterial == MAX_uint16)
	{
		Result.FlowerRejectReason = EVoxelEcologyRejectReason::Surface;
	}
	else
	{
		Result.bFlowerAllowed = true;
		Result.FlowerDensity = static_cast<uint16>(FMath::Clamp(
			static_cast<int64>(EffectiveChance(Flower.ChancePermille,
				Flower.DensityPermille)) * Modifier.FlowerDensityScalePermille *
			(InColumn.RiverZone == EVoxelRiverSurfaceZone::Floodplain ? 1 : 2) /
			2000, 0ll, 1000ll));
	}
	return Result;
}

FVoxelTreeSpecies FVoxelEcologyGenerator::SelectTreeSpecies(const FVoxelColumnSample& InColumn, const FVoxelStableId& InTreeId) const
{
	int32 EligibleCount = 0;
	for (const FVoxelTreeSpecies& Species : Recipe->Ecology.TreeSpecies)
	{
		if (Species.Temperature.Contains(InColumn.Climate.TemperatureQ15) &&
			Species.Moisture.Contains(InColumn.Climate.MoistureQ15))
		{
			++EligibleCount;
		}
	}
	if (EligibleCount > 0)
	{
		int32 SelectedIndex = static_cast<int32>(InTreeId.Low % EligibleCount);
		for (const FVoxelTreeSpecies& Species : Recipe->Ecology.TreeSpecies)
		{
			if (Species.Temperature.Contains(InColumn.Climate.TemperatureQ15) &&
				Species.Moisture.Contains(InColumn.Climate.MoistureQ15) && SelectedIndex-- == 0)
			{
				return Species;
			}
		}
	}
	FVoxelTreeSpecies Default;
	Default.Trunk = Recipe->Ecology.TreeTrunk;
	Default.LeavesDark = Recipe->Ecology.TreeLeaves;
	Default.LeavesMid = Recipe->Ecology.TreeLeaves;
	Default.LeavesLight = Recipe->Ecology.TreeLeaves;
	return Default;
}

uint16 FVoxelEcologyGenerator::SelectLeaf(const FVoxelTreeSpecies& InSpecies, const int32 InZ, const int32 InRadius)
{
	return InZ < -InRadius / 3 ? InSpecies.LeavesDark : InZ > InRadius / 3 ? InSpecies.LeavesLight : InSpecies.LeavesMid;
}

FIntRect FVoxelEcologyGenerator::TrunkSection(const int32 InHeight, const int32 InZ, const int32 InCrownRadius, const FVoxelStableId& InTreeId, const EVoxelTreeForm InForm)
{
	if (InHeight <= 0 || InZ < 0 || InZ >= InHeight) return {};
	int32 Width = InHeight >= 24 && InForm != EVoxelTreeForm::LightTrunk && InForm != EVoxelTreeForm::Conifer ? 3 : 2;
	if (InZ < 2) ++Width;
	else if (InZ >= InHeight - InHeight / 4) Width = FMath::Max(2, Width - 1);
	const int32 Limit = FMath::Clamp(InCrownRadius, 0, 2);
	Width = FMath::Min(Width, Limit * 2 + 1);
	const int32 LeanX = int32((InTreeId.Low >> 8) % 3) - 1;
	const int32 LeanY = int32((InTreeId.High >> 8) % 3) - 1;
	FIntPoint Min(-Width / 2, -Width / 2);
	if (InZ >= InHeight / 2) Min.X += LeanX;
	if (InZ >= InHeight * 2 / 3) Min.Y += LeanY;
	Min.X = FMath::Clamp(Min.X, -Limit, Limit + 1 - Width);
	Min.Y = FMath::Clamp(Min.Y, -Limit, Limit + 1 - Width);
	return {Min, Min + FIntPoint(Width)};
}

FIntRect FVoxelEcologyGenerator::TrunkBounds(const int32 InHeight, const int32 InFirstZ, const int32 InLastZ, const int32 InCrownRadius, const FVoxelStableId& InTreeId, const EVoxelTreeForm InForm)
{
	const int32 FirstZ = FMath::Max(0, InFirstZ);
	const int32 LastZ = FMath::Min(InHeight, InLastZ);
	if (FirstZ >= LastZ) return {};
	FIntRect Bounds = TrunkSection(InHeight, FirstZ, InCrownRadius, InTreeId, InForm);
	for (const int32 Z : {2, InHeight / 2, InHeight * 2 / 3, InHeight - InHeight / 4})
	{
		if (Z <= FirstZ || Z >= LastZ) continue;
		const FIntRect Section = TrunkSection(InHeight, Z, InCrownRadius, InTreeId, InForm);
		Bounds.Min.X = FMath::Min(Bounds.Min.X, Section.Min.X);
		Bounds.Min.Y = FMath::Min(Bounds.Min.Y, Section.Min.Y);
		Bounds.Max.X = FMath::Max(Bounds.Max.X, Section.Max.X);
		Bounds.Max.Y = FMath::Max(Bounds.Max.Y, Section.Max.Y);
	}
	return Bounds;
}

void FVoxelEcologyGenerator::CrownBounds(const int32 InRadius, const EVoxelTreeForm InForm, FIntVector& OutMin, FIntVector& OutMax)
{
	const int32 Radius = FMath::Max(0, InRadius);
	OutMin = FIntVector(-Radius);
	OutMax = FIntVector(Radius + 1);
	int32 Horizontal = Radius;
	if (InForm == EVoxelTreeForm::Sparse)
	{
		Horizontal = FMath::FloorToInt(FMath::Sqrt(0.75) * Radius);
		const int32 Vertical = FMath::FloorToInt(0.55 * Radius);
		OutMin.Z = -Vertical;
		OutMax.Z = Vertical + 1;
	}
	else if (InForm == EVoxelTreeForm::Conifer)
		Horizontal = FMath::FloorToInt(0.85 * Radius);
	OutMin.X = OutMin.Y = -Horizontal;
	OutMax.X = OutMax.Y = Horizontal + 1;
}

void FVoxelEcologyGenerator::CrownLobe(const int32 InIndex, const EVoxelTreeForm InForm, const FVoxelStableId& InTreeId, FVector& OutCenter, FVector& OutRadii)
{
	const FVector BroadleafCenters[] = {FVector(-0.26, 0.0, -0.15), FVector(0.26, 0.14, -0.10), FVector(0.0, -0.16, 0.24)};
	const FVector BroadleafRadii[] = {FVector(0.70, 0.69, 0.59), FVector(0.69, 0.70, 0.58), FVector(0.64, 0.63, 0.62)};
	const FVector BirchCenters[] = {FVector(-0.15, 0.0, -0.26), FVector(0.16, 0.08, 0.05), FVector(0.0, -0.06, 0.41)};
	const FVector BirchRadii[] = {FVector(0.58, 0.56, 0.59), FVector(0.54, 0.56, 0.65), FVector(0.40, 0.41, 0.55)};
	const bool bLightTrunk = InForm == EVoxelTreeForm::LightTrunk;
	OutCenter = bLightTrunk ? BirchCenters[InIndex] : BroadleafCenters[InIndex];
	OutRadii = bLightTrunk ? BirchRadii[InIndex] : BroadleafRadii[InIndex];
	const double WidthScale = 0.94 + double((InTreeId.Low >> 16) % 7) * 0.01;
	const double DepthScale = 0.94 + double((InTreeId.High >> 16) % 7) * 0.01;
	OutRadii.X *= WidthScale;
	OutRadii.Y *= DepthScale;
}

bool FVoxelEcologyGenerator::CrownIntersects(const FIntVector& InMin, const FIntVector& InMax, const int32 InRadius, const FVoxelStableId& InTreeId, const EVoxelTreeForm InForm)
{
	if (InMin.X >= InMax.X || InMin.Y >= InMax.Y || InMin.Z >= InMax.Z) return false;
	if (InMax - InMin == FIntVector(1)) return ContainsCrown(InMin, InRadius, InTreeId, InForm);
	if (InRadius <= 0)
		return InMin.X <= 0 && InMin.Y <= 0 && InMin.Z <= 0 && InMax.X > 0 && InMax.Y > 0 && InMax.Z > 0;
	FVector Min;
	FVector Max;
	for (int32 Axis = 0; Axis < 3; ++Axis)
	{
		const int64 Low = FMath::Max<int64>(InMin[Axis], -int64(InRadius));
		const int64 High = FMath::Min<int64>(int64(InMax[Axis]) - 1, InRadius);
		if (Low > High) return false;
		Min[Axis] = double(Low) / InRadius;
		Max[Axis] = double(High) / InRadius;
	}
	const auto DistanceToInterval = [](const double Low, const double High)
	{
		return Low > 0.0 ? Low : High < 0.0 ? -High : 0.0;
	};
	const double NearX = DistanceToInterval(Min.X, Max.X);
	const double NearY = DistanceToInterval(Min.Y, Max.Y);
	if (InForm == EVoxelTreeForm::Conifer)
	{
		const double Radius = FMath::Clamp((1.0 - Min.Z) * 0.48, 0.08, 0.85);
		return NearX * NearX + NearY * NearY <= Radius * Radius;
	}
	if (InForm == EVoxelTreeForm::Sparse && (Min.Z > 0.55 || Max.Z < -0.55 || NearX * NearX + NearY * NearY > 0.75)) return false;
	const double Turn = double(InTreeId.Low % 360) * UE_PI / 180.0;
	const double Cosine = FMath::Cos(Turn);
	const double Sine = FMath::Sin(Turn);
	FVector RotatedMin(MAX_dbl);
	FVector RotatedMax(-MAX_dbl);
	for (const double X : {Min.X, Max.X})
		for (const double Y : {Min.Y, Max.Y})
		{
			const double RotatedX = X * Cosine - Y * Sine;
			const double RotatedY = X * Sine + Y * Cosine;
			RotatedMin.X = FMath::Min(RotatedMin.X, RotatedX);
			RotatedMin.Y = FMath::Min(RotatedMin.Y, RotatedY);
			RotatedMax.X = FMath::Max(RotatedMax.X, RotatedX);
			RotatedMax.Y = FMath::Max(RotatedMax.Y, RotatedY);
		}
	RotatedMin.Z = Min.Z;
	RotatedMax.Z = Max.Z;
	for (int32 Lobe = 0; Lobe < 3; ++Lobe)
	{
		FVector Center;
		FVector Radii;
		CrownLobe(Lobe, InForm, InTreeId, Center, Radii);
		double DistanceSquared = 0.0;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const double Distance = DistanceToInterval((RotatedMin[Axis] - Center[Axis]) / Radii[Axis],
				(RotatedMax[Axis] - Center[Axis]) / Radii[Axis]);
			DistanceSquared += Distance * Distance;
		}
		if (DistanceSquared <= 1.0) return true;
	}
	return false;
}

bool FVoxelEcologyGenerator::ContainsCrown(const FIntVector& InOffset, const int32 InRadius, const FVoxelStableId& InTreeId, const EVoxelTreeForm InForm)
{
	if (InRadius <= 0)
	{
		return InOffset == FIntVector::ZeroValue;
	}
	if (FMath::Abs(static_cast<int64>(InOffset.X)) > InRadius ||
		FMath::Abs(static_cast<int64>(InOffset.Y)) > InRadius ||
		FMath::Abs(static_cast<int64>(InOffset.Z)) > InRadius)
	{
		return false;
	}
	const FVector Point = FVector(InOffset) / InRadius;
	if (InForm == EVoxelTreeForm::Conifer)
	{
		const double ConeRadius = FMath::Clamp((1.0 - Point.Z) * 0.48, 0.08, 0.85);
		return Point.X * Point.X + Point.Y * Point.Y <= ConeRadius * ConeRadius;
	}
	if (InForm == EVoxelTreeForm::Sparse && (FMath::Abs(Point.Z) > 0.55 || Point.X * Point.X + Point.Y * Point.Y > 0.75)) return false;
	const double Turn = static_cast<double>(InTreeId.Low % 360) * UE_PI / 180.0;
	const double Cosine = FMath::Cos(Turn);
	const double Sine = FMath::Sin(Turn);
	const FVector Rotated(Point.X * Cosine - Point.Y * Sine, Point.X * Sine + Point.Y * Cosine, Point.Z);
	double Distance = MAX_dbl;
	for (int32 Index = 0; Index < 3; ++Index)
	{
		FVector Center;
		FVector Radii;
		CrownLobe(Index, InForm, InTreeId, Center, Radii);
		const FVector Delta = (Rotated - Center) / Radii;
		Distance = FMath::Min(Distance, Delta.SizeSquared());
	}
	if (Distance > 1.0) return false;
	const uint64 CellHash = VoxelGeneration::Mix(InTreeId.Low ^ static_cast<uint64>(static_cast<uint32>(InOffset.X)) ^
		(static_cast<uint64>(static_cast<uint32>(InOffset.Y)) << 21) ^ (static_cast<uint64>(static_cast<uint32>(InOffset.Z)) << 42));
	return Distance < 0.88 || (CellHash % 100) >= 8;
}

bool FVoxelEcologyGenerator::AppendWorldWrite(
	TFunctionRef<bool(const FVoxelEcologyPlanWrite&)> InEmit,
	const FInt64Vector& InPosition,
	const uint32 InValue,
	const uint8 InPriority,
	const EVoxelEcologySourceKind InSourceKind,
	const FVoxelStableId& InOwnerId)
{
	FIntVector Position;
	if (!VoxelGeneration::TryWorldCell(InPosition, Position))
	{
		return false;
	}
	return InEmit({Position, InValue, InPriority, InSourceKind, InOwnerId});
}

bool FVoxelEcologyGenerator::EmitTree(const FIntVector& Anchor, const int32 Height, const int32 CrownRadius, const FVoxelTreeSpecies& Species,
	const FVoxelStableId& OwnerId, TFunctionRef<bool(const FVoxelEcologyPlanWrite&)> InEmit, const TAtomic<bool>* InCancel) const
{
	const FInt64Vector WideAnchor(Anchor);
	const auto Emit = [&](const FInt64Vector& InPosition, uint32 InValue, uint8 InPriority)
	{
		FIntVector Position;
		return !(InCancel && InCancel->Load()) &&
			(!VoxelGeneration::TryWorldCell(InPosition, Position) || InEmit({Position, InValue, InPriority, EVoxelEcologySourceKind::Tree, OwnerId}));
	};
	const int64 TrunkTop = static_cast<int64>(Anchor.Z) + Height;
	const int64 VisibleTrunkHeight = FMath::Min<int64>(Height, VoxelGeneration::WorldCellMaxExclusive - Anchor.Z);
	for (int64 Z = 0; Z < VisibleTrunkHeight; ++Z)
	{
		const FIntRect Section = TrunkSection(Height, int32(Z), CrownRadius, OwnerId, Species.Form);
		for (int32 Y = Section.Min.Y; Y < Section.Max.Y; ++Y)
			for (int32 X = Section.Min.X; X < Section.Max.X; ++X)
				if (!Emit(WideAnchor + FInt64Vector(X, Y, Z), Species.Trunk, TrunkPriority)) return false;
	}
	if (!Recipe->Ecology.TreeSpecies.IsEmpty())
	{
		for (const FIntVector Direction : { FIntVector(1, 0, 0), FIntVector(-1, 0, 0), FIntVector(0, 1, 0), FIntVector(0, -1, 0) })
		{
			if (Height >= 20)
			{
				if (!Emit(WideAnchor + FInt64Vector(Direction), Species.Trunk, TrunkPriority)) return false;
			}
			if (Species.Form != EVoxelTreeForm::Conifer)
			{
				for (int32 Branch = 1; Branch <= 2; ++Branch)
				{
					if (!Emit(WideAnchor + FInt64Vector(Direction) * Branch +
						FInt64Vector(0, 0, static_cast<int64>(Height) - 5 + Branch),
						Species.Trunk, TrunkPriority)) return false;
				}
			}
		}
	}
	// 树冠中心可暂时域外；逐格检查最终位置以保留合法的边缘冠层。
	const FInt64Vector CrownCenter = WideAnchor + FInt64Vector(0, 0, static_cast<int64>(Height) - 1);
	FVoxelGenerationBounds CrownBounds;
	if (!VoxelGeneration::ClipWorldBounds(CrownCenter - FInt64Vector(CrownRadius),
		CrownCenter + FInt64Vector(static_cast<int64>(CrownRadius) + 1), CrownBounds))
	{
		return true;
	}
	for (int64 Z = static_cast<int64>(CrownBounds.Min.Z) - CrownCenter.Z;
		Z < static_cast<int64>(CrownBounds.Max.Z) - CrownCenter.Z; ++Z)
	{
		for (int64 Y = static_cast<int64>(CrownBounds.Min.Y) - CrownCenter.Y;
			Y < static_cast<int64>(CrownBounds.Max.Y) - CrownCenter.Y; ++Y)
		{
			for (int64 X = static_cast<int64>(CrownBounds.Min.X) - CrownCenter.X;
				X < static_cast<int64>(CrownBounds.Max.X) - CrownCenter.X; ++X)
			{
				if (!ContainsCrown(FIntVector(static_cast<int32>(X), static_cast<int32>(Y), static_cast<int32>(Z)),
					CrownRadius, OwnerId, Species.Form))
				{
					continue;
				}
				const FInt64Vector Position = CrownCenter + FInt64Vector(X, Y, Z);
				if (X == 0 && Y == 0 && Position.Z >= Anchor.Z &&
					Position.Z < TrunkTop)
				{
					continue;
				}
				if (!Emit(Position, SelectLeaf(Species, static_cast<int32>(Z), CrownRadius), LeafPriority)) return false;
			}
		}
	}
	return true;
}

void FVoxelEcologyGenerator::BuildTrees(
	const FVoxelGenerationBounds& InBounds,
	TFunctionRef<bool(const FIntVector&, FVoxelColumnSample&)> InSampleColumn,
	TFunctionRef<bool(const FIntVector&, uint32&)> InSampleBaseSymbol,
	FVoxelEcologyPlan& InOutPlan,
	TFunctionRef<bool(const FVoxelEcologyPlanWrite&)> InEmit,
	const TAtomic<bool>* InCancel) const
{
	EnumerateTrees(InBounds, InSampleColumn,
		[&InSampleBaseSymbol](const FIntVector& Position, const FVoxelColumnSample&, uint32& Symbol)
		{
			return InSampleBaseSymbol(Position, Symbol);
		},
		[this, &InEmit, InCancel](const FIntVector& Anchor, const int32 Height,
			const FVoxelStableId OwnerId, const FVoxelColumnSample& Column)
		{
			EmitTree(Anchor, Height, Recipe->Settings.Ecology.Tree.CrownRadius, SelectTreeSpecies(Column, OwnerId), OwnerId, InEmit, InCancel);
		}, InOutPlan.TreeCandidates, InOutPlan.TreesAccepted, InCancel, &InOutPlan.TreeRejects);
}

void FVoxelEcologyGenerator::EnumerateTrees(
	const FVoxelGenerationBounds& InBounds,
	TFunctionRef<bool(const FIntVector&, FVoxelColumnSample&)> InSampleColumn,
	TFunctionRef<bool(const FIntVector&, const FVoxelColumnSample&, uint32&)> InSampleBaseSymbol,
	TFunctionRef<void(const FIntVector&, int32, FVoxelStableId, const FVoxelColumnSample&)> InVisit,
	int32& OutCandidates,
	int32& OutAccepted,
	const TAtomic<bool>* InCancel,
	FVoxelTreeRejectDiagnostics* OutRejects) const
{
	const FVoxelTreeGenerationSettings& Settings = Recipe->Settings.Ecology.Tree;
	const int32 Chance = EffectiveChance(Settings.ChancePermille, Settings.DensityPermille);
	if (!InBounds.IsValid() || !Settings.bEnabled || Chance <= 0)
	{
		return;
	}

	const int32 Spacing = FMath::Max(4, Settings.Spacing);
	const int64 MinGridX = VoxelGeneration::FloorDivideWide(InBounds.Min.X, Spacing);
	const int64 MaxGridX = VoxelGeneration::FloorDivideWide(static_cast<int64>(InBounds.Max.X) - 1, Spacing);
	const int64 MinGridY = VoxelGeneration::FloorDivideWide(InBounds.Min.Y, Spacing);
	const int64 MaxGridY = VoxelGeneration::FloorDivideWide(static_cast<int64>(InBounds.Max.Y) - 1, Spacing);

	for (int64 GridY = MinGridY; GridY <= MaxGridY; ++GridY)
	{
		for (int64 GridX = MinGridX; GridX <= MaxGridX; ++GridX)
		{
			if (InCancel && InCancel->Load())
			{
				return;
			}

			const FIntVector Grid(static_cast<int32>(GridX), static_cast<int32>(GridY), 0);
			const uint64 CandidateSeed = VoxelGeneration::MakeSeed(Recipe->Settings.Seed, Grid, TreeSalt);
			const int32 OffsetX = VoxelGeneration::RandomRange(
				VoxelGeneration::Mix(CandidateSeed ^ 0x91827211ABF49D33ull), 0, Spacing - 1);
			const int32 OffsetY = VoxelGeneration::RandomRange(
				VoxelGeneration::Mix(CandidateSeed ^ 0x42CF9A177A16C593ull), 0, Spacing - 1);
			FIntVector XY;
			if (!VoxelGeneration::TryWorldCell(FInt64Vector(
				GridX * Spacing + OffsetX, GridY * Spacing + OffsetY, 0), XY))
			{
				continue;
			}
			if (XY.X < InBounds.Min.X || XY.X >= InBounds.Max.X ||
				XY.Y < InBounds.Min.Y || XY.Y >= InBounds.Max.Y)
			{
				continue;
			}
			++OutCandidates;

			FVoxelColumnSample Column;
			if (!InSampleColumn(XY, Column))
			{
				if (OutRejects) ++OutRejects->Base;
				continue;
			}
			const FVoxelEcologySample Ecology = Sample(Column);
			if (!Ecology.bTreeAllowed)
			{
				if (OutRejects)
				{
					switch (Ecology.TreeRejectReason)
					{
					case EVoxelEcologyRejectReason::Biome: ++OutRejects->Biome; break;
					case EVoxelEcologyRejectReason::Slope: ++OutRejects->Slope; break;
					case EVoxelEcologyRejectReason::Temperature: ++OutRejects->Temperature; break;
					case EVoxelEcologyRejectReason::Moisture: ++OutRejects->Moisture; break;
					case EVoxelEcologyRejectReason::Water: ++OutRejects->Water; break;
					default: ++OutRejects->Base; break;
					}
				}
				continue;
			}

			FIntVector Anchor;
			FIntVector FloorPosition;
			if (!VoxelGeneration::TryWorldCell(FInt64Vector(XY.X, XY.Y, static_cast<int64>(Column.SurfaceZ) + 1), Anchor) ||
				!VoxelGeneration::TryWorldCell(FInt64Vector(XY.X, XY.Y, Column.SurfaceZ), FloorPosition))
			{
				if (OutRejects) ++OutRejects->Base;
				continue;
			}
			if (VoxelGeneration::RandomRange(VoxelGeneration::Mix(CandidateSeed), 0, 999) >= Ecology.TreeDensity)
			{
				if (OutRejects) ++OutRejects->Chance;
				continue;
			}

			uint32 AirValue = MAX_uint32;
			uint32 FloorValue = MAX_uint32;
			if (!InSampleBaseSymbol(Anchor, Column, AirValue) ||
				!InSampleBaseSymbol(FloorPosition, Column, FloorValue) ||
				static_cast<uint16>(AirValue & 0xffffu) != Recipe->Palette.Air ||
				static_cast<uint16>(FloorValue & 0xffffu) == Recipe->Palette.Air)
			{
				if (OutRejects) ++OutRejects->Base;
				continue;
			}

			const FVoxelStableId OwnerId = VoxelGeneration::MakeStableId(
				Recipe->Settings.Seed, Anchor, TreeSalt);
			++OutAccepted;
			const int32 Height = VoxelGeneration::RandomRange(
				VoxelGeneration::Mix(CandidateSeed ^ TreeHeightSalt), Settings.MinHeight, Settings.MaxHeight);
			InVisit(Anchor, Height, OwnerId, Column);
		}
	}
}

void FVoxelEcologyGenerator::BuildGrass(
	const FVoxelGenerationBounds& InBounds,
	TFunctionRef<bool(const FIntVector&, FVoxelColumnSample&)> InSampleColumn,
	TFunctionRef<bool(const FIntVector&, uint32&)> InSampleBaseSymbol,
	FVoxelEcologyPlan& InOutPlan,
	TFunctionRef<bool(const FVoxelEcologyPlanWrite&)> InEmit,
	const TAtomic<bool>* InCancel) const
{
	const FVoxelGrassGenerationSettings& Settings = Recipe->Settings.Ecology.Grass;
	const int32 Chance = EffectiveChance(Settings.ChancePermille, Settings.DensityPermille);
	if (!Settings.bEnabled || Chance <= 0)
	{
		return;
	}

	const int32 Spacing = FMath::Max(2, Settings.Spacing);
	const int64 MinGridX = VoxelGeneration::FloorDivideWide(InBounds.Min.X, Spacing);
	const int64 MaxGridX = VoxelGeneration::FloorDivideWide(static_cast<int64>(InBounds.Max.X) - 1, Spacing);
	const int64 MinGridY = VoxelGeneration::FloorDivideWide(InBounds.Min.Y, Spacing);
	const int64 MaxGridY = VoxelGeneration::FloorDivideWide(static_cast<int64>(InBounds.Max.Y) - 1, Spacing);

	for (int64 GridY = MinGridY; GridY <= MaxGridY; ++GridY)
	{
		for (int64 GridX = MinGridX; GridX <= MaxGridX; ++GridX)
		{
			if (InCancel && InCancel->Load())
			{
				return;
			}
			const FIntVector Grid(static_cast<int32>(GridX), static_cast<int32>(GridY), 0);
			const uint64 CandidateSeed = VoxelGeneration::MakeSeed(Recipe->Settings.Seed, Grid, GrassSalt);
			const int32 OffsetX = VoxelGeneration::RandomRange(
				VoxelGeneration::Mix(CandidateSeed ^ 0xFA9170D133E38A21ull), 0, Spacing - 1);
			const int32 OffsetY = VoxelGeneration::RandomRange(
				VoxelGeneration::Mix(CandidateSeed ^ 0x5A738CB14268F9E1ull), 0, Spacing - 1);
			++InOutPlan.GrassPatchCandidates;
			FIntVector PatchCenter;
			if (!VoxelGeneration::TryWorldCell(FInt64Vector(
				GridX * Spacing + OffsetX, GridY * Spacing + OffsetY, 0), PatchCenter))
			{
				continue;
			}
			if (PatchCenter.X < InBounds.Min.X || PatchCenter.X >= InBounds.Max.X ||
				PatchCenter.Y < InBounds.Min.Y || PatchCenter.Y >= InBounds.Max.Y)
			{
				continue;
			}
			FVoxelColumnSample CenterColumn;
			if (!InSampleColumn(PatchCenter, CenterColumn)) continue;
			const FVoxelEcologySample CenterEcology = Sample(CenterColumn);
			if (!CenterEcology.bGrassAllowed ||
				VoxelGeneration::RandomRange(VoxelGeneration::Mix(CandidateSeed), 0, 999) >= CenterEcology.GrassDensity)
			{
				continue;
			}

			const FVoxelStableId OwnerId = VoxelGeneration::MakeStableId(
				Recipe->Settings.Seed, PatchCenter, GrassSalt);
			const int64 PatchRadius = Settings.PatchRadius;
			FVoxelGenerationBounds PatchBounds;
			if (!VoxelGeneration::ClipWorldBounds(
				FInt64Vector(static_cast<int64>(PatchCenter.X) - PatchRadius, static_cast<int64>(PatchCenter.Y) - PatchRadius, 0),
				FInt64Vector(static_cast<int64>(PatchCenter.X) + PatchRadius + 1, static_cast<int64>(PatchCenter.Y) + PatchRadius + 1, 1),
				PatchBounds))
			{
				continue;
			}
			for (int64 Y = PatchBounds.Min.Y; Y < PatchBounds.Max.Y; ++Y)
			{
				for (int64 X = PatchBounds.Min.X; X < PatchBounds.Max.X; ++X)
				{
					if (InCancel && InCancel->Load())
					{
						return;
					}
					FIntVector XY;
					if (!VoxelGeneration::TryWorldCell(FInt64Vector(X, Y, 0), XY))
					{
						continue;
					}
					FVoxelColumnSample Column;
					if (!InSampleColumn(XY, Column) || !Sample(Column).bGrassAllowed)
					{
						continue;
					}
					FIntVector SurfacePosition;
					FIntVector FloorPosition;
					if (!VoxelGeneration::TryWorldCell(FInt64Vector(XY.X, XY.Y, static_cast<int64>(Column.SurfaceZ) + 1), SurfacePosition) ||
						!VoxelGeneration::TryWorldCell(FInt64Vector(XY.X, XY.Y, Column.SurfaceZ), FloorPosition))
					{
						continue;
					}
					const uint64 PointSeed = VoxelGeneration::MakeSeed(
						Recipe->Settings.Seed, SurfacePosition, GrassFillSalt);
					if (VoxelGeneration::RandomRange(PointSeed, 0, 999) >= Settings.PatchFillPermille)
					{
						continue;
					}
					uint32 AirValue = MAX_uint32;
					uint32 FloorValue = MAX_uint32;
					if (!InSampleBaseSymbol(SurfacePosition, AirValue) ||
						!InSampleBaseSymbol(FloorPosition, FloorValue) ||
						static_cast<uint16>(AirValue & 0xffffu) != Recipe->Palette.Air ||
						static_cast<uint16>(FloorValue & 0xffffu) == Recipe->Palette.Air)
					{
						continue;
					}
					uint16 Plant = Recipe->Ecology.GrassPlant;
					const bool bBank = Column.RiverZone == EVoxelRiverSurfaceZone::WetMargin || Column.RiverZone == EVoxelRiverSurfaceZone::DryBank;
					if (const uint16* Variant = Recipe->Ecology.NaturalDecorations.Find(bBank ? FName(TEXT("Reed")) : FName(TEXT("GrassSecondary"))))
					{
						if (bBank || (PointSeed & 1)) Plant = *Variant;
					}
					const FVoxelEcologySample Ecology = Sample(Column);
					if (!bBank && Ecology.bTreeAllowed && PointSeed % 100000 < Ecology.TreeDensity)
					{
						const FVoxelTreeSpecies Species = SelectTreeSpecies(Column, OwnerId);
						TStringBuilder<FName::StringBufferSize + 8> SaplingName;
						SaplingName << TEXT("Sapling.");
						Species.StableId.AppendString(SaplingName);
						const FName SaplingRole(SaplingName.ToString(), FNAME_Find);
						if (!SaplingRole.IsNone())
						{
							if (const uint16* Sapling = Recipe->Ecology.NaturalDecorations.Find(SaplingRole))
							{
								Plant = *Sapling;
							}
						}
					}
					if (AppendWorldWrite(InEmit, FInt64Vector(SurfacePosition), Plant, GrassPriority, EVoxelEcologySourceKind::Grass, OwnerId))
					{
						++InOutPlan.GrassWrites;
					}
				}
			}
		}
	}
}

uint16 FVoxelEcologyGenerator::SelectFlowerSymbol(const FIntVector& InPosition,
	const FVoxelStableId& InOwnerId) const
{
	int32 TotalWeight = 0;
	for (const FVoxelWeightedRuntimeSymbol& Flower : Recipe->Ecology.Flowers)
	{
		TotalWeight += Flower.Weight;
	}
	if (TotalWeight <= 0) return MAX_uint16;
	const uint64 Seed = VoxelGeneration::Mix(VoxelGeneration::MakeSeed(
		Recipe->Settings.Seed, InPosition, FlowerTypeSalt) ^
		InOwnerId.High ^ InOwnerId.Low);
	int32 Pick = VoxelGeneration::RandomRange(Seed, 0, TotalWeight - 1);
	for (const FVoxelWeightedRuntimeSymbol& Flower : Recipe->Ecology.Flowers)
	{
		if (Pick < Flower.Weight) return Flower.Symbol;
		Pick -= Flower.Weight;
	}
	return MAX_uint16;
}

void FVoxelEcologyGenerator::BuildFlowers(
	const FVoxelGenerationBounds& InBounds,
	TFunctionRef<bool(const FIntVector&, FVoxelColumnSample&)> InSampleColumn,
	TFunctionRef<bool(const FIntVector&, uint32&)> InSampleBaseSymbol,
	FVoxelEcologyPlan& InOutPlan,
	TFunctionRef<bool(const FVoxelEcologyPlanWrite&)> InEmit,
	const TAtomic<bool>* InCancel) const
{
	const FVoxelFlowerGenerationSettings& Settings = Recipe->Settings.Ecology.Flower;
	if (!Settings.bEnabled || Recipe->Ecology.Flowers.IsEmpty()) return;
	const int32 Spacing = Settings.Spacing;
	const int64 MinGridX = VoxelGeneration::FloorDivideWide(InBounds.Min.X, Spacing);
	const int64 MaxGridX = VoxelGeneration::FloorDivideWide(static_cast<int64>(InBounds.Max.X) - 1, Spacing);
	const int64 MinGridY = VoxelGeneration::FloorDivideWide(InBounds.Min.Y, Spacing);
	const int64 MaxGridY = VoxelGeneration::FloorDivideWide(static_cast<int64>(InBounds.Max.Y) - 1, Spacing);
	auto RecordReject = [&InOutPlan](const EVoxelEcologyRejectReason Reason)
	{
		switch (Reason)
		{
		case EVoxelEcologyRejectReason::Biome: ++InOutPlan.FlowerRejects.Biome; break;
		case EVoxelEcologyRejectReason::Slope: ++InOutPlan.FlowerRejects.Slope; break;
		case EVoxelEcologyRejectReason::Temperature:
		case EVoxelEcologyRejectReason::Moisture: ++InOutPlan.FlowerRejects.Climate; break;
		case EVoxelEcologyRejectReason::Water: ++InOutPlan.FlowerRejects.River; break;
		default: ++InOutPlan.FlowerRejects.Surface; break;
		}
	};
	for (int64 GridY = MinGridY; GridY <= MaxGridY; ++GridY)
	{
		for (int64 GridX = MinGridX; GridX <= MaxGridX; ++GridX)
		{
			if (InCancel && InCancel->Load()) return;
			const FIntVector Grid(static_cast<int32>(GridX), static_cast<int32>(GridY), 0);
			const uint64 CandidateSeed = VoxelGeneration::MakeSeed(
				Recipe->Settings.Seed, Grid, FlowerSalt);
			const int32 OffsetX = VoxelGeneration::RandomRange(
				VoxelGeneration::Mix(CandidateSeed ^ 0xFA9170D133E38A21ull), 0, Spacing - 1);
			const int32 OffsetY = VoxelGeneration::RandomRange(
				VoxelGeneration::Mix(CandidateSeed ^ 0x5A738CB14268F9E1ull), 0, Spacing - 1);
			FIntVector Center;
			if (!VoxelGeneration::TryWorldCell(FInt64Vector(
				GridX * Spacing + OffsetX, GridY * Spacing + OffsetY, 0), Center))
			{
				continue;
			}
			if (Center.X < InBounds.Min.X || Center.X >= InBounds.Max.X ||
				Center.Y < InBounds.Min.Y || Center.Y >= InBounds.Max.Y)
			{
				continue;
			}
			++InOutPlan.FlowerPatchCandidates;
			FVoxelColumnSample CenterColumn;
			if (!InSampleColumn(Center, CenterColumn))
			{
				++InOutPlan.FlowerRejects.Surface;
				continue;
			}
			const FVoxelEcologySample CenterEcology = Sample(CenterColumn);
			if (!CenterEcology.bFlowerAllowed)
			{
				RecordReject(CenterEcology.FlowerRejectReason);
				continue;
			}
			if (VoxelGeneration::RandomRange(VoxelGeneration::Mix(CandidateSeed),
				0, 999) >= CenterEcology.FlowerDensity)
			{
				++InOutPlan.FlowerRejects.Chance;
				continue;
			}
			const FVoxelStableId OwnerId = VoxelGeneration::MakeStableId(
				Recipe->Settings.Seed, Center, FlowerSalt);
			const int64 PatchRadius = Settings.PatchRadius;
			FVoxelGenerationBounds PatchBounds;
			if (!VoxelGeneration::ClipWorldBounds(
				FInt64Vector(static_cast<int64>(Center.X) - PatchRadius, static_cast<int64>(Center.Y) - PatchRadius, 0),
				FInt64Vector(static_cast<int64>(Center.X) + PatchRadius + 1, static_cast<int64>(Center.Y) + PatchRadius + 1, 1),
				PatchBounds))
			{
				continue;
			}
			for (int64 Y = PatchBounds.Min.Y; Y < PatchBounds.Max.Y; ++Y)
			{
				for (int64 X = PatchBounds.Min.X; X < PatchBounds.Max.X; ++X)
				{
					if (InCancel && InCancel->Load()) return;
					FIntVector XY;
					if (!VoxelGeneration::TryWorldCell(FInt64Vector(X, Y, 0), XY))
					{
						continue;
					}
					const uint64 PointSeed = VoxelGeneration::MakeSeed(
						Recipe->Settings.Seed, XY, FlowerFillSalt);
					if (VoxelGeneration::RandomRange(PointSeed, 0, 999) >=
						Settings.PatchFillPermille)
					{
						++InOutPlan.FlowerRejects.Chance;
						continue;
					}
					FVoxelColumnSample Column;
					if (!InSampleColumn(XY, Column))
					{
						++InOutPlan.FlowerRejects.Surface;
						continue;
					}
					const FVoxelEcologySample Ecology = Sample(Column);
					if (!Ecology.bFlowerAllowed)
					{
						RecordReject(Ecology.FlowerRejectReason);
						continue;
					}
					FIntVector Position;
					FIntVector FloorPosition;
					if (!VoxelGeneration::TryWorldCell(FInt64Vector(XY.X, XY.Y, static_cast<int64>(Column.SurfaceZ) + 1), Position) ||
						!VoxelGeneration::TryWorldCell(FInt64Vector(XY.X, XY.Y, Column.SurfaceZ), FloorPosition))
					{
						++InOutPlan.FlowerRejects.Surface;
						continue;
					}
					uint32 AirValue = MAX_uint32;
					uint32 FloorValue = MAX_uint32;
					if (!InSampleBaseSymbol(Position, AirValue) ||
						!InSampleBaseSymbol(FloorPosition, FloorValue) ||
						static_cast<uint16>(AirValue & 0xffffu) != Recipe->Palette.Air ||
						static_cast<uint16>(FloorValue & 0xffffu) == Recipe->Palette.Air ||
						static_cast<uint16>(FloorValue & 0xffffu) != Column.SurfaceMaterial)
					{
						++InOutPlan.FlowerRejects.Surface;
						continue;
					}
					const uint16 Symbol = SelectFlowerSymbol(Position, OwnerId);
					if (AppendWorldWrite(InEmit, FInt64Vector(Position), Symbol, FlowerPriority, EVoxelEcologySourceKind::Flower, OwnerId))
					{
						++InOutPlan.FlowerWrites;
					}
				}
			}
		}
	}
}

bool FVoxelEcologyGenerator::BuildPlan(
	const FVoxelGenerationBounds& InBounds,
	TFunctionRef<bool(const FIntVector& InPosition, FVoxelColumnSample& OutColumn)> InSampleColumn,
	TFunctionRef<bool(const FIntVector& InPosition, uint32& OutBaseSymbol)> InSampleBaseSymbol,
	FVoxelEcologyPlan& OutPlan,
	FString& OutError,
	const TAtomic<bool>* InCancel) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_EcologyPlan);
	if (!InBounds.IsValid())
	{
		OutError = TEXT("Voxel ecology planner received invalid bounds");
		return false;
	}

	uint64 WriteCount = 0;
	auto CountWrite = [&WriteCount](const FVoxelEcologyPlanWrite&)
	{
		if (WriteCount <= MAX_int32) ++WriteCount;
		return WriteCount <= MAX_int32;
	};
	FVoxelEcologyPlan CountPlan;
	BuildTrees(InBounds, InSampleColumn, InSampleBaseSymbol, CountPlan, CountWrite, InCancel);
	BuildGrass(InBounds, InSampleColumn, InSampleBaseSymbol, CountPlan, CountWrite, InCancel);
	BuildFlowers(InBounds, InSampleColumn, InSampleBaseSymbol, CountPlan, CountWrite, InCancel);
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	if (WriteCount > MAX_int32)
	{
		OutError = TEXT("Oversized: ecology plan write count");
		return false;
	}

	FVoxelEcologyPlan Plan;
	Plan.Bounds = InBounds;
	if (!Plan.Reserve(static_cast<int32>(WriteCount), OutError)) return false;
	bool bEmissionOverflow = false;
	auto EmitWrite = [&Plan, WriteCount, &bEmissionOverflow](const FVoxelEcologyPlanWrite& InWrite)
	{
		if (static_cast<uint64>(Plan.Writes.Num()) >= WriteCount)
		{
			bEmissionOverflow = true;
			return false;
		}
		Plan.Writes.Add(InWrite);
		return true;
	};
	BuildTrees(InBounds, InSampleColumn, InSampleBaseSymbol, Plan, EmitWrite, InCancel);
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	BuildGrass(InBounds, InSampleColumn, InSampleBaseSymbol, Plan, EmitWrite, InCancel);
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	BuildFlowers(InBounds, InSampleColumn, InSampleBaseSymbol, Plan, EmitWrite, InCancel);
	if (InCancel && InCancel->Load())
	{
		OutError = TEXT("Canceled");
		return false;
	}
	if (bEmissionOverflow || static_cast<uint64>(Plan.Writes.Num()) != WriteCount)
	{
		OutError = TEXT("Invalid ecology plan: Count and Build observed different frozen inputs");
		return false;
	}
	if (!Plan.Finalize(&OutError)) return false;

#if !UE_BUILD_SHIPPING
	UE_LOG(
		LogTemp,
		VeryVerbose,
		TEXT("Voxel ecology bounds=(%d,%d)-(%d,%d) tree=%d/%d rejectBiome=%d rejectSlope=%d rejectTemperature=%d rejectMoisture=%d rejectWater=%d rejectChance=%d rejectBase=%d grassPatches=%d grassWrites=%d flowerPatches=%d flowerWrites=%d flowerRejectBiome=%d flowerRejectSlope=%d flowerRejectClimate=%d flowerRejectRiver=%d flowerRejectSurface=%d flowerRejectChance=%d totalWrites=%d"),
		InBounds.Min.X,
		InBounds.Min.Y,
		InBounds.Max.X,
		InBounds.Max.Y,
		Plan.TreesAccepted,
		Plan.TreeCandidates,
		Plan.TreeRejects.Biome,
		Plan.TreeRejects.Slope,
		Plan.TreeRejects.Temperature,
		Plan.TreeRejects.Moisture,
		Plan.TreeRejects.Water,
		Plan.TreeRejects.Chance,
		Plan.TreeRejects.Base,
		Plan.GrassPatchCandidates,
		Plan.GrassWrites,
		Plan.FlowerPatchCandidates,
		Plan.FlowerWrites,
		Plan.FlowerRejects.Biome,
		Plan.FlowerRejects.Slope,
		Plan.FlowerRejects.Climate,
		Plan.FlowerRejects.River,
		Plan.FlowerRejects.Surface,
		Plan.FlowerRejects.Chance,
		Plan.Writes.Num());
#endif

	OutPlan = MoveTemp(Plan);
	OutError.Reset();
	return true;
}
