#include "Common/Asset/AssetMeshSourceData.h"

#include "Asset/Authoring/AssetAuthoringStorage.h"
#include "Serialization/ArchiveProxy.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/UnrealType.h"

namespace
{
	const FGuid CharacterSourceDataVersion(0x5CAEAEFA, 0x36414434, 0x92BE7C0A, 0x735994F1);
	constexpr int32 CompressedCharacterGeometry = 1;
	const FCustomVersionRegistration CharacterSourceDataRegistration(CharacterSourceDataVersion, CompressedCharacterGeometry, TEXT("CharacterSourceData"));

	class FCharacterSourceMetadataArchive final : public FArchiveProxy
	{
	public:
		explicit FCharacterSourceMetadataArchive(FArchive& Archive)
			: FArchiveProxy(Archive)
		{
		}

		virtual bool ShouldSkipProperty(const FProperty* Property) const override
		{
			if (Property->GetOwnerStruct() == FCharacterSourceData::StaticStruct())
			{
				const FName Name = Property->GetFName();
				if (Name == GET_MEMBER_NAME_CHECKED(FCharacterSourceData, Vertices) ||
					Name == GET_MEMBER_NAME_CHECKED(FCharacterSourceData, Corners) ||
					Name == GET_MEMBER_NAME_CHECKED(FCharacterSourceData, Faces))
				{
					return true;
				}
			}
			return (Property->GetOwnerStruct() == FAssetSourceTexture::StaticStruct() &&
				Property->GetFName() == GET_MEMBER_NAME_CHECKED(FAssetSourceTexture, Pixels)) ||
				FArchiveProxy::ShouldSkipProperty(Property);
		}
	};

	template <typename ElementType, typename SerializeElement>
	void SerializeCharacterGeometryArray(FArchive& Archive, TArray<ElementType>& Elements, int32 MinimumElementBytes,
		SerializeElement&& Serialize)
	{
		int32 Count = Elements.Num();
		Archive << Count;
		if (Archive.IsLoading())
		{
			if (Count < 0 || Count > (Archive.TotalSize() - Archive.Tell()) / MinimumElementBytes)
			{
				Archive.SetError();
				return;
			}
			Elements.SetNum(Count);
		}
		for (ElementType& Element : Elements)
		{
			Serialize(Archive, Element);
			if (Archive.IsError())
			{
				return;
			}
		}
	}

	void SerializeCharacterGeometry(FArchive& Archive, FCharacterSourceData& Data)
	{
		SerializeCharacterGeometryArray(Archive, Data.Vertices, 16, [](FArchive& Stream, FCharacterSourceVertex& Vertex)
		{
			Stream << Vertex.Position;
			SerializeCharacterGeometryArray(Stream, Vertex.Weights, 8, [](FArchive& Weights, FCharacterSourceWeight& Weight)
			{
				Weights << Weight.Bone << Weight.Weight;
			});
		});
		if (Archive.IsError())
		{
			return;
		}
		SerializeCharacterGeometryArray(Archive, Data.Corners, 52, [](FArchive& Stream, FCharacterSourceCorner& Corner)
		{
			Stream << Corner.Vertex << Corner.Normal << Corner.Tangent << Corner.BinormalSign << Corner.Color;
			SerializeCharacterGeometryArray(Stream, Corner.UVs, 8, [](FArchive& UVs, FVector2f& UV)
			{
				UVs << UV;
			});
		});
		if (Archive.IsError())
		{
			return;
		}
		SerializeCharacterGeometryArray(Archive, Data.Faces, 20, [](FArchive& Stream, FCharacterSourceFace& Face)
		{
			Stream << Face.Corners << Face.Material << Face.Part;
		});
	}

	void SerializeCompressedCharacterGeometry(FArchive& Archive, FCharacterSourceData& Data)
	{
		TArray<uint8> Raw;
		if (Archive.IsSaving())
		{
			FMemoryWriter Writer(Raw, true);
			SerializeCharacterGeometry(Writer, Data);
			if (Writer.IsError())
			{
				Archive.SetError();
				return;
			}
		}
		AssetAuthoringStorage::SerializeBlock(Archive, Raw);
		if (Archive.IsLoading() && !Archive.IsError())
		{
			FMemoryReader Reader(Raw, true);
			SerializeCharacterGeometry(Reader, Data);
			if (Reader.IsError() || Reader.Tell() != Raw.Num())
			{
				Archive.SetError();
			}
		}
	}

}

bool FCharacterSourceData::Serialize(FArchive& Archive)
{
	// 两端复制归档都使用属性序列化。内存读端报告的当前版本不能代表磁盘包格式。
	if (Archive.HasAnyPortFlags(PPF_Duplicate) || !Archive.IsPersistent() || Archive.IsTextFormat() ||
		Archive.WantBinaryPropertySerialization() ||
		Archive.IsTransacting() || !(Archive.IsLoading() || Archive.IsSaving()))
	{
		return false;
	}
	if (Archive.IsSaving())
	{
		if (!Archive.IsObjectReferenceCollector() && !Archive.GetLinker())
		{
			return false;
		}
		Archive.UsingCustomVersion(CharacterSourceDataVersion);
	}
	else if (Archive.CustomVer(CharacterSourceDataVersion) < CompressedCharacterGeometry)
	{
		return false;
	}

	FCharacterSourceMetadataArchive MetadataArchive(Archive);
	StaticStruct()->SerializeTaggedProperties(MetadataArchive, reinterpret_cast<uint8*>(this), StaticStruct(), nullptr);
	if (MetadataArchive.IsError())
	{
		Archive.SetError();
		return true;
	}
	// Package harvesting must visit the same metadata tags and references as the linker.
	// Geometry and pixel payloads contain only numeric data and need no harvesting.
	if (Archive.IsSaving() && Archive.IsObjectReferenceCollector())
	{
		return true;
	}
	SerializeCompressedCharacterGeometry(Archive, *this);
	for (FCharacterSourceTexture& Texture : Textures)
	{
		if (Archive.IsError())
		{
			break;
		}
		AssetAuthoringStorage::SerializeBlock(Archive, Texture.Pixels);
	}
	return true;
}

void FCharacterSourceData::ClearLegacyOutlinerLocks()
{
	const auto Clear = [](auto& Entries)
	{
		for (auto& Entry : Entries) Entry.bLocked = false;
	};
	Clear(Parts);
	Clear(Bones);
	Clear(Animations);
	Clear(Sockets);
	Clear(RuntimeIKChains);
	Clear(Collision);
}
