#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "AssetValidator.generated.h"

namespace Lumina
{
    class FObjectProperty;

    enum class EAssetIssueSeverity : uint8
    {
        Warning,
        Error,
    };

    struct FAssetIssue
    {
        FString             Path;
        EAssetIssueSeverity Severity = EAssetIssueSeverity::Error;
        FString             Message;
    };

    // Checks one kind of asset. Derive it in C++ or C# and declare an object property named Asset, whose class picks what it checks.
    REFLECT(Scriptable)
    class RUNTIME_API CAssetValidator : public CObject
    {
        GENERATED_BODY()

    public:

        // Looks at the asset held in Asset and reports each problem with AddError or AddWarning.
        FUNCTION()
        virtual void Validate() {}

        // Something that makes the asset wrong to ship.
        FUNCTION()
        void AddError(const FString& Message) { Issues.Add({ {}, EAssetIssueSeverity::Error, Message }); }

        // Something worth a look that does not make the asset wrong.
        FUNCTION()
        void AddWarning(const FString& Message) { Issues.Add({ {}, EAssetIssueSeverity::Warning, Message }); }

    private:

        friend class FAssetValidatorSet;

        TVector<FAssetIssue> Issues;
    };

    // One of every validator there is, held only while a run lasts so a script reload never finds one in use.
    class RUNTIME_API FAssetValidatorSet
    {
    public:

        FAssetValidatorSet();

        // What the validators for its class, and its own EditValidate properties, find wrong with Asset.
        TVector<FAssetIssue> Check(CObject& Asset);

    private:

        struct FEntry
        {
            TStrongObjectPtr<CAssetValidator> Validator;
            const FObjectProperty*            AssetProperty = nullptr;
        };

        TVector<FEntry> Entries;
    };
}
