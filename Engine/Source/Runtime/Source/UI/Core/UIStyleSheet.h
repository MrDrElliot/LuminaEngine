#pragma once

#include "Containers/HashTable.h"
#include "Core/Threading/Sync.h"
#include "UI/Core/UIStyle.h"

namespace Lumina
{
    struct FUIElement;

    struct FUIAttribute
    {
        FName   Name;
        FString Value;
    };

    // One warning or error raised while a page or a sheet was parsed, which then still loads without the broken part.
    struct FUIDiagnostic
    {
        bool    bError = false;
        FString Message;
    };

    enum class EUIPseudo : uint16
    {
        None             = 0,
        Hover            = 1 << 0,
        Focus            = 1 << 1,
        FocusVisible     = 1 << 2,
        Active           = 1 << 3,
        Checked          = 1 << 4,
        Disabled         = 1 << 5,
        Selected         = 1 << 6,
        Drag             = 1 << 7,
        PlaceholderShown = 1 << 8,
    };

    enum class EUICombinator : uint8 { Descendant, Child, NextSibling, SubsequentSibling };
    enum class EUIAttributeMatch : uint8 { Exists, Equals, Word, Dash, StartsWith, EndsWith, Contains };
    enum class EUIStructure : uint8 { NthChild, NthLastChild, NthOfType, NthLastOfType, OnlyChild, OnlyOfType, Empty, Scope, Not };

    struct FUIAttributeTest
    {
        FName             Name;
        FString           Value;
        EUIAttributeMatch Match = EUIAttributeMatch::Exists;
    };

    struct FUISelector;

    struct FUIStructureTest
    {
        EUIStructure                       Kind = EUIStructure::Empty;
        // The position is A times n plus B.
        int32                              A = 0;
        int32                              B = 0;
        TSharedPtr<TVector<FUISelector>>   Not;
    };

    // Everything one element has to be, and how it relates to the compound on its left.
    struct FUICompound
    {
        FName                     Tag;
        FName                     Id;
        TVector<FName, 1>         Classes;
        TVector<FUIAttributeTest> Attributes;
        TVector<FUIStructureTest> Structure;
        uint16                    Pseudo = 0;
        EUICombinator             Left = EUICombinator::Descendant;
    };

    struct FUISelector
    {
        // From the element itself outwards.
        TVector<FUICompound, 1> Compounds;
        uint32                  Specificity = 0;
        // Names some ancestor must have, so most selectors fail without walking up.
        uint64                  AncestorBloom = 0;

        NODISCARD bool Matches(const FUIElement& Element, const FUIElement* Scope = nullptr) const;
    };

    enum class EUIMediaFeature : uint8 { Width, Height, AspectRatio, Resolution, Portrait };

    struct FUIMediaTest
    {
        EUIMediaFeature Feature = EUIMediaFeature::Width;
        // Negative for a minimum, positive for a maximum, zero for an exact value.
        int8            Bound = 0;
        FUINumeric      Value;
        float           Denominator = 1.0f;
    };

    struct FUIMediaRule
    {
        TVector<FUIMediaTest> Tests;
        bool                  bNot = false;

        NODISCARD bool Matches(const FUIUnits& Units) const;
    };

    struct FUIStyleRule
    {
        FUISelector Selector;
        int32       Block = 0;
        int32       Order = 0;
        int16       Media = -1;
    };

    struct FUIKeyframe
    {
        float                    At = 0.0f;
        TVector<FUIPropertyDecl> Decls;
    };

    struct FUIKeyframes
    {
        FName                Name;
        TVector<FUIKeyframe> Frames;
        TVector<EUIProp>     Props;
        int16                Media = -1;
    };

    struct FUISprite
    {
        FName Name;
        // Already joined with the folder of the sheet.
        FName Image;
        float X = 0.0f;
        float Y = 0.0f;
        float Width = 0.0f;
        float Height = 0.0f;
        // Display pixels per image pixel.
        float Scale = 1.0f;
    };

    struct FUIFontFace
    {
        FName   Family;
        FString Path;
        uint16  Weight = 0;
        bool    bItalic = false;
        bool    bFallback = false;
    };

    // One parsed .rcss file or <style> block, never changed after loading and shared by every page that links it.
    struct FUIStyleSheet
    {
        FName                             Path;
        TVector<TVector<FUIPropertyDecl>> Blocks;
        TVector<FUIStyleRule>             Rules;
        TVector<FUIMediaRule>             Media;
        TVector<FUIKeyframes>             Keyframes;
        TVector<FUISprite>                Sprites;
        TVector<FUIDecorator>             Decorators;
        TVector<FUIFontFace>              FontFaces;

        NODISCARD RUNTIME_API static TSharedPtr<const FUIStyleSheet> Parse(FStringView Text, FName Path, TVector<FUIDiagnostic>& Out, int32 FirstLine = 1);
        // The body of a style attribute.
        static void ParseInline(FStringView Text, FName Path, TVector<FUIPropertyDecl>& OutDecls, TVector<FUIDiagnostic>& Out);
        NODISCARD static bool ParseSelectors(FStringView Text, TVector<FUISelector>& Out);
    };

    // The merged declarations of one combination of rules, shared by every element those rules match.
    struct FUIStyleDefinition
    {
        TVector<uint32>          Rules;
        TVector<FUIPropertyDecl> Decls;

        NODISCARD const FUIValue* Find(EUIProp Prop) const;
    };

    // The rules of a list of sheets that apply at one window size, indexed for matching from any thread.
    class FUIStyleSet
    {
    public:

        FUIStyleSet(TSpan<const TSharedPtr<const FUIStyleSheet>> InSheets, const FUIUnits& Units);

        // Whether the same media rules apply, so this set can keep being used.
        NODISCARD bool Fits(TSpan<const TSharedPtr<const FUIStyleSheet>> OtherSheets, const FUIUnits& Units) const;

        NODISCARD TSharedPtr<const FUIStyleDefinition> Match(const FUIElement& Element) const;

        NODISCARD const FUIKeyframes* FindKeyframes(FName Name) const { return Keyframes.FindRef(Name); }
        NODISCARD const FUISprite* FindSprite(FName Name) const { return Sprites.FindRef(Name); }
        NODISCARD const FUIDecorator* FindDecorator(FName Name) const { return Decorators.FindRef(Name); }

        // Whether a change to this name or state on one element can restyle another.
        NODISCARD bool ReachesOthers(FName Name) const { return Reaching.Contains(Name); }
        NODISCARD bool ReachesOthers(EUIPseudo Pseudo) const { return (ReachingPseudo & uint16(Pseudo)) != 0; }
        NODISCARD bool HasSiblingRules() const { return bSiblingRules; }

    private:

        void GatherMedia(const FUIUnits& Units, TVector<bool>& Out) const;

        struct FActiveRule
        {
            const FUISelector*              Selector = nullptr;
            const TVector<FUIPropertyDecl>* Decls = nullptr;
        };

        TVector<TSharedPtr<const FUIStyleSheet>> Sheets;
        TVector<bool>                            ActiveMedia;
        // From weakest to strongest, so a rule's index is also its rank.
        TVector<FActiveRule>                     Rules;
        THashMap<FName, TVector<uint32>>         ById;
        THashMap<FName, TVector<uint32>>         ByClass;
        THashMap<FName, TVector<uint32>>         ByTag;
        TVector<uint32>                          Universal;
        THashMap<FName, const FUIKeyframes*>     Keyframes;
        THashMap<FName, const FUISprite*>        Sprites;
        THashMap<FName, const FUIDecorator*>     Decorators;
        THashSet<FName>                          Reaching;
        uint16                                   ReachingPseudo = 0;
        bool                                     bSiblingRules = false;

        mutable FSharedMutex                                                  DefinitionLock;
        mutable THashMap<uint64, TVector<TSharedPtr<const FUIStyleDefinition>>> Definitions;
    };

    namespace UIStyle
    {
        NODISCARD inline uint64 BloomBit(FName Name) { return uint64(1) << (GetTypeHash(Name) >> 58); }

        // Paths with a scheme or a leading slash pass through, the rest continue from the folder of the file that names them.
        NODISCARD RUNTIME_API FName JoinPath(FName File, FStringView Path);
    }
}
