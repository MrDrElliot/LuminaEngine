#pragma once

#include <string_view>
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "UI/UIDesignModel.h"

namespace Lumina::RmlBinding
{
    enum class ERefKind : uint8
    {
        Value,
        Command,
        ListSource,
    };

    // Where a bound name appears, which decides the placeholder type the preview gives a member no script describes.
    enum class ERefUse : uint8
    {
        Text,
        Condition,
        Style,
        Input,
        Event,
        Other,
    };

    // One name the markup reads from a data model, with the alias member when it is read through a data-for alias.
    struct FBindingRef
    {
        FString  Model;
        FString  Name;
        FString  Member;
        ERefKind Kind = ERefKind::Value;
        ERefUse  Use = ERefUse::Other;
        int32    Line = 1;
        // The loop whose item or index Name is, or -1 for a member of the model.
        int32    Loop = -1;
    };

    // A data-for loop, which makes Alias and IndexAlias names inside it rather than model members.
    struct FForScope
    {
        FString Model;
        FString Alias;
        FString IndexAlias;
        FString List;
        int32   Line = 1;
    };

    struct FDocumentBindings
    {
        TVector<FString>     Models;
        TVector<int32>       ModelLines;
        TVector<FBindingRef> Refs;
        TVector<FForScope>   ForScopes;

        const FForScope* LoopOf(const FBindingRef& Ref) const { return Ref.Loop >= 0 ? &ForScopes[Ref.Loop] : nullptr; }
    };

    // What the markup at one place can read.
    struct FEnclosing
    {
        FString            Model;
        // Outermost first.
        TVector<FForScope> Loops;
    };

    struct FProblem
    {
        int32   Line = 1;
        FString Message;
        bool    bError = true;
    };

    struct FRawAttribute
    {
        std::string_view Name;
        // As it is written, without the quotes.
        std::string_view Value;
        size_t           ValueOffset = 0;
    };

    // Reads the attributes of the tag whose name ends at Cursor and returns where the tag does.
    size_t ParseAttributes(std::string_view Text, size_t Cursor, TVector<FRawAttribute>& Out, bool& bSelfClosing);

    // Reads every binding in an .rml, attributing each to the data-model that encloses it.
    EDITOR_API void Scan(std::string_view Text, FDocumentBindings& Out);

    // The data-model and the loops around Offset, including an open tag's own.
    EDITOR_API FEnclosing Enclosing(std::string_view Text, size_t Offset);

    // A stand-in model built from what the markup reads, for a data-model no C# type describes.
    FUIDesignModel Infer(const FString& ModelName, const FDocumentBindings& Bindings);

    // Adds to a described model any list rows it lacks, so a data-for still shows something.
    void FillPlaceholderRows(FUIDesignModel& Model);

    // Names the markup reads that the C# model does not have. Described says which models came from a script.
    EDITOR_API void Lint(const FDocumentBindings& Bindings, const TVector<FUIDesignModel>& Models, const TVector<bool>& Described, TVector<FProblem>& Out);

    // What the text before the caret is in the middle of, for autocomplete.
    enum class ECompletion : uint8
    {
        None,
        Value,
        Command,
        Model,
        ListSource,
        AliasMember,
        Attribute,
    };

    struct FCompletionContext
    {
        ECompletion Kind = ECompletion::None;
        FString     Alias;
    };

    // Prefix is the line up to the start of the word being typed.
    FCompletionContext ClassifyCompletion(std::string_view Prefix);

    // The data-* attributes pages understand, for completing an attribute name. Each pairs the name with a short description.
    const TVector<std::pair<const char*, const char*>>& KnownAttributes();
}
