#pragma once

#include "UI/Properties/PropertyEditContexts.h"
#include "UI/Tools/AssetEditors/AssetEditorTool.h"
#include "imgui.h"

namespace Lumina
{
    // Hosts the profile's properties, with the bone pickers listing its preview skeleton.
    class FBoneSpringProfileEditorTool : public FAssetEditorTool
    {
    public:

        LUMINA_EDITOR_TOOL(FBoneSpringProfileEditorTool)

        FBoneSpringProfileEditorTool(IEditorToolContext* Context, CObject* InAsset);

        bool IsSingleWindowTool() const override { return false; }
        bool ShouldGenerateThumbnailOnSave() const override { return false; }
        const char* GetTitlebarIcon() const override { return LE_ICON_BONE; }

        void OnInitialize() override;
        void InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const override;

    private:

        FPropertyEditContext PropertyContext;
        FSkeletonEditContext SkeletonCtx;
    };
}
