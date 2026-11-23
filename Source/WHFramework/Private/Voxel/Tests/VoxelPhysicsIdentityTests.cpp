#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Collision/VoxelCollisionPresenter.h"
#include "Voxel/Collision/VoxelPhysicsRetirement.h"
#include "Voxel/Geometry/VoxelCollisionBuilder.h"
#include "Voxel/Navigation/VoxelNavigationTypes.h"
#include "Voxel/Task/VoxelTerrainResources.h"
#include "Voxel/Tests/VoxelTestUtilities.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelPhysicsFrozenIdentityTest,
	"WHFramework.Voxel.FineRefactor.Physics.FrozenInputIdentity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelPhysicsFrozenIdentityTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelTaskStamp Input;
	Input.OwnerId = FGuid::NewGuid();
	Input.OwnerIncarnation = 11;
	Input.WorldEpoch = 17;
	Input.Token = 23;
	Input.Revision = 29;
	Input.GeometryRevision = 31;
	Input.Section = FIntVector(-5, 7, 9);
	Input.RegistryRevision = 37;
	Input.ShapeRevision = 41;
	FVoxelPhysicsReceipt Receipt;
	Receipt.WorldEpoch = Input.WorldEpoch;
	Receipt.SceneEpoch = FGuid::NewGuid();
	Receipt.PhysicsStep = 43;
	Receipt.Section = Input.Section;
	Receipt.SectionToken = Input.Token;
	Receipt.DataRevision = Input.Revision;
	Receipt.ContentRevision = Input.GeometryRevision;
	Receipt.RegistryRevision = Input.RegistryRevision;
	Receipt.ShapeRevision = Input.ShapeRevision;
	Receipt.BodyGeneration = 47;
	Receipt.SectionIncarnation = Input.OwnerIncarnation;
	Receipt.PresenterOwnerId = Input.OwnerId;
	TestTrue(TEXT("完整冻结输入匹配真实物理回执"), Receipt.MatchesInput(Input, Receipt.SceneEpoch));
	TestFalse(TEXT("旧 Scene 回执不可复用"), Receipt.MatchesInput(Input, FGuid::NewGuid()));
	for (int32 Field = 0; Field < 9; ++Field)
	{
		FVoxelTaskStamp Changed = Input;
		switch (Field)
		{
		case 0: Changed.OwnerId = FGuid::NewGuid(); break;
		case 1: ++Changed.OwnerIncarnation; break;
		case 2: ++Changed.WorldEpoch; break;
		case 3: ++Changed.Token; break;
		case 4: ++Changed.Revision; break;
		case 5: ++Changed.GeometryRevision; break;
		case 6: ++Changed.Section.Z; break;
		case 7: ++Changed.RegistryRevision; break;
		case 8: ++Changed.ShapeRevision; break;
		}
		TestFalse(TEXT("任一身份或内容版本变化都使旧回执不再 Ready"), Receipt.MatchesInput(Changed, Receipt.SceneEpoch));
		TSet<FVoxelTaskKey> Tasks;
		Tasks.Add({EVoxelTaskKind::BuildCollision, Input});
		Tasks.Add({EVoxelTaskKind::BuildCollision, Changed});
		TestEqual(TEXT("调度键保留不同冻结版本，旧任务不会吞掉新任务"), Tasks.Num(), 2);
	}
	Receipt.PhysicsStep = INDEX_NONE;
	TestFalse(TEXT("Worker 完成不能替代 PT 回执"), Receipt.MatchesInput(Input, Receipt.SceneEpoch));
	Receipt.PhysicsStep = 43;
	Receipt.BodyGeneration = 0;
	TestFalse(TEXT("未安装 Body 不提供有效回执"), Receipt.MatchesInput(Input, Receipt.SceneEpoch));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCollisionFrozenBuildTest,
	"WHFramework.Voxel.FineRefactor.Physics.BuildIdentityAndCapacity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCollisionFrozenBuildTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[1].bSolid = true;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Section = FIntVector(-3, 5, 7);
	Snapshot.Stamp.Epoch = 17;
	Snapshot.Stamp.Token = 19;
	Snapshot.Revision = 23;
	Snapshot.Blocks.Init(FVoxelBlockState{1, 0}.Pack(), VoxelBlock::Volume);
	FVoxelSectionCollisionResult Result;
	Result.Stamp.OwnerId = FGuid::NewGuid();
	Result.Stamp.OwnerIncarnation = 29;
	Result.Stamp.GeometryRevision = 31;
	const FGuid Owner = Result.Stamp.OwnerId;
	const auto Resources = MakeShared<FVoxelTerrainResources, ESPMode::ThreadSafe>();
	Resources->Configure({});
	const uint64 Bytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionCollisionResult>() +
		VoxelBoundedAllocation::ArrayBytes<FVector3f>(24) + VoxelBoundedAllocation::ArrayBytes<int32>(36);
	if (!Resources->Acquire(FVoxelGenerationConsumerKey::Section(17, Owner, 29, Snapshot.Section, 1),
		EVoxelTerrainResourcePool::Staged, Bytes, Result.ResourceLease)) return false;
	if (!TestTrue(TEXT("生产 Builder 在已授予容量内生成整个实心 Section"),
		FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, Result))) return false;
	TestEqual(TEXT("完整 Section 的六个外露面合并成十二个三角形"), Result.Triangles.Num(), 36);
	TestTrue(TEXT("碰撞表面覆盖整个 Section"), Result.LocalBounds == FBox(FVector::ZeroVector, FVector(16)));
	TestTrue(TEXT("建造期间保留所有者"), Result.Stamp.OwnerId == Owner);
	TestEqual(TEXT("资源实例不被构建 Token 覆盖"), Result.Stamp.OwnerIncarnation, uint64(29));
	TestEqual(TEXT("保留冻结内容版本"), Result.Stamp.GeometryRevision, uint64(31));
	TestEqual(TEXT("记录实际 Registry 输入"), Result.Stamp.RegistryRevision, Registry.Hash);
	TestEqual(TEXT("记录实际 Shape 输入"), Result.Stamp.ShapeRevision, Shapes.GetContentHash());
	TestTrue(TEXT("真实输出容量未超过原授予"), Result.Bytes() <= Result.ResourceLease->Bytes());
	TestEqual(TEXT("成功后租约按实际数组容量结算"), Result.ResourceLease->Bytes(), Result.Bytes());
	const FVoxelTaskStamp Installed = Result.Stamp;
	++Registry.Hash;
	TestFalse(TEXT("重建峰值不足时在分配前等待"), FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, Result));
	TestTrue(TEXT("等待保留旧输出完整身份"), Result.Stamp == Installed);
	TestEqual(TEXT("等待保留旧碰撞三角形"), Result.Triangles.Num(), 36);
	if (!Result.ResourceLease->Resize(Bytes + Result.Vertices.GetAllocatedSize() + Result.Triangles.GetAllocatedSize())) return false;
	TAtomic<bool> Canceled{true};
	TestFalse(TEXT("取消不发布候选或新版 Registry 身份"), FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, Result, &Canceled));
	TestTrue(TEXT("取消保留旧身份"), Result.Stamp == Installed);
	TestTrue(TEXT("容量释放后允许同一输出重建"), FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, Result));
	TestEqual(TEXT("成功只发布实际新 Registry 版本"), Result.Stamp.RegistryRevision, Registry.Hash);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCustomCollisionTest,
	"WHFramework.Voxel.FineRefactor.Physics.CustomModel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCustomCollisionTest::RunTest(const FString& InParameters)
{
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	FVoxelRuntimeDefinition& Definition = Registry.Definitions[1];
	Definition.Shape = EVoxelShapeKind::Custom;
	Definition.bSolid = true;
	Definition.ModelOffsetCm = FVector(0, 0, 10);
	FVoxelBakedModelSection& Section = Definition.BakedModel.AddDefaulted_GetRef();
	Section.PositionsCm = {FVector(0, 0, 0), FVector(20, 0, 0), FVector(0, 20, 0)};
	Section.Indices = {0, 1, 2};
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Blocks.Init(0, VoxelBlock::Volume);
	Snapshot.Blocks[VoxelCoord::Linear(FIntVector(2, 3, 4))] = FVoxelBlockState(1, 0).Pack();
	FVoxelSectionCollisionResult Result;
	if (!TestTrue(TEXT("Custom collision builds"), FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, Result, nullptr, 100.0))) return false;
	TestEqual(TEXT("The authored triangle contributes collision"), Result.Triangles.Num(), 3);
	if (Result.Triangles.Num() == 3)
		TestTrue(TEXT("Independent collision uses the same winding as shared fine geometry"),
			Result.Triangles[0] == 0 && Result.Triangles[1] == 2 && Result.Triangles[2] == 1);
	if (Result.Vertices.Num() == 3)
		TestTrue(TEXT("Collision retains the model anchor and offset"), FVector(Result.Vertices[0]).Equals(FVector(2.5, 3.5, 4.1), 1.e-5));
	Definition.bSolid = false;
	FVoxelSectionCollisionResult NonBlocking;
	TestTrue(TEXT("Nonblocking custom models do not create blocking triangles"),
		FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, NonBlocking, nullptr, 100.0) && NonBlocking.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCollisionExactCapacityTest,
	"WHFramework.Voxel.FineRefactor.Physics.ExactCollisionCapacity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCollisionFloatPartitionTest,
	"WHFramework.Voxel.FineRefactor.Physics.FloatPartition",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCollisionFloatPartitionTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	auto& Definition = Registry.Definitions[1];
	Definition.bSolid = true;
	Definition.Shape = EVoxelShapeKind::Pane;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Blocks.Init(FVoxelBlockState{}.Pack(), VoxelBlock::Volume);
	Snapshot.Blocks[0] = FVoxelBlockState{1, VoxelState::WithConnections(0, 15)}.Pack();
	FVoxelSectionCollisionResult Result;
	if (!TestTrue(TEXT("相邻碰撞盒可以构建表面"), FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, Result))) return false;
	TestTrue(TEXT("保留可表示的碰撞表面"), !Result.Triangles.IsEmpty());
	for (int32 Index = 0; Index < Result.Triangles.Num(); Index += 3)
	{
		const FVector3f A = Result.Vertices[Result.Triangles[Index]];
		const FVector3f B = Result.Vertices[Result.Triangles[Index + 1]];
		const FVector3f C = Result.Vertices[Result.Triangles[Index + 2]];
		if (!TestTrue(TEXT("每个输出三角形在单精度下有面积"), FVector3f::CrossProduct(B - A, C - A).SizeSquared() > 0.0f)) return false;
	}
	return true;
}

bool FVoxelCollisionExactCapacityTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[1].bSolid = true;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Stamp.Epoch = 17;
	Snapshot.Stamp.Token = 19;
	Snapshot.Revision = 23;
	Snapshot.Blocks.Init(FVoxelBlockState{}.Pack(), VoxelBlock::Volume);
	const auto Consumer = FVoxelGenerationConsumerKey::Section(17, FGuid::NewGuid(), 1, {}, 1);
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FString Error;
	if (!FVoxelTerrainResources::Create({}, Consumer, Resources, Error)) return false;
	for (int32 Scenario = 0; Scenario < 4; ++Scenario)
	{
		Registry.Definitions[1].Shape = Scenario == 3 ? EVoxelShapeKind::Stair : EVoxelShapeKind::FullCube;
		for (int32 Index = 0; Index < VoxelBlock::Volume; ++Index)
		{
			const FIntVector Cell = VoxelCoord::Unlinear(uint16(Index));
			const bool bSolid = Scenario == 1 || (Scenario == 2 && ((Cell.X + Cell.Y + Cell.Z) & 1) == 0) ||
				(Scenario == 3 && Index == 0);
			Snapshot.Blocks[Index] = bSolid ? FVoxelBlockState{1, 0}.Pack() : FVoxelBlockState{}.Pack();
		}
		const int32 ExpectedQuads = Scenario == 0 ? 0 : Scenario == 1 ? 6 : Scenario == 2 ? 6 * VoxelBlock::Volume / 2 :
			Shapes.Get(EVoxelShapeKind::Stair, 0).Quads.Num();
		FVoxelSectionCollisionResult Result;
		const uint64 GrantedBytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelSectionCollisionResult>() +
			VoxelBoundedAllocation::ArrayBytes<FVector3f>(ExpectedQuads * 4) +
			VoxelBoundedAllocation::ArrayBytes<int32>(ExpectedQuads * 6);
		if (!Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Staged, GrantedBytes, Result.ResourceLease)) return false;
		const uint64 Serial = Result.ResourceLease->Serial();
		if (!TestTrue(TEXT("空、实心、棋盘与非立方 Shape 只用真实 Count 的输出额度"),
			FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, Result))) return false;
		TestEqual(TEXT("完整碰撞面数量保持"), Result.Triangles.Num(), ExpectedQuads * 6);
		TestTrue(TEXT("数组真实容量未超过 Count 上界"), uint64(Result.Vertices.GetAllocatedSize()) <=
			VoxelBoundedAllocation::ArrayBytes<FVector3f>(ExpectedQuads * 4) && uint64(Result.Triangles.GetAllocatedSize()) <=
			VoxelBoundedAllocation::ArrayBytes<int32>(ExpectedQuads * 6));
		TestEqual(TEXT("结算保持原租约身份"), Result.ResourceLease->Serial(), Serial);
		TestEqual(TEXT("结算保持 Staged 生命周期"), Result.ResourceLease->GetPool(), EVoxelTerrainResourcePool::Staged);
		TestEqual(TEXT("Staged 只保留真实数组容量"), Result.ResourceLease->Bytes(), Result.Bytes());
		if (Scenario == 3)
		{
			const auto& Expected = Shapes.Get(EVoxelShapeKind::Stair, 0).Quads;
			for (int32 Index = 0; Index < Expected.Num(); ++Index)
				for (int32 Vertex = 0; Vertex < 4; ++Vertex)
					TestTrue(TEXT("楼梯碰撞面复用原始形状顶点"), Result.Vertices[Index * 4 + Vertex] == FVector3f(Expected[Index].Vertices[Vertex]));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelCollisionRetainedCapacityTest,
	"WHFramework.Voxel.FineRefactor.Physics.RetainedCollisionCapacity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelCollisionRetainedCapacityTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelRegistrySnapshot Registry = *VoxelTest::MakeRegistry();
	Registry.Definitions[1].bSolid = true;
	FVoxelShapeRegistry Shapes;
	Shapes.BuildDefaults();
	FVoxelSectionSnapshot Snapshot;
	Snapshot.Stamp.Epoch = 17;
	Snapshot.Stamp.Token = 19;
	Snapshot.Revision = 23;
	Snapshot.Blocks.Init(FVoxelBlockState{1, 0}.Pack(), VoxelBlock::Volume);
	FVoxelTerrainResourceLimits Limits;
	Limits.StagedBytes = 32 * 1024 * 1024;
	const auto Control = FVoxelGenerationConsumerKey::Section(17, FGuid::NewGuid(), 1, {}, 1);
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> Resources;
	FString Error;
	if (!FVoxelTerrainResources::Create(Limits, Control, Resources, Error)) return false;
	TArray<TSharedPtr<FVoxelSectionCollisionResult, ESPMode::ThreadSafe>> Retained;
	Retained.Reserve(256);
	uint64 RetainedBytes = 0;
	for (int32 Index = 0; Index < 256; ++Index)
	{
		const auto Consumer = FVoxelGenerationConsumerKey::Section(17, Control.OwnerId, 1, FIntVector(Index, 0, 0), Index + 2);
		TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> OutputLease;
		const uint64 CompletionBytes = FVoxelCollisionBuilder::MaximumOutputBytes();
		if (!TestTrue(TEXT("保留已有完成结果时仍能接纳下一任务的原始完成上界"),
			Resources->Acquire(Consumer, EVoxelTerrainResourcePool::Staged, CompletionBytes, OutputLease))) return false;
		const uint64 Serial = OutputLease->Serial();
		auto Result = VoxelBoundedAllocation::MakeWorkerShared<FVoxelSectionCollisionResult>(OutputLease);
		Result->ResourceLease = OutputLease;
		Snapshot.Section = Consumer.Min;
		if (!FVoxelCollisionBuilder::Build(Snapshot, Registry, Shapes, *Result)) return false;
		TestEqual(TEXT("结算不替换原完成租约"), OutputLease->Serial(), Serial);
		RetainedBytes += Result->Bytes();
		Retained.Add(MoveTemp(Result));
	}
	TestEqual(TEXT("所有未提交 CPU 结果仍在 Staged 如实计费"),
		Resources->Snapshot().Used[int32(EVoxelTerrainResourcePool::Staged)], RetainedBytes);
	TestEqual(TEXT("未借 Resident 容量完成测试"), Resources->Snapshot().Used[int32(EVoxelTerrainResourcePool::Resident)], uint64(0));
	TestTrue(TEXT("256 个实心 Section 只保留实际合并后的三角面数组"), RetainedBytes < Limits.StagedBytes / 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelNativeRetirementFenceTest,
	"WHFramework.Voxel.FineRefactor.Physics.NativeDestructionBarrier",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNativeRetirementFenceTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelNativeRetirementFence Fence;
	TestFalse(TEXT("场景移除或时间流逝本身不证明原生代理销毁"), Fence.IsPastDestruction(100));
	TestTrue(TEXT("第一次原生销毁事件记录 Callback 执行序号"), Fence.ObserveDestruction(100));
	TestFalse(TEXT("销毁事件内部尚未跨过 native delete，不准退休"), Fence.IsPastDestruction(100));
	TestFalse(TEXT("较早执行序号不能形成后续销毁证明"), Fence.IsPastDestruction(99));
	TestFalse(TEXT("重复事件不重新排队或修改原屏障"), Fence.ObserveDestruction(101));
	TestTrue(TEXT("同一 Callback 后续执行已跨过 native delete"), Fence.IsPastDestruction(101));
	FVoxelNativeRetirementFence Wrap;
	Wrap.ObserveDestruction(MAX_uint64);
	TestTrue(TEXT("无符号执行序号回绕仍能识别后续屏障"), Wrap.IsPastDestruction(0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVoxelNavigationPhysicsIdentityTest,
	"WHFramework.Voxel.FineRefactor.Physics.NavigationBodyIdentity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVoxelNavigationPhysicsIdentityTest::RunTest(const FString& InParameters)
{
	(void)InParameters;
	FVoxelPhysicsReceipt Receipt;
	Receipt.WorldEpoch = 7;
	Receipt.SceneEpoch = FGuid::NewGuid();
	Receipt.PresenterOwnerId = FGuid::NewGuid();
	Receipt.PhysicsStep = 11;
	Receipt.Section = FIntVector(-3, 5, 9);
	Receipt.SectionIncarnation = 13;
	Receipt.SectionToken = 17;
	Receipt.DataRevision = 19;
	Receipt.ContentRevision = 23;
	Receipt.RegistryRevision = 29;
	Receipt.ShapeRevision = 31;
	Receipt.BodyGeneration = 37;
	FVoxelNavigationInputVersion Version;
	Version.WorldEpoch = Receipt.WorldEpoch;
	Version.Section = Receipt.Section;
	Version.SectionIncarnation = Receipt.SectionIncarnation;
	Version.SectionToken = Receipt.SectionToken;
	Version.SectionRevision = Receipt.DataRevision;
	Version.LocalGeometryRevision = Receipt.ContentRevision;
	Version.RegistryRevision = Receipt.RegistryRevision;
	Version.ShapeRevision = Receipt.ShapeRevision;
	Version.PhysicsSceneEpoch = Receipt.SceneEpoch;
	Version.PhysicsOwnerId = Receipt.PresenterOwnerId;
	Version.CollisionBodyGeneration = Receipt.BodyGeneration;
	Version.AboveIncarnation = 41;
	Version.AboveToken = 43;
	Version.AboveRevision = 47;
	Version.AboveGeometryRevision = 53;
	Version.CellSize = 25.0;
	Version.Clearance = 180.0;
	TestTrue(TEXT("Nav 输入必须来自当前已提交 Body"), Version.MatchesPhysicsReceipt(Receipt));
	for (int32 Field = 0; Field < 11; ++Field)
	{
		auto Changed = Receipt;
		switch (Field)
		{
		case 0: ++Changed.WorldEpoch; break;
		case 1: Changed.SceneEpoch = FGuid::NewGuid(); break;
		case 2: Changed.PresenterOwnerId = FGuid::NewGuid(); break;
		case 3: ++Changed.Section.Z; break;
		case 4: ++Changed.SectionIncarnation; break;
		case 5: ++Changed.SectionToken; break;
		case 6: ++Changed.DataRevision; break;
		case 7: ++Changed.ContentRevision; break;
		case 8: ++Changed.RegistryRevision; break;
		case 9: ++Changed.ShapeRevision; break;
		case 10: ++Changed.BodyGeneration; break;
		}
		TestFalse(TEXT("同数据重新安装、局部变化或旧世界 Body 均不能沿用旧 Nav 版本"),
			Version.MatchesPhysicsReceipt(Changed));
	}
	Receipt.PhysicsStep = INDEX_NONE;
	TestFalse(TEXT("准备完成但没有PT提交证明不能接纳 Nav"), Version.MatchesPhysicsReceipt(Receipt));
	for (int32 Field = 0; Field < 4; ++Field)
	{
		auto Changed = Version;
		switch (Field)
		{
		case 0: ++Changed.AboveIncarnation; break;
		case 1: ++Changed.AboveToken; break;
		case 2: ++Changed.AboveRevision; break;
		case 3: ++Changed.AboveGeometryRevision; break;
		}
		TestFalse(TEXT("上层净空输入的稳定身份或内容变化独立使旧 Nav 结果失效"), Changed == Version);
	}
	return true;
}
#endif
