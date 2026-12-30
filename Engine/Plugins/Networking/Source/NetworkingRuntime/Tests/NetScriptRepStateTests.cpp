#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptableTest.h"
#include "Core/Serialization/NetArchive.h"
#include "World/Entity/Components/SimpleAnimationComponent.h"

#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "Net/ScriptRepState.h"

using namespace Lumina;

namespace
{
    struct FComponentRepPeers
    {
        ECS::FRegistry Server;
        ECS::FRegistry Client;
        FNetWorldState ServerState;
        FNetWorldState ClientState;
        FComponentRepState Diff;
        ECS::FEntity ServerEntity = Server.Create();
        ECS::FEntity ClientEntity = Client.Create();

        template<typename T>
        void Replicate()
        {
            Net::FNetDiffer Differ;
            Net::BindMinting(Differ, ServerState);
            const uint32 WireIndex = static_cast<uint32>(ServerState.ReplTypes.TypeIdToIndex[static_cast<int32>(ECS::GetComponentTypeID<T>())]);
            ++ServerState.PropertyChange;
            ASSERT_TRUE(Net::DiffComponent(Differ, Server, ServerState, ServerEntity, Diff, WireIndex, false));

            TVector<uint8> Bytes;
            FNetArchive Writer(Bytes);
            ASSERT_TRUE(Net::WriteEntitySince(Writer, Server, ServerState, ServerEntity, Diff, ServerState.PropertyChange - 1, ENetRecipient::Other));

            FNetArchive Reader(Bytes.GetData(), static_cast<SIZE_T>(Bytes.Num()));
            Net::BindReaders(Reader, ClientState);
            Net::ReadEntityComponents(Reader, Client, ClientState, ClientEntity);
            ASSERT_FALSE(Reader.HasError());
        }
    };
}

TEST(NetScriptRepState, RemovingAScriptKeepsTheNextScriptsDiffBase)
{
    RegisterPendingTypes();
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    CEntityScriptTest* First = Cast<CEntityScriptTest>(EntityScripts::Attach(Registry, Entity, CEntityScriptTest::StaticClass()));
    CEntityScriptTest* Second = Cast<CEntityScriptTest>(EntityScripts::Attach(Registry, Entity, CEntityScriptTest::StaticClass()));
    ASSERT_NE(First, nullptr);
    ASSERT_NE(Second, nullptr);
    First->NetValue = 5;
    Second->NetValue = 1;

    FNetWorldState State;
    FComponentRepState Diff;
    Net::FNetDiffer Differ;
    Net::BindMinting(Differ, State);
    bool bHeldBack = false;
    ++State.PropertyChange;
    ASSERT_TRUE(Net::DiffScripts(Differ, Registry, State, Entity, Diff, bHeldBack));
    ASSERT_EQ(Diff.ScriptLastSent.Num(), 2);

    ASSERT_TRUE(EntityScripts::Remove(Registry, Entity, First));
    Second->NetValue = 5;

    ++State.PropertyChange;
    EXPECT_TRUE(Net::DiffScripts(Differ, Registry, State, Entity, Diff, bHeldBack)) << "the shifted script must not diff against the removed script's last-sent bytes";
    EXPECT_FALSE(Net::DiffScripts(Differ, Registry, State, Entity, Diff, bHeldBack));
}

TEST(NetScriptRepState, DetachedScriptsArePrunedFromDiffMaps)
{
    RegisterPendingTypes();
    ECS::FRegistry Registry;
    const ECS::FEntity Entity = Registry.Create();
    CEntityScriptTest* A = Cast<CEntityScriptTest>(EntityScripts::Attach(Registry, Entity, CEntityScriptTest::StaticClass()));
    CEntityScriptTest* B = Cast<CEntityScriptTest>(EntityScripts::Attach(Registry, Entity, CEntityScriptTest::StaticClass()));
    CEntityScriptTest* C = Cast<CEntityScriptTest>(EntityScripts::Attach(Registry, Entity, CEntityScriptTest::StaticClass()));
    ASSERT_NE(A, nullptr);
    ASSERT_NE(B, nullptr);
    ASSERT_NE(C, nullptr);

    FNetWorldState State;
    FComponentRepState Diff;
    Net::FNetDiffer Differ;
    Net::BindMinting(Differ, State);
    bool bHeldBack = false;
    Net::DiffScripts(Differ, Registry, State, Entity, Diff, bHeldBack);
    ASSERT_EQ(Diff.ScriptLastSent.Num(), 3);

    // Simulates a rate-limited field having sent once, since the test script has none.
    for (const auto& Pair : Diff.ScriptLastSent)
    {
        Diff.ScriptFieldSentTime[Pair.Key] = TVector<double>{ 0.0 };
    }
    ASSERT_EQ(Diff.ScriptFieldSentTime.Num(), 3);

    ASSERT_TRUE(EntityScripts::Remove(Registry, Entity, A));
    Net::DiffScripts(Differ, Registry, State, Entity, Diff, bHeldBack);
    EXPECT_EQ(Diff.ScriptLastSent.Num(), 2);
    EXPECT_EQ(Diff.ScriptFieldSentTime.Num(), 2);

    ASSERT_TRUE(EntityScripts::Remove(Registry, Entity, B));
    Net::DiffScripts(Differ, Registry, State, Entity, Diff, bHeldBack);
    EXPECT_EQ(Diff.ScriptLastSent.Num(), 1);
    EXPECT_EQ(Diff.ScriptFieldSentTime.Num(), 1);
}

TEST(NetScriptRepState, RemovingAComponentRemovesItOnTheClient)
{
    RegisterPendingTypes();
    FComponentRepPeers Peers;
    Peers.Server.Emplace<SSimpleAnimationComponent>(Peers.ServerEntity).PlaybackSpeed = 2.0f;
    Peers.Replicate<SSimpleAnimationComponent>();
    ASSERT_NE(Peers.Client.TryGet<ECS::Read<SSimpleAnimationComponent>>(Peers.ClientEntity), nullptr);

    Peers.Server.Remove<SSimpleAnimationComponent>(Peers.ServerEntity);
    Peers.Replicate<SSimpleAnimationComponent>();
    EXPECT_EQ(Peers.Client.TryGet<ECS::Read<SSimpleAnimationComponent>>(Peers.ClientEntity), nullptr);
    EXPECT_EQ(Peers.Diff.LastSent.Num(), 0);
}

TEST(NetScriptRepState, ReaddingARemovedComponentResendsEveryField)
{
    RegisterPendingTypes();
    FComponentRepPeers Peers;
    Peers.Server.Emplace<SSimpleAnimationComponent>(Peers.ServerEntity).PlaybackSpeed = 2.0f;
    Peers.Replicate<SSimpleAnimationComponent>();

    Peers.Server.Remove<SSimpleAnimationComponent>(Peers.ServerEntity);
    Peers.Replicate<SSimpleAnimationComponent>();
    ASSERT_EQ(Peers.Client.TryGet<ECS::Read<SSimpleAnimationComponent>>(Peers.ClientEntity), nullptr);

    Peers.Server.Emplace<SSimpleAnimationComponent>(Peers.ServerEntity).PlaybackSpeed = 2.0f;
    Peers.Replicate<SSimpleAnimationComponent>();
    const SSimpleAnimationComponent* Readded = Peers.Client.TryGet<ECS::Read<SSimpleAnimationComponent>>(Peers.ClientEntity);
    ASSERT_NE(Readded, nullptr);
    EXPECT_EQ(Readded->PlaybackSpeed, 2.0f) << "the re-added component must not diff against its pre-removal snapshot";
}
