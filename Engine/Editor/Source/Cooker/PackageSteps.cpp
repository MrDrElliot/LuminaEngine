#include "PackageSteps.h"

#include "Assets/AssetProperty.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Object/ProjectClass.h"
#include "PackageLog.h"

namespace Lumina
{
    FPackageStepEdit::FPackageStepEdit(CObject& InAsset)
        : Asset(InAsset)
        , Snapshot(&InAsset, FName("Package Step"))
        , bWasDirty(InAsset.GetPackage()->IsDirty())
    {
    }

    void FPackageStepEdit::Apply()
    {
        Snapshot.Finalize();
        if (!Snapshot.IsNoOp())
        {
            Asset.PostPropertyChange(nullptr);
        }
    }

    FPackageStepEdit::~FPackageStepEdit()
    {
        if (!Snapshot.IsNoOp())
        {
            Snapshot.Undo();
        }
        if (!bWasDirty)
        {
            Asset.GetPackage()->ClearDirty();
        }
    }

    FPackageSteps::FPackageSteps(SPackageInfo Package, FPackageLog& InLog)
        : Log(InLog)
    {
        for (CClass* Class : FindProjectClasses<CPackageStep>())
        {
            Steps.Add(NewObject<CPackageStep>(Class));
            Steps.Last()->Package = Package;
        }
    }

    void FPackageSteps::BeforeCook()
    {
        for (const TStrongObjectPtr<CPackageStep>& Step : Steps)
        {
            Log.Info(Format("Running the packaging step {}", Step->GetClass()->GetName()));
            Step->OnBeforeCook();
            Report(*Step);
        }
    }

    void FPackageSteps::Packaged()
    {
        for (const TStrongObjectPtr<CPackageStep>& Step : Steps)
        {
            Step->OnPackaged();
            Report(*Step);
        }
    }

    bool FPackageSteps::Wants(const FName& AssetClass) const
    {
        const CClass* const Class = Steps.IsEmpty() ? nullptr : FindObject<CClass>(AssetClass);
        return Class != nullptr && Algo::AnyOf(Steps, [Class](const TStrongObjectPtr<CPackageStep>& Step)
        {
            const FObjectProperty* const Property = FindAssetProperty(Step->GetClass());
            return Property != nullptr && Class->IsChildOf(Property->GetPropertyClass());
        });
    }

    TUniquePtr<FPackageStepEdit> FPackageSteps::CookAsset(CObject& Asset)
    {
        TUniquePtr<FPackageStepEdit> Edit = MakeUnique<FPackageStepEdit>(Asset);
        for (const TStrongObjectPtr<CPackageStep>& Step : Steps)
        {
            if (WithAssetHeld(*Step, Asset, [&Step] { Step->OnCookAsset(); }))
            {
                Report(*Step);
            }
        }
        Edit->Apply();
        return Edit;
    }

    TVector<FCookRoot> FPackageSteps::GetAssets() const
    {
        TVector<FCookRoot> Assets;
        for (const TStrongObjectPtr<CPackageStep>& Step : Steps)
        {
            Assets.Append(Step->Assets);
        }
        return Assets;
    }

    void FPackageSteps::Report(CPackageStep& Step) const
    {
        for (const CPackageStep::FMessage& Message : Step.Messages)
        {
            const FString Line = Format("{}: {}", Step.GetClass()->GetName(), Message.Text);
            switch (Message.Kind)
            {
                case EPackageStepMessage::Info:    Log.Info(Line);  break;
                case EPackageStepMessage::Warning: Log.Warn(Line);  break;
                case EPackageStepMessage::Error:   Log.Error(Line); break;
            }
        }
        Step.Messages.Reset();
    }
}
