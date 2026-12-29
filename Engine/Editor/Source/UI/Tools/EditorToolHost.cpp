#include "EditorPCH.h"

#include "UI/Tools/EditorToolHost.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Config/EngineSettings.h"
#include "Containers/Algorithm.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Object/Package/Package.h"
#include "LuminaEditor.h"
#include "Core/Object/Class.h"
#include "FileSystem/FileSystem.h"
#include "UI/CodeEditor/CodeDocument.h"
#include "UI/Tools/EditorTool.h"
#include "UI/Tools/WorldEditorTool.h"
#include "World/World.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina
{
    FEditorToolHost::FEditorToolHost()
    {
        // A reload can free the copied component's type and change what its bytes mean.
        ScriptsWillReloadHandle = FCoreDelegates::OnScriptsWillReload.AddLambda([this] { GetComponentClipboard() = {}; });
    }

    FEditorToolHost::~FEditorToolHost()
    {
        FCoreDelegates::OnScriptsWillReload.Remove(ScriptsWillReloadHandle);
    }

    void FEditorToolHost::VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func)
    {
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool != nullptr)
            {
                Tool->VisitObjectReferences(Func);
            }
        }

        // Keyed by the asset, so a repointed key is a rebuilt table since in-place it would sit in its old hash bucket.
        THashMap<CObject*, FEditorTool*> Rebuilt;
        Rebuilt.Reserve(ActiveAssetTools.Num());
        for (const auto& [Asset, Tool] : ActiveAssetTools)
        {
            if (CObject* const Replacement = Func(Asset))
            {
                Rebuilt.Add(Replacement, Tool);
            }
        }
        ActiveAssetTools = Move(Rebuilt);
    }

    void FEditorToolHost::DestroyTool(const FUpdateContext& UpdateContext, FEditorTool* Tool)
    {
        const int32 ToolIndex = EditorTools.Find(Tool);
        ASSERT(ToolIndex != Constants::kIndexNone);

        EditorTools.RemoveAt(ToolIndex);

        const auto AssetItr = Algo::FindIf(ActiveAssetTools, [Tool](const auto& Pair) { return Pair.Value == Tool; });
        if (AssetItr != ActiveAssetTools.end())
        {
            ActiveAssetTools.Remove(AssetItr);
        }

        if (Tool == WorldEditorTool)
        {
            WorldEditorTool = nullptr;
        }

        OnToolDestroyed(Tool);

        Tool->Deinitialize(UpdateContext);
        Memory::Delete(Tool);
    }

    void FEditorToolHost::OnDestroyAsset(CObject* InAsset)
    {
        // A scene's undo can restore an instance of the deleted prefab, which then lives on unlinked until the next load culls it.
        if (InAsset != nullptr && InAsset->IsA<CPrefab>())
        {
            bool bCleared = false;
            for (FEditorTool* Tool : EditorTools)
            {
                if (Tool->AsSceneEditor() != nullptr)
                {
                    Tool->DiscardUndoHistory();
                    bCleared = true;
                }
            }
            if (bCleared)
            {
                ImGuiX::Notifications::NotifyInfo("Undo history was cleared, since it could restore instances of the deleted prefab.");
            }
        }
    }

    FEditorToolHost::FSaveAllResult FEditorToolHost::SaveAllDirtyPackagesSilently()
    {
        Global::GEditorEngine->GetMaterialCompiles().FinishPendingRecompiles();
        return SavePackagesSilently(GatherUnsavedPackages());
    }

    FEditorToolHost::FSaveAllResult FEditorToolHost::SavePackagesSilently(const TVector<CPackage*>& Packages)
    {
        FSaveAllResult Result;

        // Same routing as Save All, so an open tool still does its type-specific save work.
        for (CPackage* Package : Packages)
        {
            if (!IsPackageUnsaved(Package))
            {
                continue;
            }

            if (FEditorTool* Tool = FindToolForPackage(Package))
            {
                Tool->OnSave();
            }
            else
            {
                (void)CPackage::SavePackage(Package, Package->GetPackagePath());
            }

            if (IsPackageUnsaved(Package))
            {
                Result.FailedPaths.Emplace(*Package->GetPackagePath());
                continue;
            }
            ++Result.Saved;
        }

        return Result;
    }

    TVector<CPackage*> FEditorToolHost::GatherUnsavedPackages() const
    {
        TVector<CPackage*> Packages = FEditorEngine::GatherDirtyPackages();
        for (FEditorTool* Tool : EditorTools)
        {
            CWorld* ToolWorld = Tool != nullptr ? Tool->GetWorld() : nullptr;
            CPackage* WorldPackage = ToolWorld != nullptr ? ToolWorld->GetPackage() : nullptr;
            if (!Algo::Contains(Packages, WorldPackage) && IsPackageUnsaved(WorldPackage))
            {
                Packages.Add(WorldPackage);
            }
        }
        return Packages;
    }

    FEditorTool* FEditorToolHost::FindToolForPackage(const CPackage* Package) const
    {
        for (const auto& [Asset, Tool] : ActiveAssetTools)
        {
            if (Asset != nullptr && Tool != nullptr && Asset->GetPackage() == Package)
            {
                return Tool;
            }
        }
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool != nullptr && Tool->GetWorld() != nullptr && Tool->GetWorld()->GetPackage() == Package)
            {
                return Tool;
            }
        }
        return nullptr;
    }

    bool FEditorToolHost::IsPackageUnsaved(const CPackage* Package) const
    {
        // A package awaiting the deferred destroy drain has nothing to save.
        if (Package == nullptr || Package->HasAnyFlag(OF_MarkedDestroy))
        {
            return false;
        }
        if (Package->IsDirty())
        {
            return true;
        }

        const FEditorTool* Tool = FindToolForPackage(Package);
        CWorld* ToolWorld = Tool != nullptr ? Tool->GetWorld() : nullptr;
        return ToolWorld != nullptr && ToolWorld->GetPackage() == Package && !ToolWorld->GetExternalEntityChanges().IsEmpty();
    }

    bool FEditorToolHost::CanCloseTool(const FEditorTool* Tool) const
    {
        return Tool != nullptr && Tool != WorldEditorTool;
    }

    void FEditorToolHost::RequestCloseTool(FEditorTool* Tool)
    {
        if (CanCloseTool(Tool))
        {
            ToolsPendingDestroy.Enqueue(Tool);
        }
    }

    FEditorTool* FEditorToolHost::FindAssetEditor(CObject* Asset) const
    {
        if (Asset == nullptr)
        {
            return nullptr;
        }

        const auto Itr = ActiveAssetTools.Find(Asset);
        return Itr != nullptr ? (*Itr) : nullptr;
    }

    void FEditorToolHost::ForEachTab(const TFunction<void(const FTabInfo&)>& Functor) const
    {
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool == nullptr)
            {
                continue;
            }

            FTabInfo Info;
            Info.Name      = FString(*Tool->GetToolName());
            Info.bUnsaved  = Tool->IsUnsavedDocument();
            Info.bFocused  = IsToolFocused(Tool);
            Info.bClosable = CanCloseTool(Tool);

            // The window name carries an icon glyph, so the id after ### is what a caller can retype.
            const int32 Hash = Info.Name.Find("###");
            Info.Id = Hash == Constants::kIndexNone ? Info.Name : Info.Name.Mid(Hash + 3);

            for (const auto& [Asset, OpenTool] : ActiveAssetTools)
            {
                if (OpenTool == Tool && Asset != nullptr)
                {
                    Info.AssetGuid = FString(*Asset->GetGUID().ToString());
                    break;
                }
            }

            Functor(Info);
        }
    }

    FEditorTool* FEditorToolHost::FindTab(FStringView Name, FString& OutError) const
    {
        FEditorTool* Partial = nullptr;
        int32 PartialCount = 0;

        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool == nullptr)
            {
                continue;
            }

            const FStringView Full(*Tool->GetToolName());
            const int32 Hash = Full.Find("###");
            const FStringView Id = Hash == Constants::kIndexNone ? FStringView() : Full.Mid(Hash + 3);

            if (Full == Name || (!Id.IsEmpty() && Id == Name))
            {
                return Tool;
            }

            if (CodeText::FindIgnoreCase(Full, Name, 0) >= 0)
            {
                Partial = Tool;
                ++PartialCount;
            }
        }

        if (PartialCount == 1)
        {
            return Partial;
        }

        OutError = PartialCount == 0
            ? Lumina::Format("No tab is named '{}'.", Name)
            : Lumina::Format("'{}' matches {} tabs; use the id from the tab list.", Name, PartialCount);
        return nullptr;
    }

    bool FEditorToolHost::CloseTab(FStringView Name, bool bDiscardUnsaved, FString& OutError)
    {
        FEditorTool* Tool = FindTab(Name, OutError);
        if (Tool == nullptr)
        {
            return false;
        }

        if (!CanCloseTool(Tool))
        {
            OutError = Lumina::Format("'{}' cannot be closed.", Name);
            return false;
        }

        if (Tool->IsUnsavedDocument())
        {
            if (!bDiscardUnsaved)
            {
                OutError = Lumina::Format("'{}' has unsaved changes. Save it, or pass bDiscardUnsaved.", Name);
                return false;
            }
            Tool->DiscardUnsavedEdits();
        }

        RequestCloseTool(Tool);
        return true;
    }

    FEditorTool* FEditorToolHost::FinalizeNewTool(FEditorTool* Tool)
    {
        if (Tool != nullptr)
        {
            Tool->Initialize();
            ToolsPendingAdd.Enqueue(Tool);
        }

        return Tool;
    }

    FEditorTool* FEditorToolHost::FindToolByTypeID(uint32 TypeID) const
    {
        // The tool list stays under about twenty and this runs at menu-draw frequency, not per frame.
        for (FEditorTool* Tool : EditorTools)
        {
            if (Tool->GetUniqueTypeID() == TypeID)
            {
                return Tool;
            }
        }
        return nullptr;
    }

    void FEditorToolHost::AddPendingTools()
    {
        FEditorTool* NewTool = nullptr;
        while (ToolsPendingAdd.Dequeue(NewTool))
        {
            EditorTools.Add(NewTool);
        }
    }

    void FEditorToolHost::OpenEditorStartupMap()
    {
        StopWaitingForStartupMap();
        if (!TryOpenEditorStartupMap())
        {
            StartupMapHandle = FAssetRegistry::Get().GetOnAssetRegistryUpdated().AddLambda([this]
            {
                if (TryOpenEditorStartupMap())
                {
                    StopWaitingForStartupMap();
                }
            });
        }
    }

    void FEditorToolHost::StopWaitingForStartupMap()
    {
        if (StartupMapHandle.IsValid())
        {
            FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(StartupMapHandle);
            StartupMapHandle = {};
        }
    }

    bool FEditorToolHost::TryOpenEditorStartupMap()
    {
        const FString RawEditorStartupMap = GetDefault<CProjectSettings>()->EditorStartupMap.GetPath();
        if (RawEditorStartupMap.IsEmpty())
        {
            LOG_INFO("No Project.EditorStartupMap set; opening no map.");
            return true;   // settled, nothing to wait for
        }

        // Tolerate legacy absolute paths from before the path resolver, same as FEngine::LoadStartupMap.
        const FFixedString EditorStartupMapFixed = VFS::ResolveToVirtualPath(RawEditorStartupMap);
        const FString EditorStartupMap(*EditorStartupMapFixed, EditorStartupMapFixed.Len());

        // A map on disk is invisible until discovery walks it, which is why the caller retries.
        if (FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(EditorStartupMap))
        {
            OpenAssetEditor(Data->AssetGUID);

            // OpenAssetEditor returns silently on failure, so logging before the call faked a success.
            const CWorld* Opened = WorldEditorTool->GetWorld();
            if (Opened != nullptr && Opened->GetGUID() == Data->AssetGUID)
            {
                LOG_DISPLAY("Opened editor startup map '{}' (resolved '{}').",
                            *RawEditorStartupMap, *EditorStartupMap);
            }
            else
            {
                LOG_ERROR("Editor startup map '{}' (resolved '{}') did not open; staying on the current world. "
                          "The package failed to load, or that path is not a world asset.",
                          *RawEditorStartupMap, *EditorStartupMap);
            }

            return true;
        }

        return false;
    }
}
