#pragma once

#include "World/ECS/Registry.h"


#include <box3d/box3d.h>

#include "AI/Avoidance/AvoidanceGrid.h"
#include "Box3DTaskBridge.h"
#include "Containers/HashTable.h"
#include "World/ECS/EntityMap.h"
#include "Containers/Queue.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/SIMD/VFloat4.h"
#include "Core/Threading/Atomic.h"
#include "Core/Threading/Thread.h"
#include "Memory/SmartPtr.h"
#include "Physics/PhysicsScene.h"
#include "Assets/AssetTypes/PhysicsAsset/PhysicsAsset.h"
#include "Renderer/SkeletonResource.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/DirtyComponent.h"
#include "Lumina.h"

namespace Lumina
{
    struct FDynamicMeshCollisionInput;
    struct SCharacterMovementComponent;
    struct SCharacterPhysicsComponent;
    struct SCompoundColliderComponent;
    struct SDefaultWorldSettings;
    struct SRagdollComponent;
    struct SRagdollLocomotionComponent;
    struct SRigidBodyComponent;
    struct SMeshCollision;
    struct SMeshColliderComponent;
    class CMesh;
    class CStaticMesh;
    class CWorld;
}

namespace Lumina::Physics
{
    enum class EContactEventType : uint8
    {
        Added,
        Removed,
    };

    // Outcome of the body build, deciding whether the caller commits, retries later, or drops the entity.
    enum class EBodyBuildStatus : uint8
    {
        Success,
        Defer,
        AlreadyExists,
        NoCollider,
        Error,
    };

    // One shape attached to a pending body, in body-local space.
    struct FPendingShape
    {
        b3ShapeType             Type = b3_sphereShape;
        b3Sphere                Sphere{};
        b3Capsule               Capsule{};
        const b3HullData*       Hull = nullptr;
        const b3MeshData*       Mesh = nullptr;
        const b3HeightFieldData* HeightField = nullptr;
        b3Transform             Transform{ { 0.0f, 0.0f, 0.0f }, { { 0.0f, 0.0f, 0.0f }, 1.0f } };
        b3Vec3                  Scale{ 1.0f, 1.0f, 1.0f };
    };

    struct FBox3DGeometryDeleter
    {
        void operator()(b3HullData* Hull) const { b3DestroyHull(Hull); }
        void operator()(b3MeshData* Mesh) const { b3DestroyMesh(Mesh); }
        void operator()(b3HeightFieldData* Field) const { b3DestroyHeightField(Field); }
    };

    template <typename T>
    using TOwnedGeometry = TUniquePtr<T, FBox3DGeometryDeleter>;

    // A dynamic mesh collider's cooked hull or triangle mesh, shared by the collider, its bodies and navmesh bakes.
    class FBox3DCollisionShape final : public FCollisionShape
    {
    public:
        void ForEachTriangle(TFunctionRef<void(const FVector3&, const FVector3&, const FVector3&)> Func) const override;

        TOwnedGeometry<b3MeshData> Mesh;
        TOwnedGeometry<b3HullData> Hull;
        // Turned a quarter about Y with its first sample on the patch's maximum Z edge, which the body placement undoes.
        TOwnedGeometry<b3HeightFieldData> HeightField;
        // What the mesh's triangles are made of, indexed by the material each one was cooked with.
        TVector<FName> Surfaces;
    };

    // Box3D keeps pointing at a mesh or height field while the shape lives, so the body holds what was built for it, or a ref on what it shares.
    struct FBodyGeometry
    {
        TOwnedGeometry<b3MeshData>          Mesh;
        TSharedPtr<const FCollisionShape>   Shape;
    };

    struct FRigidBodyBuildResult
    {
        b3BodyDef               BodyDef{};
        b3ShapeDef              ShapeDef{};
        TVector<FPendingShape>  Shapes;
        // A box collider's hull lives here until commit, since Box3D clones it on shape creation and the shared cache's lock serialized parallel builds.
        TUniquePtr<b3BoxHull>   BoxHull;
        // Cloned by Box3D on shape creation like BoxHull, so they are freed at commit.
        TVector<TOwnedGeometry<b3HullData>> OwnedHulls;
        FBodyGeometry           Geometry;
        // One to a surface of a mesh whose triangles differ, cloned by Box3D as well.
        TVector<b3SurfaceMaterial> TriangleMaterials;

        FVector3                LastBodyPosition = FVector3(0.0f);
        FQuat                   LastBodyRotation = FQuat::Identity();
        float                   ComputedMass = 0.0f;
        bool                    bOverrideMass = false;
        FVector3                InertiaTensor = FVector3(0.0f);
        bool                    bOverrideInertia = false;
        FVector3                CenterOfMassOffset = FVector3(0.0f);

        FVector3                SurfaceLinearVelocity = FVector3(0.0f);
        FVector3                SurfaceAngularVelocity = FVector3(0.0f);

        // World axes a motion lock joint holds once the body exists, since a Box3D body itself only fixes all rotation or none.
        bool                    bLockLinear[3] = { false, false, false };
        int32                   FreeRotationAxis = Constants::kIndexNone;
    };

    // Contact snapshot resolved from Box3D's post-step event arrays and dispatched on the game thread.
    struct FContactRecord
    {
        EContactEventType   Type;
        ECS::FEntity        EntityA;
        ECS::FEntity        EntityB;
        uint32              BodyIDA;
        uint32              BodyIDB;
        FVector3            Point;
        FVector3            Normal;
        FVector3            VelocityA;
        FVector3            VelocityB;
        float               ImpactSpeed;
        bool                bSensorA;
        bool                bSensorB;
    };

    // Characters that owe a full collide-and-solve this substep, gathered so the pass can fan out.
    struct FCharacterWork
    {
        SCharacterPhysicsComponent*     Physics;
        SCharacterMovementComponent*    Movement;
        ECS::FEntity                    Entity = ECS::NullEntity;
        uint32                          ContactIndex = 0;
        // A character stepped on its own has no contact pass, so it meets other characters through their proxies instead.
        bool                            bProxyCharacterContacts = false;
        // Longer than a fixed step for a character past the LOD distance, which moves once for the steps it held.
        float                           StepDt = 0.0f;
    };

    // A character as the contact pass sees it, posed after the mover so every pair reads the same snapshot.
    struct FCharacterContactBody
    {
        FPhysicsCharacterHandle*        Character = nullptr;
        SCollisionProfile               Profile{};
        ECS::FEntity                    Entity = ECS::NullEntity;
        float                           Bottom = 0.0f;
        float                           Top = 0.0f;
        float                           Radius = 0.0f;
        float                           InvMass = 0.0f;
        // A bound on how far the step can carry it, so a pair is bounded whenever either side could close the gap.
        float                           Reach = 0.0f;
        // Only a character stepped this substep yields, the rest hold still like a wall.
        bool                            bMovable = false;
        bool                            bCollides = false;
    };

    inline constexpr int32 kMaxCharacterPlanes = 16;

    // What a substep owes one character, decided in parallel and finished serially only where Box3D gets written.
    enum class ECharacterPrep : uint8
    {
        Skip,
        Hold,
        Rest,
        Step,
        Serial,
        // Goes where its transform went, found in a fan-out of its own.
        Follow,
    };

    // Counts for one run of the dense character pool, so the parallel fill knows where each run writes.
    struct FCharacterPrepChunk
    {
        uint32  ContactStart = 0;
        uint32  WorkStart = 0;
        uint32  Contacts = 0;
        uint32  Works = 0;
        uint32  Resting = 0;
        uint32  Sources = 0;
        float   MaxRadius = 0.0f;
        float   MaxReach = 0.0f;
    };

    // The neighbors bounding one step, each a plane fixed where the step began.
    struct FCharacterPlanes
    {
        b3Vec3  Normals[kMaxCharacterPlanes];
        // How far toward the neighbor this step may close, negative when it starts overlapped and has to back out.
        float   Allowed[kMaxCharacterPlanes];
        int32   Count = 0;
    };

    struct FPendingCharacterPush
    {
        b3BodyId    Body;
        b3Vec3      Impulse;
        b3Vec3      Point;
    };

    // One bucket per task-thread slot, cache isolated so neighboring workers do not share a line.
    struct alignas(64) FCharacterPushBucket
    {
        TVector<FPendingCharacterPush>  Pushes;
        TVector<SCharacterLandedEvent>  Landings;
        TVector<SCharacterJumpedEvent>  Jumps;

        // Resting characters a stepped one leaned on, woken after the fan-out since another thread owns them.
        TVector<FPhysicsCharacterHandle*> Wakes;
        void Clear()
        {
            Pushes.Reset();
            Landings.Reset();
            Jumps.Reset();
            Wakes.Reset();
        }
    };

    // Wall time of the last Update's phases summed over its fixed steps, which benchmarks and the character budget read.
    struct FPhysicsUpdateTimings
    {
        double SyncMs           = 0.0;
        double InterpMs         = 0.0;
        double LatchMs          = 0.0;
        double WorldStepMs      = 0.0;
        double DrainMs          = 0.0;
        double CharacterPrepMs  = 0.0;
        double CharacterStepMs  = 0.0;
        double CharacterContactMs = 0.0;
        double CharacterApplyMs = 0.0;
        // Box3D's own stage times for the last step.
        b3Profile LastStepProfile{};
        uint32 Steps               = 0;
        // Steps the frame owed but could not afford, which the scene dropped instead of spiraling.
        uint32 DroppedSteps        = 0;
        uint32 SteppedCharacters   = 0;
        uint32 RestingCharacters   = 0;
    };

    class RUNTIME_API FBox3DPhysicsScene : public IPhysicsScene
    {
    public:

        explicit FBox3DPhysicsScene(CWorld* InWorld);
        ~FBox3DPhysicsScene() override;

        LE_NO_COPYMOVE(FBox3DPhysicsScene);

        void PreUpdate() override;
        void Update(double DeltaTime) override;
        void PostUpdate() override;
        void Simulate() override;
        void StopSimulate() override;

        void DispatchPendingEvents() override;

        void ActivateBody(ECS::FEntity Entity) override;
        void DeactivateBody(ECS::FEntity Entity) override;
        void ChangeBodyMotionType(ECS::FEntity Entity, EBodyType NewType) override;
        bool IsBodyActive(ECS::FEntity Entity) const override;

        void ApplyDirtyTransforms(float FixedDt, uint32 RemainingSteps, bool bFirstStep);
        void UpdateCharacters(float FixedDt);
        void UpdateVehicles(float FixedDt);
        void UpdatePoweredRagdolls(float FixedDt);
        void DrivePoweredRagdoll(ECS::FEntity Owner, FPhysicsRagdollHandle& Ragdoll, const SRagdollComponent& Component,
                                 SRagdollLocomotionComponent* Locomotion, float Dt);
        void BalanceRagdoll(ECS::FEntity Owner, FPhysicsRagdollHandle& Ragdoll, SRagdollLocomotionComponent& Locomotion, float Dt);
        void FollowRagdollRoot(ECS::FEntity Owner, FPhysicsRagdollHandle& Ragdoll, const SRagdollComponent& Component);
        void StepRagdoll(FPhysicsRagdollHandle& Ragdoll, const SRagdollLocomotionComponent& Locomotion, const FQuat& Character,
                         const FVector3& CenterOfMass, const FVector3& Velocity, const FVector3& FeetCenter,
                         const FVector3& WorldUp, float Gravity, float Dt);
        void PoseVehicleWheels();
        void StepCharacter(const FCharacterWork& Work, float FixedDt, uint32 ThreadSlot);
        // Poses every character for the step and buckets them, so a mover can find its neighbors without touching Box3D.
        void BuildCharacterContacts();
        // Each side of a pair closes its inverse-mass share of the gap, so two stepped characters can at most meet.
        void GatherCharacterPlanes(const FCharacterWork& Work, float Reach, FCharacterPlanes& Out, uint32 ThreadSlot);
        // Several frames may pass before a step, whose move is the latest of them rather than all of them added up.
        void LatchCharacterInput(bool bStepFollows);

        bool GetCharacterNetState(ECS::FEntity Entity, FCharacterNetState& Out) const override;
        bool SetCharacterNetState(ECS::FEntity Entity, const FCharacterNetState& State) override;
        void CommandCharacter(ECS::FEntity Entity, const FCharacterMoveInput& Input) override;
        void EaseCharacter(ECS::FEntity Entity, TFunctionRef<void()> Change) override;
        bool SimulateCharacterStep(ECS::FEntity Entity, const FCharacterMoveInput& Input, float FixedDt, bool bReplay) override;
        void SetCharacterNetDrive(ECS::FEntity Entity, ECharacterNetDrive Drive) override;

        // Teleports and ground seating, shared by the loop and an isolated step. False means no collide-and-solve is owed.
        bool ResolveCharacterPreStep(ECS::FEntity Entity, SCharacterPhysicsComponent& Physics, SCharacterMovementComponent& Movement);

        // Serial returns before anything that writes Box3D unless bMayWriteBox3D, so the same call finishes the job on one thread.
        ECharacterPrep PrepareCharacter(ECS::FRegistry& Registry, ECS::FEntity Entity, SCharacterPhysicsComponent& Physics,
            SCharacterMovementComponent& Movement, float FixedDt, bool bMayWriteBox3D);

        // Sends the landings and jumps a step recorded, which turn readable at the next sync point.
        void DeliverCharacterEvents(const FCharacterPushBucket& Bucket);
        // Runs inside the fan-out, and says whether the proxy has to be placed again.
        bool FollowTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, SCharacterPhysicsComponent& Physics,
            SCharacterMovementComponent& Movement, uint32 ThreadSlot);
        void FollowTransforms(ECS::FRegistry& Registry, const ECS::FEntity* Entities);
        void StageInterpolation(float Alpha);
        // Writes the interpolated poses inside a window that QueueMovedBodies never reads back.
        void ApplyInterpolatedTransforms(bool bCarriersOnly);
        void WriteInterpolatedTransforms(ECS::FRegistry& Registry, bool bCarriersOnly);

        // Marks every body whose transform changed since physics last looked, the way a Bevy system reads Changed against its last run.
        void QueueMovedBodies(ECS::FRegistry& Registry);

        EPhysicsBodyStatus GetBodyStatus(ECS::FEntity Entity) const override;
        bool TryGetBodyState(ECS::FEntity Entity, FPhysicsBodyState& Out) const override;
        bool TryGetTargetState(const SPhysicsBodyTarget& Target, FPhysicsBodyState& Out) const override;
        void AddForceAtTarget(const SPhysicsBodyTarget& Target, const FVector3& Force, const FVector3& Point) override;
        void AddImpulseAtTarget(const SPhysicsBodyTarget& Target, const FVector3& Impulse, const FVector3& Point) override;
        void SetTargetLinearVelocity(const SPhysicsBodyTarget& Target, const FVector3& Velocity) override;
        void SetTargetAngularVelocity(const SPhysicsBodyTarget& Target, const FVector3& Velocity) override;
        SPhysicsBodyTarget MakeBodyTarget(uint32 Handle) const;

        TOptional<SRayResult> CastRay(const SRayCastSettings& Settings) override;
        void CastRayAll(const SRayCastSettings& Settings, TVector<SRayResult>& OutHits) override;
        bool CastRayAny(const SRayCastSettings& Settings) override;
        TOptional<SRayResult> CastRayAgainst(ECS::FEntity Entity, const FVector3& Start, const FVector3& End) override;
        void CastShapeAll(const SQueryShape& Shape, const FVector3& Start, const FVector3& End, ECollisionProfiles LayerMask,
                          TSpan<const ECS::FEntity> IgnoreEntities, TVector<SRayResult>& OutHits) override;
        TOptional<SRayResult> CastShapeClosest(const SQueryShape& Shape, const FVector3& Start, const FVector3& End,
                                               ECollisionProfiles LayerMask, TSpan<const ECS::FEntity> IgnoreEntities) override;
        int32 OverlapShape(const SQueryShape& Shape, const FVector3& Center, ECollisionProfiles LayerMask,
                           TSpan<const ECS::FEntity> IgnoreEntities, TSpan<SOverlapResult> Out) override;
        int32 GatherNearbyShapes(const SAABB& Bounds, ECollisionProfiles LayerMask, TSpan<const ECS::FEntity> IgnoreEntities,
                                 TSpan<FRoundedBox> Out, bool& bOutSurface) const override;
        bool GetClosestPointOnBody(ECS::FEntity Entity, const FVector3& Point, FVector3& OutPoint) const override;
        bool GetBodyBounds(ECS::FEntity Entity, SAABB& OutBounds) const override;

        int32 ResolveHitBoneIndex(ECS::FEntity Entity, b3BodyId BodyId) const;

        void OnCharacterComponentConstructed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnCharacterComponentDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnCharacterComponentUpdated(ECS::FRegistry& Registry, ECS::FEntity Entity);

        void OnRigidBodyComponentUpdated(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnRigidBodyComponentConstructed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnRigidBodyComponentDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);

        // Disabling or enabling an entity takes its bodies out of the world or puts them back, applied with the other pending body work.
        void OnEntityDisablingChanged(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void ApplyPendingEnableChanges(ECS::FRegistry& Registry);
        void ApplyEntityEnabled(ECS::FRegistry& Registry, ECS::FEntity Entity, bool bEnabled);
        void ApplyCharacterEnabled(FPhysicsCharacterHandle& Character, bool bEnabled);
        void OnColliderComponentAdded(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnColliderComponentRemoved(ECS::FRegistry& Registry, ECS::FEntity Entity);

        void OnConstraintComponentConstructed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnConstraintComponentDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        bool OwnsComponentConstraint(uint32 Handle, ECS::FEntity Entity);

        void AddForce(ECS::FEntity Entity, const FVector3& Force) override;
        void AddImpulse(ECS::FEntity Entity, const FVector3& Impulse) override;
        void AddTorque(ECS::FEntity Entity, const FVector3& Torque) override;
        void AddAngularImpulse(ECS::FEntity Entity, const FVector3& AngularImpulse) override;
        void AddForceAtPosition(ECS::FEntity Entity, const FVector3& Force, const FVector3& Position) override;
        void AddImpulseAtPosition(ECS::FEntity Entity, const FVector3& Impulse, const FVector3& Position) override;
        void SetLinearVelocity(ECS::FEntity Entity, const FVector3& Velocity) override;
        void SetAngularVelocity(ECS::FEntity Entity, const FVector3& AngularVelocity) override;
        void SetGravityFactor(ECS::FEntity Entity, float Factor) override;

        void ApplyBuoyancyImpulse(ECS::FEntity Entity, const FVector3& SurfacePosition, const FVector3& SurfaceNormal,
            float Buoyancy, float LinearDrag, float AngularDrag, const FVector3& FluidVelocity, float DeltaTime) override;

        FVector3 GetVelocityAtPoint(ECS::FEntity Entity, const FVector3& Point) const override;
        FVector3 GetLinearVelocity(ECS::FEntity Entity) const override;
        FVector3 GetAngularVelocity(ECS::FEntity Entity) const override;
        FVector3 GetCenterOfMass(ECS::FEntity Entity) const override;
        float GetBodyMass(ECS::FEntity Entity) const override;
        FVector3 GetBodyPosition(ECS::FEntity Entity) const override;
        FQuat GetBodyRotation(ECS::FEntity Entity) const override;

        uint32 GetBodyCount() override;
        uint32 GetAwakeBodyCount() override;

        // Joints alive in the solver, counted here because Box3D's world registry is private to the module that links it.
        uint32 GetLiveJointCount();
        uint32 GetMaxBodyCount() override;


        uint32 CreateStaticBodyGroup(ECS::FEntity Owner, TSpan<const FStaticInstanceDesc> Instances) override;
        void DestroyStaticBodyGroup(uint32 GroupID) override;
        void SetStaticInstanceEnabled(uint32 GroupID, int32 SourceIndex, bool bEnabled) override;

        SPhysicsBodyTarget CreateBody(const FPhysicsBodyDesc& Desc) override;
        void DestroyBody(const SPhysicsBodyTarget& Body) override;
        void SetBodyTransform(const SPhysicsBodyTarget& Body, const FVector3& Position, const FQuat& Rotation) override;

        TSharedPtr<FPhysicsRagdollHandle> CreateRagdoll(const FRagdollDesc& Desc) override;
        bool IsRagdollReady(const FPhysicsRagdollHandle& Handle) const override;
        void ReadRagdollPose(const FPhysicsRagdollHandle& Handle, const FMatrix4& WorldToEntity, const FSkeletonResource* Skeleton, TVector<FMatrix4>& OutBoneTransforms) override;
        void DestroyRagdoll(const TSharedPtr<FPhysicsRagdollHandle>& Handle) override;
        void GetRagdollRootTransform(const FPhysicsRagdollHandle& Handle, FVector3& OutPosition, FQuat& OutRotation) override;
        SPhysicsBodyTarget GetRagdollBoneTarget(ECS::FEntity Entity, FName Bone) const override;
        uint32 AllocateRagdollGroupID() override { return NextRagdollGroupID++; }
        void RetuneRagdollLimits(ECS::FEntity Entity, const CPhysicsAsset& Asset) override;

        uint32 CreateConstraint(const SConstraintDesc& Desc) override;
        void DestroyConstraint(uint32 ConstraintID) override;
        void SetConstraintEnabled(uint32 ConstraintID, bool bEnabled) override;
        void SetConstraintMotor(uint32 ConstraintID, EConstraintMotorMode Mode, float Target) override;
        bool IsConstraintBroken(uint32 ConstraintID) override;
        float GetConstraintValue(uint32 ConstraintID) override;

        void SetSurfaceVelocity(ECS::FEntity Entity, const FVector3& Linear, const FVector3& Angular) override;

        b3WorldId GetWorldId() const { return WorldId; }
        const FPhysicsUpdateTimings& GetLastUpdateTimings() const { return LastUpdateTimings; }
        // Out of line, since a caller linking its own Box3D cannot read this world through it.
        b3Counters GetWorldCounters() const;

        // Handle table translating the engine's opaque uint32 body id to Box3D's generational b3BodyId.
        b3BodyId ResolveBody(uint32 BodyID) const;
        uint32 RegisterBody(b3BodyId BodyId);
        void UnregisterBody(uint32 BodyID);
        // False when Count more rigid, ragdoll or anchor bodies would pass MaxBodies, warning once per scene.
        bool HasBodyCapacity(uint32 Count);

        const b3HullData* GetOrCreateBoxHull(const FVector3& HalfExtent);
        const b3HullData* GetOrCreateCylinderHull(float Radius, float HalfHeight);
        const b3HullData* GetOrCreateTaperedCylinderHull(float HalfHeight, float TopRadius, float BottomRadius);
        const b3HullData* GetOrCreateMeshHull(const CMesh* Mesh);
        const b3MeshData* GetOrCreateTriangleMesh(const CMesh* Mesh);

        bool BuildCompoundShapes(const SCompoundColliderComponent& Comp, const FVector3& Scale, TVector<FPendingShape>& OutShapes);
        bool BuildMeshCollision(const SMeshCollision& Collision, const FVector3& Scale, FRigidBodyBuildResult& Out);

        // Geometry held by live bodies, built for each body alone rather than drawn from a shared cache.
        int32 GetBodyGeometryCount() const { return BodyGeometry.Num(); }

        // Box3D has no world body, so whatever is anchored to the world hangs off one shared static body at the origin.
        b3BodyId EnsureWorldAnchorBody();

        // Holds the build's axis locks with a motion lock joint from the world anchor, framed at the body's spawn pose.
        void LockBodyMotion(b3BodyId BodyId, const FRigidBodyBuildResult& Build);

    private:

        TOptional<SRayResult> CastRayClosest(const SRayCastSettings& Settings);

        // The ray to its first hit in the hit color and past it in the miss color, with each hit's normal.
        void DrawRayDebug(const SRayCastSettings& Settings, TSpan<const SRayResult> Hits) const;

        uint32 FindEntityBody(ECS::FEntity Entity) const;
        b3BodyId ResolveTarget(const SPhysicsBodyTarget& Target) const;
        bool ReadBodyState(b3BodyId Body, FPhysicsBodyState& Out) const;
        void SynchronizeBodies();
        void SynchronizeBodyGroups();
        void ApplyStaticEnables();
        void CommitStaticBodyGroup(uint32 GroupID, ECS::FEntity Owner, TSpan<FRigidBodyBuildResult> Builds);
        void AdoptBodyGeometry(uint32 Handle, FRigidBodyBuildResult& Build);

        // The offset is scaled like the shapes, since body local space is unscaled.
        static void ReadAuthoredMass(const SRigidBodyComponent& RigidBody, const FVector3& Scale, FRigidBodyBuildResult& Out);

        // Expects the mass Box3D derived from the shapes, which it does again on every type change.
        static void ApplyAuthoredMass(b3BodyId BodyId, const FRigidBodyBuildResult& Build);

        struct FStaticBodyGroup
        {
            TVector<uint32> Handles;
            // The SourceIndex behind each handle.
            TVector<int32> Sources;
            THashSet<int32> Disabled;
            bool bEnablesChanged = false;
        };

        struct FPendingStaticGroup
        {
            uint32 GroupID = 0;
            ECS::FEntity Owner = ECS::NullEntity;
            TVector<FRigidBodyBuildResult> Builds;
            // The XZ rectangle of each height field, min x and z then max x and z.
            TVector<FVector4> HeightFieldAreas;
        };
        TVector<FPendingStaticGroup> PendingStaticGroups;

        struct FPendingRagdoll
        {
            FRagdollDesc Description;
            TSharedPtr<FSkeletonResource> Skeleton;
            TVector<FMatrix4> Globals;
            TVector<SPhysicsBodySetup> Bodies;
            TVector<SPhysicsConstraintSetup> Constraints;
            TSharedPtr<FPhysicsRagdollHandle> Handle;
        };
        TSharedPtr<FPhysicsRagdollHandle> CommitRagdoll(const FPendingRagdoll& Request);
        TVector<FPendingRagdoll> PendingRagdolls;
        struct FOwnedRagdoll
        {
            ECS::FEntity Owner;
            TSharedPtr<FPhysicsRagdollHandle> Handle;
        };
        TVector<FOwnedRagdoll> OwnedRagdolls;

        // Each entity's committed ragdoll, so commands and getters aimed at the entity reach its limbs.
        ECS::TEntityMap<FPhysicsRagdollHandle*> SimulatingRagdolls;
        const FPhysicsRagdollHandle* FindSimulatingRagdoll(ECS::FEntity Entity) const;

        // A ragdoll read as one body, its limbs weighted by mass.
        struct FRagdollMotion
        {
            float    Mass = 0.0f;
            FVector3 CenterOfMass = FVector3(0.0f);
            FVector3 LinearVelocity = FVector3(0.0f);
            FVector3 AngularVelocity = FVector3(0.0f);
        };
        FRagdollMotion MeasureRagdoll(const FPhysicsRagdollHandle& Ragdoll) const;
        void DestroyBodyHandle(uint32 Handle);
        void CreateCharacter(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void ApplyPendingCharacterUpdates(ECS::FRegistry& Registry);
        void UpdateCrouch(ECS::FEntity Entity, SCharacterPhysicsComponent& Physics, SCharacterMovementComponent& Movement, bool bReplay = false);
        void ApplyBuoyancy(b3BodyId BodyId, const FVector3& SurfacePosition, const FVector3& SurfaceNormal,
            float Buoyancy, float LinearDrag, float AngularDrag, const FVector3& FluidVelocity, float DeltaTime);
        void ApplySurfaceVelocity(b3BodyId Body, const FVector3& Linear, const FVector3& Angular);
        void DispatchContactEvents();
        void DispatchActivationEvents();
        void DrainStepEvents();

        // Interpolation is driven by Box3D's move events, so a sleeping or static body costs nothing here.
        void DrainMoveEvents(bool bStageForInterp);
        void MarkAuthoredKinematic(uint32 Handle);
        uint32 StageInterpSlot(uint32 BodyHandle, const FVector3& Position, const FQuat& Rotation);
        void ResetInterpStaging();
        void StageSettledBodies();
        void DropCharacterInterpSlots();

        void BulkCreateRigidBodies(ECS::FRegistry& Registry);
        void CreateRigidBodiesBatched(const TVector<ECS::FEntity>& Entities);
        void RebuildStaleMeshBodies(ECS::FRegistry& Registry);
        static CStaticMesh* ResolveColliderMesh(const ECS::FRegistry& Registry, ECS::FEntity Entity, const SMeshColliderComponent& Collider);

        EBodyBuildStatus TryBuildRigidBody(ECS::FRegistry& Registry, ECS::FEntity Entity, FRigidBodyBuildResult& OutResult);
        uint32 CommitRigidBody(ECS::FEntity Entity, FRigidBodyBuildResult& Build);

        bool TryCreateComponentConstraint(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void DrainPendingConstraints();
        void SynchronizeConstraints();
        // Puts a body where its entity was moved to this frame, for whatever has to find it there before the next step.
        void AdoptPendingTeleport(ECS::FEntity Entity, b3BodyId BodyId);
        bool CommitConstraint(uint32 Handle, const SConstraintDesc& Desc);
        void ApplyConstraintEnabled(uint32 ConstraintID, bool bEnabled);
        void ApplyConstraintMotor(uint32 ConstraintID, EConstraintMotorMode Mode, float Target);
        void MonitorBreakableConstraints(float Dt);
        void DestroyAllConstraints();
        void DestroyAllStaticBodyGroups();
        void DestroyAllCreatedBodies();
        FRigidBodyBuildResult MakeEntityFreeBuild(EBodyType Type, const FVector3& Position, const FQuat& Rotation, const SCollisionProfile& Profile,
            const CPhysicsMaterial* Material, int32 SourceIndex) const;
        void DestroyGeometryCaches();
        void ApplyWorldSettings(const Lumina::SDefaultWorldSettings& Settings);
        bool WorldSettingsChanged(const Lumina::SDefaultWorldSettings& Settings);

    private:

        struct FHullKey
        {
            uint8   Kind = 0;
            float   X = 0.0f, Y = 0.0f, Z = 0.0f;
            const void* Source = nullptr;
            uint32  Version = 0;

            bool operator==(const FHullKey& Other) const
            {
                return Kind == Other.Kind && X == Other.X && Y == Other.Y && Z == Other.Z && Source == Other.Source && Version == Other.Version;
            }
        };

        struct FHullKeyHash
        {
            static size_t operator()(const FHullKey& Key)
            {
                size_t Hash = Key.Kind;
                auto Mix = [&Hash](uint32 Bits) { Hash = (Hash * 1099511628211ull) ^ Bits; };
                auto MixFloat = [&Mix](float Value)
                {
                    uint32 Bits;
                    std::memcpy(&Bits, &Value, sizeof(Bits));
                    Mix(Bits);
                };
                MixFloat(Key.X); MixFloat(Key.Y); MixFloat(Key.Z);
                Mix((uint32)(reinterpret_cast<uintptr_t>(Key.Source) & 0xFFFFFFFFu));
                Mix((uint32)(reinterpret_cast<uintptr_t>(Key.Source) >> 32));
                Mix(Key.Version);
                return Hash;
            }
        };

        mutable FSharedMutex                                HullCacheMutex;
        THashMap<FHullKey, b3HullData*, FHullKeyHash>       HullCache;
        // Built analytically and owned here rather than by Box3D, so they are freed with Memory::Delete.
        THashMap<FHullKey, b3BoxHull*, FHullKeyHash>        BoxHullCache;

        mutable FSharedMutex                                MeshCacheMutex;
        THashMap<FHullKey, b3MeshData*, FHullKeyHash>       MeshCache;

        // Keyed by geometry version, so a replaced mesh builds fresh while bodies still holding the old entry stay valid.
        static FHullKey MakeMeshGeometryKey(const CMesh* Mesh);

        // Keyed by body handle and released in DestroyBodyHandle, after the shapes pointing at it.
        THashMap<uint32, FBodyGeometry>                     BodyGeometry;

        // A dynamic mesh collider's shape, cooked on a worker so a streamed-in chunk never welds and partitions on the game thread.
        struct FDynamicMeshCook
        {
            TAtomic<bool>                           bDone{ false };
            bool                                    bConvex = false;
            // Triangles were committed but cooked into nothing, unlike an empty commit, which clears the shape.
            bool                                    bFailed = false;
            TSharedPtr<FDynamicMeshCollisionInput>  Input;
            TSharedPtr<FBox3DCollisionShape>        Shape;
        };

        // The latest cook per collider; a recommit replaces it, and the job it orphans finishes into nothing.
        THashMap<ECS::FEntity, TSharedPtr<FDynamicMeshCook>> DynamicMeshCooks;

        static void RunDynamicMeshCook(FDynamicMeshCook& Cook);

        // Takes newly committed triangles into cooks, and hands landed shapes to their colliders.
        void CookDynamicMeshColliders(ECS::FRegistry& Registry);
        // Set while the level's bodies are created in bulk, so nothing spawns over ground that has no collision yet.
        bool bCookDynamicMeshesInline = false;

        struct FDeferredBodyUpdate
        {
            ECS::FEntity            Entity;
            FNeedsPhysicsBodyUpdate Update;
        };
        TVector<FDeferredBodyUpdate>            RetryBodyUpdates;

        struct FBodyRecord
        {
            uint32 Handle = Constants::kIndexNoneU32;
            uint64 Revision = 0;
            EPhysicsBodyStatus Status = EPhysicsBodyStatus::Pending;
            FVector3 LastBodyPosition = FVector3(0.0f);
            FQuat LastBodyRotation = FQuat::Identity();
            bool bRebuild = false;
        };

        ECS::TEntityMap<FBodyRecord> RigidBodies;
        ECS::TEntityMap<FBodyRecord> CharacterBodies;

        const FBodyRecord* FindBodyRecord(ECS::FEntity Entity) const;
        uint64 NextBindingRevision = 1;
        TVector<ECS::FEntity> PendingRigidBodies;
        TVector<ECS::FEntity> PendingCharacters;
        TVector<ECS::FEntity> PendingCharacterUpdates;
        TVector<ECS::FEntity> PendingEnableChanges;
        TVector<SCharacterCrouchEvent> CrouchEvents;

        // A rebuilt body's motion, carried from the body it replaces so a runtime resize does not stop it dead.
        struct FCarriedMotion
        {
            ECS::FEntity Entity;
            b3Vec3       Linear;
            b3Vec3       Angular;
            bool         bAwake = true;
        };
        TVector<FCarriedMotion> CarriedMotion;
        TVector<uint32> PendingBodyDestructions;
        TVector<uint32> BodyGenerations;
        uint64 SceneIdentity = 0;

        enum class EBodyCommand : uint8
        {
            Impulse, Force, Torque, AngularImpulse, LinearVelocity, AngularVelocity,
            ImpulseAtPosition, ForceAtPosition, Gravity, Activate, Deactivate, MotionType,
            SurfaceVelocity, Buoyancy
        };

        struct FBodyCommand
        {
            EBodyCommand Type;
            ECS::FEntity Entity = ECS::NullEntity;
            SPhysicsBodyTarget Target;
            FVector3 Value = FVector3(0.0f);
            FVector3 Point = FVector3(0.0f);
            FVector3 Secondary = FVector3(0.0f);
            FVector4 Parameters = FVector4(0.0f);

            // The body binding the command was aimed at, so a removed and re-added component does not inherit it. Zero when none existed yet.
            uint64 Revision = 0;
        };

        enum class EBodyCommandResult : uint8 { Applied, Dropped, Waiting };

        void QueueBodyCommand(const FBodyCommand& Command);
        void ApplyBodyCommands();
        EBodyCommandResult ApplyBodyCommand(const FBodyCommand& Command);

        // Share scales a push, so a ragdoll split by limb mass still changes velocity as one body.
        void ApplyCommandToBody(b3BodyId Body, const FBodyCommand& Command, float Share);
        void ApplyRagdollCommand(const FPhysicsRagdollHandle& Ragdoll, const FBodyCommand& Command);

        // One queue per job thread slot, so callers on any worker push without a lock.
        TVector<TVector<FBodyCommand>> ThreadBodyCommands;
        FMutex BodyCommandMutex;
        TVector<FBodyCommand> OverflowBodyCommands;
        TVector<FBodyCommand> WaitingBodyCommands;
        TVector<FBodyCommand> BodyCommandScratch;
        TVector<FBodyCommand> DrainBodyCommands;

        // Offsets the re-validation phase of resting characters so a settled crowd does not poll on one step.
        uint64                                  CharacterStepCounter = 0;

        TVector<FCharacterWork>                 CharacterWorkScratch;
        TVector<FCharacterPushBucket>           CharacterPushScratch;
        TVector<ECharacterPrep>                 CharacterPrepStates;
        TVector<SCharacterMovementComponent*>   CharacterPrepMovements;
        TVector<FCharacterPrepChunk>            CharacterPrepChunks;
        // Set per work item whose sleeping proxy has to follow, woken in work order after the fan-out since that moves solver sets.
        TVector<uint8>                          CharacterProxyWakes;
        TVector<uint32>                         CharacterFollowers;
        TVector<uint8>                          CharacterFollowerMoves;
        TVector<FCharacterContactBody>          CharacterContacts;
        TVector<float>                          CharacterContactX;
        TVector<float>                          CharacterContactZ;
        Avoidance::FAvoidanceGrid               CharacterContactGrid;
        float                                   CharacterContactMaxRadius = 0.0f;
        float                                   CharacterContactMaxReach = 0.0f;

        // The camera and last step's relevance sources, within CharacterLODRangeSq of which characters stay exact.
        TVector<FVector3>                       CharacterRelevancePoints;
        TVector<FVector3>                       CharacterRelevanceSources;
        float                                   CharacterLODRangeSq = 0.0f;
        uint32                                  CharacterLODInterval = 1;
        // Set once any character asks to, since only then is it worth knowing what moves near them.
        bool                                    bCharactersReuseGround = false;
        // Bodies the last drain saw moving as center and reach, which keep characters near them exact.
        TVector<FVector4>                       AwakeBodyReach;

        FPhysicsUpdateTimings                   LastUpdateTimings;
        // Per move event of the last drain, its body record and its staging slot.
        TVector<FBodyRecord*>                   DrainRecords;
        TVector<uint32>                         DrainSlots;
        // Where physics last read transforms, moved past its own writes.
        ECS::FChangeCursor                      BodySyncCursor;
        TVector<ECS::FEntity>                   MovedBodyScratch;
        // Smoothed wall time of one fixed step, which decides how many steps a frame can afford.
        double                                  AverageStepSeconds = 0.0;


        TVector<FRigidBodyBuildResult>          BatchBuildScratch;
        TVector<EBodyBuildStatus>               BatchStatusScratch;
        TVector<ECS::FEntity>                   PendingDrainScratch;

        FBox3DTaskBridge                        TaskBridge;
        b3WorldId                               WorldId{};
        CWorld*                                 World = nullptr;

        // Dense handle table so the engine's uint32 body id survives Box3D's generational ids.
        TVector<b3BodyId>                       BodyHandles;
        TVector<uint32>                         FreeBodyHandles;

        TVector<FContactRecord>                 ContactDrainScratch;

        struct FActivationRecord
        {
            ECS::FEntity    Entity;
            bool            bActivated;
        };
        TVector<FActivationRecord>              ActivationDrainScratch;


        float                                   Accumulator = 0.0f;
        uint32                                  CollisionSteps = 0;
        uint32                                  MaxBodies = 0;
        bool                                    bWarnedBodyCap = false;

        static constexpr uint32                 kInitialBodyReservation = 4096;
        static constexpr uint32                 kInitialContactReservation = 8192;

        // Hash of the settings last pushed, so an unedited frame skips the setter calls entirely.
        uint64                                  WorldSettingsHash = 0;

        uint32                                  NextRagdollGroupID = 1;

        THashMap<uint32, FStaticBodyGroup>      StaticBodyGroups;
        bool                                    bStaticEnablesChanged = false;
        uint32                                  NextStaticBodyGroupID = 1;

        // Handles of bodies from CreateBody, the only ones DestroyBody and SetBodyTransform will touch.
        THashSet<uint32>                        CreatedBodies;

        struct FBox3DConstraint
        {
            b3JointId               JointId{};
            SConstraintDesc         Description;
            uint64                  RevisionA = 0;
            uint64                  RevisionB = 0;
            bool                    bDestroy = false;
            bool                    bSettingsDirty = false;
            bool                    bMotorSet = false;
            EConstraintMotorMode    MotorMode = EConstraintMotorMode::Off;
            float                   MotorTarget = 0.0f;
            EPhysicsConstraintType  Type = EPhysicsConstraintType::Point;
            float                   BreakForce = 0.0f;
            float                   MotorForceLimit = 0.0f;
            float                   MotorTorqueLimit = 0.0f;
            bool                    bBroken = false;
            bool                    bEnabled = true;
        };
        FMutex                                  ConstraintsMutex;
        THashMap<uint32, FBox3DConstraint>      Constraints;
        uint32                                  NextConstraintID = 1;
        b3BodyId                                WorldAnchorBody = b3_nullBodyId;

        FMutex                                  PendingConstraintMutex;
        TVector<ECS::FEntity>                   PendingConstraintCreations;

        enum class EInterpFlag : uint8 { Interpolate = 0, Skip = 1, BelowKill = 2 };

        // One cache line per slot, so a drained move writes one line and the blend reads one.
        struct CACHE_ALIGN FInterpPose
        {
            SIMD::VFloat4           PrevLocation;
            SIMD::VFloat4           PrevRotation;
            SIMD::VFloat4           CurrLocation;
            SIMD::VFloat4           CurrRotation;
        };

        struct FInterpStaging
        {
            TVector<ECS::FEntity>   Entities;
            TVector<EInterpFlag>    Flags;
            TVector<FInterpPose>    Poses;

            // Every slot past the old count is written by the caller, so the poses grow without zeroing.
            void GrowForOverwrite(size_t Count)
            {
                const int32 N = IntCastChecked<int32>(Count);
                Entities.SetNum(N);
                Flags.SetNumUninitialized(N);
                Poses.SetNumUninitialized(N);
            }

            void Truncate(size_t Count)
            {
                const int32 N = IntCastChecked<int32>(Count);
                Entities.SetNum(N);
                Flags.SetNum(N);
                Poses.SetNum(N);
            }

            void Clear()
            {
                Entities.Reset();
                Flags.Reset();
                Poses.Reset();
            }
        };
        FInterpStaging                          InterpStaging;

        // How far from the previous pose to the current one the staged slots are drawn.
        float                                   InterpAlpha = 1.0f;

        // Characters are restaged on every blend, so their slots trail the bodies and are dropped before the next one.
        uint32                                  InterpBodySlots = 0;
        bool                                    bInterpCharacterTail = false;
        TVector<uint32>                         InterpAppliedParented;

        // Slots of parented bodies with kinematic or static riders, valid until the staging is rebuilt.
        TVector<uint32>                         InterpCarrierSlots;
        TVector<uint8>                          InterpCategory;

        // Body handle to staging slot for this frame, reset through StagedBodyHandles so it stays O(moved).
        TVector<uint32>                         BodyStagingSlot;
        TVector<uint32>                         StagedBodyHandles;

        // Bodies the last blend left between two poses, which settle on the simulated one if no move event refreshes them.
        TVector<uint32>                         SettleCandidates;

        // Dense wake state per body handle, diffed against the move events to raise OnWake / OnSleep.
        TVector<uint8>                          BodyAwake;

        // Kinematic bodies gameplay placed this update, which draw at that placement rather than the stepped pose.
        TVector<uint8>                          BodyAuthoredKinematic;
        TVector<uint32>                         AuthoredKinematicHandles;
        TVector<uint32>                         PreviousAuthoredKinematicHandles;
    };
}
