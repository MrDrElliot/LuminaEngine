#include "RuntimePCH.h"
#include "PropertyText.h"

#include <cerrno>

#include "Core/Object/Class.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Core/Reflection/Type/Properties/ObjectProperty.h"
#include "Core/Object/SoftObjectPtr.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Containers/StringFormat.h"
#include "Core/Templates/NumericLimits.h"

namespace Lumina::Reflection
{
    namespace
    {
        // Trailing junk and a value the field cannot hold are errors rather than wrapped, since either is a typo in a CSV.
        template <typename T>
        bool ParseSigned(FStringView Text, T& Out)
        {
            char* End = nullptr;
            const FString Owned(Text.GetData(), Text.Len());
            errno = 0;
            const long long Parsed = std::strtoll(*Owned, &End, 10);
            if (End == *Owned || *End != '\0' || errno == ERANGE
                || Parsed < static_cast<long long>(TNumericLimits<T>::Min()) || Parsed > static_cast<long long>(TNumericLimits<T>::Max()))
            {
                return false;
            }
            Out = static_cast<T>(Parsed);
            return true;
        }

        // strtoull negates a leading minus instead of refusing it, so "-1" would otherwise read as the maximum.
        template <typename T>
        bool ParseUnsigned(FStringView Text, T& Out)
        {
            if (Text.Find('-') != Constants::kIndexNone)
            {
                return false;
            }
            char* End = nullptr;
            const FString Owned(Text.GetData(), Text.Len());
            errno = 0;
            const unsigned long long Parsed = std::strtoull(*Owned, &End, 10);
            if (End == *Owned || *End != '\0' || errno == ERANGE || Parsed > static_cast<unsigned long long>(TNumericLimits<T>::Max()))
            {
                return false;
            }
            Out = static_cast<T>(Parsed);
            return true;
        }

        template <typename T>
        bool ParseFloating(FStringView Text, T& Out)
        {
            char* End = nullptr;
            const FString Owned(Text.GetData(), Text.Len());
            const double Parsed = std::strtod(*Owned, &End);
            if (End == *Owned || *End != '\0')
            {
                return false;
            }
            Out = static_cast<T>(Parsed);
            return true;
        }

        bool ParseBool(FStringView Text, bool& Out)
        {
            const FString Owned(Text.GetData(), Text.Len());
            // Accept what a spreadsheet or a human is likely to have typed, not just one spelling.
            if (Owned == "1" || Owned == "true"  || Owned == "True"  || Owned == "TRUE")  { Out = true;  return true; }
            if (Owned == "0" || Owned == "false" || Owned == "False" || Owned == "FALSE") { Out = false; return true; }
            return false;
        }

        // A struct reads as text when every member does, which covers the math types and plain data structs.
        bool IsStructTextConvertible(const CStruct* Struct)
        {
            if (Struct == nullptr || Struct->GetProperties().IsEmpty())
            {
                return false;
            }
            for (const FProperty* Member : Struct->GetProperties())
            {
                if (!IsTextConvertible(Member))
                {
                    return false;
                }
            }
            return true;
        }

        bool IsScalarTextConvertible(const FProperty* Property)
        {
            switch (Property->GetType())
            {
            case EPropertyTypeFlags::Int8:
            case EPropertyTypeFlags::Int16:
            case EPropertyTypeFlags::Int32:
            case EPropertyTypeFlags::Int64:
            case EPropertyTypeFlags::UInt8:
            case EPropertyTypeFlags::UInt16:
            case EPropertyTypeFlags::UInt32:
            case EPropertyTypeFlags::Entity:
            case EPropertyTypeFlags::UInt64:
            case EPropertyTypeFlags::Float:
            case EPropertyTypeFlags::Double:
            case EPropertyTypeFlags::Bool:
            case EPropertyTypeFlags::Name:
            case EPropertyTypeFlags::String:
            case EPropertyTypeFlags::Enum:
            case EPropertyTypeFlags::Object:
            case EPropertyTypeFlags::SoftObject:
                return true;
            case EPropertyTypeFlags::Struct:
                return IsStructTextConvertible(static_cast<const FStructProperty*>(Property)->GetStruct());
            default:
                return false;
            }
        }

        const FProperty* ArrayElementProperty(const FProperty* Property)
        {
            if (Property->GetType() != EPropertyTypeFlags::Vector)
            {
                return nullptr;
            }
            const FProperty* Inner = static_cast<const FArrayProperty*>(Property)->GetInternalProperty();
            return Inner != nullptr && IsScalarTextConvertible(Inner) ? Inner : nullptr;
        }

        bool IsBlank(char C)
        {
            return C == ' ' || C == '\t';
        }

        FStringView Trim(FStringView Text)
        {
            while (!Text.IsEmpty() && IsBlank(Text[0]))
            {
                Text.RemovePrefix(1);
            }
            while (!Text.IsEmpty() && IsBlank(Text.Last()))
            {
                Text.RemoveSuffix(1);
            }
            return Text;
        }

        // An element that would otherwise read back differently is quoted, with an embedded quote doubled as CSV does.
        void AppendArrayElement(FString& Out, const FString& Element)
        {
            const bool bNeedsQuotes = Element.IsEmpty() || IsBlank(Element[0]) || IsBlank(Element.Last())
                || Element.FindFirstOf(",()\"") != Constants::kIndexNone;
            if (!bNeedsQuotes)
            {
                Out += Element;
                return;
            }
            Out += '"';
            for (char C : Element)
            {
                if (C == '"')
                {
                    Out += '"';
                }
                Out += C;
            }
            Out += '"';
        }

        // Splits (a,"b,c",d) into its elements, or fails on anything that is not one parenthesized list.
        bool SplitArrayText(FStringView Text, TVector<FString>& OutElements)
        {
            Text = Trim(Text);
            OutElements.Reset();
            if (Text.IsEmpty())
            {
                return true;
            }
            if (Text.Len() < 2 || Text[0] != '(' || Text.Last() != ')')
            {
                return false;
            }
            Text = Text.Mid(1, Text.Len() - 2);
            if (Trim(Text).IsEmpty())
            {
                return true;
            }

            int32 At = 0;
            while (true)
            {
                while (At < Text.Len() && IsBlank(Text[At]))
                {
                    ++At;
                }

                FString Element;
                if (At < Text.Len() && Text[At] == '"')
                {
                    ++At;
                    bool bClosed = false;
                    while (At < Text.Len())
                    {
                        if (Text[At] == '"')
                        {
                            if (At + 1 < Text.Len() && Text[At + 1] == '"')
                            {
                                Element += '"';
                                At += 2;
                                continue;
                            }
                            ++At;
                            bClosed = true;
                            break;
                        }
                        Element += Text[At++];
                    }
                    if (!bClosed)
                    {
                        return false;
                    }
                    while (At < Text.Len() && IsBlank(Text[At]))
                    {
                        ++At;
                    }
                }
                else
                {
                    const size_t Start = At;
                    while (At < Text.Len() && Text[At] != ',')
                    {
                        ++At;
                    }
                    const FStringView Bare = Trim(Text.Mid(IntCastChecked<int32>(Start), IntCastChecked<int32>(At - Start)));
                    Element = FStringView(Bare.GetData(), Bare.Len());
                }

                OutElements.Add(Move(Element));
                if (At >= Text.Len())
                {
                    return true;
                }
                if (Text[At] != ',')
                {
                    return false;
                }
                ++At;
            }
        }

    }

    static FString ValueToText(const FProperty* Property, const void* ConstValue);
    static bool ValueFromText(const FProperty* Property, void* Value, FStringView Text);

    namespace
    {
        bool IsIdentifierChar(char C)
        {
            return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9') || C == '_';
        }

        // Splits "Name=Value" when Name is one of the members, ignoring case so X reaches the vector's x.

        FProperty* FindNamedMember(TSpan<FProperty* const> Members, FStringView& InOutEntry)
        {
            const int32 Equals = InOutEntry.Find('=');
            if (Equals == Constants::kIndexNone)
            {
                return nullptr;
            }

            const FStringView Name = Trim(InOutEntry.Mid(0, Equals));
            for (char C : Name)
            {
                if (!IsIdentifierChar(C))
                {
                    return nullptr;
                }
            }

            for (FProperty* Member : Members)
            {
                const FString MemberName = Member->GetPropertyName().ToString();
                if (EqualsIgnoreCase(FStringView(*MemberName, MemberName.Len()), Name))
                {
                    InOutEntry = Trim(InOutEntry.Mid(Equals + 1));
                    return Member;
                }
            }
            return nullptr;
        }

        // Entries fill members in declaration order unless they name one, so (1,0,0) and (X=1) both read.
        bool ParseStructText(const CStruct* Struct, void* Value, FStringView Text)
        {
            TVector<FString> Entries;
            if (!SplitArrayText(Text, Entries))
            {
                return false;
            }

            const TSpan<FProperty* const> Members = Struct->GetProperties();
            if (Entries.Num() > Members.Num())
            {
                return false;
            }

            for (int32 i = 0; i < Entries.Num(); ++i)
            {
                FStringView Entry(*Entries[i], Entries[i].Len());
                FProperty* Member = FindNamedMember(Members, Entry);
                if (!FromText(Member != nullptr ? Member : Members[i], Value, Entry))
                {
                    return false;
                }
            }
            return true;
        }
    }

    bool IsTextConvertible(const FProperty* Property)
    {
        if (Property == nullptr)
        {
            return false;
        }
        return ArrayElementProperty(Property) != nullptr || IsScalarTextConvertible(Property);
    }

    FString ToText(const FProperty* Property, const void* Container)
    {
        if (!IsTextConvertible(Property) || Container == nullptr)
        {
            return FString();
        }

        FProperty* Prop = const_cast<FProperty*>(Property);
        void* Value = Prop->GetValuePtr<void>(const_cast<void*>(Container));
        if (Value == nullptr)
        {
            return FString();
        }

        if (const FProperty* Element = ArrayElementProperty(Prop))
        {
            const FArrayProperty* Array = static_cast<const FArrayProperty*>(Prop);
            FString Out = "(";
            const int32 Count = Array->Num(Value);
            for (int32 i = 0; i < Count; ++i)
            {
                if (i > 0)
                {
                    Out += ',';
                }
                AppendArrayElement(Out, ValueToText(Element, Array->GetAt(Value, i)));
            }
            Out += ')';
            return Out;
        }

        return ValueToText(Prop, Value);
    }

    bool FromText(const FProperty* Property, void* Container, FStringView Text)
    {
        if (!IsTextConvertible(Property) || Container == nullptr)
        {
            return false;
        }

        FProperty* Prop = const_cast<FProperty*>(Property);
        void* Value = Prop->GetValuePtr<void>(Container);
        if (Value == nullptr)
        {
            return false;
        }

        if (const FProperty* Element = ArrayElementProperty(Prop))
        {
            TVector<FString> Elements;
            if (!SplitArrayText(Text, Elements))
            {
                return false;
            }

            // Parsed into a tail past the old elements, so one bad element is undone by trimming that tail.
            const FArrayProperty* Array = static_cast<const FArrayProperty*>(Prop);
            const int32 OldNum = Array->Num(Value);
            const int32 NewNum = Elements.Num();
            Array->SetNum(Value, OldNum + NewNum);
            for (int32 i = 0; i < NewNum; ++i)
            {
                if (!ValueFromText(Element, Array->GetAt(Value, OldNum + i), FStringView(*Elements[i], Elements[i].Len())))
                {
                    Array->SetNum(Value, OldNum);
                    return false;
                }
            }
            for (int32 i = 0; i < NewNum && OldNum > 0; ++i)
            {
                Array->Swap(Value, i, OldNum + i);
            }
            Array->SetNum(Value, NewNum);
            return true;
        }

        return ValueFromText(Prop, Value, Text);
    }

    static FString ValueToText(const FProperty* Property, const void* ConstValue)
    {
        FProperty* Prop = const_cast<FProperty*>(Property);
        void* Value = const_cast<void*>(ConstValue);

        switch (Prop->GetType())
        {
        case EPropertyTypeFlags::Int8:    return *Format("{}", (int32)*static_cast<int8*>(Value));
        case EPropertyTypeFlags::Int16:   return *Format("{}", (int32)*static_cast<int16*>(Value));
        case EPropertyTypeFlags::Int32:   return *Format("{}", *static_cast<int32*>(Value));
        case EPropertyTypeFlags::Int64:   return *Format("{}", *static_cast<int64*>(Value));
        case EPropertyTypeFlags::UInt8:   return *Format("{}", (uint32)*static_cast<uint8*>(Value));
        case EPropertyTypeFlags::UInt16:  return *Format("{}", (uint32)*static_cast<uint16*>(Value));
        case EPropertyTypeFlags::UInt32:
        case EPropertyTypeFlags::Entity:  return *Format("{}", *static_cast<uint32*>(Value));
        case EPropertyTypeFlags::UInt64:  return *Format("{}", *static_cast<uint64*>(Value));

        // to_string on a float emits six trailing zeroes, making a table of whole numbers unreadable.
        case EPropertyTypeFlags::Float:
            return Format("{:g}", (double)*static_cast<float*>(Value));
        case EPropertyTypeFlags::Double:
            return Format("{:g}", *static_cast<double*>(Value));

        case EPropertyTypeFlags::Bool:    return *static_cast<bool*>(Value) ? "true" : "false";
        case EPropertyTypeFlags::Name:    return static_cast<FName*>(Value)->ToString();
        case EPropertyTypeFlags::String:  return *static_cast<FString*>(Value);

        case EPropertyTypeFlags::Enum:
            {
                FEnumProperty* EnumProp = static_cast<FEnumProperty*>(Prop);
                CEnum* Enum = EnumProp->GetEnum();
                FNumericProperty* Inner = EnumProp->GetInnerProperty();
                if (Enum == nullptr || Inner == nullptr)
                {
                    return FString();
                }

                // Through the inner, which knows the underlying width and signedness.
                const uint64 Raw = (uint64)Inner->GetSignedIntPropertyValue(Value);

                // A spreadsheet column of qualified names is unreadable, and FromText accepts both forms.
                const FString Qualified = Enum->GetNameAtValue(Raw).ToString();
                const int32 Separator = Qualified.FindLast("::");
                return Separator == Constants::kIndexNone ? Qualified : Qualified.Mid(Separator + 2);
            }

        case EPropertyTypeFlags::Object:
            {
                CObject* Object = static_cast<TStrongObjectPtr<CObject>*>(Value)->Get();
                if (Object == nullptr || Object->GetPackage() == nullptr)
                {
                    return FString();
                }
                return Object->GetPackage()->GetName().ToString();
            }

        case EPropertyTypeFlags::SoftObject:
            {
                return static_cast<const FSoftObjectPath*>(Value)->GetPath();
            }

        // Members are written by name, so the text still reads back after the struct reorders or gains fields.
        case EPropertyTypeFlags::Struct:
            {
                const CStruct* Struct = static_cast<FStructProperty*>(Prop)->GetStruct();
                FString Out = "(";
                bool bFirst = true;
                for (FProperty* Member : Struct->GetProperties())
                {
                    if (!bFirst)
                    {
                        Out += ',';
                    }
                    bFirst = false;
                    AppendArrayElement(Out, Member->GetPropertyName().ToString() + "=" + ToText(Member, Value));
                }
                Out += ')';
                return Out;
            }

        default:
            return FString();
        }
    }

    static bool ValueFromText(const FProperty* Property, void* Value, FStringView Text)
    {
        FProperty* Prop = const_cast<FProperty*>(Property);

        switch (Prop->GetType())
        {
        case EPropertyTypeFlags::Int8:    return ParseSigned(Text, *static_cast<int8*>(Value));
        case EPropertyTypeFlags::Int16:   return ParseSigned(Text, *static_cast<int16*>(Value));
        case EPropertyTypeFlags::Int32:   return ParseSigned(Text, *static_cast<int32*>(Value));
        case EPropertyTypeFlags::Int64:   return ParseSigned(Text, *static_cast<int64*>(Value));
        case EPropertyTypeFlags::UInt8:   return ParseUnsigned(Text, *static_cast<uint8*>(Value));
        case EPropertyTypeFlags::UInt16:  return ParseUnsigned(Text, *static_cast<uint16*>(Value));
        case EPropertyTypeFlags::UInt32:
        case EPropertyTypeFlags::Entity:  return ParseUnsigned(Text, *static_cast<uint32*>(Value));
        case EPropertyTypeFlags::UInt64:  return ParseUnsigned(Text, *static_cast<uint64*>(Value));
        case EPropertyTypeFlags::Float:   return ParseFloating(Text, *static_cast<float*>(Value));
        case EPropertyTypeFlags::Double:  return ParseFloating(Text, *static_cast<double*>(Value));
        case EPropertyTypeFlags::Bool:    return ParseBool(Text, *static_cast<bool*>(Value));

        case EPropertyTypeFlags::Name:
            *static_cast<FName*>(Value) = FName(FString(Text.GetData(), Text.Len()));
            return true;

        case EPropertyTypeFlags::String:
            *static_cast<FString*>(Value) = FString(Text.GetData(), Text.Len());
            return true;

        case EPropertyTypeFlags::Enum:
            {
                FEnumProperty* EnumProp = static_cast<FEnumProperty*>(Prop);
                CEnum* Enum = EnumProp->GetEnum();
                FNumericProperty* Inner = EnumProp->GetInnerProperty();
                if (Enum == nullptr || Inner == nullptr)
                {
                    return false;
                }

                // Accepts the bare enumerator and the qualified form a re-export would produce.
                const FString Typed(Text.GetData(), Text.Len());
                const FName Candidates[] =
                {
                    FName(Typed),
                    FName(Enum->GetName().ToString() + "::" + Typed),
                };

                for (const FName& Entry : Candidates)
                {
                    const uint64 Raw = Enum->GetEnumValueByName(Entry);

                    // GetEnumValueByName cannot separate not-found from a legitimate 0, so confirm the round trip.
                    if (Enum->GetNameAtValue(Raw) != Entry)
                    {
                        continue;
                    }

                    Inner->SetIntPropertyValue(Value, (int64)Raw);
                    return true;
                }

                return false;
            }

        case EPropertyTypeFlags::Object:
            {
                auto* Ptr = static_cast<TStrongObjectPtr<CObject>*>(Value);
                if (Text.IsEmpty())
                {
                    *Ptr = nullptr;
                    return true;
                }

                CObject* Loaded = StaticLoadObject(Text);
                if (Loaded == nullptr)
                {
                    return false;
                }

                // A CSV can name any asset, and writing an unrelated one in would bypass the reflection system.
                CClass* Required = static_cast<FObjectProperty*>(Prop)->GetPropertyClass();
                if (Required != nullptr && !Loaded->GetClass()->IsChildOf(Required))
                {
                    return false;
                }

                *Ptr = Loaded;
                return true;
            }

        case EPropertyTypeFlags::SoftObject:
            {
                auto* Path = static_cast<FSoftObjectPath*>(Value);
                if (Text.IsEmpty())
                {
                    Path->Reset();
                    return true;
                }

                // Resolving finds the asset without loading it, so a mistyped path fails at import rather than in game.
                FSoftObjectPath Candidate(Text);
                if (!Candidate.GetGUID().IsValid())
                {
                    return false;
                }
                *Path = Move(Candidate);
                return true;
            }

        case EPropertyTypeFlags::Struct:
            {
                const CStruct* Struct = static_cast<FStructProperty*>(Prop)->GetStruct();

                // Restored from its own text on failure, so a bad member leaves the whole value as it was.
                const FString Previous = ValueToText(Prop, Value);
                if (ParseStructText(Struct, Value, Text))
                {
                    return true;
                }
                ParseStructText(Struct, Value, FStringView(*Previous, Previous.Len()));
                return false;
            }

        default:
            return false;
        }
    }
}
