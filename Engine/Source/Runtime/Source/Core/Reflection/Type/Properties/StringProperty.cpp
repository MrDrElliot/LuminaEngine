#include "RuntimePCH.h"
#include "StringProperty.h"
#include "Containers/Name.h"
#include "Core/Serialization/NetArchive.h"

namespace Lumina
{
    void FStringProperty::Serialize(FArchive& Ar, void* Value)
    {
        FString* StringValue = (FString*)Value;
        Ar << *StringValue;
    }

    void FStringProperty::SerializeItem(IStructuredArchive::FSlot Slot, void* Value, void const* Defaults)
    {
        Slot.Serialize(*static_cast<FString*>(Value));
    }

    void FNameProperty::SerializeItem(IStructuredArchive::FSlot Slot, void* Value, void const* Defaults)
    {
        Slot.Serialize(*static_cast<FName*>(Value));
    }

    void FNameProperty::Serialize(FArchive& Ar, void* Value)
    {
        FName* StringValue = (FName*)Value;
        Ar << *StringValue;
    }

    void FNameProperty::NetSerialize(FNetArchive& Ar, void* Value)
    {
        Ar.SerializeName(*static_cast<FName*>(Value));
    }

    bool FStringProperty::Identical(const void* ValueA, const void* ValueB) const
    {
        return *static_cast<const FString*>(ValueA) == *static_cast<const FString*>(ValueB);
    }

    void FStringProperty::CopyCompleteValue(void* Dst, const void* Src) const
    {
        *static_cast<FString*>(Dst) = *static_cast<const FString*>(Src);
    }
}
