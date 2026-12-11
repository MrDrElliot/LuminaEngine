#pragma once

#define USE_IMGUI_API
#include <imgui.h>
#include "Core/Math/Math.h"
#include "Modeling/PolyMesh.h"
#include "Modeling/PolyMeshOps.h"

namespace Lumina
{
    struct FVisualizerView;

    inline FVector3 TransformModelPoint(const FMatrix4& LocalToWorld, const FVector3& Point)
    {
        const FVector4 World = LocalToWorld * FVector4(Point, 1.0f);
        return FVector3(World.x, World.y, World.z);
    }

    struct FModelingHit
    {
        EPolyElement Kind = EPolyElement::Face;
        bool   bValid = false;
        uint32 Vertex = 0;
        uint64 Edge   = 0;
        int32  Face   = -1;

        // Where the cursor ray met the model, in world space, valid even when the pick was a vertex or edge.
        FVector3 WorldPoint = FVector3(0.0f);
    };

    // A model's mesh placed in the world, with its triangles cached for repeated ray tests in one frame.
    class EDITOR_API FModelingPickMesh
    {
    public:

        FModelingPickMesh(const SPolyMesh& InMesh, const FMatrix4& InLocalToWorld);

        // Nearest face the ray reaches, with the distance along the normalized world ray.
        bool Raycast(const FVector3& Origin, const FVector3& Direction, float& OutDistance, int32& OutFace) const;

        // Whether nothing on the model stands between the camera and the point.
        NODISCARD bool IsVisible(const FVisualizerView& View, const FVector3& WorldPoint) const;

        NODISCARD FModelingHit Pick(const FVisualizerView& View, ImVec2 Mouse, EPolyElement Kind, bool bXRay) const;

        // Every element whose screen position falls inside the rectangle.
        void Marquee(const FVisualizerView& View, ImVec2 Min, ImVec2 Max, EPolyElement Kind, bool bXRay, FPolySelection& Out) const;

        NODISCARD const FVector3& WorldPosition(uint32 Vertex) const { return World[Vertex]; }

    private:

        const SPolyMesh& Mesh;
        FMatrix4 LocalToWorld;
        TVector<FVector3> World;
        TVector<uint32>   Triangles;
        TVector<int32>    TriangleFaces;
    };
}
