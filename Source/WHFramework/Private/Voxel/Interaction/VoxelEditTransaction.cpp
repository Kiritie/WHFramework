#include "Voxel/Interaction/VoxelEditTransaction.h"
#include "Voxel/Save/InventoryVoxelEntityCodec.h"
#include "Voxel/Save/VoxelBlockEntityCodec.h"
#include "Voxel/Chunks/VoxelSectionKey.h"
bool FVoxelEditTransaction::Build(const FVoxelWorldRuntime&W,const FVoxelRegistrySnapshot&R,const FVoxelShapeRegistry&Shapes,
    const FVoxelTraceResult&H,EVoxelEditAction Action,uint16 PlaceType,uint8 PlacementYaw,double Size,FVoxelInteractionPlan&O,FString&Error)
{
    if((!W.IsServer()&&Action!=EVoxelEditAction::Place)||H.Status!=EVoxelTraceStatus::Hit||H.bStartedInside||!R.IsValid(H.State)||Size<=0||PlacementYaw>3)
    {Error=TEXT("Invalid interaction target");return false;}
    FVoxelInteractionPlan P;P.Action=Action;P.ObjectAnchor=H.Index;TMap<FIntVector,int32>Map;
    auto Read=[&](const FIntVector&Pos,FVoxelBlockState&State)->bool
    {if(const int32*I=Map.Find(Pos)){State=P.Cells[*I].Value;return true;}const bool Ready=W.TryGetBlock(Pos,State);O.bNeedsData|=!Ready;return Ready;};
    auto Write=[&](const FIntVector&Pos,FVoxelBlockState State)->bool
    {
        if(!R.IsValid(State))return false;
        if(int32*I=Map.Find(Pos)){P.Cells[*I].Value=State;return true;}
        FVoxelBlockState Old;if(!W.TryGetBlock(Pos,Old)){O.bNeedsData=true;return false;}
        FVoxelCellEdit E;E.Position=Pos;E.Expected=Old;E.Value=State;Map.Add(Pos,P.Cells.Add(E));return true;
    };
    auto Supports=[&](const FIntVector&Pos,uint8 Face)->bool
    {FVoxelBlockState B;if(!Read(Pos,B)||B.IsAir())return false;const auto*D=R.Find(B.TypeId);
        return D&&D->bSolid&&(D->GetShape(Shapes, B.State).OcclusionMask&(1u<<Face));};
    auto Replaceable=[&](const FIntVector&Pos)->bool
    {FVoxelBlockState B;if(!Read(Pos,B))return false;const auto*D=R.Find(B.TypeId);return D&&(B.IsAir()||D->bReplaceable);};
    const auto*HitDef=R.Find(H.State.TypeId);FIntVector Target=H.Index;
    const uint8 Yaw=PlacementYaw;
    if(Action==EVoxelEditAction::BreakPulse)
    {
        if(!HitDef->bBreakable){Error=TEXT("Block is not breakable");return false;}
        if(!Write(Target,{}))return false;
        P.DropID=HitDef->DropAssetID;P.DropCount=HitDef->DropCount;
        if(HitDef->Shape==EVoxelShapeKind::Slab&&(H.State.State&0x800))P.DropCount*=2;
        // 容器内容的搬移、拒绝或掉落由统一库存世界贡献器在提交前决定。
    }
    else if(Action==EVoxelEditAction::Use)
    {
        if(HitDef->EntityKind==2)
        {
            const FVoxelSectionKey Key=VoxelCoord::Section(Target);const auto*S=W.FindSection(FIntVector(Key.X,Key.Y,Key.Z));const auto*B=S->Entities.Find(VoxelCoord::Linear(VoxelCoord::Local(Target)));
            FVoxelEntityEdit E;E.Position=Target;if(!B||!FVoxelBlockEntityCodec::IncrementCounter(*B,E.Value))return false;P.Entities.Add(E);
        }
        else if(HitDef->EntityKind==FInventoryVoxelEntityCodec::Kind)
        {P.Action=Action;P.ObjectAnchor=H.Index;P.ObjectAction=TEXT("Inventory.Open");O=MoveTemp(P);Error.Reset();return true;}
        else{Error=TEXT("This block has no Use action");return false;}
    }
    else if(Action==EVoxelEditAction::Place)
    {
        const auto*D=R.Find(PlaceType);if(!D||PlaceType==0){Error=TEXT("Unknown placeable block");return false;}
        Target=HitDef->bReplaceable?H.Index:H.PlacementIndex;FVoxelBlockState State{PlaceType,0};
        bool MergeSlab=HitDef->Shape==EVoxelShapeKind::Slab&&D->Shape==EVoxelShapeKind::Slab&&PlaceType==H.State.TypeId&&
            !(H.State.State&0x800)&&((!(H.State.State&8)&&H.Normal.Z>.5)||((H.State.State&8)&&H.Normal.Z<-.5));
        if(MergeSlab){Target=H.Index;State.State=0x800;}
        else
        {
            if(!Replaceable(Target)){Error=TEXT("Placement cell is occupied or unavailable");return false;}
            double Fraction=H.Point.Z/Size-FMath::FloorToDouble(H.Point.Z/Size);
            switch(D->Shape)
            {
                case EVoxelShapeKind::FullCube:case EVoxelShapeKind::Stair:State.State=Yaw;break;
                default:break;
            }
            if(D->Shape==EVoxelShapeKind::Slab||D->Shape==EVoxelShapeKind::Stair)
                State.State|=(H.Normal.Z<-.5||(FMath::Abs(H.Normal.Z)<.5&&Fraction>.5))?8:0;
            if(D->bRequiresFloorSupport&&!Supports(Target-FIntVector(0,0,1),4))
            {Error=TEXT("Block requires a solid supporting face below");return false;}
        }
        if(!Write(Target,State))return false;P.Cost=1;P.ObjectAnchor=Target;
    }
    else{Error=TEXT("Action is not a block mutation");return false;}
    // 有支撑依赖的方块不自动吞掉掉落：移除其支撑时，要求玩家先拆除依附块。
    TArray<FIntVector>Changed;Map.GetKeys(Changed);
    for(const FIntVector&Center:Changed)
    {
        const FIntVector Above=Center+FIntVector(0,0,1);FVoxelBlockState Plant;
        if(!Read(Above,Plant)){Error=TEXT("Load the adjacent section before removing its plant support");return false;}
        const auto*Definition=R.Find(Plant.TypeId);
        if(!Definition||Plant.IsAir()||!Definition->bRequiresFloorSupport||Definition->DropCount!=0||Definition->EntityKind!=0||Supports(Center,4))continue;
        if(P.Cells.Num()>=8192||!Write(Above,{})){Error=TEXT("Plant support cleanup exceeds the bounded edit plan");return false;}
    }
    Map.GetKeys(Changed);
    for(const FIntVector&Center:Changed)for(uint8 F=0;F<6;++F)
    {
        FIntVector Q=Center+VoxelCoord::Direction(F);FVoxelBlockState B;
        if(!Read(Q,B)){Error=TEXT("Neighbor section is not ready");return false;}
        if(B.IsAir())continue;const auto*D=R.Find(B.TypeId);FIntVector Support;uint8 SupportFace=4;bool Check=false;
        if(D->bRequiresFloorSupport){Support=Q-FIntVector(0,0,1);Check=true;}
        if(Check&&!Supports(Support,SupportFace)){Error=TEXT("Remove attached block before its support");return false;}
    }
    // Pane 派生连接只由服务器根据最终候选世界计算。相邻 Pane 的连接也包含在同一事务。
    TSet<FIntVector>Panes;for(const auto&C:Changed){Panes.Add(C);for(uint8 F=0;F<4;++F)Panes.Add(C+VoxelCoord::Direction(F));}
    for(const auto&Q:Panes)
    {
        FVoxelBlockState B;if(!Read(Q,B)){Error=TEXT("Pane neighbor is unavailable");return false;}
        if(B.IsAir()||R.Find(B.TypeId)->Shape!=EVoxelShapeKind::Pane)continue;uint8 Mask=0;
        for(uint8 F=0;F<4;++F){FVoxelBlockState N;if(!Read(Q+VoxelCoord::Direction(F),N))return false;
            const auto*D=R.Find(N.TypeId);if(D&&!N.IsAir()&&(D->Shape==EVoxelShapeKind::Pane||
                (D->bSolid&&(D->GetShape(Shapes, N.State).OcclusionMask&(1u<<(F^1))))))Mask|=uint8(1u<<F);}
        B.State=VoxelState::WithConnections(0,Mask);if(!Write(Q,B))return false;
    }
    P.Cells.RemoveAll([](const FVoxelCellEdit&E){return E.Expected==E.Value;});
    if(P.Cells.IsEmpty()&&P.Entities.IsEmpty()){Error=TEXT("No state change");return false;}
    O=MoveTemp(P);Error.Reset();return true;
}

bool FVoxelEditTransaction::ValidateBatch(const FVoxelWorldRuntime&W,const FVoxelRegistrySnapshot&R,
    const FVoxelShapeRegistry&Shapes,TArray<FVoxelCellEdit>&Cells,FString&Error)
{
    TArray<FVoxelCellEdit>Candidate=Cells;TMap<FIntVector,int32>Map;
    for(int32 I=0;I<Candidate.Num();++I)
    {auto&E=Candidate[I];FVoxelBlockState Actual;if(Map.Contains(E.Position)||!R.IsValid(E.Value)||!W.TryGetBlock(E.Position,Actual)||Actual!=E.Expected)
        {Error=TEXT("Duplicate, stale or invalid batch cell");return false;}Map.Add(E.Position,I);
    }
    auto Read=[&](const FIntVector&P,FVoxelBlockState&B){if(const int32*I=Map.Find(P)){B=Candidate[*I].Value;return true;}return W.TryGetBlock(P,B);};
    auto Supports=[&](const FIntVector&P,uint8 F){FVoxelBlockState B;if(!Read(P,B)||B.IsAir())return false;const auto*D=R.Find(B.TypeId);
        return D&&D->bSolid&&(D->GetShape(Shapes, B.State).OcclusionMask&(1u<<F));};
    TSet<FIntVector>Inspect;for(const auto&E:Candidate){Inspect.Add(E.Position);for(uint8 F=0;F<6;++F)Inspect.Add(E.Position+VoxelCoord::Direction(F));}
    for(const auto&P:Inspect)
    {
        FVoxelBlockState B;if(!Read(P,B)){Error=TEXT("Batch dependency section is unavailable");return false;}if(B.IsAir())continue;const auto*D=R.Find(B.TypeId);
        if(D->bRequiresFloorSupport)
        {if(!Supports(P-FIntVector(0,0,1),4)){Error=TEXT("Batch removes required floor support");return false;}}
        if(D->Shape==EVoxelShapeKind::Pane)
        {
            uint8 Mask=0;for(uint8 F=0;F<4;++F){FVoxelBlockState N;if(!Read(P+VoxelCoord::Direction(F),N))return false;const auto*ND=R.Find(N.TypeId);
                if(ND&&!N.IsAir()&&(ND->Shape==EVoxelShapeKind::Pane||(ND->bSolid&&(ND->GetShape(Shapes, N.State).OcclusionMask&(1u<<(F^1))))))Mask|=uint8(1u<<F);}
            B.State=VoxelState::WithConnections(0,Mask);
            if(int32*I=Map.Find(P))Candidate[*I].Value=B;
            else{FVoxelBlockState Old;if(!W.TryGetBlock(P,Old))return false;if(Old!=B){FVoxelCellEdit E;E.Position=P;E.Expected=Old;E.Value=B;Map.Add(P,Candidate.Add(E));}}
        }
    }
    Candidate.RemoveAll([](const FVoxelCellEdit&E){return E.Expected==E.Value;});Cells=MoveTemp(Candidate);Error.Reset();return true;
}
