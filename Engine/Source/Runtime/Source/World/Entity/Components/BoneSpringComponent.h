#pragma once

#include "Animation/BoneSprings.h"
#include "Containers/Name.h"
#include "Containers/Optional.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Math/Transform.h"
#include "Containers/Span.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Memory/SmartPtr.h"
#include "BoneSpringComponent.generated.h"

namespace Lumina
{
    class CBoneSpringProfile;

    struct FBoneSpringImpulse
    {
        FName    Bone;
        FVector3 Velocity = FVector3(0.0f);

        // The point in the world it lands on, or none to push whole bones.
        TOptional<FVector3> Location;
    };

    // What the animation pass knows about the frame a pose is being laid over.
    struct FBoneSpringFrame
    {
        FVector3 Gravity = FVector3(0.0f, -9.81f, 0.0f);
        double   Now = 0.0;

        // Paused, so the springs hold their swing instead of stepping.
        bool     bFrozen = false;
    };

    // Lets the profile's bones swing loosely on top of the animation as the character moves, turns and gets hit.
    REFLECT(Component, Replicated, Category = "Animation")
    struct RUNTIME_API SBoneSpringComponent
    {
        GENERATED_BODY()

        // Pushes the simulated bones at or below Bone, or every simulated bone when Bone is none, by a world velocity in meters a second.
        FUNCTION()
        void AddImpulse(const FName& Bone, const FVector3& Velocity);

        // A hit at a point in the world, which swings and turns the bone there and is passed on up the body by the profile's Hit Carry.
        FUNCTION()
        void AddImpulseAt(const FName& Bone, const FVector3& Velocity, const FVector3& Location);

        // Starts every bone again from its animation at rest, as after a teleport.
        FUNCTION()
        void ResetSimulation() { bNeedsReset = true; }

        // Whether the springs still move the pose, so a pose that repeats is laid over again rather than kept.
        bool IsActive() const;

        // Lays the springs over a pose the animation just produced, in the skeleton's bone order.
        void ApplyToPose(const FSkeletonResource& Skeleton, TSpan<FMatrix4> SkinningMatrices, const FTransform* World,
                         const FBoneSpringFrame& Frame, TVector<Anim::FBoneSpringDelta>& Scratch);

        PROPERTY(Editable, Required, Category = "Bone Springs", ToolTip = "Which bones react and how loosely. The mesh also needs an animation or animation graph component.")
        TStrongObjectPtr<CBoneSpringProfile> Profile;

        PROPERTY(Editable, Category = "Bone Springs", ToolTip = "Turning it off blends the bones back onto the animation over Blend Time.")
        bool bEnabled = true;

        PROPERTY(Editable, Category = "Bone Springs", ToolTip = "Whether moving, turning and gravity swing the bones. Off leaves them on the animation until something pushes them, which costs nothing in between.")
        bool bReactToMotion = true;

        PROPERTY(Editable, Category = "Bone Springs", ClampMin = 0.0f, ClampMax = 1.0f, ToolTip = "How much of the swing shows, on top of each bone's own weight.")
        float Weight = 1.0f;

        PROPERTY(Editable, Category = "Bone Springs", ClampMin = 0.1f, ClampMax = 4.0f, ToolTip = "Scales every bone's stiffness, below one for a looser character and above one for a tighter one.")
        float StiffnessScale = 1.0f;

        PROPERTY(Editable, Category = "Bone Springs", ClampMin = 0.0f, ClampMax = 2.0f, Units = "s", ToolTip = "Time to blend in when enabled and back out when disabled.")
        float BlendTime = 0.25f;

        // The profile resolved against the mesh's skeleton, shared with every character using both.
        TSharedPtr<const Anim::FBoneSpringRig> Rig;
        TVector<Anim::FBoneSpringState> BoneStates;
        TVector<FBoneSpringImpulse> PendingImpulses;

        FVector3 LastLocation = FVector3(0.0f);
        float    BlendAlpha = 0.0f;

        // World time of the last pose laid over, so a mesh animating at a reduced rate steps the whole gap at once.
        double   LastTime = -1.0;
        bool     bNeedsReset = true;

        // Still swinging from a push, for springs that do not react to motion.
        bool     bSwinging = false;
    };
}
