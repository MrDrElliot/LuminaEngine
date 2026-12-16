#pragma once

#include "Assets/AssetTypes/Material/MaterialOverrideSlots.h"
#include "World/Entity/Components/WaterComponent.h"
#include "World/Scene/RenderScene/EnvironmentRenderTypes.h"
#include "World/Scene/RenderScene/SceneEntitySet.h"
#include "World/Scene/RenderScene/SceneRenderTypes.h"

namespace Lumina
{
    class CMaterial;
    class CMaterialInterface;
    class CFont;
    struct STextComponent;
    class CTexture;
    struct SBillboardComponent;
    struct SSprite3DComponent;
    struct SDecalComponent;
    struct SParticleAttractorComponent;
    struct SParticleColliderComponent;
    struct SLocalFogVolumeComponent;
    struct SWindBlockerComponent;

    // Resolved once per frame for each decal material, however many decals share it.
    struct FDecalMaterialResolver
    {
        struct FState
        {
            CMaterial* ShaderOwner   = nullptr;
            uint64     SwitchKey     = 0;
            int32      MaterialIndex = -1;
            bool       bUsable       = false;
        };

        FState Resolve(CMaterialInterface* Material);
        void   Reset();

        TVector<FState>                      States;
        THashMap<CMaterialInterface*, int32> Lookup;
    };

    // The override slots decals draw with, kept beside their records since those are compared as bytes.
    struct FDecalParameterSlots
    {
        // The slot this decal draws with, or -1 when it draws Base as is.
        int32 Assign(ECS::FEntity Entity, CMaterialInterface* Base, const SMaterialParameters& Parameters);

        // Lets go of the slots of decals no longer in Set.
        template<typename TSet>
        void Prune(const TSet& Set)
        {
            if (ByEntity.IsEmpty() || Set.GetMembershipSerial() == PrunedSerial)
            {
                return;
            }
            PrunedSerial = Set.GetMembershipSerial();
            for (auto It = ByEntity.begin(); It != ByEntity.end();)
            {
                if (Set.Contains(It->Key))
                {
                    ++It;
                }
                else
                {
                    It = ByEntity.Remove(It);
                }
            }
        }

        void Reset() { ByEntity.Reset(); PrunedSerial = 0; }

        THashMap<uint32, FMaterialOverrideSlots::FHandle> ByEntity;
        uint64                                            PrunedSerial = 0;
    };

    // What a source may read beyond its entity.
    struct FSceneRecordContext
    {
        float                   WorldTime       = 0.0f;
        FDecalMaterialResolver* DecalMaterials  = nullptr;
        FDecalParameterSlots*   DecalParameters = nullptr;
    };

    // Each source keeps its record in world space and hands the GPU a render-space copy through ToGPU.

    struct FParticleAttractorSource
    {
        using FComponent = SParticleAttractorComponent;
        using FRecord    = FParticleShapeGPU;
        using FGPURecord = FParticleShapeGPU;
        static constexpr const char* kBufferName   = "Records.ParticleAttractors";
        static constexpr bool        bHonorsHidden = false;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Attractor,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
        static FGPURecord ToGPU(const FRecord& Record, const FRenderOrigin& Origin);
    };

    struct FParticleColliderSource
    {
        using FComponent = SParticleColliderComponent;
        using FRecord    = FParticleShapeGPU;
        using FGPURecord = FParticleShapeGPU;
        static constexpr const char* kBufferName   = "Records.ParticleColliders";
        static constexpr bool        bHonorsHidden = false;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Collider,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
        static FGPURecord ToGPU(const FRecord& Record, const FRenderOrigin& Origin);
    };

    struct FFogVolumeSource
    {
        // The forward matrix stays, since the inverse the GPU wants is only exact when taken after the origin comes off.
        struct FRecord
        {
            FMatrix4      VolumeToWorld;
            FGPUFogVolume Gpu;
        };

        using FComponent = SLocalFogVolumeComponent;
        using FGPURecord = FGPUFogVolume;
        static constexpr const char* kBufferName   = "Records.FogVolumes";
        static constexpr bool        bHonorsHidden = false;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Volume,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
        static FGPURecord ToGPU(const FRecord& Record, const FRenderOrigin& Origin);
    };

    struct FWindBlockerSource
    {
        struct FRecord
        {
            FVector4 AxisX;
            FVector4 AxisY;
            FVector4 AxisZ;
            FVector4 Location;
            FVector4 HalfExtent;
            FVector4 Params;
        };

        using FComponent = SWindBlockerComponent;
        using FGPURecord = FWindBlockerGPU;
        static constexpr const char* kBufferName   = "Records.WindBlockers";
        static constexpr bool        bHonorsHidden = false;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Blocker,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
        static FGPURecord ToGPU(const FRecord& Record, const FRenderOrigin& Origin);
    };

    struct FDecalSource
    {
        // The draw order reads the fields after the GPU part, and the material pointers are checked every frame before use.
        struct FRecord
        {
            FGPUDecal           Gpu;
            CMaterialInterface* Material    = nullptr;
            CMaterial*          ShaderOwner = nullptr;
            int32               SortOrder   = 0;
            uint32              LayerBits   = 0;
            // Instances of one master can pick different permutations, so a run is the master and this key together.
            uint64              SwitchKey   = 0;
            // The material's own slot, which Gpu points past when the decal overrides parameters.
            int32               BaseMaterialIndex = -1;
            uint32              Pad               = 0;
        };

        using FComponent = SDecalComponent;
        using FGPURecord = FGPUDecal;
        static constexpr const char* kBufferName   = "Records.Decals";
        static constexpr bool        bHonorsHidden = true;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Decal,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
        static FGPURecord ToGPU(const FRecord& Record, const FRenderOrigin& Origin);
    };

    struct FBillboardSource
    {
        // The texture is checked every frame against the slot the record was built with.
        struct FRecord
        {
            FBillboardInstance Gpu;
            CTexture*          Texture = nullptr;
            uint64             Pad     = 0;
        };
        static_assert(sizeof(FRecord) == 48, "No padding, since records are compared as bytes.");

        using FComponent = SBillboardComponent;
        using FGPURecord = FBillboardInstance;
        static constexpr const char* kBufferName   = "Records.Billboards";
        static constexpr bool        bHonorsHidden = false;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Billboard,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
        static FGPURecord ToGPU(const FRecord& Record, const FRenderOrigin& Origin);
    };

    struct FSpriteSource
    {
        static constexpr uint32 kDepthTest   = 1u << 0;
        static constexpr uint32 kDoubleSided = 1u << 1;

        // The fields after the GPU part feed the per-frame cull, sort and batching, and the texture is checked every frame before use.
        struct FRecord
        {
            FGPUSprite Gpu;
            CTexture*  Texture      = nullptr;
            float      Radius       = 0.0f;
            int32      SortOrder    = 0;
            uint32     TextureIndex = 0;
            uint32     LayerBits    = 0;
            uint32     StateBits    = 0;
            uint32     Pad          = 0;
        };
        static_assert(sizeof(FRecord) == 128, "No padding, since records are compared as bytes.");

        using FComponent = SSprite3DComponent;
        using FGPURecord = FGPUSprite;
        static constexpr const char* kBufferName   = "Records.Sprites";
        static constexpr bool        bHonorsHidden = true;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Sprite,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
        static FGPURecord ToGPU(const FRecord& Record, const FRenderOrigin& Origin);
    };

    // Membership and change detection only, since a text entity owns a varying number of glyphs.
    struct FTextSource
    {
        struct FRecord
        {
            CFont* Font = nullptr;
        };

        using FComponent = STextComponent;
        static constexpr bool bHonorsHidden = true;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Text,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
    };

    // Must stay byte-identical to FGPUWaterBody in Includes/Water.slang.
    struct FWaterBodyGPU
    {
        FGPUWater  Surface;
        FWaterWave Waves[kWaterMaxWaves];
    };
    static_assert(sizeof(FWaterBodyGPU) == 1600, "FWaterBodyGPU layout must match Includes/Water.slang");

    struct FWaterSource
    {
        struct FRecord
        {
            FWaterBodyGPU          Body;
            FWaterUnderwaterParams Underwater;
        };

        using FComponent = SWaterComponent;
        using FGPURecord = FWaterBodyGPU;
        static constexpr const char* kBufferName   = "Records.WaterBodies";
        static constexpr bool        bHonorsHidden = false;

        static ESceneRecord Build(FSceneRecordContext& Context, const ECS::FRegistry& Registry, ECS::FEntity Entity, const FComponent& Water,
                                  const SGlobalTransformComponent& Transform, FRecord& Out);
        static FGPURecord ToGPU(const FRecord& Record, const FRenderOrigin& Origin);
    };
}
