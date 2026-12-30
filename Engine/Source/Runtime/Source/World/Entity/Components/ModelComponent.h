#pragma once

#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Modeling/ModelPrimitives.h"
#include "Modeling/PolyMesh.h"
#include "ModelComponent.generated.h"

namespace Lumina
{
    /** An editable polygon model that CModelSystem meshes onto the SDynamicMeshComponent beside it. */
    REFLECT(Component, Replicated, Category = "Modeling")
    struct RUNTIME_API SModelComponent
    {
        GENERATED_BODY()

        /** Regenerates the mesh from Primitive while set. The first topology edit clears it so the edit sticks. */
        PROPERTY(Editable, Category = "Model")
        bool bParametric = true;

        PROPERTY(Editable, Category = "Model")
        SModelPrimitive Primitive;

        /** Material per slot, picked by each face's slot. A missing or empty slot draws with the engine default. */
        PROPERTY(Editable, Category = "Model")
        TVector<TStrongObjectPtr<CMaterialInterface>> Materials;

        /** Meters of surface per UV tile, so differently sized models keep one texel density. */
        PROPERTY(Editable, Category = "Model", Units = "m", ClampMin = 0.001f)
        float UVScale = 1.0f;

        /** Edges bending more than this shade hard even when they are not marked hard. */
        PROPERTY(Editable, Category = "Model", Units = "deg", ClampMin = 0.0f, ClampMax = 180.0f)
        float SmoothAngle = 50.0f;

        /** Carves the models it overlaps when a boolean is applied, and draws only in the editor. */
        PROPERTY(Editable, Category = "Model")
        bool bSubtractive = false;

        PROPERTY(Hidden)
        SPolyMesh Mesh;

        /** Hash of the mesh and build settings the current render mesh came from. Transient, never serialized. */
        uint32 BuiltHash = 0;

        /** Hash of the material pointers last pushed to the sibling mesh. Transient, never serialized. */
        uint64 BuiltMaterialsKey = 0;

        /** False until the first build, and after every load because it is never serialized. */
        bool bBuilt = false;

        // Covers everything the render mesh depends on except materials.
        NODISCARD uint32 ComputeBuildHash() const;

        NODISCARD uint64 ComputeMaterialsKey() const;

        // Regenerates Mesh from Primitive when parametric, so callers can rely on Mesh being current.
        void SyncParametricMesh();
    };
}
