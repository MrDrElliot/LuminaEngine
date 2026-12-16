#pragma once

#include "Memory/SmartPtr.h"
#include "UI/Tools/EditorToolHost.h"

namespace Lumina
{
    class CWorld;
    class FUpdateContext;
}

namespace Lumina
{
    // The world editor of a headless editor, which serves the scene to tools and never draws or takes input.
    class EDITOR_API FHeadlessToolHost final : public FEditorToolHost
    {
    public:

        FHeadlessToolHost() = default;
        ~FHeadlessToolHost() override = default;
        LE_NO_COPYMOVE(FHeadlessToolHost);

        void Initialize();
        void Deinitialize(const FUpdateContext& UpdateContext);
        void Tick(const FUpdateContext& UpdateContext);

        // Called once the project is mounted, since the startup map lives in its content.
        void OnProjectLoaded();

        void PushModal(const FString& Title, ImVec2 Size, TMoveOnlyFunction<bool()> DrawFunction) override;
        void OpenAssetEditor(const FGuid& AssetGUID) override;
        void OpenFileEditor(FStringView VirtualPath) override;
        void OpenScriptEditor(FStringView ScriptPath) override;
        void OpenScriptInExternalEditor(FStringView ScriptPath, int32 Line) override;
        FEditorTool* FindFileEditor(FStringView VirtualPath) const override { return nullptr; }
        void BrowseToAsset(FStringView VirtualPath) override {}
        FAssetDataPtr GetContentBrowserSelectedAsset() const override { return nullptr; }
        void SaveAllDirtyPackages() override;
        void SavePackages(TVector<CPackage*> Packages) override;
        void OpenPropertyMatrix(TVector<FGuid> Assets) override {}
        void OpenSettings(CClass* Page, FStringView Search = {}) override {}
        bool ConfirmWritable(TVector<FString> VirtualPaths, TMoveOnlyFunction<void()> Then, bool bThenSaves = true) override;

    private:

        FDelegateHandle PendingStartupMapHandle;
    };
}
