#include "UI/UIStructModel.h"

#include "Containers/Algorithm.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/PropertyText.h"
#include "Core/Reflection/Type/Function.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Log/Log.h"
#include "Scripting/ScriptStruct.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/Component.h"

namespace Lumina
{
    namespace
    {
        FString MetaInChain(const CStruct& Type, FName Key)
        {
            for (const CStruct* Current = &Type; Current; Current = Current->GetSuperStruct())
            {
                if (Current->HasMeta(Key))
                {
                    return Current->GetMeta(Key);
                }
            }
            return {};
        }

        bool BindsAnything(const CStruct& Type)
        {
            return Algo::AnyOf(Type.GetProperties(), [](const FProperty* Property) { return Property->HasMetadata("Bind"); })
                || Algo::AnyOf(Type.GetFunctions(), [](const FFunction* Function) { return EnumHasAnyFlags(Function->GetFunctionFlags(), EFunctionFlags::UIBind); });
        }

        template<typename TVisitor>
        void ForEachModelType(TVisitor&& Visitor)
        {
            ForEachComponentStruct([&](CStruct* Type)
            {
                // A script's component that is gone stays on its entities until they go too.
                const CScriptStruct* Script = Cast<CScriptStruct>(Type);
                if (!(Script && Script->IsSuperseded()) && BindsAnything(*Type))
                {
                    Visitor(*Type);
                }
            });
        }

        uint64 ShapeOf(const CStruct& Type, const FString& Name)
        {
            FString Text = Name;
            TVector<UIBinding::FBoundValue> Values;
            UIBinding::GetBoundValues(Type, Values);
            for (const UIBinding::FBoundValue& Value : Values)
            {
                Text += Format("|{}={}#{}", Value.Name, Value.Property->GetPropertyName(), Value.Property->GetMetadata("Change"));
            }
            TVector<UIBinding::FBoundFunction> Functions;
            UIBinding::GetBoundFunctions(Type, Functions);
            for (const UIBinding::FBoundFunction& Function : Functions)
            {
                Text += Format("|{}({})", Function.Name, Function.bComputed);
            }
            for (const FProperty* Property : Type.GetProperties())
            {
                Text += Property->HasMetadata("Element") ? Format("|{}@{}", Property->GetPropertyName(), Property->GetMetadata("Element")) : FString();
            }
            return Hash::GetHash64(*Text, size_t(Text.Len()));
        }

        EUIVarType DesignTypeOf(const FProperty* Property)
        {
            switch (Property->GetType())
            {
                case EPropertyTypeFlags::Bool:   return EUIVarType::Bool;
                case EPropertyTypeFlags::Float:  return EUIVarType::Float;
                case EPropertyTypeFlags::Double: return EUIVarType::Double;
                case EPropertyTypeFlags::Int8:   case EPropertyTypeFlags::Int16:  case EPropertyTypeFlags::Int32:
                case EPropertyTypeFlags::Int64:  case EPropertyTypeFlags::UInt8:  case EPropertyTypeFlags::UInt16:
                case EPropertyTypeFlags::UInt32: case EPropertyTypeFlags::UInt64: case EPropertyTypeFlags::Enum:
                case EPropertyTypeFlags::Entity:
                    return EUIVarType::Int;
                default:
                    return EUIVarType::String;
            }
        }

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
        const FFunction* FindChangeHandler(const CStruct& Type, const FProperty& Property, bool bReport)
        {
            const FStringView Name = Property.GetMetadata("Change");
            if (Name.IsEmpty())
            {
                return nullptr;
            }
            const FFunction* Change = Type.FindFunction(FName(Name));
            if (!Change)
            {
                if (bReport)
                {
                    LOG_WARN("[UI] {}.{} names Change = {}, which is not a reflected function of the struct.", Type.GetName(), Property.GetPropertyName(), Name);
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
                    Type.GetName(), Property.GetPropertyName(), Name, PropertyTypePlainNames[size_t(Property.GetType())]);
            }
            return nullptr;
        }
    }
}

namespace Lumina::UIBinding
{
    void GetBoundValues(const CStruct& Type, TVector<FBoundValue>& Out)
    {
        Out.Reset();
        for (FProperty* Property : Type.GetProperties())
        {
            if (!Property->HasMetadata("Bind"))
            {
                continue;
            }
            const FCStringView Renamed = Property->GetMetadata("Bind");
            FBoundValue& Value = Out.EmplaceGetRef();
            Value.Name = Renamed.IsEmpty() ? FString(*Property->GetPropertyName()) : FString(Renamed.GetData(), Renamed.Len());
            Value.Property = Property;
        }
    }

    void GetBoundFunctions(const CStruct& Type, TVector<FBoundFunction>& Out)
    {
        Out.Reset();
        for (const FFunction* Function : Type.GetFunctions())
        {
            if (!EnumHasAnyFlags(Function->GetFunctionFlags(), EFunctionFlags::UIBind))
            {
                continue;
            }

            // A C# get-only property arrives as its getter, which RML names by the property.
            FString Name(*Function->GetFunctionName());
            if (Name.FindLast("get_", 0) == 0)
            {
                Name = Name.Mid(4);
            }
            const bool bTaken = Algo::AnyOf(Out, [&Name](const FBoundFunction& Existing) { return Existing.Name == Name; });
            if (bTaken)
            {
                continue;
            }

            FBoundFunction& Bound = Out.EmplaceGetRef();
            Bound.Name = Name;
            Bound.Function = Function;
            Bound.bComputed = Function->GetArguments().IsEmpty() && Function->GetReturnParam() != nullptr;
        }
    }

    FString ModelName(const CStruct& Type)
    {
        FString Declared = MetaInChain(Type, "DataModel");
        if (!Declared.IsEmpty())
        {
            return Declared;
        }
        const FString Name(*Type.GetName());
        const bool bPrefixed = Name.Len() > 1 && Name[0] == 'S' && Name[1] >= 'A' && Name[1] <= 'Z';
        return bPrefixed ? Name.Mid(1) : Name;
    }

    CStruct* FindModelType(FStringView Name)
    {
        CStruct* Found = nullptr;
        ForEachModelType([&](CStruct& Type)
        {
            if (!Found && ModelName(Type).View() == Name)
            {
                Found = &Type;
            }
        });
        return Found;
    }

    void EnumerateModelTypes(TVector<FUIModelInfo>& Out)
    {
        Out.Reset();
        ForEachModelType([&](CStruct& Type)
        {
            Out.Add({ ModelName(Type), FString(*Type.GetName()), MetaInChain(Type, "UIDocument") });
        });
    }

    const FProperty* ResolvePath(const CStruct& Type, void* Data, FStringView Path, void*& OutContainer)
    {
        OutContainer = nullptr;
        if (Data == nullptr || Path.IsEmpty())
        {
            return nullptr;
        }

        const int32 RootEnd = Path.Find('.');
        const FStringView Root = RootEnd == Constants::kIndexNone ? Path : Path.Left(RootEnd);
        TVector<FBoundValue> Values;
        GetBoundValues(Type, Values);
        const FProperty* Property = nullptr;
        for (const FBoundValue& Value : Values)
        {
            if (FStringView(*Value.Name, Value.Name.Len()) == Root)
            {
                Property = Value.Property;
            }
        }
        void* Container = Data;

        FStringView Rest = RootEnd == Constants::kIndexNone ? FStringView() : Path.Mid(RootEnd + 1);
        while (Property != nullptr && !Rest.IsEmpty())
        {
            if (Property->GetType() != EPropertyTypeFlags::Struct)
            {
                return nullptr;
            }
            Container = const_cast<FProperty*>(Property)->GetValuePtr<void>(Container);
            const int32 SegmentEnd = Rest.Find('.');
            const FStringView Segment = SegmentEnd == Constants::kIndexNone ? Rest : Rest.Left(SegmentEnd);
            const FProperty* Member = nullptr;
            for (const FProperty* Candidate : static_cast<const FStructProperty*>(Property)->GetStruct()->GetProperties())
            {
                if (FStringView(*Candidate->GetPropertyName()) == Segment)
                {
                    Member = Candidate;
                }
            }
            Property = Member;
            Rest = SegmentEnd == Constants::kIndexNone ? FStringView() : Rest.Mid(SegmentEnd + 1);
        }

        OutContainer = Property != nullptr ? Container : nullptr;
        return Property;
    }

    void Describe(const CStruct& Type, const void* Data, FUIDesignModel& Out)
    {
        Out = FUIDesignModel();
        Out.Name = ModelName(Type);
        Out.SourceType = FString(*Type.GetName());
        Out.DocumentPath = MetaInChain(Type, "UIDocument");

        TVector<FBoundValue> Values;
        GetBoundValues(Type, Values);
        for (const FBoundValue& Value : Values)
        {
            if (Value.Property->GetType() == EPropertyTypeFlags::Vector)
            {
                const FArrayProperty* Array = static_cast<const FArrayProperty*>(Value.Property);
                const FProperty* Inner = Array->GetInternalProperty();
                FUIDesignList& List = Out.Lists.EmplaceGetRef();
                List.Name = Value.Name;

                const CStruct* ItemType = Inner->GetType() == EPropertyTypeFlags::Struct ? static_cast<const FStructProperty*>(Inner)->GetStruct() : nullptr;
                if (ItemType != nullptr)
                {
                    for (const FProperty* Member : ItemType->GetProperties())
                    {
                        List.Members.Emplace(*Member->GetPropertyName());
                    }
                }

                void* Items = const_cast<FProperty*>(Value.Property)->GetValuePtr<void>(const_cast<void*>(Data));
                const int32 Count = Math::Min(Array->Num(Items), 64);
                for (int32 Row = 0; Row < Count; ++Row)
                {
                    const void* Item = Array->GetAt(Items, Row);
                    TVector<FString>& Cells = List.Rows.EmplaceGetRef();
                    if (ItemType != nullptr)
                    {
                        for (const FProperty* Member : ItemType->GetProperties())
                        {
                            Cells.Add(Reflection::ToText(Member, Item));
                        }
                    }
                    else
                    {
                        Cells.Add(Reflection::ToText(Inner, Item));
                    }
                }
                continue;
            }

            if (Value.Property->GetType() == EPropertyTypeFlags::Struct)
            {
                const void* Fields = const_cast<FProperty*>(Value.Property)->GetValuePtr<void>(const_cast<void*>(Data));
                for (const FProperty* Member : static_cast<const FStructProperty*>(Value.Property)->GetStruct()->GetProperties())
                {
                    if (Reflection::IsTextConvertible(Member))
                    {
                        FUIDesignScalar& Scalar = Out.Scalars.EmplaceGetRef();
                        Scalar.Name = Value.Name + "." + *Member->GetPropertyName();
                        Scalar.Type = DesignTypeOf(Member);
                        Scalar.Value = Reflection::ToText(Member, Fields);
                        Scalar.bWritable = true;
                    }
                }
                continue;
            }

            FUIDesignScalar& Scalar = Out.Scalars.EmplaceGetRef();
            Scalar.Name = Value.Name;
            Scalar.Type = DesignTypeOf(Value.Property);
            Scalar.Value = Reflection::ToText(Value.Property, Data);
            Scalar.bWritable = true;
        }

        TVector<FBoundFunction> Functions;
        GetBoundFunctions(Type, Functions);
        for (const FBoundFunction& Bound : Functions)
        {
            if (Bound.bComputed)
            {
                FUIDesignScalar& Scalar = Out.Scalars.EmplaceGetRef();
                Scalar.Name = Bound.Name;
                Scalar.Type = DesignTypeOf(Bound.Function->GetReturnParam());
                Scalar.Value = Bound.Name;
                continue;
            }
            FUIDesignCommand& Command = Out.Commands.EmplaceGetRef();
            Command.Name = Bound.Name;
            for (const FProperty* Param : Bound.Function->GetArguments())
            {
                Command.Params.Emplace(*Param->GetPropertyName());
            }
        }
    }
}

namespace Lumina
{
    void FUIModelTypes::Refresh()
    {
        const ECS::FComponentTypeRegistry& Types = ECS::FComponentTypeRegistry::Get();
        const auto IsReplaced = [&](const FEntry& Entry) { return Types.GetInfo(Entry.Id).GetBoundStruct() != Entry.Type; };
        if (!bStale && NumSeen == Types.Num() && !Algo::AnyOf(Entries, IsReplaced))
        {
            return;
        }
        bStale = false;
        NumSeen = Types.Num();
        Entries.Reset();
        ForEachModelType([&](CStruct& Type)
        {
            const FString Name = UIBinding::ModelName(Type);
            Entries.Add({ Types.FindByStruct(&Type), &Type, FName(Name), MetaInChain(Type, "UIDocument"), ShapeOf(Type, Name) });
        });
    }

    FUIStructModel::FUIStructModel(const FUIModelTypes::FEntry& Type, ECS::FRegistry& InRegistry, ECS::FEntity InEntity)
        : FUIModel(Type.Name), Type(const_cast<CStruct*>(Type.Type)), Shape(Type.Shape), Registry(&InRegistry), Pool(&InRegistry.AssureStorage(Type.Id)), TypeId(Type.Id), Entity(InEntity)
    {
        Pool->TrackChanges();
        Bind();
    }

    FUIStructModel::FUIStructModel(FName InName, CStruct& InType, void* InMemory) : FUIModel(InName), Type(&InType), Memory(InMemory)
    {
        Bind();
    }

    void FUIStructModel::Bind()
    {
        void* Data = Find();
        TVector<UIBinding::FBoundValue> Values;
        UIBinding::GetBoundValues(*Type, Values);
        TVector<FProperty*> Watched;
        for (const UIBinding::FBoundValue& Value : Values)
        {
            if (!CanShow(Value.Property->GetType()))
            {
                LOG_WARN("[UI] {}.{} is bound but its type cannot be shown in a UI.", Type->GetName(), Value.Property->GetPropertyName());
                continue;
            }
            if (AddVariable(FName(Value.Name)) < 0)
            {
                continue;
            }
            Entries.AddDefaultedGetRef().Property = Value.Property;
            Watched.Add(Value.Property);
            if (Pool)
            {
                std::ignore = FindChangeHandler(*Type, *Value.Property, true);
            }
        }
        if (Data)
        {
            Snapshot.Capture(Watched, Data);
        }

        TVector<UIBinding::FBoundFunction> Bound;
        UIBinding::GetBoundFunctions(*Type, Bound);
        for (const UIBinding::FBoundFunction& Function : Bound)
        {
            if (!Function.bComputed)
            {
                if (AddCommand(FName(Function.Name)) >= 0)
                {
                    Functions.Add(Function.Function);
                }
            }
            else if (AddVariable(FName(Function.Name)) >= 0)
            {
                FEntry& Entry = Entries.AddDefaultedGetRef();
                Entry.Function = Function.Function;
                Entry.Last = Pool && Data ? Evaluate(*Function.Function, Data) : FUIData(Function.Name);
            }
        }
    }

    void* FUIStructModel::Find() const
    {
        if (!Pool)
        {
            return Memory;
        }
        return Pool->GetTypeInfo().GetStruct() == Type.Get() && Pool->Contains(Entity) ? Pool->GetRaw(Entity) : nullptr;
    }

    void FUIStructModel::MarkWritten() const
    {
        if (Pool)
        {
            Registry->MarkChangedRaw(TypeId, Entity);
        }
    }

    void FUIStructModel::Release()
    {
        Pool = nullptr;
        Memory = nullptr;
    }

    bool FUIStructModel::Shows(const FUIModelTypes::FEntry& Entry) const
    {
        return Pool && Type.Get() == Entry.Type && Shape == Entry.Shape;
    }

    void FUIStructModel::FindElements(const FUIDocument& Page)
    {
        void* Data = Find();
        for (FProperty* Property : Type->GetProperties())
        {
            if (!Data || !Property->HasMetadata("Element") || Property->GetType() != EPropertyTypeFlags::Struct
                || static_cast<const FStructProperty*>(Property)->GetStruct() != SUIElement::StaticStruct())
            {
                continue;
            }
            const FCStringView Declared = Property->GetMetadata("Element");
            const FName Id = Declared.IsEmpty() ? Property->GetPropertyName() : FName(Declared);
            const FUIElement* Element = Page.Root->FindById(Id);
            if (!Element)
            {
                LOG_WARN("[UI] {}.{} found no element with id '{}' in '{}'.", Type->GetName(), Property->GetPropertyName(), Id, Page.Path);
            }
            Property->GetValuePtr<SUIElement>(Data)->Handle = Element ? Element->Handle : 0;
            MarkWritten();
        }
    }

    FUIData FUIStructModel::Evaluate(const FFunction& Function, void* Data) const
    {
        const FFunctionFrame Frame(Function);
        Frame.Invoke(Data);
        const FProperty* Return = Function.GetReturnParam();
        return Return ? ReadProperty(*Return, Return->GetValuePtr<void>(Frame.GetMemory())) : FUIData();
    }

    void FUIStructModel::Poll()
    {
        if (Pool && !Pool->HasChangedSince(Entity, LastSeen.Advance()))
        {
            return;
        }
        void* Data = Find();
        for (int32 Variable = 0; Variable < Entries.Num() && Data; ++Variable)
        {
            FEntry& Entry = Entries[Variable];
            if (Entry.Property)
            {
                if (!Snapshot.Matches(Variable, Data))
                {
                    Snapshot.Store(Variable, Data);
                    Touch(Variable);
                }
            }
            else if (Pool)
            {
                FUIData Now = Evaluate(*Entry.Function, Data);
                if (!(Now == Entry.Last))
                {
                    Entry.Last = Move(Now);
                    Touch(Variable);
                }
            }
        }
    }

    const FProperty* FUIStructModel::Follow(const FEntry& Entry, TSpan<const FUIPathStep>& Path, void*& OutValue) const
    {
        void* Data = Entry.Property ? Find() : nullptr;
        if (!Data)
        {
            return nullptr;
        }
        const FProperty* Property = Entry.Property;
        OutValue = Property->GetValuePtr<void>(Data);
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

    void FUIStructModel::Read(int32 Variable, TSpan<const FUIPathStep> Path, FUIData& Out) const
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

    int32 FUIStructModel::Num(int32 Variable, TSpan<const FUIPathStep> Path) const
    {
        void* Value = nullptr;
        const FProperty* Property = Follow(Entries[Variable], Path, Value);
        return Property && Path.IsEmpty() && Property->GetType() == EPropertyTypeFlags::Vector ? static_cast<const FArrayProperty*>(Property)->Num(Value) : 0;
    }

    void FUIStructModel::ListMembers(int32 Variable, TSpan<const FUIPathStep> Path, TVector<FName>& Out) const
    {
        void* Value = nullptr;
        const FProperty* Property = Follow(Entries[Variable], Path, Value);
        if (Property && Path.IsEmpty() && Property->GetType() == EPropertyTypeFlags::Struct)
        {
            static_cast<const FStructProperty*>(Property)->GetStruct()->ForEachProperty<FProperty>([&](const FProperty* Member) { Out.Add(Member->GetPropertyName()); });
        }
    }

    bool FUIStructModel::Write(int32 Variable, TSpan<const FUIPathStep> Path, const FUIData& Value)
    {
        void* Place = nullptr;
        const FProperty* Property = Follow(Entries[Variable], Path, Place);
        if (!Property || !Path.IsEmpty() || !WriteProperty(*Property, Place, Value))
        {
            return false;
        }
        MarkWritten();
        void* Data = Find();
        if (!Snapshot.IsTracked(Variable) || !Snapshot.Matches(Variable, Data))
        {
            RunChangeHandler(Variable, Data);
        }
        return true;
    }

    void FUIStructModel::RunChangeHandler(int32 Variable, void* Data)
    {
        const FProperty& Property = *Entries[Variable].Property;
        if (const FFunction* Change = Pool ? FindChangeHandler(*Type, Property, false) : nullptr)
        {
            const FFunctionFrame Frame(*Change);
            const TSpan<FProperty* const> Params = Change->GetArguments();
            if (Params.Num() == 2)
            {
                const void* Now = Property.GetValuePtr<void>(Data);
                Params[0]->CopyCompleteValue(Params[0]->GetValuePtr<void>(Frame.GetMemory()), Snapshot.IsTracked(Variable) ? Snapshot.Slot(Variable) : Now);
                Params[1]->CopyCompleteValue(Params[1]->GetValuePtr<void>(Frame.GetMemory()), Now);
            }
            Frame.Invoke(Data);
        }
        Snapshot.Store(Variable, Data);
    }

    bool FUIStructModel::ShouldWarn(FString Key)
    {
        if (Warned.Contains(Key))
        {
            return false;
        }
        Warned.Add(Move(Key));
        return true;
    }

    void FUIStructModel::Run(int32 Command, TSpan<const FUIData> Arguments)
    {
        const FFunction& Function = *Functions[Command];
        const FString Called(*Function.GetFunctionName());
        if (!Pool)
        {
            RecordFiredCommand(Fired, Called, Arguments);
            return;
        }
        void* Data = Find();
        if (!Data)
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
        Frame.Invoke(Data);
        MarkWritten();
    }

    FString FUIStructModel::GetText(FStringView Path) const
    {
        void* Container = nullptr;
        const FProperty* Property = UIBinding::ResolvePath(*Type, Find(), Path, Container);
        return Property ? Reflection::ToText(Property, Container) : FString();
    }

    bool FUIStructModel::SetText(FStringView Path, FStringView Text)
    {
        void* Container = nullptr;
        const FProperty* Property = UIBinding::ResolvePath(*Type, Find(), Path, Container);
        return Property && Reflection::FromText(Property, Container, Text);
    }
}
