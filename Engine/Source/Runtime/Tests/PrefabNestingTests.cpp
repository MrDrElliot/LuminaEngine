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
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/TransformUtils.h"
#include "World/World.h"

using namespace Lumina;

namespace
{
    TStrongObjectPtr<CPrefab> NewPrefab(const char* Name)
    {
        return NewObject<CPrefab>(nullptr, FName(Name), FGuid::New(), OF_Transient);
    }

    ECS::FEntity AddNode(CPrefab& Prefab, const char* ID, ECS::FEntity Parent, int32 Value)
    {
        const ECS::FEntity Entity = Prefab.Registry.Create();
        Prefab.Registry.Emplace<SPrefabComponent>(Entity).StableID = FName(ID);
        Prefab.Registry.Emplace<SNameComponent>(Entity).Name = FName(ID);
        Prefab.Registry.Emplace<STransformComponent>(Entity);
        Prefab.Registry.Emplace<SPrefabLinkTestComponent>(Entity).Value = Value;
        if (Parent != ECS::NullEntity)
        {
            ECS::Utils::ReparentEntity(Prefab.Registry, Entity, Parent, false);
        }
        return Entity;
    }

    ECS::FEntity Named(const ECS::FRegistry& Registry, const char* Name, ECS::FEntity Under = ECS::NullEntity)
    {
        ECS::FEntity Found = ECS::NullEntity;
        Registry.FindView<ECS::Read<SNameComponent>>().ForEach([&](ECS::FEntity Entity, const SNameComponent& Node)
        {
            bool bInScope = Under == ECS::NullEntity;
            for (ECS::FEntity At = Entity; At != ECS::NullEntity && !bInScope; At = Registry.GetHierarchy().GetParent(At))
            {
                bInScope = At == Under;
            }
            Found = bInScope && Node.Name == FName(Name) ? Entity : Found;
        });
        return Found;
    }

    int32 CountNamed(const ECS::FRegistry& Registry, const char* Name)
    {
        int32 Count = 0;
        Registry.FindView<ECS::Read<SNameComponent>>().ForEach([&](ECS::FEntity, const SNameComponent& Node) { Count += Node.Name == FName(Name) ? 1 : 0; });
        return Count;
    }

    FName IDOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SPrefabComponent* Node = Registry.TryGet<SPrefabComponent>(Entity);
        return Node != nullptr ? Node->StableID : FName();
    }

    CPrefab* LinkOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SPrefabInstanceComponent* Link = Entity != ECS::NullEntity ? Registry.TryGet<SPrefabInstanceComponent>(Entity) : nullptr;
        return Link != nullptr ? Link->SourcePrefab.Get() : nullptr;
    }

    // A house of a wall with a door placed in it twice, built in a level the way Create Prefab does it.
    class PrefabNestingTest : public testing::Test
    {
    protected:

        void SetUp() override
        {
            RegisterPendingTypes();
            World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Door = NewPrefab("Door");
            House = NewPrefab("House");

            const ECS::FEntity Frame = AddNode(*Door, "Frame", ECS::NullEntity, 1);
            AddNode(*Door, "Handle", Frame, 2);

            const ECS::FEntity Wall = World->ConstructEntity(FName("Wall"));
            Registry().Emplace<SPrefabLinkTestComponent>(Wall);
            const ECS::FEntity Front = PlaceDoor(Wall, "Front");
            PlaceDoor(Wall, "Back");
            SetValue(Registry(), Named(Registry(), "Handle", Front), 20);

            House->CaptureFromWorld(World.Get(), Wall, true);
            Placed = Wall;
        }

        ECS::FRegistry& Registry() { return World->GetEntityRegistry(); }

        ECS::FEntity PlaceDoor(ECS::FEntity Parent, const char* Name)
        {
            const ECS::FEntity Root = Door->Instantiate(World.Get(), FTransform(), Parent);
            Registry().Get<SNameComponent>(Root).Name = FName(Name);
            CPrefab::RecaptureComponentOverrides(Registry(), Root, SNameComponent::StaticStruct());
            return Root;
        }

        void SetValue(ECS::FRegistry& Owner, ECS::FEntity Entity, int32 Value)
        {
            Owner.Get<SPrefabLinkTestComponent>(Entity).Value = Value;
            CPrefab::RecaptureComponentOverrides(Owner, Entity, SPrefabLinkTestComponent::StaticStruct());
        }

        int32 ValueOf(const ECS::FRegistry& Owner, ECS::FEntity Entity)
        {
            return Entity != ECS::NullEntity ? Owner.TryGet<SPrefabLinkTestComponent>(Entity)->Value : -1;
        }

        template<typename TFunc>
        void Edit(CPrefab& Prefab, TFunc&& Func)
        {
            Prefab.CapturePreCommitState();
            Func();
            Prefab.MarkRegistryChanged();
            Prefab.PropagateEdit();
            CPrefab::RefreshAllInstancesInWorld(World.Get());
        }

        TVector<uint8> Save(CPrefab& Prefab)
        {
            TVector<uint8> Bytes;
            FMemoryWriter Writer(Bytes);
            FObjectProxyArchiver Out(Writer, true);
            Prefab.Serialize(Out);
            return Bytes;
        }

        TStrongObjectPtr<CPrefab> Reload(CPrefab& Prefab) { return Load(Save(Prefab)); }

        TStrongObjectPtr<CPrefab> Load(const TVector<uint8>& Bytes)
        {
            TStrongObjectPtr<CPrefab> Copy = NewPrefab("Reloaded");
            FMemoryReader Reader(Bytes);
            FObjectProxyArchiver In(Reader, true);
            Copy->Serialize(In);
            Copy->PostLoad();
            return Copy;
        }

        TStrongObjectPtr<CWorld>  World;
        TStrongObjectPtr<CPrefab> Door;
        TStrongObjectPtr<CPrefab> House;
        ECS::FEntity              Placed = ECS::NullEntity;
    };
}

TEST_F(PrefabNestingTest, CapturingKeepsTheLinkOfEachPlacedPrefab)
{
    for (const char* Name : { "Front", "Back" })
    {
        const ECS::FEntity Root = Named(House->Registry, Name);
        ASSERT_NE(Root, ECS::NullEntity);
        EXPECT_EQ(LinkOf(House->Registry, Root), Door.Get());
        EXPECT_TRUE(House->Registry.Get<SPrefabInstanceComponent>(Root).bIsRoot);
        EXPECT_EQ(LinkOf(House->Registry, Named(House->Registry, "Handle", Root)), Door.Get());
    }
    EXPECT_EQ(LinkOf(House->Registry, Named(House->Registry, "Wall")), nullptr);
    EXPECT_TRUE(House->DependsOn(Door.Get()));
    EXPECT_FALSE(Door->DependsOn(House.Get()));

    THashSet<FName> Taken;
    House->Registry.View<SPrefabComponent>().ForEach([&](ECS::FEntity, const SPrefabComponent& Node) { EXPECT_TRUE(Taken.TryAdd(Node.StableID)); });
    EXPECT_EQ(Taken.Num(), 5);

    Registry().View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity Entity, const SPrefabInstanceComponent& Link)
    {
        EXPECT_EQ(Link.SourcePrefab.Get(), House.Get()) << "in the level every node belongs to the outermost prefab";
        EXPECT_EQ(Link.bIsRoot, Entity == Placed);
    });
}

TEST_F(PrefabNestingTest, AnEditToTheNestedPrefabReachesEveryPlacedHouse)
{
    const ECS::FEntity Second = House->Instantiate(World.Get(), FTransform());
    Edit(*Door, [&]
    {
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Frame")).Value = 11;
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Handle")).Value = 12;
        AddNode(*Door, "Lock", Named(Door->Registry, "Frame"), 13);
    });

    for (ECS::FEntity Root : { Placed, Second })
    {
        const ECS::FEntity Front = Named(Registry(), "Front", Root);
        const ECS::FEntity Back = Named(Registry(), "Back", Root);
        EXPECT_EQ(ValueOf(Registry(), Front), 11);
        EXPECT_EQ(ValueOf(Registry(), Back), 11);
        EXPECT_EQ(ValueOf(Registry(), Named(Registry(), "Handle", Front)), 20) << "the house changed this one";
        EXPECT_EQ(ValueOf(Registry(), Named(Registry(), "Handle", Back)), 12);
        EXPECT_EQ(ValueOf(Registry(), Named(Registry(), "Lock", Front)), 13);
        EXPECT_EQ(ValueOf(Registry(), Named(Registry(), "Lock", Back)), 13);
        EXPECT_TRUE(CPrefab::CollectInstanceChanges(Registry(), Root).IsEmpty());
    }

    Edit(*Door, [&] { Door->Registry.Destroy(Named(Door->Registry, "Lock")); });
    EXPECT_EQ(CountNamed(House->Registry, "Lock"), 0);
    EXPECT_EQ(CountNamed(Registry(), "Lock"), 0);
}

TEST_F(PrefabNestingTest, APlacedHousesOwnChangeOutlivesAnEditToTheDoor)
{
    const ECS::FEntity Handle = Named(Registry(), "Handle", Named(Registry(), "Back", Placed));
    SetValue(Registry(), Handle, 99);
    Edit(*Door, [&] { Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Handle")).Value = 12; });
    EXPECT_EQ(ValueOf(Registry(), Handle), 99);
    EXPECT_EQ(ValueOf(House->Registry, Named(House->Registry, "Handle", Named(House->Registry, "Back"))), 12);
}

TEST_F(PrefabNestingTest, ALoadedHouseCatchesUpWithADoorEditedWhileItWasClosed)
{
    AddNode(*Door, "Lock", Named(Door->Registry, "Frame"), 13);
    Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Handle")).Value = 12;
    Door->MarkRegistryChanged();

    const TStrongObjectPtr<CPrefab> Once = Reload(*House);
    const TStrongObjectPtr<CPrefab> Twice = Reload(*House);
    const ECS::FEntity Front = Named(Once->Registry, "Front");
    EXPECT_EQ(ValueOf(Once->Registry, Named(Once->Registry, "Handle", Front)), 20);
    EXPECT_EQ(ValueOf(Once->Registry, Named(Once->Registry, "Handle", Named(Once->Registry, "Back"))), 12);

    const FName LockID = IDOf(Once->Registry, Named(Once->Registry, "Lock", Front));
    EXPECT_FALSE(LockID.IsNone());
    EXPECT_EQ(LockID, IDOf(Twice->Registry, Named(Twice->Registry, "Lock", Named(Twice->Registry, "Front")))) << "placed copies match it by id";
    EXPECT_NE(LockID, IDOf(Once->Registry, Named(Once->Registry, "Lock", Named(Once->Registry, "Back"))));
}

TEST_F(PrefabNestingTest, AVariantOfTheHouseKeepsItsOwnDoorChanges)
{
    const TStrongObjectPtr<CPrefab> Variant = NewPrefab("Variant");
    Variant->ParentPrefab = House;
    Variant->Resolve();
    const ECS::FEntity Back = Named(Variant->Registry, "Back");
    ASSERT_EQ(LinkOf(Variant->Registry, Back), Door.Get());
    Variant->Registry.Get<SPrefabLinkTestComponent>(Named(Variant->Registry, "Handle", Back)).Value = 77;
    Variant->CaptureVariantDelta();
    Variant->Resolve();

    auto Handle = [&](const char* Side) { return ValueOf(Variant->Registry, Named(Variant->Registry, "Handle", Named(Variant->Registry, Side))); };
    EXPECT_EQ(Handle("Back"), 77);
    EXPECT_EQ(Handle("Front"), 20);

    Edit(*Door, [&]
    {
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Handle")).Value = 12;
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Frame")).Value = 11;
    });
    EXPECT_EQ(Handle("Back"), 77);
    EXPECT_EQ(Handle("Front"), 20);
    EXPECT_EQ(ValueOf(Variant->Registry, Named(Variant->Registry, "Back")), 11);

    const TStrongObjectPtr<CPrefab> Loaded = Reload(*Variant);
    EXPECT_EQ(ValueOf(Loaded->Registry, Named(Loaded->Registry, "Handle", Named(Loaded->Registry, "Back"))), 77);
    EXPECT_EQ(LinkOf(Loaded->Registry, Named(Loaded->Registry, "Back")), Door.Get());
}

TEST_F(PrefabNestingTest, AVariantCanNestAPrefabItsParentDoesNot)
{
    const TStrongObjectPtr<CPrefab> Variant = NewPrefab("Variant");
    Variant->ParentPrefab = House;
    Variant->Resolve();

    THashMap<ECS::FEntity, ECS::FEntity> Map;
    const ECS::FEntity Hatch = PlaceDoor(ECS::NullEntity, "Hatch");
    SetValue(Registry(), Named(Registry(), "Handle", Hatch), 55);
    TVector<ECS::FEntity> Copied = { Hatch, Named(Registry(), "Handle", Hatch) };
    ECS::Utils::CopyEntities(Registry(), Variant->Registry, Map, &Copied);
    ECS::Utils::ReparentEntity(Variant->Registry, Map[Hatch], Named(Variant->Registry, "Wall"), false);
    Variant->Registry.Emplace<SPrefabComponent>(Map[Hatch]).StableID = FName("HatchNode");
    Variant->Registry.Emplace<SPrefabComponent>(Map[Copied[1]]).StableID = FName("Unsettled");
    Variant->SettleNestedCopies(Variant->Registry);
    Variant->CaptureVariantDelta();
    Variant->Resolve();

    Edit(*Door, [&]
    {
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Frame")).Value = 11;
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Handle")).Value = 12;
        AddNode(*Door, "Lock", Named(Door->Registry, "Frame"), 13);
    });

    const TStrongObjectPtr<CPrefab> Loaded = Reload(*Variant);
    for (const CPrefab* Each : { Variant.Get(), Loaded.Get() })
    {
        const ECS::FEntity Root = Named(Each->Registry, "Hatch");
        ASSERT_NE(Root, ECS::NullEntity);
        EXPECT_EQ(LinkOf(Each->Registry, Root), Door.Get());
        EXPECT_EQ(ValueOf(Each->Registry, Root), 11);
        EXPECT_EQ(ValueOf(Each->Registry, Named(Each->Registry, "Handle", Root)), 55);
        EXPECT_EQ(ValueOf(Each->Registry, Named(Each->Registry, "Lock", Root)), 13);
        EXPECT_EQ(CountNamed(Each->Registry, "Lock"), 3);
    }
    EXPECT_EQ(IDOf(Loaded->Registry, Named(Loaded->Registry, "Lock", Named(Loaded->Registry, "Hatch"))),
        IDOf(Variant->Registry, Named(Variant->Registry, "Lock", Named(Variant->Registry, "Hatch"))));
}

TEST_F(PrefabNestingTest, NestingGoesAsDeepAsItIsPlaced)
{
    const TStrongObjectPtr<CPrefab> Street = NewPrefab("Street");
    const ECS::FEntity Road = World->ConstructEntity(FName("Road"));
    House->Instantiate(World.Get(), FTransform(), Road);
    House->Instantiate(World.Get(), FTransform(), Road);
    Street->CaptureFromWorld(World.Get(), Road, true);
    EXPECT_EQ(CountNamed(Street->Registry, "Handle"), 4);
    EXPECT_TRUE(Street->DependsOn(Door.Get()));

    Edit(*Door, [&]
    {
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Frame")).Value = 11;
        AddNode(*Door, "Lock", Named(Door->Registry, "Frame"), 13);
    });
    EXPECT_EQ(CountNamed(Street->Registry, "Lock"), 4);
    EXPECT_EQ(ValueOf(Registry(), Named(Registry(), "Back", Road)), 11);
    EXPECT_NE(Named(Registry(), "Lock", Road), ECS::NullEntity);
}

TEST_F(PrefabNestingTest, APrefabCannotEndUpInsideItself)
{
    const ECS::FEntity Shed = World->ConstructEntity(FName("Shed"));
    House->Instantiate(World.Get(), FTransform(), Shed);
    PlaceDoor(Shed, "Side");
    Door->CaptureFromWorld(World.Get(), Shed, false);

    EXPECT_FALSE(Door->DependsOn(House.Get()));
    EXPECT_EQ(LinkOf(Door->Registry, Named(Door->Registry, "Wall")), nullptr) << "a house holds doors, so in a door it is plain";
    EXPECT_EQ(LinkOf(Door->Registry, Named(Door->Registry, "Side")), nullptr);
}

TEST_F(PrefabNestingTest, AMissingNestedPrefabLeavesItsEntitiesBehind)
{
    House->Registry.View<SPrefabInstanceComponent>().ForEach([](ECS::FEntity, SPrefabInstanceComponent& Link) { Link.SourcePrefab = nullptr; });
    House->Resolve();
    EXPECT_EQ(CountNamed(House->Registry, "Handle"), 2);
    EXPECT_TRUE(House->Registry.View<SPrefabInstanceComponent>().IsEmpty());
    EXPECT_TRUE(House->Registry.View<SPrefabOverrideComponent>().IsEmpty());
}

TEST_F(PrefabNestingTest, ApplyingAChangeInsideTheDoorLeavesItsLinkAlone)
{
    const ECS::FEntity Second = House->Instantiate(World.Get(), FTransform());
    SetValue(Registry(), Named(Registry(), "Handle", Named(Registry(), "Back", Placed)), 42);

    House->CapturePreCommitState();
    House->ApplyInstanceChanges(World.Get(), Placed, CPrefab::CollectInstanceChanges(Registry(), Placed));
    House->PropagateEdit();
    CPrefab::RefreshAllInstancesInWorld(World.Get());

    const ECS::FEntity Handle = Named(House->Registry, "Handle", Named(House->Registry, "Back"));
    EXPECT_EQ(ValueOf(House->Registry, Handle), 42);
    EXPECT_EQ(LinkOf(House->Registry, Handle), Door.Get());
    EXPECT_EQ(ValueOf(Registry(), Named(Registry(), "Handle", Named(Registry(), "Back", Second))), 42);

    Edit(*Door, [&]
    {
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Handle")).Value = 12;
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Frame")).Value = 11;
    });
    EXPECT_EQ(ValueOf(House->Registry, Handle), 42) << "it is the house's own change now";
    EXPECT_EQ(ValueOf(House->Registry, Named(House->Registry, "Back")), 11);
}

TEST_F(PrefabNestingTest, APrefabPlacedInACopyCanBeAppliedWithItsLink)
{
    PlaceDoor(Named(Registry(), "Wall", Placed), "Side");
    const TVector<FPrefabInstanceChange> Changes = CPrefab::CollectInstanceChanges(Registry(), Placed);
    ASSERT_EQ(Changes.Num(), 1);
    EXPECT_EQ(Changes[0].Kind, EPrefabInstanceChange::EntityAdded);

    House->CapturePreCommitState();
    House->ApplyInstanceChanges(World.Get(), Placed, Changes);
    House->PropagateEdit();
    CPrefab::RefreshAllInstancesInWorld(World.Get());

    const ECS::FEntity Side = Named(House->Registry, "Side");
    EXPECT_EQ(LinkOf(House->Registry, Side), Door.Get());
    EXPECT_EQ(LinkOf(House->Registry, Named(House->Registry, "Handle", Side)), Door.Get());
    EXPECT_EQ(LinkOf(Registry(), Named(Registry(), "Side", Placed)), House.Get());
    EXPECT_EQ(CountNamed(Registry(), "Handle"), 3) << "the refresh must find the applied door, not add another";
    EXPECT_TRUE(CPrefab::CollectInstanceChanges(Registry(), Placed).IsEmpty());
}

TEST_F(PrefabNestingTest, DetachingAHouseLeavesItsDoorsLinked)
{
    SetValue(Registry(), Named(Registry(), "Handle", Named(Registry(), "Back", Placed)), 42);
    ASSERT_TRUE(CPrefab::DetachInstance(World.Get(), Placed));

    const ECS::FEntity Back = Named(Registry(), "Back", Placed);
    EXPECT_EQ(LinkOf(Registry(), Placed), nullptr);
    EXPECT_EQ(LinkOf(Registry(), Back), Door.Get());
    EXPECT_TRUE(Registry().Get<SPrefabInstanceComponent>(Back).bIsRoot);

    Edit(*Door, [&]
    {
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Frame")).Value = 11;
        Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Handle")).Value = 12;
    });
    EXPECT_EQ(ValueOf(Registry(), Back), 11);
    EXPECT_EQ(ValueOf(Registry(), Named(Registry(), "Handle", Back)), 42);
    EXPECT_EQ(ValueOf(Registry(), Named(Registry(), "Handle", Named(Registry(), "Front", Placed))), 20);
}

TEST_F(PrefabNestingTest, CapturingAPlacedHouseAgainKeepsItsDoorsLinked)
{
    const ECS::FEntity Handle = Named(Registry(), "Handle", Named(Registry(), "Back", Placed));
    SetValue(Registry(), Handle, 42);
    const FName Before = IDOf(House->Registry, Named(House->Registry, "Handle", Named(House->Registry, "Back")));
    House->CaptureFromWorld(World.Get(), Placed, false);

    const ECS::FEntity Captured = Named(House->Registry, "Handle", Named(House->Registry, "Back"));
    EXPECT_EQ(IDOf(House->Registry, Captured), Before);
    EXPECT_EQ(LinkOf(House->Registry, Captured), Door.Get());

    Edit(*Door, [&] { Door->Registry.Get<SPrefabLinkTestComponent>(Named(Door->Registry, "Handle")).Value = 12; });
    EXPECT_EQ(ValueOf(House->Registry, Captured), 42);
}

TEST_F(PrefabNestingTest, AnUndoSnapshotKeepsTheLinks)
{
    TVector<uint8> Before;
    FMemoryWriter Writer(Before);
    FObjectProxyArchiver Out(Writer, true);
    House->SerializeSnapshot(Out);

    House->CapturePreCommitState();
    House->Registry.Destroy(Named(House->Registry, "Handle", Named(House->Registry, "Back")));
    CPrefab::RebuildInstanceOverrides(House->Registry, Named(House->Registry, "Back"));
    House->MarkRegistryChanged();
    House->PropagateEdit();
    EXPECT_EQ(CountNamed(House->Registry, "Handle"), 1);

    FMemoryReader Reader(Before);
    FObjectProxyArchiver In(Reader, true);
    House->SerializeSnapshot(In);
    EXPECT_EQ(CountNamed(House->Registry, "Handle"), 2);
    EXPECT_EQ(LinkOf(House->Registry, Named(House->Registry, "Back")), Door.Get());
    EXPECT_EQ(ValueOf(House->Registry, Named(House->Registry, "Handle", Named(House->Registry, "Front"))), 20);
}

namespace
{
    // One line per node, sorted, so two registries holding the same prefab read the same.
    TVector<FString> Lines(const ECS::FRegistry& Registry, const TFunction<FName(ECS::FEntity)>& NodeID, bool bWithLinks)
    {
        TVector<FString> Out;
        Registry.FindView<ECS::Read<SNameComponent>>().ForEach([&](ECS::FEntity Entity, const SNameComponent& Name)
        {
            const FName ID = NodeID(Entity);
            if (ID.IsNone())
            {
                return;
            }
            const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity);
            const FName ParentID = Parent != ECS::NullEntity ? NodeID(Parent) : FName();
            FString Line = Format("{} {} {} under {}", ID, Name.Name, Registry.TryGet<SPrefabLinkTestComponent>(Entity)->Value, ParentID);
            const SPrefabInstanceComponent* Link = bWithLinks ? Registry.TryGet<SPrefabInstanceComponent>(Entity) : nullptr;
            if (Link != nullptr)
            {
                Line += Format(" from {} {}{}", Link->SourcePrefab->GetName(), Link->StableID, Link->bIsRoot ? " root" : "");
            }
            Out.Add(Move(Line));
        });
        Algo::Sort(Out, [](const FString& A, const FString& B) { return FStringView(A).Compare(FStringView(B)) < 0; });
        return Out;
    }

    FString Differences(const TVector<FString>& Live, const TVector<FString>& Other)
    {
        FString Out;
        for (const FString& Line : Live)
        {
            Out += Algo::Contains(Other, Line) ? FString() : "only live  " + Line + "\n";
        }
        for (const FString& Line : Other)
        {
            Out += Algo::Contains(Live, Line) ? FString() : "only other " + Line + "\n";
        }
        return Out;
    }

    TVector<FString> Contents(const ECS::FRegistry& Registry, bool bWithLinks = true)
    {
        return Lines(Registry, [&](ECS::FEntity Entity) { return IDOf(Registry, Entity); }, bWithLinks);
    }

    TVector<FString> Contents(ECS::FRegistry& Registry, ECS::FEntity Root)
    {
        return Lines(Registry, [&](ECS::FEntity Entity)
        {
            const SPrefabInstanceComponent* Link = Registry.TryGet<SPrefabInstanceComponent>(Entity);
            return Link != nullptr && CPrefab::FindInstanceRoot(Registry, Entity) == Root ? Link->StableID : FName();
        }, false);
    }
}

TEST_F(PrefabNestingTest, AnySequenceOfEditsReadsTheSameLiveAndReloaded)
{
    const TStrongObjectPtr<CPrefab> Variant = NewPrefab("Variant");
    Variant->ParentPrefab = House;
    Variant->Resolve();
    const ECS::FEntity Untouched = House->Instantiate(World.Get(), FTransform());
    const ECS::FEntity UntouchedVariant = Variant->Instantiate(World.Get(), FTransform());

    uint32 State = 12345;
    auto Next = [&](int32 Limit)
    {
        State = State * 1664525u + 1013904223u;
        return static_cast<int32>((State >> 8) % static_cast<uint32>(Limit));
    };
    auto Pick = [&](ECS::FRegistry& Owner, bool bWithRoot)
    {
        TVector<ECS::FEntity> Nodes;
        Owner.View<SPrefabComponent>().ForEach([&](ECS::FEntity Entity, const SPrefabComponent&)
        {
            if (bWithRoot || Owner.GetHierarchy().GetParent(Entity) != ECS::NullEntity)
            {
                Nodes.Add(Entity);
            }
        });
        return Nodes.IsEmpty() ? ECS::NullEntity : Nodes[Next(Nodes.Num())];
    };

    CPrefab* const Edited[] = { Door.Get(), House.Get(), Variant.Get() };
    for (int32 Step = 0; Step < 300; ++Step)
    {
        CPrefab& Target = *Edited[Next(3)];
        const TVector<uint8> OldHouse = Save(*House);
        const TVector<uint8> OldVariant = Save(*Variant);
        const int32 Action = Next(6);

        if (Action == 5 && &Target == House.Get() && House->Registry.NumEntities() < 60)
        {
            TVector<ECS::FEntity> Parents = { Placed };
            Registry().GetHierarchy().ForEachDescendant(Placed, [&](ECS::FEntity Entity) { Parents.Add(Entity); });
            PlaceDoor(Parents[Next(Parents.Num())], "Extra");
            House->CapturePreCommitState();
            House->ApplyInstanceChanges(World.Get(), Placed, CPrefab::CollectInstanceChanges(Registry(), Placed));
            House->PropagateEdit();
            CPrefab::RefreshAllInstancesInWorld(World.Get());
        }
        else
        {
            Edit(Target, [&]
            {
                const ECS::FEntity Node = Pick(Target.Registry, Action != 0);
                if (Action == 0 && Node != ECS::NullEntity)
                {
                    ECS::Utils::DestroyEntityHierarchy(Target.Registry, Node);
                }
                else if (Action <= 2 && Node != ECS::NullEntity && Target.Registry.NumEntities() < 24)
                {
                    AddNode(Target, *ECS::Utils::NewStableID(), Node, Next(100));
                }
                else if (Node != ECS::NullEntity)
                {
                    Target.Registry.Get<SPrefabLinkTestComponent>(Node).Value = Next(100);
                }

                TVector<ECS::FEntity> Copies;
                Target.Registry.View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity Entity, const SPrefabInstanceComponent& Link)
                {
                    if (Link.bIsRoot)
                    {
                        Copies.Add(Entity);
                    }
                });
                for (ECS::FEntity Copy : Copies)
                {
                    CPrefab::RebuildInstanceOverrides(Target.Registry, Copy);
                }
                Target.CaptureVariantDelta();
            });
        }

        const bool bHouseEdited = &Target == House.Get();
        const bool bVariantEdited = &Target == Variant.Get();
        const FString Where = Format("step {} action {} on {}\n", Step, Action, Target.GetName());
        FString Found = Differences(Contents(House->Registry), Contents((bHouseEdited ? Reload(*House) : Load(OldHouse))->Registry));
        ASSERT_TRUE(Found.IsEmpty()) << "house reloaded, " << *Where << *Found;
        Found = Differences(Contents(Variant->Registry), Contents((bVariantEdited ? Reload(*Variant) : Load(OldVariant))->Registry));
        ASSERT_TRUE(Found.IsEmpty()) << "variant reloaded, " << *Where << *Found;
        Found = Differences(Contents(House->Registry, false), Contents(Registry(), Untouched));
        ASSERT_TRUE(Found.IsEmpty()) << "house placed, " << *Where << *Found;
        Found = Differences(Contents(Variant->Registry, false), Contents(Registry(), UntouchedVariant));
        ASSERT_TRUE(Found.IsEmpty()) << "variant placed, " << *Where << *Found;
    }
}
