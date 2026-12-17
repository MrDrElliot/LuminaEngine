#pragma once

#include "Containers/Algorithm.h"
#include "Containers/String.h"
#include "Containers/StringView.h"
#include "Containers/Vector.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/LuminaTypes.h"

namespace Lumina::Agent::Detail
{
    // The struct's field names, inherited ones included, so an error about a wrong name can say what the right ones are.
    inline FString ListFieldNames(CStruct* Struct)
    {
        FString Names;
        Struct->ForEachProperty<FProperty>([&Names](FProperty* Property)
        {
            if (Property != nullptr)
            {
                Names += Names.IsEmpty() ? "" : ", ";
                Names += Property->GetPropertyName().ToString();
            }
        });
        return Names.IsEmpty() ? FString("none") : Names;
    }
}
