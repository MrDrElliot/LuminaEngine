#include <gtest/gtest.h>

#include "Assets/AssetTypes/Material/Material.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "UI/Properties/Customizations/MaterialParametersCustomization.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/ParticleSystemComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"

using namespace Lumina;

// The details panel reads a component's materials through these two functions, so every component holding material parameters needs both.
TEST(MaterialParametersCustomization, EveryParameterOwnerExposesItsMaterialSlots)
{
    for (const CStruct* Owner : { (const CStruct*)SStaticMeshComponent::StaticStruct(), (const CStruct*)SSkeletalMeshComponent::StaticStruct(),
                                  (const CStruct*)SDynamicMeshComponent::StaticStruct(), (const CStruct*)SParticleSystemComponent::StaticStruct() })
    {
        RegisterPendingTypes();
        EXPECT_NE(Owner->FindFunction("GetNumMaterialSlots"), nullptr) << *Owner->GetName();
        EXPECT_NE(Owner->FindFunction("GetMaterialForSlot"), nullptr) << *Owner->GetName();
    }
}

// The slots come back in order with the material each one draws, which is what the per-slot tables are built from.
TEST(MaterialParametersCustomization, ReadsEachSlotsMaterialFromTheComponent)
{
    SStaticMeshComponent::StaticStruct();
    RegisterPendingTypes();

    CMaterial* Paint = NewObjectUnowned<CMaterial>(nullptr, FName("SlotPaint"), FGuid::New(), OF_Transient);
    CMaterial* Glass = NewObjectUnowned<CMaterial>(nullptr, FName("SlotGlass"), FGuid::New(), OF_Transient);

    SStaticMeshComponent Mesh;
    Mesh.SetMaterialAtSlot(Paint, 0);
    Mesh.SetMaterialAtSlot(Glass, 1);

    FProperty* Property = SStaticMeshComponent::StaticStruct()->GetProperty(FName("MaterialParameters"));
    ASSERT_NE(Property, nullptr);
    FPropertyHandle Handle(&Mesh, Property);
    EXPECT_TRUE(FMaterialParametersCustomization::GatherSlotMaterials(Handle).IsEmpty()) << "the declaring base has no slots of its own to read";

    Handle.ContainerStruct = SStaticMeshComponent::StaticStruct();

    const TVector<CMaterialInterface*> Slots = FMaterialParametersCustomization::GatherSlotMaterials(Handle);
    ASSERT_EQ(Slots.Num(), 2);
    EXPECT_EQ(Slots[0], Paint);
    EXPECT_EQ(Slots[1], Glass);
}
