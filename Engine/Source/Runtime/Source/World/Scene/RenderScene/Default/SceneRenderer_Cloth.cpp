#include "RuntimePCH.h"
#include "SceneRendererInternal.h"
#include "ClothSimulation.h"

#include "Animation/Pose.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/PhysicsAsset/PhysicsAsset.h"
#include "Physics/PhysicsScene.h"
#include "Renderer/ShaderLibrary.h"
#include "Renderer/SkeletonResource.h"
#include "World/Subsystems/WorldSettings.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        // Cloth out of sight for longer starts over, since the pose it hung from is long gone.
        constexpr uint32 kResumeFrames = 30;
        constexpr uint32 kKeepFrames   = 600;
        constexpr uint32 kSweepFrames  = 64;

        constexpr float kSwitchSeconds = 0.3f;

        // Faster than this the entity was put somewhere else rather than moved.
        constexpr float kTeleportDistance   = 3.0f;
        constexpr float kClothTeleportSpeed = 150.0f;

        // The fastest move and turn, in meters and radians per second, that cloth is left behind by.
        constexpr float kFastestMove = 20.0f;
        constexpr float kFastestTurn = 12.0f;

        // How far past the cloth the ground is taken to reach, and how deep.
        constexpr float kGroundMargin = 10.0f;

        // The part of the draw distance cloth fades out over.
        constexpr float kFadeRange = 0.2f;

        FVector4 AsVector(const FQuat& Q)
        {
            return FVector4(Q.x, Q.y, Q.z, Q.w);
        }

        // Where the instance was last frame seen from where it is now, no farther away than its cloth can follow without tangling.
        FMatrix4 PlacementToFollow(const FMatrix4& Now, const FMatrix4& Before, float DeltaTime)
        {
            float Turned = 0.0f;
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                Turned = Math::Max(Turned, Math::Length(Math::Normalize(FVector3(Before[Axis])) - Math::Normalize(FVector3(Now[Axis]))));
            }
            const float Turn = Math::Min(1.0f, kFastestTurn * DeltaTime / Math::Max(Turned, Math::kSmallNumber));

            FMatrix4 Followed = Now;
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                Followed[Axis] = Math::Lerp(Now[Axis], Before[Axis], Turn);
            }
            const FVector3 Moved = FVector3(Before[3]) - FVector3(Now[3]);
            Followed[3] = FVector4(Moved * Math::Min(1.0f, kFastestMove * DeltaTime / Math::Max(Math::Length(Moved), Math::kSmallNumber)), 1.0f);
            return Followed;
        }

        // Each shape of the mesh's own body where it sits in bind pose, for the GPU to move with its bone.
        void AddBodyColliders(const CSkeletalMesh& Mesh, TVector<FClothCollider>& Out)
        {
            const CPhysicsAsset*     Body     = Mesh.ClothBody.Get();
            const FSkeletonResource* Skeleton = Mesh.Skeleton.IsValid() ? Mesh.Skeleton->GetSkeletonResource() : nullptr;
            if (Body == nullptr || Skeleton == nullptr)
            {
                return;
            }

            int32 Room = CLOTH_MAX_COLLIDERS;
            for (const SPhysicsBodySetup& Setup : Body->Bodies)
            {
                const int32 Bone = Skeleton->FindBoneIndex(Setup.BoneName);
                if (Bone == Constants::kIndexNone || Room-- <= 0)
                {
                    continue;
                }

                FVector3 Position, Scale;
                FQuat    Rotation;
                AnimPose::DecomposeTRS(Skeleton->BindGlobalMatrices[Bone], Position, Rotation, Scale);

                FClothCollider& Collider = Out.EmplaceGetRef();
                Collider.Center     = Position + Rotation * Setup.TranslationOffset;
                Collider.Rotation   = AsVector(Rotation * FQuat(Math::Radians(Setup.RotationOffset)));
                Collider.Bone       = static_cast<uint32>(Bone);
                Collider.Radius     = Setup.Shape == ERagdollBodyShape::Box ? 0.0f : Setup.Radius;
                Collider.HalfExtent = Setup.Shape == ERagdollBodyShape::Box     ? Setup.HalfExtent
                                    : Setup.Shape == ERagdollBodyShape::Capsule ? FVector3(0.0f, Setup.HalfHeight, 0.0f)
                                                                                : FVector3(0.0f);
            }
        }

        // The physics shapes around the cloth, with whatever mesh or terrain lies under it taken as flat ground.
        void AddWorldColliders(CWorld& World, ECS::FEntity Entity, const FVector4& Sphere, const FVector3& Position, const FVector3& Gravity,
                               int32 Room, TVector<FClothCollider>& Out)
        {
            Physics::IPhysicsScene* Scene = World.GetPhysicsScene();
            if (Scene == nullptr || Room <= 0)
            {
                return;
            }

            // Whoever wears it would otherwise push it off with the capsule they walk around in.
            SRayCastSettings Down;
            for (ECS::FEntity Wearer = Entity; Wearer != ECS::NullEntity; Wearer = World.GetParent(Wearer))
            {
                Down.AddIgnoredEntity(Wearer);
            }
            const TSpan<const ECS::FEntity> Ignored(Down.IgnoreEntities.GetData(), Down.IgnoreEntities.Num());

            const FVector3 Center(Sphere);
            const FVector3 Reach(Sphere.w);
            Physics::FRoundedBox Nearby[CLOTH_MAX_COLLIDERS];
            bool bSurface = false;
            const int32 Count = Scene->GatherNearbyShapes(SAABB(Center - Reach, Center + Reach), AllCollisionProfiles, Ignored,
                                                          TSpan<Physics::FRoundedBox>(Nearby, Room), bSurface);
            const auto Add = [&](const Physics::FRoundedBox& Box)
            {
                FClothCollider& Collider = Out.EmplaceGetRef();
                Collider.Center     = Box.Center - Position;
                Collider.Radius     = Box.Radius;
                Collider.Rotation   = AsVector(Box.Rotation);
                Collider.HalfExtent = Box.HalfExtent;
            };
            for (int32 i = 0; i < Count; ++i)
            {
                Add(Nearby[i]);
            }
            if (!bSurface || Count >= Room)
            {
                return;
            }

            const float    Pull = Math::Length(Gravity);
            const FVector3 Fall = Pull > Math::kSmallNumber ? Gravity / Pull : FVector3(0.0f, -1.0f, 0.0f);
            Down.Start = Center;
            Down.End   = Center + Fall * (Sphere.w * 2.0f);
            if (const TOptional<SRayResult> Hit = Scene->CastRay(Down))
            {
                const float Half = Sphere.w + kGroundMargin;
                Add({ Hit->Location - Hit->Normal * Half, 0.0f, Math::RotationBetween(FVector3(0.0f, 1.0f, 0.0f), Hit->Normal), FVector3(Half) });
            }
        }
    }

    FClothRegistry::FState* FClothRegistry::Acquire(ECS::FEntity Entity, RHI::GPUPtr Cloth, uint32 NumParticles)
    {
        FState& State = States.FindOrAdd(Entity);
        if (State.Cloth == Cloth && State.NumParticles == NumParticles && State.Range != FRangeAllocator::kInvalidHandle)
        {
            return &State;
        }

        const bool bNew = State.Range == FRangeAllocator::kInvalidHandle;
        Release(State);
        uint64 First = 0;
        if (!Ranges.Allocate(NumParticles * kCopies, 1, State.Range, First))
        {
            States.Remove(Entity);
            return nullptr;
        }

        State.Cloth        = Cloth;
        State.FirstVertex  = static_cast<uint32>(First);
        State.NumParticles = NumParticles;
        State.Copy         = 0;
        State.Stamp        = 0;
        // Cloth that comes with its mesh is there from the first frame, and only switching it later fades.
        State.Switched     = bNew ? 1.0f : State.Switched;
        NumVertices = Math::Max(NumVertices, State.FirstVertex + NumParticles * kCopies);
        return &State;
    }

    void FClothRegistry::Release(FState& State)
    {
        if (State.Range != FRangeAllocator::kInvalidHandle)
        {
            Ranges.Free(State.Range);
            State.Range = FRangeAllocator::kInvalidHandle;
        }
    }

    void FClothRegistry::ReleaseUnseen(uint32 Frame)
    {
        if (Frame % kSweepFrames != 0u)
        {
            return;
        }
        TInlineVector<ECS::FEntity, 16> Unseen;
        for (auto& [Entity, State] : States)
        {
            if (Frame - State.LastFrame > kKeepFrames)
            {
                Release(State);
                Unseen.Add(Entity);
            }
        }
        for (const ECS::FEntity Entity : Unseen)
        {
            States.Remove(Entity);
        }
        NumVertices = States.IsEmpty() ? 0u : NumVertices;
    }

    void FDefaultSceneRenderer::GatherCloth(TVector<FThreadLocalDrawData>& ThreadLocal)
    {
        FFrameData&     Frame    = *ExtractFrame;
        FClothFrame&    Cloth    = Frame.Geometry.Cloth;
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        Cloth.Reset();

        const SWorldSettingsState* Settings = Registry.Ctx().Find<SWorldSettingsState>();
        Cloth.Gravity   = Settings != nullptr ? Settings->Gravity : FVector3(0.0f);
        Cloth.DeltaTime = Frame.CachedWorldDeltaTime;

        auto Meshes     = Registry.GetStorage<SSkeletalMeshComponent>();
        auto Transforms = Registry.GetStorage<SGlobalTransformComponent>();
        TVector<FBoneTransform>& Arena = Frame.Geometry.BonesData;

        for (FThreadLocalDrawData& Local : ThreadLocal)
        {
            for (const FClothRequest& Request : Local.ClothRequests)
            {
                const FScenePrimitive&           Prim      = ScenePrimitives.GetPrimitives()[Request.Primitive];
                const SSkeletalMeshComponent*    Mesh      = Meshes.TryRead(Prim.Entity);
                const SGlobalTransformComponent* Transform = Transforms.TryRead(Prim.Entity);

                // Written every frame, so a mesh whose cloth stopped goes back to its bones.
                FClothLink Link;
                if (Mesh != nullptr && Transform != nullptr)
                {
                    Link = PlaceCloth(Request, *Mesh, Transform->GetMatrix());
                }
                const uint32 Record = Request.BoneSlice - Prim.GetLeadRecords();
                Memory::Memcpy(&Arena[Record], &Link, sizeof(Link));
                Frame.Geometry.BoneUploadRanges.Emplace(Record, 1u);
            }
        }

        ClothStates.ReleaseUnseen(BoneSliceFrameNumber);
        Cloth.NumVertices = ClothStates.GetNumVertices();
        LUMINA_PROFILE_VALUE("Cloth/Pieces", Cloth.Jobs.Num());
    }

    FClothLink FDefaultSceneRenderer::PlaceCloth(const FClothRequest& Request, const SSkeletalMeshComponent& Component, const FMatrix4& Transform)
    {
        const FScenePrimitive& Prim     = ScenePrimitives.GetPrimitives()[Request.Primitive];
        const CSkeletalMesh*   Mesh     = Component.SkeletalMesh.Get();
        const FMeshResource*   Resource = Mesh != nullptr ? Mesh->TryGetMeshResource() : nullptr;
        if (Resource == nullptr || Resource->MeshBuffers.NumClothParticles == 0u)
        {
            return {};
        }

        const float Farthest = Math::Max(FrameSettings.ClothDistance, 0.0f);
        const float Near     = Math::Saturate((Farthest - Request.ViewDistance) / Math::Max(Farthest * kFadeRange, Math::kSmallNumber));
        FClothRegistry::FState* State = ClothStates.Find(Prim.Entity);
        const bool bWanted = Component.bSimulateCloth && Near > 0.0f;
        if (!bWanted && (State == nullptr || State->Switched <= 0.0f || Near <= 0.0f))
        {
            return {};
        }

        State = ClothStates.Acquire(Prim.Entity, Resource->MeshBuffers.ClothBlock.Gpu, Resource->MeshBuffers.NumClothParticles);
        if (State == nullptr)
        {
            return {};
        }

        FClothFrame& Cloth = ExtractFrame->Geometry.Cloth;
        const float DeltaTime = Cloth.DeltaTime;

        const uint32 Missed   = BoneSliceFrameNumber - State->LastFrame;
        const bool   bRestart = State->Stamp == 0u || State->Resets != Component.ClothResets || Missed > kResumeFrames || State->Switched <= 0.0f;
        const float  Switch   = DeltaTime / kSwitchSeconds;
        State->Switched = Math::Saturate(State->Switched + (Component.bSimulateCloth ? Switch : -Switch));

        const FVector3 Position(Transform[3]);
        const FVector3 Moved = FVector3(State->Transform[3]) - Position;
        const bool bCarried  = bRestart || Missed != 1u || DeltaTime <= 0.0f
                            || Math::Length(Moved) > Math::Max(kTeleportDistance, kClothTeleportSpeed * DeltaTime);

        FMatrix4 LocalToSim = Transform;
        LocalToSim[3] = FVector4(0.0f, 0.0f, 0.0f, 1.0f);
        const FMatrix4 PrevToSim = bCarried ? LocalToSim : PlacementToFollow(Transform, State->Transform, DeltaTime);

        const uint32 PrevCopy = State->Copy;
        State->Copy      = (PrevCopy + 1u) % FClothRegistry::kCopies;
        State->Transform = Transform;
        State->LastFrame = BoneSliceFrameNumber;
        State->Resets    = Component.ClothResets;
        State->Stamp     = bRestart ? ClothStates.MakeStamp() : State->Stamp;

        const uint32 InstanceIndex = static_cast<uint32>(Cloth.Instances.Num());
        FClothInstance& Instance   = Cloth.Instances.EmplaceGetRef();
        Instance.LocalToSim        = PackTransform3x4(LocalToSim);
        Instance.SimToLocal        = PackTransform3x4(Math::Inverse(LocalToSim));
        Instance.PrevToSim         = PackTransform3x4(PrevToSim);
        Instance.RenderPosition    = ExtractFrame->Origin.ToRender(Position);
        Instance.BoneOffset        = Request.BoneSlice;
        Instance.Force             = Component.ClothForce;
        Instance.MeshletHeaderSlot = Prim.MeshletHeaderSlot;
        Instance.PrevVertex        = State->VertexOfCopy(PrevCopy);
        Instance.NextVertex        = State->VertexOfCopy(State->Copy);
        Instance.Cloth             = State->Cloth;
        Instance.Stamp             = State->Stamp;

        bool bHitsWorld = false;
        const TVector<uint8>& Slots = Resource->MeshBuffers.ClothSlots;
        for (int32 Piece = 0; Piece < Slots.Num(); ++Piece)
        {
            const SClothSettings Settings = Mesh->ClothPieces.IsValidIndex(Slots[Piece]) ? Mesh->ClothPieces[Slots[Piece]] : SClothSettings{};
            FClothJob& Job       = Cloth.Jobs.EmplaceGetRef();
            Job.Instance         = InstanceIndex;
            Job.Piece            = static_cast<uint32>(Piece);
            Job.StretchStiffness = Settings.StretchStiffness;
            Job.BendStiffness    = Settings.BendStiffness;
            Job.Damping          = Settings.Damping;
            Job.GravityScale     = Settings.GravityScale;
            Job.WindScale        = Settings.WindScale;
            Job.Inertia          = Settings.Inertia;
            Job.MaxDrift         = Settings.MaxDrift;
            Job.Thickness        = Settings.Thickness;
            Job.Friction         = Settings.Friction;
            Job.Flags            = (Settings.bCollideWithWorld ? CLOTH_JOB_WORLD_COLLISION : 0u) | (Settings.bSelfCollision ? CLOTH_JOB_SELF_COLLISION : 0u);
            bHitsWorld |= Settings.bCollideWithWorld;
        }

        Instance.FirstCollider    = static_cast<uint32>(Cloth.Colliders.Num());
        AddBodyColliders(*Mesh, Cloth.Colliders);
        Instance.NumBodyColliders = static_cast<uint32>(Cloth.Colliders.Num()) - Instance.FirstCollider;
        if (bHitsWorld)
        {
            AddWorldColliders(*World, Prim.Entity, ScenePrimitives.GetBounds()[Request.Primitive], Position, Cloth.Gravity,
                              CLOTH_MAX_COLLIDERS - static_cast<int32>(Instance.NumBodyColliders), Cloth.Colliders);
        }
        Instance.NumColliders     = static_cast<uint32>(Cloth.Colliders.Num()) - Instance.FirstCollider;

        FClothLink Link;
        Link.FirstVertex = Instance.NextVertex;
        Link.Stamp       = Instance.Stamp;
        Link.Cloth       = Instance.Cloth;
        Link.Blend       = Math::SmoothStep(0.0f, 1.0f, Math::Min(State->Switched, Near));
        return Link;
    }

    void FDefaultSceneRenderer::SimulateCloth(RHI::FCmdListH CL, const FFrameData& Frame)
    {
        const FClothFrame& Cloth = Frame.Geometry.Cloth;
        static const FShaderH Shader = FShaderLibrary::Get("ClothSimulate.slang");
        if (Cloth.Jobs.IsEmpty() || !Shader || !ClothVertexBuffer)
        {
            return;
        }

        SCENE_GPU_SCOPE(CL, "Simulate Cloth");

        struct FClothArgs
        {
            RHI::TGPUSpan<FClothJob>      Jobs;
            RHI::TGPUSpan<FClothInstance> Instances;
            RHI::TGPUSpan<FClothCollider> Colliders;
            RHI::TGPUSpan<FClothVertex>   Vertices;
            FVector3                      Gravity;
            float                         DeltaTime;
        } Args;
        static_assert(sizeof(FClothArgs) == 80, "FClothArgs must match ClothSimulate.slang.");

        Args.Jobs      = RHI::CopyTransientArray(Cloth.Jobs.GetData(), Cloth.Jobs.Num());
        Args.Instances = RHI::CopyTransientArray(Cloth.Instances.GetData(), Cloth.Instances.Num());
        if (!Cloth.Colliders.IsEmpty())
        {
            Args.Colliders = RHI::CopyTransientArray(Cloth.Colliders.GetData(), Cloth.Colliders.Num());
        }
        Args.Vertices  = { ClothVertexBuffer };
        Args.Gravity   = Cloth.Gravity;
        Args.DeltaTime = Cloth.DeltaTime;

        // Dispatches cap a grid dimension, and cloth past it keeps its last shape for the frame.
        constexpr uint32 kMaxGroups = 65535;
        DispatchCompute(CL, Shader, Args, Math::Min(static_cast<uint32>(Cloth.Jobs.Num()), kMaxGroups));

        // The bounds, the skinning pass, materials and next frame's cloth all read it.
        RHI::CmdBarrier(CL, EStageFlags::Compute, EStageFlags::AllCommands);
    }
}
