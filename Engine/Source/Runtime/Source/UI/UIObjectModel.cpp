#include "UI/UIObjectModel.h"

#include "Containers/Algorithm.h"
#include "Core/Object/Class.h"
#include "Core/Object/Object.h"
#include "Core/Reflection/PropertyText.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Log/Log.h"
#include "UI/UIDesignModel.h"
#include "UI/UIScript.h"

namespace Lumina
{
    namespace
    {
        // An enumerator without the name of its enum.
        FStringView ShortEnumerator(const FName& Name)
        {
            const FStringView Text = *Name;
            const int32 Separator = Text.FindLast(':');
            return Separator < 0 ? Text : Text.Mid(Separator + 1);
        }

        FUIData ReadEnum(const FEnumProperty& Property, const void* Value)
        {
            const int64 Raw = Property.GetInnerProperty()->GetSignedIntPropertyValue(Value);
            if (const CEnum* Enum = Property.GetEnum())
            {
                for (const TPair<FName, uint64>& Entry : Enum->Names)
                {
                    if (int64(Entry.Value) == Raw)
                    {
                        return FUIData(ShortEnumerator(Entry.Key));
                    }
                }
            }
            return FUIData(Raw);
        }

        bool WriteEnum(const FEnumProperty& Property, void* Value, const FUIData& In)
        {
            if (const CEnum* Enum = Property.GetEnum(); Enum && In.IsText())
            {
                for (const TPair<FName, uint64>& Entry : Enum->Names)
                {
                    if (EqualsIgnoreCase(FStringView(In.Text), *Entry.Key) || EqualsIgnoreCase(FStringView(In.Text), ShortEnumerator(Entry.Key)))
                    {
                        Property.GetInnerProperty()->SetIntPropertyValue(Value, int64(Entry.Value));
                        return true;
                    }
                }
            }
            if (In.IsNumber())
            {
                Property.GetInnerProperty()->SetIntPropertyValue(Value, In.AsInt());
            }
            return In.IsNumber();
        }

        bool CanShow(EPropertyTypeFlags Type)
        {
            switch (Type)
            {
            case EPropertyTypeFlags::Bool:   case EPropertyTypeFlags::Int8:   case EPropertyTypeFlags::Int16:
            case EPropertyTypeFlags::Int32:  case EPropertyTypeFlags::Int64:  case EPropertyTypeFlags::UInt8:
            case EPropertyTypeFlags::UInt16: case EPropertyTypeFlags::UInt32: case EPropertyTypeFlags::UInt64:
            case EPropertyTypeFlags::Float:  case EPropertyTypeFlags::Double: case EPropertyTypeFlags::String:
            case EPropertyTypeFlags::Name:   case EPropertyTypeFlags::Enum:   case EPropertyTypeFlags::Entity:
            case EPropertyTypeFlags::Struct: case EPropertyTypeFlags::Vector:
                return true;
            default:
                return false;
            }
        }

        FUIData ReadProperty(const FProperty& Property, const void* Value)
        {
            switch (Property.GetType())
            {
            case EPropertyTypeFlags::Bool:   return FUIData(*static_cast<const bool*>(Value));
            case EPropertyTypeFlags::Int8:   return FUIData(int32(*static_cast<const int8*>(Value)));
            case EPropertyTypeFlags::Int16:  return FUIData(int32(*static_cast<const int16*>(Value)));
            case EPropertyTypeFlags::Int32:  return FUIData(*static_cast<const int32*>(Value));
            case EPropertyTypeFlags::Int64:  return FUIData(*static_cast<const int64*>(Value));
            case EPropertyTypeFlags::UInt8:  return FUIData(int32(*static_cast<const uint8*>(Value)));
            case EPropertyTypeFlags::UInt16: return FUIData(int32(*static_cast<const uint16*>(Value)));
            case EPropertyTypeFlags::Entity:
            case EPropertyTypeFlags::UInt32: return FUIData(int64(*static_cast<const uint32*>(Value)));
            case EPropertyTypeFlags::UInt64: return FUIData(int64(*static_cast<const uint64*>(Value)));
            case EPropertyTypeFlags::Float:  return FUIData(double(*static_cast<const float*>(Value)));
            case EPropertyTypeFlags::Double: return FUIData(*static_cast<const double*>(Value));
            case EPropertyTypeFlags::String: return FUIData(*static_cast<const FString*>(Value));
            case EPropertyTypeFlags::Name:   return FUIData(*(*static_cast<const FName*>(Value)));
            case EPropertyTypeFlags::Enum:   return ReadEnum(static_cast<const FEnumProperty&>(Property), Value);
            default:                         return FUIData();
            }
        }

        // Leaves the value alone and returns false when it cannot take what a page wrote.
        bool WriteProperty(const FProperty& Property, void* Value, const FUIData& In)
        {
            switch (Property.GetType())
            {
            case EPropertyTypeFlags::String: *static_cast<FString*>(Value) = In.AsText(); return true;
            case EPropertyTypeFlags::Name:   *static_cast<FName*>(Value) = FName(In.AsText()); return true;
            case EPropertyTypeFlags::Enum:   return WriteEnum(static_cast<const FEnumProperty&>(Property), Value, In);
            default:                         break;
            }
            if (!In.IsNumber())
            {
                return false;
            }
            switch (Property.GetType())
            {
            case EPropertyTypeFlags::Bool:   *static_cast<bool*>(Value) = In.AsNumber() != 0.0; return true;
            case EPropertyTypeFlags::Float:  *static_cast<float*>(Value) = float(In.AsNumber()); return true;
            case EPropertyTypeFlags::Double: *static_cast<double*>(Value) = In.AsNumber(); return true;
            case EPropertyTypeFlags::Int8:   case EPropertyTypeFlags::Int16:  case EPropertyTypeFlags::Int32:  case EPropertyTypeFlags::Int64:
            case EPropertyTypeFlags::UInt8:  case EPropertyTypeFlags::UInt16: case EPropertyTypeFlags::UInt32: case EPropertyTypeFlags::UInt64:
                static_cast<const FNumericProperty&>(Property).SetIntPropertyValue(Value, In.AsInt());
                return true;
            default:
                return false;
            }
        }

        // The function PROPERTY(Change = ...) names, when it can be called as one.
        const FFunction* FindChangeHandler(const CClass& Class, const FProperty& Property, bool bReport)
        {
            const FStringView Name = Property.GetMetadata("Change");
            if (Name.IsEmpty())
            {
                return nullptr;
            }
            const FFunction* Change = Class.FindFunction(FName(Name));
            if (!Change)
            {
                if (bReport)
                {
                    LOG_WARN("[UI] {}.{} names Change = {}, which is not a reflected function of the class.", Class.GetName(), Property.GetPropertyName(), Name);
                }
                return nullptr;
            }
            const TSpan<FProperty* const> Params = Change->GetArguments();
            if (Params.IsEmpty() || (Params.Num() == 2 && Params[0]->HasSameValueType(&Property) && Params[1]->HasSameValueType(&Property)))
            {
                return Change;
            }
            if (bReport)
            {
                LOG_WARN("[UI] {}.{} names Change = {}, which must take no arguments or (Old, New) of type {}, so it will not run.",
                    Class.GetName(), Property.GetPropertyName(), Name, PropertyTypePlainNames[size_t(Property.GetType())]);
            }
            return nullptr;
        }
    }

    FUIObjectModel::FUIObjectModel(FName InName, CObject& InObject, bool bInPreview) : FUIModel(InName), Object(&InObject), bPreview(bInPreview)
    {
        const CClass& Class = *InObject.GetClass();
        TVector<UIBinding::FBoundValue> Values;
        UIBinding::GetBoundValues(&Class, Values);
        TVector<FProperty*> Watched;
        for (const UIBinding::FBoundValue& Value : Values)
        {
            if (!CanShow(Value.Property->GetType()))
            {
                LOG_WARN("[UI] {}.{} is bound but its type cannot be shown in a UI.", Class.GetName(), Value.Property->GetPropertyName());
                continue;
            }
            if (AddVariable(FName(Value.Name)) < 0)
            {
                continue;
            }
            Entries.AddDefaultedGetRef().Property = Value.Property;
            Watched.Add(Value.Property);
            if (!bPreview)
            {
                std::ignore = FindChangeHandler(Class, *Value.Property, true);
            }
        }
        Snapshot.Capture(Watched, Object);

        TVector<UIBinding::FBoundFunction> Bound;
        UIBinding::GetBoundFunctions(&Class, Bound);
        for (const UIBinding::FBoundFunction& Function : Bound)
        {
            if (!Function.bComputed)
            {
                if (AddCommand(FName(Function.Name)) >= 0)
                {
                    Functions.Add(Function.Function);
                }
            }
            else if (const int32 Variable = AddVariable(FName(Function.Name)); Variable >= 0)
            {
                Entries.AddDefaultedGetRef().Function = Function.Function;
                Entries[Variable].Last = bPreview ? FUIData(Function.Name) : Evaluate(Variable);
            }
        }
    }

    FUIData FUIObjectModel::Evaluate(int32 Variable) const
    {
        const FFunction& Function = *Entries[Variable].Function;
        const FFunctionFrame Frame(Function);
        Frame.Invoke(Object);
        const FProperty* Return = Function.GetReturnParam();
        return Return ? ReadProperty(*Return, Return->GetValuePtr<void>(Frame.GetMemory())) : FUIData();
    }

    void FUIObjectModel::Poll()
    {
        for (int32 Variable = 0; Variable < Entries.Num() && Object; ++Variable)
        {
            FEntry& Entry = Entries[Variable];
            if (Entry.Property)
            {
                if (!Snapshot.Matches(Variable, Object))
                {
                    Snapshot.Store(Variable, Object);
                    Touch(Variable);
                }
            }
            else if (!bPreview)
            {
                FUIData Now = Evaluate(Variable);
                if (!(Now == Entry.Last))
                {
                    Entry.Last = Move(Now);
                    Touch(Variable);
                }
            }
        }
    }

    const FProperty* FUIObjectModel::Follow(const FEntry& Entry, TSpan<const FUIPathStep>& Path, void*& OutValue) const
    {
        if (!Object || !Entry.Property)
        {
            return nullptr;
        }
        const FProperty* Property = Entry.Property;
        OutValue = Property->GetValuePtr<void>(static_cast<void*>(Object));
        while (Property && !Path.IsEmpty())
        {
            const FUIPathStep& Step = Path[0];
            if (Property->GetType() == EPropertyTypeFlags::Struct && Step.Index < 0)
            {
                Property = static_cast<const FStructProperty*>(Property)->GetStruct()->GetProperty(Step.Member);
                OutValue = Property ? Property->GetValuePtr<void>(OutValue) : nullptr;
            }
            else if (Property->GetType() == EPropertyTypeFlags::Vector && Step.Index >= 0)
            {
                const FArrayProperty* Array = static_cast<const FArrayProperty*>(Property);
                Property = Step.Index < Array->Num(OutValue) ? Array->GetInternalProperty() : nullptr;
                OutValue = Property ? Array->GetAt(OutValue, Step.Index) : nullptr;
            }
            else
            {
                break;
            }
            Path = Path.RightChop(1);
        }
        return Property;
    }

    void FUIObjectModel::Read(int32 Variable, TSpan<const FUIPathStep> Path, FUIData& Out) const
    {
        const FEntry& Entry = Entries[Variable];
        if (Entry.Function)
        {
            Out = Path.IsEmpty() ? Entry.Last : FUIData();
            return;
        }
        void* Value = nullptr;
        const FProperty* Property = Follow(Entry, Path, Value);
        if (Property && Path.IsEmpty())
        {
            Out = ReadProperty(*Property, Value);
        }
        else if (Property && Path.Num() == 1 && Property->GetType() == EPropertyTypeFlags::Vector && EqualsIgnoreCase(FStringView(*Path[0].Member), "size"))
        {
            Out = FUIData(static_cast<const FArrayProperty*>(Property)->Num(Value));
        }
    }

    int32 FUIObjectModel::Num(int32 Variable, TSpan<const FUIPathStep> Path) const
    {
        void* Value = nullptr;
        const FProperty* Property = Follow(Entries[Variable], Path, Value);
        return Property && Path.IsEmpty() && Property->GetType() == EPropertyTypeFlags::Vector ? static_cast<const FArrayProperty*>(Property)->Num(Value) : 0;
    }

    void FUIObjectModel::ListMembers(int32 Variable, TSpan<const FUIPathStep> Path, TVector<FName>& Out) const
    {
        void* Value = nullptr;
        const FProperty* Property = Follow(Entries[Variable], Path, Value);
        if (Property && Path.IsEmpty() && Property->GetType() == EPropertyTypeFlags::Struct)
        {
            static_cast<const FStructProperty*>(Property)->GetStruct()->ForEachProperty<FProperty>([&](const FProperty* Member) { Out.Add(Member->GetPropertyName()); });
        }
    }

    bool FUIObjectModel::Write(int32 Variable, TSpan<const FUIPathStep> Path, const FUIData& Value)
    {
        void* Place = nullptr;
        const FProperty* Property = Follow(Entries[Variable], Path, Place);
        if (!Property || !Path.IsEmpty() || !WriteProperty(*Property, Place, Value))
        {
            return false;
        }
        if (!Snapshot.IsTracked(Variable) || !Snapshot.Matches(Variable, Object))
        {
            RunChangeHandler(Variable);
        }
        return true;
    }

    void FUIObjectModel::RunChangeHandler(int32 Variable)
    {
        const FProperty& Property = *Entries[Variable].Property;
        if (const FFunction* Change = bPreview ? nullptr : FindChangeHandler(*Object->GetClass(), Property, false))
        {
            const FFunctionFrame Frame(*Change);
            const TSpan<FProperty* const> Params = Change->GetArguments();
            if (Params.Num() == 2)
            {
                const void* Now = Property.GetValuePtr<void>(static_cast<void*>(Object));
                Params[0]->CopyCompleteValue(Params[0]->GetValuePtr<void>(Frame.GetMemory()), Snapshot.IsTracked(Variable) ? Snapshot.Slot(Variable) : Now);
                Params[1]->CopyCompleteValue(Params[1]->GetValuePtr<void>(Frame.GetMemory()), Now);
            }
            Frame.Invoke(Object);
        }
        // The handler may have let go of the object.
        if (Object)
        {
            Snapshot.Store(Variable, Object);
        }
    }

    bool FUIObjectModel::ShouldWarn(FString Key)
    {
        if (Warned.Contains(Key))
        {
            return false;
        }
        Warned.Add(Move(Key));
        return true;
    }

    void FUIObjectModel::Run(int32 Command, TSpan<const FUIData> Arguments)
    {
        const FFunction& Function = *Functions[Command];
        const FString Called(*Function.GetFunctionName());
        if (bPreview)
        {
            RecordFiredCommand(Fired, Called, Arguments);
            return;
        }
        if (!Object)
        {
            return;
        }
        const FFunctionFrame Frame(Function);
        const TSpan<FProperty* const> Params = Function.GetArguments();
        if (Params.Num() != Arguments.Num() && ShouldWarn(Called))
        {
            LOG_WARN("[UI] {}.{} takes {} argument(s) but the markup passes {}; missing ones run as defaults and extra ones are dropped.", GetName(), Called, Params.Num(), Arguments.Num());
        }
        for (int32 Index = 0; Index < Math::Min(Params.Num(), Arguments.Num()); ++Index)
        {
            const FProperty& Param = *Params[Index];
            if (!WriteProperty(Param, Param.GetValuePtr<void>(Frame.GetMemory()), Arguments[Index]) && ShouldWarn(Format("{}#{}", Called, Index)))
            {
                LOG_WARN("[UI] {}.{} could not read '{}' as its {} argument {}, so it runs with the default.", GetName(), Called, Arguments[Index].AsText(),
                    PropertyTypePlainNames[size_t(Param.GetType())], Param.GetPropertyName());
            }
        }
        Frame.Invoke(Object);
    }

    FString FUIObjectModel::GetText(FStringView Path) const
    {
        void* Container = nullptr;
        const FProperty* Property = UIBinding::ResolvePath(Object, Path, Container);
        return Property ? Reflection::ToText(Property, Container) : FString();
    }

    bool FUIObjectModel::SetText(FStringView Path, FStringView Text)
    {
        void* Container = nullptr;
        const FProperty* Property = UIBinding::ResolvePath(Object, Path, Container);
        return Property && Reflection::FromText(Property, Container, Text);
    }
}
