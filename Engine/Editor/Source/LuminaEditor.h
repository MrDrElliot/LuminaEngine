#pragma once

#include "Core/Engine/Engine.h"
#include "Memory/SmartPtr.h"
#include "Module/BuildTool.h"
#include "Particles/ParticleCompileScheduler.h"
#include "Platform/Process/PlatformProcess.h"
#include "Service/EditorService.h"
#include "Session/HeadlessToolHost.h"
#include "Thumbnails/ThumbnailManager.h"
#include "UI/Tools/NodeGraph/Material/MaterialCompileScheduler.h"

namespace Lumina
{
    class CPackage;
    class FEditorEngine;
    class FPackageJob;
    class FPackageRun;

    namespace Global
    {
        EDITOR_API extern FEditorEngine* GEditorEngine;
    }
    
    class EDITOR_API FEditorEngine : public FEngine
    {
    public:
        FEditorEngine();
        ~FEditorEngine() override;

        bool Init() override;
        void Shutdown() override;
        void OnUpdateStage(const FUpdateContext& Context) override;

        // Run whether or not the editor UI is up, so a headless editor compiles the same as a windowed one.
        FMaterialCompileScheduler& GetMaterialCompiles() { return *MaterialCompiles; }

        // Built on first use, since the editor UI asks for it partway through engine init.
        FThumbnailManager& GetThumbnails();
        FParticleCompileScheduler& GetParticleCompiles() { return *ParticleCompiles; }

        FPackageJob& GetPackageJob() { return *PackageJob; }

        FEditorService& GetService() { return Service; }

        // The UI's tools in a windowed editor, the headless host's otherwise, and null before either starts.
        NODISCARD FEditorToolHost* GetToolHost() const;

        // Every package changed in memory, leaving out any waiting on its deferred destroy.
        static TVector<CPackage*> GatherDirtyPackages();

        #if WITH_EDITOR
        IDevelopmentToolUI* CreateDevelopmentTools() override;
        #endif

        // Starts new projects and plugins, which keeps working after the dialog that asked has closed.
        FBuildTool& GetBuildTool() { return BuildTool; }

        // Claims the --Project one before any window opens. False when another editor has it, which then gets focus.
        bool ClaimStartupProject();

        bool IsPackaging() const override;

    protected:

        /** Editor doesn't auto-load a runtime world; the user picks one via the editor UI. */
        void LoadStartupMap() override {}

        bool ClaimProject(FStringView ProjectDirectory) override;
        void StartHeadlessTools() override;

    protected:

        void ReleaseOwnedObjects() override;

    private:

        void PruneDerivedData();

        FBuildTool              BuildTool;
        Platform::FInstanceLock ProjectLock;
        FFixedString            LockedProjectDirectory;

        TUniquePtr<FMaterialCompileScheduler> MaterialCompiles;
        TUniquePtr<FParticleCompileScheduler> ParticleCompiles;
        TUniquePtr<FPackageJob>               PackageJob;
        TUniquePtr<FPackageRun>               PackageRun;
        FEditorService                        Service;
        TUniquePtr<FHeadlessToolHost>         HeadlessTools;
        FOnceFlag                             ThumbnailsOnce;
        TUniquePtr<FThumbnailManager>         Thumbnails;
    };
    
    
    
}
