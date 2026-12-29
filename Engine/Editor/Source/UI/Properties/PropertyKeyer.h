#pragma once

#include "Containers/StringView.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
    class CStruct;
    class CWorld;

    enum class EPropertyKeyState : uint8
    {
        NotKeyable,
        NotAnimated,
        Animated,       // It has a curve, but no key at the playhead.
        Keyed,
        Changed,        // It has a key at the playhead, and has been edited since.
    };

    // An open sequence as the details panel sees it. A path is dotted from the component, such as PostProcess.Exposure.
    class IPropertyKeyer
    {
    public:

        virtual ~IPropertyKeyer() = default;

        NODISCARD virtual EPropertyKeyState GetKeyState(CWorld* World, ECS::FEntity Entity, const CStruct* Component, FStringView Path) const = 0;

        // Keys the value the entity holds at the playhead, or removes the key when it already holds that value.
        virtual void ToggleKey(CWorld* World, ECS::FEntity Entity, const CStruct* Component, FStringView Path) = 0;
    };
}
