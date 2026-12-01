#include "Voxel/Authoring/VoxelAssetMesh.h"
#include "Voxel/Authoring/VoxelAssetEditing.h"
#include "Voxel/Authoring/VoxelAssetCuboids.h"

namespace
{
	constexpr double PlaneBucketCm = 1.e-8;
	int64 PlaneBucket(double Value) { return static_cast<int64>(FMath::FloorToDouble(Value / PlaneBucketCm)); }

	void FindPlaneCandidates(const TMap<int64, TArray<int32>>& Planes, double Coordinate, TArray<int32>& OutCandidates)
	{
		const int64 Bucket = PlaneBucket(Coordinate);
		for (int64 Offset = -1; Offset <= 1; ++Offset)
			if (const TArray<int32>* Candidates = Planes.Find(Bucket + Offset)) OutCandidates.Append(*Candidates);
	}

	struct FFaceRect
	{
		double MinU, MinV, MaxU, MaxV;
	};

	void ClipFace(const FFaceRect& InFace, const FFaceRect& InOccluder, TArray<FFaceRect>& OutFaces)
	{
		const double MinU = FVoxelAssetCuboids::SameBoundary(InFace.MinU, InOccluder.MinU) ? InFace.MinU : FMath::Max(InFace.MinU, InOccluder.MinU);
		const double MinV = FVoxelAssetCuboids::SameBoundary(InFace.MinV, InOccluder.MinV) ? InFace.MinV : FMath::Max(InFace.MinV, InOccluder.MinV);
		const double MaxU = FVoxelAssetCuboids::SameBoundary(InFace.MaxU, InOccluder.MaxU) ? InFace.MaxU : FMath::Min(InFace.MaxU, InOccluder.MaxU);
		const double MaxV = FVoxelAssetCuboids::SameBoundary(InFace.MaxV, InOccluder.MaxV) ? InFace.MaxV : FMath::Min(InFace.MaxV, InOccluder.MaxV);
		if (MinU >= MaxU || MinV >= MaxV || FVoxelAssetCuboids::SameBoundary(MinU, MaxU) || FVoxelAssetCuboids::SameBoundary(MinV, MaxV)) { OutFaces.Add(InFace); return; }
		if (InFace.MinU < MinU) OutFaces.Add({InFace.MinU, InFace.MinV, MinU, InFace.MaxV});
		if (MaxU < InFace.MaxU) OutFaces.Add({MaxU, InFace.MinV, InFace.MaxU, InFace.MaxV});
		if (InFace.MinV < MinV) OutFaces.Add({MinU, InFace.MinV, MaxU, MinV});
		if (MaxV < InFace.MaxV) OutFaces.Add({MinU, MaxV, MaxU, InFace.MaxV});
	}

	void SplitFacesAt(TArray<FFaceRect>& InOutFaces, bool bAlongU, double Coordinate)
	{
		const int32 Count = InOutFaces.Num();
		for (int32 Index = 0; Index < Count; ++Index)
		{
			FFaceRect& Face = InOutFaces[Index];
			const double Minimum = bAlongU ? Face.MinU : Face.MinV;
			const double Maximum = bAlongU ? Face.MaxU : Face.MaxV;
			if (Coordinate <= Minimum || Coordinate >= Maximum || FVoxelAssetCuboids::SameBoundary(Coordinate, Minimum) || FVoxelAssetCuboids::SameBoundary(Coordinate, Maximum)) continue;
			FFaceRect Other = Face;
			if (bAlongU) { Face.MaxU = Coordinate; Other.MinU = Coordinate; }
			else { Face.MaxV = Coordinate; Other.MinV = Coordinate; }
			InOutFaces.Add(Other);
		}
	}

}

bool FVoxelAssetMesh::BuildCuboids(const TArray<FVoxelAssetCuboid>& InVoxels, const TArray<FVoxelAssetPalette>& InPalette,
	const FTransform& InTransform, FVoxelAssetMeshResult& OutMesh, FString& OutError, const TAtomic<bool>* InCancel, bool bInSmoothWeights)
{
	OutMesh = FVoxelAssetMeshResult();
	OutError.Reset();
	TMap<FGuid, const FVoxelAssetPalette*> Palette;
	for (const FVoxelAssetPalette& Entry : InPalette) Palette.Add(Entry.Id, &Entry);
	TMap<int64, TArray<int32>> MinimumPlanes[3], MaximumPlanes[3];
	for (int32 Index = 0; Index < InVoxels.Num(); ++Index)
	{
		const FVoxelAssetCuboid& Voxel = InVoxels[Index];
		if (Voxel.MinimumCm.ContainsNaN() || Voxel.SizeCm.ContainsNaN() || Voxel.SizeCm.GetMin() <= 0.0 ||
			Voxel.MinimumCm.GetAbsMax() > 1000000.0 || (Voxel.MinimumCm + Voxel.SizeCm).GetAbsMax() > 1000000.0 || !Palette.Contains(Voxel.Palette))
		{
			OutError = TEXT("Invalid voxel bounds or palette.");
			return false;
		}
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			MinimumPlanes[Axis].FindOrAdd(PlaneBucket(Voxel.MinimumCm[Axis])).Add(Index);
			MaximumPlanes[Axis].FindOrAdd(PlaneBucket(Voxel.MinimumCm[Axis] + Voxel.SizeCm[Axis])).Add(Index);
		}
	}
	TMap<FGuid, int32> Sections;
	for (int32 Index = 0; Index < InVoxels.Num(); ++Index)
	{
		if (InCancel && InCancel->Load()) { OutError = TEXT("Cuboid mesh build cancelled."); return false; }
		const FVoxelAssetCuboid& Voxel = InVoxels[Index];
		const FVoxelAssetPalette& Surface = *Palette.FindChecked(Voxel.Palette);
		int32* FoundSection = Sections.Find(Voxel.Palette);
		if (!FoundSection)
		{
			const int32 NewSection = OutMesh.Sections.AddDefaulted();
			OutMesh.Sections[NewSection].Palette = Voxel.Palette;
			FoundSection = &Sections.Add(Voxel.Palette, NewSection);
		}
		FVoxelAssetMeshSection& Section = OutMesh.Sections[*FoundSection];
		for (int32 Axis = 0; Axis < 3; ++Axis)
			for (const int32 Sign : {-1, 1})
			{
				const int32 U = (Axis + 1) % 3, V = (Axis + 2) % 3;
				const double Plane = Voxel.MinimumCm[Axis] + (Sign > 0 ? Voxel.SizeCm[Axis] : 0.0);
				TArray<FFaceRect> Faces = {{Voxel.MinimumCm[U], Voxel.MinimumCm[V], Voxel.MinimumCm[U] + Voxel.SizeCm[U], Voxel.MinimumCm[V] + Voxel.SizeCm[V]}};
				TArray<int32> Neighbors;
				FindPlaneCandidates(Sign > 0 ? MinimumPlanes[Axis] : MaximumPlanes[Axis], Plane, Neighbors);
				for (const int32 NeighborIndex : Neighbors)
				{
					if (NeighborIndex == Index) continue;
					const FVoxelAssetCuboid& Neighbor = InVoxels[NeighborIndex];
					const double NeighborPlane = Neighbor.MinimumCm[Axis] + (Sign < 0 ? Neighbor.SizeCm[Axis] : 0.0);
					if (!FVoxelAssetCuboids::SameBoundary(Plane, NeighborPlane)) continue;
					const FVoxelAssetPalette& NeighborSurface = *Palette.FindChecked(Neighbor.Palette);
					if (NeighborSurface.Surface == EVoxelAssetSurface::Translucent && Neighbor.Palette != Voxel.Palette) continue;
					const FFaceRect Occluder = {Neighbor.MinimumCm[U], Neighbor.MinimumCm[V], Neighbor.MinimumCm[U] + Neighbor.SizeCm[U], Neighbor.MinimumCm[V] + Neighbor.SizeCm[V]};
					TArray<FFaceRect> Remaining;
					for (const FFaceRect& Face : Faces) ClipFace(Face, Occluder, Remaining);
					Faces = MoveTemp(Remaining);
					if (Faces.IsEmpty()) break;
				}
				if (bInSmoothWeights && !Voxel.Weights.IsEmpty() && !Faces.IsEmpty())
				{
					// Add vertices where coplanar voxel boundaries meet this face. Without
					// these cuts a large face interpolates across a smaller weighted neighbor.
					for (const TMap<int64, TArray<int32>>* Planes : {&MinimumPlanes[Axis], &MaximumPlanes[Axis]})
					{
						TArray<int32> Candidates;
						FindPlaneCandidates(*Planes, Plane, Candidates);
						{
							for (const int32 Candidate : Candidates)
							{
								if (Candidate == Index) continue;
								const FVoxelAssetCuboid& Other = InVoxels[Candidate];
								const FVector End = Other.MinimumCm + Other.SizeCm;
								if (!FVoxelAssetCuboids::SameBoundary(Plane, Other.MinimumCm[Axis]) && !FVoxelAssetCuboids::SameBoundary(Plane, End[Axis])) continue;
								if (End[U] < Voxel.MinimumCm[U] || Other.MinimumCm[U] > Voxel.MinimumCm[U] + Voxel.SizeCm[U] ||
									End[V] < Voxel.MinimumCm[V] || Other.MinimumCm[V] > Voxel.MinimumCm[V] + Voxel.SizeCm[V]) continue;
								SplitFacesAt(Faces, true, Other.MinimumCm[U]);
								SplitFacesAt(Faces, true, End[U]);
								SplitFacesAt(Faces, false, Other.MinimumCm[V]);
								SplitFacesAt(Faces, false, End[V]);
								if (int64(Faces.Num()) * 4 + OutMesh.VertexCount > FVoxelAssetLimits().MaxVertices)
								{
									OutError = TEXT("Smoothed cuboid mesh exceeds vertex capacity.");
									return false;
								}
							}
						}
					}
				}
				for (const FFaceRect& Face : Faces)
				{
					if (int64(OutMesh.VertexCount) + 4 > FVoxelAssetLimits().MaxVertices) { OutError = TEXT("Cuboid mesh exceeds vertex capacity."); return false; }
					FVector Normal = FVector::ZeroVector;
					Normal[Axis] = Sign;
					Normal = InTransform.GetRotation().RotateVector(Normal / InTransform.GetScale3D()).GetSafeNormal();
					const int32 Base = Section.Positions.Num();
					const double Coords[4][2] = {{Face.MinU, Face.MinV}, {Face.MaxU, Face.MinV}, {Face.MaxU, Face.MaxV}, {Face.MinU, Face.MaxV}};
					for (int32 Corner = 0; Corner < 4; ++Corner)
					{
						FVector Position = FVector::ZeroVector;
						Position[Axis] = Plane; Position[U] = Coords[Corner][0]; Position[V] = Coords[Corner][1];
						TArray<FVoxelAssetWeight> Weights = Voxel.Weights;
						if (bInSmoothWeights && !Weights.IsEmpty())
						{
							TSet<int32> Touching;
							for (int32 SearchAxis = 0; SearchAxis < 3; ++SearchAxis)
							{
								for (const TMap<int64, TArray<int32>>* Planes : {&MinimumPlanes[SearchAxis], &MaximumPlanes[SearchAxis]})
								{
									TArray<int32> Candidates;
									FindPlaneCandidates(*Planes, Position[SearchAxis], Candidates);
										for (const int32 Candidate : Candidates)
										{
											const FVoxelAssetCuboid& Adjacent = InVoxels[Candidate];
											const FVector End = Adjacent.MinimumCm + Adjacent.SizeCm;
											if (!FVoxelAssetCuboids::SameBoundary(Position[SearchAxis], Adjacent.MinimumCm[SearchAxis]) && !FVoxelAssetCuboids::SameBoundary(Position[SearchAxis], End[SearchAxis])) continue;
											bool bContains = true;
											for (int32 A = 0; A < 3; ++A)
												bContains &= (Position[A] >= Adjacent.MinimumCm[A] || FVoxelAssetCuboids::SameBoundary(Position[A], Adjacent.MinimumCm[A])) && (Position[A] <= End[A] || FVoxelAssetCuboids::SameBoundary(Position[A], End[A]));
											if (bContains) Touching.Add(Candidate);
										}
								}
							}
							// Only blend the face-connected component containing this voxel;
							// separate pieces that meet at an edge or corner keep their own weights.
							TSet<int32> Connected;
							TArray<int32> Pending = {Index};
							Connected.Add(Index);
							while (!Pending.IsEmpty())
							{
								const FVoxelAssetCuboid& Current = InVoxels[Pending.Pop()];
								const FVector CurrentEnd = Current.MinimumCm + Current.SizeCm;
								for (const int32 Candidate : Touching)
								{
									if (Connected.Contains(Candidate)) continue;
									const FVoxelAssetCuboid& Other = InVoxels[Candidate];
									const FVector OtherEnd = Other.MinimumCm + Other.SizeCm;
									for (int32 ContactAxis = 0; ContactAxis < 3; ++ContactAxis)
									{
										const int32 A = (ContactAxis + 1) % 3, B = (ContactAxis + 2) % 3;
										if ((FVoxelAssetCuboids::SameBoundary(CurrentEnd[ContactAxis], Other.MinimumCm[ContactAxis]) || FVoxelAssetCuboids::SameBoundary(OtherEnd[ContactAxis], Current.MinimumCm[ContactAxis])) &&
											Current.MinimumCm[A] < OtherEnd[A] && Other.MinimumCm[A] < CurrentEnd[A] &&
											Current.MinimumCm[B] < OtherEnd[B] && Other.MinimumCm[B] < CurrentEnd[B])
										{
											Connected.Add(Candidate);
											Pending.Add(Candidate);
											break;
										}
									}
								}
							}
							TMap<FGuid, float> Accumulated;
							for (const int32 Candidate : Connected)
								for (const FVoxelAssetWeight& Weight : InVoxels[Candidate].Weights) Accumulated.FindOrAdd(Weight.Bone) += Weight.Weight;
							if (!Accumulated.IsEmpty())
							{
								Weights.Reset();
								for (const TPair<FGuid, float>& Entry : Accumulated) { FVoxelAssetWeight& Weight = Weights.AddDefaulted_GetRef(); Weight.Bone = Entry.Key; Weight.Weight = Entry.Value; }
								Weights.Sort([](const FVoxelAssetWeight& A, const FVoxelAssetWeight& B) { return A.Weight == B.Weight ? A.Bone.ToString() < B.Bone.ToString() : A.Weight > B.Weight; });
								if (Weights.Num() > 4) Weights.SetNum(4);
								float Total = 0.0f;
								for (const FVoxelAssetWeight& Weight : Weights) Total += Weight.Weight;
								for (FVoxelAssetWeight& Weight : Weights) Weight.Weight /= Total;
							}
						}
						Position = InTransform.TransformPosition(Position);
						Section.Positions.Add(Position); Section.Normals.Add(Normal);
						Section.UVs.Emplace(Coords[Corner][Sign > 0 ? 0 : 1] / 100.0, Coords[Corner][Sign > 0 ? 1 : 0] / 100.0);
						Section.Colors.Add(Surface.Color); Section.Weights.Add(MoveTemp(Weights)); OutMesh.Bounds += Position;
					}
					// Match the clockwise front faces used by the existing voxel mesher.
					if (Sign > 0) Section.Indices.Append({Base, Base + 2, Base + 1, Base, Base + 3, Base + 2});
					else Section.Indices.Append({Base, Base + 1, Base + 2, Base, Base + 2, Base + 3});
					OutMesh.VertexCount += 4;
					++OutMesh.ExposedFaces;
				}
			}
	}
	return true;
}
