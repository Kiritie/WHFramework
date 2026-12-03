#include "Asset/Authoring/AssetAuthoringStorage.h"

#include "Misc/Compression.h"
#include "Serialization/Archive.h"

void AssetAuthoringStorage::SerializeBlock(FArchive& Archive, TArray<uint8>& Raw)
{
	TArray<uint8> Compressed;
	if (Archive.IsSaving() && !Raw.IsEmpty())
	{
		int32 CompressedSize = FCompression::CompressMemoryBound(NAME_Zlib, Raw.Num());
		if (CompressedSize > 0)
		{
			Compressed.SetNumUninitialized(CompressedSize);
			if (FCompression::CompressMemory(NAME_Zlib, Compressed.GetData(), CompressedSize, Raw.GetData(), Raw.Num()) &&
				CompressedSize < Raw.Num())
			{
				Compressed.SetNum(CompressedSize, EAllowShrinking::No);
			}
			else
			{
				Compressed.Reset();
			}
		}
	}
	int32 RawSize = Raw.Num();
	int32 CompressedSize = Compressed.Num();
	Archive << RawSize << CompressedSize;
	const int32 StoredSize = CompressedSize > 0 ? CompressedSize : RawSize;
	if (Archive.IsLoading())
	{
		const int64 Remaining = Archive.TotalSize() - Archive.Tell();
		const int64 Limit = Archive.GetMaxSerializeSize();
		if (Archive.IsError() || RawSize < 0 || CompressedSize < 0 || CompressedSize > RawSize ||
			(CompressedSize > 0 && static_cast<int64>(CompressedSize) * 1032 < RawSize) ||
			(Limit > 0 && RawSize > Limit) || StoredSize > Remaining)
		{
			Archive.SetError();
			return;
		}
		Raw.SetNumUninitialized(RawSize);
		Compressed.SetNumUninitialized(CompressedSize);
	}
	if (StoredSize > 0)
	{
		Archive.Serialize(CompressedSize > 0 ? Compressed.GetData() : Raw.GetData(), StoredSize);
	}
	if (Archive.IsLoading() && !Archive.IsError() && CompressedSize > 0 &&
		!FCompression::UncompressMemory(NAME_Zlib, Raw.GetData(), RawSize, Compressed.GetData(), CompressedSize))
	{
		Archive.SetError();
	}
}
