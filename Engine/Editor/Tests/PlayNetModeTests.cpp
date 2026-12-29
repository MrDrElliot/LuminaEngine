#include <gtest/gtest.h>

#include "Networking/INetworkRuntime.h"
#include "Networking/NetBackend.h"
#include "Session/SessionOps.h"

using namespace Lumina;

namespace
{
    struct FAnyNetworkRuntime final : INetworkRuntime {};
}

// Starting a listen server with nothing to run it would play alone while claiming otherwise.
TEST(PlayNetMode, OnlyANetworkedProjectPlaysAsAServerOrClient)
{
    INetworkRuntime* const Before = SetNetworkRuntime(nullptr);
    ASSERT_FALSE(NetBackends::IsAvailable());

    ENetMode Mode = ENetMode::Client;
    FString Error;
    EXPECT_TRUE(SessionOps::ParsePlayNetMode("", Mode, Error));
    EXPECT_EQ(Mode, ENetMode::Standalone);
    EXPECT_TRUE(SessionOps::ParsePlayNetMode("standalone", Mode, Error));
    EXPECT_FALSE(SessionOps::ParsePlayNetMode("listen", Mode, Error));
    EXPECT_TRUE(Error.View().Contains("no networking")) << *Error;
    EXPECT_FALSE(SessionOps::ParsePlayNetMode("client", Mode, Error));

    FAnyNetworkRuntime Runtime;
    SetNetworkRuntime(&Runtime);
    EXPECT_TRUE(SessionOps::ParsePlayNetMode("", Mode, Error));
    EXPECT_EQ(Mode, ENetMode::ListenServer);
    EXPECT_TRUE(SessionOps::ParsePlayNetMode("client", Mode, Error));
    EXPECT_EQ(Mode, ENetMode::Client);
    EXPECT_FALSE(SessionOps::ParsePlayNetMode("server", Mode, Error));
    SetNetworkRuntime(Before);
}
