#include "RuntimePCH.h"
#include "Net/NetworkSystemInternal.h"

#include "Components/NetworkComponent.h"
#include "Components/RepTransformComponent.h"
#include "Core/Engine/Engine.h"
#include "Core/Serialization/NetArchive.h"
#include "Core/Serialization/NetQuantize.h"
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
#include "World/Net/NetInterpolation.h"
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

        void RefreshNetRoles(ECS::FRegistry& Registry, FNetWorldState& State, bool bServer)
        {
            LUMINA_PROFILE_SCOPE();
            const uint32 Self = bServer ? ServerPeerId : State.LocalPeerId;
            if (State.RolesFor != Self)
            {
                State.RolesFor    = Self;
                State.RoleChanges = FNetChangeReader{};
            }
            TVector<ECS::FEntity>& Changed = State.ChangedNetworking;
            State.RoleChanges.Collect(Registry, Changed);
            for (const ECS::FEntity Entity : Changed)
            {
                const SNetworkComponent& Net = Registry.Get<ECS::Read<SNetworkComponent>>(Entity);
                const bool     bOwned = Net.OwningConnectionId != 0 && (bServer || Net.OwningConnectionId == Self);
                const bool     bMoves = bOwned && (Net.bOwnerMoves || NetPrediction::IsPredictedCharacter(Registry, Entity));
                const ENetRole Owned  = bMoves ? ENetRole::AutonomousProxy : ENetRole::SimulatedProxy;
                const ENetRole Local  = bServer ? ENetRole::Authority : Owned;
                const ENetRole Remote = bServer ? Owned : ENetRole::Authority;
                if (Net.LocalRole != Local || Net.RemoteRole != Remote)
                {
                    SNetworkComponent& Written = Registry.Get<ECS::Write<SNetworkComponent>>(Entity);
                    Written.LocalRole  = Local;
                    Written.RemoteRole = Remote;
                }

                const bool bStreams = StreamsMovement(Registry, Entity, Net);
                SyncTag<SNetProxyTag>(Registry, Entity, Local == ENetRole::SimulatedProxy);
                SyncTag<SNetDrivenTransformTag>(Registry, Entity, Local == ENetRole::SimulatedProxy && bStreams);
                SyncTag<FNetUploadedPose>(Registry, Entity, Local == ENetRole::AutonomousProxy && bStreams && Net.bReplicates && Net.bNetLoadOnClient);
                SyncTag<FNetUnfrozenProxy>(Registry, Entity, !bServer && !Net.bProxyPhysicsConfigured);
            }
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

            // A body is made a step after its components, so one that is not there yet is tried again next time.
            TVector<ECS::FEntity> Frozen;
            for (const ECS::FEntity Entity : Registry.View<ECS::Read<FNetUnfrozenProxy>, ECS::Read<SNetworkComponent>>())
            {
                // A character has no solver body to freeze, since the network drives its capsule directly.
                TOptional<EBodyType> Authored = Registry.Get<ECS::Read<SNetworkComponent>>(Entity).AuthoredBodyType;
                if (Registry.HasAny<SCharacterPhysicsComponent>(Entity) || NetInterpolation::FreezeBody(Registry, *PhysScene, Entity, Authored))
                {
                    SNetworkComponent& Net = Registry.Get<ECS::Write<SNetworkComponent>>(Entity);
                    Net.AuthoredBodyType        = Authored;
                    Net.bProxyPhysicsConfigured = true;
                    Frozen.Add(Entity);
                }
            }
            for (const ECS::FEntity Entity : Frozen)
            {
                Registry.Remove<FNetUnfrozenProxy>(Entity);
            }
        }
    }
}
