#include "RuntimePCH.h"
#include <charconv>
#include <string>
#include "CommandLine.h"

namespace Lumina
{
    
    RUNTIME_API FCommandLine* Global::GCommandLine = nullptr;
    
    namespace Detail
    {
        static FFixedString Normalize(FStringView Raw)
        {
            FFixedString String(Raw.begin(), Raw.end());
            String.ToLower();
            return Move(String);
        }
    }
    
    FCommandLine::FCommandLine(int argc, char* argv[])
    {
        Parse(argc, argv);
    }

    namespace Detail
    {
        // A negative number is a value, so "--offset -5" reads -5 rather than an option named "5". Steam passes its own options with a plus.
        static bool IsOptionToken(FStringView Token)
        {
            if (Token.Len() < 2 || (Token[0] != '-' && Token[0] != '+'))
            {
                return false;
            }
            const char After = Token[1];
            return After != '.' && (After < '0' || After > '9');
        }
    }

    // One dash reads the same as two; expanding "-server" per character left multi-character options false.
    void FCommandLine::Parse(int argc, char* argv[])
    {
        for (int i = 1; i < argc; ++i)
        {
            FStringView Arg(argv[i], IntCastChecked<int32>(strlen(argv[i])));

            if (Detail::IsOptionToken(Arg))
            {
                const size_t Dashes = Arg.StartsWith("--") ? 2 : 1;

                // Lowercase the key but preserve the value's case (paths/identifiers).
                const FStringView Raw = Arg.Mid(IntCastChecked<int32>(Dashes));
                FFixedString Key;
                FFixedString Value;

                const int32 Equals = Raw.Find('=');
                if (Equals != Constants::kIndexNone)
                {
                    Key   = Detail::Normalize(Raw.Mid(0, Equals));
                    // Passing 0 as the count used to silently empty the value, and the rest of the string is wanted.
                    const FStringView ValueView = Raw.Mid(Equals + 1);
                    Value = FStringView(ValueView.GetData(), ValueView.Len());
                }
                else
                {
                    Key = Detail::Normalize(Raw);
                    if (i + 1 < argc)
                    {
                        FStringView NextArg(argv[i + 1]);
                        if (!Detail::IsOptionToken(NextArg))
                        {
                            Value = argv[++i];
                        }
                    }
                }

                Args[Key] = Value;
            }
        }
    }

    // Args is keyed by FName, and find is heterogeneous, so a raw string would be hashed as a string and miss.
    static FName LookupKey(const FString& Name)
    {
        return FName(Detail::Normalize(Name));
    }

    bool FCommandLine::Has(const FString& name) const
    {
        return Args.Contains(LookupKey(name));
    }

    TOptional<FFixedString> FCommandLine::Get(const FString& Name) const
    {
        auto it = Args.Find(LookupKey(Name));
        return it != nullptr ? TOptional(*it) : NullOpt;
    }

    TOptional<int> FCommandLine::GetInt(const FString& name) const
    {
        auto it = Args.Find(LookupKey(name));
        if (it == nullptr)
        {
            return NullOpt;
        }

        // A bare flag or a malformed number yields no value rather than throwing.
        int Value = 0;
        const char* End = it->GetData() + it->Len();
        const auto [Parsed, Error] = std::from_chars(it->GetData(), End, Value);
        if (it->IsEmpty() || Error != std::errc() || Parsed != End)
        {
            return NullOpt;
        }
        return Value;
    }

    TOptional<bool> FCommandLine::GetBool(const FString& name) const
    {
        auto it = Args.Find(LookupKey(name));
        if (it == nullptr)
        {
            return NullOpt;
        }
    
        const FFixedString& Val = (*it);
        return Val.IsEmpty() || Val == "1" || Val == "true" || Val == "yes";
    }
}
