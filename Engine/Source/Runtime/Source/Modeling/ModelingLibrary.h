#pragma once

#include "Core/Math/Math.h"
#include "Core/Object/ObjectMacros.h"
#include "ModelPrimitives.h"
#include "World/ECS/Entity.h"
#include "ModelingLibrary.generated.h"

namespace Lumina
{
    class CWorld;

    REFLECT()
    enum class EModelBooleanOp : uint8
    {
        Union,
        Subtract,
        Intersect,
    };

    REFLECT()
    enum class EModelUVProjection : uint8
    {
        Box,
        Planar,
        Cylindrical,
    };

    /** Polygon modeling on an entity's SModelComponent. An empty face list means every face, and edges are pairs of vertex indices. */
    namespace Modeling
    {
        /** Spawns a model of Shape whose base sits at Location, built at once. */
        FUNCTION()
        RUNTIME_API ECS::FEntity CreateShape(CWorld* World, EModelShape Shape, FVector3 Location, FVector3 Size, bool bCollision = true);

        /** Freezes a parametric shape into polygons, as the first edit does anyway. */
        FUNCTION()
        RUNTIME_API bool MakeEditable(CWorld* World, ECS::FEntity Entity);

        FUNCTION()
        RUNTIME_API int32 GetFaceCount(CWorld* World, ECS::FEntity Entity);

        FUNCTION()
        RUNTIME_API int32 GetVertexCount(CWorld* World, ECS::FEntity Entity);

        /** Face center in the model's local space. */
        FUNCTION()
        RUNTIME_API FVector3 GetFaceCenter(CWorld* World, ECS::FEntity Entity, int32 Face);

        FUNCTION()
        RUNTIME_API FVector3 GetFaceNormal(CWorld* World, ECS::FEntity Entity, int32 Face);

        FUNCTION()
        RUNTIME_API void GetFaceVertices(CWorld* World, ECS::FEntity Entity, int32 Face, TVector<int32>& OutVertices);

        /** Every edge bordering the faces, as vertex pairs. */
        FUNCTION()
        RUNTIME_API void GetFaceEdges(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, TVector<int32>& OutEdgeVertices);

        /** Faces whose normal is within MaxAngleDegrees of the local Direction. */
        FUNCTION()
        RUNTIME_API void FindFacesFacing(CWorld* World, ECS::FEntity Entity, FVector3 Direction, float MaxAngleDegrees, TVector<int32>& OutFaces);

        // Both return the moved faces, and nothing when the entity has no model or no face matched.
        FUNCTION()
        RUNTIME_API TVector<int32> ExtrudeFaces(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, float Distance, bool bIndividual = false);

        FUNCTION()
        RUNTIME_API TVector<int32> InsetFaces(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, float Thickness, float Depth = 0.0f, bool bIndividual = false);

        FUNCTION()
        RUNTIME_API bool BevelEdges(CWorld* World, ECS::FEntity Entity, const TVector<int32>& EdgeVertices, float Width, int32 Segments = 1, float Profile = 0.5f);

        /** Cuts loops across the ring of edges that A to B belongs to. */
        FUNCTION()
        RUNTIME_API bool LoopCut(CWorld* World, ECS::FEntity Entity, int32 VertexA, int32 VertexB, int32 Cuts = 1);

        FUNCTION()
        RUNTIME_API bool DeleteFaces(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces);

        FUNCTION()
        RUNTIME_API bool Subdivide(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, int32 Levels = 1, bool bSmooth = false);

        FUNCTION()
        RUNTIME_API bool SetFaceMaterial(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, int32 Slot);

        FUNCTION()
        RUNTIME_API bool ProjectUVs(CWorld* World, ECS::FEntity Entity, const TVector<int32>& Faces, EModelUVProjection Projection, float TileSize = 1.0f);

        FUNCTION()
        RUNTIME_API bool SetHardEdgesByAngle(CWorld* World, ECS::FEntity Entity, float AngleDegrees);

        /** Copies the model across its local plane on Axis 0, 1 or 2 and welds the seam. */
        FUNCTION()
        RUNTIME_API bool Mirror(CWorld* World, ECS::FEntity Entity, int32 Axis);

        /** Combines Other into Target, removing Other when bConsumeOther is set. Both must be closed. */
        FUNCTION()
        RUNTIME_API bool Boolean(CWorld* World, ECS::FEntity Target, ECS::FEntity Other, EModelBooleanOp Operation, bool bConsumeOther = true);

        FUNCTION()
        RUNTIME_API bool IsClosed(CWorld* World, ECS::FEntity Entity);
    }
}
