#pragma once

#include "Containers/String.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "Core/Object/ObjectMacros.h"
#include "Input/InputAction.h"
#include "World/ECS/Entity.h"
#include "World/ECS/EventMeta.h"
#include "InteractionComponents.generated.h"

namespace Lumina
{
    // Someone used a target, queued for systems and fanned out to the target's OnInteract. Sending one by hand does the same.
    REFLECT(Event)
    struct GAMEPLAYEXTRASRUNTIME_API SInteractionEvent
    {
        GENERATED_BODY()

        // The target that was used.
        PROPERTY(Hidden)
        ECS::FEntity Entity = ECS::NullEntity;

        // Who used it.
        PROPERTY(Hidden)
        ECS::FEntity Instigator = ECS::NullEntity;
    };

    REFLECT()
    enum class EInteractionAim : uint8
    {
        // What the active camera looks at, or else the target nearest the middle of the view.
        View,
        // The nearest target in front of the entity itself, for third person and top-down games.
        Body,
    };

    // Something a player can walk up to and use, whose colliders may sit on it or on its children.
    REFLECT(Component, Replicated, Category = "Gameplay")
    struct GAMEPLAYEXTRASRUNTIME_API SInteractionTargetComponent
    {
        GENERATED_BODY()

        // What using it does, such as "Open the door". It may change at any time.
        PROPERTY(Editable, Category = "Interaction")
        FString Prompt;

        // Meters from the entity's origin to the point that is aimed at and that carries the prompt, turning with the entity.
        PROPERTY(Editable, Category = "Interaction")
        FVector3 Offset = FVector3(0.0f);

        // Meters it can be used from, where zero leaves that to whoever is using it.
        PROPERTY(Editable, Category = "Interaction", ClampMin = 0.0f)
        float Range = 0.0f;

        // Seconds the action has to be held, where zero acts on the press.
        PROPERTY(Editable, Category = "Interaction", ClampMin = 0.0f)
        float HoldSeconds = 0.0f;

        // A higher priority in reach wins over a better aimed target.
        PROPERTY(Editable, Category = "Interaction")
        int32 Priority = 0;

        PROPERTY(Editable, Category = "Interaction")
        bool bEnabled = true;

        // Fires on the peer whose player used it, so a networked game asks its host from here.
        PROPERTY(Hidden)
        TScriptDelegate<SInteractionEvent> OnInteract;
    };

    // Goes on the player, and names the one target it could use right now for the game's prompt to show.
    REFLECT(Component, Replicated, Category = "Gameplay")
    struct GAMEPLAYEXTRASRUNTIME_API SInteractionFocusComponent
    {
        GENERATED_BODY()

        // Uses the target when pressed or held. Unset only tracks the target.
        PROPERTY(Editable, Category = "Interaction")
        SInputActionHandle Action;

        PROPERTY(Editable, Category = "Interaction")
        EInteractionAim Aim = EInteractionAim::View;

        // Meters from the reach point to the nearest part of a target's body.
        PROPERTY(Editable, Category = "Interaction", ClampMin = 0.0f)
        float Range = 2.5f;

        // Height of the reach point above the entity's origin, about a shoulder.
        PROPERTY(Editable, Category = "Interaction")
        float ReachHeight = 1.5f;

        // Cosine of the widest angle off the aim, where 0.85 is about 30 degrees and -1 is any direction.
        PROPERTY(Editable, Category = "Interaction", ClampMin = -1.0f, ClampMax = 1.0f)
        float MinFacing = 0.85f;

        // Skips targets behind something solid.
        PROPERTY(Editable, Category = "Interaction")
        bool bNeedsLineOfSight = true;

        // Turn off while a menu or a conversation is open.
        PROPERTY(Editable, Category = "Interaction")
        bool bEnabled = true;

        // The target in reach, or the null entity.
        PROPERTY(Hidden, NoSerialize)
        ECS::FEntity Target = ECS::NullEntity;

        // The target's prompt, empty without one.
        PROPERTY(Hidden, NoSerialize)
        FString Prompt;

        // Where the target's prompt belongs in the world, only meaningful with a target.
        PROPERTY(Hidden, NoSerialize)
        FVector3 PromptLocation = FVector3(0.0f);

        // How far a hold has come, from zero to one.
        PROPERTY(Hidden, NoSerialize)
        float HoldFraction = 0.0f;

        FUNCTION()
        bool HasTarget() const { return !Target.IsNull(); }

        // Set by a press on the current target, so sliding onto another with the action down never uses it.
        bool bHolding = false;
    };

    template<>
    struct TEventFanOut<SInteractionEvent> : TEntityDelegateFanOut<SInteractionEvent, &SInteractionTargetComponent::OnInteract> {};
}
