#include "Voxel/Rendering/VoxelFineSafety.h"

#include "Voxel/Rendering/VoxelFineShardBuild.h"
#include "Voxel/Runtime/VoxelChangeHierarchy.h"

FVoxelFineFeedbackCapture::FVoxelFineFeedbackCapture(TSharedRef<const FVoxelInterestSet, ESPMode::ThreadSafe> InInterest,
	TSharedPtr<const IVoxelTerrainPresentedSnapshot, ESPMode::ThreadSafe> InVisual,
	TSharedPtr<const FVoxelCollisionCoverageSnapshot, ESPMode::ThreadSafe> InPhysics,
	const FVoxelChangeHierarchy& InHierarchy, const FVoxelWorldManifest& InManifest,
	const uint64 InShapeRevision, const uint64 InRootSerial,
	TSharedRef<FVoxelFineResidencyFeedback, ESPMode::ThreadSafe> InFeedback)
	: Interest(InInterest), Visual(MoveTemp(InVisual)), Physics(MoveTemp(InPhysics)), Hierarchy(InHierarchy.CaptureVersionSnapshot()),
	  Manifest(InManifest), ShapeRevision(InShapeRevision), Feedback(InFeedback)
{
	Feedback->WorldEpoch = Visual ? Visual->GetWorldEpoch() : Physics ? Physics->WorldEpoch : 0;
	Feedback->CoverageRootSerial = InRootSerial;
	Feedback->ContentRevision = Hierarchy.ContentRevision;
}

FVoxelFineSectionCoverage FVoxelFineFeedbackCapture::BuildSectionCoverage(const FIntVector& InSection) const
{
	FVoxelFineSectionCoverage Coverage;
	Coverage.WorldEpoch = Feedback->WorldEpoch;
	Coverage.CoverageRootSerial = Feedback->CoverageRootSerial;
	if (const auto* Evidence = Visual ? Visual->Find(InSection) : nullptr;
		Evidence && (Evidence->Owner.Kind == EVoxelFineOwnerKind::F0 || Evidence->Owner.Kind == EVoxelFineOwnerKind::F1Plus))
	{
		const auto Geometry = StaticCastSharedPtr<const FVoxelFineShardEvidence>(Evidence->GeometryLease);
		Coverage.bWholeVisualCommitted = Evidence->Content.WorldEpoch == Feedback->WorldEpoch && Geometry &&
			Evidence->Content.SampleStepCells == 1 && Evidence->bGeometryReady;
		Coverage.bContentVersionsCurrent = Coverage.bWholeVisualCommitted &&
			Evidence->Content.GeneratorIdentity == Manifest.BaseSampleHash && Evidence->Content.RecipeRevision == Manifest.RecipeHash &&
			Evidence->Content.RegistryRevision == Manifest.RegistryHash && Evidence->Content.ShapeRevision == ShapeRevision &&
			Evidence->Content.DataRevision == Geometry->Attempt.Input.DataRevision &&
			Evidence->Content.OverlayRevision == Geometry->Attempt.Input.OverlayRevision &&
			Geometry->Attempt.Input.DataRevision == Hierarchy.GetFineShardRevision(Geometry->Attempt.Input.Shard);
	}
	const auto* Receipt = Physics ? Physics->Find(InSection) : nullptr;
	Coverage.bWholeCollisionCommitted = Receipt && Receipt->WorldEpoch == Feedback->WorldEpoch &&
		Receipt->PhysicsStep != INDEX_NONE && Receipt->BodyGeneration != 0 &&
		Receipt->RegistryRevision == Manifest.RegistryHash && Receipt->ShapeRevision == ShapeRevision &&
		Receipt->ContentRevision == Hierarchy.GetSectionRevision(InSection) &&
		Receipt->NeighborRevision == Hierarchy.GetNeighborSectionRevision(InSection);
	return Coverage;
}

FVoxelFineSectionCoverage FVoxelFineFeedbackCapture::ReadSection(const FIntVector& InSection) const
{
	return Interest->Exact.Contains(InSection) ? BuildSectionCoverage(InSection) : FVoxelFineSectionCoverage();
}

FVoxelFineShardReadiness FVoxelFineFeedbackCapture::ReadShard(const FVoxelFineShardKey& InShard) const
{
	const auto* Demand = Interest->FineShardDemands.Find(InShard);
	if (!Demand || Demand->bCollisionOnly) return {};
	const FIntVector Origin = InShard.Min / VoxelBlock::Size;
	const int32 Side = InShard.SideCells / VoxelBlock::Size;
	for (int32 Z = 0; Z < Side; ++Z)
	{
		for (int32 Y = 0; Y < Side; ++Y)
		{
			for (int32 X = 0; X < Side; ++X)
			{
				const auto Coverage = BuildSectionCoverage(Origin + FIntVector(X, Y, Z));
				if (!Coverage.bWholeVisualCommitted || !Coverage.bContentVersionsCurrent) return {};
			}
		}
	}
	return {true, true, true};
}

TSharedRef<const FVoxelFineResidencyFeedback, ESPMode::ThreadSafe> FVoxelFineFeedbackCapture::GetFeedback() const
{
	return Feedback;
}

uint64 FVoxelFineFeedbackCapture::GetRenderSerial() const
{
	return Visual ? Visual->GetSerial() : 0;
}

uint64 FVoxelFineFeedbackCapture::GetPhysicsSerial() const
{
	return Physics ? Physics->Serial : 0;
}
