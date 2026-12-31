#include "UIStylePass.h"

#include "Containers/Algorithm.h"
#include "TaskSystem/TaskSystem.h"
#include "UI/Core/UIAnimation.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        // What a change inside an element means for everything around it.
        enum EStyleImpact : uint8 { StyleUnchanged = 0, StyleMovesBoxes = 1, StyleReorders = 2 };

        constexpr int32 kFewestChildrenToSplit = 24;

        template<typename T>
        bool SameData(const TSharedPtr<const T>& A, const TSharedPtr<const T>& B)
        {
            return A == B || (A && B && A->Equals(*B));
        }

        class FStylist
        {
        public:

            explicit FStylist(FUIDocument& InDocument) : Document(InDocument), Context(InDocument.Context), Styles(*InDocument.Styles) {}

            uint8 Visit(FUIElement& Element, bool bRematch, bool bRecompute)
            {
                bRematch |= Element.bMatchDirty;
                bRecompute |= Element.bComputeDirty;
                const uint8 Impact = bRematch || bRecompute ? Restyle(Element, bRematch, bRecompute) : uint8(StyleUnchanged);

                // Whatever is not displayed keeps its marks until it is.
                if (Element.Style.Box.Display == EUIDisplay::None)
                {
                    return Impact;
                }
                const bool bMatchBelow = Element.bChildrenMatchDirty;
                const bool bComputeBelow = Element.bChildrenComputeDirty;
                if (!bMatchBelow && !bComputeBelow && !Element.bBelowStyleDirty)
                {
                    return Impact;
                }
                Element.bChildrenMatchDirty = false;
                Element.bChildrenComputeDirty = false;
                Element.bBelowStyleDirty = false;
                const uint8 Below = VisitChildren(Element, bMatchBelow, bComputeBelow);
                Element.bLayoutDirty |= (Below & StyleMovesBoxes) != 0;
                if ((Below & StyleReorders) && (Element.bOwnStack || !Element.Parent))
                {
                    Element.bStackDirty = true;
                    return uint8(Impact | (Below & ~StyleReorders));
                }
                return uint8(Impact | Below);
            }

        private:

            uint8 Restyle(FUIElement& Element, bool bRematch, bool bRecompute)
            {
                const FUIWorkTimer Timer(Context.Trace.Get(), Element, EUIWork::Style);
                if (bRematch)
                {
                    Element.bMatchDirty = false;
                    Element.Bloom = 0;
                    if (const FUIElement* Parent = Element.Parent)
                    {
                        Element.Bloom = Parent->Bloom | (Parent->Tag.IsNone() ? 0 : UIStyle::BloomBit(Parent->Tag)) | (Parent->Id.IsNone() ? 0 : UIStyle::BloomBit(Parent->Id));
                        for (const FName Class : Parent->Classes)
                        {
                            Element.Bloom |= UIStyle::BloomBit(Class);
                        }
                    }
                    TSharedPtr<const FUIStyleDefinition> Found = Styles.Match(Element);
                    if (Found != Element.Definition || !Element.bStyled)
                    {
                        Element.Definition = std::move(Found);
                        bRecompute = true;
                    }
                }

                return bRecompute ? Compute(Element) : uint8(StyleUnchanged);
            }

            uint8 VisitChild(FUIElement& Child, bool bRematch, bool bRecompute)
            {
                if (Child.bText)
                {
                    Child.bPaintDirty |= bRecompute;
                    return StyleUnchanged;
                }
                Child.bChildrenMatchDirty |= bRematch;
                const bool bAny = bRematch || bRecompute || Child.bMatchDirty || Child.bComputeDirty || Child.bBelowStyleDirty || Child.bChildrenMatchDirty || Child.bChildrenComputeDirty;
                const uint8 Impact = bAny ? Visit(Child, bRematch, bRecompute) : uint8(StyleUnchanged);
                return Child.bOnTop ? uint8(Impact & ~StyleMovesBoxes) : Impact;
            }

            uint8 VisitChildren(FUIElement& Element, bool bRematch, bool bRecompute)
            {
                TVector<FUIElement*, 32> Children;
                for (FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
                {
                    Children.Add(Child);
                }
                TVector<uint8, 32> Impacts;
                Impacts.SetNum(Children.Num());
                Jobs::ParallelForOrSerial(uint32(Children.Num()), bRematch ? uint32(kFewestChildrenToSplit) : TNumericLimits<uint32>::Max(), [&](uint32 Index)
                {
                    Impacts[int32(Index)] = VisitChild(*Children[int32(Index)], bRematch, bRecompute);
                });
                uint8 All = StyleUnchanged;
                for (const uint8 Impact : Impacts)
                {
                    All |= Impact;
                }
                return All;
            }

            static bool IsImportant(const FUIStyleDefinition* Definition, EUIProp Prop)
            {
                const FUIPropertyDecl* Found = Definition && Definition->bImportant ? Definition->Find(Prop) : nullptr;
                return Found && Found->bImportant;
            }

            // Returns whether the element sees any variable with another value than before.
            static bool UpdateVariables(FUIElement& Element)
            {
                const TSharedPtr<const FUIVariables> Inherited = Element.Parent ? Element.Parent->Variables : nullptr;
                const bool bInline = Element.Inline.ContainsByPredicate([](const FUIPropertyDecl& Decl) { return Decl.IsVariable(); });
                TSharedPtr<const FUIVariables> Found = bInline
                    ? FUIVariables::Extend(Inherited.Get(), Element.Definition ? TSpan<const FUIPropertyDecl>(Element.Definition->Variables) : TSpan<const FUIPropertyDecl>(), Element.Inline)
                    : Element.Definition ? Element.Definition->Extend(Inherited) : Inherited;
                if (Found == Element.Variables || (Found && Element.Variables && *Found == *Element.Variables))
                {
                    return false;
                }
                Element.Variables = std::move(Found);
                return true;
            }

            void Gather(const FUIElement& Element, bool bWithTracks, FUIComputedStyle& Out) const
            {
                const FUIComputedStyle* Parent = Element.Parent ? &Element.Parent->Style : nullptr;
                FUIUnits Units = Element.Units();
                UIStyle::Begin(Out, Parent, Units);
                const FUIStyleDefinition* Applied = Element.Applied.Get();
                const TVector<FUIPropertyDecl>* Sheet = Applied ? &Applied->Decls : nullptr;
                int32 At = 0;
                for (uint32 Order = 0; Order < 3; ++Order)
                {
                    for (; Sheet && At < Sheet->Num() && UIStyle::ApplyOrder((*Sheet)[At].Prop) == Order; ++At)
                    {
                        UIStyle::Apply(Out, (*Sheet)[At], Parent, Units);
                    }
                    for (const FUIPropertyDecl& Decl : Element.Inline)
                    {
                        if (Decl.IsVariable() || UIStyle::ApplyOrder(Decl.Prop) != Order || (!Decl.bImportant && IsImportant(Applied, Decl.Prop)))
                        {
                            continue;
                        }
                        FUIPropertyDecl Read;
                        if (Decl.Value.Unit != EUIUnit::Pending)
                        {
                            UIStyle::Apply(Out, Decl, Parent, Units);
                        }
                        else if (UIStyle::ReadPending(Decl, Element.Variables.Get(), Read))
                        {
                            UIStyle::Apply(Out, Read, Parent, Units);
                        }
                    }
                    if (bWithTracks && Element.Animation)
                    {
                        for (const FUITrack& Track : Element.Animation->Tracks)
                        {
                            if (Track.Current.Unit != EUIUnit::None && UIStyle::ApplyOrder(Track.Prop) == Order)
                            {
                                UIStyle::Apply(Out, { Track.Prop, Track.Current }, Parent, Units);
                            }
                        }
                    }
                }
            }

            // Lets values that a new set of rules changed move there over time.
            void StartTransitions(FUIElement& Element, const FUIStyleDefinition& Old, const FUIComputedStyle& New)
            {
                const FUITransitionList* List = New.Paint.Transition.Get();
                if (!List || !Element.Applied)
                {
                    return;
                }
                const auto Consider = [&](EUIProp Prop, const FUIStyleDefinition& Other, const FUIValue& Value)
                {
                    const FUITransition* Transition = List->Find(Prop);
                    const FUIPropertyDecl* Before = Transition ? Other.Find(Prop) : nullptr;
                    if (!Transition || (Before && Before->Value == Value) || Element.Inline.ContainsByPredicate([&](const FUIPropertyDecl& Decl) { return Decl.Prop == Prop; }))
                    {
                        return;
                    }
                    const FUIValue From = UIStyle::Read(Element.Style, Prop);
                    const FUIValue To = UIStyle::Read(New, Prop);
                    FUIValue Between;
                    if (!(From == To) && UIStyle::Interpolate(Prop, From, To, 0.5f, Element.Units(), Between))
                    {
                        Track(Element).Transition(*Transition, Prop, From, To, Context.Time);
                    }
                };
                for (const FUIPropertyDecl& Decl : Element.Applied->Decls)
                {
                    Consider(Decl.Prop, Old, Decl.Value);
                }
                for (const FUIPropertyDecl& Decl : Old.Decls)
                {
                    if (!Element.Applied->Find(Decl.Prop))
                    {
                        Consider(Decl.Prop, *Element.Applied, Decl.Value);
                    }
                }
            }

            FUIAnimationState& Track(FUIElement& Element)
            {
                if (!Element.Animation)
                {
                    Element.Animation = MakeUnique<FUIAnimationState>();
                    FScopeLock Guard(Context.Lock);
                    Document.Animated.Add(&Element);
                }
                return *Element.Animation;
            }

            uint8 Compute(FUIElement& Element)
            {
                Element.bComputeDirty = false;
                const bool bVariables = UpdateVariables(Element);
                const TSharedPtr<const FUIStyleDefinition> Old = Element.Applied;
                Element.Applied = Element.Definition && Element.Definition->bPending ? Element.Definition->With(Element.Variables) : Element.Definition;
                if (bVariables)
                {
                    Element.bChildrenComputeDirty = true;
                }
                FUIComputedStyle New;
                Gather(Element, false, New);
                if (Old && Old != Element.Applied && Element.bStyled)
                {
                    StartTransitions(Element, *Old, New);
                }
                if (!SameData(New.Paint.Transition, Element.Style.Paint.Transition) && Element.Animation)
                {
                    Element.Animation->KeepTransitions(New.Paint.Transition.Get());
                }
                if (!SameData(New.Paint.Animation, Element.Style.Paint.Animation))
                {
                    Track(Element).Animate(New.Paint.Animation.Get(), Styles, New, Element.Variables.Get(), Context.Time);
                }
                if (Element.Animation && !Element.Animation->Tracks.IsEmpty())
                {
                    Gather(Element, true, New);
                }

                const FUIComputedStyle& Before = Element.Style;
                const bool bBox = !(New.Box == Before.Box);
                const bool bFont = !(New.Font == Before.Font);
                const bool bInk = !(New.Ink == Before.Ink);
                const bool bPaint = !(New.Paint == Before.Paint);
                uint8 Impact = StyleUnchanged;
                if (bBox || bFont || !Element.bStyled || New.Paint.ContainsPositioned() != Before.Paint.ContainsPositioned())
                {
                    Impact |= StyleMovesBoxes;
                    Element.bLayoutDirty = true;
                }
                if (bPaint || bBox)
                {
                    const bool bOwnStack = !Element.Parent || !New.Paint.bZIndexAuto || New.Paint.ContainsPositioned() || Element.bOnTop;
                    if (bOwnStack != Element.bOwnStack || New.Paint.ZIndex != Before.Paint.ZIndex || New.Paint.bVisible != Before.Paint.bVisible || bBox)
                    {
                        Impact |= StyleReorders;
                        Element.bStackDirty |= bOwnStack != Element.bOwnStack;
                        Element.bOwnStack = bOwnStack;
                    }
                    if (New.Paint.Transform || Before.Paint.Transform || New.Paint.Perspective != Before.Paint.Perspective)
                    {
                        Document.bOffsetsDirty = true;
                    }
                }
                if (bBox || bFont || bInk || bPaint || !Element.bStyled)
                {
                    Element.bPaintDirty = true;
                    Document.bPaintDirty = true;
                    Element.bChildrenComputeDirty |= bFont || bInk;
                    if (bFont || !Element.Font)
                    {
                        Element.Font = Context.Resources.Fonts.Find(New.Font);
                    }
                    Element.Style = std::move(New);
                }
                Element.bStyled = true;
                return Impact;
            }

            FUIDocument&       Document;
            FUIContext&        Context;
            const FUIStyleSet& Styles;
        };
    }

    void UIStylePass::Run(FUIDocument& Document)
    {
        FUIElement& Root = *Document.Root;
        const FUIUnits Units = Root.Units();
        if (Document.bStylesDirty)
        {
            Document.bStylesDirty = false;
            const FUIMedia Media{ Units, Document.Context.GetThemes() };
            if (!Document.Styles || !Document.Styles->Fits(Document.Sheets, Media))
            {
                Document.Styles = MakeShared<FUIStyleSet>(Document.Sheets, Media);
                Root.bMatchDirty = true;
                Root.bChildrenMatchDirty = true;
            }
            // Every length may count in pixels per dp or in parts of the window.
            Root.ForEachBelow([](FUIElement& Element) { Element.bComputeDirty = true; Element.bBelowStyleDirty = true; });
        }
        const uint8 Impact = FStylist(Document).Visit(Root, false, false);
        if (Impact & StyleReorders)
        {
            Root.bStackDirty = true;
        }
        if (Impact != StyleUnchanged)
        {
            Document.bOffsetsDirty = true;
        }
    }

    void UIStylePass::RunFor(FUIElement& Element)
    {
        FStylist(*Element.Document).Visit(Element, true, true);
    }
}
