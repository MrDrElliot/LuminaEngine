#pragma once

#include "Core/Object/ObjectMacros.h"
#include "World/Entity/Systems/ExclusiveSystem.h"
#include "SplineSurfaceSystem.generated.h"

namespace Lumina
{
    // Rebuilds the ribbon of every SSplineSurfaceComponent whose spline, settings or ground changed.
    REFLECT()
    class RUNTIME_API CSplineSurfaceSystem : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;
        void OnExclusiveUpdate(const SExclusiveContext& Context) override;
    };
}
