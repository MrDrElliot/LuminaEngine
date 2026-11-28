#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "World/Entity/Components/VisibilityComponent.h"

using namespace Lumina;

namespace
{
    ECS::FEntity Spawn(ECS::FRegistry& Registry, ECS::FEntity Parent = ECS::NullEntity)
    {
        const ECS::FEntity Entity = Registry.Create();
        if (!Parent.IsNull())
        {
            Registry.AttachChild(Entity, Parent);
        }
        return Entity;
    }

    bool IsHidden(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        return Registry.HasAll<SInheritedHiddenTag>(Entity);
    }
}

// Bevy's visibility, where Hidden reaches every descendant that inherits and Visible opts a subtree back in.
TEST(Visibility, HiddenHidesTheSubtreeAndVisibleOptsBackIn)
{
    ECS::FRegistry Registry{};
    const ECS::FEntity Root       = Spawn(Registry);
    const ECS::FEntity Child      = Spawn(Registry, Root);
    const ECS::FEntity Grandchild = Spawn(Registry, Child);
    const ECS::FEntity Shown      = Spawn(Registry, Child);
    const ECS::FEntity Other      = Spawn(Registry);
    Registry.Emplace<SVisibilityComponent>(Root).Visibility  = EVisibility::Hidden;
    Registry.Emplace<SVisibilityComponent>(Shown).Visibility = EVisibility::Visible;

    ECS::Utils::PropagateVisibility(Registry);
    EXPECT_TRUE(IsHidden(Registry, Root));
    EXPECT_TRUE(IsHidden(Registry, Child));
    EXPECT_TRUE(IsHidden(Registry, Grandchild));
    EXPECT_FALSE(IsHidden(Registry, Shown));
    EXPECT_FALSE(IsHidden(Registry, Other));

    Registry.Get<SVisibilityComponent>(Root).Visibility = EVisibility::Inherited;
    ECS::Utils::PropagateVisibility(Registry);
    EXPECT_FALSE(IsHidden(Registry, Root));
    EXPECT_FALSE(IsHidden(Registry, Grandchild));
}

// A new parent changes what an entity inherits, though no visibility setting moved.
TEST(Visibility, ReparentingFollowsTheNewParent)
{
    ECS::FRegistry Registry{};
    const ECS::FEntity Parent = Spawn(Registry);
    const ECS::FEntity Entity = Spawn(Registry);
    Registry.Emplace<SVisibilityComponent>(Parent).Visibility = EVisibility::Hidden;
    ECS::Utils::PropagateVisibility(Registry);
    EXPECT_FALSE(IsHidden(Registry, Entity));

    Registry.AttachChild(Entity, Parent);
    ECS::Utils::PropagateVisibility(Registry);
    EXPECT_TRUE(IsHidden(Registry, Entity));

    Registry.DetachFromParent(Entity);
    ECS::Utils::PropagateVisibility(Registry);
    EXPECT_FALSE(IsHidden(Registry, Entity));
}
