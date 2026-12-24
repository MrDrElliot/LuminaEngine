#pragma once

#define USE_IMGUI_API
#include <imgui.h>
#include "Core/Math/Math.h"
#include "Modeling/PolyMesh.h"
#include "Modeling/PolyBoolean.h"
#include "Modeling/PolyMeshOps.h"
#include "UI/Properties/PropertyTable.h"
#include "UI/Tools/WorldEditorMode.h"
#include "World/ECS/Entity.h"
#include "World/Entity/Components/ModelComponent.h"
#include "ModelingPicking.h"

namespace Lumina
{
    class CWorld;
    struct SCameraComponent;
    struct SDynamicMeshComponent;
    struct SDynamicMeshColliderComponent;
    struct FVisualizerView;

    // Object works on whole models, the other three on the selected model's polygons.
    enum class EModelingElement : uint8
    {
        Object,
        Vertex,
        Edge,
        Face,
    };

    enum class EModelingTab : uint8
    {
        Create,
        Edit,
        Surface,
        Model,
    };

    // Tools that preview while the mouse sets their amount, applied with a click or Enter and dropped with Escape.
    enum class EModelingTool : uint8
    {
        None,
        Extrude,
        Inset,
        Bevel,
        LoopCut,
        Knife,
    };

    /** Modeling Tools mode, placing grid-snapped shapes and then editing their vertices, edges and faces. */
    class FModelingEditMode final : public IWorldEditorMode
    {
    public:

        FModelingEditMode();

        const char* GetDisplayName() const override { return "Modeling Tools"; }
        const char* GetIcon() const override { return LE_ICON_SHAPE_PLUS; }
        const char* GetTooltip() const override
        {
            return "Modeling Tools. Place shapes on a grid, push and pull their sides, then edit vertices, edges and faces.";
        }

        void OnEnter(CWorld* World) override;
        void OnExit(CWorld* World) override;
        void Tick(CWorld* World, const SCameraComponent& Camera, bool bViewportHovered, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize) override;
        void DrawOverlay(CWorld* World, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize, const SCameraComponent& Camera) override;
        void DrawToolbar(CWorld* World, float ButtonSize) override;
        bool ConsumesViewportInput() const override;
        void OnPostUndoRedo(CWorld* World) override;
        const TVector<FEditorAction>* GetActions() const override { return &Actions; }

    private:

        struct FTarget
        {
            ECS::FEntity                   Entity   = ECS::NullEntity;
            SModelComponent*               Model    = nullptr;
            SDynamicMeshComponent*         Mesh     = nullptr;
            SDynamicMeshColliderComponent* Collider = nullptr;
            FMatrix4                       LocalToWorld = FMatrix4(1.0f);

            NODISCARD bool IsValid() const { return Model != nullptr; }
        };

        //~ Target and edits, in ModelingEditMode.cpp.

        // The selected entity's model, resolved fresh because ECS storage moves components.
        FTarget ResolveTarget() const;
        void Rebuild(const FTarget& Target, bool bImmediate) const;

        // One undo step around Edit, which gets the editable mesh and returns the selection to keep.
        bool EditMesh(const char* Name, const TFunction<FPolySelection(SPolyMesh& Mesh)>& Edit);
        void BeginMeshEdit(const FTarget& Target);
        void EndMeshEdit(const char* Name);

        void SetElementMode(EModelingElement Mode);
        NODISCARD EPolyElement ElementKind() const;
        NODISCARD bool HasElementSelection() const { return ElementMode != EModelingElement::Object && Selection.Count(ElementKind()) > 0; }
        void RegisterActions();

        //~ Placement, in ModelingEditMode.cpp.

        bool TraceSurface(const FVector3& RayOrigin, const FVector3& RayDir, FVector3& OutHit) const;
        void GetPendingFootprint(FVector3& OutCenter, float& OutSizeX, float& OutSizeZ) const;
        void CreateShape(const FVector3& Center, float SizeX, float SizeZ);
        void TickPlacement(const FVisualizerView& View, bool bViewportHovered);
        NODISCARD float SnapAxis(float Value) const;

        //~ Viewport interaction, in ModelingInteraction.cpp.

        void TickElementInput(const FVisualizerView& View, const FTarget& Target, bool bViewportHovered);
        bool TickElementGizmo(const FVisualizerView& View, const FTarget& Target);
        bool TickBlockoutHandles(const FVisualizerView& View, const FTarget& Target, bool bViewportHovered);

        void BeginTool(EModelingTool Tool);
        void TickTool(const FVisualizerView& View, const FTarget& Target, bool bViewportHovered);
        void PreviewTool(const FTarget& Target);
        void ClickSelect(const FModelingPickMesh& Pick, const FVisualizerView& View, ImVec2 Mouse, bool bDouble);
        void ApplyTool();
        void CancelTool();

        //~ Drawing, in ModelingDraw.cpp.

        void DrawPlacementPreview() const;
        void DrawModelOverlay(const FVisualizerView& View, const FTarget& Target) const;
        void DrawHandles(const FVisualizerView& View, const FTarget& Target) const;
        void DrawToolHint(ImVec2 ViewportOrigin, ImVec2 ViewportSize) const;

        //~ Panel, in ModelingPanel.cpp.

        void DrawPanel();
        void DrawCreateTab();
        void DrawEditTab();
        void DrawSurfaceTab();
        void DrawModelTab();
        void RebindShapeSettings();

        void ApplyBoolean(EPolyBooleanOp Op);
        void ApplyCutters();
        void DetachSelection();
        void SetPivot(int32 Where);
        void SetStatus(FStringView Text, bool bError);
        void SaveAsStaticMesh();
        void ConvertStaticMesh(ECS::FEntity Entity);
        NODISCARD TVector<int32> TargetFaces(const SPolyMesh& Mesh) const;
        NODISCARD TVector<uint64> TargetEdges(const SPolyMesh& Mesh) const;

        CWorld* World = nullptr;
        TVector<FEditorAction> Actions;

        //~ Placement state.

        SModelComponent Template;
        bool  bPlacementArmed  = false;
        bool  bShowPanel       = true;
        bool  bSnapEnabled     = true;
        bool  bCreateCollision = true;
        float GridSize         = 0.5f;

        bool     bHoverValid = false;
        FVector3 HoverPoint  = FVector3(0.0f);
        bool     bDragging   = false;
        FVector3 DragAnchor  = FVector3(0.0f);
        FVector3 DragCurrent = FVector3(0.0f);

        //~ Element editing state.

        EModelingElement ElementMode = EModelingElement::Object;
        EModelingTab     Tab         = EModelingTab::Create;
        bool             bTabRequested = false;
        FPolySelection   Selection;
        ECS::FEntity     SelectionOwner = ECS::NullEntity;
        FModelingHit     Hover;
        bool             bXRay = false;
        float            SoftFalloff = 0.0f;

        bool   bMarquee = false;
        ImVec2 MarqueeStart = ImVec2(0.0f, 0.0f);

        //~ Gizmo drag on the element selection.

        FTransformGizmo   ElementGizmo;
        TVector<uint32>   GizmoVertices;
        TVector<FVector3> GizmoOriginal;

        // As it all was before the drag, since starting one may extrude and stops the shape being parametric.
        SPolyMesh         GizmoBackup;
        FPolySelection    GizmoBackupSelection;
        bool              bGizmoWasParametric = false;

        //~ Blockout face handles on a parametric shape.

        int32    HoveredHandle = -1;
        int32    ActiveHandle  = -1;
        float    HandleStartAlong = 0.0f;
        FVector3 HandleStartSize  = FVector3(0.0f);
        FVector3 HandleStartLocation = FVector3(0.0f);
        FVector3 HandleAnchor = FVector3(0.0f);
        FVector3 HandleAxis   = FVector3(0.0f);

        //~ Interactive tool.

        EModelingTool ActiveTool = EModelingTool::None;
        bool      bToolWasParametric = false;
        bool      bToolNeedsPreview = false;
        bool      bToolAmountTyped = false;
        bool      bIgnoreRelease = false;
        SPolyMesh ToolBackup;
        FPolySelection ToolSelection;
        ImVec2    ToolMouseStart = ImVec2(0.0f, 0.0f);
        ImVec2    ToolScreenAxis = ImVec2(1.0f, 0.0f);
        float     ToolPixelScale = -1.0f;
        float     ToolAmount   = 0.0f;
        int32     ToolSegments = 1;
        bool      bToolIndividual = false;
        uint64    ToolEdge = 0;
        bool      bKnifeStarted = false;
        ImVec2    KnifeStart = ImVec2(0.0f, 0.0f);

        //~ Settings the Edit and Surface tabs remember between uses.

        float BevelWidth   = 0.1f;
        int32 BevelSegments = 1;
        float BevelProfile = 0.5f;
        float InsetAmount  = 0.1f;
        float ExtrudeAmount = 0.5f;
        int32 LoopCuts     = 1;
        int32 SubdivideLevels = 1;
        bool  bSmoothSubdivide = false;
        float WeldDistance = 0.01f;
        float HardAngle    = 40.0f;
        int32 UVProjection = 0;
        float UVTileSize   = 1.0f;
        FVector2 UVOffset  = FVector2(0.0f);
        FVector2 UVScaleStep = FVector2(1.0f);
        float UVRotation   = 0.0f;
        int32 MirrorAxis   = 0;
        char  SavePath[256] = "/Game/Content/Meshes/SM_Model";
        bool  bReplaceOnSave = true;

        // The last operation's outcome, shown in the panel so a refused boolean says why.
        FString StatusText;
        bool    bStatusError = false;

        FPropertyTable ShapeSettings;
        void*          BoundShapeData = nullptr;
        bool           bPropertyTransactionOpen = false;
    };
}
