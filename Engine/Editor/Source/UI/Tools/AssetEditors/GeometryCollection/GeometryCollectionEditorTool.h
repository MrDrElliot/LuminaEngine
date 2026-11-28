#pragma once

#include "World/ECS/Registry.h"


#define USE_IMGUI_API
#include <imgui.h>

#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "UI/Tools/AssetEditors/AssetEditorTool.h"

namespace Lumina
{
    class CGeometryCollection;

    // Editor for CGeometryCollection that bakes fracture pieces and previews the break in its own world.
    class FGeometryCollectionEditorTool : public FAssetEditorTool
    {
    public:

        FStringView FractureWindowName = "Fracture";

        LUMINA_EDITOR_TOOL(FGeometryCollectionEditorTool)

        FGeometryCollectionEditorTool(IEditorToolContext* Context, CObject* InAsset);

        bool IsSingleWindowTool() const override { return false; }
        const char* GetTitlebarIcon() const override { return LE_ICON_CUBE_OUTLINE; }
        // Bulk data, so a whole-asset snapshot per edit would cost more than the undo is worth.
        bool WantsAutomaticAssetUndo() override { return false; }
        void OnInitialize() override;
        void OnPropertyEditFinished(const FPropertyChangedEvent& Event) override;
        void OnPostUndoRedo() override;
        void SetupWorldForTool() override;
        void Update(const FUpdateContext& UpdateContext) override;
        void DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize) override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;
        bool ShouldGenerateThumbnailOnSave() const override { return true; }

    private:

        struct FPieceWire
        {
            TVector<FVector3> Vertices;
            TVector<uint32>   Edges;
        };

        CGeometryCollection* GetCollection() const;

        void DrawFractureWindow();
        void DrawStats(const CGeometryCollection& Collection);
        void RegenerateWithUndo();
        void RebuildPreview();
        void ClearPreviewEntities();
        void ApplyExplode();
        void DrawOverlays();
        void FrameCollection();
        FVector3 GetImpactPoint() const;

        void StartBreak();
        void StopBreak();

        TVector<ECS::FEntity>   PieceEntities;
        TVector<FPieceWire>     PieceWires;
        ECS::FEntity            LightEntity = ECS::NullEntity;
        ECS::FEntity            FloorEntity = ECS::NullEntity;
        float                   ExplodeAmount = 0.0f;
        float                   BreakStrength = 4.0f;
        // Seconds until an edited setting regenerates, negative when nothing waits.
        float                   RegenerateCountdown = -1.0f;
        bool                    bPreviewDirty = true;
        // Set until pieces exist to frame, so a fresh asset or a new source is not viewed from where the old one sat.
        bool                    bNeedsFraming = true;
        bool                    bAutoRegenerate = true;
        bool                    bShowCollision = false;
        bool                    bShowImpact = true;
        bool                    bBreaking = false;
    };
}
