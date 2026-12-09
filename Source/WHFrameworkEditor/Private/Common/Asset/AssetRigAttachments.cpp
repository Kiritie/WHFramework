#include "Common/Asset/AssetRigAttachments.h"

#include "Character/Asset/CharacterAsset.h"
#include "Common/Animation/AnimationAuthoring.h"
#include "Common/Asset/AssetMeshSourceData.h"
#include "Common/Asset/AssetMeshSourceGeometry.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Misc/Change.h"
#include "Misc/ITransaction.h"
#include "Misc/TransactionObjectEvent.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "Rig/IKRigDefinition.h"
#include "RigEditor/IKRigController.h"
#include "Scene/Object/Asset/ObjectAsset.h"
#include "ScopedTransaction.h"
#include "Voxel/Authoring/VoxelAsset.h"

namespace AssetRigAttachments
{
	namespace
	{
		constexpr TCHAR SocketEditContext[] = TEXT("WHFramework.Asset.SocketEdit");

		FVoxelAssetSocket* FindSourceSocket(UObject& Source, FGuid Id)
		{
			TArray<FVoxelAssetSocket>* Sockets = nullptr;
			if (UCharacterAsset* Character = Cast<UCharacterAsset>(&Source))
			{
				Sockets = &Character->Data.Sockets;
			}
			else if (UObjectAsset* Object = Cast<UObjectAsset>(&Source))
			{
				Sockets = &Object->Data.Sockets;
			}
			else if (UVoxelAsset* Voxel = Cast<UVoxelAsset>(&Source))
			{
				Sockets = &Voxel->Data.Sockets;
			}
			return Sockets ? Sockets->FindByPredicate([Id](const FVoxelAssetSocket& Socket) { return Socket.Id == Id; }) : nullptr;
		}

		class FSocketEditChange final : public FCommandChange
		{
		public:
			FSocketEditChange(const FVoxelAssetSocket& InBefore, const FVoxelAssetSocket& InAfter)
				: Before(InBefore), After(InAfter)
			{
			}

			void Apply(UObject* Object) override { Set(*Object, After); }
			void Revert(UObject* Object) override { Set(*Object, Before); }
			FString ToString() const override { return TEXT("Asset socket properties"); }
			SIZE_T GetSize() const override { return sizeof(*this); }

		private:
			static void Set(UObject& Source, const FVoxelAssetSocket& Value)
			{
				if (FVoxelAssetSocket* Socket = FindSourceSocket(Source, Value.Id))
				{
					*Socket = Value;
					if (UVoxelAsset* Voxel = Cast<UVoxelAsset>(&Source))
					{
						Voxel->Revision = FGuid::NewGuid();
					}
				}
			}

			FVoxelAssetSocket Before;
			FVoxelAssetSocket After;
		};

		const FCharacterSourceBone* FindBone(const FCharacterSourceData& Data, FGuid Id)
		{
			return Id.IsValid() ? Data.Bones.FindByPredicate([Id](const FCharacterSourceBone& Bone) { return Bone.Id == Id; }) : nullptr;
		}

		const FCharacterSourceBone* FindBoneByName(const FCharacterSourceData& Data, FName Name)
		{
			return Data.Bones.FindByPredicate([Name](const FCharacterSourceBone& Bone) { return Bone.Name == Name; });
		}

		bool RegisterAttachment(FGuid Id, FName Name, TSet<FGuid>& Ids, TSet<FName>& Names)
		{
			if (!Id.IsValid() || Name.IsNone() || Ids.Contains(Id) || Names.Contains(Name)) return false;
			Ids.Add(Id);
			Names.Add(Name);
			return true;
		}

		bool HasLimbChain(const FCharacterSourceData& Data, const FCharacterSourceBone& Start, const FCharacterSourceBone& End)
		{
			int32 Parent = End.Parent;
			for (int32 Depth = 0; Data.Bones.IsValidIndex(Parent) && Depth < Data.Bones.Num(); ++Depth)
			{
				const FCharacterSourceBone& Bone = Data.Bones[Parent];
				if (Bone.Id == Start.Id) return Depth >= 1;
				Parent = Bone.Parent;
			}
			return false;
		}
	}

	bool CommitSocketEdit(UObject& Source, const FVoxelAssetSocket& Edited, const FText& Label)
	{
		const FVoxelAssetSocket* Existing = FindSourceSocket(Source, Edited.Id);
		if (!Existing || Existing->bLocked || Edited.bLocked || Edited.Name != Existing->Name ||
			FVoxelAssetSocket::StaticStruct()->CompareScriptStruct(Existing, &Edited, 0))
		{
			return false;
		}
		// 事务只记录插槽，避免复制整份网格、贴图和动画源数据。
		const FScopedTransaction Transaction(SocketEditContext, Label, &Source);
		auto Change = MakeUnique<FSocketEditChange>(*Existing, Edited);
		Change->Apply(&Source);
		if (GUndo && Source.HasAnyFlags(RF_Transactional))
		{
			GUndo->StoreUndo(&Source, MoveTemp(Change));
		}
		Source.MarkPackageDirty();
		return true;
	}

	bool MatchUndoContext(const UObject* Source, const FTransactionContext& Context,
		const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjects, bool& bOutSocketEdit)
	{
		bOutSocketEdit = false;
		if (!Source || Context.Context != SocketEditContext)
		{
			return Source != nullptr;
		}

		// 自定义插槽事务由 PrimaryObject 标识。常规序列化事务另外报送参与对象。
		const bool bChangedSourceObject = TransactionObjects.ContainsByPredicate([Source](const auto& Entry)
		{
			const UObject* ChangedObject = Entry.Key;
			return ChangedObject && (ChangedObject == Source || ChangedObject->IsIn(Source));
		});
		bOutSocketEdit = Context.PrimaryObject == Source && !bChangedSourceObject;
		return Context.PrimaryObject == Source || bChangedSourceObject;
	}

	bool Validate(const FCharacterSourceData& Data, FString& Error)
	{
		TSet<FGuid> Ids;
		TSet<FName> Names;
		for (const FVoxelAssetSocket& Socket : Data.Sockets)
		{
			if (!RegisterAttachment(Socket.Id, Socket.Name, Ids, Names) || Socket.Part.IsValid() || !FindBone(Data, Socket.Bone) ||
				!FAnimationAuthoring::IsFiniteTransform(Socket.LocalTransform))
			{
				Error = TEXT("Sockets need a unique name and identity, a valid bone and a finite transform: ") + Socket.Name.ToString();
				return false;
			}
		}
		Names.Reset();
		for (const FVoxelAssetIKChain& Chain : Data.RuntimeIKChains)
		{
			const FCharacterSourceBone* Start = FindBone(Data, Chain.StartBone);
			const FCharacterSourceBone* End = FindBone(Data, Chain.EndBone);
			if (!RegisterAttachment(Chain.Id, Chain.Goal, Ids, Names) || !End ||
				(Chain.Solver != EVoxelRuntimeIKSolver::BoneTransform &&
				(Chain.Solver != EVoxelRuntimeIKSolver::Limb || !Start || Start == End || !HasLimbChain(Data, *Start, *End))))
			{
				Error = TEXT("IKs need unique goals and valid bones. Limb IK requires at least three bones from start to end: ") + Chain.Goal.ToString();
				return false;
			}
		}
		Names.Reset();
		for (const FVoxelAssetCollision& Shape : Data.Collision)
		{
			const FVector Size = Shape.ExtentCm * Shape.LocalTransform.GetScale3D().GetAbs() * 2.0;
			if (!RegisterAttachment(Shape.Id, Shape.Name, Ids, Names) || Shape.Part.IsValid() || !FindBone(Data, Shape.Bone) ||
				!FAnimationAuthoring::IsFiniteTransform(Shape.LocalTransform) || Size.ContainsNaN() || Size.GetMin() <= 0.0 ||
				Size.GetMax() > TNumericLimits<float>::Max())
			{
				Error = TEXT("Collision boxes need a unique name and identity, a valid bone and finite positive dimensions: ") + Shape.Name.ToString();
				return false;
			}
		}
		Names.Reset();
		for (const FVoxelAssetPose& Pose : Data.Poses)
		{
			if (!RegisterAttachment(Pose.Id, Pose.Name, Ids, Names) || Pose.Tracks.IsEmpty())
			{
				Error = TEXT("Poses need a unique name and identity and at least one bone track: ") + Pose.Name.ToString();
				return false;
			}
			TSet<FGuid> PoseBones;
			for (const FAnimationAuthoringTrack& Track : Pose.Tracks)
			{
				if (!FindBone(Data, Track.Bone) || PoseBones.Contains(Track.Bone) || Track.Keys.Num() != 1 || Track.Keys[0].Frame != 0 ||
					!FAnimationAuthoring::IsFiniteTransform(Track.Keys[0].LocalTransform))
				{
					Error = TEXT("A pose needs one finite frame-zero key for each distinct rig bone: ") + Pose.Name.ToString();
					return false;
				}
				PoseBones.Add(Track.Bone);
			}
		}
		return true;
	}

	void PreserveForReimport(const FCharacterSourceData& Previous, FCharacterSourceData& Data, TArray<FString>& Warnings)
	{
		const auto Preserve = [&Data, &Warnings](const auto& Entries, auto& Destination, const auto& IsCompatible, const auto& GetName)
		{
			for (const auto& Entry : Entries)
			{
				if (IsCompatible(Entry))
				{
					Destination.Add(Entry);
				}
				else
				{
					Warnings.Add(TEXT("The imported skeleton could not retain rig attachment: ") + GetName(Entry).ToString());
				}
			}
		};
		Preserve(Previous.Sockets, Data.Sockets, [&Data](const FVoxelAssetSocket& Entry)
		{
			return !Entry.Part.IsValid() && FindBone(Data, Entry.Bone);
		}, [](const FVoxelAssetSocket& Entry) { return Entry.Name; });
		Preserve(Previous.Collision, Data.Collision, [&Data](const FVoxelAssetCollision& Entry)
		{
			return !Entry.Part.IsValid() && FindBone(Data, Entry.Bone);
		}, [](const FVoxelAssetCollision& Entry) { return Entry.Name; });
		Preserve(Previous.RuntimeIKChains, Data.RuntimeIKChains, [&Data](const FVoxelAssetIKChain& Entry)
		{
			const FCharacterSourceBone* End = FindBone(Data, Entry.EndBone);
			const FCharacterSourceBone* Start = FindBone(Data, Entry.StartBone);
			return End && (Entry.Solver == EVoxelRuntimeIKSolver::BoneTransform ||
				(Start && HasLimbChain(Data, *Start, *End)));
		}, [](const FVoxelAssetIKChain& Entry) { return Entry.Goal; });
		Preserve(Previous.Poses, Data.Poses, [&Data](const FVoxelAssetPose& Entry)
		{
			return !Entry.Tracks.IsEmpty() && !Entry.Tracks.ContainsByPredicate([&Data](const FAnimationAuthoringTrack& Track)
			{
				return !FindBone(Data, Track.Bone);
			});
		}, [](const FVoxelAssetPose& Entry) { return Entry.Name; });
	}

	void ReadMeshSockets(const USkeletalMesh& Mesh, FCharacterSourceData& Data)
	{
		for (const USkeletalMeshSocket* Socket : Mesh.GetActiveSocketList())
		{
			const FCharacterSourceBone* Bone = Socket ? FindBoneByName(Data, Socket->BoneName) : nullptr;
			if (!Bone || Socket->SocketName.IsNone() || Data.Sockets.ContainsByPredicate(
				[Socket](const FVoxelAssetSocket& Entry) { return Entry.Name == Socket->SocketName; })) continue;
			FVoxelAssetSocket& Entry = Data.Sockets.AddDefaulted_GetRef();
			Entry.Id = FGuid::NewGuid();
			Entry.Name = Socket->SocketName;
			Entry.Bone = Bone->Id;
			Entry.LocalTransform = FTransform(Socket->RelativeRotation, Socket->RelativeLocation, Socket->RelativeScale);
		}
	}

	void ReadCollision(const UPhysicsAsset& Physics, FCharacterSourceData& Data)
	{
		for (const USkeletalBodySetup* Body : Physics.SkeletalBodySetups)
		{
			const FCharacterSourceBone* Bone = Body ? FindBoneByName(Data, Body->BoneName) : nullptr;
			if (!Bone) continue;
			for (const FKBoxElem& Box : Body->AggGeom.BoxElems)
			{
				if (Box.X <= 0.f || Box.Y <= 0.f || Box.Z <= 0.f) continue;
				const FName BaseName = Box.GetName().IsNone() ? Body->BoneName : Box.GetName();
				FName Name = BaseName;
				for (int32 Index = 2; Data.Collision.ContainsByPredicate([Name](const FVoxelAssetCollision& Entry) { return Entry.Name == Name; }); ++Index)
				{
					Name = FName(*FString::Printf(TEXT("%s_%d"), *BaseName.ToString(), Index));
				}
				FVoxelAssetCollision& Shape = Data.Collision.AddDefaulted_GetRef();
				Shape.Id = FGuid::NewGuid();
				Shape.Name = Name;
				Shape.Bone = Bone->Id;
				Shape.LocalTransform = FTransform(Box.Rotation, Box.Center);
				Shape.ExtentCm = FVector(Box.X, Box.Y, Box.Z) * 0.5;
			}
		}
	}

	bool ApplyMeshSockets(const FCharacterSourceData& Data, USkeletalMesh& Mesh, FString& Error)
	{
		for (const FVoxelAssetSocket& Entry : Data.Sockets)
		{
			const FCharacterSourceBone* Bone = FindBone(Data, Entry.Bone);
			if (!Bone || Mesh.GetRefSkeleton().FindBoneIndex(Bone->Name) == INDEX_NONE)
			{
				Error = TEXT("Built mesh has no socket bone for ") + Entry.Name.ToString();
				return false;
			}
			auto& Sockets = Mesh.GetMeshOnlySocketList();
			const auto Existing = Sockets.FindByPredicate([&Entry](const USkeletalMeshSocket* Socket)
			{
				return Socket && Socket->SocketName == Entry.Name;
			});
			USkeletalMeshSocket* Socket = Existing ? Existing->Get() : NewObject<USkeletalMeshSocket>(&Mesh, NAME_None, RF_Transactional);
			if (!Existing) Sockets.Add(Socket);
			Socket->SocketName = Entry.Name;
			Socket->BoneName = Bone->Name;
			Socket->RelativeLocation = Entry.LocalTransform.GetLocation();
			Socket->RelativeRotation = Entry.LocalTransform.Rotator();
			Socket->RelativeScale = Entry.LocalTransform.GetScale3D();
		}
		if (!Data.Sockets.IsEmpty()) Mesh.RebuildSocketMap();
		return true;
	}

	bool ApplyCollision(const FCharacterSourceData& Data, USkeletalMesh& Mesh, UPhysicsAsset& Physics, FString& Error)
	{
		TSet<USkeletalBodySetup*> Edited;
		for (const FVoxelAssetCollision& Shape : Data.Collision)
		{
			const FCharacterSourceBone* Bone = FindBone(Data, Shape.Bone);
			if (!Bone)
			{
				Error = TEXT("Built physics asset has no bone for ") + Shape.Name.ToString();
				return false;
			}
			const auto Existing = Physics.SkeletalBodySetups.FindByPredicate([Bone](const USkeletalBodySetup* Body)
			{
				return Body && Body->BoneName == Bone->Name;
			});
			USkeletalBodySetup* Body = Existing ? Existing->Get() : NewObject<USkeletalBodySetup>(&Physics, NAME_None, RF_Transactional);
			if (!Existing)
			{
				Body->BoneName = Bone->Name;
				Body->PhysicsType = PhysType_Kinematic;
				Physics.SkeletalBodySetups.Add(Body);
			}
			if (!Edited.Contains(Body))
			{
				Body->AggGeom.EmptyElements();
				Edited.Add(Body);
			}
			FKBoxElem& Box = Body->AggGeom.BoxElems.AddDefaulted_GetRef();
			Box.SetName(Shape.Name);
			Box.Center = Shape.LocalTransform.GetTranslation();
			Box.Rotation = Shape.LocalTransform.Rotator();
			const FVector Size = Shape.ExtentCm * Shape.LocalTransform.GetScale3D().GetAbs() * 2.0;
			Box.X = Size.X;
			Box.Y = Size.Y;
			Box.Z = Size.Z;
		}

		// Engine-generated capsules can extend far below a flat shoe. In the
		// reference pose that also pulls the skeletal component bounds, and the
		// animation editor's automatically aligned floor, below the mesh.
		// Replace only protruding generated bodies with boxes fitted to their
		// dominant-weight vertices. Explicitly authored collision remains intact.
		const FReferenceSkeleton& Reference = Mesh.GetRefSkeleton();
		const TArray<FTransform>& LocalPose = Reference.GetRefBonePose();
		TArray<FTransform> ComponentPose;
		ComponentPose.SetNum(LocalPose.Num());
		for (int32 Index = 0; Index < LocalPose.Num(); ++Index)
		{
			const int32 Parent = Reference.GetParentIndex(Index);
			ComponentPose[Index] = Parent == INDEX_NONE ? LocalPose[Index] : LocalPose[Index] * ComponentPose[Parent];
		}
		TMap<int32, USkeletalBodySetup*> BodyByBone;
		for (USkeletalBodySetup* Body : Physics.SkeletalBodySetups)
		{
			if (Body)
			{
				const int32 Index = Reference.FindBoneIndex(Body->BoneName);
				if (Index != INDEX_NONE) BodyByBone.Add(Index, Body);
			}
		}
		TArray<int32> OwnerBySourceBone;
		OwnerBySourceBone.Init(INDEX_NONE, Data.Bones.Num());
		for (int32 Index = 0; Index < Data.Bones.Num(); ++Index)
		{
			int32 Bone = Reference.FindBoneIndex(Data.Bones[Index].Name);
			while (Bone != INDEX_NONE && !BodyByBone.Contains(Bone)) Bone = Reference.GetParentIndex(Bone);
			OwnerBySourceBone[Index] = Bone;
		}
		FBox MeshBox(ForceInit);
		TMap<int32, FBox> BodyBoxes;
		for (const FCharacterSourceVertex& Vertex : Data.Vertices)
		{
			const FVector Position(Vertex.Position);
			MeshBox += Position;
			const FCharacterSourceWeight* Dominant = nullptr;
			for (const FCharacterSourceWeight& Weight : Vertex.Weights)
			{
				if (OwnerBySourceBone.IsValidIndex(Weight.Bone) && Weight.Weight > 0.f &&
					(!Dominant || Weight.Weight > Dominant->Weight)) Dominant = &Weight;
			}
			if (Dominant)
			{
				const int32 Owner = OwnerBySourceBone[Dominant->Bone];
				if (Owner != INDEX_NONE) BodyBoxes.FindOrAdd(Owner, FBox(ForceInit)) += Position;
			}
		}
		if (MeshBox.IsValid)
		{
			for (const TPair<int32, USkeletalBodySetup*>& Pair : BodyByBone)
			{
				USkeletalBodySetup* Body = Pair.Value;
				if (Edited.Contains(Body) || !ComponentPose.IsValidIndex(Pair.Key)) continue;
				const FBox Generated = Body->AggGeom.CalcAABB(ComponentPose[Pair.Key]);
				if (!Generated.IsValid || Generated.Min.Z >= MeshBox.Min.Z - 0.5) continue;
				const FBox* Fitted = BodyBoxes.Find(Pair.Key);
				if (!Fitted || !Fitted->IsValid)
				{
					Error = TEXT("Cannot fit generated collision to the character mesh for ") + Body->BoneName.ToString();
					return false;
				}
				const FTransform BoxInComponent(FQuat::Identity, Fitted->GetCenter());
				const FTransform BoxInBone = BoxInComponent.GetRelativeTransform(ComponentPose[Pair.Key]);
				const FVector Size = Fitted->GetSize().ComponentMax(FVector(0.1));
				Body->AggGeom.EmptyElements();
				FKBoxElem& Box = Body->AggGeom.BoxElems.AddDefaulted_GetRef();
				Box.SetTransform(BoxInBone);
				Box.X = Size.X;
				Box.Y = Size.Y;
				Box.Z = Size.Z;
				Edited.Add(Body);
			}
		}
		for (USkeletalBodySetup* Body : Edited)
		{
			Body->InvalidatePhysicsData();
			Body->CreatePhysicsMeshes();
		}
		if (!Edited.IsEmpty())
		{
			Physics.UpdateBodySetupIndexMap();
			Physics.UpdateBoundsBodiesArray();
		}
		return true;
	}

	bool ConfigureRuntimeIK(const FCharacterSourceData& Data, USkeletalMesh& Mesh, UIKRigDefinition& Rig, FString& Error)
	{
		if (!Validate(Data, Error)) return false;
		UIKRigController* Controller = UIKRigController::GetController(&Rig);
		if (!Controller || !Controller->SetSkeletalMesh(&Mesh))
		{
			Error = TEXT("Cannot bind the runtime IK rig to the built character mesh.");
			return false;
		}
		TArray<FVoxelAssetIKChain> Chains = Data.RuntimeIKChains;
		Chains.StableSort([](const FVoxelAssetIKChain& A, const FVoxelAssetIKChain& B)
		{
			return A.Solver == EVoxelRuntimeIKSolver::BoneTransform && B.Solver != EVoxelRuntimeIKSolver::BoneTransform;
		});
		for (const FVoxelAssetIKChain& Chain : Chains)
		{
			const bool bLimb = Chain.Solver == EVoxelRuntimeIKSolver::Limb;
			const FCharacterSourceBone* End = FindBone(Data, Chain.EndBone);
			const int32 Solver = Controller->AddSolver(bLimb ? TEXT("/Script/IKRig.IKRigLimbSolver") : TEXT("/Script/IKRig.IKRigSetTransform"));
			if (Solver == INDEX_NONE || (bLimb && !Controller->SetStartBone(FindBone(Data, Chain.StartBone)->Name, Solver)) ||
				Controller->AddNewGoal(Chain.Goal, End->Name) != Chain.Goal || !Controller->ConnectGoalToSolver(Chain.Goal, Solver))
			{
				Error = TEXT("Cannot configure runtime IK: ") + Chain.Goal.ToString();
				return false;
			}
		}
		return true;
	}

	bool CapturePose(const FCharacterSourceData& Data, const FAnimationAuthoringClip* Clip, double Frame, FVoxelAssetPose& Pose, FString& Error)
	{
		if (Data.Bones.IsEmpty())
		{
			Error = TEXT("A pose needs a character rig.");
			return false;
		}
		TArray<FAnimationAuthoringBone> Bones;
		AssetMeshSourceGeometry::GetAuthoringBones(Data, Bones);
		TArray<FTransform> Local;
		TArray<FTransform> Component;
		if (!FAnimationAuthoring::Evaluate(Bones, Clip, Frame, Local, Component, Error)) return false;
		Pose.Tracks.Reset(Bones.Num());
		for (int32 Index = 0; Index < Bones.Num(); ++Index)
		{
			FAnimationAuthoringTrack& Track = Pose.Tracks.AddDefaulted_GetRef();
			Track.Bone = Bones[Index].Id;
			Track.Keys.AddDefaulted_GetRef().LocalTransform = Local[Index];
		}
		return true;
	}
}
