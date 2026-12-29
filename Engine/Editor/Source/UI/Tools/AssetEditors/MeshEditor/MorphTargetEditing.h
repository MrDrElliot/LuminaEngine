#pragma once

#define USE_IMGUI_API
#include <imgui.h>

#include "Assets/AssetTypes/Mesh/MorphPose.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Memory/SmartPtr.h"
#include "MeshSkinView.h"
#include "MorphTargetOps.h"
#include "World/ECS/Registry.h"

namespace Lumina
{
    class CSkeletalMesh;
    class CWorld;
    class FTransactionManager;
    struct FMeshResource;
    struct SSkeletalMeshComponent;

    // The blend shapes of the open skeletal mesh, previewed, organized, sculpted and mixed into expressions from one tab and the viewport.
    class FMorphTargetEditing
    {
    public:

        explicit FMorphTargetEditing(FTransactionManager& InTransactions);
        ~FMorphTargetEditing();

        FMorphTargetEditing(const FMorphTargetEditing&) = delete;
        FMorphTargetEditing& operator=(const FMorphTargetEditing&) = delete;

        // Rereads InMesh, which may hold other geometry or other shapes than it did.
        void SetMesh(CSkeletalMesh* InMesh);
        void OnUndoRedo();
        void CloseOpenTransaction();

        void DrawPanel();
        void DrawViewMenuItems();

        // Poses the preview entity by the sliders and draws what the view options ask for.
        void Tick(CWorld* World, ECS::FEntity Entity, float DeltaTime);
        void TickViewport(CWorld* World, ImVec2 ViewportOrigin, ImVec2 ViewportSize, bool bHovered, bool bSuppressClicks);

        // The part of the preview the user asked to see up close, handed out once.
        TOptional<SAABB> TakeFrameRequest();

        // Whether a click on the mesh belongs to the brush rather than to anything else in the viewport.
        bool OwnsViewport() const { return bSculpt && IsPanelOpen(); }

    private:

        // What the mesh's shapes and expressions were at one moment, sharing the shapes an edit left alone with the snapshot before.
        struct FSnapshot;

        struct FRow
        {
            FName   Name;
            FString Label;
            // Shapes sharing a first word are listed under it.
            FString Group;
            uint32  MovedVertices = 0;
            float   LargestMove   = 0.0f;
        };

        // A brush held down on the mesh, with what turns its moves on screen into moves of the shape.
        struct FActiveStroke
        {
            FMorphStroke Stroke;
            FVector3     Start;
            FVector3     PlaneNormal;
            FMatrix3     WorldToMesh;
        };

        static const BrushUI::FTool kBrushes[static_cast<int32>(EMorphBrush::Count)];

        // As a part of the mesh's size.
        static constexpr float kMinBrush = 2.0e-3f;
        static constexpr float kMaxBrush = 0.5f;

        enum class EShapeAction : uint8
        {
            None,
            Duplicate,
            Mirror,
            Split,
            Scale,
            Delete,
        };

        // The tab drew itself just now, so the viewport shows and does what it asks for.
        bool IsPanelOpen() const;

        static FString FormatLength(float Meters);

        const FMeshResource* GetResource() const;
        int32 FindSelected() const;
        void  Select(FName Name);
        void  RebuildRows();

        // One undo step around Change(Set, Poses), which edits copies that are then put on the mesh.
        void Edit(FName Name, auto&& Change);
        void BeginTransaction(FName Name);

        float GetWeight(FName Name) const;
        void  SetWeight(FName Name, float Weight);

        void DrawToolbar();
        void DrawExpressions();
        void DrawShapeList(float Height);
        void DrawShapeRow(int32 Index);
        void DrawSelectedShape();
        void DrawInBetweens(int32 Index);
        void DrawSculptSettings();
        EShapeAction DrawShapeActions(bool bMenu);
        void RunShapeAction(EShapeAction Action, int32 Index);
        void DrawActionPopups();

        // Brings the surface and the posed vertices up to date, false when there is nothing to work on.
        bool RefreshSurface(const SSkeletalMeshComponent& Component, const FMatrix4& EntityMatrix);
        void DrawOverlays(CWorld* World);
        // From 1 for skin at At that looks straight at Eye down to -1 for skin that looks away.
        float FacingEye(uint32 Vertex, const FVector3& At, const FVector3& Eye) const;
        void DrawArrows(CWorld* World, const TVector<FVector3>& Rest, const FVector3& Eye) const;
        void DrawGhost(CWorld* World, const TVector<FVector3>& Rest, const FVector3& Eye) const;

        void DrawProbe(const FSkinHit& Hit, bool bPick);
        void BeginStroke(const FSkinHit& Hit, const FVisualizerView& View);
        void TickStroke(const FVisualizerView& View);
        void ApplyStroke();
        void EndStroke();

        FTransactionManager*           Transactions;
        TWeakObjectPtr<CSkeletalMesh>  Mesh;
        TUniquePtr<FSnapshot>          LastSnapshot;

        TVector<FRow>                  Rows;
        ImGuiTextFilter                Search;
        FName                          Selected;
        int32                          SelectedFrame = 0;
        FString                        NameEdit;
        FString                        ExpressionName;
        float                          SplitBlend    = 0.1f;
        float                          ScaleFactor   = 1.0f;
        float                          DetailsHeight = 0.0f;
        const char*                    OpenPopup     = nullptr;
        // Picked in a row's menu and run once the list is drawn, since it may change the rows.
        EShapeAction                   PendingAction = EShapeAction::None;
        int32                          PendingShape  = 0;
        int32                          PanelFrame    = -1;
        bool                           bScrollToSelected = false;
        bool                           bFrameSelected    = false;

        // Shapes the sliders hold. The rest follow the preview clip.
        SMorphWeights                  Preview;
        TVector<float>                 AnimatedWeights;
        bool                           bSolo      = false;
        bool                           bLinkSides = true;
        bool                           bSweep     = false;
        float                          SweepTime  = 0.0f;

        bool                           bShowHeat   = true;
        bool                           bShowArrows = false;
        bool                           bShowRest   = false;

        bool                           bSculpt = false;
        FMorphBrushSettings            Brush;

        FMeshSkinView                  Skin;
        TUniquePtr<FMorphNormalSolver> NormalSolver;
        TVector<float>                 Weights;
        TVector<FVector3>              Offsets;

        // How far the selected shape moves each vertex as a part of its largest move, and the triangles that has any effect on.
        TVector<float>                 Heat;
        TVector<uint32>                HeatTriangles;
        // Offsets of the selected step that get an arrow, spread evenly over the skin.
        TVector<int32>                 Arrows;
        bool                           bHeatStale = true;

        TUniquePtr<FActiveStroke>      Active;
    };
}
