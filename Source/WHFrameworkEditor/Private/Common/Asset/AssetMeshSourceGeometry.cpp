#include "Common/Asset/AssetMeshSourceGeometry.h"

#include "Animation/AnimData/IAnimationDataController.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Common/Animation/AnimationAuthoring.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "BoneWeights.h"
#include "Common/Asset/AssetMeshSourceData.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshOperations.h"
#include "MeshDescription.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "ReferenceSkeleton.h"
#include "SkeletalMeshAttributes.h"
#include "StaticToSkeletalMeshConverter.h"

namespace
{
	int32 AddCharacterMeshPart(FCharacterSourceData& Data, ECharacterSourceMeshPartKind Kind, FName Name, const FString& SourceKey,
		int32 Parent = INDEX_NONE, int32 Material = INDEX_NONE)
	{
		const FTCHARToUTF8 Key(*SourceKey);
		const FString Hash = FMD5::HashBytes(reinterpret_cast<const uint8*>(Key.Get()), Key.Length());
		FCharacterSourceMeshPart& Part = Data.Parts.AddDefaulted_GetRef();
		FGuid::ParseExact(Hash, EGuidFormats::Digits, Part.Id);
		Part.Name = Name;
		Part.Kind = Kind;
		Part.Parent = Parent;
		Part.Material = Material;
		return Data.Parts.Num() - 1;
	}

	int32 GetCharacterSection(FCharacterSourceData& Data, TMap<FIntPoint, int32>& Sections, FPolygonGroupID Group,
		FName Name, int32 Parent, int32 Material)
	{
		const FIntPoint Key(Parent, Group.GetValue());
		if (const int32* Existing = Sections.Find(Key))
		{
			return *Existing;
		}
		const FString ParentKey = Data.Parts.IsValidIndex(Parent) ? Data.Parts[Parent].Id.ToString(EGuidFormats::Digits) : TEXT("root");
		if (Name.IsNone())
		{
			Name = FName(*FString::Printf(TEXT("Section %d"), Group.GetValue() + 1));
		}
		const FString SourceKey = FString::Printf(TEXT("section|%s|%s|%d"), *ParentKey, *Name.ToString(), Group.GetValue());
		const int32 Part = AddCharacterMeshPart(Data, ECharacterSourceMeshPartKind::Section, Name, SourceKey, Parent, Material);
		Sections.Add(Key, Part);
		return Part;
	}
}

bool AssetMeshSourceGeometry::ReadMesh(USkeletalMesh& Mesh, FCharacterSourceData& Out, FString& Error)
{
	const FMeshDescription* Description = Mesh.GetMeshDescription(0);
	if (!Description || Description->Triangles().Num() == 0)
	{
		Error = TEXT("The FBX has no readable skeletal mesh triangles.");
		return false;
	}
	const FSkeletalMeshConstAttributes Attributes(*Description);
	const auto Positions = Attributes.GetVertexPositions();
	const auto Skin = Attributes.GetVertexSkinWeights();
	const auto UVs = Attributes.GetVertexInstanceUVs();
	const auto Colors = Attributes.GetVertexInstanceColors();
	const auto Normals = Attributes.GetVertexInstanceNormals();
	const auto Tangents = Attributes.GetVertexInstanceTangents();
	const auto Signs = Attributes.GetVertexInstanceBinormalSigns();
	const auto Groups = Attributes.GetPolygonGroupMaterialSlotNames();
	const FReferenceSkeleton& Ref = Mesh.GetRefSkeleton();
	for (int32 Index = 0; Index < Ref.GetRawBoneNum(); ++Index)
	{
		FCharacterSourceBone& Bone = Out.Bones.AddDefaulted_GetRef();
		Bone.Id = FGuid::NewGuid();
		Bone.Name = Ref.GetBoneName(Index);
		Bone.Parent = Ref.GetParentIndex(Index);
		Bone.LocalTransform = Ref.GetRawRefBonePose()[Index];
	}
	TArray<int32> VertexMap, CornerMap;
	VertexMap.Init(INDEX_NONE, Description->Vertices().GetArraySize());
	CornerMap.Init(INDEX_NONE, Description->VertexInstances().GetArraySize());
	for (const FVertexID Vertex : Description->Vertices().GetElementIDs())
	{
		VertexMap[Vertex.GetValue()] = Out.Vertices.Num();
		FCharacterSourceVertex& Target = Out.Vertices.AddDefaulted_GetRef();
		Target.Position = Positions[Vertex];
		for (const UE::AnimationCore::FBoneWeight W : Skin.Get(Vertex))
		{
			auto& Influence = Target.Weights.AddDefaulted_GetRef();
			Influence.Bone = W.GetBoneIndex();
			Influence.Weight = W.GetWeight();
		}
	}
	for (const FVertexInstanceID Instance : Description->VertexInstances().GetElementIDs())
	{
		CornerMap[Instance.GetValue()] = Out.Corners.Num();
		FCharacterSourceCorner& Corner = Out.Corners.AddDefaulted_GetRef();
		Corner.Vertex = VertexMap[Description->GetVertexInstanceVertex(Instance).GetValue()];
		Corner.Normal = Normals[Instance];
		Corner.Tangent = Tangents[Instance];
		Corner.BinormalSign = Signs[Instance];
		Corner.Color = FLinearColor(Colors[Instance]);
		for (int32 Channel = 0; Channel < UVs.GetNumChannels(); ++Channel)
		{
			Corner.UVs.Add(UVs.Get(Instance, Channel));
		}
	}
	TArray<int32> VertexParts;
	VertexParts.Init(INDEX_NONE, VertexMap.Num());
	if (Attributes.HasSourceGeometryParts())
	{
		const auto Names = Attributes.GetSourceGeometryPartNames();
		const auto VertexRanges = Attributes.GetSourceGeometryPartVertexOffsetAndCounts();
		for (const FSourceGeometryPartID GeometryPart : Attributes.SourceGeometryParts().GetElementIDs())
		{
			const FName PartName = Names[GeometryPart];
			const TConstArrayView<int32> Range = VertexRanges.Get(GeometryPart);
			if (PartName.IsNone() || Range.Num() != 2 || Range[0] < 0 || Range[1] <= 0 || Range[0] > VertexParts.Num() - Range[1])
			{
				continue;
			}
			const FString SourceKey = FString::Printf(TEXT("rigged|%s|%d"), *PartName.ToString(), GeometryPart.GetValue());
			const int32 Part = AddCharacterMeshPart(Out, ECharacterSourceMeshPartKind::Mesh, PartName, SourceKey);
			for (int32 Vertex = Range[0]; Vertex < Range[0] + Range[1]; ++Vertex)
			{
				VertexParts[Vertex] = Part;
			}
		}
	}
	TMap<FIntPoint, int32> Sections;
	for (const FTriangleID Triangle : Description->Triangles().GetElementIDs())
	{
		FCharacterSourceFace& Face = Out.Faces.AddDefaulted_GetRef();
		const auto TriangleCorners = Description->GetTriangleVertexInstances(Triangle);
		for (int32 I = 0; I < 3; ++I) Face.Corners[I] = CornerMap[TriangleCorners[I].GetValue()];
		const FPolygonGroupID Group = Description->GetTrianglePolygonGroup(Triangle);
		const FName Slot = Groups[Group];
		Face.Material = Mesh.GetMaterials().IndexOfByPredicate([Slot](const FSkeletalMaterial& M)
		{
			return M.ImportedMaterialSlotName == Slot || M.MaterialSlotName == Slot;
		});
		if (Face.Material == INDEX_NONE)
		{
			Error = TEXT("Unmatched imported polygon material slot: ") + Slot.ToString();
			return false;
		}
		const auto TriangleVertices = Description->GetTriangleVertices(Triangle);
		const int32 FirstPart = VertexParts[TriangleVertices[0].GetValue()];
		const int32 ParentPart = FirstPart == VertexParts[TriangleVertices[1].GetValue()] && FirstPart == VertexParts[TriangleVertices[2].GetValue()]
			? FirstPart : INDEX_NONE;
		Face.Part = GetCharacterSection(Out, Sections, Group, Slot, ParentPart, Face.Material);
	}
	return true;
}

bool AssetMeshSourceGeometry::ReadMesh(UStaticMesh& Mesh, TConstArrayView<int32> MaterialSlots, FName MeshName, const FString& SourceKey,
	FCharacterSourceData& Out, FString& Error)
{
	const FMeshDescription* Description = Mesh.GetMeshDescription(0);
	if (!Description || Description->Triangles().Num() == 0)
	{
		Error = TEXT("The source model has no readable mesh triangles.");
		return false;
	}
	const FStaticMeshConstAttributes Attributes(*Description);
	const auto Positions = Attributes.GetVertexPositions();
	const auto UVs = Attributes.GetVertexInstanceUVs();
	const auto Colors = Attributes.GetVertexInstanceColors();
	const auto Normals = Attributes.GetVertexInstanceNormals();
	const auto Tangents = Attributes.GetVertexInstanceTangents();
	const auto Signs = Attributes.GetVertexInstanceBinormalSigns();
	const auto Groups = Attributes.GetPolygonGroupMaterialSlotNames();
	const int32 MeshPart = AddCharacterMeshPart(Out, ECharacterSourceMeshPartKind::Mesh, MeshName, TEXT("static|") + SourceKey);
	TArray<int32> VertexMap, CornerMap;
	VertexMap.Init(INDEX_NONE, Description->Vertices().GetArraySize());
	CornerMap.Init(INDEX_NONE, Description->VertexInstances().GetArraySize());
	for (const FVertexID Vertex : Description->Vertices().GetElementIDs())
	{
		VertexMap[Vertex.GetValue()] = Out.Vertices.Num();
		FCharacterSourceVertex& Target = Out.Vertices.AddDefaulted_GetRef();
		Target.Position = Positions[Vertex];

	}
	for (const FVertexInstanceID Instance : Description->VertexInstances().GetElementIDs())
	{
		CornerMap[Instance.GetValue()] = Out.Corners.Num();
		FCharacterSourceCorner& Corner = Out.Corners.AddDefaulted_GetRef();
		Corner.Vertex = VertexMap[Description->GetVertexInstanceVertex(Instance).GetValue()];
		Corner.Normal = Normals[Instance];
		Corner.Tangent = Tangents[Instance];
		Corner.BinormalSign = Signs[Instance];
		Corner.Color = FLinearColor(Colors[Instance]);
		for (int32 Channel = 0; Channel < UVs.GetNumChannels(); ++Channel)
		{
			Corner.UVs.Add(UVs.Get(Instance, Channel));
		}
	}
	TMap<FIntPoint, int32> Sections;
	for (const FTriangleID Triangle : Description->Triangles().GetElementIDs())
	{
		FCharacterSourceFace& Face = Out.Faces.AddDefaulted_GetRef();
		const auto TriangleCorners = Description->GetTriangleVertexInstances(Triangle);
		for (int32 I = 0; I < 3; ++I) Face.Corners[I] = CornerMap[TriangleCorners[I].GetValue()];
		const FPolygonGroupID Group = Description->GetTrianglePolygonGroup(Triangle);
		const FName Slot = Groups[Group];
		const int32 SourceMaterial = Mesh.GetStaticMaterials().IndexOfByPredicate([Slot](const FStaticMaterial& M)
		{
			return M.ImportedMaterialSlotName == Slot || M.MaterialSlotName == Slot;
		});
		if (!MaterialSlots.IsValidIndex(SourceMaterial))
		{
			Error = TEXT("Unmatched imported polygon material slot: ") + Slot.ToString();
			return false;
		}
		Face.Material = MaterialSlots[SourceMaterial];
		Face.Part = GetCharacterSection(Out, Sections, Group, Slot, MeshPart, Face.Material);
	}
	return true;
}

void AssetMeshSourceGeometry::GetAuthoringBones(const FCharacterSourceData& Data, TArray<FAnimationAuthoringBone>& Bones)
{
	Bones.Reset(Data.Bones.Num());
	for (const FCharacterSourceBone& Bone : Data.Bones)
	{
		FAnimationAuthoringBone& Target = Bones.AddDefaulted_GetRef();
		Target.Id = Bone.Id;
		Target.Name = Bone.Name;
		Target.Parent = Data.Bones.IsValidIndex(Bone.Parent) ? Data.Bones[Bone.Parent].Id : FGuid();
		Target.LocalTransform = Bone.LocalTransform;
	}
}

namespace
{
	bool HasPartFlag(const FCharacterSourceData& Data, int32 Part, bool FCharacterSourceMeshPart::* Flag, bool Value)
	{
		for (int32 Depth = 0; Data.Parts.IsValidIndex(Part) && Depth < Data.Parts.Num(); ++Depth)
		{
			const FCharacterSourceMeshPart& Entry = Data.Parts[Part];
			if (Entry.*Flag == Value)
			{
				return true;
			}
			Part = Entry.Parent;
		}
		return false;
	}

	bool WriteCharacterSurface(const FCharacterSourceData& Data, const TArray<FName>& Slots, FMeshDescription& Description,
		FString& Error, bool bVisiblePartsOnly = false, int32 SoloPart = INDEX_NONE, const TMap<FIntPoint, int32>* PreviewSlots = nullptr)
	{
		if (Data.Vertices.IsEmpty() || Data.Faces.IsEmpty() || Slots.IsEmpty())
		{
			Error = TEXT("The character needs vertices, faces and material slots.");
			return false;
		}
		FStaticMeshAttributes Attributes(Description);
		auto Positions = Attributes.GetVertexPositions();
		auto UVs = Attributes.GetVertexInstanceUVs();
		auto Colors = Attributes.GetVertexInstanceColors();
		auto Normals = Attributes.GetVertexInstanceNormals();
		auto Tangents = Attributes.GetVertexInstanceTangents();
		auto Signs = Attributes.GetVertexInstanceBinormalSigns();
		auto Groups = Attributes.GetPolygonGroupMaterialSlotNames();
		int32 Channels = 1;
		for (const auto& Corner : Data.Corners) Channels = FMath::Max(Channels, Corner.UVs.Num());
		if (Channels > MAX_TEXCOORDS) { Error = TEXT("Too many UV channels."); return false; }
		UVs.SetNumChannels(Channels);
		for (const auto& Vertex : Data.Vertices)
		{
			if (Vertex.Position.ContainsNaN()) { Error = TEXT("Invalid vertex position."); return false; }
			const FVertexID Id = Description.CreateVertex();
			Positions[Id] = Vertex.Position;

		}
		for (const auto& Corner : Data.Corners)
		{
			if (!Data.Vertices.IsValidIndex(Corner.Vertex) || Corner.Normal.ContainsNaN() || Corner.Tangent.ContainsNaN() ||
				FVector4f(Corner.Color).ContainsNaN() || !FMath::IsFinite(Corner.BinormalSign))
			{
				Error = TEXT("Invalid mesh corner data.");
				return false;
			}
			const FVertexInstanceID Id = Description.CreateVertexInstance(FVertexID(Corner.Vertex));
			Colors[Id] = FVector4f(Corner.Color);
			Normals[Id] = Corner.Normal;
			Tangents[Id] = Corner.Tangent;
			Signs[Id] = Corner.BinormalSign;
			for (int32 Channel = 0; Channel < Corner.UVs.Num(); ++Channel)
			{
				if (Corner.UVs[Channel].ContainsNaN()) { Error = TEXT("Invalid vertex UV."); return false; }
				UVs.Set(Id, Channel, Corner.UVs[Channel]);
			}
		}
		TMap<FIntPoint, FPolygonGroupID> OutputSections;
		for (const auto& Face : Data.Faces)
		{
			if (bVisiblePartsOnly && !AssetMeshSourceGeometry::IsPartVisible(Data, Face.Part, SoloPart))
			{
				continue;
			}
			TArray<FVertexInstanceID, TInlineAllocator<3>> Corners;
			TArray<int32, TInlineAllocator<3>> Vertices;
			for (int32 I = 0; I < 3; ++I)
			{
				if (!Data.Corners.IsValidIndex(Face.Corners[I])) { Error = TEXT("Invalid triangle corner."); return false; }
				Corners.Add(FVertexInstanceID(Face.Corners[I]));
				Vertices.AddUnique(Data.Corners[Face.Corners[I]].Vertex);
			}
			const int32* PreviewSlot = PreviewSlots ? PreviewSlots->Find(FIntPoint(Face.Part, Face.Material)) : nullptr;
			const int32 Material = PreviewSlot ? *PreviewSlot : Face.Material;
			if (!Slots.IsValidIndex(Material) || Vertices.Num() != 3) { Error = TEXT("Invalid triangle material."); return false; }
			const int32 Part = PreviewSlots || (Data.Parts.IsValidIndex(Face.Part) && Data.Parts[Face.Part].Kind == ECharacterSourceMeshPartKind::Section)
				? Face.Part : INDEX_NONE;
			const FIntPoint SectionKey(Part, Material);
			FPolygonGroupID* Group = OutputSections.Find(SectionKey);
			if (!Group)
			{
				const FPolygonGroupID NewGroup = Description.CreatePolygonGroup();
				Groups[NewGroup] = Slots[Material];
				Group = &OutputSections.Add(SectionKey, NewGroup);
			}
			Description.CreateTriangle(*Group, Corners);
		}
		return true;
	}

	bool ValidateCharacterRig(const FCharacterSourceData& Data, FString& Error)
	{
		TSet<FName> Names;
		for (int32 Index = 0; Index < Data.Bones.Num(); ++Index)
		{
			const auto& Bone = Data.Bones[Index];
			if (Bone.Name.IsNone() || Names.Contains(Bone.Name) || Bone.LocalTransform.ContainsNaN() ||
				!Bone.LocalTransform.GetRotation().IsNormalized() ||
				(Index == 0 ? Bone.Parent != INDEX_NONE : Bone.Parent < 0 || Bone.Parent >= Index))
			{
				Error = FString::Printf(TEXT("Invalid name, transform or parent on bone %d."), Index);
				return false;
			}
			Names.Add(Bone.Name);
		}
		for (const FCharacterSourceVertex& Vertex : Data.Vertices)
		{
			if (Vertex.Weights.IsEmpty() && !Data.Bones.IsEmpty())
			{
				Error = TEXT("Assign skin weights to every vertex before building.");
				return false;
			}
			for (const auto& Influence : Vertex.Weights)
			{
				if (!Data.Bones.IsValidIndex(Influence.Bone) || !FMath::IsFinite(Influence.Weight) || Influence.Weight <= 0)
				{
					Error = TEXT("Invalid skin influence.");
					return false;
				}
			}
		}
		return true;
	}
}

bool AssetMeshSourceGeometry::IsPartVisible(const FCharacterSourceData& Data, int32 Part, int32 SoloPart)
{
	bool bInSoloPart = SoloPart == INDEX_NONE;
	while (Data.Parts.IsValidIndex(Part))
	{
		const FCharacterSourceMeshPart& Entry = Data.Parts[Part];
		if (!Entry.bVisible)
		{
			return false;
		}
		bInSoloPart |= Part == SoloPart;
		Part = Entry.Parent < Part ? Entry.Parent : INDEX_NONE;
	}
	return bInSoloPart;
}

bool AssetMeshSourceGeometry::IsPartLocked(const FCharacterSourceData& Data, int32 Part)
{
	return HasPartFlag(Data, Part, &FCharacterSourceMeshPart::bLocked, true);
}

bool AssetMeshSourceGeometry::Validate(const FCharacterSourceData& Data, FString& Error)
{
	TArray<FName> Slots;
	Slots.Reserve(Data.Materials.Num());
	for (const FCharacterSourceMaterial& Material : Data.Materials)
	{
		Slots.Add(Material.Name);
	}
	FMeshDescription Description;
	FStaticMeshAttributes(Description).Register();
	return ValidateCharacterRig(Data, Error) && WriteCharacterSurface(Data, Slots, Description, Error);
}

bool AssetMeshSourceGeometry::WriteStaticMeshDescription(const FCharacterSourceData& Data, const TArray<FStaticMaterial>& Materials,
	FMeshDescription& Description, FString& Error, bool bVisiblePartsOnly, int32 SoloPart)
{
	FStaticMeshAttributes(Description).Register();
	TArray<FName> Slots;
	for (const FStaticMaterial& Material : Materials)
	{
		Slots.Add(Material.ImportedMaterialSlotName);
	}
	if (!WriteCharacterSurface(Data, Slots, Description, Error, bVisiblePartsOnly, SoloPart))
	{
		return false;
	}
	FStaticMeshOperations::ComputeTriangleTangentsAndNormals(Description);
	FStaticMeshOperations::RecomputeNormalsAndTangentsIfNeeded(Description, EComputeNTBsFlags::IgnoreDegenerateTriangles);
	return true;
}

bool AssetMeshSourceGeometry::WriteMesh(const FCharacterSourceData& Data, const TArray<FStaticMaterial>& Materials, UStaticMesh& Mesh,
	FString& Error, bool bVisiblePartsOnly, int32 SoloPart)
{
	FMeshDescription Description;
	if (!WriteStaticMeshDescription(Data, Materials, Description, Error, bVisiblePartsOnly, SoloPart))
	{
		return false;
	}
	Mesh.SetStaticMaterials(Materials);
	UStaticMesh::FBuildMeshDescriptionsParams Params;
	Params.bFastBuild = true;
	Params.bBuildSimpleCollision = false;
	Params.bCommitMeshDescription = false;
	Params.bMarkPackageDirty = false;
	if (!Mesh.BuildFromMeshDescriptions({&Description}, Params))
	{
		Error = TEXT("Could not build the character mesh preview.");
		return false;
	}
	return true;
}

bool AssetMeshSourceGeometry::WriteMesh(const FCharacterSourceData& Data, const TArray<FSkeletalMaterial>& Materials,
	USkeletalMesh& Mesh, USkeleton& Skeleton, FString& Error, bool bVisiblePartsOnly, const TMap<FIntPoint, int32>* PreviewSlots)
{
	if (Data.Bones.IsEmpty() || Data.Vertices.IsEmpty() || Data.Faces.IsEmpty() || Materials.IsEmpty())
	{
		Error = TEXT("The character needs bones, vertices, faces and material slots.");
		return false;
	}
	if (!ValidateCharacterRig(Data, Error))
	{
		return false;
	}
	FReferenceSkeleton Reference;
	{
		FReferenceSkeletonModifier Edit(Reference, &Skeleton);
		for (const auto& Bone : Data.Bones)
		{
			Edit.Add(FMeshBoneInfo(Bone.Name, Bone.Name.ToString(), Bone.Parent), Bone.LocalTransform);
		}
	}
	FMeshDescription Description;
	FSkeletalMeshAttributes Attributes(Description);
	Attributes.Register();
	TArray<FName> Slots;
	for (const FSkeletalMaterial& Material : Materials)
	{
		Slots.Add(Material.ImportedMaterialSlotName);
	}
	if (!WriteCharacterSurface(Data, Slots, Description, Error, bVisiblePartsOnly, INDEX_NONE, PreviewSlots))
	{
		return false;
	}
	auto Skin = Attributes.GetVertexSkinWeights();
	for (int32 VertexIndex = 0; VertexIndex < Data.Vertices.Num(); ++VertexIndex)
	{
		const FCharacterSourceVertex& Vertex = Data.Vertices[VertexIndex];
		const FVertexID Id(VertexIndex);
		TArray<UE::AnimationCore::FBoneWeight> Weights;
		for (const auto& Influence : Vertex.Weights)
		{
			Weights.Emplace(Influence.Bone, Influence.Weight);
		}
		Skin.Set(Id, MakeArrayView(Weights), UE::AnimationCore::FBoneWeightsSettings());
	}
	TArray<const FMeshDescription*> LODs{&Description};
	FStaticToSkeletalMeshConverter::FInitializationParams Initialization;
	Initialization.Materials = Materials;
	Initialization.bRecomputeTangents = false;
	if (!FStaticToSkeletalMeshConverter::InitializeSkeletalMeshFromMeshDescriptions(&Mesh, LODs, Reference, Initialization))
	{
		Error = TEXT("Could not build skeletal mesh from character geometry.");
		return false;
	}
	Mesh.SetSkeleton(&Skeleton);
	Mesh.SetHasVertexColors(true);
	Mesh.SetVertexColorGuid(FGuid::NewGuid());
	if (!Skeleton.MergeAllBonesToBoneTree(&Mesh, false)) { Error = TEXT("Could not build bone tree."); return false; }
	Skeleton.RegisterSlotNode(TEXT("DefaultSlot"));
	return true;
}

bool AssetMeshSourceGeometry::WriteAnimation(const FCharacterSourceData& Data, const FAnimationAuthoringClip& Clip,
	USkeletalMesh& Mesh, UAnimSequence& Sequence, FString& Error)
{
	TArray<FAnimationAuthoringBone> Bones;
	GetAuthoringBones(Data, Bones);
	FAnimationAuthoringRig Rig;
	if (!FAnimationAuthoring::Validate(Bones, {Clip}, Error) || !FAnimationAuthoring::CompileRig(Bones, Rig, Error))
	{
		return false;
	}
	Sequence.SetSkeleton(Mesh.GetSkeleton());
	Sequence.SetPreviewMesh(&Mesh, false);
	Sequence.bLoop = Clip.bLoop;
	Sequence.bEnableRootMotion = Clip.bRootMotion;
	bool bHasStepSegments = false;
	bool bHasNonStepSegments = false;
	const auto InspectInterpolation = [&bHasStepSegments, &bHasNonStepSegments](const TArray<FAnimationAuthoringTrack>& Tracks)
	{
		for (const FAnimationAuthoringTrack& Track : Tracks)
		{
			for (int32 Index = 0; Index + 1 < Track.Keys.Num(); ++Index)
			{
				const bool bStep = Track.Keys[Index].Interpolation == EAnimationAuthoringInterpolation::Step;
				bHasStepSegments |= bStep;
				bHasNonStepSegments |= !bStep;
			}
		}
	};
	InspectInterpolation(Clip.Tracks);
	for (const FAnimationAuthoringLayer& Layer : Clip.Layers)
	{
		if (!Layer.bMuted && Layer.Weight > 0.0f)
		{
			InspectInterpolation(Layer.Tracks);
		}
	}
	Sequence.Interpolation = bHasStepSegments && !bHasNonStepSegments && Clip.Contacts.IsEmpty()
		? EAnimInterpolationType::Step : EAnimInterpolationType::Linear;
	auto& Controller = Sequence.GetController();
	Controller.InitializeModel();
	Controller.OpenBracket(NSLOCTEXT("CharacterEditor", "WriteClip", "Build character animation"), false);
	bool bBracketOpen = true;
	ON_SCOPE_EXIT
	{
		if (bBracketOpen)
		{
			Controller.CloseBracket(false);
		}
	};
	Controller.SetFrameRate(FFrameRate(Clip.FrameRate, 1), false);
	Controller.SetNumberOfFrames(FFrameNumber(Clip.NumFrames), false);
	struct FCharacterTrackSamples
	{
		TArray<FVector3f> Positions;
		TArray<FVector3f> Scales;
		TArray<FQuat4f> Rotations;
	};
	TArray<FCharacterTrackSamples> Samples;
	Samples.SetNum(Bones.Num());
	TArray<FTransform> LocalPose;
	TArray<FTransform> ComponentPose;
	for (int32 Frame = 0; Frame <= Clip.NumFrames; ++Frame)
	{
		if (!FAnimationAuthoring::Evaluate(Rig, &Clip, Frame, LocalPose, ComponentPose, Error))
		{
			return false;
		}
		for (int32 Bone = 0; Bone < LocalPose.Num(); ++Bone)
		{
			const FTransform& Key = LocalPose[Bone];
			Samples[Bone].Positions.Add(FVector3f(Key.GetTranslation()));
			Samples[Bone].Rotations.Add(FQuat4f(Key.GetRotation()));
			Samples[Bone].Scales.Add(FVector3f(Key.GetScale3D()));
		}
	}
	for (int32 Bone = 0; Bone < Bones.Num(); ++Bone)
	{
		const FName Name = Bones[Bone].Name;
		const FCharacterTrackSamples& Track = Samples[Bone];
		if (!Controller.AddBoneCurve(Name, false) || !Controller.SetBoneTrackKeys(Name, Track.Positions, Track.Rotations, Track.Scales, false))
		{
			Error = TEXT("Could not build bone track: ") + Name.ToString();
			return false;
		}
	}
	Controller.NotifyPopulated();
	Controller.CloseBracket(false);
	bBracketOpen = false;
	const IAnimationDataModel* Model = Sequence.GetDataModel();
	if (!Model || Model->GetNumberOfFrames() != Clip.NumFrames || Model->GetNumberOfKeys() != Clip.NumFrames + 1)
	{
		Error = TEXT("Animation model frame and key counts differ from the source clip.");
		return false;
	}
	Sequence.InitializeNotifyTrack();
	for (const FAnimationAuthoringMarker& Marker : Clip.Markers)
	{
		FAnimNotifyEvent& Notify = Sequence.Notifies.AddDefaulted_GetRef();
		Notify.NotifyName = Marker.Name;
		Notify.TrackIndex = 0;
		Notify.Link(&Sequence, static_cast<float>(Marker.Frame) / Clip.FrameRate);
	}
	Sequence.SortNotifies();
	Sequence.PostEditChange();
	return true;
}
