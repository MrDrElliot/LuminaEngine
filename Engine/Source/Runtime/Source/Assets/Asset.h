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

    // Base of every asset type, carrying the extensions a project attached to it.
    REFLECT()
    class RUNTIME_API CAsset : public CObject
    {
        GENERATED_BODY()

    public:

        bool IsAsset() const override { return true; }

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
            return *FindOrAddExtension(T::StaticStruct()).GetMutablePtr<T>();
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

    protected:

        PROPERTY(Editable, Category = "Extensions")
        TVector<TInstancedStruct<SAssetExtension>> Extensions;
    };
}
