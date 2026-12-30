#pragma once

#include "Animation/BoneSprings.h"
#include "Containers/Name.h"
#include "Containers/Vector.h"
#include "Assets/Asset.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Sync.h"
#include "Memory/SmartPtr.h"
#include "BoneSpringProfile.generated.h"

namespace Lumina
{
    class CSkeleton;

    // One bone that reacts to the character's motion, gravity and hits on top of its animation.
    REFLECT()
    struct RUNTIME_API SBoneSpringSettings
    {
        GENERATED_BODY()

        PROPERTY(Editable, Picker = "Bone")
        FName Bone;

        PROPERTY(Editable, ToolTip = "Also simulates every bone below it with these settings, for chains such as tails, hair, straps or a whole arm. A later entry for one of those bones overrides it.")
        bool bIncludeChildren = false;

        PROPERTY(Editable, ClampMin = 0.1f, ClampMax = 30.0f, Units = "Hz", ToolTip = "How quickly the bone springs back to its animation. Low values swing loosely, high values barely move.")
        float Stiffness = 4.0f;

        PROPERTY(Editable, ClampMin = 0.0f, ClampMax = 2.0f, ToolTip = "One settles without overshoot, lower values wobble before they settle.")
        float Damping = 0.5f;

        PROPERTY(Editable, ClampMin = 0.0f, ClampMax = 4.0f, ToolTip = "How much the bone sags under the world's gravity.")
        float GravityScale = 1.0f;

        PROPERTY(Editable, ClampMin = 0.0f, ClampMax = 90.0f, Units = "deg", ToolTip = "Furthest the bone may swing away from its animation.")
        float MaxAngle = 25.0f;

        PROPERTY(Editable, ClampMin = 0.0f, ClampMax = 90.0f, Units = "deg", ToolTip = "Furthest a hit off to one side may turn the bone about its own length.")
        float MaxTwist = 0.0f;

        PROPERTY(Editable, ClampMin = 0.0f, ClampMax = 1.0f, ToolTip = "How much of the swing shows on this bone.")
        float Weight = 1.0f;
    };

    // Which bones of a character react physically and how loosely, shared by every character that uses it.
    REFLECT()
    class RUNTIME_API CBoneSpringProfile : public CAsset
    {
        GENERATED_BODY()

    public:

        void PostLoad() override;
        void PostPropertyChange(FProperty* ChangedProperty) override;

        PROPERTY(Editable, EditorOnly, Category = "Preview", ToolTip = "Skeleton whose bones the bone pickers list. Any skeleton with the same bone names can use the profile.")
        TStrongObjectPtr<CSkeleton> Skeleton;

        PROPERTY(Editable, Category = "Bones")
        TVector<SBoneSpringSettings> Bones;

        PROPERTY(Editable, Category = "Bones", ClampMin = 0.0f, ClampMax = 1.0f, ToolTip = "How much of a hit each bone passes on to the simulated bone above it.")
        float HitCarry = 0.5f;

        // Built on first use for each skeleton and shared, so thousands of characters cost one rig.
        TSharedPtr<const Anim::FBoneSpringRig> ResolveRig(const FSkeletonResource& InSkeleton);

        uint32 GetGeneration() const { return Generation.load(std::memory_order_relaxed); }

    private:

        void InvalidateRigs();

        TAtomic<uint32> Generation{ 1 };
        FMutex RigLock;
        TVector<TSharedPtr<const Anim::FBoneSpringRig>> Rigs;
    };
}
