#include "RuntimePCH.h"
#include "EnumProperty.h"

#include "Core/Serialization/NetArchive.h"

namespace Lumina
{
    namespace
    {
        // Split on '|' and trimmed, which reads both the " | " the writer emits and a hand-typed spelling.
        int64 ParseBitmask(CEnum* Enum, FStringView Rest)
        {
            int64 EnumValue = 0;
            while (!Rest.IsEmpty())
            {
                const int32 Bar = Rest.Find('|');
                const FStringView Token = (Bar == Constants::kIndexNone ? Rest : Rest.Left(Bar)).TrimStartAndEnd();
                if (!Token.IsEmpty())
                {
                    EnumValue |= (int64)Enum->GetEnumValueByName(FName(Token));
                }
                Rest = Bar == Constants::kIndexNone ? FStringView() : Rest.RightChop(Bar + 1);
            }
            return EnumValue;
        }
    }

    void FEnumProperty::SetEnum(CEnum* InEnum)
    {
        Enum = InEnum;
    }

    void FEnumProperty::Serialize(FArchive& Ar, void* Value)
    {
        bool bIsBitmaskEnum = Enum->IsBitmaskEnum();
        
        if (Ar.IsReading())
        {
            if (bIsBitmaskEnum)
            {
                FName BitfieldString;
                Ar << BitfieldString;

                const FString Text(*BitfieldString);
                InnerProperty->SetIntPropertyValue(Value, ParseBitmask(Enum, Text.View()));
            }
            else
            {
                FName EnumName;
                Ar << EnumName;

                int64 EnumValue = (int64)Enum->GetEnumValueByName(EnumName);
                InnerProperty->SetIntPropertyValue(Value, EnumValue);
            }
        }
        else
        {
            const int64 IntValue = InnerProperty->GetSignedIntPropertyValue(Value);

            if (bIsBitmaskEnum)
            {
                FName BitfieldString = Enum->GetValueOrBitFieldAsString(IntValue);
                Ar << BitfieldString;
            }
            else
            {
                FName EnumName = Enum->GetNameAtValue(IntValue);
                Ar << EnumName;
            }
        }
    }

    void FEnumProperty::NetSerialize(FNetArchive& Ar, void* Value)
    {
        InnerProperty->NetSerialize(Ar, Value);

        // A peer may send any number, and code that switches on the enum expects one it names.
        if (Ar.IsReading() && !Enum->IsBitmaskEnum() && Enum->GetNameAtValue(static_cast<uint64>(InnerProperty->GetSignedIntPropertyValue(Value))).IsNone())
        {
            InnerProperty->SetIntPropertyValue(Value, int64(0));
        }
    }

    void FEnumProperty::SerializeItem(IStructuredArchive::FSlot Slot, void* Value, void const* Defaults)
    {
        const bool bIsBitmaskEnum = Enum->IsBitmaskEnum();

        if (Slot.GetArchiver().IsReading())
        {
            FName EnumName;
            Slot.Serialize(EnumName);

            if (EnumName.IsNone())
            {
                // A missing or unknown key leaves the property at its default.
                return;
            }

            const int64 EnumValue = bIsBitmaskEnum ? ParseBitmask(Enum, FString(*EnumName).View()) : (int64)Enum->GetEnumValueByName(EnumName);
            InnerProperty->SetIntPropertyValue(Value, EnumValue);
        }
        else
        {
            const int64 IntValue = InnerProperty->GetSignedIntPropertyValue(Value);
            FName EnumName = bIsBitmaskEnum ? Enum->GetValueOrBitFieldAsString(IntValue) : Enum->GetNameAtValue(IntValue);
            Slot.Serialize(EnumName);
        }
    }
}
