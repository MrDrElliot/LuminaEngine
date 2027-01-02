#include "Tests/HostAndClient.h"

#include "Containers/Algorithm.h"
#include "NetTraffic.h"
#include "World/Entity/Components/NameComponent.h"

namespace Lumina::NetworkSystemInternal
{
    namespace
    {
        const FNetTrafficRow* RowAt(const FNetTrafficRow& Root, std::initializer_list<const char*> Path)
        {
            const FNetTrafficRow* Row = &Root;
            for (const char* Name : Path)
            {
                const int32 Index = Algo::IndexOfIf(Row->Rows, [&](const FNetTrafficRow& Child) { return Child.Name == FName(Name); });
                if (Index == Constants::kIndexNone) { return nullptr; }
                Row = &Row->Rows[Index];
            }
            return Row;
        }

        // A host whose packets to its client all go through a recorder.
        struct FWatchedHost
        {
            FHostAndClient Pair;
            FNetTraffic    Traffic;
            uint64         BytesSent = 0;
            uint32         PacketsSent = 0;
            double         Time = 0.0;

            FWatchedHost() { Traffic.Advance(Time); }

            void Tick(int32 Ticks)
            {
                for (int32 Index = 0; Index < Ticks; ++Index)
                {
                    Pair.Tick();
                    for (const TVector<uint8>& Packet : Pair.SentToClient)
                    {
                        Traffic.Record(Pair.Host, *Pair.HostState, kPlayer, true, Packet.GetData(), static_cast<SIZE_T>(Packet.Num()));
                        BytesSent += static_cast<uint64>(Packet.Num());
                        ++PacketsSent;
                    }
                }
            }

            FNetTrafficRow Look(ENetTrafficGroup Group = ENetTrafficGroup::Message)
            {
                Time += FNetTraffic::kMomentSeconds;
                Traffic.Advance(Time);
                FNetTrafficView View;
                View.Group = Group;
                View.Last  = FNetTraffic::kMoments;
                return Traffic.BreakDown(View);
            }
        };
    }

    TEST(NetTraffic, EveryByteSentIsAccountedFor)
    {
        FWatchedHost Watched;
        TVector<ECS::FEntity> Shots;
        for (int32 Index = 0; Index < 40; ++Index)
        {
            const ECS::FEntity Shot = Watched.Pair.Add(FVector3(static_cast<float>(Index), 0.0f, 0.0f));
            Watched.Pair.Host.Emplace<SProjectileComponent>(Shot);
            Shots.Add(Shot);
        }
        Watched.Tick(30);
        for (const ECS::FEntity Shot : Shots) { Watched.Pair.MoveTo(Shot, FVector3(3.0f, 1.0f, 2.0f)); }
        Watched.Tick(30);
        Watched.Pair.Host.Destroy(Shots[0]);
        Watched.Tick(10);

        const FNetTrafficRow Root = Watched.Look();
        EXPECT_GT(Watched.BytesSent, 0u);
        EXPECT_EQ(Root.Bits, Watched.BytesSent * 8);
        EXPECT_EQ(Root.Count, Watched.PacketsSent);

        uint64 Parts = Root.OwnBits;
        for (const FNetTrafficRow& Row : Root.Rows) { Parts += Row.Bits; }
        EXPECT_EQ(Parts, Root.Bits);
        EXPECT_NE(RowAt(Root, { "Movement", "Poses" }), nullptr);
        EXPECT_NE(RowAt(Root, { "Despawns" }), nullptr);
    }

    TEST(NetTraffic, ASpawnIsReadDownToItsFields)
    {
        FWatchedHost Watched;
        const ECS::FEntity Shot = Watched.Pair.Add(FVector3(1.0f));
        Watched.Pair.Host.Emplace<SProjectileComponent>(Shot).Damage = 77.0f;
        Watched.Tick(5);

        const FNetTrafficRow Root = Watched.Look();
        const FNetTrafficRow* Damage = RowAt(Root, { "Spawns", "SProjectileComponent", "Damage" });
        ASSERT_NE(Damage, nullptr);
        EXPECT_EQ(Damage->Count, 1u);
        EXPECT_EQ(Damage->Bits, sizeof(float) * 8);
        EXPECT_EQ(RowAt(Root, { "Spawns", "Unknown" }), nullptr);
    }

    TEST(NetTraffic, AChangeIsNamedByItsFieldAndEntity)
    {
        FWatchedHost Watched;
        const ECS::FEntity Shot = Watched.Pair.Add(FVector3(1.0f));
        Watched.Pair.Host.Emplace<SNameComponent>(Shot).Name = FName("Rocket_12");
        Watched.Pair.Host.Emplace<SProjectileComponent>(Shot);
        Watched.Tick(5);

        // The first change brings every field along, since the host keeps nothing to compare with until then.
        Watched.Pair.Host.Patch<SProjectileComponent>(Shot, [](SProjectileComponent& Projectile) { Projectile.GravityScale = 1.0f; });
        Watched.Tick(20);
        Watched.Look();
        Watched.Traffic.Clear();
        Watched.Traffic.Advance(Watched.Time);

        Watched.Pair.Host.Patch<SProjectileComponent>(Shot, [](SProjectileComponent& Projectile) { Projectile.GravityScale = 12.0f; });
        Watched.Tick(10);

        const FNetTrafficRow ByMessage = Watched.Look();
        const FNetTrafficRow* Gravity = RowAt(ByMessage, { "Component changes", "SProjectileComponent", "GravityScale" });
        ASSERT_NE(Gravity, nullptr);
        EXPECT_GE(Gravity->Count, 1u);
        EXPECT_EQ(Gravity->Bits, Gravity->Count * sizeof(float) * 8);
        EXPECT_EQ(RowAt(ByMessage, { "Component changes", "SProjectileComponent" })->Rows.Num(), 1);

        EXPECT_NE(RowAt(Watched.Look(ENetTrafficGroup::Entity), { "Rocket", "Component changes", "SProjectileComponent", "GravityScale" }), nullptr);
        EXPECT_NE(RowAt(Watched.Look(ENetTrafficGroup::Player), { "Player 1", "Component changes" }), nullptr);
    }

    TEST(NetTraffic, NothingIsCountedWhilePaused)
    {
        FWatchedHost Watched;
        Watched.Tick(5);
        const uint64 Before = Watched.Look().Bits;
        Watched.Traffic.bPaused = true;
        Watched.Pair.MoveTo(Watched.Pair.Pawn, FVector3(5.0f));
        Watched.Tick(10);
        EXPECT_EQ(Watched.Look().Bits, Before);
    }

    TEST(NetTraffic, KeepsOnlyTheLastMinute)
    {
        FNetTraffic Traffic;
        Traffic.Advance(0.0);
        FNetTrafficKey Key;
        Key.Message = "Movement";
        for (int32 Moment = 1; Moment <= FNetTraffic::kMoments + 30; ++Moment)
        {
            Traffic.Add(Key, 8, 1);
            Traffic.Advance(Moment * FNetTraffic::kMomentSeconds);
        }
        FNetTrafficView View;
        View.Last = FNetTraffic::kMoments;
        EXPECT_EQ(Traffic.GetMoments().Num(), static_cast<size_t>(FNetTraffic::kMoments));
        EXPECT_EQ(Traffic.BreakDown(View).Bits, static_cast<uint64>(FNetTraffic::kMoments) * 8);
    }
}
