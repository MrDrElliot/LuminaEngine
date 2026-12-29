#pragma once

#include "Containers/Name.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "MorphPose.generated.h"

namespace Lumina
{
    // How far one blend shape is applied, from 0 at rest to 1 at the shape as sculpted. Below 0 bends the other way.
    REFLECT()
    struct RUNTIME_API SMorphTargetWeight
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        FName Target;

        PROPERTY(Editable, ClampMin = -1.0f, ClampMax = 1.0f)
        float Weight = 0.0f;

        bool operator==(const SMorphTargetWeight&) const = default;
    };

    // Blend shapes held at a weight, each named at most once. Its owner exposes GetMorphTargetNames as a FUNCTION, which the editor draws a slider for each of.
    REFLECT()
    struct RUNTIME_API SMorphWeights
    {
        GENERATED_BODY()

        const SMorphTargetWeight* Find(const FName& Target) const;

        void Set(const FName& Target, float Weight);

        // False when nothing was there to remove.
        bool Remove(const FName& Target);

        PROPERTY(Editable)
        TVector<SMorphTargetWeight> Entries;

        bool operator==(const SMorphWeights&) const = default;
    };

    // A named mix of blend shapes, such as a smile made of six of them.
    REFLECT()
    struct RUNTIME_API SMorphPose
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        FName Name;

        PROPERTY(Editable)
        SMorphWeights Weights;

        bool operator==(const SMorphPose&) const = default;
    };
}
