#include "RuntimePCH.h"
#include "World/ECS/Registry.h"
#include "Box3DPhysicsScene.h"

#include <box3d/collision.h>

#include "Box3DCharacterHandle.h"
#include "Box3DInternal.h"
#include "Box3DUtils.h"

#include "Log/Log.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/RendererUtils.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/World.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina::Physics
{
    namespace
    {
        // Matches the per-shape buffer b3World_CollideMover fills.
        constexpr int32 kMaxMoverPlanes = 64;
        constexpr float kMoveTolerance = 0.01f;

        // Below this the character is treated as at rest, so slope drift is cut instead of decayed toward zero.
        constexpr float kRestSpeedSq = 0.01f * 0.01f;

        // A correction any farther than this is a teleport and is drawn as one.
        constexpr float kFarthestSlide = 1.0f;

        // A rope tied or shortened past taut takes up the rest at this many meters per second, never in one yank.
        constexpr float kTetherTakesUp = 3.0f;

        // Shares of the ground friction felt in the air, less on a rope so a swing carries across.
        constexpr float kFallingDrag = 0.1f;
        constexpr float kHangingDrag = 0.02f;

        // Below this a floor normal is too close to horizontal for the ramp solve to stay finite.
        constexpr float kMinRampNormalY = 0.1f;

        // A face already this close to vertical acts as a wall unchanged.
        constexpr float kMinSteepNormalY = 0.02f;

        // How far past a ledge's edge the floor under a step is read, enough to clear the bevel of a worn edge.
        constexpr float kLedgeProbeInset = 0.05f;

        // Below this pace nothing is trying to climb, in meters per second so the gate holds at any physics rate.
        constexpr float kMinStepSpeed = 0.1f;

        // Share of the wanted travel a step must gain over the slide before it is taken.
        constexpr float kStepGainFraction = 0.25f;

        // How far below a followed character that was airborne the floor can be and still count as landed.
        constexpr float kFollowLandingReach = 0.05f;

        // A couple of seconds of fixed steps, long past any deferred collider build.
        constexpr uint32 kAwaitingGroundWarnSteps = 120;

        // Resting characters force a full step this often so an unsignalled world change cannot hold them stale; power of two, phased per entity.
        constexpr uint64 kRestPollMask = 15;

        // A character step is microseconds of world queries, so the fan-out pays for itself at a low count.
        constexpr uint32 kCharacterParallelThreshold = 16;
        constexpr uint32 kCharacterParallelGrain = 4;
        constexpr uint32 kCharacterFollowGrain = 32;

        // The latch is a few dozen nanoseconds per character, so it only fans out for a crowd.
        constexpr uint32 kCharacterLatchParallelThreshold = 2048;

        // Ground counts as even when every surface near the capsule touches it within this of one plane.
        constexpr float kEvenGroundTolerance = 0.04f;

        // How far a character may sit off the ground it remembers and still be standing on it.
        constexpr float kOpenGroundSlack = 0.12f;

        // Remembered ground is looked at again after this many steps whatever the distance, so a door that opened or a floor that went is noticed.
        constexpr uint64 kOpenGroundSteps = 30;
        // How long a character among walls waits before looking for open ground again.
        constexpr uint64 kOpenGroundRetrySteps = 10;

        // How long a passing rigid body keeps the characters it came near exact, so a bouncing crate does not toggle their proxies.
        constexpr uint64 kNearBodyHoldSteps = 30;

        // Past a body's reach, so a character it might shove in the next step already has its proxy.
        constexpr float kAwakeBodyMargin = 1.0f;

        // A proxy below this speed falls asleep, low enough that any real walk wakes it again.
        constexpr float kProxySleepThreshold = 0.01f;

        // Slack on a step's reach bound for the speed gained within the step.
        constexpr float kReachSlack = 1.25f;

        // Keeps a massless character from taking an infinite share of a gap.
        constexpr float kMinContactMass = 1.0f;

        // Closer than this two capsules have no usable direction between them, so one is picked from the pair.
        constexpr float kCoincidentDistance = 1.0e-4f;

        // Gathered per move iteration; the extras are only needed to push whatever the mover leaned on.
        struct FMoverPlanes
        {
            b3CollisionPlane    Planes[kMaxMoverPlanes];
            b3Vec3              Points[kMaxMoverPlanes];
            b3ShapeId           Shapes[kMaxMoverPlanes];
            int32               Count = 0;
            // Short of the array when neighbor planes need the tail, so a busy floor cannot crowd them out.
            int32               Capacity = kMaxMoverPlanes;
            float               CosMaxSlope = 0.0f;

            // The first WorldCount planes came from Box3D shapes, the rest stand for other characters.
            int32               WorldCount = 0;

            b3Pos               Origin{};
            b3BodyId            IgnoreBody{};
            SCollisionProfile   Profile{};
            float               WadeThroughMass = 0.0f;
            bool                bPermissive = true;
            bool                bCollideWithCharacters = true;
            ECS::FEntity        Entity{};
        };

        bool MoverAcceptsShape(const FMoverPlanes& Query, b3ShapeId ShapeId)
        {
            if (B3_ID_EQUALS(b3Shape_GetBody(ShapeId), Query.IgnoreBody))
            {
                return false;
            }

            if (!Query.bCollideWithCharacters && Box3DUtils::IsCharacterProxyUserData(b3Shape_GetUserData(ShapeId)))
            {
                return false;
            }

            // The proxy capsule still collides with these, which is what shoves them aside.
            if (Query.WadeThroughMass > 0.0f)
            {
                const b3BodyId Body = b3Shape_GetBody(ShapeId);
                if (b3Body_GetType(Body) == b3_dynamicBody && b3Body_GetMass(Body) <= Query.WadeThroughMass)
                {
                    return false;
                }
            }

            return Box3DUtils::ShouldProfileCollideWithShape(Query.Profile, ShapeId, Query.bPermissive);
        }

        // Too-steep faces collide as a vertical wall, so the offset is rescaled to hold the same contact, since penetration along it is deeper.
        b3Plane UprightIfTooSteep(const b3Plane& Plane, float CosMaxSlope)
        {
            if (Plane.normal.y <= kMinSteepNormalY || Plane.normal.y >= CosMaxSlope)
            {
                return Plane;
            }
            const float Horizontal = b3Length(b3Vec3{ Plane.normal.x, 0.0f, Plane.normal.z });
            const b3Vec3 Upright = b3MulSV(1.0f / Horizontal, b3Vec3{ Plane.normal.x, 0.0f, Plane.normal.z });
            return b3Plane{ Upright, Plane.offset / Horizontal };
        }

        bool GatherPlanes(b3ShapeId ShapeId, const b3PlaneResult* Results, int32 PlaneCount, void* Context)
        {
            FMoverPlanes& Out = *static_cast<FMoverPlanes*>(Context);

            if (!MoverAcceptsShape(Out, ShapeId))
            {
                return true;
            }

            const int32 StartCount = Out.Count;
            for (int32 i = 0; i < PlaneCount && Out.Count < Out.Capacity; ++i)
            {
                Out.Planes[Out.Count] = b3CollisionPlane{ UprightIfTooSteep(Results[i].plane, Out.CosMaxSlope), FLT_MAX, 0.0f, true };
                Out.Points[Out.Count] = b3Add(Out.Origin, Results[i].point);
                Out.Shapes[Out.Count] = ShapeId;
                ++Out.Count;
            }

            if (Out.Count - StartCount < PlaneCount)
            {
                LOG_WARN_ONCE("Box3DCharacter: entity {} gathered more than {} collision planes in one mover step, the rest are dropped.", Out.Entity.Value, kMaxMoverPlanes);
            }

            return true;
        }

        void InitMoverQuery(FMoverPlanes& Query, const FPhysicsCharacterHandle& Character, ECS::FEntity Entity)
        {
            Query.IgnoreBody             = Character.ProxyBody;
            Query.Profile                = Character.Profile;
            Query.bPermissive            = Box3DUtils::UsesPermissiveCollisionFilter();
            Query.bCollideWithCharacters = Character.bCollideWithCharacters;
            Query.WadeThroughMass        = Character.WadeThroughMass;
            Query.CosMaxSlope            = Character.CosMaxSlope;
            Query.Entity                 = Entity;
        }

        // The crouched capsule drops its center by the height it loses, so the feet stay where they were.
        void ApplyCharacterShape(FPhysicsCharacterHandle& Character, const SCharacterPhysicsComponent& Physics,
                                 const SCharacterMovementComponent* Movement)
        {
            Physics.GetActiveCapsule(Movement, Character.HalfHeight, Character.CrouchDrop);
            Character.Radius            = Physics.Radius;
            Character.TranslationOffset = Physics.TranslationOffset;

            if (b3Shape_IsValid(Character.ProxyShape))
            {
                const b3Capsule Capsule = Character.MakeBodyCapsule();
                b3Shape_SetCapsule(Character.ProxyShape, &Capsule);
            }
        }

        // Everything the mover reads from the component, so a patch takes effect without rebuilding the character.
        void ApplyCharacterSettings(FPhysicsCharacterHandle& Character, const SCharacterPhysicsComponent& Physics,
                                    const SCharacterMovementComponent* Movement)
        {
            Character.Padding                = Physics.Padding;
            Character.StepHeight             = Physics.StepHeight;
            Character.StickToFloorDistance   = Physics.StickToFloorDistance;
            Character.CosMaxSlope            = Math::Cos(Math::Radians(Physics.MaxSlopeAngle));
            Character.MaxStrength            = Physics.MaxStrength;
            Character.Mass                   = Physics.Mass;
            Character.MaxCollisionIterations = (int32)Math::Max(Physics.MaxCollisionIterations, 1u);
            Character.bCollideWithCharacters = Physics.bCollideWithCharacters;
            Character.WadeThroughMass        = Physics.WadeThroughMass;
            Character.bLODRelevanceSource    = Physics.bLODRelevanceSource;
            Character.Profile                = Physics.CollisionProfile;
            Character.Filter                 = Box3DUtils::MakeQueryFilter(Physics.CollisionProfile);
            Character.WorldFilter            = Box3DUtils::MakeQueryFilter(Physics.CollisionProfile, false);
            Character.GroundReuseDistance    = Physics.GroundReuseDistance;
            Character.bOpenGround            = false;

            if (b3Shape_IsValid(Character.ProxyShape))
            {
                b3Shape_SetFilter(Character.ProxyShape, Box3DUtils::MakeShapeFilter(Physics.CollisionProfile, 0, true), true);
                b3Shape_SetUserData(Character.ProxyShape, Box3DUtils::PackProfileUserData(Physics.CollisionProfile, true));
            }

            ApplyCharacterShape(Character, Physics, Movement);
        }

        // A surface facing down that reaches into the standing capsule, which is all that can stop a crouched character standing.
        bool HasRoomToStand(const FPhysicsCharacterHandle& Character, float StandingHalfHeight, ECS::FEntity Entity)
        {
            constexpr float CeilingNormalY = -0.1f;
            constexpr float StandClearance = 0.01f;

            const FVector3& Offset = Character.TranslationOffset;
            const b3Capsule Standing{ b3Vec3{ Offset.x, Offset.y - StandingHalfHeight, Offset.z },
                                      b3Vec3{ Offset.x, Offset.y + StandingHalfHeight, Offset.z }, Character.Radius };

            FMoverPlanes Gathered;
            InitMoverQuery(Gathered, Character, Entity);
            Gathered.Origin = Box3DUtils::ToB3Vec3(Character.Position);
            b3World_CollideMover(Character.WorldId, Gathered.Origin, &Standing, Character.Filter, &GatherPlanes, &Gathered);

            const FVector3 Center = Character.Position + Offset;
            for (int32 i = 0; i < Gathered.Count; ++i)
            {
                if (Gathered.Planes[i].plane.normal.y > CeilingNormalY)
                {
                    continue;
                }
                const FVector3 Point(Gathered.Points[i].x, Gathered.Points[i].y, Gathered.Points[i].z);
                const FVector3 OnAxis(Center.x, Math::Clamp(Point.y, Center.y - StandingHalfHeight, Center.y + StandingHalfHeight), Center.z);
                if (Math::Length(Point - OnAxis) < Character.Radius - StandClearance)
                {
                    return false;
                }
            }
            return true;
        }

        bool MoverCastFilter(b3ShapeId ShapeId, void* Context)
        {
            return MoverAcceptsShape(*static_cast<const FMoverPlanes*>(Context), ShapeId);
        }

        // The floor a ray finds, which reports the face itself where the capsule only sees the radial normal of an edge.
        struct FFloorHit
        {
            const FMoverPlanes* Query = nullptr;
            b3ShapeId           Shape{};
            b3Pos               Point{};
            b3Vec3              Normal{ 0.0f, 1.0f, 0.0f };
            bool                bHit = false;
        };

        float ClosestFloorHit(b3ShapeId ShapeId, b3Pos Point, b3Vec3 Normal, float Fraction, uint64_t, int, int, void* Context)
        {
            FFloorHit& Hit = *static_cast<FFloorHit*>(Context);
            if (!MoverAcceptsShape(*Hit.Query, ShapeId))
            {
                return -1.0f;
            }
            Hit.Shape  = ShapeId;
            Hit.Point  = Point;
            Hit.Normal = Normal;
            Hit.bHit   = true;
            return Fraction;
        }

        // A face too steep to stand on clips the speed toward it away, after which a cast no longer reports it as a block.
        bool IsHeldBack(const FMoverPlanes& Gathered, const b3Vec3& Direction, float CosMaxSlope)
        {
            for (int32 i = 0; i < Gathered.WorldCount; ++i)
            {
                const b3Vec3 Normal = Gathered.Planes[i].plane.normal;
                if (Normal.y < CosMaxSlope && b3Dot(Normal, Direction) < 0.0f)
                {
                    return true;
                }
            }
            return false;
        }

        int32 FindWalkablePlane(const FMoverPlanes& Gathered, float CosMaxSlope)
        {
            int32 Best = Constants::kIndexNone;
            float BestUp = CosMaxSlope;
            for (int32 i = 0; i < Gathered.WorldCount; ++i)
            {
                const float Up = Gathered.Planes[i].plane.normal.y;
                if (Up >= BestUp)
                {
                    BestUp = Up;
                    Best = i;
                }
            }
            return Best;
        }

        // Entity 0 on body handle 0 packs to a null pointer, so a null test would lose the first entity's ground.
        FVector3 MeasureGroundVelocity(const FPhysicsCharacterHandle& Character, b3Pos Point)
        {
            const bool bMoves = !Character.bGroundHeld && B3_IS_NON_NULL(Character.MovingGround) && b3Body_IsValid(Character.MovingGround);
            return bMoves ? Box3DUtils::FromB3Vec3(b3Body_GetWorldPointVelocity(Character.MovingGround, Point)) : FVector3(0.0f);
        }

        b3Vec3 FeetBelow(const FPhysicsCharacterHandle& Character)
        {
            const b3Capsule Mover = Character.MakeMoverCapsule();
            return b3Vec3{ 0.0f, Math::Min(Mover.center1.y, Mover.center2.y) - Mover.radius, 0.0f };
        }

        void KeepGroundSpot(FPhysicsCharacterHandle& Character)
        {
            if (B3_IS_NON_NULL(Character.MovingGround) && b3Body_IsValid(Character.MovingGround))
            {
                const b3Pos Feet = b3Add(Box3DUtils::ToB3Vec3(Character.Position), FeetBelow(Character));
                Character.GroundSpot = Box3DUtils::FromB3Vec3(b3Body_GetLocalPoint(Character.MovingGround, Feet));
            }
        }

        // The ground has moved by the time a character steps, so this is the speed that puts its feet back on their spot.
        FVector3 RideGround(const FPhysicsCharacterHandle& Character, float FixedDt)
        {
            constexpr float kFarthestRide = 2.0f;
            if (B3_IS_NULL(Character.MovingGround) || !b3Body_IsValid(Character.MovingGround))
            {
                return FVector3(0.0f);
            }
            const b3Pos Spot   = b3Body_GetWorldPoint(Character.MovingGround, Box3DUtils::ToB3Vec3(Character.GroundSpot));
            const b3Vec3 Moved = b3Sub(b3SubPos(Spot, Box3DUtils::ToB3Vec3(Character.Position)), FeetBelow(Character));
            return b3LengthSquared(Moved) < kFarthestRide * kFarthestRide ? Box3DUtils::FromB3Vec3(Moved) / FixedDt : FVector3(0.0f);
        }

        void StandOn(FPhysicsCharacterHandle& Character, b3ShapeId Shape, b3Pos Point, b3Vec3 Normal)
        {
            const b3BodyId GroundBody = b3Shape_GetBody(Shape);
            const bool bCanMove = b3Body_IsValid(GroundBody) && b3Body_GetType(GroundBody) != b3_staticBody;
            Character.GroundNormal   = Box3DUtils::FromB3Vec3(Normal);
            Character.GroundEntity   = EntityOfBody(GroundBody);

            // The ground ridden through this step keeps the speed it was ridden at, which is part of the character's own.
            if (!bCanMove || !B3_ID_EQUALS(GroundBody, Character.MovingGround))
            {
                Character.MovingGround   = bCanMove ? GroundBody : b3_nullBodyId;
                Character.GroundVelocity = MeasureGroundVelocity(Character, Point);
            }
        }

        void LeaveGround(FPhysicsCharacterHandle& Character)
        {
            Character.GroundNormal   = FVector3(0.0f, 1.0f, 0.0f);
            Character.GroundEntity   = ECS::NullEntity;
            Character.MovingGround   = b3_nullBodyId;
            Character.GroundVelocity = FVector3(0.0f);
        }

        // How deep the capsule sits in the remembered ground, below zero while it is clear of it.
        float DepthInOpenGround(const FPhysicsCharacterHandle& Character, const b3Capsule& Mover, b3Pos At)
        {
            const b3Vec3 Foot = b3Add(At, Mover.center1.y < Mover.center2.y ? Mover.center1 : Mover.center2);
            return Mover.radius - b3Dot(b3Sub(Foot, Box3DUtils::ToB3Vec3(Character.OpenGroundPoint)), Box3DUtils::ToB3Vec3(Character.OpenGroundNormal));
        }

        bool IsOverOpenGround(const FPhysicsCharacterHandle& Character, b3Pos At)
        {
            const float DX = At.x - Character.OpenGroundCenter.x;
            const float DZ = At.z - Character.OpenGroundCenter.z;
            return Character.bOpenGround && DX * DX + DZ * DZ <= Character.GroundReuseDistance * Character.GroundReuseDistance;
        }

        bool IsStandingOnOpenGround(const FPhysicsCharacterHandle& Character, b3Pos At)
        {
            return IsOverOpenGround(Character, At) && Math::Abs(DepthInOpenGround(Character, Character.MakeMoverCapsule(), At)) <= kOpenGroundSlack;
        }

        // Anything moving nearby or a stale look sends the character back to asking the world.
        bool MayReuseGround(const FPhysicsCharacterHandle& Character, uint64 Step)
        {
            return Character.bOpenGround && Step - Character.OpenGroundStep <= kOpenGroundSteps
                && (Character.NearBodyStep == 0 || Step - Character.NearBodyStep > kNearBodyHoldSteps) && b3Shape_IsValid(Character.OpenGroundShape);
        }

        bool IsStaticShape(b3ShapeId Shape)
        {
            return b3Body_GetType(b3Shape_GetBody(Shape)) == b3_staticBody;
        }

        void RememberGround(FPhysicsCharacterHandle& Character, b3Pos At, b3ShapeId Shape, b3Pos Point, b3Vec3 Normal, uint64 Step)
        {
            Character.bOpenGround      = true;
            Character.OpenGroundCenter = Box3DUtils::FromB3Vec3(At);
            Character.OpenGroundPoint  = Box3DUtils::FromB3Vec3(Point);
            Character.OpenGroundNormal = Box3DUtils::FromB3Vec3(Normal);
            Character.OpenGroundShape  = Shape;
            Character.OpenGroundStep   = Step;
        }

        struct FOpenGroundLook
        {
            const FMoverPlanes* Query = nullptr;
            b3Vec3              Point{};
            b3Vec3              Normal{};
            bool                bOpen = true;
        };

        // Judged by where a surface touches rather than how it faces, since the edge of a flat triangle reports a tilted normal.
        bool OnlyEvenGround(b3ShapeId ShapeId, const b3PlaneResult* Results, int32 PlaneCount, void* Context)
        {
            FOpenGroundLook& Look = *static_cast<FOpenGroundLook*>(Context);
            if (!MoverAcceptsShape(*Look.Query, ShapeId))
            {
                return true;
            }
            Look.bOpen = PlaneCount < kMaxMoverPlanes && IsStaticShape(ShapeId);
            for (int32 i = 0; i < PlaneCount && Look.bOpen; ++i)
            {
                Look.bOpen = Math::Abs(b3Dot(b3Sub(Results[i].point, Look.Point), Look.Normal)) <= kEvenGroundTolerance;
            }
            return Look.bOpen;
        }

        // Remembers the ground at Point when nothing but it lies within reach of the character's next few steps.
        void LookForOpenGround(FPhysicsCharacterHandle& Character, const FMoverPlanes& Query, b3Pos At, b3ShapeId Shape, b3Pos Point, b3Vec3 Normal, uint64 Step)
        {
            FOpenGroundLook Look{ &Query, b3SubPos(Point, At), Normal, IsStaticShape(Shape) };
            if (Look.bOpen)
            {
                b3Capsule Wide = Character.MakeMoverCapsule();
                Wide.radius += Character.GroundReuseDistance;
                b3World_CollideMover(Character.WorldId, At, &Wide, Character.WorldFilter, &OnlyEvenGround, &Look);
            }
            if (Look.bOpen)
            {
                RememberGround(Character, At, Shape, Point, Normal, Step);
                return;
            }
            Character.bOpenGround    = false;
            Character.OpenGroundStep = Step + kOpenGroundRetrySteps;
        }

        // For a character something else places, the ground is found the way the step's drop probe finds it.
        bool ProbeGround(FPhysicsCharacterHandle& Character, ECS::FEntity Entity, float Reach, const b3QueryFilter& Filter, uint64 Step)
        {
            FMoverPlanes Gathered;
            InitMoverQuery(Gathered, Character, Entity);

            const b3Capsule Mover = Character.MakeMoverCapsule();
            const b3Pos Position = Box3DUtils::ToB3Vec3(Character.Position);
            const b3Vec3 Drop{ 0.0f, -Reach, 0.0f };
            const float DropFraction = b3World_CastMover(Character.WorldId, Position, &Mover, Drop, Filter, &MoverCastFilter, &Gathered);

            Gathered.Origin = b3Add(Position, b3MulSV(DropFraction, Drop));
            b3World_CollideMover(Character.WorldId, Gathered.Origin, &Mover, Filter, &GatherPlanes, &Gathered);
            Gathered.WorldCount = Gathered.Count;

            const int32 Plane = FindWalkablePlane(Gathered, Character.CosMaxSlope);
            if (Plane == Constants::kIndexNone)
            {
                return false;
            }
            StandOn(Character, Gathered.Shapes[Plane], Gathered.Points[Plane], Gathered.Planes[Plane].plane.normal);
            // Walls do not matter to a character something else places, only that the ground stays put.
            if (Character.GroundReuseDistance > 0.0f && IsStaticShape(Gathered.Shapes[Plane]))
            {
                RememberGround(Character, Position, Gathered.Shapes[Plane], Gathered.Points[Plane], Gathered.Planes[Plane].plane.normal, Step);
            }
            return true;
        }

        // Places the proxy on the character by the next world step, written per body so it runs inside the fan-out.
        // False means the proxy sleeps away from its character, and waking it is left to a serial caller passing bWake.
        bool DriveProxy(FPhysicsCharacterHandle& Character, float FixedDt, bool bWake)
        {
            if (!Character.bProxyEnabled || !Box3DUtils::IsSafePose(Character.Position, Character.Rotation))
            {
                return true;
            }
            const b3WorldTransform Target{ Box3DUtils::ToB3Vec3(Character.Position), Box3DUtils::ToB3Quat(Character.Rotation) };
            if (!bWake && !b3Body_IsAwake(Character.ProxyBody))
            {
                return b3LengthSquared(b3SubPos(Target.p, b3Body_GetPosition(Character.ProxyBody))) < kMoveTolerance * kMoveTolerance;
            }
            b3Body_SetTargetTransform(Character.ProxyBody, Target, FixedDt, bWake);
            Character.bProxyInMotion = true;
            return true;
        }

        // Enabled where the character stands now, since the proxy did not follow while it was off.
        void SetProxyEnabled(FPhysicsCharacterHandle& Character, bool bEnabled)
        {
            if (!b3Body_IsValid(Character.ProxyBody))
            {
                return;
            }
            bEnabled = bEnabled && !Character.bEntityDisabled;
            if (bEnabled)
            {
                if (Box3DUtils::IsSafePose(Character.Position, Character.Rotation))
                {
                    b3Body_SetTransform(Character.ProxyBody, Box3DUtils::ToB3Vec3(Character.Position), Box3DUtils::ToB3Quat(Character.Rotation));
                }
                b3Body_Enable(Character.ProxyBody);
            }
            else
            {
                b3Body_Disable(Character.ProxyBody);
            }
            Character.bProxyEnabled = bEnabled;
            Character.bProxyInMotion = false;
        }

        // A remote player keeps everything near it exact on the host, where no camera stands in for it.
        bool IsRelevanceSource(const FPhysicsCharacterHandle& Character)
        {
            return Character.bLODRelevanceSource || Character.NetDrive == (uint8)ECharacterNetDrive::Commands;
        }

        // Teleports and seating place the proxy at once, so a velocity left from a target transform must not carry it on.
        void PlaceProxy(FPhysicsCharacterHandle& Character)
        {
            if (!Box3DUtils::IsSafePose(Character.Position, Character.Rotation))
            {
                return;
            }
            b3Body_SetTransform(Character.ProxyBody, Box3DUtils::ToB3Vec3(Character.Position), Box3DUtils::ToB3Quat(Character.Rotation));
            if (Character.bProxyInMotion)
            {
                b3Body_SetLinearVelocity(Character.ProxyBody, b3Vec3_zero);
                b3Body_SetAngularVelocity(Character.ProxyBody, b3Vec3_zero);
                Character.bProxyInMotion = false;
            }
        }

        // Bends the step's velocity so it ends no further from the anchor than the rope reaches.
        void HoldByTether(SCharacterMovementComponent& Movement, const FVector3& Middle, float FixedDt)
        {
            if (Movement.TetherLength <= 0.0f)
            {
                return;
            }
            const uint32 Buttons = Movement.PendingButtons;
            if ((Buttons & Movement.TetherReleaseButtons) != 0)
            {
                Movement.TetherLength = 0.0f;
                return;
            }
            const FVector3 Offset = Middle - Movement.TetherAnchor;
            const float Distance = Math::Length(Offset);
            const float Reel = Movement.TetherReelSpeed * FixedDt;
            if ((Buttons & Movement.TetherInButtons) != 0)
            {
                Movement.TetherLength = Math::Max(Math::Min(Movement.TetherLength, Distance) - Reel, Movement.TetherShortest);
            }
            else if ((Buttons & Movement.TetherOutButtons) != 0)
            {
                Movement.TetherLength = Math::Min(Movement.TetherLength + Reel, Movement.TetherLongest);
            }

            if (Distance <= Math::kSmallNumber)
            {
                return;
            }
            const FVector3 Outward = Offset / Distance;
            const float Leaving = Math::Dot(Movement.Velocity, Outward);
            const float Allowed = Math::Max((Movement.TetherLength - Distance) / FixedDt, -Math::Max(kTetherTakesUp, Movement.TetherReelSpeed));
            Movement.Velocity += Outward * Math::Min(Allowed - Leaving, 0.0f);
        }

        // Looks for a ledge the way a jump is headed, with room to crawl over it and somewhere to come down beyond.
        bool FindVault(b3WorldId WorldId, const FPhysicsCharacterHandle& Character, SCharacterMovementComponent& Movement, FMoverPlanes& Query, const b3QueryFilter& Filter, FVector3 Along)
        {
            constexpr float kScan = 0.1f;
            constexpr float kGapDeep = 0.3f;
            constexpr float kPastEdge = 0.08f;
            constexpr float kBodyRadius = 0.2f;
            constexpr float kBodyTall = 0.75f;
            constexpr float kClear = 0.05f;
            constexpr float kFacing = 0.5f;
            constexpr float kSideways[] = { 0.0f, 0.2f, -0.2f, 0.4f, -0.4f };

            const b3Capsule Body = Character.MakeBodyCapsule();
            const float Foot = Math::Min(Body.center1.y, Body.center2.y) - Body.radius;
            const float Tall = Math::Max(Body.center1.y, Body.center2.y) + Body.radius - Foot;
            const FVector3 Feet = Character.Position + FVector3(Body.center1.x, Foot, Body.center1.z);
            const FVector3 Up(0.0f, 1.0f, 0.0f);

            FVector3 Normal(0.0f);
            const auto Clear = [&](const FVector3& From, const FVector3& Way)
            {
                FFloorHit Hit;
                Hit.Query = &Query;
                b3World_CastRay(WorldId, Box3DUtils::ToB3Vec3(From), Box3DUtils::ToB3Vec3(Way), Filter, &ClosestFloorHit, &Hit);
                Normal = Hit.bHit ? Box3DUtils::FromB3Vec3(Hit.Normal) : FVector3(0.0f);
                return Hit.bHit ? Math::Distance(Box3DUtils::FromB3Vec3(Hit.Point), From) : Math::Length(Way);
            };

            const float Reach = Character.Radius + Movement.VaultReach;
            FVector3 Wall(0.0f);
            for (float Height = Character.StepHeight + kClear; Height < Movement.VaultHeight && Wall == FVector3(0.0f); Height += kScan * 2.0f)
            {
                const bool bBlocked = Clear(Feet + Up * Height, Along * Reach) < Reach - kClear;
                const FVector3 Flat(Normal.x, 0.0f, Normal.z);
                Wall = bBlocked && Math::Dot(Flat, Along) < -kFacing ? -Math::Normalize(Flat) : FVector3(0.0f);
            }
            if (Wall == FVector3(0.0f))
            {
                return false;
            }
            Along = Wall;

            float Face = Reach;
            float Gap = 0.0f;
            const float Look = Reach + kGapDeep;
            for (float Height = Character.StepHeight + kClear; Height <= Movement.VaultHeight + kScan && Gap <= 0.0f; Height += kScan)
            {
                const float Open = Clear(Feet + Up * Height, Along * Look);
                Gap = Face < Reach && Open > Face + kGapDeep - kClear ? Height : 0.0f;
                Face = Math::Min(Face, Open);
            }
            if (Gap <= 0.0f)
            {
                return false;
            }
            const float Top = Gap - Clear(Feet + Along * (Face + kPastEdge) + Up * Gap, Up * (-kScan * 1.5f)) + kClear * 0.4f;
            if (Top > Movement.VaultHeight)
            {
                return false;
            }

            const b3Capsule Crawler{ b3Vec3{ 0.0f, Top + kClear + kBodyRadius, 0.0f }, b3Vec3{ 0.0f, Top + kClear + kBodyTall - kBodyRadius, 0.0f }, kBodyRadius };
            const auto Passes = [&](const FVector3& Way)
            {
                return b3World_CastMover(WorldId, Box3DUtils::ToB3Vec3(Feet), &Crawler, Box3DUtils::ToB3Vec3(Way), Filter, &MoverCastFilter, &Query) >= 1.0f;
            };
            const FVector3 Side(-Along.z, 0.0f, Along.x);
            const FVector3 Behind = Feet + Along * (Face + Movement.VaultThickness + kClear) + Up * (Top - kClear * 2.0f);
            const float Back = Clear(Behind, Along * -Movement.VaultThickness);
            const bool bThin = Back < Movement.VaultThickness - kClear;
            for (const float Aside : kSideways)
            {
                const float Over = bThin ? Face + Movement.VaultThickness + kClear - Back + Character.Radius + kClear : Face + Character.Radius + kClear;
                const FVector3 Way = Along * Over + Side * Aside;
                if (!Passes(Way))
                {
                    continue;
                }
                const FVector3 Landing = Feet + Way;
                const float Deep = Top + Movement.VaultDrop;
                const float Fall = Clear(Landing + Up * (Top + kClear), Up * -Deep);
                const float Head = kBodyTall * 0.5f + Clear(Landing + Up * (Top + kBodyTall * 0.5f), Up * Tall);
                const float Down = Math::Min(Top, Top + Head - Tall - kClear);
                if (Fall >= Deep - kClear || Down < Top + kClear - Fall || (!bThin && (Fall > kScan * 2.0f || Down < Top)))
                {
                    continue;
                }
                Movement.VaultTop = Character.Position.y + Top;
                Movement.VaultTo = Character.Position + Way + Up * Down;
                Movement.bVaulting = true;
                return true;
            }
            return false;
        }

        // Up to the ledge, across it and down behind it, along a way that was found clear when it set off.
        void StepVault(FPhysicsCharacterHandle& Character, SCharacterMovementComponent& Movement, float FixedDt)
        {
            constexpr float kArrived = 0.001f;
            // The body starts across this far below the ledge, so it rounds the edge instead of turning a corner.
            constexpr float kRounds = 0.12f;
            const FVector3 Before = Character.Position;
            const float Stride = Movement.VaultSpeed * FixedDt;
            const FVector3 Flat(Movement.VaultTo.x - Before.x, 0.0f, Movement.VaultTo.z - Before.z);
            const float Across = Math::Length(Flat);
            if (Across > kArrived)
            {
                Character.Position.y = Math::Min(Before.y + Stride, Math::Max(Movement.VaultTop, Before.y));
                if (Movement.VaultTop - Character.Position.y < kRounds)
                {
                    Character.Position += Flat * (Math::Min(Stride, Across) / Across);
                }
            }
            else
            {
                Character.Position.y = Math::Max(Before.y - Stride * 2.0f, Movement.VaultTo.y);
                Movement.bVaulting = Character.Position.y > Movement.VaultTo.y + kArrived;
            }
            Movement.Velocity = (Character.Position - Before) / FixedDt;
            Character.Velocity = Movement.Velocity;
        }

        // A resting character runs none of the world queries below, so everything that could move it wakes it here.
        void TakeMoveInput(SCharacterMovementComponent& Movement, const FCharacterMoveInput& Input)
        {
            Movement.PendingMoveDirection = Input.Direction;
            Movement.PendingMoveThrottle  = Input.Throttle;
            Movement.bHasPendingMoveInput = Input.bHasMove;
            Movement.PendingLookYaw       = Input.LookYaw;
            Movement.PendingButtons       = Input.Buttons;
            Movement.bPendingJump         = Movement.bPendingJump || Input.bJump;
            Movement.bWantsToCrouch       = Input.bCrouch;
        }

        void FadeSlide(FPhysicsCharacterHandle& Character, float FixedDt)
        {
            constexpr float kFadePerSecond = 12.0f;
            constexpr float kUnseen        = 0.001f;
            Character.LastSlide = Character.Slide;
            Character.Slide    *= Math::Max(1.0f - kFadePerSecond * FixedDt, 0.0f);
            if (Math::LengthSquared(Character.Slide) < kUnseen * kUnseen) { Character.Slide = FVector3(0.0f); }
        }

        bool ShouldWakeResting(const FPhysicsCharacterHandle& Character, const SCharacterMovementComponent& Movement)
        {
            if (Movement.bHasPendingMoveInput || Movement.bPendingJump || Movement.bPendingLaunch || Movement.bPendingTeleport || Movement.TetherLength > 0.0f)
            {
                return true;
            }

            if (Movement.bUseControllerRotation && Math::Abs(Movement.PendingLookYaw - Character.RestLookYaw) > Math::kSmallNumber)
            {
                return true;
            }

            // A script can write Velocity onto the component directly instead of staging a launch.
            if (Math::LengthSquared(Movement.Velocity) > kRestSpeedSq)
            {
                return true;
            }

            return !b3Body_IsValid(Character.RestGroundBody);
        }

    }


    void FBox3DPhysicsScene::OnCharacterComponentConstructed(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        FBodyRecord& Record = CharacterBodies.FindOrAdd(Entity);
        Record.Revision = NextBindingRevision++;
        PendingCharacters.Add(Entity);
    }

    void FBox3DPhysicsScene::CreateCharacter(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {

        SCharacterPhysicsComponent* Component = Registry.TryGet<SCharacterPhysicsComponent>(Entity);
        if (Component == nullptr || Component->Character)
        {
            return;
        }

        if (!Registry.HasAll<STransformComponent>(Entity))
        {
            return;
        }

        // In world space like a body, since the write-back converts the proxy's pose into the parent's space.
        const FTransform Pose = ECS::Utils::ComputeWorldTransform(Registry, Entity);
        TSharedPtr<FPhysicsCharacterHandle> Handle = MakeShared<FPhysicsCharacterHandle>();
        Handle->WorldId = WorldId;
        Handle->Position = Pose.GetLocation();
        Handle->Rotation = Pose.GetRotation();
        ApplyCharacterSettings(*Handle, *Component, Registry.TryGet<SCharacterMovementComponent>(Entity));
        bCharactersReuseGround |= Component->GroundReuseDistance > 0.0f;

        Handle->SpawnPosition = Handle->Position;

        // A kinematic proxy so other bodies, queries and contact events still see the character as a body.
        b3BodyDef BodyDef = b3DefaultBodyDef();
        BodyDef.type = b3_kinematicBody;
        BodyDef.position = Box3DUtils::ToB3Vec3(Handle->Position);
        BodyDef.rotation = Box3DUtils::ToB3Quat(Handle->Rotation);
        // Asleep once it stops, so a standing crowd leaves the solver until the drive wakes it.
        BodyDef.enableSleep = true;
        BodyDef.sleepThreshold = kProxySleepThreshold;

        // Created off under character LOD, since the first step enables only the few that are near something.
        Handle->bProxyEnabled = World->GetDefaultWorldSettings().CharacterLODDistance <= 0.0f;
        BodyDef.isEnabled = Handle->bProxyEnabled;

        Handle->ProxyBody = b3CreateBody(WorldId, &BodyDef);
        if (!b3Body_IsValid(Handle->ProxyBody))
        {
            return;
        }

        Handle->ProxyBodyHandle = RegisterBody(Handle->ProxyBody);
        b3Body_SetUserData(Handle->ProxyBody, PackBodyUserData(Entity, Handle->ProxyBodyHandle));

        const b3Capsule LocalCapsule = Handle->MakeBodyCapsule();

        b3ShapeDef ShapeDef = b3DefaultShapeDef();
        ShapeDef.filter = Box3DUtils::MakeShapeFilter(Component->CollisionProfile, 0, true);
        ShapeDef.userData = Box3DUtils::PackProfileUserData(Component->CollisionProfile, true);
        ShapeDef.enableCustomFiltering = Box3DUtils::UsesPermissiveCollisionFilter();
        ShapeDef.enableContactEvents = true;
        ShapeDef.enableSensorEvents = true;
        Handle->ProxyShape = b3CreateCapsuleShape(Handle->ProxyBody, &ShapeDef, &LocalCapsule);

        FBodyRecord& Record = CharacterBodies.FindOrAdd(Entity);
        Record.Handle = Handle->ProxyBodyHandle;
        Record.Status = EPhysicsBodyStatus::Ready;
        Component->Character = Move(Handle);
        Component->LastBodyPosition = Component->Character->Position;
        Component->LastBodyRotation = Component->Character->Rotation;
        if (Registry.IsDisabled(Entity))
        {
            ApplyCharacterEnabled(*Component->Character, false);
        }
    }

    void FBox3DPhysicsScene::ApplyCharacterEnabled(FPhysicsCharacterHandle& Character, bool bEnabled)
    {
        Character.bEntityDisabled = !bEnabled;
        SetProxyEnabled(Character, bEnabled);
    }

    void FBox3DPhysicsScene::OnCharacterComponentUpdated(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        PendingCharacterUpdates.Add(Entity);
    }

    void FBox3DPhysicsScene::ApplyPendingCharacterUpdates(ECS::FRegistry& Registry)
    {
        for (ECS::FEntity Entity : PendingCharacterUpdates)
        {
            SCharacterPhysicsComponent* Physics = Registry.IsValid(Entity) ? Registry.TryGet<SCharacterPhysicsComponent>(Entity) : nullptr;
            if (Physics != nullptr && Physics->Character)
            {
                ApplyCharacterSettings(*Physics->Character, *Physics, Registry.TryGet<SCharacterMovementComponent>(Entity));
                bCharactersReuseGround |= Physics->GroundReuseDistance > 0.0f;
                Physics->Character->bResting = false;
            }
        }
        PendingCharacterUpdates.Reset();
    }

    void FBox3DPhysicsScene::UpdateCrouch(ECS::FEntity Entity, SCharacterPhysicsComponent& Physics, SCharacterMovementComponent& Movement, bool bReplay)
    {
        const bool bWantsCrouched = Movement.bWantsToCrouch && Movement.bCanCrouch;
        if (bWantsCrouched == Movement.bIsCrouched)
        {
            return;
        }

        // A mirrored character stands when the host did, which already found the room.
        FPhysicsCharacterHandle& Character = *Physics.Character;
        const bool bMirrored = Character.NetDrive == (uint8)ECharacterNetDrive::FollowTransform;
        if (!bWantsCrouched && !bMirrored && !HasRoomToStand(Character, Physics.HalfHeight, Entity))
        {
            return;
        }

        Movement.bIsCrouched = bWantsCrouched;
        ApplyCharacterShape(Character, Physics, &Movement);
        Character.bResting = false;

        if (!bReplay)
        {
            SCharacterCrouchEvent& Event = CrouchEvents.EmplaceGetRef();
            Event.Entity    = Entity;
            Event.bCrouched = bWantsCrouched;
        }
    }

    void FBox3DPhysicsScene::OnCharacterComponentDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        if (const FBodyRecord* Record = CharacterBodies.Find(Entity))
        {
            if (Record->Handle != InvalidBodyHandle)
            {
                PendingBodyDestructions.Add(Record->Handle);
            }
            CharacterBodies.Remove(Entity);
        }
        if (SCharacterPhysicsComponent* Component = Registry.TryGet<SCharacterPhysicsComponent>(Entity))
        {
            if (Component->Character) { Component->Character->ProxyBody = b3_nullBodyId; }
            Component->Character.reset();
        }
    }

    void FBox3DPhysicsScene::LatchCharacterInput(bool bStepFollows)
    {
        LUMINA_PROFILE_SCOPE();

        ECS::FRegistry& Registry = World->GetEntityRegistry();

        auto Controllers = Registry.GetStorage<SCharacterControllerComponent>();
        auto Movements   = Registry.GetStorage<SCharacterMovementComponent>();
        const ECS::FEntity* ControllerEntities = Controllers.GetDenseData();
        const uint32 NumControllers = (uint32)Controllers.GetDenseSize();

        // Each entity's latch touches only its own two components, so a crowd fans out over the dense controller pool.
        const auto Latch = [&](uint32 DenseIndex)
        {
            const ECS::FEntity Entity = ControllerEntities[DenseIndex];
            SCharacterMovementComponent* FoundMovement = Entity.IsTombstone() ? nullptr : Movements.TryGet(Entity);
            if (FoundMovement == nullptr)
            {
                return;
            }
            SCharacterControllerComponent& Controller = Controllers.GetAtDense(DenseIndex);
            SCharacterMovementComponent& Movement = *FoundMovement;

            const bool bMoves = Math::LengthSquared(Controller.MoveInput) > Math::kSmallNumber || Math::LengthSquared(Controller.WorldMoveInput) > Math::kSmallNumber;
            const bool bHeld = Movement.bHoldsMoveInput;
            Movement.bHoldsMoveInput = !bStepFollows && (bMoves || bHeld);
            if (bMoves)
            {
                const FVector3 Forward = RenderUtils::GetForwardVector(Controller.LookInput.x, 0.0f);
                const FVector3 Right = RenderUtils::GetRightVector(Controller.LookInput.x);
                const FVector3 Up = Math::Cross(Right, Forward);

                FVector3 Direction = Right * Controller.MoveInput.x + Up * Controller.MoveInput.y + Forward * Controller.MoveInput.z
                                   + Controller.WorldMoveInput;
                const float Magnitude = Math::Length(Direction);
                if (Magnitude > Math::kSmallNumber)
                {
                    Movement.PendingMoveDirection = Direction / Magnitude;
                    Movement.PendingMoveThrottle = Math::Min(Magnitude, 1.0f);
                    Movement.bHasPendingMoveInput = true;
                }
                else
                {
                    Movement.PendingMoveDirection = FVector3(0.0f);
                    Movement.bHasPendingMoveInput = false;
                }
            }
            else if (!bHeld)
            {
                Movement.PendingMoveDirection = FVector3(0.0f);
                Movement.bHasPendingMoveInput = false;
            }
            Controller.MoveInput = {};
            Controller.WorldMoveInput = {};
            if (!bStepFollows)
            {
                return;
            }

            Movement.PendingLookYaw = Controller.LookInput.x;
            Movement.PendingButtons = Controller.Buttons;

            if (Controller.bJumpPressed)
            {
                Movement.bPendingJump = true;
                Controller.bJumpPressed = false;
            }

            Movement.bWantsToCrouch = Controller.bWantsToCrouch;

            if (Controller.bLaunchRequested)
            {
                Controller.bLaunchRequested = false;
                Movement.PendingLaunchVelocity = Controller.PendingLaunchVelocity;
                Movement.bLaunchOverrideHorizontal = Controller.bLaunchOverrideHorizontal;
                Movement.bLaunchOverrideVertical = Controller.bLaunchOverrideVertical;
                Movement.bPendingLaunch = true;
            }

            if (Controller.bTeleportRequested)
            {
                Controller.bTeleportRequested = false;
                Movement.PendingTeleportLocation = Controller.PendingTeleportLocation;
                Movement.bPendingTeleport = true;
            }
        };

        if (NumControllers > kCharacterLatchParallelThreshold)
        {
            Jobs::ParallelFor(NumControllers, Latch);
        }
        else
        {
            for (uint32 DenseIndex = 0; DenseIndex < NumControllers; ++DenseIndex)
            {
                Latch(DenseIndex);
            }
        }
    }

    void FBox3DPhysicsScene::UpdateCharacters(float FixedDt)
    {
        LUMINA_PROFILE_SCOPE();

        ECS::FRegistry& Registry = World->GetEntityRegistry();

        ++CharacterStepCounter;
        int64 RestingCount = 0;

        PlatformTime::FStopwatch Phase;

        const SDefaultWorldSettings& Settings = World->GetDefaultWorldSettings();
        CharacterLODRangeSq = Settings.CharacterLODDistance > 0.0f ? Settings.CharacterLODDistance * Settings.CharacterLODDistance : 0.0f;
        CharacterLODInterval = Math::Clamp(Settings.CharacterLODStepInterval, 1u, 8u);
        CharacterRelevancePoints.Reset();
        if (CharacterLODRangeSq > 0.0f)
        {
            if (const FResolvedSceneView* View = World->GetResolvedView())
            {
                CharacterRelevancePoints.Add(View->ViewVolume.GetViewPosition());
            }
            CharacterRelevancePoints.Append(CharacterRelevanceSources);
        }

        auto PhysicsStorage = Registry.GetStorage<SCharacterPhysicsComponent>();
        auto MovementStorage = Registry.GetStorage<SCharacterMovementComponent>();
        const ECS::FEntity* Entities = PhysicsStorage.GetDenseData();
        const uint32 Num = (uint32)PhysicsStorage.GetDenseSize();
        CharacterPrepStates.SetNum(Num);
        CharacterPrepMovements.SetNum(Num);

        const auto Classify = [&](uint32 Dense)
        {
            const ECS::FEntity Entity = Entities[Dense];
            SCharacterMovementComponent* Movement = Entity.IsTombstone() ? nullptr : MovementStorage.TryGetUntracked(Entity);
            SCharacterPhysicsComponent* Physics = Movement != nullptr ? &PhysicsStorage.GetAtDense(Dense) : nullptr;
            CharacterPrepMovements[Dense] = Movement;
            CharacterPrepStates[Dense] = Physics != nullptr && Physics->Character && !Physics->Character->bEntityDisabled
                ? PrepareCharacter(Registry, Entity, *Physics, *Movement, FixedDt, false)
                : ECharacterPrep::Skip;
        };
        if (Num > kCharacterLatchParallelThreshold)
        {
            Jobs::ParallelFor(Num, Classify);
        }
        else
        {
            for (uint32 Dense = 0; Dense < Num; ++Dense)
            {
                Classify(Dense);
            }
        }

        const uint32 ThreadSlots = Math::Max(Jobs::GetNumThreadSlots(), 1u);
        if (static_cast<uint32>(CharacterPushScratch.Num()) < ThreadSlots)
        {
            CharacterPushScratch.SetNum(ThreadSlots);
        }
        for (FCharacterPushBucket& Bucket : CharacterPushScratch)
        {
            Bucket.Clear();
        }

        // Teleports, seating, crouching and proxy placement write Box3D, so the few characters that need one finish here.
        CharacterFollowers.Reset();
        for (uint32 Dense = 0; Dense < Num; ++Dense)
        {
            if (CharacterPrepStates[Dense] == ECharacterPrep::Serial)
            {
                CharacterPrepStates[Dense] = PrepareCharacter(Registry, Entities[Dense], PhysicsStorage.GetAtDense(Dense),
                    *CharacterPrepMovements[Dense], FixedDt, true);
            }
            if (CharacterPrepStates[Dense] == ECharacterPrep::Follow)
            {
                CharacterFollowers.Add(Dense);
                CharacterPrepStates[Dense] = ECharacterPrep::Hold;
            }
        }
        FollowTransforms(Registry, Entities);

        // Laid out in dense order, so the step and its contacts come out the same on every run.
        constexpr uint32 kPrepChunk = 2048;
        const uint32 ChunkCount = (Num + kPrepChunk - 1) / kPrepChunk;
        CharacterPrepChunks.SetNum(ChunkCount);
        const auto CountChunk = [&](uint32 Chunk)
        {
            FCharacterPrepChunk& Counts = CharacterPrepChunks[Chunk];
            Counts = FCharacterPrepChunk();
            const uint32 End = Math::Min(Num, (Chunk + 1) * kPrepChunk);
            for (uint32 Dense = Chunk * kPrepChunk; Dense < End; ++Dense)
            {
                const ECharacterPrep State = CharacterPrepStates[Dense];
                if (State == ECharacterPrep::Skip)
                {
                    continue;
                }
                const FPhysicsCharacterHandle& Character = *PhysicsStorage.GetAtDense(Dense).Character;
                ++Counts.Contacts;
                Counts.Works += State == ECharacterPrep::Step ? 1u : 0u;
                Counts.Resting += State == ECharacterPrep::Rest ? 1u : 0u;
                Counts.Sources += IsRelevanceSource(Character) ? 1u : 0u;
                Counts.MaxRadius = Math::Max(Counts.MaxRadius, Character.Radius);
            }
        };
        Jobs::ParallelFor(ChunkCount, CountChunk);

        uint32 TotalContacts = 0;
        uint32 TotalWorks = 0;
        CharacterContactMaxRadius = 0.0f;
        CharacterContactMaxReach = 0.0f;
        for (FCharacterPrepChunk& Counts : CharacterPrepChunks)
        {
            Counts.ContactStart = TotalContacts;
            Counts.WorkStart = TotalWorks;
            TotalContacts += Counts.Contacts;
            TotalWorks += Counts.Works;
            RestingCount += Counts.Resting;
            CharacterContactMaxRadius = Math::Max(CharacterContactMaxRadius, Counts.MaxRadius);
        }
        CharacterContacts.SetNum(TotalContacts);
        CharacterWorkScratch.SetNum(TotalWorks);

        // Sources are rare, so only the runs holding one are walked again, and next step judges distance from here.
        CharacterRelevanceSources.Reset();
        for (uint32 Chunk = 0; Chunk < ChunkCount; ++Chunk)
        {
            if (CharacterPrepChunks[Chunk].Sources == 0)
            {
                continue;
            }
            const uint32 End = Math::Min(Num, (Chunk + 1) * kPrepChunk);
            for (uint32 Dense = Chunk * kPrepChunk; Dense < End; ++Dense)
            {
                if (CharacterPrepStates[Dense] != ECharacterPrep::Skip && IsRelevanceSource(*PhysicsStorage.GetAtDense(Dense).Character))
                {
                    CharacterRelevanceSources.Add(PhysicsStorage.GetAtDense(Dense).Character->Position);
                }
            }
        }

        const auto FillChunk = [&](uint32 Chunk)
        {
            FCharacterPrepChunk& Counts = CharacterPrepChunks[Chunk];
            uint32 ContactIndex = Counts.ContactStart;
            uint32 WorkIndex = Counts.WorkStart;
            const uint32 End = Math::Min(Num, (Chunk + 1) * kPrepChunk);
            for (uint32 Dense = Chunk * kPrepChunk; Dense < End; ++Dense)
            {
                const ECharacterPrep State = CharacterPrepStates[Dense];
                if (State == ECharacterPrep::Skip)
                {
                    continue;
                }
                SCharacterPhysicsComponent& Physics = PhysicsStorage.GetAtDense(Dense);
                const FPhysicsCharacterHandle& Character = *Physics.Character;
                const ECS::FEntity Entity = Entities[Dense];

                FCharacterContactBody& Body = CharacterContacts[ContactIndex];
                Body = FCharacterContactBody();
                Body.Character = &*Physics.Character;
                Body.Profile = Character.Profile;
                Body.Entity = Entity;
                Body.Radius = Character.Radius;
                Body.InvMass = 1.0f / Math::Max(Character.Mass, kMinContactMass);
                Body.bMovable = State == ECharacterPrep::Step;
                Body.bCollides = Character.bCollideWithCharacters;

                if (State == ECharacterPrep::Step)
                {
                    // Velocity eases toward the commanded speed, so neither one is exceeded short of a launch.
                    const SCharacterMovementComponent& Movement = *CharacterPrepMovements[Dense];
                    const float Speed = Math::Max(Math::Length(FVector3(Character.Velocity.x, 0.0f, Character.Velocity.z)),
                        Math::Max(Movement.MoveSpeed, Movement.SprintSpeed)) + Math::Length(Character.GroundVelocity);
                    Body.Reach = Speed * FixedDt * (float)Character.LODInterval * kReachSlack;
                    Counts.MaxReach = Math::Max(Counts.MaxReach, Body.Reach);
                    CharacterWorkScratch[WorkIndex++] = FCharacterWork{ &Physics, CharacterPrepMovements[Dense], Entity, ContactIndex, false,
                        FixedDt * (float)Character.LODInterval };
                }
                ++ContactIndex;
            }
        };
        Jobs::ParallelFor(ChunkCount, FillChunk);
        for (const FCharacterPrepChunk& Counts : CharacterPrepChunks)
        {
            CharacterContactMaxReach = Math::Max(CharacterContactMaxReach, Counts.MaxReach);
        }

        if (!CrouchEvents.IsEmpty())
        {
            ECS::SendEvents(World->GetEvents(), TSpan<const SCharacterCrouchEvent>(CrouchEvents.GetData(), CrouchEvents.Num()));
            CrouchEvents.Reset();
        }

        const uint32 WorkCount = (uint32)CharacterWorkScratch.Num();
        LastUpdateTimings.CharacterPrepMs += Phase.ElapsedMilliseconds();
        Phase.Restart();

        BuildCharacterContacts();

        // Anything awake that could reach a character before the next step keeps that character exact, its proxy on first.
        if (!AwakeBodyReach.IsEmpty() && !CharacterContacts.IsEmpty())
        {
            for (const FVector4& Reach : AwakeBodyReach)
            {
                const float Range = Reach.w + kAwakeBodyMargin + CharacterContactMaxRadius;
                CharacterContactGrid.ForEachRowSpan(Reach.x, Reach.z, Range, [&](int32 Begin, int32 End)
                {
                    for (int32 Slot = Begin; Slot < End; ++Slot)
                    {
                        const float DX = CharacterContactGrid.SortedPosX[Slot] - Reach.x;
                        const float DZ = CharacterContactGrid.SortedPosZ[Slot] - Reach.z;
                        if (DX * DX + DZ * DZ > Range * Range)
                        {
                            continue;
                        }
                        FPhysicsCharacterHandle& Character = *CharacterContacts[CharacterContactGrid.SortedIndices[Slot]].Character;
                        Character.NearBodyStep = CharacterStepCounter;
                        if (!Character.bProxyEnabled)
                        {
                            SetProxyEnabled(Character, true);
                        }
                    }
                });
            }
        }
        LastUpdateTimings.CharacterContactMs += Phase.ElapsedMilliseconds();
        LastUpdateTimings.SteppedCharacters += WorkCount;
        LastUpdateTimings.RestingCharacters += (uint32)RestingCount;
        Phase.Restart();

        CharacterProxyWakes.SetNum(WorkCount);
        if (WorkCount > kCharacterParallelThreshold)
        {
            Jobs::ParallelFor(WorkCount, [&](uint32 Index, uint32 Thread)
            {
                StepCharacter(CharacterWorkScratch[Index], CharacterWorkScratch[Index].StepDt, Thread);
                CharacterProxyWakes[Index] = DriveProxy(*CharacterWorkScratch[Index].Physics->Character, FixedDt, false) ? 0 : 1;
            },
            kCharacterParallelGrain);

            for (uint32 Index = 0; Index < WorkCount; ++Index)
            {
                if (CharacterProxyWakes[Index] != 0)
                {
                    DriveProxy(*CharacterWorkScratch[Index].Physics->Character, FixedDt, true);
                }
            }
        }
        else
        {
            for (uint32 Index = 0; Index < WorkCount; ++Index)
            {
                StepCharacter(CharacterWorkScratch[Index], CharacterWorkScratch[Index].StepDt, 0);
                DriveProxy(*CharacterWorkScratch[Index].Physics->Character, FixedDt, true);
            }
        }

        LastUpdateTimings.CharacterStepMs += Phase.ElapsedMilliseconds();
        Phase.Restart();

        // Pushes go through Box3D's shared body arrays, so they land after the fan-out.

        for (const FCharacterPushBucket& Bucket : CharacterPushScratch)
        {
            for (const FPendingCharacterPush& Push : Bucket.Pushes)
            {
                if (b3Body_IsValid(Push.Body))
                {
                    b3Body_ApplyLinearImpulse(Push.Body, Push.Impulse, Push.Point, true);
                }
            }
            for (FPhysicsCharacterHandle* Woken : Bucket.Wakes)
            {
                Woken->bResting = false;
            }
            DeliverCharacterEvents(Bucket);
        }
        LastUpdateTimings.CharacterApplyMs += Phase.ElapsedMilliseconds();

        LUMINA_PROFILE_VALUE("Physics/RestingCharacters", RestingCount);
    }

    void FBox3DPhysicsScene::BuildCharacterContacts()
    {
        LUMINA_PROFILE_SCOPE();

        const uint32 ContactCount = (uint32)CharacterContacts.Num();
        CharacterContactX.SetNum(ContactCount);
        CharacterContactZ.SetNum(ContactCount);

        const auto Snapshot = [&](uint32 Index)
        {
            FCharacterContactBody& Body = CharacterContacts[Index];
            const FPhysicsCharacterHandle& Character = *Body.Character;
            const float CenterY = Character.Position.y + Character.TranslationOffset.y - Character.CrouchDrop;
            Body.Bottom = CenterY - Character.HalfHeight - Character.Radius;
            Body.Top = CenterY + Character.HalfHeight + Character.Radius;
            CharacterContactX[Index] = Character.Position.x + Character.TranslationOffset.x;
            CharacterContactZ[Index] = Character.Position.z + Character.TranslationOffset.z;
        };
        if (ContactCount > kCharacterLatchParallelThreshold)
        {
            Jobs::ParallelFor(ContactCount, Snapshot);
        }
        else
        {
            for (uint32 Index = 0; Index < ContactCount; ++Index)
            {
                Snapshot(Index);
            }
        }

        const bool bAnyPairs = ContactCount > 1 && CharacterContactMaxRadius > 0.0f;
        CharacterContactGrid.Build(CharacterContactX.GetData(), CharacterContactZ.GetData(), bAnyPairs ? (int32)ContactCount : 0,
            2.0f * CharacterContactMaxRadius);
    }

    void FBox3DPhysicsScene::GatherCharacterPlanes(const FCharacterWork& Work, float Reach, FCharacterPlanes& Out, uint32 ThreadSlot)
    {
        Out.Count = 0;
        const FCharacterContactBody& Self = CharacterContacts[Work.ContactIndex];
        if (!Self.bCollides)
        {
            return;
        }

        const bool bPermissive = Box3DUtils::UsesPermissiveCollisionFilter();
        const auto Accepts = [bPermissive](const SCollisionProfile& A, const SCollisionProfile& B)
        {
            return bPermissive ? A.ShouldCollide(B) : (A.Mask & B.Layer) != (ECollisionProfiles)0;
        };

        const float SelfX = CharacterContactX[Work.ContactIndex];
        const float SelfZ = CharacterContactZ[Work.ContactIndex];
        const float SelfReach = Math::Max(Reach, Self.Reach);

        CharacterContactGrid.ForEachRowSpan(SelfX, SelfZ, Self.Radius + CharacterContactMaxRadius + SelfReach + CharacterContactMaxReach,
            [&](int32 Begin, int32 End)
        {
            for (int32 Slot = Begin; Slot < End; ++Slot)
            {
                const int32 OtherIndex = CharacterContactGrid.SortedIndices[Slot];
                if (OtherIndex == (int32)Work.ContactIndex)
                {
                    continue;
                }

                const FCharacterContactBody& Other = CharacterContacts[OtherIndex];
                const float DX = SelfX - CharacterContactGrid.SortedPosX[Slot];
                const float DZ = SelfZ - CharacterContactGrid.SortedPosZ[Slot];
                const float Contact = Self.Radius + Other.Radius;
                const float PairReach = SelfReach + Other.Reach;
                const float Range = Contact + PairReach;
                const float DistSq = DX * DX + DZ * DZ;
                if (DistSq >= Range * Range || !Other.bCollides || Self.Top + PairReach <= Other.Bottom || Other.Top + PairReach <= Self.Bottom
                    || !Accepts(Self.Profile, Other.Profile))
                {
                    continue;
                }

                // Where the masses balance between two stepped characters, while one that is not stepping holds still.
                const float Share = Other.bMovable && Accepts(Other.Profile, Self.Profile)
                    ? Self.InvMass / (Self.InvMass + Other.InvMass)
                    : 1.0f;

                const float Dist = Math::Sqrt(DistSq);
                b3Vec3 Normal;
                if (Dist > kCoincidentDistance)
                {
                    Normal = b3Vec3{ DX / Dist, 0.0f, DZ / Dist };
                }
                else
                {
                    // Hashed from the pair and signed by order, so the two sides leave in opposite directions.
                    const uint32 Low = Math::Min(Self.Entity.Value, Other.Entity.Value);
                    const uint32 High = Math::Max(Self.Entity.Value, Other.Entity.Value);
                    const float Angle = (float)(((Low * 0x9E3779B1u) ^ (High * 0x85EBCA77u)) & 0xFFFFu) * (Math::TwoPi<float>() / 65536.0f);
                    const float Sign = Self.Entity.Value < Other.Entity.Value ? 1.0f : -1.0f;
                    Normal = b3Vec3{ Math::Cos(Angle) * Sign, 0.0f, Math::Sin(Angle) * Sign };
                }

                const float Gap = Dist - Contact;
                const float Allowed = Gap * Share;

                // A resting character only moves once woken, and it has to before an overlap with it can part.
                if (Gap < 0.0f && !Other.bMovable && Other.Character->bResting)
                {
                    CharacterPushScratch[ThreadSlot].Wakes.Add(Other.Character);
                }

                // A full set keeps the tightest bounds, since a loose one far away rarely limits the move.
                int32 Target = Out.Count;
                if (Out.Count == kMaxCharacterPlanes)
                {
                    Target = 0;
                    for (int32 i = 1; i < kMaxCharacterPlanes; ++i)
                    {
                        if (Out.Allowed[i] > Out.Allowed[Target])
                        {
                            Target = i;
                        }
                    }
                    if (Out.Allowed[Target] <= Allowed)
                    {
                        continue;
                    }
                }
                else
                {
                    ++Out.Count;
                }
                Out.Normals[Target] = Normal;
                Out.Allowed[Target] = Allowed;
            }
        });
    }

    void FBox3DPhysicsScene::DeliverCharacterEvents(const FCharacterPushBucket& Bucket)
    {
        ECS::FEventQueues& Events = World->GetEvents();
        ECS::SendEvents(Events, TSpan<const SCharacterLandedEvent>(Bucket.Landings.GetData(), Bucket.Landings.Num()));
        ECS::SendEvents(Events, TSpan<const SCharacterJumpedEvent>(Bucket.Jumps.GetData(), Bucket.Jumps.Num()));
    }

    ECharacterPrep FBox3DPhysicsScene::PrepareCharacter(ECS::FRegistry& Registry, ECS::FEntity Entity, SCharacterPhysicsComponent& Physics,
        SCharacterMovementComponent& Movement, float FixedDt, bool bMayWriteBox3D)
    {
        FPhysicsCharacterHandle& Character = *Physics.Character;

        // Prediction steps a net-driven character against proxies on both ends, so its own proxy never leaves.
        if (Character.NetDrive != (uint8)ECharacterNetDrive::Simulated && !Character.bProxyEnabled)
        {
            if (!bMayWriteBox3D)
            {
                return ECharacterPrep::Serial;
            }
            SetProxyEnabled(Character, true);
        }
        const bool bCommands = Character.NetDrive == (uint8)ECharacterNetDrive::Commands;
        if (bCommands && Character.CommandedStep != CharacterStepCounter)
        {
            if (!bMayWriteBox3D)
            {
                return ECharacterPrep::Serial;
            }
            Physics.LastBodyPosition = Character.Position;
            Physics.LastBodyRotation = Character.Rotation;
            Character.Position += RideGround(Character, FixedDt) * FixedDt;
            PlaceProxy(Character);
            return ECharacterPrep::Hold;
        }
        if (Character.NetDrive == (uint8)ECharacterNetDrive::FollowTransform)
        {
            if ((Movement.bWantsToCrouch && Movement.bCanCrouch) != Movement.bIsCrouched)
            {
                if (!bMayWriteBox3D)
                {
                    return ECharacterPrep::Serial;
                }
                UpdateCrouch(Entity, Physics, Movement);
            }
            return ECharacterPrep::Follow;
        }

        // Past the LOD distance a character keeps no proxy and moves every few steps, unless something it could touch is near.
        bool bNear = true;
        if (CharacterLODRangeSq > 0.0f && !bCommands)
        {
            bNear = Character.NearBodyStep != 0 && CharacterStepCounter - Character.NearBodyStep <= kNearBodyHoldSteps;
            for (int32 i = 0; i < CharacterRelevancePoints.Num() && !bNear; ++i)
            {
                bNear = Math::DistanceSquared(CharacterRelevancePoints[i], Character.Position) <= CharacterLODRangeSq;
            }
        }
        if (bNear != Character.bProxyEnabled)
        {
            if (!bMayWriteBox3D)
            {
                return ECharacterPrep::Serial;
            }
            SetProxyEnabled(Character, bNear);
        }
        Character.LODInterval = bNear ? 1 : (uint8)CharacterLODInterval;

        // Resizing the proxy shape writes Box3D state the parallel step only reads.
        if ((Movement.bWantsToCrouch && Movement.bCanCrouch) != Movement.bIsCrouched)
        {
            if (!bMayWriteBox3D)
            {
                return ECharacterPrep::Serial;
            }
            UpdateCrouch(Entity, Physics, Movement);
        }

        if (Character.bResting)
        {
            const bool bPollDue = ((CharacterStepCounter + (uint64)(Entity).Value) & kRestPollMask) == 0;
            if (!bPollDue && !ShouldWakeResting(Character, Movement))
            {
                // The last step's target transform has landed the proxy, so it stops here instead of drifting on.
                if (Character.bProxyInMotion)
                {
                    if (!bMayWriteBox3D)
                    {
                        return ECharacterPrep::Serial;
                    }
                    PlaceProxy(Character);
                }
                return ECharacterPrep::Rest;
            }

            Character.bResting = false;
        }

        if (Movement.bPendingTeleport || Character.bAwaitingGround)
        {
            if (!bMayWriteBox3D)
            {
                return ECharacterPrep::Serial;
            }
            if (!ResolveCharacterPreStep(Entity, Physics, Movement))
            {
                return ECharacterPrep::Hold;
            }
        }

        // Phased by entity so a far crowd spreads its moves evenly over the span.
        if (Character.LODInterval > 1 && ((CharacterStepCounter + (uint64)Entity.Value) % Character.LODInterval) != 0)
        {
            Character.LODStepsHeld = (uint8)Math::Min<uint32>(Character.LODStepsHeld + 1u, 255u);
            return ECharacterPrep::Hold;
        }
        Character.LODStepsHeld = 0;
        return ECharacterPrep::Step;
    }

    bool FBox3DPhysicsScene::ResolveCharacterPreStep(ECS::FEntity Entity, SCharacterPhysicsComponent& Physics, SCharacterMovementComponent& Movement)
    {
        FPhysicsCharacterHandle& Character = *Physics.Character;

        if (Movement.bPendingTeleport)
        {
            Movement.bPendingTeleport = false;
            if (!Box3DUtils::IsWithin(Movement.PendingTeleportLocation, Box3DUtils::MaxSafeCoordinate))
            {
                LOG_WARN("Character on entity {} ignored a teleport to a NaN, infinite or out of range location", (Entity).Value);
                return true;
            }

            // A teleport lands the same way a spawn does, so it gets seated instead of dropped into geometry.
            Character.SpawnPosition = Movement.PendingTeleportLocation;
            Character.bAwaitingGround = true;
            Character.AwaitingGroundSteps = 0;

            Character.Position = Movement.PendingTeleportLocation;
            Character.Velocity = FVector3(0.0f);
            Character.bGrounded = false;
            LeaveGround(Character);

            Movement.Velocity = FVector3(0.0f);
            Movement.bGrounded = false;
            Movement.GroundEntity = ECS::NullEntity;
            Movement.GroundNormal = FVector3(0.0f, 1.0f, 0.0f);

            // Reseeds the interp snapshot so the render transform does not streak across the jump.
            Physics.LastBodyPosition = Character.Position;
            PlaceProxy(Character);
            return false;
        }

        // A centered capsule spawns buried and a mesh collider can land frames late, so hold at the spawn until there is ground.
        if (Character.bAwaitingGround)
        {
            b3Vec3 Seated;
            const EMoverSeatResult Result = TrySeatMoverOnGround(WorldId, Character.MakeMoverCapsule(),
                Box3DUtils::ToB3Vec3(Character.SpawnPosition), Character.Filter, Character.Profile,
                Character.StickToFloorDistance, Character.ProxyBody, Seated);

            if (Result == EMoverSeatResult::NoGeometry)
            {
                ++Character.AwaitingGroundSteps;
                if (Character.AwaitingGroundSteps == kAwaitingGroundWarnSteps)
                {
                    LOG_WARN("Character on entity {} has found nothing to stand on below y {:.2f} after {} steps; "
                             "it is held at its spawn until a collider its profile can see appears.",
                        (Entity).Value, Character.SpawnPosition.y, kAwaitingGroundWarnSteps);
                }

                Character.Position = Character.SpawnPosition;
                Character.Velocity = FVector3(0.0f);
                Movement.Velocity = FVector3(0.0f);

                Physics.LastBodyPosition = Character.Position;
                Physics.LastBodyRotation = Character.Rotation;

                PlaceProxy(Character);
                return false;
            }

            if (Result == EMoverSeatResult::Seated)
            {
                const FVector3 SeatedPosition = Box3DUtils::FromB3Vec3(Seated);
                LOG_DEBUG("Character on entity {} spawned inside geometry and was seated from y {:.2f} to {:.2f} "
                          "after {} step(s) waiting for ground.",
                    (Entity).Value, Character.Position.y, SeatedPosition.y, Character.AwaitingGroundSteps);

                Character.Position = SeatedPosition;
                Character.Velocity = FVector3(0.0f);
                Movement.Velocity = FVector3(0.0f);

                // Placed on the ground rather than arriving there, so its first step does not report a landing.
                Character.bGrounded = true;
            }
            else
            {
                LOG_DEBUG("Character on entity {} starts airborne at y {:.2f} after {} step(s) waiting for ground.",
                    (Entity).Value, Character.SpawnPosition.y, Character.AwaitingGroundSteps);
            }

            Character.bAwaitingGround = false;
        }

        return true;
    }

    void FBox3DPhysicsScene::FollowTransforms(ECS::FRegistry& Registry, const ECS::FEntity* Entities)
    {
        LUMINA_PROFILE_SCOPE();

        auto PhysicsStorage = Registry.GetStorage<SCharacterPhysicsComponent>();
        const uint32 Count = (uint32)CharacterFollowers.Num();
        CharacterFollowerMoves.SetNum(Count);
        const auto Follow = [&](uint32 Index, uint32 Thread)
        {
            const uint32 Dense = CharacterFollowers[Index];
            CharacterFollowerMoves[Index] = FollowTransform(Registry, Entities[Dense], PhysicsStorage.GetAtDense(Dense), *CharacterPrepMovements[Dense], Thread) ? 1 : 0;
        };
        if (Count > kCharacterParallelThreshold)
        {
            Jobs::ParallelFor(Count, Follow, kCharacterFollowGrain);
        }
        else
        {
            for (uint32 Index = 0; Index < Count; ++Index)
            {
                Follow(Index, 0);
            }
        }

        // Moving a body goes through the broadphase every body shares.
        for (uint32 Index = 0; Index < Count; ++Index)
        {
            if (CharacterFollowerMoves[Index] != 0)
            {
                PlaceProxy(*PhysicsStorage.GetAtDense(CharacterFollowers[Index]).Character);
            }
        }
    }

    bool FBox3DPhysicsScene::FollowTransform(ECS::FRegistry& Registry, ECS::FEntity Entity, SCharacterPhysicsComponent& Physics,
        SCharacterMovementComponent& Movement, uint32 ThreadSlot)
    {
        FPhysicsCharacterHandle& Character = *Physics.Character;
        if (!Registry.HasAll<STransformComponent>(Entity))
        {
            return false;
        }

        // CNetInterpolationSystem writes the velocity, jump count and crouch request from the samples it interpolates, so this only follows them.
        const FTransform Pose = ECS::Utils::ComputeWorldTransform(Registry, Entity);
        const float FallSpeed = Math::Max(-Character.Velocity.y, 0.0f);
        const bool bWasGrounded = Character.bGrounded;
        // A character first followed is placed rather than arriving, so whatever ground it finds is no landing.
        const bool bPrimed = !Character.bAwaitingGround;
        // A frame's later steps, and one standing still, find everything where the last step left it.
        if (bPrimed && bWasGrounded && Movement.bGrounded && Movement.JumpCount == 0 && Pose.GetLocation() == Character.Position && Pose.GetRotation() == Character.Rotation)
        {
            Character.Velocity = Movement.Velocity;
            return false;
        }
        Character.Position = Pose.GetLocation();
        Character.Rotation = Pose.GetRotation();
        Character.Velocity = Movement.Velocity;
        Character.bAwaitingGround = false;

        // The ground is local geometry, so it is found here rather than sent, and the host clears the jump count as it lands.
        const float Reach = bWasGrounded ? Character.StickToFloorDistance : kFollowLandingReach;
        const b3Pos Position = Box3DUtils::ToB3Vec3(Character.Position);
        const bool bKnownGround = bWasGrounded && MayReuseGround(Character, CharacterStepCounter) && IsStandingOnOpenGround(Character, Position);
        // Another character's head is only looked for where the world has no floor.
        Character.bGrounded = Movement.JumpCount == 0 && (bKnownGround || ProbeGround(Character, Entity, Reach, Character.WorldFilter, CharacterStepCounter)
            || (Character.bCollideWithCharacters && ProbeGround(Character, Entity, Reach, Character.Filter, CharacterStepCounter)));
        if (!Character.bGrounded)
        {
            LeaveGround(Character);
        }
        Character.GroundVelocity = MeasureGroundVelocity(Character, Position);
        KeepGroundSpot(Character);
        Movement.bGrounded    = Character.bGrounded;
        Movement.GroundNormal = Character.GroundNormal;
        Movement.GroundEntity = Character.GroundEntity;

        if (bPrimed && Character.bGrounded && !bWasGrounded)
        {
            SCharacterLandedEvent Landed;
            Landed.Entity       = Entity;
            Landed.ImpactSpeed  = FallSpeed;
            Landed.GroundNormal = Character.GroundNormal;
            Landed.GroundEntity = Character.GroundEntity;
            CharacterPushScratch[ThreadSlot].Landings.Add(Landed);
        }
        Physics.LastBodyPosition = Character.Position;
        Physics.LastBodyRotation = Character.Rotation;
        return true;
    }

    bool FBox3DPhysicsScene::GetCharacterNetState(ECS::FEntity Entity, FCharacterNetState& Out) const
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        const SCharacterPhysicsComponent* Physics = Registry.TryGet<ECS::Read<SCharacterPhysicsComponent>>(Entity);
        const SCharacterMovementComponent* Movement = Registry.TryGet<ECS::Read<SCharacterMovementComponent>>(Entity);
        if (Physics == nullptr || !Physics->Character || Movement == nullptr)
        {
            return false;
        }
        const FPhysicsCharacterHandle& Character = *Physics->Character;
        Out.Position       = Character.Position;
        Out.Rotation       = Character.Rotation;
        Out.Velocity       = Movement->Velocity;
        Out.GroundNormal   = Character.GroundNormal;
        Out.GroundVelocity = Character.GroundVelocity;
        Out.JumpCount      = Movement->JumpCount;
        Out.bGrounded      = Character.bGrounded;
        Out.bCrouched      = Movement->bIsCrouched;
        const bool bOnMovingGround = B3_IS_NON_NULL(Character.MovingGround) && b3Body_IsValid(Character.MovingGround);
        Out.Ground         = bOnMovingGround ? Character.GroundEntity : ECS::NullEntity;
        Out.GroundSpot     = bOnMovingGround ? Character.GroundSpot : FVector3(0.0f);
        Out.TetherLength   = Movement->TetherLength;
        Out.TetherAnchor   = Movement->TetherAnchor;
        Out.bVaulting      = Movement->bVaulting;
        Out.VaultTop       = Movement->VaultTop;
        Out.VaultTo        = Movement->VaultTo;
        return true;
    }

    bool FBox3DPhysicsScene::SetCharacterNetState(ECS::FEntity Entity, const FCharacterNetState& State)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        SCharacterPhysicsComponent* Physics = Registry.TryGet<SCharacterPhysicsComponent>(Entity);
        SCharacterMovementComponent* Movement = Registry.TryGet<SCharacterMovementComponent>(Entity);
        if (Physics == nullptr || !Physics->Character || Movement == nullptr)
        {
            return false;
        }
        FPhysicsCharacterHandle& Character = *Physics->Character;
        const b3BodyId Ground      = State.Ground != ECS::NullEntity ? ResolveBody(FindEntityBody(State.Ground)) : b3_nullBodyId;
        const bool bOnMovingGround = B3_IS_NON_NULL(Ground) && b3Body_IsValid(Ground);
        Character.Rotation       = State.Rotation;
        Character.GroundNormal   = State.GroundNormal;
        Character.MovingGround   = bOnMovingGround ? Ground : b3_nullBodyId;
        Character.GroundSpot     = State.GroundSpot;
        Character.bGrounded      = State.bGrounded;
        Character.bAwaitingGround = false;
        Character.bResting        = false;
        if (Movement->bIsCrouched != State.bCrouched)
        {
            Movement->bIsCrouched = State.bCrouched;
            ApplyCharacterShape(Character, *Physics, Movement);
        }
        const b3Pos Feet = bOnMovingGround ? b3Body_GetWorldPoint(Ground, Box3DUtils::ToB3Vec3(State.GroundSpot)) : b3Pos{};
        Character.Position       = bOnMovingGround ? Box3DUtils::FromB3Vec3(b3Sub(Feet, FeetBelow(Character))) : State.Position;
        Character.GroundVelocity = bOnMovingGround ? MeasureGroundVelocity(Character, Feet) : FVector3(0.0f);
        Character.Velocity       = State.Velocity - State.GroundVelocity + Character.GroundVelocity;
        Movement->Velocity     = Character.Velocity;
        Movement->JumpCount    = State.JumpCount;
        Movement->bGrounded    = State.bGrounded;
        Movement->GroundNormal = State.GroundNormal;
        Movement->TetherLength = State.TetherLength;
        Movement->TetherAnchor = State.TetherAnchor;
        Movement->bVaulting    = State.bVaulting;
        Movement->VaultTop     = State.VaultTop;
        Movement->VaultTo      = State.VaultTo;
        Physics->LastBodyPosition = Character.Position;
        Physics->LastBodyRotation = State.Rotation;
        return true;
    }

    void FBox3DPhysicsScene::CommandCharacter(ECS::FEntity Entity, const FCharacterMoveInput& Input)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        SCharacterPhysicsComponent* Physics = Registry.TryGet<SCharacterPhysicsComponent>(Entity);
        SCharacterMovementComponent* Movement = Registry.TryGet<SCharacterMovementComponent>(Entity);
        if (Physics != nullptr && Physics->Character && Movement != nullptr)
        {
            TakeMoveInput(*Movement, Input);
            Physics->Character->CommandedStep = CharacterStepCounter + 1;
        }
    }

    void FBox3DPhysicsScene::EaseCharacter(ECS::FEntity Entity, TFunctionRef<void()> Change)
    {
        SCharacterPhysicsComponent* Physics = World->GetEntityRegistry().TryGet<SCharacterPhysicsComponent>(Entity);
        if (Physics == nullptr || !Physics->Character)
        {
            Change();
            return;
        }
        FPhysicsCharacterHandle& Character = *Physics->Character;
        const FVector3 Seen     = Character.Position + Character.Slide;
        const FVector3 LastSeen = Physics->LastBodyPosition + Character.LastSlide;
        Change();
        const bool bSlides  = Math::Distance(Seen, Character.Position) < kFarthestSlide;
        Character.Slide     = bSlides ? Seen - Character.Position : FVector3(0.0f);
        Character.LastSlide = bSlides ? LastSeen - Physics->LastBodyPosition : FVector3(0.0f);
    }

    bool FBox3DPhysicsScene::SimulateCharacterStep(ECS::FEntity Entity, const FCharacterMoveInput& Input, float FixedDt, bool bReplay)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        SCharacterPhysicsComponent* Physics = Registry.TryGet<SCharacterPhysicsComponent>(Entity);
        SCharacterMovementComponent* Movement = Registry.TryGet<SCharacterMovementComponent>(Entity);
        if (Physics == nullptr || !Physics->Character || Movement == nullptr)
        {
            return false;
        }

        TakeMoveInput(*Movement, Input);

        const float AuthoredSpeed  = Movement->MoveSpeed;
        const float AuthoredSprint = Movement->SprintSpeed;
        if (Input.MoveSpeed > 0.0f)
        {
            Movement->MoveSpeed = Input.MoveSpeed;
        }
        if (Input.SprintSpeed > 0.0f)
        {
            Movement->SprintSpeed = Input.SprintSpeed;
        }

        FPhysicsCharacterHandle& Character = *Physics->Character;
        const FVector3 StepStart         = Physics->LastBodyPosition;
        const FQuat    StepStartRotation = Physics->LastBodyRotation;
        Character.bResting = false;
        UpdateCrouch(Entity, *Physics, *Movement, bReplay);
        if (ResolveCharacterPreStep(Entity, *Physics, *Movement))
        {
            if (CharacterPushScratch.IsEmpty())
            {
                CharacterPushScratch.SetNum(1);
            }
            CharacterPushScratch[0].Clear();

            const FVector3 Carried = Input.bGroundHeld ? Character.GroundVelocity : FVector3(0.0f);
            if (Input.bGroundHeld)
            {
                Movement->Velocity      -= Carried;
                Character.GroundVelocity = FVector3(0.0f);
                Character.bGroundHeld    = true;
            }
            StepCharacter(FCharacterWork{ Physics, Movement, Entity, 0, true }, FixedDt, 0);
            if (Input.bGroundHeld)
            {
                // Once more as fast as the ground, or taking its speed along when this step left it.
                Character.bGroundHeld    = false;
                Movement->Velocity      -= Character.GroundVelocity;
                Character.GroundVelocity = MeasureGroundVelocity(Character, b3Add(Box3DUtils::ToB3Vec3(Character.Position), FeetBelow(Character)));
                Movement->Velocity      += Character.bGrounded ? Character.GroundVelocity : FVector3(Carried.x, 0.0f, Carried.z);
                Character.Velocity       = Movement->Velocity;
            }
            DriveProxy(Character, FixedDt, true);

            // A replay re-walks steps whose pushes and landings already happened, so repeating them would shove and announce twice.
            if (!bReplay)
            {
                for (const FPendingCharacterPush& Push : CharacterPushScratch[0].Pushes)
                {
                    if (b3Body_IsValid(Push.Body))
                    {
                        b3Body_ApplyLinearImpulse(Push.Body, Push.Impulse, Push.Point, true);
                    }
                }
                DeliverCharacterEvents(CharacterPushScratch[0]);
            }
            CharacterPushScratch[0].Clear();
        }
        if (!bReplay)
        {
            Physics->LastBodyPosition = StepStart;
            Physics->LastBodyRotation = StepStartRotation;
        }

        Movement->MoveSpeed   = AuthoredSpeed;
        Movement->SprintSpeed = AuthoredSprint;
        return true;
    }

    void FBox3DPhysicsScene::SetCharacterNetDrive(ECS::FEntity Entity, ECharacterNetDrive Drive)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (SCharacterPhysicsComponent* Physics = Registry.TryGet<SCharacterPhysicsComponent>(Entity); Physics != nullptr && Physics->Character)
        {
            Physics->Character->NetDrive = (uint8)Drive;
            Physics->Character->bResting = false;

            // A command can be stepped before the next prep pass would switch the proxy on.
            if (Drive != ECharacterNetDrive::Simulated && !Physics->Character->bProxyEnabled)
            {
                SetProxyEnabled(*Physics->Character, true);
            }
        }
    }

    void FBox3DPhysicsScene::StepCharacter(const FCharacterWork& Work, float FixedDt, uint32 ThreadSlot)
    {
        SCharacterPhysicsComponent& Physics = *Work.Physics;
        SCharacterMovementComponent& Movement = *Work.Movement;
        FPhysicsCharacterHandle& Character = *Physics.Character;

        // Snapshotting each substep leaves the pose from before the last one, which is what interp blends from.
        Physics.LastBodyPosition = Character.Position;
        Physics.LastBodyRotation = Character.Rotation;
        FadeSlide(Character, FixedDt);

        const bool bHasMovementInput = Movement.bHasPendingMoveInput;
        const FVector3 DesiredDirection = Movement.PendingMoveDirection;
        const bool bSprinting = Movement.SprintSpeed > 0.0f && (Movement.PendingButtons & Movement.SprintButtons) != 0;
        const float Speed = (bSprinting ? Movement.SprintSpeed : Movement.MoveSpeed) * (Movement.bIsCrouched ? Movement.CrouchSpeedScale : 1.0f);
        const float TargetSpeed = bHasMovementInput ? Speed * Movement.PendingMoveThrottle : 0.0f;
        const FVector3 TargetVelocity = DesiredDirection * TargetSpeed;

        // Ground state was resolved at the end of the previous substep.
        const bool bWasGrounded = Character.bGrounded;

        Movement.bGrounded = Character.bGrounded;
        Movement.GroundNormal = Character.GroundNormal;
        Movement.GroundEntity = Character.GroundEntity;

        FQuat TargetRotation = Character.Rotation;
        if (Movement.bUseControllerRotation)
        {
            TargetRotation = FQuat(FVector3(0.0f, Math::Radians(Movement.PendingLookYaw), 0.0f));
        }
        else if (Movement.bOrientRotationToMovement && bHasMovementInput)
        {
            const float TargetYaw = Math::Atan2(DesiredDirection.x, DesiredDirection.z);
            const FQuat Yawed = FQuat(FVector3(0.0f, TargetYaw, 0.0f));
            TargetRotation = Math::Slerp(TargetRotation, Yawed, Math::Clamp(Movement.RotationRate * FixedDt, 0.0f, 1.0f));
        }

        Movement.bVaulting = Movement.bVaulting && !Movement.bPendingLaunch;
        if (Movement.bPendingJump && !Movement.bVaulting && Movement.VaultHeight > 0.0f && Movement.TetherLength <= 0.0f)
        {
            FMoverPlanes Ahead;
            InitMoverQuery(Ahead, Character, Work.Entity);
            Ahead.bCollideWithCharacters = false;
            const float Yaw = Math::Radians(Movement.PendingLookYaw);
            FindVault(WorldId, Character, Movement, Ahead, Character.WorldFilter, bHasMovementInput ? DesiredDirection : FVector3(Math::Sin(Yaw), 0.0f, Math::Cos(Yaw)));
        }
        if (Movement.bVaulting)
        {
            Movement.bPendingJump = false;
            StepVault(Character, Movement, FixedDt);
            Character.Rotation = TargetRotation;
            Character.bGrounded = false;
            LeaveGround(Character);
            Movement.bGrounded = false;
            Movement.GroundEntity = ECS::NullEntity;
            return;
        }

        // Walking is over the ground, whose own speed is left out here and put back below as it is now.
        FVector3 HorizontalVelocity(Movement.Velocity.x - Character.GroundVelocity.x, 0.0f, Movement.Velocity.z - Character.GroundVelocity.z);
        Character.GroundVelocity = RideGround(Character, FixedDt);
        const float CurrentSpeed = Math::Length(HorizontalVelocity);

        if (bHasMovementInput)
        {
            const float Accel = Movement.bGrounded ? Movement.Acceleration : Movement.Acceleration * Movement.AirControl;
            const float Blend = Math::Clamp(Accel * FixedDt, 0.0f, 1.0f);
            HorizontalVelocity = Math::Mix(HorizontalVelocity, TargetVelocity, Blend);
        }
        else if (Movement.bGrounded)
        {
            const float NewSpeed = Math::Max(0.0f, CurrentSpeed - Movement.Deceleration * FixedDt);

            HorizontalVelocity = CurrentSpeed > 0.001f
                ? Math::Normalize(HorizontalVelocity) * NewSpeed
                : FVector3(0.0f);

            HorizontalVelocity *= Math::Max(0.0f, 1.0f - Movement.GroundFriction * FixedDt);

            // A standing character comes to a hard stop rather than decaying toward zero forever.
            if (Math::LengthSquared(HorizontalVelocity) < kRestSpeedSq)
            {
                HorizontalVelocity = FVector3(0.0f);
            }
        }
        else
        {
            const float Drag = Movement.GroundFriction * (Movement.TetherLength > 0.0f ? kHangingDrag : kFallingDrag);
            HorizontalVelocity *= Math::Max(0.0f, 1.0f - Drag * FixedDt);
        }

        Movement.Velocity.x = HorizontalVelocity.x + Character.GroundVelocity.x;
        Movement.Velocity.z = HorizontalVelocity.z + Character.GroundVelocity.z;

        if (Movement.bGrounded)
        {
            Movement.Velocity.y = Character.GroundVelocity.y;
        }
        else
        {
            Movement.Velocity.y += Movement.Gravity * FixedDt;
        }

        bool bJumpedThisStep = false;
        if (Movement.bPendingJump)
        {
            Movement.bPendingJump = false;

            if (Movement.JumpCount < Movement.MaxJumpCount)
            {
                Movement.Velocity.y = Movement.JumpSpeed;
                ++Movement.JumpCount;
                bJumpedThisStep = true;

                SCharacterJumpedEvent& Jumped = CharacterPushScratch[ThreadSlot].Jumps.EmplaceGetRef();
                Jumped.Entity    = Work.Entity;
                Jumped.JumpCount = Movement.JumpCount;
                Jumped.Velocity  = Movement.Velocity;
            }
        }

        // Applied after the ground and jump blocks so an upward impulse survives while still grounded.
        if (Movement.bPendingLaunch)
        {
            Movement.bPendingLaunch = false;

            if (Movement.bLaunchOverrideHorizontal)
            {
                Movement.Velocity.x = Movement.PendingLaunchVelocity.x;
                Movement.Velocity.z = Movement.PendingLaunchVelocity.z;
            }
            else
            {
                Movement.Velocity.x += Movement.PendingLaunchVelocity.x;
                Movement.Velocity.z += Movement.PendingLaunchVelocity.z;
            }

            Movement.Velocity.y = Movement.bLaunchOverrideVertical
                ? Movement.PendingLaunchVelocity.y
                : Movement.Velocity.y + Movement.PendingLaunchVelocity.y;

            bJumpedThisStep |= Movement.Velocity.y > 0.0f;
        }

        const b3Capsule Mover = Character.MakeMoverCapsule();
        HoldByTether(Movement, Character.Position + Box3DUtils::FromB3Vec3(b3Lerp(Mover.center1, Mover.center2, 0.5f)), FixedDt);
        bJumpedThisStep |= Movement.TetherLength > 0.0f && Movement.Velocity.y > 0.0f;

        Character.Rotation = TargetRotation;
        Character.Velocity = Movement.Velocity;
        const float FallSpeed = Math::Max(-Character.Velocity.y, 0.0f);

        b3Pos Position = Box3DUtils::ToB3Vec3(Character.Position);
        const b3Pos StartPosition = Position;

        FMoverPlanes Gathered;
        InitMoverQuery(Gathered, Character, Work.Entity);
        // In a crowd step the contact pass meets other characters, so the mover sees only the world.
        Gathered.bCollideWithCharacters = Work.bProxyCharacterContacts && Character.bCollideWithCharacters;

        const b3QueryFilter& Filter = Gathered.bCollideWithCharacters ? Character.Filter : Character.WorldFilter;
        const bool bMayReuseGround = Character.GroundReuseDistance > 0.0f && !Work.bProxyCharacterContacts;
        const b3Vec3 Wanted = b3MulSV(FixedDt, Box3DUtils::ToB3Vec3(Character.Velocity));
        const bool bOnOpenGround = bMayReuseGround && bWasGrounded && !bJumpedThisStep && MayReuseGround(Character, CharacterStepCounter)
            && IsStandingOnOpenGround(Character, Position) && IsOverOpenGround(Character, b3Add(Position, Wanted));

        FCharacterPlanes Neighbors;

        auto GatherAt = [&](b3Pos At)
        {
            Gathered.Count = 0;
            Gathered.Origin = At;
            if (bOnOpenGround)
            {
                const float Depth = DepthInOpenGround(Character, Mover, At);
                const b3Vec3 Normal = Box3DUtils::ToB3Vec3(Character.OpenGroundNormal);
                const b3Vec3 Foot = b3Add(At, Mover.center1.y < Mover.center2.y ? Mover.center1 : Mover.center2);
                Gathered.Planes[0] = b3CollisionPlane{ b3Plane{ Normal, Depth }, FLT_MAX, 0.0f, true };
                Gathered.Points[0] = b3Add(Foot, b3MulSV(Depth - Mover.radius, Normal));
                Gathered.Shapes[0] = Character.OpenGroundShape;
                Gathered.Count = 1;
            }
            else
            {
                b3World_CollideMover(WorldId, At, &Mover, Filter, &GatherPlanes, &Gathered);
            }
            Gathered.WorldCount = Gathered.Count;

            // Fixed where the step began, so gathering again never moves a neighbor's bound.
            const b3Vec3 Moved = b3SubPos(At, StartPosition);
            for (int32 i = 0; i < Neighbors.Count && Gathered.Count < kMaxMoverPlanes; ++i)
            {
                const b3Vec3 Normal = Neighbors.Normals[i];
                Gathered.Planes[Gathered.Count] = b3CollisionPlane{ b3Plane{ Normal, -Neighbors.Allowed[i] - b3Dot(Normal, Moved) }, FLT_MAX, 0.0f, true };
                Gathered.Points[Gathered.Count] = b3Add(At, b3MulSV(-Character.Radius, Normal));
                Gathered.Shapes[Gathered.Count] = b3_nullShapeId;
                ++Gathered.Count;
            }
        };

        // A capsule landing on a ledge rests on its rounded edge, whose normal reads too steep, so the face just past the edge decides.
        FFloorHit LedgeFloor;
        LedgeFloor.Query = &Gathered;
        auto FindLedgeFloor = [&](const b3Vec3& Forward, float ForwardLength)
        {
            const float LowerCenterY = Gathered.Origin.y + Math::Min(Mover.center1.y, Mover.center2.y);
            int32 Edge = Constants::kIndexNone;
            for (int32 i = 0; i < Gathered.WorldCount; ++i)
            {
                if (Gathered.Points[i].y < LowerCenterY && (Edge == Constants::kIndexNone || Gathered.Points[i].y > Gathered.Points[Edge].y))
                {
                    Edge = i;
                }
            }
            if (Edge == Constants::kIndexNone || ForwardLength <= 0.0f)
            {
                return false;
            }

            const b3Vec3 Inset  = b3MulSV(kLedgeProbeInset / ForwardLength, Forward);
            const b3Pos  Origin = b3Add(Gathered.Points[Edge], b3Vec3{ Inset.x, Character.StepHeight, Inset.z });
            LedgeFloor.bHit = false;
            b3World_CastRay(WorldId, Origin, b3Vec3{ 0.0f, -2.0f * Character.StepHeight, 0.0f }, Filter, &ClosestFloorHit, &LedgeFloor);
            LedgeFloor.bHit = LedgeFloor.bHit && LedgeFloor.Normal.y >= Character.CosMaxSlope;
            return LedgeFloor.bHit;
        };

        // Box3D's mover order is cast, gather at the new pose, then solve; solving first walks the character downhill on slopes.
        b3Vec3 Desired = Wanted;

        // On a walkable floor solve only the vertical, since projection would shave the horizontal delta by the slope cosine and bend the heading.
        if (bWasGrounded && !bJumpedThisStep && Character.GroundNormal.y >= Character.CosMaxSlope
            && Character.GroundNormal.y > kMinRampNormalY)
        {
            const FVector3& Ground = Character.GroundNormal;
            Desired.y = -(Desired.x * Ground.x + Desired.z * Ground.z) / Ground.y;
        }
        if (!Work.bProxyCharacterContacts && Character.bCollideWithCharacters)
        {
            GatherCharacterPlanes(Work, b3Length(Desired), Neighbors, ThreadSlot);
            Gathered.Capacity = kMaxMoverPlanes - Neighbors.Count;
        }

        const float TravelFraction = bOnOpenGround ? 1.0f : b3World_CastMover(WorldId, Position, &Mover, Desired, Filter, &MoverCastFilter, &Gathered);

        Position = b3Add(Position, b3MulSV(TravelFraction, Desired));

        GatherAt(Position);

        // The solver slides the unused remainder along whatever was hit, and corrects any overlap.
        const b3Vec3 Remaining = b3MulSV(1.0f - TravelFraction, Desired);
        const b3PlaneSolverResult Solved = b3SolvePlanes(Remaining, Gathered.Planes, Gathered.Count);
        Position = b3Add(Position, Solved.delta);

        // A solve that barely moved the capsule leaves the planes just gathered still valid for the first recovery pass.
        bool bPlanesCurrent = b3LengthSquared(Solved.delta) < kMoveTolerance * kMoveTolerance * 0.01f;

        // Overlap is resolved against a zero target so it can never become motion; a capsule spawned inside geometry needs several passes to escape.
        bool bPushedOut = false;
        for (int32 Recovery = 0; Recovery < Character.MaxCollisionIterations; ++Recovery)
        {
            if (!bPlanesCurrent)
            {
                GatherAt(Position);
            }
            bPlanesCurrent = false;
            bPushedOut = false;

            const b3PlaneSolverResult Push = b3SolvePlanes(b3Vec3_zero, Gathered.Planes, Gathered.Count);
            if (b3LengthSquared(Push.delta) < kMoveTolerance * kMoveTolerance)
            {
                break;
            }

            Position = b3Add(Position, Push.delta);
            bPushedOut = true;
        }

        if (bPushedOut)
        {
            GatherAt(Position);
        }

        int32 GroundPlane = FindWalkablePlane(Gathered, Character.CosMaxSlope);

        // Stair handling lifts by the step height, retries the blocked move, then settles back down.
        b3Vec3 Forward{ Desired.x, 0.0f, Desired.z };
        const b3Vec3 Commanded = b3MulSV(FixedDt, b3Vec3{ TargetVelocity.x, 0.0f, TargetVelocity.z });

        // A riser clips the speed built against it every step, so a blocked walker steps at its commanded pace or a slow one never climbs.
        if (b3Dot(Commanded, Forward) >= 0.0f && b3LengthSquared(Commanded) > b3LengthSquared(Forward))
        {
            Forward = Commanded;
        }
        const float WantedHorizontal = b3Length(Forward);
        const b3Vec3 Achieved = b3Sub(Position, StartPosition);
        const float AchievedHorizontal = b3Length(b3Vec3{ Achieved.x, 0.0f, Achieved.z });

        if (bWasGrounded && Character.StepHeight > 0.0f && WantedHorizontal > kMinStepSpeed * FixedDt
            && AchievedHorizontal < WantedHorizontal * 0.9f
            && (TravelFraction < 1.0f || IsHeldBack(Gathered, Forward, Character.CosMaxSlope)))
        {
            const b3Vec3 StepUp{ 0.0f, Character.StepHeight, 0.0f };
            const float UpFraction = b3World_CastMover(WorldId, StartPosition, &Mover, StepUp, Filter, &MoverCastFilter, &Gathered);

            if (UpFraction > 0.5f)
            {
                const b3Pos Raised = b3Add(StartPosition, b3MulSV(UpFraction, StepUp));
                const float ForwardFraction = b3World_CastMover(WorldId, Raised, &Mover, Forward, Filter, &MoverCastFilter, &Gathered);

                // The gain a step must show scales with the pace, or a slow walker part way up a riser's edge neither steps nor stands.
                const float StepGain = Math::Min(kMoveTolerance, kStepGainFraction * WantedHorizontal);
                if (ForwardFraction * WantedHorizontal > AchievedHorizontal + StepGain)
                {
                    const b3Pos Stepped = b3Add(Raised, b3MulSV(ForwardFraction, Forward));
                    const b3Vec3 StepDown{ 0.0f, -Character.StepHeight, 0.0f };
                    const float DownFraction = b3World_CastMover(WorldId, Stepped, &Mover, StepDown, Filter, &MoverCastFilter, &Gathered);

                    // A step only counts when it lands on something walkable, or a steep face is climbed a step at a time.
                    const b3Pos Landed = b3Add(Stepped, b3MulSV(DownFraction, StepDown));
                    GatherAt(Landed);
                    const int32 LandedPlane = DownFraction < 1.0f ? FindWalkablePlane(Gathered, Character.CosMaxSlope) : Constants::kIndexNone;
                    if (LandedPlane != Constants::kIndexNone)
                    {
                        Position    = Landed;
                        GroundPlane = LandedPlane;
                    }
                    else if (DownFraction < 1.0f && FindLedgeFloor(Forward, WantedHorizontal))
                    {
                        // The planes now come from the landing, so an index found before the step no longer names the ground.
                        Position = Landed;
                        GroundPlane = Constants::kIndexNone;
                    }
                    else
                    {
                        // The earlier index may name a plane gathered at a slightly different pose, which this set no longer holds.
                        GatherAt(Position);
                        GroundPlane = FindWalkablePlane(Gathered, Character.CosMaxSlope);
                    }
                }
            }
        }

        // Only a move that left the ground is pulled back down, since settling every frame would re-seat the capsule in the floor.
        if (GroundPlane == Constants::kIndexNone && !LedgeFloor.bHit && bWasGrounded && !bJumpedThisStep && Character.Velocity.y <= Math::Max(Character.GroundVelocity.y, 0.0f))
        {
            const b3Vec3 Drop{ 0.0f, -Character.StickToFloorDistance, 0.0f };
            const float DropFraction = b3World_CastMover(WorldId, Position, &Mover, Drop, Filter, &MoverCastFilter, &Gathered);

            if (DropFraction < 1.0f)
            {
                const b3Pos Landed = b3Add(Position, b3MulSV(DropFraction, Drop));
                GatherAt(Landed);

                const int32 LandedPlane = FindWalkablePlane(Gathered, Character.CosMaxSlope);
                if (LandedPlane != Constants::kIndexNone)
                {
                    Position = Landed;
                    GroundPlane = LandedPlane;
                }
                else
                {
                    GatherAt(Position);
                }
            }
        }

        const bool bOnLedge = GroundPlane == Constants::kIndexNone && LedgeFloor.bHit;
        const bool bNowGrounded = (GroundPlane != Constants::kIndexNone || bOnLedge) && !bJumpedThisStep;
        const b3ShapeId GroundShape = bOnLedge ? LedgeFloor.Shape : (GroundPlane != Constants::kIndexNone ? Gathered.Shapes[GroundPlane] : b3ShapeId{});

        // The landing edge is only visible here, where this step's ground has been resolved against the last one.
        const bool bLanded = bNowGrounded && !bWasGrounded;
        if (bLanded)
        {
            Movement.JumpCount = 0;
        }

        Character.bGrounded = bNowGrounded;

        if (!Character.bGrounded)
        {
            LeaveGround(Character);
        }
        else if (bOnLedge)
        {
            StandOn(Character, LedgeFloor.Shape, LedgeFloor.Point, LedgeFloor.Normal);
        }
        else
        {
            StandOn(Character, GroundShape, Gathered.Points[GroundPlane], Gathered.Planes[GroundPlane].plane.normal);
        }

        // Published now as well, since a character that settles takes no further step to copy it over.
        Movement.bGrounded    = Character.bGrounded;
        Movement.GroundNormal = Character.GroundNormal;
        Movement.GroundEntity = Character.GroundEntity;

        if (bLanded)
        {
            SCharacterLandedEvent& Landed = CharacterPushScratch[ThreadSlot].Landings.EmplaceGetRef();
            Landed.Entity       = Work.Entity;
            Landed.ImpactSpeed  = FallSpeed;
            Landed.GroundNormal = Character.GroundNormal;
            Landed.GroundEntity = Character.GroundEntity;
        }

        // Rest is only safe against things that cannot move on their own; character proxies count as inert because the mover never pushes one.
        bool bRestableContacts = true;

        // How fast each surface leaves along the push, so a body that gives way is followed at its own speed.
        float GivesWay[kMaxMoverPlanes] = {};

        // Push whatever the mover leaned on, so crates and props still respond to being walked into.
        for (int32 i = 0; i < Gathered.WorldCount; ++i)
        {
            const b3BodyId HitBody = b3Shape_GetBody(Gathered.Shapes[i]);
            if (!b3Body_IsValid(HitBody))
            {
                continue;
            }

            const b3BodyType HitType = b3Body_GetType(HitBody);
            if (HitType != b3_staticBody && !Box3DUtils::IsCharacterProxyUserData(b3Shape_GetUserData(Gathered.Shapes[i])))
            {
                bRestableContacts = false;
            }

            if (HitType != b3_dynamicBody)
            {
                continue;
            }

            const b3Vec3 Normal = b3Neg(Gathered.Planes[i].plane.normal);
            const b3Vec3 Point = Gathered.Points[i];

            const float InvMassB = b3Body_GetInverseMass(HitBody);
            const b3Matrix3 InvInertiaB = b3Body_GetWorldInverseRotationalInertia(HitBody);

            const float InvMassCharacter = Character.Mass > 0.0f ? 1.0f / Character.Mass : 0.0f;
            const b3Vec3 RadiusB = b3SubPos(Point, b3Body_GetWorldCenter(HitBody));
            const b3Vec3 CrossB = b3Cross(RadiusB, Normal);
            const float NormalK = InvMassCharacter + InvMassB + b3Dot(CrossB, b3MulMV(InvInertiaB, CrossB));
            if (NormalK <= 0.0f)
            {
                continue;
            }

            const b3Vec3 VelocityB = b3Add(b3Body_GetLinearVelocity(HitBody), b3Cross(b3Body_GetAngularVelocity(HitBody), RadiusB));
            const float NormalVelocity = b3Dot(b3Sub(VelocityB, Box3DUtils::ToB3Vec3(Character.Velocity)), Normal);

            float Impulse = Math::Max(-NormalVelocity / NormalK, 0.0f);
            Impulse = Math::Min(Impulse, Character.MaxStrength * FixedDt);

            CharacterPushScratch[ThreadSlot].Pushes.Emplace(HitBody, b3MulSV(Impulse, Normal), Point);
            GivesWay[i] = Math::Max(b3Dot(VelocityB, Normal) + Impulse * (NormalK - InvMassCharacter), 0.0f);
        }

        // Stepping up, settling and pushing out of the floor move the capsule outside the solves, so the neighbor bounds hold once more here.
        if (!Work.bProxyCharacterContacts && Character.bCollideWithCharacters)
        {
            // A push out of the world can carry the capsule past the reach its neighbors were gathered for.
            const b3Vec3 Moved = b3SubPos(Position, StartPosition);
            const float MovedFlat = b3Length(b3Vec3{ Moved.x, 0.0f, Moved.z });
            if (MovedFlat > Math::Max(b3Length(Desired), CharacterContacts[Work.ContactIndex].Reach))
            {
                GatherCharacterPlanes(Work, MovedFlat, Neighbors, ThreadSlot);
            }

            b3Pos Bounded = Position;
            for (int32 i = 0; i < Neighbors.Count; ++i)
            {
                const float Separation = b3Dot(Neighbors.Normals[i], b3SubPos(Bounded, StartPosition)) + Neighbors.Allowed[i];
                if (Separation < 0.0f)
                {
                    Bounded = b3Add(Bounded, b3MulSV(-Separation, Neighbors.Normals[i]));
                }
            }

            // Cast rather than placed, so the world still wins and an overlap it leaves parts on the next step.
            b3Vec3 Correction = b3SubPos(Bounded, Position);
            if (Character.bGrounded)
            {
                // Along the floor, so a shove on a slope neither lifts the capsule off it nor buries it.
                const b3Vec3 Up = Box3DUtils::ToB3Vec3(Character.GroundNormal);
                Correction = b3MulSub(Correction, b3Dot(Correction, Up), Up);
            }
            if (b3LengthSquared(Correction) > 0.0f)
            {
                const float Fraction = bOnOpenGround && IsOverOpenGround(Character, b3Add(Position, Correction))
                    ? 1.0f
                    : b3World_CastMover(WorldId, Position, &Mover, Correction, Filter, &MoverCastFilter, &Gathered);
                Position = b3Add(Position, b3MulSV(Fraction, Correction));
            }
        }

        Character.Position = Box3DUtils::FromB3Vec3(Position);
        KeepGroundSpot(Character);

        if (bMayReuseGround && !bOnOpenGround && GroundPlane != Constants::kIndexNone && bNowGrounded && CharacterStepCounter >= Character.OpenGroundStep)
        {
            LookForOpenGround(Character, Gathered, Position, GroundShape, Gathered.Points[GroundPlane], Gathered.Planes[GroundPlane].plane.normal, CharacterStepCounter);
        }

        // Only a plane that pushes clips, so the solve moves by the velocity and every surface it runs into pushes at once.
        b3SolvePlanes(b3MulSV(FixedDt, Box3DUtils::ToB3Vec3(Character.Velocity)), Gathered.Planes, Gathered.Count);

        // Without this, velocity accumulates every frame the mover is pressed against a surface.
        b3Vec3 Kept = Box3DUtils::ToB3Vec3(Character.Velocity);
        for (int32 i = 0; i < Gathered.Count; ++i)
        {
            // Only a wall may take speed away, or clipping against a walkable floor slows a character on a ramp below its authored speed.
            const b3CollisionPlane& Wall = Gathered.Planes[i];
            if (Wall.push > 0.0f && Wall.plane.normal.y < Character.CosMaxSlope)
            {
                Kept = b3MulAdd(Kept, Math::Max(-b3Dot(Kept, Wall.plane.normal) - GivesWay[i], 0.0f), Wall.plane.normal);
            }
        }
        Character.Velocity = Box3DUtils::FromB3Vec3(Kept);
        Movement.Velocity = Character.Velocity;

        const bool bSettled = Character.bGrounded
            && bRestableContacts
            && !bHasMovementInput
            && Math::LengthSquared(Character.Velocity) < kRestSpeedSq
            && Math::LengthSquared(Character.GroundVelocity) < kRestSpeedSq
            && Character.LastSlide == FVector3(0.0f)
            && b3LengthSquared(b3Sub(Position, StartPosition)) < kMoveTolerance * kMoveTolerance;

        if (!bSettled)
        {
            return;
        }

        // Only static ground rests, since a platform or another character can move out from under the capsule without any signal the wake check sees.
        const b3BodyId GroundBody = b3Shape_GetBody(GroundShape);
        if (!b3Body_IsValid(GroundBody) || b3Body_GetType(GroundBody) != b3_staticBody)
        {
            return;
        }

        Character.Velocity = FVector3(0.0f);
        Movement.Velocity = FVector3(0.0f);

        Character.bResting = true;
        Character.RestGroundBody = GroundBody;
        Character.RestLookYaw = Movement.PendingLookYaw;
    }
}
