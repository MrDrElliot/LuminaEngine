#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "World/ECS/Entity.h"

namespace Lumina::ECS
{
    class FRegistry;
}

namespace Lumina
{
    class CStruct;

    // Something on an entity that is set up so it will not work, such as a physics body with no collider.
    struct FEntityWarning
    {
        const CStruct*  Component = nullptr;
        FString         Text;
    };

    // Comes from a component's GetSetupWarning, a script's, and the PROPERTY(Required) and EditValidate rules of either.
    class EDITOR_API FEntityWarnings
    {
    public:

        NODISCARD static TVector<FEntityWarning> Collect(ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Every entity Collect would find something on.
        NODISCARD static THashSet<ECS::FEntity> FindAll(ECS::FRegistry& Registry);

        // Collect, asked again only twice a second for an entity drawn every frame.
        NODISCARD const TVector<FEntityWarning>& Get(ECS::FRegistry& Registry, ECS::FEntity Entity);

    private:

        struct FRemembered
        {
            TVector<FEntityWarning> Warnings;
            double                  NextCheck = 0.0;
        };

        THashMap<ECS::FEntity, FRemembered> Remembered;

        // The world those are from, since another reuses the same entity ids.
        const ECS::FRegistry*               RememberedFrom = nullptr;
    };
}
