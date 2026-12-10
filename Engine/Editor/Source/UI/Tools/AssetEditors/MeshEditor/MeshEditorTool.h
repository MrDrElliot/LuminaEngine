#pragma once

#include "World/ECS/Registry.h"


#define USE_IMGUI_API
#include <imgui.h>

#include "ImGuizmo.h"
#include "MeshUVViewer.h"
#include "Memory/SmartPtr.h"
#include "MeshCollisionEditing.h"
#include "SocketHierarchy.h"
#include "UI/Tools/AssetEditors/AssetEditorTool.h"

namespace Lumina
{
    class FStaticMeshEditorTool : public FAssetEditorTool
    {
    public:

        FStringView MeshPropertiesName = "Details";
        FStringView UVViewerName = "UVs";
        FStringView CollisionName = "Collision";
        FStringView SocketsName = "Sockets";
        
        LUMINA_EDITOR_TOOL(FStaticMeshEditorTool)
        
        FStaticMeshEditorTool(IEditorToolContext* Context, CObject* InAsset);


        bool IsSingleWindowTool() const override { return false; }
        const char* GetTitlebarIcon() const override { return LE_ICON_CUBE; }
        // Bulk data, so a whole-asset snapshot per edit would cost more than the undo is worth.
        bool WantsAutomaticAssetUndo() override { return false; }
        void OnInitialize() override;
        void SetupWorldForTool() override;
        void Update(const FUpdateContext& UpdateContext) override;
        void OnDeinitialize(const FUpdateContext& UpdateContext) override;
        void DrawToolMenu(const FUpdateContext& UpdateContext) override;

        // Mesh-specific rows inside the shared Visualize menu (was the separate "Mesh Debug" menu).
        void DrawViewModeExtraItems() override;
        void DrawHelpMenu() override;
        void DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize) override;
        void OnAssetDataChangedExternally() override;
        void OnPostUndoRedo() override;
        void OnPropertyEditFinished(const FPropertyChangedEvent& Event) override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;
        bool ShouldGenerateThumbnailOnSave() const override { return true; }

        bool bShowAABB = false;
        bool bShowWireframe = false;

        // Drawn as a colored AABB overlay in Update, with -1 meaning none.
        int32 SelectedSurfaceIndex = -1;

        ECS::FEntity DirectionalLightEntity = ECS::NullEntity;
        ECS::FEntity MeshEntity = ECS::NullEntity;

        // Unwrapped-UV inspector; owns its own view state (zoom/pan/LOD) across frames.
        FMeshUVViewer UVViewer;

    private:

        void DrawCollisionWindow();
        void DrawCollisionMenu();
        void DrawMeshSummary(CStaticMesh& Mesh);
        void DrawLODSection(CStaticMesh& Mesh);
        void DrawSurfaceList(CStaticMesh& Mesh);
        void DrawAdvancedSection(CStaticMesh& Mesh);

        // Edits the collision stored on this mesh, through the Collision tab and the viewport.
        TUniquePtr<FMeshCollisionEditing> CollisionEditing;

        FSocketHierarchy    SocketHierarchy;
        ImGuizmo::OPERATION SocketGizmoOp = ImGuizmo::TRANSLATE;
    };
}
