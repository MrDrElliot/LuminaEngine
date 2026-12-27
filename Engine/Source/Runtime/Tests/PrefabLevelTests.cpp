#include <gtest/gtest.h>

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Assets/AssetTypes/Prefabs/PrefabOverrideTestTypes.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Cast.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "FileSystem/MemoryFileSystem.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/Entity/Components/EntityGuidComponent.h"
#include "World/Entity/Components/VisibilityComponent.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    constexpr const char* kAlias = "/PrefabLevelTests";
    constexpr const char* kPrefabPath = "/PrefabLevelTests/Crate.lasset";
    constexpr const char* kLevelPath = "/PrefabLevelTests/Level.lasset";

    // A crate with a lid, placed in a level that is saved and loaded, as one file or as one per entity.
    class PrefabLevel : public testing::TestWithParam<bool>
    {
    protected:

        void SetUp() override
        {
            RegisterPendingTypes();
            if (!VFS::DoesAliasExists(kAlias))
            {
                VFS::Mount<VFS::FMemoryFileSystem>(kAlias);
            }

            // Saving and loading skip storages they cannot name, and these register on first use.
            SEntityGuidComponent::StaticStruct();
            SDefaultWorldSettings::StaticStruct();

            Prefab = NewObject<CPrefab>(CPackage::CreatePackage(kPrefabPath), FName("Crate"));
            const ECS::FEntity Base = AddPart("Base");
            const ECS::FEntity Lid = AddPart("Lid");
            Prefab->Registry.Get<STransformComponent>(Lid).SetLocation(FVector3(0.0f, 1.0f, 0.0f));
            ECS::Utils::ReparentEntity(Prefab->Registry, Lid, Base, false);
            Prefab->Registry.Get<SPrefabLinkTestComponent>(Lid).Target = Base;
            SavePrefab();

            World = NewObjectUnowned<CWorld>(CPackage::CreatePackage(kLevelPath), FName("Level"));
            Registry().Emplace<SDefaultWorldSettings>(Registry().Create()).bExternalEntities = GetParam();
        }

        void TearDown() override
        {
            World->GetPackage()->Unload();
            CPackage* PrefabPackage = Prefab->GetPackage();
            FAssetRegistry::Get().AssetDeleted(Prefab->GetGUID());
            Prefab.Reset();
            PrefabPackage->Unload();
            VFS::RemoveAll(kAlias);
        }

        ECS::FRegistry& Registry() { return World->GetEntityRegistry(); }

        ECS::FEntity AddPart(const char* ID)
        {
            const ECS::FEntity Entity = Prefab->Registry.Create();
            Prefab->Registry.Emplace<SPrefabComponent>(Entity).StableID = FName(ID);
            Prefab->Registry.Emplace<SNameComponent>(Entity).Name = FName(ID);
            Prefab->Registry.Emplace<STransformComponent>(Entity);
            Prefab->Registry.Emplace<SBoxColliderComponent>(Entity);
            Prefab->Registry.Emplace<SPrefabLinkTestComponent>(Entity).Numbers = { 1, 2, 3 };
            return Entity;
        }

        void SavePrefab()
        {
            Prefab->MarkRegistryChanged();
            ASSERT_TRUE(CPackage::SavePackage(Prefab->GetPackage(), kPrefabPath));
            FAssetRegistry::Get().AssetSaved(Prefab.Get());
        }

        ECS::FEntity Place(float X) { return Prefab->Instantiate(World, FTransform(FVector3(X, 0.0f, 0.0f))); }

        ECS::FEntity LidOf(ECS::FEntity Root) { return Registry().GetHierarchy().GetFirstChild(Root); }

        template<typename T>
        T& Edit(ECS::FEntity Entity, TFunctionRef<void(T&)> Change)
        {
            T& Component = Registry().Get<T>(Entity);
            Change(Component);
            CPrefab::RecaptureComponentOverrides(Registry(), Entity, T::StaticStruct());
            return Component;
        }

        // What the file holds, before the load puts back what it left out.
        ECS::FRegistry& SaveAndRead()
        {
            EXPECT_TRUE(CPackage::SavePackage(World->GetPackage(), kLevelPath));
            World->GetPackage()->Unload();
            World = Cast<CWorld>(CPackage::LoadPackage(kLevelPath)->LoadObjectByName(FName("Level")));
            return FWorldTestAccess::PendingRegistry(*World);
        }

        void SaveAndLoad()
        {
            SaveAndRead();
            FWorldTestAccess::AdoptLoadedEntities(*World);
            CPrefab::RefreshAllInstancesInWorld(World);
        }

        ECS::FEntity ByGuid(const FName& Guid)
        {
            ECS::FEntity Found = ECS::NullEntity;
            Registry().View<SEntityGuidComponent>().ForEach([&](ECS::FEntity Entity, const SEntityGuidComponent& Component)
            {
                Found = Component.Guid == Guid ? Entity : Found;
            });
            return Found;
        }

        FName GuidOf(ECS::FEntity Entity) { return Registry().IsValid(Entity) ? Registry().Get<SEntityGuidComponent>(Entity).Guid : FName(); }

        // Every entity in full, by its own id, so a level compares with itself across a load.
        TVector<FString> Describe()
        {
            ECS::Utils::AssignMissingEntityGuids(Registry());
            TVector<FString> Out;
            Registry().View<SPrefabInstanceComponent>().ForEach([&](ECS::FEntity Entity, const SPrefabInstanceComponent&)
            {
                const FVector3 Location = Registry().Get<ECS::Read<STransformComponent>>(Entity).GetLocation();
                FString Text = Format("{} {} under {} at {} {}", GuidOf(Entity), Registry().Get<SNameComponent>(Entity).Name,
                    GuidOf(Registry().GetHierarchy().GetParent(Entity)), Location.x, Location.y);
                if (const SBoxColliderComponent* Box = Registry().TryGet<SBoxColliderComponent>(Entity))
                {
                    Text += Format(" box {}", Box->HalfExtent.x);
                }
                if (const SPrefabLinkTestComponent* Link = Registry().TryGet<SPrefabLinkTestComponent>(Entity))
                {
                    Text += Format(" link {} {}", GuidOf(Link->Target), Link->Value);
                    for (int32 Number : Link->Numbers)
                    {
                        Text += Format(",{}", Number);
                    }
                }
                Text += Registry().HasAny<SVisibilityComponent>(Entity) ? " shown" : "";
                Out.Add(Text);
            });
            Algo::Sort(Out, [](const FString& A, const FString& B) { return A.View() < B.View(); });
            return Out;
        }

        TStrongObjectPtr<CPrefab> Prefab;
        CWorld*                   World = nullptr;
    };
}

INSTANTIATE_TEST_SUITE_P(Storage, PrefabLevel, testing::Values(false, true),
    [](const testing::TestParamInfo<bool>& Info) { return Info.param ? "FilePerEntity" : "OneFile"; });

TEST_P(PrefabLevel, ALevelHoldsOnlyWhatACopyChangedAndLoadsWhole)
{
    Place(1.0f);
    const ECS::FEntity Changed = Place(2.0f);
    Edit<SPrefabLinkTestComponent>(LidOf(Changed), [](SPrefabLinkTestComponent& Link) { Link.Value = 7; });
    const TVector<FString> Before = Describe();

    ECS::FRegistry& Read = SaveAndRead();
    EXPECT_EQ(Read.View<SPrefabInstanceComponent>().Num(), 4);
    EXPECT_TRUE(Read.View<SBoxColliderComponent>().IsEmpty());
    EXPECT_EQ(Read.View<SPrefabLinkTestComponent>().Num(), 1) << "only the lid that changed keeps its own";

    FWorldTestAccess::AdoptLoadedEntities(*World);
    CPrefab::RefreshAllInstancesInWorld(World);
    EXPECT_EQ(Describe(), Before);
}

TEST_P(PrefabLevel, ALoadTakesWhatThePrefabBecameSinceTheSave)
{
    const FName Lid = [&] { const ECS::FEntity Root = Place(1.0f); Describe(); return GuidOf(LidOf(Root)); }();
    ASSERT_TRUE(CPackage::SavePackage(World->GetPackage(), kLevelPath));
    Prefab->Registry.Get<SBoxColliderComponent>(Prefab->FindEntityByStableID("Lid")).HalfExtent.x = 9.0f;
    SavePrefab();
    World->GetPackage()->Unload();
    World = Cast<CWorld>(CPackage::LoadPackage(kLevelPath)->LoadObjectByName(FName("Level")));
    FWorldTestAccess::AdoptLoadedEntities(*World);
    CPrefab::RefreshAllInstancesInWorld(World);
    EXPECT_EQ(Registry().Get<SBoxColliderComponent>(ByGuid(Lid)).HalfExtent.x, 9.0f);
}

TEST_P(PrefabLevel, ADuplicateForPlayHoldsEverything)
{
    Place(1.0f);
    const TStrongObjectPtr<CWorld> Copy = CWorld::DuplicateWorld(World);
    ASSERT_NE(Copy.Get(), nullptr);
    EXPECT_EQ(FWorldTestAccess::PendingRegistry(*Copy).View<SBoxColliderComponent>().Num(), 2);
}

TEST_P(PrefabLevel, AnyMixOfEditsReadsTheSameAfterALoad)
{
    uint32 State = 5;
    auto Roll = [&State](int32 Range)
    {
        State = State * 1664525u + 1013904223u;
        return (int32)((State >> 16) % (uint32)Range);
    };

    TVector<FName> Roots;
    for (int32 Index = 0; Index < 4; ++Index)
    {
        const ECS::FEntity Root = Place((float)Index);
        Describe();
        Roots.Add(GuidOf(Root));
    }

    for (int32 Round = 0; Round < 60; ++Round)
    {
        for (int32 Count = 1 + Roll(5); Count > 0; --Count)
        {
            const ECS::FEntity Root = ByGuid(Roots[Roll(Roots.Num())]);
            const ECS::FEntity Lid = LidOf(Root);
            const ECS::FEntity Part = Lid.IsNull() || Roll(2) == 0 ? Root : Lid;
            switch (Roll(10))
            {
            case 0: Edit<SBoxColliderComponent>(Part, [&](SBoxColliderComponent& Box) { Box.HalfExtent.x = (float)Roll(9); }); break;
            case 1: Edit<SPrefabLinkTestComponent>(Part, [&](SPrefabLinkTestComponent& Link) { Link.Value = Roll(9); }); break;
            case 2: Edit<SPrefabLinkTestComponent>(Part, [&](SPrefabLinkTestComponent& Link) { Link.Numbers.Add(Roll(9)); }); break;
            case 3: Edit<SPrefabLinkTestComponent>(Part, [&](SPrefabLinkTestComponent& Link) { if (!Link.Numbers.IsEmpty()) { Link.Numbers[Roll(Link.Numbers.Num())] = Roll(9); } }); break;
            case 4: Edit<SPrefabLinkTestComponent>(Part, [&](SPrefabLinkTestComponent& Link) { Link.Numbers.Reset(); }); break;
            case 5:
                if (!Registry().HasAny<SVisibilityComponent>(Part))
                {
                    Registry().Emplace<SVisibilityComponent>(Part);
                    CPrefab::NoteComponentAdded(Registry(), Part, SVisibilityComponent::StaticStruct());
                }
                break;
            case 6: Registry().Get<STransformComponent>(Part).SetLocation(FVector3((float)Roll(50), (float)Roll(9), 0.0f)); break;
            case 7: Registry().Get<SNameComponent>(Root).Name = FName(*Format("Crate{}", Roll(99))); break;
            case 8:
                if (Roll(6) == 0 && !Lid.IsNull())
                {
                    CPrefab::NoteEntitiesRemoved(Registry(), { Lid });
                    World->DestroyEntity(Lid);
                }
                break;
            case 9:
                Prefab->Registry.Get<SPrefabLinkTestComponent>(Prefab->FindEntityByStableID(Roll(2) == 0 ? "Base" : "Lid")).Numbers.Add(Roll(9));
                SavePrefab();
                CPrefab::RefreshAllInstancesInWorld(World);
                break;
            }
        }
        const TVector<FString> Before = Describe();
        SaveAndLoad();
        ASSERT_EQ(Describe(), Before) << "round " << Round;
    }
}
