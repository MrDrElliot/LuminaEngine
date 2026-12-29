#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"

namespace Lumina
{
    class CStruct;
    class FProperty;
}

// A property opts in with PROPERTY(EditValidate = "Fn"), naming a FUNCTION on its owner that takes one value of the property's type and returns why it is refused.
namespace Lumina::PropertyValidation
{
    // Why Candidate, a value of the property's type, cannot go into Property on the object or struct at Container. Empty when it can or nothing validates it.
    RUNTIME_API FString Check(const FProperty* Property, const void* Container, const void* Candidate);

    // The same for the value Property holds now, so a field that was set before its rule existed still shows the problem.
    RUNTIME_API FString CheckCurrent(const FProperty* Property, const void* Container);

    struct FPropertyError
    {
        const FProperty* Property = nullptr;
        FString          Reason;
    };

    // Every property of Type whose held value on Container is refused, for flagging the object itself rather than one field.
    RUNTIME_API TVector<FPropertyError> CollectErrors(const CStruct* Type, const void* Container);

    // Every PROPERTY(Required) of Type that is still empty on Container, which is legal but leaves it doing nothing.
    RUNTIME_API TVector<FPropertyError> CollectUnset(const CStruct* Type, const void* Container);

    // Whether any property of Type has a rule either of those would check.
    RUNTIME_API bool HasRules(const CStruct* Type);
}
