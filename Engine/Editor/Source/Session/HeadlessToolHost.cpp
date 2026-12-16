#include "EditorPCH.h"

#include "Session/HeadlessToolHost.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Core/Object/Package/Package.h"
#include "FileSystem/FileSystem.h"
#include "LuminaEditor.h"
#include "UI/Tools/WorldEditorTool.h"
#include "World/World.h"

namespace Lumina
{
    void FHeadlessToolHost::Initialize()
    {
        FObjectReferenceProviders::Register(this);

        // Held through a TStrongObjectPtr, since opening the startup map hands the tool a different world and frees this.
        TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, "Transient World", FGuid::New(), OF_Transient);
        WorldEditorTool = CreateTool<FWorldEditorTool>(this, World.Get());
        AddPendingTools();
    }

    void FHeadlessToolHost::Deinitialize(const FUpdateContext& UpdateContext)
    {
        if (PendingStartupMapHandle.IsValid())
        {
            FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(PendingStartupMapHandle);
            PendingStartupMapHandle = {};
        }

        AddPendingTools();
        ToolsPendingDestroy.Reset();
        while (!EditorTools.IsEmpty())
        {
            DestroyTool(UpdateContext, EditorTools[0]);
        }

        FObjectReferenceProviders::Unregister(this);
    }

    void FHeadlessToolHost::Tick(const FUpdateContext& UpdateContext)
    {
        AddPendingTools();

        FEditorTool* Doomed = nullptr;
        while (ToolsPendingDestroy.Dequeue(Doomed))
        {
            if (Algo::Contains(EditorTools, Doomed))
            {
                DestroyTool(UpdateContext, Doomed);
            }
        }

        // Kept ticking, so transforms and editor systems settle between calls the way a visible tab's do.
        for (FEditorTool* Tool : EditorTools)
        {
            if (CWorld* ToolWorld = Tool->GetWorld())
            {
                ToolWorld->SetActive(true);
            }
        }
    }

    void FHeadlessToolHost::OnProjectLoaded()
    {
        if (TryOpenEditorStartupMap())
        {
            return;
        }

        PendingStartupMapHandle = FAssetRegistry::Get().GetOnAssetRegistryUpdated().AddLambda([this]
        {
            if (TryOpenEditorStartupMap() && PendingStartupMapHandle.IsValid())
            {
                FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(PendingStartupMapHandle);
                PendingStartupMapHandle = {};
            }
        });
    }

    void FHeadlessToolHost::PushModal(const FString& Title, ImVec2 Size, TMoveOnlyFunction<bool()> DrawFunction)
    {
        LOG_WARN("'{}' needs an answer that a headless editor cannot give, so it was dismissed.", Title);
    }

    void FHeadlessToolHost::OpenAssetEditor(const FGuid& AssetGUID)
    {
        CObject* Asset = CPackage::LoadAssetGraph(AssetGUID);
        if (Asset == nullptr)
        {
            LOG_ERROR("Asset {} did not load, so it was not opened.", AssetGUID.ToString());
            return;
        }

        CWorld* World = Cast<CWorld>(Asset);
        if (World == nullptr)
        {
            LOG_WARN("'{}' is not a world, and a headless editor opens only worlds.", Asset->GetName().ToString());
            return;
        }

        WorldEditorTool->StopAllSimulations();
        WorldEditorTool->OpenWorld(World);
    }

    void FHeadlessToolHost::OpenFileEditor(FStringView VirtualPath)
    {
        LOG_WARN("A headless editor has no file editor, so '{}' was not opened.", VirtualPath);
    }

    void FHeadlessToolHost::OpenScriptEditor(FStringView ScriptPath)
    {
        OpenFileEditor(ScriptPath);
    }

    void FHeadlessToolHost::OpenScriptInExternalEditor(FStringView ScriptPath, int32 Line)
    {
        OpenFileEditor(ScriptPath);
    }

    void FHeadlessToolHost::SaveAllDirtyPackages()
    {
        Global::GEditorEngine->GetMaterialCompiles().FinishPendingRecompiles();
        SavePackages(GatherUnsavedPackages());
    }

    void FHeadlessToolHost::SavePackages(TVector<CPackage*> Packages)
    {
        for (const FString& Failed : SavePackagesSilently(Packages).FailedPaths)
        {
            LOG_ERROR("'{}' failed to save.", Failed);
        }
    }

    bool FHeadlessToolHost::ConfirmWritable(TVector<FString> VirtualPaths, TMoveOnlyFunction<void()> Then, bool bThenSaves)
    {
        bool bAllWritable = true;
        for (const FString& Path : VirtualPaths)
        {
            if (VFS::IsReadOnlyOnDisk(Path.View()))
            {
                LOG_ERROR("'{}' is read-only on disk, so it was left as it is.", Path);
                bAllWritable = false;
            }
        }
        return bAllWritable;
    }
}
