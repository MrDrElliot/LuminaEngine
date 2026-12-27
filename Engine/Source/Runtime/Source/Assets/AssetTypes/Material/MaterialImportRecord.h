#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Object/SoftObjectPtr.h"
#include "MaterialImportRecord.generated.h"

namespace Lumina
{
    class CMaterialInterface;

    // A parameter an import set. The value is only ever compared, so a hash of it is enough.
    REFLECT()
    struct RUNTIME_API SImportedMaterialParameter
    {
        GENERATED_BODY()

        PROPERTY()
        FName ParameterName;

        PROPERTY()
        uint64 ValueHash = 0;

        bool operator==(const SImportedMaterialParameter& Other) const = default;
    };

    // What the last import gave a material instance, which is how the next one knows what was changed by hand since.
    REFLECT()
    struct RUNTIME_API SMaterialImportRecord
    {
        GENERATED_BODY()

        // The material's name in its source file.
        PROPERTY()
        FString SourceMaterial;

        // The name of the generated master, before any number, which spells out the render state the source asks for.
        PROPERTY()
        FString Master;

        PROPERTY()
        TSoftObjectPtr<CMaterialInterface> Parent;

        PROPERTY()
        TVector<SImportedMaterialParameter> Parameters;

        NODISCARD bool IsSet() const { return !Master.IsEmpty(); }

        // Whether both describe the same material of a source file, whatever parent it landed on.
        NODISCARD bool HasSameSource(const SMaterialImportRecord& Other) const
        {
            return SourceMaterial == Other.SourceMaterial && Master == Other.Master && Parameters == Other.Parameters;
        }
    };
}
