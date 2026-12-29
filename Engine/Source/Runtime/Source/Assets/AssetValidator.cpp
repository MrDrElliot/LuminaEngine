#include "RuntimePCH.h"
#include "AssetValidator.h"

#include "AssetProperty.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/PropertyValidation.h"

namespace Lumina
{
    FAssetValidatorSet::FAssetValidatorSet()
    {
        CAssetValidator::StaticClass()->ForEachSubclass([this](CClass* Class)
        {
            if (FindAssetProperty(Class) == nullptr)
            {
                LOG_WARN("Asset validator '{}' never runs, because it has no object property named Asset to say what it checks.", Class->GetName());
                return;
            }
            Validators.Add(NewObject<CAssetValidator>(Class));
        });
    }

    TVector<FAssetIssue> FAssetValidatorSet::Check(CObject& Asset)
    {
        TVector<FAssetIssue> Found;
        for (const PropertyValidation::FPropertyError& Error : PropertyValidation::CollectErrors(Asset.GetClass(), &Asset))
        {
            Found.Add({ {}, EAssetIssueSeverity::Error, Lumina::Format("{}: {}", Error.Property->GetPropertyName(), Error.Reason) });
        }

        for (const PropertyValidation::FPropertyError& Unset : PropertyValidation::CollectUnset(Asset.GetClass(), &Asset))
        {
            Found.Add({ {}, EAssetIssueSeverity::Warning, Unset.Reason });
        }

        for (const TStrongObjectPtr<CAssetValidator>& Validator : Validators)
        {
            WithAssetHeld(*Validator, Asset, [&Validator] { Validator->Validate(); });
            Found.Append(Validator->Issues);
            Validator->Issues.Reset();
        }

        const CPackage* Package = Asset.GetPackage();
        const FString Path = Package != nullptr ? FString(*Package->GetPackagePath()) : Asset.GetName().ToString();
        for (FAssetIssue& Issue : Found)
        {
            Issue.Path = Path;
        }
        return Found;
    }
}
