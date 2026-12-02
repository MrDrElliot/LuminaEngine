#pragma once

#include "World/Entity/Systems/EntitySystem.h"
#include "World/Entity/Systems/SystemResources.h"
#include "Core/Object/ObjectMacros.h"
#include "Components/NetworkComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "Components/RepTransformComponent.h"
#include "Core/Threading/Thread.h"
#include "World/ECS/EventQueue.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "NetMovementInterpSystem.generated.h"

namespace Lumina
{
    // The client's render clock behind the server, advanced by CNetMovementInterpSystem from what CNetworkSystem last received.
    struct FNetInterpClock : ECS::FResource
    {
        double LatestServerTime   = 0.0;
        double ServerPlaybackTime = 0.0;
        bool   bNetworked         = false;
        bool   bInitialized       = false;
    };

    // Writes each proxy's interpolated pose from its FRepTransform ring in PostPhysics, apart from the exclusive CNetworkSystem so it can overlap other systems.
    REFLECT()
    class NETWORKINGRUNTIME_API CNetMovementInterpSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnUpdate(const SSystemContext& Context) override;

    private:

        ECS::TQuery<ECS::Write<FRepTransform>, ECS::Write<STransformComponent>, ECS::Read<SNetworkComponent>> Proxies;
        ECS::TQuery<ECS::Write<SCharacterMovementComponent>, ECS::Read<SCharacterControllerComponent>> Movers;
        ECS::TEventWriter<SCharacterLandedEvent> Landed;
        ECS::TEventWriter<SCharacterJumpedEvent> Jumped;

        // Gathered under the lock by the parallel pass, which rarely sees a landing or a jump, and sent after it.
        FMutex                         MoveEventLock;
        TVector<SCharacterLandedEvent> Landings;
        TVector<SCharacterJumpedEvent> Jumps;
        TResMut<FNetInterpClock> Clock;
    };
}
