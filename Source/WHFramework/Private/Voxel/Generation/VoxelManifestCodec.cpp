#include "Voxel/Generation/VoxelManifestCodec.h"

#include "Voxel/Serialization/VoxelBinaryCodec.h"

namespace
{
	constexpr uint32 ManifestMagic = 0x344D5856;

	void WriteManifestSettings(FVoxelByteWriter& InWriter, const FVoxelGenerationSettings& InSettings)
	{
		InWriter.I32(InSettings.Seed);
		InWriter.I32(InSettings.MinZ);
		InWriter.I32(InSettings.MaxZ);
		InWriter.I32(InSettings.SeaLevel);
		InWriter.I32(InSettings.BaseHeight);
		InWriter.I32(InSettings.ContinentalPeriod);
		InWriter.I32(InSettings.ErosionPeriod);
		InWriter.I32(InSettings.MountainPeriod);
		InWriter.I32(InSettings.ClimatePeriod);
		InWriter.I32(InSettings.DetailPeriod);
		InWriter.I32(InSettings.ContinentalAmplitude);
		InWriter.I32(InSettings.MountainAmplitude);
		InWriter.I32(InSettings.DetailAmplitude);
		InWriter.I32(InSettings.Landform.DomainPeriod);
		InWriter.I32(InSettings.Landform.ReliefPeriod);
		InWriter.I32(InSettings.Landform.HillsPeriod);
		InWriter.I32(InSettings.Landform.HillsDetailPeriod);
		InWriter.I32(InSettings.Landform.PlateauPeriod);
		InWriter.I32(InSettings.Landform.ValleyPeriod);
		InWriter.I32(InSettings.Landform.DomainWarpCells);
		InWriter.I32(InSettings.Landform.PlainRelief);
		InWriter.I32(InSettings.Landform.HillRelief);
		InWriter.I32(InSettings.Landform.HillsDetailRelief);
		InWriter.I32(InSettings.Landform.HighlandUplift);
		InWriter.I32(InSettings.Landform.MountainBaseUplift);
		InWriter.I32(InSettings.Landform.PlateauUplift);
		InWriter.I32(InSettings.Landform.BasinDepth);
		InWriter.I32(InSettings.Landform.ValleyDepth);
		InWriter.I32(InSettings.Landform.BlendSharpnessQ15);
		InWriter.I32(InSettings.HydrologyCellSize);
		InWriter.I32(InSettings.HydrologyRegionSide);
		InWriter.I32(InSettings.RiverSourceAccumulation);
		InWriter.I32(InSettings.RiverBaseHalfWidth);
		InWriter.I32(InSettings.RiverBaseDepth);
		InWriter.I32(InSettings.RiverWidthGrowthPerLevel);
		InWriter.I32(InSettings.RiverDepthGrowthPerLevel);
		InWriter.I32(InSettings.RiverMaxGrowthLevels);
		InWriter.I32(InSettings.RiverBankWidth);
		InWriter.I32(InSettings.RiverShoreWidth);
		InWriter.I32(InSettings.RiverShapeSmoothingPasses);
		InWriter.I32(InSettings.RiverMeanderStrength);
		InWriter.I32(InSettings.RiverMeanderFrequency);
		InWriter.I32(InSettings.RiverMeanderOctaves);
		InWriter.I32(InSettings.RiverMaxMeanderAngle);
		InWriter.I32(InSettings.HydrologyHaloCells);
		InWriter.I32(InSettings.HydrologySinkSpacing);
		InWriter.I32(InSettings.RiverSourceSpacing);
		InWriter.I32(InSettings.RiverTraceBudget);
		InWriter.I32(InSettings.LakeMaxCells);
		InWriter.I32(InSettings.CaveSpacing);
		InWriter.I32(InSettings.CaveMinDepth);
		InWriter.I32(InSettings.CaveMaxDepth);
		InWriter.I32(InSettings.CaveMainRadius);
		InWriter.I32(InSettings.CaveBranchRadius);
		InWriter.I32(InSettings.CaveSystemChancePermille);
		InWriter.I32(InSettings.CaveEntranceChancePermille);
		InWriter.I32(InSettings.CaveEntranceLength);
		InWriter.I32(InSettings.CaveEntranceDropPerStep);
		InWriter.I32(InSettings.CaveEntranceTransitionDepth);
		InWriter.I32(InSettings.CaveEntranceMinWidth);
		InWriter.I32(InSettings.CaveEntranceMinHeight);
		InWriter.I32(InSettings.CaveEntranceClearance);
		InWriter.I32(InSettings.CaveRoomChancePermille);
		InWriter.I32(InSettings.CaveBranchChancePermille);
		InWriter.I32(InSettings.AquiferSpacing);
		InWriter.I32(InSettings.AquiferRadius);
		InWriter.I32(InSettings.LavaCeiling);
		InWriter.U8(InSettings.Ecology.Tree.bEnabled ? 1 : 0);
		InWriter.I32(InSettings.Ecology.Tree.MinHeight);
		InWriter.I32(InSettings.Ecology.Tree.MaxHeight);
		InWriter.I32(InSettings.Ecology.Tree.Spacing);
		InWriter.I32(InSettings.Ecology.Tree.DensityPermille);
		InWriter.I32(InSettings.Ecology.Tree.ChancePermille);
		InWriter.I32(InSettings.Ecology.Tree.CrownRadius);
		InWriter.I32(InSettings.Ecology.Tree.MaxSlopePermille);
		InWriter.I32(InSettings.Ecology.Tree.Temperature.Min);
		InWriter.I32(InSettings.Ecology.Tree.Temperature.Max);
		InWriter.I32(InSettings.Ecology.Tree.Moisture.Min);
		InWriter.I32(InSettings.Ecology.Tree.Moisture.Max);
		InWriter.U8(InSettings.Ecology.Tree.bAllowNearWater ? 1 : 0);
		InWriter.U8(InSettings.Ecology.Grass.bEnabled ? 1 : 0);
		InWriter.I32(InSettings.Ecology.Grass.Spacing);
		InWriter.I32(InSettings.Ecology.Grass.DensityPermille);
		InWriter.I32(InSettings.Ecology.Grass.ChancePermille);
		InWriter.I32(InSettings.Ecology.Grass.PatchRadius);
		InWriter.I32(InSettings.Ecology.Grass.PatchFillPermille);
		InWriter.I32(InSettings.Ecology.Grass.MaxSlopePermille);
		InWriter.I32(InSettings.Ecology.Grass.Temperature.Min);
		InWriter.I32(InSettings.Ecology.Grass.Temperature.Max);
		InWriter.I32(InSettings.Ecology.Grass.Moisture.Min);
		InWriter.I32(InSettings.Ecology.Grass.Moisture.Max);
		InWriter.U8(InSettings.Ecology.Grass.bAllowNearWater ? 1 : 0);
		InWriter.U8(InSettings.Ecology.Flower.bEnabled ? 1 : 0);
		InWriter.I32(InSettings.Ecology.Flower.Spacing);
		InWriter.I32(InSettings.Ecology.Flower.DensityPermille);
		InWriter.I32(InSettings.Ecology.Flower.ChancePermille);
		InWriter.I32(InSettings.Ecology.Flower.PatchRadius);
		InWriter.I32(InSettings.Ecology.Flower.PatchFillPermille);
		InWriter.I32(InSettings.Ecology.Flower.MaxSlopePermille);
		InWriter.I32(InSettings.Ecology.Flower.Temperature.Min);
		InWriter.I32(InSettings.Ecology.Flower.Temperature.Max);
		InWriter.I32(InSettings.Ecology.Flower.Moisture.Min);
		InWriter.I32(InSettings.Ecology.Flower.Moisture.Max);
	}

	void ReadSettings(FVoxelByteReader& InReader, FVoxelGenerationSettings& OutSettings)
	{
		const auto ReadBool = [&InReader]()
		{
			const uint8 Value = InReader.U8();
			if (Value > 1) InReader.Reject();
			return Value == 1;
		};
		OutSettings.Seed = InReader.I32();
		OutSettings.MinZ = InReader.I32();
		OutSettings.MaxZ = InReader.I32();
		OutSettings.SeaLevel = InReader.I32();
		OutSettings.BaseHeight = InReader.I32();
		OutSettings.ContinentalPeriod = InReader.I32();
		OutSettings.ErosionPeriod = InReader.I32();
		OutSettings.MountainPeriod = InReader.I32();
		OutSettings.ClimatePeriod = InReader.I32();
		OutSettings.DetailPeriod = InReader.I32();
		OutSettings.ContinentalAmplitude = InReader.I32();
		OutSettings.MountainAmplitude = InReader.I32();
		OutSettings.DetailAmplitude = InReader.I32();
		OutSettings.Landform.DomainPeriod = InReader.I32();
		OutSettings.Landform.ReliefPeriod = InReader.I32();
		OutSettings.Landform.HillsPeriod = InReader.I32();
		OutSettings.Landform.HillsDetailPeriod = InReader.I32();
		OutSettings.Landform.PlateauPeriod = InReader.I32();
		OutSettings.Landform.ValleyPeriod = InReader.I32();
		OutSettings.Landform.DomainWarpCells = InReader.I32();
		OutSettings.Landform.PlainRelief = InReader.I32();
		OutSettings.Landform.HillRelief = InReader.I32();
		OutSettings.Landform.HillsDetailRelief = InReader.I32();
		OutSettings.Landform.HighlandUplift = InReader.I32();
		OutSettings.Landform.MountainBaseUplift = InReader.I32();
		OutSettings.Landform.PlateauUplift = InReader.I32();
		OutSettings.Landform.BasinDepth = InReader.I32();
		OutSettings.Landform.ValleyDepth = InReader.I32();
		OutSettings.Landform.BlendSharpnessQ15 = InReader.I32();
		OutSettings.HydrologyCellSize = InReader.I32();
		OutSettings.HydrologyRegionSide = InReader.I32();
		OutSettings.RiverSourceAccumulation = InReader.I32();
		OutSettings.RiverBaseHalfWidth = InReader.I32();
		OutSettings.RiverBaseDepth = InReader.I32();
		OutSettings.RiverWidthGrowthPerLevel = InReader.I32();
		OutSettings.RiverDepthGrowthPerLevel = InReader.I32();
		OutSettings.RiverMaxGrowthLevels = InReader.I32();
		OutSettings.RiverBankWidth = InReader.I32();
		OutSettings.RiverShoreWidth = InReader.I32();
		OutSettings.RiverShapeSmoothingPasses = InReader.I32();
		OutSettings.RiverMeanderStrength = InReader.I32();
		OutSettings.RiverMeanderFrequency = InReader.I32();
		OutSettings.RiverMeanderOctaves = InReader.I32();
		OutSettings.RiverMaxMeanderAngle = InReader.I32();
		OutSettings.HydrologyHaloCells = InReader.I32();
		OutSettings.HydrologySinkSpacing = InReader.I32();
		OutSettings.RiverSourceSpacing = InReader.I32();
		OutSettings.RiverTraceBudget = InReader.I32();
		OutSettings.LakeMaxCells = InReader.I32();
		OutSettings.CaveSpacing = InReader.I32();
		OutSettings.CaveMinDepth = InReader.I32();
		OutSettings.CaveMaxDepth = InReader.I32();
		OutSettings.CaveMainRadius = InReader.I32();
		OutSettings.CaveBranchRadius = InReader.I32();
		OutSettings.CaveSystemChancePermille = InReader.I32();
		OutSettings.CaveEntranceChancePermille = InReader.I32();
		OutSettings.CaveEntranceLength = InReader.I32();
		OutSettings.CaveEntranceDropPerStep = InReader.I32();
		OutSettings.CaveEntranceTransitionDepth = InReader.I32();
		OutSettings.CaveEntranceMinWidth = InReader.I32();
		OutSettings.CaveEntranceMinHeight = InReader.I32();
		OutSettings.CaveEntranceClearance = InReader.I32();
		OutSettings.CaveRoomChancePermille = InReader.I32();
		OutSettings.CaveBranchChancePermille = InReader.I32();
		OutSettings.AquiferSpacing = InReader.I32();
		OutSettings.AquiferRadius = InReader.I32();
		OutSettings.LavaCeiling = InReader.I32();
		OutSettings.Ecology.Tree.bEnabled = ReadBool();
		OutSettings.Ecology.Tree.MinHeight = InReader.I32();
		OutSettings.Ecology.Tree.MaxHeight = InReader.I32();
		OutSettings.Ecology.Tree.Spacing = InReader.I32();
		OutSettings.Ecology.Tree.DensityPermille = InReader.I32();
		OutSettings.Ecology.Tree.ChancePermille = InReader.I32();
		OutSettings.Ecology.Tree.CrownRadius = InReader.I32();
		OutSettings.Ecology.Tree.MaxSlopePermille = InReader.I32();
		OutSettings.Ecology.Tree.Temperature.Min = InReader.I32();
		OutSettings.Ecology.Tree.Temperature.Max = InReader.I32();
		OutSettings.Ecology.Tree.Moisture.Min = InReader.I32();
		OutSettings.Ecology.Tree.Moisture.Max = InReader.I32();
		OutSettings.Ecology.Tree.bAllowNearWater = ReadBool();
		OutSettings.Ecology.Grass.bEnabled = ReadBool();
		OutSettings.Ecology.Grass.Spacing = InReader.I32();
		OutSettings.Ecology.Grass.DensityPermille = InReader.I32();
		OutSettings.Ecology.Grass.ChancePermille = InReader.I32();
		OutSettings.Ecology.Grass.PatchRadius = InReader.I32();
		OutSettings.Ecology.Grass.PatchFillPermille = InReader.I32();
		OutSettings.Ecology.Grass.MaxSlopePermille = InReader.I32();
		OutSettings.Ecology.Grass.Temperature.Min = InReader.I32();
		OutSettings.Ecology.Grass.Temperature.Max = InReader.I32();
		OutSettings.Ecology.Grass.Moisture.Min = InReader.I32();
		OutSettings.Ecology.Grass.Moisture.Max = InReader.I32();
		OutSettings.Ecology.Grass.bAllowNearWater = ReadBool();
		OutSettings.Ecology.Flower.bEnabled = ReadBool();
		OutSettings.Ecology.Flower.Spacing = InReader.I32();
		OutSettings.Ecology.Flower.DensityPermille = InReader.I32();
		OutSettings.Ecology.Flower.ChancePermille = InReader.I32();
		OutSettings.Ecology.Flower.PatchRadius = InReader.I32();
		OutSettings.Ecology.Flower.PatchFillPermille = InReader.I32();
		OutSettings.Ecology.Flower.MaxSlopePermille = InReader.I32();
		OutSettings.Ecology.Flower.Temperature.Min = InReader.I32();
		OutSettings.Ecology.Flower.Temperature.Max = InReader.I32();
		OutSettings.Ecology.Flower.Moisture.Min = InReader.I32();
		OutSettings.Ecology.Flower.Moisture.Max = InReader.I32();
	}

	void WriteGenerationIdentity(FVoxelByteWriter& InWriter, const FVoxelWorldManifest& InManifest)
	{
		InWriter.U32(InManifest.GeneratorVersion);
		InWriter.I32(InManifest.BlockSizeCentimeters);
		InWriter.U8(static_cast<uint8>(InManifest.TerrainType));
		WriteManifestSettings(InWriter, InManifest.Settings);
	}
}

uint64 FVoxelManifestCodec::RecipeFingerprint(const FVoxelWorldManifest& InManifest)
{
	FVoxelByteWriter Writer(MaxBytes);
	WriteGenerationIdentity(Writer, InManifest);
	// 旧世界保留原始指纹，已存储的区段修改仍引用同一份基础地形。
	if (InManifest.ProjectGenerationVersion != 0) Writer.U32(InManifest.ProjectGenerationVersion);
	TArray<uint8> Bytes;
	return Writer.Finish(Bytes) ? VoxelBinary::Hash(Bytes) : 0;
}

bool FVoxelManifestCodec::Encode(
	const FVoxelWorldManifest& InManifest,
	TArray<uint8>& OutBytes)
{
	FString Error;
	if (!InManifest.WorldId.IsValid() ||
		InManifest.GeneratorVersion == 0 ||
		(InManifest.TerrainType != EVoxelTerrainType::Default && InManifest.TerrainType != EVoxelTerrainType::Superflat) ||
		InManifest.BlockSizeCentimeters <= 0 ||
		InManifest.RegistryHash == 0 ||
		InManifest.RecipeHash == 0 ||
		InManifest.BaseSampleHash == 0 ||
		!InManifest.Settings.Validate(Error))
	{
		return false;
	}

	FVoxelByteWriter Writer(MaxBytes);
	Writer.Reserve(MaxBytes);
	Writer.U32(ManifestMagic);
	Writer.U32(FVoxelWorldManifest::ProtocolVersion);
	Writer.Guid(InManifest.WorldId);
	WriteGenerationIdentity(Writer, InManifest);
	Writer.U64(InManifest.RegistryHash);
	Writer.U64(InManifest.RecipeHash);
	Writer.U64(InManifest.BaseSampleHash);
	Writer.U32(InManifest.ProjectGenerationVersion);
	return Writer.Finish(OutBytes);
}

bool FVoxelManifestCodec::Decode(
	TConstArrayView<uint8> InBytes,
	FVoxelWorldManifest& OutManifest)
{
	if (InBytes.Num() > MaxBytes)
	{
		return false;
	}
	FVoxelByteReader Reader(InBytes);
	if (Reader.U32() != ManifestMagic) return false;
	const uint32 Protocol = Reader.U32();
	if (Protocol != 8 && Protocol != FVoxelWorldManifest::ProtocolVersion)
	{
		return false;
	}

	FVoxelWorldManifest Manifest;
	Manifest.WorldId = Reader.Guid();
	Manifest.GeneratorVersion = Reader.U32();
	Manifest.BlockSizeCentimeters = Reader.I32();
	Manifest.TerrainType = static_cast<EVoxelTerrainType>(Reader.U8());
	ReadSettings(Reader, Manifest.Settings);
	Manifest.RegistryHash = Reader.U64();
	Manifest.RecipeHash = Reader.U64();
	Manifest.BaseSampleHash = Reader.U64();
	if (Protocol >= 9) Manifest.ProjectGenerationVersion = Reader.U32();
	FString Error;
	if (!Reader.End() ||
		!Manifest.WorldId.IsValid() ||
		Manifest.GeneratorVersion == 0 ||
		(Manifest.TerrainType != EVoxelTerrainType::Default && Manifest.TerrainType != EVoxelTerrainType::Superflat) ||
		Manifest.BlockSizeCentimeters <= 0 ||
		Manifest.RegistryHash == 0 ||
		Manifest.RecipeHash == 0 ||
		Manifest.BaseSampleHash == 0 ||
		!Manifest.Settings.Validate(Error))
	{
		return false;
	}

	OutManifest = MoveTemp(Manifest);
	return true;
}
