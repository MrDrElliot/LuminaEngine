#include "RuntimePCH.h"
#include "Net/NetPrefabs.h"

#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Components/NetworkComponent.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Package/Package.h"
#include "Core/Serialization/NetArchive.h"
#include "Log/Log.h"
#include "Net/NetReplication.h"
#include "Net/NetWorldState.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Entity/EntityUtils.h"

namespace Lumina::Net
{
    namespace
    {
        // A client loads the prefab by name, which one made in play has none of.
        bool CanBeLoaded(const CPrefab& Prefab)
        {
            const CPackage* Package = Prefab.GetPackage();
            return !Prefab.HasAnyFlag(OF_Transient) && Package != nullptr && !Package->IsTransientPackage() && !Prefab.IsUnresolvedVariant();
        }

        ENetPrefabNode KindOf(const ECS::FRegistry& Nodes, ECS::FEntity Node, ENetPrefabNode Parent)
        {
            const SNetworkComponent* Net = Nodes.TryGet<ECS::Read<SNetworkComponent>>(Node);
            if (Nodes.HasAll<SLevelInstanceComponent>(Node) || (Net != nullptr && !Net->bNetLoadOnClient))
            {
                return ENetPrefabNode::Apart;
            }
            if (Net != nullptr)
            {
                return Net->bReplicates ? ENetPrefabNode::Shared : ENetPrefabNode::Local;
            }
            return Nodes.HasAll<SNetLocalTag>(Node) ? ENetPrefabNode::Local : Parent;
        }

        // False when a node cannot be told from the others.
        bool AddNode(FNetPrefabLayout& Layout, const FReplTypeTable& Types, ECS::FEntity Entity, int32 Parent)
        {
            ECS::FRegistry& Nodes = Layout.Prefab->Registry;
            const SPrefabComponent* Tag = Nodes.TryGet<ECS::Read<SPrefabComponent>>(Entity);
            if (Tag == nullptr || Tag->StableID.IsNone() || Layout.PlaceOf.Contains(Tag->StableID))
            {
                return false;
            }
            const int32 Place = Layout.Nodes.Num();
            Layout.PlaceOf.Add(Tag->StableID, Place);

            FNetPrefabLayout::FNode& Node = Layout.Nodes.EmplaceGetRef();
            Node.Entity = Entity;
            Node.Parent = Parent;
            Node.Kind   = KindOf(Nodes, Entity, Parent != Constants::kIndexNone ? Layout.Nodes[Parent].Kind : ENetPrefabNode::Shared);
            for (uint32 WireIndex = 0; WireIndex < static_cast<uint32>(Types.ByIndex.Num()); ++WireIndex)
            {
                if (Types.ByIndex[WireIndex].Ops->Has(Nodes, Entity)) { Node.Components.Add(WireIndex); }
            }
            TVector<ECS::FEntity> Named;
            ECS::Utils::CollectEntityReferences(Nodes, Entity, Named);
            Node.bNamesEntities = !Named.IsEmpty();

            uint32 Hash = Hash::GetHash32(Tag->StableID.ToString(), Layout.Hash);
            Hash = Hash::GetHash32(&Parent, sizeof(Parent), Hash);
            Hash = Hash::GetHash32(&Node.Kind, sizeof(Node.Kind), Hash);
            Hash = Hash::GetHash32(Node.Components.GetData(), Node.Components.Num() * sizeof(uint32), Hash);
            Layout.Hash = static_cast<uint16>(Hash ^ (Hash >> 16));

            bool bTold = true;
            const auto AddChild = [&](ECS::FEntity Child) { bTold = bTold && AddNode(Layout, Types, Child, Place); };
            Nodes.GetHierarchy().ForEachChild(Entity, AddChild);
            if (Parent == Constants::kIndexNone)
            {
                // A placed copy hangs these from its root.
                Nodes.ForEachEntity([&](ECS::FEntity Other)
                {
                    if (Other != Entity && Nodes.GetHierarchy().GetParent(Other) == ECS::NullEntity) { AddChild(Other); }
                });
            }
            Layout.Nodes[Place].End = Layout.Nodes.Num();
            return bTold;
        }

        // Null for a prefab a client could not make the same copy from.
        const FNetPrefabLayout* FindLayout(FNetWorldState& State, CPrefab* Prefab)
        {
            if (Prefab == nullptr || !CanBeLoaded(*Prefab))
            {
                return nullptr;
            }
            TUniquePtr<FNetPrefabLayout>& Layout = State.PrefabLayouts[Prefab];
            if (Layout == nullptr || Layout->Revision != Prefab->GetRevision())
            {
                Layout = MakeUnique<FNetPrefabLayout>();
                Layout->Prefab   = Prefab;
                Layout->Revision = Prefab->GetRevision();
                const ECS::FEntity Root = Prefab->FindRoot();
                if (Root == ECS::NullEntity || !AddNode(*Layout, State.ReplTypes, Root, Constants::kIndexNone))
                {
                    Layout->Nodes.Reset();
                }
            }
            return Layout->Nodes.IsEmpty() ? nullptr : Layout.get();
        }

        // Ids are handed out in the order the nodes are walked, so most follow the one before by one. 0 says there is none.
        void WriteIdAfter(FNetArchive& Ar, uint32& Last, uint32 Guid)
        {
            if (Guid == 0)
            {
                WriteVarUInt(Ar, 0);
                return;
            }
            const int32 Step = static_cast<int32>(Guid - Last);
            WriteVarUInt(Ar, ((static_cast<uint32>(Step) << 1) ^ static_cast<uint32>(Step >> 31)) + 1);
            Last = Guid;
        }

        uint32 ReadIdAfter(FNetArchive& Ar, uint32& Last)
        {
            const uint32 Code = ReadVarUInt(Ar);
            if (Code == 0)
            {
                return 0;
            }
            const uint32 Folded = Code - 1;
            Last += (Folded >> 1) ^ (0u - (Folded & 1u));
            return Last;
        }

        uint32 GuidOf(const ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            return Entity != ECS::NullEntity ? Registry.Get<ECS::Read<SNetworkComponent>>(Entity).NetGUID.Value : 0u;
        }

        // Walks what a client makes, with ReadId asked for the id of each shared node after the first. A node without one is left out with all below it.
        template<typename TReadId, typename TFunc>
        void WalkPart(const FNetPrefabLayout& Layout, int32 Top, uint32 TopGuid, TReadId&& ReadId, TFunc&& Func)
        {
            for (int32 Place = Top; Place < Layout.Nodes[Top].End;)
            {
                const FNetPrefabLayout::FNode& Node = Layout.Nodes[Place];
                const bool   bShared = Place == Top || Node.Kind == ENetPrefabNode::Shared;
                const uint32 Guid    = Place == Top ? TopGuid : bShared ? ReadId(Place) : 0u;
                if (bShared ? Guid == 0 : Node.Kind == ENetPrefabNode::Apart)
                {
                    Place = Node.End;
                    continue;
                }
                Func(Node, Guid);
                ++Place;
            }
        }
    }

    FNetSpawnPart GatherSpawnPart(ECS::FRegistry& Registry, FNetWorldState& State, ECS::FEntity Entity)
    {
        FNetSpawnPart Part;
        const SPrefabInstanceComponent* Instance = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
        const FNetPrefabLayout* Layout = Instance != nullptr ? FindLayout(State, Instance->SourcePrefab.Get()) : nullptr;
        const int32* Top = Layout != nullptr ? Layout->PlaceOf.Find(Instance->StableID) : nullptr;
        if (Top == nullptr)
        {
            Part.Entities.Add(Entity);
            return Part;
        }
        Part.Layout = Layout;
        Part.Top    = *Top;
        Part.Entities.SetNum(Layout->Nodes[*Top].End - *Top, ECS::NullEntity);
        Part.Entities[0] = Entity;

        const uint32 Owner = Registry.Get<ECS::Read<SNetworkComponent>>(Entity).OwningConnectionId;
        const auto AddBelow = [&](const auto& Self, ECS::FEntity Parent, int32 ParentPlace) -> void
        {
            Registry.GetHierarchy().ForEachChild(Parent, [&](ECS::FEntity Child)
            {
                const SPrefabInstanceComponent* Node = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Child);
                const int32* Place = Node != nullptr && !Node->bIsRoot && Node->SourcePrefab.Get() == Layout->Prefab.Get() ? Layout->PlaceOf.Find(Node->StableID) : nullptr;
                if (Place == nullptr || Layout->Nodes[*Place].Parent != ParentPlace || Layout->Nodes[*Place].Kind == ENetPrefabNode::Apart || Part.Entities[*Place - Part.Top] != ECS::NullEntity)
                {
                    return;
                }
                if (Layout->Nodes[*Place].Kind == ENetPrefabNode::Shared)
                {
                    // One that replicates by its own settings spawns by them too.
                    const SNetworkComponent* Net = Registry.TryGet<ECS::Read<SNetworkComponent>>(Child);
                    if (Net == nullptr || Net->NetGUID.Value < NetGUID_DynamicStart || (!Net->bInherited && Net->bReplicates) || Net->OwningConnectionId != Owner)
                    {
                        return;
                    }
                }
                Part.Entities[*Place - Part.Top] = Child;
                Self(Self, Child, *Place);
            });
        };
        AddBelow(AddBelow, Entity, Part.Top);
        return Part;
    }

    void WriteSpawnPart(FNetArchive& Ar, ECS::FRegistry& Registry, const FNetSpawnPart& Part)
    {
        WriteVarUInt(Ar, Part.Layout != nullptr ? Ar.ObjectToNetIndex(Part.Layout->Prefab.Get()) : 0u);
        if (Part.Layout == nullptr)
        {
            return;
        }
        uint16 Hash = Part.Layout->Hash;
        Ar << Hash;
        WriteVarUInt(Ar, static_cast<uint32>(Part.Top));
        const uint32 TopGuid = GuidOf(Registry, Part.Entities[0]);
        uint32 Last = TopGuid;
        WalkPart(*Part.Layout, Part.Top, TopGuid, [&](int32 Place)
        {
            const uint32 Guid = GuidOf(Registry, Part.Entities[Place - Part.Top]);
            WriteIdAfter(Ar, Last, Guid);
            return Guid;
        },
        [](auto&&...) {});
    }

    bool ReadSpawnPart(FNetArchive& Ar, FNetWorldState& State, uint32 Guid, FNetSpawnNodes& Out)
    {
        const uint32 PrefabIndex = ReadVarUInt(Ar);
        if (PrefabIndex == 0)
        {
            Out.Named.Emplace(ECS::NullEntity, Guid);
            return !Ar.HasError();
        }

        uint16 Hash = 0;
        Ar << Hash;
        const uint32 Top = ReadVarUInt(Ar);
        Out.Prefab = Cast<CPrefab>(Ar.NetIndexToObject(PrefabIndex));
        const FNetPrefabLayout* Layout = FindLayout(State, Out.Prefab);
        if (Ar.HasError() || Layout == nullptr || Layout->Hash != Hash || Top >= static_cast<uint32>(Layout->Nodes.Num()))
        {
            return false;
        }

        Out.Layout = Layout;
        uint32 Last = Guid;
        WalkPart(*Layout, static_cast<int32>(Top), Guid, [&](int32) { return ReadIdAfter(Ar, Last); }, [&](const FNetPrefabLayout::FNode& Node, uint32 NodeGuid)
        {
            Out.Nodes.Add(Node.Entity);
            if (NodeGuid != 0) { Out.Named.Emplace(Node.Entity, NodeGuid); }
        });
        return !Ar.HasError();
    }

    bool MakeSpawnPart(FNetArchive& Ar, ECS::FRegistry& Registry, FNetWorldState& State, uint32 Guid, TVector<FNetArrival>& OutNamed, TVector<ECS::FEntity>& OutMade)
    {
        FNetSpawnNodes Part;
        if (!ReadSpawnPart(Ar, State, Guid, Part))
        {
            if (!Ar.HasError())
            {
                LOG_ERROR("[Net] The host spawned a copy of prefab '{}', which this peer {}, so the copy is missing here.", Part.Prefab != nullptr ? *Part.Prefab->GetName() : "?",
                    Part.Prefab != nullptr ? "has another version of" : "cannot load");
            }
            return false;
        }
        if (Part.Layout == nullptr)
        {
            const ECS::FEntity Entity = Registry.Create();
            OutNamed.Emplace(Entity, Guid);
            OutMade.Add(Entity);
            return true;
        }

        THashMap<ECS::FEntity, ECS::FEntity> Copies;
        Part.Prefab->CopyNodes(Registry, Copies, &Part.Nodes);
        for (const FNetArrival& Node : Part.Named)
        {
            OutNamed.Emplace(Copies[Node.Entity], Node.Guid);
        }
        for (const ECS::FEntity Node : Part.Nodes)
        {
            OutMade.Add(Copies[Node]);
        }
        return true;
    }
}
