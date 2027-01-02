#include "RuntimePCH.h"
#include "LuminaTypes.h"
#include "Core/Object/Field.h"
#include "Core/Object/Class.h"
#include "Core/Serialization/NetArchive.h"
#include "Log/Log.h"
#include <charconv>
#include "Properties/ArrayProperty.h"
#include "Properties/EnumProperty.h"
#include "Properties/MapProperty.h"
#include "Properties/OptionalProperty.h"
#include "Properties/StructProperty.h"

namespace Lumina
{
    // Properties are among the most numerous objects, so this catches any member added without checking where it lands.
    static_assert(sizeof(FProperty) == 56, "FProperty changed size; re-check its member order.");

    // Tight-packing types such as bool and struct override NetSerialize on their own property class.
    void FProperty::NetSerialize(FNetArchive& Ar, void* Value)
    {
        Serialize(Ar, Value);
    }

    void FEntityProperty::Serialize(FArchive& Ar, void* Value)
    {
        Ar.SerializeEntityId(*static_cast<uint32*>(Value));
    }

    void FEntityProperty::NetSerialize(FNetArchive& Ar, void* Value)
    {
        Ar.SerializeEntity(*static_cast<uint32*>(Value));
    }

    void FBoolProperty::NetSerialize(FNetArchive& Ar, void* Value)
    {
        bool bValue = *static_cast<bool*>(Value);
        Ar.SerializeBit(bValue);
        *static_cast<bool*>(Value) = bValue; // no-op when writing
    }

    namespace
    {
        template<std::integral T>
        void NetSerializeInteger(FNetArchive& Ar, void* Value)
        {
            T& Number = *static_cast<T*>(Value);
            uint64 Packed = 0;
            if (Ar.IsWriting())
            {
                if constexpr (std::is_signed_v<T>) { Packed = ZigZag(Number); }
                else                               { Packed = Number; }
            }
            Ar.SerializePacked(Packed, sizeof(T) * 8);
            if (Ar.IsReading())
            {
                using U = std::make_unsigned_t<T>;
                if constexpr (std::is_signed_v<T>) { Number = UnZigZag(static_cast<U>(Packed)); }
                else                               { Number = static_cast<U>(Packed); }
            }
        }

        // As a count of steps, so a value that moved less than one reads the same and a small one takes few bits.
        template<typename T>
        void NetSerializeReal(FNetArchive& Ar, void* Value, double Step)
        {
            T& Real = *static_cast<T*>(Value);
            const auto SerializeWhole = [&]
            {
                Ar << Real;
                if (Ar.IsReading() && Ar.bFiniteOnly && !std::isfinite(Real)) { Ar.SetHasError(true); }
            };
            if (Step <= 0.0)
            {
                SerializeWhole();
                return;
            }

            constexpr uint64 kUnrounded = TNumericLimits<uint32>::Max();
            constexpr double kMostSteps = 1 << 30;
            if (Ar.IsWriting())
            {
                const double Steps = std::round(static_cast<double>(Real) / Step);
                const bool bRounds = std::isfinite(Steps) && Math::Abs(Steps) < kMostSteps;
                uint64 Packed = bRounds ? ZigZag(static_cast<int32>(Steps)) : kUnrounded;
                Ar.SerializePacked(Packed, 32);
                if (!bRounds) { SerializeWhole(); }
                return;
            }

            uint64 Packed = 0;
            Ar.SerializePacked(Packed, 32);
            if (Packed == kUnrounded) { SerializeWhole(); }
            else                      { Real = static_cast<T>(UnZigZag(static_cast<uint32>(Packed)) * Step); }
        }

        // TypeFlags already names the type, so the FName is looked up rather than stored on every property.
        struct FPropertyTypeNames
        {
            FPropertyTypeNames()
            {
                for (size_t Index = 0; Index < std::size(Names); ++Index)
                {
                    Names[Index] = FName(PropertyTypeFlagNames[Index]);
                }
            }

            FName Names[(size_t)EPropertyTypeFlags::Count];
        };
    }

    void FInt16Property::NetSerialize(FNetArchive& Ar, void* Value)  { NetSerializeInteger<int16>(Ar, Value); }
    void FInt32Property::NetSerialize(FNetArchive& Ar, void* Value)  { NetSerializeInteger<int32>(Ar, Value); }
    void FInt64Property::NetSerialize(FNetArchive& Ar, void* Value)  { NetSerializeInteger<int64>(Ar, Value); }
    void FUInt16Property::NetSerialize(FNetArchive& Ar, void* Value) { NetSerializeInteger<uint16>(Ar, Value); }
    void FUInt32Property::NetSerialize(FNetArchive& Ar, void* Value) { NetSerializeInteger<uint32>(Ar, Value); }
    void FUInt64Property::NetSerialize(FNetArchive& Ar, void* Value) { NetSerializeInteger<uint64>(Ar, Value); }

    void FFloatProperty::NetSerialize(FNetArchive& Ar, void* Value)  { NetSerializeReal<float>(Ar, Value, NetStep); }
    void FDoubleProperty::NetSerialize(FNetArchive& Ar, void* Value) { NetSerializeReal<double>(Ar, Value, NetStep); }

    const FName& FProperty::GetTypeName() const
    {
        static const FPropertyTypeNames Table;

        DEBUG_ASSERT(TypeFlags < EPropertyTypeFlags::Count);
        return Table.Names[(size_t)TypeFlags];
    }
    
    const FMetadataEntry* FProperty::FindMetadata(FStringView Key) const
    {
        // A property carries a handful of entries, so a scan beats hashing. Case-insensitive like the FNames the keys once were.
        for (uint16 Index = 0; Index < Desc->NumMetadata; ++Index)
        {
            if (EqualsIgnoreCase(Key, FStringView(Desc->Metadata[Index].Key)))
            {
                return &Desc->Metadata[Index];
            }
        }
        return nullptr;
    }

    FCStringView FProperty::GetMetadata(FStringView Key) const
    {
        const FMetadataEntry* Entry = FindMetadata(Key);
        return Entry != nullptr ? FCStringView(Entry->Value) : FCStringView();
    }

    bool FProperty::HasMetadata(FStringView Key) const
    {
        return FindMetadata(Key) != nullptr;
    }

    TOptional<double> FProperty::GetMetadataNumber(FStringView Key) const
    {
        FStringView Text = GetMetadata(Key);
        if (!Text.IsEmpty() && Text[0] == '+')
        {
            Text.RemovePrefix(1);
        }
        if (!Text.IsEmpty() && (Text.Last() == 'f' || Text.Last() == 'F'))
        {
            Text.RemoveSuffix(1);
        }

        double Value = 0.0;
        const auto [End, Error] = std::from_chars(Text.GetData(), Text.GetData() + Text.Len(), Value);
        if (Text.IsEmpty() || Error != std::errc() || End != Text.GetData() + Text.Len())
        {
            return {};
        }
        return Value;
    }

    void FProperty::OnMetadataFinalized(FPropertyArena& Arena)
    {
        // An authored name already lives in the metadata table, so only a derived one needs arena storage.
        if (const FCStringView MaybeDisplayName = GetMetadata("DisplayName"); !MaybeDisplayName.IsEmpty())
        {
            DisplayName = *MaybeDisplayName;
        }
        else
        {
            DisplayName = Arena.CopyString(MakeDisplayNameFromName(TypeFlags, Name));
        }
    }

    FString FProperty::MakeDisplayNameFromName(EPropertyTypeFlags TypeFlags, const FName& InName)
    {
        FFixedString Raw = *InName;
        FStringView View(Raw.begin(), Raw.Len());
        
        if (TypeFlags == EPropertyTypeFlags::Bool)
        {
            if (View.StartsWith('b') && std::isupper(Raw[1]))
            {
                Raw.RemoveAt(0, 1);
            }
        }

        FString Display;
        for (int32 i = 0; i < Raw.Len(); ++i)
        {
            const bool bAcronymEnds = i > 0 && i + 1 < Raw.Len() && std::isupper(Raw[i - 1]) && std::islower(Raw[i + 1]);
            if (i > 0 && std::isupper(Raw[i]) && !std::isspace(Raw[i - 1]) && (!std::isupper(Raw[i - 1]) || bAcronymEnds))
            {
                Display += ' ';
            }
            Display += Raw[i];
        }

        if (!Display.IsEmpty())
        {
            Display[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(Display[0])));
        }

        return Display;
    }
    
    void* FProperty::GetValuePtrInternal(void* ContainerPtr, int32 ArrayIndex) const
    {
        void* PropertyPtr = (uint8*)ContainerPtr + Offset;
        return (uint8*)PropertyPtr + ArrayIndex * ElementSize;
    }

    bool FProperty::HasSameValueType(const FProperty* Other) const
    {
        if (Other == nullptr || TypeFlags != Other->TypeFlags || GetElementSize() != Other->GetElementSize())
        {
            return false;
        }
        switch (TypeFlags)
        {
            case EPropertyTypeFlags::Struct:
                return static_cast<const FStructProperty*>(this)->GetStruct() == static_cast<const FStructProperty*>(Other)->GetStruct();
            case EPropertyTypeFlags::Enum:
                return static_cast<const FEnumProperty*>(this)->GetEnum() == static_cast<const FEnumProperty*>(Other)->GetEnum();
            case EPropertyTypeFlags::Vector:
            {
                const FProperty* Inner = static_cast<const FArrayProperty*>(this)->GetInternalProperty();
                return Inner != nullptr && Inner->HasSameValueType(static_cast<const FArrayProperty*>(Other)->GetInternalProperty());
            }
            case EPropertyTypeFlags::Optional:
            {
                const FProperty* Inner = static_cast<const FOptionalProperty*>(this)->GetInternalProperty();
                return Inner != nullptr && Inner->HasSameValueType(static_cast<const FOptionalProperty*>(Other)->GetInternalProperty());
            }
            case EPropertyTypeFlags::Map:
            {
                const FMapProperty* Map = static_cast<const FMapProperty*>(this);
                const FMapProperty* OtherMap = static_cast<const FMapProperty*>(Other);
                return Map->GetKeyProperty() != nullptr && Map->GetValueProperty() != nullptr
                    && Map->GetKeyProperty()->HasSameValueType(OtherMap->GetKeyProperty())
                    && Map->GetValueProperty()->HasSameValueType(OtherMap->GetValueProperty());
            }
            default:
                return true;
        }
    }

    bool FProperty::Identical(const void* ValueA, const void* ValueB) const
    {
        return memcmp(ValueA, ValueB, ElementSize) == 0;
    }

    void FProperty::CopyCompleteValue(void* Dst, const void* Src) const
    {
        memcpy(Dst, Src, ElementSize);
    }

    bool FProperty::Identical_InContainer(const void* ContainerA, const void* ContainerB, int32 ArrayIndex) const
    {
        const void* A = GetValuePtrInternal(const_cast<void*>(ContainerA), ArrayIndex);
        const void* B = GetValuePtrInternal(const_cast<void*>(ContainerB), ArrayIndex);
        return Identical(A, B);
    }

    void FProperty::CopyCompleteValue_InContainer(void* DstContainer, const void* SrcContainer, int32 ArrayIndex) const
    {
        void* D = GetValuePtrInternal(DstContainer, ArrayIndex);
        const void* S = GetValuePtrInternal(const_cast<void*>(SrcContainer), ArrayIndex);
        CopyCompleteValue(D, S);
    }
}
