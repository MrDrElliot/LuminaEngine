#pragma once

#include "World/ECS/Entity.h"
#include "PhysicsTypes.h"
#include "Core/Templates/Optional.h"
#include "Containers/Function.h"
#include "Containers/FunctionRef.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Memory/SmartPtr.h"
#include "Core/Math/AABB.h"
#include "Core/Math/Matrix/MatrixMath.h"
#include "Ray/RayCast.h"
#include "Core/Object/ObjectMacros.h"
#include "PhysicsScene.generated.h"

namespace Lumina
{
    class CPhysicsAsset;
    class CMesh;
    struct SMeshCollision;
    class CPhysicsMaterial;
    struct FSkeletonResource;
    struct FPhysicsRagdollHandle;
}

namespace Lumina::Physics
{
    // A cooked collision shape at unit scale, never changed after the cook; colliders, bodies and navmesh bakes share it.
    class RUNTIME_API FCollisionShape
    {
    public:
        virtual ~FCollisionShape() = default;

        // Each triangle's corners in shape space, a hull's faces fanned.
        virtual void ForEachTriangle(TFunctionRef<void(const FVector3&, const FVector3&, const FVector3&)> Func) const = 0;

        FVector3 LocalMin = FVector3(0.0f);
        FVector3 LocalMax = FVector3(0.0f);
        bool     bConvex  = false;
    };

    // A box grown by Radius on every side, so a sphere has no extent and a capsule only one along its up axis.
    struct FRoundedBox
    {
        FVector3 Center     = FVector3(0.0f);
        float    Radius     = 0.0f;
        FQuat    Rotation   = FQuat::Identity();
        FVector3 HalfExtent = FVector3(0.0f);
    };

    // Inputs to build one ragdoll. Backend neutral so gameplay and world code can drive it.
    struct FRagdollDesc
    {
        ECS::FEntity                Entity = ECS::NullEntity;            // Owning entity; written to each body's user data for contact mapping.
        CPhysicsAsset*              Asset = nullptr;                 // Authored bodies/constraints; null => auto-generate from Skeleton.
        const FSkeletonResource*    Skeleton = nullptr;             // Source skeleton (bone hierarchy + bind pose).
        const TVector<FMatrix4>*    ComponentBoneGlobals = nullptr; // Component-space bone global transforms to spawn at (size == bone count).
        FMatrix4                    EntityToWorld;                  // Entity world matrix (component space -> world).
        SCollisionProfile           FallbackProfile;               // Applied when Asset is null.
        uint32                      CollisionGroupID = 0;           // Unique per ragdoll for parent/child self-collision filtering.
    };

    // Runtime motor drive mode for a powered Hinge/Slider constraint.
    REFLECT()
    enum class EConstraintMotorMode : uint8
    {
        Off      = 0,   // Motor disabled (joint is free / friction only).
        Velocity = 1,   // Drive toward a target velocity (rad/s hinge, m/s slider).
        Position = 2,   // Drive toward a target position (rad hinge, m slider) via the motor spring.
    };

    // Names a constraint made through the physics subsystem, invalid when none was made.
    REFLECT()
    struct SConstraintHandle
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        uint32 Id = 0;

        bool IsValid() const { return Id != 0; }

        bool operator==(const SConstraintHandle& Other) const { return Id == Other.Id; }
    };

    // Frames are world space, and a body set to ECS::NullEntity is fixed to the world.
    REFLECT()
    struct SConstraintDesc
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        EPhysicsConstraintType  Type        = EPhysicsConstraintType::Point;

        PROPERTY(Hidden)
        ECS::FEntity            BodyA       = ECS::NullEntity;            // ECS::NullEntity => world anchor (parent).

        PROPERTY(Hidden)
        ECS::FEntity            BodyB       = ECS::NullEntity;            // The constrained (child) body.

        PROPERTY(Hidden)
        FVector3                Anchor      = FVector3(0.0f);        // World pivot (Point/Hinge/Slider/Cone).

        PROPERTY(Hidden)
        FVector3                Axis        = FVector3(0.0f, 1.0f, 0.0f); // Hinge/Cone axis or Slider direction (world).

        PROPERTY(Hidden)
        FVector3                AnchorB     = FVector3(0.0f);        // Distance: second attach point (Anchor is the first).

        PROPERTY(Hidden)
        float                   MinLimit    = 0.0f;                  // Hinge angle (rad) / Slider pos (m) / Distance min.

        PROPERTY(Hidden)
        float                   MaxLimit    = 0.0f;                  // Hinge angle (rad) / Slider pos (m) / Distance max.

        PROPERTY(Hidden)
        float                   HalfConeAngle = 0.0f;               // Cone half-angle (rad).

        PROPERTY(Hidden)
        bool                    bHasLimits  = false;                 // When false, the joint is unlimited on its free axis.

        PROPERTY(Hidden)
        float                   LimitFrequency = 0.0f;               // Soft-limit spring (0 = hard limit).

        PROPERTY(Hidden)
        float                   LimitDamping   = 0.0f;

        PROPERTY(Hidden)
        float                   MaxFriction    = 0.0f;               // Hinge friction torque (N m) / Slider friction force (N).

        PROPERTY(Hidden)
        float                   MotorFrequency = 0.0f;               // Position-motor spring (0 = stiff default).

        PROPERTY(Hidden)
        float                   MotorDamping   = 0.0f;

        PROPERTY(Hidden)
        float                   MotorForceLimit  = 0.0f;             // Slider motor max force (N), 0 = unlimited.

        PROPERTY(Hidden)
        float                   MotorTorqueLimit = 0.0f;             // Hinge motor max torque (N m), 0 = unlimited.

        PROPERTY(Hidden)
        float                   BreakForce  = 0.0f;                  // Disable the joint when applied force exceeds this (N). 0 = unbreakable.

        PROPERTY(Hidden)
        bool                    bCollide    = false;                 // The two bodies still touch each other.

    };

    // One static collision instance with no entity of its own (foliage), in world space, built from Collision when set and Mesh otherwise.
    struct FStaticInstanceDesc
    {
        FVector3                Position = FVector3(0.0f);
        FQuat                   Rotation = FQuat::Identity();
        FVector3                Scale = FVector3(1.0f);
        const CMesh*            Mesh = nullptr;
        const SMeshCollision*   Collision = nullptr;
        const CPhysicsMaterial* Material = nullptr;
        SCollisionProfile       Profile = { .Layer = ECollisionProfiles::Static };
        bool                    bConvex = true;
        int32                   SourceIndex = -1;       // Echoed back as the InstanceIndex of ray and overlap results.
        // A cooked shape, such as a height field, which takes the place of Collision and Mesh.
        TSharedPtr<const FCollisionShape> Shape;
    };

    // Heights in world units above the body, row z of CountX samples after row z - 1, spaced Spacing apart in X and Z.
    struct FHeightFieldDesc
    {
        TVector<float> Heights;
        int32          CountX  = 0;
        int32          CountZ  = 0;
        float          Spacing = 1.0f;
        // Every patch of one terrain quantizes over the same range, so their shared edges meet exactly.
        float          MinHeight = 0.0f;
        float          MaxHeight = 0.0f;
    };

    // A body no entity owns, for procedural or tool geometry. Shapes come from Collision when set, else from the raw triangles, three indices each.
    struct FPhysicsBodyDesc
    {
        EBodyType               Type = EBodyType::Static;
        FVector3                Position = FVector3(0.0f);
        FQuat                   Rotation = FQuat::Identity();
        FVector3                Scale = FVector3(1.0f);
        TSpan<const FVector3>   TriangleVertices;
        TSpan<const uint32>     TriangleIndices;
        const SMeshCollision*   Collision = nullptr;
        const CPhysicsMaterial* Material = nullptr;
        SCollisionProfile       Profile = { .Layer = ECollisionProfiles::Static };
        float                   Mass = 0.0f;            // 0 keeps the mass the shapes give a dynamic body.
    };

    enum class EPhysicsBodyStatus : uint8 { Missing, Pending, Ready, Failed };

    // Everything a character's next step reads from its last one, so a predicting client can rewind to it.
    struct FCharacterNetState
    {
        FVector3 Position       = FVector3(0.0f);
        FQuat    Rotation       = FQuat::Identity();
        FVector3 Velocity       = FVector3(0.0f);
        FVector3 GroundNormal   = FVector3(0.0f, 1.0f, 0.0f);
        FVector3 GroundVelocity = FVector3(0.0f);
        int32    JumpCount      = 0;
        bool     bGrounded      = false;
        bool     bCrouched      = false;
        // What it stands on when that can move, and where on it, which still holds once that has moved on.
        ECS::FEntity Ground     = ECS::NullEntity;
        FVector3 GroundSpot   = FVector3(0.0f);
        float    TetherLength   = 0.0f;
        FVector3 TetherAnchor   = FVector3(0.0f);
        bool     bVaulting      = false;
        float    VaultTop       = 0.0f;
        FVector3 VaultTo        = FVector3(0.0f);
    };

    // One fixed step of character input. A speed of zero keeps the component's own.
    struct FCharacterMoveInput
    {
        FVector3 Direction = FVector3(0.0f);
        float    Throttle  = 0.0f;
        float    LookYaw   = 0.0f;
        float    MoveSpeed = 0.0f;
        float    SprintSpeed = 0.0f;
        uint32   Buttons   = 0;
        bool     bHasMove  = false;
        bool     bJump     = false;
        bool     bCrouch   = false;
        // What it stands on has made this step's move already, so only its own walking counts.
        bool     bGroundHeld = false;
    };

    enum class ECharacterNetDrive : uint8
    {
        Simulated,       // stepped by the physics loop from its controller
        FollowTransform, // placed where its transform says, for a copy another peer controls
        Commands,        // stepped by the physics loop from what CommandCharacter gave it, and not without
    };

    struct FPhysicsBodyState
    {
        FVector3 Position = FVector3(0.0f);
        FQuat Rotation = FQuat::Identity();
        FVector3 LinearVelocity = FVector3(0.0f);
        FVector3 AngularVelocity = FVector3(0.0f);
        FVector3 CenterOfMass = FVector3(0.0f);
        float Mass = 0.0f;
        bool bAwake = false;
    };

    // What a system may call while others run: queries, body reads, and body changes that queue for the next step.
    class IPhysicsQueries
    {
    public:

        virtual ~IPhysicsQueries() = default;

        virtual void DeactivateBody(ECS::FEntity Entity) = 0;

        virtual void ActivateBody(ECS::FEntity Entity) = 0;

        virtual void ChangeBodyMotionType(ECS::FEntity Entity, EBodyType NewType) = 0;

        // Whether the body is awake (active) vs asleep (at rest). Default false.
        virtual bool IsBodyActive(ECS::FEntity Entity) const { return false; }

        virtual EPhysicsBodyStatus GetBodyStatus(ECS::FEntity Entity) const = 0;

        virtual bool TryGetBodyState(ECS::FEntity Entity, FPhysicsBodyState& Out) const = 0;

        virtual bool TryGetTargetState(const SPhysicsBodyTarget& Target, FPhysicsBodyState& Out) const = 0;

        virtual void AddForceAtTarget(const SPhysicsBodyTarget& Target, const FVector3& Force, const FVector3& Point) = 0;

        virtual void AddImpulseAtTarget(const SPhysicsBodyTarget& Target, const FVector3& Impulse, const FVector3& Point) = 0;

        virtual void SetTargetLinearVelocity(const SPhysicsBodyTarget& Target, const FVector3& Velocity) = 0;

        virtual void SetTargetAngularVelocity(const SPhysicsBodyTarget& Target, const FVector3& Velocity) = 0;

        virtual TOptional<SRayResult> CastRay(const SRayCastSettings& Settings) = 0;

        // Every body the ray crosses, near-to-far (penetrating bullets). OutHits is cleared first.
        virtual void CastRayAll(const SRayCastSettings& Settings, TVector<SRayResult>& OutHits) = 0;

        // Whether anything blocks the ray, stopping at the first hit rather than finding the nearest.
        virtual bool CastRayAny(const SRayCastSettings& Settings) = 0;

        // The ray against one entity's body alone, everything else ignored.
        virtual TOptional<SRayResult> CastRayAgainst(ECS::FEntity Entity, const FVector3& Start, const FVector3& End) = 0;

        // Sweep hits near-to-far; OutHits is cleared first, so reusing one buffer keeps the query alloc-free.
        virtual void CastShapeAll(const SQueryShape& Shape, const FVector3& Start, const FVector3& End, ECollisionProfiles LayerMask,
                                  TSpan<const ECS::FEntity> IgnoreEntities, TVector<SRayResult>& OutHits) = 0;

        // Nearest sweep hit; lets the backend shrink the query instead of gathering every hit behind it.
        virtual TOptional<SRayResult> CastShapeClosest(const SQueryShape& Shape, const FVector3& Start, const FVector3& End,
                                                       ECollisionProfiles LayerMask, TSpan<const ECS::FEntity> IgnoreEntities) = 0;

        // Distinct entities and instances intersecting the shape; returns the count written, == Out.Num() means possibly more.
        virtual int32 OverlapShape(const SQueryShape& Shape, const FVector3& Center, ECollisionProfiles LayerMask,
                                   TSpan<const ECS::FEntity> IgnoreEntities, TSpan<SOverlapResult> Out) = 0;

        // Every solid shape touching the box as a rounded box, how many it wrote, and whether a mesh or terrain is there that no box stands for.
        virtual int32 GatherNearbyShapes(const SAABB& Bounds, ECollisionProfiles LayerMask, TSpan<const ECS::FEntity> IgnoreEntities,
                                         TSpan<FRoundedBox> Out, bool& bOutSurface) const = 0;

        // False when the entity has no body.
        virtual bool GetClosestPointOnBody(ECS::FEntity Entity, const FVector3& Point, FVector3& OutPoint) const = 0;

        virtual bool GetBodyBounds(ECS::FEntity Entity, SAABB& OutBounds) const = 0;

        void CastSphere(const SSphereCastSettings& Settings, TVector<SRayResult>& OutHits)
        {
            CastShapeAll(SQueryShape::Sphere(Settings.Radius), Settings.Start, Settings.End, Settings.LayerMask, Settings.IgnoreEntities, OutHits);
        }

        TOptional<SRayResult> CastSphereClosest(const SSphereCastSettings& Settings)
        {
            return CastShapeClosest(SQueryShape::Sphere(Settings.Radius), Settings.Start, Settings.End, Settings.LayerMask, Settings.IgnoreEntities);
        }

        // Every overlap result, Out cleared first and grown until the scene stops filling it.
        void OverlapAll(const SQueryShape& Shape, const FVector3& Center, ECollisionProfiles LayerMask,
                        TSpan<const ECS::FEntity> IgnoreEntities, TVector<SOverlapResult>& Out)
        {
            constexpr int32 MaxOverlapResults = 16384;
            int32 Capacity = 64;
            int32 Written = 0;
            for (;;)
            {
                Out.SetNum(Capacity);
                Written = OverlapShape(Shape, Center, LayerMask, IgnoreEntities, TSpan<SOverlapResult>(Out.GetData(), (size_t)Capacity));
                if (Written < Capacity || Capacity >= MaxOverlapResults)
                {
                    break;
                }
                Capacity *= 2;
            }
            Out.SetNum(Written);
        }

        // Bodies containing the world point, a zero-radius overlap rather than a sweep.
        int32 CollidePoint(const FVector3& Point, TSpan<const ECS::FEntity> IgnoreEntities, TSpan<SOverlapResult> Out)
        {
            return OverlapShape(SQueryShape::Sphere(0.0f), Point, ECollisionProfiles::All, IgnoreEntities, Out);
        }

        int32 OverlapSphere(const FVector3& Center, float Radius, TSpan<const ECS::FEntity> IgnoreEntities, TSpan<SOverlapResult> Out)
        {
            return OverlapShape(SQueryShape::Sphere(Radius), Center, ECollisionProfiles::All, IgnoreEntities, Out);
        }

        int32 OverlapBox(const FVector3& Center, const FVector3& HalfExtents, const FQuat& Rotation, TSpan<const ECS::FEntity> IgnoreEntities, TSpan<SOverlapResult> Out)
        {
            return OverlapShape(SQueryShape::Box(HalfExtents, Rotation), Center, ECollisionProfiles::All, IgnoreEntities, Out);
        }

        // An entity whose ragdoll is simulating takes these as one whole ragdoll, pushes shared out by limb mass.
        virtual void AddForce(ECS::FEntity Entity, const FVector3& Force) = 0;

        virtual void AddImpulse(ECS::FEntity Entity, const FVector3& Impulse) = 0;

        virtual void AddTorque(ECS::FEntity Entity, const FVector3& Torque) = 0;

        virtual void AddAngularImpulse(ECS::FEntity Entity, const FVector3& AngularImpulse) = 0;

        virtual void AddForceAtPosition(ECS::FEntity Entity, const FVector3& Force, const FVector3& Position) = 0;

        virtual void AddImpulseAtPosition(ECS::FEntity Entity, const FVector3& Impulse, const FVector3& Position) = 0;

        virtual void SetLinearVelocity(ECS::FEntity Entity, const FVector3& Velocity) = 0;

        virtual void SetAngularVelocity(ECS::FEntity Entity, const FVector3& AngularVelocity) = 0;

        virtual void SetGravityFactor(ECS::FEntity Entity, float Factor) = 0;

        // Shape-accurate buoyancy.
        virtual void ApplyBuoyancyImpulse(ECS::FEntity Entity, const FVector3& SurfacePosition, const FVector3& SurfaceNormal,
            float Buoyancy, float LinearDrag, float AngularDrag, const FVector3& FluidVelocity, float DeltaTime) {}

        // Conveyor belt / moving surface: objects resting on this body's surface are dragged at this world-space velocity (linear m/s, angular rad/s). Zero clears it. Default is a no-op.
        virtual void SetSurfaceVelocity(ECS::FEntity Entity, const FVector3& Linear, const FVector3& Angular) {}

        virtual FVector3 GetVelocityAtPoint(ECS::FEntity Entity, const FVector3& Point) const = 0;

        virtual FVector3 GetLinearVelocity(ECS::FEntity Entity) const = 0;

        virtual FVector3 GetAngularVelocity(ECS::FEntity Entity) const = 0;

        virtual FVector3 GetCenterOfMass(ECS::FEntity Entity) const= 0;

        // Body mass in kg, or 0 for a body that cannot move (static/kinematic have infinite mass). Default 1 by default; callers scaling a force by it get sane behavior either way.
        virtual float GetBodyMass(ECS::FEntity Entity) const { return 1.0f; }

        // Actual current body pose, NOT the interpolated render transform (STransformComponent is lagged).
        virtual FVector3 GetBodyPosition(ECS::FEntity Entity) const = 0;

        virtual FQuat GetBodyRotation(ECS::FEntity Entity) const = 0;

        // Current live body count and the configured ceiling. Lets bulk spawners (fracture) clamp to capacity instead of overflowing the body arrays.
        virtual uint32 GetBodyCount() = 0;

        virtual uint32 GetMaxBodyCount() = 0;

        // Bodies the solver is simulating this step, the asleep ones left out; one call, where asking each body is one per body.
        virtual uint32 GetAwakeBodyCount() = 0;

        // Read the simulated body transforms back into component-space GPU skinning matrices (Global*InvBind). OutBoneTransforms is sized to the skeleton; unmapped bones are rebuilt from their parent + bind local.
        virtual bool IsRagdollReady(const FPhysicsRagdollHandle& Handle) const = 0;

        virtual void ReadRagdollPose(const FPhysicsRagdollHandle& Handle, const FMatrix4& WorldToEntity, const FSkeletonResource* Skeleton, TVector<FMatrix4>& OutBoneTransforms) = 0;

        // The limb simulating Bone, or its nearest ancestor with a body. Unset until the entity's ragdoll is simulating.
        virtual SPhysicsBodyTarget GetRagdollBoneTarget(ECS::FEntity Entity, FName Bone) const = 0;

        // World-space transform of the ragdoll's root body (used to drive the owning entity so culling tracks it).
        virtual void GetRagdollRootTransform(const FPhysicsRagdollHandle& Handle, FVector3& OutPosition, FQuat& OutRotation) = 0;
    };

    class IPhysicsScene : public IPhysicsQueries
    {
    public:

        virtual ~IPhysicsScene() { }
        IPhysicsScene() = default;
        IPhysicsScene(const IPhysicsScene&) = delete;
        IPhysicsScene& operator=(const IPhysicsScene&) = delete;
        IPhysicsScene(IPhysicsScene&&) = delete;
        IPhysicsScene& operator=(IPhysicsScene&&) = delete;
        virtual void PreUpdate() = 0;
        virtual void Update(double DeltaTime) = 0;

        // Runs before each solver step, the only place a force survives the accumulator reset. ReadsTransforms says whether it reads entity transforms.
        void SetPreStepCallback(TFunction<void(float)> Callback, TFunction<bool()> ReadsTransforms)
        {
            PreStepCallback = Move(Callback);
            PreStepReadsTransforms = Move(ReadsTransforms);
        }

        // Runs around every fixed character step, after input is latched, so netcode can record or replace it.
        void SetCharacterStepHook(TFunction<void(float, bool)> Hook) { CharacterStepHook = Move(Hook); }

        virtual bool GetCharacterNetState(ECS::FEntity Entity, FCharacterNetState& Out) const { return false; }
        virtual bool SetCharacterNetState(ECS::FEntity Entity, const FCharacterNetState& State) { return false; }

        // Input for the step about to run of a character driven by Commands. Without any it stays put, on ground that may still carry it.
        virtual void CommandCharacter(ECS::FEntity Entity, const FCharacterMoveInput& Input) {}

        // Runs Change, which may put the character elsewhere, and draws it sliding there from where it was seen.
        virtual void EaseCharacter(ECS::FEntity Entity, TFunctionRef<void()> Change) { Change(); }

        // One more fixed step of a single character, drawn as part of its last. A replay discards its pushes on dynamic bodies.
        virtual bool SimulateCharacterStep(ECS::FEntity Entity, const FCharacterMoveInput& Input, float FixedDt, bool bReplay) { return false; }

        virtual void SetCharacterNetDrive(ECS::FEntity Entity, ECharacterNetDrive Drive) {}

        virtual void PostUpdate() = 0;
        virtual void Simulate() = 0;
        virtual void StopSimulate() = 0;

        // Game-thread send of what the step recorded into the world's event queues. Pair with Update.
        virtual void DispatchPendingEvents() {}
        
        // Static bodies for instanced geometry (foliage), merged per material and cell into compound bodies; hits report Owner. 0 = nothing built.
        virtual uint32 CreateStaticBodyGroup(ECS::FEntity Owner, TSpan<const FStaticInstanceDesc> Instances) { return 0; }
        virtual void DestroyStaticBodyGroup(uint32 GroupID) {}
        // Takes one instance's body out of the world or puts it back, by the SourceIndex it was made with.
        virtual void SetStaticInstanceEnabled(uint32 GroupID, int32 SourceIndex, bool bEnabled) {}

        // Built before returning, so the target can be driven and read at once; unset when nothing was built. Hits on it report no entity.
        virtual SPhysicsBodyTarget CreateBody(const FPhysicsBodyDesc& Desc) { return {}; }
        virtual void DestroyBody(const SPhysicsBodyTarget& Body) {}
        virtual void SetBodyTransform(const SPhysicsBodyTarget& Body, const FVector3& Position, const FQuat& Rotation) {}

        // Must be called outside the physics step, and returns null on failure.
        virtual TSharedPtr<FPhysicsRagdollHandle> CreateRagdoll(const FRagdollDesc& Desc) = 0;

        // Remove a ragdoll's bodies + constraints from the scene. Safe with a null/empty handle.
        virtual void DestroyRagdoll(const TSharedPtr<FPhysicsRagdollHandle>& Handle) = 0;

        // Monotonic unique id for the next ragdoll's self-collision group.
        virtual uint32 AllocateRagdollGroupID() = 0;

        // Retunes the entity's simulating ragdoll to Asset's joint limits and soft limit springs without rebuilding it.
        virtual void RetuneRagdollLimits(ECS::FEntity Entity, const CPhysicsAsset& Asset) {}

        // Create returns a non-zero handle, and like CreateRagdoll it must be called outside the physics step.
        virtual uint32 CreateConstraint(const SConstraintDesc& Desc) { return 0; }
        virtual void DestroyConstraint(uint32 ConstraintID) {}
        virtual void SetConstraintEnabled(uint32 ConstraintID, bool bEnabled) {}
        // Drive a Hinge/Slider motor. Target is rad/s|m/s for Velocity, rad|m for Position; ignored for Off.
        virtual void SetConstraintMotor(uint32 ConstraintID, EConstraintMotorMode Mode, float Target) {}
        // True once a breakable joint's applied force exceeded its BreakForce (the joint is then disabled).
        virtual bool IsConstraintBroken(uint32 ConstraintID) { return false; }
        // A Hinge's angle in radians or a Slider's position in meters, and 0 for joints without a single driven scalar.
        virtual float GetConstraintValue(uint32 ConstraintID) { return 0.0f; }

    protected:

        TFunction<void(float)> PreStepCallback;
        TFunction<bool()> PreStepReadsTransforms;
        TFunction<void(float, bool)> CharacterStepHook;
    };
}
