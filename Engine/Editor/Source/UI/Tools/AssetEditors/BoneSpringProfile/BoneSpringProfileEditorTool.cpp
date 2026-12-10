#include "BoneSpringProfileEditorTool.h"

#include "Assets/AssetTypes/Animation/BoneSprings/BoneSpringProfile.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "UI/Properties/PropertyTable.h"

namespace Lumina
{
    static const char* ProfileWindowName = "Bone Springs";

    FBoneSpringProfileEditorTool::FBoneSpringProfileEditorTool(IEditorToolContext* Context, CObject* InAsset)
        : FAssetEditorTool(Context, *InAsset->GetName(), InAsset)
    {
    }

    void FBoneSpringProfileEditorTool::OnInitialize()
    {
        FAssetEditorTool::OnInitialize();

        PropertyContext.Provide(&SkeletonCtx);
        GetPropertyTable()->SetContext(&PropertyContext);

        CreateToolWindow(ProfileWindowName, [this](bool /*bFocused*/)
        {
            // Read every frame, so picking a preview skeleton fills the bone pickers at once.
            const CBoneSpringProfile* Profile = GetAsset<CBoneSpringProfile>();
            SkeletonCtx.Skeleton = Profile != nullptr && Profile->Skeleton.IsValid() ? Profile->Skeleton->GetSkeletonResource() : nullptr;

            if (SkeletonCtx.Skeleton == nullptr)
            {
                ImGui::TextDisabled("Pick a preview skeleton to choose bones from its hierarchy.");
            }
            PropertyTable.DrawTree();
        });
    }

    void FBoneSpringProfileEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& /*InDockspaceSize*/) const
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(ProfileWindowName), InDockspaceID);
    }
}
