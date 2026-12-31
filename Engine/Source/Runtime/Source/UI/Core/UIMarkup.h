#pragma once

#include "UI/Core/UIStyleSheet.h"

namespace Lumina
{
    // One tag or run of text as it was written, which any number of elements can be built from.
    struct FUIMarkupNode
    {
        // Empty for text.
        FName                  Tag;
        FString                Text;
        TVector<FUIAttribute>  Attributes;
        TVector<FUIMarkupNode> Children;
        // The bytes of the file it takes up, its insides and closing tag included.
        int32                  From = -1;
        int32                  To = -1;
        int32                  Line = 0;
        // Whether an attribute or the text reads from a data model.
        bool                   bBound = false;

        NODISCARD const FString* FindAttribute(FName Name) const;
    };

    struct FUIStyleSource
    {
        FName                           Path;
        // Set for a style block of the page itself, while a linked file is looked up by its path.
        TSharedPtr<const FUIStyleSheet> Sheet;
    };

    // One parsed page or template, never changed after loading.
    struct FUIMarkup
    {
        FName                   Path;
        FString                 Title;
        TVector<FUIStyleSource> Styles;
        TVector<FName>          Templates;
        FUIMarkupNode           Body;
        // Written by a script or a model instead of in the file, so its places mean nothing there.
        bool                    bFragment = false;

        // The name other pages call this template by, and the id of the element their content goes into.
        FName                   TemplateName;
        FName                   TemplateContent;

        NODISCARD RUNTIME_API static TSharedPtr<const FUIMarkup> Parse(FStringView Text, FName Path, TVector<FUIDiagnostic>& Out);
        // Reads markup that goes inside an element, which ends up as the children of an unnamed body.
        NODISCARD static TSharedPtr<const FUIMarkup> ParseFragment(FStringView Text, FName Path, TVector<FUIDiagnostic>& Out);
    };

    namespace UIMarkup
    {
        // Turns &lt; and its kind into the characters they stand for.
        NODISCARD RUNTIME_API FString Decode(FStringView Text);
        NODISCARD RUNTIME_API FString Encode(FStringView Text);
        void AppendCodepoint(FString& Out, uint32 Codepoint);
        // Names keep the capitals they were first written with anywhere in the engine, which markup should not show.
        NODISCARD FString LowerName(FName Name);
    }
}
