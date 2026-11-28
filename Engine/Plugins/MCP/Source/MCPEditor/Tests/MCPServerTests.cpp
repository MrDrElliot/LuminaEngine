#include <gtest/gtest.h>

#include "Agent/AgentToolRegistry.h"
#include "Containers/StringFormat.h"
#include "MCPTestToolset.h"
#include "MCPToolTestUtil.h"
#include "MCPToolsetTools.h"

using namespace Lumina;
using namespace Lumina::MCP;

namespace MCPServerTestsInternal
{
    constexpr const char* GOwner = "MCPServerTests";

    class MCPServerTest : public FRegisteredToolsTest
    {
    protected:

        MCPServerTest() : FRegisteredToolsTest(GOwner, &RegisterToolsets<CDiscoveryToolset, CMcpTestToolset>) {}

        FJsonValue ListedTools()
        {
            const FServer::FReply Reply = Server.HandleMessage(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})", "");
            FJsonValue Response;
            EXPECT_TRUE(FJsonValue::Parse(FStringView(Reply.Body), Response)) << *Reply.Body;
            return FJsonValue(Response["result"]["tools"]);
        }

        static const FJsonValue* FindNamed(const FJsonValue& Entries, FStringView Name, FStringView Key = "name")
        {
            for (const FJsonValue& Entry : Entries.AsArray())
            {
                if (Entry[Key].AsString() == Name)
                {
                    return &Entry;
                }
            }
            return nullptr;
        }

        FJsonValue EchoedValue(FStringView Value)
        {
            const FJsonValue Result = Call("mcptest.echo", FStringView(Format(R"({{"Value":{}}})", Value)));
            EXPECT_FALSE(Result["isError"].AsBool(true));
            return FJsonValue(Result["structuredContent"]["Current"]);
        }
    };
}

using namespace MCPServerTestsInternal;

TEST_F(MCPServerTest, ToolsListAdvertisesOnlyTopLevelToolsAndCallTool)
{

    const FJsonValue Tools = ListedTools();
    EXPECT_EQ(FindNamed(Tools, "mcptest.echo"), nullptr);

    const FJsonValue* CallTool = FindNamed(Tools, GCallToolName);
    ASSERT_NE(CallTool, nullptr);
    EXPECT_TRUE((*CallTool)["inputSchema"].IsObject());
    EXPECT_FALSE(CallTool->Contains("outputSchema"));

    const FJsonValue* Describe = FindNamed(Tools, "describe_toolset");
    ASSERT_NE(Describe, nullptr);
    EXPECT_TRUE((*Describe)["annotations"]["readOnlyHint"].AsBool());
    EXPECT_NE(FindNamed(Tools, "list_toolsets"), nullptr);
}

TEST_F(MCPServerTest, ListToolsetsGroupsToolsByTheirPrefix)
{
    const FJsonValue Result = ExpectSucceeded("list_toolsets", "{}");
    const FJsonValue* Test = FindNamed(Result["structuredContent"]["Toolsets"], "mcptest", "Name");
    ASSERT_NE(Test, nullptr) << *Result.ToString();
    EXPECT_EQ((*Test)["Tools"].ToString(), R"(["echo","fails","throws"])");
}

TEST_F(MCPServerTest, DescribeToolsetGivesTheArgumentSchemaOfEachTool)
{

    const FJsonValue Result = ExpectSucceeded("describe_toolset", R"({"Toolset":"mcptest","Tools":["echo"]})");
    const FJsonValue* Echo = FindNamed(Result["structuredContent"]["Tools"], "mcptest.echo", "Name");
    ASSERT_NE(Echo, nullptr) << *Result.ToString();
    EXPECT_EQ((*Echo)["Description"].AsString(), "Echoes Value.");
    EXPECT_TRUE((*Echo)["bReadOnly"].AsBool());
    EXPECT_TRUE((*Echo)["Arguments"]["properties"].Contains("Value"));

    ExpectRefused("describe_toolset", R"({"Toolset":"nosuchtoolset"})", "No tools match");
}

TEST_F(MCPServerTest, CallToolRunsAToolsetToolAndReturnsItsResult)
{

    const FJsonValue Result = ExpectSucceeded(GCallToolName, R"({"Tool":"mcptest.echo","Arguments":{"Value":{"Speed":2}}})");
    EXPECT_EQ(Result["structuredContent"]["Current"].AsString(), R"({"Speed":2})");
}

TEST_F(MCPServerTest, CallToolReportsProblemsAsToolErrors)
{

    ExpectRefused(GCallToolName, R"({"Tool":"mcptest.nosuchtool"})", "list_toolsets names them");
    ExpectRefused(GCallToolName, R"({"Tool":"mcptest.echo","Arguments":{"Bogus":1}})", "mcptest.echo:");
    ExpectRefused(GCallToolName, R"({"Tool":"mcptest.echo","Arguments":[1]})", "has to be a JSON object");
    ExpectRefused(GCallToolName, R"({"Tool":"call_tool"})", "cannot run itself");
}

TEST_F(MCPServerTest, AnUnknownToolIsMethodNotFound)
{
    EXPECT_EQ(CallRaw("mcptest.nosuchtool", "{}")["error"]["code"].AsInt32(), static_cast<int32>(JsonRpc::EErrorCode::MethodNotFound));
}

TEST_F(MCPServerTest, ArgumentsThatDoNotFitTheParamsAreInvalidParams)
{

    EXPECT_EQ(CallRaw("mcptest.echo", R"({"Bogus":1})")["error"]["code"].AsInt32(), static_cast<int32>(JsonRpc::EErrorCode::InvalidParams));
    EXPECT_EQ(CallRaw("mcptest.echo", R"({"Asset":5})")["error"]["code"].AsInt32(), static_cast<int32>(JsonRpc::EErrorCode::InvalidParams));
}

TEST_F(MCPServerTest, AThrowingToolReportsAnErrorWithoutStructuredContent)
{
    const FJsonValue Result = Call("mcptest.throws", "{}");
    EXPECT_TRUE(Result["isError"].AsBool());
    EXPECT_NE(Result["content"][0]["text"].AsString().Find("The tool failed: kaboom"), Constants::kIndexNone);
    EXPECT_FALSE(Result.Contains("structuredContent"));
}

TEST_F(MCPServerTest, ASuccessfulToolWithAResultTypeReturnsStructuredContent)
{

    const FJsonValue Result = Call("mcptest.echo", R"({"Value":"7"})");
    EXPECT_FALSE(Result["isError"].AsBool(true));
    EXPECT_EQ(Result["structuredContent"]["Current"].AsString(), "7");
    // Text-only clients get the same JSON, since a client reading structuredContent drops this text.
    EXPECT_EQ(Result["content"][0]["text"].AsString(), Result["structuredContent"].ToString());
}

TEST_F(MCPServerTest, RawJsonArgumentsAreEncodedAsJsonText)
{

    EXPECT_EQ(EchoedValue(R"({"Speed":2})").AsString(), R"({"Speed":2})");
    EXPECT_EQ(EchoedValue(R"("[1,2]")").AsString(), "[1,2]");
    EXPECT_EQ(EchoedValue(R"("hello")").AsString(), R"("hello")");
}
