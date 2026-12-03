#include "Voxel/Rendering/VoxelFineShardBuild.h"

#include "Voxel/Chunks/VoxelSectionKey.h"
#include "Voxel/Geometry/VoxelFaceVisibility.h"
#include "Voxel/Geometry/VoxelCollisionBuilder.h"
#include "Voxel/Task/VoxelBoundedAllocation.h"
#include "HAL/ThreadSafeCounter64.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace
{
	struct FFineFaceKey
	{
		bool bVisible = false;
		FVoxelRuntimeFaceRef Texture;
		EVoxelRenderGroup Group = EVoxelRenderGroup::Opaque;
		EVoxelMeshCollisionMode CollisionMode = EVoxelMeshCollisionMode::None;
		bool operator==(const FFineFaceKey& InOther) const = default;
	};

	struct FBatchPlan
	{
		uint32 Key = 0;
		int32 Vertices = 0;
		int32 Indices = 0;
	};

	struct FPrimitiveWorkspace
	{
		FVector Vertices[4];
		FVector2D UV[4];
	};

	struct FBuildPlan
	{
		TArray<FBatchPlan> Batches;
		FVoxelFineMeshEstimate Estimate;
		int32 WorldModelCount = 0;
	};

	uint32 BatchKey(const EVoxelRenderGroup InGroup, const uint16 InBank, const EVoxelMeshCollisionMode InCollisionMode,
		const uint8 InAtom)
	{
		return (uint32(InAtom) << 28) | (uint32(InCollisionMode) << 24) | (uint32(InGroup) << 16) | InBank;
	}

	EVoxelMeshCollisionMode CollisionMode(const FVoxelRuntimeDefinition& InDefinition)
	{
		if (InDefinition.bSolid) return EVoxelMeshCollisionMode::Blocking;
		if (InDefinition.Shape == EVoxelShapeKind::Fluid) return EVoxelMeshCollisionMode::WaterOverlap;
		if (InDefinition.Shape == EVoxelShapeKind::Custom && InDefinition.RenderGroup == EVoxelRenderGroup::Foliage)
			return EVoxelMeshCollisionMode::FoliageOverlap;
		return EVoxelMeshCollisionMode::None;
	}

	bool SupportsSharedBlockingMesh(const FVoxelRuntimeDefinition& InDefinition)
	{
		return InDefinition.bSolid ? InDefinition.bOccludes && InDefinition.Shape == EVoxelShapeKind::FullCube : !InDefinition.bOccludes;
	}

	bool SupportsSharedBlockingMesh(const FVoxelBlockState InBlock, const FVoxelRegistrySnapshot& InRegistry)
	{
		if (InBlock.IsAir()) return true;
		const auto* Definition = InRegistry.Find(InBlock.TypeId);
		if (!Definition) return false;
		return SupportsSharedBlockingMesh(*Definition);
	}

	int32 LowerBound(const TArray<FBatchPlan>& InPlans, const uint32 InKey)
	{
		int32 First = 0;
		int32 Last = InPlans.Num();
		while (First < Last)
		{
			const int32 Middle = First + (Last - First) / 2;
			if (InPlans[Middle].Key < InKey)
			{
				First = Middle + 1;
			}
			else
			{
				Last = Middle;
			}
		}
		return First;
	}

	uint64 AttributeBytes(const int32 InVertices, const int32 InIndices)
	{
		using namespace VoxelBoundedAllocation;
		return 2 * ArrayBytes<FVector>(InVertices) + 3 * ArrayBytes<FVector2D>(InVertices) +
			ArrayBytes<FLinearColor>(InVertices) + ArrayBytes<FProcMeshTangent>(InVertices) +
			ArrayBytes<int32>(InIndices);
	}

	bool ReserveMesh(FVoxelMeshBuffers& InMesh, const FBatchPlan& InPlan)
	{
		using namespace VoxelBoundedAllocation;
		return Reserve(InMesh.Vertices, InPlan.Vertices, ArrayBytes<FVector>(InPlan.Vertices)) &&
			Reserve(InMesh.Normals, InPlan.Vertices, ArrayBytes<FVector>(InPlan.Vertices)) &&
			Reserve(InMesh.UV0, InPlan.Vertices, ArrayBytes<FVector2D>(InPlan.Vertices)) &&
			Reserve(InMesh.UV1, InPlan.Vertices, ArrayBytes<FVector2D>(InPlan.Vertices)) &&
			Reserve(InMesh.UV2, InPlan.Vertices, ArrayBytes<FVector2D>(InPlan.Vertices)) &&
			Reserve(InMesh.Colors, InPlan.Vertices, ArrayBytes<FLinearColor>(InPlan.Vertices)) &&
			Reserve(InMesh.Tangents, InPlan.Vertices, ArrayBytes<FProcMeshTangent>(InPlan.Vertices)) &&
			Reserve(InMesh.Triangles, InPlan.Indices, ArrayBytes<int32>(InPlan.Indices));
	}

	FVector2D FaceUV(const uint8 InFace, const FVector& InPosition, const int32 InSide)
	{
		if (InFace < 2)
		{
			return {InPosition.Y, InSide - InPosition.Z};
		}
		if (InFace < 4)
		{
			return {InPosition.X, InSide - InPosition.Z};
		}
		return {InPosition.X, InPosition.Y};
	}

	bool PrimitiveBound(const FVoxelSectionSnapshot& InSource, const FIntVector& InOffset, const int32 InSide,
		const FVoxelRegistrySnapshot& InRegistry, const FVoxelShapeRegistry& InShapes,
		const TAtomic<bool>& InCancel, int32& OutBound, int32& OutLocalModelCount, bool& OutKnownEmpty, bool& OutCollisionMeshCompatible)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineClassifyPiece);
		const int32 GridSide = InSource.GridSide;
		if (GridSide <= 0 || GridSide > 64 || InSide <= 0 || InSide > GridSide || InOffset.GetMin() < 0 ||
			InOffset.GetMax() > GridSide - InSide || InSource.Blocks.Num() != GridSide * GridSide * GridSide) return false;
		uint64 Count = 0;
		bool bClosedCubes = true;
		OutLocalModelCount = 0;
		OutKnownEmpty = false;
		OutCollisionMeshCompatible = true;
		const bool bFullSlab = InSide == GridSide;
		const int32 Rows = bFullSlab ? 1 : InSide;
		const int32 RowLength = bFullSlab ? GridSide * GridSide : InSide;
		for (int32 Z = 0; Z < InSide; ++Z)
		{
			if (InCancel.Load()) return false;
			for (int32 Y = 0; Y < Rows; ++Y)
			{
				const int32 First = InOffset.X + GridSide * (InOffset.Y + Y + GridSide * (InOffset.Z + Z));
				const uint32* Cursor = InSource.Blocks.GetData() + First;
				const uint32* End = Cursor + RowLength;
				while (Cursor != End)
				{
					const uint32* Run = Cursor++;
					const uint32 Packed = *Run;
					while (Cursor != End && *Cursor == Packed) ++Cursor;
					const int32 Length = int32(Cursor - Run);
					const FVoxelBlockState Block = FVoxelBlockState::Unpack(Packed);
					if (Block.IsAir())
					{
						bClosedCubes = false;
						continue;
					}
					const auto* Definition = InRegistry.Find(Block.TypeId);
					const auto* Shape = Definition ? Definition->FindShape(InShapes, Block.State) : nullptr;
					if (!Shape) return false;
					OutCollisionMeshCompatible &= SupportsSharedBlockingMesh(*Definition);
					bClosedCubes &= Definition->Shape == EVoxelShapeKind::FullCube && Definition->bOccludes &&
						(Shape->OcclusionMask & 0x3f) == 0x3f;
					if (Definition->Shape == EVoxelShapeKind::Custom)
					{
						if (Definition->WorldRenderMesh.IsNull()) return false;
						OutLocalModelCount += Length;
						Count += Length;
					}
					else Count += uint64(Length) * (Definition->Shape == EVoxelShapeKind::FullCube ? 6 : Shape->Quads.Num());
					if (Count > MAX_int32) return false;
				}
			}
		}
		OutBound = int32(Count);
		if (Count == 0)
		{
			OutKnownEmpty = true;
			return true;
		}
		if (!bClosedCubes) return true;
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineEmptyProof);
		// 内部各面已由完整遮挡形状证明；外侧仍使用原可见性规则逐格验证。
		for (uint8 Face = 0; Face < 6; ++Face)
		{
			if (InCancel.Load()) return false;
			const int32 Axis = Face / 2;
			const int32 U = (Axis + 1) % 3;
			const int32 V = (Axis + 2) % 3;
			const FIntVector Direction = VoxelCoord::Direction(Face);
			FVoxelBlockState PreviousCurrent;
			FVoxelBlockState PreviousNeighbor;
			bool bHaveHiddenPair = false;
			for (int32 Y = 0; Y < InSide; ++Y)
			{
				for (int32 X = 0; X < InSide; ++X)
				{
					FIntVector Cell = InOffset;
					Cell[Axis] += (Face & 1) ? 0 : InSide - 1;
					Cell[U] += X;
					Cell[V] += Y;
					FVoxelBlockState Current;
					FVoxelBlockState Neighbor;
					if (!InSource.TrySample(Cell, Current) ||
						!InSource.TrySample(Cell + Direction, Neighbor)) return false;
					if (bHaveHiddenPair && Current == PreviousCurrent && Neighbor == PreviousNeighbor) continue;
					OutCollisionMeshCompatible &= SupportsSharedBlockingMesh(Neighbor, InRegistry);
					if (VoxelFaceVisibility::ShouldRender(InRegistry, InShapes, Current, Neighbor, Face, nullptr)) return true;
					PreviousCurrent = Current;
					PreviousNeighbor = Neighbor;
					bHaveHiddenPair = true;
				}
			}
		}
		OutKnownEmpty = true;
		return true;
	}

	template<typename InstanceEmitterType>
	bool VisitWorldModelInstances(const FVoxelFineShardSamples& InSamples, const FVoxelFineShardKey& InPiece,
		const FIntVector& InOffset, int32 InLocalModelCount, const FVoxelRegistrySnapshot& InRegistry, const TAtomic<bool>& InCancel,
		InstanceEmitterType&& InEmitInstance)
	{
		const int32 InSide = InPiece.SideCells;
		const auto EmitModel = [&](const FVoxelRuntimeDefinition& Definition, const FIntVector& Owner, const FIntVector& Presentation)
		{
			if (Definition.WorldRenderMesh.IsNull()) return false;
			InEmitInstance(Definition, Owner, Presentation);
			return true;
		};
		for (int32 Z = 0; Z < InSide && InLocalModelCount > 0; ++Z)
		{
			if (InCancel.Load()) return false;
			for (int32 Y = 0; Y < InSide && InLocalModelCount > 0; ++Y)
			{
				for (int32 X = 0; X < InSide && InLocalModelCount > 0; ++X)
				{
					const FIntVector Cell(X, Y, Z);
					FVoxelBlockState Block;
					if (!InSamples.Snapshot.TrySample(InOffset + Cell, Block)) return false;
					const FVoxelRuntimeDefinition* Definition = InRegistry.Find(Block.TypeId);
					if (!Definition || Definition->Shape != EVoxelShapeKind::Custom) continue;
					if (!EmitModel(*Definition, Cell, Cell)) return false;
					--InLocalModelCount;
				}
			}
		}
		if (InLocalModelCount != 0) return false;
		const auto Bounds = InPiece.Bounds();
		for (const FVoxelFineExternalModel& Model : InSamples.ExternalModels)
		{
			if (!Bounds.Contains(Model.PresentationCell)) continue;
			const auto* Definition = InRegistry.Find(Model.TypeId);
			if (!Definition || Definition->Shape != EVoxelShapeKind::Custom ||
				!EmitModel(*Definition, Model.Owner - InPiece.Min, Model.PresentationCell - InPiece.Min)) return false;
		}
		return true;
	}

	// Count and Build share this traversal. The immutable shape registry is validated
	// for every state/rotation before admission, so all primitives stay in their cell.
	// Each traversal stays inside one publication atom, including when a Piece spans multiple atoms.
	template<typename EmitterType>
	bool VisitFinePrimitives(const FVoxelSectionSnapshot& InSource, const FIntVector& InSampleOffset,
		const FIntVector& InTextureOffset, const int32 InSide, const int32 InTextureSide,
		const double InRepeats, const FVoxelRegistrySnapshot& InRegistry,
		const FVoxelShapeRegistry& InShapes, TArray<FFineFaceKey>& InMask,
		const TAtomic<bool>& InCancel, bool& InOutCollisionMeshCompatible, EmitterType&& InEmit)
	{
		const auto Visible = [&](const FIntVector& Cell, const FVoxelBlockState Block,
			const uint8 Face, const FVoxelShapeQuad* Quad)
		{
			FVoxelBlockState Neighbor;
			if (!InSource.TrySample(InSampleOffset + Cell + VoxelCoord::Direction(Face), Neighbor)) return false;
			const int32 SectionCoordinate = (InSampleOffset + Cell)[Face / 2] & (VoxelBlock::Size - 1);
			if ((Face & 1) ? SectionCoordinate == 0 : SectionCoordinate == VoxelBlock::Size - 1)
				InOutCollisionMeshCompatible &= SupportsSharedBlockingMesh(Neighbor, InRegistry);
			return VoxelFaceVisibility::ShouldRender(InRegistry, InShapes, Block, Neighbor, Face, Quad);
		};
		FPrimitiveWorkspace Workspace;
		for (uint8 Face = 0; Face < 6; ++Face)
		{
			const int32 Axis = Face / 2;
			const int32 U = (Axis + 1) % 3;
			const int32 V = (Axis + 2) % 3;
			for (int32 Slice = 0; Slice < InSide; ++Slice)
			{
				if (InCancel.Load())
				{
					return false;
				}
				for (FFineFaceKey& Entry : InMask)
				{
					Entry.bVisible = false;
				}
				for (int32 Y = 0; Y < InSide; ++Y)
				{
					for (int32 X = 0; X < InSide; ++X)
					{
						FIntVector Cell(0);
						Cell[Axis] = Slice;
						Cell[U] = X;
						Cell[V] = Y;
						FVoxelBlockState Block;
						if (!InSource.TrySample(InSampleOffset + Cell, Block))
						{
							return false;
						}
						const auto* Definition = InRegistry.Find(Block.TypeId);
						if (Block.IsAir() || !Definition || Definition->Shape != EVoxelShapeKind::FullCube ||
							!Visible(Cell, Block, Face, nullptr))
						{
							continue;
						}
						FFineFaceKey& Entry = InMask[X + InSide * Y];
						Entry.bVisible = true;
						Entry.Group = Definition->RenderGroup;
						Entry.CollisionMode = CollisionMode(*Definition);
						Entry.Texture = Definition->Face(Block.State,
							FVoxelShapeRegistry::RotateFace(Face, uint8((4 - (Block.State & 3)) & 3)));
					}
				}
				for (int32 Y = 0; Y < InSide; ++Y)
				{
					for (int32 X = 0; X < InSide;)
					{
						const FFineFaceKey Key = InMask[X + InSide * Y];
						if (!Key.bVisible)
						{
							++X;
							continue;
						}
						int32 Width = 1;
						int32 Height = 1;
						while (X + Width < InSide && InMask[X + Width + InSide * Y] == Key)
						{
							++Width;
						}
						bool bStop = false;
						while (Y + Height < InSide && !bStop)
						{
							for (int32 DX = 0; DX < Width; ++DX)
							{
								if (InMask[X + DX + InSide * (Y + Height)] != Key)
								{
									bStop = true;
									break;
								}
							}
							if (!bStop)
							{
								++Height;
							}
						}
						const int32 PX[] = {X, X + Width, X + Width, X};
						const int32 PY[] = {Y, Y, Y + Height, Y + Height};
						for (int32 Index = 0; Index < 4; ++Index)
						{
							FVector& Vertex = Workspace.Vertices[Index];
							Vertex = FVector::ZeroVector;
							Vertex[Axis] = Slice + ((Face & 1) ? 0 : 1);
							Vertex[U] = PX[Index];
							Vertex[V] = PY[Index];
							Workspace.UV[Index] = FaceUV(Face, Vertex + FVector(InTextureOffset), InTextureSide) * InRepeats;
						}
						if (Face & 1)
						{
							Swap(Workspace.Vertices[1], Workspace.Vertices[3]);
							Swap(Workspace.UV[1], Workspace.UV[3]);
						}
						if (!InEmit(Key.Group, Key.CollisionMode, Key.Texture, Workspace.Vertices, Workspace.UV, FVector::ZeroVector, false))
						{
							return false;
						}
						for (int32 DY = 0; DY < Height; ++DY)
						{
							for (int32 DX = 0; DX < Width; ++DX)
							{
								InMask[X + DX + InSide * (Y + DY)].bVisible = false;
							}
						}
						X += Width;
					}
				}
			}
		}
		for (int32 Z = 0; Z < InSide; ++Z)
		{
			if (InCancel.Load())
			{
				return false;
			}
			for (int32 Y = 0; Y < InSide; ++Y)
			{
				for (int32 X = 0; X < InSide; ++X)
				{
					const FIntVector Cell(X, Y, Z);
					FVoxelBlockState Block;
					if (!InSource.TrySample(InSampleOffset + Cell, Block))
					{
						return false;
					}
					const auto* Definition = InRegistry.Find(Block.TypeId);
					if (Block.IsAir() || !Definition || Definition->Shape == EVoxelShapeKind::FullCube)
					{
						continue;
					}
					const auto* Shape = Definition->FindShape(InShapes, Block.State);
					if (!Shape)
					{
						return false;
					}
					for (const FVoxelShapeQuad& Quad : Shape->Quads)
					{
						if (Quad.bBoundary && !Visible(Cell, Block, Quad.Face, &Quad))
						{
							continue;
						}
						if (!InEmit(Definition->RenderGroup, CollisionMode(*Definition), Definition->Face(Block.State, Quad.MaterialFace),
							Quad.Vertices, Quad.UV, FVector(Cell), false))
						{
							return false;
						}
					}
				}
			}
		}
		return true;
	}
}

FVoxelFineShardMeshing::FVoxelFineShardMeshing(
	TSharedRef<const FVoxelFineShardSamples, ESPMode::ThreadSafe> InSamples,
	TSharedRef<const FVoxelRegistrySnapshot, ESPMode::ThreadSafe> InRegistry,
	TSharedRef<const FVoxelShapeRegistry, ESPMode::ThreadSafe> InShapes,
	TSharedRef<FVoxelTerrainResources, ESPMode::ThreadSafe> InResources,
	const FVoxelGenerationConsumerKey& InConsumer, const double InBlockSizeCm, const double InTextureRepeatsPerCell)
	: Samples(InSamples), Registry(InRegistry), Shapes(InShapes), Resources(InResources),
	Consumer(InConsumer), TextureRepeatsPerCell(InTextureRepeatsPerCell), BlockSizeCm(InBlockSizeCm)
{
}

FVoxelFineMeshEstimate FVoxelFineShardMeshing::MinimumPieceMemory(const int32 InSideCells, const int32 InBatchBound)
{
	check(InSideCells > 0 && InSideCells <= 64 && InBatchBound >= 0);
	using namespace VoxelBoundedAllocation;
	FVoxelFineMeshEstimate Estimate;
	Estimate.MaskBytes = ArrayBytes<FFineFaceKey>(InSideCells * InSideCells);
	Estimate.MetadataBytes = sizeof(FBuildPlan) + sizeof(FPrimitiveWorkspace) + ArrayBytes<FBatchPlan>(InBatchBound);
	Estimate.WorkingBytes = Estimate.MaskBytes;
	Estimate.AdditionalPeakBytes = Estimate.MetadataBytes + Estimate.WorkingBytes;
	return Estimate;
}

void FVoxelFineShardMeshing::VisitResourceSources(FVoxelGenerationRequiredSourceScope::FVisit InVisit) const
{
	const auto Visit = [&](const FVoxelTerrainResourceLease* InLease)
	{
		if (InLease && InLease->IsOwnedBy(*Resources))
		{
			FVoxelGenerationRequiredSourceScope::VisitLease(InLease, InVisit);
		}
	};
	Visit(Samples ? Samples->ResourceLease.Get() : nullptr);
	Visit(Samples && Samples->OverlayVersion ? Samples->OverlayVersion->ResourceLease.Get() : nullptr);
	Visit(PendingLease.Get());
	Visit(CapacityWorkingLease.Get());
	Visit(CapacityResultLease.Get());
	if (Geometry)
	{
		Visit(Geometry->MetadataLease.Get());
		if (Geometry->FluidMask) Visit(Geometry->FluidMask->ResourceLease.Get());
		Visit(Geometry->OverlayVersion ? Geometry->OverlayVersion->ResourceLease.Get() : nullptr);
		for (const auto& Blocking : Geometry->BlockingGeometry)
		{
			if (Blocking) Visit(Blocking->ResourceLease.Get());
		}
		for (const FVoxelFineMeshPiece& Piece : Geometry->Pieces)
		{
			Visit(Piece.Mesh ? Piece.Mesh->ResourceLease.Get() : nullptr);
		}
	}
}

bool FVoxelFineShardMeshing::Initialize(const uint64 InMaximumPieceBytes,
	const uint64 InMaximumTotalGeometryBytes, FString& OutError)
{
	if (State != EVoxelFineBuildProgress::None || !Samples || InMaximumPieceBytes == 0 ||
		InMaximumTotalGeometryBytes == 0 || !FMath::IsFinite(TextureRepeatsPerCell) || TextureRepeatsPerCell <= 0.0 ||
		!FMath::IsFinite(BlockSizeCm) || BlockSizeCm <= 0.0 ||
		!Consumer.IsValid() || (Consumer.Kind != EVoxelGenerationConsumerKind::FineShard &&
			Consumer.Kind != EVoxelGenerationConsumerKind::F0Section) ||
		Consumer.WorldEpoch != Samples->Attempt.Input.WorldEpoch || Consumer.OwnerIncarnation != Samples->Attempt.Input.Incarnation ||
		Consumer.RequestSerial != Samples->Attempt.Serial ||
		(Consumer.Kind == EVoxelGenerationConsumerKind::FineShard &&
			(Consumer.Min != Samples->Attempt.Input.Shard.Min || Consumer.Max != Samples->Attempt.Input.Shard.Bounds().Max)) ||
		(Consumer.Kind == EVoxelGenerationConsumerKind::F0Section &&
			(Consumer.SpatialKind != EVoxelGenerationSpatialKind::Section || Samples->Attempt.Input.Shard.SideCells != VoxelBlock::Size ||
				Consumer.Min * VoxelBlock::Size != Samples->Attempt.Input.Shard.Min)) || !Samples->ResourceLease ||
		!Samples->ResourceLease->IsOwnedBy(*Resources) || Samples->ResourceLease->Bytes() < Samples->AllocatedBytes() || !Samples->Attempt.Input.Shard.Validate(OutError) ||
		!Shapes->ValidateCellBounds(OutError))
	{
		if (OutError.IsEmpty())
		{
			OutError = TEXT("Fine mesher requires a complete immutable input and its reservation");
		}
		return false;
	}
	FVoxelGenerationRequiredSourceScope SourceScope(&Resources.Get(), this,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			static_cast<const FVoxelFineShardMeshing*>(InContext)->VisitResourceSources(InVisit);
		});
	const int32 Side = Samples->Attempt.Input.Shard.SideCells;
	const bool bProvenEmpty = Samples->EmptyProof != EVoxelFineEmptyProof::None;
	if (Samples->Snapshot.GridSide != Side ||
		(bProvenEmpty && (Side != VoxelBlock::Size || !Samples->ExternalModels.IsEmpty())) ||
		Samples->Snapshot.Blocks.Num() != (bProvenEmpty ? 0 : Side * Side * Side))
	{
		OutError = TEXT("Fine samples have an invalid grid");
		return false;
	}
	for (const uint32 Packed : Samples->Snapshot.Blocks)
	{
		if (!Registry->IsValid(FVoxelBlockState::Unpack(Packed)))
		{
			OutError = TEXT("Fine samples contain an invalid block");
			return false;
		}
	}
	for (int32 Face = 0; !bProvenEmpty && Face < 6; ++Face)
	{
		if (!Samples->Snapshot.Known[Face] || Samples->Snapshot.Halo[Face].Num() != Side * Side)
		{
			OutError = TEXT("DependencyNotReady: Fine halo is incomplete");
			return false;
		}
		for (const uint32 Packed : Samples->Snapshot.Halo[Face])
		{
			if (!Registry->IsValid(FVoxelBlockState::Unpack(Packed)))
			{
				OutError = TEXT("Fine halo contains an invalid block");
				return false;
			}
		}
	}
	uint32 MaximumGroup = 0;
	uint32 MaximumBank = 0;
	for (const FVoxelRuntimeDefinition& Definition : Registry->Definitions)
	{
		MaximumGroup = FMath::Max(MaximumGroup, uint32(Definition.RenderGroup));
		for (int32 Face = 0; Face < 6; ++Face)
		{
			MaximumBank = FMath::Max(MaximumBank, uint32(Definition.Faces[Face].Bank));
		}

	}
	MaximumBatchCount = Registry->Definitions.IsEmpty() ? 0 : int32(4 * (MaximumGroup + 1) * (MaximumBank + 1));
	MaximumPieceBytes = InMaximumPieceBytes;
	MaximumTotalGeometryBytes = InMaximumTotalGeometryBytes;
	const int32 PieceSide = FMath::Min(Side, 2 * VoxelBlock::Size);
	const int32 AtomsPerAxis = FMath::Max(1, Side / VoxelBlock::Size);
	const int32 Count = AtomsPerAxis * AtomsPerAxis * AtomsPerAxis;
	const uint64 MetadataBytes = VoxelBoundedAllocation::WorkerSharedBytes<FVoxelFineShardGeometry>() +
		VoxelBoundedAllocation::ArrayBytes<FVoxelFineMeshPiece>(Count);
	if (MetadataBytes > MaximumTotalGeometryBytes)
	{
		CapacityReason = EVoxelFineCapacityReason::CapacityUnachievable;
		OutError = TEXT("CapacityUnachievable: Fine 元数据超过单 Shard 上限");
		return false;
	}
	if (VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Working,
		VoxelBoundedAllocation::ArrayBytes<FVoxelFineShardKey>(Count), PendingLease,
		OutError, CapacityVersion, 0, MetadataBytes, 1) != EVoxelTerrainResourceAdmission::Granted)
	{
		return false;
	}
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> MetadataLease;
	if (VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Staged,
		MetadataBytes, MetadataLease, OutError, CapacityVersion) != EVoxelTerrainResourceAdmission::Granted)
	{
		PendingLease.Reset();
		return false;
	}
	Geometry = VoxelBoundedAllocation::MakeWorkerShared<FVoxelFineShardGeometry>(MetadataLease);
	Geometry->MetadataLease = MoveTemp(MetadataLease);
	Geometry->Attempt = Samples->Attempt;
	Geometry->GeometryIdentity = FGuid::NewGuid();
	Geometry->RegistrationLease = Samples->RegistrationLease;
	Geometry->OverlayVersion = Samples->OverlayVersion;
	Geometry->bKnownEmpty = true;
	Geometry->EmptyProof = Samples->EmptyProof;
	if (!ReserveMetadata(Count, Count, OutError))
	{
		Abort();
		return false;
	}
	for (int32 Z = 0; Z < Side; Z += PieceSide)
	{
		for (int32 Y = 0; Y < Side; Y += PieceSide)
		{
			for (int32 X = 0; X < Side; X += PieceSide)
			{
				Pending.Add({Samples->Attempt.Input.Shard.Min + FIntVector(X, Y, Z), PieceSide});
			}
		}
	}
	GeometryBytes = Geometry->GetAllocatedBytes();
	CapacityVersion = Resources->ReleaseVersionExcludingOwner(Consumer);
	State = EVoxelFineBuildProgress::Working;
	OutError.Reset();
	return true;
}

bool FVoxelFineShardMeshing::ReserveMetadata(const int32 InPendingCount, const int32 InPieceCount, FString& OutError)
{
	using namespace VoxelBoundedAllocation;
	const uint64 PendingBytes = FMath::Max<uint64>(Pending.GetAllocatedSize(), ArrayBytes<FVoxelFineShardKey>(InPendingCount));
	const uint64 PiecesBytes = FMath::Max<uint64>(Geometry->Pieces.GetAllocatedSize(), ArrayBytes<FVoxelFineMeshPiece>(InPieceCount));
	const uint64 GeometryBase = WorkerSharedBytes<FVoxelFineShardGeometry>();
	const uint64 ExistingResults = Geometry->GetAllocatedBytes() - GeometryBase - Geometry->Pieces.GetAllocatedSize();
	if (ExistingResults + GeometryBase + PiecesBytes > MaximumTotalGeometryBytes)
	{
		CapacityReason = EVoxelFineCapacityReason::CapacityUnachievable;
		OutError = TEXT("CapacityUnachievable: Fine subdivision metadata exceeds Shard limit");
		return false;
	}
	if (InPendingCount > Pending.Max())
	{
		const uint64 Peak = Pending.GetAllocatedSize() + PendingBytes;
		const uint64 ResultPeak = GeometryBase + Geometry->Pieces.GetAllocatedSize() + PiecesBytes;
		const uint64 AdditionalResult = InPieceCount > Geometry->Pieces.Max()
			? ResultPeak - Geometry->MetadataLease->Bytes() : 0;
		const auto Admission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Working,
			Peak, PendingLease, OutError, CapacityVersion, 0, AdditionalResult);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			CapacityReason = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
				? EVoxelFineCapacityReason::WorkingTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable;
			RequiredWorkingBytes = Peak - PendingLease->Bytes();
			return false;
		}
		if (!Reserve(Pending, InPendingCount, PendingBytes))
		{
			CapacityReason = EVoxelFineCapacityReason::CapacityUnachievable;
			OutError = TEXT("EstimateMismatch: Fine pending allocator capacity");
			return false;
		}
		verify(PendingLease->TryResize(Pending.GetAllocatedSize()) == EVoxelTerrainResourceAdmission::Granted);
	}
	if (InPieceCount > Geometry->Pieces.Max())
	{
		const uint64 Peak = GeometryBase + Geometry->Pieces.GetAllocatedSize() + PiecesBytes;
		const auto Admission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Staged,
			Peak, Geometry->MetadataLease, OutError, CapacityVersion);
		if (Admission != EVoxelTerrainResourceAdmission::Granted)
		{
			CapacityReason = Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
				? EVoxelFineCapacityReason::ResultTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable;
			RequiredResultBytes = Peak - Geometry->MetadataLease->Bytes();
			return false;
		}
		if (!Reserve(Geometry->Pieces, InPieceCount, PiecesBytes))
		{
			CapacityReason = EVoxelFineCapacityReason::CapacityUnachievable;
			OutError = TEXT("EstimateMismatch: Fine pieces allocator capacity");
			return false;
		}
		verify(Geometry->MetadataLease->TryResize(GeometryBase + Geometry->Pieces.GetAllocatedSize()) == EVoxelTerrainResourceAdmission::Granted);
	}
	GeometryBytes = Geometry->GetAllocatedBytes();
	return true;
}

EVoxelFineBuildProgress FVoxelFineShardMeshing::Block(const EVoxelFineCapacityReason InReason,
	const uint64 InWorkingBytes, const uint64 InResultBytes)
{
	CapacityReason = InReason;
	RequiredWorkingBytes = InWorkingBytes;
	RequiredResultBytes = InResultBytes;
	bCapacityResumable = InReason != EVoxelFineCapacityReason::CapacityUnachievable;
	State = bCapacityResumable ? EVoxelFineBuildProgress::CapacityBlocked : EVoxelFineBuildProgress::Failed;
	if (!bCapacityResumable)
	{
		Abort();
	}
	return State;
}

bool FVoxelFineShardMeshing::SplitPending(FString& OutError)
{
	const FVoxelFineShardKey Key = Pending.Last();
	if (Key.SideCells == 1)
	{
		Block(EVoxelFineCapacityReason::CapacityUnachievable, RequiredWorkingBytes, RequiredResultBytes);
		OutError = TEXT("CapacityUnachievable: minimum Fine piece exceeds its hard limit");
		return false;
	}
	if (!ReserveMetadata(Pending.Num() + 7, Geometry->Pieces.Num() + Pending.Num() + 7, OutError))
	{
		BlockedPendingCount = Pending.Num() + 7;
		BlockedPieceCount = Geometry->Pieces.Num() + Pending.Num() + 7;
		Block(CapacityReason, RequiredWorkingBytes, RequiredResultBytes);
		return false;
	}
	Pending.Pop(EAllowShrinking::No);
	const int32 ChildSide = Key.SideCells / 2;
	for (int32 Child = 0; Child < 8; ++Child)
	{
		Pending.Add({Key.Min + FIntVector((Child & 1) ? ChildSide : 0,
			(Child & 2) ? ChildSide : 0, (Child & 4) ? ChildSide : 0), ChildSide});
	}
	OutError.Reset();
	return true;
}

EVoxelFineBuildProgress FVoxelFineShardMeshing::Advance(const TAtomic<bool>& InCancel, FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineMeshBuild);
	if (State == EVoxelFineBuildProgress::Canceled || State == EVoxelFineBuildProgress::Failed ||
		State == EVoxelFineBuildProgress::ResultTaken)
	{
		return State;
	}
	if (InCancel.Load())
	{
		Abort();
		State = EVoxelFineBuildProgress::Canceled;
		OutError = TEXT("Canceled");
		return State;
	}
	if (State == EVoxelFineBuildProgress::CapacityBlocked || State == EVoxelFineBuildProgress::Complete)
	{
		return State;
	}
	if (State != EVoxelFineBuildProgress::Working || !Geometry || !Samples)
	{
		OutError = TEXT("Fine mesher has no admitted work");
		Abort();
		State = EVoxelFineBuildProgress::Failed;
		return State;
	}
	FVoxelGenerationRequiredSourceScope SourceScope(&Resources.Get(), this,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			static_cast<const FVoxelFineShardMeshing*>(InContext)->VisitResourceSources(InVisit);
		});
	if (Pending.IsEmpty())
	{
		if (Samples->EmptyProof == EVoxelFineEmptyProof::None && FluidCellCursor < Samples->Snapshot.Blocks.Num())
		{
			return AdvanceFluidMask(OutError);
		}
		return AdvanceBlockingGeometry(InCancel, OutError);
	}
	const FVoxelFineShardKey Key = Pending.Last();
	const FIntVector Offset = Key.Min - Samples->Attempt.Input.Shard.Min;
	int32 Bound = 0;
	int32 LocalModelCount = 0;
	bool bKnownEmpty = Samples->EmptyProof != EVoxelFineEmptyProof::None;
	bool bCollisionMeshCompatible = bKnownEmpty;
	if (!bKnownEmpty && !PrimitiveBound(Samples->Snapshot, Offset, Key.SideCells, *Registry, *Shapes, InCancel, Bound, LocalModelCount, bKnownEmpty,
		bCollisionMeshCompatible))
	{
		OutError = InCancel.Load() ? TEXT("Canceled") : TEXT("Invalid Fine primitive input");
		Abort();
		State = InCancel.Load() ? EVoxelFineBuildProgress::Canceled : EVoxelFineBuildProgress::Failed;
		return State;
	}
	const auto PieceBounds = Key.Bounds();
	int64 TotalBound = Bound;
	int64 WorldModelCount = LocalModelCount;
	for (const FVoxelFineExternalModel& Model : Samples->ExternalModels)
	{
		if (!PieceBounds.Contains(Model.PresentationCell)) continue;
		const auto* Definition = Registry->Find(Model.TypeId);
		if (!Definition || Definition->Shape != EVoxelShapeKind::Custom || Definition->WorldRenderMesh.IsNull())
		{
			OutError = TEXT("Invalid Fine external model");
			Abort();
			State = EVoxelFineBuildProgress::Failed;
			return State;
		}
		++TotalBound;
		++WorldModelCount;
		bKnownEmpty = false;
		bCollisionMeshCompatible &= !Definition->bSolid && !Definition->bOccludes;
	}
	if (TotalBound > MAX_int32)
	{
		SplitPending(OutError);
		return State;
	}
	Bound = int32(TotalBound);
	const int32 PrimitiveCount = Bound;
	const int64 DefinitionBatchBound = int64(Registry->Definitions.Num()) * 6;
	const int32 AtomSpan = FMath::Max(1, Key.SideCells / VoxelBlock::Size);
	const int32 AtomCount = AtomSpan * AtomSpan * AtomSpan;
	Bound = bKnownEmpty ? 0 : int32(FMath::Min<int64>(Bound,
		AtomCount * FMath::Min<int64>(MaximumBatchCount, DefinitionBatchBound)));
	const auto GetAtomIndex = [AtomSpan](const FIntVector& InLocalCell)
	{
		const FIntVector Atom = InLocalCell / VoxelBlock::Size;
		return uint8(Atom.X + AtomSpan * (Atom.Y + AtomSpan * Atom.Z));
	};
	const int32 TraverseSide = FMath::Min(Key.SideCells, VoxelBlock::Size);
	const auto VisitPiecePrimitives = [&](TArray<FFineFaceKey>& InMask, auto&& InEmit)
	{
		for (int32 AtomIndex = 0; AtomIndex < AtomCount; ++AtomIndex)
		{
			const FIntVector AtomOffset = FIntVector(AtomIndex % AtomSpan,
				(AtomIndex / AtomSpan) % AtomSpan, AtomIndex / (AtomSpan * AtomSpan)) * TraverseSide;
			if (!VisitFinePrimitives(Samples->Snapshot, Offset + AtomOffset, Offset + AtomOffset, TraverseSide,
				Samples->Snapshot.GridSide, TextureRepeatsPerCell, *Registry, *Shapes, InMask, InCancel, bCollisionMeshCompatible,
				[&](EVoxelRenderGroup Group, EVoxelMeshCollisionMode Mode, const FVoxelRuntimeFaceRef& Texture,
					const FVector* Vertices, const FVector2D* UV, const FVector& Cell, bool bPlant)
				{
					return InEmit(Group, Mode, Texture, Vertices, UV, Cell + FVector(AtomOffset), bPlant, uint8(AtomIndex));
				})) return false;
		}
		return true;
	};
	using namespace VoxelBoundedAllocation;
	FVoxelFineMeshEstimate Minimum = MinimumPieceMemory(TraverseSide, Bound);
	const int32 MaskCells = bKnownEmpty ? 0 : TraverseSide * TraverseSide;
	if (bKnownEmpty)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineSkipEmptyPiece);
		Minimum.MaskBytes = 0;
		Minimum.WorkingBytes = 0;
		Minimum.AdditionalPeakBytes = Minimum.MetadataBytes;
	}
	RequiredWorkingBytes = Minimum.MetadataBytes + Minimum.MaskBytes;
	RequiredResultBytes = 0;
	if (RequiredWorkingBytes > MaximumPieceBytes)
	{
		SplitPending(OutError);
		return State;
	}
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> WorkingLease = MoveTemp(CapacityWorkingLease);
	TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe> ResultLease = MoveTemp(CapacityResultLease);
	struct FLocalSources
	{
		const FVoxelTerrainResources* Resources;
		const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>* Working;
		const TSharedPtr<FVoxelTerrainResourceLease, ESPMode::ThreadSafe>* Result;
	};
	const FLocalSources LocalSources{&Resources.Get(), &WorkingLease, &ResultLease};
	FVoxelGenerationRequiredSourceScope LocalScope(&Resources.Get(), &LocalSources,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			const auto& Local = *static_cast<const FLocalSources*>(InContext);
			for (const auto* Lease : {Local.Working->Get(), Local.Result->Get()})
			{
				if (Lease && Lease->IsOwnedBy(*Local.Resources))
				{
					FVoxelGenerationRequiredSourceScope::VisitLease(Lease, InVisit);
				}
			}
		});
	const uint64 MinimumResult = WorkerSharedBytes<FVoxelSectionMeshResult>();
	const uint64 AdditionalMinimumResult = ResultLease && ResultLease->Bytes() >= MinimumResult
		? 0 : MinimumResult - (ResultLease ? ResultLease->Bytes() : 0);
	EVoxelTerrainResourcePool UnachievablePool = EVoxelTerrainResourcePool::Count;
	const auto CountAdmission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Working,
		RequiredWorkingBytes, WorkingLease, OutError, CapacityVersion, 0, AdditionalMinimumResult, ResultLease ? 0 : 1,
		&UnachievablePool);
	if (CountAdmission != EVoxelTerrainResourceAdmission::Granted)
	{
		if (UnachievablePool == EVoxelTerrainResourcePool::Working && Key.SideCells > 1)
		{
			WorkingLease.Reset();
			ResultLease.Reset();
			SplitPending(OutError);
			return State;
		}
		return Block(CountAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked
			? EVoxelFineCapacityReason::WorkingTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable,
			RequiredWorkingBytes, 0);
	}
	FBuildPlan Plan;
	Plan.Estimate = Minimum;
	Plan.WorldModelCount = int32(WorldModelCount);
	TArray<FFineFaceKey> Mask;
	if (!Reserve(Plan.Batches, Bound, ArrayBytes<FBatchPlan>(Bound)) ||
		!Reserve(Mask, MaskCells, Minimum.MaskBytes))
	{
		OutError = TEXT("EstimateMismatch: Fine count capacity");
		Abort();
		State = EVoxelFineBuildProgress::Failed;
		return State;
	}
	Mask.SetNum(MaskCells, EAllowShrinking::No);
	const auto CountEmitter = [&](EVoxelRenderGroup Group, EVoxelMeshCollisionMode InCollisionMode, const FVoxelRuntimeFaceRef& Texture,
		const FVector*, const FVector2D*, const FVector&, bool, const uint8 Atom)
	{
		const uint32 Id = BatchKey(Group, Texture.Bank, InCollisionMode, Atom);
		const int32 Index = LowerBound(Plan.Batches, Id);
		if (!Plan.Batches.IsValidIndex(Index) || Plan.Batches[Index].Key != Id)
		{
			if (Plan.Batches.Num() >= Bound)
			{
				return false;
			}
			Plan.Batches.Insert({Id, 0, 0}, Index);
		}
		FBatchPlan& Batch = Plan.Batches[Index];
		if (Batch.Vertices > MAX_int32 - 4 || Batch.Indices > MAX_int32 - 6)
		{
			return false;
		}
		Batch.Vertices += 4;
		Batch.Indices += 6;
		Plan.Estimate.MaximumVertices += 4;
		Plan.Estimate.MaximumIndices += 6;
		return true;
	};
	if (!bKnownEmpty && !VisitPiecePrimitives(Mask, CountEmitter))
	{
		OutError = InCancel.Load() ? TEXT("Canceled") : TEXT("EstimateMismatch: Fine count traversal");
		Abort();
		State = InCancel.Load() ? EVoxelFineBuildProgress::Canceled : EVoxelFineBuildProgress::Failed;
		return State;
	}
	const uint64 ActualMetadata = sizeof(Plan) + sizeof(FPrimitiveWorkspace) + Plan.Batches.GetAllocatedSize();
	const uint64 CountPeak = ActualMetadata + Mask.GetAllocatedSize();
	Mask.Empty();
	const uint64 InstanceBytes = ArrayBytes<FVoxelWorldModelInstance>(Plan.WorldModelCount);
	Plan.Estimate.ResultCapacityBytes = WorkerSharedBytes<FVoxelSectionMeshResult>() +
		ArrayBytes<FVoxelRenderBatch>(Plan.Batches.Num()) + InstanceBytes;
	for (const FBatchPlan& Batch : Plan.Batches)
	{
		Plan.Estimate.ResultCapacityBytes += AttributeBytes(Batch.Vertices, Batch.Indices);
	}
	Plan.Estimate.AdditionalPeakBytes = Minimum.MetadataBytes + Minimum.WorkingBytes + Plan.Estimate.ResultCapacityBytes;
	RequiredWorkingBytes = Minimum.MetadataBytes + Minimum.WorkingBytes;
	RequiredResultBytes = Plan.Estimate.ResultCapacityBytes;
	if (Plan.Estimate.AdditionalPeakBytes > MaximumPieceBytes || Plan.Estimate.MaximumVertices > 262144)
	{
		Plan.Batches.Empty();
		WorkingLease.Reset();
		ResultLease.Reset();
		SplitPending(OutError);
		return State;
	}
	if (GeometryBytes > MaximumTotalGeometryBytes || RequiredResultBytes > MaximumTotalGeometryBytes - GeometryBytes)
	{
		OutError = TEXT("CapacityUnachievable: counted Fine geometry exceeds the Shard hard limit");
		return Block(EVoxelFineCapacityReason::CapacityUnachievable, RequiredWorkingBytes, RequiredResultBytes);
	}
	const uint64 AdditionalResult = ResultLease && ResultLease->Bytes() >= RequiredResultBytes
		? 0 : RequiredResultBytes - (ResultLease ? ResultLease->Bytes() : 0);
	const auto WorkingAdmission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Working,
		RequiredWorkingBytes, WorkingLease, OutError, CapacityVersion, 0, AdditionalResult, ResultLease ? 0 : 1,
		&UnachievablePool);
	if (WorkingAdmission != EVoxelTerrainResourceAdmission::Granted)
	{
		if (UnachievablePool == EVoxelTerrainResourcePool::Working && Key.SideCells > 1)
		{
			Plan.Batches.Empty();
			WorkingLease.Reset();
			ResultLease.Reset();
			SplitPending(OutError);
			return State;
		}
		return Block(WorkingAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked
			? EVoxelFineCapacityReason::WorkingTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable,
			RequiredWorkingBytes, RequiredResultBytes);
	}
	const auto ResultAdmission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Staged,
		RequiredResultBytes, ResultLease, OutError, CapacityVersion);
	if (ResultAdmission != EVoxelTerrainResourceAdmission::Granted)
	{
		return Block(ResultAdmission == EVoxelTerrainResourceAdmission::CapacityBlocked
			? EVoxelFineCapacityReason::ResultTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable,
			RequiredWorkingBytes, RequiredResultBytes);
	}
	if (!Reserve(Mask, MaskCells, Minimum.MaskBytes))
	{
		OutError = TEXT("EstimateMismatch: Fine build mask capacity");
		Abort();
		State = EVoxelFineBuildProgress::Failed;
		return State;
	}
	Mask.SetNum(MaskCells, EAllowShrinking::No);
	auto Candidate = MakeWorkerShared<FVoxelSectionMeshResult>(ResultLease);
	Candidate->Stamp.WorldEpoch = Samples->Attempt.Input.WorldEpoch;
	Candidate->Stamp.Token = Samples->Attempt.Input.Incarnation;
	Candidate->Stamp.Revision = Samples->Attempt.Input.MeshRevision;
	Candidate->Stamp.Section = Samples->Snapshot.Section;
	Candidate->ResourceLease = ResultLease;
	if (!Reserve(Candidate->Batches, Plan.Batches.Num(), ArrayBytes<FVoxelRenderBatch>(Plan.Batches.Num())) ||
		!Reserve(Candidate->WorldModelInstances, Plan.WorldModelCount, InstanceBytes))
	{
		OutError = TEXT("EstimateMismatch: Fine batch capacity");
		Abort();
		State = EVoxelFineBuildProgress::Failed;
		return State;
	}
	for (const FBatchPlan& Batch : Plan.Batches)
	{
		FVoxelRenderBatch& Render = Candidate->Batches.AddDefaulted_GetRef();
		Render.Group = static_cast<EVoxelRenderGroup>((Batch.Key >> 16) & 0xff);
		Render.Bank = uint16(Batch.Key);
		Render.CollisionMode = static_cast<EVoxelMeshCollisionMode>((Batch.Key >> 24) & 0xf);
		Render.FineAtomIndex = uint8(Batch.Key >> 28);
		if (!ReserveMesh(Render.Mesh, Batch))
		{
			OutError = TEXT("EstimateMismatch: Fine attribute capacity");
			Abort();
			State = EVoxelFineBuildProgress::Failed;
			return State;
		}
	}
	const auto BuildEmitter = [&](const EVoxelRenderGroup Group, const EVoxelMeshCollisionMode InCollisionMode, const FVoxelRuntimeFaceRef& Texture,
		const FVector* Vertices, const FVector2D* UV, const FVector& Cell, const bool bPlant, const uint8 Atom)
	{
		const uint32 Id = BatchKey(Group, Texture.Bank, InCollisionMode, Atom);
		const int32 Index = LowerBound(Plan.Batches, Id);
		if (!Plan.Batches.IsValidIndex(Index) || Plan.Batches[Index].Key != Id)
		{
			return false;
		}
		FVoxelMeshBuffers& Mesh = Candidate->Batches[Index].Mesh;
		const FBatchPlan& Batch = Plan.Batches[Index];
		const int32 Base = Mesh.Vertices.Num();
		if (Base > Batch.Vertices - 4 || Mesh.Triangles.Num() > Batch.Indices - 6)
		{
			return false;
		}
		const FVector Normal = FVector::CrossProduct(Vertices[1] - Vertices[0], Vertices[2] - Vertices[0]).GetSafeNormal();
		const FVector Tangent = (Vertices[1] - Vertices[0]).GetSafeNormal();
		for (int32 Vertex = 0; Vertex < 4; ++Vertex)
		{
			Mesh.Vertices.Add(Vertices[Vertex] + Cell);
			Mesh.Normals.Add(Normal);
			Mesh.UV0.Add(UV[Vertex]);
			Mesh.UV1.Add({double(Texture.Layer), double(Texture.Frames)});
			Mesh.UV2.Add({double(Texture.FPS), 0.0});
			const float Wind = bPlant && Group == EVoxelRenderGroup::Foliage ? float(FMath::Clamp(Vertices[Vertex].Z, 0.0, 1.0)) : 0.0f;
			Mesh.Colors.Add(Group == EVoxelRenderGroup::Opaque ? Texture.Tint :
				Group == EVoxelRenderGroup::Foliage ? FLinearColor(Texture.Tint.R, Texture.Tint.G, Texture.Tint.B, Wind) : FLinearColor(Wind, 0, 1, 1));
			Mesh.Tangents.Add(FProcMeshTangent(Tangent, false));
		}
		const int32 Indices[] = {Base, Base + 2, Base + 1, Base, Base + 3, Base + 2};
		Mesh.Triangles.Append(Indices, UE_ARRAY_COUNT(Indices));
		return true;
	};
	if (!bKnownEmpty && !VisitPiecePrimitives(Mask, BuildEmitter))
	{
		OutError = InCancel.Load() ? TEXT("Canceled") : TEXT("EstimateMismatch: Fine bounded build");
		Abort();
		State = InCancel.Load() ? EVoxelFineBuildProgress::Canceled : EVoxelFineBuildProgress::Failed;
		return State;
	}
	const auto BuildInstance = [&](const FVoxelRuntimeDefinition& Definition, const FIntVector& Owner, const FIntVector& Presentation)
	{
		Candidate->WorldModelInstances.Add({Key.Min + Owner, Definition.TypeId, GetAtomIndex(Presentation)});
	};
	if (Plan.WorldModelCount > 0 && !VisitWorldModelInstances(*Samples, Key, Offset, LocalModelCount, *Registry, InCancel, BuildInstance))
	{
		OutError = InCancel.Load() ? TEXT("Canceled") : TEXT("EstimateMismatch: custom mesh build traversal");
		Abort();
		State = InCancel.Load() ? EVoxelFineBuildProgress::Canceled : EVoxelFineBuildProgress::Failed;
		return State;
	}
	Candidate->WorldModelInstances.Sort([](const FVoxelWorldModelInstance& A, const FVoxelWorldModelInstance& B)
	{
		return A.FineAtomIndex < B.FineAtomIndex;
	});
	uint64 ActualResult = WorkerSharedBytes<FVoxelSectionMeshResult>() + Candidate->Batches.GetAllocatedSize() +
		Candidate->WorldModelInstances.GetAllocatedSize();
	bool bHasTriangles = false;
	for (int32 Index = 0; Index < Candidate->Batches.Num(); ++Index)
	{
		const FVoxelMeshBuffers& Mesh = Candidate->Batches[Index].Mesh;
		if (Mesh.Vertices.Num() != Plan.Batches[Index].Vertices || Mesh.Triangles.Num() != Plan.Batches[Index].Indices)
		{
			OutError = TEXT("EstimateMismatch: Fine Count and Build disagree");
			Abort();
			State = EVoxelFineBuildProgress::Failed;
			return State;
		}
		ActualResult += Mesh.Vertices.GetAllocatedSize() + Mesh.Normals.GetAllocatedSize() + Mesh.Triangles.GetAllocatedSize() +
			Mesh.UV0.GetAllocatedSize() + Mesh.UV1.GetAllocatedSize() + Mesh.UV2.GetAllocatedSize() +
			Mesh.Colors.GetAllocatedSize() + Mesh.Tangents.GetAllocatedSize();
		bHasTriangles |= !Mesh.Triangles.IsEmpty();
	}
	if (Candidate->WorldModelInstances.Num() != Plan.WorldModelCount || ActualResult > RequiredResultBytes ||
		!Candidate->ValidateAndCache() || InCancel.Load())
	{
		OutError = InCancel.Load() ? TEXT("Canceled") : TEXT("EstimateMismatch: Fine result validation");
		Abort();
		State = InCancel.Load() ? EVoxelFineBuildProgress::Canceled : EVoxelFineBuildProgress::Failed;
		return State;
	}
	if (!Candidate->TryCompactAttributes(Resources, Consumer, OutError, &InCancel))
	{
		Abort();
		State = InCancel.Load() ? EVoxelFineBuildProgress::Canceled : EVoxelFineBuildProgress::Failed;
		return State;
	}
	ActualResult = WorkerSharedBytes<FVoxelSectionMeshResult>() + Candidate->AllocatedBytes();
	verify(ResultLease->TryResize(ActualResult) == EVoxelTerrainResourceAdmission::Granted);
	check(Geometry->Pieces.Num() < Geometry->Pieces.Max());
	Geometry->Pieces.Add({Key, Candidate, bCollisionMeshCompatible});
	Geometry->bKnownEmpty &= !bHasTriangles && Candidate->WorldModelInstances.IsEmpty();
	Geometry->PeakTemporaryBytes = FMath::Max(Geometry->PeakTemporaryBytes,
		FMath::Max(CountPeak, ActualMetadata + Mask.GetAllocatedSize()));
#if !UE_BUILD_SHIPPING
	static FThreadSafeCounter64 CompletedPieces;
	static FThreadSafeCounter64 EmptyAirPieces;
	static FThreadSafeCounter64 EmptyClosedPieces;
	if (bKnownEmpty)
	{
		if (PrimitiveCount == 0 && Samples->EmptyProof != EVoxelFineEmptyProof::Enclosed) EmptyAirPieces.Increment();
		else EmptyClosedPieces.Increment();
	}
	const int64 PieceCount = CompletedPieces.Increment();
	if (PieceCount <= 8 || PieceCount % 1024 == 0)
	{
		UE_LOG(LogTemp, Display, TEXT("Voxel Fine mesh working set: completed=%lld side=%d primitives=%d batchBound=%d batches=%d metadataBytes=%llu workingBytes=%llu resultBytes=%llu vertices=%llu indices=%llu provenEmpty=%d emptyAirTotal=%lld emptyClosedTotal=%lld"),
			PieceCount, Key.SideCells, PrimitiveCount, Bound, Plan.Batches.Num(), ActualMetadata,
			ActualMetadata + Mask.GetAllocatedSize(), ActualResult, Plan.Estimate.MaximumVertices, Plan.Estimate.MaximumIndices,
			bKnownEmpty, EmptyAirPieces.GetValue(), EmptyClosedPieces.GetValue());
	}
#endif
	++Geometry->BuildMicrosteps;
	GeometryBytes = Geometry->GetAllocatedBytes();
	CompletedVolume += uint64(Key.SideCells) * Key.SideCells * Key.SideCells;
	Pending.Pop(EAllowShrinking::No);
	if (Pending.IsEmpty())
	{
		const uint64 Side = Samples->Attempt.Input.Shard.SideCells;
		// Initial Pieces are disjoint; subdivision replaces one pending cube by its
		// eight exact children. Each committed Piece is popped once, conserving volume.
		bCoverageValidated = CompletedVolume == Side * Side * Side && GeometryBytes <= MaximumTotalGeometryBytes;
		if (!bCoverageValidated)
		{
			OutError = TEXT("Fine Piece partition does not cover the canonical Shard");
			Abort();
			State = EVoxelFineBuildProgress::Failed;
			return State;
		}
	}
	OutError.Reset();
	return State;
}

EVoxelFineBuildProgress FVoxelFineShardMeshing::AdvanceFluidMask(FString& OutError)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(Voxel_FineFluidMask);
	using namespace VoxelBoundedAllocation;
	const auto& Cells = Samples->Snapshot.Blocks;
	const int32 End = FMath::Min(Cells.Num(), FluidCellCursor + VoxelBlock::Volume);
	for (; FluidCellCursor < End; ++FluidCellCursor)
	{
		const auto CellState = FVoxelBlockState::Unpack(Cells[FluidCellCursor]);
		const auto* Definition = CellState.IsAir() ? nullptr : Registry->Find(CellState.TypeId);
		if (!Definition || Definition->Shape != EVoxelShapeKind::Fluid) continue;
		if (!BuildingFluidMask)
		{
			const int32 WordCount = FMath::DivideAndRoundUp(Cells.Num(), 32);
			const uint64 Bytes = WorkerSharedBytes<FVoxelFineFluidMask>() + ArrayBytes<uint32>(WordCount);
			if (Bytes > MaximumTotalGeometryBytes - GeometryBytes)
			{
				OutError = TEXT("CapacityUnachievable: Fine fluid mask exceeds the Shard hard limit");
				return Block(EVoxelFineCapacityReason::CapacityUnachievable, 0, Bytes);
			}
			auto Lease = MoveTemp(CapacityResultLease);
			if (!Lease)
			{
				const auto Admission = VoxelFineShardCapacity::TryReserve(Resources, Consumer,
					EVoxelTerrainResourcePool::Staged, Bytes, Lease, OutError, CapacityVersion);
				if (Admission != EVoxelTerrainResourceAdmission::Granted)
				{
					return Block(Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
						? EVoxelFineCapacityReason::ResultTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable, 0, Bytes);
				}
			}
			BuildingFluidMask = MakeWorkerShared<FVoxelFineFluidMask>(Lease);
			BuildingFluidMask->ResourceLease = MoveTemp(Lease);
			BuildingFluidMask->Words.Reserve(WordCount);
			BuildingFluidMask->Words.SetNumZeroed(WordCount);
			Geometry->FluidMask = BuildingFluidMask;
			GeometryBytes = Geometry->GetAllocatedBytes();
		}
		BuildingFluidMask->Words[FluidCellCursor / 32] |= uint32(1) << (FluidCellCursor % 32);
	}
	if (FluidCellCursor == Cells.Num()) BuildingFluidMask.Reset();
	OutError.Reset();
	return State;
}

EVoxelFineBuildProgress FVoxelFineShardMeshing::AdvanceBlockingGeometry(
	const TAtomic<bool>& InCancel, FString& OutError)
{
	using namespace VoxelBoundedAllocation;
	const FVoxelFineShardKey& Shard = Samples->Attempt.Input.Shard;
	const int32 Span = Shard.SideCells / VoxelBlock::Size;
	const int32 Count = Span * Span * Span;
	while (BlockingSectionCursor < Count)
	{
		const int32 Index = BlockingSectionCursor;
		const FIntVector Offset(Index % Span, (Index / Span) % Span, Index / (Span * Span));
		const FVoxelFineShardKey Window{Shard.Min + Offset * VoxelBlock::Size, VoxelBlock::Size};
		const bool bNeedsBlockingGeometry = Geometry->Pieces.ContainsByPredicate([&](const FVoxelFineMeshPiece& Piece)
		{
			if (Piece.bCollisionMeshCompatible) return false;
			const FIntVector Intersection = Piece.Key.Bounds().Max.ComponentMin(Window.Min + FIntVector(VoxelBlock::Size)) -
				Piece.Key.Min.ComponentMax(Window.Min);
			return Intersection.GetMin() > 0;
		});
		if (!bNeedsBlockingGeometry)
		{
			++BlockingSectionCursor;
			continue;
		}

		const uint64 ScratchBytes = sizeof(FVoxelSectionSnapshot) + VoxelBlock::Volume +
			(Span > 1 ? ArrayBytes<uint32>(VoxelBlock::Volume) + 6 * ArrayBytes<uint32>(VoxelBlock::FaceArea) : 0);
		auto WorkingLease = MoveTemp(CapacityWorkingLease);
		auto ResultLease = MoveTemp(CapacityResultLease);
		if (!WorkingLease)
		{
			const auto Admission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Working,
				ScratchBytes, WorkingLease, OutError, CapacityVersion);
			if (Admission != EVoxelTerrainResourceAdmission::Granted)
			{
				return Block(Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
					? EVoxelFineCapacityReason::WorkingTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable,
					ScratchBytes, 0);
			}
		}

		FVoxelSectionSnapshot SliceSnapshot;
		if (Span > 1 && !Slice(*Samples, Window, SliceSnapshot, OutError))
		{
			Abort();
			return State = EVoxelFineBuildProgress::Failed;
		}
		SliceSnapshot.Section = Window.Min / VoxelBlock::Size;
		const FVoxelSectionSnapshot& Snapshot = Span == 1 ? Samples->Snapshot : SliceSnapshot;
		FVoxelSectionCollisionResult Blocking;
		uint64 ResultBytes = 0;
		auto Admission = EVoxelTerrainResourceAdmission::Granted;
		const auto ReserveOutput = [&](const uint64 InBytes)
		{
			ResultBytes = InBytes;
			if (InBytes > MaximumTotalGeometryBytes - GeometryBytes)
			{
				OutError = TEXT("CapacityUnachievable: Fine blocking geometry exceeds the Shard hard limit");
				Admission = EVoxelTerrainResourceAdmission::CapacityUnachievable;
				return false;
			}
			if (!ResultLease || ResultLease->Bytes() < InBytes)
			{
				Admission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Staged,
					InBytes, ResultLease, OutError, CapacityVersion, ScratchBytes, 0, 1);
				if (Admission != EVoxelTerrainResourceAdmission::Granted) return false;
			}
			Blocking.ResourceLease = ResultLease;
			return true;
		};
		const TFunctionRef<bool(uint64)> Reserve(ReserveOutput);
		if (!FVoxelCollisionBuilder::Build(Snapshot, *Registry, *Shapes, Blocking, &InCancel, BlockSizeCm, &Reserve))
		{
			if (Admission != EVoxelTerrainResourceAdmission::Granted)
			{
				return Block(Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
					? EVoxelFineCapacityReason::ResultTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable,
					ScratchBytes, ResultBytes);
			}
			OutError = InCancel.Load() ? TEXT("Canceled") : TEXT("Invalid Fine blocking geometry");
			Abort();
			return State = InCancel.Load() ? EVoxelFineBuildProgress::Canceled : EVoxelFineBuildProgress::Failed;
		}
		Geometry->BlockingGeometry[Index] =
			MakeWorkerShared<FVoxelSectionCollisionResult>(ResultLease, MoveTemp(Blocking));
		Geometry->PeakTemporaryBytes = FMath::Max(Geometry->PeakTemporaryBytes, ScratchBytes);
		GeometryBytes += Geometry->BlockingGeometry[Index]->Bytes();
		++Geometry->BuildMicrosteps;
		++BlockingSectionCursor;
		OutError.Reset();
		return State;
	}
	Geometry->bCoverageValidated = true;
	Samples.Reset();
	OutError.Reset();
	return State = EVoxelFineBuildProgress::Complete;
}

bool FVoxelFineShardMeshing::ResumeCapacity(const uint64 InCapacityVersion, FString& OutError)
{
	if (State != EVoxelFineBuildProgress::CapacityBlocked || !bCapacityResumable)
	{
		OutError = TEXT("InvalidRequest: Fine capacity reason is not resumable");
		return false;
	}
	if (InCapacityVersion <= CapacityVersion ||
		Resources->ReleaseVersionExcludingOwner(Consumer) < InCapacityVersion)
	{
		OutError = TEXT("CapacityBlocked: Fine capacity requires a newer external resource event");
		return false;
	}
	FVoxelGenerationRequiredSourceScope SourceScope(&Resources.Get(), this,
		[](const void* InContext, FVoxelGenerationRequiredSourceScope::FVisit InVisit)
		{
			static_cast<const FVoxelFineShardMeshing*>(InContext)->VisitResourceSources(InVisit);
		});
	if (BlockedPendingCount > 0)
	{
		if (!ReserveMetadata(BlockedPendingCount, BlockedPieceCount, OutError))
		{
			Block(CapacityReason, RequiredWorkingBytes, RequiredResultBytes);
			return false;
		}
		BlockedPendingCount = 0;
		BlockedPieceCount = 0;
		RequiredWorkingBytes = 0;
		RequiredResultBytes = 0;
	}
	else
	{
		if (RequiredWorkingBytes > 0)
		{
			const uint64 AdditionalResult = CapacityResultLease && CapacityResultLease->Bytes() >= RequiredResultBytes
				? 0 : RequiredResultBytes - (CapacityResultLease ? CapacityResultLease->Bytes() : 0);
			EVoxelTerrainResourcePool UnachievablePool = EVoxelTerrainResourcePool::Count;
			const auto Admission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Working,
				RequiredWorkingBytes, CapacityWorkingLease, OutError, CapacityVersion, 0, AdditionalResult,
				RequiredResultBytes && !CapacityResultLease ? 1 : 0, &UnachievablePool);
			if (Admission != EVoxelTerrainResourceAdmission::Granted)
			{
				CapacityWorkingLease.Reset();
				CapacityResultLease.Reset();
				if (UnachievablePool == EVoxelTerrainResourcePool::Working && !Pending.IsEmpty() && Pending.Last().SideCells > 1)
				{
					if (!SplitPending(OutError))
					{
						return false;
					}
					CapacityReason = EVoxelFineCapacityReason::None;
					bCapacityResumable = false;
					State = EVoxelFineBuildProgress::Working;
					return true;
				}
				Block(Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
					? EVoxelFineCapacityReason::WorkingTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable,
					RequiredWorkingBytes, RequiredResultBytes);
				return false;
			}
		}
		if (RequiredResultBytes > 0)
		{
			const auto Admission = VoxelFineShardCapacity::TryReserve(Resources, Consumer, EVoxelTerrainResourcePool::Staged,
				RequiredResultBytes, CapacityResultLease, OutError, CapacityVersion);
			if (Admission != EVoxelTerrainResourceAdmission::Granted)
			{
				CapacityWorkingLease.Reset();
				CapacityResultLease.Reset();
				Block(Admission == EVoxelTerrainResourceAdmission::CapacityBlocked
					? EVoxelFineCapacityReason::ResultTokenUnavailable : EVoxelFineCapacityReason::CapacityUnachievable,
					RequiredWorkingBytes, RequiredResultBytes);
				return false;
			}
		}
	}
	CapacityReason = EVoxelFineCapacityReason::None;
	bCapacityResumable = false;
	State = EVoxelFineBuildProgress::Working;
	OutError.Reset();
	return true;
}

TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe> FVoxelFineShardMeshing::TakeResult()
{
	if (State != EVoxelFineBuildProgress::Complete || !Pending.IsEmpty() || !bCoverageValidated || !Geometry ||
		Geometry->GetAllocatedBytes() != GeometryBytes || GeometryBytes > MaximumTotalGeometryBytes)
	{
		return nullptr;
	}
	Geometry->MeshCapacityBytes = GeometryBytes;
	for (const auto& Piece : Geometry->Pieces)
	{
		Geometry->VertexCount += Piece.Mesh->VertexCount;
		Geometry->TriangleCount += Piece.Mesh->TriangleCount;
	}
	TSharedPtr<const FVoxelFineShardGeometry, ESPMode::ThreadSafe> Result = MoveTemp(Geometry);
	Pending.Empty();
	PendingLease.Reset();
	CapacityWorkingLease.Reset();
	CapacityResultLease.Reset();
	State = EVoxelFineBuildProgress::ResultTaken;
	return Result;
}

void FVoxelFineShardMeshing::Abort()
{
	BuildingFluidMask.Reset();
	Geometry.Reset();
	Pending.Empty();
	PendingLease.Reset();
	CapacityWorkingLease.Reset();
	CapacityResultLease.Reset();
	Samples.Reset();
	GeometryBytes = 0;
	CompletedVolume = 0;
	FluidCellCursor = 0;
	bCoverageValidated = false;
}

uint64 FVoxelFineShardMeshing::AllocatedBytes() const
{
	return sizeof(*this) + Pending.GetAllocatedSize() + (Samples ? Samples->AllocatedBytes() : 0) +
		(Geometry ? Geometry->GetAllocatedBytes() : 0);
}

bool FVoxelFineShardMeshing::IsCapacityResumable() const
{
	return State == EVoxelFineBuildProgress::CapacityBlocked && bCapacityResumable;
}

EVoxelFineCapacityReason FVoxelFineShardMeshing::GetCapacityReason() const
{
	return CapacityReason;
}
