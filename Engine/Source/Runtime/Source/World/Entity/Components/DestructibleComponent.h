#pragma once

#include "World/ECS/Registry.h"


#include "Core/Object/ObjectMacros.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Assets/AssetTypes/GeometryCollection/GeometryCollection.h"
#include "DestructibleComponent.generated.h"

namespace Lumina
{
    class CStaticMesh;
    class CMaterialInterface;

    // Marks an entity breakable so World.Fracture shatters it into physics chunks that inherit its motion.
    REFLECT(Component, Replicated, Category = "Destruction")
    struct RUNTIME_API SDestructibleComponent
    {
        GENERATED_BODY()

        // Pre-baked fracture pieces, and null slices the entity's mesh at its first break and reuses those pieces after.
        PROPERTY(Editable, Category = "Destruction")
        TStrongObjectPtr<CGeometryCollection> Collection;

        // Without a collection, Clustered and Radial pack small pieces around where the blast struck.
        PROPERTY(Editable, Category = "Destruction")
        EFracturePattern Pattern = EFracturePattern::Uniform;

        // Drawn on cut faces in place of the collection's interior material.
        PROPERTY(Editable, Category = "Destruction")
        TStrongObjectPtr<CMaterialInterface> InteriorMaterial;

        /** Fallback only (no Collection, no Voronoi): mesh used for each grid chunk. Null = reuse the source mesh. */
        PROPERTY(Editable, Category = "Destruction")
        TStrongObjectPtr<CStaticMesh> FragmentMesh;

        /** Approximate number of fragments to break into. Rounded up to the nearest cubic grid. */
        PROPERTY(Editable, ClampMin = 2, ClampMax = 512, Category = "Destruction")
        int32 FragmentCount = 8;

        /** Default outward launch speed (m/s) for fragments when no explicit strength is passed to Fracture. */
        PROPERTY(Editable, ClampMin = 0.0f, Category = "Destruction")
        float ExplosionStrength = 6.0f;

        /** Seconds each fragment survives before it is automatically cleaned up (0 = never). */
        PROPERTY(Editable, ClampMin = 0.0f, Category = "Destruction")
        float FragmentLifetime = 8.0f;

        /** Maximum random spin (rad/s) imparted to fragments for a more chaotic break. */
        PROPERTY(Editable, ClampMin = 0.0f, Category = "Destruction")
        float SpinStrength = 6.0f;

        /** When true, the original entity is removed once it fractures. */
        PROPERTY(Editable, Category = "Destruction")
        bool bDestroyOriginal = true;

        /** Set once the entity has fractured so repeated Fracture calls are ignored. Not serialized. */
        bool bFractured = false;
    };

    /** Lightweight tag placed on spawned fragments, pointing back at the destructible they broke from. */
    REFLECT(Component, Replicated, HideInComponentList, Category = "Destruction")
    struct RUNTIME_API SFragmentComponent
    {
        GENERATED_BODY()

        /** Entity id of the destructible this fragment originated from. */
        uint32 Source = ECS::NullEntity.Value;
    };
}
