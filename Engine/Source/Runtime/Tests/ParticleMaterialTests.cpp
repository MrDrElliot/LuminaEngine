#include "gtest/gtest.h"

#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Material/MaterialOverrideSlots.h"
#include "Assets/AssetTypes/ParticleSystem/ParticleSystem.h"
#include "Core/Object/ObjectCore.h"
#include "World/Entity/Components/ParticleSystemComponent.h"

// GetRenderMaterial is the gate between the sprite texture path and the Particle material path.

namespace Lumina
{
    namespace
    {
        CMaterial* MakeMaterial(EMaterialType Type)
        {
            CMaterial* Material = NewObjectUnowned<CMaterial>();
            Material->MaterialType = Type;
            Material->SetReadyForRender(true);
            Material->SetMaterialIndex(3);
            return Material;
        }

        CParticleEmitter* MakeEmitter()
        {
            return NewObjectUnowned<CParticleEmitter>();
        }
    }

    TEST(ParticleMaterial, NoMaterialLeavesTheEmitterOnTheTexturePath)
    {
        CParticleEmitter* Emitter = MakeEmitter();
        EXPECT_EQ(Emitter->GetRenderMaterial(), nullptr);
    }

    TEST(ParticleMaterial, ParticleDomainMaterialIsAccepted)
    {
        CParticleEmitter* Emitter = MakeEmitter();
        CMaterial* Material = MakeMaterial(EMaterialType::Particle);
        Emitter->Material = Material;

        EXPECT_EQ(Emitter->GetRenderMaterial(), Material);
    }

    // A surface material dropped on an emitter has no sprite stages, so it must not reach the draw.
    TEST(ParticleMaterial, OtherDomainsAreRejected)
    {
        const EMaterialType Rejected[] =
        {
            EMaterialType::None, EMaterialType::PBR, EMaterialType::PostProcess,
            EMaterialType::UI,   EMaterialType::Terrain, EMaterialType::Decal, EMaterialType::LightFunction,
        };

        for (EMaterialType Type : Rejected)
        {
            CParticleEmitter* Emitter = MakeEmitter();
            Emitter->Material = MakeMaterial(Type);
            EXPECT_EQ(Emitter->GetRenderMaterial(), nullptr) << "domain " << (int)Type;
        }
    }

    // A still-compiling material has no committed stages, so the emitter falls back for those frames.
    TEST(ParticleMaterial, NotReadyForRenderIsRejected)
    {
        CParticleEmitter* Emitter = MakeEmitter();
        CMaterial* Material = MakeMaterial(EMaterialType::Particle);
        Material->SetReadyForRender(false);
        Emitter->Material = Material;

        EXPECT_EQ(Emitter->GetRenderMaterial(), nullptr);
    }

    // Without a table slot the pixel stage would index another material's uniforms.
    TEST(ParticleMaterial, MissingMaterialSlotIsRejected)
    {
        CParticleEmitter* Emitter = MakeEmitter();
        CMaterial* Material = MakeMaterial(EMaterialType::Particle);
        Material->SetMaterialIndex(-1);
        Emitter->Material = Material;

        EXPECT_EQ(Emitter->GetRenderMaterial(), nullptr);
    }

    // The domain lives on the master, and an instance is how a particle effect gets per-use parameters.
    TEST(ParticleMaterial, InstanceOfAParticleMasterIsAccepted)
    {
        CMaterial* Master = MakeMaterial(EMaterialType::Particle);

        TStrongObjectPtr<CMaterialInstance> Instance = NewObject<CMaterialInstance>();
        Instance->Material = Master;
        Instance->SetReadyForRender(true);
        Instance->SetMaterialIndex(7);

        CParticleEmitter* Emitter = MakeEmitter();
        Emitter->Material = Instance;

        // The instance itself, since it owns the uniform slot the stages read.
        EXPECT_EQ(Emitter->GetRenderMaterial(), Instance.Get());
    }

    // One made while the game runs is never loaded, so nothing but its parent can make it drawable.
    TEST(MaterialInstance, IsReadyOnceItHasAReadyParent)
    {
        CMaterial* Master = MakeMaterial(EMaterialType::PBR);

        TStrongObjectPtr<CMaterialInstance> Instance = NewObject<CMaterialInstance>();
        EXPECT_FALSE(Instance->IsReadyForRender());

        Instance->SetParentMaterial(Master);
        EXPECT_TRUE(Instance->IsReadyForRender());

        Instance->SetParentMaterial(nullptr);
        EXPECT_FALSE(Instance->IsReadyForRender());
    }

    TEST(ParticleMaterial, InstanceOfASurfaceMasterIsRejected)
    {
        CMaterial* Master = MakeMaterial(EMaterialType::PBR);

        TStrongObjectPtr<CMaterialInstance> Instance = NewObject<CMaterialInstance>();
        Instance->Material = Master;
        Instance->SetReadyForRender(true);
        Instance->SetMaterialIndex(7);

        CParticleEmitter* Emitter = MakeEmitter();
        Emitter->Material = Instance;

        EXPECT_EQ(Emitter->GetRenderMaterial(), nullptr);
    }

    // Per-component texture and scalar writes need a material only this component owns.

    namespace
    {
        CParticleSystem* MakeSystemWithMaterial(CMaterialInterface* EmitterMaterial)
        {
            CParticleSystem* System = NewObjectUnowned<CParticleSystem>();
            System->AddEmitter()->Material = EmitterMaterial;
            return System;
        }
    }

    TEST(ParticleComponentMaterial, WithNoOverrideTheAssetMaterialIsUsed)
    {
        CMaterial* Authored = MakeMaterial(EMaterialType::Particle);

        SParticleSystemComponent Component;
        Component.ParticleSystem = MakeSystemWithMaterial(Authored);

        EXPECT_EQ(Component.GetMaterialForSlot(0), Authored);
    }

    TEST(ParticleComponentMaterial, AnOverrideBeatsTheAssetMaterial)
    {
        CMaterial* Authored = MakeMaterial(EMaterialType::Particle);
        CMaterial* Override = MakeMaterial(EMaterialType::Particle);

        SParticleSystemComponent Component;
        Component.ParticleSystem = MakeSystemWithMaterial(Authored);
        Component.SetMaterialForEmitter(Override, 0);

        EXPECT_EQ(Component.GetMaterialForSlot(0), Override);
        // The asset is shared by every component using it, so an override must not write through to it.
        EXPECT_EQ(Component.ParticleSystem->Emitters[0]->Material.Get(), Authored);
    }

    // Nothing sizes the array, so the setter has to grow it rather than index or append.
    TEST(ParticleComponentMaterial, SettingAnEmitterPastTheEndGrowsToCoverIt)
    {
        CMaterial* Override = MakeMaterial(EMaterialType::Particle);

        SParticleSystemComponent Component;
        Component.SetMaterialForEmitter(Override, 3);

        EXPECT_EQ(Component.MaterialOverrides.Num(), 4);
        EXPECT_EQ(Component.GetMaterialForSlot(3), Override);
        EXPECT_EQ(Component.GetMaterialForSlot(0), nullptr);
    }

    TEST(ParticleComponentMaterial, ClearingAnOverrideFallsBackToTheAsset)
    {
        CMaterial* Authored = MakeMaterial(EMaterialType::Particle);
        CMaterial* Override = MakeMaterial(EMaterialType::Particle);

        SParticleSystemComponent Component;
        Component.ParticleSystem = MakeSystemWithMaterial(Authored);
        Component.SetMaterialForEmitter(Override, 0);
        Component.SetMaterialForEmitter(nullptr, 0);

        EXPECT_EQ(Component.GetMaterialForSlot(0), Authored);
    }

    TEST(ParticleComponentMaterial, ParametersStayOnTheComponentAndLeaveTheMaterialAlone)
    {
        CMaterial* Authored = MakeMaterial(EMaterialType::Particle);

        SParticleSystemComponent Component;
        Component.ParticleSystem = MakeSystemWithMaterial(Authored);
        Component.SetMaterialScalar("Glow", 2.0f, 0);
        Component.SetMaterialScalar("Glow", 3.0f, 0);

        ASSERT_EQ(Component.MaterialParameters.Entries.Num(), 1);
        EXPECT_FLOAT_EQ(Component.MaterialParameters.Entries[0].Parameter.Scalar, 3.0f);
        EXPECT_EQ(Component.GetMaterialForSlot(0), Authored);
        EXPECT_TRUE(Component.MaterialOverrides.IsEmpty());
    }

    TEST(ParticleComponentMaterial, ClearingAParameterRemovesOnlyThatEmittersValue)
    {
        SParticleSystemComponent Component;
        Component.SetMaterialScalar("Glow", 1.0f, 0);
        Component.SetMaterialScalar("Glow", 1.0f, 1);

        EXPECT_TRUE(Component.ClearMaterialParameter("Glow", 0));
        ASSERT_EQ(Component.MaterialParameters.Entries.Num(), 1);
        EXPECT_EQ(Component.MaterialParameters.Entries[0].Slot, 1);
        EXPECT_FALSE(Component.ClearMaterialParameter("Glow", 0));
    }

    TEST(MaterialParameterOverrides, HashIsZeroOnlyWhenEmptyAndFollowsEveryValue)
    {
        SMaterialParameters Parameters;
        EXPECT_EQ(Parameters.Hash(), 0u);

        Parameters.SetVector("Tint", FVector4(1.0f, 0.0f, 0.0f, 1.0f), -1);
        const uint64 Red = Parameters.Hash();
        EXPECT_NE(Red, 0u);

        Parameters.SetVector("Tint", FVector4(0.0f, 1.0f, 0.0f, 1.0f), -1);
        EXPECT_NE(Parameters.Hash(), Red);

        Parameters.SetVector("Tint", FVector4(1.0f, 0.0f, 0.0f, 1.0f), -1);
        EXPECT_EQ(Parameters.Hash(), Red);
        EXPECT_EQ(Parameters.Entries.Num(), 1) << "setting the same name again edits its entry";

        Parameters.Entries[0].Slot = 2;
        EXPECT_NE(Parameters.Hash(), Red);
    }

    // A slot's own entry replaces the every-slot one, and a disabled own entry keeps the material's value on that slot alone.
    TEST(MaterialParameterOverrides, ASlotsOwnEntryReplacesTheEverySlotOne)
    {
        SMaterialParameters Parameters;
        Parameters.SetScalar("Glow", 5.0f, 1);
        Parameters.SetScalar("Glow", 1.0f, -1);
        Parameters.SetScalar("Glow", 9.0f, 2);
        Parameters.Find("Glow", 2)->Parameter.bEnabled = false;

        TVector<SMaterialParameterOverride> ForSlot1;
        Parameters.CollectForSlot(1, ForSlot1);
        ASSERT_EQ(ForSlot1.Num(), 1);
        EXPECT_FLOAT_EQ(ForSlot1[0].Scalar, 5.0f);

        TVector<SMaterialParameterOverride> ForSlot0;
        Parameters.CollectForSlot(0, ForSlot0);
        ASSERT_EQ(ForSlot0.Num(), 1);
        EXPECT_FLOAT_EQ(ForSlot0[0].Scalar, 1.0f);

        TVector<SMaterialParameterOverride> ForSlot2;
        Parameters.CollectForSlot(2, ForSlot2);
        ASSERT_EQ(ForSlot2.Num(), 1);
        EXPECT_FALSE(ForSlot2[0].bEnabled);
    }

    // The override stores no type, so the same entry writes whichever field the material declares the name with, including after a recompile changes it.
    TEST(MaterialParameterOverrides, TheMaterialDecidesWhichValueAnOverrideWrites)
    {
        SMaterialParameterOverride Override;
        Override.ParameterName = "Tint";
        Override.Scalar = 0.25f;
        Override.Vector = FVector4(1.0f, 0.5f, 0.0f, 1.0f);

        SMaterialParameter Param;
        Param.ParameterName = "Tint";
        Param.Index = 2;

        FMaterialUniforms Uniforms{};
        Param.Type = EMaterialParameterType::Vector;
        MaterialParameterOverrides::Apply(Param, Override, Uniforms);
        EXPECT_EQ(Uniforms.Vectors[2], Override.Vector);
        EXPECT_FLOAT_EQ(Uniforms.Scalars[2], 0.0f);

        Param.Type = EMaterialParameterType::Scalar;
        MaterialParameterOverrides::Apply(Param, Override, Uniforms);
        EXPECT_FLOAT_EQ(Uniforms.Scalars[2], 0.25f);
    }

    // Seeding takes the parent's current value of the parameter's own type, so ticking an override changes nothing on screen.
    TEST(MaterialParameterOverrides, SeedingStartsFromTheParentsValue)
    {
        FMaterialUniforms Defaults{};
        Defaults.Scalars[1] = 0.7f;
        Defaults.Vectors[3] = FVector4(0.1f, 0.2f, 0.3f, 1.0f);

        SMaterialParameter Rough;
        Rough.Type = EMaterialParameterType::Scalar;
        Rough.Index = 1;
        SMaterialParameter Tint;
        Tint.Type = EMaterialParameterType::Vector;
        Tint.Index = 3;

        SMaterialParameterOverride Override;
        Override.SeedFrom(Rough, Defaults, nullptr);
        Override.SeedFrom(Tint, Defaults, nullptr);
        EXPECT_FLOAT_EQ(Override.Scalar, 0.7f);
        EXPECT_EQ(Override.Vector, Defaults.Vectors[3]);
    }
}
