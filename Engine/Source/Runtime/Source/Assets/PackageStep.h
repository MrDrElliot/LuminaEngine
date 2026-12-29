#pragma once

#include "Assets/AssetRegistry/CookRoot.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectMacros.h"
#include "PackageStep.generated.h"

namespace Lumina
{
    // The package a run is making.
    REFLECT()
    struct RUNTIME_API SPackageInfo
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        FString OutputDirectory;

        // Empty when the run only cooks, and names a file that exists from OnPackaged on.
        PROPERTY(Hidden)
        FString Executable;

        // Such as Windows64.
        PROPERTY(Hidden)
        FString Platform;

        // Such as Shipping.
        PROPERTY(Hidden)
        FString Configuration;

        PROPERTY(Hidden)
        bool bServer = false;
    };

    enum class EPackageStepMessage : uint8
    {
        Info,
        Warning,
        Error,
    };

    // A project's own part in making a package. Every class derived from it, in C++ or C#, runs in each package, by name.
    REFLECT(Scriptable)
    class RUNTIME_API CPackageStep : public CObject
    {
        GENERATED_BODY()

    public:

        // Answered on the default object before an instance exists.
        FUNCTION()
        virtual bool ShouldCreate() { return true; }

        // Runs before anything is cooked, which is the time to call AddAsset and AddFile. An error here ends the run.
        FUNCTION()
        virtual void OnBeforeCook() {}

        // Runs for each asset that fits an object property named Asset, which holds it. Changes to its properties ship and leave the project alone, but the entities of a world must only be read.
        FUNCTION()
        virtual void OnCookAsset() {}

        // Runs once the package is finished and has been started as a check, which is the time to sign or upload it.
        FUNCTION()
        virtual void OnPackaged() {}

        // Ships an asset nothing refers to, or a folder of them when the path ends in a slash. Naming one of the project's content packs ships it in that.
        FUNCTION()
        void AddAsset(const FString& Path, const FString& ContentPack);

        // Ships a file from this computer, which the game reads at a path such as /Extras/Version.txt.
        FUNCTION()
        void AddFile(const FString& File, const FString& PackagePath) { Files.Add({ File, PackagePath }); }

        FUNCTION()
        void AddInfo(const FString& Message) { Messages.Add({ Message, EPackageStepMessage::Info }); }

        FUNCTION()
        void AddWarning(const FString& Message) { Messages.Add({ Message, EPackageStepMessage::Warning }); }

        // Fails the package once the run has listed everything wrong with it.
        FUNCTION()
        void AddError(const FString& Message) { Messages.Add({ Message, EPackageStepMessage::Error }); }

        PROPERTY(Hidden)
        SPackageInfo Package;

    private:

        friend class FPackageSteps;

        struct FFile
        {
            FString File;
            FString PackagePath;
        };

        struct FMessage
        {
            FString             Text;
            EPackageStepMessage Kind;
        };

        TVector<FCookRoot> Assets;
        TVector<FFile>     Files;
        TVector<FMessage>  Messages;
    };
}
