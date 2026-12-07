#include "Common/Asset/AssetStaticMeshAttachments.h"

#include "Common/Animation/AnimationAuthoring.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshSocket.h"
#include "PhysicsEngine/BodySetup.h"

bool AssetStaticMeshAttachments::AddCollisionBox(UBodySetup& Body, FName Name, const FVector& ExtentCm, const FTransform& Transform, FString& Error)
{
	const FVector Size = ExtentCm * Transform.GetScale3D().GetAbs() * 2.0;
	if (!FAnimationAuthoring::IsFiniteTransform(Transform) || Size.ContainsNaN() || Size.GetMin() <= 0.0 || Size.GetMax() > TNumericLimits<float>::Max())
	{
		Error = TEXT("Static collision dimensions exceed the supported range.");
		return false;
	}
	FKBoxElem& Box = Body.AggGeom.BoxElems.AddDefaulted_GetRef();
	Box.SetName(Name);
	Box.Center = Transform.GetTranslation();
	Box.Rotation = Transform.Rotator();
	Box.X = Size.X;
	Box.Y = Size.Y;
	Box.Z = Size.Z;
	return true;
}

bool AssetStaticMeshAttachments::AddSocket(UStaticMesh& Mesh, FName Name, const FTransform& Transform, FString& Error)
{
	if (!FAnimationAuthoring::IsFiniteTransform(Transform))
	{
		Error = TEXT("Static socket relative transform exceeds the supported range.");
		return false;
	}
	UStaticMeshSocket* Socket = NewObject<UStaticMeshSocket>(&Mesh, NAME_None, RF_Transactional);
	Socket->SocketName = Name;
	Socket->RelativeLocation = Transform.GetTranslation();
	Socket->RelativeRotation = Transform.Rotator();
	Socket->RelativeScale = Transform.GetScale3D();
	Mesh.Sockets.Add(Socket);
	return true;
}
