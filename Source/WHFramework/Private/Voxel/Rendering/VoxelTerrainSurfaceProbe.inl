// Editor-only inspection of one acknowledged draw snapshot. The resident meshes keep no extra CPU vertices.
struct FVoxelPresentedSurfaceProbe
{
	struct FSpan
	{
		FVoxelTerrainSpatialKey Owner;
		uint64 MeshRevision = 0;
		uint64 OverlayRevision = 0;
		int32 First = 0;
		int32 Count = 0;
	};

	struct FBuffer
	{
		TSharedPtr<const FVoxelTerrainRenderChunk, ESPMode::ThreadSafe> Chunk;
		TArray<FSpan> Spans;
		FVector Origin = FVector::ZeroVector;
		EVoxelRenderGroup Group = EVoxelRenderGroup::Opaque;
		int32 SourceBatch = 0;
		int32 FirstSourceTriangle = 0;
		uint64 MeshId = 0;
		uint32 VertexCount = 0;
		uint32 IndexCount = 0;
		TUniquePtr<FRHIGPUBufferReadback> Positions;
		TUniquePtr<FRHIGPUBufferReadback> Indices;
		TUniquePtr<FRHIGPUBufferReadback> Colors;
		TUniquePtr<FRHIGPUBufferReadback> TexCoords;
	};

	FGuid Id = FGuid::NewGuid();
	uint64 Serial = 0;
	uint64 Epoch = 0;
	FBox Bounds = FBox(ForceInit);
	TArray<FBuffer> Buffers;
	TArray<FString> CoarseSourceSurfaces;
	TArray<FString> ColumnOwners;
	int32 ScannedTriangles = 0;
	int32 SpanCount = 0;
	uint64 Bytes = 0;
	double Started = FPlatformTime::Seconds();
	FString Error;
	FString Result;
	TAtomic<bool> bFinished{false};
	TAtomic<bool> bCommandPending{true};

	void Add(const TSharedPtr<const FVoxelTerrainRenderChunk, ESPMode::ThreadSafe>& Chunk,
		const FVoxelTerrainSpatialKey& Owner, const FVoxelFineContentIdentity& Content, int32 First, int32 Count)
	{
		if (!Chunk || !Chunk->bReady.Load() || First < 0 || Count <= 0 ||
			int64(First) + Count > Chunk->SourceTriangleCount)
		{
			Error = TEXT("Published range is unavailable");
			return;
		}
		if (!Bounds.Intersect(Chunk->WorldBounds)) return;
		FBuffer* Item = Buffers.FindByPredicate([&](const FBuffer& B) { return B.Chunk == Chunk; });
		if (!Item)
		{
			if (Buffers.Num() >= 64) { Error = TEXT("Draw buffer limit exceeded"); return; }
			Item = &Buffers.AddDefaulted_GetRef();
			Item->Chunk = Chunk;
			Item->Origin = Chunk->LocalToWorld.GetOrigin();
			Item->Group = Chunk->RenderGroup;
			Item->SourceBatch = Chunk->SourceBatch;
			Item->FirstSourceTriangle = Chunk->FirstSourceTriangle;
			Item->MeshId = Chunk->DrawSourceIdentity.Key;
		}
		if (++SpanCount > 2048 || Count > 65536 - ScannedTriangles)
		{
			Error = TEXT("Draw range limit exceeded");
			return;
		}
		ScannedTriangles += Count;
		Item->Spans.Add({Owner, Content.MeshRevision, Content.OverlayRevision, First, Count});
	}

	void Collect(const FPresentedSnapshot& Snapshot, double CellSize)
	{
		Serial = Snapshot.PresentationSerial;
		Epoch = Snapshot.WorldEpoch;
		const FBox Cells(Bounds.Min / CellSize, Bounds.Max / CellSize);
		const FVector Center = Cells.GetCenter();
		int32 Steps = 0;
		const auto Continue = [&]()
		{
			if ((++Steps & 127) == 0 && (Steps > 65536 || FPlatformTime::Seconds() - Started > 0.012))
				Error = TEXT("Region traversal limit exceeded");
			return Error.IsEmpty();
		};
		const auto Fine = [&](auto&& Self, const FAtomTreeNode* Node) -> void
		{
			if (!Node || !Continue() || !Bounds.Intersect(Node->Bounds)) return;
			if (Node->Atom)
			{
				const auto Key = FVoxelTerrainSpatialKey::FineSection(Node->Atom->Section);
				for (const auto& Chunk : Node->Atom->Chunks)
					Add(Chunk, Key, Node->Atom->Evidence.Content, 0, Chunk ? Chunk->SourceTriangleCount : 0);
			}
			else for (const auto& Child : Node->Children) Self(Self, Child.Get());
		};
		Fine(Fine, Snapshot.Root.Get());
		const auto Coarse = [&](auto&& Self, const FCoarseTreeNode* Node) -> void
		{
			if (!Node || !Continue() || !Cells.Intersect(Node->CellBounds)) return;
			if (!Node->Item)
			{
				for (const auto& Child : Node->Children) Self(Self, Child.Get());
				return;
			}
			const auto& Item = *Node->Item;
			if (!Item.Geometry || Item.DrawRoots.Num() != Item.Geometry->Roots.Num())
			{
				Error = TEXT("Published coarse geometry is unavailable");
				return;
			}
			const auto& Geometry = *Item.Geometry;
			const auto& Key = Geometry.Stamp.GeometryIdentity.Key;
			const auto ContainsColumn = [&Center](const FBox& Box)
			{
				return Center.X >= Box.Min.X && Center.X < Box.Max.X && Center.Y >= Box.Min.Y && Center.Y < Box.Max.Y;
			};
			const bool bCenterOwner = ContainsColumn(Item.OwnershipBounds);
			TOptional<double> NearestRawHeight;
			const auto VisitRange = [&](auto&& Recurse, int32 Index, const FVoxelTerrainCoarseDrawNode* Patch) -> void
			{
				if (!Continue()) return;
				const auto& Range = Geometry.Ranges[Index];
				const bool bInProbe = Cells.Intersect(Range.WorldCellBounds);
				const bool bAtCenter = Center.X >= Range.WorldCellBounds.Min.X && Center.X <= Range.WorldCellBounds.Max.X &&
					Center.Y >= Range.WorldCellBounds.Min.Y && Center.Y <= Range.WorldCellBounds.Max.Y;
				if (!bInProbe && !(bCenterOwner && bAtCenter)) return;
				if (!Range.IsLeaf())
				{
					for (int32 Side = 0; Side < 2; ++Side)
						Recurse(Recurse, Range.Children[Side], Patch ? Patch->Children[Side].Get() : nullptr);
					return;
				}
				const auto& Batch = Geometry.Source->Batches[Range.Batch];
				if (Batch.Group == EVoxelRenderGroup::Opaque && bAtCenter)
				{
					const auto& Mesh = Batch.Mesh;
					for (int32 Triangle = Range.FirstTriangle; Triangle < Range.FirstTriangle + Range.TriangleCount; ++Triangle)
					{
						if (!Continue()) return;
						const int32 Corner = Triangle * 3;
						if (Mesh.Normals[Mesh.Triangles[Corner]].Z <= 0.0f) continue;
						const FVector A = Geometry.WorldCellOrigin + Mesh.Vertices[Mesh.Triangles[Corner]] * Geometry.CellScale;
						const FVector B = Geometry.WorldCellOrigin + Mesh.Vertices[Mesh.Triangles[Corner + 1]] * Geometry.CellScale;
						const FVector C = Geometry.WorldCellOrigin + Mesh.Vertices[Mesh.Triangles[Corner + 2]] * Geometry.CellScale;
						const FVector Normal = FVector::CrossProduct(B - A, C - A);
						if (FMath::IsNearlyZero(Normal.Z)) continue;
						const double WeightB = FVector::CrossProduct(Center - A, C - A).Z / Normal.Z;
						const double WeightC = FVector::CrossProduct(B - A, Center - A).Z / Normal.Z;
						if (WeightB < -UE_DOUBLE_SMALL_NUMBER || WeightC < -UE_DOUBLE_SMALL_NUMBER ||
							WeightB + WeightC > 1.0 + UE_DOUBLE_SMALL_NUMBER) continue;
						const double Height = A.Z + WeightB * (B.Z - A.Z) + WeightC * (C.Z - A.Z);
						if (!NearestRawHeight.IsSet() || FMath::Abs(Height - Center.Z) < FMath::Abs(NearestRawHeight.GetValue() - Center.Z))
							NearestRawHeight = Height;
						if (Height < Cells.Min.Z || Height > Cells.Max.Z) continue;
						if (CoarseSourceSurfaces.Num() >= 128)
						{
							Error = TEXT("Coarse source surface limit exceeded");
							return;
						}
						CoarseSourceSurfaces.Add(FString::Printf(
							TEXT("{\"owner\":[%d,%d,%d,%d,%d],\"height\":%.9f,\"sourceBatch\":%d,\"sourceTriangle\":%d,\"patched\":%s}"),
							int32(Key.Representation), Key.Level, Key.Coordinate.X, Key.Coordinate.Y, Key.Coordinate.Z,
							Height * CellSize, Range.Batch, Triangle, Patch ? TEXT("true") : TEXT("false")));
					}
				}
				if (!bInProbe) return;
				if (Patch)
				{
					for (auto* Piece = Patch->FirstPiece.Get(); Piece; Piece = Piece->Next.Get())
						Add(Piece->Chunk, Key, Item.Evidence.Content, 0, Piece->Chunk ? Piece->Chunk->SourceTriangleCount : 0);
					return;
				}
				const int32 End = Range.FirstTriangle + Range.TriangleCount;
				int32 Covered = Range.FirstTriangle;
				for (auto Chunk = Item.SourceChunks[Range.Batch]; Chunk && Chunk->FirstSourceTriangle < End; Chunk = Chunk->NextSourceChunk)
				{
					if (!Continue()) return;
					const int32 First = FMath::Max(Range.FirstTriangle, Chunk->FirstSourceTriangle);
					const int32 Last = FMath::Min(End, Chunk->FirstSourceTriangle + Chunk->SourceTriangleCount);
					if (Last <= First) continue;
					if (First != Covered) { Error = TEXT("Published coarse draw range is discontinuous"); return; }
					Add(Chunk, Key, Item.Evidence.Content, First - Chunk->FirstSourceTriangle, Last - First);
					Covered = Last;
				}
				if (Covered != End) Error = TEXT("Published coarse draw range is incomplete");
			};
			for (int32 Root = 0; Root < Geometry.Roots.Num(); ++Root)
				VisitRange(VisitRange, Geometry.Roots[Root], Item.DrawRoots[Root].Get());
			if (bCenterOwner && Error.IsEmpty())
			{
				if (ColumnOwners.Num() >= 128) { Error = TEXT("Column owner limit exceeded"); return; }
				const auto& Cuts = Item.bFinalPartition ? Item.InitialStageExclusions : Item.CoverageExclusions;
				const bool bExcluded = Cuts.ContainsByPredicate([&](const FBox& Cut)
				{
					return ContainsColumn(Cut) && Center.Z >= Cut.Min.Z && Center.Z < Cut.Max.Z;
				});
				const FString RawHeight = NearestRawHeight.IsSet() ? FString::Printf(TEXT("%.9f"), NearestRawHeight.GetValue() * CellSize) : TEXT("null");
				ColumnOwners.Add(FString::Printf(
					TEXT("{\"owner\":[%d,%d,%d,%d,%d],\"id\":\"%s\",\"final\":%s,\"terrain\":%s,\"excluded\":%s,\"rawHeight\":%s}"),
					int32(Key.Representation), Key.Level, Key.Coordinate.X, Key.Coordinate.Y, Key.Coordinate.Z, *Item.SourceId.ToString(),
					Item.bFinalPartition ? TEXT("true") : TEXT("false"), Item.bProvidesTerrainCoverage ? TEXT("true") : TEXT("false"),
					bExcluded ? TEXT("true") : TEXT("false"), *RawHeight));
			}
		};
		Coarse(Coarse, Snapshot.CoarseRoot.Get());
	}

	void Finish(const FString& Triangles = FString())
	{
		Result = Error.IsEmpty()
			? FString::Printf(TEXT("{\"status\":\"complete\",\"epoch\":\"%llu\",\"serial\":\"%llu\",\"inputTriangles\":%d,\"readbackBytes\":%llu,\"coarseSourceSurfacesAtCenter\":[%s],\"columnOwnersAtCenter\":[%s],\"triangles\":[%s]}"),
				Epoch, Serial, ScannedTriangles, Bytes, *FString::Join(CoarseSourceSurfaces, TEXT(",")), *FString::Join(ColumnOwners, TEXT(",")), *Triangles)
			: FString::Printf(TEXT("{\"status\":\"incomplete\",\"reason\":\"%s\"}"), *Error);
		Buffers.Empty();
		bFinished.Store(true);
	}

	void Issue(FRHICommandListImmediate& RHICmdList)
	{
		for (auto& Item : Buffers)
		{
			const auto& VB = Item.Chunk->VertexBuffers.PositionVertexBuffer;
			const auto& IB = Item.Chunk->IndexBuffer.IndexBufferRHI;
			const auto& CB = Item.Chunk->VertexBuffers.ColorVertexBuffer;
			const auto& UV = Item.Chunk->VertexBuffers.StaticMeshVertexBuffer;
			Item.VertexCount = VB.GetNumVertices();
			Item.IndexCount = Item.Chunk->SourceTriangleCount * 3;
			const uint64 VertexBytes = uint64(Item.VertexCount) * sizeof(FVector3f);
			const uint64 IndexBytes = uint64(Item.IndexCount) * sizeof(uint32);
			const uint64 ColorBytes = uint64(Item.VertexCount) * sizeof(FColor);
			const uint64 UVBytes = uint64(Item.VertexCount) * 3 * sizeof(FVector2f);
			Bytes += VertexBytes + IndexBytes + ColorBytes + UVBytes;
			if (!VB.VertexBufferRHI || !IB || VB.GetStride() != sizeof(FVector3f) ||
				!Item.VertexCount || VertexBytes > VB.VertexBufferRHI->GetSize() || IndexBytes > IB->GetSize() ||
				!CB.VertexBufferRHI || CB.GetStride() != sizeof(FColor) || ColorBytes > CB.VertexBufferRHI->GetSize() ||
				!UV.TexCoordVertexBuffer.VertexBufferRHI || !UV.GetUseFullPrecisionUVs() || UV.GetNumTexCoords() != 3 ||
				UVBytes > UV.TexCoordVertexBuffer.VertexBufferRHI->GetSize() ||
				Bytes > 8 * 1024 * 1024)
			{
				Error = TEXT("Unsupported draw buffer or GPU readback limit exceeded");
				Finish();
				return;
			}
		}
		for (auto& Item : Buffers)
		{
			FRHIBuffer* VB = Item.Chunk->VertexBuffers.PositionVertexBuffer.VertexBufferRHI.GetReference();
			FRHIBuffer* IB = Item.Chunk->IndexBuffer.IndexBufferRHI.GetReference();
			FRHIBuffer* CB = Item.Chunk->VertexBuffers.ColorVertexBuffer.VertexBufferRHI.GetReference();
			FRHIBuffer* UV = Item.Chunk->VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.VertexBufferRHI.GetReference();
			Item.Positions = MakeUnique<FRHIGPUBufferReadback>(TEXT("VoxelSurfaceProbePositions"));
			Item.Indices = MakeUnique<FRHIGPUBufferReadback>(TEXT("VoxelSurfaceProbeIndices"));
			Item.Colors = MakeUnique<FRHIGPUBufferReadback>(TEXT("VoxelSurfaceProbeColors"));
			Item.TexCoords = MakeUnique<FRHIGPUBufferReadback>(TEXT("VoxelSurfaceProbeUVs"));
			const auto Copy = [&](FRHIBuffer* Source, FRHIGPUBufferReadback& Readback, uint32 Size)
			{
				const auto Original = RHIGetDefaultResourceState(Source->GetUsage(), false);
				RHICmdList.Transition(FRHITransitionInfo(Source, ERHIAccess::Unknown, ERHIAccess::CopySrc));
				Readback.EnqueueCopy(RHICmdList, Source, Size);
				RHICmdList.Transition(FRHITransitionInfo(Source, ERHIAccess::CopySrc, Original));
			};
			Copy(VB, *Item.Positions, Item.VertexCount * sizeof(FVector3f));
			Copy(IB, *Item.Indices, Item.IndexCount * sizeof(uint32));
			Copy(CB, *Item.Colors, Item.VertexCount * sizeof(FColor));
			Copy(UV, *Item.TexCoords, Item.VertexCount * 3 * sizeof(FVector2f));
			Item.Chunk.Reset();
		}
		bCommandPending.Store(false);
	}

	void Poll()
	{
		for (const auto& Item : Buffers)
		{
			if (!Item.Positions->IsReady() || !Item.Indices->IsReady() || !Item.Colors->IsReady() || !Item.TexCoords->IsReady())
			{
				if (FPlatformTime::Seconds() - Started > 15) { Error = TEXT("GPU readback timed out"); Finish(); }
				else bCommandPending.Store(false);
				return;
			}
		}
		int32 Emitted = 0;
		FString Triangles;
		for (int32 Buffer = 0; Buffer < Buffers.Num() && Error.IsEmpty(); ++Buffer)
		{
			const FBuffer& Item = Buffers[Buffer];
			const auto* Points = static_cast<const FVector3f*>(Item.Positions->Lock(Item.VertexCount * sizeof(FVector3f)));
			const auto* Indices = static_cast<const uint32*>(Item.Indices->Lock(Item.IndexCount * sizeof(uint32)));
			const auto* Colors = static_cast<const FColor*>(Item.Colors->Lock(Item.VertexCount * sizeof(FColor)));
			const auto* UVs = static_cast<const FVector2f*>(Item.TexCoords->Lock(Item.VertexCount * 3 * sizeof(FVector2f)));
			ON_SCOPE_EXIT
			{
				if (Points) Item.Positions->Unlock();
				if (Indices) Item.Indices->Unlock();
				if (Colors) Item.Colors->Unlock();
				if (UVs) Item.TexCoords->Unlock();
			};
			if (!Points || !Indices || !Colors || !UVs) { Error = TEXT("GPU readback mapping failed"); break; }
			for (const auto& Span : Item.Spans)
			{
				if (!Error.IsEmpty()) break;
				for (int32 Tri = Span.First; Tri < Span.First + Span.Count; ++Tri)
				{
					FVector P[3];
					FBox TriangleBounds(ForceInit);
					for (int32 Corner = 0; Corner < 3; ++Corner)
					{
						const uint32 Index = Indices[3 * Tri + Corner];
						if (Index >= Item.VertexCount) { Error = TEXT("Invalid GPU triangle index"); break; }
						P[Corner] = FVector(Points[Index]) + Item.Origin;
						TriangleBounds += P[Corner];
					}
					if (!Error.IsEmpty()) break;
					if (!Bounds.Intersect(TriangleBounds)) continue;
					if (++Emitted > 1024) { Error = TEXT("Local triangle output limit exceeded"); break; }
					if (!Triangles.IsEmpty()) Triangles.AppendChar(TEXT(','));
					const auto& K = Span.Owner;
					Triangles.Appendf(TEXT("{\"owner\":[%d,%d,%d,%d,%d],\"buffer\":%d,\"group\":%d,\"batch\":%d,\"triangle\":%d,\"meshId\":\"%llu\",\"meshRevision\":\"%llu\",\"overlayRevision\":\"%llu\",\"p\":["),
						int(K.Representation), int(K.Level), K.Coordinate.X, K.Coordinate.Y, K.Coordinate.Z, Buffer,
						int(Item.Group), Item.SourceBatch, Item.FirstSourceTriangle + Tri, Item.MeshId, Span.MeshRevision, Span.OverlayRevision);
					for (int32 I = 0; I < 3; ++I)
					{
						if (I) Triangles.AppendChar(TEXT(','));
						Triangles.Appendf(TEXT("[%.8f,%.8f,%.8f]"), P[I].X, P[I].Y, P[I].Z);
					}
					Triangles += TEXT("],\"rgbaLayerFramesFPS\":[");
					for (int32 Corner = 0; Corner < 3; ++Corner)
					{
						if (Corner) Triangles.AppendChar(TEXT(','));
						const uint32 Index = Indices[3 * Tri + Corner];
						const auto& C = Colors[Index];
						const FVector2f Layer = UVs[3 * Index + 1];
						Triangles.Appendf(TEXT("[%d,%d,%d,%d,%.6f,%.6f,%.6f]"), C.R, C.G, C.B, C.A, Layer.X, Layer.Y, UVs[3 * Index + 2].X);
					}
					Triangles += TEXT("]}");
				}
			}
		}
		Finish(Triangles);
	}
};

FString UVoxelTerrainPrimitiveComponent::BeginPresentedSurfaceProbe(FVector Center, FVector HalfExtent)
{
	if (!IsInGameThread() || !TerrainState || !TerrainState->PresentedSnapshot ||
		TerrainState->PresentedSnapshot->WorldEpoch != TerrainState->Epoch || Center.ContainsNaN() ||
		HalfExtent.ContainsNaN() || HalfExtent.GetMin() <= 0 || HalfExtent.GetMax() > 250)
		return TEXT("A live presented snapshot and positive half extents up to 250 cm are required");
	if (SurfaceProbe && !SurfaceProbe->bFinished.Load()) return TEXT("A surface probe is running");
	const auto Probe = MakeShared<FVoxelPresentedSurfaceProbe, ESPMode::ThreadSafe>();
	SurfaceProbe = Probe;
	Probe->Bounds = FBox(Center - HalfExtent, Center + HalfExtent);
	Probe->Collect(*TerrainState->PresentedSnapshot, TerrainState->CellSize);
	if (!Probe->Error.IsEmpty() || Probe->Buffers.IsEmpty()) Probe->Finish();
	else
	{
		ENQUEUE_RENDER_COMMAND(VoxelSurfaceProbeCopy)([Probe](FRHICommandListImmediate& RHICmdList) { Probe->Issue(RHICmdList); });
		FTSTicker::GetCoreTicker().AddTicker(TEXT("VoxelSurfaceProbe"), 0.05f, [Probe](float)
		{
			if (Probe->bFinished.Load()) return false;
			if (!Probe->bCommandPending.Exchange(true))
			{
				ENQUEUE_RENDER_COMMAND(VoxelSurfaceProbeRead)([Probe](FRHICommandListImmediate&) { Probe->Poll(); });
			}
			return true;
		});
	}
	const TWeakObjectPtr<UVoxelTerrainPrimitiveComponent> WeakComponent(this);
	const FGuid Id = Probe->Id;
	FTSTicker::GetCoreTicker().AddTicker(TEXT("VoxelSurfaceProbeExpiry"), 45.f, [WeakComponent, Id](float)
	{
		if (auto* Component = WeakComponent.Get(); Component && Component->SurfaceProbe && Component->SurfaceProbe->Id == Id)
			Component->SurfaceProbe.Reset();
		return false;
	});
	return Probe->Id.ToString();
}

FString UVoxelTerrainPrimitiveComponent::ReadPresentedSurfaceProbe(const FString& RequestId)
{
	if (!IsInGameThread() || !SurfaceProbe || SurfaceProbe->Id.ToString() != RequestId)
		return TEXT("{\"status\":\"unknownRequest\"}");
	if (!SurfaceProbe->bFinished.Load()) return TEXT("{\"status\":\"pending\"}");
	FString Result = MoveTemp(SurfaceProbe->Result);
	SurfaceProbe.Reset();
	return Result;
}
