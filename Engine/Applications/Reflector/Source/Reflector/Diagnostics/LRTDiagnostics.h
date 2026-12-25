#pragma once

#include <clang-c/Index.h>
#include <string>
#include <cstdarg>
#include <cstdint>

namespace Lumina::Reflection
{
    // Stable LRT diagnostic codes in ranges 1xxx property-type, 2xxx macro, 3xxx function (reserved) and 9xxx driver.
    enum class EDiagId : uint32_t
    {
        UnknownPropertyType    = 1000,  // PROPERTY field has a type the reflector cannot map.
        RawObjectPointer       = 1001,  // raw pointer to a CObject; caller must use TStrongObjectPtr.
        ArrayElementUnknown    = 1002,  // element type of TVector<T> couldn't be resolved.
        OptionalElementUnknown = 1003,  // element type of TOptional<T> couldn't be resolved.
        FieldQualifyFailed     = 1004,  // clang couldn't qualify the field's type.
        FunctionFieldFailed    = 1005,  // function argument/return type couldn't be reflected.
        CircularHeaderInclude  = 1006,  // header A includes B (transitively) which includes A.
        UnreflectedPropertyType = 1007, // PROPERTY names a struct/class type that is not reflected.
        ConflictingSpecifiers   = 1008, // PROPERTY carries two specifiers that contradict each other.
        UnknownSpecifier        = 1009, // a macro carries a specifier absent from ReflectionSpecifiers.h.
        ScriptOnlyPropertyType  = 1010, // PROPERTY names a CSharpValueMirror type that reflects no members.
        SpecifierForm           = 1011, // a specifier written with a value it does not take, or without one it needs.
        EditConditionUnknown    = 1012, // an EditCondition names a property its struct does not have.
        RpcSignature            = 1013, // a FUNCTION(Rpc = ...) is not virtual, returns a value, or drops an argument, so no override can route it.
        ValidateFunctionInvalid = 1014, // a PROPERTY(EditValidate = ...) names no reflected FUNCTION taking one value and returning an FString.
        SyncOptionInvalid       = 1015, // a Sync option sits where it never runs, or names a FUNCTION of the wrong shape, as C# [Property(Sync)] refuses.
        FreeFunctionInvalid     = 1016, // a namespace FUNCTION sits outside a named two-level namespace, repeats a name, or carries a member-only specifier.
        CustomizationInvalid    = 1017, // a PROPERTY(Customization = ...) names a C++ class that is no CPropertyCustomization or whose Value has another type.
        ScriptBindingDropped    = 1018, // a PROPERTY or FUNCTION on a type C# sees is left out of its binding, because a type in it has no C# form.
        FunctionNameRepeated    = 1019, // two FUNCTIONs in one type share a name, and a function is found by its name.

        MissingGeneratedHeader = 2000,  // header has REFLECT/GENERATED_BODY/PROPERTY/FUNCTION but doesn't #include its <stem>.generated.h
        GeneratedHeaderNotLast = 2001,  // <stem>.generated.h is included but other includes follow it.
        MissingGeneratedBody   = 2002,  // class/struct uses REFLECT() but lacks a GENERATED_BODY() inside its body.
        WrongGeneratedHeader   = 2003,  // header includes a different file's .generated.h (copy-paste mistake).
        BadTypePrefix          = 2004,  // reflected class/struct/enum lacks the C-/S-/E- naming prefix.
        ReflectedAliasInvalid  = 2005,  // REFLECT'd alias or class template does not name a usable record.
        AliasNotInstantiated   = 2006,  // REFLECT'd alias names a template that is never instantiated.
        ReflectedNoMembers     = 2007,  // REFLECT'd alias resolved a record with no PROPERTY() members.

        DriverMissingInput          = 9000,  // nothing piped to stdin and no input file named.
        DriverInputUnreadable       = 9001,  // the input file could not be opened, or the input stream is malformed.
        DriverAmalgamationCreate    = 9002,  // couldn't create the amalgamation .gen.h.
        DriverClangParseFailure     = 9003,  // libclang returned a non-success CXErrorCode.
        DriverTranslationUnitWalk   = 9004,  // clang_visitChildren reported a problem.
        DriverClangDiagnostic       = 9005,  // clang reported an error/fatal in the parsed headers.
        GeneratorDiagnostic         = 9006,  // a reflection generator reported a problem, or was refused.
    };

    struct FDiagLocation
    {
        std::string File;     // absolute path with forward slashes
        uint32_t      Line   = 0;
        uint32_t      Column = 0;
    };

    // Build a location from a clang cursor. Returns an empty File on failure.
    FDiagLocation MakeLocationFromCursor(const CXCursor& Cursor);

    // Errors use the MSBuild format so they appear in the IDE problem list and count toward build failure.
    class FDiagnostics
    {
    public:

        static FDiagnostics& Get();

        void Errorf  (const FDiagLocation& Loc, EDiagId Id, const char* Fmt, ...);
        void Warningf(const FDiagLocation& Loc, EDiagId Id, const char* Fmt, ...);

        uint32_t GetErrorCount()   const { return ErrorCount; }

        // Prints nothing when both counters are zero.
        void PrintSummary() const;

    private:

        FDiagnostics() = default;

        void Emit(const char* Severity, const FDiagLocation& Loc, EDiagId Id, const char* Message);

        uint32_t ErrorCount   = 0;
        uint32_t WarningCount = 0;
    };
}

// Prefer these over calling FDiagnostics::Get() directly.
#define LRT_ERROR(Cursor, Id, Fmt, ...) \
    ::Lumina::Reflection::FDiagnostics::Get().Errorf( \
        ::Lumina::Reflection::MakeLocationFromCursor(Cursor), (Id), Fmt, ##__VA_ARGS__)

#define LRT_WARNING(Cursor, Id, Fmt, ...) \
    ::Lumina::Reflection::FDiagnostics::Get().Warningf( \
        ::Lumina::Reflection::MakeLocationFromCursor(Cursor), (Id), Fmt, ##__VA_ARGS__)
