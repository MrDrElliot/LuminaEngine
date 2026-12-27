#pragma once

#include "Containers/Name.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Physics/Ray/RayCast.h"
#include "World/ECS/Entity.h"
#include "Core/Math/Quat/Quat.h"
#include "Core/Math/Transform.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "AnimationSubsystem.generated.h"

namespace Lumina
{
    class CAnimation;
    class CAnimationMontage;

    // Animation on an entity's graph and montages, and its skeleton's bones and sockets.
    REFLECT()
    class RUNTIME_API CAnimationSubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        //~ The simple single clip backend, SSimpleAnimationComponent.

        /** Adds the component if the entity has none, which is why this is the one call that cannot no-op. */
        FUNCTION()
        void Play(ECS::FEntity Entity, CAnimation* Clip, bool bLoop = false,
            float Speed = 1.0f);

        FUNCTION()
        void Stop(ECS::FEntity Entity);

        FUNCTION()
        void Pause(ECS::FEntity Entity);

        FUNCTION()
        void Resume(ECS::FEntity Entity);

        FUNCTION()
        bool IsPlaying(ECS::FEntity Entity);

        FUNCTION()
        bool IsFinished(ECS::FEntity Entity);

        FUNCTION()
        void SetSpeed(ECS::FEntity Entity, float Speed);

        FUNCTION()
        void SetTime(ECS::FEntity Entity, float Time);

        FUNCTION()
        float GetTime(ECS::FEntity Entity);

        //~ Graph parameters, which live as fields on the graph's own parameter struct.

        FUNCTION()
        void SetFloat(ECS::FEntity Entity, const FName& Name, float Value);

        FUNCTION()
        float GetFloat(ECS::FEntity Entity, const FName& Name, float Default = 0.0f);

        FUNCTION()
        void SetBool(ECS::FEntity Entity, const FName& Name, bool bValue);

        FUNCTION()
        bool GetBool(ECS::FEntity Entity, const FName& Name, bool bDefault = false);

        FUNCTION()
        bool HasParameter(ECS::FEntity Entity, const FName& Name);

        //~ Montages. The graph must contain a matching slot node for anything to show.

        /** Zero when it did not start. An empty section starts at the montage's first one. */
        FUNCTION()
        uint32 PlayMontage(ECS::FEntity Entity, CAnimationMontage* Montage,
            float PlayRate = 1.0f, const FName& Section = FName());

        /** A null montage stops every one playing on the entity. */
        FUNCTION()
        void StopMontage(ECS::FEntity Entity, CAnimationMontage* Montage,
            float BlendOutTime = -1.0f);

        FUNCTION()
        bool JumpToMontageSection(ECS::FEntity Entity, CAnimationMontage* Montage,
            const FName& Section);

        FUNCTION()
        bool SetNextMontageSection(ECS::FEntity Entity, CAnimationMontage* Montage,
            const FName& Section);

        /** A null montage asks whether any montage is playing at all. */
        FUNCTION()
        bool IsMontagePlaying(ECS::FEntity Entity, CAnimationMontage* Montage);

        FUNCTION()
        float GetMontagePosition(ECS::FEntity Entity, CAnimationMontage* Montage);

        FUNCTION()
        float GetMontageWeight(ECS::FEntity Entity, CAnimationMontage* Montage);

        FUNCTION()
        void SetMontagePlayRate(ECS::FEntity Entity, CAnimationMontage* Montage,
            float PlayRate);

        FUNCTION()
        FName GetMontageSection(ECS::FEntity Entity, CAnimationMontage* Montage);

        /** Parents Child under Parent and keeps it glued to the named socket each frame. */
        FUNCTION()
        void AttachEntityToSocket(ECS::FEntity Child, ECS::FEntity Parent,
            const FName& SocketOrBone);

        /** Stops following the socket and detaches to the world root, preserving the world transform. */
        FUNCTION()
        void DetachEntityFromSocket(ECS::FEntity Entity);

        FUNCTION()
        bool HasSocket(ECS::FEntity Entity, const FName& SocketOrBone);

        /** Every socket authored on the entity's mesh or skeleton, which leaves out the bones that also work as sockets. */
        FUNCTION()
        void GetSocketNames(ECS::FEntity Entity, TVector<FName>& Out);

        /** World-space socket transform, identity when it does not resolve. */
        FUNCTION()
        FTransform GetSocketTransform(ECS::FEntity Entity, const FName& SocketOrBone);

        /** World-space socket location, zero when it does not resolve. */
        FUNCTION()
        FVector3 GetSocketLocation(ECS::FEntity Entity, const FName& SocketOrBone);

        /** World-space socket rotation, identity when it does not resolve. */
        FUNCTION()
        FQuat GetSocketRotation(ECS::FEntity Entity, const FName& SocketOrBone);

        /** Bone name for a skeleton bone index such as a hit result's, NAME_None when out of range. */
        FUNCTION()
        FName GetBoneName(ECS::FEntity Entity, int32 BoneIndex);

        FUNCTION()
        int32 GetBoneIndex(ECS::FEntity Entity, const FName& BoneName);

        /** Every bone in skeleton order, so a name's position is its bone index. */
        FUNCTION()
        void GetBoneNames(ECS::FEntity Entity, TVector<FName>& Out);

        /** NAME_None for the root or a bone the skeleton does not have. */
        FUNCTION()
        FName GetParentBone(ECS::FEntity Entity, const FName& BoneName);

        /** Bone whose joint is nearest WorldLocation. RaycastBones tells which one a shot struck. */
        FUNCTION()
        FName FindClosestBone(ECS::FEntity Entity, FVector3 WorldLocation);

        /** Where a line first meets the posed skin of Entity's skeletal mesh and the bone it struck, for hits finer than its capsule. Radius widens the line, for a swing. */
        FUNCTION()
        SRayResult RaycastBones(ECS::FEntity Entity, FVector3 Start, FVector3 End, float Radius = 0.0f);

        /** The same against every skeletal mesh but Ignored. Walls do not stop it, so end the line where a physics ray does. */
        FUNCTION()
        SRayResult RaycastNearestBones(FVector3 Start, FVector3 End, float Radius = 0.0f, ECS::FEntity Ignored = ECS::NullEntity);

        // The same against only the entities Accept lets through.
        TOptional<SRayResult> RaycastBonesWhere(const FVector3& Start, const FVector3& End, float Radius, TFunctionRef<bool(ECS::FEntity)> Accept);

        /** Drives Follower's skeletal mesh from Leader's pose instead of its own animation. A null Leader follows the nearest parent with a skeletal mesh. */
        FUNCTION()
        void SetLeaderPose(ECS::FEntity Follower, ECS::FEntity Leader);

        /** Stops Follower copying a leader, so its own animation drives it again. */
        FUNCTION()
        void ClearLeaderPose(ECS::FEntity Follower);

        /** The entity whose pose Follower ends up copying, null when it follows nothing. */
        FUNCTION()
        ECS::FEntity GetLeaderPose(ECS::FEntity Follower);
    };
}
