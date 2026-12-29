#pragma once

#include "Containers/Name.h"
#include "Core/Object/ObjectMacros.h"
#include "ClothSettings.generated.h"

namespace Lumina
{
    // How one piece of a mesh's cloth behaves. Which vertices belong to it is painted in the mesh editor.
    REFLECT()
    struct RUNTIME_API SClothSettings
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        FName Name = "Cloth";

        // How firmly the weave keeps its length. Below 1 it gives like jersey.
        PROPERTY(Editable, Category = "Fabric", ClampMin = 0.0f, ClampMax = 1.0f)
        float StretchStiffness = 1.0f;

        // How firmly it resists folding, from silk at 0 to leather at 1.
        PROPERTY(Editable, Category = "Fabric", ClampMin = 0.0f, ClampMax = 1.0f)
        float BendStiffness = 0.25f;

        // How quickly its swinging dies down.
        PROPERTY(Editable, Category = "Fabric", ClampMin = 0.0f, ClampMax = 1.0f)
        float Damping = 0.1f;

        PROPERTY(Editable, Category = "Forces", ClampMin = -4.0f, ClampMax = 4.0f)
        float GravityScale = 1.0f;

        // How much of the world's wind it catches.
        PROPERTY(Editable, Category = "Forces", ClampMin = 0.0f, ClampMax = 4.0f)
        float WindScale = 1.0f;

        // How much moving and turning the entity swings it. At 0 it rides along as if the entity stood still.
        PROPERTY(Editable, Category = "Forces", ClampMin = 0.0f, ClampMax = 1.0f)
        float Inertia = 0.6f;

        // How far cloth painted just short of loose may leave the animation, lighter paint getting less. Full paint ignores it.
        PROPERTY(Editable, Category = "Limits", ClampMin = 0.0f, ClampMax = 10.0f, Units = "m")
        float MaxDrift = 0.5f;

        // How far it is kept off whatever it touches.
        PROPERTY(Editable, Category = "Collision", ClampMin = 0.0f, ClampMax = 0.5f, Units = "m")
        float Thickness = 0.015f;

        PROPERTY(Editable, Category = "Collision", ClampMin = 0.0f, ClampMax = 1.0f)
        float Friction = 0.3f;

        // Collides with nearby physics bodies and the ground as well as with the mesh's own body.
        PROPERTY(Editable, Category = "Collision")
        bool bCollideWithWorld = true;

        // Keeps layers of it from passing through each other, which costs the most of anything here.
        PROPERTY(Editable, Category = "Collision")
        bool bSelfCollision = false;

        // The most points it is simulated with. More show finer folds and stretch more easily.
        PROPERTY(Editable, Category = "Detail", ClampMin = 16, ClampMax = 1024)
        uint32 MaxParticles = 400;

        bool operator==(const SClothSettings&) const = default;
    };
}
