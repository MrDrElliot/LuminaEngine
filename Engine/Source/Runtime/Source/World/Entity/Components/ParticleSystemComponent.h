#pragma once

#include "Assets/AssetTypes/Material/MaterialParameterOverride.h"
#include "Assets/AssetTypes/ParticleSystem/ParticleSystem.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Renderer/RenderLayers.h"
#include "Renderer/RenderResource.h"
#include "ParticleSystemComponent.generated.h"

namespace Lumina
{
    class CMaterialInterface;

    // One EmitParticle call waiting for the next render extract, already in the GPU event layout.
    struct FParticleScriptEmit
    {
        int32    EmitterIndex = 0;
        FVector4 PositionSize = FVector4(0.0f);
        FVector4 VelocityFlags = FVector4(0.0f);
        FVector4 Color = FVector4(1.0f);
    };

    // Values a script handed the emitters under one name, read in shaders through ArrayAt.
    struct FParticleArrayInput
    {
        FName             Name;
        TVector<FVector4> Values;
    };

    REFLECT(Component, Category = "Effects")
    struct RUNTIME_API SParticleSystemComponent
    {
        GENERATED_BODY()

        SParticleSystemComponent() = default;
        
        
        ~SParticleSystemComponent() = default;
        SParticleSystemComponent(const SParticleSystemComponent& Other)
            : ParticleSystem(Other.ParticleSystem)
            , EmitterOffset(Other.EmitterOffset)
            , SpawnRateMultiplier(Other.SpawnRateMultiplier)
            , TimeScale(Other.TimeScale)
            , bEmit(Other.bEmit)
            , bBurstOnSpawn(Other.bBurstOnSpawn)
            , ParameterOverrides(Other.ParameterOverrides)
            , MaterialOverrides(Other.MaterialOverrides)
            , MaterialParameters(Other.MaterialParameters)
            , RenderLayers(Other.RenderLayers)
        {
        }

        SParticleSystemComponent& operator=(const SParticleSystemComponent& Other)
        {
            if (this != &Other)
            {
                ParticleSystem      = Other.ParticleSystem;
                EmitterOffset       = Other.EmitterOffset;
                SpawnRateMultiplier = Other.SpawnRateMultiplier;
                TimeScale           = Other.TimeScale;
                bEmit               = Other.bEmit;
                bBurstOnSpawn       = Other.bBurstOnSpawn;
                ParameterOverrides  = Other.ParameterOverrides;
                MaterialOverrides   = Other.MaterialOverrides;
                MaterialParameters  = Other.MaterialParameters;
                RenderLayers        = Other.RenderLayers;
                // Transient activation intents never carry across a copy, and the render scene allocates fresh state.
                bForceBurst         = false;
                bForceReset         = false;
            }
            return *this;
        }

        SParticleSystemComponent(SParticleSystemComponent&&) noexcept            = default;
        SParticleSystemComponent& operator=(SParticleSystemComponent&&) noexcept = default;

        /** The particle system asset that drives this emitter. */
        PROPERTY(Editable, Required, Sync, Category = "Particle System")
        TStrongObjectPtr<CParticleSystem> ParticleSystem;

        /** Local-space offset applied to the emitter origin relative to the entity transform. */
        PROPERTY(Editable, Category = "Particle System")
        FVector3 EmitterOffset = FVector3(0.0f);

        /** Scales the asset's continuous spawn rate. 0 disables spawning, 1 uses the asset value. */
        PROPERTY(Editable, Category = "Particle System", ClampMin = 0.0f)
        float SpawnRateMultiplier = 1.0f;

        /** Scales the asset's simulation time step. Useful for slow-motion effects. */
        PROPERTY(Editable, Category = "Particle System", ClampMin = 0.0f)
        float TimeScale = 1.0f;

        /** Whether the emitter is currently spawning new particles. Existing particles keep simulating. */
        PROPERTY(Editable, Sync, Category = "Particle System")
        bool bEmit = true;

        /** Auto-trigger the asset's BurstCount the first frame the component is active. */
        PROPERTY(Editable, Category = "Particle System")
        bool bBurstOnSpawn = true;

        // Per-instance overrides for asset parameters, where only diverging entries live here.
        PROPERTY(Hidden)
        TVector<SParticleParameter> ParameterOverrides;

        /** Per-emitter sprite material overrides applied on top of the asset's, indexed by emitter. */
        PROPERTY(Editable, Category = "Particle System")
        TVector<TStrongObjectPtr<CMaterialInterface>> MaterialOverrides;

        // Material parameter values per emitter, where a Slot of -1 applies to every emitter.
        PROPERTY(Editable, Category = "Particle System")
        SMaterialParameters MaterialParameters;

        // Drawn by any camera whose CullMask shares one of these layers. A hidden system keeps simulating.
        PROPERTY(Editable, Category = "Rendering")
        SRenderLayerMask RenderLayers;

        // This component's material for an emitter, falling back to the one the asset authored. Each emitter is one material slot.
        FUNCTION()
        CMaterialInterface* GetMaterialForSlot(uint32 Slot) const;

        FUNCTION()
        uint32 GetNumMaterialSlots() const;


        /** Diverges one emitter from the asset for this component alone. Null clears the override. */
        FUNCTION()
        void SetMaterialForEmitter(CMaterialInterface* Material, int32 EmitterIndex);

        // Emitter -1 sets it on every emitter whose material has the parameter.
        FUNCTION()
        void SetMaterialScalar(FName Name, float Value, int32 Emitter = -1) { MaterialParameters.SetScalar(Name, Value, Emitter); }

        FUNCTION()
        void SetMaterialVector(FName Name, FVector4 Value, int32 Emitter = -1) { MaterialParameters.SetVector(Name, Value, Emitter); }

        FUNCTION()
        void SetMaterialTexture(FName Name, CTexture* Texture, int32 Emitter = -1) { MaterialParameters.SetTexture(Name, Texture, Emitter); }

        // Back to the material's own value. False when nothing was overridden.
        FUNCTION()
        bool ClearMaterialParameter(FName Name, int32 Emitter = -1) { return MaterialParameters.Remove(Name, Emitter); }

        // Game-thread activation intents consumed by Extract, where bForceBurst re-arms the burst and bForceReset also clears live particles. Transient.
        bool bForceBurst = false;
        bool bForceReset = false;

        // Turn the emitter on. bReset clears live particles on the next tick and re-fires the burst.
        FUNCTION()
        void Activate(bool bReset = false)
        {
            bEmit       = true;
            bForceBurst = true;
            if (bReset)
            {
                bForceReset = true;
            }
        }

        // Stop emitting; existing particles keep simulating until they expire, so trails fade instead of popping.
        FUNCTION()
        void Deactivate() { bEmit = false; }

        /** True while the emitter is spawning new particles. */
        FUNCTION()
        bool IsActive() const { return bEmit; }

        // Spawns one particle in EmitterIndex on the next frame, taking the fields Flags names (EParticleEmitFlags) from here and the rest from the spawn stack.
        FUNCTION()
        void EmitParticle(int32 EmitterIndex, FVector3 Position, FVector3 Velocity, FVector4 Color, float Size, int32 Flags = 15);

        // Calls queued since the last extract. A world nothing renders caps this instead of growing it.
        TVector<FParticleScriptEmit> PendingEmits;

        // Hits the renderer read back for emitters that report collisions, replaced at every extract.
        TVector<SParticleCollision> Collisions;

        // A grid channel at WorldPosition from the emitter's last copy off the GPU, a few frames old, and zero until one arrives.
        FUNCTION()
        float SampleGrid(int32 EmitterIndex, FName Channel, FVector3 WorldPosition) const;

        // The newest grid of each emitter with Read Back Grid, kept until a newer copy replaces it.
        TVector<FParticleGridSnapshot> GridSnapshots;

        // Hands every emitter that declares an array of this name these values, from the next frame on, until it is set again.
        FUNCTION()
        void SetArray(FName Name, const TVector<FVector4>& Values);

        FUNCTION()
        void ClearArray(FName Name);

        TVector<FParticleArrayInput> ArrayInputs;

        //~ Begin User Parameters
        /** True if this component or its asset declares a parameter with the given name. */
        FUNCTION()
        bool HasParameter(FName Name) const
        {
            return FindParameter(Name) != nullptr;
        }

        FUNCTION() 
        float GetFloat(const FName& Name, float Default = 0.0f) const;
        
        FUNCTION() 
        int32 GetInt(const FName& Name, int32 Default = 0) const;
        
        FUNCTION() 
        bool GetBool(const FName& Name, bool Default = false) const;
        
        FUNCTION() 
        FVector2 GetVec2(const FName& Name) const;
        
        FUNCTION() 
        FVector3 GetVec3(const FName& Name) const;
        
        FUNCTION()
        FVector4 GetVec4(const FName& Name) const;
        
        FUNCTION()
        FVector4 GetColor(const FName& Name) const;

        FUNCTION() 
        void SetFloat(const FName& Name, float Value);
        
        FUNCTION() 
        void SetInt(const FName& Name, int32 Value);
        
        FUNCTION()
        void SetBool(const FName& Name, bool Value);
        
        FUNCTION() 
        void SetVec2(const FName& Name, FVector2 Value);
        
        FUNCTION() 
        void SetVec3(const FName& Name, FVector3 Value);
        
        FUNCTION() 
        void SetVec4(const FName& Name, FVector4 Value);
        
        FUNCTION() 
        void SetColor(const FName& Name, FVector4 Value);

        /** Drop the override for this parameter, reverting to the asset default. */
        FUNCTION()
        void ResetParameter(const FName& Name);

        /** Resolve a parameter by name, preferring component overrides over the asset's default. Public
         *  because the per-frame module-slot resolve reads through it from outside the component. */
        const SParticleParameter* FindParameter(const FName& Name) const;

    private:

        // Get-or-create the override entry for (Name, type), nullptr if the asset declares a different type.
        SParticleParameter* GetOrCreateOverride(FName Name, EParticleParameterType ExpectedType);
        //~ End User Parameters
    };
}
