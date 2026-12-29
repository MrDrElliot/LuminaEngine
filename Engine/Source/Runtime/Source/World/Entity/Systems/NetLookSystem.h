#pragma once
#include "ExclusiveSystem.h"
#include "Networking/NetworkEvents.h"
#include "World/ECS/EventQueue.h"
#include "World/ECS/Query.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Subsystems/NetSubsystem.h"
#include "NetLookSystem.generated.h"

namespace Lumina
{
    // Client to host, where the player of a controller that no movement carries is looking.
    REFLECT(Event)
    struct RUNTIME_API SNetLookMessage : SNetMessage
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        ECS::FEntity Entity = ECS::NullEntity;

        PROPERTY(Hidden)
        FVector2 Look = FVector2(0.0f);

        PROPERTY(Hidden)
        uint32 Buttons = 0;
    };

    // A walking character's look and buttons reach the host with its moves. This carries them while it has no movement, such as in a seat, a turret or a spectator's camera.
    REFLECT(Networked)
    class RUNTIME_API CNetLookSystem : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnExclusiveUpdate(const SExclusiveContext& Context) override;

    private:

        // Declared so the system also runs on a client that has a controller and nothing to read.
        ECS::TQuery<ECS::Read<SCharacterControllerComponent>> Controllers;
        ECS::TEventReader<SNetLookMessage> Messages;
        TNetMessageWriter<SNetLookMessage> LookSender;
        double Clock = 0.0;
    };
}
