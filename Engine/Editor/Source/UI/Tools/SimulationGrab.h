#pragma once

#include "Containers/Function.h"
#include "Core/Math/Math.h"
#include "Physics/PhysicsScene.h"
#include "Physics/Ray/RayCast.h"

namespace Lumina
{
    struct FWorldDebugInterface;
}

namespace Lumina
{
    // A simulated body held by Shift and a left drag, whose tool decides how hard to pull it toward the cursor.
    class EDITOR_API FSimulationGrab
    {
    public:

        struct FPull
        {
            Physics::FPhysicsBodyState  Body;

            // Where the body was grabbed, and where the cursor wants that point to be.
            FVector3                    AttachPoint = FVector3(0.0f);
            FVector3                    Target = FVector3(0.0f);

            // Spin included, so a body turning under the grab is slowed as well.
            NODISCARD FVector3 GetAttachVelocity() const;

            void Draw(FWorldDebugInterface* DrawInterface) const;
        };

        NODISCARD bool IsActive() const { return Held.IsSet(); }
        NODISCARD const SPhysicsBodyTarget& GetTarget() const { return Held; }
        void Release() { Held = {}; }

        // True while a body is held, with OutPull filled in. The attach point is the one picked on the click.
        bool Update(Physics::IPhysicsScene* Scene, bool bCanStart, float Reach, TFunctionRef<bool(FVector3& Origin, FVector3& Direction)> BuildCursorRay,
                    TFunctionRef<bool(const SRayResult&)> CanGrab, FPull& OutPull);

    private:

        SPhysicsBodyTarget  Held;
        float               Distance = 0.0f;
        FVector3            LocalOffset = FVector3(0.0f);
    };
}
