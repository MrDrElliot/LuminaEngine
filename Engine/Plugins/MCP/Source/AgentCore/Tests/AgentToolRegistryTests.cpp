#include <gtest/gtest.h>

#include "Agent/AgentToolCall.h"
#include "Agent/AgentToolRegistry.h"
#include "AgentTestToolset.h"

using namespace Lumina;
using namespace Lumina::Agent;

namespace AgentToolRegistryTestsInternal
{
    constexpr const char* GOwner = "AgentToolRegistryTests";

    // Every test shares the one registry, so each registers and cleans up its own toolsets.
    class AgentToolRegistryTest : public testing::Test
    {
    protected:

        void SetUp() override
        {
            RegisterPendingTypes();
            Registered = FToolRegistry::Get().RegisterToolset(GOwner, CAgentTestToolset::StaticClass());
        }

        void TearDown() override { FToolRegistry::Get().UnregisterOwner(GOwner); }

        static FTool Find(FStringView Name)
        {
            FTool Tool;
            EXPECT_TRUE(FToolRegistry::Get().TryGetTool(Name, Tool)) << *FString(Name);
            return Tool;
        }

        static FToolCallResult Run(FStringView Name, const char* Arguments)
        {
            FJsonValue Parsed;
            EXPECT_TRUE(FJsonValue::Parse(Arguments, Parsed));
            return CallTool(Find(Name), Move(Parsed));
        }

        int32 Registered = 0;
    };
}

using namespace AgentToolRegistryTestsInternal;

TEST_F(AgentToolRegistryTest, EveryStaticFunctionReturningItsFailureBecomesASnakeCaseTool)
{
    EXPECT_EQ(Registered, 4);
    EXPECT_TRUE(FToolRegistry::Get().Contains("agenttest.double_count"));
    EXPECT_TRUE(FToolRegistry::Get().Contains("agenttest.repeat"));
    EXPECT_FALSE(FToolRegistry::Get().Contains("agenttest.returns_nothing"));
    EXPECT_FALSE(FToolRegistry::Get().Contains("agenttest.not_static"));
}

TEST_F(AgentToolRegistryTest, SpecifiersAndCommentsDescribeTheTool)
{
    const FTool Repeat = Find("agenttest.repeat");
    EXPECT_EQ(Repeat.Description, "Repeats Text Times times.");
    EXPECT_EQ(Repeat.Effect, EToolEffect::ReadOnly);
    EXPECT_EQ(Repeat.Thread, EToolThread::Any);

    const FTool Fail = Find("agenttest.fail");
    EXPECT_EQ(Fail.Effect, EToolEffect::Mutating);
    EXPECT_EQ(Fail.Thread, EToolThread::Any);

    EXPECT_EQ(Find("agenttest.double_count").Thread, EToolThread::GameThread);
    EXPECT_EQ(FToolRegistry::Get().GetToolsetDescription("agenttest"), "Tools the registry tests call.");
}

TEST_F(AgentToolRegistryTest, ALoneStructSideIsFlattenedAndPlainParametersStayApart)
{
    const FTool DoubleCount = Find("agenttest.double_count");
    EXPECT_EQ(DoubleCount.ParamsType, SAgentTestParams::StaticStruct());
    EXPECT_EQ(DoubleCount.ResultType, SAgentTestResult::StaticStruct());

    const FTool Repeat = Find("agenttest.repeat");
    EXPECT_EQ(Repeat.ParamsType, nullptr);
    EXPECT_EQ(Repeat.ResultType, nullptr);

    const FJsonValue Schema = GenerateArgumentsSchema(Repeat).Schema;
    EXPECT_TRUE(Schema["properties"].Contains("Text"));
    EXPECT_FALSE(Schema["properties"].Contains("Repeated")) << "an out parameter is not an argument";
    EXPECT_EQ(Schema["properties"]["Times"]["default"].AsInt32(), 2);
}

TEST_F(AgentToolRegistryTest, AFlattenedToolReadsItsFieldsAndWritesItsResult)
{
    const FToolCallResult Call = Run("agenttest.double_count", R"({"Count":21,"Payload":{"A":1}})");
    ASSERT_FALSE(Call.Failed()) << *Call.Failure;
    EXPECT_EQ(Call.Structured["Doubled"].AsInt32(), 42);
    EXPECT_EQ(Call.Structured["Payload"].AsString(), R"({"A":1})");

    EXPECT_EQ(Run("agenttest.double_count", "{}").Structured["Doubled"].AsInt32(), 6) << "a struct field keeps its default";
}

TEST_F(AgentToolRegistryTest, PlainParametersTakeArgumentsAndDefaultsAndAnswerWithTheirOutputs)
{
    const FToolCallResult Defaulted = Run("agenttest.repeat", R"({"Text":"ab"})");
    ASSERT_FALSE(Defaulted.Failed()) << *Defaulted.Failure;
    EXPECT_EQ(Defaulted.Structured["Repeated"].AsString(), "abab");
    EXPECT_EQ(Defaulted.Structured["Length"].AsInt32(), 4);

    EXPECT_EQ(Run("agenttest.repeat", R"({"Text":"ab","Times":3})").Structured["Repeated"].AsString(), "ababab");
}

TEST_F(AgentToolRegistryTest, ARefusedArgumentNeverReachesTheTool)
{
    const FToolCallResult Call = Run("agenttest.repeat", R"({"Repeated":"x"})");
    EXPECT_NE(Call.ArgumentError.Find("agenttest.repeat: 'Repeated' is not an argument"), Constants::kIndexNone) << *Call.ArgumentError;
    EXPECT_TRUE(Call.Structured.IsNull());
}

TEST_F(AgentToolRegistryTest, AFailingOrThrowingToolReportsItselfWithoutAResult)
{
    const FToolCallResult Failed = Run("agenttest.fail", R"({"Reason":"no"})");
    EXPECT_EQ(Failed.Failure, "no");
    EXPECT_TRUE(Failed.Structured.IsNull());

    const FToolCallResult Threw = Run("agenttest.throw", "{}");
    EXPECT_EQ(Threw.Failure, "The tool failed: kaboom");
}

TEST_F(AgentToolRegistryTest, RegisteringAgainAddsNothingAndAllToolsetsSkipsKnownOnes)
{
    EXPECT_EQ(FToolRegistry::Get().RegisterToolset(GOwner, CAgentTestToolset::StaticClass()), 0);

    const int32 Before = FToolRegistry::Get().GetToolCount();
    FToolRegistry::Get().RegisterAllToolsets(GOwner);
    EXPECT_EQ(FToolRegistry::Get().GetToolCount(), Before + 1) << "only the top-level toolset was new";
    EXPECT_EQ(FToolRegistry::Get().RegisterAllToolsets(GOwner), 0);
}

TEST_F(AgentToolRegistryTest, ATopLevelToolsetNamesItsToolsWithoutAPrefix)
{
    ASSERT_EQ(FToolRegistry::Get().RegisterToolset(GOwner, CAgentTopLevelTestToolset::StaticClass()), 1);
    EXPECT_TRUE(Run("ping", "{}").Structured["bPong"].AsBool());
}

TEST_F(AgentToolRegistryTest, UnregisteringAnOwnerDropsItsToolsAndToolsets)
{
    EXPECT_EQ(FToolRegistry::Get().UnregisterOwner(GOwner), 4);
    EXPECT_FALSE(FToolRegistry::Get().Contains("agenttest.repeat"));
    EXPECT_TRUE(FToolRegistry::Get().GetToolsetDescription("agenttest").IsEmpty());

    FTool Missing;
    EXPECT_FALSE(FToolRegistry::Get().TryGetTool("agenttest.repeat", Missing));
}
