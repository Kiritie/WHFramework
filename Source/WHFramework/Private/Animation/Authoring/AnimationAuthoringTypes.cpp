#include "Animation/Authoring/AnimationAuthoringTypes.h"

#include "Asset/Authoring/AssetAuthoringStorage.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/NameAsStringProxyArchive.h"

namespace
{
	const FGuid AnimationAuthoringClipVersion(0x830AA2DD, 0x6136477C, 0xA5727DC5, 0x51F486C4);
	constexpr int32 CompressedAnimationAuthoringClip = 1;
	const FCustomVersionRegistration AnimationAuthoringClipVersionRegistration(
		AnimationAuthoringClipVersion, CompressedAnimationAuthoringClip, TEXT("AnimationAuthoringClip"));

	void SerializeClipProperties(FArchive& Inner, const FArchive& Package, FAnimationAuthoringClip& Clip)
	{
		Inner.SetUEVer(Package.UEVer());
		Inner.SetLicenseeUEVer(Package.LicenseeUEVer());
		Inner.SetCustomVersions(Package.GetCustomVersions());
		// 动画名称随压缩数据保存，不依赖外层包的名称表。
		FNameAsStringProxyArchive Names(Inner);
		UScriptStruct* Type = FAnimationAuthoringClip::StaticStruct();
		Type->SerializeTaggedProperties(Names, reinterpret_cast<uint8*>(&Clip), Type, nullptr);
	}
}

bool FAnimationAuthoringClip::Serialize(FArchive& Archive)
{
	if (!Archive.IsPersistent() || Archive.IsTextFormat() || Archive.WantBinaryPropertySerialization() ||
		Archive.IsTransacting() || !(Archive.IsLoading() || Archive.IsSaving()))
	{
		return false;
	}
	if (Archive.IsSaving())
	{
		if (!Archive.IsObjectReferenceCollector() && !Archive.GetLinker()) return false;
		Archive.UsingCustomVersion(AnimationAuthoringClipVersion);
		// 动画源字段只包含数值和名称，没有需要打包器收集的 UObject 引用。
		if (Archive.IsObjectReferenceCollector()) return true;
	}
	else if (Archive.CustomVer(AnimationAuthoringClipVersion) < CompressedAnimationAuthoringClip)
	{
		return false;
	}

	TArray<uint8> Raw;
	if (Archive.IsSaving())
	{
		FMemoryWriter Writer(Raw, true);
		SerializeClipProperties(Writer, Archive, *this);
		if (Writer.IsError())
		{
			Archive.SetError();
			return true;
		}
	}
	AssetAuthoringStorage::SerializeBlock(Archive, Raw);
	if (Archive.IsLoading() && !Archive.IsError())
	{
		FMemoryReader Reader(Raw, true);
		SerializeClipProperties(Reader, Archive, *this);
		if (Reader.IsError() || Reader.Tell() != Raw.Num())
		{
			Archive.SetError();
		}
	}
	return true;
}
