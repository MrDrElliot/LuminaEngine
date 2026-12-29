#include "EditorPCH.h"
#include "PhysicsBodyDrawing.h"

#include "Assets/AssetTypes/PhysicsAsset/PhysicsAsset.h"
#include "World/World.h"

namespace Lumina
{
    FMatrix4 GetPhysicsBodyMatrix(const SPhysicsBodySetup& Body, const FMatrix4& BoneToWorld)
    {
        return BoneToWorld * Math::Translate(FMatrix4(1.0f), Body.TranslationOffset) * Math::ToMatrix4(FQuat(Math::Radians(Body.RotationOffset)));
    }

    void DrawPhysicsBody(CWorld* World, const SPhysicsBodySetup& Body, const FMatrix4& BodyToWorld, const FVector4& Color, float Thickness)
    {
        auto* Draw = World->GetDebugInterface(ESceneOverlay::Editor);
        const FVector3 Center(BodyToWorld[3]);
        switch (Body.Shape)
        {
        case ERagdollBodyShape::Capsule:
            {
                const FVector3 Axis = Math::Normalize(FVector3(BodyToWorld[1]));
                Draw->DrawCapsule(Center - Axis * Body.HalfHeight, Center + Axis * Body.HalfHeight, Body.Radius, Color, Thickness, false);
            }
            break;

        case ERagdollBodyShape::Sphere:
            Draw->DrawSphere(Center, Body.Radius, Color, Thickness, false);
            break;

        case ERagdollBodyShape::Box:
            Draw->DrawBox(Center, Body.HalfExtent, Math::ToQuat(BodyToWorld), Color, Thickness, false);
            break;
        }
    }
}
