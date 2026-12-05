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
#include "Voxel/Geometry/VoxelFaceMerger.h"
#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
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

	template<int32 Side, typename Emit>
	bool MergeFineCollisionQuads(const FVoxelSectionCollisionResult& InInput, const TAtomic<bool>& InCancel, Emit&& InEmit)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionMergeFineQuads);
		static_assert(Side <= 32);
		// 每一位表示同向平面上的一个完整体素方格，与渲染材质和分片无关。
		uint32 Planes[6][Side + 1][Side] = {};
		const FIntVector SectionMin = InInput.Stamp.Section * VoxelBlock::Size;
		int32 VisitedIndices = 0;
		for (const FVoxelFineMeshPiece& Piece : InInput.FineGeometry->Pieces)
		{
			const FIntVector Offset = Piece.Key.Min - SectionMin;
			for (const FVoxelRenderBatch& Batch : Piece.Mesh->Batches)
			{
				if (Batch.CollisionMode != EVoxelMeshCollisionMode::Blocking) continue;
				const FIntVector BatchOffset = Piece.GetBatchCellOrigin(Batch) - SectionMin;
				if (BatchOffset.GetMin() < 0 || BatchOffset.GetMax() >= Side) continue;
				const auto& Mesh = Batch.Mesh;
				if (Mesh.Vertices.Num() % 4 != 0 || Mesh.Triangles.Num() % 6 != 0 ||
					Mesh.Vertices.Num() / 4 != Mesh.Triangles.Num() / 6) return false;
				for (int32 Quad = 0; Quad < Mesh.Triangles.Num() / 6; ++Quad)
				{
					if (InCancel.Load()) return false;
					const int32 Base = Quad * 4;
					const int32 Index = Quad * 6;
					const int32* Indices = Mesh.Triangles.GetData() + Index;
					if (Indices[0] != Base || Indices[1] != Base + 2 || Indices[2] != Base + 1 ||
						Indices[3] != Base || Indices[4] != Base + 3 || Indices[5] != Base + 2) return false;
					FIntVector Corners[4];
					for (int32 Corner = 0; Corner < 4; ++Corner)
					{
						const FVector Position = FVector(Mesh.Vertices[Base + Corner]) + FVector(Offset);
						for (int32 Axis = 0; Axis < 3; ++Axis)
						{
							const double Cell = Position[Axis];
							if (!(Cell >= 0.0 && Cell <= Side) || Cell != FMath::FloorToDouble(Cell)) return false;
							Corners[Corner][Axis] = int32(Cell);
						}
					}
					const FIntVector FirstEdge = Corners[1] - Corners[0];
					const FIntVector SecondEdge = Corners[2] - Corners[1];
					const FVector Normal = FVector::CrossProduct(FVector(FirstEdge), FVector(SecondEdge));
					const int32 Axis = Normal.X != 0.0 ? 0 : (Normal.Y != 0.0 ? 1 : 2);
					if (Normal[Axis] == 0.0 || Corners[3] != Corners[0] + SecondEdge) return false;
					const int32 U = (Axis + 1) % 3;
					const int32 V = (Axis + 2) % 3;
					if (FirstEdge[Axis] || SecondEdge[Axis] || (FirstEdge[U] && FirstEdge[V]) ||
						(SecondEdge[U] && SecondEdge[V])) return false;
					const int32 MinU = FMath::Min(Corners[0][U], Corners[2][U]);
					const int32 MaxU = FMath::Max(Corners[0][U], Corners[2][U]);
					const int32 MinV = FMath::Min(Corners[0][V], Corners[2][V]);
					const int32 MaxV = FMath::Max(Corners[0][V], Corners[2][V]);
					const uint32 Run = uint32(((uint64(1) << (MaxU - MinU)) - 1u) << MinU);
					const int32 Face = Axis * 2 + (Normal[Axis] < 0.0 ? 1 : 0);
					for (int32 Row = MinV; Row < MaxV; ++Row)
						Planes[Face][Corners[0][Axis]][Row] |= Run;
					VisitedIndices += 6;
				}
			}
		}
		if (VisitedIndices != InInput.GetIndexCount()) return false;
		for (int32 Face = 0; Face < 6; ++Face)
		{
			const int32 Axis = Face / 2;
			const int32 U = (Axis + 1) % 3;
			const int32 V = (Axis + 2) % 3;
			for (int32 Plane = 0; Plane <= Side; ++Plane)
			{
				auto& Rows = Planes[Face][Plane];
				for (int32 Y = 0; Y < Side; ++Y)
					while (Rows[Y])
					{
						const int32 X = FMath::CountTrailingZeros(Rows[Y]);
						FIntRect Rect;
						if (!FVoxelFaceMerger::Grow({X, Y}, {Side, Side},
							[&Rows](int32 Column, int32 Row) { return (Rows[Row] & (uint32(1) << Column)) != 0; },
							Rect, &InCancel)) return false;
						FVector Corners[4];
						for (int32 Corner = 0; Corner < 4; ++Corner)
						{
							Corners[Corner][Axis] = Plane;
							Corners[Corner][U] = Corner == 1 || Corner == 2 ? Rect.Max.X : Rect.Min.X;
							Corners[Corner][V] = Corner >= 2 ? Rect.Max.Y : Rect.Min.Y;
						}
						if (Face & 1) Swap(Corners[1], Corners[3]);
						if (!InEmit(Corners)) return false;
						const uint32 Run = uint32(((uint64(1) << Rect.Width()) - 1u) << X);
						for (int32 Row = Y; Row < Rect.Max.Y; ++Row) Rows[Row] &= ~Run;
					}
			}
		}
		return true;
	}

	struct FDetachedPhysicsCookTask
	{
		TSharedPtr<FVoxelDetachedPhysicsCook, ESPMode::ThreadSafe> Work;

		bool BuildTriangleMesh() const
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_CollisionCookTriangleMesh);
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
			const auto WeldVertex = [&](const FVector3f& Position)
			{
				if (const int32* Existing = Welded.Find(Position)) return *Existing;
				const int32 Added = Vertices.Add(Position);
				Welded.Add(Position, Added);
				return Added;
			};
			const auto AppendTriangle = [&](const int32 A, const int32 B, const int32 C)
			{
				if (A == B || B == C || C == A ||
					FVector3f::CrossProduct(Vertices[B] - Vertices[A], Vertices[C] - Vertices[A]).SizeSquared() <= UE_SMALL_NUMBER)
					return;
				Triangles.Emplace(A, B, C);
			};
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
					Remap[Index] = WeldVertex(Position);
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
					AppendTriangle(Remap[A], Remap[B], Remap[C]);
				}
				return true;
			};
			const int32 InputTriangleCount = Input->GetIndexCount() / 3;
			const float CellSize = float(Work->BlockSize);
			const auto EmitQuad = [&](const FVector* Corners)
				{
					if (Triangles.Num() >= InputTriangleCount - 2) return false;
					int32 Indices[4];
					for (int32 Corner = 0; Corner < 4; ++Corner)
						Indices[Corner] = WeldVertex(FVector3f(Corners[Corner]) * CellSize);
					AppendTriangle(Indices[0], Indices[1], Indices[2]);
					AppendTriangle(Indices[0], Indices[2], Indices[3]);
					return true;
				};
			const bool bMergedFine = Input->FineGeometry && !Input->FineBlockingGeometry && CellSize >= 1.0f &&
				FMath::IsFinite(CellSize * Input->FineSideCells) &&
				(Input->FineSideCells == VoxelBlock::Size
					? MergeFineCollisionQuads<VoxelBlock::Size>(*Input, Work->bCanceled, EmitQuad)
					: MergeFineCollisionQuads<VoxelCollisionGroup::SideCells>(*Input, Work->bCanceled, EmitQuad)) &&
				!Triangles.IsEmpty();
			if (bMergedFine)
			{
				VisitedTriangles = InputTriangleCount;
#if !UE_BUILD_SHIPPING
				static TAtomic<uint64> MergedSections{0};
				static TAtomic<uint64> SourceTriangles{0};
				static TAtomic<uint64> CookedTriangles{0};
				SourceTriangles += uint64(InputTriangleCount);
				CookedTriangles += uint64(Triangles.Num());
				const uint64 Count = ++MergedSections;
				if (Count == 1 || Count % 128 == 0)
					UE_LOG(LogTemp, Display, TEXT("Voxel coplanar collision: sections=%llu sourceTriangles=%llu cookedTriangles=%llu"),
						Count, SourceTriangles.Load(), CookedTriangles.Load());
#endif
			}
			else if (Input->FineBlockingGeometry)
			{
				const auto& Blocking = *Input->FineBlockingGeometry;
				if (!AppendMesh(Blocking.Vertices, Blocking.Triangles, FVector::ZeroVector, false)) return false;
			}
			else if (Input->FineGeometry)
			{
				if (Work->bCanceled.Load()) return false;
				Welded.Reset();
				Vertices.Reset();
				Triangles.Reset();
				const FIntVector SectionMin = Input->Stamp.Section * VoxelBlock::Size;
				for (const FVoxelFineMeshPiece& Piece : Input->FineGeometry->Pieces)
				{
					for (const FVoxelRenderBatch& Batch : Piece.Mesh->Batches)
					{
						if (Batch.CollisionMode != EVoxelMeshCollisionMode::Blocking) continue;
						const FIntVector BatchOffset = Piece.GetBatchCellOrigin(Batch) - SectionMin;
						if (BatchOffset.GetMin() < 0 || BatchOffset.GetMax() >= Input->FineSideCells) continue;
						if (!AppendMesh(Batch.Mesh.Vertices, Batch.Mesh.Triangles, FVector(Piece.Key.Min - SectionMin), true)) return false;
					}
				}
			}
			else if (!AppendMesh(Input->Vertices, Input->Triangles, FVector::ZeroVector, false)) return false;
			if (VisitedTriangles != InputTriangleCount || Triangles.IsEmpty())
			{
				UE_LOG(LogTemp, Error, TEXT("Voxel collision triangle input invalid: section=%s visited=%d expected=%d valid=%d"),
					*Input->Stamp.Section.ToString(), VisitedTriangles, InputTriangleCount, Triangles.Num());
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
	// Each section is positioned before registration and replaced when rebuilt.
	// Character corrections on this local-only floor use world coordinates.
	SetMobility(EComponentMobility::Static);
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
