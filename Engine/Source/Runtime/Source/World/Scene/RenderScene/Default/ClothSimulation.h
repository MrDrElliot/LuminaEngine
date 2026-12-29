#pragma once

#include "Containers/HashTable.h"
#include "Memory/Allocators/RangeAllocator.h"
#include "SceneBuffer.h"
#include "World/ECS/Entity.h"
#include "World/Scene/RenderScene/SceneRenderTypes.h"

namespace Lumina
{
    // A mesh with cloth the gather kept, given its particles by the serial merge.
    struct FClothRequest
    {
        uint32 Primitive    = 0;
        uint32 BoneSlice    = 0;
        float  ViewDistance = 0.0f;
    };

    //~ Mirrored in Includes/Cloth.slang and ClothSimulate.slang.

    // Sits ahead of an instance's blend shape weights and bones, and names where its particles are this frame.
    struct FClothLink
    {
        uint32      FirstVertex = 0;
        float       Blend       = 0.0f;
        uint32      Stamp       = 0;
        uint32      Pad0        = 0;
        RHI::GPUPtr Cloth       = 0;
        uint64      Pad1        = 0;
    };
    static_assert(sizeof(FClothLink) == sizeof(FBoneTransform), "FClothLink takes the place of one bone.");

    struct FClothVertex
    {
        FVector3 Position;
        uint32   RotationXY;
        FVector3 Skinned;
        uint32   RotationZW;
        FVector3 Velocity;
        uint32   Stamp;
    };
    static_assert(sizeof(FClothVertex) == 48, "FClothVertex must match Cloth.slang");

    struct FClothJob
    {
        uint32 Instance;
        uint32 Piece;
        float  StretchStiffness;
        float  BendStiffness;
        float  Damping;
        float  GravityScale;
        float  WindScale;
        float  Inertia;
        float  MaxDrift;
        float  Thickness;
        float  Friction;
        uint32 Flags;
    };
    static_assert(sizeof(FClothJob) == 48, "FClothJob must match ClothSimulate.slang");

    struct FClothInstance
    {
        // To the world's axes around the instance and back, and last frame's, which carries how far it moved since.
        FTransform3x4 LocalToSim;
        FTransform3x4 SimToLocal;
        FTransform3x4 PrevToSim;
        FVector3      RenderPosition;
        uint32        BoneOffset;
        FVector3      Force;
        uint32        MeshletHeaderSlot;
        uint32        PrevVertex;
        uint32        NextVertex;
        RHI::GPUPtr   Cloth;
        uint32        FirstCollider;
        uint32        NumBodyColliders;
        uint32        NumColliders;
        uint32        Stamp;
    };
    static_assert(sizeof(FClothInstance) == 208, "FClothInstance must match ClothSimulate.slang");

    // A box grown by Radius, following Bone from bind pose or placed around the instance when that is none.
    struct FClothCollider
    {
        FVector3 Center;
        float    Radius;
        FVector4 Rotation;
        FVector3 HalfExtent;
        uint32   Bone = Constants::kIndexNoneU32;
    };
    static_assert(sizeof(FClothCollider) == 48, "FClothCollider must match ClothSimulate.slang");

    // One frame's work, handed from the gather to the render thread.
    struct FClothFrame
    {
        TVector<FClothJob>      Jobs;
        TVector<FClothInstance> Instances;
        TVector<FClothCollider> Colliders;
        FVector3                Gravity = FVector3(0.0f);
        float                   DeltaTime = 0.0f;
        // How many vertices the buffer has to hold.
        uint32                  NumVertices = 0;

        void Reset()
        {
            Jobs.Reset();
            Instances.Reset();
            Colliders.Reset();
        }
    };

    // Where each entity's particles live between frames. Only the gather's serial merge touches it.
    class FClothRegistry
    {
    public:

        // Each frame writes a copy no frame still being drawn reads, which are the last two.
        static constexpr uint32 kCopies = 3;

        struct FState
        {
            FRangeAllocator::FHandle Range = FRangeAllocator::kInvalidHandle;
            uint32      FirstVertex  = 0;
            uint32      NumParticles = 0;
            // The baked cloth these particles are of.
            RHI::GPUPtr Cloth        = 0;
            FMatrix4    Transform    = FMatrix4(1.0f);
            uint32      LastFrame    = 0;
            uint32      Resets       = 0;
            uint32      Copy         = 0;
            // Goes to 1 while cloth is switched on and to 0 while it is off.
            float       Switched     = 0.0f;
            // Written into every particle, so one that carries another stamp starts over. Zero asks for a new one.
            uint32      Stamp        = 0;

            uint32 VertexOfCopy(uint32 Index) const { return FirstVertex + Index * NumParticles; }
        };

        NODISCARD FState* Find(ECS::FEntity Entity) { return States.Find(Entity); }

        // The entity's particles, laid out again when its cloth was. Null once there is no room for more.
        NODISCARD FState* Acquire(ECS::FEntity Entity, RHI::GPUPtr Cloth, uint32 NumParticles);

        // Gives back the particles of cloth nothing has drawn for a while.
        void ReleaseUnseen(uint32 Frame);

        NODISCARD uint32 GetNumVertices() const { return NumVertices; }

        NODISCARD uint32 MakeStamp() { return ++LastStamp; }

    private:

        // Two million particles a third of the way through, far past what a frame could simulate.
        static constexpr uint32 kMaxVertices = 1u << 21;

        void Release(FState& State);

        THashMap<ECS::FEntity, FState> States;
        FRangeAllocator                Ranges{ kMaxVertices };
        // Past the end of the farthest range handed out since the registry was last empty.
        uint32                         NumVertices = 0;
        uint32                         LastStamp   = 0;
    };
}
