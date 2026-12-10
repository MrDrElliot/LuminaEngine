#pragma once

#include "Core/LuminaMacros.h"
#include "Platform/GenericPlatform.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
    enum class EPrimitiveSource : uint8
    {
        StaticMesh,
        DynamicMesh,
        SkeletalMesh,
        Foliage,
        Num,

        AnySource = 0xFF,
    };

    enum class EPrimitiveDirty : uint32
    {
        None                = 0,
        // A world matrix move refreshes the transform and the world cull sphere and nothing else.
        Transform           = 1u << 0,
        Data                = 1u << 1,
        // SInheritedDisabledTag added or removed.
        Visibility          = 1u << 2,
        // Component or entity added or destroyed.
        Membership          = 1u << 3,

        All                 = Transform | Data | Visibility | Membership,
    };
    ENUM_CLASS_FLAGS(EPrimitiveDirty);

    // One entity a primitive set re-reads this sync, gathered from change ticks, removal logs and the set's own requests.
    struct FPrimitiveChange
    {
        ECS::FEntity        Entity;
        EPrimitiveSource    Source;
        EPrimitiveDirty     Flags;
    };

    // In the registry context, bumped by a world whose registry was rebuilt, so every primitive set reading it starts over.
    struct FRenderRescanRequest
    {
        uint32 Generation = 0;
    };
}
