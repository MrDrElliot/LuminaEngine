#pragma once

#include "Core/Engine/Engine.h"
#include "Core/Threading/Thread.h"
#include "Memory/SmartPtr.h"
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

        /**
         * Creates a new project on disk from the Blank template.
         * Returns true on success and fills OutProjectFile with the absolute
         * path to the generated .lproject. On failure, returns false and
         * writes a human-readable reason into OutError.
         */
        bool CreateProject(FStringView NewProjectName, FStringView NewProjectPath, FFixedString& OutProjectFile, FString& OutError);

        /**
         * Scaffolds a new project-local plugin from the Plugin template into
         * <ProjectPath>/Plugins/<NewPluginName>/, emitting the .lplugin and a
         * Runtime + Editor module pair with their Build.cs. Requires a loaded
         * project. Returns true and fills OutPluginDir with the plugin folder;
         * on failure returns false with a reason in OutError. Regenerate the
         * project (GenerateProjectFiles) afterward so the new modules build.
         */
        bool CreatePlugin(FStringView NewPluginName, FStringView Description, FFixedString& OutPluginDir, FString& OutError);

        // Runs this engine's build tool on a worker and streams its output to the log. False when it cannot start.
        bool GenerateProjectFiles(FStringView ProjectDirectory);

        // Claims the --Project one before any window opens. False when another editor has it, which then gets focus.
        bool ClaimStartupProject();

    protected:

        /** Editor doesn't auto-load a runtime world; the user picks one via the editor UI. */
        void LoadStartupMap() override {}

        bool ClaimProject(FStringView ProjectDirectory) override;
        void StartHeadlessTools() override;

    protected:

        void ReleaseOwnedObjects() override;

    private:

        void StopGeneratingProjectFiles();
        void PruneDerivedData();

        FThread                 ProjectFilesWorker;
        Platform::FInstanceLock ProjectLock;
        FFixedString            LockedProjectDirectory;

        TUniquePtr<FMaterialCompileScheduler> MaterialCompiles;
        TUniquePtr<FParticleCompileScheduler> ParticleCompiles;
        TUniquePtr<FPackageJob>               PackageJob;
        FEditorService                        Service;
        TUniquePtr<FHeadlessToolHost>         HeadlessTools;
        FOnceFlag                             ThumbnailsOnce;
        TUniquePtr<FThumbnailManager>         Thumbnails;
    };
    
    
    
}
