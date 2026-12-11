#pragma once

#include "Voxel/VoxelSaveSuspension.h"
#include "Common/LifecycleTypes.h"
#include "Ability/Inventory/InventoryItemTypes.h"
#include "Ability/Inventory/InventoryCommandTypes.h"
#include "Main/MainModuleAccess.h"
#include "Voxel/Navigation/VoxelNavigationPresenter.h"

#include "CoreMinimal.h"
#include "Ability/Inventory/InventoryDomain.h"
#include "Main/Base/ModuleBase.h"
#include "Voxel/Interaction/VoxelRaycast.h"
#include "Voxel/Interaction/VoxelEditTypes.h"
#include "Voxel/Map/VoxelMapTileCache.h"
#include "Voxel/Generation/VoxelWorldManifest.h"
#include "Voxel/Collision/VoxelCollisionPresenter.h"
#include "Voxel/Rendering/VoxelViewManager.h"
#include "Voxel/Runtime/VoxelRegistry.h"
#include "Voxel/Runtime/VoxelWorldRuntime.h"
#include "Voxel/Save/VoxelWorldSaveAdapter.h"
#include "Voxel/Save/VoxelSceneSaveCapture.h"
#include "Voxel/Streaming/VoxelEmergeManager.h"
#include "Voxel/Streaming/VoxelInterest.h"
#include "Voxel/Streaming/VoxelResidencyManager.h"
#include "Voxel/Streaming/VoxelStreamingSource.h"
#include "Voxel/Streaming/VoxelSimulationResidency.h"
#include "Voxel/Task/VoxelTaskScheduler.h"
#include "Voxel/Rendering/VoxelTerrainFrameContext.h"
#include "Voxel/VoxelModuleTypes.h"
#include "Voxel/VoxelWorldReadiness.h"
#include "Voxel/VoxelWorldReadinessRuntime.h"
#include "VoxelModule.generated.h"

class APlayerController;
struct FAbilityItem;
class FSaveGameStorage;
struct FVoxelFineOverlayCapture;
struct FVoxelOverlaySectionPage;
struct FVoxelFineOverlayReadResult;
struct FVoxelFineOverlayVersionProof;
struct FVoxelOverlayCommitNotification;
class FVoxelCollisionPresenter;
class FVoxelPhysicsRetirement;
class FVoxelNavigationPresenter;
class FVoxelEmergeManager;
class FVoxelGenerationPipeline;
class FVoxelGenerationPlanCache;
class IVoxelGenerationOverlay;
class FVoxelInterestRuntime;
struct FVoxelInterestSourceCapture;
class FVoxelMapTileCache;
class FVoxelOverlayReplica;
class UVoxelModuleNetworkComponent;
class FVoxelResidencyManager;
class FVoxelShapeRegistry;
class FVoxelTaskScheduler;
struct FVoxelRepresentationReply;
struct FVoxelRepresentationInvalidate;
struct FVoxelRepresentationWireKey;
enum class EVoxelRepresentationWireType : uint8;
class FVoxelViewManager;
class FVoxelWorldRuntime;
class UAbilityInventoryBase;
class UVoxelMaterialSet;
class UVoxelSceneRegion;
class UVoxelWorldGenerationProfile;
struct FVoxelGenerationRuntimeConfig;
struct FVoxelPrefabSaveData;
struct FVoxelCellEdit;
struct FVoxelOverlaySnapshotSet;
struct FSceneObjectRecord;
struct FVoxelTaskResult;
enum class EVoxelSectionChangeState : uint8;

DECLARE_MULTICAST_DELEGATE_OneParam(FVoxelBlocksCommitted, const FVoxelEditBatch&);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FVoxelWorldInitialized);

struct WHFRAMEWORK_API FVoxelModuleSaveCapture
{
	FVoxelWorldSaveCapture Voxels;
	TSharedPtr<const FVoxelSceneSaveCapture, ESPMode::ThreadSafe> Scenes;
};

class FVoxelInventoryDomainBridge;
using FInventoryVoxelContribution = TFunction<bool(FVoxelInteractionPlan&, AActor*, FInventoryBatchRequest&, FString&)>;

enum class EVoxelRetirementStatus : uint8
{
	None,
	AwaitingSettlement,
	AwaitingPersistence,
	RetiredWithoutUnpersistedChanges,
	ExplicitlyDiscarded,
};

enum class EVoxelWorldStopPreparation : uint8
{
	None,
	Waiting,
	Ready,
	Rejected,
};


struct FVoxelSceneObjectDataRuntime;
class FVoxelSceneObjectRegistry;
class UVoxelSceneObjectData;

UCLASS()
class WHFRAMEWORK_API UVoxelModule : public UModuleBase
{
#if WITH_DEV_AUTOMATION_TESTS
	friend class FVoxelTerrainRendererWorldCleanupTest;
	friend class FVoxelFinePresentationCapacityTest;
	friend class FVoxelTerrainPreparationInputTest;
	friend class FVoxelNavigationResidencyTest;
	friend class FVoxelNavigationNativeTileTest;
	friend class FVoxelFineShardAttemptIsolationTest;
	friend class FVoxelSourceAcceptanceBarrierTest;
	friend class FVoxelCriticalDependencyAdmissionTest;
	friend class FVoxelPublishEstimateRecoveryTest;
	friend class FVoxelInterestInputBudgetTest;
	friend class FVoxelManagerLocalCoverageTest;
	friend class FVoxelVolumePlanInputReuseTest;
	friend class FVoxelConcurrentPublishCommitTest;
	friend class FVoxelNetworkWorldControlTest;
	friend class FVoxelEmptyTransitionConvergenceTest;
	friend class FVoxelFinePageCoverageTest;
	friend class FVoxelSaveSuspensionOwnershipTest;
#endif
	friend class UVoxelSceneRegion;
	GENERATED_BODY()
	GENERATED_MODULE(UVoxelModule)

public:
	UVoxelModule();
	UVoxelModule(FVTableHelper& Helper);
	virtual ~UVoxelModule() override;
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& InCollector);

#if WITH_EDITOR
	virtual void OnDestroy() override;
#endif

	virtual UWorld* GetWorld() const override;
	virtual void OnInitialize() override;
	virtual void OnPreparatory(EPhase InPhase) override;
	virtual void OnRefresh(float InDeltaSeconds, bool bInEditor) override;
	virtual void OnPause() override;
	virtual void OnUnPause() override;
	virtual void OnTermination(EPhase InPhase) override;
	virtual bool IsSaveEnabled() const override;

	bool CreateWorld(const FVoxelGenerationSettings& InSettings, int32 InBlockSizeCentimeters, FString& OutError,
		EVoxelTerrainType InTerrainType = EVoxelTerrainType::Default);
	bool CreateWorldFromProfile(int32 InSeed, FString& OutError, EVoxelTerrainType InTerrainType = EVoxelTerrainType::Default);
	bool StartWorld(const FVoxelWorldManifest& InManifest, bool bInRemote, FString& OutError);
	bool StopWorld(bool bDiscardDirty, FString& OutError);
	bool CanStopWorld(FString& OutError, bool bDiscardDirty = false) const;
	// 游戏线程在保存冻结释放后以原世界代推进；Waiting 不依赖 World Tick，Ready 后可进入最终卸载。
	// Rejected 提供原因；若放弃已开始的准备，由原请求显式取消。
	EVoxelWorldStopPreparation PrepareWorldStop(uint64 InWorldEpoch, bool bDiscardDirty, FString& OutError);
	// 最终卸载开始前可恢复准入；已撤销的路径须由各自调用者重新请求。
	bool CancelWorldStopPreparation(uint64 InWorldEpoch);
	virtual bool CanDiscardOnHostTermination() const;
	EVoxelRetirementStatus GetRetirementStatus() const { return RetirementStatus; }
	const FString& GetRetirementError() const { return RetirementError; }
	bool ValidateWorldData(const FParameter& InData, FString& OutError) const;
	bool ValidateNewWorldData(const FParameter& InData, FString& OutError) const;

	bool IsAuthority() const;
	bool IsReady() const;
	bool IsPlayable() const;
	bool IsCollisionReady(const FIntVector& InSection) const;
	bool HasCurrentCollisionFailure(const FIntVector& InSection) const;
	bool CaptureCollisionReceipt(const FIntVector& InSection, FVoxelPhysicsReceipt& OutReceipt) const;
	void NotifyCollisionChanged(const FIntVector& InSection);
	void NotifyFineCollisionGeometryReady(const FVoxelFineShardKey& InKey);
	bool IsNavigationReady(const FIntVector& InSection) const;
	bool IsNavigationInputCurrent(const FVoxelNavigationInputVersion& InVersion) const;
	bool IsNavigationResident(
		const FIntVector& InSection) const;
	bool EnsureNavigationCollisionSection(
		const FIntVector& InSection);
	bool AcquireNavigationDataSection(
		const FIntVector& InSection,
		FVoxelRuntimeSectionPin& OutPin);
	void ReleaseNavigationDataSection(
		const FIntVector& InSection,
		const FVoxelRuntimeSectionPin& InPin);

	UPROPERTY(EditAnywhere, Category = "Voxel|Navigation", meta = (ClampMin = "1.0", ToolTip = "体素导航生成所需的垂直净空，单位为厘米。"))
	double NavigationClearanceCentimeters = 180.0;
	bool IsSimulationResident(const FIntVector& InSection) const;
	TSet<FIntVector> GetSimulationSections() const;
	bool RetrySimulationSection(const FIntVector& InSection);
	uint64 GetSimulationResidencyRevision() const;
	float GetWarmupProgress() const;
	const FVoxelWorldReadinessSnapshot& GetReadiness() const;
	FVoxelRepresentationReadiness GetRepresentationReadiness() const;
	FVoxelTerrainReadinessSnapshot CaptureTerrainReadiness() const;
#if !UE_BUILD_SHIPPING
	bool TryCountPublishedTerrainMeshes(int32& OutCount, uint64& OutSerial, uint64& OutScratchBytes,
		double& OutMilliseconds, FString& OutError) const;
#endif
	double BlockSize() const;
	const FVoxelWorldManifest& GetManifest() const;
	FGuid GetSessionId() const;
	uint64 GetWorldEpoch() const;
	uint64 GetInterestRevision() const;
	bool HasInterestBuildFailed() const;
	const FString& GetInterestBuildError() const;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> GetCurrentInterestSnapshot() const;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> GetDesiredInterestSnapshot() const;
	bool CanCommitTerrainInterest(const FVoxelInterestSet& InSnapshot) const;
	void CommitTerrainInterest(TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> InSnapshot);
	void AbandonTerrainInterest(const FVoxelInterestSet& InSnapshot);
	void NotifyTerrainSectionReplacement(const FIntVector& InSection, uint64 InWorldEpoch);
	bool IsTerrainSafeAt(const FGuid& InSource, const FBox& InWorldBounds, bool bInRequireLocalVisual = false) const;
	bool TrySampleFluid(const FIntVector& InCell, bool& bOutFluid) const;
	FVoxelWorldRuntime* GetRuntime();
	const FVoxelWorldRuntime* GetRuntime() const;
	bool CaptureFineOverlays(const FVoxelGenerationBounds& InBounds, FVoxelFineOverlayCapture& OutCapture, FString& OutError,
		const FVoxelGenerationConsumerKey* InConsumer = nullptr, FVoxelOverlaySectionPage* InOutPage = nullptr) const;
	bool IsOverlayReadCurrent(const FVoxelFineOverlayReadResult& InResult, bool bCheckEntireBounds = true) const;
	bool IsOverlayVersionCurrent(const TSharedPtr<const FVoxelFineOverlayVersionProof, ESPMode::ThreadSafe>& InProof) const;
	FVoxelOverlayReplica* GetOverlayReplica() const;
	void RegisterTerrainNetwork(UVoxelModuleNetworkComponent* InComponent);
	void UnregisterTerrainNetwork(UVoxelModuleNetworkComponent* InComponent);
	void QueueTerrainWorldControl(UVoxelModuleNetworkComponent* InComponent);
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> GetTerrainFactResources() const;
	bool EnsureTerrainFactBootstrap(TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe>& OutResources,
		FVoxelGenerationConsumerKey& OutControl, FString& OutError);
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> GetTerrainResources() const;
	FVoxelGenerationConsumerKey GetTerrainTaskControlConsumer() const;
	TSharedPtr<FVoxelPhysicsRetirement, ESPMode::ThreadSafe> GetPhysicsRetirement();
	FVoxelGenerationDependencyStatus EnsureGenerationFacts(const FVoxelGenerationConsumerKey& InConsumer,
		const FVoxelGenerationBounds& InBounds, const FVoxelTerrainServicePriority& InPriority, bool bInAllowContinuation = false,
		double InDeadlineSeconds = 0.0);
	void ReleaseGenerationFacts(const FVoxelGenerationConsumerKey& InConsumer);
	bool HasGenerationFactConsumer(const FVoxelGenerationConsumerKey& InConsumer) const;
	TSharedPtr<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> GetRegistry() const;
	TSharedPtr<const FVoxelShapeRegistry, ESPMode::ThreadSafe> GetShapes() const;
	UVoxelMaterialSet* GetMaterialSet() const;
	UVoxelWorldGenerationProfile* GetWorldGenerationProfile() const;
	TSharedPtr<const FVoxelGenerationPipeline, ESPMode::ThreadSafe> GetGenerator() const;
	FVoxelGenerationDependencyStatus QueryEnvironment(const FIntPoint& InCell, FVoxelEnvironmentSample& OutSample);
	FVoxelGenerationDependencyStatus EnsureEnvironmentSamples(const FVoxelGenerationConsumerKey& InConsumer,
		const FIntPoint& InOrigin, int32 InWidth, int32 InHeight, int32 InStep,
		double InDistanceScore, bool& bOutNeedsAdvance);

	FVoxelGenerationDependencyStatus EnsureEnvironmentGeometry(const FVoxelGenerationConsumerKey& InConsumer,
		const FVoxelTerrainGeometry& InGeometry, EVoxelWorkClass InWorkClass,
		int32 InSourcePriority, double InDistanceScore, double InForwardScore);
	void VisitGenerationFactSources(const FVoxelGenerationConsumerKey& InConsumer, FVoxelGenerationRequiredSourceScope::FVisit InVisit) const;
	TSharedPtr<const FVoxelGenerationEnvironmentInputs, ESPMode::ThreadSafe> GetEnvironmentGeometryInputs(
		const FVoxelGenerationConsumerKey& InConsumer, const FVoxelTerrainGeometry& InGeometry) const;
	FVoxelGenerationDependencyStatus EnsureEnvironmentBounds(const FVoxelGenerationBounds& InBounds,
		EVoxelWorkClass InWorkClass, int32 InSourcePriority, double InDistanceScore, double InForwardScore);
	bool ResolveMapSurface(
		const FVector2D& InMapPosition,
		FVector& OutLocation,
		FString& OutError) const;
	TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> GetGenerationConfig() const;
	TSharedPtr<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> GetGenerationCache() const;
	virtual TMap<FName, FVoxelPlanDiagnostics> GetPlanDiagnostics() const;
	FVoxelMapTileCache* GetMapTileCache() const;
	const FVoxelRegionStore& GetRegionStore() const;
	const FVoxelInterestSet& GetCurrentInterest() const;
	FVoxelViewManager* GetViewManager() const { return ViewManager.Get(); }
	FVoxelTaskDiagnostics GetTaskDiagnostics() const;
	TSharedPtr<const FVoxelTerrainStatistics, ESPMode::ThreadSafe> GetTerrainStatistics() const;
	FVoxelPrimaryFineReadiness QueryFineReadiness(TConstArrayView<FIntVector> InKeys) const;
	const FVoxelViewSettings& GetViewSettings() const { return ViewSettings; }
	FIntPoint GetLocalFineRadiusLimits() const;
	bool SetLocalFineRadiusCells(int32 InRadiusCells);
	bool EnqueueProjectBackgroundTask(FVoxelTaskRequest&& InRequest);
	void CancelProjectTasksByOwner(const FGuid& InOwnerId, uint64 InOwnerIncarnation);
	void DonateProjectTaskPriority(const FVoxelTaskStamp& InStamp, EVoxelWorkClass InClass,
		int32 InSourcePriority, double InDistanceScore, double InForwardScore);
	void SetPersistenceEnabled(bool bInEnabled);
	bool IsPersistenceEnabled() const;
	TSoftObjectPtr<UVoxelWorldGenerationProfile> GetWorldGenerationProfileAsset() const;
	int32 GetDefaultWorldSeed() const;
	int32 ResolveDefaultWorldSeed() const;
	const FVoxelWorldSaveData& GetDefaultWorldData() const { return DefaultData; }

	FGuid RegisterSource(UObject* InOwner, const FVoxelStreamingSource& InSource);
	bool UpdateSource(const FGuid& InId, const FVoxelStreamingSource& InSource, bool bInRelocated = false);
	void UnregisterSource(const FGuid& InId);
	EVoxelPlayerClaimPreparation PreparePlayerClaim(const FGuid& InSource, const UObject* InExpectedOwner,
		UObject* InPawn, const FGuid& InPawnIncarnation, const FVoxelPlayerClaimToken& InPreviousToken,
		const FVoxelStreamingSource& InDesiredSource, FVoxelPlayerClaimToken& OutToken);
	bool RelinquishPlayerClaim(const FVoxelPlayerClaimToken& InToken, UObject* InPawn, const UObject* InExpectedOwner);
	bool CommitPlayerClaim(const FVoxelPlayerClaimToken& InToken, UObject* InPawn);
	void AbortPlayerClaim(const FVoxelPlayerClaimToken& InToken);
	bool IsPlayerClaimCommitted(const FVoxelPlayerClaimToken& InToken, const UObject* InPawn) const;
	bool IsSourceOwnedBy(const FGuid& InSource, const UObject* InOwner) const;
	bool IsSourceAdmitted(const FGuid& InId) const;
	bool IsSourceAdmittedAt(const FGuid& InId, const FIntVector& InCell, uint64 InEpoch) const;
	void CancelProjectTask(const FVoxelTaskStamp& InStamp);
	void CollectStreamingSourcesForOwner(const AActor* InOwner, TArray<FVoxelStreamingSource>& OutSources) const;
	const FVoxelStreamingSource& GetSchedulingSource(const FVoxelStreamingSource& InAccepted) const;
	FVoxelTerrainServicePriority GetFineMovementPriority(const FBox& InCellBounds, FVoxelTerrainServicePriority InPlanned) const;
	FVoxelTerrainServicePriority GetSectionMovementPriority(const FIntVector& InSection, FVoxelTerrainServicePriority InPlanned) const;
	FVoxelTerrainServicePriority GetFineUpdatePriority(const FBox& InCellBounds, FVoxelTerrainServicePriority InPlanned) const;
	FVoxelTerrainServicePriority GetSectionUpdatePriority(const FIntVector& InSection, FVoxelTerrainServicePriority InPlanned) const;
	void VisitRecentSectionEdits(TFunctionRef<bool(const FIntVector&)> InVisit) const;
	void VisitMovementSections(TFunctionRef<void(const FIntVector&)> InVisit) const;
	bool HasMovementSectionDemands() const { return !MovementSectionDemands.IsEmpty(); }
	int32 ScanMovementSectionDemands(int32& InOutCursor, int32 InLimit, double InDeadline, TFunctionRef<void(const FIntVector&)> InVisit) const;
	void VisitMovementSectionDemands(TFunctionRef<bool(const FIntVector&, const FVoxelFineShardDemand&)> InVisit) const;
	const FVoxelExactDemand* FindMovementCollisionDemand(const FIntVector& InSection) const;
	const FVoxelFineShardDemand* FindMovementFineDemand(const FVoxelFineShardKey& InKey) const;
	FVoxelStreamingReadiness QueryStreamingReadiness(const FGuid& InId) const;
	FVoxelFrameTimings GetFrameTimings() const;
	FVoxelTerrainFrameContext& GetTerrainFrameContext();
	// 在游戏线程查询；可选输出只报告当前输入已确认的碰撞终态失败。
	FVoxelStreamingReadiness QueryBoundsReadiness(const FVoxelGenerationBounds& InBounds, bool bInRequireCollision,
		TOptional<FIntVector>* OutFailedCollisionSection = nullptr) const;
	// 仅报告已准入来源所需区段的当前失败状态；错误为该实例最近一次记录，不保证对应最新输入。
	bool FindSourceDataFailureInBounds(const FGuid& InSource, const UObject* InOwner, uint64 InEpoch,
		const FVoxelGenerationBounds& InBounds, FIntVector& OutSection, FString& OutLastError) const;
	void ForceVoxelStreamingRefresh();
	bool SetRemoteChangeState(const FIntVector& InSection, EVoxelSectionChangeState InState, FString& OutError);
	bool ApplyRemoteRepresentation(const FVoxelRepresentationReply& InReply, const FVoxelTerrainGeometry& InExpected, FString& OutError);
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> GetRemoteRepresentationInterest(
		const FVoxelTerrainSpatialKey& InKey, const FVoxelTerrainGeometry* InExpected) const;
	bool InvalidateRemoteRepresentations(const FVoxelRepresentationInvalidate& InInvalidate,
		int32& InOutCursor, FString& OutError, int32 InMaximumEntries = 8);
	bool RequestRemoteRepresentation(
		EVoxelRepresentationWireType InType,
		const FVoxelRepresentationWireKey& InKey,
		uint64 InKnownRevision, uint32 InPart = 0, const FVoxelTerrainGeometry* InExpected = nullptr);
	bool EnqueueNetworkRepresentationTask(FVoxelTaskRequest&& InRequest);
	void CancelTerrainNetworkTask(const FVoxelTaskStamp& InStamp);
	bool BeginProjectMutation();
	void EndProjectMutation();
	bool BeginWorldSaveSuspension(const FGuid& InOwnerToken, FString& OutError);
	bool EndWorldSaveSuspension(const FGuid& InOwnerToken, FString& OutError);
	bool AdvanceSuspendedWorldSave(const FGuid& InOwnerToken, FString& OutError);
	bool IsWorldSaveSuspended() const { return WorldSaveSuspension && WorldSaveSuspension->IsActive(); }
	TSharedPtr<FVoxelSaveSuspension, ESPMode::ThreadSafe> GetWorldSaveSuspension() const { return WorldSaveSuspension; }
	void PublishProjectEdit(const FVoxelEditBatch& InBatch);
	bool BindInventoryBridge(TSharedRef<FVoxelInventoryDomainBridge> InBridge, FInventoryVoxelContribution InContribution);
	TSharedPtr<FVoxelInventoryDomainBridge> GetInventoryBridge() const { return InventoryBridge; }
	bool UnbindInventoryBridge(const TSharedPtr<FVoxelInventoryDomainBridge>& InBridge);
	bool ExecuteInventoryWorldEdit(FVoxelInteractionPlan& InOutPlan, AActor* InSource, FInventoryBatchRequest& InOutRequest, const FInventoryAuthorityContext& InAuthority, FInventoryCommandResult& OutResult, FString& OutError);
	bool IsProjectSceneSimulationEnabled() const;
	AActor* FindSceneActor(const FGuid& InId) const;
	UVoxelSceneRegion* GetSceneRegion(const FIntVector& InSection, bool bCreate);
	// Only for transferring an already live actor. Never requests data or simulation.
	UVoxelSceneRegion* GetSceneRegionForActor(AActor* InActor, const FIntVector& InSection);

	FVoxelTraceResult Trace(const FVector& InStart, const FVector& InDirection, double InDistance = 600.0) const;
	FVoxelTraceResult TraceCollision(const FVector& InStart, const FVector& InDirection, double InDistance = 600.0) const;
	EVoxelEditCode PreviewPlacement(const FVoxelEditIntent& InIntent, AActor* InSource, FVoxelInteractionPlan& OutPlan, FString& OutError);
	const FVoxelSceneObjectDataRuntime* FindSceneObjectDefinition(const FPrimaryAssetId& InAssetId) const;
	virtual const FVoxelSceneObjectRegistry* GetSceneObjectRegistry() const;
	bool ConfigureSceneObjectDefinitions(const TArray<UVoxelSceneObjectData*>& InDefinitions, FString& OutError);
	bool VerifyView(
		APlayerController* InController,
		AActor* InAuthorizedObserver,
		const FVoxelEditIntent& InIntent,
		FVoxelTraceResult& OutTrace,
		FString& OutError) const;
	FVoxelEditReply ExecuteIntent(
		APlayerController* InController,
		AActor* InSource,
		const FVoxelEditIntent& InIntent,
		bool bTrustedStandaloneCreative = false, bool bConfirmOnly = false);
	bool ApplyPrefab(const FVoxelPrefabSaveData& InPrefab, const FIntVector& InOrigin, FString& OutError);
	bool ApplyPrefab(const FVoxelPrefabSaveData& InPrefab, const FIntVector& InOrigin,
		FInventoryCommandResult& OutResult, FString& OutError);
	bool ReplacePrefab(const FVoxelPrefabSaveData& InPrefab, const FIntVector& InOrigin,
		TConstArrayView<FVoxelCellEdit> InWorkspaceEdits, FString& OutError);
	virtual bool AppendPrefabObjects(const FVoxelPrefabSaveData& InPrefab, const FIntVector& InOrigin,
		FInventoryBatchRequest& InOutRequest, FString& OutError);
	virtual bool GatherPrefabTransientObjects(TArray<FSceneObjectRecord>& OutRecords, FString& OutError) const;
	virtual double GetPrefabCaptureSeconds() const;
	bool BuildPrefabFromEdits(const TArray<FVoxelCellEdit>& InCells, const FVoxelOverlaySnapshotSet& InSnapshot,
		FVoxelPrefabSaveData& OutPrefab, FString& OutError) const;

	virtual TUniquePtr<FVoxelWorldSaveData> NewWorldData(const FParameter& InBasic = FParameter()) const;
	const FVoxelWorldSaveData& GetWorldData() const;
	EVoxelWorldState GetWorldState() const;
	virtual void OnBeforeSaveData() override;
	virtual void OnAfterSaveData(bool bInSuccess) override;
	virtual void OnSaveCaptureAbandoned() override;
	EVoxelSceneCaptureStep GetSaveCaptureState(FString& OutError) const;
	void AdvanceSaveCapture();
	double GetMaximumSceneCaptureStepMilliseconds() const;
	bool DidApplySaveCommit() const;
	void SetActiveSaveSource(const FGuid& InSaveId, int32 InGeneration, FSaveGameStorage* InStorage);
	bool CopySaveCapture(FVoxelModuleSaveCapture& OutCapture, FString& OutError) const;
	bool BindSaveCommitOwner(const FGuid& InSaveId, const FString& InStorageRoot, FString& OutError);
	bool BindSaveCommitTarget(const FGuid& InSaveId, int32 InGeneration, const FString& InDirectory, FString& OutError);
	static bool WriteSaveCapture(
		const FVoxelModuleSaveCapture& InCapture,
		const FString& InTemporaryGeneration,
		FString& OutError);

	FVoxelBlocksCommitted OnBlocksCommitted;

	UPROPERTY(BlueprintAssignable)
	FVoxelWorldInitialized OnWorldInitialized;

protected:
	virtual TSoftObjectPtr<UVoxelMaterialSet> ResolveMaterialSetAsset() const;
	virtual uint64 GetSceneProjectCaptureRevision() const;
	virtual bool CanRetireWorld(FString& OutError) const;
	bool CanPrepareWorldStop(const bool bDiscardDirty, FString& OutError) const;
	bool StopWorldInternal(bool bDiscardDirty, FString& OutError);
	bool RetirePartialWorldStart(FString& OutError);
	virtual bool OnWorldStopping(FString& OutError);
	virtual void OnSimulationResidencyChanged(const FVoxelSimulationResidencyDelta& InDelta);
	virtual TOptional<bool> FindCommittedEdit(const FGuid& InEventId, TConstArrayView<uint8> InFingerprint) const;
	virtual bool BuildInteractionPlan(
		const FVoxelTraceResult& InHit,
		EVoxelEditAction InAction,
		uint16 InPlaceType,
		uint8 InPlacementYaw,
		AActor* InSource,
		FVoxelInteractionPlan& OutPlan,
		FString& OutError);
	virtual void OnInteractionCommitted(
		const FVoxelInteractionPlan& InPlan,
		AActor* InSource);

	virtual bool ValidateInteractionPlan(
		FVoxelInteractionPlan& InOutPlan,
		FString& OutError);


	/** Project-specific authored content that changes the generated base world. */
	virtual uint64 GetGenerationIdentitySalt(EVoxelTerrainType InTerrainType) const;
	virtual uint32 GetProjectGenerationVersion(EVoxelTerrainType InTerrainType) const { return 0; }

	virtual bool CreateGenerationOverlay(
		TSharedRef<const FVoxelGenerationPipeline, ESPMode::ThreadSafe> InNaturalGenerator,
		TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> InRegistry,
		TSharedPtr<const IVoxelGenerationOverlay, ESPMode::ThreadSafe>& OutOverlay,
		FString& OutError) const;

	virtual void LoadData(const FParameter& InData, EPhase InPhase) override;
	virtual FParameter GetData() override;
	virtual FParameter ToData() override;
	virtual void UnloadData(EPhase InPhase) override;

	UPROPERTY(EditAnywhere, Category = "Voxel|Startup", meta = (ToolTip = "模块准备运行时，由权威端在尚未创建世界的情况下使用默认世界数据自动生成世界。"))
	bool bAutoGenerate = false;

	UPROPERTY(Transient)
	EVoxelWorldState WorldState = EVoxelWorldState::None;

	UPROPERTY(EditAnywhere, Category = "VoxelMaterialSet", meta = (ToolTip = "基础体素模块使用的材质集合；派生模块可以从自身的视觉配置解析材质。"))
	TSoftObjectPtr<UVoxelMaterialSet> MaterialSetAsset;

	UPROPERTY(Transient)
	TObjectPtr<UVoxelMaterialSet> MaterialSet;

	UPROPERTY(EditAnywhere, Category = "Voxel|Generation", meta = (ToolTip = "新建或自动生成世界时使用的默认配方、种子和地形类型。"))
	FVoxelWorldSaveData DefaultData;

	UPROPERTY(EditAnywhere, Category = "Voxel|Scene Objects")
	TArray<TObjectPtr<UVoxelSceneObjectData>> SceneObjectDefinitions;

	UPROPERTY(Transient)
	TSoftObjectPtr<UVoxelWorldGenerationProfile> ActiveGenerationProfileAsset;

	UPROPERTY(Transient)
	TObjectPtr<UVoxelWorldGenerationProfile> WorldGenerationProfile;

	UPROPERTY(EditAnywhere, Category = "Voxel|Scene Simulation", meta = (ToolTip = "在权威端启用项目场景对象的驻留与模拟。"))
	bool bEnableProjectSceneSimulation = false;

	UPROPERTY(EditAnywhere, Category = "Voxel|Scene Simulation", meta = (EditCondition = "bEnableProjectSceneSimulation", ToolTip = "启用场景模拟时使用的场景区域类型。"))
	TSubclassOf<UVoxelSceneRegion> SceneRegionClass;

	UPROPERTY(EditAnywhere, AdvancedDisplay, Category = "Voxel|Scene Persistence", meta = (ClampMin = "0.01", ToolTip = "场景保存捕获中单个不可拆步骤允许的最大耗时，单位为毫秒；超限时按保存模块配置报错或告警。"))
	double MaximumSceneCaptureStepMilliseconds = 1.0;

	UPROPERTY(Transient)
	TMap<FIntVector, TObjectPtr<UVoxelSceneRegion>> SceneRegions;

	TUniquePtr<FVoxelWorldSaveData> WorldData;

private:
	bool ResolveGenerationIdentitySalt(EVoxelTerrainType InTerrainType, uint64& OutSalt) const;
	struct FSource
	{
		TWeakObjectPtr<UObject> Owner;
		FVoxelStreamingSource Value;
		FVoxelStreamingSource PlannedValue;
		FIntVector LastAcceptedPosition = FIntVector::ZeroValue;
		uint64 CandidateRevision = 1;
		uint64 ControlRevision = 0;
		uint64 ContractRevision = 1;
		FVoxelPlayerClaimState PlayerClaim;
		FVoxelGameThreadContinuation ClaimVerification;
		uint64 ClaimContractRevision = 0;
		uint64 ClaimContentRevision = 0;
		uint64 ClaimRenderSerial = 0;
		uint64 ClaimPhysicsSerial = 0;
		uint64 ClaimSimulationRevision = 0;
	};

	struct FBreak
	{
		FGuid InventoryStoreId;
		FIntVector Target = FIntVector::ZeroValue;
		FVoxelBlockState Expected;
		double Began = 0.0;
		double LastPulse = 0.0;
	};

	void ApplyTask(FVoxelTaskResult&& InResult);
	void ReleaseFineVoxelBase(const FIntVector& InSection);
	void RefreshInterest(double InNow);
	void RecordInterestBuildFailure(const FString& InError, uint64 InSourceRevision, uint64 InToken);
	void QueueSimulationDemandEvents(TSharedPtr<const FVoxelResidencyDemandEvents, ESPMode::ThreadSafe> InEvents);
	void ReconcileSimulationDemand();
	void WakeSimulationSection(const FIntVector& InSection);
	void OnSimulationSectionEvent(const FIntVector& InSection, const FVoxelSectionStamp& InStamp, EVoxelRuntimeSectionEvent InEvent);
	void QueueSimulationSection(FVoxelSection& InSection);
	void UnqueueSimulationSection(FVoxelSection& InSection);
	void HoldSimulationSectionForRegion(FVoxelSection& InSection, UVoxelSceneRegion& InRegion);
	void ReleaseSimulationSectionFromRegion(FVoxelSection& InSection);
	void HoldSimulationSectionForSave(FVoxelSection& InSection, UVoxelSceneRegion& InRegion);
	void ReleaseSimulationSectionFromSave(FVoxelSection& InSection);
	bool ReviveSimulationSection(FVoxelSection& InSection, UVoxelSceneRegion& InRegion);
	void FinishSimulationSectionRetirement(FVoxelSection& InSection);
	void ApplySceneSaveReceipt(UVoxelSceneRegion& InRegion, double InDeadline);
	void RequestSceneDurableSave();
	bool HasUnpersistedSceneState() const;
	bool ReserveSimulationStorage(int32 InSectionCount, int32 InRegionCount);
	void RecordSimulationAdmissionFailure(
		FVoxelSection& InSection,
		EVoxelTerrainResourceAdmission InAdmission);
	void RegisterSceneRegion(UVoxelSceneRegion& InRegion);
	void UnregisterSceneRegion(UVoxelSceneRegion& InRegion);
	void AdvanceSceneRegions();
	void NotifySceneCaptureChanged();
	EVoxelSceneCaptureStep AdvanceSaveCaptureStep();
	void OnSectionEvicting(const FIntVector& InSection);
	bool ActivateSimulationSection(const FIntVector& InSection);
	void RemoveSimulationSection(const FIntVector& InSection);
	mutable double NextTerrainGeometryLogSeconds = 0.0;
	void LogTerrainGeometryHistogram() const;
	void UpdateReadiness();
	void AdvancePlayerClaims();
	FVoxelGameThreadContinuation VerifyPlayerClaimSteps(FVoxelPlayerClaimToken InToken,
		TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> InInterest);
	TArray<FVector> CollectLocalViewObservers() const;
	bool IsActorRayClear(const FVector& InStart, const FVector& InEnd, AActor* InIgnore) const;
	bool CommitPrefab(const FVoxelPrefabSaveData& InPrefab, const FIntVector& InOrigin,
		const TConstArrayView<FVoxelCellEdit>* InWorkspaceEdits, FInventoryCommandResult& OutResult, FString& OutError);
	bool PlacementOverlapsActors(const FVoxelInteractionPlan& InPlan, const FInventoryBatchRequest* InBatch = nullptr) const;
	bool ApplyGenerationProfileFromSave(
		const FVoxelWorldSaveData& InData,
		FString& OutError);
	UAbilityInventoryBase* ResolveInventory(APlayerController* InController, AActor* InSource) const;

private:
	FVoxelStreamingSourceView ResolveSourceView(const FVoxelStreamingSource& InSource) const;

	FVoxelRegistry Registry;
	TSharedPtr<FVoxelSceneObjectRegistry> SceneObjectRegistry;
	TSharedPtr<const FVoxelShapeRegistry, ESPMode::ThreadSafe> Shapes;
	TSharedPtr<const FVoxelGenerationRuntimeConfig, ESPMode::ThreadSafe> GenerationConfig;
	TSharedPtr<FVoxelGenerationPlanCache, ESPMode::ThreadSafe> GenerationCache;
	TSharedPtr<const FVoxelGenerationPipeline, ESPMode::ThreadSafe> Generator;
	TUniquePtr<FVoxelWorldRuntime> Runtime;
	TSharedPtr<FVoxelInventoryDomainBridge> InventoryBridge;
	FInventoryVoxelContribution InventoryContribution;
	TSharedPtr<const FVoxelInterestRuntime, ESPMode::ThreadSafe> InterestRuntime;
	TWeakPtr<FVoxelInterestSourceCapture, ESPMode::ThreadSafe> ActiveInterestMotion;
	TSharedPtr<const FVoxelInterestRuntime, ESPMode::ThreadSafe> DesiredInterestRuntime;
	TSharedPtr<const FVoxelTaskCustomPayload, ESPMode::ThreadSafe> DesiredInterestTaskPayload;
	TUniquePtr<FVoxelEmergeManager> EmergeManager;
	TUniquePtr<FVoxelResidencyManager> ResidencyManager;
	TUniquePtr<FVoxelTaskScheduler> Scheduler;
	bool bWorldStartInProgress = false;
	bool bPartialWorldStartNeedsRetirement = false;
	bool bPartialWorldRetirementInProgress = false;
	int32 PartialWorldNetworkCursor = 0;
	TArray<TWeakObjectPtr<UVoxelModuleNetworkComponent>> PartialWorldNetworks;
	TSharedPtr<FVoxelTerrainResources, ESPMode::ThreadSafe> PendingTerrainFactResources;
	FVoxelGenerationConsumerKey PendingTerrainFactControl;
	TUniquePtr<FVoxelOverlayReplica> OverlayReplica;
	TArray<TWeakObjectPtr<UVoxelModuleNetworkComponent>> TerrainNetworkComponents;
	TWeakObjectPtr<UVoxelModuleNetworkComponent> PendingTerrainWorldControl;
	int32 TerrainNetworkCursor = 0;
	TQueue<TSharedPtr<const FVoxelOverlayCommitNotification, ESPMode::ThreadSafe>> OverlayChangeQueue;
	TSharedPtr<const FVoxelOverlayCommitNotification, ESPMode::ThreadSafe> ApplyingOverlayChange;
	int32 OverlayChangeCursor = 0;
	bool bWaitingOverlayChangeCapacity = false;
	bool bOverlayChangeInvalidated = false;
	bool bOverlayChangeWaitingEmerge = false;
	uint64 OverlayChangeCapacityVersion = 0;
	TUniquePtr<FVoxelMapTileCache> MapTileCache;
	TUniquePtr<FVoxelViewManager> ViewManager;
	TUniquePtr<FVoxelCollisionPresenter> CollisionPresenter;
	TSharedPtr<FVoxelPhysicsRetirement, ESPMode::ThreadSafe> PhysicsRetirement;
	TUniquePtr<FVoxelNavigationPresenter> NavigationPresenter;
	FVoxelRegionStore RegionStore;
	FVoxelWorldSaveAdapter SaveAdapter;
	FVoxelWorldManifest Manifest;
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> CurrentInterest = MakeShared<FVoxelInterestSet, ESPMode::ThreadSafe>();
	TSharedPtr<const FVoxelInterestSet, ESPMode::ThreadSafe> DesiredInterest = CurrentInterest;
	FVoxelViewSettings ViewSettings;
	int32 LocalFineRadiusCells = INDEX_NONE;
	FVoxelTerrainFrameContext TerrainFrameContext;
	FVoxelWorldReadinessSnapshot ReadinessSnapshot;
	FVoxelWorldReadinessRuntime ReadinessRuntime;
	EVoxelWorldReadyStage ReadyStage = EVoxelWorldReadyStage::None;
	FGuid SessionId;
	uint64 Epoch = 0;
	mutable uint64 NextOverlayCaptureSerial = 0;
	TMap<FGuid, FSource> Sources;
	struct FMovementSectionDemand
	{
		FVoxelExactDemand Collision;
		FVoxelFineShardDemand Fine;
		uint64 Frame = 0;
	};
	TMap<FIntVector, FMovementSectionDemand> MovementSectionDemands;
	uint64 MovementDemandSequence = 0;
	void VisitMovementCorridor(TFunctionRef<void(const FIntVector&)> InVisit) const;
	void RefreshMovementSectionDemands();
	struct FRecentSectionEdit
	{
		FIntVector Section;
		double ExpiresAt;
	};
	static constexpr int32 MaximumRecentSectionEdits = 32;
	TArray<FRecentSectionEdit, TInlineAllocator<MaximumRecentSectionEdits>> RecentSectionEdits;
	void PrioritizeSectionEdit(const FIntVector& InSection);
	TMap<TWeakObjectPtr<AActor>, FBreak> Breaking;
	TMap<FString, TArray<uint8>> UnloadedSceneFiles;
	TOptional<FVoxelSceneSaveCaptureBuilder> SceneSaveBuilder;
	uint64 SceneCaptureRevision = 1;
	TSharedPtr<const FVoxelSceneSaveCapture, ESPMode::ThreadSafe> CapturedSceneSave;
	TSharedPtr<const FVoxelSceneSaveCapture, ESPMode::ThreadSafe> LatestSceneSaveAttempt;
	TSharedPtr<const FVoxelSceneSaveCapture, ESPMode::ThreadSafe> DurableSceneSaveReceipt;
	FString LastSaveError;
	FString PendingCommitDirectory;
	uint64 InterestRevision = 0;
	uint64 SourceRevision = 0;
	uint64 InterestAttemptSerial = 0;
	FString InterestBuildError;
	uint64 FailedInterestSourceRevision = MAX_uint64;
	uint64 FailedInterestEpoch = 0;
	uint64 SafetyCaptureSerial = 0;
	TSharedPtr<FVoxelSaveSuspension, ESPMode::ThreadSafe> WorldSaveSuspension;
	FGuid TerrainPlanningOwnerId = FGuid::NewGuid();
	uint64 LastPlannedRenderCoverageSerial = 0;
	uint64 LastPlannedPhysicsCoverageSerial = 0;
	TSet<FIntVector> SimulationSections;
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> SimulationStorageLease;
	TSharedPtr<const FVoxelResidencyDemandEvents, ESPMode::ThreadSafe> SimulationDemandEvents;
	const FVoxelResidencyDemandEvents* SimulationDemandEventsTail = nullptr;
	FVoxelSection* SimulationReadyHead = nullptr;
	FVoxelSection* SimulationReadyTail = nullptr;
	UVoxelSceneRegion* SceneRegionHead = nullptr;
	UVoxelSceneRegion* SceneRegionTail = nullptr;
	UVoxelSceneRegion* SceneRegionCursor = nullptr;
	int32 SimulationSectionCapacity = 0;
	int32 SceneRegionCapacity = 0;
	int32 SceneLoadingCount = 0;
	uint64 SceneSourceIncarnation = 1;
	int32 SimulationDemandCursor = 0;
	bool bReadingRemovedSimulation = false;
	bool bSceneTransitionActive = false;
	bool bSceneSaveRequested = false;
	bool bLatestSceneSaveSucceeded = false;
	int32 SimulationSaveWaitCount = 0;
	double SceneSaveCaptureCostMilliseconds = 0.1;
	double SimulationEventCostMilliseconds = 0.005;
	double SimulationStepCostMilliseconds = 0.03;
	double SceneRegionCostMilliseconds = 0.03;
	uint64 SimulationResidencyRevision = 0;
	double LastInterestRefresh = -1.0;
	double LastInterestCapacityDiagnostic = -5.0;
	double LastDiagnosticsLog = -1.0;
	TArray<double> DiagnosticFrameTimes;
	TArray<double> DiagnosticModuleTimes;
	double LastEmergeAdmissionMilliseconds = 0.0;
	uint64 NextSourceRegistrationOrder = 0;
	bool bInterestDirty = true;
	bool bInterestBuildPending = false;
	bool bMutating = false;
	bool bWorldLoadRejected = false;
	bool bPersistenceEnabledForCurrentWorld = false;
	bool bWorldRetirementStarted = false;
	bool bWorldRetirementDiscarded = false;
	uint8 WorldRetirementStage = 0;
	TSet<FIntVector> RetiredSceneRegions;
	EVoxelRetirementStatus RetirementStatus = EVoxelRetirementStatus::None;
	FString RetirementError;
	bool HasUnpersistedRetirementState() const;
	void RecordRetirementFailure(const FString& InError);
};
