#pragma once

#include "Assets/PackageStep.h"
#include "Containers/Name.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "UI/Tools/Transactions/ObjectSnapshotCommand.h"

namespace Lumina
{
    class CPackage;
    class FPackageLog;

    // What the steps changed in an asset, which is put back when this goes, so only the package has it.
    class FPackageStepEdit
    {
    public:
        LE_NO_COPYMOVE(FPackageStepEdit);
        explicit FPackageStepEdit(CObject& InAsset);
        ~FPackageStepEdit();

        // Lets the asset rebuild whatever follows from its properties, if any of them changed.
        void Apply();

    private:
        CObject&               Asset;
        FObjectSnapshotCommand Snapshot;
        bool                   bWasDirty = false;
    };

    // One of every packaging step the project has, held from the start of a cook to the end of its run. Main thread only.
    class EDITOR_API FPackageSteps
    {
    public:
        FPackageSteps(SPackageInfo Package, FPackageLog& InLog);

        void BeforeCook();
        void Packaged();

        // Whether any step has a say in assets of this class, which then have to be loaded and cooked afresh.
        NODISCARD bool Wants(const FName& AssetClass) const;

        // Runs the steps on Asset. Hold the result until the asset is saved.
        NODISCARD TUniquePtr<FPackageStepEdit> CookAsset(CObject& Asset);

        NODISCARD TVector<FCookRoot> GetAssets() const;

        // Hands Func the file on this computer and its path in the package.
        template<typename TFunc>
        void ForEachFile(TFunc&& Func) const
        {
            for (const TStrongObjectPtr<CPackageStep>& Step : Steps)
            {
                for (const CPackageStep::FFile& File : Step->Files)
                {
                    Func(File.File, File.PackagePath);
                }
            }
        }

    private:
        void Report(CPackageStep& Step) const;

        TVector<TStrongObjectPtr<CPackageStep>> Steps;
        FPackageLog&                            Log;
    };
}
