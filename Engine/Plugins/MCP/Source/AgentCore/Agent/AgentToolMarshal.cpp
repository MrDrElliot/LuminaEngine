#include "AgentCorePCH.h"
#include "Agent/AgentToolMarshal.h"

#include "Agent/AgentAssetResolve.h"
#include "Agent/AgentReflectionUtils.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Containers/Vector.h"
#include "Core/Templates/NumericLimits.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Object/InstancedStruct.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/SoftObjectPtr.h"
#include "Core/Reflection/Type/Properties/ClassProperty.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Core/Reflection/Type/Properties/InstancedStructProperty.h"
#include "Core/Reflection/Type/Properties/MapProperty.h"
#include "Core/Reflection/Type/Properties/ObjectProperty.h"
#include "Core/Reflection/Type/Properties/OptionalProperty.h"
#include "Core/Reflection/Type/Properties/SoftObjectProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Core/Reflection/Type/Properties/SubStructProperty.h"
#include "Core/Serialization/Structured/JsonStructuredArchive.h"
#include "Memory/Memory.h"

#include <charconv>
#include <cmath>

namespace Lumina::Agent
{
    namespace AgentToolMarshalInternal
    {
        FString JoinPath(FStringView Path, FStringView Leaf)
        {
            return Path.IsEmpty() ? FString(Leaf.GetData(), Leaf.Len()) : Lumina::Format("{}.{}", Path, Leaf);
        }

        bool CanonicalizeProperty(FProperty* Property, FJsonValue& Value, FStringView Path, FString& OutError);

        // Rewrites the shorthand forms into the archive's own shape, so validation and apply see one format.
        bool CanonicalizeStruct(CStruct* Struct, FJsonValue& Value, FStringView Path, FString& OutError)
        {
            if (Struct == nullptr || !Value.IsObject())
            {
                return true;
            }

            for (CStruct* Current : Detail::CollectStructChain(Struct))
            {
                bool bOk = true;

                Current->ForEachProperty<FProperty>([&](FProperty* Property)
                {
                    if (!bOk || Property == nullptr)
                    {
                        return;
                    }

                    const FString Name(*Property->GetPropertyName().ToString());

                    FJsonValue* Found = Value.Find(FStringView(Name));
                    if (Found == nullptr)
                    {
                        return;
                    }

                    bOk = CanonicalizeProperty(Property, *Found, FStringView(JoinPath(Path, FStringView(Name))), OutError);
                });

                if (!bOk)
                {
                    return false;
                }
            }

            return true;
        }

        // A map given as an object needs each key turned back into the key property's JSON form.
        bool CanonicalizeMapKey(FProperty* KeyProperty, const FJsonString& Key, FJsonValue& OutKey,
            FStringView Path, FString& OutError)
        {
            switch (KeyProperty->GetType())
            {
            case EPropertyTypeFlags::String:
            case EPropertyTypeFlags::Name:
            case EPropertyTypeFlags::Enum:
                OutKey = FJsonValue(Key);
                return true;

            case EPropertyTypeFlags::Int8:
            case EPropertyTypeFlags::Int16:
            case EPropertyTypeFlags::Int32:
            case EPropertyTypeFlags::Int64:
            case EPropertyTypeFlags::UInt8:
            case EPropertyTypeFlags::UInt16:
            case EPropertyTypeFlags::UInt32:
            case EPropertyTypeFlags::UInt64:
            case EPropertyTypeFlags::Entity:
                {
                    char* End = nullptr;
                    const long long Parsed = std::strtoll(Key.CStr(), &End, 10);
                    if (End == Key.CStr() || *End != '\0')
                    {
                        OutError = Lumina::Format("'{}' has key '{}', which is not a whole number.", Path, Key.View());
                        return false;
                    }

                    OutKey = Parsed;
                    return true;
                }

            default:
                OutError = Lumina::Format("'{}' as an object needs string or integer keys; use the [key, value, ...] form.", Path);
                return false;
            }
        }

        bool CanonicalizeProperty(FProperty* Property, FJsonValue& Value, FStringView Path, FString& OutError)
        {
            switch (Property->GetType())
            {
            case EPropertyTypeFlags::SoftObject:
                {
                    // A GUID is what every other tool hands back, so accept it and store the path it names.
                    if (!Value.IsString())
                    {
                        return true;
                    }

                    const FString Given(Value.AsString());
                    const TOptional<FGuid> Guid = FGuid::TryParse(Given.View());
                    if (!Guid.IsSet())
                    {
                        return true;
                    }

                    const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByGUID(*Guid);
                    if (Data == nullptr)
                    {
                        OutError = Lumina::Format("'{}' names no asset with GUID {}.", Path, Given);
                        return false;
                    }

                    Value = FJsonValue(Data->Path.View());
                    return true;
                }

            case EPropertyTypeFlags::Optional:
                {
                    FProperty* Inner = static_cast<FOptionalProperty*>(Property)->GetInternalProperty();

                    if (Value.IsNull())
                    {
                        Value = FJsonValue::MakeObject({ { "Engaged", false } });
                        return true;
                    }

                    const bool bCanonical = Value.IsObject() && Value["Engaged"].IsBool()
                        && Value.Num() == (Value.Contains("Value") ? 2 : 1);

                    if (!bCanonical)
                    {
                        Value = FJsonValue::MakeObject({ { "Engaged", true }, { "Value", Value } });
                    }

                    FJsonValue* Nested = Value.Find("Value");
                    if (Inner != nullptr && Nested != nullptr)
                    {
                        return CanonicalizeProperty(Inner, *Nested, FStringView(JoinPath(Path, "Value")), OutError);
                    }

                    return true;
                }

            case EPropertyTypeFlags::Map:
                {
                    FMapProperty* Map = static_cast<FMapProperty*>(Property);
                    FProperty* KeyProperty = Map->GetKeyProperty();
                    FProperty* ValueProperty = Map->GetValueProperty();

                    if (KeyProperty == nullptr || ValueProperty == nullptr)
                    {
                        return true;
                    }

                    if (Value.IsObject())
                    {
                        FJsonValue Flat = FJsonValue::MakeArray(Value.Num() * 2);
                        for (const FJsonMember& Entry : Value.Members())
                        {
                            FJsonValue Key;
                            if (!CanonicalizeMapKey(KeyProperty, Entry.Key, Key, Path, OutError))
                            {
                                return false;
                            }

                            Flat.Add(Move(Key));
                            Flat.Add(Entry.Value);
                        }

                        Value = Move(Flat);
                    }

                    if (!Value.IsArray())
                    {
                        return true;
                    }

                    TSpan<FJsonValue> Elements = Value.AsArray();
                    for (int32 Index = 0; Index < Elements.Num(); ++Index)
                    {
                        FProperty* Element = Index % 2 == 0 ? KeyProperty : ValueProperty;
                        const FString ElementPath = Lumina::Format("{}[{}]", Path, Index);
                        if (!CanonicalizeProperty(Element, Elements[Index], FStringView(ElementPath), OutError))
                        {
                            return false;
                        }
                    }

                    return true;
                }

            case EPropertyTypeFlags::InstancedStruct:
                {
                    FJsonValue* StructData = Value.Find("Data");
                    if (!Value["StructType"].IsString() || StructData == nullptr)
                    {
                        return true;
                    }

                    CStruct* Type = ResolveInstancedStructType(
                        static_cast<FInstancedStructProperty*>(Property)->GetMetaStruct(), FName(Value["StructType"].AsString()));

                    return Type == nullptr
                        || CanonicalizeStruct(Type, *StructData, FStringView(JoinPath(Path, "Data")), OutError);
                }

            case EPropertyTypeFlags::Struct:
                return CanonicalizeStruct(static_cast<FStructProperty*>(Property)->GetStruct(), Value, Path, OutError);

            case EPropertyTypeFlags::Vector:
                {
                    FProperty* Inner = static_cast<FArrayProperty*>(Property)->GetInternalProperty();
                    if (Inner == nullptr || !Value.IsArray())
                    {
                        return true;
                    }

                    TSpan<FJsonValue> Elements = Value.AsArray();
                    for (int32 Index = 0; Index < Elements.Num(); ++Index)
                    {
                        const FString ElementPath = Lumina::Format("{}[{}]", Path, Index);
                        if (!CanonicalizeProperty(Inner, Elements[Index], FStringView(ElementPath), OutError))
                        {
                            return false;
                        }
                    }

                    return true;
                }

            default:
                return true;
            }
        }

        bool ValidateProperty(FProperty* Property, const FJsonValue& Value, FStringView Path, FString& OutError);

        bool ValidateStruct(CStruct* Struct, const FJsonValue& Value, FStringView Path, FString& OutError)
        {
            if (Struct == nullptr)
            {
                OutError = Lumina::Format("'{}' has no reflected type.", Path);
                return false;
            }

            if (!Value.IsObject())
            {
                OutError = Path.IsEmpty()
                    ? FString("The arguments have to be a JSON object.")
                    : Lumina::Format("'{}' has to be an object.", Path);
                return false;
            }

            TVector<FProperty*> Properties;
            for (CStruct* Current : Detail::CollectStructChain(Struct))
            {
                Current->ForEachProperty<FProperty>([&Properties](FProperty* Property)
                {
                    if (Property != nullptr)
                    {
                        Properties.Add(Property);
                    }
                });
            }

            // A misspelled name would otherwise be dropped, leaving the caller sure it had been applied.
            for (const FJsonMember& Entry : Value.Members())
            {
                bool bKnown = false;
                for (FProperty* Property : Properties)
                {
                    bKnown = bKnown || Entry.Key == *Property->GetPropertyName().ToString();
                }

                if (!bKnown)
                {
                    OutError = Lumina::Format("'{}' is not a field of {}. Its fields are {}.",
                        JoinPath(Path, Entry.Key.View()), Struct->GetName(), Detail::ListFieldNames(Struct));
                    return false;
                }
            }

            for (FProperty* Property : Properties)
            {
                const FString Name(*Property->GetPropertyName().ToString());

                const FJsonValue* Found = Value.Find(FStringView(Name));
                if (Found == nullptr)
                {
                    // An absent field keeps whatever the freshly constructed struct already holds.
                    continue;
                }

                if (!ValidateProperty(Property, *Found, FStringView(JoinPath(Path, FStringView(Name))), OutError))
                {
                    return false;
                }
            }

            return true;
        }

        // A value past the field's width would otherwise be stored truncated, so 300 in an int8 lands as 44.
        template<typename T>
        bool ValidateInteger(const FJsonValue& Value, FStringView Path, FString& OutError)
        {
            const bool bFits = Value.IsUnsigned()
                ? Value.AsUInt64() <= static_cast<uint64>(TNumericLimits<T>::Max())
                : Value.IsInteger()
                    && Value.AsInt64() >= static_cast<int64>(TNumericLimits<T>::Min())
                    && (std::is_signed_v<T> || Value.AsInt64() >= 0)
                    && (sizeof(T) == sizeof(int64) || Value.AsInt64() <= static_cast<int64>(TNumericLimits<T>::Max()));

            if (!bFits)
            {
                OutError = Lumina::Format("'{}' has to be a whole number from {} to {}.", Path,
                    static_cast<int64>(TNumericLimits<T>::Min()), static_cast<uint64>(TNumericLimits<T>::Max()));
            }
            return bFits;
        }

        bool ValidateEnum(FEnumProperty* Property, const FJsonValue& Value, FStringView Path, FString& OutError)
        {
            CEnum* Enum = Property->GetEnum();
            if (Enum == nullptr)
            {
                OutError = Lumina::Format("'{}' has an enum shape that is not supported.", Path);
                return false;
            }

            const bool bFlags = Enum->IsBitmaskEnum();
            if (!Value.IsString())
            {
                OutError = bFlags
                    ? Lumina::Format("'{}' has to be flag names joined by |, as a string.", Path)
                    : Lumina::Format("'{}' has to be one of the enum names, as a string.", Path);
                return false;
            }

            FString Allowed;
            const auto IsName = [&](FStringView Given)
            {
                Allowed.Reset();
                for (const TPair<FName, uint64>& Entry : Enum->Names)
                {
                    const FString EntryName(*Entry.Key.ToString());
                    if (EntryName.View() == Given)
                    {
                        return true;
                    }
                    Allowed.Append(Allowed.IsEmpty() ? "" : ", ");
                    Allowed.Append(EntryName);
                }
                return false;
            };

            FStringView Rest = Value.AsString();
            do
            {
                const int32 Bar = bFlags ? Rest.Find('|') : Constants::kIndexNone;
                const FStringView Token = bFlags ? (Bar == Constants::kIndexNone ? Rest : Rest.Left(Bar)).TrimStartAndEnd() : Rest;
                if (!IsName(Token))
                {
                    OutError = Lumina::Format("'{}' is not one of {}.", bFlags ? Token : FStringView(Path), Allowed);
                    return false;
                }
                Rest = Bar == Constants::kIndexNone ? FStringView() : Rest.RightChop(Bar + 1);
            }
            while (!Rest.IsEmpty());

            return true;
        }

        bool ValidateProperty(FProperty* Property, const FJsonValue& Value, FStringView Path, FString& OutError)
        {
            const auto Expect = [&](bool bMatches, FStringView Wanted)
            {
                if (!bMatches)
                {
                    OutError = Lumina::Format("'{}' has to be {}.", Path, Wanted);
                }
                return bMatches;
            };

            switch (Property->GetType())
            {
            case EPropertyTypeFlags::Int8:   return ValidateInteger<int8>(Value, Path, OutError);
            case EPropertyTypeFlags::Int16:  return ValidateInteger<int16>(Value, Path, OutError);
            case EPropertyTypeFlags::Int32:  return ValidateInteger<int32>(Value, Path, OutError);
            case EPropertyTypeFlags::Int64:  return ValidateInteger<int64>(Value, Path, OutError);
            case EPropertyTypeFlags::UInt8:  return ValidateInteger<uint8>(Value, Path, OutError);
            case EPropertyTypeFlags::UInt16: return ValidateInteger<uint16>(Value, Path, OutError);
            case EPropertyTypeFlags::UInt32: return ValidateInteger<uint32>(Value, Path, OutError);
            case EPropertyTypeFlags::UInt64: return ValidateInteger<uint64>(Value, Path, OutError);
            case EPropertyTypeFlags::Entity: return ValidateInteger<uint32>(Value, Path, OutError);

            case EPropertyTypeFlags::Float:
            case EPropertyTypeFlags::Double:
                return Expect(Value.IsNumber(), "a number");

            case EPropertyTypeFlags::Bool:
                return Expect(Value.IsBool(), "true or false");

            case EPropertyTypeFlags::String:
            case EPropertyTypeFlags::Name:
                return Expect(Value.IsString(), "a string");

            case EPropertyTypeFlags::Object:
                {
                    if (!Expect(Value.IsString(), "an asset GUID or content path, as a string"))
                    {
                        return false;
                    }

                    const FStringView Given = Value.AsString();
                    if (Given.IsEmpty())
                    {
                        return true;
                    }

                    if (!ParseAssetGuid(Given).IsSet())
                    {
                        OutError = Lumina::Format("'{}' is neither a GUID nor an asset path.", Path);
                        return false;
                    }

                    return true;
                }

            case EPropertyTypeFlags::Enum:
                return ValidateEnum(static_cast<FEnumProperty*>(Property), Value, Path, OutError);

            case EPropertyTypeFlags::Struct:
                return ValidateStruct(static_cast<FStructProperty*>(Property)->GetStruct(), Value, Path, OutError);

            case EPropertyTypeFlags::Vector:
                {
                    if (!Expect(Value.IsArray(), "an array"))
                    {
                        return false;
                    }

                    FProperty* Inner = static_cast<FArrayProperty*>(Property)->GetInternalProperty();
                    if (Inner == nullptr)
                    {
                        OutError = Lumina::Format("'{}' has no element type.", Path);
                        return false;
                    }

                    for (int32 Index = 0; Index < Value.Num(); ++Index)
                    {
                        const FString ElementPath = Lumina::Format("{}[{}]", Path, Index);
                        if (!ValidateProperty(Inner, Value[Index], FStringView(ElementPath), OutError))
                        {
                            return false;
                        }
                    }

                    return true;
                }

            case EPropertyTypeFlags::SoftObject:
                return Expect(Value.IsString(), "an asset path or GUID, as a string");

            case EPropertyTypeFlags::Class:
                {
                    if (!Expect(Value.IsString(), "a class name, as a string"))
                    {
                        return false;
                    }

                    const FStringView Given = Value.AsString();
                    if (Given.IsEmpty() || Given == "NAME_None")
                    {
                        return true;
                    }

                    CClass* Class = FindObject<CClass>(FName(Given));
                    if (Class == nullptr)
                    {
                        OutError = Lumina::Format("'{}' names no class called {}.", Path, Given);
                        return false;
                    }

                    CClass* Base = static_cast<FClassProperty*>(Property)->GetMetaClass();
                    if (Base != nullptr && !Class->IsChildOf(Base))
                    {
                        OutError = Lumina::Format("'{}' is not a subclass of {}.", Given, Base->GetName());
                        return false;
                    }

                    return true;
                }

            case EPropertyTypeFlags::SubStruct:
                {
                    if (!Expect(Value.IsString(), "a struct name, as a string"))
                    {
                        return false;
                    }

                    const FStringView Given = Value.AsString();
                    if (Given.IsEmpty() || Given == "NAME_None")
                    {
                        return true;
                    }

                    CStruct* Struct = FindObject<CStruct>(FName(Given));
                    if (Struct == nullptr)
                    {
                        OutError = Lumina::Format("'{}' names no struct called {}.", Path, Given);
                        return false;
                    }

                    CStruct* Base = static_cast<FSubStructProperty*>(Property)->GetMetaStruct();
                    if (Base != nullptr && !Struct->IsChildOf(Base))
                    {
                        OutError = Lumina::Format("'{}' does not derive from {}.", Given, Base->GetName());
                        return false;
                    }

                    return true;
                }

            case EPropertyTypeFlags::Optional:
                {
                    if (!Expect(Value.IsObject() && Value["Engaged"].IsBool(),
                            "null, a value, or {\"Engaged\": bool, \"Value\": ...}"))
                    {
                        return false;
                    }

                    if (!Value["Engaged"].AsBool())
                    {
                        return true;
                    }

                    FProperty* Inner = static_cast<FOptionalProperty*>(Property)->GetInternalProperty();
                    if (Inner == nullptr || !Value.Contains("Value"))
                    {
                        OutError = Lumina::Format("'{}' is engaged but carries no Value.", Path);
                        return false;
                    }

                    return ValidateProperty(Inner, Value["Value"], FStringView(JoinPath(Path, "Value")), OutError);
                }

            case EPropertyTypeFlags::InstancedStruct:
                {
                    if (!Expect(Value.IsObject() && Value["StructType"].IsString(),
                            "{\"StructType\": name, \"Data\": {...}}"))
                    {
                        return false;
                    }

                    const FStringView Key = Value["StructType"].AsString();
                    if (Key.IsEmpty() || Key == "NAME_None")
                    {
                        return true;
                    }

                    CStruct* Type = ResolveInstancedStructType(
                        static_cast<FInstancedStructProperty*>(Property)->GetMetaStruct(), FName(Key));
                    if (Type == nullptr)
                    {
                        OutError = Lumina::Format("'{}' names no struct called {} that fits here.", Path, Key);
                        return false;
                    }

                    if (!Value.Contains("Data"))
                    {
                        return true;
                    }

                    return ValidateStruct(Type, Value["Data"], FStringView(JoinPath(Path, "Data")), OutError);
                }

            case EPropertyTypeFlags::Map:
                {
                    if (!Expect(Value.IsArray() && Value.Num() % 2 == 0,
                            "an object, or a [key, value, key, value, ...] array"))
                    {
                        return false;
                    }

                    FMapProperty* Map = static_cast<FMapProperty*>(Property);
                    FProperty* KeyProperty = Map->GetKeyProperty();
                    FProperty* ValueProperty = Map->GetValueProperty();
                    if (KeyProperty == nullptr || ValueProperty == nullptr)
                    {
                        OutError = Lumina::Format("'{}' has no key or value type.", Path);
                        return false;
                    }

                    for (int32 Index = 0; Index < Value.Num(); ++Index)
                    {
                        FProperty* Element = Index % 2 == 0 ? KeyProperty : ValueProperty;
                        const FString ElementPath = Lumina::Format("{}[{}]", Path, Index);
                        if (!ValidateProperty(Element, Value[Index], FStringView(ElementPath), OutError))
                        {
                            return false;
                        }
                    }

                    return true;
                }

            case EPropertyTypeFlags::Delegate:
                OutError = Lumina::Format("'{}' is a delegate and cannot be set.", Path);
                return false;

            default:
                // Refused for the same reason the schema refuses it, so the two halves cannot drift.
                OutError = Lumina::Format("'{}' is a {}, which is not supported yet.",
                    Path, Property->GetTypeName().ToString());
                return false;
            }
        }
        // Walking a struct that references nothing would cost a full property sweep for no reason.
        bool HoldsObjects(FProperty* Property, int32 Depth = 0);

        bool StructHoldsObjects(CStruct* Struct, int32 Depth)
        {
            if (Struct == nullptr || Depth > 8)
            {
                return false;
            }

            bool bAny = false;
            for (CStruct* Current : Detail::CollectStructChain(Struct))
            {
                Current->ForEachProperty<FProperty>([&](FProperty* Property)
                {
                    bAny = bAny || (Property != nullptr && HoldsObjects(Property, Depth + 1));
                });
            }

            return bAny;
        }

        bool HoldsObjects(FProperty* Property, int32 Depth)
        {
            switch (Property->GetType())
            {
            case EPropertyTypeFlags::Object:
                return true;

            case EPropertyTypeFlags::Struct:
                return StructHoldsObjects(static_cast<FStructProperty*>(Property)->GetStruct(), Depth);

            case EPropertyTypeFlags::Vector:
                {
                    FProperty* Inner = static_cast<FArrayProperty*>(Property)->GetInternalProperty();
                    return Inner != nullptr && HoldsObjects(Inner, Depth + 1);
                }

            case EPropertyTypeFlags::Optional:
                {
                    FProperty* Inner = static_cast<FOptionalProperty*>(Property)->GetInternalProperty();
                    return Inner != nullptr && HoldsObjects(Inner, Depth + 1);
                }

            case EPropertyTypeFlags::Map:
                {
                    FMapProperty* Map = static_cast<FMapProperty*>(Property);
                    return (Map->GetKeyProperty() != nullptr && HoldsObjects(Map->GetKeyProperty(), Depth + 1))
                        || (Map->GetValueProperty() != nullptr && HoldsObjects(Map->GetValueProperty(), Depth + 1));
                }

            case EPropertyTypeFlags::InstancedStruct:
                // The concrete type is only known per instance, so assume the worst and check on apply.
                return true;

            default:
                return false;
            }
        }

        bool ApplyStructObjects(CStruct* Struct, void* Data, const FJsonValue& Value, FStringView Path, FString& OutError);

        // Builds the key the archive just inserted, so the matching value slot can be found by lookup.
        void* FindMapValueForKey(FMapProperty* Map, void* Container, const FJsonValue& Key)
        {
            void* Scratch = Memory::Malloc(Map->GetKeySize(), 16);
            Map->ConstructKey(Container, Scratch);

            FJsonValue Mutable = Key;
            FJsonStructuredArchive Archive(Mutable, true);
            Map->GetKeyProperty()->SerializeItem(Archive.Open(), Scratch, nullptr);
            void* Found = Map->Find(Container, Scratch);

            Map->DestructKey(Container, Scratch);
            Memory::Free(Scratch);
            return Found;
        }

        bool ApplyPropertyObjects(FProperty* Property, void* ValuePtr, const FJsonValue& Value,
            FStringView Path, FString& OutError)
        {
            switch (Property->GetType())
            {
            case EPropertyTypeFlags::Object:
                {
                    TStrongObjectPtr<CObject>* Slot = static_cast<TStrongObjectPtr<CObject>*>(ValuePtr);

                    const FStringView Given = Value.AsString();
                    if (Given.IsEmpty())
                    {
                        *Slot = nullptr;
                        return true;
                    }

                    CObject* Resolved = nullptr;
                    FString ResolveError;
                    if (!ResolveAssetObject(Given, Resolved, ResolveError))
                    {
                        OutError = Lumina::Format("'{}' names no asset that could be loaded. {}", Path, ResolveError);
                        return false;
                    }

                    CClass* Expected = static_cast<FObjectProperty*>(Property)->GetPropertyClass();
                    if (Expected != nullptr && !Resolved->GetClass()->IsChildOf(Expected))
                    {
                        OutError = Lumina::Format("'{}' names a {}, but a {} is wanted.",
                            Path, Resolved->GetClass()->GetName(), Expected->GetName());
                        return false;
                    }

                    *Slot = Resolved;
                    return true;
                }

            case EPropertyTypeFlags::Struct:
                return ApplyStructObjects(static_cast<FStructProperty*>(Property)->GetStruct(),
                    ValuePtr, Value, Path, OutError);

            case EPropertyTypeFlags::Vector:
                {
                    FArrayProperty* Array = static_cast<FArrayProperty*>(Property);
                    FProperty* Inner = Array->GetInternalProperty();

                    if (Inner == nullptr || !HoldsObjects(Inner))
                    {
                        return true;
                    }

                    // The archive already sized this, but it filled every object element with null.
                    Array->SetNum(ValuePtr, Value.Num());

                    int32 Index = 0;
                    for (const FJsonValue& Element : Value.AsArray())
                    {
                        const FString ElementPath = Lumina::Format("{}[{}]", Path, Index);
                        if (!ApplyPropertyObjects(Inner, Array->GetAt(ValuePtr, Index), Element, FStringView(ElementPath), OutError))
                        {
                            return false;
                        }
                        ++Index;
                    }

                    return true;
                }

            case EPropertyTypeFlags::Optional:
                {
                    FOptionalProperty* Optional = static_cast<FOptionalProperty*>(Property);
                    FProperty* Inner = Optional->GetInternalProperty();

                    if (Inner == nullptr || !Optional->IsSet(ValuePtr) || !Value.IsObject() || !Value.Contains("Value"))
                    {
                        return true;
                    }

                    return ApplyPropertyObjects(Inner, Optional->GetValue(ValuePtr), Value["Value"],
                        FStringView(JoinPath(Path, "Value")), OutError);
                }

            case EPropertyTypeFlags::InstancedStruct:
                {
                    FInstancedStruct* Instance = static_cast<FInstancedStruct*>(ValuePtr);
                    CStruct* Type = Instance->GetScriptStruct();

                    if (Type == nullptr || !Value.IsObject() || !Value.Contains("Data"))
                    {
                        return true;
                    }

                    return ApplyStructObjects(Type, Instance->GetMutableMemory(), Value["Data"],
                        FStringView(JoinPath(Path, "Data")), OutError);
                }

            case EPropertyTypeFlags::Map:
                {
                    FMapProperty* Map = static_cast<FMapProperty*>(Property);
                    FProperty* ValueProperty = Map->GetValueProperty();

                    if (ValueProperty == nullptr || !HoldsObjects(ValueProperty) || !Value.IsArray())
                    {
                        return true;
                    }

                    for (int32 Index = 0; Index + 1 < Value.Num(); Index += 2)
                    {
                        void* Slot = FindMapValueForKey(Map, ValuePtr, Value[Index]);
                        if (Slot == nullptr)
                        {
                            continue;
                        }

                        const FString ElementPath = Lumina::Format("{}[{}]", Path, Index + 1);
                        if (!ApplyPropertyObjects(ValueProperty, Slot, Value[Index + 1], FStringView(ElementPath), OutError))
                        {
                            return false;
                        }
                    }

                    return true;
                }

            default:
                return true;
            }
        }

        bool ApplyStructObjects(CStruct* Struct, void* Data, const FJsonValue& Value, FStringView Path, FString& OutError)
        {
            for (CStruct* Current : Detail::CollectStructChain(Struct))
            {
                bool bOk = true;

                Current->ForEachProperty<FProperty>([&](FProperty* Property)
                {
                    if (!bOk || Property == nullptr || !HoldsObjects(Property))
                    {
                        return;
                    }

                    const FString Name(*Property->GetPropertyName().ToString());

                    const FJsonValue* Found = Value.Find(FStringView(Name));
                    if (Found == nullptr)
                    {
                        return;
                    }

                    bOk = ApplyPropertyObjects(Property, Property->GetValuePtr<uint8>(Data),
                        *Found, FStringView(JoinPath(Path, FStringView(Name))), OutError);
                });

                if (!bOk)
                {
                    return false;
                }
            }

            return true;
        }
        // An empty string, false, or an empty list or object tells a reader nothing it would not assume, so a result leaves it out.
        bool IsEmptyResultValue(const FJsonValue& Value)
        {
            return Value.IsNull() || (Value.IsString() && Value.AsString().IsEmpty()) || (Value.IsBool() && !Value.AsBool())
                || ((Value.IsArray() || Value.IsObject()) && Value.IsEmpty());
        }

        void PruneEmptyMembers(FJsonValue& Value)
        {
            if (Value.IsArray())
            {
                for (FJsonValue& Element : Value.AsArray())
                {
                    PruneEmptyMembers(Element);
                }
                return;
            }
            if (!Value.IsObject())
            {
                return;
            }

            TVector<FString> Empty;
            for (FJsonMember& Member : Value.Members())
            {
                PruneEmptyMembers(Member.Value);
                if (IsEmptyResultValue(Member.Value))
                {
                    Empty.Add(Member.Key.ToString());
                }
            }
            for (const FString& Key : Empty)
            {
                Value.Remove(FStringView(Key));
            }
        }

        // A float field widened to double prints its binary noise, so a value a float holds exactly takes that float's shortest decimal instead.
        void CollapseFloatNoise(FJsonValue& Value)
        {
            if (Value.IsArray())
            {
                for (FJsonValue& Element : Value.AsArray())
                {
                    CollapseFloatNoise(Element);
                }
                return;
            }
            if (Value.IsObject())
            {
                for (FJsonMember& Member : Value.Members())
                {
                    CollapseFloatNoise(Member.Value);
                }
                return;
            }
            if (!Value.IsDouble())
            {
                return;
            }

            const double Wide = Value.AsDouble();
            const float  Narrow = static_cast<float>(Wide);
            if (!std::isfinite(Wide) || static_cast<double>(Narrow) != Wide)
            {
                return;
            }
            char Digits[32];
            const std::to_chars_result Written = std::to_chars(Digits, Digits + sizeof(Digits), Narrow);
            double Short = Wide;
            if (Written.ec == std::errc() && std::from_chars(Digits, Written.ptr, Short).ec == std::errc())
            {
                Value = FJsonValue(Short);
            }
        }

        void EmbedStructRawJson(CStruct* Struct, FJsonValue& Out);

        // A RawJson string is JSON a tool already built, so a result carries it as that value rather than as escaped text.
        void EmbedPropertyRawJson(FProperty* Property, FJsonValue& Value)
        {
            switch (Property->GetType())
            {
            case EPropertyTypeFlags::String:
                {
                    FJsonValue Parsed;
                    if (Property->HasEditorFlag(EPropertyEditorFlags::RawJson) && Value.IsString() && FJsonValue::Parse(Value.AsString(), Parsed))
                    {
                        Value = Move(Parsed);
                    }
                    return;
                }

            case EPropertyTypeFlags::Struct:
                EmbedStructRawJson(static_cast<FStructProperty*>(Property)->GetStruct(), Value);
                return;

            case EPropertyTypeFlags::Vector:
                {
                    FProperty* Inner = static_cast<FArrayProperty*>(Property)->GetInternalProperty();
                    if (Inner != nullptr && Value.IsArray())
                    {
                        for (FJsonValue& Element : Value.AsArray())
                        {
                            EmbedPropertyRawJson(Inner, Element);
                        }
                    }
                    return;
                }

            default:
                return;
            }
        }

        void EmbedStructRawJson(CStruct* Struct, FJsonValue& Out)
        {
            if (Struct == nullptr || !Out.IsObject())
            {
                return;
            }
            for (CStruct* Current : Detail::CollectStructChain(Struct))
            {
                Current->ForEachProperty<FProperty>([&Out](FProperty* Property)
                {
                    if (Property == nullptr)
                    {
                        return;
                    }
                    const FString Name(*Property->GetPropertyName().ToString());
                    if (FJsonValue* Found = Out.Find(FStringView(Name)))
                    {
                        EmbedPropertyRawJson(Property, *Found);
                    }
                });
            }
        }

        void CaptureStructObjects(CStruct* Struct, void* Data, FJsonValue& Out);

        void CapturePropertyObjects(FProperty* Property, void* ValuePtr, FJsonValue& Out)
        {
            switch (Property->GetType())
            {
            case EPropertyTypeFlags::Object:
                {
                    // The archive wrote the object's name, which cannot be looked back up.
                    const TStrongObjectPtr<CObject>* Slot = static_cast<const TStrongObjectPtr<CObject>*>(ValuePtr);
                    CObject* Referenced = Slot->Get();

                    Out = Referenced != nullptr ? FJsonValue(Referenced->GetGUID().ToString()) : FJsonValue("");
                    return;
                }

            case EPropertyTypeFlags::Struct:
                CaptureStructObjects(static_cast<FStructProperty*>(Property)->GetStruct(), ValuePtr, Out);
                return;

            case EPropertyTypeFlags::Vector:
                {
                    FArrayProperty* Array = static_cast<FArrayProperty*>(Property);
                    FProperty* Inner = Array->GetInternalProperty();

                    if (Inner == nullptr || !HoldsObjects(Inner) || !Out.IsArray())
                    {
                        return;
                    }

                    TSpan<FJsonValue> Elements = Out.AsArray();
                    const int32 Count = Array->Num(ValuePtr);
                    for (int32 Index = 0; Index < Count && Index < Elements.Num(); ++Index)
                    {
                        CapturePropertyObjects(Inner, Array->GetAt(ValuePtr, Index), Elements[Index]);
                    }

                    return;
                }

            case EPropertyTypeFlags::Optional:
                {
                    FOptionalProperty* Optional = static_cast<FOptionalProperty*>(Property);
                    FProperty* Inner = Optional->GetInternalProperty();

                    FJsonValue* Nested = Out.Find("Value");
                    if (Inner != nullptr && Optional->IsSet(ValuePtr) && Nested != nullptr)
                    {
                        CapturePropertyObjects(Inner, Optional->GetValue(ValuePtr), *Nested);
                    }

                    return;
                }

            case EPropertyTypeFlags::InstancedStruct:
                {
                    FInstancedStruct* Instance = static_cast<FInstancedStruct*>(ValuePtr);
                    CStruct* Type = Instance->GetScriptStruct();

                    FJsonValue* StructData = Out.Find("Data");
                    if (Type != nullptr && StructData != nullptr)
                    {
                        CaptureStructObjects(Type, Instance->GetMutableMemory(), *StructData);
                    }

                    return;
                }

            case EPropertyTypeFlags::Map:
                {
                    FMapProperty* Map = static_cast<FMapProperty*>(Property);
                    FProperty* ValueProperty = Map->GetValueProperty();

                    if (ValueProperty == nullptr || !HoldsObjects(ValueProperty) || !Out.IsArray())
                    {
                        return;
                    }

                    // The archive wrote pairs in ForEach order, so walking it again lines up with the output.
                    TSpan<FJsonValue> Elements = Out.AsArray();
                    int32 Index = 1;
                    Map->ForEach(ValuePtr, [&](const void*, void* Slot)
                    {
                        if (Index < Elements.Num())
                        {
                            CapturePropertyObjects(ValueProperty, Slot, Elements[Index]);
                        }
                        Index += 2;
                    });

                    return;
                }

            default:
                return;
            }
        }

        void CaptureStructObjects(CStruct* Struct, void* Data, FJsonValue& Out)
        {
            if (Struct == nullptr || !Out.IsObject())
            {
                return;
            }

            for (CStruct* Current : Detail::CollectStructChain(Struct))
            {
                Current->ForEachProperty<FProperty>([&](FProperty* Property)
                {
                    if (Property == nullptr || !HoldsObjects(Property))
                    {
                        return;
                    }

                    const FString Name(*Property->GetPropertyName().ToString());

                    if (FJsonValue* Field = Out.Find(FStringView(Name)))
                    {
                        CapturePropertyObjects(Property, Property->GetValuePtr<uint8>(Data), *Field);
                    }
                });
            }
        }
    }

    using namespace AgentToolMarshalInternal;

    FMarshalResult ValidatePropertyValue(const FJsonValue& In, FProperty* Property, FStringView Path)
    {
        FMarshalResult Result;

        if (Property == nullptr)
        {
            Result.Error = "No property was given.";
            return Result;
        }

        FJsonValue Canonical = In;
        if (CanonicalizeProperty(Property, Canonical, Path, Result.Error))
        {
            ValidateProperty(Property, Canonical, Path, Result.Error);
        }

        return Result;
    }

    FMarshalResult ReadProperty(const FJsonValue& In, FProperty* Property, void* ValuePtr, FStringView Path)
    {
        FMarshalResult Result;

        if (Property == nullptr || ValuePtr == nullptr)
        {
            Result.Error = "No property was given.";
            return Result;
        }

        FJsonValue Canonical = In;
        if (!CanonicalizeProperty(Property, Canonical, Path, Result.Error)
            || !ValidateProperty(Property, Canonical, Path, Result.Error))
        {
            return Result;
        }

        // The archive walks a mutable tree, and the canonical copy is still needed intact for the fixup below.
        FJsonValue Mutable = Canonical;

        FJsonStructuredArchive Archive(Mutable, true);
        IStructuredArchive::FSlot Slot = Archive.Open();
        Property->SerializeItem(Slot, ValuePtr, nullptr);

        // The archive deliberately leaves object references null, so they are resolved here instead.
        if (HoldsObjects(Property))
        {
            ApplyPropertyObjects(Property, ValuePtr, Canonical, Path, Result.Error);
        }

        return Result;
    }

    FMarshalResult WriteProperty(FProperty* Property, void* ValuePtr, FJsonValue& Out)
    {
        FMarshalResult Result;

        if (Property == nullptr || ValuePtr == nullptr)
        {
            Result.Error = "No property was given.";
            return Result;
        }

        Out = FJsonValue();

        FJsonStructuredArchive Archive(Out, false);
        IStructuredArchive::FSlot Slot = Archive.Open();
        Property->SerializeItem(Slot, ValuePtr, nullptr);

        if (HoldsObjects(Property))
        {
            CapturePropertyObjects(Property, ValuePtr, Out);
        }

        return Result;
    }

    FMarshalResult ReadStruct(const FJsonValue& In, CStruct* Type, void* Data)
    {
        FMarshalResult Result;

        if (Type == nullptr || Data == nullptr)
        {
            Result.Error = "No struct instance was given.";
            return Result;
        }

        FJsonValue Canonical = In;
        if (!CanonicalizeStruct(Type, Canonical, FStringView(), Result.Error)
            || !ValidateStruct(Type, Canonical, FStringView(), Result.Error))
        {
            return Result;
        }

        // LoadStruct walks a mutable tree, and the canonical copy is still needed intact for the fixup below.
        FJsonValue Mutable = Canonical;
        FJsonStructuredArchive::LoadStruct(Mutable, Type, Data);

        // The archive deliberately leaves object references null, so they are resolved here instead.
        ApplyStructObjects(Type, Data, Canonical, FStringView(), Result.Error);

        return Result;
    }

    FMarshalResult WriteStruct(CStruct* Type, void* Data, FJsonValue& Out)
    {
        FMarshalResult Result;

        if (Type == nullptr || Data == nullptr)
        {
            Result.Error = "No struct instance was given.";
            return Result;
        }

        Out = FJsonValue::MakeObject();
        FJsonStructuredArchive::SaveStruct(Out, Type, Data);
        CaptureStructObjects(Type, Data, Out);

        return Result;
    }

    void CompactResult(CStruct* Type, FJsonValue& Out)
    {
        // Pruned while RawJson fields are still text, so the embedded dumps keep every field a caller might set.
        PruneEmptyMembers(Out);
        EmbedStructRawJson(Type, Out);
        CollapseFloatNoise(Out);
    }

    FJsonValue GetArgumentDefault(const FProperty& Argument)
    {
        FStringView Cpp = Argument.GetMetadata("Default").View();
        while (!Cpp.IsEmpty() && (Cpp[0] == ' ' || Cpp[Cpp.Len() - 1] == ' '))
        {
            Cpp = Cpp[0] == ' ' ? Cpp.RightChop(1) : Cpp.LeftChop(1);
        }

        // These are what the frame already starts as, so there is nothing to apply.
        if (Cpp.IsEmpty() || Cpp == "{}" || Cpp == "nullptr" || Cpp == "\"\"" || Cpp == "FString()" || Cpp == "FName()" || Cpp == "NAME_None")
        {
            return FJsonValue();
        }

        if (Cpp == "true" || Cpp == "false")
        {
            return FJsonValue(Cpp == "true");
        }

        if (Cpp.Len() >= 2 && Cpp[0] == '"' && Cpp[Cpp.Len() - 1] == '"')
        {
            FJsonValue Parsed;
            return FJsonValue::Parse(Cpp, Parsed) && Parsed.IsString() ? Parsed : FJsonValue();
        }

        if (Argument.GetType() == EPropertyTypeFlags::Enum)
        {
            const int32 Scope = Cpp.FindLast(':');
            return FJsonValue(FString(Scope == Constants::kIndexNone ? Cpp : Cpp.RightChop(Scope + 1)));
        }

        // A C++ literal is a JSON number once its suffix is gone, and .5 needs its leading zero.
        while (!Cpp.IsEmpty() && FStringView("fFuUlL").Find(Cpp[Cpp.Len() - 1]) != Constants::kIndexNone)
        {
            Cpp = Cpp.LeftChop(1);
        }

        if (Cpp.StartsWith("0x") || Cpp.StartsWith("0X"))
        {
            uint64 Hex = 0;
            const FStringView Digits = Cpp.RightChop(2);
            const auto [End, Error] = std::from_chars(Digits.GetData(), Digits.GetData() + Digits.Len(), Hex, 16);
            return Error == std::errc() && End == Digits.GetData() + Digits.Len() ? FJsonValue(Hex) : FJsonValue();
        }

        const FString Number = Cpp.StartsWith('.') ? FString("0") + FString(Cpp) : (Cpp.StartsWith("-.") ? FString("-0") + FString(Cpp.RightChop(1)) : FString(Cpp));

        FJsonValue Parsed;
        return FJsonValue::Parse(FStringView(Number), Parsed) && Parsed.IsNumber() ? Parsed : FJsonValue();
    }

    FMarshalResult ReadFunctionArguments(const FJsonValue& In, const FFunction& Function, void* Frame)
    {
        FMarshalResult Result;

        if (Frame == nullptr || (!In.IsNull() && !In.IsObject()))
        {
            Result.Error = "Arguments have to be one JSON object.";
            return Result;
        }

        const auto IsArgument = [](const FProperty* Property) { return !Property->IsOutParam(); };

        for (const FJsonMember& Entry : In.Members())
        {
            const bool bKnown = Algo::AnyOf(Function.GetArguments(), [&Entry, &IsArgument](FProperty* Property)
            {
                return IsArgument(Property) && Entry.Key == *Property->GetPropertyName().ToString();
            });

            if (!bKnown)
            {
                FString Names;
                for (FProperty* Property : Function.GetArguments())
                {
                    if (IsArgument(Property))
                    {
                        Names += Names.IsEmpty() ? "" : ", ";
                        Names += *Property->GetPropertyName().ToString();
                    }
                }
                Result.Error = Lumina::Format("'{}' is not an argument. The arguments are {}.", Entry.Key.View(), Names.IsEmpty() ? FString("none") : Names);
                return Result;
            }
        }

        for (FProperty* Property : Function.GetArguments())
        {
            const FString Name(*Property->GetPropertyName().ToString());
            if (!IsArgument(Property))
            {
                continue;
            }

            const FJsonValue  Default = GetArgumentDefault(*Property);
            const FJsonValue* Given   = In.IsObject() ? In.Find(FStringView(Name)) : nullptr;
            if (Given == nullptr)
            {
                Given = Default.IsNull() ? nullptr : &Default;
            }
            if (Given == nullptr)
            {
                continue;
            }

            if (FMarshalResult Read = ReadProperty(*Given, Property, Property->GetValuePtr<void>(Frame), FStringView(Name)); !Read.IsValid())
            {
                return Read;
            }
        }

        return Result;
    }

    FMarshalResult WriteFunctionOutputs(const FFunction& Function, void* Frame, FJsonValue& Out)
    {
        FMarshalResult Result;
        Out = FJsonValue::MakeObject();

        for (FProperty* Property : Function.GetArguments())
        {
            if (!Property->IsOutParam())
            {
                continue;
            }

            FJsonValue Value;
            if (Result = WriteProperty(Property, Property->GetValuePtr<void>(Frame), Value); !Result.IsValid())
            {
                return Result;
            }
            Out.Set(FStringView(FString(*Property->GetPropertyName().ToString())), Move(Value));
        }

        PruneEmptyMembers(Out);
        for (FProperty* Property : Function.GetArguments())
        {
            if (FJsonValue* Found = Property->IsOutParam() ? Out.Find(FStringView(FString(*Property->GetPropertyName().ToString()))) : nullptr)
            {
                EmbedPropertyRawJson(Property, *Found);
            }
        }
        CollapseFloatNoise(Out);

        return Result;
    }
}
