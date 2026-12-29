#include "RuntimePCH.h"
#include "NetLookSystem.h"

#include "Core/Math/Math.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/World.h"

#include <cmath>

namespace Lumina
{
    namespace
    {
        using FControllers = ECS::TQuery<ECS::Read<SCharacterControllerComponent>>;

        constexpr double kLookInterval = 0.05;
        constexpr float kLookStep = 0.25f;

        // What this client last told the host of one controller.
        struct FNetLookTold
        {
            FVector2 Look    = FVector2(0.0f);
            uint32   Buttons = 0;
            double   At      = -kLookInterval;
        };

        void Tell(ECS::FRegistry& Registry, FControllers& Controllers, CNetSubsystem& Net, const TNetMessageWriter<SNetLookMessage>& LookSender, double Now)
        {
            TVector<ECS::FEntity> Mine;
            Controllers.ForEach(Registry, [&](ECS::FEntity Entity, const SCharacterControllerComponent&)
            {
                if (Net.IsEntityNetworked(Entity) && Net.IsOwner(Entity))
                {
                    Mine.Add(Entity);
                }
            });
            for (const ECS::FEntity Entity : Mine)
            {
                if (Registry.HasAll<SCharacterMovementComponent>(Entity))
                {
                    Registry.Remove<FNetLookTold>(Entity);
                    continue;
                }
                const SCharacterControllerComponent& Controller = Registry.Get<ECS::Read<SCharacterControllerComponent>>(Entity);
                const bool bFirst = !Registry.HasAll<FNetLookTold>(Entity);
                FNetLookTold& Told = Registry.GetOrEmplace<FNetLookTold>(Entity);
                const bool bPressed = Controller.Buttons != Told.Buttons;
                if (bFirst || bPressed || (Now - Told.At >= kLookInterval && Math::Length(Controller.LookInput - Told.Look) > kLookStep))
                {
                    Told = FNetLookTold{ Controller.LookInput, Controller.Buttons, Now };
                    SNetLookMessage Message;
                    Message.Entity = Entity;
                    Message.Look = Told.Look;
                    Message.Buttons = Told.Buttons;
                    LookSender.Send(ENetMessageTarget::Host, Message);
                }
            }
        }
    }

    void CNetLookSystem::Configure()
    {
        RequireUpdate(EUpdateStage::FrameStart);
    }

    void CNetLookSystem::OnExclusiveUpdate(const SExclusiveContext& Context)
    {
        CWorld& World = *Context.GetWorld();
        CNetSubsystem* Net = World.GetNet();
        ECS::FRegistry& Registry = Context.GetRegistry();
        Clock += Context.GetRealDeltaTime();
        if (Net != nullptr && !Net->IsHost())
        {
            Tell(Registry, Controllers, *Net, LookSender, Clock);
        }
        for (const SNetLookMessage& Message : Messages.Read())
        {
            const bool bTheirs = Net != nullptr && Net->IsHost() && Registry.IsValid(Message.Entity) && Net->GetOwner(Message.Entity) == Message.Sender;
            if (!bTheirs || !std::isfinite(Message.Look.x) || !std::isfinite(Message.Look.y) || Registry.HasAll<SCharacterMovementComponent>(Message.Entity))
            {
                continue;
            }
            if (SCharacterControllerComponent* Controller = Registry.TryGet<ECS::Write<SCharacterControllerComponent>>(Message.Entity))
            {
                Controller->SetLook(Message.Look.x, Message.Look.y);
                Controller->Buttons = Message.Buttons;
            }
        }
    }
}
