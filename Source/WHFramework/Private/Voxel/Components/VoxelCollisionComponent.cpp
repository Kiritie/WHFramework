#include "Voxel/Components/VoxelCollisionComponent.h"

#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/BoxElem.h"
#include "Engine/World.h"
#include "PhysicalMaterials/PhysicalMaterial.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/PhysicsInterfaceCore.h"
#include "Physics/PhysicsInterfaceTypes.h"
#include "Chaos/TriangleMeshImplicitObject.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/Package.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "Voxel/Task/VoxelTerrainResources.h"
#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Voxel/Collision/VoxelPhysicsRetirement.h"
#include "Voxel/Geometry/VoxelCollisionBuilder.h"
#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "PBDRigidsSolver.h"

struct FVoxelDetachedPhysicsCook : FVoxelPhysicsRetirementPayload
{
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ReclaimTaskLease;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> PhysicalLease;
	TStrongObjectPtr<UBodySetup> Setup;
	TStrongObjectPtr<UPhysicalMaterial> Material;
	// Proxy 的 UserData 地址活到原生退休；移除时解绑 BodyInstance，不保留旧 World。
	FPhysicsUserData ActorUserData;
	FVoxelGenerationConsumerKey Consumer;
	FBodyCollisionData CollisionData;
	FTransform Transform;
	FPhysicsActorHandle Actor = nullptr;
	TSharedPtr<const FVoxelSectionCollisionResult, ESPMode::ThreadSafe> TriangleInput;
	TArray<Chaos::FTriangleMeshImplicitObjectPtr> TriangleMeshes;
	double BlockSize = 0.0;
	bool bTriangleMode = false;
	TAtomic<bool> bCanceled{false};
	TAtomic<bool> bComplete{false};
	TAtomic<bool> bApplied{false};
	TAtomic<bool> bFailed{false};
	TAtomic<bool> bPhysicsCommitted{false};
	TSharedPtr<FVoxelTerrainWorkReceipt, ESPMode::ThreadSafe> WorkReceipt;
	TAtomic<bool> bReleaseInputs{false};

	~FVoxelDetachedPhysicsCook()
	{
		// 未安装的 Actor 没有 Scene 读者；最后一个强引用只由 Worker 清理任务释放。
		if (Actor) FPhysicsInterface::ReleaseActor(Actor, nullptr);
		if (bReleaseInputs.Load() && Setup)
		{
			Setup->AggGeom.BoxElems.Empty();
			Setup->TriMeshGeometries.Empty();
		}
	}
};

namespace
{
	struct FDetachedPhysicsDeleteTask
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> TaskLease;
		FVoxelDetachedPhysicsCook* Work = nullptr;
		void operator()() const { delete Work; }
	};

	struct FDetachedPhysicsDeleter
	{
		void operator()(FVoxelDetachedPhysicsCook* Work) const
		{
			// Scheduler 的 Apply 也可能持有最后一个引用；回收线程不能由引用释放顺序决定。
			if (IsInGameThread() || IsInRenderingThread())
				UE::Tasks::Launch(UE_SOURCE_LOCATION, FDetachedPhysicsDeleteTask{Work->MetadataLease, Work});
			else delete Work;
		}
	};

	uint64 DetachedPhysicsMetadataBytes()
	{
		using FController = SharedPointerInternals::TReferenceControllerWithDeleter<FVoxelDetachedPhysicsCook,
			FDetachedPhysicsDeleter, ESPMode::ThreadSafe>;
		return FMemory::QuantizeSize(sizeof(FVoxelDetachedPhysicsCook), alignof(FVoxelDetachedPhysicsCook)) +
			FMemory::QuantizeSize(sizeof(FController), alignof(FController)) +
			VoxelBoundedAllocation::TaskBytes<FDetachedPhysicsDeleteTask>();
	}

	struct FDetachedPhysicsCookTask
	{
		TSharedPtr<FVoxelDetachedPhysicsCook, ESPMode::ThreadSafe> Work;

		bool BuildTriangleMesh() const
		{
			const auto& Input = Work->TriangleInput;
			if (!Input || Input->GetVertexCount() <= 0 || Input->GetIndexCount() <= 0 || Input->GetIndexCount() % 3 != 0 ||
				!FMath::IsFinite(Work->BlockSize) || Work->BlockSize <= 0.0) return false;
			TMap<FVector3f, int32> Welded;
			TArray<FVector3f> Vertices;
			TArray<int32> Remap;
			TArray<Chaos::TVector<int32, 3>> Triangles;
			int32 VisitedTriangles = 0;
			Welded.Reserve(Input->GetVertexCount());
			Vertices.Reserve(Input->GetVertexCount());
			Triangles.Reserve(Input->GetIndexCount() / 3);
			const auto AppendMesh = [&](const auto& InVertices, const TArray<int32>& InIndices,
				const FVector& InOffset, const bool bReverseWinding)
			{
				Remap.SetNumUninitialized(InVertices.Num(), EAllowShrinking::No);
				for (int32 Index = 0; Index < InVertices.Num(); ++Index)
				{
					if ((Index & 4095) == 0 && Work->bCanceled.Load()) return false;
					const FVector3f Position = (FVector3f(InVertices[Index]) + FVector3f(InOffset)) * float(Work->BlockSize);
					if (Position.ContainsNaN())
					{
						UE_LOG(LogTemp, Error, TEXT("Voxel collision mesh has invalid vertex: section=%s vertex=%d"), *Input->Stamp.Section.ToString(), Index);
						return false;
					}
					if (const int32* Existing = Welded.Find(Position)) Remap[Index] = *Existing;
					else
					{
						const int32 Added = Vertices.Add(Position);
						Welded.Add(Position, Added);
						Remap[Index] = Added;
					}
				}
				for (int32 Index = 0; Index < InIndices.Num(); Index += 3)
				{
					if ((Index & 4095) == 0 && Work->bCanceled.Load()) return false;
					++VisitedTriangles;
					const int32 A = InIndices[Index];
					const int32 B = InIndices[Index + (bReverseWinding ? 2 : 1)];
					const int32 C = InIndices[Index + (bReverseWinding ? 1 : 2)];
					if (!Remap.IsValidIndex(A) || !Remap.IsValidIndex(B) || !Remap.IsValidIndex(C))
					{
						UE_LOG(LogTemp, Error, TEXT("Voxel collision mesh has invalid triangle indices: section=%s triangle=%d indices=(%d,%d,%d) vertices=%d"),
							*Input->Stamp.Section.ToString(), Index / 3, A, B, C, Remap.Num());
						return false;
					}
					const int32 WA = Remap[A], WB = Remap[B], WC = Remap[C];
					if (WA == WB || WB == WC || WC == WA ||
						FVector3f::CrossProduct(Vertices[WB] - Vertices[WA], Vertices[WC] - Vertices[WA]).SizeSquared() <= UE_SMALL_NUMBER)
					{
						// 换算到物理精度后折叠或低于既有面积门槛的切片不生成碰撞面。
						continue;
					}
					Triangles.Emplace(WA, WB, WC);
				}
				return true;
			};
			if (Input->FineGeometry)
			{
				const FIntVector SectionMin = Input->Stamp.Section * VoxelBlock::Size;
				for (const FVoxelFineMeshPiece& Piece : Input->FineGeometry->Pieces)
				{
					const FIntVector Owner(int32(FVoxelFineSpatial::FloorDivide(Piece.Key.Min.X, VoxelBlock::Size)),
						int32(FVoxelFineSpatial::FloorDivide(Piece.Key.Min.Y, VoxelBlock::Size)),
						int32(FVoxelFineSpatial::FloorDivide(Piece.Key.Min.Z, VoxelBlock::Size)));
					if (Owner != Input->Stamp.Section) continue;
					for (const FVoxelRenderBatch& Batch : Piece.Mesh->Batches)
					{
						if (Batch.CollisionMode == EVoxelMeshCollisionMode::Blocking &&
							!AppendMesh(Batch.Mesh.Vertices, Batch.Mesh.Triangles, FVector(Piece.Key.Min - SectionMin), true)) return false;
					}
				}
			}
			else if (!AppendMesh(Input->Vertices, Input->Triangles, FVector::ZeroVector, false)) return false;
			if (VisitedTriangles != Input->GetIndexCount() / 3 || Triangles.IsEmpty())
			{
				UE_LOG(LogTemp, Error, TEXT("Voxel collision triangle input invalid: section=%s visited=%d expected=%d valid=%d"),
					*Input->Stamp.Section.ToString(), VisitedTriangles, Input->GetIndexCount() / 3, Triangles.Num());
				return false;
			}
			Chaos::FTriangleMeshImplicitObject::ParticlesType Particles;
			Particles.AddParticles(Vertices.Num());
			for (int32 Index = 0; Index < Vertices.Num(); ++Index) Particles.SetX(Index, Vertices[Index]);
			TArray<uint16> MaterialIndices;
			Chaos::FTriangleMeshImplicitObjectPtr Mesh(new Chaos::FTriangleMeshImplicitObject(
				MoveTemp(Particles), MoveTemp(Triangles), MoveTemp(MaterialIndices)));
			Work->TriangleMeshes.Add(MoveTemp(Mesh));
			return true;
		}

		void operator()() const
		{
			if (!Work->bCanceled.Load())
			{
				if (Work->bTriangleMode && !BuildTriangleMesh()) Work->bFailed.Store(true);
				FActorCreationParams ActorParams;
				ActorParams.InitialTM = Work->Transform;
				ActorParams.bStatic = true;
				// Scene 为空：生成期间不能进入查询、模拟或 Broadphase 集合。
				if (!Work->bFailed.Load() && !Work->bCanceled.Load()) FPhysicsInterface::CreateActor(ActorParams, Work->Actor);
				if (Work->Actor)
				{
					FGeometryAddParams Geometry;
					Geometry.bDoubleSided = Work->bTriangleMode;
					Geometry.CollisionData = Work->CollisionData;
					Geometry.CollisionTraceType = Work->bTriangleMode ? CTF_UseComplexAsSimple : CTF_UseSimpleAsComplex;
					Geometry.Scale = FVector::OneVector;
					Geometry.SimpleMaterial = Work->Material.Get();
					UPhysicalMaterial* ComplexMaterial = Work->Material.Get();
					if (Work->bTriangleMode && ComplexMaterial) Geometry.ComplexMaterials = MakeArrayView(&ComplexMaterial, 1);
					Geometry.LocalTransform = FTransform::Identity;
					Geometry.WorldTransform = Work->Transform;
					Geometry.Geometry = &Work->Setup->AggGeom;
					Geometry.TriMeshGeometries = MakeArrayView(Work->TriangleMeshes);
					FPhysicsInterface::AddGeometry(Work->Actor, Geometry);
					Work->bFailed.Store(FPhysicsInterface::GetNumShapes(Work->Actor) == 0);
				}
				else Work->bFailed.Store(true);
			}
			if (Work->bCanceled.Load())
			{
				if (Work->Actor) FPhysicsInterface::ReleaseActor(Work->Actor, nullptr);
				Work->Setup->AggGeom.BoxElems.Empty();
				Work->TriangleMeshes.Empty();
			}
			Work->TriangleInput.Reset();
			Work->bComplete.Store(true);
		}
	};

	struct FDetachedPhysicsReclaimTask
	{
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> TaskLease;
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> PhysicalLease;
		TSharedPtr<FVoxelDetachedPhysicsCook, ESPMode::ThreadSafe> Work;
		TSharedPtr<const FVoxelSectionCollisionResult, ESPMode::ThreadSafe> TriangleInput;
		TArray<FKBoxElem> Boxes;

		void operator()() const
		{
			// 根引用、未安装的 Chaos Actor 和大数组都在 Worker 析构后归还资源容量。
		}
	};
}

UVoxelCollisionComponent::UVoxelCollisionComponent()
{
	SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	SetCollisionObjectType(ECC_WorldStatic);
	SetCollisionResponseToAllChannels(ECR_Block);
	SetGenerateOverlapEvents(false);
	SetCanEverAffectNavigation(false);
	SetMobility(EComponentMobility::Movable);
	SetHiddenInGame(true);
}

bool UVoxelCollisionComponent::ShouldCreatePhysicsState() const
{
	return bInstalled && (bTriangleMode ? ExpectedTriangles > 0 : ExpectedBoxes > 0) && Super::ShouldCreatePhysicsState();
}

void UVoxelCollisionComponent::OnCreatePhysicsState()
{
	if (!Cook)
	{
		Super::OnCreatePhysicsState();
		return;
	}
	// Actor/几何已经在 Worker 完成；不再次调用 UPrimitiveComponent 的 InitBody 全量构建。
	check(bInstalled && BodyInstance.IsValidBodyInstance());
	UActorComponent::OnCreatePhysicsState();
}

void UVoxelCollisionComponent::OnDestroyPhysicsState()
{
	// 原生票据持有 Cook/Setup/材质；组件解绑后，地址稳定的 UserData 不再引用其 BodyInstance。
	if (Cook && bInstalled && NativeTicket)
	{
		Cook->ActorUserData = FPhysicsUserData();
		Cook->bReleaseInputs.Store(true);
		Super::OnDestroyPhysicsState();
		NativeTicket->bRemovalIssued = true;
		Cook.Reset();
		PreparedPhysicalLease.Reset();
		PreparedReclaimLease.Reset();
		bInstalled = false;
		return;
	}
	Super::OnDestroyPhysicsState();
}

UBodySetup* UVoxelCollisionComponent::GetBodySetup()
{
	return Setup;
}

FPrimitiveSceneProxy* UVoxelCollisionComponent::CreateSceneProxy()
{
	return nullptr;
}

FBoxSphereBounds UVoxelCollisionComponent::CalcBounds(const FTransform& InLocalToWorld) const
{
	return FBoxSphereBounds(LocalBounds).TransformBy(InLocalToWorld);
}

uint64 UVoxelCollisionComponent::PreparedReclaimBytes()
{
	return VoxelBoundedAllocation::TaskBytes<FDetachedPhysicsReclaimTask>();
}

bool UVoxelCollisionComponent::BeginPrepare(const int32 InBoxCount, const double InBlockSize,
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InPhysicalLease)
{
	check(IsInGameThread());
	if (IsPhysicsStateCreated() || Cook || PendingCookTask.IsSet() || InBoxCount < 0 || InBoxCount > 16384 ||
		!FMath::IsFinite(InBlockSize) || InBlockSize <= 0.0) return false;
	if (InPhysicalLease)
	{
		auto Reclaim = InPhysicalLease->Split(PreparedReclaimBytes());
		if (!Reclaim) return false;
		PreparedReclaimLease = MoveTemp(Reclaim);
		PreparedPhysicalLease = MoveTemp(InPhysicalLease);
	}
	// 退休几何可晚于组件和 World；组件的 UPROPERTY 与 Cook 分别拥有 Setup。
	Setup = NewObject<UBodySetup>(GetTransientPackage());
	Setup->CollisionTraceFlag = CTF_UseSimpleAsComplex;
	Setup->bNeverNeedsCookedCollisionData = true;
	Setup->AggGeom.BoxElems.Reserve(InBoxCount);
	BlockSize = InBlockSize;
	ExpectedBoxes = InBoxCount;
	ExpectedTriangles = 0;
	bTriangleMode = false;
	PreparedTriangleInput.Reset();
	LocalBounds = FBox(ForceInit);
	bPreparing = true;
	bInstalled = false;
	CookAttemptConsumer = {};
	bCookCapacityBlocked = false;
	bCookAdmissionFailed = false;
	return true;
}

bool UVoxelCollisionComponent::BeginPrepareTriangles(
	TSharedPtr<const FVoxelSectionCollisionResult, ESPMode::ThreadSafe> InTriangles, const double InBlockSize,
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InPhysicalLease)
{
	check(IsInGameThread());
	if (IsPhysicsStateCreated() || Cook || PendingCookTask.IsSet() || !InTriangles ||
		InTriangles->GetVertexCount() <= 0 || InTriangles->GetIndexCount() <= 0 || InTriangles->GetIndexCount() % 3 != 0 ||
		!InTriangles->LocalBounds.IsValid || !FMath::IsFinite(InBlockSize) || InBlockSize <= 0.0) return false;
	if (InPhysicalLease)
	{
		auto Reclaim = InPhysicalLease->Split(PreparedReclaimBytes());
		if (!Reclaim) return false;
		PreparedReclaimLease = MoveTemp(Reclaim);
		PreparedPhysicalLease = MoveTemp(InPhysicalLease);
	}
	Setup = NewObject<UBodySetup>(GetTransientPackage());
	Setup->CollisionTraceFlag = CTF_UseComplexAsSimple;
	Setup->bDoubleSidedGeometry = true;
	BlockSize = InBlockSize;
	ExpectedBoxes = 0;
	ExpectedTriangles = InTriangles->GetIndexCount() / 3;
	LocalBounds = FBox(InTriangles->LocalBounds.Min * BlockSize, InTriangles->LocalBounds.Max * BlockSize);
	PreparedTriangleInput = MoveTemp(InTriangles);
	bTriangleMode = true;
	bPreparing = true;
	bInstalled = false;
	CookAttemptConsumer = {};
	bCookCapacityBlocked = false;
	bCookAdmissionFailed = false;
	return true;
}

bool UVoxelCollisionComponent::AppendPreparedBoxes(TConstArrayView<FBox> InBoxes)
{
	check(IsInGameThread());
	if (!bPreparing || !Setup || InBoxes.Num() > ExpectedBoxes - Setup->AggGeom.BoxElems.Num()) return false;
	for (const FBox& Box : InBoxes)
	{
		if (!Box.IsValid || Box.Min.ContainsNaN() || Box.Max.ContainsNaN() ||
			Box.Min.X >= Box.Max.X || Box.Min.Y >= Box.Max.Y || Box.Min.Z >= Box.Max.Z) return false;
	}
	for (const FBox& Box : InBoxes)
	{
		FKBoxElem Element;
		Element.Center = Box.GetCenter() * BlockSize;
		const FVector Size = Box.GetSize() * BlockSize;
		Element.X = Size.X;
		Element.Y = Size.Y;
		Element.Z = Size.Z;
		Setup->AggGeom.BoxElems.Add(Element);
		LocalBounds += FBox(Box.Min * BlockSize, Box.Max * BlockSize);
	}
	return true;
}

bool UVoxelCollisionComponent::BeginDetachedCook(
	FVoxelTaskScheduler& InScheduler,
	const FVoxelGenerationConsumerKey& InConsumer,
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InPhysicalLease,
	const FVoxelTerrainServicePriority& InPriority, const double InFirstQueuedSeconds,
	TSharedPtr<FVoxelPhysicsRetirement, ESPMode::ThreadSafe> InRetirement)
{
	check(IsInGameThread());
	if (!bPreparing || !Setup || Setup->AggGeom.BoxElems.Num() != ExpectedBoxes ||
		(bTriangleMode && (!PreparedTriangleInput || ExpectedTriangles <= 0))) return false;
	if ((!bTriangleMode && ExpectedBoxes == 0) || bCookAdmissionFailed || (Cook && !PendingCookTask.IsSet())) return true;
	if (!InRetirement) return false;
	const auto InResources = InScheduler.GetTerrainResources();
	if (!CookAttemptConsumer.IsValid())
	{
		CookAttemptConsumer = InConsumer;
		CookAttemptConsumer.OwnerId = CookOwnerId;
	}
	const auto CookConsumer = CookAttemptConsumer;
	if (bCookCapacityBlocked)
	{
		uint64 Current = 0;
		if (!InResources->TryGetReleaseVersionExcludingOwner(CookCapacityConsumer, Current) || Current <= CookCapacityVersion) return false;
		bCookCapacityBlocked = false;
	}
	if (!Cook)
	{
		const uint64 BeforeMetadata = InResources->ReleaseVersionExcludingOwner(CookConsumer);
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> Metadata, Reclaim;
		auto Admission = InResources->TryAcquire(CookConsumer, EVoxelTerrainResourcePool::Input, DetachedPhysicsMetadataBytes(), Metadata);
		if (Admission == EVoxelTerrainResourceAdmission::Granted)
		{
			Admission = InResources->TryAcquire(CookConsumer, EVoxelTerrainResourcePool::Input,
				VoxelBoundedAllocation::TaskBytes<FDetachedPhysicsReclaimTask>(), Reclaim, 0, Metadata->Bytes(), 1);
		}
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			if (Admission == EVoxelTerrainResourceAdmission::CapacityBlocked)
			{
				bCookCapacityBlocked = true;
				CookCapacityConsumer = CookConsumer;
				CookCapacityVersion = BeforeMetadata;
			}
			else
			{
				bCookAdmissionFailed = true;
				return true;
			}
			return false;
		}
		auto* RawWork = new FVoxelDetachedPhysicsCook();
		RawWork->MetadataLease = MoveTemp(Metadata);
		TSharedPtr<FVoxelDetachedPhysicsCook, ESPMode::ThreadSafe> Work(RawWork, FDetachedPhysicsDeleter());
		Work->ReclaimTaskLease = MoveTemp(Reclaim);
		Work->PhysicalLease = MoveTemp(InPhysicalLease);
		Work->Consumer = CookConsumer;
		Work->Setup.Reset(Setup);
		Work->bTriangleMode = bTriangleMode;
		Work->TriangleInput = PreparedTriangleInput;
		Work->BlockSize = BlockSize;
		BodyInstance.OwnerComponent = this;
		BodyInstance.SourceObject = GetOwner();
		BodyInstance.BodySetup = Setup;
		BodyInstance.Scale3D = FVector::OneVector;
		BodyInstance.BuildBodyFilterData(Work->CollisionData.CollisionFilterData);
		FBodyInstance::BuildBodyCollisionFlags(Work->CollisionData.CollisionFlags, ECollisionEnabled::QueryAndPhysics, bTriangleMode);
		Work->Material.Reset(BodyInstance.GetSimplePhysicalMaterial());
		// 材质的懒初始化只在 GT 执行；Worker 只消费冻结的物理材质。
		if (Work->Material) Work->Material->GetPhysicsMaterial();
		Work->Transform = GetComponentTransform();
		PendingCookTask.Emplace();
		auto& Request = PendingCookTask.GetValue();
		Request.Kind = EVoxelTaskKind::BuildCollision;
		Request.Stamp.WorldEpoch = CookConsumer.WorldEpoch;
		Request.Stamp.OwnerId = CookConsumer.OwnerId;
		Request.Stamp.OwnerIncarnation = CookConsumer.OwnerIncarnation;
		Request.Stamp.Section = CookConsumer.Min;
		Request.Stamp.Token = CookConsumer.RequestSerial;
		Request.WorkClass = FVoxelTerrainWorkSelection::IsNear(InPriority.Band) ? EVoxelWorkClass::Critical : EVoxelWorkClass::Interactive;
		Request.ServiceBand = InPriority.Band;
		Request.SourceStableKey = InPriority.SourceStableKey;
		Request.SourcePriority = InPriority.SourcePriority;
		Request.DistanceScore = InPriority.DistanceCells;
		Request.ForwardScore = InPriority.ForwardScore;
		Request.FirstRunnableSeconds = InFirstQueuedSeconds;
		Request.InputBytes = Work->MetadataLease->Bytes() + Work->ReclaimTaskLease->Bytes();
		Request.SetRequiredBindingInput(Request.InputBytes,
			2 + int32(Work->PhysicalLease && Work->PhysicalLease->IsOwnedBy(InResources.Get())));
		// 空结果使用既有接纳哨兵；Slot 与原生执行 backing 由 Scheduler 先授额。
		Request.ReservedBytes = 1;
		Cook = MoveTemp(Work);
		Retirement = MoveTemp(InRetirement);
	}
	const auto Work = Cook;
	auto& Request = PendingCookTask.GetValue();
	auto Execute = [Work](const TAtomic<bool>& InCancel)
	{
		if (InCancel.Load()) Work->bCanceled.Store(true);
		FDetachedPhysicsCookTask{Work}();
		FVoxelTaskResult Result;
		Result.bSuccess = !Work->bFailed.Load() && !Work->bCanceled.Load();
		Result.bCanceled = Work->bCanceled.Load();
		return Result;
	};
	auto ApplyCallback = [Work](FVoxelTaskResult&& Result)
	{
		Work->WorkReceipt = Result.WorkReceipt;
		if (Work->bPhysicsCommitted.Load()) Result.MarkWorkUsed();
		if (Result.bCanceled || !Result.bSuccess)
		{
			if (Result.bCanceled) Work->bCanceled.Store(true);
			else Work->bFailed.Store(true);
			Work->bComplete.Store(true);
		}
		Work->bApplied.Store(true);
	};
	FString BindingError;
	const auto BindingConsumer = InScheduler.GetControlConsumer();
	const uint64 BeforeBinding = InResources->ReleaseVersionExcludingOwner(BindingConsumer);
	if ((!Request.bExecuteBound && !Request.BindExecute(InResources, BindingConsumer, MoveTemp(Execute), BindingError)) ||
		(!Request.bApplyBound && !Request.BindApply(InResources, BindingConsumer, MoveTemp(ApplyCallback), BindingError)))
	{
		if (BindingError.StartsWith(TEXT("CapacityBlocked")))
		{
			bCookCapacityBlocked = true;
			CookCapacityConsumer = BindingConsumer;
			CookCapacityVersion = BeforeBinding;
		}
		else
		{
			PendingCookTask.Reset();
			Work->bFailed.Store(true);
			Work->bComplete.Store(true);
			Work->bApplied.Store(true);
		}
		return false;
	}
	FVoxelTaskRequest AdmissionRequest = MoveTemp(Request);
	PendingCookTask.Reset();
	if (!InScheduler.Enqueue(MoveTemp(AdmissionRequest)))
	{
		if (Cook != Work) return false;
		if (AdmissionRequest.Blocked == EVoxelTaskBlockReason::Oversized || AdmissionRequest.Blocked == EVoxelTaskBlockReason::TerminalFailure)
		{
			PendingCookTask.Reset();
			Work->bFailed.Store(true);
			Work->bComplete.Store(true);
			Work->bApplied.Store(true);
		}
		else
		{
			PendingCookTask.Emplace(MoveTemp(AdmissionRequest));
			if (PendingCookTask->Blocked == EVoxelTaskBlockReason::InputMemory || PendingCookTask->Blocked == EVoxelTaskBlockReason::Memory)
			{
				bCookCapacityBlocked = true;
				CookCapacityConsumer = BindingConsumer;
				CookCapacityVersion = BeforeBinding;
			}
		}
		return false;
	}
	return true;
}

bool UVoxelCollisionComponent::IsDetachedCookRunning() const
{
	return Cook && !PendingCookTask.IsSet() && (!Cook->bComplete.Load() || !Cook->bApplied.Load());
}

bool UVoxelCollisionComponent::IsDetachedCookCanceled() const
{
	return Cook && Cook->bComplete.Load() && Cook->bApplied.Load() && Cook->bCanceled.Load();
}

bool UVoxelCollisionComponent::HasDetachedCookFailed() const
{
	return bCookAdmissionFailed || (Cook && Cook->bComplete.Load() && (Cook->bCanceled.Load() || Cook->bFailed.Load()));
}

bool UVoxelCollisionComponent::PrepareNativeRetirement(
	TSharedPtr<FVoxelTerrainWorkReceipt, ESPMode::ThreadSafe> InInputWorkReceipt)
{
	check(IsInGameThread());
	bNativeCapacityBlocked = false;
	if (!bTriangleMode && ExpectedBoxes == 0) return true;
	if (!Cook || !Cook->bComplete.Load() || !Cook->bApplied.Load() || Cook->bFailed.Load() ||
		Cook->bCanceled.Load() || !Cook->Actor || !Retirement) return false;
	if (!Retirement->PrepareTicket(Cook->Actor, Cook->Consumer, Cook, NativeTicket, bNativeCapacityBlocked)) return false;
	NativeTicket->CookWorkReceipt = Cook->WorkReceipt;
	NativeTicket->InputWorkReceipt = MoveTemp(InInputWorkReceipt);
	return true;
}

TSharedPtr<FVoxelPhysicsRetirementTicket, ESPMode::ThreadSafe> UVoxelCollisionComponent::CaptureNativeTicket() const
{
	check(IsInGameThread());
	return NativeTicket;
}

bool UVoxelCollisionComponent::InstallPreparedPhysics()
{
	check(IsInGameThread());
	if (!bPreparing || !Setup || Setup->AggGeom.BoxElems.Num() != ExpectedBoxes ||
		(bTriangleMode && ExpectedTriangles <= 0)) return false;
	if (!bTriangleMode && ExpectedBoxes == 0) LocalBounds = FBox(FVector::ZeroVector, FVector::ZeroVector);
	if (bTriangleMode || ExpectedBoxes != 0)
	{
		if (!Cook || !Cook->bComplete.Load() || Cook->bFailed.Load() || Cook->bCanceled.Load() || !Cook->Actor ||
			!NativeTicket || !NativeTicket->bRegistered || NativeTicket->bNativeRetired.Load()) return false;
		if (bTriangleMode)
		{
			if (Cook->TriangleMeshes.Num() != 1) return false;
			Setup->TriMeshGeometries = Cook->TriangleMeshes;
			Setup->bCreatedPhysicsMeshes = true;
		}
		FPhysScene* Scene = GetWorld() ? GetWorld()->GetPhysicsScene() : nullptr;
		if (!Scene) return false;
		BodyInstance.SetPhysicsActor(Cook->Actor);
		Cook->Actor = nullptr;
		BodyInstance.PhysicsUserData = FPhysicsUserData(&BodyInstance);
		Cook->ActorUserData = FPhysicsUserData(&BodyInstance);
		FPhysicsInterface::SetActorUserData_AssumesLocked(BodyInstance.GetPhysicsActor(), &Cook->ActorUserData);
		TArray<FPhysicsActorHandle> Actors;
		Actors.Reserve(1);
		Actors.Add(BodyInstance.GetPhysicsActor());
		Scene->AddActorsToScene_AssumesLocked(Actors);
		Scene->AddToComponentMaps(this, BodyInstance.GetPhysicsActor());
		NativeTicket->bInstalled = true;
		bInstalled = true;
		CreatePhysicsState();
	}
	else bInstalled = true;
	bPreparing = false;
	PreparedTriangleInput.Reset();
	UpdateBounds();
	return HasInstalledPhysics();
}

void UVoxelCollisionComponent::ReleasePreparedInputs(
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> InPhysicalLease)
{
	check(IsInGameThread());
	if (bInstalled) return;
	if (PendingCookTask.IsSet())
	{
		PendingCookTask.Reset();
		if (Cook) Cook->bComplete.Store(true);
	}
	bCookCapacityBlocked = false;
	if (!Cook)
	{
		// 已安装票据仍持有 Setup；其数组只能在真实 Native 退休后的 Payload 析构中释放。
		if (NativeTicket && NativeTicket->bInstalled) return;
		if (Setup && PreparedReclaimLease)
		{
			FDetachedPhysicsReclaimTask Reclaim;
			Reclaim.TaskLease = MoveTemp(PreparedReclaimLease);
			Reclaim.PhysicalLease = MoveTemp(PreparedPhysicalLease);
			Reclaim.Boxes = MoveTemp(Setup->AggGeom.BoxElems);
			Reclaim.TriangleInput = MoveTemp(PreparedTriangleInput);
			UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(Reclaim));
		}
		return;
	}
	if (Retirement) Retirement->CancelDetached(NativeTicket);
	Cook->bReleaseInputs.Store(true);
	FDetachedPhysicsReclaimTask Reclaim;
	Reclaim.TaskLease = MoveTemp(Cook->ReclaimTaskLease);
	Reclaim.PhysicalLease = MoveTemp(InPhysicalLease);
	Reclaim.TriangleInput = MoveTemp(PreparedTriangleInput);
	if (!Cook->bComplete.Load()) Cook->bCanceled.Store(true);
	else if (Setup) Reclaim.Boxes = MoveTemp(Setup->AggGeom.BoxElems);
	Reclaim.Work = MoveTemp(Cook);
	NativeTicket.Reset();
	UE::Tasks::Launch(UE_SOURCE_LOCATION, MoveTemp(Reclaim));
	PreparedPhysicalLease.Reset();
	PreparedReclaimLease.Reset();
}

void UVoxelCollisionComponent::OnComponentDestroyed(const bool bDestroyingHierarchy)
{
	Super::OnComponentDestroyed(bDestroyingHierarchy);
	bInstalled = false;
	if (Cook) Cook->bCanceled.Store(true);
	ReleasePreparedInputs(nullptr);
	NativeTicket.Reset();
	Retirement.Reset();
}

bool UVoxelCollisionComponent::HasInstalledPhysics() const
{
	return bInstalled && !bPreparing && Setup && ((!bTriangleMode && ExpectedBoxes == 0) ||
		(IsPhysicsStateCreated() && BodyInstance.IsValidBodyInstance()));
}

void UVoxelCollisionComponent::MarkPhysicsCommitted()
{
	check(IsInGameThread());
	if (!Cook || !HasInstalledPhysics() || (NativeTicket && !NativeTicket->bPhysicsCommitted.Load())) return;
	Cook->bPhysicsCommitted.Store(true);
	if (Cook->WorkReceipt) Cook->WorkReceipt->Resolve(true);
}

bool UVoxelCollisionComponent::Apply(const TArray<FBox>& InBoxes, const double InBlockSize)
{
	if (!BeginPrepare(InBoxes.Num(), InBlockSize) || !AppendPreparedBoxes(InBoxes)) return false;
	if (ExpectedBoxes == 0) LocalBounds = FBox(FVector::ZeroVector, FVector::ZeroVector);
	bInstalled = true;
	bPreparing = false;
	RecreatePhysicsState();
	UpdateBounds();
	return HasInstalledPhysics();
}
