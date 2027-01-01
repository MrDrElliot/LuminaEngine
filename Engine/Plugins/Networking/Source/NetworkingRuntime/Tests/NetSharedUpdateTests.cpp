#include "HostAndClient.h"

#include <random>

#include "Config/NetworkSettings.h"
#include "World/Entity/TransformUtils.h"

// What the host writes once for everyone still has to leave each client with exactly what it may know.
namespace Lumina::NetworkSystemInternal
{
    namespace
    {
        constexpr uint32 kOther = 2;

        // The poses of every movement packet, without what numbers and dates it.
        TVector<uint8> PosesIn(const TVector<TVector<uint8>>& Packets)
        {
            constexpr int32 kHeader = sizeof(uint8) + sizeof(uint32) + sizeof(double) + sizeof(uint16);
            TVector<uint8> Poses;
            for (const TVector<uint8>& Packet : Packets)
            {
                Net::ForEachFramedMessage(Packet.GetData(), static_cast<SIZE_T>(Packet.Num()), [&](const uint8* Msg, SIZE_T Size)
                {
                    if (static_cast<ENetMessage>(Msg[0]) == ENetMessage::TransformSnapshot) { Poses.Append(Msg + kHeader, static_cast<int32>(Size) - kHeader); }
                });
            }
            return Poses;
        }

        SDefaultWorldSettings SmallRanges()
        {
            SDefaultWorldSettings Settings;
            Settings.WorldHalfExtent  = 256.0f;
            Settings.AOIEnterRadius   = 60.0f;
            Settings.AOILeaveRadius   = 75.0f;
            Settings.TierNearDistance = 20.0f;
            Settings.TierMidDistance  = 40.0f;
            return Settings;
        }
    }

    TEST(NetSharedUpdate, ThoseWhoSeeTheSameAreSentTheSameBytes)
    {
        constexpr uint32 kPlayers = 8;
        FHostAndClient Scene;
        for (uint32 Player = kOther; Player < kOther + kPlayers; ++Player) { Scene.Join(Player, FVector3(1.0f, 0.0f, 0.1f * static_cast<float>(Player))); }
        TVector<ECS::FEntity> Crowd;
        for (int32 Index = 0; Index < 30; ++Index) { Crowd.Add(Scene.Add(FVector3(static_cast<float>(Index % 6), 0.0f, 2.0f + static_cast<float>(Index / 6)))); }
        Scene.Tick(60);

        int32 Compared = 0;
        for (int32 Tick = 0; Tick < 60; ++Tick)
        {
            for (const ECS::FEntity Entity : Crowd) { Scene.Host.Get<ECS::Write<STransformComponent>>(Entity).Transform.Translate(FVector3(0.01f, 0.0f, 0.0f)); }
            Scene.Tick();
            TVector<uint8> First;
            for (const auto& [Player, Packets] : Scene.SentToOthers)
            {
                const TVector<uint8> Poses = PosesIn(Packets);
                if (First.IsEmpty())        { First = Poses; }
                else if (!Poses.IsEmpty())  { EXPECT_TRUE(Poses == First); ++Compared; }
            }
            EXPECT_LE(Scene.HostState->PoseBlocks.Asked().Num(), 3) << "one for each group of them";
        }
        EXPECT_GT(Compared, 5);
    }

    namespace
    {
        // Puts the project's own limits back at the end.
        struct FLimits
        {
            CNetworkSettings& Settings = *GetMutableDefault<CNetworkSettings>();
            const int32       Relevant = Settings.MaxRelevantPerClient;
            const int32       Bytes    = Settings.MaxBytesPerClient;

            ~FLimits()
            {
                Settings.MaxRelevantPerClient = Relevant;
                Settings.MaxBytesPerClient    = Bytes;
            }
        };
    }

    TEST(NetSharedUpdate, OnlyTheNearestAreKeptWhenThereIsALimit)
    {
        FLimits Limits;
        Limits.Settings.MaxRelevantPerClient = 40;
        FHostAndClient Scene;
        TVector<ECS::FEntity> Line;
        for (int32 Index = 0; Index < 100; ++Index) { Line.Add(Scene.Add(FVector3(static_cast<float>(Index + 1), 0.0f, 0.0f))); }
        Scene.Tick(180);
        EXPECT_GE(Scene.HostState->ClientViews[kPlayer].Relevant.Num(), 25);
        EXPECT_LE(Scene.HostState->ClientViews[kPlayer].Relevant.Num(), 60);
        EXPECT_NE(Scene.OnClient(Line[5]), ECS::NullEntity);
        EXPECT_EQ(Scene.OnClient(Line[95]), ECS::NullEntity);
        EXPECT_NE(Scene.OnClient(Scene.Pawn), ECS::NullEntity);
    }

    // The client may be further behind on the group something leaves than on the one it joins, or the other way around.
    TEST(NetSharedUpdate, WhatChangesWhileItCrossesBetweenGroupsIsNotMissed)
    {
        FHostAndClient Scene;
        Scene.Settings = SmallRanges();
        const ECS::FEntity Runner = Scene.Add(FVector3(-10.0f, 0.0f, 2.0f));
        Scene.Host.Emplace<SProjectileComponent>(Runner);
        Scene.Tick(30);
        float X = -10.0f;
        for (int32 Tick = 0; Tick < 400; ++Tick)
        {
            X = X > 40.0f ? -40.0f : X + 1.7f;
            Scene.MoveTo(Runner, FVector3(X, 0.0f, 2.0f));
            Scene.Host.Get<ECS::Write<SProjectileComponent>>(Runner).GravityScale = static_cast<float>(Tick);
            Scene.bDropUnreliable = Tick % 5 == 2;
            Scene.Tick();
        }
        Scene.bDropUnreliable = false;
        Scene.Tick(60);
        EXPECT_NEAR(Scene.ShownAt(Runner).x, X, 0.06f);
        EXPECT_FLOAT_EQ(Scene.Client.Get<ECS::Read<SProjectileComponent>>(Scene.OnClient(Runner)).GravityScale, 399.0f);
    }

    TEST(NetSharedUpdate, AClientEndsUpWithExactlyWhatItMayKnow)
    {
        for (uint32 Seed = 1; Seed <= 24; ++Seed)
        {
            SCOPED_TRACE(Seed);
            FLimits Limits;
            const bool bCrowdLimit = Seed % 3 == 0;
            if (bCrowdLimit)   { Limits.Settings.MaxRelevantPerClient = 50; }
            if (Seed % 4 == 1) { Limits.Settings.MaxBytesPerClient = 6000; }
            std::mt19937 Rng(Seed);
            uint32 CrowdShare = 0;
            const auto Pick = [&](uint32 Below) { return static_cast<uint32>(Rng() % Below); };
            // Crowds come and go at one spot, so its tile is split and merged over and over.
            const auto Somewhere = [&] { return Pick(600) < CrowdShare ? FVector3(33.0f + 0.1f * static_cast<float>(Pick(140)), 0.0f, 33.0f + 0.1f * static_cast<float>(Pick(140))) : FVector3(static_cast<float>(Pick(3200)) * 0.05f - 80.0f, 0.0f, static_cast<float>(Pick(3200)) * 0.05f - 80.0f); };

            FHostAndClient Scene;
            Scene.Settings = SmallRanges();
            Scene.Join(kOther, FVector3(20.0f, 0.0f, 0.0f));
            TVector<ECS::FEntity> Alive;
            const auto NetOf = [&](ECS::FEntity Entity) -> SNetworkComponent& { return Scene.Host.Get<ECS::Write<SNetworkComponent>>(Entity); };

            for (int32 Tick = 0; Tick < 600; ++Tick)
            {
                if (Tick % 100 == 0) { CrowdShare = Pick(600); }
                for (uint32 Change = Pick(12); Change > 0; --Change)
                {
                    if (Alive.Num() < 150 || Pick(12) == 0)
                    {
                        Alive.Add(Scene.Add(Somewhere()));
                        Scene.Host.Emplace<SProjectileComponent>(Alive.Last()).GravityScale = static_cast<float>(Pick(100));
                        if (Pick(4) == 0)
                        {
                            const ECS::FEntity Lamp = Scene.Host.Create();
                            Scene.Host.Emplace<STransformComponent>(Lamp);
                            ECS::Utils::ReparentEntity(Scene.Host, Lamp, Alive.Last(), false);
                            InheritNetworking(Scene.Host, Alive.Last(), nullptr);
                        }
                        continue;
                    }
                    const int32 Index = static_cast<int32>(Pick(static_cast<uint32>(Alive.Num())));
                    const ECS::FEntity Entity = Alive[Index];
                    switch (Pick(12))
                    {
                    case 0: Scene.Host.Destroy(Entity); Alive.RemoveAtSwap(Index); break;
                    case 1:
                    case 2:
                    case 3:
                    case 4: Scene.MoveTo(Entity, Somewhere()); break;
                    case 5: NetOf(Entity).OwningConnectionId = Pick(3); NoteOwnerChange(Scene.Host, *Scene.HostState, Entity); break;
                    case 6: NetOf(Entity).bOnlyForOwner = Pick(3) == 0; break;
                    case 7: NetOf(Entity).VisibilityLayers = 1u << Pick(2); break;
                    case 8: NetGraph::SetVisibleTo(Scene.Host, Entity, kPlayer, Pick(3) != 0); break;
                    case 9: NetOf(Entity).bAlwaysRelevant = Pick(6) == 0; break;
                    default: Scene.Host.Get<ECS::Write<SProjectileComponent>>(Entity).GravityScale = static_cast<float>(Pick(100)); break;
                    }
                }
                if (Pick(40) == 0) { Scene.MoveTo(Scene.Pawn, Somewhere()); }
                if (Pick(60) == 0) { Scene.HostState->ClientViews[kPlayer].Layers = Pick(2) == 0 ? FNetClientView::kEveryLayer : 1u << Pick(2); }
                Scene.bDropUnreliable = Pick(10) < 2;
                Scene.bHoldReliable   = Pick(10) < 3;
                Scene.Tick();
            }
            Scene.bDropUnreliable = false;
            Scene.bHoldReliable   = false;
            Scene.Tick(240);

            const FNetClientView& View = Scene.HostState->ClientViews[kPlayer];
            const FVector3 From = Scene.Host.Get<ECS::Read<STransformComponent>>(Scene.Pawn).GetLocation();
            const float Tile = FNetGrid::TileSize * 1.5f;
            for (const ECS::FEntity Entity : Alive)
            {
                const SNetworkComponent& Net = Scene.Host.Get<ECS::Read<SNetworkComponent>>(Entity);
                const FVector3 At = Scene.Host.Get<ECS::Read<STransformComponent>>(Entity).GetLocation();
                const FNetHiddenFrom* Hidden = Scene.Host.TryGet<ECS::Read<FNetHiddenFrom>>(Entity);
                const bool  bOwned    = Net.OwningConnectionId == kPlayer;
                const bool  bMay      = !(Hidden != nullptr && Hidden->Connections.Contains(kPlayer)) && (bOwned || (!Net.bOnlyForOwner && (Net.VisibilityLayers & View.Layers) != 0));
                const float Distance  = Net.bAlwaysRelevant ? 0.0f : Math::Distance(At, From);
                const ECS::FEntity Mirror = Scene.OnClient(Entity);
                SCOPED_TRACE(Net.NetGUID.Value);
                if (!bMay || Distance > Scene.Settings.AOILeaveRadius + Tile)
                {
                    EXPECT_EQ(Mirror, ECS::NullEntity) << "may " << bMay << " at " << Distance;
                    continue;
                }
                if (Distance <= Scene.Settings.AOIEnterRadius && !bCrowdLimit) { EXPECT_NE(Mirror, ECS::NullEntity) << "at " << Distance; }
                if (Mirror == ECS::NullEntity)
                {
                    continue;
                }
                EXPECT_FLOAT_EQ(Scene.Client.Get<ECS::Read<SProjectileComponent>>(Mirror).GravityScale, Scene.Host.Get<ECS::Read<SProjectileComponent>>(Entity).GravityScale);
                // What the client owns it moves itself, so nobody tells it where that is.
                if (!bOwned) { EXPECT_LT(Math::Distance(Scene.ShownAt(Entity), At), 0.09f) << "at " << Distance; }
                Scene.Host.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child) { EXPECT_NE(Scene.OnClient(Child), ECS::NullEntity); });
            }

            int32 Known = 0;
            for (auto [Mirror, Net] : Scene.Client.View<ECS::Read<SNetworkComponent>>().Each())
            {
                ++Known;
                EXPECT_TRUE(Scene.Host.IsValid(Scene.HostState->GuidTable.Find(Net.NetGUID))) << "gone on the host";
                EXPECT_TRUE(View.Relevant.Contains(Net.NetGUID.Value)) << "the host thinks the client does not have it";
            }
            EXPECT_EQ(Known, View.Relevant.Num());
            if (testing::Test::HasFailure()) { return; }
        }
    }
}
