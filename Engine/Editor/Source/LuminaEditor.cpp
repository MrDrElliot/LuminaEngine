#include "Core/Threading/Thread.h"
#include "LuminaEditor.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include <Core/Engine/Engine.h>
#include <Core/Plugin/PluginManager.h>
#include <Core/Progress/SlowTask.h>
#include <Memory/Memory.h>
#include <Tools/UI/DevelopmentToolUI.h>
#include "Config/Config.h"
#include "Config/EngineSettings.h"
#include "Containers/StringFormat.h"
#include "Cooker/PackageJob.h"
#include "Cooker/PackageRun.h"
#include "Core/CommandLine/CommandLine.h"
#include "FileSystem/FileSystem.h"
#include "GUID/GUID.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Object/Package/Package.h"
#include "Core/UpdateContext.h"
#include "Log/Log.h"
#include "Paths/Paths.h"
#include "Thumbnails/ThumbnailManager.h"
#include "Platform/Process/PlatformProcess.h"
#include "Platform/Time/PlatformTime.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/EditorUI.h"
#include "World/WorldManager.h"

namespace Lumina
{
    EDITOR_API FEditorEngine* Global::GEditorEngine = nullptr;

    FEditorEngine::FEditorEngine() = default;
    FEditorEngine::~FEditorEngine() = default;

    bool FEditorEngine::Init()
    {
        VFS::Mount<VFS::FNativeFileSystem>("/Editor", Paths::Combine(Paths::GetEngineDirectory(), "Editor"));

        Global::GConfig->LoadPath("/Editor/Config");

        MaterialCompiles = MakeUnique<FMaterialCompileScheduler>();
        ParticleCompiles = MakeUnique<FParticleCompileScheduler>();
        PackageJob = MakeUnique<FPackageJob>();
        Service.Initialize();

        if (!FEngine::Init())
        {
            return false;
        }
        if (!IsPackaging())
        {
            PruneDerivedData();
        }
        return true;
    }

    bool FEditorEngine::IsPackaging() const
    {
        return Global::GCommandLine->Has("package");
    }

    void FEditorEngine::PruneDerivedData()
    {
        Jobs::Spawn(Jobs::EJobPriority::Background, [](const FDerivedDataStore* Store, uint64 MaxBytes) -> Jobs::TTask<void>
        {
            constexpr int32 kMaxIdleDays = 30;
            const FDerivedDataPruneResult Result = Store->Prune(MaxBytes, kMaxIdleDays);
            if (Result.FilesRemoved > 0)
            {
                LOG_DISPLAY("Derived data: removed {} old files ({} MB), leaving {} ({} MB).",
                    Result.FilesRemoved, Result.BytesRemoved >> 20, Result.FilesKept, Result.BytesKept >> 20);
            }
            co_return;
        }, &GetDerivedData(), static_cast<uint64>(GetDefault<CEditorSettings>()->DerivedDataMaxGigabytes) << 30);
    }

    void FEditorEngine::Shutdown()
    {
        BuildTool.Stop();

        if (HeadlessTools)
        {
            HeadlessTools->Deinitialize(UpdateContext);
            HeadlessTools.Reset();
        }

        // A cook in progress and queued compiles hold assets, which have to go before the object system does.
        PackageRun.Reset();
        PackageJob.Reset();
        MaterialCompiles.Reset();
        ParticleCompiles.Reset();

        FEngine::Shutdown();
        Service.Retract();
        Platform::ReleaseInstanceLock(ProjectLock);
    }

    FThumbnailManager& FEditorEngine::GetThumbnails()
    {
        CallOnce(ThumbnailsOnce, [this]()
        {
            Thumbnails = MakeUnique<FThumbnailManager>();
            Thumbnails->Initialize();
        });
        return *Thumbnails;
    }

    void FEditorEngine::ReleaseOwnedObjects()
    {
        Thumbnails.Reset();
        FEngine::ReleaseOwnedObjects();
    }

    void FEditorEngine::OnUpdateStage(const FUpdateContext& Context)
    {
        if (Context.GetUpdateStage() != EUpdateStage::FrameStart)
        {
            return;
        }

        // A small budget avoids a hitch while cold thumbnails fill in a few per frame.
        GetThumbnails().ProcessRenderQueue();

        MaterialCompiles->Tick();
        ParticleCompiles->Tick();
        if (PackageRun)
        {
            PackageRun->Tick();
            return;
        }
        PackageJob->Tick();
        Service.Tick(PlatformTime::Seconds());

        if (HeadlessTools)
        {
            HeadlessTools->Tick(Context);
        }
    }

    void FEditorEngine::StartHeadlessTools()
    {
        if (IsPackaging())
        {
            PackageRun = MakeUnique<FPackageRun>(FString(Global::GCommandLine->Get("package").GetValue()));
            return;
        }

        HeadlessTools = MakeUnique<FHeadlessToolHost>();
        HeadlessTools->Initialize();
        if (!GetProjectName().IsEmpty())
        {
            HeadlessTools->OnProjectLoaded();
        }
    }

    FEditorToolHost* FEditorEngine::GetToolHost() const
    {
        if (HeadlessTools)
        {
            return HeadlessTools.Get();
        }
        return FEditorUI::Get();
    }

    TVector<CPackage*> FEditorEngine::GatherDirtyPackages()
    {
        TVector<CPackage*> Packages;
        for (TObjectIterator<CPackage> Itr; Itr; ++Itr)
        {
            CPackage* Package = *Itr;
            if (!Package->HasAnyFlag(OF_MarkedDestroy) && Package->IsDirty())
            {
                Packages.Add(Package);
            }
        }
        return Packages;
    }

    bool FEditorEngine::ClaimStartupProject()
    {
        TOptional<FFixedString> Project = Global::GCommandLine->Get("Project");
        if (!Project.IsSet())
        {
            return true;
        }

        const FFixedString Normalized = Paths::Normalize(FStringView(Project.GetValue()));
        return ClaimProject(Filesystem::IsDirectory(Normalized) ? FStringView(Normalized) : VFS::Parent(Normalized));
    }

    bool FEditorEngine::ClaimProject(FStringView ProjectDirectory)
    {
        // A benchmark opens the project read-only beside whoever is working in it.
        if (Global::GCommandLine->Has("benchmark") || (ProjectLock.IsHeld() && Paths::PathsEqual(ProjectDirectory, LockedProjectDirectory)))
        {
            return true;
        }

        const FFixedString IntermediatesDirectory = Paths::Combine(ProjectDirectory, "Intermediates");
        Filesystem::MakeDirectoryTree(IntermediatesDirectory);

        // Packaging only reads the project, so it runs beside an open editor but not beside another package.
        const FString LockPath = FString(*Paths::Combine(IntermediatesDirectory, IsPackaging() ? "Package.lock" : "Editor.lock"));
        Platform::FInstanceLock NewLock;
        uint32 OwnerId = 0;
        bool bAcquired = Platform::TryAcquireInstanceLock(LockPath, NewLock, OwnerId);

        // A headless editor only serves tools, so a windowed one takes the project over once it has quit.
        if (!bAcquired && !Global::GIsHeadless && FEditorService::AskHeadlessHolderToQuit(ProjectDirectory, OwnerId))
        {
            constexpr double HandOverSeconds = 60.0;
            const double Deadline = PlatformTime::Seconds() + HandOverSeconds;
            while (!bAcquired && PlatformTime::Seconds() < Deadline)
            {
                PlatformTime::SleepMilliseconds(100);
                bAcquired = Platform::TryAcquireInstanceLock(LockPath, NewLock, OwnerId);
            }
        }

        if (!bAcquired)
        {
            if (IsPackaging())
            {
                FPackageStatus Refused;
                Refused.Stage = EPackageStage::Failed;
                Refused.Error = Format("Process {} is already making a package of this project.", OwnerId);
                PackageMessages::Send(PackageMessages::Write(Refused));
                return false;
            }
            if (Global::GIsHeadless)
            {
                LOG_ERROR("'{}' is held by another editor (process {}), so this headless editor cannot serve it.", ProjectDirectory, OwnerId);
                return false;
            }
            LOG_WARN("'{}' is already open in another editor (process {}), so it was not opened here.", ProjectDirectory, OwnerId);
            ImGuiX::Notifications::NotifyWarning("That project is already open in another editor window.");
            Platform::FocusProcessWindow(OwnerId);
            return false;
        }

        Platform::ReleaseInstanceLock(ProjectLock);
        ProjectLock = NewLock;
        LockedProjectDirectory = FStringView(ProjectDirectory.GetData(), ProjectDirectory.Len());
        if (!IsPackaging())
        {
            Service.SetProjectDirectory(ProjectDirectory);
        }
        return true;
    }

    IDevelopmentToolUI* FEditorEngine::CreateDevelopmentTools()
    {
        return Memory::New<FEditorUI>();
    }
}
