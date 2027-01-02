#pragma once

#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Memory/Memory.h"

namespace Lumina
{
    // One value of a property outside any container, such as a write that has not been accepted yet.
    struct FPropertyValue
    {
        explicit FPropertyValue(const FProperty& InField)
            : Field(&InField)
            , Storage(Memory::MallocOrThrow(InField.GetElementSize(), FFunction::kFrameAlignment))
        {
            Memory::Memzero(Storage, Field->GetElementSize());
            Field->ConstructValue(Storage);
        }

        ~FPropertyValue()
        {
            Field->DestructValue(Storage);
            Memory::Free(Storage);
        }

        LE_NO_COPYMOVE(FPropertyValue);

        void* Data() const { return Storage; }

        const FProperty* Field;
        void* Storage;
    };
}
