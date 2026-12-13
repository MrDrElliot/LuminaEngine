#pragma once

#include "Containers/Name.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/LuminaMacros.h"
#include "Core/Object/PropertyArena.h"

namespace Lumina
{
    class FFunction;
    struct FFunctionGroupDesc;

    // The reflected functions of one C++ namespace, such as Lumina::Navigation, which has no type to own them.
    class FFunctionNamespace
    {
    public:

        explicit FFunctionNamespace(const FName& InName) : Name(InName) {}

        LE_NO_COPYMOVE(FFunctionNamespace);

        // The qualified C++ namespace, "Lumina::Navigation".
        NODISCARD const FName& GetName() const { return Name; }

        NODISCARD TSpan<FFunction* const> GetFunctions() const { return Functions; }

        NODISCARD RUNTIME_API FFunction* FindFunction(const FName& FunctionName) const;

        // Adds one header's functions, since a namespace can span many headers and modules.
        RUNTIME_API void AddGroup(const FFunctionGroupDesc& Group);

    private:

        FName               Name;
        FPropertyArena      Arena;
        TVector<FFunction*> Functions;
    };

    namespace Reflection
    {
        // Every namespace that reflects at least one function, in the order modules registered them.
        NODISCARD RUNTIME_API TSpan<FFunctionNamespace* const> GetFunctionNamespaces();

        // Takes the qualified C++ namespace, "Lumina::Navigation".
        NODISCARD RUNTIME_API FFunctionNamespace* FindFunctionNamespace(const FName& Namespace);

        // Takes the qualified function name, "Lumina::Navigation::FindPath".
        NODISCARD RUNTIME_API FFunction* FindFunction(FStringView QualifiedName);
    }
}
