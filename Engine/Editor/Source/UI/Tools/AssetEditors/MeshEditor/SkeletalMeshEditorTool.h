#pragma once

#include "World/ECS/Registry.h"


#define USE_IMGUI_API
#include <imgui.h>
#include "MeshUVViewer.h"
#include "UI/Tools/AssetEditors/AssetEditorTool.h"
#include "ClothEditing.h"
#include "MorphTargetEditing.h"
#include "SocketHierarchy.h"
#include "UI/Tools/AssetEditors/Animation/AnimPreview.h"

namespace Lumina
{
    class CAnimation;
    class CMesh;
    class CSkeleton;
    struct FSkeletonResource;

    /** What one bone actually drives, summed over the LOD 0 meshlet vertices. */
    struct FBoneInfluenceStats
    {
        uint32 VertexCount = 0;
        float  MaxWeight   = 0.0f;
        float  TotalWeight = 0.0f;
    };

    /** Skinning health for the open mesh, rebuilt only when the mesh resource or its skeleton changes. */
    struct FSkinningAnalysis
    {
        const CMesh*     AnalyzedMesh     = nullptr;
        const CSkeleton* AnalyzedSkeleton = nullptr;
        bool             bValid           = false;

        uint32 LOD0Vertices = 0;

        /** Highest weighted joint index + 1 over EVERY LOD, because the GPU bone fetch is unbounded. */
        uint32 RequiredBones = 0;

        // Indexed by how many non-zero weights a vertex has, 0 through 4.
        uint32 InfluenceHistogram[5] = {};

        // Weighted to a joint the skeleton has no bone for; these skin to garbage.
        uint32 OutOfRangeVertices = 0;

        // Fully rigid to bone 0, the shape a vertex collapses to when its weights arrived empty.
        uint32 RigidToRootVertices = 0;

        // Weights that do not sum to 255; a shortfall drags the vertex toward the origin.
        uint32 UnnormalizedVertices = 0;

        TVector<FBoneInfluenceStats> PerBone;
        uint32 UnusedBones = 0;

        // Distinct bones per meshlet. Overflows read the bone arena directly instead of groupshared memory.
        uint32 MaxPaletteBones   = 0;
        uint32 PaletteOverflows  = 0;
        float  AvgPaletteBones   = 0.0f;
    };

    class FSkeletalMeshEditorTool : public FAssetEditorTool
    {
    public:

        FStringView MeshPropertiesName = "MeshProperties";
        FStringView UVViewerName = "UVs";
        FStringView BlendShapesName = "Blend Shapes";
        FStringView ClothName = "Cloth";
        FStringView SkinningName = "Skinning";
        FStringView AnimationPreviewName = "Animation";
        FStringView HierarchyName = "Bone Hierarchy";

        LUMINA_EDITOR_TOOL(FSkeletalMeshEditorTool)

        FSkeletalMeshEditorTool(IEditorToolContext* Context, CObject* InAsset);


        bool IsSingleWindowTool() const override { return false; }
        const char* GetTitlebarIcon() const override { return LE_ICON_HUMAN; }
        // Bulk data, so a whole-asset snapshot per edit would cost more than the undo is worth.
        bool WantsAutomaticAssetUndo() override { return false; }
        void OnInitialize() override;
        void SetupWorldForTool() override;
        void Update(const FUpdateContext& UpdateContext) override;
        void OnDeinitialize(const FUpdateContext& UpdateContext) override;
        void OnAssetLoadFinished() override;
        void DrawToolMenu(const FUpdateContext& UpdateContext) override;

        // Mesh-specific rows inside the shared Visualize menu (was the separate "Mesh Debug" menu).
        void DrawViewModeExtraItems() override;
        void DrawHelpMenu() override;
        void DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize) override;
        void OnAssetDataChangedExternally() override;
        void OnPropertyEditFinished(const FPropertyChangedEvent& Event) override;
        void OnSave() override;
        bool IsUnsavedDocument() override;
        void OnPostUndoRedo() override;
        void CreatePreviewMeshEntity();
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;
        bool ShouldGenerateThumbnailOnSave() const override { return true; }

        bool bShowBones = false;
        bool bShowAABB = false;
        bool bShowSockets = true;

        EGizmoOperation GizmoOperation = EGizmoOperation::Translate;
        ECS::FEntity DirectionalLightEntity = ECS::NullEntity;
        ECS::FEntity MeshEntity = ECS::NullEntity;
        TWeakObjectPtr<CSkeleton> PreviewSkeleton;

        // Unwrapped-UV inspector; owns its own view state (zoom/pan/LOD) across frames.
        FMeshUVViewer UVViewer;

    private:

        void  FrameMesh();
        // New geometry draws some frames after it is set, on a mesh just made as much as on one imported again.
        void  WatchGeometry();
        void  ForgetGeometry();
        void  RebuildSkinningAnalysis();
        void  RebuildSelectedBonePoints();
        void  DrawSkinningPanel();
        void  DrawAnimationPreviewPanel();
        void  SetPreviewClip(CAnimation* Clip);
        void  AdvancePreviewClip(float DeltaTime);
        float GetBoneDrawRadius() const;

        /** Bind-pose bone transforms in world space, sized to the skeleton; empty when there is none. */
        void  BuildBonePoseTransforms(TVector<FMatrix4>& OutTransforms) const;

        FSkinningAnalysis Skinning;

        // Rebound whenever the mesh's Skeleton changes, since its rows are that skeleton's bones.
        FSocketHierarchy SocketHierarchy;

        // One past the version of the geometry the panels show, 0 before there is any.
        uint32 SeenGeometry = 0;

        FMorphTargetEditing MorphEditing;
        FClothEditing ClothEditing;

        // -1 = none. Drives the viewport bone highlight and the influenced-vertex overlay.
        int32 SelectedBoneIndex = -1;

        /** Mesh-local LOD 0 positions the selected bone drives, capped and cached against re-walking. */
        TVector<FVector3> SelectedBonePoints;
        int32  PointsCachedForBone = -1;
        uint32 SelectedBoneTotalPoints = 0;

        static constexpr uint32 kMaxInfluencePoints = 6000;

        // Selected surface in the Geometry Surfaces UI (-1 = none); drawn as a colored AABB overlay.
        int32 SelectedSurfaceIndex = -1;

        FCompatibleAssetList         PreviewClips;
        TStrongObjectPtr<CAnimation> PreviewClip;
        bool                         bPreviewPlaying = true;
        bool                         bPreviewLooping = true;
        float                        PreviewPlayRate = 1.0f;
    };
}
