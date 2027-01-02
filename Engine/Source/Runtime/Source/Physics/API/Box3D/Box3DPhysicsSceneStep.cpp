#include "RuntimePCH.h"
#include "World/ECS/Registry.h"
#include "Box3DPhysicsScene.h"
#include "World/Entity/Components/EntityTags.h"

#include "Box3DCharacterHandle.h"
#include "Box3DRagdollHandle.h"
#include "Box3DInternal.h"
#include "Box3DPhysics.h"
#include "Box3DUtils.h"

#include "Core/Console/ConsoleVariable.h"
#include "Log/Log.h"
#include "Platform/Time/PlatformTime.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Events/CollisionEvent.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/Entity/EntityUtils.h"
#include "World/World.h"
#include "World/Entity/TransformBatch.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina::Physics
{
    // Matches the propagation's own range fan-out point, below which a job costs more than the work.
    static constexpr uint32 InterpParallelThreshold = 1000;

    // Marks in a drained move's slot, for a slot made by this drain and for a body gameplay places itself.
    static constexpr uint32 kDrainNewSlot = 1u << 31;
    static constexpr uint32 kDrainAuthoredKinematic = ~kDrainNewSlot;

    // Wall time catching up may spend in a frame, in fixed steps of simulated time.
    static constexpr double kCatchUpBudgetSteps = 2.0;

    // How fast the measured step cost follows a change, so one slow step does not drop a frame's worth of time.
    static constexpr double kStepCostSmoothing = 0.2;

    void FBox3DPhysicsScene::Simulate()
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();

        BulkCreateRigidBodies(Registry);

        Registry.View<SCharacterPhysicsComponent>().ForEach([&](ECS::FEntity EntityID, SCharacterPhysicsComponent&)
        {
            OnCharacterComponentConstructed(Registry, EntityID);
        });

        SynchronizeBodies();

        Registry.GetSignals<SCharacterPhysicsComponent>().OnConstruct.Connect<&FBox3DPhysicsScene::OnCharacterComponentConstructed>(this);
        Registry.GetSignals<SCharacterPhysicsComponent>().OnDestroy.Connect<&FBox3DPhysicsScene::OnCharacterComponentDestroyed>(this);
        Registry.GetSignals<SCharacterPhysicsComponent>().OnUpdate.Connect<&FBox3DPhysicsScene::OnCharacterComponentUpdated>(this);
        Registry.GetSignals<SCharacterMovementComponent>().OnUpdate.Connect<&FBox3DPhysicsScene::OnCharacterComponentUpdated>(this);

        ForEachColliderType([&]<typename TCollider>()
        {
            Registry.GetSignals<TCollider>().OnConstruct.template Connect<&FBox3DPhysicsScene::OnColliderComponentAdded>(this);
            Registry.GetSignals<TCollider>().OnUpdate.template Connect<&FBox3DPhysicsScene::OnColliderComponentAdded>(this);
            Registry.GetSignals<TCollider>().OnDestroy.template Connect<&FBox3DPhysicsScene::OnColliderComponentRemoved>(this);
        });

        Registry.GetSignals<SRigidBodyComponent>().OnUpdate.Connect<&FBox3DPhysicsScene::OnRigidBodyComponentUpdated>(this);
        Registry.GetSignals<SRigidBodyComponent>().OnConstruct.Connect<&FBox3DPhysicsScene::OnRigidBodyComponentConstructed>(this);
        Registry.GetSignals<SRigidBodyComponent>().OnDestroy.Connect<&FBox3DPhysicsScene::OnRigidBodyComponentDestroyed>(this);

        Registry.GetSignals<SPhysicsConstraintComponent>().OnConstruct.Connect<&FBox3DPhysicsScene::OnConstraintComponentConstructed>(this);
        Registry.GetSignals<SPhysicsConstraintComponent>().OnDestroy.Connect<&FBox3DPhysicsScene::OnConstraintComponentDestroyed>(this);

        Registry.GetSignals<SInheritedDisabledTag>().OnConstruct.Connect<&FBox3DPhysicsScene::OnEntityDisablingChanged>(this);
        Registry.GetSignals<SInheritedDisabledTag>().OnDestroy.Connect<&FBox3DPhysicsScene::OnEntityDisablingChanged>(this);

        Registry.View<SPhysicsConstraintComponent>().ForEach([&](ECS::FEntity E, SPhysicsConstraintComponent& C)
        {
            C.ConstraintID = 0;
            PendingConstraintCreations.Add(E);
        });
    }

    void FBox3DPhysicsScene::StopSimulate()
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();

        Registry.GetSignals<SCharacterPhysicsComponent>().OnConstruct.Disconnect<&FBox3DPhysicsScene::OnCharacterComponentConstructed>(this);
        Registry.GetSignals<SCharacterPhysicsComponent>().OnDestroy.Disconnect<&FBox3DPhysicsScene::OnCharacterComponentDestroyed>(this);
        Registry.GetSignals<SCharacterPhysicsComponent>().OnUpdate.Disconnect<&FBox3DPhysicsScene::OnCharacterComponentUpdated>(this);
        Registry.GetSignals<SCharacterMovementComponent>().OnUpdate.Disconnect<&FBox3DPhysicsScene::OnCharacterComponentUpdated>(this);

        ForEachColliderType([&]<typename TCollider>()
        {
            Registry.GetSignals<TCollider>().OnConstruct.template Disconnect<&FBox3DPhysicsScene::OnColliderComponentAdded>(this);
            Registry.GetSignals<TCollider>().OnUpdate.template Disconnect<&FBox3DPhysicsScene::OnColliderComponentAdded>(this);
            Registry.GetSignals<TCollider>().OnDestroy.template Disconnect<&FBox3DPhysicsScene::OnColliderComponentRemoved>(this);
        });

        Registry.GetSignals<SRigidBodyComponent>().OnUpdate.Disconnect<&FBox3DPhysicsScene::OnRigidBodyComponentUpdated>(this);
        Registry.GetSignals<SRigidBodyComponent>().OnConstruct.Disconnect<&FBox3DPhysicsScene::OnRigidBodyComponentConstructed>(this);
        Registry.GetSignals<SRigidBodyComponent>().OnDestroy.Disconnect<&FBox3DPhysicsScene::OnRigidBodyComponentDestroyed>(this);

        Registry.GetSignals<SPhysicsConstraintComponent>().OnConstruct.Disconnect<&FBox3DPhysicsScene::OnConstraintComponentConstructed>(this);
        Registry.GetSignals<SPhysicsConstraintComponent>().OnDestroy.Disconnect<&FBox3DPhysicsScene::OnConstraintComponentDestroyed>(this);
        Registry.GetSignals<SInheritedDisabledTag>().OnConstruct.Disconnect<&FBox3DPhysicsScene::OnEntityDisablingChanged>(this);
        Registry.GetSignals<SInheritedDisabledTag>().OnDestroy.Disconnect<&FBox3DPhysicsScene::OnEntityDisablingChanged>(this);

        Registry.View<SRigidBodyComponent>().ForEach([&](ECS::FEntity EntityID, SRigidBodyComponent&)
        {
            OnRigidBodyComponentDestroyed(Registry, EntityID);
        });

        // The hook is already disconnected above, so the proxies have to be released by hand like the bodies.
        Registry.View<SCharacterPhysicsComponent>().ForEach([&](ECS::FEntity EntityID, SCharacterPhysicsComponent&)
        {
            OnCharacterComponentDestroyed(Registry, EntityID);
        });

        PendingStaticGroups.Reset();
        PendingRagdolls.Reset();
        for (const FOwnedRagdoll& Ragdoll : OwnedRagdolls) { Ragdoll.Handle->bPendingDestroy = true; }
        DestroyAllConstraints();
        SynchronizeBodies();
        for (TVector<FBodyCommand>& Commands : ThreadBodyCommands)
        {
            Commands.Reset();
        }
        OverflowBodyCommands.Reset();
        WaitingBodyCommands.Reset();
        BodyCommandScratch.Reset();
        PendingRigidBodies.Reset();
        PendingCharacters.Reset();
        PendingEnableChanges.Reset();
        PendingConstraintCreations.Reset();
        DestroyAllStaticBodyGroups();
        DestroyAllCreatedBodies();
    }

    void FBox3DPhysicsScene::ApplyDirtyTransforms(float FixedDt, uint32 RemainingSteps, bool bFirstStep)
    {
        LUMINA_PROFILE_SCOPE();

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        QueueMovedBodies(Registry);

        auto BodySyncView = Registry.View<SRigidBodyComponent, FNeedsPhysicsBodyUpdate>();

        if (bFirstStep)
        {
            for (uint32 Handle : AuthoredKinematicHandles)
            {
                BodyAuthoredKinematic[Handle] = 0;
            }
            swap(PreviousAuthoredKinematicHandles, AuthoredKinematicHandles);
            AuthoredKinematicHandles.Reset();
        }

        // Spread over every step this update runs, so a second step does not carry the body past its target.
        const float KinematicSpan = FixedDt * (float)Math::Max(RemainingSteps, 1u);

        // Box3D body writes touch shared world arrays, so this stays serial rather than a ParallelFor.
        for (auto [Entity, BodyComponent, Update] : BodySyncView.Each())
        {
            const b3BodyId BodyId = ResolveBody(FindEntityBody(Entity));
            if (!b3Body_IsValid(BodyId))
            {
                continue;
            }

            const FTransform BodyPose = ECS::Utils::ComputeWorldTransform(Registry, Entity);
            const FVector3 TargetLocation = BodyPose.GetLocation();
            const FQuat TargetRotation = BodyPose.GetRotation();
            if (!Box3DUtils::IsSafePose(TargetLocation, TargetRotation))
            {
                LOG_WARN_ONCE("Entity {} was moved to a NaN, infinite or out of range transform, which its rigid body ignores", Entity.Value);
                continue;
            }
            const b3Vec3 Position = Box3DUtils::ToB3Vec3(TargetLocation);
            const b3Quat Rotation = Box3DUtils::ToB3Quat(TargetRotation);

            // A teleport has no previous pose to blend from, so the interpolator must not span the jump.
            auto AdoptTeleportedPose = [&]
            {
                if (FBodyRecord* Record = RigidBodies.Find(Entity))
                {
                    Record->LastBodyPosition = TargetLocation;
                    Record->LastBodyRotation = TargetRotation;
                }
            };

            switch (b3Body_GetType(BodyId))
            {
                case b3_staticBody:
                {
                    b3Body_SetTransform(BodyId, Position, Rotation);
                    AdoptTeleportedPose();
                    break;
                }
                case b3_kinematicBody:
                {
                    // Target-transform drive keeps the swept motion the contact solver needs.
                    b3Body_SetTargetTransform(BodyId, b3WorldTransform{ Position, Rotation }, KinematicSpan, Update.bActivate);
                    MarkAuthoredKinematic(FindEntityBody(Entity));
                    break;
                }
                case b3_bodyTypeCount:
                {
                    break;
                }
                case b3_dynamicBody:
                {
                    switch (Update.MoveMode)
                    {
                        case EMoveMode::Teleport:
                        {
                            b3Body_SetTransform(BodyId, Position, Rotation);
                            AdoptTeleportedPose();
                            if (Update.bActivate)
                            {
                                b3Body_SetAwake(BodyId, true);
                            }
                            break;
                        }
                        case EMoveMode::MoveKinematic:
                        {
                            b3Body_SetTargetTransform(BodyId, b3WorldTransform{ Position, Rotation }, FixedDt, Update.bActivate);
                            break;
                        }
                        case EMoveMode::ActivateOnly:
                        {
                            b3Body_SetAwake(BodyId, true);
                            break;
                        }
                    }
                    break;
                }
            }
        }

        // The drive velocity outlives its target, so a body nobody placed again would keep drifting.
        if (bFirstStep)
        {
            for (uint32 Handle : PreviousAuthoredKinematicHandles)
            {
                const b3BodyId BodyId = ResolveBody(Handle);
                if (BodyAuthoredKinematic[Handle] == 0 && b3Body_IsValid(BodyId) && b3Body_GetType(BodyId) == b3_kinematicBody)
                {
                    b3Body_SetLinearVelocity(BodyId, b3Vec3{ 0.0f, 0.0f, 0.0f });
                    b3Body_SetAngularVelocity(BodyId, b3Vec3{ 0.0f, 0.0f, 0.0f });
                }
            }
        }

        // Carried forward with the payload intact, since a blanket clear lost a spawn-then-SetLocation.
        RetryBodyUpdates.Reset();
        for (auto [Entity, BodyComponent, Update] : BodySyncView.Each())
        {
            if (FindEntityBody(Entity) == InvalidBodyHandle)
            {
                RetryBodyUpdates.Emplace(Entity, Update);
            }
        }

        Registry.ClearComponent<FNeedsPhysicsBodyUpdate>();

        for (const FDeferredBodyUpdate& Retry : RetryBodyUpdates)
        {
            if (Registry.IsValid(Retry.Entity))
            {
                Registry.Emplace<FNeedsPhysicsBodyUpdate>(Retry.Entity, Retry.Update);
            }
        }
    }

    void FBox3DPhysicsScene::MarkAuthoredKinematic(uint32 Handle)
    {
        if (Handle >= static_cast<uint32>(BodyAuthoredKinematic.Num()))
        {
            BodyAuthoredKinematic.SetNum(Handle + 1, 0);
        }

        if (BodyAuthoredKinematic[Handle] == 0)
        {
            BodyAuthoredKinematic[Handle] = 1;
            AuthoredKinematicHandles.Add(Handle);
        }
    }

    static FORCEINLINE SIMD::VFloat4 PackLocation(const FVector3& Location)
    {
        return SIMD::VFloat4(Location.x, Location.y, Location.z, 0.0f);
    }

    uint32 FBox3DPhysicsScene::StageInterpSlot(uint32 BodyHandle, const FVector3& Position, const FQuat& Rotation)
    {
        if (BodyHandle >= static_cast<uint32>(BodyStagingSlot.Num()))
        {
            BodyStagingSlot.SetNum(BodyHandle + 1, InvalidBodyHandle);
        }

        uint32 Slot = BodyStagingSlot[BodyHandle];
        if (Slot != InvalidBodyHandle)
        {
            return Slot;
        }

        Slot = (uint32)InterpStaging.Entities.Num();
        BodyStagingSlot[BodyHandle] = Slot;
        StagedBodyHandles.Add(BodyHandle);

        InterpStaging.Entities.Emplace();
        InterpStaging.Flags.Add(EInterpFlag::Interpolate);
        const SIMD::VFloat4 Location = PackLocation(Position);
        const SIMD::VFloat4 Orientation = SIMD::LoadQuat(Rotation);
        InterpStaging.Poses.Add(FInterpPose{ Location, Orientation, Location, Orientation });
        return Slot;
    }

    void FBox3DPhysicsScene::DrainMoveEvents(bool bStageForInterp)
    {
        LUMINA_PROFILE_SCOPE();

        const b3BodyEvents Events = b3World_GetBodyEvents(WorldId);
        if (Events.moveCount == 0)
        {
            return;
        }

        DropCharacterInterpSlots();

        const uint32 MoveCount = (uint32)Events.moveCount;
        DrainRecords.SetNumUninitialized(MoveCount);
        DrainSlots.SetNumUninitialized(MoveCount);

        // The event carries the user data, so resolving the record costs no body lookup, and it exists only while the rigid body component does.
        const auto FindRecord = [&](uint32 i)
        {
            const b3BodyMoveEvent& Event = Events.moveEvents[i];
            FBodyRecord* Found = RigidBodies.Find(UnpackEntity(Event.userData));
            DrainRecords[i] = Found != nullptr && Found->Handle == UnpackHandle(Event.userData) ? Found : nullptr;
        };
        // Character proxies move too but have no record, so a crowd's misses are found inline in the serial pass where they cost nothing.
        const bool bParallelFind = MoveCount > InterpParallelThreshold && RigidBodies.Num() > InterpParallelThreshold;
        if (bParallelFind)
        {
            Jobs::ParallelFor(MoveCount, FindRecord);
        }

        const float KillHeight = World->GetDefaultWorldSettings().WorldKillHeight;
        const bool bTrackReach = CharacterLODRangeSq > 0.0f || bCharactersReuseGround;
        AwakeBodyReach.Reset();

        // Handle bookkeeping and slot assignment stay serial, and the pose writes below fan out once every slot is known.
        uint32 NextSlot = (uint32)InterpStaging.Entities.Num();
        uint32 RecordedMoves = 0;
        for (uint32 i = 0; i < MoveCount; ++i)
        {
            if (!bParallelFind)
            {
                FindRecord(i);
            }
            if (DrainRecords[i] == nullptr)
            {
                continue;
            }
            ++RecordedMoves;

            const b3BodyMoveEvent& Event = Events.moveEvents[i];
            const ECS::FEntity Entity = UnpackEntity(Event.userData);
            const uint32 Handle = UnpackHandle(Event.userData);

            // Two steps of travel past its bounds, since characters near it are only made exact for the step after.
            if (bTrackReach && !Event.fellAsleep)
            {
                const b3AABB Box = b3Body_ComputeAABB(Event.bodyId);
                const b3Vec3 Center = b3MulSV(0.5f, b3Add(Box.lowerBound, Box.upperBound));
                const float Extent = 0.5f * b3Length(b3Sub(Box.upperBound, Box.lowerBound));
                const float Travel = 2.0f * b3Length(b3Body_GetLinearVelocity(Event.bodyId)) / Math::Max(World->GetDefaultWorldSettings().PhysicsHz, 10.0f);
                AwakeBodyReach.Emplace(Center.x, Center.y, Center.z, Extent + Travel);
            }

            if (Handle < static_cast<uint32>(BodyAwake.Num()))
            {
                if (BodyAwake[Handle] == 0)
                {
                    BodyAwake[Handle] = 1;
                    ActivationDrainScratch.Emplace(Entity, true);
                }
                if (Event.fellAsleep)
                {
                    BodyAwake[Handle] = 0;
                    ActivationDrainScratch.Emplace(Entity, false);
                }
            }

            // Gameplay already put its transform where it should draw, and the step only chased that placement.
            if (Handle < static_cast<uint32>(BodyAuthoredKinematic.Num()) && BodyAuthoredKinematic[Handle] != 0)
            {
                DrainSlots[i] = kDrainAuthoredKinematic;
                continue;
            }

            if (Handle >= static_cast<uint32>(BodyStagingSlot.Num()))
            {
                BodyStagingSlot.SetNum(Handle + 1, InvalidBodyHandle);
            }
            uint32 Slot = BodyStagingSlot[Handle];
            if (Slot == InvalidBodyHandle)
            {
                Slot = NextSlot++;
                BodyStagingSlot[Handle] = Slot;
                StagedBodyHandles.Add(Handle);
                Slot |= kDrainNewSlot;
            }
            DrainSlots[i] = Slot;
        }
        InterpStaging.GrowForOverwrite(NextSlot);

        // A new slot blends from the record's last pose, as does every slot on the step the frame blends across.
        const auto WriteMove = [&](uint32 i)
        {
            FBodyRecord* Record = DrainRecords[i];
            if (Record == nullptr)
            {
                return;
            }

            const b3BodyMoveEvent& Event = Events.moveEvents[i];
            const FVector3 NewPosition = Box3DUtils::FromB3Vec3(Event.transform.p);
            const FQuat NewRotation = Box3DUtils::FromB3Quat(Event.transform.q);

            if (DrainSlots[i] != kDrainAuthoredKinematic)
            {
                const uint32 Slot = DrainSlots[i] & ~kDrainNewSlot;
                FInterpPose& Pose = InterpStaging.Poses[Slot];
                if (bStageForInterp || (DrainSlots[i] & kDrainNewSlot) != 0)
                {
                    Pose.PrevLocation = PackLocation(Record->LastBodyPosition);
                    Pose.PrevRotation = SIMD::LoadQuat(Record->LastBodyRotation);
                }

                InterpStaging.Entities[Slot] = UnpackEntity(Event.userData);
                Pose.CurrLocation = PackLocation(NewPosition);
                Pose.CurrRotation = SIMD::LoadQuat(NewRotation);
                InterpStaging.Flags[Slot] = NewPosition.y < KillHeight ? EInterpFlag::BelowKill : EInterpFlag::Interpolate;
            }

            Record->LastBodyPosition = NewPosition;
            Record->LastBodyRotation = NewRotation;
        };
        Jobs::ParallelForOrSerial(MoveCount, RecordedMoves > InterpParallelThreshold ? InterpParallelThreshold : UINT32_MAX, WriteMove);
    }

    void FBox3DPhysicsScene::ResetInterpStaging()
    {
        // Only a blend leaves a body short of its simulated pose, so a body staged at rest already shows it.
        SettleCandidates.Reset();
        for (int32 Slot = 0; Slot < StagedBodyHandles.Num(); ++Slot)
        {
            const FInterpPose& Pose = InterpStaging.Poses[Slot];
            if (InterpStaging.Flags[Slot] == EInterpFlag::Interpolate
                && SIMD::Any(SIMD::Or(SIMD::CmpNe(Pose.PrevLocation, Pose.CurrLocation), SIMD::CmpNe(Pose.PrevRotation, Pose.CurrRotation))))
            {
                SettleCandidates.Add(StagedBodyHandles[Slot]);
            }
        }

        for (uint32 Handle : StagedBodyHandles)
        {
            if (Handle < static_cast<uint32>(BodyStagingSlot.Num()))
            {
                BodyStagingSlot[Handle] = InvalidBodyHandle;
            }
        }
        StagedBodyHandles.Reset();
        InterpCarrierSlots.Reset();
        InterpStaging.Clear();
        bInterpCharacterTail = false;
    }

    // A body shown at a blend that got no move event since (asleep, or put to sleep by hand) is staged at rest on its simulated pose.
    void FBox3DPhysicsScene::StageSettledBodies()
    {
        DropCharacterInterpSlots();
        for (uint32 Handle : SettleCandidates)
        {
            if (Handle < static_cast<uint32>(BodyStagingSlot.Num()) && BodyStagingSlot[Handle] != InvalidBodyHandle)
            {
                continue;
            }

            // Gameplay owns where an authored kinematic body draws.
            if (Handle < static_cast<uint32>(BodyAuthoredKinematic.Num()) && BodyAuthoredKinematic[Handle] != 0)
            {
                continue;
            }

            // The record holds the pose the body was last simulated or teleported to, so a teleport is never undone.
            const ECS::FEntity Entity = EntityOfBody(ResolveBody(Handle));
            const FBodyRecord* Record = RigidBodies.Find(Entity);
            if (Record == nullptr || Record->Handle != Handle)
            {
                continue;
            }

            const uint32 Slot = StageInterpSlot(Handle, Record->LastBodyPosition, Record->LastBodyRotation);
            InterpStaging.Entities[Slot] = Entity;
        }
        SettleCandidates.Reset();
    }

    void FBox3DPhysicsScene::DropCharacterInterpSlots()
    {
        if (bInterpCharacterTail)
        {
            InterpStaging.Truncate(InterpBodySlots);
            bInterpCharacterTail = false;
        }
    }

    // Nlerp rather than slerp, since a step's arc is small. A slot at rest keeps its simulated pose exactly instead of a renormalized copy.
    template<typename TSlotAt>
    static FORCEINLINE SIMD::VPose8 BlendPoses8(const TSlotAt& SlotAt, float Alpha)
    {
        using namespace SIMD;
        const VVector8 PrevLocation = XYZ(LoadRows8([&](int Lane) -> const VFloat4& { return SlotAt(Lane).PrevLocation; }));
        const VVector8 CurrLocation = XYZ(LoadRows8([&](int Lane) -> const VFloat4& { return SlotAt(Lane).CurrLocation; }));
        const VQuat8 PrevRotation = LoadRows8([&](int Lane) -> const VFloat4& { return SlotAt(Lane).PrevRotation; });
        const VQuat8 CurrRotation = LoadRows8([&](int Lane) -> const VFloat4& { return SlotAt(Lane).CurrRotation; });

        const VFloat8 Blend = VFloat8::Broadcast(Alpha);
        const VFloat8 Resting = And(CmpEq(PrevLocation, CurrLocation), CmpEq(PrevRotation, CurrRotation));
        return {
            Select(Resting, CurrLocation, Lerp(PrevLocation, CurrLocation, Blend)),
            Select(Resting, CurrRotation, NlerpShortest(PrevRotation, CurrRotation, Blend)),
        };
    }

    void FBox3DPhysicsScene::StageInterpolation(float Alpha)
    {
        LUMINA_PROFILE_SCOPE();

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        const float KillHeight = World->GetDefaultWorldSettings().WorldKillHeight;

        DropCharacterInterpSlots();
        InterpCarrierSlots.Reset();
        InterpAlpha = Alpha;
        InterpBodySlots = (uint32)InterpStaging.Entities.Num();
        bInterpCharacterTail = true;

        // Characters are driven by the mover rather than the solver, so they never raise move events.
        auto CharacterStorage = Registry.GetStorage<SCharacterPhysicsComponent>();
        const uint32 Base = InterpBodySlots;
        const uint32 NumCharacters = (uint32)CharacterStorage.GetDenseSize();
        InterpStaging.GrowForOverwrite((size_t)Base + NumCharacters);
        const ECS::FEntity* CharacterEntities = CharacterStorage.GetDenseData();

        // One slot per dense entry, filled in parallel, with holes and unbuilt characters left as Skip.
        const auto StageCharacter = [&](uint32 DenseIndex)
        {
            const uint32 Slot = Base + DenseIndex;
            const ECS::FEntity Entity = CharacterEntities[DenseIndex];
            SCharacterPhysicsComponent* Found = Entity.IsTombstone() ? nullptr : &CharacterStorage.GetAtDense(DenseIndex);
            if (Found == nullptr || !Found->Character)
            {
                InterpStaging.Entities[Slot] = Entity;
                InterpStaging.Flags[Slot] = EInterpFlag::Skip;
                return;
            }
            SCharacterPhysicsComponent& Component = *Found;

            // A mirrored character's transform is written by netcode, so physics must not stage over it.
            if (Component.Character->NetDrive == (uint8)ECharacterNetDrive::FollowTransform)
            {
                InterpStaging.Entities[Slot] = Entity;
                InterpStaging.Flags[Slot] = EInterpFlag::Skip;
                return;
            }

            FVector3 CurrentPosition = Component.Character->Position;
            FVector3 PreviousPosition = Component.LastBodyPosition;
            FQuat CurrentRotation = Component.Character->Rotation;
            FQuat PreviousRotation = Component.LastBodyRotation;

            // A far character moves once per LOD span, so its blend runs across the whole span instead of one step.
            const FPhysicsCharacterHandle& Handle = *Component.Character;
            if (Handle.LODInterval > 1)
            {
                const float Span = (float)Handle.LODInterval;
                const float From = Math::Min((float)Handle.LODStepsHeld, Span - 1.0f) / Span;
                const float To = From + 1.0f / Span;
                const FVector3 Moved = CurrentPosition - PreviousPosition;
                const FQuat StartRotation = PreviousRotation;
                PreviousPosition = Component.LastBodyPosition + Moved * From;
                CurrentPosition = Component.LastBodyPosition + Moved * To;
                PreviousRotation = Math::Slerp(StartRotation, CurrentRotation, From);
                CurrentRotation = Math::Slerp(StartRotation, CurrentRotation, To);
            }
            PreviousPosition += Handle.LastSlide;
            CurrentPosition  += Handle.Slide;

            // Look input steers the capsule rather than being simulated, so it shows the frame it arrives instead of a step later.
            const SCharacterMovementComponent* Movement = Registry.TryGet<ECS::Read<SCharacterMovementComponent>>(Entity);
            const SCharacterControllerComponent* Controller = Registry.TryGet<ECS::Read<SCharacterControllerComponent>>(Entity);
            if (Movement != nullptr && Controller != nullptr && Movement->bUseControllerRotation)
            {
                CurrentRotation = FQuat(FVector3(0.0f, Math::Radians(Controller->LookInput.x), 0.0f));
                PreviousRotation = CurrentRotation;
            }

            InterpStaging.Entities[Slot] = Entity;
            InterpStaging.Flags[Slot] = CurrentPosition.y < KillHeight ? EInterpFlag::BelowKill : EInterpFlag::Interpolate;
            InterpStaging.Poses[Slot] = FInterpPose{ PackLocation(PreviousPosition), SIMD::LoadQuat(PreviousRotation),
                PackLocation(CurrentPosition), SIMD::LoadQuat(CurrentRotation) };
        };
        if (NumCharacters > InterpParallelThreshold)
        {
            Jobs::ParallelFor(NumCharacters, StageCharacter);
        }
        else
        {
            for (uint32 DenseIndex = 0; DenseIndex < NumCharacters; ++DenseIndex)
            {
                StageCharacter(DenseIndex);
            }
        }
    }

    // Writes the blend into the transform itself, so cameras, attachments and scripts see one pose and the body keeps the simulated one.
    void FBox3DPhysicsScene::QueueMovedBodies(ECS::FRegistry& Registry)
    {
        LUMINA_PROFILE_SCOPE();

        // The global pool, since a body moves with its ancestors too, and those moves reach it only once the propagation stamps it.
        ECS::Utils::PropagateTransforms(Registry);

        const uint32 Since = BodySyncCursor.Advance();

        const ECS::FSparseSet* Transforms = Registry.FindStorage(ECS::GetComponentTypeID<SGlobalTransformComponent>());
        if (Transforms == nullptr || !Transforms->HasAnyChangeSince(Since))
        {
            return;
        }

        MovedBodyScratch.Reset();
        const auto Collect = [&]<typename TBody>(TBody*)
        {
            const ECS::FSparseSet* Bodies = Registry.FindStorage(ECS::GetComponentTypeID<TBody>());
            if (Bodies == nullptr)
            {
                return;
            }
            const ECS::FEntity* Dense = Bodies->GetDenseData();
            for (int32 Row = 0; Row < Bodies->GetDenseSize(); ++Row)
            {
                if (!Dense[Row].IsTombstone() && Transforms->HasChangedSince(Dense[Row], Since))
                {
                    MovedBodyScratch.Add(Dense[Row]);
                }
            }
        };
        Collect((SRigidBodyComponent*)nullptr);
        Collect((SCharacterPhysicsComponent*)nullptr);

        for (ECS::FEntity Entity : MovedBodyScratch)
        {
            Registry.EmplaceOrReplace<FNeedsPhysicsBodyUpdate>(Entity);
        }
    }

    void FBox3DPhysicsScene::ApplyInterpolatedTransforms(bool bCarriersOnly)
    {
        LUMINA_PROFILE_SCOPE();

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (InterpStaging.Entities.IsEmpty())
        {
            return;
        }

        QueueMovedBodies(Registry);
        WriteInterpolatedTransforms(Registry, bCarriersOnly);

        // The poses just written, and what the propagation carries from them, fall behind the cursor, so the next QueueMovedBodies does not read them back.
        ECS::Utils::PropagateTransforms(Registry);
        BodySyncCursor.Advance();
    }

    void FBox3DPhysicsScene::WriteInterpolatedTransforms(ECS::FRegistry& Registry, bool bCarriersOnly)
    {
        const uint32 Count = (uint32)InterpStaging.Entities.Num();
        auto TransformStorage = Registry.GetStorage<STransformComponent>();

        const auto PendingTeleport = Registry.GetStorage<FNeedsPhysicsBodyUpdate>();
        const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();

        // The transform row physics may write, none for a dead entity or one whose authored move has yet to reach its body.
        const auto WritableRow = [&](ECS::FEntity Entity) -> uint32
        {
            return PendingTeleport.Contains(Entity) ? ECS::FSparseSet::InvalidDenseIndex : TransformStorage.GetSet()->FindLiveDense(Entity);
        };

        // The body pose is world space, so a parented entity takes it relative to where its parent now is.
        const FInterpPose* Poses = InterpStaging.Poses.GetData();
        auto WritePose = [&](uint32 i)
        {
            const ECS::FEntity Entity = InterpStaging.Entities[i];
            const STransformComponent& Transform = TransformStorage.Read(Entity);

            FTransform Pose;
            Pose.Location = Poses[i].CurrLocation;
            Pose.Rotation = Poses[i].CurrRotation;
            if (!bCarriersOnly)
            {
                BlendPoses8([&](int) -> const FInterpPose& { return Poses[i]; }, InterpAlpha).StoreLane(Pose, 0);
            }
            FVector3 Location = Pose.GetLocation();
            FQuat    Rotation = Pose.GetRotation();

            const ECS::FEntity Parent = Hierarchy.GetParent(Entity);
            if (!Parent.IsNull() && Registry.IsValid(Parent))
            {
                const FTransform ParentWorld = ECS::Utils::ComputeWorldTransform(Registry, Parent);
                Location = ParentWorld.InverseTransformPosition(Location);
                Rotation = ParentWorld.InverseTransformRotation(Rotation);
            }

            // Like Bevy's set_if_neq, so a resting body or idle character never stamps itself and its hierarchy as moved.
            if (Transform.Transform.GetLocation() == Location && Transform.Transform.GetRotation() == Rotation)
            {
                return;
            }
            FTransform& Local = TransformStorage.Get(Entity).Transform;
            Local.SetLocation(Location);
            Local.SetRotation(Rotation);
        };

        // A static or kinematic body under a simulated one rides along, while a simulated descendant keeps its own motion.
        auto BodyStorage = Registry.GetStorage<SRigidBodyComponent>();
        const auto IsRider = [&](ECS::FEntity Descendant)
        {
            return BodyStorage.Contains(Descendant) && BodyStorage.Get(Descendant).BodyType != EBodyType::Dynamic;
        };
        const auto CarriesRider = [&](ECS::FEntity Entity)
        {
            bool bCarries = false;
            Hierarchy.ForEachDescendant(Entity, [&](ECS::FEntity Descendant) { bCarries = bCarries || IsRider(Descendant); });
            return bCarries;
        };

        // Reports whether the entity carries a rider, which the pre-step pass then moves to the carrier's simulated pose.
        const auto MarkRiders = [&](uint32 i)
        {
            bool bCarries = false;
            Hierarchy.ForEachDescendant(InterpStaging.Entities[i], [&](ECS::FEntity Descendant)
            {
                if (IsRider(Descendant))
                {
                    Registry.EmplaceOrReplace<FNeedsPhysicsBodyUpdate>(Descendant);
                    bCarries = true;
                }
            });
            return bCarries;
        };
        auto WriteWithRiders = [&](uint32 i)
        {
            WritePose(i);
            return MarkRiders(i);
        };

        if (bCarriersOnly)
        {
            for (uint32 i : InterpCarrierSlots)
            {
                if (WritableRow(InterpStaging.Entities[i]) != ECS::FSparseSet::InvalidDenseIndex)
                {
                    WriteWithRiders(i);
                }
            }
            return;
        }

        enum : uint8 { kInterpSkip = 0, kInterpParented = 1, kInterpKill = 2, kInterpCarrier = 3 };

        // No ancestor with a body or character is written in this pass, so a group or folder parent holds still while workers read it.
        const auto CharacterStorage = Registry.GetStorage<SCharacterPhysicsComponent>();
        const auto HasStillAncestors = [&](ECS::FEntity Entity)
        {
            for (ECS::FEntity Ancestor = Hierarchy.GetParent(Entity); !Ancestor.IsNull(); Ancestor = Hierarchy.GetParent(Ancestor))
            {
                if (BodyStorage.Contains(Ancestor) || CharacterStorage.Contains(Ancestor))
                {
                    return false;
                }
            }
            return true;
        };
        InterpCategory.SetNum(Count);
        std::atomic<bool> bAnyDeferred{ false };
        InterpAppliedParented.Reset();
        InterpCarrierSlots.Reset();

        // Read before written, so workers deferring many slots do not pass the flag's cache line between them.
        const auto Defer = [&](uint32 i, uint8 Category)
        {
            InterpCategory[i] = Category;
            if (!bAnyDeferred.load(std::memory_order_relaxed))
            {
                bAnyDeferred.store(true, std::memory_order_relaxed);
            }
        };

        // A flat entity is nobody's parent, so it goes to the batch below, while a kill is structural and waits for the serial pass.
        const auto FlatRowOf = [&](uint32 i) -> uint32
        {
            const EInterpFlag Flag = InterpStaging.Flags[i];
            const ECS::FEntity Entity = InterpStaging.Entities[i];
            InterpCategory[i] = kInterpSkip;
            if (Flag == EInterpFlag::BelowKill && Registry.IsValid(Entity))
            {
                Defer(i, kInterpKill);
                return ECS::FSparseSet::InvalidDenseIndex;
            }

            const uint32 Row = Flag != EInterpFlag::Skip ? WritableRow(Entity) : ECS::FSparseSet::InvalidDenseIndex;
            if (Row == ECS::FSparseSet::InvalidDenseIndex || !Hierarchy.IsLinked(Entity))
            {
                return Row;
            }

            if (HasStillAncestors(Entity))
            {
                // Its pose needs no other written entity's, so only marking a rider below it, which is structural, waits for the serial pass.
                WritePose(i);
                if (CarriesRider(Entity))
                {
                    Defer(i, kInterpCarrier);
                }
            }
            else
            {
                Defer(i, kInterpParented);
            }
            return ECS::FSparseSet::InvalidDenseIndex;
        };
        ECS::Utils::UpdateTransforms(Registry, 0, Count, FlatRowOf, [&](SIMD::VPose8& Pose, const ECS::Utils::FTransformLanes& Lanes)
        {
            Pose = BlendPoses8([&](int Lane) -> const FInterpPose& { return Poses[Lanes.Items[Lane]]; }, InterpAlpha);
        });

        if (!bAnyDeferred.load(std::memory_order_relaxed))
        {
            return;
        }

        for (uint32 i = 0; i < Count; ++i)
        {
            if (InterpCategory[i] == kInterpKill && Registry.IsValid(InterpStaging.Entities[i]))
            {
                Registry.Destroy(InterpStaging.Entities[i]);
            }
        }
        for (uint32 i = 0; i < Count; ++i)
        {
            if (InterpCategory[i] == kInterpParented)
            {
                InterpAppliedParented.Add(i);
            }
            else if (InterpCategory[i] == kInterpCarrier && Registry.IsValid(InterpStaging.Entities[i]) && MarkRiders(i))
            {
                InterpCarrierSlots.Add(i);
            }
        }
        if (InterpAppliedParented.IsEmpty())
        {
            return;
        }

        // Parents first, so a child converts against the pose its parent was just given.
        Hierarchy.EnsureOrder();
        Algo::Sort(InterpAppliedParented, [&](uint32 A, uint32 B)
        {
            return Hierarchy.GetSlot(InterpStaging.Entities[A]) < Hierarchy.GetSlot(InterpStaging.Entities[B]);
        });

        // A destroy above can take a parented entry with it.
        for (uint32 i : InterpAppliedParented)
        {
            if (Registry.IsValid(InterpStaging.Entities[i]) && WriteWithRiders(i))
            {
                InterpCarrierSlots.Add(i);
            }
        }
    }

    void FBox3DPhysicsScene::Update(double DeltaTime)
    {
        LUMINA_PROFILE_SCOPE();

        LastUpdateTimings = FPhysicsUpdateTimings();
        FPhysicsUpdateTimings& Timings = LastUpdateTimings;
        PlatformTime::FStopwatch Phase;

        RebuildStaleMeshBodies(World->GetEntityRegistry());
        SynchronizeBodies();

        const Lumina::SDefaultWorldSettings& WorldSettings = World->GetDefaultWorldSettings();
        if (WorldSettingsChanged(WorldSettings))
        {
            ApplyWorldSettings(WorldSettings);
        }

        const float FixedTimestep = WorldSettings.GetFixedTimestep();
        const float MaxAccumulation = (float)WorldSettings.MaxPhysicsSteps * FixedTimestep;
        const int32 SubStepCount = (int32)Math::Clamp(WorldSettings.SolverSubStepCount, 1u, 16u);

        Accumulator = Math::Min(Accumulator + (float)DeltaTime, MaxAccumulation);

        // Catching up on steps that cost about as much as they simulate only lengthens the next frame, so beyond what the budget affords the backlog is dropped.
        const uint32 WantedSteps = Accumulator >= FixedTimestep
            ? Math::Min((uint32)WorldSettings.MaxPhysicsSteps, (uint32)(Accumulator / FixedTimestep))
            : 0;
        const uint32 AffordableSteps = AverageStepSeconds > 0.0
            ? (uint32)Math::Clamp(kCatchUpBudgetSteps * FixedTimestep / AverageStepSeconds, 1.0, (double)Math::Max<uint32>(WorldSettings.MaxPhysicsSteps, 1u))
            : (uint32)WorldSettings.MaxPhysicsSteps;
        CollisionSteps = Math::Min(WantedSteps, AffordableSteps);
        if (CollisionSteps < WantedSteps)
        {
            Timings.DroppedSteps = WantedSteps - CollisionSteps;
            Accumulator = (float)CollisionSteps * FixedTimestep + Math::Mod(Accumulator, FixedTimestep);
        }
        LUMINA_PROFILE_VALUE("Physics/DroppedSteps", (int64)Timings.DroppedSteps);
        PlatformTime::FStopwatch StepLoop;

        ContactDrainScratch.Reset();
        ActivationDrainScratch.Reset();

        if (CollisionSteps == 0)
        {
            LatchCharacterInput(false);
        }

        // Move events only come from a step, so a frame without one blends the last step's bodies again at its own alpha.
        if (CollisionSteps > 0)
        {
            // Fixed scripts and a ragdoll following its entity read every pose, otherwise only riders follow their carrier's simulated one.
            Timings.SyncMs += Phase.ElapsedMilliseconds();
            Phase.Restart();
            if ((PreStepCallback && PreStepReadsTransforms()) || !OwnedRagdolls.IsEmpty())
            {
                StageInterpolation(1.0f);
                ApplyInterpolatedTransforms(false);
            }
            else
            {
                ApplyInterpolatedTransforms(true);
            }
            ResetInterpStaging();
            Timings.InterpMs += Phase.ElapsedMilliseconds();

            for (uint32 Step = 0; Step < CollisionSteps; ++Step)
            {
                Phase.Restart();
                // Later steps read the pose the previous one produced, and after the reset only a full pass knows the carriers.
                if (Step > 0)
                {
                    StageInterpolation(1.0f);
                    ApplyInterpolatedTransforms(false);
                }
                Timings.InterpMs += Phase.ElapsedMilliseconds();

                if (PreStepCallback)
                {
                    PreStepCallback(FixedTimestep);
                }

                Phase.Restart();
                SynchronizeBodies();
                ApplyDirtyTransforms(FixedTimestep, CollisionSteps - Step, Step == 0);
                Timings.SyncMs += Phase.ElapsedMilliseconds();
                Phase.Restart();
                if (Step == 0) { LatchCharacterInput(true); }
                Timings.LatchMs += Phase.ElapsedMilliseconds();
                if (CharacterStepHook) { CharacterStepHook(FixedTimestep, false); }
                ApplyBodyCommands();

                // After the fixed script tick, so input a script sets this step drives this step.
                UpdateVehicles(FixedTimestep);
                UpdatePoweredRagdolls(FixedTimestep);

                Phase.Restart();
                b3World_Step(WorldId, FixedTimestep, SubStepCount);
                Timings.WorldStepMs += Phase.ElapsedMilliseconds();
                Timings.LastStepProfile = b3World_GetProfile(WorldId);

                Phase.Restart();
                // Box3D clears its event arrays each step, so they are drained before the next one runs.
                DrainMoveEvents(Step == CollisionSteps - 1);
                DrainStepEvents();
                Timings.DrainMs += Phase.ElapsedMilliseconds();

                UpdateCharacters(FixedTimestep);
                if (CharacterStepHook) { CharacterStepHook(FixedTimestep, true); }
                ++Timings.Steps;
            }

            StageSettledBodies();
            MonitorBreakableConstraints(FixedTimestep);

            Accumulator -= (float)CollisionSteps * FixedTimestep;

            const double StepSeconds = StepLoop.ElapsedSeconds() / (double)CollisionSteps;
            AverageStepSeconds = AverageStepSeconds > 0.0 ? Math::Mix(AverageStepSeconds, StepSeconds, kStepCostSmoothing) : StepSeconds;
        }

        LUMINA_PROFILE_VALUE("Physics/AwakeBodies", b3World_GetAwakeBodyCount(WorldId));
        LUMINA_PROFILE_VALUE("Physics/AwakeContacts", b3World_GetCounters(WorldId).awakeContactCount);

        FBox3DPhysicsContext::GetDebugRenderer()->DrawWorld(WorldId, World);

        const float InterpolationAlpha = WorldSettings.bEnablePhysicsInterpolation
            ? Math::Clamp(Accumulator / FixedTimestep, 0.0f, 1.0f)
            : 1.0f;

        Phase.Restart();
        StageInterpolation(InterpolationAlpha);
        Timings.InterpMs += Phase.ElapsedMilliseconds();
    }

    b3Counters FBox3DPhysicsScene::GetWorldCounters() const
    {
        return b3World_GetCounters(WorldId);
    }

    void FBox3DPhysicsScene::DispatchPendingEvents()
    {
        LUMINA_PROFILE_SCOPE();

        // Written before contact callbacks so scripts read fresh transforms.
        ApplyInterpolatedTransforms(false);
        PoseVehicleWheels();
        DispatchContactEvents();
        DispatchActivationEvents();
    }
}
