#pragma once

#include "Agent/AgentToolset.h"
#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "MCPToolTypes.h"

#include "MCPModelingTools.generated.h"

namespace Lumina
{
    REFLECT()
    struct MCPEDITOR_API SModelCreateParams
    {
        GENERATED_BODY()

        // Box, Plane, Ramp, Stairs, Cylinder, Cone, Sphere, Capsule, Torus, Arch or Pipe.
        PROPERTY()
        FString Shape = "Box";

        // Where the shape's base center lands.
        PROPERTY()
        SVector3Param Location;

        // Bounding size in meters, where radial shapes read X and Z as diameters. A zero axis means 2 m.
        PROPERTY()
        SVector3Param Size;

        PROPERTY()
        bool bCollision = true;

        // A cutter, which carves the models it overlaps when cutters are applied.
        PROPERTY()
        bool bCutter = false;
    };

    REFLECT()
    struct MCPEDITOR_API SModelEntityResult
    {
        GENERATED_BODY()

        // Id to pass to any tool taking an entity.
        PROPERTY()
        FString Entity;

        PROPERTY()
        int32 Faces = 0;

        PROPERTY()
        int32 Vertices = 0;

        PROPERTY()
        bool bClosed = false;
    };

    REFLECT()
    struct MCPEDITOR_API SModelEditParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString Entity;

        // Extrude, Inset, Bevel, LoopCut, Delete, Subdivide, Material, ProjectUVs, HardenByAngle, Mirror, Boolean or MakeEditable.
        PROPERTY()
        FString Operation;

        // Faces to act on, empty for all. When FacingDirection is set, the faces facing it are used instead.
        PROPERTY()
        TVector<int32> Faces;

        // Picks the faces whose normal is within FacingAngle degrees of this local direction, when it is not zero.
        PROPERTY()
        SVector3Param FacingDirection;

        PROPERTY()
        float FacingAngle = 10.0f;

        // Bevel edges as vertex pairs, or LoopCut's one edge. Empty Bevel edges mean the edges of Faces.
        PROPERTY()
        TVector<int32> EdgeVertices;

        // Extrude distance, inset thickness, bevel width, UV tile size or hard edge angle.
        PROPERTY()
        float Amount = 0.0f;

        // Bevel segments, loop cut count, subdivide levels, material slot or mirror axis.
        PROPERTY()
        int32 Count = 1;

        // Extrude and inset each face apart, or smooth subdivision.
        PROPERTY()
        bool bFlag = false;

        // Box, Planar or Cylindrical for ProjectUVs, and Union, Subtract or Intersect for Boolean.
        PROPERTY()
        FString Mode;

        // The other model for Boolean, which it consumes.
        PROPERTY()
        FString Other;
    };

    REFLECT()
    struct MCPEDITOR_API SModelEditResult
    {
        GENERATED_BODY()

        // Faces the operation produced, such as the caps of an extrude.
        PROPERTY()
        TVector<int32> Faces;

        PROPERTY()
        int32 TotalFaces = 0;

        PROPERTY()
        int32 TotalVertices = 0;

        PROPERTY()
        bool bClosed = false;
    };

    REFLECT()
    struct MCPEDITOR_API SModelSaveParams
    {
        GENERATED_BODY()

        PROPERTY()
        FString Entity;

        // Package path under a Content folder, such as /Game/Content/Meshes/SM_Room.
        PROPERTY()
        FString Path;

        // Swaps the model for a static mesh component using the new asset, as one undo step.
        PROPERTY()
        bool bReplace = false;
    };

    // Polygon modeling on model entities, each call one undo step, the same operations the Modeling Tools mode runs.
    REFLECT(NoCSharp)
    class MCPEDITOR_API CModelingToolset : public CAgentToolset
    {
        GENERATED_BODY()

    public:

        // Place a model shape in the scene.
        FUNCTION()
        static FString Create(const SModelCreateParams& Params, SModelEntityResult& Result);

        // Run one modeling operation on a model entity.
        FUNCTION()
        static FString Edit(const SModelEditParams& Params, SModelEditResult& Result);

        // Save a model as a static mesh asset, optionally replacing it in the scene.
        FUNCTION()
        static FString SaveAsStaticMesh(const SModelSaveParams& Params, SModelEntityResult& Result);

        // Turn a static mesh entity into an editable model.
        FUNCTION()
        static FString ConvertStaticMesh(const FString& Entity, SModelEntityResult& Result);
    };
}
