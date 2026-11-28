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

    bool CConsoleLibrary::CreateIntVariable(const FString& Name, int32 DefaultValue, const FString& Hint)
    {
        return CreateVariable(Name, DefaultValue, Hint);
    }

    bool CConsoleLibrary::CreateFloatVariable(const FString& Name, float DefaultValue, const FString& Hint)
    {
        return CreateVariable(Name, DefaultValue, Hint);
    }

    bool CConsoleLibrary::CreateBoolVariable(const FString& Name, bool DefaultValue, const FString& Hint)
    {
        return CreateVariable(Name, DefaultValue, Hint);
    }

    bool CConsoleLibrary::CreateStringVariable(const FString& Name, const FString& DefaultValue, const FString& Hint)
    {
        return CreateVariable(Name, DefaultValue, Hint);
    }

    bool CConsoleLibrary::HasVariable(const FString& Name)
    {
        return FConsoleRegistry::Get().Find(Name) != nullptr;
    }

    int32 CConsoleLibrary::GetInt(const FString& Name)
    {
        return ReadVariable<int32>(Name);
    }

    float CConsoleLibrary::GetFloat(const FString& Name)
    {
        return ReadVariable<float>(Name);
    }

    bool CConsoleLibrary::GetBool(const FString& Name)
    {
        return ReadVariable<bool>(Name);
    }

    FString CConsoleLibrary::GetString(const FString& Name)
    {
        return ReadVariable<FString>(Name);
    }

    bool CConsoleLibrary::SetInt(const FString& Name, int32 Value)
    {
        return FConsoleRegistry::Get().SetAs(Name, Value);
    }

    bool CConsoleLibrary::SetFloat(const FString& Name, float Value)
    {
        return FConsoleRegistry::Get().SetAs(Name, Value);
    }

    bool CConsoleLibrary::SetBool(const FString& Name, bool Value)
    {
        return FConsoleRegistry::Get().SetAs(Name, Value);
    }

    bool CConsoleLibrary::SetString(const FString& Name, const FString& Value)
    {
        return FConsoleRegistry::Get().SetAs(Name, Value);
    }

    bool CConsoleLibrary::ResetToDefault(const FString& Name)
    {
        FConsoleVariable* Variable = FConsoleRegistry::Get().Find(Name);
        return Variable != nullptr && FConsoleRegistry::Set(*Variable, Variable->DefaultValue);
    }

    FString CConsoleLibrary::GetValueAsString(const FString& Name)
    {
        const TOptional<FString> Value = FConsoleRegistry::Get().GetValueAsString(Name);
        return Value.IsSet() ? *Value : FString();
    }

    bool CConsoleLibrary::SetValueFromString(const FString& Name, const FString& Value)
    {
        return FConsoleRegistry::Get().SetValueFromString(Name, Value);
    }

    bool CConsoleLibrary::ExecuteCommand(const FString& Name)
    {
        return FConsoleRegistry::Get().ExecuteCommand(Name);
    }
}
