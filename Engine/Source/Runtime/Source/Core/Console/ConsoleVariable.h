#pragma once
#include "Core/Templates/NumericLimits.h"
#include <cmath>
#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Assertions/Assert.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Core/Templates/Optional.h"
#include "Core/Variant/Variant.h"
#include "Core/Json/Json.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    class CWorld;

    using CVarValueType = TVariant<int32, float, bool, FString>;

    template<typename T, typename Variant>
    struct IsVariantMember;

    template<typename T, typename... Types>
    struct IsVariantMember<T, TVariant<Types...>> : std::disjunction<std::is_same<T, Types>...> {};

    template<typename T>
    concept ValidConsoleVarType = IsVariantMember<T, CVarValueType>::value;

    namespace ConsoleHelpers
    {
        template<typename T>
        requires(std::is_same_v<T, int32>)
        TOptional<T> ParseValue(FStringView Str)
        {
            const FString Terminated(Str);
            char* End = nullptr;
            const long long Value = std::strtoll(*Terminated, &End, 10);
            if (End != *Terminated && Value >= TNumericLimits<T>::Min() && Value <= TNumericLimits<T>::Max())
            {
                return static_cast<T>(Value);
            }
            return NullOpt;
        }

        template<typename T>
        requires(std::is_floating_point_v<T>)
        TOptional<T> ParseValue(FStringView Str)
        {
            const FString Terminated(Str);
            char* End = nullptr;
            const T Value = static_cast<T>(std::strtod(*Terminated, &End));
            if (End != *Terminated && std::isfinite(Value))
            {
                return Value;
            }
            return NullOpt;
        }

        template<typename T>
        requires(std::is_same_v<T, bool>)
        TOptional<T> ParseValue(FStringView Str)
        {
            if (Str == "1" || EqualsIgnoreCase(Str, FStringView("true")))
            {
                return true;
            }
            if (Str == "0" || EqualsIgnoreCase(Str, FStringView("false")))
            {
                return false;
            }
            return NullOpt;
        }

        template<typename T>
        requires(std::is_same_v<T, FString>)
        TOptional<T> ParseValue(FStringView Str)
        {
            return FString(Str);
        }

        RUNTIME_API FString FormatValue(const CVarValueType& Value);
    }

    // Names and hints are views, so a variable registered from code keeps its literals and one the registry owns keeps its own copies.
    struct RUNTIME_API FConsoleVariable
    {
        FStringView   Name;
        FStringView   Hint;
        CVarValueType Value;
        CVarValueType DefaultValue;
        void        (*OnChange)(const CVarValueType&) = nullptr;
    };

    // The words typed after a command's name, and the world whose console ran it, null when no world's did.
    struct RUNTIME_API FConsoleArgs
    {
        FStringView          Text;
        TVector<FStringView> Words;
        CWorld*              World = nullptr;
        // Where what the command says is gathered for whoever ran the line, null when nobody listens.
        FString*             Output = nullptr;

        // Says something to whoever ran the line, which goes to the log and into FConsoleLineResult::Output.
        void Print(FStringView Line) const;

        // Splits on spaces, keeping a double-quoted run as one word without its quotes.
        static FConsoleArgs Parse(FStringView Text, CWorld* World);

        int32 Num() const { return Words.Num(); }
        FStringView Get(int32 Index) const { return Index < Words.Num() ? Words[Index] : FStringView(); }
        int32 GetInt(int32 Index, int32 Default) const;
        float GetFloat(int32 Index, float Default) const;
    };

    using FConsoleCommandFunction = void(*)(const FConsoleArgs&);

    // A command reads its arguments and world through Execute, or runs bare through ExecuteBare when it needs neither.
    struct RUNTIME_API FConsoleCommand
    {
        FStringView Name;
        FStringView Hint;
        FConsoleCommandFunction Execute = nullptr;
        void (*ExecuteBare)() = nullptr;

        constexpr FConsoleCommand(FStringView InName, FStringView InHint, void(*InExec)())
            : Name(InName)
            , Hint(InHint)
            , ExecuteBare(InExec)
        {}

        constexpr FConsoleCommand(FStringView InName, FStringView InHint, FConsoleCommandFunction InExec)
            : Name(InName)
            , Hint(InHint)
            , Execute(InExec)
        {}

        void Run(const FConsoleArgs& Args) const;
    };

    enum class EConsoleLineResult : uint8
    {
        Empty,
        RanCommand,
        ReadVariable,
        SetVariable,
        RejectedValue,
        Unknown,
    };

    // What one typed console line did, for a console to report and a tool to turn into its own result.
    struct FConsoleLineResult
    {
        EConsoleLineResult Kind = EConsoleLineResult::Empty;
        FString            Name;
        // The variable's value once the line ran, or the text a rejected set tried to assign.
        FString            Value;
        // What a console would show for the line, everything a command printed included.
        FString            Output;
    };

    // A console line trimmed of surrounding whitespace and split at its first space.
    struct FConsoleLineParts
    {
        FStringView Line;
        FStringView Name;
        FStringView Value;
    };

    class RUNTIME_API FConsoleRegistry
    {
    public:

        // Names are found whatever case they are typed in.
        using FConsoleContainer = TInlineHashMap<FStringView, FConsoleVariable*, 100, Containers::FHashIgnoreCase, Containers::FEqualIgnoreCase>;
        using FCommandContainer = TInlineHashMap<FStringView, FConsoleCommand, 100, Containers::FHashIgnoreCase, Containers::FEqualIgnoreCase>;

        static FConsoleRegistry& Get() noexcept;

        FConsoleRegistry();
        FConsoleRegistry(const FConsoleRegistry&) = delete;
        FConsoleRegistry& operator=(const FConsoleRegistry&) = delete;

        // The variable must outlive its registration, and a name taken by another variable keeps the first one.
        void Register(FConsoleVariable& Var) noexcept;
        void Unregister(FConsoleVariable& Var) noexcept;
        void RegisterCommand(FConsoleCommand&& Cmd) noexcept;
        // A module that registered commands drops them before it unloads, since their names and functions live in it.
        void UnregisterCommand(FStringView Name) noexcept;

        // A variable the registry owns, for callers such as scripts with no storage of their own. Null when the name holds another type.
        FConsoleVariable* FindOrAdd(FStringView Name, const CVarValueType& DefaultValue, FStringView Hint);

        FConsoleVariable* Find(FStringView Name);
        FConsoleCommand* FindCommand(FStringView Name);

        // An unregistered name reads as the default.
        template<ValidConsoleVarType T>
        const T& GetAs(FStringView Name)
        {
            static const T Fallback{};
            const T* Value = TryGetAs<T>(Name);
            DEBUG_ASSERT(Value != nullptr);
            return Value != nullptr ? *Value : Fallback;
        }

        template<ValidConsoleVarType T>
        const T* TryGetAs(FStringView Name)
        {
            FConsoleVariable* ConsoleVar = Find(Name);
            return ConsoleVar != nullptr ? Containers::GetIf<T>(&ConsoleVar->Value) : nullptr;
        }

        // Runs OnChange, so a set from code behaves like one typed at the console.
        template<ValidConsoleVarType T>
        bool SetAs(FStringView Name, const T& Value)
        {
            FConsoleVariable* ConsoleVar = Find(Name);
            return ConsoleVar != nullptr && Set(*ConsoleVar, CVarValueType(Value));
        }

        // Refuses a value of another type than the variable holds.
        static bool Set(FConsoleVariable& Var, CVarValueType Value);

        const FConsoleContainer& GetAll() const;
        const FCommandContainer& GetAllCommands() const;

        bool SetValueFromString(FStringView TargetName, FStringView StrValue);
        TOptional<FString> GetValueAsString(FStringView VariableName);

        bool ExecuteCommand(FStringView Name, const FConsoleArgs& Args = {});

        static FConsoleLineParts SplitLine(FStringView Line);

        // A command name, or a variable name with an optional new value, as every console types it. Successful sets are saved to config.
        FConsoleLineResult ExecuteLine(FStringView Line, bool bEchoToLog, CWorld* World = nullptr);

        void SaveToConfig();
        void LoadFromConfig();

        // Writes the variables that differ from their defaults, keeping entries for names not registered yet.
        bool SaveToFile(FStringView Path);
        bool LoadFromFile(FStringView Path);

        static FString GetConfigFilePath();

    private:

        struct FOwnedVariable
        {
            FString          Name;
            FString          Hint;
            FConsoleVariable Variable;
        };

        FConsoleContainer ConsoleVariables;
        FCommandContainer ConsoleCommands;
        TVector<TUniquePtr<FOwnedVariable>> OwnedVariables;
        FJsonValue LoadedConfig;
    };

    template<ValidConsoleVarType T>
    class TConsoleVar
    {
    public:

        TConsoleVar(FStringView Name, T DefaultValue, FStringView Hint, void(*InOnChange)(const CVarValueType&) = nullptr) noexcept
            : Variable{ Name, Hint, CVarValueType(DefaultValue), CVarValueType(Move(DefaultValue)), InOnChange }
        {
            FConsoleRegistry::Get().Register(Variable);
        }

        ~TConsoleVar()
        {
            FConsoleRegistry::Get().Unregister(Variable);
        }

        TConsoleVar(const TConsoleVar&) = delete;
        TConsoleVar& operator=(const TConsoleVar&) = delete;

        const T& GetValue() const
        {
            return Containers::Get<T>(Variable.Value);
        }

        // Writes without running OnChange, for a variable code counts down itself.
        T* GetValuePtr()
        {
            return Containers::GetIf<T>(&Variable.Value);
        }

        explicit operator bool() const
        {
            return GetValue();
        }

    private:

        FConsoleVariable Variable;
    };

    class FAutoConsoleCommand
    {
    public:

        FAutoConsoleCommand(FStringView Name, FStringView Hint, void(*Execute)()) noexcept
        {
            FConsoleRegistry::Get().RegisterCommand(FConsoleCommand(Name, Hint, Execute));
        }

        FAutoConsoleCommand(FStringView Name, FStringView Hint, FConsoleCommandFunction Execute) noexcept
        {
            FConsoleRegistry::Get().RegisterCommand(FConsoleCommand(Name, Hint, Execute));
        }
    };
}
