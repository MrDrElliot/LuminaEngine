#include "Reflector/Utils/StringOps.h"
#include <fstream>
#include "StringHash.h"
#include "Reflector/Clang/Utils.h"
#include "Reflector/Diagnostics/HeaderIncludeGraph.h"
#include "Reflector/Diagnostics/LRTDiagnostics.h"
#include "Reflector/ProjectSolution.h"
#include "Reflector/ReflectorInput.h"
#include "Reflector/Clang/ClangParser.h"
#include "Reflector/CodeGeneration/GeneratorRunner.h"
#include "Reflector/ReflectionCore/ReflectedProject.h"
#include "Reflector/ReflectionCore/ReflectionModelBuilder.h"
#include "Reflector/Types/Functions/ReflectedFunction.h"
#include "Reflector/Utils/Timing.h"
#include <algorithm>
#include <unordered_set>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string_view>
#include <thread>

#if defined(_WIN32)
    #include <io.h>
    #define LUMINA_STDIN_IS_TERMINAL() (_isatty(_fileno(stdin)) != 0)
#else
    #include <unistd.h>
    #define LUMINA_STDIN_IS_TERMINAL() (isatty(fileno(stdin)) != 0)
#endif


using namespace Lumina::Reflection;
using Lumina::EPropertyTypeFlags;
using Lumina::EReflectedLink;
using Lumina::FFieldInfo;
using Lumina::FReflectedProperty;

namespace
{
    // Every property the expression names, which is every identifier except the value after a comparison.
    std::vector<std::string> EditConditionNames(std::string_view Expression)
    {
        std::vector<std::string> Names;
        bool bAfterComparison = false;
        size_t Pos = 0;
        while (Pos < Expression.size())
        {
            const char Char = Expression[Pos];
            if (std::isalpha((unsigned char)Char) || Char == '_')
            {
                const size_t Start = Pos;
                while (Pos < Expression.size() && (std::isalnum((unsigned char)Expression[Pos]) || Expression[Pos] == '_'))
                {
                    ++Pos;
                }
                if (!bAfterComparison)
                {
                    Names.emplace_back(Expression.substr(Start, Pos - Start));
                }
                bAfterComparison = false;
                continue;
            }
            if (Char == '=' || Char == '<' || Char == '>' || (Char == '!' && Pos + 1 < Expression.size() && Expression[Pos + 1] == '='))
            {
                bAfterComparison = true;
            }
            else if (Char == '&' || Char == '|' || Char == '(' || Char == ')')
            {
                bAfterComparison = false;
            }
            ++Pos;
        }
        return Names;
    }

    // The reflected parent of Current, or null at the root or past an unreflected one.
    const FReflectedStruct* ReflectedParent(const FReflectionDatabase& Db, const FReflectedStruct& Current)
    {
        const std::string& Parent = Current.Parent;
        if (Parent.empty())
        {
            return nullptr;
        }
        const bool bQualified = Parent.find("::") != std::string::npos;
        const std::string Qualified = (bQualified || Current.Namespace.empty()) ? Parent : (Current.Namespace + "::" + Parent);
        const FReflectedType* Found = Db.GetReflectedType<FReflectedType>(Lumina::FStringHash(Qualified));
        if (Found == nullptr || Found->Type == FReflectedType::EType::Enum || Found == &Current)
        {
            return nullptr;
        }
        return static_cast<const FReflectedStruct*>(Found);
    }

    const Lumina::FReflectedFunction* FindReflectedFunction(const FReflectionDatabase& Db, const FReflectedStruct& Struct, const std::string& Name)
    {
        for (const FReflectedStruct* Current = &Struct; Current != nullptr; Current = ReflectedParent(Db, *Current))
        {
            for (const auto& Function : Current->Functions)
            {
                if (Function->Name == Name)
                {
                    return Function.get();
                }
            }
        }
        return nullptr;
    }

    // Whether Struct is or derives from Base, or nullopt once its chain leaves what this run parsed.
    std::optional<bool> DerivesFrom(const FReflectionDatabase& Db, const FReflectedStruct& Struct, std::string_view Base)
    {
        for (const FReflectedStruct* Current = &Struct; ; )
        {
            if (Current->DisplayName == Base)
            {
                return true;
            }
            const FReflectedStruct* Parent = ReflectedParent(Db, *Current);
            if (Parent == nullptr)
            {
                const std::string& Name = Current->Parent;
                const bool bObjectRoot = Name.empty() || Name == "CObject" || Name.ends_with("::CObject");
                return bObjectRoot ? std::optional<bool>(false) : std::nullopt;
            }
            Current = Parent;
        }
    }

    // A type spelling reduced to its last name, so "const Lumina::FVector3 &" and "FVector3" compare equal.
    std::string BareTypeName(std::string_view Spelling)
    {
        std::string Result;
        for (const char Char : Spelling)
        {
            if (Char != '&' && Char != '*' && Char != ' ')
            {
                Result += Char;
            }
        }
        if (Result.starts_with("const"))
        {
            Result.erase(0, 5);
        }
        const size_t Scope = Result.rfind("::");
        return Scope == std::string::npos ? Result : Result.substr(Scope + 2);
    }

    // The kind a property stores, or None where a handler's parameter cannot be compared against it, such as a container.
    EPropertyTypeFlags PropertyKind(const FReflectedProperty& Property)
    {
        constexpr std::pair<std::string_view, EPropertyTypeFlags> Kinds[] =
        {
            { "Int8", EPropertyTypeFlags::Int8 }, { "Int16", EPropertyTypeFlags::Int16 }, { "Int32", EPropertyTypeFlags::Int32 },
            { "Int64", EPropertyTypeFlags::Int64 }, { "UInt8", EPropertyTypeFlags::UInt8 }, { "UInt16", EPropertyTypeFlags::UInt16 },
            { "UInt32", EPropertyTypeFlags::UInt32 }, { "UInt64", EPropertyTypeFlags::UInt64 }, { "Float", EPropertyTypeFlags::Float },
            { "Double", EPropertyTypeFlags::Double }, { "Bool", EPropertyTypeFlags::Bool }, { "Entity", EPropertyTypeFlags::Entity },
            { "FString", EPropertyTypeFlags::String }, { "FName", EPropertyTypeFlags::Name }, { "Struct", EPropertyTypeFlags::Struct },
            { "Enum", EPropertyTypeFlags::Enum }, { "Object", EPropertyTypeFlags::Object },
        };
        const char* Name = Property.GetTypeName();
        for (const auto& [Spelling, Kind] : Kinds)
        {
            if (Name != nullptr && Spelling == Name)
            {
                return Kind;
            }
        }
        return EPropertyTypeFlags::None;
    }

    bool TakesValueOf(const FFieldInfo& Argument, const FReflectedProperty& Property)
    {
        const EPropertyTypeFlags Kind = PropertyKind(Property);
        if (Kind == EPropertyTypeFlags::None)
        {
            return true;
        }
        if (Argument.Flags != Kind)
        {
            return false;
        }
        const bool bNamed = Kind == EPropertyTypeFlags::Struct || Kind == EPropertyTypeFlags::Enum;
        return !bNamed || BareTypeName(Argument.TypeName) == BareTypeName(Property.TypeName);
    }

    bool ChecksValueOf(const Lumina::FReflectedFunction* Function, const FReflectedProperty& Property, EPropertyTypeFlags Returned)
    {
        return Function != nullptr && Function->bReflectNatively && Function->Arguments.size() == 1 && TakesValueOf(Function->Arguments[0], Property)
            && Function->Return.has_value() && Function->Return->Flags == Returned;
    }

    // Two containers always pass, since what they hold is only compared when the editor binds them.
    bool HoldsSameType(const FReflectedProperty& A, const FReflectedProperty& B)
    {
        if (A.GetTypeName() == nullptr || B.GetTypeName() == nullptr)
        {
            return A.GetTypeName() == B.GetTypeName();
        }
        return std::string_view(A.GetTypeName()) == B.GetTypeName()
            && (A.GetLink() == EReflectedLink::None || BareTypeName(A.TypeName) == BareTypeName(B.TypeName));
    }

    void CheckReplicatedOption(const FReflectedStruct& Struct, const FDiagLocation& Loc)
    {
        const std::string* Replicated = FindMetadata(Struct.Metadata, "Replicated");
        if (Replicated != nullptr && !Replicated->empty() && *Replicated != "Once")
        {
            FDiagnostics::Get().Errorf(Loc, EDiagId::SyncOptionInvalid, "'%s' has Replicated = %s, which must be Replicated alone or Replicated = Once.",
                Struct.DisplayName.c_str(), Replicated->c_str());
        }
    }

    // The same rules C# [Property(Sync)] holds a script's fields to, so a mistake fails the build in either language.
    void CheckSyncOptions(const FReflectionDatabase& Db, const FReflectedStruct& Struct, const FReflectedProperty& Property, const FDiagLocation& Loc)
    {
        auto Fail = [&](const std::string& Problem)
        {
            FDiagnostics::Get().Errorf(Loc, EDiagId::SyncOptionInvalid, "Property '%s' on '%s' %s",
                Property.Name.c_str(), Struct.DisplayName.c_str(), Problem.c_str());
        };

        const std::string* Sync     = FindMetadata(Property.Metadata, "Sync");
        const std::string* Change   = FindMetadata(Property.Metadata, "Change");
        const std::string* Validate = FindMetadata(Property.Metadata, "Validate");
        const bool bQuantize = FindMetadata(Property.Metadata, "Quantize") != nullptr;
        const bool bRate     = FindMetadata(Property.Metadata, "Rate") != nullptr;
        const bool bFromOwner = Sync != nullptr && *Sync == "FromOwner";
        const bool bOnStruct  = Struct.Type == FReflectedType::EType::Structure;

        // A struct's values are rounded as they are written, whether the field names Sync or follows with its whole component.
        if (bOnStruct && bQuantize && PropertyKind(Property) != EPropertyTypeFlags::Float && PropertyKind(Property) != EPropertyTypeFlags::Double)
        {
            Fail("sets Quantize on a struct field that is not a float or a double, and only those are rounded.");
        }

        if (Sync == nullptr)
        {
            if ((bQuantize && !bOnStruct) || bRate || Validate != nullptr)
            {
                Fail("sets Quantize, Rate or Validate without Sync, and only a Sync field runs them.");
            }
            if (Change != nullptr && !Property.HasSpecifier("Bind"))
            {
                Fail("names a Change function without Sync or Bind, so nothing would ever call it.");
            }
            return;
        }

        const bool bOnce     = *Sync == "Once";
        const bool bAudience = *Sync == "OwnerOnly" || *Sync == "SkipOwner";
        if (!bFromOwner && !bAudience && !bOnce && !Sync->empty())
        {
            Fail("has Sync = " + *Sync + ", which must be Sync alone, or Sync = FromOwner, OwnerOnly, SkipOwner or Once.");
            return;
        }

        if (bOnStruct)
        {
            if (bFromOwner || Change != nullptr || Validate != nullptr || bRate)
            {
                Fail("sets a Sync option on a struct field, which only an CEntityScript's Sync field runs. A component field replicates its value from the host as it is.");
            }
            return;
        }

        if (DerivesFrom(Db, Struct, "CEntityScript") == false)
        {
            Fail("is Sync on a class that is not an CEntityScript, and only an entity script or a component has an entity to replicate through.");
            return;
        }

        if (bOnce)
        {
            Fail("has Sync = Once, which a script's field does without Sync, since every field arrives with the script.");
            return;
        }

        const EPropertyTypeFlags Kind = PropertyKind(Property);
        if (bQuantize && (Kind < EPropertyTypeFlags::Int8 || Kind > EPropertyTypeFlags::Double))
        {
            Fail("sets Quantize, which only a number can snap to.");
        }

        if (Validate != nullptr)
        {
            if (!bFromOwner)
            {
                Fail("names Validate without Sync = FromOwner, and only an owner's write is validated.");
            }
            else if (!ChecksValueOf(FindReflectedFunction(Db, Struct, *Validate), Property, EPropertyTypeFlags::Bool))
            {
                Fail("names Validate function '" + *Validate + "', which must be a FUNCTION taking one value of the field's type and returning bool.");
            }
        }

        if (Change != nullptr)
        {
            const Lumina::FReflectedFunction* Function = FindReflectedFunction(Db, Struct, *Change);
            const bool bTakesOldAndNew = Function != nullptr && Function->Arguments.size() == 2
                && TakesValueOf(Function->Arguments[0], Property) && TakesValueOf(Function->Arguments[1], Property);
            if (Function == nullptr || !Function->bReflectNatively || (!Function->Arguments.empty() && !bTakesOldAndNew))
            {
                Fail("names Change function '" + *Change + "', which must be a FUNCTION taking nothing or (Old, New) of the field's type.");
            }
        }
    }

    const FReflectedProperty* FindReflectedProperty(const FReflectionDatabase& Db, const FReflectedStruct& Struct, const std::string& Name)
    {
        for (const FReflectedStruct* Current = &Struct; Current != nullptr; Current = ReflectedParent(Db, *Current))
        {
            for (const auto& Property : Current->Props)
            {
                if (!Property->bInner && Property->Name == Name)
                {
                    return Property.get();
                }
            }
        }
        return nullptr;
    }

    const FReflectedStruct* FindStructNamed(const FReflectionDatabase& Db, const std::string& Name)
    {
        for (const auto& [_, Types] : Db.ReflectedTypes)
        {
            for (const auto& Type : Types)
            {
                if (Type->DisplayName == Name)
                {
                    return dynamic_cast<const FReflectedStruct*>(Type.get());
                }
            }
        }
        return nullptr;
    }

    // The same rules C# holds EditValidate and Customization to, so a mistake fails the build in either language.
    void CheckEditorHooks(const FReflectionDatabase& Db, const FReflectedStruct& Struct, const FReflectedProperty& Property, const FDiagLocation& Loc)
    {
        const std::string* Validate = FindMetadata(Property.Metadata, "EditValidate");
        if (Validate != nullptr && !ChecksValueOf(FindReflectedFunction(Db, Struct, *Validate), Property, EPropertyTypeFlags::String))
        {
            FDiagnostics::Get().Errorf(Loc, EDiagId::ValidateFunctionInvalid,
                "Property '%s' on '%s' has EditValidate \"%s\", which must name a FUNCTION on '%s' taking one value of the "
                "property's type and returning an FString.",
                Property.Name.c_str(), Struct.DisplayName.c_str(), Validate->c_str(), Struct.DisplayName.c_str());
        }

        // A name this run did not parse may be a C# class, which only the editor can resolve.
        const std::string* Customization = FindMetadata(Property.Metadata, "Customization");
        const FReflectedStruct* Class = Customization != nullptr ? FindStructNamed(Db, *Customization) : nullptr;
        const std::optional<bool> bDraws = Class != nullptr ? DerivesFrom(Db, *Class, "CPropertyCustomization") : std::nullopt;
        if (!bDraws.has_value())
        {
            return;
        }

        const FReflectedProperty* Value = FindReflectedProperty(Db, *Class, "Value");
        if (!*bDraws || Value == nullptr || !HoldsSameType(*Value, Property))
        {
            FDiagnostics::Get().Errorf(Loc, EDiagId::CustomizationInvalid,
                "Property '%s' on '%s' names customization '%s', which must derive from CPropertyCustomization and declare a "
                "PROPERTY named Value of the same type.",
                Property.Name.c_str(), Struct.DisplayName.c_str(), Customization->c_str());
        }
    }
}

int main(int argc, char* argv[])
{    
    Lumina::FStringHash::Initialize();

    for (int i = 1; i < argc; ++i)
    {
        GReportTimings |= std::string(argv[i]) == "-timings";
    }

    FScopedPhaseTimer TotalTimer("Total");
    
    std::puts("===============================================");
    std::puts("======== Lumina Reflection Tool (LRT) =========");
    std::puts("===============================================");
    
    // The build tool streams the module description over stdin; a file holding the same text can be named instead, to rerun one by hand.
    std::string InputPath;
    for (int i = 1; i < argc; ++i)
    {
        if (argv[i][0] != '-')
        {
            InputPath = argv[i];
            break;
        }
    }

    FReflectorInput Input;
    std::string InputError;
    uint32_t InputLine = 0;
    bool bInputRead;
    if (!InputPath.empty())
    {
        std::ifstream File(InputPath.c_str(), std::ios::binary);
        if (!File.is_open())
        {
            FDiagLocation Loc;
            Loc.File = InputPath;
            FDiagnostics::Get().Errorf(Loc, EDiagId::DriverInputUnreadable,
                "Failed to open Reflector input file '%s'.", InputPath.c_str());
            FDiagnostics::Get().PrintSummary();
            return 1;
        }
        bInputRead = ReadReflectorInput(File, Input, InputError, InputLine);
    }
    else
    {
        if (LUMINA_STDIN_IS_TERMINAL())
        {
            FDiagnostics::Get().Errorf({}, EDiagId::DriverMissingInput,
                "No input: the build tool pipes the module description to stdin, or name a file holding one.");
            FDiagnostics::Get().PrintSummary();
            return 1;
        }
        bInputRead = ReadReflectorInput(std::cin, Input, InputError, InputLine);
    }

    if (!bInputRead)
    {
        FDiagLocation Loc;
        Loc.File = InputPath.empty() ? std::string("<stdin>") : InputPath;
        Loc.Line = InputLine;
        FDiagnostics::Get().Errorf(Loc, EDiagId::DriverInputUnreadable, "Malformed Reflector input: %s.", InputError.c_str());
        FDiagnostics::Get().PrintSummary();
        return 1;
    }

    FReflectedWorkspace Workspace(Input.WorkspacePath.c_str());

    FScopedPhaseTimer WorkspaceTimer("Workspace registration");

    for (FReflectorModuleInput& Module : Input.Modules)
    {
        auto ReflectedProject = std::make_unique<FReflectedProject>(&Workspace);
        ReflectedProject->Name = std::move(Module.Name);
        // Normalized so prefix-matching against Header->HeaderPath works without per-call fixups.
        ReflectedProject->Path = Lumina::ClangUtils::NormalizeHeaderPath(std::move(Module.Path));

        // A reference-only project is parsed so its types are known, but never generated for.
        ReflectedProject->bReferenceOnly = Module.bReferenceOnly;
        ReflectedProject->bRouteTypeBindings = Module.bRouteTypeBindings;

        // Empty means the module has none, and generated sources then include no PCH.
        ReflectedProject->PrecompiledHeader = std::move(Module.PrecompiledHeader);

        if (!Module.GeneratedDir.empty())
        {
            ReflectedProject->GeneratedDir = Lumina::ClangUtils::NormalizeHeaderPath(std::move(Module.GeneratedDir));
        }

        // A plugin or game module routes its C# bindings into its own Scripts/Generated dir.
        if (!Module.CSharpBindingsDir.empty())
        {
            ReflectedProject->CSharpBindingsDir = Lumina::ClangUtils::NormalizeHeaderPath(std::move(Module.CSharpBindingsDir));
        }

        for (std::string& IncludeDir : Module.IncludeDirs)
        {
            ReflectedProject->IncludeDirs.push_back(Lumina::ClangUtils::NormalizeHeaderPath(std::move(IncludeDir)));
        }

        for (std::string& Definition : Module.Definitions)
        {
            ReflectedProject->Definitions.push_back(std::move(Definition));
        }

        for (std::string& ForceInclude : Module.ForceIncludes)
        {
            ReflectedProject->ForceIncludes.push_back(Lumina::ClangUtils::NormalizeHeaderPath(std::move(ForceInclude)));
        }

        for (std::string& Header : Module.Headers)
        {
            std::string ProjectFile = Lumina::ClangUtils::NormalizeHeaderPath(std::move(Header));

            auto ReflectedHeader = std::make_unique<FReflectedHeader>(ReflectedProject.get(), ProjectFile);

            Lumina::FStringHash HeaderHash(ProjectFile);
            ReflectedProject->Headers.emplace(HeaderHash, std::move(ReflectedHeader));
        }

        Workspace.AddReflectedProject(std::move(ReflectedProject));
    }

    WorkspaceTimer.Stop();

    // Runs alongside the parse, reading only header paths while the walk writes their include lists.
    FHeaderIncludeGraph Graph;
    std::vector<FHeaderCycle> Cycles;
    double GraphMilliseconds = 0.0;

    // Bailing ahead of the parse bought nothing, since clang rejects a cycle in about ten milliseconds.
    std::thread GraphThread([&Graph, &Cycles, &GraphMilliseconds, &Workspace]
    {
        const auto Start = std::chrono::steady_clock::now();
        Graph.BuildFromWorkspace(&Workspace);
        Cycles = Graph.DetectCycles();
        GraphMilliseconds = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - Start).count();
    });

    // Built before the parse, since the specifiers its generators claim are what every macro is validated against.
    FGeneratorRunner Generators;
    for (const FReflectorGeneratorInput& Generator : Input.Generators)
    {
        Generators.Load(Generator);
    }

    FClangParser Parser;
    Parser.ParsingContext.Specifiers = &Generators.GetSpecifiers();

    std::chrono::seconds GeneratorTimeout(120);
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view Argument(argv[i]);
        Parser.bStrictParse |= Argument == "-strict-parse";
        Parser.bVerboseDiagnostics |= Argument == "-verbose-diagnostics";
        if (Argument.starts_with("-generator-timeout="))
        {
            GeneratorTimeout = std::chrono::seconds(std::atoi(argv[i] + Argument.find('=') + 1));
        }
    }

    bool bParseResult;
    {
        FScopedPhaseTimer ParseTimer("Parse (total)");
        bParseResult = Parser.Parse(&Workspace);
    }

    GraphThread.join();
    if (GReportTimings)
    {
        std::printf("[timing] %-30s %8.1f ms (overlapped)\n", "Include graph + cycles", GraphMilliseconds);
    }

    for (const FHeaderCycle& Cycle : Cycles)
    {
        // Build a "A.h -> B.h -> A.h" arrow chain for the message body.
        std::string Arrow;
        for (size_t i = 0; i < Cycle.size(); ++i)
        {
            if (i > 0)
            {
                Arrow += " -> ";
            }
            Arrow += Cycle[i];
        }

        // Anchor at the cycle's first include edge so the build-log error opens the offending line.
        FDiagLocation Loc;
        Loc.File = Cycle.front();
        if (Cycle.size() >= 2)
        {
            Loc.Line = Graph.GetIncludeLine(Cycle[0], Cycle[1]);
        }

        FDiagnostics::Get().Errorf(Loc, EDiagId::CircularHeaderInclude,
            "Circular header include: %s", Arrow.c_str());
    }

    // A cycle makes every later diagnostic noise, so it ends the run before anything is generated.
    if (!Cycles.empty() || !bParseResult)
    {
        FDiagnostics::Get().PrintSummary();
        return 1;
    }

    FScopedPhaseTimer ValidationTimer("Validation");

    // Any header with a reflection macro must end its include block with the matching generated.h.
    for (const auto& Project : Workspace.ReflectedProjects)
    {
        // Someone else's module, already validated by the workspace that owns it.
        if (Project->bReferenceOnly)
        {
            continue;
        }

        for (auto& [_, Header] : Project->Headers)
        {
            if (!Header->bHasReflectionMacros)
            {
                continue;
            }

            // find() not operator[], since the latter inserts empty entries the codegen would emit empty files for.
            auto TypeIt = Parser.ParsingContext.ReflectionDatabase.ReflectedTypes.find(Header.get());
            if (TypeIt != Parser.ParsingContext.ReflectionDatabase.ReflectedTypes.end() && !TypeIt->second.empty())
            {
                // An alias has no GENERATED_BODY to feed, so its header needs no companion include.
                bool bAllAliases = true;
                for (const auto& T : TypeIt->second)
                {
                    if (!T->bIsAlias)
                    {
                        bAllAliases = false;
                        break;
                    }
                }
                if (bAllAliases)
                {
                    continue;
                }
            }

            std::string ExpectedGenerated = Header->FileName + ".generated.h";
            Lumina::StringOps::ToLower(ExpectedGenerated);

            const FIncludeRef* GeneratedInclude = nullptr;
            const FIncludeRef* WrongGenerated   = nullptr;

            constexpr const char* kGeneratedSuffix = ".generated.h";
            constexpr size_t      kGeneratedSuffixLen = 12;

            for (const FIncludeRef& Inc : Header->Includes)
            {
                const bool bEndsWithGen = Inc.Basename.size() >= kGeneratedSuffixLen &&
                    Inc.Basename.compare(Inc.Basename.size() - kGeneratedSuffixLen, kGeneratedSuffixLen, kGeneratedSuffix) == 0;
                if (!bEndsWithGen)
                {
                    continue;
                }

                if (Inc.Basename == ExpectedGenerated)
                {
                    GeneratedInclude = &Inc;
                }
                else if (WrongGenerated == nullptr)
                {
                    WrongGenerated = &Inc;
                }
            }

            FDiagLocation HeaderLoc;
            HeaderLoc.File = Header->HeaderPath;

            if (GeneratedInclude == nullptr)
            {
                if (WrongGenerated != nullptr)
                {
                    FDiagLocation Loc = HeaderLoc;
                    Loc.Line = WrongGenerated->LineNumber;
                    FDiagnostics::Get().Errorf(Loc, EDiagId::WrongGeneratedHeader,
                        "Header includes '%s' but reflection expects '%s'. "
                        "The generated header name must match the source filename stem.",
                        WrongGenerated->Spelling.c_str(), ExpectedGenerated.c_str());
                }
                else
                {
                    HeaderLoc.Line = 1;
                    FDiagnostics::Get().Errorf(HeaderLoc, EDiagId::MissingGeneratedHeader,
                        "Header uses REFLECT/GENERATED_BODY/PROPERTY/FUNCTION but does not "
                        "#include \"%s\". Add it as the last include in the file.",
                        ExpectedGenerated.c_str());
                }
                continue;
            }

            // The generated.h must be the last include, except for an .inl of definitions read after GENERATED_BODY expands.
            const FIncludeRef* LaterInclude = nullptr;
            for (const FIncludeRef& Inc : Header->Includes)
            {
                if (Inc.LineNumber > GeneratedInclude->LineNumber && LaterInclude == nullptr && !Inc.Spelling.ends_with(".inl"))
                {
                    LaterInclude = &Inc;
                }
            }

            if (LaterInclude != nullptr)
            {
                FDiagLocation Loc = HeaderLoc;
                Loc.Line = LaterInclude->LineNumber;
                FDiagnostics::Get().Errorf(Loc, EDiagId::GeneratedHeaderNotLast,
                    "'%s' must be the last #include in this header, but '%s' follows it.",
                    ExpectedGenerated.c_str(), LaterInclude->Spelling.c_str());
            }
        }
    }

    // An unreflected property type leaves its trait nothing to link against, so name the header.
    for (const auto& Project : Workspace.ReflectedProjects)
    {
        if (Project->bReferenceOnly)
        {
            continue;
        }

        for (auto& [_, Header] : Project->Headers)
        {
            auto TypeIt = Parser.ParsingContext.ReflectionDatabase.ReflectedTypes.find(Header.get());
            if (TypeIt == Parser.ParsingContext.ReflectionDatabase.ReflectedTypes.end())
            {
                continue;
            }

            for (const auto& Type : TypeIt->second)
            {
                auto* Struct = dynamic_cast<FReflectedStruct*>(Type.get());
                if (Struct == nullptr)
                {
                    continue;
                }

                {
                    FDiagLocation Loc;
                    Loc.File = Header->HeaderPath;
                    Loc.Line = Type->LineNumber;
                    CheckReplicatedOption(*Struct, Loc);
                }

                for (const auto& Property : Struct->Props)
                {
                    if (const auto Condition = std::find_if(Property->Metadata.begin(), Property->Metadata.end(),
                            [](const FMetadataPair& Pair) { return Pair.Key == "EditCondition"; });
                        Condition != Property->Metadata.end())
                    {
                        for (const std::string& Name : EditConditionNames(Condition->Value))
                        {
                            if (Name.empty() || FindReflectedProperty(Parser.ParsingContext.ReflectionDatabase, *Struct, Name) == nullptr)
                            {
                                FDiagLocation Loc;
                                Loc.File = Header->HeaderPath;
                                Loc.Line = Type->LineNumber;
                                FDiagnostics::Get().Warningf(Loc, EDiagId::EditConditionUnknown,
                                    "Property '%s' on '%s' has EditCondition \"%s\", which names '%s', not a reflected property "
                                    "of '%s'. The editor ignores the whole condition.",
                                    Property->Name.c_str(), Type->DisplayName.c_str(), Condition->Value.c_str(), Name.c_str(),
                                    Type->DisplayName.c_str());
                            }
                        }
                    }

                    {
                        FDiagLocation Loc;
                        Loc.File = Header->HeaderPath;
                        Loc.Line = Property->LineNumber != 0 ? Property->LineNumber : Type->LineNumber;
                        CheckSyncOptions(Parser.ParsingContext.ReflectionDatabase, *Struct, *Property, Loc);
                        CheckEditorHooks(Parser.ParsingContext.ReflectionDatabase, *Struct, *Property, Loc);
                    }

                    if (!Property->RequiresReflectedType())
                    {
                        continue;
                    }

                    // Empty means deliberately unconstrained (a bare FInstancedStruct), so there is no base to demand.
                    if (Property->TypeName.empty())
                    {
                        continue;
                    }

                    const FReflectedType* Referenced =
                        Parser.ParsingContext.ReflectionDatabase.GetReflectedType<FReflectedType>(
                            Lumina::FStringHash(Property->TypeName));

                    FDiagLocation Loc;
                    Loc.File = Header->HeaderPath;
                    Loc.Line = Type->LineNumber;

                    if (Referenced != nullptr)
                    {
                        const auto* AsStruct = dynamic_cast<const FReflectedStruct*>(Referenced);
                        // A value mirror exists for the C# marshal alone, so a PROPERTY of it would store nothing.
                        if (AsStruct != nullptr && AsStruct->Props.empty()
                            && Referenced->HasMetadata("CSharpValueMirror"))
                        {
                            FDiagnostics::Get().Errorf(Loc, EDiagId::ScriptOnlyPropertyType,
                                "Property '%s' on '%s' has type '%s', which is reflected only as a hand-written C# "
                                "value mirror and carries no members. It can cross to script by value but cannot be "
                                "serialized or edited. Remove the PROPERTY() macro from this field.",
                                Property->Name.c_str(), Type->DisplayName.c_str(), Property->TypeName.c_str());
                        }
                        continue;
                    }

                    FDiagnostics::Get().Errorf(Loc, EDiagId::UnreflectedPropertyType,
                        "Property '%s' on '%s' has type '%s', which is not reflected. "
                        "Give that type a REFLECT() + GENERATED_BODY(), or remove the PROPERTY() macro from this field.",
                        Property->Name.c_str(), Type->DisplayName.c_str(), Property->TypeName.c_str());
                }
            }
        }
    }

    // C# puts a namespace's functions in a static class and its types in a namespace, and one name cannot be both.
    {
        const auto& Database = Parser.ParsingContext.ReflectionDatabase;
        std::unordered_set<std::string> TypeNamespaces;
        for (const auto& [_, Types] : Database.ReflectedTypes)
        {
            // Each enclosing namespace too, since a C# namespace implies every namespace above it.
            for (const auto& Type : Types)
            {
                std::string Namespace = Type->Namespace;
                while (!Namespace.empty() && TypeNamespaces.insert(Namespace).second)
                {
                    const size_t Split = Namespace.rfind("::");
                    Namespace = Split == std::string::npos ? std::string() : Namespace.substr(0, Split);
                }
            }
        }
        for (const auto& [Header, Functions] : Database.FreeFunctions)
        {
            for (const auto& Function : Functions)
            {
                if (TypeNamespaces.contains(Function->Namespace))
                {
                    FDiagLocation Loc;
                    Loc.File = Header->HeaderPath;
                    Loc.Line = Function->LineNumber;
                    FDiagnostics::Get().Errorf(Loc, EDiagId::FreeFunctionInvalid,
                        "FUNCTION '%s' sits in a namespace that also holds reflected types, and C# cannot give '%s' both a class and a namespace. "
                        "Move the functions into a nested namespace, such as %s::Scene.",
                        Function->QualifiedName.c_str(), Function->Namespace.c_str(), Function->Namespace.c_str());
                }
            }
        }
    }

    ValidationTimer.Stop();

    if (FDiagnostics::Get().GetErrorCount() != 0)
    {
        FDiagnostics::Get().PrintSummary();
        return 1;
    }

    FReflectionModel Model;
    {
        FScopedPhaseTimer ModelTimer("Model build");
        Model = FReflectionModelBuilder::Build(Workspace, Parser.ParsingContext.ReflectionDatabase);
    }

    {
        FScopedPhaseTimer CodegenTimer("Code generation");
        Generators.Run(Model, GeneratorTimeout);
    }

    Lumina::FStringHash::Shutdown();

    // Non-zero exit halts the build; the diagnostic lines were already printed when emitted.
    FDiagnostics::Get().PrintSummary();
    return FDiagnostics::Get().GetErrorCount() == 0 ? 0 : 1;
}
