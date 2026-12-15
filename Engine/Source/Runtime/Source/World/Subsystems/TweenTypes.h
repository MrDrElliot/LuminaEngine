#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Platform/GenericPlatform.h"
#include "World/ECS/Entity.h"
#include "TweenTypes.generated.h"

namespace Lumina
{
    // How a looping tween starts its next pass.
    REFLECT()
    enum class ETweenLoopMode : uint8
    {
        // Jumps back to the start and plays forward again.
        Restart,

        // Plays the sequence backward on every other pass, ending where it began.
        Yoyo,
    };

    // Which part of a transform a punch or shake offsets.
    REFLECT()
    enum class ETweenTransformChannel : uint8
    {
        Location,
        Rotation,
        Scale,
    };

    // Survives the tween it names, so a stale one reports false from IsRunning rather than dangling.
    REFLECT()
    struct RUNTIME_API STweenHandle
    {
        GENERATED_BODY()

        STweenHandle() = default;
        explicit STweenHandle(ECS::FEntity InEntity) : Id(static_cast<uint32>(InEntity) + 1) {}

        // One past the packed entity, so a zeroed handle from either language names nothing.
        PROPERTY(Hidden)
        uint32 Id = 0;

        ECS::FEntity Entity() const { return ECS::FEntity::FromPacked(Id - 1); }
        bool IsValid() const      { return Id != 0; }
        void Invalidate()         { Id = 0; }

        bool operator==(const STweenHandle& Other) const { return Id == Other.Id; }
    };
}
