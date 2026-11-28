#include <gtest/gtest.h>

#include "Core/Console/ConsoleVariable.h"
#include "Paths/Paths.h"
#include "Scripting/DotNet/DotNetHost.h"

using namespace Lumina;

class FManagedConsoleTest : public ::testing::Test
{
public:

    static void SetUpTestSuite()
    {
        Paths::InitializePaths();
        DotNet::Initialize();
    }

    static void TearDownTestSuite()
    {
        if (DotNet::IsInitialized())
        {
            DotNet::Shutdown();
        }
    }

    void SetUp() override
    {
        if (!DotNet::IsInitialized())
        {
            GTEST_SKIP() << "the managed host did not start in this process";
        }
    }
};

TEST_F(FManagedConsoleTest, ScriptVariablesReachTheRegistryAndBack)
{
    using FScriptFn = int32(*)();
    using FReadFn   = float(*)();
    const FScriptFn Script = (FScriptFn)DotNet::ResolveManagedExport("Test_ConsoleVarScript");
    const FReadFn ReadSpeed = (FReadFn)DotNet::ResolveManagedExport("Test_ConsoleVarReadSpeed");
    ASSERT_NE(Script, nullptr);
    ASSERT_NE(ReadSpeed, nullptr);

    ASSERT_EQ(Script(), 0);

    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    EXPECT_EQ(Registry.GetAs<float>("Test.Script.Speed"), 4.0f);
    EXPECT_EQ(Registry.GetAs<FString>("Test.Script.Label"), FString("from C#"));
    EXPECT_EQ(Registry.GetAs<int32>("Test.Script.Count"), 3);
    EXPECT_TRUE(Registry.GetAs<bool>("Test.Script.Flag"));

    ASSERT_TRUE(Registry.SetValueFromString("Test.Script.Speed", "6.5"));
    EXPECT_EQ(ReadSpeed(), 6.5f);
}
