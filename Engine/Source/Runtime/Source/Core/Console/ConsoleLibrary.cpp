#include "RuntimePCH.h"
#include "ConsoleLibrary.h"
#include "ConsoleVariable.h"

namespace Lumina
{
    namespace
    {
        template<ValidConsoleVarType T>
        bool CreateVariable(const FString& Name, T DefaultValue, const FString& Hint)
        {
            return FConsoleRegistry::Get().FindOrAdd(Name, CVarValueType(Move(DefaultValue)), Hint) != nullptr;
        }

        template<ValidConsoleVarType T>
        T ReadVariable(const FString& Name)
        {
            const T* Value = FConsoleRegistry::Get().TryGetAs<T>(Name);
            return Value != nullptr ? *Value : T{};
        }
    }

    bool ConsoleVariables::CreateIntVariable(const FString& Name, int32 DefaultValue, const FString& Hint)
    {
        return CreateVariable(Name, DefaultValue, Hint);
    }

    bool ConsoleVariables::CreateFloatVariable(const FString& Name, float DefaultValue, const FString& Hint)
    {
        return CreateVariable(Name, DefaultValue, Hint);
    }

    bool ConsoleVariables::CreateBoolVariable(const FString& Name, bool DefaultValue, const FString& Hint)
    {
        return CreateVariable(Name, DefaultValue, Hint);
    }

    bool ConsoleVariables::CreateStringVariable(const FString& Name, const FString& DefaultValue, const FString& Hint)
    {
        return CreateVariable(Name, DefaultValue, Hint);
    }

    bool ConsoleVariables::HasVariable(const FString& Name)
    {
        return FConsoleRegistry::Get().Find(Name) != nullptr;
    }

    int32 ConsoleVariables::GetInt(const FString& Name)
    {
        return ReadVariable<int32>(Name);
    }

    float ConsoleVariables::GetFloat(const FString& Name)
    {
        return ReadVariable<float>(Name);
    }

    bool ConsoleVariables::GetBool(const FString& Name)
    {
        return ReadVariable<bool>(Name);
    }

    FString ConsoleVariables::GetString(const FString& Name)
    {
        return ReadVariable<FString>(Name);
    }

    bool ConsoleVariables::SetInt(const FString& Name, int32 Value)
    {
        return FConsoleRegistry::Get().SetAs(Name, Value);
    }

    bool ConsoleVariables::SetFloat(const FString& Name, float Value)
    {
        return FConsoleRegistry::Get().SetAs(Name, Value);
    }

    bool ConsoleVariables::SetBool(const FString& Name, bool Value)
    {
        return FConsoleRegistry::Get().SetAs(Name, Value);
    }

    bool ConsoleVariables::SetString(const FString& Name, const FString& Value)
    {
        return FConsoleRegistry::Get().SetAs(Name, Value);
    }

    bool ConsoleVariables::ResetToDefault(const FString& Name)
    {
        FConsoleVariable* Variable = FConsoleRegistry::Get().Find(Name);
        return Variable != nullptr && FConsoleRegistry::Set(*Variable, Variable->DefaultValue);
    }

    FString ConsoleVariables::GetValueAsString(const FString& Name)
    {
        const TOptional<FString> Value = FConsoleRegistry::Get().GetValueAsString(Name);
        return Value.IsSet() ? *Value : FString();
    }

    bool ConsoleVariables::SetValueFromString(const FString& Name, const FString& Value)
    {
        return FConsoleRegistry::Get().SetValueFromString(Name, Value);
    }

    bool ConsoleVariables::ExecuteCommand(const FString& Name)
    {
        return FConsoleRegistry::Get().ExecuteCommand(Name);
    }
}
