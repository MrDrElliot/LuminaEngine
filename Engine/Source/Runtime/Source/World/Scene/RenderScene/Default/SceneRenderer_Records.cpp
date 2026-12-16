#include "RuntimePCH.h"
#include "SceneRendererInternal.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/WindBlockerComponent.h"

namespace Lumina
{
    namespace
    {
        // Rigid, so the axes stay unit length and the entity's scale moves into the extent.
        FParticleShapeGPU MakeParticleShape(const SGlobalTransformComponent& Transform, EParticleShapeType Shape, const FVector3& Extent)
        {
            const FTransform& World = Transform.Transform;
            const FVector3 Scale = World.GetScale();

            // Scaled then normalized, so a negative scale flips its axis the way the matrix column does.
            FParticleShapeGPU Out;
            Out.Center = FVector4(World.GetLocation(), (float)Shape);
            Out.AxisX  = FVector4(Math::Normalize(World.TransformVector(FVector3(1.0f, 0.0f, 0.0f))), 0.0f);
            Out.AxisY  = FVector4(Math::Normalize(World.TransformVector(FVector3(0.0f, 1.0f, 0.0f))), 0.0f);
            Out.AxisZ  = FVector4(Math::Normalize(World.TransformVector(FVector3(0.0f, 0.0f, 1.0f))), 0.0f);
            Out.Extent = Shape == EParticleShapeType::Sphere
                ? FVector4(Extent.x * Math::Max(Math::Max(Scale.x, Scale.y), Scale.z), 0.0f, 0.0f, 0.0f)
                : FVector4(Extent * Scale, 0.0f);
            Out.Params = FVector4(0.0f);
            return Out;
        }

        uint32 WaterTextureIndex(const TStrongObjectPtr<CTexture>& Texture, bool& bPending)
        {
            const CTexture* Resolved = Texture.Get();
            const int32     ID       = Resolved != nullptr ? Resolved->GetResourceID() : -1;
            bPending |= Resolved != nullptr && ID < 0;
            return ID >= 0 ? (uint32)ID : Constants::kIndexNoneU32;
        }
    }

    ESceneRecord FParticleAttractorSource::Build(FSceneRecordContext&, const ECS::FRegistry&, ECS::FEntity, const FComponent& Attractor,
                                                 const SGlobalTransformComponent& Transform, FRecord& Out)
    {
        if (!Attractor.bEnabled || Attractor.Strength == 0.0f)
        {
            return ESceneRecord::Drop;
        }
        Out        = MakeParticleShape(Transform, Attractor.Shape, Attractor.Extent);
        Out.Params = FVector4(Attractor.Strength, Attractor.Attenuation, Attractor.Directionality, 0.0f);
        return ESceneRecord::Keep;
    }

    // Particle state is simulated in world space, so its fields stay there too.
    FParticleShapeGPU FParticleAttractorSource::ToGPU(const FRecord& Record, const FRenderOrigin&)
    {
        return Record;
    }

    ESceneRecord FParticleColliderSource::Build(FSceneRecordContext&, const ECS::FRegistry&, ECS::FEntity, const FComponent& Collider,
                                                const SGlobalTransformComponent& Transform, FRecord& Out)
    {
        if (!Collider.bEnabled)
        {
            return ESceneRecord::Drop;
        }
        Out = MakeParticleShape(Transform, Collider.Shape, Collider.Extent);
        return ESceneRecord::Keep;
    }

    FParticleShapeGPU FParticleColliderSource::ToGPU(const FRecord& Record, const FRenderOrigin&)
    {
        return Record;
    }

    ESceneRecord FFogVolumeSource::Build(FSceneRecordContext&, const ECS::FRegistry&, ECS::FEntity, const FComponent& Volume,
                                         const SGlobalTransformComponent& Transform, FRecord& Out)
    {
        if (!Volume.bEnabled)
        {
            return ESceneRecord::Drop;
        }

        FVector3 Extent = FVector3(Math::Max(Volume.Extent.x, 0.01f), Math::Max(Volume.Extent.y, 0.01f), Math::Max(Volume.Extent.z, 0.01f));
        if (Volume.bSphere)
        {
            // A sphere is a uniform scale, so the shader's radial test stays a plain length.
            Extent = FVector3(Math::Max(Extent.x, Math::Max(Extent.y, Extent.z)));
        }

        Out.VolumeToWorld = Math::Scale(Transform.GetMatrix(), Extent);
        Out.Gpu.Albedo    = FVector4(Volume.Albedo, FogContrastThreshold / Math::Max(Volume.VisibilityDistance, 1.0f));
        Out.Gpu.Emissive  = FVector4(Volume.EmissiveColor * Math::Max(Volume.EmissiveIntensity, 0.0f), 0.0f);
        Out.Gpu.Params    = FVector4(Volume.bSphere ? 1.0f : 0.0f, Math::Clamp(Volume.EdgeSoftness, 0.001f, 1.0f), Math::Max(Volume.ScatteringIntensity, 0.0f), 0.0f);
        Out.Gpu.Detail    = FVector4(Math::Saturate(Volume.NoiseStrength), 1.0f / Math::Max(Volume.NoiseScale, 0.1f), Math::Saturate(Volume.HeightFalloff), 0.0f);
        return ESceneRecord::Keep;
    }

    FGPUFogVolume FFogVolumeSource::ToGPU(const FRecord& Record, const FRenderOrigin& Origin)
    {
        FGPUFogVolume Out = Record.Gpu;
        Out.WorldToVolume = Math::Inverse(Origin.ToRender(Record.VolumeToWorld));
        return Out;
    }

    ESceneRecord FWindBlockerSource::Build(FSceneRecordContext&, const ECS::FRegistry&, ECS::FEntity, const FComponent& Blocker,
                                           const SGlobalTransformComponent& Transform, FRecord& Out)
    {
        if (!Blocker.bEnabled || Blocker.Strength <= 0.0f)
        {
            return ESceneRecord::Drop;
        }

        const FTransform& World = Transform.Transform;
        Out.AxisX      = FVector4(World.TransformDirection(FVector3(1.0f, 0.0f, 0.0f)), 0.0f);
        Out.AxisY      = FVector4(World.TransformDirection(FVector3(0.0f, 1.0f, 0.0f)), 0.0f);
        Out.AxisZ      = FVector4(World.TransformDirection(FVector3(0.0f, 0.0f, 1.0f)), 0.0f);
        Out.Location   = FVector4(World.GetLocation(), 0.0f);
        Out.HalfExtent = FVector4(Math::Abs(Blocker.Extent * World.GetScale()), Math::Max(Blocker.Falloff, 0.001f));
        Out.Params     = FVector4(Math::Saturate(Blocker.Strength), 0.0f, 0.0f, 0.0f);
        return ESceneRecord::Keep;
    }

    FWindBlockerGPU FWindBlockerSource::ToGPU(const FRecord& Record, const FRenderOrigin& Origin)
    {
        const FVector3 Location = Origin.ToRender(FVector3(Record.Location));
        FWindBlockerGPU Out;
        Out.WorldToBoxX = FVector4(FVector3(Record.AxisX), -Math::Dot(FVector3(Record.AxisX), Location));
        Out.WorldToBoxY = FVector4(FVector3(Record.AxisY), -Math::Dot(FVector3(Record.AxisY), Location));
        Out.WorldToBoxZ = FVector4(FVector3(Record.AxisZ), -Math::Dot(FVector3(Record.AxisZ), Location));
        Out.HalfExtent  = Record.HalfExtent;
        Out.Params      = Record.Params;
        return Out;
    }

    ESceneRecord FWaterSource::Build(FSceneRecordContext&, const ECS::FRegistry&, ECS::FEntity, const FComponent& Water,
                                        const SGlobalTransformComponent& Transform, FRecord& Out)
    {
        bool       bPending = false;
        FGPUWater& Surface  = Out.Body.Surface;
        Surface.WaterToWorld = WaterToWorld(Water, Transform.GetMatrix());
        Surface.WorldToWater = Math::Inverse(Surface.WaterToWorld);

        Surface.ShallowColor = FVector4(Water.ShallowColor, 1.0f);
        Surface.DeepColor    = FVector4(Water.DeepColor, 1.0f);
        Surface.FoamColor    = FVector4(Water.FoamColor, 1.0f);

        FVector2    Wind    = Water.WindDirection;
        const float WindLen = Math::Sqrt(Wind.x * Wind.x + Wind.y * Wind.y);
        Wind = (WindLen > 1e-4f) ? FVector2(Wind.x / WindLen, Wind.y / WindLen) : FVector2(1.0f, 0.0f);

        Surface.WindAndWave    = FVector4(Wind.x, Wind.y, Water.WindSpeed, Water.WaveAmplitude);
        Surface.WaveParams     = FVector4(Math::Clamp(Water.Choppiness, 0.0f, 1.0f),
                                          Math::Max(Water.WaveLength, 0.5f),
                                          (float)Math::Clamp(Water.WaveCount, 1, 8),
                                          Math::Clamp(Water.DetailStrength, 0.0f, 1.0f));
        Surface.RefractReflect = FVector4(Math::Max(Water.RefractionStrength, 0.0f),
                                          Math::Clamp(Water.ReflectionStrength, 0.0f, 1.0f),
                                          Math::Clamp(Water.Roughness, 0.0f, 1.0f),
                                          Math::Max(Water.FresnelPower, 1.0f));
        Surface.FoamAbsorb     = FVector4(Math::Max(Water.ShorelineFoamWidth, 0.0f),
                                          Math::Clamp(Water.CrestFoamAmount, 0.0f, 1.0f),
                                          Math::Max(Water.DepthFadeDistance, 0.01f),
                                          Math::Max(Water.AbsorptionScale, 0.0f));
        Surface.SSRSpecOpacity = FVector4(Math::Max(Water.SSRMaxDistance, 1.0f),
                                          (float)Math::Clamp(Water.SSRStepCount, 8, 128),
                                          Math::Max(Water.SpecularIntensity, 0.0f),
                                          Math::Clamp(Water.Opacity, 0.0f, 1.0f));
        Surface.DetailParams   = FVector4(Math::Max(Water.DetailTileSize, 0.01f),
                                          Math::Max(Water.DetailScrollSpeed, 0.0f),
                                          Math::Max(Water.FoamTiling, 0.01f),
                                          Math::Max(Water.FoamIntensity, 0.0f));

        Surface.InteractionParams = FVector4(Water.bInteractive ? Math::Max(Water.InteractionRippleScale, 0.0f) : 0.0f,
                                             Water.bInteractive ? Math::Max(Water.InteractionFoamScale, 0.0f) : 0.0f,
                                             Math::Max(Water.RainRippleScale, 0.0f),
                                             Math::Max(Water.CausticStrength, 0.0f));
        const float ShoalDepth = WaterShoalDepth(Water);
        Surface.ShoreParams       = FVector4(ShoalDepth,
                                             Math::Max(Water.BreakerScale, 0.0f) * Math::Max(Water.WaveAmplitude, 0.0f),
                                             kWaterBreakerTurns * Math::TwoPi<float>() / Math::Max(ShoalDepth, 0.01f),
                                             Math::TwoPi<float>() / kWaterBreakerPeriod);
        Surface.DetailNormalIndex = WaterTextureIndex(Water.DetailNormalMap, bPending);
        Surface.FoamTextureIndex  = WaterTextureIndex(Water.FoamTexture, bPending);
        Surface.GridResolution    = (uint32)Math::Clamp(Water.GridResolution, 2, 512);
        const float BodyWidth  = Math::Max(Math::Max(Water.Extent.x, Water.Extent.y), 1.0f);
        Surface.HorizonScale      = Math::Max(Water.HorizonExtent / BodyWidth, 1.0f);


        BuildWaterWaves(Water, Out.Body.Waves);

        Out.Underwater.PlaneNormalAndHeight = FVector4(0.0f, 1.0f, 0.0f, Transform.GetLocation().y);
        Out.Underwater.FogColorDensity      = FVector4(Water.UnderwaterFogColor, Math::Max(Water.UnderwaterFogDensity, 0.0f));
        Out.Underwater.TintDistortion       = FVector4(Water.UnderwaterTint, Math::Max(Water.UnderwaterDistortion, 0.0f));
        Out.Underwater.DeepColor            = FVector4(Water.DeepColor, 0.0f);

        // A texture still loading reports no tick when it lands, so the record is asked again until it has one.
        return bPending ? ESceneRecord::KeepVolatile : ESceneRecord::Keep;
    }

    FWaterBodyGPU FWaterSource::ToGPU(const FRecord& Record, const FRenderOrigin& Origin)
    {
        FWaterBodyGPU Out = Record.Body;
        Origin.ToRender(Out.Surface.WaterToWorld, Out.Surface.WorldToWater);
        for (FWaterWave& Wave : Out.Waves)
        {
            // The shader takes its phase from a render position, so the origin's share goes in here where a double can hold it.
            const double OriginPhase = (double)Wave.K * ((double)Wave.Direction.x * Origin.Value.x + (double)Wave.Direction.y * Origin.Value.z);
            Wave.Phase = (float)std::fmod((double)Wave.Phase + OriginPhase, (double)Math::TwoPi<float>());
        }
        return Out;
    }

    FDecalMaterialResolver::FState FDecalMaterialResolver::Resolve(CMaterialInterface* Material)
    {
        if (Material == nullptr)
        {
            return {};
        }
        if (const int32* Found = Lookup.Find(Material))
        {
            return States[*Found];
        }

        FState   State;
        FShaderH DecalVS;
        FShaderH DecalPS;
        // Textures load on demand, and a decal drawn on the placeholder would stamp the missing-texture color onto the world.
        if (Material->ResolveDomainShaders(EMaterialType::Decal, DecalVS, DecalPS) && Material->RequestTexturesResolved())
        {
            State.ShaderOwner   = Material->GetMaterial();
            State.SwitchKey     = Material->GetStaticSwitchKey();
            State.MaterialIndex = Material->GetMaterialIndex();
            State.bUsable       = State.MaterialIndex >= 0 && State.ShaderOwner != nullptr;
        }

        Lookup.Add(Material, States.Add(State));
        return State;
    }

    void FDecalMaterialResolver::Reset()
    {
        States.Reset();
        Lookup.Reset();
    }

    int32 FDecalParameterSlots::Assign(ECS::FEntity Entity, CMaterialInterface* Base, const SMaterialParameters& Parameters)
    {
        FMaterialOverrideSlots* Registry = Render().GetMaterialOverrideSlots();
        TInlineVector<SMaterialParameterOverride, 8> ForSlot;
        Parameters.CollectForSlot(0, ForSlot);
        if (ForSlot.IsEmpty() || Registry == nullptr)
        {
            ByEntity.Remove(Entity.Value);
            return -1;
        }

        FMaterialOverrideSlots::FHandle& Handle = ByEntity.FindOrAdd(Entity.Value);
        Registry->Assign(Handle, Base, ForSlot);
        return Handle.GetSlot();
    }

    ESceneRecord FDecalSource::Build(FSceneRecordContext& Context, const ECS::FRegistry&, ECS::FEntity Entity, const FComponent& Decal,
                                     const SGlobalTransformComponent& Transform, FRecord& Out)
    {
        CMaterialInterface* Material = Decal.DecalMaterial.Get();
        if (Material == nullptr || Context.DecalMaterials == nullptr)
        {
            return ESceneRecord::Drop;
        }
        const FDecalMaterialResolver::FState State = Context.DecalMaterials->Resolve(Material);
        if (!State.bUsable)
        {
            return ESceneRecord::Retry;
        }

        const int32 Columns = Math::Max(Decal.AtlasColumns, 1);
        const int32 Rows    = Math::Max(Decal.AtlasRows, 1);
        const int32 Cell    = Math::Clamp(Decal.AtlasCell, 0, Columns * Rows - 1);
        const bool  bTimed  = Decal.Lifetime > 0.0f && Decal.SpawnTime >= 0.0f;

        FGPUDecal& Gpu     = Out.Gpu;
        Gpu.DecalToWorld   = Math::Scale(Transform.GetMatrix(), Decal.Size);
        Gpu.WorldToDecal   = Math::Inverse(Gpu.DecalToWorld);
        Gpu.FadeAngleCos   = Math::Cos(Math::Radians(Math::Clamp(Decal.FadeAngle, 0.0f, 89.9f)));
        Gpu.Opacity        = Math::Clamp(Decal.Opacity * Decal.Modulate.w, 0.0f, 1.0f);
        Gpu.MaterialIndex  = (uint32)State.MaterialIndex;
        Gpu.EmissionEnergy = Math::Max(Decal.EmissionEnergy, 0.0f);
        Gpu.UVTransform    = FVector4(1.0f / (float)Columns, 1.0f / (float)Rows, (float)(Cell % Columns) / (float)Columns, (float)(Cell / Columns) / (float)Rows);
        Gpu.Modulate       = FVector4(Decal.Modulate.x, Decal.Modulate.y, Decal.Modulate.z, Math::Clamp(Decal.AlbedoMix, 0.0f, 1.0f));
        Gpu.Fades          = FVector4(Decal.bDistanceFade ? Math::Max(Decal.DistanceFadeBegin, 0.0f) : -1.0f,
                                      Math::Max(Decal.DistanceFadeLength, 0.0f),
                                      Math::Clamp(Decal.UpperFade, 0.0f, 1.0f), Math::Clamp(Decal.LowerFade, 0.0f, 1.0f));
        // The shader fades against the world clock, so a timed decal needs no resend while it runs out.
        Gpu.Lifetime       = bTimed ? FVector4(Decal.SpawnTime + Decal.Lifetime + Math::Max(Decal.FadeOutDuration, 0.0f),
                                               Decal.FadeOutDuration > 0.0f ? 1.0f / Decal.FadeOutDuration : 0.0f, 1.0f, 0.0f)
                                    : FVector4(0.0f);

        Out.BaseMaterialIndex = State.MaterialIndex;
        if (Context.DecalParameters != nullptr)
        {
            const int32 OverrideSlot = Context.DecalParameters->Assign(Entity, Material, Decal.MaterialParameters);
            Gpu.MaterialIndex = OverrideSlot >= 0 ? (uint32)OverrideSlot : Gpu.MaterialIndex;
        }

        Out.Material    = Material;
        Out.ShaderOwner = State.ShaderOwner;
        Out.SwitchKey   = State.SwitchKey;
        Out.SortOrder   = Decal.SortOrder;
        Out.LayerBits   = Decal.RenderLayers.Bits;
        return ESceneRecord::Keep;
    }

    FGPUDecal FDecalSource::ToGPU(const FRecord& Record, const FRenderOrigin& Origin)
    {
        FGPUDecal Out = Record.Gpu;
        Origin.ToRender(Out.DecalToWorld, Out.WorldToDecal);
        return Out;
    }

    ESceneRecord FBillboardSource::Build(FSceneRecordContext&, const ECS::FRegistry&, ECS::FEntity Entity, const FComponent& Billboard,
                                         const SGlobalTransformComponent& Transform, FRecord& Out)
    {
        CTexture* Texture = Billboard.Texture.Get();
        if (Texture == nullptr)
        {
            return ESceneRecord::Drop;
        }
        if (Texture->GetResourceID() < 0)
        {
            return ESceneRecord::Retry;
        }

        Out.Gpu.Position     = Transform.GetLocation();
        Out.Gpu.Size         = Billboard.Scale;
        Out.Gpu.ColorPack    = PackColor(Billboard.Tint);
        Out.Gpu.TextureIndex = (uint32)Texture->GetResourceID();
        Out.Gpu.EntityID     = Entity.Value;
        Out.Texture          = Texture;
        return ESceneRecord::Keep;
    }

    FBillboardInstance FBillboardSource::ToGPU(const FRecord& Record, const FRenderOrigin& Origin)
    {
        FBillboardInstance Out = Record.Gpu;
        Out.Position = Origin.ToRender(Out.Position);
        return Out;
    }

    ESceneRecord FSpriteSource::Build(FSceneRecordContext&, const ECS::FRegistry&, ECS::FEntity Entity, const FComponent& Sprite,
                                      const SGlobalTransformComponent& Transform, FRecord& Out)
    {
        CTexture* Texture = Sprite.Texture.Get();
        if (Texture == nullptr)
        {
            return ESceneRecord::Drop;
        }
        // A texture still streaming in reports no tick when it lands.
        if (Texture->GetResourceID() < 0 || Texture->GetNumMips() == 0)
        {
            return ESceneRecord::Retry;
        }

        const FTextureResource::FMip& Base = Texture->GetTextureResource().Mips[0];
        const float TexW = (float)Base.Width;
        const float TexH = (float)Base.Height;
        if (TexW <= 0.0f || TexH <= 0.0f)
        {
            return ESceneRecord::Drop;
        }

        float U0, V0, U1, V1, FrameW, FrameH;
        if (Sprite.bRegionEnabled)
        {
            FrameW = Sprite.RegionRect.z;
            FrameH = Sprite.RegionRect.w;
            if (FrameW <= 0.0f || FrameH <= 0.0f)
            {
                return ESceneRecord::Drop;
            }
            U0 = Sprite.RegionRect.x / TexW;
            V0 = Sprite.RegionRect.y / TexH;
            U1 = (Sprite.RegionRect.x + FrameW) / TexW;
            V1 = (Sprite.RegionRect.y + FrameH) / TexH;
        }
        else
        {
            const int32 HF    = Math::Max(Sprite.HFrames, 1);
            const int32 VF    = Math::Max(Sprite.VFrames, 1);
            const int32 Index = Math::Clamp(Sprite.Frame, 0, HF * VF - 1);
            const int32 Cx    = Index % HF;
            const int32 Cy    = Index / HF;

            FrameW = TexW / (float)HF;
            FrameH = TexH / (float)VF;
            U0 = (float)Cx / (float)HF;
            V0 = (float)Cy / (float)VF;
            U1 = (float)(Cx + 1) / (float)HF;
            V1 = (float)(Cy + 1) / (float)VF;
        }

        if (Sprite.bFlipH)
        {
            const float SwapU = U0; U0 = U1; U1 = SwapU;
        }
        if (Sprite.bFlipV)
        {
            const float SwapV = V0; V0 = V1; V1 = SwapV;
        }

        const FMatrix4 WorldMatrix = Transform.GetMatrix();
        const FVector3 Origin      = FVector3(WorldMatrix[3]);

        const float ScaleX = Math::Length(FVector3(WorldMatrix[0]));
        const float ScaleY = Math::Length(FVector3(WorldMatrix[1]));
        const float QuadW  = FrameW * Sprite.PixelSize * ScaleX;
        const float QuadH  = FrameH * Sprite.PixelSize * ScaleY;

        // Uncentered anchors the frame's top-left at the origin, so it hangs right and down.
        FVector2 PlaneMin = Sprite.bCentered ? FVector2(-QuadW * 0.5f, -QuadH * 0.5f) : FVector2(0.0f, -QuadH);
        FVector2 PlaneMax = Sprite.bCentered ? FVector2( QuadW * 0.5f,  QuadH * 0.5f) : FVector2(QuadW, 0.0f);

        // Offset is authored in texture pixels with y running down, as the 2D sprite editors do.
        const FVector2 OffsetWorld( Sprite.Offset.x * Sprite.PixelSize * ScaleX,
                                   -Sprite.Offset.y * Sprite.PixelSize * ScaleY);
        PlaneMin += OffsetWorld;
        PlaneMax += OffsetWorld;

        const bool bBillboard  = Sprite.BillboardMode == ESpriteBillboardMode::Enabled;
        const bool bYBillboard = Sprite.BillboardMode == ESpriteBillboardMode::YBillboard;

        FGPUSprite& Gpu = Out.Gpu;
        Gpu.Origin    = Origin;
        Gpu.Right     = (bBillboard || bYBillboard) ? FVector3(0.0f) : Math::Normalize(FVector3(WorldMatrix[0]));
        Gpu.Up        = (bBillboard || bYBillboard) ? FVector3(0.0f) : Math::Normalize(FVector3(WorldMatrix[1]));
        Gpu.UVRect    = FVector4(U0, V0, U1, V1);
        Gpu.PlaneMin  = PlaneMin;
        Gpu.PlaneMax  = PlaneMax;
        Gpu.ColorPack = PackColor(Sprite.Modulate);
        Gpu.EntityID  = Entity.Value;
        Gpu.Flags     = ((Sprite.AlphaCut == ESpriteAlphaCut::Discard) ? SPRITE_FLAG_ALPHA_CUT : 0u)
                      | (bBillboard ? SPRITE_FLAG_BILLBOARD : 0u) | (bYBillboard ? SPRITE_FLAG_Y_BILLBOARD : 0u);
        Gpu.AlphaCutThreshold = Sprite.AlphaCutThreshold;

        Out.Texture      = Texture;
        Out.Radius       = Math::Max(Math::Abs(PlaneMin.x), Math::Abs(PlaneMax.x)) + Math::Max(Math::Abs(PlaneMin.y), Math::Abs(PlaneMax.y));
        Out.SortOrder    = Sprite.SortOrder;
        Out.TextureIndex = (uint32)Texture->GetResourceID();
        Out.LayerBits    = Sprite.RenderLayers.Bits;
        Out.StateBits    = (Sprite.bDepthTest ? kDepthTest : 0u) | (Sprite.bDoubleSided ? kDoubleSided : 0u);
        return ESceneRecord::Keep;
    }

    FGPUSprite FSpriteSource::ToGPU(const FRecord& Record, const FRenderOrigin& Origin)
    {
        FGPUSprite Out = Record.Gpu;
        Out.Origin = Origin.ToRender(Out.Origin);
        return Out;
    }

    ESceneRecord FTextSource::Build(FSceneRecordContext&, const ECS::FRegistry&, ECS::FEntity, const FComponent& Text,
                                    const SGlobalTransformComponent&, FRecord& Out)
    {
        if (Text.Text.IsEmpty())
        {
            return ESceneRecord::Drop;
        }
        Out.Font = Text.Font.Get();
        return ESceneRecord::Keep;
    }

    void FDefaultSceneRenderer::AttachRecordSets(ECS::FRegistry& Registry)
    {
        ParticleAttractorRecords.Set.Attach(Registry);
        ParticleColliderRecords.Set.Attach(Registry);
        FogVolumeRecords.Set.Attach(Registry);
        WindBlockerRecords.Set.Attach(Registry);
        WaterRecords.Set.Attach(Registry);
        DecalRecords.Set.Attach(Registry);
        SpriteRecords.Set.Attach(Registry);
        BillboardRecords.Set.Attach(Registry);
        TextSet.Attach(Registry);
    }

    void FDefaultSceneRenderer::DetachRecordSets()
    {
        ParticleAttractorRecords.Set.Detach();
        ParticleColliderRecords.Set.Detach();
        FogVolumeRecords.Set.Detach();
        WindBlockerRecords.Set.Detach();
        WaterRecords.Set.Detach();
        DecalRecords.Set.Detach();
        DecalParameters.Reset();
        SpriteRecords.Set.Detach();
        BillboardRecords.Set.Detach();
        SpriteBatchesRetained.Reset();
        SpriteOrderKey = 0;
        TextSet.Detach();
        TextBatchesRetained.Reset();
        TextKey = 0;
        DecalRuns.Reset();
        DecalOrderKey = 0;
    }

    void FDefaultSceneRenderer::UploadRecordTables(RHI::FCmdListH CL)
    {
        SCENE_GPU_SCOPE(CL, "Record Tables");
        UploadRecords(CL, ParticleAttractorRecords);
        UploadRecords(CL, ParticleColliderRecords);
        UploadRecords(CL, FogVolumeRecords);
        UploadRecords(CL, WindBlockerRecords);
        UploadRecords(CL, WaterRecords);
        UploadRecords(CL, DecalRecords);
        UploadRecords(CL, DecalOrder);
        UploadRecords(CL, SpriteRecords);
        UploadRecords(CL, BillboardRecords);
        UploadRecords(CL, SpriteOrder);
        UploadRecords(CL, TextGlyphTable);
    }

    bool FDefaultSceneRenderer::WriteRecordTable(RHI::FCmdListH CL, FSceneBuffer& Buffer, const TVector<uint32>& Indices, const void* Records, uint64 Stride, uint32 Count)
    {
        if (Count == 0u)
        {
            return true;
        }

        // Kept across a grow, since only what changed is sent.
        ReserveBuffer(CL, Buffer, (uint64)Count * Stride, /*bAllowShrink*/ false, /*bPreserveContents*/ true);
        if (Buffer.Gpu == 0 || Buffer.Size < (uint64)Count * Stride)
        {
            return false;
        }
        if (Indices.IsEmpty())
        {
            return true;
        }

        const uint64 Total = (uint64)Indices.Num() * Stride;
        const RHI::FTransientAlloc Staging = RHI::AllocTransient(Total);
        if (Staging.Cpu == nullptr)
        {
            return false;
        }
        Memory::Memcpy(Staging.Cpu, Records, Total);

        // Neighboring indices that were staged side by side go up as one copy.
        TVector<RHI::FBufferCopy>& Copies = UploadCopyScratch;
        Copies.Reset();
        for (int32 First = 0; First < Indices.Num();)
        {
            int32 End = First + 1;
            while (End < Indices.Num() && Indices[End] == Indices[End - 1] + 1u)
            {
                ++End;
            }
            const uint64 Bytes = (uint64)(End - First) * Stride;
            Copies.Add(RHI::FBufferCopy{ { Buffer.Gpu + (uint64)Indices[First] * Stride, Bytes }, { Staging.Gpu + (uint64)First * Stride, Bytes } });
            First = End;
        }

        RHI::CmdBarrier(CL,
            RHI::EStageFlags::AllCommands, RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite | RHI::EAccessFlags::TransferWrite,
            RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferRead | RHI::EAccessFlags::TransferWrite);
        RHI::CmdMemcpyBatch(CL, TSpan<const RHI::FBufferCopy>(Copies.GetData(), Copies.Num()));
        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite,
            RHI::EStageFlags::AllCommands, RHI::EAccessFlags::ShaderRead | RHI::EAccessFlags::ShaderWrite);
        return true;
    }
}
