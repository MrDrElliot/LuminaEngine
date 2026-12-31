#include <gtest/gtest.h>

#include "HostAndClient.h"

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Package/Package.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptableTest.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/PerceptionComponent.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/TransformUtils.h"

using namespace Lumina;
using namespace Lumina::NetworkSystemInternal;

namespace
{
    // A cart with two wheels and a bell on the first of them, spawned by the host for a client that has the same prefab.
    struct FPrefabScene : FHostAndClient
    {
        TStrongObjectPtr<CPrefab> Prefab;
        ECS::FEntity Cart  = ECS::NullEntity;
        ECS::FEntity Left  = ECS::NullEntity;
        ECS::FEntity Right = ECS::NullEntity;
        ECS::FEntity Bell  = ECS::NullEntity;

        FPrefabScene()
        {
            Host.SetDestroyDescendantsWithParent(true);
            Client.SetDestroyDescendantsWithParent(true);

            const FGuid Guid = FGuid::New();
            CPackage* Package = CPackage::CreatePackage("/NetPrefabTests/" + Guid.ToString());
            Prefab = TStrongObjectPtr<CPrefab>(NewObject<CPrefab>(Package, "Cart", Guid));
            Cart   = AddNode("cart");
            Left   = AddNode("left", Cart);
            Bell   = AddNode("bell", Left);
            Right  = AddNode("right", Cart);
            Nodes().Emplace<SNetworkComponent>(Cart);
            Tick(10);
            SpawnsSent = SpawnBytes = 0;
        }

        ECS::FRegistry& Nodes() const { return Prefab->Registry; }

        ECS::FEntity AddNode(const char* StableID, ECS::FEntity Parent = ECS::NullEntity) const
        {
            const ECS::FEntity Node = Nodes().Create();
            Nodes().Emplace<SPrefabComponent>(Node).StableID = FName(StableID);
            Nodes().Emplace<STransformComponent>(Node).Transform = FTransform(FVector3(0.0f, 1.0f, 0.0f));
            if (Parent != ECS::NullEntity) { Nodes().AttachChild(Node, Parent); }
            return Node;
        }

        template<typename TScript>
        TScript* AddScript(ECS::FRegistry& Registry, ECS::FEntity Entity) const
        {
            TStrongObjectPtr<TScript> Script = NewObject<TScript>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Registry.GetOrEmplace<SEntityScriptComponent>(Entity).Scripts.Add(Script);
            return Script.Get();
        }

        ECS::FEntity Spawn(const FVector3& At)
        {
            THashMap<ECS::FEntity, ECS::FEntity> Copies;
            Prefab->CopyNodes(Host, Copies);
            MoveTo(Copies[Cart], At);
            return Copies[Cart];
        }

        static ECS::FEntity Find(const ECS::FRegistry& Registry, ECS::FEntity Root, const char* StableID)
        {
            ECS::FEntity Found = ECS::NullEntity;
            Registry.GetHierarchy().ForEachDescendant(Root, [&](ECS::FEntity Entity)
            {
                const SPrefabInstanceComponent* Node = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
                if (Node != nullptr && Node->StableID == FName(StableID)) { Found = Entity; }
            });
            return Found;
        }

        ECS::FEntity OnHost(ECS::FEntity Root, const char* StableID) const { return Find(Host, Root, StableID); }
        ECS::FEntity Shown(ECS::FEntity Root, const char* StableID) const { return Find(Client, OnClient(Root), StableID); }

        uint32 ClientEntities() const
        {
            uint32 Count = 0;
            Client.ForEachEntity([&](ECS::FEntity) { ++Count; });
            return Count;
        }

        template<typename T>
        const T* Seen(ECS::FEntity Entity) const { return Client.TryGet<ECS::Read<T>>(Entity); }
    };

    TVector<FName> TagsOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        TVector<FName> Tags;
        ECS::Utils::ForEachEntityTag(Registry, Entity, [&](const FName& Tag) { Tags.Add(Tag); });
        return Tags;
    }
}

TEST(NetPrefabSpawn, AClientHasEverythingThePrefabHas)
{
    FPrefabScene Scene;
    Scene.Nodes().Emplace<SPerceptionComponent>(Scene.Cart).SightRadius = 33.0f;
    Scene.Nodes().Emplace<SProjectileComponent>(Scene.Bell).Damage = 12.0f;

    const ECS::FEntity Cart = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(3);

    const ECS::FEntity Mirror = Scene.OnClient(Cart);
    ASSERT_NE(Mirror, ECS::NullEntity);
    EXPECT_NEAR(Scene.Client.Get<ECS::Read<STransformComponent>>(Mirror).GetLocation().x, 5.0f, 0.01f);
    ASSERT_NE(Scene.Seen<SPerceptionComponent>(Mirror), nullptr) << "no peer replicates it, and both have the prefab";
    EXPECT_FLOAT_EQ(Scene.Seen<SPerceptionComponent>(Mirror)->SightRadius, 33.0f);

    for (const char* Node : { "left", "right", "bell" })
    {
        ASSERT_NE(Scene.Shown(Cart, Node), ECS::NullEntity) << Node;
        EXPECT_EQ(Scene.OnClient(Scene.OnHost(Cart, Node)), Scene.Shown(Cart, Node)) << Node << " goes by the host's id";
    }
    EXPECT_EQ(Scene.Client.GetHierarchy().GetParent(Scene.Shown(Cart, "bell")), Scene.Shown(Cart, "left"));
    ASSERT_NE(Scene.Seen<SProjectileComponent>(Scene.Shown(Cart, "bell")), nullptr);
    EXPECT_FLOAT_EQ(Scene.Seen<SProjectileComponent>(Scene.Shown(Cart, "bell"))->Damage, 12.0f) << "a field that never syncs";
    EXPECT_EQ(Scene.SpawnsSent, 1u) << "one message for all four";
    EXPECT_LT(Scene.SpawnBytes, 48u);
}

TEST(NetPrefabSpawn, WhatTheHostChangedFirstArrivesChanged)
{
    FPrefabScene Scene;
    Scene.Nodes().Emplace<SProjectileComponent>(Scene.Cart).GravityScale = 2.0f;
    Scene.Nodes().Get<SProjectileComponent>(Scene.Cart).Radius = 0.5f;
    Scene.Nodes().Emplace<SProjectileComponent>(Scene.Right);

    const ECS::FEntity Cart = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    Scene.Host.Get<SProjectileComponent>(Cart).GravityScale = 7.0f;
    Scene.Host.Emplace<SProjectileComponent>(Scene.OnHost(Cart, "bell")).GravityScale = 3.0f;
    Scene.Host.Remove<SProjectileComponent>(Scene.OnHost(Cart, "right"));
    Scene.MoveTo(Scene.OnHost(Cart, "right"), FVector3(0.0f, 0.0f, 4.0f));
    Scene.Tick(3);

    const SProjectileComponent* Flown = Scene.Seen<SProjectileComponent>(Scene.OnClient(Cart));
    ASSERT_NE(Flown, nullptr);
    EXPECT_FLOAT_EQ(Flown->GravityScale, 7.0f);
    EXPECT_FLOAT_EQ(Flown->Radius, 0.5f) << "as the prefab has it";
    ASSERT_NE(Scene.Seen<SProjectileComponent>(Scene.Shown(Cart, "bell")), nullptr);
    EXPECT_FLOAT_EQ(Scene.Seen<SProjectileComponent>(Scene.Shown(Cart, "bell"))->GravityScale, 3.0f);
    EXPECT_EQ(Scene.Seen<SProjectileComponent>(Scene.Shown(Cart, "right")), nullptr) << "the host took it off";
    EXPECT_NEAR(Scene.ShownAt(Scene.OnHost(Cart, "right")).z, 4.0f, 0.01f);

    Scene.Host.Get<SProjectileComponent>(Scene.OnHost(Cart, "bell")).GravityScale = 9.0f;
    Scene.Tick(3);
    EXPECT_FLOAT_EQ(Scene.Seen<SProjectileComponent>(Scene.Shown(Cart, "bell"))->GravityScale, 9.0f) << "and it goes on hearing of changes";
}

TEST(NetPrefabSpawn, ANodeTheHostNoLongerHasIsMissing)
{
    FPrefabScene Scene;
    const uint32 Before = Scene.ClientEntities();
    const ECS::FEntity Cart = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    Scene.Host.Destroy(Scene.OnHost(Cart, "left"));
    const ECS::FEntity Loose = Scene.OnHost(Cart, "right");
    ECS::Utils::ReparentEntity(Scene.Host, Loose, ECS::NullEntity);
    Scene.Host.Emplace<SNetworkComponent>(Loose);
    Scene.MoveTo(Loose, FVector3(8.0f, 0.0f, 0.0f));
    Scene.Tick(3);

    ASSERT_NE(Scene.OnClient(Cart), ECS::NullEntity);
    EXPECT_EQ(Scene.Shown(Cart, "left"), ECS::NullEntity);
    EXPECT_EQ(Scene.Shown(Cart, "bell"), ECS::NullEntity);
    EXPECT_EQ(Scene.Shown(Cart, "right"), ECS::NullEntity);
    ASSERT_NE(Scene.OnClient(Loose), ECS::NullEntity) << "it came by itself";
    EXPECT_EQ(Scene.Client.GetHierarchy().GetParent(Scene.OnClient(Loose)), ECS::NullEntity);
    EXPECT_NEAR(Scene.ShownAt(Loose).x, 8.0f, 0.01f);
    EXPECT_EQ(Scene.ClientEntities(), Before + 2);
}

TEST(NetPrefabSpawn, WhatANodeRefersToIsTheClientsOwnCopy)
{
    FPrefabScene Scene;
    Scene.Nodes().Emplace<SProjectileComponent>(Scene.Cart).Instigator = Scene.Bell;
    Scene.Nodes().Emplace<SProjectileComponent>(Scene.Right).Instigator = Scene.Cart;

    const ECS::FEntity First = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(3);
    const uint32 Told = Scene.SpawnBytes;
    EXPECT_LT(Told, 48u) << "both peers know who it refers to";
    EXPECT_EQ(Scene.Seen<SProjectileComponent>(Scene.OnClient(First))->Instigator, Scene.Shown(First, "bell"));
    EXPECT_EQ(Scene.Seen<SProjectileComponent>(Scene.Shown(First, "right"))->Instigator, Scene.OnClient(First));

    const ECS::FEntity Second = Scene.Spawn(FVector3(6.0f, 0.0f, 0.0f));
    Scene.Host.Get<SProjectileComponent>(Second).Instigator = First;
    Scene.Tick(3);
    EXPECT_EQ(Scene.Seen<SProjectileComponent>(Scene.OnClient(Second))->Instigator, Scene.OnClient(First));
    EXPECT_GT(Scene.SpawnBytes, 2 * Told);
}

TEST(NetPrefabSpawn, EachPeerKeepsItsLocalNodesAndTheHostItsOwn)
{
    FPrefabScene Scene;
    Scene.Nodes().Emplace<SNetLocalTag>(Scene.Left);
    Scene.Nodes().Emplace<SPerceptionComponent>(Scene.Bell).SightRadius = 4.0f;
    Scene.Nodes().Emplace<SNetworkComponent>(Scene.Right).bNetLoadOnClient = false;
    Scene.Nodes().Emplace<SProjectileComponent>(Scene.Cart).Instigator = Scene.Bell;

    const ECS::FEntity Cart = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(3);

    const ECS::FEntity Bell = Scene.Shown(Cart, "bell");
    ASSERT_NE(Bell, ECS::NullEntity);
    EXPECT_FLOAT_EQ(Scene.Seen<SPerceptionComponent>(Bell)->SightRadius, 4.0f);
    EXPECT_EQ(Scene.Seen<SNetworkComponent>(Bell), nullptr) << "nothing the host does to its own is heard of";
    EXPECT_EQ(Scene.Seen<SProjectileComponent>(Scene.OnClient(Cart))->Instigator, Bell) << "each peer names its own";
    EXPECT_EQ(Scene.Shown(Cart, "right"), ECS::NullEntity);
}

TEST(NetPrefabSpawn, ANodeWithNetworkingOfItsOwnComesByItself)
{
    FPrefabScene Scene;
    Scene.Nodes().Emplace<SNetworkComponent>(Scene.Left).bAlwaysRelevant = true;
    Scene.Nodes().Emplace<SPerceptionComponent>(Scene.Left).SightRadius = 21.0f;
    Scene.Nodes().Emplace<SPerceptionComponent>(Scene.Bell).SightRadius = 22.0f;

    const ECS::FEntity Cart = Scene.Spawn(FVector3(1000.0f, 0.0f, 0.0f));
    const ECS::FEntity Left = Scene.OnHost(Cart, "left");
    Scene.Tick(3);
    EXPECT_EQ(Scene.OnClient(Cart), ECS::NullEntity) << "too far away";
    ASSERT_NE(Scene.OnClient(Left), ECS::NullEntity);
    EXPECT_FLOAT_EQ(Scene.Seen<SPerceptionComponent>(Scene.OnClient(Left))->SightRadius, 21.0f);
    ASSERT_NE(Scene.OnClient(Scene.OnHost(Cart, "bell")), ECS::NullEntity) << "it inherits from the left wheel, not the cart";
    EXPECT_FLOAT_EQ(Scene.Seen<SPerceptionComponent>(Scene.OnClient(Scene.OnHost(Cart, "bell")))->SightRadius, 22.0f);

    Scene.MoveTo(Cart, FVector3(6.0f, 0.0f, 0.0f));
    Scene.Tick(10);
    ASSERT_NE(Scene.OnClient(Cart), ECS::NullEntity);
    EXPECT_EQ(Scene.Client.GetHierarchy().GetParent(Scene.OnClient(Left)), Scene.OnClient(Cart)) << "hung back once there was something to hang from";
    EXPECT_EQ(Scene.Shown(Cart, "left"), Scene.OnClient(Left)) << "and not made twice";
}

TEST(NetPrefabSpawn, EveryTagArrives)
{
    FPrefabScene Scene;
    const auto Tag = [](ECS::FRegistry& Registry, ECS::FEntity Entity, FName Name) { Registry.NamedStorage<STagComponent>(Name).EmplaceOrReplace(Entity).Tag = Name; };
    Tag(Scene.Nodes(), Scene.Cart, "Vehicle");
    Tag(Scene.Nodes(), Scene.Right, "Spare");

    const ECS::FEntity Same = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    const ECS::FEntity Cart = Scene.Spawn(FVector3(6.0f, 0.0f, 0.0f));
    Tag(Scene.Host, Cart, "Stolen");
    ECS::Utils::SetEntityTag(Scene.Host, Scene.OnHost(Cart, "right"), FName());
    const ECS::FEntity Crate = Scene.Add(FVector3(7.0f, 0.0f, 0.0f));
    Tag(Scene.Host, Crate, "Heavy");
    Tag(Scene.Host, Crate, "Wooden");
    Scene.Tick(3);

    EXPECT_EQ(TagsOf(Scene.Client, Scene.OnClient(Same)).Num(), 1);
    EXPECT_TRUE(ECS::Utils::EntityHasTag(Scene.Client, Scene.OnClient(Same), "Vehicle"));
    EXPECT_EQ(TagsOf(Scene.Client, Scene.OnClient(Cart)).Num(), 2);
    EXPECT_TRUE(ECS::Utils::EntityHasTag(Scene.Client, Scene.OnClient(Cart), "Stolen"));
    EXPECT_TRUE(TagsOf(Scene.Client, Scene.Shown(Cart, "right")).IsEmpty());
    EXPECT_TRUE(ECS::Utils::EntityHasTag(Scene.Client, Scene.OnClient(Crate), "Heavy"));
    EXPECT_TRUE(ECS::Utils::EntityHasTag(Scene.Client, Scene.OnClient(Crate), "Wooden"));
}

TEST(NetPrefabSpawn, ScriptsStartWithTheHostsValues)
{
    FPrefabScene Scene;
    Scene.AddScript<CEntityScriptSyncTest>(Scene.Nodes(), Scene.Cart)->Health = 250;
    Scene.AddScript<CEntityScriptSyncTest>(Scene.Nodes(), Scene.Bell)->Health = 60;

    const auto HealthOf = [](const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SEntityScriptComponent* Scripts = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(Entity);
        const CEntityScriptSyncTest* Script = Scripts != nullptr && Scripts->Scripts.Num() > 0 ? Cast<CEntityScriptSyncTest>(Scripts->Scripts[0].Get()) : nullptr;
        return Script != nullptr ? Script->Health : -1;
    };
    const ECS::FEntity Cart = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    static_cast<CEntityScriptSyncTest*>(Scene.Host.Get<SEntityScriptComponent>(Cart).Scripts[0].Get())->Health = 40;
    Scene.AddScript<CEntityScriptTest>(Scene.Host, Scene.OnHost(Cart, "right"));
    Scene.Tick(3);

    EXPECT_EQ(HealthOf(Scene.Client, Scene.OnClient(Cart)), 40);
    EXPECT_EQ(HealthOf(Scene.Client, Scene.Shown(Cart, "bell")), 60) << "as the prefab has it";
    const SEntityScriptComponent& Kept = Scene.Client.Get<ECS::Read<SEntityScriptComponent>>(Scene.OnClient(Cart));
    EXPECT_EQ(Kept.Scripts.Num(), 1);
    EXPECT_EQ(Kept.Scripts[0]->GetOwningEntity(), Scene.OnClient(Cart)) << "attached";
    EXPECT_TRUE(static_cast<const CEntityScriptSyncTest*>(Kept.Scripts[0].Get())->Changes.IsEmpty()) << "it never held anything else";
    const SEntityScriptComponent* Given = Scene.Seen<SEntityScriptComponent>(Scene.Shown(Cart, "right"));
    ASSERT_NE(Given, nullptr);
    ASSERT_EQ(Given->Scripts.Num(), 1);
    EXPECT_EQ(static_cast<const CEntityScriptTest*>(Given->Scripts[0].Get())->AttachCount, 1);
}

TEST(NetPrefabSpawn, NodesComeAndGoWithTheirRootHoweverFarTheyReach)
{
    FPrefabScene Scene;
    Scene.Nodes().Get<STransformComponent>(Scene.Right).Transform = FTransform(FVector3(500.0f, 0.0f, 0.0f));
    const uint32 Before = Scene.ClientEntities();
    const ECS::FEntity Cart = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(3);
    ASSERT_NE(Scene.Shown(Cart, "right"), ECS::NullEntity) << "a crane's hook is where its crane is, as far as who sees it goes";

    Scene.MoveTo(Cart, FVector3(2000.0f, 0.0f, 0.0f));
    Scene.Tick(600);
    EXPECT_EQ(Scene.ClientEntities(), Before);

    Scene.MoveTo(Cart, FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(3);
    EXPECT_NE(Scene.Shown(Cart, "right"), ECS::NullEntity);
    EXPECT_EQ(Scene.ClientEntities(), Before + 4);

    Scene.Host.Destroy(Cart);
    Scene.Tick(3);
    EXPECT_EQ(Scene.ClientEntities(), Before);
}

TEST(NetPrefabSpawn, ANodeBackOnItsRootIsNotMadeTwice)
{
    FPrefabScene Scene;
    const uint32 Before = Scene.ClientEntities();
    const ECS::FEntity Cart  = Scene.Spawn(FVector3(1000.0f, 0.0f, 0.0f));
    const ECS::FEntity Wheel = Scene.OnHost(Cart, "right");
    Scene.Tick(2);
    ECS::Utils::ReparentEntity(Scene.Host, Wheel, ECS::NullEntity);
    Scene.MoveTo(Wheel, FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(3);
    ASSERT_NE(Scene.OnClient(Wheel), ECS::NullEntity);
    ASSERT_EQ(Scene.OnClient(Cart), ECS::NullEntity);

    ECS::Utils::ReparentEntity(Scene.Host, Wheel, Cart);
    Scene.MoveTo(Cart, FVector3(6.0f, 0.0f, 0.0f));
    Scene.Tick(5);
    EXPECT_EQ(Scene.Shown(Cart, "right"), Scene.OnClient(Wheel));
    EXPECT_EQ(Scene.ClientEntities(), Before + 4);
}

TEST(NetPrefabSpawn, APassengerOutlivesWhatItRodeIn)
{
    FPrefabScene Scene;
    const ECS::FEntity Cart = Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    const ECS::FEntity Rider = Scene.Add(FVector3(0.0f, 1.0f, 0.0f));
    Scene.Host.AttachChild(Rider, Scene.OnHost(Cart, "left"));
    Scene.Tick(5);
    ASSERT_EQ(Scene.Client.GetHierarchy().GetParent(Scene.OnClient(Rider)), Scene.Shown(Cart, "left"));

    const ECS::FEntity Mirror = Scene.OnClient(Cart);
    ECS::Utils::ReparentEntity(Scene.Host, Rider, ECS::NullEntity);
    Scene.Host.Destroy(Cart);
    Scene.bDropUnreliable = true;
    Scene.Tick(3);
    EXPECT_TRUE(Scene.Client.IsValid(Scene.OnClient(Rider))) << "the host never said it was gone";
    EXPECT_FALSE(Scene.Client.IsValid(Mirror));
}

TEST(NetPrefabSpawn, ADifferentVersionOfThePrefabIsRefused)
{
    FPrefabScene Scene;
    Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(3);
    const uint32 Before = Scene.ClientEntities();

    Scene.ClientState->PrefabLayouts[Scene.Prefab.Get()]->Hash ^= 1;
    const ECS::FEntity Second = Scene.Spawn(FVector3(6.0f, 0.0f, 0.0f));
    Scene.Tick(3);
    EXPECT_EQ(Scene.OnClient(Second), ECS::NullEntity);
    EXPECT_EQ(Scene.ClientEntities(), Before) << "nothing half made";
}

TEST(NetPrefabSpawn, APrefabChangedWhilePlayingSpawnsAsItIsNow)
{
    FPrefabScene Scene;
    Scene.Spawn(FVector3(5.0f, 0.0f, 0.0f));
    Scene.Tick(3);
    Scene.AddNode("canopy", Scene.Cart);
    Scene.Prefab->MarkRegistryChanged();

    const ECS::FEntity Second = Scene.Spawn(FVector3(6.0f, 0.0f, 0.0f));
    Scene.Tick(3);
    EXPECT_NE(Scene.Shown(Second, "canopy"), ECS::NullEntity);
}
