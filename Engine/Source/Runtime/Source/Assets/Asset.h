#pragma once

#include "Containers/Vector.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Object/InstancedStruct.h"
#include "Asset.generated.h"

namespace Lumina
{
    // Derive a reflected struct from this in C++ or C# and any asset can carry one as its own project data.
    REFLECT()
    struct RUNTIME_API SAssetExtension
    {
        GENERATED_BODY()
    };

    // How an asset was imported, so a reimport repeats it and a changed rule, preset or source shows up as out of date.
    REFLECT()
    struct RUNTIME_API SImportRecord
    {
        GENERATED_BODY()

        PROPERTY(ReadOnly)
        FName Importer;

        PROPERTY(ReadOnly)
        FString Preset;

        PROPERTY(ReadOnly)
        TVector<FString> Rules;

        // JSON merge patch of what was set by hand on top of the rules and the preset.
        PROPERTY(ReadOnly)
        FString Overrides;

        // JSON of every setting that differed from the importer's defaults.
        PROPERTY(ReadOnly)
        FString Settings;

        PROPERTY(ReadOnly)
        uint64 SourceHash = 0;

        // Hash of Settings and the processor versions that ran.
        PROPERTY(ReadOnly)
        uint64 Fingerprint = 0;

        NODISCARD bool IsSet() const { return !Importer.IsNone(); }
    };

    // Base of every asset type, carrying the extensions a project attached to it.
    REFLECT()
    class RUNTIME_API CAsset : public CObject
    {
        GENERATED_BODY()

    public:

        bool IsAsset() const override { return true; }

        // The file it lives in, such as /Game/Content/Winter/Snow.lasset, and empty for one made while the game runs.
        FUNCTION()
        NODISCARD FString GetAssetPath() const;

        // The first extension that is Type or derives from it.
        NODISCARD FInstancedStruct* FindExtension(const CStruct* Type);
        NODISCARD const FInstancedStruct* FindExtension(const CStruct* Type) const;

        // An existing extension that is exactly Type, or a new default one appended for it, which leaves the package unsaved.
        FInstancedStruct& FindOrAddExtension(CStruct* Type);

        // Removes every extension that is Type or derives from it, returning how many went and leaving the package unsaved if any did.
        int32 RemoveExtensions(const CStruct* Type);

        const TVector<TInstancedStruct<SAssetExtension>>& GetExtensions() const { return Extensions; }

        template<Concept::IsAReflectedStruct T>
        NODISCARD T* FindExtension()
        {
            FInstancedStruct* Found = FindExtension(T::StaticStruct());
            return Found != nullptr ? Found->GetMutablePtr<T>() : nullptr;
        }

        template<Concept::IsAReflectedStruct T>
        NODISCARD const T* FindExtension() const
        {
            const FInstancedStruct* Found = FindExtension(T::StaticStruct());
            return Found != nullptr ? Found->GetPtr<T>() : nullptr;
        }

        template<Concept::IsAReflectedStruct T>
        T& FindOrAddExtension()
        {
            return *FindOrAddExtension(T::StaticStruct()).template GetMutablePtr<T>();
        }

        template<Concept::IsAReflectedStruct T>
        int32 RemoveExtensions()
        {
            return RemoveExtensions(T::StaticStruct());
        }

        FUNCTION()
        NODISCARD int32 GetExtensionCount() const { return Extensions.Num(); }

        // The extension slot at Index, or null when out of range, which a script reads through its own instanced struct view.
        FUNCTION(ScriptInternal)
        NODISCARD void* GetExtensionAt(int32 Index);

        // Null when TypeName names no struct deriving from SAssetExtension.
        FUNCTION(ScriptInternal)
        void* FindOrAddExtensionNamed(const FName& TypeName);

        FUNCTION()
        void RemoveExtensionAt(int32 Index);

        // Leaves the package unsaved after a field was written through a found extension, which nothing else can notice.
        FUNCTION()
        void MarkExtensionsChanged();

        NODISCARD const SImportRecord& GetImportRecord() const { return ImportRecord; }

        void SetImportRecord(const SImportRecord& Record) { ImportRecord = Record; }

    protected:

        PROPERTY(Editable, Category = "Extensions")
        TVector<TInstancedStruct<SAssetExtension>> Extensions;

        PROPERTY(ReadOnly, DefaultCollapsed, Category = "Import")
        SImportRecord ImportRecord;
    };
}
