#pragma once

#include "Containers/FunctionRef.h"
#include "Core/Math/Matrix/Matrix.h"
#include "UI/Core/UIStyleSheet.h"
#include "UI/UITypes.h"

namespace Lumina
{
    class FUIContext;
    class FUIControl;
    class FUIFont;
    struct FUIDocument;
    struct FUIElement;
    struct FUIFormattingCache;
    struct FUIPaintCache;
    enum class EUIChange : uint8;
    struct FUIAnimationState;

    // The four nested areas of a box in pixels, clockwise from the top like every other side list.
    struct FUIBox
    {
        FVector2 Content{ 0.0f, 0.0f };
        float    Margin[4] = {};
        float    Border[4] = {};
        float    Padding[4] = {};

        bool operator==(const FUIBox&) const = default;

        float FrameX() const { return Border[UILeft] + Border[UIRight] + Padding[UILeft] + Padding[UIRight]; }
        float FrameY() const { return Border[UITop] + Border[UIBottom] + Padding[UITop] + Padding[UIBottom]; }
        float MarginX() const { return Margin[UILeft] + Margin[UIRight]; }
        float MarginY() const { return Margin[UITop] + Margin[UIBottom]; }
        FVector2 PaddingSize() const { return Content + FVector2(Padding[UILeft] + Padding[UIRight], Padding[UITop] + Padding[UIBottom]); }
        FVector2 BorderSize() const { return Content + FVector2(FrameX(), FrameY()); }
        FVector2 MarginSize() const { return BorderSize() + FVector2(MarginX(), MarginY()); }
        // Where an area starts, measured from the corner of the border.
        FVector2 PaddingOffset() const { return FVector2(Border[UILeft], Border[UITop]); }
        FVector2 ContentOffset() const { return FVector2(Border[UILeft] + Padding[UILeft], Border[UITop] + Padding[UITop]); }
    };

    struct FUIPlacedBox
    {
        FUIBox   Box;
        FVector2 Offset{ 0.0f, 0.0f };
    };

    // Where a transformed element ends up on the page, its ancestors' transforms included.
    struct FUITransformState
    {
        FMatrix4 Matrix;
        FMatrix4 Inverse;
        // What the perspective of this element adds for everything inside it.
        FMatrix4 ForChildren;
        bool     bInvertible = false;
        bool     bPerspective = false;
    };

    struct FUITextLine
    {
        FString  Text;
        FVector2 Position{ 0.0f, 0.0f };
        float    Width = 0.0f;
    };

    // Where in a file something was written, in bytes, its insides included. Nothing for what a script made.
    struct FUISource
    {
        FName Path;
        int32 From = -1;
        int32 To = -1;
        int32 Line = 0;
    };

    // One node of a page, where text runs are nodes of their own.
    struct FUIElement
    {
        FUIElement(FUIContext& InContext, FName InTag);
        ~FUIElement();
        FUIElement(const FUIElement&) = delete;
        FUIElement& operator=(const FUIElement&) = delete;

        // Identity
        FName                    Tag;
        FName                    Id;
        TVector<FName, 4>        Classes;
        TVector<FUIAttribute, 1> Attributes;
        uint16                   Pseudo = 0;
        uint64                   Handle = 0;
        // Of the markup that a script last set as the insides, zero once they may differ from it.
        uint64                   InnerMarkupHash = 0;

        // Tree
        FUIContext&  Context;
        FUIDocument* Document = nullptr;
        FUIElement*  Parent = nullptr;
        FUIElement*  FirstChild = nullptr;
        FUIElement*  LastChild = nullptr;
        FUIElement*  Next = nullptr;
        FUIElement*  Prev = nullptr;
        // The child on the way to whatever held the focus last inside this element.
        FUIElement*  FocusChild = nullptr;

        FUISource    Written;

        // Style
        TSharedPtr<const FUIStyleDefinition> Definition;
        // The definition with its variables put in, which is the same one when it uses none.
        TSharedPtr<const FUIStyleDefinition> Applied;
        TSharedPtr<const FUIVariables>       Variables;
        TVector<FUIPropertyDecl>             Inline;
        FUIComputedStyle                     Style;
        uint64                               Bloom = 0;
        // Text inside of this element is drawn with it, null when there are no fonts at all.
        const FUIFont*                       Font = nullptr;

        // Layout, with offsets measured from the border corner of OffsetParent
        FUIBox                         Box;
        TVector<FUIPlacedBox>          ExtraBoxes;
        FUIElement*                    OffsetParent = nullptr;
        FVector2                       Offset{ 0.0f, 0.0f };
        FVector2                       RelativeOffset{ 0.0f, 0.0f };
        FVector2                       ScrollOffset{ 0.0f, 0.0f };
        FVector2                       ScrollableSize{ 0.0f, 0.0f };
        FVector2                       ScrollbarSize{ 0.0f, 0.0f };
        float                          Baseline = 0.0f;
        TUniquePtr<FUIFormattingCache> LayoutCache;

        // Text
        FString              Text;
        TVector<FUITextLine> Lines;

        // Painting
        TUniquePtr<FUIPaintCache>     Paint;
        // The border corner on the page, before any transform.
        FVector2                      Absolute{ 0.0f, 0.0f };
        // The nearest transform around this element, its own included, owned by whichever element has it.
        const FUITransformState*      Transform = nullptr;
        TUniquePtr<FUITransformState> OwnTransform;
        // Which of the clip areas of the page limit it, and which limit everything inside it once that was asked for.
        int32                         Clip = 0;
        int32                         ClipInside = -1;
        // What is drawn after this element and with it, back to front, when it orders its own insides.
        TVector<FUIElement*>          Stacking;

        // How many siblings that do not exist it takes the place of, less than zero for an ordinary element.
        int32                         StandsFor = -1;

        // Everything only few elements have
        TUniquePtr<FUIControl>        Control;
        TUniquePtr<FUIAnimationState> Animation;

        bool bText : 1 = false;
        // Built by a control rather than written on the page, kept behind every other child.
        bool bInternal : 1 = false;
        // Drawn over the whole page wherever it is written, and only while it is open.
        bool bOnTop : 1 = false;
        // Stays where it is while the element it belongs to scrolls.
        bool bPinned : 1 = false;
        // What scrolls out is cut off at the content instead of at the border.
        bool bClipsToContent : 1 = false;
        bool bStyled : 1 = false;
        bool bMatchDirty : 1 = true;
        bool bComputeDirty : 1 = true;
        bool bChildrenMatchDirty : 1 = false;
        bool bChildrenComputeDirty : 1 = false;
        bool bBelowStyleDirty : 1 = true;
        bool bLayoutDirty : 1 = true;
        bool bPaintDirty : 1 = true;
        bool bOwnStack : 1 = false;
        bool bStackDirty : 1 = true;
        bool bHasListeners : 1 = false;
        // Whether the element has any data-* attribute that a model is watching.
        bool bHasBinding : 1 = false;

        NODISCARD bool Is(FName InTag) const { return Tag == InTag; }
        // Takes up no room among its siblings.
        NODISCARD bool IsApart() const { return bInternal || bOnTop; }
        NODISCARD bool HasPseudo(EUIPseudo State) const { return (Pseudo & uint16(State)) != 0; }
        NODISCARD bool HasClass(FName Name) const { return Classes.Contains(Name); }

        NODISCARD const FString* FindAttribute(FName Name) const;
        NODISCARD RUNTIME_API FStringView Attribute(FName Name, FStringView Default = {}) const;
        NODISCARD float NumberAttribute(FName Name, float Default) const;
        void SetAttribute(FName Name, FStringView Value);
        void RemoveAttribute(FName Name);
        void SetClass(FName Name, bool bOn);
        void SetClasses(FStringView Names);
        void SetPseudo(EUIPseudo State, bool bOn);

        // Reads the inline value, then whatever the sheets say, never an inherited one.
        NODISCARD const FUIValue* FindProperty(EUIProp Prop) const;
        void SetProperty(EUIProp Prop, const FUIValue& Value) { SetProperty(FUIPropertyDecl{ Prop, Value }); }
        void SetProperty(const FUIPropertyDecl& Decl);
        // The way a selector would name it, such as button#buy.wide.
        NODISCARD FString Describe() const;
        // The nearest element around it, or itself, that a file was written with.
        NODISCARD RUNTIME_API const FUIElement& FindWritten() const;
        // Warns about it, with the line it was written at.
        void Report(bool bError, FString Message, bool bAboutData = false) const;
        // Names a property, a shorthand or a variable.
        bool SetProperty(FStringView Name, FStringView Value);
        // What the element ends up with, as a sheet would spell it, and nothing for an unknown name.
        NODISCARD FString ReadProperty(FStringView Name) const;
        void RemoveProperty(EUIProp Prop) { RemoveProperty(FUIPropertyDecl{ Prop, {} }); }
        void RemoveProperty(const FUIPropertyDecl& Decl);
        bool RemoveProperty(FStringView Name);

        void SetText(FStringView NewText);
        void SetInnerMarkup(FStringView Markup);
        // Shows a text in place of everything inside.
        void SetInnerText(FStringView NewText);
        NODISCARD FString InnerMarkup() const;
        // Adds to the insides instead of replacing them, and returns the first new element.
        FUIElement* InsertMarkup(FStringView Markup, FUIElement* Before = nullptr);
        void WriteMarkup(FString& Out) const;

        void InsertChild(FUIElement* Child, FUIElement* Before = nullptr);
        void Remove();
        void RemoveChildren();

        // Skips text and whatever controls added on their own.
        NODISCARD FUIElement* FirstElement() const;
        NODISCARD RUNTIME_API FUIElement* NextElement() const;
        NODISCARD FUIElement* PreviousElement() const;
        NODISCARD FUIElement* FindById(FName InId);
        // Calls Function for everything below that the selectors match, in document order, until it returns false.
        void QueryEach(FStringView Selectors, TFunctionRef<bool(FUIElement& Found)> Function);
        NODISCARD FUIElement* Query(FStringView Selectors);
        NODISCARD bool Matches(FStringView Selectors) const;
        NODISCARD bool IsInside(const FUIElement* Ancestor) const;
        NODISCARD RUNTIME_API bool IsShown() const;

        void DirtyMatch();
        void DirtyCompute();
        void DirtyLayout();
        void DirtyPaint();
        // For changes to what is drawn inside of what, such as a new z-index.
        void DirtyStack();
        // For everything that moves without a new layout, such as scrolling and transforms.
        void DirtyOffsets();

        NODISCARD FUIUnits Units() const;
        NODISCARD FVector2 ClientSize() const { return Box.PaddingSize() - ScrollbarSize; }
        NODISCARD FVector2 ScrollSize() const { const FVector2 Client = ClientSize(); return FVector2(Math::Max(ScrollableSize.x, Client.x), Math::Max(ScrollableSize.y, Client.y)); }
        void ScrollTo(FVector2 To);
        void ScrollIntoView(EUIScrollTo Down = EUIScrollTo::Nearest, EUIScrollTo Across = EUIScrollTo::Nearest, bool bSmooth = false);
        // Point is on the page and is brought through the transform first.
        NODISCARD bool Contains(FVector2 Point) const;
        NODISCARD bool Project(FVector2& Point) const;
        // Where the middle of it shows, transform included.
        NODISCARD FVector2 MiddleOnPage() const { return ToPage(Absolute + Box.BorderSize() * 0.5f); }
        // Where a point of the page shows once the element's transform has moved it.
        NODISCARD FVector2 ToPage(FVector2 Point) const;
        NODISCARD FUIElement* ScrollableAncestor();

        void AttributeChanged(FName Name, FStringView Old, FStringView Value);
        // Tells a tool that is watching why the page is about to look different.
        void Note(EUIChange Kind, FStringView What = {}) const;

        // Calls Function for this element and everything below it, in document order.
        template<typename F>
        void ForEachBelow(F&& Function)
        {
            for (FUIElement* Element = this; Element;)
            {
                Function(*Element);
                if (Element->FirstChild)
                {
                    Element = Element->FirstChild;
                    continue;
                }
                while (Element != this && !Element->Next)
                {
                    Element = Element->Parent;
                }
                Element = Element == this ? nullptr : Element->Next;
            }
        }
    };
}
