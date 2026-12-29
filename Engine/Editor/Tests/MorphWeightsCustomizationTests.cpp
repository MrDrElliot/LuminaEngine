#include <gtest/gtest.h>

#include "Core/Object/Class.h"
#include "MorphTestMesh.h"
#include "UI/Properties/Customizations/MorphWeightsCustomization.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"

using namespace Lumina;

TEST(MorphWeightsCustomization, ReadsTheShapesOfTheOwnersMesh)
{
    SSkeletalMeshComponent::StaticStruct();
    RegisterPendingTypes();

    SSkeletalMeshComponent Component;
    Component.SkeletalMesh = TestUtil::MakeSheetAsset();
    FProperty* Property = SSkeletalMeshComponent::StaticStruct()->GetProperty(FName("MorphWeights"));
    ASSERT_NE(Property, nullptr);

    FPropertyHandle Handle(&Component, Property);
    Handle.ContainerStruct = SSkeletalMeshComponent::StaticStruct();
    const TVector<FName> Names = FMorphWeightsCustomization::GatherTargetNames(Handle);
    ASSERT_EQ(Names.Num(), 2);
    EXPECT_EQ(Names[0], FName("Raise"));
    EXPECT_EQ(Names[1], FName("Lean"));

    Component.SkeletalMesh = nullptr;
    EXPECT_TRUE(FMorphWeightsCustomization::GatherTargetNames(Handle).IsEmpty());
}
