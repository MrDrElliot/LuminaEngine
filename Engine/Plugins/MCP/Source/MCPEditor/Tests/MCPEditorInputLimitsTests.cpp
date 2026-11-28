#include <gtest/gtest.h>

#include <limits>

#include "MCPEditorSessionTools.h"
#include "Platform/Time/PlatformTime.h"

using namespace Lumina;
using namespace Lumina::MCP;

namespace MCPEditorInputLimitsTestsInternal
{
    constexpr const char* GHoldLimitMessage = "HoldMilliseconds has to be at most";
    constexpr const char* GTimeoutLimitMessage = "TimeoutSeconds has to be between";

    class MCPEditorInputLimitsTest : public testing::Test
    {
    protected:

        // Timed around the call, since a bad value has to be refused before any sleep or poll.
        template<typename TCall>
        static FString CallFast(TCall&& Call)
        {
            const double Start = PlatformTime::Seconds();
            FString Failure = Call();
            EXPECT_LT(PlatformTime::Seconds() - Start, 1.0);
            return Failure;
        }

        static FString SendInput(EEditorInputKind Kind, int32 HoldMilliseconds)
        {
            SEditorInputParams Params;
            Params.Kind = Kind;
            Params.HoldMilliseconds = HoldMilliseconds;
            SEditorInputResult Result;
            return CallFast([&] { return CEditorToolset::Input(Params, Result); });
        }

        static FString ReloadScripts(float TimeoutSeconds)
        {
            SScriptReloadParams Params;
            Params.TimeoutSeconds = TimeoutSeconds;
            SScriptReloadResult Result;
            return CallFast([&] { return CEditorToolset::ReloadScripts(Params, Result); });
        }
    };

    void ExpectLimitError(const FString& Failure, const char* Message)
    {
        EXPECT_NE(Failure.Find(Message), Constants::kIndexNone) << *Failure;
    }
}

using namespace MCPEditorInputLimitsTestsInternal;

TEST_F(MCPEditorInputLimitsTest, AnExcessiveMouseHoldIsRejectedWithoutSleeping)
{
    ExpectLimitError(SendInput(EEditorInputKind::Mouse, 2000000000), GHoldLimitMessage);
}

TEST_F(MCPEditorInputLimitsTest, AnExcessiveKeyHoldIsRejectedWithoutSleeping)
{
    ExpectLimitError(SendInput(EEditorInputKind::Key, 2000000000), GHoldLimitMessage);
}

TEST_F(MCPEditorInputLimitsTest, DefaultInputHoldsBehaveAsBefore)
{
    EXPECT_EQ(SendInput(EEditorInputKind::Mouse, 0).Find(GHoldLimitMessage), Constants::kIndexNone);
    EXPECT_EQ(SendInput(EEditorInputKind::Key, 0).Find(GHoldLimitMessage), Constants::kIndexNone);
}

TEST_F(MCPEditorInputLimitsTest, AnOutOfRangeReloadTimeoutIsRejectedWithoutPolling)
{
    ExpectLimitError(ReloadScripts(std::numeric_limits<float>::quiet_NaN()), GTimeoutLimitMessage);
    ExpectLimitError(ReloadScripts(-1.0f), GTimeoutLimitMessage);
    ExpectLimitError(ReloadScripts(100000.0f), GTimeoutLimitMessage);
}

TEST_F(MCPEditorInputLimitsTest, DefaultReloadTimeoutBehavesAsBefore)
{
    SScriptReloadParams Params;
    EXPECT_EQ(ReloadScripts(Params.TimeoutSeconds).Find(GTimeoutLimitMessage), Constants::kIndexNone);
}
