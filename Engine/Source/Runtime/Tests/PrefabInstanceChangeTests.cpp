#include <gtest/gtest.h>

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Assets/AssetTypes/Prefabs/PrefabOverrideTestTypes.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/ObjectArchiver.h"
#include "GUID/GUID.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/VisibilityComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/TransformUtils.h"
#include "World/World.h"

using namespace Lumina;

namespace
{
    ECS::FEntity AddPart(CPrefab& Prefab, const char* ID, ECS::FEntity Parent, const FVector3& Location = FVector3(0.0f))
    {
        const ECS::FEntity Entity = Prefab.Registry.Create();
        Prefab.Registry.Emplace<SPrefabComponent>(Entity).StableID = FName(ID);
        Prefab.Registry.Emplace<SNameComponent>(Entity).Name = FName(ID);
        Prefab.Registry.Emplace<STransformComponent>(Entity).SetLocation(Location);
        if (Parent != ECS::NullEntity)
        {
            ECS::Utils::ReparentEntity(Prefab.Registry, Entity, Parent, false);
        }
        return Entity;
    }

    // A crate of a base, a lid that links to the base and a hinge on the lid, placed twice.
    class PrefabInstanceChangeTest : public testing::Test
    {
    protected:

        void SetUp() override
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Prefab = NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient);

            const ECS::FEntity Base = AddPart(*Prefab, "Base", ECS::NullEntity);
            const ECS::FEntity Lid = AddPart(*Prefab, "Lid", Base, FVector3(0.0f, 1.0f, 0.0f));
            AddPart(*Prefab, "Hinge", Lid, FVector3(0.5f, 0.0f, 0.0f));
            SPrefabLinkTestComponent& Link = Prefab->Registry.Emplace<SPrefabLinkTestComponent>(Lid);
            Link.Target = Base;
            Link.Value = 1;

            First = Prefab->Instantiate(World.Get(), FTransform(FVector3(5.0f, 0.0f, 0.0f)));
            Second = Prefab->Instantiate(World.Get(), FTransform(FVector3(-5.0f, 0.0f, 0.0f)));
            ASSERT_TRUE(Registry().IsValid(First));
            ASSERT_TRUE(Registry().IsValid(Second));
        }

        ECS::FRegistry& Registry() { return World->GetEntityRegistry(); }

        ECS::FEntity Part(ECS::FEntity Root, const char* ID)
        {
            ECS::FEntity Found = ECS::NullEntity;
            auto Check = [&](ECS::FEntity Entity)
            {
                const SPrefabInstanceComponent* Node = Registry().TryGet<SPrefabInstanceComponent>(Entity);
                Found = Node != nullptr && Node->StableID == FName(ID) ? Entity : Found;
            };
            Check(Root);
            Registry().GetHierarchy().ForEachDescendant(Root, Check);
            return Found;
        }

        void SetValue(ECS::FEntity Root, int32 Value)
        {
            const ECS::FEntity Lid = Part(Root, "Lid");
            Registry().Get<SPrefabLinkTestComponent>(Lid).Value = Value;
            CPrefab::RecaptureComponentOverrides(Registry(), Lid, SPrefabLinkTestComponent::StaticStruct());
        }

        void RemovePart(ECS::FEntity Root, const char* ID)
        {
            const ECS::FEntity Doomed = Part(Root, ID);
            CPrefab::NoteEntitiesRemoved(Registry(), { Doomed });
            World->DestroyEntity(Doomed);
        }

        TVector<FPrefabInstanceChange> Changes(ECS::FEntity Root) { return CPrefab::CollectInstanceChanges(Registry(), Root); }

        TVector<FString> Described(ECS::FEntity Root)
        {
            TVector<FString> Out;
            for (const FPrefabInstanceChange& Change : Changes(Root))
            {
                Out.Add(CPrefab::DescribeInstanceChange(Registry(), Root, Change));
            }
            return Out;
        }

        void ApplyAll(ECS::FEntity Root)
        {
            Prefab->CapturePreCommitState();
            Prefab->ApplyInstanceChanges(World.Get(), Root, Changes(Root));
            CPrefab::RefreshAllInstancesInWorld(World.Get());
            Prefab->ClearPreCommitState();
        }

        FVector3 LocalOf(ECS::FRegistry& Owner, ECS::FEntity Entity) { return Owner.Get<ECS::Read<STransformComponent>>(Entity).GetLocation(); }

        TStrongObjectPtr<CWorld>  World;
        TStrongObjectPtr<CPrefab> Prefab;
        ECS::FEntity              First = ECS::NullEntity;
        ECS::FEntity              Second = ECS::NullEntity;
    };
}

TEST_F(PrefabInstanceChangeTest, AFreshCopyChangesNothing)
{
    EXPECT_TRUE(Changes(First).IsEmpty()) << "its name and placement are the level's";

    Registry().Get<SNameComponent>(First).Name = FName("Renamed");
    Registry().Get<STransformComponent>(First).SetLocation(FVector3(9.0f, 9.0f, 9.0f));
    CPrefab::RecaptureComponentOverrides(Registry(), First, SNameComponent::StaticStruct());
    EXPECT_TRUE(Changes(First).IsEmpty());
}

TEST_F(PrefabInstanceChangeTest, EveryKindOfChangeIsListedInWords)
{
    const ECS::FEntity Lid = Part(First, "Lid");
    SetValue(First, 7);
    Registry().Get<STransformComponent>(Lid).SetLocation(FVector3(0.0f, 3.0f, 0.0f));
    Registry().Emplace<SVisibilityComponent>(Lid);
    CPrefab::NoteComponentAdded(Registry(), Lid, SVisibilityComponent::StaticStruct());
    RemovePart(First, "Hinge");
    const ECS::FEntity Handle = World->ConstructEntity(FName("Handle"));
    ECS::Utils::ReparentEntity(Registry(), Handle, Lid);

    const TVector<FString> Expected = {
        "Lid moved",
        "Lid: Visibility added",
        "Lid: Prefab Link Test, Value",
        "Handle added",
        "Hinge removed",
    };
    const TVector<FString> Listed = Described(First);
    EXPECT_EQ(Listed.Num(), Expected.Num());
    for (const FString& Line : Expected)
    {
        EXPECT_TRUE(Algo::Contains(Listed, Line)) << *Line;
    }
    EXPECT_TRUE(Changes(Second).IsEmpty()) << "the other copy is untouched";
}

TEST_F(PrefabInstanceChangeTest, OneRemovedSubtreeIsOneChange)
{
    RemovePart(First, "Lid");
    EXPECT_EQ(Described(First), TVector<FString>{ "Lid removed" });
}

TEST_F(PrefabInstanceChangeTest, RevertPutsEverythingBackButKeepsAddedEntities)
{
    const ECS::FEntity Lid = Part(First, "Lid");
    SetValue(First, 7);
    Registry().Get<STransformComponent>(Lid).SetLocation(FVector3(0.0f, 3.0f, 0.0f));
    Registry().Emplace<SVisibilityComponent>(Lid);
    CPrefab::NoteComponentAdded(Registry(), Lid, SVisibilityComponent::StaticStruct());
    RemovePart(First, "Hinge");
    const ECS::FEntity Handle = World->ConstructEntity(FName("Handle"));
    ECS::Utils::ReparentEntity(Registry(), Handle, Lid);

    CPrefab::RevertInstanceChanges(World.Get(), First, Changes(First));

    EXPECT_EQ(Described(First), TVector<FString>{ "Handle added" });
    EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(Lid).Value, 1);
    EXPECT_EQ(LocalOf(Registry(), Lid), FVector3(0.0f, 1.0f, 0.0f));
    EXPECT_FALSE(Registry().HasAny<SVisibilityComponent>(Lid));
    EXPECT_TRUE(Registry().IsValid(Part(First, "Hinge"))) << "the removed part comes back";
    EXPECT_TRUE(Registry().IsValid(Handle));
    EXPECT_EQ(LocalOf(Registry(), First), FVector3(5.0f, 0.0f, 0.0f)) << "the copy stays where it was placed";
}

TEST_F(PrefabInstanceChangeTest, RevertingOneChangeKeepsTheOthers)
{
    SetValue(First, 7);
    RemovePart(First, "Hinge");

    const TVector<FPrefabInstanceChange> All = Changes(First);
    ASSERT_EQ(All.Num(), 2);
    TVector<FPrefabInstanceChange> OnlyRemoval;
    for (const FPrefabInstanceChange& Change : All)
    {
        if (Change.Kind == EPrefabInstanceChange::EntityRemoved)
        {
            OnlyRemoval.Add(Change);
        }
    }
    CPrefab::RevertInstanceChanges(World.Get(), First, OnlyRemoval);

    EXPECT_TRUE(Registry().IsValid(Part(First, "Hinge")));
    EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(Part(First, "Lid")).Value, 7);
    EXPECT_EQ(Changes(First).Num(), 1);
}

TEST_F(PrefabInstanceChangeTest, ApplyWritesEveryKindIntoThePrefabAndTheOtherCopy)
{
    const ECS::FEntity Lid = Part(First, "Lid");
    SetValue(First, 7);
    Registry().Get<STransformComponent>(Lid).SetLocation(FVector3(0.0f, 3.0f, 0.0f));
    Registry().Emplace<SVisibilityComponent>(Lid).Visibility = EVisibility::Hidden;
    CPrefab::NoteComponentAdded(Registry(), Lid, SVisibilityComponent::StaticStruct());
    RemovePart(First, "Hinge");
    const ECS::FEntity Handle = World->ConstructEntity(FName("Handle"));
    ECS::Utils::ReparentEntity(Registry(), Handle, Lid);
    Registry().Emplace<SPrefabLinkTestComponent>(Handle).Target = Lid;
    const FVector3 HandleLocal = LocalOf(Registry(), Handle);

    ApplyAll(First);

    EXPECT_TRUE(Changes(First).IsEmpty()) << "what the copy changed is now the prefab's";
    EXPECT_TRUE(Changes(Second).IsEmpty());

    const ECS::FEntity PrefabLid = Prefab->FindEntityByStableID("Lid");
    EXPECT_EQ(Prefab->Registry.Get<SPrefabLinkTestComponent>(PrefabLid).Value, 7);
    EXPECT_EQ(Prefab->FindEntityByStableID("Hinge"), ECS::NullEntity);

    const ECS::FEntity OtherLid = Part(Second, "Lid");
    EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(OtherLid).Value, 7);
    EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(OtherLid).Target, Second) << "its link still names its own base";
    EXPECT_EQ(LocalOf(Registry(), OtherLid), FVector3(0.0f, 3.0f, 0.0f)) << "the other copy's lid follows the move";
    ASSERT_TRUE(Registry().HasAny<SVisibilityComponent>(OtherLid));
    EXPECT_FALSE(Registry().IsValid(Part(Second, "Hinge")));

    // The added entity is now a part of both copies, with its handle naming that copy's own lid.
    ASSERT_TRUE(Registry().IsValid(Handle));
    const SPrefabInstanceComponent* HandleNode = Registry().TryGet<SPrefabInstanceComponent>(Handle);
    ASSERT_NE(HandleNode, nullptr);
    const ECS::FEntity OtherHandle = Part(Second, *HandleNode->StableID);
    ASSERT_TRUE(Registry().IsValid(OtherHandle));
    EXPECT_EQ(Registry().GetHierarchy().GetParent(OtherHandle), OtherLid);
    EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(OtherHandle).Target, OtherLid);
    EXPECT_EQ(LocalOf(Registry(), OtherHandle), HandleLocal);

    EXPECT_EQ(LocalOf(Registry(), First), FVector3(5.0f, 0.0f, 0.0f));
    EXPECT_EQ(LocalOf(Registry(), Second), FVector3(-5.0f, 0.0f, 0.0f));
}

TEST_F(PrefabInstanceChangeTest, AListIsChangedAppliedAndRevertedOneItemAtATime)
{
    auto NumbersOf = [&](ECS::FEntity Root) -> TVector<int32>& { return Registry().Get<SPrefabLinkTestComponent>(Part(Root, "Lid")).Numbers; };
    TVector<int32>& Authored = Prefab->Registry.Get<SPrefabLinkTestComponent>(Prefab->FindEntityByStableID("Lid")).Numbers;
    Authored = { 1, 2 };
    CPrefab::RefreshAllInstancesInWorld(World.Get());

    NumbersOf(First) = { 10, 2, 30, 40 };
    CPrefab::RecaptureComponentOverrides(Registry(), Part(First, "Lid"), SPrefabLinkTestComponent::StaticStruct());
    EXPECT_EQ(Described(First), (TVector<FString>{ "Lid: Prefab Link Test, Numbers / Item Count", "Lid: Prefab Link Test, Numbers [0]" }));

    Prefab->RevertInstanceChanges(World.Get(), First, { Changes(First)[1] });
    EXPECT_EQ(NumbersOf(First), (TVector<int32>{ 1, 2, 30, 40 }));

    Prefab->ApplyInstanceChanges(World.Get(), First, { Changes(First)[0] });
    CPrefab::RefreshAllInstancesInWorld(World.Get());
    EXPECT_EQ(Authored, (TVector<int32>{ 1, 2, 30, 40 }));
    EXPECT_EQ(NumbersOf(Second), Authored);
    EXPECT_TRUE(Changes(First).IsEmpty());

    // With nothing left recorded for them, the items it once added follow the prefab like the rest.
    Authored = { 7, 8, 9, 10, 11 };
    CPrefab::RefreshAllInstancesInWorld(World.Get());
    EXPECT_EQ(NumbersOf(First), Authored);
}

TEST_F(PrefabInstanceChangeTest, AChangedItemIsForgottenOnceThePrefabDropsIt)
{
    TVector<int32>& Authored = Prefab->Registry.Get<SPrefabLinkTestComponent>(Prefab->FindEntityByStableID("Lid")).Numbers;
    Authored = { 1, 2, 3 };
    CPrefab::RefreshAllInstancesInWorld(World.Get());
    const ECS::FEntity Lid = Part(First, "Lid");
    Registry().Get<SPrefabLinkTestComponent>(Lid).Numbers[2] = 30;
    CPrefab::RecaptureComponentOverrides(Registry(), Lid, SPrefabLinkTestComponent::StaticStruct());

    for (const TVector<int32>& Next : { TVector<int32>{ 1 }, TVector<int32>{ 4, 5, 6 }, TVector<int32>{ 7, 8, 9 } })
    {
        Authored = Next;
        CPrefab::RefreshAllInstancesInWorld(World.Get());
        EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(Lid).Numbers, Next);
    }
}

TEST_F(PrefabInstanceChangeTest, ApplyLeavesTheOtherCopysOwnChangeAlone)
{
    SetValue(First, 7);
    SetValue(Second, 9);
    ApplyAll(First);

    EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(Part(Second, "Lid")).Value, 9);
    EXPECT_EQ(Changes(Second).Num(), 1);
}

// A level that was closed while the prefab changed still tells a part nobody moved from one that was.
TEST_F(PrefabInstanceChangeTest, AnUntouchedPartFollowsAMoveMadeWhileItsLevelWasClosed)
{
    Registry().Get<STransformComponent>(Part(Second, "Lid")).SetLocation(FVector3(0.0f, 8.0f, 0.0f));

    Prefab->Registry.Get<STransformComponent>(Prefab->FindEntityByStableID("Lid")).SetLocation(FVector3(0.0f, 2.0f, 0.0f));
    Prefab->MarkRegistryChanged();
    CPrefab::RefreshAllInstancesInWorld(World.Get());

    EXPECT_EQ(LocalOf(Registry(), Part(First, "Lid")), FVector3(0.0f, 2.0f, 0.0f));
    EXPECT_EQ(LocalOf(Registry(), Part(Second, "Lid")), FVector3(0.0f, 8.0f, 0.0f)) << "a moved part stays put";
    EXPECT_TRUE(Changes(First).IsEmpty());
    EXPECT_EQ(Described(Second), TVector<FString>{ "Lid moved" });
}

TEST_F(PrefabInstanceChangeTest, CapturingACopyKeepsThePrefabsOwnNameAndOrigin)
{
    Registry().Get<SNameComponent>(First).Name = FName("CrateByTheDoor");
    Prefab->CaptureFromWorld(World.Get(), First, true);

    const ECS::FEntity Base = Prefab->FindEntityByStableID("Base");
    ASSERT_NE(Base, ECS::NullEntity);
    EXPECT_EQ(Prefab->Registry.Get<SNameComponent>(Base).Name, FName("Base"));
    EXPECT_EQ(LocalOf(Prefab->Registry, Base), FVector3(0.0f));
    EXPECT_EQ(Registry().Get<SNameComponent>(First).Name, FName("CrateByTheDoor"));
}

TEST_F(PrefabInstanceChangeTest, ACopySavedAsAVariantKeepsFollowingTheParent)
{
    SetValue(First, 7);

    TStrongObjectPtr<CPrefab> Variant = NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    Variant->ParentPrefab = Prefab;
    Variant->Resolve();
    Variant->CaptureFromWorld(World.Get(), First, true);
    Variant->CaptureVariantDelta();
    Variant->Resolve();

    EXPECT_TRUE(Changes(First).IsEmpty()) << "its change is the variant's now";
    EXPECT_EQ(Registry().Get<SPrefabInstanceComponent>(First).SourcePrefab.Get(), Variant.Get());

    SPrefabLinkTestComponent& Authored = Prefab->Registry.Get<SPrefabLinkTestComponent>(Prefab->FindEntityByStableID("Lid"));
    Authored.Value = 20;
    Prefab->Registry.Get<STransformComponent>(Prefab->FindEntityByStableID("Hinge")).SetLocation(FVector3(0.9f, 0.0f, 0.0f));
    Prefab->MarkRegistryChanged();
    Variant->Resolve();
    CPrefab::RefreshAllInstancesInWorld(World.Get());

    EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(Part(First, "Lid")).Value, 7) << "the variant's own value holds";
    EXPECT_EQ(LocalOf(Registry(), Part(First, "Hinge")), FVector3(0.9f, 0.0f, 0.0f)) << "and the rest follows the parent";
}

TEST_F(PrefabInstanceChangeTest, RebuildingFindsEditsNobodyRecorded)
{
    const ECS::FEntity Lid = Part(First, "Lid");
    Registry().Get<SPrefabLinkTestComponent>(Lid).Value = 7;
    Registry().Emplace<SVisibilityComponent>(First);
    World->DestroyEntity(Part(First, "Hinge"));
    EXPECT_TRUE(Changes(First).IsEmpty());

    CPrefab::RebuildInstanceOverrides(Registry(), First);
    const TVector<FString> Expected = { "Lid: Prefab Link Test, Value", "Base: Visibility added", "Hinge removed" };
    const TVector<FString> Listed = Described(First);
    EXPECT_EQ(Listed.Num(), Expected.Num());
    for (const FString& Line : Expected)
    {
        EXPECT_TRUE(Algo::Contains(Listed, Line)) << *Line;
    }

    Prefab->RefreshInstance(World.Get(), First);
    EXPECT_EQ(Registry().Get<SPrefabLinkTestComponent>(Lid).Value, 7) << "and a refresh now keeps them";
}

TEST_F(PrefabInstanceChangeTest, WhatWasAttachedToADroppedPartKeepsItsShape)
{
    const ECS::FEntity Sign = World->ConstructEntity(FName("Sign"));
    const ECS::FEntity Nail = World->ConstructEntity(FName("Nail"));
    ECS::Utils::ReparentEntity(Registry(), Sign, Part(First, "Hinge"));
    ECS::Utils::ReparentEntity(Registry(), Nail, Sign);

    Prefab->Registry.Destroy(Prefab->FindEntityByStableID("Hinge"));
    Prefab->RefreshInstance(World.Get(), First);
    EXPECT_EQ(Registry().GetHierarchy().GetParent(Sign), First);
    EXPECT_EQ(Registry().GetHierarchy().GetParent(Nail), Sign);
}

TEST_F(PrefabInstanceChangeTest, ALightThePrefabGainsKeepsItsPlace)
{
    const TStrongObjectPtr<CPrefab> Lamp = NewObject<CPrefab>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    const ECS::FEntity Post = Lamp->Registry.Create();
    Lamp->Registry.Emplace<SPointLightComponent>(Post);
    Lamp->Registry.Emplace<SPrefabComponent>(Post).StableID = FName("Post");
    const ECS::FEntity Placed = Lamp->Instantiate(World.Get(), FTransform());

    const ECS::FEntity Bulb = AddPart(*Lamp, "Bulb", Post, FVector3(0.0f, 3.0f, 0.0f));
    Lamp->Registry.Emplace<SPointLightComponent>(Bulb);
    Lamp->RefreshInstance(World.Get(), Placed);
    ASSERT_NE(Part(Placed, "Bulb"), ECS::NullEntity);
    EXPECT_EQ(LocalOf(Registry(), Part(Placed, "Bulb")), FVector3(0.0f, 3.0f, 0.0f));
}

TEST_F(PrefabInstanceChangeTest, AnUndoSnapshotBringsTheOlderPrefabBack)
{
    TVector<uint8> Bytes;
    {
        FMemoryWriter Writer(Bytes);
        FObjectProxyArchiver Ar(Writer, false);
        Prefab->SerializeSnapshot(Ar);
    }

    RemovePart(First, "Hinge");
    SetValue(First, 7);
    ApplyAll(First);
    ASSERT_EQ(Prefab->FindEntityByStableID("Hinge"), ECS::NullEntity);

    FMemoryReader Reader(Bytes);
    FObjectProxyArchiver Ar(Reader, true);
    Prefab->SerializeSnapshot(Ar);
    EXPECT_NE(Prefab->FindEntityByStableID("Hinge"), ECS::NullEntity);
    EXPECT_EQ(Prefab->Registry.Get<SPrefabLinkTestComponent>(Prefab->FindEntityByStableID("Lid")).Value, 1);
}
