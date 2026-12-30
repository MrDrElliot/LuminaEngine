#include "RuntimePCH.h"
#include "BoneSprings.h"

#include "Containers/Algorithm.h"

namespace Lumina::Anim
{
    namespace
    {
        // Below this a bone has no direction to swing, as with a zero-length twist or helper bone.
        constexpr float kMinBoneLength = 1e-3f;

        // A swing smaller than this leaves the bone on the animation, so a settled character writes nothing.
        constexpr float kMinSwingSquared = 1e-8f;

        // Steps longer than this are split, so a reduced update rate keeps the springs as stiff as authored.
        constexpr float kMaxSubstep = 1.0f / 30.0f;
        constexpr int32 kMaxSubsteps = 4;

        constexpr float kMinTwist = 1e-4f;

        // A push lands with at least this much leverage, or one near a bone's middle would spin it.
        constexpr float kMinLever = 0.08f;

        constexpr float kRestOffset = 1e-3f;
        constexpr float kRestSpeed  = 2e-2f;

        FVector3 BindPosition(const FSkeletonResource& Skeleton, int32 Bone)
        {
            const FVector4& Column = Skeleton.BindGlobalMatrices[Bone][3];
            return FVector3(Column.x, Column.y, Column.z);
        }

        bool IsAtOrBelow(const FSkeletonResource& Skeleton, int32 Bone, int32 Ancestor)
        {
            for (int32 Walk = Bone; Walk >= 0; Walk = Skeleton.Bones[Walk].ParentIndex)
            {
                if (Walk == Ancestor)
                {
                    return true;
                }
            }
            return false;
        }

        // Parents first, whatever order the skeleton stores its bones in.
        TVector<int32> HierarchyOrder(const FSkeletonResource& Skeleton)
        {
            const int32 NumBones = Skeleton.GetNumBones();
            TVector<int32> Depth;
            Depth.Init(-1, NumBones);
            int32 MaxDepth = 0;
            for (int32 Bone = 0; Bone < NumBones; ++Bone)
            {
                int32 Steps = 0;
                for (int32 Walk = Skeleton.Bones[Bone].ParentIndex; Walk >= 0 && Steps <= NumBones; Walk = Skeleton.Bones[Walk].ParentIndex)
                {
                    ++Steps;
                }
                Depth[Bone] = Steps;
                MaxDepth = Math::Max(MaxDepth, Steps);
            }

            TVector<int32> Order;
            Order.Reserve(NumBones);
            for (int32 Level = 0; Level <= MaxDepth; ++Level)
            {
                for (int32 Bone = 0; Bone < NumBones; ++Bone)
                {
                    if (Depth[Bone] == Level)
                    {
                        Order.Add(Bone);
                    }
                }
            }
            return Order;
        }

        // The children's heads average to where the bone points, which lands a spine between the neck and collarbones and a hand mid-palm.
        bool FindBindTip(const FSkeletonResource& Skeleton, int32 Bone, FVector3& OutTip)
        {
            const FVector3 Head = BindPosition(Skeleton, Bone);
            FVector3 Sum(0.0f);
            int32 NumChildren = 0;
            for (int32 Child = 0; Child < Skeleton.GetNumBones(); ++Child)
            {
                if (Skeleton.Bones[Child].ParentIndex == Bone)
                {
                    Sum += BindPosition(Skeleton, Child);
                    ++NumChildren;
                }
            }

            if (NumChildren > 0)
            {
                OutTip = Sum / (float)NumChildren;
            }
            else
            {
                // A leaf carries on along its parent's direction for half the parent's length.
                const int32 Parent = Skeleton.Bones[Bone].ParentIndex;
                if (Parent < 0)
                {
                    return false;
                }
                const FVector3 FromParent = Head - BindPosition(Skeleton, Parent);
                OutTip = Head + FromParent * 0.5f;
            }
            return Math::Length(OutTip - Head) >= kMinBoneLength;
        }
    }

    void FBoneSpringRig::Build(const FSkeletonResource& InSkeleton, TSpan<const FBoneRequest> Requests)
    {
        SimBones.Reset();
        Affected.Reset();
        AffectedDriver.Reset();
        Skeleton           = &InSkeleton;
        BindPoseGeneration = InSkeleton.BindPoseGeneration;
        NumBones           = InSkeleton.GetNumBones();

        if (NumBones == 0 || !InSkeleton.HasBindGlobalMatrices())
        {
            return;
        }

        TVector<int32> RequestOf;
        RequestOf.Init(-1, NumBones);
        for (int32 Request = 0; Request < (int32)Requests.Num(); ++Request)
        {
            const FBoneRequest& Entry = Requests[Request];
            if (!InSkeleton.IsBoneIndexValid(Entry.Bone))
            {
                continue;
            }
            for (int32 Bone = 0; Bone < NumBones; ++Bone)
            {
                if (Bone == Entry.Bone || (Entry.bIncludeChildren && IsAtOrBelow(InSkeleton, Bone, Entry.Bone)))
                {
                    RequestOf[Bone] = Request;
                }
            }
        }

        TVector<int32> SimOf;
        SimOf.Init(-1, NumBones);
        TVector<int32> DriverOf;
        DriverOf.Init(-1, NumBones);

        for (const int32 Bone : HierarchyOrder(InSkeleton))
        {
            const int32 Parent = InSkeleton.Bones[Bone].ParentIndex;
            const int32 ParentDriver = Parent >= 0 ? DriverOf[Parent] : -1;

            FVector3 Tip;
            if (RequestOf[Bone] >= 0 && FindBindTip(InSkeleton, Bone, Tip))
            {
                FSimBone& Sim = SimBones.AddDefaultedGetRef();
                Sim.Bone      = Bone;
                Sim.ParentSim = ParentDriver;
                Sim.BindHead  = BindPosition(InSkeleton, Bone);
                Sim.BindTip   = Tip;
                Sim.Spring    = Requests[RequestOf[Bone]].Spring;
                SimOf[Bone]   = SimBones.Num() - 1;
            }

            DriverOf[Bone] = SimOf[Bone] >= 0 ? SimOf[Bone] : ParentDriver;
            if (DriverOf[Bone] >= 0)
            {
                Affected.Add(Bone);
                AffectedDriver.Add(DriverOf[Bone]);
            }
        }
    }

    namespace
    {
        FVector3 ClampToCone(const FVector3& Dir, const FVector3& RestDir, float MaxAngle)
        {
            const float CosAngle = Math::Dot(Dir, RestDir);
            const float CosMax = Math::Cos(MaxAngle);
            if (CosAngle >= CosMax)
            {
                return Dir;
            }
            const FVector3 Side = Dir - RestDir * CosAngle;
            const float SideLength = Math::Length(Side);
            return SideLength > 1e-6f ? RestDir * CosMax + Side * (Math::Sin(MaxAngle) / SideLength) : RestDir;
        }

        // One implicit spring step, which stays stable at any stiffness and any step length.
        void StepSpring(FBoneSpringState& State, const FVector3& Head, const FVector3& Target, float Length,
                        const FBoneSpring& Spring, const FBoneSpringStep& Step, float Dt, const FVector3& TargetVelocity)
        {
            const float Omega   = Math::TwoPi<float>() * Spring.Frequency * Step.StiffnessScale;
            const float Stiff   = Omega * Omega;
            const float Damping = 2.0f * Spring.DampingRatio * Omega;

            // Damping pulls toward the target's own velocity, so steady running leans nothing and only a change of motion swings a limb.
            const FVector3 Previous = State.Tip;
            const FVector3 Force = (Target - State.Tip) * Stiff + TargetVelocity * Damping + Step.Gravity * Spring.GravityScale;
            State.Velocity = (State.Velocity + Force * Dt) / (1.0f + Dt * Damping + Dt * Dt * Stiff);

            const FVector3 RestDir = (Target - Head) / Length;
            FVector3 Swung = State.Tip + State.Velocity * Dt - Head;
            const float SwungLength = Math::Length(Swung);
            const FVector3 Dir = ClampToCone(SwungLength > 1e-6f ? Swung / SwungLength : RestDir, RestDir, Spring.MaxAngle);

            State.Tip = Head + Dir * Length;
            State.Velocity = (State.Tip - Previous) / Dt;
        }

        void StepTwist(FBoneSpringState& State, const FBoneSpring& Spring, float StiffnessScale, float Dt)
        {
            const float Omega = Math::TwoPi<float>() * Spring.Frequency * StiffnessScale;
            State.TwistVelocity = (State.TwistVelocity - State.Twist * Omega * Omega * Dt) / (1.0f + Dt * 2.0f * Spring.DampingRatio * Omega + Dt * Dt * Omega * Omega);
            const float Turned = State.Twist + State.TwistVelocity * Dt;
            State.Twist = Math::Clamp(Turned, -Spring.MaxTwist, Spring.MaxTwist);
            State.TwistVelocity = Turned == State.Twist ? State.TwistVelocity : 0.0f;
        }
    }

    bool FBoneSpringState::IsAtRest() const
    {
        return Math::LengthSquared(Tip - TargetTip) < kRestOffset * kRestOffset && Math::LengthSquared(Velocity) < kRestSpeed * kRestSpeed
            && Math::Abs(Twist) < kRestOffset && Math::Abs(TwistVelocity) < kRestSpeed;
    }

    void PushBoneSprings(const FBoneSpringRig& Rig, const FSkeletonResource& Skeleton, TSpan<FBoneSpringState> States, TSpan<const FMatrix4> SkinningMatrices,
                         const FQuat& EntityRotation, float EntityScale, int32 Bone, const FVector3& Velocity, const FVector3& FromEntity, float Carry)
    {
        int32 Struck = -1;
        for (int32 Walk = Bone; Walk >= 0 && Struck < 0; Walk = Skeleton.Bones[Walk].ParentIndex)
        {
            Struck = Algo::IndexOfIf(Rig.SimBones, [Walk](const FBoneSpringRig::FSimBone& Sim) { return Sim.Bone == Walk; });
        }
        // Hips are seldom simulated themselves, so what they carry is pushed instead.
        if (Struck < 0)
        {
            Struck = Algo::IndexOfIf(Rig.SimBones, [&Skeleton, Bone](const FBoneSpringRig::FSimBone& Sim) { return IsAtOrBelow(Skeleton, Sim.Bone, Bone); });
        }

        FVector3 Push = Velocity;
        for (int32 Index = Struck; Index >= 0; Index = Rig.SimBones[Index].ParentSim)
        {
            const FBoneSpringRig::FSimBone& Sim = Rig.SimBones[Index];
            const FVector3 Head = EntityRotation * (Math::TransformPoint(SkinningMatrices[Sim.Bone], Sim.BindHead) * EntityScale);
            const FVector3 Tip  = EntityRotation * (Math::TransformPoint(SkinningMatrices[Sim.Bone], Sim.BindTip) * EntityScale);
            const float Length  = Math::Length(Tip - Head);
            if (Length >= kMinBoneLength)
            {
                const FVector3 Axis = (Tip - Head) / Length;
                const FVector3 Reach = FromEntity - Head;
                const FVector3 Lever = Reach - Axis * Math::Dot(Reach, Axis);
                States[Index].Velocity += Push;
                States[Index].TwistVelocity += Math::Dot(Math::Cross(Lever, Push), Axis) / Math::Max(Math::LengthSquared(Lever), kMinLever * kMinLever);
            }
            Push *= Carry;
        }
    }

    bool SolveBoneSprings(const FBoneSpringRig& Rig, TSpan<FBoneSpringState> States, TSpan<FBoneSpringDelta> Scratch,
                                TSpan<FMatrix4> SkinningMatrices, const FBoneSpringStep& Step)
    {
        const int32 NumSim = Rig.SimBones.Num();
        if (NumSim == 0 || (int32)States.Num() < NumSim || (int32)Scratch.Num() < NumSim
            || (int32)SkinningMatrices.Num() < Rig.NumBones)
        {
            return false;
        }

        // A frozen step still lays the held swing over the new pose, so pausing or scrubbing never snaps the bones back.
        const bool bIntegrate = Step.DeltaTime > 0.0f;
        const int32 NumSubsteps = bIntegrate ? Math::Clamp((int32)Math::Ceil(Step.DeltaTime / kMaxSubstep), 1, kMaxSubsteps) : 0;
        const float Dt = bIntegrate ? Step.DeltaTime / (float)NumSubsteps : 0.0f;
        const FQuat ToWorld = Step.EntityRotation;
        const FQuat ToMesh  = Math::Conjugate(ToWorld);
        const float Weight  = Math::Clamp(Step.Weight, 0.0f, 1.0f);

        bool bAnyMoves = false;
        for (int32 Index = 0; Index < NumSim; ++Index)
        {
            const FBoneSpringRig::FSimBone& Sim = Rig.SimBones[Index];
            FBoneSpringState& State = States[Index];
            FBoneSpringDelta& Delta = Scratch[Index];

            const FMatrix4& Skin = SkinningMatrices[Sim.Bone];
            FVector3 Head = Math::TransformPoint(Skin, Sim.BindHead);
            FVector3 Tip  = Math::TransformPoint(Skin, Sim.BindTip);
            const FVector3 RestTip = ToWorld * (Tip * Step.EntityScale);

            // A swinging parent carries this bone along before it swings on its own.
            const FBoneSpringDelta* Parent = Sim.ParentSim >= 0 && Scratch[Sim.ParentSim].bMoves ? &Scratch[Sim.ParentSim] : nullptr;
            if (Parent != nullptr)
            {
                Head = Parent->Rotation * Head + Parent->Translation;
                Tip  = Parent->Rotation * Tip + Parent->Translation;
                Delta = *Parent;
            }
            else
            {
                Delta = FBoneSpringDelta();
            }

            const FVector3 HeadWorld   = ToWorld * (Head * Step.EntityScale);
            const FVector3 TargetWorld = ToWorld * (Tip * Step.EntityScale);
            const float Length = Math::Length(TargetWorld - HeadWorld);
            if (Length < kMinBoneLength || Step.bReset)
            {
                State.Tip       = TargetWorld;
                State.TargetTip = TargetWorld;
                State.RestTip   = RestTip;
                State.Velocity  = FVector3(0.0f);
                State.Twist     = State.TwistVelocity = 0.0f;
                continue;
            }

            const FVector3 RestDir = (TargetWorld - HeadWorld) / Length;
            if (bIntegrate)
            {
                const FVector3 Carried = Step.bRideAnimation ? RestTip - State.RestTip : -Step.EntityMotion;
                State.Tip       += Carried;
                State.TargetTip += Carried;
                State.RestTip    = RestTip;

                // The target is swept linearly across the substeps, so a long step still feels the motion it covered.
                const FVector3 TargetVelocity = (TargetWorld - State.TargetTip) / Step.DeltaTime;
                for (int32 Substep = 1; Substep <= NumSubsteps; ++Substep)
                {
                    const float Alpha = (float)Substep / (float)NumSubsteps;
                    const FVector3 SweptTarget = State.TargetTip + (TargetWorld - State.TargetTip) * Alpha;
                    const FVector3 SweptHead   = SweptTarget - (TargetWorld - HeadWorld);
                    StepSpring(State, SweptHead, SweptTarget, Length, Sim.Spring, Step, Dt, TargetVelocity);
                    StepTwist(State, Sim.Spring, Step.StiffnessScale, Dt);
                }
                State.TargetTip = TargetWorld;
            }

            const FVector3 Held = State.Tip - HeadWorld;
            const float HeldLength = Math::Length(Held);
            const FVector3 SimDir = HeldLength > 1e-6f ? ClampToCone(Held / HeldLength, RestDir, Sim.Spring.MaxAngle) : RestDir;
            const float BoneWeight = Weight * Math::Clamp(Sim.Spring.Weight, 0.0f, 1.0f);
            const FVector3 Shown = BoneWeight >= 1.0f ? SimDir : Math::Normalize(RestDir + (SimDir - RestDir) * BoneWeight);
            const float Turned = State.Twist * BoneWeight;
            if (Math::LengthSquared(Math::Cross(RestDir, Shown)) < kMinSwingSquared && Math::Abs(Turned) < kMinTwist)
            {
                continue;
            }

            // Swung about its head in world orientation, then carried back into the mesh's own space.
            const FQuat Swing = ToMesh * Math::RotationBetween(RestDir, Shown) * Math::AngleAxis(Turned, RestDir) * ToWorld;
            const FQuat ParentRotation = Delta.Rotation;
            const FVector3 ParentTranslation = Delta.Translation;
            Delta.Rotation    = Math::Normalize(Swing * ParentRotation);
            Delta.Translation = Swing * (ParentTranslation - Head) + Head;
            Delta.bMoves      = true;
            bAnyMoves         = true;
        }

        if (!bAnyMoves)
        {
            return false;
        }

        for (int32 Index = 0; Index < NumSim; ++Index)
        {
            FBoneSpringDelta& Delta = Scratch[Index];
            if (Delta.bMoves)
            {
                Delta.Motion = Math::ToMatrix4(Delta.Rotation);
                Delta.Motion[3] = FVector4(Delta.Translation, 1.0f);
            }
        }

        for (int32 Index = 0; Index < Rig.Affected.Num(); ++Index)
        {
            const FBoneSpringDelta& Delta = Scratch[Rig.AffectedDriver[Index]];
            if (Delta.bMoves)
            {
                FMatrix4& Skin = SkinningMatrices[Rig.Affected[Index]];
                Skin = Delta.Motion * Skin;
            }
        }
        return true;
    }
}
