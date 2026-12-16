#pragma once

#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Material/MaterialParameterOverride.h"
#include "Core/Math/AABB.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Renderer/CustomPrimitiveData.h"
#include "Renderer/RenderLayers.h"
#include "Containers/Vector.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/MeshResolveCache.h"
#include "Lumina.h"
#include "MeshComponent.generated.h"

namespace Lumina
{
    class CMaterialInterface;
    struct FPropertyChangedEvent;

    REFLECT(OnScriptWrite = MarkRenderStateDirty)
    struct RUNTIME_API SMeshComponent
    {
        GENERATED_BODY()

        // The renderer reads Added, Changed and removals of every mesh pool against its own cursor, as Bevy's extraction does.
        static constexpr bool AlwaysTrackChanges = true;

        // Nothing draws without a place in the world, as Bevy's Mesh3d requires Transform.
        using Requires = ECS::TRequires<STransformComponent>;

        // Grouped first so a culled entity never touches the second cache line. Keep new fields out of this block.

        /** Mesh-local bounding sphere, cached at resolve so culling never touches the mesh asset. */
        FVector3        CachedLocalCenter;
        float           CachedLocalRadius = 0.0f;

        /** Scale applied to the mesh bounds used for occlusion and distance culling. */
        PROPERTY(Editable, Category = "Culling")
        float BoundsScale = 1.0f;

        /** Beyond this distance (meters) the mesh is culled (0 = never culled by distance). */
        PROPERTY(Editable, Category = "Culling")
        float MaxDrawDistance = 0.0f;

        /** Index into FMeshResolveCache; ~0u until first resolved. */
        uint32          ResolveHandle = Constants::kIndexNoneU32;

        /** When true, this mesh writes to the shadow map. */
        PROPERTY(Editable, Category = "Shadows")
        bool bCastShadow = true;

        // Merges the mesh's distance field into the world distance field for DF AO and far shadows. Off for many small or fast movers, whose re-merging costs more than they add.
        PROPERTY(Editable, Category = "Shadows")
        bool bAffectDistanceField = true;

        // Far away the mesh draws its baked impostor in place of its meshlets. Off keeps the full mesh at every distance, for a hero prop seen through a scope.
        PROPERTY(Editable, Category = "Rendering")
        bool bAllowImpostor = true;

        // Shadows follow the material's world position offset. Off casts from the still mesh, which is cheaper and keeps the shadow cacheable.
        PROPERTY(Editable, Category = "Shadows")
        bool bShadowWorldPositionOffset = true;

        // Past this camera distance the material's world position offset is skipped in every pass. 0 always applies it.
        PROPERTY(Editable, Category = "Rendering", ClampMin = 0.0f, Units = "m")
        float WorldPositionOffsetDisableDistance = 0.0f;

        /** When true, this mesh samples and applies shadowing from shadow-casting lights. */
        PROPERTY(Editable, Category = "Shadows")
        bool bReceiveShadow = true;

        // Off for anything that moves through the world, so a scorch mark does not paint the vehicle over it.
        PROPERTY(Editable, Category = "Rendering")
        bool bReceiveDecals = true;

        /** When true, this mesh blocks visibility for occluded objects behind it. */
        PROPERTY(Editable, Category = "Culling")
        bool bUseAsOccluder = true;

        /** When true, occlusion culling is skipped for this mesh entirely. */
        PROPERTY(Editable, Category = "Culling")
        bool bIgnoreOcclusionCulling = false;

        uint32          CachedMeshletHeaderSlot = 0;
        EInstanceFlags  CachedBaseFlags = EInstanceFlags::None;

        /** Per-slot material overrides applied on top of the mesh's default materials. */
        PROPERTY(Editable, Category = "Rendering")
        TVector<TStrongObjectPtr<CMaterialInterface>> MaterialOverrides;

        // Parameter values this mesh draws its materials with, shared with every mesh asking for the same values.
        PROPERTY(Editable, Category = "Rendering")
        SMaterialParameters MaterialParameters;

        /** Per-instance shader data packed into a single primitive data slot. */
        PROPERTY(Editable, Category = "Rendering")
        SCustomPrimitiveData CustomPrimitiveData{};

        // Drawn by any camera whose CullMask shares one of these layers.
        PROPERTY(Editable, Category = "Rendering")
        SRenderLayerMask RenderLayers;

        // Also drawn into the custom depth and stencil buffers, which post process materials read for outlines and x-ray effects.
        PROPERTY(Editable, Category = "Rendering|Custom Depth")
        bool bRenderCustomDepth = false;

        // Written into the custom stencil buffer wherever this mesh is the nearest custom depth surface.
        PROPERTY(Editable, Category = "Rendering|Custom Depth", EditCondition = "bRenderCustomDepth")
        uint8 CustomDepthStencilValue = 0;

        // Compared against the live mesh field, so a direct assignment is noticed whenever this component is next resolved.
        const void*     CachedMeshKey = nullptr;

        // True while the cached fields still describe the last mesh that could draw, kept on screen until the new one is resident.
        bool            bShowingPreviousMesh = false;

        // Staleness token of the resolve entry this component last copied from (FMeshResolveCache::GetEntryState).
        uint32  CachedEntryState = MESH_RESOLVE_STATE_STALE;

        // Hash of the override list this component last resolved with.
        uint32  CachedMaterialHash = 0;

        // FMeshResolveCache::GetEpoch() at the last resolve.
        uint32  CachedResolveEpoch = 0;

        FUNCTION()
        void SetMaterialAtSlot(CMaterialInterface* Material, uint32 Slot)
        {
            if (static_cast<uint32>(MaterialOverrides.Num()) <= Slot)
            {
                MaterialOverrides.SetNum(Slot + 1);
            }

            MaterialOverrides[Slot] = Material;
            InvalidateRenderResolve();
        }

        // Slot -1 sets it on every slot whose material has the parameter.
        FUNCTION()
        void SetMaterialScalar(FName Name, float Value, int32 Slot = -1) { MaterialParameters.SetScalar(Name, Value, Slot); }

        FUNCTION()
        void SetMaterialVector(FName Name, FVector4 Value, int32 Slot = -1) { MaterialParameters.SetVector(Name, Value, Slot); }

        FUNCTION()
        void SetMaterialTexture(FName Name, CTexture* Texture, int32 Slot = -1) { MaterialParameters.SetTexture(Name, Texture, Slot); }

        // Back to the material's own value. False when nothing was overridden.
        FUNCTION()
        bool ClearMaterialParameter(FName Name, int32 Slot = -1) { return MaterialParameters.Remove(Name, Slot); }

        // Forces a full re-resolve; the renderer learns of the write itself from the mutable access that made it, as Bevy's Changed does.
        FUNCTION()
        void MarkRenderStateDirty() { InvalidateRenderResolve(); }

        void InvalidateRenderResolve();

        #if USING(WITH_EDITOR)
        void PostEditChange(const FPropertyChangedEvent& Event) { InvalidateRenderResolve(); }
        #endif
    };
}
