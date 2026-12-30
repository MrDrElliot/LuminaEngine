#pragma once

#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Renderer/SkeletonResource.h"

namespace Lumina
{
    namespace Anim
    {
        // Spring settings of one simulated bone, in the units the solver integrates with.
        struct FBoneSpring
        {
            float Frequency     = 4.0f;
            float DampingRatio  = 0.5f;
            float GravityScale  = 1.0f;
            float MaxAngle      = Math::Radians(25.0f);
            float MaxTwist      = 0.0f;
            float Weight        = 1.0f;
        };

        // A profile resolved against one skeleton, shared by every character that uses both.
        struct RUNTIME_API FBoneSpringRig
        {
            struct FSimBone
            {
                int32    Bone = 0;

                // Nearest simulated ancestor, whose swing carries this bone before its own.
                int32    ParentSim = -1;

                // Head and tip of the bone in bind space, both carried by the bone's own skinning matrix.
                FVector3 BindHead = FVector3(0.0f);
                FVector3 BindTip  = FVector3(0.0f);

                FBoneSpring Spring;
            };

            TVector<FSimBone> SimBones;

            // Every bone a swing moves, parents first, and the simulated bone whose swing moves it.
            TVector<int32> Affected;
            TVector<int32> AffectedDriver;

            const FSkeletonResource* Skeleton = nullptr;
            uint32 BindPoseGeneration = 0;
            uint32 ProfileGeneration = 0;
            int32  NumBones = 0;

            struct FBoneRequest
            {
                int32 Bone = 0;
                bool  bIncludeChildren = false;
                FBoneSpring Spring;
            };

            // A later request for the same bone replaces an earlier one, so a chain can carry an override on one link.
            void Build(const FSkeletonResource& InSkeleton, TSpan<const FBoneRequest> Requests);

            bool IsEmpty() const { return SimBones.IsEmpty(); }

            // A hit pushes the simulated bones at or below the bone it lands on, or else the nearest one above it.
            template<typename TFunc>
            void ForEachImpulseTarget(const FSkeletonResource& InSkeleton, int32 Bone, TFunc&& Func) const;
        };

        struct FBoneSpringState
        {
            // Tip and target tip in world orientation, measured from the entity origin so precision never depends on where it stands.
            FVector3 Tip       = FVector3(0.0f);
            FVector3 Velocity  = FVector3(0.0f);
            FVector3 TargetTip = FVector3(0.0f);

            // Where the animation alone has the tip, before any swinging parent carries it.
            FVector3 RestTip   = FVector3(0.0f);

            // Turned about its own length, in radians.
            float    Twist = 0.0f;
            float    TwistVelocity = 0.0f;

            RUNTIME_API bool IsAtRest() const;
        };

        // A bone's swing as a rigid motion of the mesh's own space.
        struct FBoneSpringDelta
        {
            FQuat    Rotation = FQuat::Identity();
            FVector3 Translation = FVector3(0.0f);
            FMatrix4 Motion = FMatrix4(1.0f);
            bool     bMoves = false;
        };

        struct FBoneSpringStep
        {
            float    DeltaTime = 0.0f;
            float    Weight = 1.0f;
            float    StiffnessScale = 1.0f;

            FQuat    EntityRotation = FQuat::Identity();
            float    EntityScale = 1.0f;

            // How far the entity origin moved since the last step, which the tips keep in the world by moving against it.
            FVector3 EntityMotion = FVector3(0.0f);
            FVector3 Gravity = FVector3(0.0f, -9.81f, 0.0f);

            // The bones ride along with the animation and the entity, so only a push or a swinging parent moves them.
            bool     bRideAnimation = false;

            // Starts every tip on its animated target at rest, for a first step or a teleport.
            bool     bReset = false;
        };

        // Lays the springs over SkinningMatrices and returns whether any bone moved off its animated pose.
        RUNTIME_API bool SolveBoneSprings(const FBoneSpringRig& Rig, TSpan<FBoneSpringState> States, TSpan<FBoneSpringDelta> Scratch,
                                                TSpan<FMatrix4> SkinningMatrices, const FBoneSpringStep& Step);

        // A push at a point swings the simulated bone there, turns it by how far off its middle it lands, and is passed up the body by Carry at each bone.
        RUNTIME_API void PushBoneSprings(const FBoneSpringRig& Rig, const FSkeletonResource& Skeleton, TSpan<FBoneSpringState> States, TSpan<const FMatrix4> SkinningMatrices,
                                            const FQuat& EntityRotation, float EntityScale, int32 Bone, const FVector3& Velocity, const FVector3& FromEntity, float Carry);

        template<typename TFunc>
        void FBoneSpringRig::ForEachImpulseTarget(const FSkeletonResource& InSkeleton, int32 Bone, TFunc&& Func) const
        {
            bool bAny = false;
            for (int32 Sim = 0; Sim < SimBones.Num(); ++Sim)
            {
                for (int32 Walk = SimBones[Sim].Bone; Walk >= 0; Walk = InSkeleton.Bones[Walk].ParentIndex)
                {
                    if (Walk == Bone)
                    {
                        Func(Sim);
                        bAny = true;
                        break;
                    }
                }
            }
            if (bAny)
            {
                return;
            }

            for (int32 Walk = Bone; Walk >= 0; Walk = InSkeleton.Bones[Walk].ParentIndex)
            {
                for (int32 Sim = 0; Sim < SimBones.Num(); ++Sim)
                {
                    if (SimBones[Sim].Bone == Walk)
                    {
                        Func(Sim);
                        return;
                    }
                }
            }
        }
    }
}
