#pragma once

#include "Renderer/ShaderHandle.h"
#include "Containers/StaticArray.h"
#include "Containers/Span.h"

#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Renderer/RHIFwd.h"
#include "Renderer/RHI.h"
#include "ParticleSystem.generated.h"

namespace Lumina
{
    class CTexture;
    class CMaterialInterface;
    class CStaticMesh;
    class CTextureRenderTarget;

    REFLECT()
    enum class EParticleEmitterShape : uint8
    {
        Point,
        Sphere,
        Box,
        Cone,
        Ring,
        Disk,
        // The half of a sphere above the emitter, so a ground burst never spawns underground.
        Hemisphere,
        // The surface of the emitter's EmissionMesh, with ShapeSize.x scaling it.
        Mesh,
    };

    REFLECT()
    enum class EParticleVelocityMode : uint8
    {
        // Random vec3 between VelocityMin and VelocityMax.
        Explicit,
        // Outward from emitter origin with magnitude in SpeedRange.
        Radial,
    };

    REFLECT()
    enum class EParticleBlendMode : uint8
    {
        Alpha,
        Additive,
        PreMultiplied,
        Multiply,
    };

    // How a particle's billboard is oriented.
    REFLECT()
    enum class EParticleFacingMode : uint8
    {
        // Always square-on to the camera.
        CameraFacing,
        // Fixed to the world XZ plane, for ground decals and flat sheets.
        WorldXZ,
        // Long axis follows the velocity while still facing the camera, for sparks, rain and debris trails.
        VelocityAligned,
        // Turns toward the camera about world up only, so fire columns and distant smoke stay upright.
        VerticalAxis,
        // Lies across its velocity, so a sub-emitter spawned along a collision normal lies flat on the surface its parent hit.
        SurfaceAligned,
    };

    REFLECT()
    enum class EParticleRenderMode : uint8
    {
        Sprite,
        // Draws the emitter's Mesh at every particle, for debris and casings.
        Mesh,
        // A strip through each particle's recent positions, for rocket and tracer trails.
        Ribbon,
        // Draws nothing, for an emitter that only runs its grid or feeds other emitters.
        None,
    };

    REFLECT()
    enum class EParticleSortMode : uint8
    {
        // Farthest first, which alpha blending needs.
        ByDistance,
        OldestFirst,
        YoungestFirst,
        // Draw order is slot order, which is cheapest and fine for additive and opaque emitters.
        None,
    };

    REFLECT()
    enum class EParticleFlipbookMode : uint8
    {
        // One pass through the sheet across the particle's life.
        OverLife,
        // Plays at FlipbookFPS and wraps.
        Loop,
    };

    // What a parent emitter's particle must do for a sub-emitter to spawn from it.
    REFLECT()
    enum class EParticleEventType : uint8
    {
        Death,
        Collision,
        // EventRate times per second for as long as the parent lives.
        Continuous,
    };

    // Where a particle hit, read back from the GPU for an emitter that reports its collisions.
    REFLECT()
    struct RUNTIME_API SParticleCollision
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FVector3 Position = FVector3(0.0f);

        PROPERTY(Hidden)
        FVector3 Normal = FVector3(0.0f, 1.0f, 0.0f);

        // After the bounce, so a particle that dies on the hit reports zero.
        PROPERTY(Hidden)
        FVector3 Velocity = FVector3(0.0f);

        // How fast it was moving into the surface when it struck.
        PROPERTY(Hidden)
        float ImpactSpeed = 0.0f;

        PROPERTY(Hidden)
        float Size = 0.0f;

        PROPERTY(Hidden)
        int32 EmitterIndex = 0;
    };

    // An emitter's grid copied back from the GPU, a few frames old, for scripts to sample.
    struct RUNTIME_API FParticleGridSnapshot
    {
        int32           EmitterIndex = 0;
        FUIntVector2    Size = FUIntVector2(0u);
        uint32          Channels = 0;
        bool            bWraps = false;

        // The plane the grid lay on when it was copied, the same one the simulation used.
        FVector3        Origin = FVector3(0.0f);
        FVector3        Right = FVector3(1.0f, 0.0f, 0.0f);
        FVector3        Forward = FVector3(0.0f, 0.0f, 1.0f);
        FVector2        WorldSize = FVector2(1.0f);

        TVector<FName>  ChannelNames;

        // Cell after cell along rows, each holding Channels floats.
        TVector<float>  Values;

        // Bilinear between cell centers like the shader's SampleGrid, or zero for a channel the grid does not have.
        float Sample(FName Channel, const FVector3& WorldPosition) const;
    };

    // Which fields of an EmitParticle call replace what the spawn stack computed.
    namespace EParticleEmitFlags
    {
        enum Type : uint32
        {
            Position = 1u << 0,
            Velocity = 1u << 1,
            Color    = 1u << 2,
            Size     = 1u << 3,
        };
    }

    REFLECT()
    enum class EParticleShaderMode : uint8
    {
        Default,
        Custom,
    };

    REFLECT()
    enum class EParticleParameterType : uint8
    {
        Float,
        Int,
        Bool,
        Vec2,
        Vec3,
        Vec4,
        Color,
    };

    // Named, typed value on a particle asset, the same shape component overrides use.
    REFLECT()
    struct RUNTIME_API SParticleParameter
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FName Name;

        PROPERTY(Hidden)
        EParticleParameterType Type = EParticleParameterType::Float;

        float       Scalar  = 0.0f;
        int32       Integer = 0;
        bool        Boolean = false;
        // Vec2, Vec3, Vec4 and Color storage, with higher components zero for narrower types.
        FVector4   Vector  = FVector4(0.0f);

        // Writes only the storage matching Type.
        bool Serialize(FArchive& Ar);

        void CopyFrom(const SParticleParameter& Other)
        {
            Name    = Other.Name;
            Type    = Other.Type;
            Scalar  = Other.Scalar;
            Integer = Other.Integer;
            Boolean = Other.Boolean;
            Vector  = Other.Vector;
        }

        bool operator==(const SParticleParameter& Other) const
        {
            return Name    == Other.Name
                && Type    == Other.Type
                && Scalar  == Other.Scalar
                && Integer == Other.Integer
                && Boolean == Other.Boolean
                && Vector  == Other.Vector;
        }
    };

    // Routes a built-in simulation property through a named user parameter.
    REFLECT()
    struct RUNTIME_API SParticlePropertyBinding
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FName PropertyName;

        PROPERTY(Hidden)
        FName ParameterName;
    };

    // Floats a parameter type occupies in the module parameter block.
    inline uint32 ParticleParamComponents(EParticleParameterType Type)
    {
        switch (Type)
        {
        case EParticleParameterType::Vec2:  return 2;
        case EParticleParameterType::Vec3:  return 3;
        case EParticleParameterType::Vec4:
        case EParticleParameterType::Color: return 4;
        default:                            return 1;   // Float / Int / Bool all read as one scalar
        }
    }

    // A module input holding its authored value or the user parameter that drives it, and binding never changes the shader.
    REFLECT()
    struct RUNTIME_API SParticleParam
    {
        GENERATED_BODY()

        SParticleParam() = default;
        SParticleParam(float V)             : Type(EParticleParameterType::Float), Constant(V, 0.0f, 0.0f, 0.0f) {}
        SParticleParam(const FVector2& V)   : Type(EParticleParameterType::Vec2),  Constant(V, 0.0f, 0.0f) {}
        SParticleParam(const FVector3& V)   : Type(EParticleParameterType::Vec3),  Constant(V, 0.0f) {}
        SParticleParam(const FVector4& V)   : Type(EParticleParameterType::Vec4),  Constant(V) {}

        // Set by the constructor from the module's initial value, and picks the editor widget and which parameters can bind.
        PROPERTY(Hidden)
        EParticleParameterType Type = EParticleParameterType::Float;

        // Kept while bound, so unbinding restores it and an unresolved binding falls back to it.
        PROPERTY(Hidden)
        FVector4 Constant = FVector4(0.0f);

        // None uses Constant, otherwise the user parameter of this name, with a component override winning over the asset default.
        PROPERTY(Hidden)
        FName ParameterName;

        bool IsBound() const { return !ParameterName.IsNone(); }

        float    AsFloat()   const { return Constant.x; }
        FVector2 AsVector2() const { return FVector2(Constant.x, Constant.y); }
        FVector3 AsVector3() const { return FVector3(Constant.x, Constant.y, Constant.z); }
        FVector4 AsVector4() const { return Constant; }

        bool operator==(const SParticleParam& Other) const
        {
            return Type == Other.Type && Constant == Other.Constant && ParameterName == Other.ParameterName;
        }
    };

    // A module parameter slot fed by a named user parameter every frame, stored so the runtime never needs the editor stack.
    REFLECT()
    struct RUNTIME_API SParticleParamBinding
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FName ParameterName;

        // Index into CParticleEmitter::ModuleParamValues.
        PROPERTY(Hidden)
        int32 SlotIndex = 0;

        // Width the module declared the input at, which a narrower parameter broadcasts to fill.
        PROPERTY(Hidden)
        EParticleParameterType Type = EParticleParameterType::Float;
    };

    // Declared attributes the shared vertex shader reads by slot, so a new one is added here and in ParticleVertex.slang.
    namespace ParticleRenderAttribute
    {
        enum Type : uint8
        {
            SizeScaleX,
            SizeScaleY,
            PrevPosX,
            PrevPosY,
            PrevPosZ,
            Count
        };

        inline const char* const Names[Count] =
        {
            "SizeScaleX", "SizeScaleY",
            "PrevPosX", "PrevPosY", "PrevPosZ",
        };
    }

    struct SParticleSystemComponent;

    // Candidate itself when it can shade sprites, or null when the texture path applies instead.
    RUNTIME_API CMaterialInterface* ResolveParticleSpriteMaterial(CMaterialInterface* Candidate);

    // A spawn at a set time in the emitter's cycle, optionally repeating.
    REFLECT()
    struct RUNTIME_API SParticleBurst
    {
        GENERATED_BODY()

        // Seconds into the cycle.
        PROPERTY(Editable, Category = "Burst", ClampMin = 0.0f)
        float Time = 0.0f;

        PROPERTY(Editable, Category = "Burst", ClampMin = 0)
        int32 Count = 10;

        // Times it fires again after the first.
        PROPERTY(Editable, Category = "Burst", ClampMin = 0)
        int32 Repeats = 0;

        // Seconds between repeats.
        PROPERTY(Editable, Category = "Burst", ClampMin = 0.0f, EditCondition = "Repeats != 0", EditConditionHides)
        float Interval = 0.5f;
    };

    // Particles the bursts release while the cycle clock moves from PrevAge to Age, half open so no burst fires twice. Age below PrevAge means the cycle wrapped, and CycleLength 0 means it never does.
    RUNTIME_API uint32 CountBurstSpawns(TSpan<const SParticleBurst> Bursts, float PrevAge, float Age, float CycleLength);

    // One emitter of a CParticleSystem with its own budget, simulation shader and render settings, sharing no buffers.
    REFLECT()
    class RUNTIME_API CParticleEmitter : public CObject
    {
        GENERATED_BODY()

    public:

        CParticleEmitter() = default;

        void Serialize(FArchive& Ar) override;
        void PostLoad() override;
        void OnDestroy() override;

        // An emitter saved as its own package, which systems reference and share, rather than one living inside a system.
        bool IsAsset() const override;

        // The shader sources a generated simulation can reach, hashed once per run.
        static uint64 GetSimulationTemplateHash();

        // A generated stack with no shader for the current templates, which only an editor recompile can supply.
        bool NeedsShaderCompile() const { return ShaderMode == EParticleShaderMode::Custom && !HasCustomComputeShader(); }

        void StoreShaderInArtifactCache() const;

        // The Particle-domain material to shade sprites with, or null when the texture path applies.
        CMaterialInterface* GetRenderMaterial() const;

        FShaderH GetCustomComputeShader() const { return ComputeShader; }
        bool HasCustomComputeShader() const { return ComputeShader != nullptr; }
        bool UsesCustomShader() const { return ShaderMode == EParticleShaderMode::Custom && HasCustomComputeShader(); }

        // Enabled and holding no setting its EditValidate rules refuse, since a half-working emitter reads as the finished effect.
        bool IsSimulated() const;

        bool IsReadyForSimulation() const
        {
            if (MaxParticles <= 0)
            {
                return false;
            }
            if (ShaderMode == EParticleShaderMode::Custom && !HasCustomComputeShader())
            {
                return false;
            }
            return true;
        }

        PROPERTY(Hidden)
        TVector<uint32> ComputeShaderBinaries;

        // GetSimulationTemplateHash when the binaries in memory were built, never saved so a shader edit cannot dirty the asset.
        uint64 CompiledTemplateHash = 0;

        // Set when the asset still carried binaries from before the artifact cache, so the recompile asks for one save to drop them.
        bool bLoadedEmbeddedBinaries = false;

        // One float4 per module input, uploaded as ModuleParams each frame, so editing an input needs no recompile.
        PROPERTY(Hidden)
        TVector<FVector4> ModuleParamValues;

        // Slots a user parameter drives, left out of CompiledCodeHash because a binding never changes the shader.
        PROPERTY(Hidden)
        TVector<SParticleParamBinding> ParamBindings;

        // Layout the compiled shader was built against, and a value-only refresh that no longer matches rebuilds instead.
        PROPERTY(Hidden)
        uint64 CompiledCodeHash = 0;

        // Floats per particle in the attribute buffer, matching PARTICLE_ATTR_FLOATS, and 1 when no module declared any.
        PROPERTY(Hidden)
        uint32 AttributeFloatCount = 1;

        // Slot per ParticleRenderAttribute::Type, or -1 when the stack never declared it.
        PROPERTY(Hidden)
        TVector<int32> RenderAttributeSlots;

        // Safe on an asset saved before the entry existed.
        int32 GetRenderAttributeSlot(ParticleRenderAttribute::Type Attr) const
        {
            return (int32)Attr < RenderAttributeSlots.Num() ? RenderAttributeSlots[(int32)Attr] : -1;
        }

        // Shown as the column header in the editor.
        PROPERTY(Editable, Category = "Emitter")
        FString EmitterName = "Emitter";

        // When false the emitter gets no dispatch, draw or GPU state, so it can be muted while tuning the others.
        PROPERTY(Editable, Category = "Emitter")
        bool bEnabled = true;

        // Names the editor-only authoring stack instead of pointing at it, so cooked builds never pull in editor data.
        PROPERTY(Hidden)
        FString AuthoringStackName;

        PROPERTY(Editable, Category = "Simulation", ClampMin = 1, ClampMax = 1048576)
        int32 MaxParticles = 1024;

        PROPERTY(Editable, Category = "Simulation", ClampMin = 0.0f)
        float SpawnRate = 50.0f;

        PROPERTY(Editable, Category = "Simulation", ClampMin = 0)
        int32 BurstCount = 0;

        // Bursts at set times in each cycle, on top of Spawn Rate. Only the first eight are used.
        PROPERTY(Editable, Category = "Simulation")
        TVector<SParticleBurst> Bursts;

        // Particles per meter the emitter travels, for a trail of puffs behind something moving.
        PROPERTY(Editable, Category = "Simulation", ClampMin = 0.0f)
        float SpawnPerMeter = 0.0f;

        // Zero means infinite, used with bLooping.
        PROPERTY(Editable, Category = "Simulation", ClampMin = 0.0f)
        float Duration = 0.0f;

        PROPERTY(Editable, Category = "Simulation")
        bool bLooping = true;

        // Carries live particles along when the emitter moves or turns, for exhaust and muzzle effects.
        PROPERTY(Editable, Category = "Simulation")
        bool bLocalSpace = false;

        // Seconds simulated at once when the emitter starts, so a looping effect appears already in progress.
        PROPERTY(Editable, Category = "Simulation", ClampMin = 0.0f)
        float PrewarmTime = 0.0f;

        // Fraction of each cycle's particles released together at its start, where 1 is one burst per cycle.
        PROPERTY(Editable, Category = "Simulation", ClampMin = 0.0f, ClampMax = 1.0f)
        float Explosiveness = 0.0f;

        // Steps the simulation at this rate instead of every frame. Zero follows the frame rate.
        PROPERTY(Editable, Category = "Simulation", ClampMin = 0.0f)
        float FixedFPS = 0.0f;

        // Draws a fixed-rate emitter where its particles would be now, so a low FixedFPS still moves smoothly.
        PROPERTY(Editable, Category = "Simulation", EditCondition = "FixedFPS", EditConditionReason = "Only a fixed simulation rate needs interpolating.")
        bool bInterpolate = true;

        // Restarts the random sequence from Seed on every activation, so the effect plays the same each time.
        PROPERTY(Editable, Category = "Simulation")
        bool bUseFixedSeed = false;

        PROPERTY(Editable, Category = "Simulation", EditCondition = "bUseFixedSeed", EditConditionReason = "Turn on Use Fixed Seed to pick one.")
        int32 Seed = 0;

        // Surface a Shape Location module set to Mesh spawns on.
        PROPERTY(Editable, Category = "Simulation")
        TStrongObjectPtr<CStaticMesh> EmissionMesh;

        // Meters around the emitter its particles can reach, scaled with the entity. Off-screen bounds skip drawing, and zero never culls.
        PROPERTY(Editable, Category = "Culling", ClampMin = 0.0f)
        float VisibilityRadius = 20.0f;

        // Beyond this many meters from the camera the emitter neither simulates nor draws. Zero never culls.
        PROPERTY(Editable, Category = "Culling", ClampMin = 0.0f)
        float CullDistance = 0.0f;

        // Name of an emitter in this system whose particles spawn this one's. Empty spawns from the emitter itself.
        PROPERTY(Editable, Category = "Sub-Emitter")
        FString SpawnFromEmitter;

        PROPERTY(Editable, Category = "Sub-Emitter", EditCondition = "SpawnFromEmitter", EditConditionReason = "Name a parent emitter in Spawn From Emitter first.")
        EParticleEventType SpawnEvent = EParticleEventType::Death;

        PROPERTY(Editable, Category = "Sub-Emitter", ClampMin = 1, EditCondition = "SpawnFromEmitter", EditConditionReason = "Name a parent emitter in Spawn From Emitter first.")
        int32 ParticlesPerEvent = 1;

        // Events per second from each parent particle when SpawnEvent is Continuous.
        PROPERTY(Editable, Category = "Sub-Emitter", ClampMin = 0.0f, EditCondition = "SpawnFromEmitter && SpawnEvent == Continuous", EditConditionReason = "Applies to a Continuous spawn event from a named parent emitter.")
        float EventRate = 10.0f;

        // Fraction of the parent particle's velocity each spawned particle starts with.
        PROPERTY(Editable, Category = "Sub-Emitter", ClampMin = 0.0f, ClampMax = 1.0f, EditCondition = "SpawnFromEmitter", EditConditionReason = "Name a parent emitter in Spawn From Emitter first.")
        float InheritParentVelocity = 0.0f;

        // Points each spawned particle along the surface normal its parent hit, which SurfaceAligned facing lies flat across.
        PROPERTY(Editable, Category = "Sub-Emitter", EditCondition = "SpawnFromEmitter && SpawnEvent == Collision", EditConditionReason = "Applies to a Collision spawn event from a named parent emitter.")
        bool bSpawnAlongSurfaceNormal = false;

        // Hands where this emitter's particles hit to scripts through CSpawnSubsystem::GetParticleCollisions, a few frames late.
        PROPERTY(Editable, Category = "Events")
        bool bReportCollisions = false;

        // Below are legacy uniform fields kept hidden for assets not yet compiled to a module stack.
        PROPERTY(Hidden)
        EParticleShaderMode ShaderMode = EParticleShaderMode::Default;

        PROPERTY(Hidden)
        EParticleEmitterShape Shape = EParticleEmitterShape::Point;

        PROPERTY(Hidden)
        FVector3 ShapeSize = FVector3(1.0f, 1.0f, 1.0f);

        PROPERTY(Hidden)
        float ShapeAngle = 30.0f;

        PROPERTY(Hidden)
        EParticleVelocityMode VelocityMode = EParticleVelocityMode::Explicit;

        PROPERTY(Hidden)
        FVector3 VelocityMin = FVector3(-0.5f, 1.0f, -0.5f);

        PROPERTY(Hidden)
        FVector3 VelocityMax = FVector3(0.5f, 3.0f, 0.5f);

        PROPERTY(Hidden)
        FVector2 SpeedRange = FVector2(1.0f, 3.0f);

        PROPERTY(Hidden)
        FVector2 LifetimeRange = FVector2(1.0f, 2.0f);

        PROPERTY(Hidden)
        FVector3 Gravity = FVector3(0.0f, -9.8f, 0.0f);

        PROPERTY(Hidden)
        float Drag = 0.0f;

        // Zero spawns in world space and one carries the emitter's motion, applied at spawn regardless of modules.
        PROPERTY(Editable, Category = "Emitter", ClampMin = 0.0f, ClampMax = 1.0f)
        float InheritEmitterVelocity = 0.0f;

        PROPERTY(Hidden)
        FVector4 StartColor = FVector4(1.0f, 0.6f, 0.2f, 1.0f);

        PROPERTY(Hidden)
        FVector4 EndColor = FVector4(1.0f, 0.0f, 0.0f, 0.0f);

        PROPERTY(Hidden)
        FVector2 StartSizeRange = FVector2(0.2f, 0.3f);

        PROPERTY(Hidden)
        FVector2 EndSizeRange = FVector2(0.0f, 0.0f);

        PROPERTY(Hidden)
        FVector2 RotationRange = FVector2(0.0f, 0.0f);

        PROPERTY(Hidden)
        FVector2 RotationSpeedRange = FVector2(0.0f, 0.0f);

        PROPERTY(Hidden)
        FVector3 NoiseStrength = FVector3(0.0f);

        PROPERTY(Hidden)
        float NoiseScale = 1.0f;

        PROPERTY(Hidden)
        float NoiseSpeed = 1.0f;

        PROPERTY(Editable, Category = "Render")
        EParticleRenderMode RenderMode = EParticleRenderMode::Sprite;

        // A Particle-domain material shades sprites itself, while meshes and ribbons keep the built-in shading.
        PROPERTY(Editable, Category = "Render", EditCondition = "RenderMode == Sprite && !Texture", EditConditionReason = "To use a material, unassign the texture. Materials shade sprites only.", EditValidate = "ValidateMaterial")
        TStrongObjectPtr<CMaterialInterface> Material;

        FUNCTION()
        static FString ValidateMaterial(CMaterialInterface* Candidate);

        // Draws the particles into the sun's virtual shadow, faded by their alpha.
        PROPERTY(Editable, Category = "Render", EditCondition = "RenderMode != None")
        bool bCastShadows = false;

        PROPERTY(Editable, Category = "Render", EditCondition = "RenderMode != None")
        EParticleSortMode SortMode = EParticleSortMode::ByDistance;

        // Meters over which a sprite fades out as it nears the surface behind it, hiding the seam. Zero disables it.
        PROPERTY(Editable, Category = "Render", ClampMin = 0.0f, EditCondition = "RenderMode != None && ((RenderMode == Sprite && Material) || !bWriteDepth)", EditConditionReason = "Write Depth makes the sprite solid, so there is no seam to fade.")
        float SoftFadeDistance = 0.3f;

        // Meters from the camera inside which a sprite fades away, so a burst at the lens never fills the screen. Zero disables it.
        PROPERTY(Editable, Category = "Render", ClampMin = 0.0f, Units = "m", EditCondition = "RenderMode != None")
        float CameraFadeDistance = 0.0f;

        PROPERTY(Editable, Category = "Render|Built-in Shading", EditCondition = "RenderMode != None && (RenderMode != Sprite || !Material)", EditConditionReason = "The material decides this. To use the built-in shading, unassign the material.")
        EParticleBlendMode BlendMode = EParticleBlendMode::Additive;

        PROPERTY(Editable, Category = "Render|Built-in Shading", EditCondition = "RenderMode != None && (RenderMode != Sprite || !Material)", EditConditionReason = "The material decides this. To use the built-in shading, unassign the material.")
        TStrongObjectPtr<CTexture> Texture;

        // Shades the sprite with the sun and sky like a surface, for smoke and dust. Additive sprites are light and stay unlit.
        PROPERTY(Editable, Category = "Render|Built-in Shading", EditCondition = "RenderMode != None && (RenderMode != Sprite || !Material)", EditConditionReason = "The material decides this. To use the built-in shading, unassign the material.")
        bool bLit = false;

        PROPERTY(Editable, Category = "Render|Built-in Shading", EditCondition = "RenderMode != None && (RenderMode != Sprite || !Material)", EditConditionReason = "The material decides this. To use the built-in shading, unassign the material.")
        bool bWriteDepth = false;

        PROPERTY(Editable, Category = "Render|Sprite", EditCondition = "RenderMode == Sprite", EditConditionHides)
        EParticleFacingMode FacingMode = EParticleFacingMode::CameraFacing;

        // Seconds of travel the quad stretches along its velocity, where zero leaves it square.
        PROPERTY(Editable, Category = "Render|Sprite", ClampMin = 0.0f, EditCondition = "RenderMode == Sprite && FacingMode == VelocityAligned", EditConditionReason = "Only Velocity Aligned facing stretches.")
        float VelocityStretch = 0.0f;

        PROPERTY(Editable, Category = "Render|Mesh", EditCondition = "RenderMode == Mesh", EditConditionHides)
        TStrongObjectPtr<CStaticMesh> Mesh;

        // Points each mesh's up axis along its velocity instead of tumbling it by the particle's rotation.
        PROPERTY(Editable, Category = "Render|Mesh", EditCondition = "RenderMode == Mesh", EditConditionHides)
        bool bAlignMeshToVelocity = false;

        // Samples kept per ribbon, so more segments curve more smoothly over the same length.
        PROPERTY(Editable, Category = "Render|Ribbon", ClampMin = 2, ClampMax = 64, EditCondition = "RenderMode == Ribbon", EditConditionHides)
        int32 RibbonSegments = 12;

        // Seconds of travel the ribbon trails behind its particle.
        PROPERTY(Editable, Category = "Render|Ribbon", ClampMin = 0.01f, EditCondition = "RenderMode == Ribbon", EditConditionHides)
        float RibbonLength = 0.4f;

        // Ribbon width at the tail as a fraction of the head, which is the particle's size.
        PROPERTY(Editable, Category = "Render|Ribbon", ClampMin = 0.0f, EditCondition = "RenderMode == Ribbon", EditConditionHides)
        float RibbonTailWidth = 0.0f;

        // Sprite-sheet cells played as a flipbook, where 1x1 uses the whole texture.
        PROPERTY(Editable, Category = "Render|Flipbook", ClampMin = 1, EditCondition = "RenderMode == Sprite || RenderMode == Ribbon")
        int32 SubUVColumns = 1;

        PROPERTY(Editable, Category = "Render|Flipbook", ClampMin = 1, EditCondition = "RenderMode == Sprite || RenderMode == Ribbon")
        int32 SubUVRows = 1;

        PROPERTY(Editable, Category = "Render|Flipbook", EditCondition = "(RenderMode == Sprite || RenderMode == Ribbon) && (SubUVColumns > 1 || SubUVRows > 1)", EditConditionReason = "A 1x1 sheet has no frames to play.")
        EParticleFlipbookMode FlipbookMode = EParticleFlipbookMode::OverLife;

        PROPERTY(Editable, Category = "Render|Flipbook", ClampMin = 0.0f, EditCondition = "(RenderMode == Sprite || RenderMode == Ribbon) && FlipbookMode == Loop", EditConditionReason = "Only a looping flipbook plays at a set rate.")
        float FlipbookFPS = 15.0f;

        // Starts each particle on a random cell, so a sheet of variants reads as a mix.
        PROPERTY(Editable, Category = "Render|Flipbook", EditCondition = "RenderMode == Sprite || RenderMode == Ribbon")
        bool bRandomStartFrame = false;

        // Kept so assets authored before FacingMode still load.
        PROPERTY(Hidden)
        bool bBillboardToCamera = true;

        // Cells across the grid, along the emitter's right axis. The grid exists once a module declares a channel.
        PROPERTY(Editable, Category = "Grid", ClampMin = 1, ClampMax = 1024)
        int32 GridWidth = 128;

        // Cells along the emitter's forward axis.
        PROPERTY(Editable, Category = "Grid", ClampMin = 1, ClampMax = 1024)
        int32 GridHeight = 128;

        // Meters the grid spans along the emitter's right and forward axes, centered on the emitter.
        PROPERTY(Editable, Category = "Grid", Units = "m")
        FVector2 GridWorldSize = FVector2(10.0f, 10.0f);

        // Joins opposite edges, so stencils and deposits wrap around and a pattern tiles.
        PROPERTY(Editable, Category = "Grid")
        bool bGridWraps = false;

        // Receives the grid every frame through the Render Target Output modules, for materials to sample.
        PROPERTY(Editable, Category = "Grid")
        TStrongObjectPtr<CTextureRenderTarget> GridRenderTarget;

        // Copies the grid to the CPU every frame, a few frames late, for SParticleSystemComponent::SampleGrid.
        PROPERTY(Editable, Category = "Grid")
        bool bReadBackGrid = false;

        // Channel names in cell order, so a script can sample one by name.
        PROPERTY(Hidden)
        TVector<FName> GridChannelNames;

        // Arrays the stack reads, in the order the shader indexes them, filled from SParticleSystemComponent::SetArray.
        PROPERTY(Hidden)
        TVector<FName> ArrayNames;

        // Meters across one neighbor cell, which bounds how far a module like Boids can see.
        PROPERTY(Editable, Category = "Neighbors", ClampMin = 0.01f, Units = "m")
        float NeighborCellSize = 0.5f;

        // Cells along each axis of the cube around the emitter that particles find each other in.
        PROPERTY(Editable, Category = "Neighbors", ClampMin = 1, ClampMax = 64)
        int32 NeighborGridResolution = 32;

        // Particles one cell remembers, past which a crowded cell drops the rest.
        PROPERTY(Editable, Category = "Neighbors", ClampMin = 1, ClampMax = 32)
        int32 NeighborsPerCell = 8;

        // Set by the compile when a module looks particles up by their neighbors.
        PROPERTY(Hidden)
        bool bUsesNeighborGrid = false;

        // Floats per grid cell the compiled stack declared, zero when it has no grid.
        PROPERTY(Hidden)
        uint32 GridChannelCount = 0;

        // Dispatches per frame of each simulation stage, in stack order.
        PROPERTY(Hidden)
        TVector<int32> GridStageIterations;

    private:

        uint64 MakeArtifactKey() const;
        bool LoadShaderFromArtifactCache();
        void CommitComputeShader();
        void ReleaseComputeShader();

        FShaderH ComputeShader = {};
    };

    // Ordered emitters plus the user parameters they share, which component overrides address by name per asset.
    REFLECT()
    class RUNTIME_API CParticleSystem : public CObject
    {
        GENERATED_BODY()

    public:

        CParticleSystem() = default;

        void Serialize(FArchive& Ar) override;
        bool IsAsset() const override { return true; }
        void PostLoad() override;

        // Draw order, and never empty after PostLoad.
        PROPERTY(Hidden)
        TVector<TStrongObjectPtr<CParticleEmitter>> Emitters;

        // Gives the new emitter a unique display name.
        CParticleEmitter* AddEmitter();

        // Refuses to remove the last emitter, since every consumer assumes at least one.
        bool RemoveEmitter(CParticleEmitter* Emitter);

        // Direction -1 draws it earlier and +1 later, doing nothing at the ends.
        void MoveEmitter(CParticleEmitter* Emitter, int32 Direction);

        PROPERTY(Editable, Category = "User Parameters")
        TVector<SParticleParameter> UserParameters;

        PROPERTY(Hidden)
        TVector<SParticlePropertyBinding> PropertyBindings;

        const SParticleParameter* FindUserParameter(const FName& InName) const;

        // Seconds from activation until the last burst particle dies, or zero when an emitter streams forever.
        FUNCTION()
        float GetOneShotLength() const;

        // NAME_None when no binding exists.
        FName GetPropertyBinding(const FName& PropertyName) const;

        // NAME_None as ParameterName clears the binding.
        void SetPropertyBinding(const FName& PropertyName, const FName& ParameterName);

        void ClearPropertyBinding(const FName& PropertyName);
        bool HasPropertyBinding(const FName& PropertyName) const;

    };

    // Mirrors FGPUParticle in ParticleSimCommon.slang, which names the fields because the renderer never reads one.
    struct alignas(16) FGPUParticle
    {
        float Data[16];
    };
    static_assert(sizeof(FGPUParticle) == 64, "FGPUParticle must match ParticleSimCommon.slang");

    // Render-thread state per emitter, kept in FDefaultSceneRenderer::ParticleGPUStates so a destroyed component is never touched.
    struct FParticleGPUState
    {
        // The one allocation every buffer below is a region of, so an emitter costs one allocation and one clear to set up.
        RHI::FUniqueGPUAllocation Block = {};
        uint64          BlockSize = 0;
        RHI::FGPUAllocation ParticleBuffer = {};  // RW structured buffer of FGPUParticle
        uint64          ParticleBufferSize = 0;
        RHI::FGPUAllocation SpawnCounterBuffer = {};  // Single uint, cleared per frame
        // The counters this frame's simulation used, SpawnCounterBuffer or a slot of the renderer's shared counter buffer.
        RHI::GPUPtr     FrameSpawnCounter   = 0;
        // Declared per-particle attributes, parallel to ParticleBuffer and indexed by the same index.
        RHI::FGPUAllocation AttributeBuffer = {};
        uint64          AttributeBufferSize = 0;
        uint32          AllocatedAttributeFloats = 0;
        uint32          AllocatedMax        = 0;
        // Live slots back-to-front, null past PARTICLE_SORT_CAPACITY, which selects the unsorted draw.
        RHI::FGPUAllocation SortIndexBuffer = {};
        RHI::FGPUAllocation SortDrawArgsBuffer = {};
        // Power-of-two span ParticleSortCompact bitonic-sorts, zero when the emitter is too large.
        uint32          SortCount           = 0;
        // Cleared each frame; false means the sim was skipped and the draw args describe a past frame.
        bool            bSimulatedThisFrame = false;
        // The batched wave this frame's step ran in, or -1 when it ran on its own or not at all.
        int8            BatchWave           = -1;
        float           SpawnAccumulator    = 0.0f;
        float           DistanceAccumulator = 0.0f;
        float           TotalTime           = 0.0f;
        float           SystemAge           = 0.0f;
        uint32          FrameSeed           = 0u;
        bool            bBurstPending       = true;
        FVector3        PrevEmitterPosition = FVector3(0.0f);
        bool            bHasPrevPosition    = false;
        // Estimated time until all particles are dead, and at 0 with no spawn the simulate dispatch is skipped.
        float           AliveTimeRemaining  = 0.0f;

        // Events this emitter's particles raise for sub-emitters, one list per EParticleEventType.
        RHI::FGPUAllocation EventBuffer = {};
        uint64          EventBufferSize     = 0;
        // Past positions per particle for ribbons, RibbonSegments float4 each.
        RHI::FGPUAllocation RibbonHistoryBuffer = {};
        uint64          RibbonHistorySize   = 0;
        uint32          AllocatedRibbonSegments = 0;
        uint32          RibbonHead          = 0;
        float           RibbonTimer         = 0.0f;
        // Keys for emitters too large for the single-workgroup sort.
        RHI::FGPUAllocation SortKeyBuffer = {};
        uint64          SortKeyBufferSize   = 0;
        uint64          SortIndexBufferSize = 0;
        // Unspent time below one fixed step, and the offset the draw extrapolates particles by.
        float           FixedStepRemainder  = 0.0f;
        // Negative until the first explosive cycle fires, which is on the emitter's first step.
        float           CycleTime           = -1.0f;
        FMatrix4        PrevEmitterMatrix   = FMatrix4(1.0f);
        bool            bHasPrevMatrix      = false;
        bool            bPrewarmPending     = true;
        // Seconds a sub-emitter keeps simulating after its parent last ran, so late events still spawn.
        float           ParentAliveTime     = 0.0f;
        // The capacity last refused for exceeding the byte budget, so the error logs once.
        uint32          RejectedMax         = 0;

        // Two grids that simulation stages read one of and write the other, plus fixed point deposits from particles.
        RHI::FGPUAllocation GridBuffers[2] = {};
        RHI::FGPUAllocation GridDepositBuffer = {};
        uint64          GridBufferSize      = 0;
        uint32          AllocatedGridCells  = 0;
        uint32          AllocatedGridChannels = 0;
        // Which of GridBuffers holds the newest grid.
        uint32          GridCurrent         = 0;

        // Particles bucketed by cell after every step, a count per cell and NeighborsPerCell slots of indices.
        RHI::FGPUAllocation NeighborCounts = {};
        RHI::FGPUAllocation NeighborIndices = {};
        uint32          AllocatedNeighborCells = 0;
        uint32          AllocatedNeighborSlots = 0;
    };

    // Matches the ClampMax on CParticleEmitter::MaxParticles.
    inline constexpr int32 ParticleEmitterMaxCapacity = 1 << 20;

    // Matches the ClampMax on CParticleEmitter::GridWidth and GridHeight.
    inline constexpr int32 ParticleGridMaxResolution = 1024;

    // Matches the ClampMax on CParticleModule_SimulationStage::Iterations.
    inline constexpr int32 ParticleStageMaxIterations = 256;

    // Per-frame, per-emitter snapshot of simulation properties after binding resolution.
    struct RUNTIME_API FResolvedParticleParams
    {
        int32                   MaxParticles            = 1024;
        float                   SpawnRate               = 0.0f;
        int32                   BurstCount              = 0;
        // Copied rather than pointed at, since the render thread must not read the asset.
        static constexpr int32  MaxBursts               = 8;
        TArray<SParticleBurst, MaxBursts> Bursts        = {};
        int32                   NumBursts               = 0;
        float                   SpawnPerMeter           = 0.0f;
        float                   Duration                = 0.0f;
        bool                    bLooping                = true;

        EParticleEmitterShape   Shape                   = EParticleEmitterShape::Point;
        FVector3               ShapeSize               = FVector3(1.0f);
        float                   ShapeAngle              = 30.0f;

        EParticleVelocityMode   VelocityMode            = EParticleVelocityMode::Explicit;
        FVector3               VelocityMin             = FVector3(0.0f);
        FVector3               VelocityMax             = FVector3(0.0f);
        FVector2               SpeedRange              = FVector2(1.0f, 3.0f);
        FVector2               LifetimeRange           = FVector2(1.0f, 2.0f);

        FVector3               Gravity                 = FVector3(0.0f, -9.8f, 0.0f);
        float                   Drag                    = 0.0f;
        float                   InheritEmitterVelocity  = 0.0f;

        FVector4               StartColor              = FVector4(1.0f);
        FVector4               EndColor                = FVector4(1.0f);
        FVector2               StartSizeRange          = FVector2(0.2f, 0.3f);
        FVector2               EndSizeRange            = FVector2(0.0f);
        FVector2               RotationRange           = FVector2(0.0f);
        FVector2               RotationSpeedRange      = FVector2(0.0f);

        FVector3               NoiseStrength           = FVector3(0.0f);
        float                   NoiseScale              = 1.0f;
        float                   NoiseSpeed              = 1.0f;

        EParticleBlendMode      BlendMode               = EParticleBlendMode::Additive;
        EParticleFacingMode     FacingMode              = EParticleFacingMode::CameraFacing;
        float                   VelocityStretch         = 0.0f;
        int32                   SubUVColumns            = 1;
        int32                   SubUVRows               = 1;
        bool                    bWriteDepth             = false;
        float                   SoftFadeDistance        = 0.0f;
        float                   CameraFadeDistance      = 0.0f;
        bool                    bLit                    = false;

        bool                    bLocalSpace             = false;
        float                   PrewarmTime             = 0.0f;
        float                   Explosiveness           = 0.0f;
        float                   FixedFPS                = 0.0f;
        bool                    bInterpolate            = true;
        bool                    bUseFixedSeed           = false;
        int32                   Seed                    = 0;
        float                   VisibilityRadius        = 0.0f;
        float                   CullDistance            = 0.0f;

        EParticleRenderMode     RenderMode              = EParticleRenderMode::Sprite;
        bool                    bAlignMeshToVelocity    = false;
        int32                   RibbonSegments          = 12;
        float                   RibbonLength            = 0.4f;
        float                   RibbonTailWidth         = 0.0f;
        bool                    bCastShadows            = false;
        EParticleSortMode       SortMode                = EParticleSortMode::ByDistance;
        EParticleFlipbookMode   FlipbookMode            = EParticleFlipbookMode::OverLife;
        float                   FlipbookFPS             = 15.0f;
        bool                    bRandomStartFrame       = false;

        EParticleEventType      SpawnEvent              = EParticleEventType::Death;
        int32                   ParticlesPerEvent       = 1;
        float                   EventRate               = 10.0f;
        float                   InheritParentVelocity   = 0.0f;
        bool                    bSpawnAlongSurfaceNormal = false;
    };

    // Emitter values read through the system's bindings and the component's overrides, falling back to the authored value.
    RUNTIME_API FResolvedParticleParams ResolveParticleParams(const CParticleSystem& Asset, const CParticleEmitter& Emitter, const SParticleSystemComponent& Component);

    // Stamps the component's live parameters into bound slots, keeping the authored constant when a name resolves to nothing.
    RUNTIME_API void ApplyParticleParamBindings(const CParticleEmitter& Emitter, const SParticleSystemComponent& Component, TVector<FVector4>& InOutValues);
}
