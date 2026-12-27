#pragma once

#include "Assets/AssetTypes/Material/MaterialImportRecord.h"
#include "Assets/AssetTypes/Material/MaterialParameterOverride.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"

namespace Lumina
{
    class CMaterial;
    class CMaterialInstance;
}

// Generated material instances over the life of their source file, which changes them again while they may have been edited by hand.
namespace Lumina::Import::Materials
{
    struct FImportedParameter
    {
        EMaterialParameterType     Type = EMaterialParameterType::Scalar;
        SMaterialParameterOverride Value;
    };

    // One material of a source file, as the generated instance it becomes.
    struct FImportedMaterial
    {
        SMaterialImportRecord       Record;
        TVector<FImportedParameter> Parameters;
        // Only needed by an instance that is not on it yet.
        TStrongObjectPtr<CMaterial> Master;

        FImportedMaterial() = default;
        FImportedMaterial(FStringView SourceMaterial, FStringView MasterName, TVector<FImportedParameter>&& InParameters);

        // Whether Instance already draws exactly this on Parent, compared by value.
        NODISCARD bool Matches(const CMaterialInstance& Instance, const CMaterialInterface* Parent) const;

        // Moves Instance to what the source has now, leaving alone what was changed by hand since its last import.
        void ApplyTo(CMaterialInstance& Instance) const;

        // The same for an instance that worlds may be drawing, which is saved after.
        void UpdateLive(CMaterialInstance& Instance) const;
    };

    // Starts a copy off as Source stands, hand edits and all.
    void CopyInstance(const CMaterialInstance& Source, CMaterialInstance& Copy);

    // Whether a mesh imported from another file draws with Instance too, which that file has not changed.
    NODISCARD bool IsUsedByOtherSource(const CMaterialInstance& Instance, FStringView SourcePath);
}
