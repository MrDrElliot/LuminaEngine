#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Core/Engine/Engine.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
#include "Net/NetMessages.h"
#include "Net/NetPrediction.h"
#include "Net/NetReplication.h"
#include "Net/NetSimulation.h"
#include "Net/NetWorldState.h"
#include "Networking/NetworkEvents.h"
#include "Physics/PhysicsScene.h"
#include "Physics/PhysicsTypes.h"
#include "Scripting/EntityScript.h"
#include "Scripting/ScriptNet.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/World.h"
#include "World/WorldContext.h"

namespace Lumina
{
    namespace NetworkSystemInternal
    {
        // A socket attachment poses itself from its parent's bone on every peer, so a streamed local would fight it.
        bool StreamsMovement(ECS::FRegistry& Registry, ECS::FEntity Entity, const SNetworkComponent& Net)
        {
            return Net.bReplicatesMovement && !Registry.HasAll<SSocketAttachmentComponent>(Entity);
        }

        template<typename TTag>
        void SyncTag(ECS::FRegistry& Registry, ECS::FEntity Entity, bool bWanted)
        {
            const bool bHas = Registry.HasAny<TTag>(Entity);
            if (bWanted && !bHas)
            {
                Registry.Emplace<TTag>(Entity);
            }
            else if (!bWanted && bHas)
            {
                Registry.Remove<TTag>(Entity);
            }
        }

        void RefreshNetRoles(ECS::FRegistry& Registry, const FNetWorldState& State, bool bServer)
        {
            LUMINA_PROFILE_SCOPE();
            Registry.View<ECS::Write<SNetworkComponent>>().ForEach([&](ECS::FEntity Entity, ECS::TMut<SNetworkComponent> NetMut)
            {
                const SNetworkComponent& Net = NetMut.Get();
                if (bServer)
                {
                    NetMut.SetIfChanged(&SNetworkComponent::LocalRole, ENetRole::Authority);
                    NetMut.SetIfChanged(&SNetworkComponent::RemoteRole, (Net.OwningConnectionId != 0) ? ENetRole::AutonomousProxy : ENetRole::SimulatedProxy);
                }
                else
                {
                    const bool bOwnedHere = (Net.OwningConnectionId != 0) && (Net.OwningConnectionId == State.LocalPeerId);
                    NetMut.SetIfChanged(&SNetworkComponent::LocalRole, bOwnedHere ? ENetRole::AutonomousProxy : ENetRole::SimulatedProxy);
                    NetMut.SetIfChanged(&SNetworkComponent::RemoteRole, ENetRole::Authority);
                }

                const bool bMirrored = !bServer && Net.LocalRole == ENetRole::SimulatedProxy;
                SyncTag<SNetProxyTag>(Registry, Entity, bMirrored);
                SyncTag<SNetDrivenTransformTag>(Registry, Entity, bMirrored && StreamsMovement(Registry, Entity, Net));
            });
        }

        // One message per client, since each only learns owners of entities it holds plus the ones it owns.
        void AppendOwnership(const FNetWorldState& State, uint32 Thread, uint32 Connection, const TVector<FNetOwnerRecord>& Changes,
                             const TVector<FNetOwnerRecord>* JoinerTable, TVector<uint8>& Reliable)
        {
            TVector<FNetOwnerRecord>& Picked = State.OwnershipPickedScratch[Thread];
            Picked.Reset();
            for (const FNetOwnerRecord& Record : Changes)
            {
                if (Record.Owner == Connection || State.HoldsEntity(Connection, Record.Guid))
                {
                    Picked.Add(Record);
                }
            }
            if (JoinerTable != nullptr)
            {
                Picked.Append(JoinerTable->begin(), JoinerTable->end());
            }

            Net::AppendCountedMessages(Reliable, ENetMessage::OwnershipUpdate, Picked.Num(), [&Picked](FNetArchive& Writer, int32 Index)
            {
                Net::WriteNetGuid(Writer, Picked[Index].Guid);
                WriteVarUInt(Writer, Picked[Index].Owner);
                return true;
            });
        }

        // Client, apply an ownership table. Roles refresh from it on the same tick.
        void ApplyOwnershipUpdate(ECS::FRegistry& Registry, FNetWorldState& State, const uint8* Data, SIZE_T Size)
        {
            FNetArchive Reader(Data, Size);
            uint8  Type  = 0;
            uint16 Count = 0;
            Reader << Type;
            Reader << Count;
            for (uint16 i = 0; i < Count; ++i)
            {
                const uint32 Guid  = Net::ReadNetGuid(Reader);
                const uint32 Owner = ReadVarUInt(Reader);
                if (Reader.HasError())
                {
                    break;
                }
                const ECS::FEntity Entity = State.GuidTable.Find(SNetGUID{ Guid });
                if (Entity != ECS::NullEntity && Registry.IsValid(Entity))
                {
                    SNetworkComponent* Net = Registry.TryGet<ECS::Write<SNetworkComponent>>(Entity);
                    if (Net != nullptr && Net->OwningConnectionId != Owner)
                    {
                        SNetOwnershipChangedEvent Changed;
                        Changed.Entity             = Entity;
                        Changed.PreviousOwner      = Net->OwningConnectionId;
                        Changed.OwningConnectionId = Owner;
                        Net->OwningConnectionId    = Owner;
                        ECS::SendEventIfRead(State.Events, Changed);
                    }
                }
            }
        }

        void ConfigureProxyPhysics(ECS::FRegistry& Registry, CWorld* World)
        {
            Physics::IPhysicsScene* PhysScene = World->GetPhysicsScene();
            if (PhysScene == nullptr)
            {
                return;
            }

            Registry.View<ECS::Write<SNetworkComponent>>().ForEach([&](ECS::FEntity Entity, ECS::TMut<SNetworkComponent> NetMut)
            {
                const SNetworkComponent& Current = NetMut.Get();
                const bool bIsProxy = Current.LocalRole == ENetRole::SimulatedProxy || Current.LocalRole == ENetRole::AutonomousProxy;
                if (Current.bProxyPhysicsConfigured || !bIsProxy)
                {
                    return;
                }

                SNetworkComponent& Net = NetMut.GetMut();
                // A character has no solver body to freeze, since the network drives its capsule directly.
                if (Registry.HasAny<SCharacterPhysicsComponent>(Entity))
                {
                    Net.bProxyPhysicsConfigured = true;
                    return;
                }

                const Physics::EPhysicsBodyStatus Status = PhysScene->GetBodyStatus(Entity);
                if (Status == Physics::EPhysicsBodyStatus::Ready)
                {
                    // Recorded first, because the scene writes the new type into the component too.
                    if (const SRigidBodyComponent* Body = Registry.TryGet<ECS::Read<SRigidBodyComponent>>(Entity))
                    {
                        Net.AuthoredBodyType = Body->BodyType;
                    }
                    PhysScene->ChangeBodyMotionType(Entity, EBodyType::Kinematic);
                    Net.bProxyPhysicsConfigured = true;
                }
                else if (Status == Physics::EPhysicsBodyStatus::Missing || Status == Physics::EPhysicsBodyStatus::Failed)
                {
                    Net.bProxyPhysicsConfigured = !Registry.HasAny<SRigidBodyComponent>(Entity);
                }
            });
        }
    }
}
