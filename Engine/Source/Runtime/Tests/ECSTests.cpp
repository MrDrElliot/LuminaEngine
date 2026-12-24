#include <gtest/gtest.h>
#include "World/ECS/Registry.h"
#include "Containers/Algorithm.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Versioning/CoreVersion.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/WorldRenderSettings.h"
#include "World/World.h"
#include "Core/Object/ObjectCore.h"
#include "LogCountTestHelpers.h"
#include "World/Entity/TransformUtils.h"

using namespace Lumina;

namespace
{
    ECS::FHierarchyNode LinkOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const ECS::FHierarchyNode* Node = Registry.GetHierarchy().Find(Entity);
        return Node != nullptr ? *Node : ECS::FHierarchyNode();
    }
}

TEST(ECSTests, Parent_SingleChild)
{
    ECS::FRegistry Registry{};

    auto Parent = Registry.Create();
    Registry.Emplace<STransformComponent>(Parent);

    auto Child = Registry.Create();
    Registry.Emplace<STransformComponent>(Child);
    ECS::Utils::ReparentEntity(Registry, Child, Parent);

    const ECS::FHierarchyNode ParentNode = LinkOf(Registry, Parent);
    const ECS::FHierarchyNode ChildNode = LinkOf(Registry, Child);

    EXPECT_EQ(ParentNode.Parent, ECS::FEntity{ECS::NullEntity});
    EXPECT_EQ(ChildNode.Parent, Parent);

    EXPECT_EQ(ParentNode.First, Child);
    EXPECT_EQ(ParentNode.ChildCount, 1u);

    EXPECT_EQ(ChildNode.Prev, ECS::FEntity{ECS::NullEntity});
    EXPECT_EQ(ChildNode.Next, ECS::FEntity{ECS::NullEntity});
}

TEST(ECSTests, Parent_MultipleChildren_Order)
{
    ECS::FRegistry Registry{};

    auto Parent = Registry.Create();
    Registry.Emplace<STransformComponent>(Parent);

    auto ChildA = Registry.Create();
    auto ChildB = Registry.Create();
    auto ChildC = Registry.Create();

    Registry.Emplace<STransformComponent>(ChildA);
    Registry.Emplace<STransformComponent>(ChildB);
    Registry.Emplace<STransformComponent>(ChildC);

    ECS::Utils::ReparentEntity(Registry, ChildA, Parent);
    ECS::Utils::ReparentEntity(Registry, ChildB, Parent);
    ECS::Utils::ReparentEntity(Registry, ChildC, Parent);

    const ECS::FHierarchyNode ParentNode = LinkOf(Registry, Parent);

    EXPECT_EQ(ParentNode.ChildCount, 3u);
    EXPECT_EQ(ParentNode.First, ChildA) << "children append, so the list keeps attach order";
    EXPECT_EQ(ParentNode.Last, ChildC);

    const ECS::FHierarchyNode A = LinkOf(Registry, ChildA);
    const ECS::FHierarchyNode B = LinkOf(Registry, ChildB);
    const ECS::FHierarchyNode C = LinkOf(Registry, ChildC);

    EXPECT_EQ(A.Parent, Parent);
    EXPECT_EQ(B.Parent, Parent);
    EXPECT_EQ(C.Parent, Parent);

    EXPECT_EQ(A.Next, ChildB);
    EXPECT_EQ(B.Prev, ChildA);
    EXPECT_EQ(B.Next, ChildC);
    EXPECT_EQ(C.Prev, ChildB);
    EXPECT_EQ(Registry.GetHierarchy().GetSiblingIndex(ChildC), 2u);
}

TEST(ECSTests, Parent_Reparent_MovesCorrectly)
{
    ECS::FRegistry Registry{};

    auto ParentA = Registry.Create();
    auto ParentB = Registry.Create();
    Registry.Emplace<STransformComponent>(ParentA);
    Registry.Emplace<STransformComponent>(ParentB);

    auto Child = Registry.Create();
    Registry.Emplace<STransformComponent>(Child);

    ECS::Utils::ReparentEntity(Registry, Child, ParentA);
    ECS::Utils::ReparentEntity(Registry, Child, ParentB);

    const ECS::FHierarchyNode A = LinkOf(Registry, ParentA);
    const ECS::FHierarchyNode B = LinkOf(Registry, ParentB);
    const ECS::FHierarchyNode C = LinkOf(Registry, Child);

    EXPECT_EQ(C.Parent, ParentB);
    EXPECT_EQ(B.First, Child);
    EXPECT_EQ(B.ChildCount, 1u);

    EXPECT_EQ(A.ChildCount, 0u);
}

TEST(ECSTests, ComputeWorldTransform_GrandchildFollowsRootMoveWithoutWriting)
{
    ECS::FRegistry Registry{};

    auto A = Registry.Create();
    auto B = Registry.Create();
    auto C = Registry.Create();

    Registry.Emplace<STransformComponent>(A).Transform.SetLocation(FVector3(10.f, 0.f, 0.f));
    Registry.Emplace<STransformComponent>(B).Transform.SetLocation(FVector3(5.f,  0.f, 0.f));
    Registry.Emplace<STransformComponent>(C).Transform.SetLocation(FVector3(2.f,  0.f, 0.f));

    // AddToParent only links, while ReparentEntity would bake the zeroed world matrix in.
    Registry.AttachChild(B, A);
    Registry.AttachChild(C, B);

    ECS::Utils::PropagateTransforms(Registry);

    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(C).Transform.GetLocation().x, 17.f);

    Registry.Get<STransformComponent>(A).Transform.SetLocation(FVector3(20.f, 0.f, 0.f));

    // The compute must walk up to the dirty A rather than serving C's stale matrix.
    EXPECT_FLOAT_EQ(ECS::Utils::ComputeWorldTransform(Registry, A).GetLocation().x, 20.f);
    EXPECT_FLOAT_EQ(ECS::Utils::ComputeWorldTransform(Registry, B).GetLocation().x, 25.f);
    EXPECT_FLOAT_EQ(ECS::Utils::ComputeWorldTransform(Registry, C).GetLocation().x, 27.f);

    // Only a propagation writes, so the cached value still shows the last one.
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(C).Transform.GetLocation().x, 17.f);

    ECS::Utils::PropagateTransforms(Registry);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(C).Transform.GetLocation().x, 27.f);
}

TEST(ECSTests, ChildrenLinkedBeforeTheFirstPropagationStillCompose)
{
    ECS::FRegistry Registry{};

    auto A = Registry.Create();
    auto B = Registry.Create();
    Registry.Emplace<STransformComponent>(A).Transform.SetLocation(FVector3(10.f, 0.f, 0.f));
    Registry.Emplace<STransformComponent>(B).Transform.SetLocation(FVector3(5.f,  0.f, 0.f));

    // A level load links its children this way, before anything created the propagation state.
    Registry.AttachChild(B, A);
    ECS::Utils::PropagateTransforms(Registry);

    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(B).Transform.GetLocation().x, 15.f);
    EXPECT_FLOAT_EQ(ECS::Utils::ComputeWorldTransform(Registry, B).GetLocation().x, 15.f);
}

TEST(ECSTests, ReparentKeepingWorldLandsUnderTheParent)
{
    ECS::FRegistry Registry{};

    // Both start as propagated roots, the way a script spawns them before parenting.
    auto Parent = Registry.Create();
    auto Child  = Registry.Create();
    Registry.Emplace<STransformComponent>(Parent).Transform.SetLocation(FVector3(0.f, 300.f, 0.f));
    Registry.Emplace<STransformComponent>(Child).Transform.SetLocation(FVector3(0.35f, 300.9f, 0.15f));
    ECS::Utils::PropagateTransforms(Registry);

    ECS::Utils::ReparentEntity(Registry, Child, Parent, /*bPreserveWorld*/ true);
    ECS::Utils::PropagateTransforms(Registry);

    const STransformComponent& ChildTransform = Registry.Get<ECS::Read<STransformComponent>>(Child);
    EXPECT_NEAR(ChildTransform.Transform.GetLocation().y, 0.9f, 1e-3f);
    EXPECT_NEAR(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Child).GetLocation().y, 300.9f, 1e-3f);
}

TEST(ECSTests, ReparentInASwappedInRegistryStillComposesWithTheParent)
{
    // A loaded level or a play world is built in one registry and swapped into the world's.
    ECS::FRegistry Loaded{};
    ECS::Utils::PropagateTransforms(Loaded);
    ECS::FRegistry Registry{};
    Registry.Swap(Loaded);

    auto Parent = Registry.Create();
    auto Child  = Registry.Create();
    Registry.Emplace<STransformComponent>(Parent).Transform.SetLocation(FVector3(0.f, 300.f, 0.f));
    Registry.Emplace<STransformComponent>(Child).Transform.SetLocation(FVector3(0.35f, 300.9f, 0.15f));
    ECS::Utils::PropagateTransforms(Registry);

    ECS::Utils::ReparentEntity(Registry, Child, Parent, /*bPreserveWorld*/ true);
    ECS::Utils::PropagateTransforms(Registry);

    EXPECT_NEAR(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Child).GetLocation().y, 300.9f, 1e-3f);
}

TEST(ECSTests, ComputeWorldTransform_SiblingOfAMovedChainIsCurrent)
{
    ECS::FRegistry Registry{};

    auto A = Registry.Create();
    auto B = Registry.Create();
    auto C = Registry.Create();
    auto D = Registry.Create();

    Registry.Emplace<STransformComponent>(A).Transform.SetLocation(FVector3(10.f, 0.f, 0.f));
    Registry.Emplace<STransformComponent>(B).Transform.SetLocation(FVector3(5.f,  0.f, 0.f));
    Registry.Emplace<STransformComponent>(C).Transform.SetLocation(FVector3(2.f,  0.f, 0.f));
    Registry.Emplace<STransformComponent>(D).Transform.SetLocation(FVector3(0.f,  3.f, 0.f));

    Registry.AttachChild(B, A);
    Registry.AttachChild(C, B);
    Registry.AttachChild(D, A);

    ECS::Utils::PropagateTransforms(Registry);

    Registry.Get<STransformComponent>(A).Transform.SetLocation(FVector3(20.f, 0.f, 0.f));

    // D never moved itself, but its parent did, so its computed world must include the move.
    const FTransform WorldD = ECS::Utils::ComputeWorldTransform(Registry, D);
    EXPECT_FLOAT_EQ(WorldD.GetLocation().x, 20.f);
    EXPECT_FLOAT_EQ(WorldD.GetLocation().y, 3.f);

    ECS::Utils::PropagateTransforms(Registry);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(D).Transform.GetLocation().x, WorldD.GetLocation().x);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(D).Transform.GetLocation().y, WorldD.GetLocation().y);
}

TEST(ECSTests, ComputeWorldTransform_MatchesThePropagationAcrossADeepRotatedChain)
{
    ECS::FRegistry Registry{};

    constexpr int32 Depth = 12;
    TVector<ECS::FEntity> Chain;
    for (int32 i = 0; i < Depth; ++i)
    {
        const ECS::FEntity E = Registry.Create();
        FTransform Local;
        Local.SetLocation(FVector3(1.0f, 0.5f * (float)i, 0.0f));
        Local.SetRotation(FQuat(Math::Radians(FVector3(0.0f, 15.0f, 0.0f))));
        Registry.Emplace<STransformComponent>(E).Transform = Local;
        if (!Chain.IsEmpty())
        {
            Registry.AttachChild(E, Chain.Last());
        }
        Chain.Add(E);
    }
    ECS::Utils::PropagateTransforms(Registry);

    // A move halfway down leaves everything above it clean, which is the base the compute must start from.
    Registry.Get<STransformComponent>(Chain[Depth / 2]).Transform.SetLocation(FVector3(3.0f, -2.0f, 1.0f));

    TVector<FVector3> Computed;
    for (ECS::FEntity E : Chain)
    {
        Computed.Add(ECS::Utils::ComputeWorldTransform(Registry, E).GetLocation());
    }

    ECS::Utils::PropagateTransforms(Registry);
    for (int32 i = 0; i < Depth; ++i)
    {
        const FVector3 Resolved = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Chain[i]).Transform.GetLocation();
        EXPECT_NEAR(Computed[i].x, Resolved.x, 1e-4f) << "level " << i;
        EXPECT_NEAR(Computed[i].y, Resolved.y, 1e-4f) << "level " << i;
        EXPECT_NEAR(Computed[i].z, Resolved.z, 1e-4f) << "level " << i;
    }
}

TEST(ECSTests, Parent_Unparent)
{
    ECS::FRegistry Registry{};

    auto Parent = Registry.Create();
    Registry.Emplace<STransformComponent>(Parent);

    auto Child = Registry.Create();
    Registry.Emplace<STransformComponent>(Child);

    ECS::Utils::ReparentEntity(Registry, Child, Parent);
    ECS::Utils::ReparentEntity(Registry, Child, ECS::NullEntity);

    const ECS::FHierarchyNode ParentNode = LinkOf(Registry, Parent);
    const ECS::FHierarchyNode ChildNode = LinkOf(Registry, Child);

    EXPECT_EQ(ChildNode.Parent, ECS::FEntity{ECS::NullEntity});
    EXPECT_EQ(ParentNode.ChildCount, 0u);
    EXPECT_EQ(ParentNode.First, ECS::FEntity{ECS::NullEntity});
}

// A parent moved since the last propagation reaches its child's exact read, though the child itself never changed.
TEST(ECSTests, AnExactReadSeesAParentMovedSinceThePropagation)
{
    ECS::FRegistry Registry{};

    ECS::FEntity Parent = Registry.Create();
    ECS::FEntity Child  = Registry.Create();
    Registry.Emplace<STransformComponent>(Parent).Transform.SetLocation(FVector3(10.f, 0.f, 0.f));
    Registry.Emplace<STransformComponent>(Child).Transform.SetLocation(FVector3(5.f, 0.f, 0.f));
    Registry.AttachChild(Child, Parent);

    ECS::Utils::PropagateTransforms(Registry);
    EXPECT_FLOAT_EQ(ECS::Utils::ComputeWorldTransform(Registry, Child).GetLocation().x, 15.f);

    Registry.Get<STransformComponent>(Parent).SetLocation(FVector3(20.f, 0.f, 0.f));
    EXPECT_FLOAT_EQ(ECS::Utils::ComputeWorldTransform(Registry, Child).GetLocation().x, 25.f);
}

// The toggles save with the world's entities, and what the main view shows does not.
TEST(ECSTests, RenderSettings_SaveTogglesButNotDebugViews)
{
    SWorldRenderSettings::StaticStruct();

    ECS::FRegistry Source{};
    SWorldRenderSettings& Written = Source.Emplace<SWorldRenderSettings>(Source.Create());
    Written.bDrawBillboards     = false;
    Written.bUseLODs            = false;
    Written.bFreezeCulling      = true;
    Written.MainView.Mode       = ESceneViewMode::Meshlets;
    Written.MainView.bWireframe = true;
    Written.MainView.Overlays   = ESceneOverlay::Collision;

    TVector<uint8> Bytes;
    {
        FMemoryWriter Writer(Bytes);
        ASSERT_TRUE(ECS::Utils::SerializeRegistry(Writer, Source));
    }

    ECS::FRegistry Loaded{};
    {
        FMemoryReader Reader(Bytes);
        ASSERT_TRUE(ECS::Utils::SerializeRegistry(Reader, Loaded));
    }

    auto View = Loaded.View<SWorldRenderSettings>();
    ASSERT_EQ(View.Num(), 1);
    const SWorldRenderSettings& Read = Loaded.Get<SWorldRenderSettings>(*View.begin());
    EXPECT_FALSE(Read.bDrawBillboards);
    EXPECT_FALSE(Read.bUseLODs);
    EXPECT_TRUE(Read.bFrustumCull);
    EXPECT_FALSE(Read.bFreezeCulling);
    EXPECT_EQ(Read.MainView.Mode, ESceneViewMode::Lit);
    EXPECT_FALSE(Read.MainView.bWireframe);
    EXPECT_EQ(Read.MainView.Overlays, SSceneViewSettings().Overlays);
}

namespace
{
    struct FEpochProbe
    {
        int32 Value = 0;
    };

    const uint32* EpochOf(const ECS::FRegistry& Registry)
    {
        const ECS::FSparseSet* Pool = Registry.FindStorage(ECS::GetComponentTypeID<FEpochProbe>());
        return Pool != nullptr ? Pool->GetLayoutEpoch() : nullptr;
    }
}

TEST(ECSTests, LayoutEpoch_ChangesWhenAPackedPoolRelocates)
{
    ECS::FRegistry Registry{};
    const ECS::FEntity First = Registry.Create();
    const FEpochProbe* Before = &Registry.Emplace<FEpochProbe>(First);
    const uint32* Epoch = EpochOf(Registry);
    ASSERT_NE(Epoch, nullptr);
    const uint32 Initial = *Epoch;

    for (int32 Index = 0; Index < 4096; ++Index)
    {
        Registry.Emplace<FEpochProbe>(Registry.Create());
    }

    // An in-place widen keeps every address, and only a move owes the view a revalidation.
    const FEpochProbe* After = Registry.TryGet<FEpochProbe>(First);
    if (After != Before)
    {
        EXPECT_NE(*Epoch, Initial);
    }
}

TEST(ECSTests, LayoutEpoch_ChangesOnRemoval)
{
    ECS::FRegistry Registry{};
    const ECS::FEntity A = Registry.Create();
    const ECS::FEntity B = Registry.Create();
    Registry.Emplace<FEpochProbe>(A).Value = 1;
    Registry.Emplace<FEpochProbe>(B).Value = 2;

    const uint32* Epoch = EpochOf(Registry);
    ASSERT_NE(Epoch, nullptr);
    const uint32 Before = *Epoch;

    Registry.Remove<FEpochProbe>(A);
    EXPECT_NE(*Epoch, Before);
    EXPECT_EQ(Registry.Get<FEpochProbe>(B).Value, 2);
}

TEST(ECSTests, LayoutEpoch_ReadsDeadAfterThePoolIsDestroyed)
{
    const uint32* Epoch = nullptr;
    {
        ECS::FRegistry Registry{};
        Registry.Emplace<FEpochProbe>(Registry.Create());
        Epoch = EpochOf(Registry);
        ASSERT_NE(Epoch, nullptr);
        EXPECT_NE(*Epoch, ECS::FSparseSet::DeadLayoutEpoch);
    }

    EXPECT_EQ(*Epoch, ECS::FSparseSet::DeadLayoutEpoch);
}

TEST(ECSTests, Hierarchy_PreorderKeepsEverySubtreeContiguous)
{
    ECS::FRegistry Registry{};

    const ECS::FEntity Root = Registry.Create();
    const ECS::FEntity A = Registry.Create();
    const ECS::FEntity B = Registry.Create();
    const ECS::FEntity A1 = Registry.Create();
    const ECS::FEntity A2 = Registry.Create();
    const ECS::FEntity Other = Registry.Create();
    const ECS::FEntity OtherChild = Registry.Create();

    Registry.AttachChild(A, Root);
    Registry.AttachChild(B, Root);
    Registry.AttachChild(A1, A);
    Registry.AttachChild(A2, A);
    Registry.AttachChild(OtherChild, Other);

    const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
    Hierarchy.EnsureOrder();

    const TVector<ECS::FEntity>& Order = Hierarchy.GetOrder();
    ASSERT_EQ(Order.Num(), 7);

    for (int32 Slot = 0; Slot < Order.Num(); ++Slot)
    {
        const uint32 Parent = Hierarchy.GetParentSlots()[Slot];
        if (Parent != ECS::FHierarchy::NoSlot)
        {
            EXPECT_LT(Parent, Slot) << "a parent precedes its children";
            EXPECT_LT(Slot, Parent + Hierarchy.GetSubtreeSizes()[Parent]) << "a child sits inside its parent's range";
            EXPECT_EQ(Order[Parent], Hierarchy.GetParent(Order[Slot]));
        }
    }

    EXPECT_EQ(Hierarchy.GetSubtreeSizes()[Hierarchy.GetSlot(Root)], 5u);
    EXPECT_EQ(Hierarchy.GetSubtreeSizes()[Hierarchy.GetSlot(A)], 3u);
    EXPECT_EQ(Hierarchy.GetSlot(A) + 1, Hierarchy.GetSlot(A1)) << "siblings keep their list order";
    EXPECT_EQ(Hierarchy.GetSlot(A1) + 1, Hierarchy.GetSlot(A2));
}

TEST(ECSTests, Hierarchy_ForEachDescendantVisitsParentsFirstAndSiblingsInOrder)
{
    ECS::FRegistry Registry{};

    const ECS::FEntity Top = Registry.Create();
    const ECS::FEntity Before = Registry.Create();
    const ECS::FEntity BeforeChild = Registry.Create();
    const ECS::FEntity Root = Registry.Create();
    const ECS::FEntity After = Registry.Create();
    const ECS::FEntity AfterChild = Registry.Create();
    const ECS::FEntity C = Registry.Create();
    const ECS::FEntity C3 = Registry.Create();
    const ECS::FEntity C1 = Registry.Create();
    const ECS::FEntity C2 = Registry.Create();
    const ECS::FEntity B = Registry.Create();
    const ECS::FEntity A = Registry.Create();
    const ECS::FEntity A2 = Registry.Create();
    const ECS::FEntity A1 = Registry.Create();
    const ECS::FEntity A1a = Registry.Create();

    Registry.AttachChild(Before, Top);
    Registry.AttachChild(Root, Top);
    Registry.AttachChild(After, Top);
    Registry.AttachChild(BeforeChild, Before);
    Registry.AttachChild(AfterChild, After);

    // Attached out of creation order and partly at the front, so only the sibling links give the expected order.
    Registry.AttachChild(C, Root);
    Registry.AttachChild(B, Root, 0);
    Registry.AttachChild(A, Root, 0);
    Registry.AttachChild(A2, A);
    Registry.AttachChild(A1, A, 0);
    Registry.AttachChild(A1a, A1);
    Registry.AttachChild(C1, C);
    Registry.AttachChild(C2, C);
    Registry.AttachChild(C3, C);

    TVector<ECS::FEntity> Visited;
    Registry.GetHierarchy().ForEachDescendant(Root, [&](ECS::FEntity Entity) { Visited.Add(Entity); });

    const TVector<ECS::FEntity> Expected = { A, A1, A1a, A2, B, C, C1, C2, C3 };
    ASSERT_EQ(Visited.Num(), Expected.Num()) << "Root, its siblings and their children are never visited";
    for (int32 Index = 0; Index < Expected.Num(); ++Index)
    {
        EXPECT_EQ(Visited[Index], Expected[Index]) << "at visit " << Index;
    }
}

TEST(ECSTests, Hierarchy_AttachRefusesACycle)
{
    ECS::FRegistry Registry{};

    const ECS::FEntity Parent = Registry.Create();
    const ECS::FEntity Child = Registry.Create();
    ASSERT_TRUE(Registry.AttachChild(Child, Parent));

    EXPECT_FALSE(Registry.AttachChild(Parent, Child));
    EXPECT_FALSE(Registry.AttachChild(Parent, Parent));
    EXPECT_EQ(Registry.GetHierarchy().GetParent(Parent), ECS::FEntity{ECS::NullEntity});
}

TEST(ECSTests, Hierarchy_DestroyOrphansChildrenUnlessCascading)
{
    {
        ECS::FRegistry Registry{};
        const ECS::FEntity Parent = Registry.Create();
        const ECS::FEntity Child = Registry.Create();
        Registry.AttachChild(Child, Parent);

        Registry.Destroy(Parent);
        EXPECT_TRUE(Registry.IsValid(Child));
        EXPECT_FALSE(Registry.GetHierarchy().IsLinked(Child));
        EXPECT_EQ(Registry.GetHierarchy().NumLinked(), 0u);
    }

    {
        ECS::FRegistry Registry{};
        Registry.SetDestroyDescendantsWithParent(true);

        const ECS::FEntity Root = Registry.Create();
        const ECS::FEntity Parent = Registry.Create();
        const ECS::FEntity Child = Registry.Create();
        const ECS::FEntity Sibling = Registry.Create();
        Registry.AttachChild(Parent, Root);
        Registry.AttachChild(Sibling, Root);
        Registry.AttachChild(Child, Parent);

        Registry.Destroy(Parent);
        EXPECT_FALSE(Registry.IsValid(Child));
        EXPECT_TRUE(Registry.IsValid(Sibling));
        EXPECT_EQ(Registry.GetHierarchy().GetChildCount(Root), 1u);
        EXPECT_EQ(Registry.GetHierarchy().GetFirstChild(Root), Sibling);
    }
}

TEST(ECSTests, PropagationComposesAMovedChildWithItsMovedRoot)
{
    ECS::FRegistry Registry{};

    const ECS::FEntity Root = Registry.Create();
    const ECS::FEntity Child = Registry.Create();
    const ECS::FEntity Grandchild = Registry.Create();
    Registry.Emplace<STransformComponent>(Root);
    Registry.Emplace<STransformComponent>(Child).Transform.SetLocation(FVector3(1.f, 0.f, 0.f));
    Registry.Emplace<STransformComponent>(Grandchild).Transform.SetLocation(FVector3(1.f, 0.f, 0.f));
    Registry.AttachChild(Child, Root);
    Registry.AttachChild(Grandchild, Child);

    ECS::Utils::PropagateTransforms(Registry);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Grandchild).Transform.GetLocation().x, 2.f);

    // Both ends move, and the grandchild must compose with the root's new world rather than its cached one.
    Registry.Get<STransformComponent>(Grandchild).Transform.SetLocation(FVector3(3.f, 0.f, 0.f));
    Registry.Get<STransformComponent>(Root).Transform.SetLocation(FVector3(100.f, 0.f, 0.f));
    ECS::Utils::PropagateTransforms(Registry);

    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Child).Transform.GetLocation().x, 101.f);
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Grandchild).Transform.GetLocation().x, 104.f);
    EXPECT_FALSE(ECS::Utils::HasUnpropagatedTransforms(Registry));
}

TEST(ECSTests, Hierarchy_SurvivesASaveAndLoad)
{
    ECS::FRegistry Source{};
    const ECS::FEntity Root = Source.Create();
    const ECS::FEntity A = Source.Create();
    const ECS::FEntity B = Source.Create();
    const ECS::FEntity Leaf = Source.Create();
    for (const ECS::FEntity E : { Root, A, B, Leaf })
    {
        Source.Emplace<STransformComponent>(E);
    }
    Source.AttachChild(A, Root);
    Source.AttachChild(B, Root, 0);
    Source.AttachChild(Leaf, A);

    TVector<uint8> Bytes;
    {
        FMemoryWriter Writer(Bytes);
        ASSERT_TRUE(ECS::Utils::SerializeRegistry(Writer, Source));
    }

    ECS::FRegistry Loaded{};
    {
        FMemoryReader Reader(Bytes);
        ASSERT_TRUE(ECS::Utils::SerializeRegistry(Reader, Loaded));
    }

    const ECS::FHierarchy& Hierarchy = Loaded.GetHierarchy();
    EXPECT_EQ(Hierarchy.NumLinked(), 4u);
    EXPECT_EQ(Hierarchy.GetParent(A), Root);
    EXPECT_EQ(Hierarchy.GetParent(Leaf), A);
    EXPECT_EQ(Hierarchy.GetChildCount(Root), 2u);
    EXPECT_EQ(Hierarchy.GetFirstChild(Root), B) << "sibling order is part of the saved links";
    EXPECT_EQ(Hierarchy.GetNextSibling(B), A);
    EXPECT_TRUE(Hierarchy.IsLinked(Leaf));

    Hierarchy.EnsureOrder();
    EXPECT_EQ(Hierarchy.GetSubtreeSizes()[Hierarchy.GetSlot(Root)], 4u);
}

TEST(ECSTests, Hierarchy_LoadsTheLegacyRelationshipLayout)
{
    const ECS::FEntity Root(0, 0), A(1, 0), B(2, 0);

    // Children listed after their parent's First, as the removed component saved them, with B ahead of A.
    struct FLegacyEntity { ECS::FEntity Self, First, Prev, Next, Parent; size_t Children; };
    const FLegacyEntity Legacy[] = {
        { A,    ECS::NullEntity, B,               ECS::NullEntity, Root, 0 },
        { Root, B,               ECS::NullEntity, ECS::NullEntity, ECS::NullEntity, 2 },
        { B,    ECS::NullEntity, ECS::NullEntity, A,               Root, 0 },
    };

    TVector<uint8> Bytes;
    {
        FMemoryWriter MemoryWriter(Bytes);
        FArchive& Writer = MemoryWriter;
        int32 Count = 3;
        Writer << Count;
        for (FLegacyEntity Entry : Legacy)
        {
            const int64 SizePos = Writer.Tell();
            int64 Size = 0;
            Writer << Size;
            const int64 Start = Writer.Tell();

            bool bHasRelationship = true;
            size_t NumComponents = 0;
            Writer << Entry.Self << bHasRelationship << Entry.Children << Entry.First << Entry.Prev << Entry.Next << Entry.Parent << NumComponents;

            const int64 End = Writer.Tell();
            Size = End - Start;
            Writer.Seek(SizePos);
            Writer << Size;
            Writer.Seek(End);
        }
    }

    ECS::FRegistry Loaded{};
    {
        FMemoryReader Reader(Bytes);
        Reader.SetFileVersion((int32)ELuminaEngineVersion::PACKAGE_NAME_TABLE);
        ASSERT_TRUE(ECS::Utils::SerializeRegistry(Reader, Loaded));
    }

    const ECS::FHierarchy& Hierarchy = Loaded.GetHierarchy();
    EXPECT_EQ(Hierarchy.GetParent(A), Root);
    EXPECT_EQ(Hierarchy.GetParent(B), Root);
    EXPECT_EQ(Hierarchy.GetChildCount(Root), 2u);
    EXPECT_EQ(Hierarchy.GetFirstChild(Root), B) << "the saved sibling chain decides the order, not the file order";
    EXPECT_EQ(Hierarchy.GetNextSibling(B), A);
}

TEST(ECSTests, MaxLiveIndexSkipsTombstones)
{
    ECS::FRegistry Registry{};
    TVector<ECS::FEntity> Entities;
    for (int32 i = 0; i < 21; ++i)
    {
        Entities.Add(Registry.Create());
        Registry.Emplace<STransformComponent>(Entities.Last());
    }

    const ECS::FSparseSet* Pool = Registry.FindStorage<STransformComponent>().GetSet();
    ASSERT_NE(Pool, nullptr);
    EXPECT_EQ(Pool->MaxLiveIndex(), Entities.Last().GetIndex());

    // The removed slot stays in the dense array as a tombstone whose index bits link the free list.
    Registry.Remove<STransformComponent>(Entities.Last());
    Registry.Remove<STransformComponent>(Entities[7]);
    EXPECT_EQ(Pool->MaxLiveIndex(), Entities[19].GetIndex());

    for (const ECS::FEntity Entity : Entities)
    {
        Registry.Remove<STransformComponent>(Entity);
    }
    EXPECT_EQ(Pool->MaxLiveIndex(), 0u);
}

// Each reader keeps its own cursor, as a Bevy system keeps its last run, so two readers both see one move and neither sees it twice.
TEST(ECSTests, ChangedTransformsAreReadAgainstEachReadersOwnCursor)
{
    ECS::FRegistry Registry{};
    const ECS::FEntity Moved = Registry.Create();
    const ECS::FEntity Still = Registry.Create();
    Registry.Emplace<STransformComponent>(Moved);
    Registry.Emplace<STransformComponent>(Still);

    ECS::FChangeCursor Renderer;
    ECS::FChangeCursor Physics;
    const ECS::FSparseSet& Pool = *Registry.FindStorage(ECS::GetComponentTypeID<STransformComponent>());
    TVector<ECS::FEntity> Seen;
    Pool.CollectChangedSince(Renderer.Advance(), Seen);
    Pool.CollectChangedSince(Physics.Advance(), Seen);

    Registry.Get<STransformComponent>(Moved).SetLocation(FVector3(1.0f, 0.0f, 0.0f));

    Pool.CollectChangedSince(Renderer.Advance(), Seen);
    ASSERT_EQ(Seen.Num(), 1);
    EXPECT_EQ(Seen[0], Moved);
    Pool.CollectChangedSince(Renderer.Advance(), Seen);
    EXPECT_TRUE(Seen.IsEmpty()) << "a reader never sees a stamp twice";

    Pool.CollectChangedSince(Physics.Advance(), Seen);
    ASSERT_EQ(Seen.Num(), 1) << "another reader still sees it once";
    EXPECT_EQ(Seen[0], Moved);
}

// Const access never stamps, mutable access always does, the split Bevy draws between &T and Mut<T>.
TEST(ECSTests, OnlyMutableTransformAccessCountsAsAChange)
{
    ECS::FRegistry Registry{};
    const ECS::FEntity Entity = Registry.Create();
    Registry.Emplace<STransformComponent>(Entity);

    ECS::FChangeCursor Cursor;
    const ECS::FSparseSet& Pool = *Registry.FindStorage(ECS::GetComponentTypeID<STransformComponent>());
    TVector<ECS::FEntity> Seen;
    Pool.CollectChangedSince(Cursor.Advance(), Seen);

    (void)Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity).GetLocation();
    (void)Registry.GetStorage<STransformComponent>().Read(Entity).GetLocation();
    (void)std::as_const(Registry).Get<STransformComponent>(Entity).GetLocation();
    Registry.View<ECS::Read<STransformComponent>>().ForEach([](ECS::FEntity, const STransformComponent&) {});
    Pool.CollectChangedSince(Cursor.Advance(), Seen);
    EXPECT_TRUE(Seen.IsEmpty());

    Registry.Get<STransformComponent>(Entity).SetLocation(FVector3(2.0f, 0.0f, 0.0f));
    Pool.CollectChangedSince(Cursor.Advance(), Seen);
    EXPECT_EQ(Seen.Num(), 1);
}

// The propagation writes like Bevy's set_if_neq, and SetEntityLocalTransformIfChanged gives gameplay the same, so re-asserting a pose stamps nothing.
TEST(ECSTests, PropagationStampsOnlyTheWorldTransformsThatChanged)
{
    ECS::FRegistry Registry{};
    const ECS::FEntity Root = Registry.Create();
    const ECS::FEntity Child = Registry.Create();
    Registry.Emplace<STransformComponent>(Root);
    Registry.Emplace<STransformComponent>(Child);
    Registry.AttachChild(Child, Root);
    ECS::Utils::PropagateTransforms(Registry);

    ECS::FChangeCursor Cursor;
    const ECS::FSparseSet& Pool = *Registry.FindStorage(ECS::GetComponentTypeID<SGlobalTransformComponent>());
    const ECS::FSparseSet& Locals = *Registry.FindStorage(ECS::GetComponentTypeID<STransformComponent>());
    TVector<ECS::FEntity> Seen;
    Pool.CollectChangedSince(Cursor.Advance(), Seen);

    // The child never moved itself, so its local stays unstamped and only the propagation stamps its global transform.
    const uint32 BeforeMove = ECS::FSparseSet::GetChangeTick();
    Registry.Get<STransformComponent>(Root).SetLocation(FVector3(5.0f, 0.0f, 0.0f));
    ECS::Utils::PropagateTransforms(Registry);
    Pool.CollectChangedSince(Cursor.Advance(), Seen);
    EXPECT_TRUE(Algo::Contains(Seen, Root));
    EXPECT_TRUE(Algo::Contains(Seen, Child));
    EXPECT_FALSE(Locals.HasChangedSince(Child, BeforeMove));
    EXPECT_FLOAT_EQ(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Child).GetLocation().x, 5.0f);

    ECS::Utils::PropagateTransforms(Registry);
    EXPECT_FALSE(ECS::Utils::SetEntityLocalTransformIfChanged(Registry, Root, Registry.Get<ECS::Read<STransformComponent>>(Root).Transform));
    ECS::Utils::PropagateTransforms(Registry);
    Pool.CollectChangedSince(Cursor.Advance(), Seen);
    EXPECT_TRUE(Seen.IsEmpty());
    EXPECT_FALSE(ECS::Utils::HasUnpropagatedTransforms(Registry));
}

// A hoisted probe holds the sparse page count, so a table that grows in place still has to move the layout epoch.
TEST(ECSTests, LayoutEpochMovesWheneverTheSparsePageCountGrows)
{
    struct FSparsePageProbe
    {
        int32 Value = 0;
    };

    ECS::FRegistry Registry;
    Registry.Emplace<FSparsePageProbe>(Registry.Create());
    const ECS::FSparseSet& Pool = *Registry.FindStorage(ECS::GetComponentTypeID<FSparsePageProbe>());

    constexpr uint32 kPagesToGrow = 12;
    uint32 SeenEpoch = *Pool.GetLayoutEpoch();
    size_t SeenPages = Pool.MakeProbe().PageCount;
    for (uint32 Index = 1; Index < ECS::FSparseSet::SparsePageSize * kPagesToGrow; ++Index)
    {
        const ECS::FEntity Entity = Registry.Create();
        if (Entity.GetIndex() % ECS::FSparseSet::SparsePageSize != 0)
        {
            continue;
        }
        Registry.Emplace<FSparsePageProbe>(Entity);
        ASSERT_NE(Pool.MakeProbe().PageCount, SeenPages);
        EXPECT_NE(*Pool.GetLayoutEpoch(), SeenEpoch) << "page count " << Pool.MakeProbe().PageCount;
        EXPECT_TRUE(Pool.MakeRowProbe().FindLiveDense(Entity) != ECS::FRowProbe::InvalidDense);
        SeenEpoch = *Pool.GetLayoutEpoch();
        SeenPages = Pool.MakeProbe().PageCount;
    }
}
