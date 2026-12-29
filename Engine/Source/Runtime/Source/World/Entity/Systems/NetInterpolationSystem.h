#pragma once

#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Threading/Thread.h"
#include "World/ECS/EventQueue.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/EntitySystem.h"
#include "World/Entity/Systems/SystemResources.h"
#include "World/Net/NetInterpolation.h"
#include "NetInterpolationSystem.generated.h"

namespace Lumina
{
    // Moves every entity another peer controls smoothly through the poses it sent. Any netcode fills FNetInterpolation, the project's own through CNetSubsystem::AddRemotePose.
    REFLECT()
    class RUNTIME_API CNetInterpolationSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnUpdate(const SSystemContext& Context) override;

    private:

        ECS::TQuery<ECS::Write<FNetInterpolation>, ECS::Write<STransformComponent>> Proxies;
        ECS::TQuery<ECS::Write<SCharacterMovementComponent>, ECS::Read<SCharacterControllerComponent>> Movers;
        ECS::TEventWriter<SCharacterJumpedEvent> Jumped;

        // Gathered under the lock by the parallel pass, which rarely sees a jump, and sent after it.
        FMutex                         MoveEventLock;
        TVector<SCharacterJumpedEvent> Jumps;
        TResMut<FNetInterpClock> Clock;
    };
}
