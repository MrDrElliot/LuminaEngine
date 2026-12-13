#include <gtest/gtest.h>

#include "AI/StateTree/StateTreeTestTypes.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/FunctionNamespace.h"

using namespace Lumina;

namespace
{
    const FFunctionNamespace* TestNamespace()
    {
        RegisterPendingTypes();
        return Reflection::FindFunctionNamespace(FName("Lumina::StateTreeTest"));
    }
}

TEST(FunctionNamespace, ANamespaceIsFoundByItsQualifiedName)
{
    const FFunctionNamespace* Namespace = TestNamespace();
    ASSERT_NE(Namespace, nullptr);
    EXPECT_EQ(Namespace->GetName(), FName("Lumina::StateTreeTest"));

    bool bListed = false;
    for (const FFunctionNamespace* Listed : Reflection::GetFunctionNamespaces())
    {
        bListed |= Listed == Namespace;
    }
    EXPECT_TRUE(bListed);
}

TEST(FunctionNamespace, AFunctionKnowsItsNamespaceAndHasNoOwnerStruct)
{
    const FFunctionNamespace* Namespace = TestNamespace();
    ASSERT_NE(Namespace, nullptr);

    const FFunction* AddInts = Namespace->FindFunction(FName("AddInts"));
    ASSERT_NE(AddInts, nullptr);
    EXPECT_TRUE(AddInts->IsNamespaced());
    EXPECT_TRUE(AddInts->IsStatic());
    EXPECT_EQ(AddInts->GetOwnerNamespace(), Namespace);
    EXPECT_EQ(AddInts->GetOwnerStruct(), nullptr);
    EXPECT_TRUE(AddInts->HasReturn());
    EXPECT_EQ(AddInts->GetParams().Num(), 3) << "two arguments and the return slot";
}

TEST(FunctionNamespace, QualifiedLookupMatchesNamespaceLookup)
{
    const FFunctionNamespace* Namespace = TestNamespace();
    ASSERT_NE(Namespace, nullptr);

    EXPECT_EQ(Reflection::FindFunction("Lumina::StateTreeTest::AddInts"), Namespace->FindFunction(FName("AddInts")));
    EXPECT_EQ(Reflection::FindFunction("Lumina::StateTreeTest::NoSuchFunction"), nullptr);
    EXPECT_EQ(Reflection::FindFunction("Lumina::NoSuchNamespace::AddInts"), nullptr);
    EXPECT_EQ(Reflection::FindFunction("AddInts"), nullptr);
}

TEST(FunctionNamespace, CallingThroughAFrameReachesTheFreeFunction)
{
    RegisterPendingTypes();
    const FFunction* AddInts = Reflection::FindFunction("Lumina::StateTreeTest::AddInts");
    ASSERT_NE(AddInts, nullptr);

    FFunctionFrame Frame(*AddInts);
    Frame.At<int32>(0) = 17;
    Frame.At<int32>(1) = 25;
    Frame.Invoke(nullptr);

    EXPECT_EQ(Frame.Return<int32>(), StateTreeTest::AddInts(17, 25));
}

TEST(FunctionNamespace, AVoidFunctionHasNoReturn)
{
    RegisterPendingTypes();
    const FFunction* ReturnsNothing = Reflection::FindFunction("Lumina::StateTreeTest::ReturnsNothing");
    ASSERT_NE(ReturnsNothing, nullptr);
    EXPECT_FALSE(ReturnsNothing->HasReturn());
    EXPECT_EQ(ReturnsNothing->GetParams().Num(), 0) << "no arguments and no return slot";
}

TEST(FunctionNamespace, OnlyFunctionsMarkedForReflectionAreListed)
{
    RegisterPendingTypes();
    const FFunctionNamespace* Input = Reflection::FindFunctionNamespace(FName("Lumina::Input"));
    ASSERT_NE(Input, nullptr);
    EXPECT_NE(Input->FindFunction(FName("FindActionIndex")), nullptr);
    EXPECT_NE(Input->FindFunction(FName("ResetBindings")), nullptr);
    EXPECT_EQ(Input->FindFunction(FName("GetActionState")), nullptr);
}
