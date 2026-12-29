#pragma once

#include "Containers/Function.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Reflection/Type/Properties/ObjectProperty.h"

namespace Lumina
{
    // A class that works on one kind of asset says which with the class of an object property named Asset. Null when it has none.
    inline const FObjectProperty* FindAssetProperty(const CClass* Class)
    {
        const FProperty* const Property = Class->GetProperty("Asset");
        return Property != nullptr && Property->IsA(EPropertyTypeFlags::Object) ? static_cast<const FObjectProperty*>(Property) : nullptr;
    }

    // Calls Func with Asset held in that property of Holder, and only when it is an asset the property can hold.
    template<typename TFunc>
    bool WithAssetHeld(CObject& Holder, CObject& Asset, TFunc&& Func)
    {
        const FObjectProperty* const Property = FindAssetProperty(Holder.GetClass());
        if (Property == nullptr || !Asset.IsA(Property->GetPropertyClass()))
        {
            return false;
        }
        TStrongObjectPtr<CObject>& Held = *Property->GetValuePtr<TStrongObjectPtr<CObject>>(&Holder);
        Held = &Asset;
        Func();
        Held = nullptr;
        return true;
    }
}
