#include "Character/Asset/CharacterAnimationImportPipeline.h"

#include "InterchangeBoneNode.h"
#include "InterchangeCommonPipelineDataFactoryNode.h"
#include "InterchangeSceneNode.h"
#include "InterchangeSkeletonFactoryNode.h"
#include "Nodes/InterchangeBaseNodeContainer.h"

void UCharacterAnimationImportPipeline::SetReferenceRoot(FName Name, const FVector& Scale)
{
	RootBone = Name;
	RootScale = Scale;
}

void UCharacterAnimationImportPipeline::ExecutePipeline(UInterchangeBaseNodeContainer* NodeContainer,
	const TArray<UInterchangeSourceData*>&, const FString&)
{
	const UInterchangeCommonPipelineDataFactoryNode* CommonData = UInterchangeCommonPipelineDataFactoryNode::GetUniqueInstance(NodeContainer);
	bool bBakeMeshes = false;
	if (RootBone.IsNone() || !CommonData || !CommonData->GetBakeMeshes(bBakeMeshes) || !bBakeMeshes)
	{
		return;
	}
	FTransform GlobalOffset = FTransform::Identity;
	CommonData->GetCustomGlobalOffsetTransform(GlobalOffset);
	NodeContainer->IterateNodesOfType<UInterchangeSkeletonFactoryNode>([&](const FString&, UInterchangeSkeletonFactoryNode* SkeletonNode)
	{
		FTransform ExistingPlacement;
		FString RootUid;
		if (SkeletonNode->GetCustomSkeletonTransform(ExistingPlacement) || !SkeletonNode->GetCustomRootJointUid(RootUid))
		{
			return;
		}
		const UInterchangeBoneNode* Root = Cast<UInterchangeBoneNode>(NodeContainer->GetNode(RootUid));
		if (!Root || !Root->GetParentUid().IsEmpty() || FName(*Root->GetDisplayLabel()) != RootBone)
		{
			return;
		}

		// FBX 分离根骨后，其层级 UID 仍保留原场景父节点。仅导入动画时没有网格实例提供父级单位换算。
		int32 Separator = INDEX_NONE;
		if (!RootUid.FindLastChar(TEXT('.'), Separator))
		{
			return;
		}
		const UInterchangeSceneNode* SourceParent = Cast<UInterchangeSceneNode>(NodeContainer->GetNode(RootUid.Left(Separator)));
		FTransform ParentPlacement;
		FTransform SourceRest;
		bool bInvalidBindPose = false;
		Root->GetHasInvalidBindPose(bInvalidBindPose);
		const bool bHasBindPose = !bInvalidBindPose && Root->GetBindPoseLocalTransform(SourceRest);
		if (!SourceParent || !SourceParent->GetCustomGlobalTransform(NodeContainer, FTransform::Identity, ParentPlacement) ||
			(!bHasBindPose && !Root->GetCustomLocalTransform(SourceRest)))
		{
			return;
		}

		const FVector ParentScale = ParentPlacement.GetScale3D();
		const FVector ImportedRestScale = SourceRest.GetScale3D() * GlobalOffset.GetScale3D();
		const double ParentTolerance = UE_KINDA_SMALL_NUMBER * ParentScale.GetAbsMax();
		const double RestTolerance = UE_KINDA_SMALL_NUMBER * RootScale.GetAbsMax();
		if (ParentScale.X <= UE_SMALL_NUMBER || !ParentScale.Equals(FVector(ParentScale.X), ParentTolerance) ||
			ParentScale.Equals(FVector::OneVector) || ImportedRestScale.Equals(RootScale, RestTolerance) ||
			!(ImportedRestScale * ParentScale).Equals(RootScale, RestTolerance))
		{
			return;
		}

		// 让动画工厂将已确认缺失的缩放组合到根骨采样，保留关键帧相对缩放和根位移。
		FTransform UnitPlacement = FTransform::Identity;
		UnitPlacement.SetScale3D(ParentScale);
		SkeletonNode->SetCustomSkeletonTransform(UnitPlacement);
	});
}
