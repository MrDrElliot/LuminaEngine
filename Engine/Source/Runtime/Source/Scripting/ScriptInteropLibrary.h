#pragma once

#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "ScriptInteropLibrary.generated.h"

namespace Lumina
{
    // What LuminaSharp asks the engine at startup to prove both sides agree on layouts and enum values.
    namespace ScriptInterop
    {
        // An EPropertyTypeFlags enumerator's value by its plain name, or -1 when there is none.
        FUNCTION(ScriptInternal)
        RUNTIME_API int32 GetPropertyTypeValue(const FString& Name);

        FUNCTION(ScriptInternal)
        RUNTIME_API int32 GetPropertyTypeCount();

        // An EPropertyFlags bit by name, or -1 when there is none.
        FUNCTION(ScriptInternal)
        RUNTIME_API int32 GetPropertyFlagValue(const FString& Name);

        // Size in the low half and alignment in the high half, or -1 when the kind has no fixed layout.
        FUNCTION(ScriptInternal)
        RUNTIME_API int64 GetValueLayout(int32 Kind, const FString& StructName);

        // The layout hash a loaded module registered, or zero when none by that name is loaded.
        FUNCTION(ScriptInternal)
        RUNTIME_API uint64 GetModuleLayoutHash(const FString& Module);

        // Where a script unit keeps its sources, or empty for a name no unit has.
        FUNCTION(ScriptInternal)
        RUNTIME_API FString GetScriptUnitDirectory(const FString& Unit);

        // Asks for a script reload on behalf of a tool that wrote Path, as the file watcher does for a saved script.
        FUNCTION(ScriptInternal)
        RUNTIME_API void NotifyScriptSourceChanged(const FString& Path);
    }
}
