#include "RuntimePCH.h"
#include "AssetValidator.h"

#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/PropertyValidation.h"
#include "Core/Reflection/Type/Properties/ObjectProperty.h"

namespace Lumina
{
    FAssetValidatorSet::FAssetValidatorSet()
    {
        CAssetValidator::StaticClass()->ForEachSubclass([this](CClass* Class)
        {
            const FProperty* Property = Class->GetProperty("Asset");
            if (Property == nullptr || !Property->IsA(EPropertyTypeFlags::Object))
            {
                LOG_WARN("Asset validator '{}' never runs, because it has no object property named Asset to say what it checks.", Class->GetName());
                return;
            }
            Entries.Add({ NewObject<CAssetValidator>(Class), static_cast<const FObjectProperty*>(Property) });
        });
    }

    TVector<FAssetIssue> FAssetValidatorSet::Check(CObject& Asset)
    {
        TVector<FAssetIssue> Found;
        for (const PropertyValidation::FPropertyError& Error : PropertyValidation::CollectErrors(Asset.GetClass(), &Asset))
        {
            Found.Add({ {}, EAssetIssueSeverity::Error, Lumina::Format("{}: {}", Error.Property->GetPropertyName(), Error.Reason) });
        }

        for (FEntry& Entry : Entries)
        {
            if (!Asset.IsA(Entry.AssetProperty->GetPropertyClass()))
            {
                continue;
            }
            CAssetValidator& Validator = *Entry.Validator;
            TStrongObjectPtr<CObject>& Held = *Entry.AssetProperty->GetValuePtr<TStrongObjectPtr<CObject>>(&Validator);
            Held = &Asset;
            Validator.Validate();
            Held = nullptr;
            Found.Append(Validator.Issues);
            Validator.Issues.Reset();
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
