#include "RuntimePCH.h"
#include "ConsoleVariable.h"
#include "Core/Assertions/Assert.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Containers/StringFormat.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include <cstdlib>
#include <cctype>
#include "Log/Log.h"
#include "Containers/Algorithm.h"


namespace Lumina
{
    namespace
    {
        bool ContainsIgnoringCase(FStringView Text, FStringView Word)
        {
            if (Word.IsEmpty())
            {
                return true;
            }
            for (int32 Start = 0; Start + Word.Len() <= Text.Len(); ++Start)
            {
                int32 Matched = 0;
                while (Matched < Word.Len() && std::tolower((unsigned char)Text[Start + Matched]) == std::tolower((unsigned char)Word[Matched]))
                {
                    ++Matched;
                }
                if (Matched == Word.Len())
                {
                    return true;
                }
            }
            return false;
        }

        void HelpCommand(const FConsoleArgs& Args)
        {
            const FStringView Filter = Args.Get(0);
            TVector<FString> Lines;
            for (const auto& [Name, Command] : FConsoleRegistry::Get().GetAllCommands())
            {
                if (ContainsIgnoringCase(Name, Filter))
                {
                    Lines.Add(Lumina::Format("  {}  {}", Name, Command.Hint));
                }
            }
            for (const auto& [Name, Variable] : FConsoleRegistry::Get().GetAll())
            {
                if (ContainsIgnoringCase(Name, Filter))
                {
                    Lines.Add(Lumina::Format("  {} = {}  {}", Name, ConsoleHelpers::FormatValue(Variable->Value), Variable->Hint));
                }
            }
            Algo::Sort(Lines);
            LOG_INFO("{} match(es){}", Lines.Num(), Filter.IsEmpty() ? FString() : Lumina::Format(" for '{}'", Filter));
            for (const FString& Line : Lines)
            {
                LOG_INFO("{}", Line);
            }
        }

        // Applied in place, since a saved value has the type it was written with and a mismatch keeps the default.
        bool ApplySavedValue(FConsoleVariable& ConsoleVar, const FJsonValue& Saved)
        {
            return Visit([&]<typename T0>(T0& Value) -> bool
            {
                return Saved.TryGet(Value);
            }, ConsoleVar.Value);
        }
    }

    FString ConsoleHelpers::FormatValue(const CVarValueType& Value)
    {
        return Visit([]<typename T0>(const T0& Held) -> FString
        {
            using T = std::decay_t<T0>;
            if constexpr (std::is_same_v<T, bool>)
            {
                return Held ? "true" : "false";
            }
            else if constexpr (std::is_same_v<T, FString>)
            {
                return Held;
            }
            else
            {
                return FString(Format("{}", Held));
            }
        }, Value);
    }

    FConsoleRegistry::FConsoleRegistry()
    {
        RegisterCommand(FConsoleCommand("help", "Lists commands and variables, or only those whose name contains the word given.", &HelpCommand));
    }

    FConsoleRegistry& FConsoleRegistry::Get() noexcept
    {
        static FConsoleRegistry Instance;
        return Instance;
    }

    void FConsoleRegistry::Register(FConsoleVariable& Var) noexcept
    {
        if (!ConsoleVariables.TryAdd(Var.Name, &Var) || !LoadedConfig.IsObject())
        {
            return;
        }

        // OnChange is skipped since nothing has read the variable yet and its module may still be running static initializers.
        if (const FJsonValue* Member = LoadedConfig.Find(Var.Name))
        {
            ApplySavedValue(Var, *Member);
        }
    }

    void FConsoleRegistry::Unregister(FConsoleVariable& Var) noexcept
    {
        FConsoleVariable** Registered = ConsoleVariables.Find(Var.Name);
        if (Registered != nullptr && *Registered == &Var)
        {
            ConsoleVariables.Remove(Var.Name);
        }
    }

    FConsoleArgs FConsoleArgs::Parse(FStringView Text, CWorld* World)
    {
        FConsoleArgs Args;
        Args.Text = Text.TrimStartAndEnd();
        Args.World = World;
        int32 Index = 0;
        const int32 Length = Args.Text.Len();
        while (Index < Length)
        {
            while (Index < Length && Args.Text[Index] == ' ')
            {
                ++Index;
            }
            if (Index >= Length)
            {
                break;
            }
            const bool bQuoted = Args.Text[Index] == '"';
            const int32 Start = bQuoted ? Index + 1 : Index;
            int32 End = Start;
            while (End < Length && Args.Text[End] != (bQuoted ? '"' : ' '))
            {
                ++End;
            }
            Args.Words.Add(Args.Text.Mid(Start, End - Start));
            Index = bQuoted ? End + 1 : End;
        }
        return Args;
    }

    int32 FConsoleArgs::GetInt(int32 Index, int32 Default) const
    {
        const FString Word(Get(Index));
        char* End = nullptr;
        const long Value = std::strtol(*Word, &End, 10);
        return Word.IsEmpty() || End == *Word ? Default : static_cast<int32>(Value);
    }

    float FConsoleArgs::GetFloat(int32 Index, float Default) const
    {
        const FString Word(Get(Index));
        char* End = nullptr;
        const float Value = std::strtof(*Word, &End);
        return Word.IsEmpty() || End == *Word ? Default : Value;
    }

    void FConsoleCommand::Run(const FConsoleArgs& Args) const
    {
        if (Execute != nullptr)
        {
            Execute(Args);
        }
        else if (ExecuteBare != nullptr)
        {
            ExecuteBare();
        }
    }

    void FConsoleRegistry::RegisterCommand(FConsoleCommand&& Cmd) noexcept
    {
        FStringView CmdName = Cmd.Name;
        ConsoleCommands.TryAdd(CmdName, Move(Cmd));
    }

    void FConsoleRegistry::UnregisterCommand(FStringView Name) noexcept
    {
        ConsoleCommands.Remove(Name);
    }

    FConsoleVariable* FConsoleRegistry::FindOrAdd(FStringView Name, const CVarValueType& DefaultValue, FStringView Hint)
    {
        if (FConsoleVariable* Existing = Find(Name))
        {
            return Existing->Value.GetIndex() == DefaultValue.GetIndex() ? Existing : nullptr;
        }

        OwnedVariables.Emplace(MakeUnique<FOwnedVariable>());
        const TUniquePtr<FOwnedVariable>& Owned = OwnedVariables.Last();
        Owned->Name = Name;
        Owned->Hint = Hint;
        Owned->Variable = FConsoleVariable{ Owned->Name.View(), Owned->Hint.View(), DefaultValue, DefaultValue, nullptr };
        Register(Owned->Variable);
        return &Owned->Variable;
    }

    FConsoleVariable* FConsoleRegistry::Find(FStringView Name)
    {
        FConsoleVariable** Registered = ConsoleVariables.Find(Name);
        return Registered != nullptr ? *Registered : nullptr;
    }

    FConsoleCommand* FConsoleRegistry::FindCommand(FStringView Name)
    {
        return ConsoleCommands.Find(Name);
    }

    bool FConsoleRegistry::Set(FConsoleVariable& Var, CVarValueType Value)
    {
        if (Value.GetIndex() != Var.Value.GetIndex())
        {
            return false;
        }

        Var.Value = Move(Value);
        if (Var.OnChange != nullptr)
        {
            Var.OnChange(Var.Value);
        }
        return true;
    }

    const FConsoleRegistry::FConsoleContainer& FConsoleRegistry::GetAll() const
    {
        return ConsoleVariables;
    }

    const FConsoleRegistry::FCommandContainer& FConsoleRegistry::GetAllCommands() const
    {
        return ConsoleCommands;
    }

    bool FConsoleRegistry::ExecuteCommand(FStringView Name, const FConsoleArgs& Args)
    {
        FConsoleCommand* Cmd = FindCommand(Name);
        if (Cmd == nullptr || (Cmd->Execute == nullptr && Cmd->ExecuteBare == nullptr))
        {
            return false;
        }

        // Copied first, since a command may register or drop others and move the one it was found in.
        const FConsoleCommand Running = *Cmd;
        Running.Run(Args);
        return true;
    }

    FConsoleLineParts FConsoleRegistry::SplitLine(FStringView Line)
    {
        FConsoleLineParts Parts;
        Parts.Line = Line.TrimStartAndEnd();
        const int32 Space = Parts.Line.FindFirstOf(' ');
        Parts.Name = Space == Constants::kIndexNone ? Parts.Line : Parts.Line.Mid(0, Space);
        Parts.Value = Space == Constants::kIndexNone ? FStringView() : Parts.Line.Mid(Space + 1);
        return Parts;
    }

    FConsoleLineResult FConsoleRegistry::ExecuteLine(FStringView InLine, bool bEchoToLog, CWorld* World)
    {
        const auto [Line, Name, Value] = SplitLine(InLine);

        FConsoleLineResult Result;
        if (Line.IsEmpty())
        {
            return Result;
        }
        if (bEchoToLog)
        {
            LOG_INFO("> {}", Line);
        }

        Result.Name = FString(Name);

        if (FindCommand(Name) != nullptr)
        {
            ExecuteCommand(Name, FConsoleArgs::Parse(Value, World));
            Result.Kind = EConsoleLineResult::RanCommand;
            return Result;
        }

        FConsoleVariable* ConsoleVar = Find(Name);
        if (ConsoleVar == nullptr)
        {
            if (bEchoToLog)
            {
                LOG_WARN("Unknown console command or variable: '{}'", Name);
            }
            Result.Kind = EConsoleLineResult::Unknown;
            return Result;
        }

        if (!Value.IsEmpty() && !SetValueFromString(Name, Value))
        {
            if (bEchoToLog)
            {
                LOG_WARN("Failed to set '{}' to '{}'", Name, Value);
            }
            Result.Kind = EConsoleLineResult::RejectedValue;
            Result.Value = FString(Value);
            return Result;
        }

        Result.Value = ConsoleHelpers::FormatValue(ConsoleVar->Value);
        Result.Kind = Value.IsEmpty() ? EConsoleLineResult::ReadVariable : EConsoleLineResult::SetVariable;
        if (Result.Kind == EConsoleLineResult::SetVariable)
        {
            SaveToConfig();
        }
        if (bEchoToLog)
        {
            LOG_INFO("{} = {}", Name, Result.Value);
        }
        return Result;
    }

    bool FConsoleRegistry::SetValueFromString(FStringView TargetName, FStringView StrValue)
    {
        FConsoleVariable* ConsoleVar = Find(TargetName);
        if (ConsoleVar == nullptr)
        {
            return false;
        }

        return Visit([&]<typename T0>(const T0&) -> bool
        {
            using T = std::decay_t<T0>;
            TOptional<T> Parsed = ConsoleHelpers::ParseValue<T>(StrValue);
            return Parsed.IsSet() && Set(*ConsoleVar, CVarValueType(Move(*Parsed)));
        }, ConsoleVar->Value);
    }

    TOptional<FString> FConsoleRegistry::GetValueAsString(FStringView VariableName)
    {
        const FConsoleVariable* ConsoleVar = Find(VariableName);
        if (ConsoleVar == nullptr)
        {
            return NullOpt;
        }
        return ConsoleHelpers::FormatValue(ConsoleVar->Value);
    }

    void FConsoleRegistry::SaveToConfig()
    {
        SaveToFile(GetConfigFilePath());
    }

    void FConsoleRegistry::LoadFromConfig()
    {
        LoadFromFile(GetConfigFilePath());
    }

    FString FConsoleRegistry::GetConfigFilePath()
    {
        return Paths::GetUserDataDirectory() + "/Lumina/ConsoleVariables.json";
    }

    bool FConsoleRegistry::SaveToFile(FStringView Path)
    {
        FJsonValue Saved;
        FString Text;
        if (!Filesystem::Exists(Path) || !Filesystem::ReadFile(Text, Path) || !FJsonValue::Parse(Text.View(), Saved) || !Saved.IsObject())
        {
            Saved = FJsonValue::MakeObject();
        }

        for (const auto& [Name, Var] : ConsoleVariables)
        {
            if (Var->Value == Var->DefaultValue)
            {
                Saved.Remove(Name);
                continue;
            }

            Visit([&]<typename T0>(const T0& Value)
            {
                Saved.Set(Name, FJsonValue(Value));
            }, Var->Value);
        }

        Text = Saved.ToString(4);
        if (!Filesystem::MakeParentDirectoryTree(Path)
            || !Filesystem::WriteFile(Path, TSpan<const uint8>(reinterpret_cast<const uint8*>(Text.GetData()), Text.Len())))
        {
            LOG_ERROR("Console variables could not be written to {}.", Path);
            return false;
        }
        return true;
    }

    bool FConsoleRegistry::LoadFromFile(FStringView Path)
    {
        FString Text;
        if (!Filesystem::Exists(Path) || !Filesystem::ReadFile(Text, Path))
        {
            return false;
        }

        FJsonValue Saved;
        FJsonParseError Error;
        if (!FJsonValue::Parse(Text.View(), Saved, &Error) || !Saved.IsObject())
        {
            LOG_WARN("Console variables at {} could not be read ({}); keeping the defaults.", Path, Error.Message);
            return false;
        }

        for (const FJsonMember& Member : Saved.Members())
        {
            FConsoleVariable* ConsoleVar = Find(Member.Key.View());
            if (ConsoleVar != nullptr && ApplySavedValue(*ConsoleVar, Member.Value) && ConsoleVar->OnChange != nullptr)
            {
                ConsoleVar->OnChange(ConsoleVar->Value);
            }
        }

        // Plugin modules and scripts register their variables after this, so their saved values wait here for Register.
        LoadedConfig = Move(Saved);
        return true;
    }
}
