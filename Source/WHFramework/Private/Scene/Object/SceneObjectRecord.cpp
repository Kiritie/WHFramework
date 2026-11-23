#include "Scene/Object/SceneObjectRecord.h"

#include "Ability/Inventory/InventoryBinaryArchive.h"

FGuid FSceneObjectRecord::GetSupportObjectId() const
{
	for (const FSceneObjectSupportContact& Contact : Supports)
		if (Contact.Kind == ESceneObjectSupportKind::SceneObject) return Contact.ObjectId;
	return {};
}

FGuid FSceneObjectRecord::GetSupportPartId() const
{
	for (const FSceneObjectSupportContact& Contact : Supports)
		if (Contact.Kind == ESceneObjectSupportKind::SceneObject) return Contact.PartId;
	return {};
}

bool FSceneObjectRecord::HasSupportObject(const FGuid& InId) const
{
	return InId.IsValid() && Supports.ContainsByPredicate([&InId](const FSceneObjectSupportContact& Contact)
	{
		return Contact.Kind == ESceneObjectSupportKind::SceneObject && Contact.ObjectId == InId;
	});
}

void FSceneObjectRecord::SetSupportObject(const FGuid& InId, const FGuid& InPartId)
{
	Supports.RemoveAll([](const FSceneObjectSupportContact& Contact) { return Contact.Kind == ESceneObjectSupportKind::SceneObject; });
	if (InId.IsValid())
	{
		FSceneObjectSupportContact& Contact = Supports.AddDefaulted_GetRef();
		Contact.Kind = ESceneObjectSupportKind::SceneObject;
		Contact.ObjectId = InId;
		Contact.PartId = InPartId;
	}
}

bool FSceneObjectRecordCodec::Encode(const FSceneObjectRecord& InRecord, TArray<uint8>& OutBytes, FString& OutError)
{
	FInventoryBinaryWriter Writer(MaximumRecordBytes);
	Writer.U32(9);
	Writer.Guid(InRecord.Id);
	Writer.String(InRecord.ActorClass.ToString(), 512);
	Writer.String(InRecord.ObjectData.ToString(), 512);
	const FVector Location = InRecord.Transform.GetLocation();
	const FQuat Rotation = InRecord.Transform.GetRotation();
	const FVector Scale = InRecord.Transform.GetScale3D();
	for (double Value : {Location.X, Location.Y, Location.Z, Rotation.X, Rotation.Y, Rotation.Z, Rotation.W, Scale.X, Scale.Y, Scale.Z})
	{
		uint64 Bits;
		FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
		Writer.U64(Bits);
	}
	Writer.U8(InRecord.bVoxelGrid ? 1 : 0);
	Writer.U32(uint32(InRecord.VoxelAnchor.X));
	Writer.U32(uint32(InRecord.VoxelAnchor.Y));
	Writer.U32(uint32(InRecord.VoxelAnchor.Z));
	if (InRecord.Supports.Num() > MaximumSupportContacts)
	{
		OutError = TEXT("SceneObject.TooManySupportContacts");
		return false;
	}
	for (const FSceneObjectSupportContact& Contact : InRecord.Supports)
	{
		if (uint8(Contact.Kind) > uint8(ESceneObjectSupportKind::World) || Contact.LocalPoint.ContainsNaN() ||
			Contact.LocalNormal.ContainsNaN() || Contact.LocalNormal.IsNearlyZero() ||
			(Contact.Kind == ESceneObjectSupportKind::SceneObject ? !Contact.ObjectId.IsValid() : Contact.ObjectId.IsValid() || Contact.PartId.IsValid()) ||
			(Contact.Kind == ESceneObjectSupportKind::World ? !Contact.WorldComponent.IsValid() || !Contact.bHasGeometry : Contact.WorldComponent.IsValid()))
		{
			OutError = TEXT("SceneObject.InvalidSupport");
			return false;
		}
	}
	TArray<FSceneObjectSupportContact> SortedSupports = InRecord.Supports;
	SortedSupports.Sort([](const FSceneObjectSupportContact& A, const FSceneObjectSupportContact& B)
	{
		if (A.Kind != B.Kind) return uint8(A.Kind) < uint8(B.Kind);
		if (A.VoxelCell != B.VoxelCell)
		{
			if (A.VoxelCell.X != B.VoxelCell.X) return A.VoxelCell.X < B.VoxelCell.X;
			if (A.VoxelCell.Y != B.VoxelCell.Y) return A.VoxelCell.Y < B.VoxelCell.Y;
			return A.VoxelCell.Z < B.VoxelCell.Z;
		}
		if (A.ObjectId != B.ObjectId) return A.ObjectId < B.ObjectId;
		if (A.PartId != B.PartId) return A.PartId < B.PartId;
		if (A.WorldComponent != B.WorldComponent) return A.WorldComponent.ToString() < B.WorldComponent.ToString();
		if (A.bHasGeometry != B.bHasGeometry) return !A.bHasGeometry;
		for (int32 Axis = 0; Axis < 3; ++Axis)
			if (A.LocalPoint[Axis] != B.LocalPoint[Axis]) return A.LocalPoint[Axis] < B.LocalPoint[Axis];
		for (int32 Axis = 0; Axis < 3; ++Axis)
			if (A.LocalNormal[Axis] != B.LocalNormal[Axis]) return A.LocalNormal[Axis] < B.LocalNormal[Axis];
		return false;
	});
	Writer.U32(SortedSupports.Num());
	for (const FSceneObjectSupportContact& Contact : SortedSupports)
	{
		Writer.U8(uint8(Contact.Kind));
		Writer.U32(uint32(Contact.VoxelCell.X));
		Writer.U32(uint32(Contact.VoxelCell.Y));
		Writer.U32(uint32(Contact.VoxelCell.Z));
		Writer.Guid(Contact.ObjectId);
		Writer.Guid(Contact.PartId);
		Writer.String(Contact.WorldComponent.ToString(), 512);
		Writer.U8(Contact.bHasGeometry ? 1 : 0);
		for (double Value : {Contact.LocalPoint.X, Contact.LocalPoint.Y, Contact.LocalPoint.Z, Contact.LocalNormal.X, Contact.LocalNormal.Y, Contact.LocalNormal.Z})
		{
			uint64 Bits;
			FMemory::Memcpy(&Bits, &Value, sizeof(Bits));
			Writer.U64(Bits);
		}
	}
	Writer.U8(InRecord.bCollisionEnabled ? 1 : 0);
	Writer.U8(InRecord.bActive ? 1 : 0);
	Writer.U8(InRecord.bLightVisible ? 1 : 0);
	Writer.U8(InRecord.bLocked ? 1 : 0);
	uint32 MotionBits;
	FMemory::Memcpy(&MotionBits, &InRecord.MotionAlpha, sizeof(MotionBits));
	Writer.U32(MotionBits);
	Writer.Blob(InRecord.State, 2048);
	if (!Writer.IsValid())
	{
		OutError = TEXT("SceneObject.RecordTooLarge");
		return false;
	}
	TArray<uint8> Bytes = Writer.TakeBytes();
	FSceneObjectRecord Verified;
	if (!Decode(Bytes, Verified, OutError)) return false;
	OutBytes = MoveTemp(Bytes);
	return true;
}

bool FSceneObjectRecordCodec::Decode(TConstArrayView<uint8> InBytes, FSceneObjectRecord& OutRecord, FString& OutError)
{
	FInventoryBinaryReader Reader(InBytes);
	const uint32 Version = Reader.U32();
	if (Version != 9)
	{
		OutError = TEXT("SceneObject.InvalidRecord");
		return false;
	}
	FSceneObjectRecord Candidate;
	Candidate.Id = Reader.Guid();
	Candidate.ActorClass = FSoftClassPath(Reader.String(512));
	const FString ObjectDataId = Reader.String(512);
	Candidate.ObjectData = FPrimaryAssetId(ObjectDataId);
	double Values[10] = {};
	for (double& Value : Values)
	{
		const uint64 Bits = Reader.U64();
		FMemory::Memcpy(&Value, &Bits, sizeof(Value));
		if (!FMath::IsFinite(Value))
		{
			OutError = TEXT("SceneObject.InvalidRecord");
			return false;
		}
	}
	Candidate.Transform = FTransform(FQuat(Values[3], Values[4], Values[5], Values[6]), FVector(Values[0], Values[1], Values[2]), FVector(Values[7], Values[8], Values[9]));
	const uint8 VoxelGrid = Reader.U8();
	Candidate.VoxelAnchor.X = int32(Reader.U32());
	Candidate.VoxelAnchor.Y = int32(Reader.U32());
	Candidate.VoxelAnchor.Z = int32(Reader.U32());
	const uint32 SupportCount = Reader.U32();
	if (SupportCount > MaximumSupportContacts)
	{
		OutError = TEXT("SceneObject.TooManySupportContacts");
		return false;
	}
	Candidate.Supports.Reserve(SupportCount);
	for (uint32 Index = 0; Index < SupportCount; ++Index)
	{
		FSceneObjectSupportContact& Contact = Candidate.Supports.AddDefaulted_GetRef();
		Contact.Kind = ESceneObjectSupportKind(Reader.U8());
		Contact.VoxelCell.X = int32(Reader.U32());
		Contact.VoxelCell.Y = int32(Reader.U32());
		Contact.VoxelCell.Z = int32(Reader.U32());
		Contact.ObjectId = Reader.Guid();
		Contact.PartId = Reader.Guid();
		Contact.WorldComponent = FSoftObjectPath(Reader.String(512));
		const uint8 HasGeometry = Reader.U8();
		Contact.bHasGeometry = HasGeometry != 0;
		double ContactValues[6] = {};
		for (double& Value : ContactValues)
		{
			const uint64 Bits = Reader.U64();
			FMemory::Memcpy(&Value, &Bits, sizeof(Value));
		}
		Contact.LocalPoint = FVector(ContactValues[0], ContactValues[1], ContactValues[2]);
		Contact.LocalNormal = FVector(ContactValues[3], ContactValues[4], ContactValues[5]);
		if (HasGeometry > 1 || uint8(Contact.Kind) > uint8(ESceneObjectSupportKind::World) || Contact.LocalPoint.ContainsNaN() ||
			Contact.LocalNormal.ContainsNaN() || Contact.LocalNormal.IsNearlyZero() ||
			(Contact.Kind == ESceneObjectSupportKind::SceneObject ? !Contact.ObjectId.IsValid() : Contact.ObjectId.IsValid() || Contact.PartId.IsValid()) ||
			(Contact.Kind == ESceneObjectSupportKind::World ? !Contact.WorldComponent.IsValid() || !Contact.bHasGeometry : Contact.WorldComponent.IsValid()))
		{
			OutError = TEXT("SceneObject.InvalidSupport");
			return false;
		}
	}
	const uint8 Collision = Reader.U8();
	const uint8 Active = Reader.U8();
	const uint8 Light = Reader.U8();
	const uint8 Locked = Reader.U8();
	const uint32 MotionBits = Reader.U32();
	FMemory::Memcpy(&Candidate.MotionAlpha, &MotionBits, sizeof(MotionBits));
	Candidate.State = Reader.Blob(2048);
	Candidate.bLocked = Locked != 0;
	if (!Reader.AtEnd() || !Candidate.Id.IsValid() || !Candidate.ActorClass.IsValid() || !Candidate.ActorClass.IsAsset() ||
		!Candidate.ObjectData.IsValid() || Candidate.ObjectData.PrimaryAssetType != FPrimaryAssetType(TEXT("SceneObject")) ||
		Candidate.ObjectData.ToString() != ObjectDataId || !Candidate.Transform.IsValid() ||
		Candidate.Transform.GetLocation().GetAbsMax() > 1.e12 || Candidate.Transform.GetScale3D().GetAbs().GetMin() <= UE_SMALL_NUMBER ||
		Candidate.Transform.GetScale3D().GetAbsMax() > 1.e6 ||
		!FMath::IsFinite(Candidate.MotionAlpha) || Candidate.MotionAlpha < 0.f || Candidate.MotionAlpha > 1.f ||
		VoxelGrid > 1 || Locked > 1 || Collision > 1 || Active > 1 || Light > 1)
	{
		OutError = TEXT("SceneObject.InvalidRecord");
		return false;
	}
	Candidate.bVoxelGrid = VoxelGrid != 0;
	Candidate.bCollisionEnabled = Collision != 0;
	Candidate.bActive = Active != 0;
	Candidate.bLightVisible = Light != 0;
	OutRecord = MoveTemp(Candidate);
	OutError.Reset();
	return true;
}
