#include "Voxel/Prefabs/Data/VoxelPrefabData.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Voxels/VoxelItemBridge.h"
#include "UObject/PropertyTag.h"
#include "UObject/UnrealType.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include <cmath>

namespace
{
    void WriteU16(uint8* Target, const uint16 Value)
    {
        Target[0] = static_cast<uint8>(Value);
        Target[1] = static_cast<uint8>(Value >> 8);
    }

    void WriteU32(uint8* Target, const uint32 Value)
    {
        for (int32 Byte = 0; Byte < 4; ++Byte)
        {
            Target[Byte] = static_cast<uint8>(Value >> (8 * Byte));
        }
    }

    uint16 ReadU16(const uint8* Source)
    {
        return static_cast<uint16>(Source[0]) |
            static_cast<uint16>(Source[1]) << 8;
    }

    uint32 ReadU32(const uint8* Source)
    {
        uint32 Result = 0;
        for (int32 Byte = 0; Byte < 4; ++Byte)
        {
            Result |= static_cast<uint32>(Source[Byte]) << (8 * Byte);
        }
        return Result;
    }

    bool OffsetPrefabCell(const FIntVector& Source, const FIntVector& Offset, FIntVector& Out)
    {
        if (!VoxelCoord::IsValid(Source)) return false;
        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            const int64 Value = int64(Source[Axis]) + Offset[Axis];
            if (Value < -int64(VoxelBlock::MaxAbsCoordinate) || Value >= VoxelBlock::MaxAbsCoordinate) return false;
            Out[Axis] = static_cast<int32>(Value);
        }
        return true;
    }
}

bool FVoxelPrefabPackedCells::Serialize(FStructuredArchive::FSlot Slot)
{
    TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PrefabSerializePackedCells);
    Slot << Bytes;
    return true;
}

bool FVoxelPrefabPackedCells::SerializeFromMismatchedTag(const FPropertyTag& Tag, FStructuredArchive::FSlot Slot)
{
    const UE::FPropertyTypeName Type = Tag.GetType();
    if (Type.GetName() != NAME_ArrayProperty || Type.GetParameterCount() != 1 ||
        Type.GetParameter(0).GetName() != NAME_ByteProperty || Type.GetParameter(0).GetParameterCount() != 0) return false;

    TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_PrefabLoadPackedCellArray);
    FArchive& Ar = Slot.GetUnderlyingArchive();
    if (Ar.IsTextFormat() || Ar.ArUseCustomPropertyList || Ar.ArPreserveArrayElements)
    {
        const FArrayProperty* ArrayProperty = FindFieldChecked<FArrayProperty>(StaticStruct(), GET_MEMBER_NAME_CHECKED(FVoxelPrefabPackedCells, Bytes));
        ArrayProperty->SerializeItem(Slot, &Bytes, nullptr);
        return true;
    }

    // 既有正式资产的 Array<uint8> 正文是 int32 数量及等长字节。先用属性自己的范围校验数量。
    FStructuredArchive::FStream Stream = Slot.EnterStream();
    int32 Count = 0;
    Stream.EnterElement() << Count;
    if (Ar.IsError() || Count < 0 || int64(Count) + int64(sizeof(int32)) != int64(Tag.Size))
    {
        Ar.SetError();
        return true;
    }
    Bytes.SetNumUninitialized(Count);
    if (Count > 0) Stream.EnterElement().Serialize(Bytes.GetData(), Count);
    return true;
}

UVoxelPrefabData::UVoxelPrefabData()
{
    Type = TEXT("VoxelPrefab");
    DisplayName = FText::GetEmpty();
}

FBox UVoxelPrefabData::GetVoxelBounds() const
{
    FBox Bounds(ForceInit);
    FIntVector Offset;
    FString Error;
    if (!GetPlacementOffset(Offset, Error)) return Bounds;
    for (const FVoxelPrefabObject& Object : Data.Objects)
    {
        FIntVector Position;
        if (!OffsetPrefabCell(Object.Offset, Offset, Position)) return FBox(ForceInit);
        Bounds += FVector(Position);
        Bounds += FVector(Position) + FVector(1.0);
    }
    if (!PackedCells.Bytes.IsEmpty())
    {
        if (PackedCells.Bytes.Num() < 4 ||
            4ull + static_cast<uint64>(ReadU32(PackedCells.Bytes.GetData())) * 16ull !=
                static_cast<uint64>(PackedCells.Bytes.Num()))
        {
            return Bounds;
        }
        const uint32 Count = ReadU32(PackedCells.Bytes.GetData());
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            const uint8* Source = PackedCells.Bytes.GetData() + 4 + Index * 16;
            const FIntVector Raw(static_cast<int32>(ReadU32(Source)),
                static_cast<int32>(ReadU32(Source + 4)),
                static_cast<int32>(ReadU32(Source + 8)));
            FIntVector Position;
            if (!OffsetPrefabCell(Raw, Offset, Position)) return FBox(ForceInit);
            Bounds += FVector(Position);
            Bounds += FVector(Position) + FVector(1.0);
        }
        return Bounds;
    }
    for (const FVoxelPrefabCell& Cell : Data.Cells)
    {
        FIntVector Position;
        if (!OffsetPrefabCell(Cell.Offset, Offset, Position)) return FBox(ForceInit);
        Bounds += FVector(Position);
        Bounds += FVector(Position) + FVector(1.0);
    }
    return Bounds;
}

bool UVoxelPrefabData::Validate(const FVoxelRegistrySnapshot& Registry, FString& Error) const
{
    FVoxelPrefabSaveData Cells;
    return DecodePlacementCells(Cells, Error) && ValidateCells(Cells, Registry, Error);
}

bool UVoxelPrefabData::GetPlacementOffset(FIntVector& OutOffset, FString& Error) const
{
    FIntVector Offset;
    for (int32 Axis = 0; Axis < 3; ++Axis)
    {
        const double Value = CenterOffset[Axis];
        if (!FMath::IsFinite(Value) || Value != std::floor(Value) || Value < MIN_int32 || Value > MAX_int32)
        {
            Error = TEXT("Prefab center offset must contain finite integer cell coordinates");
            return false;
        }
        Offset[Axis] = static_cast<int32>(Value);
    }
    OutOffset = Offset;
    Error.Reset();
    return true;
}

bool UVoxelPrefabData::DecodePlacementCells(FVoxelPrefabSaveData& OutData, FString& Error) const
{
    FIntVector Offset;
    FVoxelPrefabSaveData Result;
    if (!GetPlacementOffset(Offset, Error) || !DecodeCells(Result, Error)) return false;
    for (FVoxelPrefabCell& Cell : Result.Cells)
    {
        FIntVector Position;
        if (!OffsetPrefabCell(Cell.Offset, Offset, Position))
        {
            Error = FString::Printf(TEXT("Prefab offset exceeds voxel coordinate bounds at %s"), *Cell.Offset.ToString());
            return false;
        }
        Cell.Offset = Position;
    }
    for (FVoxelPrefabObject& Object : Result.Objects)
    {
        FIntVector Position;
        if (!OffsetPrefabCell(Object.Offset, Offset, Position))
        {
            Error = FString::Printf(TEXT("Prefab object offset exceeds voxel coordinate bounds at %s"), *Object.Offset.ToString());
            return false;
        }
        Object.Offset = Position;
    }
    OutData = MoveTemp(Result);
    Error.Reset();
    return true;
}

bool UVoxelPrefabData::SetPackedData(const FVoxelPrefabSaveData& Value, FString& Error)
{
    Error.Reset();
    const int64 ByteCount = 4ll + static_cast<int64>(Value.Cells.Num()) * 16ll;
    if ((Value.Cells.IsEmpty() && Value.Objects.IsEmpty()) || ByteCount > MAX_int32)
    {
        Error = TEXT("Prefab is empty or exceeds the byte-array address range");
        return false;
    }
    TArray<FPrimaryAssetId> Palette;
    TMap<FPrimaryAssetId, uint16> PaletteIndices;
    TArray<uint8> Encoded;
    Encoded.SetNumUninitialized(static_cast<int32>(ByteCount));
    WriteU32(Encoded.GetData(), static_cast<uint32>(Value.Cells.Num()));
    for (int32 Index = 0; Index < Value.Cells.Num(); ++Index)
    {
        const FVoxelPrefabCell& Cell = Value.Cells[Index];
        uint16 PaletteIndex = MAX_uint16;
        if (!Cell.bClear)
        {
            if (Cell.Item.Count != 1 || Cell.Item.State < 0 ||
                Cell.Item.State > MAX_uint16)
            {
                Error = TEXT("Prefab voxel state or count cannot be packed");
                return false;
            }
            const uint16* Existing = PaletteIndices.Find(Cell.Item.VoxelAssetID);
            if (Existing)
            {
                PaletteIndex = *Existing;
            }
            else
            {
                if (!Cell.Item.VoxelAssetID.IsValid() || Palette.Num() >= MAX_uint16)
                {
                    Error = TEXT("Prefab voxel palette is invalid or exhausted");
                    return false;
                }
                PaletteIndex = static_cast<uint16>(Palette.Add(Cell.Item.VoxelAssetID));
                PaletteIndices.Add(Cell.Item.VoxelAssetID, PaletteIndex);
            }
        }
        uint8* Target = Encoded.GetData() + 4 + Index * 16;
        WriteU32(Target, static_cast<uint32>(Cell.Offset.X));
        WriteU32(Target + 4, static_cast<uint32>(Cell.Offset.Y));
        WriteU32(Target + 8, static_cast<uint32>(Cell.Offset.Z));
        WriteU16(Target + 12, PaletteIndex);
        WriteU16(Target + 14, Cell.bClear ? 0 : static_cast<uint16>(Cell.Item.State));
    }
    PackedPalette = MoveTemp(Palette);
    PackedCells.Bytes = MoveTemp(Encoded);
    Data.Cells.Reset();
    Data.Objects = Value.Objects;
    return true;
}

bool UVoxelPrefabData::DecodeCells(FVoxelPrefabSaveData& OutData, FString& Error) const
{
    if (PackedCells.Bytes.IsEmpty())
    {
        OutData = Data;
        Error.Reset();
        return true;
    }
    if (PackedCells.Bytes.Num() < 4)
    {
        Error = TEXT("Packed prefab header is truncated");
        return false;
    }
    const uint32 Count = ReadU32(PackedCells.Bytes.GetData());
    if ((Count == 0 && Data.Objects.IsEmpty()) || 4ull + static_cast<uint64>(Count) * 16ull !=
        static_cast<uint64>(PackedCells.Bytes.Num()))
    {
        Error = TEXT("Packed prefab cell length is invalid");
        return false;
    }
    FVoxelPrefabSaveData Result;
    Result.Objects = Data.Objects;
    Result.Cells.SetNum(static_cast<int32>(Count));
    for (uint32 Index = 0; Index < Count; ++Index)
    {
        const uint8* Source = PackedCells.Bytes.GetData() + 4 + Index * 16;
        FVoxelPrefabCell& Cell = Result.Cells[static_cast<int32>(Index)];
        Cell.Offset = FIntVector(static_cast<int32>(ReadU32(Source)),
            static_cast<int32>(ReadU32(Source + 4)),
            static_cast<int32>(ReadU32(Source + 8)));
        const uint16 PaletteIndex = ReadU16(Source + 12);
        const uint16 State = ReadU16(Source + 14);
        Cell.bClear = PaletteIndex == MAX_uint16;
        if (Cell.bClear)
        {
            if (State != 0)
            {
                Error = TEXT("Packed prefab clear cell has nonzero state");
                return false;
            }
        }
        else
        {
            if (!PackedPalette.IsValidIndex(PaletteIndex) ||
                !PackedPalette[PaletteIndex].IsValid())
            {
                Error = TEXT("Packed prefab palette index is invalid");
                return false;
            }
            Cell.Item = FVoxelItem(PackedPalette[PaletteIndex], State, 1);
        }
    }
    OutData = MoveTemp(Result);
    Error.Reset();
    return true;
}

bool UVoxelPrefabData::ValidateCells(const FVoxelPrefabSaveData& Value,
    const FVoxelRegistrySnapshot& Registry, FString& Error, TMap<FIntVector, FVoxelBlockState>* OutBlocks)
{
    Error.Reset();
    TSet<FGuid> ObjectIds;
    for (const FVoxelPrefabObject& Object : Value.Objects)
    {
        if (!Object.Definition.IsValid() || !Object.SourceId.IsValid() || ObjectIds.Contains(Object.SourceId) ||
            !VoxelCoord::IsValid(Object.Offset) || Object.Yaw > 3 || !Object.RelativeTransform.IsValid() ||
            !FMath::IsFinite(Object.MotionAlpha) || Object.MotionAlpha < 0.f || Object.MotionAlpha > 1.f ||
            Object.CapturedWorldTicks < 0 || Object.CapturedWorldTicks > FDateTime::MaxValue().GetTicks() ||
            !FMath::IsFinite(Object.CapturedWorldSeconds) || Object.CapturedWorldSeconds < 0.0)
        {
            Error = TEXT("Prefab contains an invalid scene object identity, definition, or transform");
            return false;
        }
        ObjectIds.Add(Object.SourceId);
    }
    TMap<FIntVector, FVoxelBlockState> Blocks;
    Blocks.Reserve(Value.Cells.Num());
    for (const FVoxelPrefabCell& Cell : Value.Cells)
    {
        FVoxelBlockState State;
        if (!VoxelCoord::IsValid(Cell.Offset) ||
            (!Cell.bClear && (Cell.Item.Count != 1 ||
                !FVoxelItemBridge::ToBlock(Registry, Cell.Item, State) || State.IsAir())) ||
            Blocks.Contains(Cell.Offset))
        {
            Error = FString::Printf(TEXT("Invalid, duplicate, or non-unit prefab cell at %s"),
                *Cell.Offset.ToString());
            return false;
        }
        Blocks.Add(Cell.Offset, Cell.bClear ? FVoxelBlockState() : State);
    }
    if (OutBlocks) *OutBlocks = MoveTemp(Blocks);
    // Empty means an explicitly empty asset/preview. World placement rejects an empty edit.
    return true;
}
