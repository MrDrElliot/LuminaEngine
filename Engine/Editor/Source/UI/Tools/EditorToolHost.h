#pragma once

#include "Containers/Function.h"
#include "Containers/Queue.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Delegates/Delegate.h"
#include "Core/Object/ObjectReferenceProvider.h"
#include "EditorToolContext.h"

namespace Lumina
{
    class CObject;
    class CPackage;
    class FEditorTool;
    class FUpdateContext;
    class FWorldEditorTool;
}

namespace Lumina
{
    // Owns the open tools and finds them by tab, asset or type, whether the editor draws them or runs headless.
    class EDITOR_API FEditorToolHost : public IEditorToolContext, public IObjectReferenceProvider
    {
    public:

        // One open tab as an outside caller sees it, with its window name, what it edits and whether it can go.
        struct FTabInfo
        {
            FString Name;
            FString Id;
            FString AssetGuid;
            bool    bUnsaved  = false;
            bool    bFocused  = false;
            bool    bClosable = false;
        };

        FEditorToolHost();
        ~FEditorToolHost() override;
        LE_NO_COPYMOVE(FEditorToolHost);

        const char* GetReferenceProviderName() const override { return "editor tools"; }
        void VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func) override;

        template<typename T, typename... Args>
        requires std::is_base_of_v<FEditorTool, T> && std::is_constructible_v<T, Args...>
        T* CreateTool(Args&&... args);

        template<typename T>
        requires std::is_base_of_v<FEditorTool, T>
        NODISCARD T* FindTool() const;

        void DestroyTool(const FUpdateContext& UpdateContext, FEditorTool* Tool);
        void AddPendingTools();

        NODISCARD FWorldEditorTool* GetWorldEditor() const { return WorldEditorTool; }

        // The tool editing this asset, or null when nothing has it open.
        NODISCARD FEditorTool* FindAssetEditor(CObject* Asset) const;

        void ForEachTab(const TFunction<void(const FTabInfo&)>& Functor) const;

        // Resolves a full window name, the id after its ###, or a unique case-insensitive substring.
        NODISCARD FEditorTool* FindTab(FStringView Name, FString& OutError) const;

        // Closes as the tab's X would, and false with a reason for the world editor or an unsaved tab kept.
        bool CloseTab(FStringView Name, bool bDiscardUnsaved, FString& OutError);

        const FString& GetSceneTargetTab() const { return SceneTargetTab; }
        void SetSceneTargetTab(FString InTab) { SceneTargetTab = Move(InTab); }

        NODISCARD TSpan<FEditorTool* const> GetTools() const { return EditorTools; }
        NODISCARD FEditorTool* FindToolByTypeID(uint32 TypeID) const;

        NODISCARD virtual bool CanCloseTool(const FEditorTool* Tool) const;

        // Queues the close, which a host that draws can answer differently, such as by putting a drawer back in the footer.
        virtual void RequestCloseTool(FEditorTool* Tool);

        void OnDestroyAsset(CObject* InAsset) override;

        // The asset editor of the package, else the tool whose world lives in it.
        NODISCARD FEditorTool* FindToolForPackage(const CPackage* Package) const;

        // Dirty, or an open world whose package stays clean while its external entities wait to be written.
        NODISCARD bool IsPackageUnsaved(const CPackage* Package) const;
        NODISCARD TVector<CPackage*> GatherUnsavedPackages() const;

        struct FSaveAllResult
        {
            uint32           Saved = 0;
            TVector<FString> FailedPaths;
        };

        // Save All without the toasts, reporting what it wrote and which packages refused.
        FSaveAllResult SaveAllDirtyPackagesSilently();
        FSaveAllResult SavePackagesSilently(const TVector<CPackage*>& Packages);

    protected:

        // Shared tail of tool creation, passing nullptr through so registry-driven creation chains without null checks.
        FEditorTool* FinalizeNewTool(FEditorTool* Tool);

        // Opens Project.EditorStartupMap in the world editor, trying again after each asset scan until it has been found.
        void OpenEditorStartupMap();
        void StopWaitingForStartupMap();

        NODISCARD virtual bool IsToolFocused(const FEditorTool* Tool) const { return false; }

        // Drops whatever else the host keeps about Tool, just before it is deinitialized and freed.
        virtual void OnToolDestroyed(FEditorTool* Tool) {}

        FWorldEditorTool*                   WorldEditorTool = nullptr;
        TVector<FEditorTool*>               EditorTools;
        THashMap<CObject*, FEditorTool*>    ActiveAssetTools;
        TQueue<FEditorTool*>                ToolsPendingAdd;
        TQueue<FEditorTool*>                ToolsPendingDestroy;
        FString                             SceneTargetTab;

    private:

        // False while discovery has not reached the map yet.
        bool TryOpenEditorStartupMap();

        FDelegateHandle                     StartupMapHandle;
        FDelegateHandle                     ScriptsWillReloadHandle;
    };

    template <typename T, typename ... Args>
    requires std::is_base_of_v<FEditorTool, T> && std::is_constructible_v<T, Args...>
    T* FEditorToolHost::CreateTool(Args&&... args)
    {
        return static_cast<T*>(FinalizeNewTool(Memory::New<T>(std::forward<Args>(args)...)));
    }

    template <typename T>
    requires std::is_base_of_v<FEditorTool, T>
    T* FEditorToolHost::FindTool() const
    {
        return static_cast<T*>(FindToolByTypeID(T::s_toolTypeID));
    }
}
