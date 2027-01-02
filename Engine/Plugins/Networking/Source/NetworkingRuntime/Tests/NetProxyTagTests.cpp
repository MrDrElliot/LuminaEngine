#include <gtest/gtest.h>

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Net/NetWorldState.h"
#include "Systems/NetworkSystem.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"

using namespace Lumina;

// A client tags what another peer drives, so local projectiles and movers leave its mirror alone, and drops the tag once it owns the entity.
TEST(NetProxyTag, FollowsTheLocalRole)
{
    ECS::FRegistry Registry;
    FNetWorldState State;
    State.LocalPeerId = 5;

    const ECS::FEntity Fireball = Registry.Create();
    Registry.Emplace<SNetworkComponent>(Fireball).OwningConnectionId = 0;

    NetworkSystemInternal::RefreshNetRoles(Registry, State, false);
    EXPECT_EQ(Registry.Get<SNetworkComponent>(Fireball).LocalRole, ENetRole::SimulatedProxy);
    EXPECT_TRUE(Registry.HasAny<SNetProxyTag>(Fireball)) << "the host drives it";
    EXPECT_TRUE(Registry.HasAny<SNetDrivenTransformTag>(Fireball)) << "and streams where it is";
    EXPECT_FALSE(Registry.HasAny<FNetUploadedPose>(Fireball));

    Registry.Get<SNetworkComponent>(Fireball).bReplicatesMovement = false;
    NetworkSystemInternal::RefreshNetRoles(Registry, State, false);
    EXPECT_TRUE(Registry.HasAny<SNetProxyTag>(Fireball));
    EXPECT_FALSE(Registry.HasAny<SNetDrivenTransformTag>(Fireball)) << "only its spawn replicated, so this client flies it";

    Registry.Get<SNetworkComponent>(Fireball).OwningConnectionId = 5;
    NetworkSystemInternal::RefreshNetRoles(Registry, State, false);
    EXPECT_EQ(Registry.Get<SNetworkComponent>(Fireball).LocalRole, ENetRole::SimulatedProxy) << "the host moves what it did not leave to its owner";

    Registry.Get<SNetworkComponent>(Fireball).bOwnerMoves = true;
    NetworkSystemInternal::RefreshNetRoles(Registry, State, false);
    EXPECT_EQ(Registry.Get<SNetworkComponent>(Fireball).LocalRole, ENetRole::AutonomousProxy);
    EXPECT_FALSE(Registry.HasAny<SNetProxyTag>(Fireball)) << "this client moves what it owns";
    EXPECT_FALSE(Registry.HasAny<SNetDrivenTransformTag>(Fireball));
    EXPECT_FALSE(Registry.HasAny<FNetUploadedPose>(Fireball)) << "its movement is still not replicated";

    Registry.Get<SNetworkComponent>(Fireball).bReplicatesMovement = true;
    NetworkSystemInternal::RefreshNetRoles(Registry, State, false);
    EXPECT_TRUE(Registry.HasAny<FNetUploadedPose>(Fireball)) << "now it tells the host where it flies it";

    Registry.Emplace<SSocketAttachmentComponent>(Fireball);
    NetworkSystemInternal::RefreshNetRoles(Registry, State, false);
    EXPECT_FALSE(Registry.HasAny<FNetUploadedPose>(Fireball)) << "a socket places it on every peer";

    Registry.Remove<SSocketAttachmentComponent>(Fireball);
    NetworkSystemInternal::RefreshNetRoles(Registry, State, false);
    EXPECT_TRUE(Registry.HasAny<FNetUploadedPose>(Fireball)) << "let go of, it is streamed again";

    State.LocalPeerId = 6;
    NetworkSystemInternal::RefreshNetRoles(Registry, State, false);
    EXPECT_EQ(Registry.Get<SNetworkComponent>(Fireball).LocalRole, ENetRole::SimulatedProxy) << "another id owns none of what the old one did";

    NetworkSystemInternal::RefreshNetRoles(Registry, State, true);
    EXPECT_FALSE(Registry.HasAny<SNetProxyTag>(Fireball)) << "the host mirrors nothing";
}
