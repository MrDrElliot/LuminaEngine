#include "MCPEngineToolset.h"
#include "MCPToolTestUtil.h"
#include "Agent/AgentToolCall.h"
#include "Agent/AgentToolMarshal.h"
#include "Containers/Algorithm.h"
#include "Core/Reflection/Type/Function.h"
#include "ScopedTempMountTestUtil.h"

#include "Config/Config.h"
#include "Config/EngineSettings.h"
#include "Core/Object/ObjectCore.h"
#include "FileSystem/FileSystem.h"

using namespace Lumina;
using namespace Lumina::MCP;

namespace MCPEngineToolsetTestsInternal
{
    class MCPEngineToolsetTest : public FRegisteredToolsTest
    {
    protected:

        MCPEngineToolsetTest() : FRegisteredToolsTest("MCPEngineToolsetTests", &RegisterToolsets<CEngineToolset>) {}

        void SetUp() override
        {
            RegisterPendingTypes();
            FRegisteredToolsTest::SetUp();

            PreviousConfig = Global::GConfig;
            Global::GConfig = &Config;
            Config.DiscoverAndLoadSettings();
        }

        void TearDown() override
        {
            Global::GConfig = PreviousConfig;
            FRegisteredToolsTest::TearDown();
        }

        FJsonValue SetTickRate(int32 Value)
        {
            return ExpectSucceeded("engine.settings", FStringView(Format(
                R"({{"Action":"Set","Class":"ProjectSettings","Path":"HeadlessTickRate","Value":"{}"}})", Value)))["structuredContent"];
        }

        int32 SavedTickRate()
        {
            FString Text;
            FJsonValue Saved;
            EXPECT_TRUE(VFS::ReadFile(Text, FString("/Config/GameSettings.json")));
            EXPECT_TRUE(FJsonValue::Parse(Text.View(), Saved)) << *Text;
            return Saved["ProjectSettings"]["HeadlessTickRate"].AsInt32(-1);
        }

        static CProjectSettings* ProjectSettings() { return CProjectSettings::StaticClass()->GetDefaultObject<CProjectSettings>(); }

        FConfig Config;
        FConfig* PreviousConfig = nullptr;
        TestUtil::FScopedTempMount Mount{ "/Config", "LuminaMCPEngineToolsetTests" };
    };
}

using namespace MCPEngineToolsetTestsInternal;

TEST_F(MCPEngineToolsetTest, StaticFunctionsBecomeSnakeCaseToolsWithTheirSpecifiers)
{
    Agent::FTool GpuProfile;
    ASSERT_TRUE(Agent::FToolRegistry::Get().TryGetTool("engine.gpu_profile", GpuProfile));
    EXPECT_EQ(GpuProfile.Effect, Agent::EToolEffect::ReadOnly);
    EXPECT_NE(GpuProfile.Description.Find("costliest GPU passes"), Constants::kIndexNone);

    Agent::FTool Settings;
    ASSERT_TRUE(Agent::FToolRegistry::Get().TryGetTool("engine.settings", Settings));
    EXPECT_EQ(Settings.Effect, Agent::EToolEffect::Mutating);

    EXPECT_FALSE(Agent::FToolRegistry::Get().GetToolsetDescription("engine").IsEmpty());
}

TEST_F(MCPEngineToolsetTest, ALoneStructArgumentIsFlattenedAndPlainParametersAreArguments)
{
    Agent::FTool Stats;
    ASSERT_TRUE(Agent::FToolRegistry::Get().TryGetTool("engine.stats", Stats));
    EXPECT_TRUE(Agent::GenerateArgumentsSchema(Stats).Schema["properties"].Contains("Worst"));

    Agent::FTool Status;
    ASSERT_TRUE(Agent::FToolRegistry::Get().TryGetTool("engine.status", Status));
    const FJsonValue Schema = Agent::GenerateArgumentsSchema(Status).Schema;
    EXPECT_TRUE(Schema["properties"].IsEmpty()) << *Schema.ToString();

    const FJsonValue Refused = CallRaw("engine.status", R"({"ProjectName":"x"})");
    EXPECT_NE(FString(Refused["error"]["message"].AsString()).Find("'ProjectName' is not an argument"), Constants::kIndexNone) << *Refused.ToString();
}

TEST_F(MCPEngineToolsetTest, ACppDefaultArgumentIsAdvertisedAndAppliedWhenLeftOut)
{
    Agent::FTool GpuProfile;
    ASSERT_TRUE(Agent::FToolRegistry::Get().TryGetTool("engine.gpu_profile", GpuProfile));
    EXPECT_EQ(Agent::GenerateArgumentsSchema(GpuProfile).Schema["properties"]["Top"]["default"].AsInt32(), 25);

    FFunctionFrame Frame(*GpuProfile.Function);
    ASSERT_TRUE(Agent::ReadFunctionArguments(FJsonValue::MakeObject(), *GpuProfile.Function, Frame.GetMemory()).IsValid());

    FProperty* const* Top = Algo::FindIf(GpuProfile.Function->GetArguments(), [](FProperty* Property) { return Property->GetPropertyName() == FName("Top"); });
    ASSERT_NE(Top, GpuProfile.Function->GetArguments().end());
    EXPECT_EQ(*(*Top)->GetValuePtr<int32>(Frame.GetMemory()), 25);

    ASSERT_TRUE(Agent::ReadFunctionArguments(FJsonValue::MakeObject({ { "Top", 3 } }), *GpuProfile.Function, Frame.GetMemory()).IsValid());
    EXPECT_EQ(*(*Top)->GetValuePtr<int32>(Frame.GetMemory()), 3);
}

TEST_F(MCPEngineToolsetTest, StatsReportsFrameWindowMemoryAndWorlds)
{
    const FJsonValue Stats = ExpectSucceeded("engine.stats", R"({"Worst":3})")["structuredContent"];
    for (const char* Field : { "Frames", "WindowSeconds", "MeanMs", "P99Ms", "MaxMs", "Over50Ms", "GpuUsageMB", "TrackedNativeMB" })
    {
        EXPECT_TRUE(Stats[Field].IsNumber()) << Field;
    }
    EXPECT_GE(Stats["Frames"].AsInt32(-1), 0);
    EXPECT_GT(Stats["ProcessMemoryMB"].AsInt32(), 0);
    EXPECT_GT(Stats["LiveObjects"].AsInt32(), 0);
    // An empty list is left out of a result, so it reads as null.
    EXPECT_TRUE(Stats["Worst"].IsArray() || Stats["Worst"].IsNull());
    EXPECT_LE(Stats["Worst"].Num(), 3);
    EXPECT_TRUE(Stats["Worlds"].IsArray() || Stats["Worlds"].IsNull());
}

TEST_F(MCPEngineToolsetTest, MemoryReportsProcessLedgerAndCategories)
{
    const FJsonValue Report = ExpectSucceeded("engine.memory", R"({"Top":4,"bCollectManaged":false})")["structuredContent"];
    EXPECT_GT(Report["ProcessMB"].AsInt32(), 0);
    EXPECT_GT(Report["PrivateCommittedMB"].AsFloat(), 0.0f);
    EXPECT_GE(Report["TrackedNativeMB"].AsFloat(-1.0f), 0.0f);
    EXPECT_GE(Report["TrackedAllocations"].AsInt32(-1), 0);
    EXPECT_TRUE(Report["bCallstacks"].IsBool() || Report["bCallstacks"].IsNull());
    EXPECT_TRUE(Report["Categories"].IsArray());
    EXPECT_LE(Report["Categories"].Num(), 4);
    EXPECT_TRUE(Report["GpuHeaps"].IsArray() || Report["GpuHeaps"].IsNull());
}

TEST_F(MCPEngineToolsetTest, SettingsGetListsClassesAndReadsOneByDisplayName)
{
    const FJsonValue Listed = ExpectSucceeded("engine.settings", R"({})")["structuredContent"]["Classes"];
    bool bListed = false;
    for (int32 i = 0; i < Listed.Num(); ++i)
    {
        bListed |= FString(Listed[i]["Name"].AsString()) == "CProjectSettings";
        EXPECT_TRUE(Listed[i]["Values"].AsString().IsEmpty());
    }
    EXPECT_TRUE(bListed);

    const FJsonValue One = ExpectSucceeded("engine.settings", R"({"Class":"Project"})")["structuredContent"]["Classes"];
    ASSERT_EQ(One.Num(), 1);
    EXPECT_EQ(FString(One[0]["Name"].AsString()), "CProjectSettings");
    EXPECT_EQ(FString(One[0]["ConfigFile"].AsString()), "/Config/GameSettings.json");

    const FJsonValue& Values = One[0]["Values"];
    ASSERT_TRUE(Values.IsObject());
    EXPECT_EQ(Values["HeadlessTickRate"].AsInt32(-1), ProjectSettings()->HeadlessTickRate);
}

TEST_F(MCPEngineToolsetTest, SettingsSetAppliesSavesAndRestores)
{
    const int32 Original = ProjectSettings()->HeadlessTickRate;
    const int32 Changed = Original == 123 ? 124 : 123;

    const FJsonValue Set = SetTickRate(Changed);
    EXPECT_EQ(FString(Set["Previous"].AsString()), Format("{}", Original));
    EXPECT_EQ(FString(Set["Current"].AsString()), Format("{}", Changed));
    EXPECT_EQ(ProjectSettings()->HeadlessTickRate, Changed);
    EXPECT_EQ(SavedTickRate(), Changed);

    const FJsonValue Restored = SetTickRate(Original);
    EXPECT_EQ(FString(Restored["Previous"].AsString()), Format("{}", Changed));
    EXPECT_EQ(ProjectSettings()->HeadlessTickRate, Original);
}

TEST_F(MCPEngineToolsetTest, SettingsSaveLeavesCodeDefaultsOutOfTheFile)
{
    const int32 Original = ProjectSettings()->HeadlessTickRate;
    const int32 Default = static_cast<CProjectSettings*>(Config.GetSettingsDefault(CProjectSettings::StaticClass()))->HeadlessTickRate;

    SetTickRate(Default + 1);
    EXPECT_EQ(SavedTickRate(), Default + 1);

    SetTickRate(Default);
    EXPECT_EQ(SavedTickRate(), -1) << "a field back at its code default is no longer an override";

    SetTickRate(Original);
}

TEST_F(MCPEngineToolsetTest, SettingsRefuseUnknownClassPathAndValue)
{
    const int32 Original = ProjectSettings()->HeadlessTickRate;

    ExpectRefused("engine.settings", R"({"Class":"NoSuchSettings"})", "No settings class named 'NoSuchSettings'");
    ExpectRefused("engine.settings", R"({"Action":"Set","Class":"NoSuchSettings","Path":"HeadlessTickRate","Value":"1"})",
        "No settings class named 'NoSuchSettings'");
    ExpectRefused("engine.settings", R"({"Action":"Set","Class":"ProjectSettings","Path":"NoSuchField","Value":"1"})",
        "'NoSuchField' is not a field of");
    ExpectRefused("engine.settings", R"({"Action":"Set","Class":"ProjectSettings","Path":"HeadlessTickRate","Value":"not json"})",
        "Value is not JSON");

    EXPECT_EQ(ProjectSettings()->HeadlessTickRate, Original);
    EXPECT_FALSE(VFS::Exists("/Config/GameSettings.json"));
}
