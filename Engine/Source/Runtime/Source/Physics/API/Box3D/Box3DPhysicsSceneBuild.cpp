#include "RuntimePCH.h"
#include "World/ECS/Registry.h"
#include "Box3DPhysicsScene.h"

#include <box3d/collision.h>

#include "Box3DPhysics.h"
#include "Box3DInternal.h"
#include "Box3DUtils.h"

#include "Containers/Algorithm.h"

#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/AssetTypes/PhysicsMaterial/PhysicsMaterial.h"
#include "Log/Log.h"
#include "Physics/CollisionGen.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/World.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina::Physics
{
    // Row r and column c of the turned grid land on patch sample x = r, z = CountZ - 1 - c.
    TSharedPtr<const FCollisionShape> FBox3DPhysicsContext::CookHeightField(const FHeightFieldDesc& Desc) const
    {
        const int32 CountX = Desc.CountX;
        const int32 CountZ = Desc.CountZ;
        if (CountX < 2 || CountZ < 2 || Desc.Heights.Num() != CountX * CountZ)
        {
            return nullptr;
        }

        TVector<float> Turned(CountX * CountZ);
        float Lo = TNumericLimits<float>::Max();
        float Hi = TNumericLimits<float>::Lowest();
        for (int32 Row = 0; Row < CountX; ++Row)
        {
            for (int32 Column = 0; Column < CountZ; ++Column)
            {
                const float H = Desc.Heights[(CountZ - 1 - Column) * CountX + Row];
                Turned[Row * CountZ + Column] = H;
                Lo = Math::Min(Lo, H);
                Hi = Math::Max(Hi, H);
            }
        }

        b3HeightFieldDef Def = b3HeightFieldDef{};
        Def.heights = Turned.GetData();
        Def.countX  = CountZ;
        Def.countZ  = CountX;
        Def.scale   = b3Vec3{ Desc.Spacing, 1.0f, Desc.Spacing };
        Def.globalMinimumHeight = Math::Min(Desc.MinHeight, Lo);
        Def.globalMaximumHeight = Math::Max(Math::Max(Desc.MaxHeight, Hi), Def.globalMinimumHeight + B3_LINEAR_SLOP);

        TSharedPtr<FBox3DCollisionShape> Shape = MakeShared<FBox3DCollisionShape>();
        Shape->HeightField.Reset(b3CreateHeightField(&Def));
        if (!Shape->HeightField)
        {
            return nullptr;
        }
        Shape->LocalMin = FVector3(0.0f, Lo, 0.0f);
        Shape->LocalMax = FVector3(float(CountX - 1) * Desc.Spacing, Hi, float(CountZ - 1) * Desc.Spacing);
        return Shape;
    }

    CStaticMesh* FBox3DPhysicsScene::ResolveColliderMesh(const ECS::FRegistry& Registry, ECS::FEntity Entity, const SMeshColliderComponent& Collider)
    {
        if (CStaticMesh* Mesh = Collider.Mesh.Get())
        {
            return Mesh;
        }
        const SStaticMeshComponent* StaticMesh = Registry.TryGet<ECS::Read<SStaticMeshComponent>>(Entity);
        return StaticMesh ? StaticMesh->StaticMesh.Get() : nullptr;
    }

    EBodyBuildStatus FBox3DPhysicsScene::TryBuildRigidBody(ECS::FRegistry& Registry, ECS::FEntity Entity, FRigidBodyBuildResult& Out)
    {
        // No zone, since this runs per body across all workers and the zone would cost more than the work.

        Out.Shapes.Reset();
        Out.OwnedHulls.Reset();
        Out.TriangleMaterials.Reset();
        Out.Geometry = {};

        const SRigidBodyComponent* RigidBody = Registry.TryGet<ECS::Read<SRigidBodyComponent>>(Entity);
        if (RigidBody == nullptr)
        {
            return EBodyBuildStatus::Error;
        }

        if (FindEntityBody(Entity) != InvalidBodyHandle)
        {
            return EBodyBuildStatus::AlreadyExists;
        }

        if (!Registry.HasAll<STransformComponent>(Entity))
        {
            return EBodyBuildStatus::Defer;
        }

        FVector3 ColliderTranslationOffset(0.0f);
        FVector3 ColliderRotationOffset(0.0f);
        bool bMustBeStatic = false;
        // Terrain draws, sculpts, navigates and scatters axis aligned, so its collision ignores the entity's turn too.
        bool bColliderIsTrigger = false;
        const CPhysicsMaterial* ResolvedMaterial = nullptr;

        // A body lives in world space, so a parented entity is placed and sized by its world transform.
        const FTransform BodyPose = ECS::Utils::ComputeWorldTransform(Registry, Entity);
        const FVector3 Scale = BodyPose.GetScale();
        const float UniformScale = Math::Max(Scale.x, Math::Max(Scale.y, Scale.z));
        if (!Box3DUtils::IsSafePose(BodyPose.GetLocation(), BodyPose.GetRotation()) || !Box3DUtils::IsWithin(Scale, Box3DUtils::MaxSafeCoordinate))
        {
            LOG_ERROR("Entity {} has a NaN, infinite or out of range transform, so its rigid body is not created", Entity.Value);
            return EBodyBuildStatus::Error;
        }

        if (const SBoxColliderComponent* BC = Registry.TryGet<ECS::Read<SBoxColliderComponent>>(Entity))
        {
            ColliderTranslationOffset = BC->TranslationOffset;
            ColliderRotationOffset = BC->RotationOffset;
            bColliderIsTrigger = BC->bIsTrigger;
            ResolvedMaterial = BC->PhysicsMaterial.Get();

            const FVector3 HalfExtent = BC->HalfExtent * Scale;
            constexpr float MinHalfExtent = 1.0e-4f;
            if (HalfExtent.x < MinHalfExtent || HalfExtent.y < MinHalfExtent || HalfExtent.z < MinHalfExtent)
            {
                LOG_ERROR("Failed to create BoxCollider shape for Entity: {}", (Entity).Value);
                return EBodyBuildStatus::Error;
            }
            if (!Out.BoxHull)
            {
                Out.BoxHull = MakeUnique<b3BoxHull>();
            }
            *Out.BoxHull = b3MakeBoxHull(HalfExtent.x, HalfExtent.y, HalfExtent.z);
            Out.Shapes.Add(MakeHullShape(&Out.BoxHull->base, FVector3(0.0f), FQuat::Identity()));
        }
        else if (const SSphereColliderComponent* SC = Registry.TryGet<ECS::Read<SSphereColliderComponent>>(Entity))
        {
            ColliderTranslationOffset = SC->TranslationOffset;
            bColliderIsTrigger = SC->bIsTrigger;
            ResolvedMaterial = SC->PhysicsMaterial.Get();

            Out.Shapes.Add(MakeSphereShape(FVector3(0.0f), SC->Radius * UniformScale));
        }
        else if (const SCapsuleColliderComponent* CC = Registry.TryGet<ECS::Read<SCapsuleColliderComponent>>(Entity))
        {
            ColliderTranslationOffset = CC->TranslationOffset;
            ColliderRotationOffset = CC->RotationOffset;
            bColliderIsTrigger = CC->bIsTrigger;
            ResolvedMaterial = CC->PhysicsMaterial.Get();

            Out.Shapes.Add(MakeCapsuleShape(FVector3(0.0f), FQuat::Identity(), CC->Radius * UniformScale, CC->HalfHeight * UniformScale));
        }
        else if (const SCylinderColliderComponent* CyC = Registry.TryGet<ECS::Read<SCylinderColliderComponent>>(Entity))
        {
            ColliderTranslationOffset = CyC->TranslationOffset;
            ColliderRotationOffset = CyC->RotationOffset;
            bColliderIsTrigger = CyC->bIsTrigger;
            ResolvedMaterial = CyC->PhysicsMaterial.Get();

            // A cylinder hull keeps its shape under a squashed scale, so it follows the mesh and navmesh rather than the largest axis.
            const b3HullData* Hull = GetOrCreateCylinderHull(CyC->Radius * Math::Max(Scale.x, Scale.z), CyC->HalfHeight * Scale.y);
            if (Hull == nullptr)
            {
                LOG_ERROR("Failed to create CylinderCollider shape for Entity: {}", (Entity).Value);
                return EBodyBuildStatus::Error;
            }
            Out.Shapes.Add(MakeHullShape(Hull, FVector3(0.0f), FQuat::Identity()));
        }
        else if (const STaperedCapsuleColliderComponent* TCC = Registry.TryGet<ECS::Read<STaperedCapsuleColliderComponent>>(Entity))
        {
            ColliderTranslationOffset = TCC->TranslationOffset;
            ColliderRotationOffset = TCC->RotationOffset;
            bColliderIsTrigger = TCC->bIsTrigger;
            ResolvedMaterial = TCC->PhysicsMaterial.Get();

            LOG_WARN_ONCE("Tapered capsule colliders are approximated by a cone hull under Box3D; the rounded caps are lost.");

            const b3HullData* Hull = GetOrCreateTaperedCylinderHull(TCC->HalfHeight * UniformScale, TCC->TopRadius * UniformScale, TCC->BottomRadius * UniformScale);
            if (Hull == nullptr)
            {
                LOG_ERROR("Failed to create TaperedCapsuleCollider shape for Entity: {}", (Entity).Value);
                return EBodyBuildStatus::Error;
            }
            Out.Shapes.Add(MakeHullShape(Hull, FVector3(0.0f), FQuat::Identity()));
        }
        else if (const STaperedCylinderColliderComponent* TCyC = Registry.TryGet<ECS::Read<STaperedCylinderColliderComponent>>(Entity))
        {
            ColliderTranslationOffset = TCyC->TranslationOffset;
            ColliderRotationOffset = TCyC->RotationOffset;
            bColliderIsTrigger = TCyC->bIsTrigger;
            ResolvedMaterial = TCyC->PhysicsMaterial.Get();

            const b3HullData* Hull = GetOrCreateTaperedCylinderHull(TCyC->HalfHeight * UniformScale, TCyC->TopRadius * UniformScale, TCyC->BottomRadius * UniformScale);
            if (Hull == nullptr)
            {
                LOG_ERROR("Failed to create TaperedCylinderCollider shape for Entity: {}", (Entity).Value);
                return EBodyBuildStatus::Error;
            }
            Out.Shapes.Add(MakeHullShape(Hull, FVector3(0.0f), FQuat::Identity()));
        }
        else if (const SPlaneColliderComponent* PC = Registry.TryGet<ECS::Read<SPlaneColliderComponent>>(Entity))
        {
            bColliderIsTrigger = PC->bIsTrigger;
            ResolvedMaterial = PC->PhysicsMaterial.Get();

            // Box3D has no plane primitive, so the ground becomes a wide, thin static box.
            const float Extent = Math::Max(PC->HalfExtent, 1.0f);
            constexpr float PlaneThickness = 0.05f;
            const b3HullData* Hull = GetOrCreateBoxHull(FVector3(Extent, PlaneThickness, Extent));
            if (Hull == nullptr)
            {
                LOG_ERROR("Failed to create PlaneCollider shape for Entity: {}", (Entity).Value);
                return EBodyBuildStatus::Error;
            }
            Out.Shapes.Add(MakeHullShape(Hull, FVector3(0.0f, -PlaneThickness, 0.0f), FQuat::Identity()));
            bMustBeStatic = true;
        }
        else if (const SCompoundColliderComponent* CompC = Registry.TryGet<ECS::Read<SCompoundColliderComponent>>(Entity))
        {
            bColliderIsTrigger = CompC->bIsTrigger;
            ResolvedMaterial = CompC->PhysicsMaterial.Get();

            if (!BuildCompoundShapes(*CompC, Scale, Out.Shapes))
            {
                LOG_ERROR("Failed to create CompoundCollider shape for Entity: {}", (Entity).Value);
                return EBodyBuildStatus::Error;
            }
        }
        else if (const SMeshColliderComponent* MC = Registry.TryGet<ECS::Read<SMeshColliderComponent>>(Entity))
        {
            ColliderTranslationOffset = MC->TranslationOffset;
            ColliderRotationOffset = MC->RotationOffset;
            bColliderIsTrigger = MC->bIsTrigger;
            ResolvedMaterial = MC->PhysicsMaterial.Get();

            CStaticMesh* Mesh = ResolveColliderMesh(Registry, Entity, *MC);
            // Authored collision needs no render geometry, so a fracture piece builds the step it spawns.
            const SMeshCollision* Collision = Mesh != nullptr ? Mesh->GetCollision() : nullptr;
            if (Mesh == nullptr || Mesh->HasAnyFlag(OF_NeedsLoad) || (Collision == nullptr && !Mesh->HasPublishedMeshlets()))
            {
                return EBodyBuildStatus::Defer;
            }

            if (Collision != nullptr)
            {
                if (ResolvedMaterial == nullptr)
                {
                    ResolvedMaterial = Collision->PhysicsMaterial.Get();
                }
                if (!BuildMeshCollision(*Collision, Scale, Out))
                {
                    LOG_ERROR("Failed to build the mesh collision of the MeshCollider on Entity: {}", (Entity).Value);
                    return EBodyBuildStatus::Error;
                }
            }
            else if (MC->bConvex)
            {
                const b3HullData* Hull = GetOrCreateMeshHull(Mesh);
                if (Hull == nullptr)
                {
                    LOG_ERROR("Failed to create convex MeshCollider shape for Entity: {}", (Entity).Value);
                    return EBodyBuildStatus::Error;
                }

                FPendingShape Shape = MakeHullShape(Hull, FVector3(0.0f), FQuat::Identity());
                Shape.Scale = Box3DUtils::ToB3Vec3(Scale);
                Out.Shapes.Add(Shape);
            }
            else
            {
                const b3MeshData* MeshData = GetOrCreateTriangleMesh(Mesh);
                if (MeshData == nullptr)
                {
                    LOG_ERROR("Failed to create MeshCollider shape for Entity: {}", (Entity).Value);
                    return EBodyBuildStatus::Error;
                }

                FPendingShape Shape;
                Shape.Type = b3_meshShape;
                Shape.Mesh = MeshData;
                Shape.Scale = Box3DUtils::ToB3Vec3(Scale);
                Out.Shapes.Add(Shape);
            }
            bMustBeStatic = CollisionGen::IsConcaveMeshCollider(*Mesh, MC->bConvex);
        }
        else if (const SDynamicMeshColliderComponent* DMC = Registry.TryGet<ECS::Read<SDynamicMeshColliderComponent>>(Entity))
        {
            bColliderIsTrigger = DMC->bIsTrigger;
            ResolvedMaterial = DMC->PhysicsMaterial.Get();

            // The landing cook queues this entity again.
            if (!DMC->Shape)
            {
                return EBodyBuildStatus::NoCollider;
            }

            const FBox3DCollisionShape& Cooked = static_cast<const FBox3DCollisionShape&>(*DMC->Shape);
            if (Cooked.bConvex != DMC->bConvex)
            {
                LOG_WARN_ONCE("Dynamic mesh collider on Entity {} changed bConvex after its cook, so it keeps its old shape until it is committed again", Entity.Value);
            }

            FPendingShape Shape;
            if (Cooked.Hull)
            {
                Shape = MakeHullShape(Cooked.Hull.Get(), FVector3(0.0f), FQuat::Identity());
            }
            else
            {
                Shape.Type = b3_meshShape;
                Shape.Mesh = Cooked.Mesh.Get();
                bMustBeStatic = true;
            }
            Shape.Scale = Box3DUtils::ToB3Vec3(Scale);
            Out.Shapes.Add(Shape);
            Out.Geometry.Shape = DMC->Shape;
        }
        else
        {
            return EBodyBuildStatus::NoCollider;
        }

        EBodyType BodyType = RigidBody->BodyType;
        if (bMustBeStatic && BodyType == EBodyType::Dynamic)
        {
            LOG_WARN("Collider on Entity {} is concave; forcing motion type to Static.", (Entity).Value);
            BodyType = EBodyType::Static;
        }

        // Folding the collider offset into each shape here costs nothing at run time.
        const bool bHasColliderOffset = Math::LengthSquared(ColliderTranslationOffset) > Math::kSmallNumber
                                     || Math::LengthSquared(ColliderRotationOffset) > Math::kSmallNumber;
        if (bHasColliderOffset)
        {
            // In the entity's scaled local space, like the shape sizes above and the navmesh's reading of the same offset.
            const FQuat OffsetRotation(ColliderRotationOffset);
            const b3Transform Offset = Box3DUtils::ToB3Transform(ColliderTranslationOffset * Scale, OffsetRotation);

            for (FPendingShape& Shape : Out.Shapes)
            {
                switch (Shape.Type)
                {
                    case b3_sphereShape:
                        Shape.Sphere.center = b3TransformPoint(Offset, Shape.Sphere.center);
                        break;
                    case b3_capsuleShape:
                        Shape.Capsule.center1 = b3TransformPoint(Offset, Shape.Capsule.center1);
                        Shape.Capsule.center2 = b3TransformPoint(Offset, Shape.Capsule.center2);
                        break;
                    default:
                        Shape.Transform = b3MulTransforms(Offset, Shape.Transform);
                        break;
                }
            }
        }

        const FVector3 Position = BodyPose.GetLocation();
        const FQuat Rotation = BodyPose.GetRotation();

        Out.BodyDef = b3DefaultBodyDef();
        Out.BodyDef.type = Box3DUtils::ToBox3DBodyType(BodyType);
        Out.BodyDef.position = Box3DUtils::ToB3Vec3(Position);
        Out.BodyDef.rotation = Box3DUtils::ToB3Quat(Rotation);
        Out.BodyDef.linearDamping = RigidBody->LinearDamping;
        Out.BodyDef.angularDamping = RigidBody->AngularDamping;
        Out.BodyDef.gravityScale = RigidBody->bUseGravity ? 1.0f : 0.0f;
        Out.BodyDef.enableSleep = RigidBody->bAllowSleeping;
        Out.BodyDef.isBullet = RigidBody->bUseContinuousCollision;

        // Two locked rotation axes leave one to turn about, which a motion lock joint holds, and a single locked axis has no Box3D form.
        const bool RotationLocks[3] = { RigidBody->bLockRotationX, RigidBody->bLockRotationY, RigidBody->bLockRotationZ };
        const int32 NumRotationLocks = (int32)RotationLocks[0] + (int32)RotationLocks[1] + (int32)RotationLocks[2];
        Out.BodyDef.fixedRotation = NumRotationLocks == 3;
        Out.FreeRotationAxis = NumRotationLocks == 2 ? (!RotationLocks[0] ? 0 : (!RotationLocks[1] ? 1 : 2)) : Constants::kIndexNone;
        Out.bLockLinear[0] = RigidBody->bLockTranslationX;
        Out.bLockLinear[1] = RigidBody->bLockTranslationY;
        Out.bLockLinear[2] = RigidBody->bLockTranslationZ;

        Out.ShapeDef = b3DefaultShapeDef();
        Out.ShapeDef.filter = Box3DUtils::MakeShapeFilter(RigidBody->CollisionProfile);
        Out.ShapeDef.userData = Box3DUtils::PackProfileUserData(RigidBody->CollisionProfile);
        Out.ShapeDef.enableCustomFiltering = Box3DUtils::UsesPermissiveCollisionFilter();
        Out.ShapeDef.isSensor = RigidBody->bIsSensor || bColliderIsTrigger;
        Out.ShapeDef.enableSensorEvents = Out.ShapeDef.isSensor || BodyType != EBodyType::Static;
        Out.ShapeDef.enableContactEvents = true;
        Out.ShapeDef.enableHitEvents = true;

        // Scanning the world on creation is the dominant cost of a bulk static spawn.
        Out.ShapeDef.invokeContactCreation = BodyType != EBodyType::Static;

        if (ResolvedMaterial != nullptr)
        {
            ApplyMaterial(Out.ShapeDef.baseMaterial, *ResolvedMaterial);
        }
        else
        {
            Out.ShapeDef.baseMaterial.friction = RigidBody->FrictionOverride;
            Out.ShapeDef.baseMaterial.restitution = RigidBody->RestitutionOverride;
        }

        if (const SConveyorComponent* Conveyor = Registry.TryGet<ECS::Read<SConveyorComponent>>(Entity))
        {
            Out.SurfaceLinearVelocity = Conveyor->SurfaceVelocity;
            Out.SurfaceAngularVelocity = Conveyor->AngularSurfaceVelocity;
            Out.ShapeDef.baseMaterial.tangentVelocity = Box3DUtils::ToB3Vec3(Conveyor->SurfaceVelocity);
        }

        if (Out.Geometry.Shape)
        {
            for (const FName& Surface : static_cast<const FBox3DCollisionShape&>(*Out.Geometry.Shape).Surfaces)
            {
                Out.TriangleMaterials.Add(Out.ShapeDef.baseMaterial);
                Out.TriangleMaterials.Last().userMaterialId = WithSurface(Out.ShapeDef.baseMaterial.userMaterialId, Surface);
            }
        }

        ReadAuthoredMass(*RigidBody, Scale, Out);
        Out.LastBodyPosition = Position;
        Out.LastBodyRotation = Rotation;

        return EBodyBuildStatus::Success;
    }

    bool FBox3DPhysicsScene::HasBodyCapacity(uint32 Count)
    {
        // Character proxies are left out, since a crowd past the cap would otherwise refuse the ground it walks on.
        const uint32 Bodies  = GetBodyCount();
        const uint32 Proxies = Math::Min(Bodies, (uint32)CharacterBodies.Num());
        if (Bodies - Proxies + Count <= MaxBodies)
        {
            return true;
        }
        if (!bWarnedBodyCap)
        {
            bWarnedBodyCap = true;
            LOG_WARN("[Box3D] Physics body cap of {} reached, so new bodies are not created. Raise World Settings > Physics > MaxPhysicsBodies.", MaxBodies);
        }
        return false;
    }

    uint32 FBox3DPhysicsScene::CommitRigidBody(ECS::FEntity Entity, FRigidBodyBuildResult& Build)
    {
        LUMINA_PROFILE_SCOPE();

        if (!HasBodyCapacity(1))
        {
            return InvalidBodyHandle;
        }

        const b3BodyId BodyId = b3CreateBody(WorldId, &Build.BodyDef);
        if (!b3Body_IsValid(BodyId))
        {
            return InvalidBodyHandle;
        }

        const uint32 Handle = RegisterBody(BodyId);
        b3Body_SetUserData(BodyId, PackBodyUserData(Entity, Handle));

        // Mass is derived once after every shape lands rather than re-integrated on each attach.
        Build.ShapeDef.updateBodyMass = false;
        Build.ShapeDef.materials      = Build.TriangleMaterials.GetData();
        Build.ShapeDef.materialCount  = Build.TriangleMaterials.Num();

        for (const FPendingShape& Shape : Build.Shapes)
        {
            switch (Shape.Type)
            {
                case b3_sphereShape:
                    b3CreateSphereShape(BodyId, &Build.ShapeDef, &Shape.Sphere);
                    break;
                case b3_capsuleShape:
                    b3CreateCapsuleShape(BodyId, &Build.ShapeDef, &Shape.Capsule);
                    break;
                case b3_hullShape:
                    // The transformed path clones and rebakes the hull per body, which an unplaced hull does not need.
                    if (IsIdentityPlacement(Shape.Transform, Shape.Scale))
                    {
                        b3CreateHullShape(BodyId, &Build.ShapeDef, Shape.Hull);
                    }
                    else
                    {
                        b3CreateTransformedHullShape(BodyId, &Build.ShapeDef, Shape.Hull, Shape.Transform, Shape.Scale);
                    }
                    break;
                case b3_meshShape:
                    b3CreateMeshShape(BodyId, &Build.ShapeDef, Shape.Mesh, Shape.Scale);
                    break;
                default:
                    break;
            }
        }

        b3Body_ApplyMassFromShapes(BodyId);

        if (Build.BodyDef.type == b3_dynamicBody)
        {
            ApplyAuthoredMass(BodyId, Build);
        }

        const bool bLocksMotion = Build.bLockLinear[0] || Build.bLockLinear[1] || Build.bLockLinear[2] || Build.FreeRotationAxis != Constants::kIndexNone;
        if (Build.BodyDef.type == b3_dynamicBody && bLocksMotion)
        {
            LockBodyMotion(BodyId, Build);
        }

        AdoptBodyGeometry(Handle, Build);

        if (World->GetEntityRegistry().IsDisabled(Entity))
        {
            b3Body_Disable(BodyId);
        }
        return Handle;
    }

    void FBox3DPhysicsScene::ReadAuthoredMass(const SRigidBodyComponent& RigidBody, const FVector3& Scale, FRigidBodyBuildResult& Out)
    {
        Out.bOverrideMass      = RigidBody.bOverrideMass || RigidBody.bOverrideInertia;
        Out.bOverrideInertia   = RigidBody.bOverrideInertia;
        Out.CenterOfMassOffset = RigidBody.CenterOfMassOffset * Scale;
        Out.InertiaTensor      = RigidBody.InertiaTensor;
        Out.ComputedMass       = RigidBody.Mass;
    }

    void FBox3DPhysicsScene::ApplyAuthoredMass(b3BodyId BodyId, const FRigidBodyBuildResult& Build)
    {
        const bool bShiftCenterOfMass = Math::LengthSquared(Build.CenterOfMassOffset) > Math::kSmallNumber;
        if (!Build.bOverrideMass && !bShiftCenterOfMass)
        {
            return;
        }

        b3MassData MassData = b3Body_GetMassData(BodyId);
        MassData.center = b3Add(MassData.center, Box3DUtils::ToB3Vec3(Build.CenterOfMassOffset));

        if (Build.bOverrideInertia)
        {
            MassData.inertia = b3Matrix3{
                b3Vec3{ Build.InertiaTensor.x, 0.0f, 0.0f },
                b3Vec3{ 0.0f, Build.InertiaTensor.y, 0.0f },
                b3Vec3{ 0.0f, 0.0f, Build.InertiaTensor.z } };
        }
        else if (Build.bOverrideMass)
        {
            // Keeps the shape-derived inertia distribution and rescales it onto the authored mass.
            const float Ratio = MassData.mass > 0.0f ? Build.ComputedMass / MassData.mass : 1.0f;
            MassData.inertia.cx = b3MulSV(Ratio, MassData.inertia.cx);
            MassData.inertia.cy = b3MulSV(Ratio, MassData.inertia.cy);
            MassData.inertia.cz = b3MulSV(Ratio, MassData.inertia.cz);
        }

        if (Build.bOverrideMass)
        {
            MassData.mass = Build.ComputedMass;
        }
        b3Body_SetMassData(BodyId, MassData);
    }

    void FBox3DPhysicsScene::AdoptBodyGeometry(uint32 Handle, FRigidBodyBuildResult& Build)
    {
        Build.OwnedHulls.Reset();
        if (Build.Geometry.Mesh || Build.Geometry.Shape)
        {
            BodyGeometry.Add(Handle, Move(Build.Geometry));
        }
    }

    void FBox3DCollisionShape::ForEachTriangle(TFunctionRef<void(const FVector3&, const FVector3&, const FVector3&)> Func) const
    {
        if (Mesh)
        {
            const b3Vec3*         Vertices  = b3GetMeshVertices(Mesh.Get());
            const b3MeshTriangle* Triangles = b3GetMeshTriangles(Mesh.Get());
            for (int32 i = 0; i < Mesh->triangleCount; ++i)
            {
                const b3MeshTriangle& T = Triangles[i];
                Func(Box3DUtils::FromB3Vec3(Vertices[T.index1]), Box3DUtils::FromB3Vec3(Vertices[T.index2]), Box3DUtils::FromB3Vec3(Vertices[T.index3]));
            }
            return;
        }

        if (!Hull)
        {
            return;
        }

        const b3Vec3*         Points = b3GetHullPoints(Hull.Get());
        const b3HullHalfEdge* Edges  = b3GetHullEdges(Hull.Get());
        const b3HullFace*     Faces  = b3GetHullFaces(Hull.Get());
        for (int32 f = 0; f < Hull->faceCount; ++f)
        {
            const uint8   First = Faces[f].edge;
            const FVector3 Apex = Box3DUtils::FromB3Vec3(Points[Edges[First].origin]);
            for (uint8 e = Edges[First].next; Edges[e].next != First; e = Edges[e].next)
            {
                Func(Apex, Box3DUtils::FromB3Vec3(Points[Edges[e].origin]), Box3DUtils::FromB3Vec3(Points[Edges[Edges[e].next].origin]));
            }
        }
    }

    void FBox3DPhysicsScene::RunDynamicMeshCook(FDynamicMeshCook& Cook)
    {
        LUMINA_PROFILE_SCOPE();

        // Freed when the cook ends, whatever it built.
        const TSharedPtr<FDynamicMeshCollisionInput> Input = Move(Cook.Input);
        TVector<FVector3>& Positions = Input->Positions;
        TVector<uint32>&   Indices   = Input->Indices;

        const uint32 VertexCount = (uint32)Positions.Num();
        const bool bIndicesValid = Algo::AllOf(Indices, [VertexCount](uint32 Index) { return Index < VertexCount; });
        if (VertexCount == 0 || !bIndicesValid || (!Cook.bConvex && Indices.Num() < 3))
        {
            Cook.bFailed = VertexCount != 0;
            Cook.bDone.store(true, std::memory_order_release);
            return;
        }

        static_assert(sizeof(FVector3) == sizeof(b3Vec3));
        b3Vec3* Points = reinterpret_cast<b3Vec3*>(Positions.GetData());

        TSharedPtr<FBox3DCollisionShape> Shape = MakeShared<FBox3DCollisionShape>();
        Shape->bConvex = Cook.bConvex;
        if (Cook.bConvex)
        {
            Shape->Hull.Reset(Box3DUtils::CreateHull(Points, (int32)VertexCount));
        }
        else
        {
            b3MeshDef Def = b3MeshDef{};
            Def.vertices      = Points;
            Def.vertexCount   = (int32)VertexCount;
            Def.indices       = reinterpret_cast<int32*>(Indices.GetData());
            Def.triangleCount = Indices.Num() / 3;
            Def.weldVertices  = true;
            Def.identifyEdges = true;
            if (Input->TriangleSurfaces.Num() == Def.triangleCount && Algo::AllOf(Input->TriangleSurfaces, [&Input](uint8 Surface) { return Surface < Input->Surfaces.Num(); }))
            {
                Def.materialIndices = Input->TriangleSurfaces.GetData();
                Shape->Surfaces     = Move(Input->Surfaces);
            }
            Shape->Mesh.Reset(b3CreateMesh(&Def, nullptr, 0));
        }

        if (Shape->Hull || Shape->Mesh)
        {
            Shape->LocalMin = Positions[0];
            Shape->LocalMax = Positions[0];
            for (const FVector3& P : Positions)
            {
                Shape->LocalMin = Math::Min(Shape->LocalMin, P);
                Shape->LocalMax = Math::Max(Shape->LocalMax, P);
            }
            Cook.Shape = Move(Shape);
        }
        Cook.bFailed = !Cook.Shape;
        Cook.bDone.store(true, std::memory_order_release);
    }

    void FBox3DPhysicsScene::CookDynamicMeshColliders(ECS::FRegistry& Registry)
    {
        LUMINA_PROFILE_SCOPE();

        TVector<FDynamicMeshCook*> InlineCooks;
        for (auto [Entity, Collider] : Registry.View<SDynamicMeshColliderComponent>().Each())
        {
            TSharedPtr<FDynamicMeshCollisionInput> Input = Collider.TakeNewTriangles();
            if (!Input)
            {
                continue;
            }

            TSharedPtr<FDynamicMeshCook> Cook = MakeShared<FDynamicMeshCook>();
            Cook->bConvex = Collider.bConvex;
            Cook->Input   = Move(Input);
            DynamicMeshCooks[Entity] = Cook;

            if (bCookDynamicMeshesInline)
            {
                InlineCooks.Add(Cook.Get());
                continue;
            }

            Jobs::Spawn(Jobs::EJobPriority::Background, [](TSharedPtr<FDynamicMeshCook> Pending) -> Jobs::TTask<void>
            {
                RunDynamicMeshCook(*Pending);
                co_return;
            }, Move(Cook));
        }

        Jobs::ParallelFor((uint32)InlineCooks.Num(), [&InlineCooks](uint32 Index)
        {
            RunDynamicMeshCook(*InlineCooks[Index]);
        });

        DynamicMeshCooks.RemoveAll([&](const auto& Pair)
        {
            FDynamicMeshCook& Cook = *Pair.Value;
            if (!Cook.bDone.load(std::memory_order_acquire))
            {
                return false;
            }

            if (!Registry.HasAll<SDynamicMeshColliderComponent>(Pair.Key))
            {
                return true;
            }

            if (Cook.bFailed)
            {
                LOG_WARN("Dynamic mesh collider on Entity {} committed triangles no shape could be cooked from, so it has no collision", Pair.Key.Value);
            }
            // OnUpdate rebuilds the body and rebakes the navmesh under it.
            Registry.Patch<SDynamicMeshColliderComponent>(Pair.Key, [&](SDynamicMeshColliderComponent& Collider) { Collider.Shape = Move(Cook.Shape); });
            return true;
        });
    }
}
