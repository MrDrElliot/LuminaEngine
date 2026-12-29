#pragma once

#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Math/Matrix/Matrix.h"
#include "Memory/SmartPtr.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    struct FMeshResource;
    struct FSkeletonResource;
}

namespace Lumina
{
    struct FBoneRayHit
    {
        int32    Bone     = Constants::kIndexNone;
        float    Fraction = 1.0f;
        // Share of the line that runs inside the shape, which settles which of two shapes it started in was meant.
        float    Chord    = 0.0f;
        FVector3 Normal   = FVector3(0.0f);
    };

    // A convex shape around the skin each bone carries, in that bone's own space, so a line can be tested against a posed body without its triangles.
    class RUNTIME_API FBoneHitShapes
    {
    public:

        // The directions a shape is measured along, a cube's face, edge and corner normals.
        static constexpr int32 kNumAxes = 13;

        // What the shapes were built from, so a reimported mesh or skeleton gets new ones.
        struct FKey
        {
            const void* Skeleton           = nullptr;
            uint32      SkeletonGeneration = 0;
            uint32      GeometryVersion    = 0;

            bool operator==(const FKey&) const = default;
        };

        FBoneHitShapes(const FMeshResource& Mesh, const FSkeletonResource& Skeleton, const FKey& InKey);

        // Globals holds each bone's matrix in the mesh's space. Only a hit nearer than what Out holds replaces it, and a bone scaled away to nothing is never one.
        bool Raycast(const TVector<FMatrix4>& Globals, const FMatrix4& World, const FVector3& Start, const FVector3& End, float Radius, FBoneRayHit& Out, int32 OnlyBone = Constants::kIndexNone) const;

        // How far any skin can get from the root bone's joint, with room for clips that move bones off their bind offsets.
        NODISCARD float GetReach() const { return Reach; }

        NODISCARD const FKey& GetKey() const { return Key; }

    private:

        struct FShape
        {
            int32 Bone = Constants::kIndexNone;
            // How much space the bone's bind pose scales to, which a posed bone is compared against.
            float BindVolume = 1.0f;
            float Min[kNumAxes];
            float Max[kNumAxes];
        };

        TVector<FShape> Shapes;
        FKey            Key;
        float           Reach = 0.0f;
    };
}
