#pragma once

#include "ModuleAPI.h"
#include "Core/Math/Math.h"

namespace Lumina
{
    class CWorld;
    struct SPhysicsBodySetup;

    // Where a body sits in the world when its bone is at BoneToWorld.
    EDITOR_API FMatrix4 GetPhysicsBodyMatrix(const SPhysicsBodySetup& Body, const FMatrix4& BoneToWorld);
    void DrawPhysicsBody(CWorld* World, const SPhysicsBodySetup& Body, const FMatrix4& BodyToWorld, const FVector4& Color, float Thickness);
}
