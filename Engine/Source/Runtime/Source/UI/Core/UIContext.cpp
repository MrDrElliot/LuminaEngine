#include "UIContext.h"

#include "Containers/Algorithm.h"
#include "TaskSystem/TaskSystem.h"
#include "UI/Core/UIAnimation.h"
#include "UI/Core/UIBindings.h"
#include "UI/Core/UIControl.h"
#include "UI/Core/UILayout.h"
#include "UI/Core/UIPopup.h"
#include "UI/Core/UIResources.h"
#include "UI/Core/UIStylePass.h"

namespace Lumina
{
    namespace
    {
        constexpr double kDoubleClickTime = 0.5;
        // Rows are measured, then filled in, then there is nothing left to do unless they changed size.
        constexpr int32  kWindowPasses = 3;
        constexpr float  kDoubleClickDistance = 3.0f;
        constexpr float  kWheelStep = 80.0f;
        // How far the mouse has to be from where scrolling by itself began.
        constexpr float  kAutoScrollRest = 10.0f;
        // A finger that moved less than this meant to press.
        constexpr float  kTouchSlack = 8.0f;
        constexpr float  kTouchSpeedGain = 25.0f;
        // A finger held still for this long before it lifts lets nothing glide on.
        constexpr double kTouchRest = 0.1;
        constexpr uint64 kIndexMask = (uint64(1) << 20) - 1;

        FUIElement* FocusableFrom(FUIElement* Element)
        {
            if (!Element || !Element->Document->Root->Style.Ink.bFocusable)
            {
                return nullptr;
            }
            while (Element && (Element->bText || !Element->Style.Ink.bFocusable))
            {
                Element = Element->Parent;
            }
            return Element;
        }

        FUIElement* FocusLeaf(FUIElement& Element)
        {
            FUIElement* Leaf = &Element;
            while (Leaf->FocusChild)
            {
                Leaf = Leaf->FocusChild;
            }
            return Leaf;
        }

        bool IsHidden(const FUIElement& Element)
        {
            return Element.bText || Element.Style.Box.Display == EUIDisplay::None || !Element.Style.Paint.bVisible;
        }

        enum class EFocusStop : uint8 { Yes, No, NothingInside };

        EFocusStop StopsFocus(const FUIElement& Element)
        {
            if (IsHidden(Element) || !Element.Style.Ink.bFocusable)
            {
                return EFocusStop::NothingInside;
            }
            return Element.Style.Paint.bTabStop ? EFocusStop::Yes : EFocusStop::No;
        }

        FUIElement* FirstStop(FUIElement& Element, bool bForward);

        FUIElement* FirstStopInside(FUIElement& Element, bool bForward)
        {
            for (FUIElement* Child = bForward ? Element.FirstChild : Element.LastChild; Child; Child = bForward ? Child->Next : Child->Prev)
            {
                FUIElement* Found = Child->bInternal ? nullptr : FirstStop(*Child, bForward);
                if (Found)
                {
                    return Found;
                }
            }
            return nullptr;
        }

        FUIElement* FirstStop(FUIElement& Element, bool bForward)
        {
            const EFocusStop Stop = StopsFocus(Element);
            return Stop == EFocusStop::Yes ? &Element : Stop == EFocusStop::No ? FirstStopInside(Element, bForward) : nullptr;
        }

        FUIElement* NextStop(FUIElement& From, bool bForward, bool bWrap = true)
        {
            FUIElement& Root = *From.Document->Root;
            if (bForward || &From == &Root)
            {
                if (FUIElement* Found = FirstStopInside(From, bForward))
                {
                    return Found;
                }
            }
            for (FUIElement* Element = &From; Element != &Root; Element = Element->Parent)
            {
                for (FUIElement* Sibling = bForward ? Element->Next : Element->Prev; Sibling; Sibling = bForward ? Sibling->Next : Sibling->Prev)
                {
                    FUIElement* Found = Sibling->bInternal ? nullptr : FirstStop(*Sibling, bForward);
                    if (Found)
                    {
                        return Found;
                    }
                }
            }
            if (!bWrap)
            {
                return nullptr;
            }
            return &From != &Root && StopsFocus(Root) == EFocusStop::Yes ? &Root : FirstStopInside(Root, bForward);
        }

        // Finds the stop that is closest in one direction, where being out of line counts far more than distance.
        void NearestStop(FUIElement& Inside, const FUIElement& From, EUISide Side, FUIElement*& Best, float& BestCost)
        {
            constexpr float kOffAxisCost = 10000.0f;
            for (FUIElement* Child = Inside.FirstChild; Child; Child = Child->Next)
            {
                if (Child == &From || Child->bInternal)
                {
                    continue;
                }
                const EFocusStop Stop = StopsFocus(*Child);
                if (Stop == EFocusStop::NothingInside)
                {
                    continue;
                }
                if (Stop == EFocusStop::Yes)
                {
                    const FVector2 A = From.Absolute;
                    const FVector2 AEnd = A + From.Box.BorderSize();
                    const FVector2 B = Child->Absolute;
                    const FVector2 BEnd = B + Child->Box.BorderSize();
                    const bool bVertical = Side == UITop || Side == UIBottom;
                    const float Ahead = Side == UITop ? A.y - BEnd.y : Side == UIBottom ? B.y - AEnd.y : Side == UIRight ? B.x - AEnd.x : A.x - BEnd.x;
                    const float Aside = bVertical ? Math::Max(B.x - AEnd.x, 0.0f) + Math::Max(A.x - BEnd.x, 0.0f) : Math::Max(B.y - AEnd.y, 0.0f) + Math::Max(A.y - BEnd.y, 0.0f);
                    const float Cost = Math::Trunc(Ahead) + kOffAxisCost * Math::Trunc(Aside);
                    if (Ahead >= 0.0f && Cost < BestCost)
                    {
                        Best = Child;
                        BestCost = Cost;
                    }
                }
                NearestStop(*Child, From, Side, Best, BestCost);
            }
        }
    }

    void FUIDocument::FillScreen()
    {
        Root->SetProperty("width", "100%");
        Root->SetProperty("height", "100%");
    }

    bool FUIDocument::IsDirty() const
    {
        return bStylesDirty || bOffsetsDirty || bPaintDirty || Root->bMatchDirty || Root->bComputeDirty || Root->bBelowStyleDirty
            || Root->bChildrenMatchDirty || Root->bChildrenComputeDirty || Root->bLayoutDirty;
    }

    FUIContext::FUIContext(FUIResources& InResources, uint32 InSlot) : Resources(InResources), Models(MakeUnique<FUIModels>(*this)), Slot(InSlot) {}

    FUIContext::~FUIContext()
    {
        while (!Documents.IsEmpty())
        {
            Unload(*Documents.Last());
        }
        ReleaseDestroyed();
    }

    // Pages

    FUIDocument* FUIContext::Load(FName Path, const FUILoadOptions& Options)
    {
        TVector<FUIDiagnostic>& Out = Options.Problems ? *Options.Problems : Problems;
        const TSharedPtr<const FUIMarkup> Markup = Resources.FindMarkup(Path, Out);
        return Markup ? LoadMarkup(Markup, Options) : nullptr;
    }

    FUIDocument* FUIContext::LoadMarkup(const TSharedPtr<const FUIMarkup>& Markup, const FUILoadOptions& Options)
    {
        TVector<FUIDiagnostic>& Out = Options.Problems ? *Options.Problems : Problems;
        FUIDocument& Document = *Documents.AddGetRef(MakeUnique<FUIDocument>(*this));
        Document.Path = Markup->Path;
        Document.Title = Markup->Title;
        for (const TSharedPtr<FUIModel>& Model : Options.Models)
        {
            Models->Add(Model, &Document);
        }
        Document.Unsaved = Options.Unsaved;
        for (const FName TemplatePath : Markup->Templates)
        {
            if (const TSharedPtr<const FUIMarkup> Template = Resources.FindMarkup(TemplatePath, Out))
            {
                Document.Templates.Add(Template);
                Document.Sources.Append(Template->Styles.GetData(), Template->Styles.Num());
            }
        }
        Document.Sources.Append(Markup->Styles.GetData(), Markup->Styles.Num());
        GatherSheets(Document, Out);

        Document.Root = Create(Resources.Names.Body);
        Document.Root->Document = &Document;
        Document.Root->bOwnStack = true;
        Document.Root->Written = { Markup->Path, Markup->Body.From, Markup->Body.To, Markup->Body.Line };
        for (const FUIAttribute& Entry : Markup->Body.Attributes)
        {
            Document.Root->SetAttribute(Entry.Name, Entry.Value);
        }
        if (!Document.Root->Inline.ContainsByPredicate([](const FUIPropertyDecl& Decl) { return Decl.Prop == EUIProp::Position; }))
        {
            Document.Root->SetProperty(EUIProp::Position, FUIValue::MakeKeyword(int32(EUIPosition::Absolute)));
        }
        Models->Attach(*Document.Root, Markup->Body, Markup);
        FUIElement* Inside = Document.Root;
        if (const FString* Name = Markup->Body.FindAttribute(Resources.Names.Template))
        {
            Inside = BuildTemplate(*Document.Root, FName(*Name));
        }
        BuildChildren(*Inside, Markup->Body, Markup);
        // Problems that turn up while building belong to whoever asked for the page.
        if (Options.Problems)
        {
            Out.Append(Problems.GetData(), Problems.Num());
            Problems.Reset();
        }

        FUIElementEvent Event;
        Event.Id = EUIEvent::Load;
        Dispatch(*Document.Root, Event);
        return &Document;
    }

    void FUIContext::GatherSheets(FUIDocument& Document, TVector<FUIDiagnostic>& Out)
    {
        Document.Sheets.Reset();
        if (!Resources.BaseSheet.IsNone())
        {
            if (TSharedPtr<const FUIStyleSheet> Sheet = Resources.FindSheet(Resources.BaseSheet, Out))
            {
                Document.Sheets.Add(std::move(Sheet));
            }
        }
        for (const FUIStyleSource& Source : Document.Sources)
        {
            const TSharedPtr<const FUIStyleSheet>* Unsaved = Algo::FindIf(Document.Unsaved, [&](const TSharedPtr<const FUIStyleSheet>& Entry) { return Entry->Path == Source.Path; });
            if (TSharedPtr<const FUIStyleSheet> Sheet = Source.Sheet ? Source.Sheet : Unsaved != Document.Unsaved.end() ? *Unsaved : Resources.FindSheet(Source.Path, Out))
            {
                Document.Sheets.Add(std::move(Sheet));
            }
        }
        for (const TSharedPtr<const FUIStyleSheet>& Sheet : Document.Sheets)
        {
            for (const FUIFontFace& Face : Sheet->FontFaces)
            {
                Resources.Fonts.Load(Face, Out);
            }
        }
        Document.bStylesDirty = true;
    }

    void FUIContext::NoteSurface(FStringView What) const
    {
        for (int32 Index = 0; Trace && Index < Documents.Num(); ++Index)
        {
            Trace->Changed(*Documents[Index]->Root, EUIChange::Surface, What);
        }
    }

    void FUIContext::ReloadStyles()
    {
        NoteSurface("styles read again");
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            GatherSheets(*Document, Problems);
        }
    }

    void FUIContext::Unload(FUIDocument& Document)
    {
        FUIElementEvent Event;
        Event.Id = EUIEvent::Unload;
        Dispatch(*Document.Root, Event);
        Hide(Document);
        Destroy(*Document.Root);
        Models->RemoveModelsOf(Document);
        const int32 Index = Documents.IndexOfByPredicate([&](const TUniquePtr<FUIDocument>& Entry) { return Entry.Get() == &Document; });
        // Elements still waiting to be freed point at their page.
        Unloaded.Add(std::move(Documents[Index]));
        Documents.RemoveAt(Index);
        ++Generation;
        if (DispatchDepth == 0)
        {
            ReleaseDestroyed();
        }
    }

    void FUIContext::Show(FUIDocument& Document, bool bModal, bool bFocus)
    {
        const uint64 Handle = Document.Root->Handle;
        Document.bVisible = true;
        Document.bModal = bModal;
        Document.bPaintDirty = true;
        Document.Root->Note(EUIChange::Surface, "shown");
        RequestUpdate();
        if (bFocus)
        {
            // Whether something can take the focus is part of its style.
            UpdateDocument(Document);
            FUIElement* Target = Document.Root;
            Document.Root->ForEachBelow([&](FUIElement& Element)
            {
                if (Target == Document.Root && Element.FindAttribute(Resources.Names.Autofocus) && StopsFocus(Element) == EFocusStop::Yes && Element.IsShown())
                {
                    Target = &Element;
                }
            });
            Focus(*Target, true);
        }
        if (FUIElement* Root = Resolve(Handle))
        {
            FUIElementEvent Event;
            Event.Id = EUIEvent::Show;
            Dispatch(*Root, Event);
        }
    }

    void FUIContext::Hide(FUIDocument& Document)
    {
        if (!Document.bVisible)
        {
            return;
        }
        const uint64 Handle = Document.Root->Handle;
        Document.bVisible = false;
        Document.Root->Note(EUIChange::Surface, "hidden");
        ++Generation;
        FUIElementEvent Event;
        Event.Id = EUIEvent::Hide;
        Dispatch(*Document.Root, Event);

        FocusHistory.Remove(Handle);
        if (Focused && Focused->Document == &Document)
        {
            // A hidden modal page no longer holds on to the focus.
            Document.bModal = false;
            FUIDocument* Previous = FocusHistory.IsEmpty() ? nullptr : ResolveDocument(FocusHistory.Last());
            if (!Previous || !Focus(*FocusLeaf(*Previous->Root)))
            {
                FChain Chain;
                GatherChain(Focused, Chain);
                Focused = nullptr;
                Event = FUIElementEvent();
                Event.Id = EUIEvent::Blur;
                SendDifference(Chain, {}, Event);
            }
        }
        if (bMouseInside)
        {
            UpdateHover(Mouse, 0);
        }
    }

    void FUIContext::PullToFront(FUIDocument& Document)
    {
        const int32 Index = Documents.IndexOfByPredicate([&](const TUniquePtr<FUIDocument>& Entry) { return Entry.Get() == &Document; });
        if (Index != Documents.Num() - 1)
        {
            TUniquePtr<FUIDocument> Moved = std::move(Documents[Index]);
            Documents.RemoveAt(Index);
            Documents.Add(std::move(Moved));
            Document.bPaintDirty = true;
            ++Generation;
        }
    }

    FUIDocument* FUIContext::ResolveDocument(uint64 Handle) const
    {
        FUIElement* Element = Resolve(Handle);
        return Element && Element->Document && Element->Document->Root == Element ? Element->Document : nullptr;
    }

    void FUIContext::GatherVisible(TVector<FUIDocument*>& Out) const
    {
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            if (Document->bVisible)
            {
                Out.Add(Document.Get());
            }
        }
        Algo::StableSort(Out, [](const FUIDocument* A, const FUIDocument* B) { return A->Root->Style.Paint.ZIndex < B->Root->Style.Paint.ZIndex; });
    }

    // Elements

    FUIElement* FUIContext::Create(FName Tag)
    {
        FUIElement* Element = Memory::New<FUIElement>(*this, Tag);
        FScopeLock Guard(Lock);
        if (FreeSlots.IsEmpty())
        {
            FreeSlots.Add(uint32(Slots.Num()));
            Slots.AddDefaultedGetRef();
        }
        const uint32 Index = FreeSlots.Last();
        FreeSlots.Pop();
        LUMINA_ASSERT(Index <= kIndexMask);
        Slots[int32(Index)].Element = Element;
        Element->Handle = uint64(Slot) << kSlotShift | uint64(Index) << 32 | Slots[int32(Index)].Generation;
        return Element;
    }

    FUIElement* FUIContext::CreateChild(FUIElement& Parent, FName Tag, bool bInternal)
    {
        FUIElement* Child = Create(Tag);
        Child->bInternal = bInternal;
        Parent.InsertChild(Child);
        AddControl(*Child);
        if (Child->Control)
        {
            Child->Control->Finish();
        }
        return Child;
    }

    FUIElement* FUIContext::Resolve(uint64 Handle) const
    {
        const int32 Index = int32(Handle >> 32 & kIndexMask);
        return Slots.IsValidIndex(Index) && Slots[Index].Generation == uint32(Handle) ? Slots[Index].Element : nullptr;
    }

    void FUIContext::Destroy(FUIElement& Element)
    {
        Element.ForEachBelow([&](FUIElement& Below) { Forget(Below); });
        Element.Remove();
        FScopeLock Guard(Lock);
        Element.ForEachBelow([&](FUIElement& Below)
        {
            const int32 Index = int32(Below.Handle >> 32 & kIndexMask);
            FSlot& Freed = Slots[Index];
            Freed.Element = nullptr;
            // Zero would make the very first handle invalid.
            Freed.Generation = Math::Max(Freed.Generation + 1, 1u);
            FreeSlots.Add(uint32(Index));
        });
        Destroyed.Add(&Element);
    }

    void FUIContext::Move(FUIElement& Element, FUIElement& Parent, FUIElement* Before)
    {
        FUIDocument* From = Element.Document;
        const bool bLeadsToFocus = Element.Parent == &Parent && Parent.FocusChild == &Element;
        Element.Remove();
        if (From != Parent.Document)
        {
            FScopeLock Guard(Lock);
            Element.ForEachBelow([&](FUIElement& Below)
            {
                if (Below.Animation)
                {
                    From->Animated.Remove(&Below);
                    Parent.Document->Animated.Add(&Below);
                }
                if (Below.Control)
                {
                    From->Controls.Remove(&Below);
                    Parent.Document->Controls.Add(&Below);
                }
                if (From->OnTop.Remove(&Below) > 0)
                {
                    Parent.Document->OnTop.Add(&Below);
                }
            });
        }
        Parent.InsertChild(&Element, Before);
        Parent.FocusChild = bLeadsToFocus ? &Element : Parent.FocusChild;
        RequestUpdate();
    }

    void FUIContext::Forget(FUIElement& Element)
    {
        if (Element.bHasBinding)
        {
            Models->Detach(Element);
        }
        if (Element.bHasListeners)
        {
            for (const FListenerEntry& Entry : Listeners[Element.Handle])
            {
                ListenerOwners.Remove(Entry.Id);
            }
            Listeners.Remove(Element.Handle);
        }
        if (Element.Animation)
        {
            Element.Document->Animated.Remove(&Element);
        }
        if (Element.Control)
        {
            Element.Document->Controls.Remove(&Element);
        }
        if (Element.bOnTop)
        {
            Element.Document->OnTop.Remove(&Element);
            FUIPopup::Of(Element).Detach();
        }
        Hovered = Hovered == &Element ? nullptr : Hovered;
        Focused = Focused == &Element ? nullptr : Focused;
        Pressed = Pressed == &Element ? nullptr : Pressed;
        DragHovered = DragHovered == &Element ? nullptr : DragHovered;
        DragClone = DragClone == &Element ? nullptr : DragClone;
        if (Dragging == &Element)
        {
            Dragging = DragHovered = nullptr;
            DragChain.Reset();
        }
        if (Scroll.Target == &Element)
        {
            Scroll = FScroll();
        }
        FocusHistory.Remove(Element.Handle);
    }

    void FUIContext::ReleaseDestroyed()
    {
        while (!Destroyed.IsEmpty())
        {
            FUIElement* Element = Destroyed.Last();
            Destroyed.Pop();
            Memory::Delete(Element);
        }
        Unloaded.Reset();
    }

    FUIElement* FUIContext::Build(FUIElement& Parent, const FUIMarkupNode& Node, const TSharedPtr<const FUIMarkup>& Owner, FUIElement* Before)
    {
        FUIElement* Inside = Parent.Control ? Parent.Control->ParentOf(Node) : &Parent;
        if (!Inside)
        {
            return nullptr;
        }
        if (Node.Tag == Resources.Names.Template)
        {
            const FString* Name = Node.FindAttribute(Resources.Names.Src);
            BuildChildren(*BuildTemplate(*Inside, Name ? FName(*Name) : FName()), Node, Owner);
            return nullptr;
        }

        FUIElement* Element = Create(Node.Tag);
        if (Node.Tag.IsNone())
        {
            Element->bText = true;
            Element->bMatchDirty = Element->bComputeDirty = Element->bBelowStyleDirty = false;
            Element->Text = Node.Text;
            Inside->InsertChild(Element, Before);
            if (Node.bBound)
            {
                Models->AttachText(*Element);
            }
            return Element;
        }
        Element->Document = Inside->Document;
        if (!Owner->bFragment)
        {
            Element->Written = { Owner->Path, Node.From, Node.To, Node.Line };
        }
        for (const FUIAttribute& Entry : Node.Attributes)
        {
            Element->SetAttribute(Entry.Name, Entry.Value);
        }
        Inside->InsertChild(Element, Before);
        if (Node.bBound && !Models->Attach(*Element, Node, Owner))
        {
            return Element;
        }
        AddControl(*Element);
        BuildChildren(*Element, Node, Owner);
        if (Element->Control)
        {
            Element->Control->Finish();
        }
        return Element;
    }

    void FUIContext::AddControl(FUIElement& Element)
    {
        Element.Control = Element.bText ? nullptr : FUIControl::Make(Element);
        if (Element.Control)
        {
            {
                FScopeLock Guard(Lock);
                Element.Document->Controls.Add(&Element);
            }
            Element.Control->Begin();
        }
    }

    void FUIContext::BuildChildren(FUIElement& Parent, const FUIMarkupNode& Node, const TSharedPtr<const FUIMarkup>& Owner)
    {
        for (const FUIMarkupNode& Child : Node.Children)
        {
            Build(Parent, Child, Owner);
        }
    }

    FUIElement* FUIContext::BuildTemplate(FUIElement& Parent, FName Name)
    {
        for (const TSharedPtr<const FUIMarkup>& Template : Parent.Document->Templates)
        {
            if (Template->TemplateName == Name)
            {
                BuildChildren(Parent, Template->Body, Template);
                FUIElement* Content = Template->TemplateContent.IsNone() ? nullptr : Parent.FindById(Template->TemplateContent);
                return Content ? Content : &Parent;
            }
        }
        Parent.Report(true, Format("Template '{}' is not linked by {}", Name, Parent.Document->Path));
        return &Parent;
    }

    FUIElement* FUIContext::Clone(const FUIElement& Element, FUIElement& Parent, bool bInternal, FUIElement* Before)
    {
        FUIElement* Copy = Create(Element.Tag);
        Copy->bText = Element.bText;
        Copy->bInternal = bInternal;
        Copy->Text = Element.Text;
        Copy->Document = Parent.Document;
        Copy->Written = Element.Written;
        for (const FUIAttribute& Entry : Element.Attributes)
        {
            Copy->SetAttribute(Entry.Name, Entry.Value);
        }
        Copy->Classes = Element.Classes;
        Copy->Inline = Element.Inline;
        Parent.InsertChild(Copy, Before);
        AddControl(*Copy);
        for (const FUIElement* Child = Element.FirstChild; Child; Child = Child->Next)
        {
            if (!Child->bInternal)
            {
                Clone(*Child, *Copy);
            }
        }
        if (Copy->Control)
        {
            Copy->Control->Finish();
        }
        return Copy;
    }

    // Frame

    void FUIContext::Resize(FVector2 InSize, float InDpRatio)
    {
        if (Size == InSize && DpRatio == InDpRatio)
        {
            return;
        }
        Size = InSize;
        DpRatio = InDpRatio;
        NoteSurface("another size");
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            Document->bStylesDirty = true;
            Document->Root->bLayoutDirty = true;
            for (FUIElement* Element : Document->OnTop)
            {
                Element->DirtyLayout();
            }
        }
        RequestUpdate();
    }

    void FUIContext::SetTheme(FName Name, bool bOn)
    {
        if (Themes.Contains(Name) == bOn)
        {
            return;
        }
        if (bOn)
        {
            Themes.Add(Name);
        }
        else
        {
            Themes.Remove(Name);
        }
        NoteSurface("theme");
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            Document->bStylesDirty = true;
        }
        RequestUpdate();
    }

    bool FUIContext::NeedsUpdate(double AtTime) const
    {
        return AtTime >= NextUpdate || !Queued.IsEmpty() || Models->IsDirty()
            || Algo::AnyOf(Documents, [](const TUniquePtr<FUIDocument>& Document) { return Document->bVisible && Document->IsDirty(); });
    }

    void FUIContext::Update(double InTime)
    {
        Time = InTime;
        NextUpdate = TNumericLimits<double>::Max();
        UpdateModels();
        AdvanceScroll();
        UpdateDocuments();
        if (bMouseInside)
        {
            UpdateHover(Mouse, 0);
        }
        UpdateTip();
        FlushQueue();
        // Whatever the listeners changed shows in this same frame.
        UpdateModels();
        UpdateDocuments();
        for (int32 Pass = 0; Pass < kWindowPasses && Models->MoveWindows(); ++Pass)
        {
            UpdateModels();
            UpdateDocuments();
        }
    }

    void FUIContext::UpdateModels()
    {
        const FUIStepTimer Timer(Trace.Get(), EUIStep::Models);
        Models->Update();
    }

    void FUIContext::UpdateDocuments()
    {
        TVector<FUIDocument*, 8> Dirty;
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            if (!Document->bVisible)
            {
                continue;
            }
            if (!Document->Animated.IsEmpty())
            {
                UIAnimation::Advance(*Document);
            }
            for (int32 Index = 0; Index < Document->Controls.Num(); ++Index)
            {
                Document->Controls[Index]->Control->Tick();
            }
            if (Document->IsDirty())
            {
                Dirty.Add(Document.Get());
            }
        }
        if (Dirty.IsEmpty())
        {
            return;
        }
        const auto PrepareAll = [&] { Jobs::ParallelForOrSerial(uint32(Dirty.Num()), 2, [&](uint32 Index) { PrepareDocument(*Dirty[int32(Index)]); }); };
        PrepareAll();
        if (!AwaitingImages.IsEmpty())
        {
            DeliverImages();
            PrepareAll();
        }
        ++Generation;
        if (Algo::AnyOf(Dirty, [](const FUIDocument* Document) { return !Document->Animated.IsEmpty(); }))
        {
            RequestUpdate();
        }
    }

    void FUIContext::UpdateDocument(FUIDocument& Document)
    {
        Models->Update();
        PrepareDocument(Document);
        if (!AwaitingImages.IsEmpty())
        {
            DeliverImages();
            PrepareDocument(Document);
        }
        for (int32 Pass = 0; Pass < kWindowPasses && Models->MoveWindows(); ++Pass)
        {
            Models->Update();
            PrepareDocument(Document);
        }
    }

    const FUIImage* FUIContext::FindImage(FUIElement& For, FName Path)
    {
        const FUIImage* Image = Resources.FindImage(Path);
        if (!Image)
        {
            FScopeLock Guard(Lock);
            AwaitingImages.AddUnique(For.Handle);
        }
        return Image;
    }

    void FUIContext::ImagesChanged()
    {
        NoteSurface("pictures changed");
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            Document->Root->ForEachBelow([](FUIElement& Element)
            {
                Element.DirtyLayout();
                Element.DirtyPaint();
            });
        }
    }

    void FUIContext::PaintAgain()
    {
        NoteSurface("letters made again");
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            Document->Root->ForEachBelow([](FUIElement& Element) { Element.DirtyPaint(); });
        }
    }

    bool FUIContext::LoadMissingImages()
    {
        if (AwaitingImages.IsEmpty())
        {
            return false;
        }
        DeliverImages();
        for (const TUniquePtr<FUIDocument>& Document : Documents)
        {
            if (Document->bVisible && Document->IsDirty())
            {
                PrepareDocument(*Document);
            }
        }
        return true;
    }

    void FUIContext::DeliverImages()
    {
        Resources.LoadWantedImages();
        for (const uint64 Handle : AwaitingImages)
        {
            if (FUIElement* Element = Resolve(Handle))
            {
                Element->DirtyLayout();
                Element->DirtyPaint();
            }
        }
        AwaitingImages.Reset();
    }

    void FUIContext::PrepareDocument(FUIDocument& Document)
    {
        {
            const FUIStepTimer Timer(Trace.Get(), EUIStep::Style);
            UIStylePass::Run(Document);
        }
        {
            const FUIStepTimer Timer(Trace.Get(), EUIStep::Layout);
            UILayout::Run(Document);
        }
        if (Document.bOffsetsDirty)
        {
            const FUIStepTimer Timer(Trace.Get(), EUIStep::Placement);
            UIPlacement::Run(Document);
        }
    }

    // Events

    uint64 FUIContext::Listen(FUIElement& Element, EUIEvent Event, FListener Handler, bool bCapture, FName CustomName)
    {
        const uint64 Id = uint64(Slot) << kSlotShift | NextListener++;
        Listeners.FindOrAdd(Element.Handle).Add({ Id, Event, bCapture, Event == EUIEvent::Custom ? CustomName : FName(), MakeShared<FListener>(std::move(Handler)) });
        ListenerOwners[Id] = Element.Handle;
        Element.bHasListeners = true;
        return Id;
    }

    void FUIContext::Unlisten(uint64 Listener)
    {
        const uint64* Owner = ListenerOwners.Find(Listener);
        if (!Owner)
        {
            return;
        }
        TVector<FListenerEntry>& Entries = Listeners[*Owner];
        Entries.RemoveAll([&](const FListenerEntry& Entry) { return Entry.Id == Listener; });
        if (Entries.IsEmpty())
        {
            Listeners.Remove(*Owner);
            if (FUIElement* Element = Resolve(*Owner))
            {
                Element->bHasListeners = false;
            }
        }
        ListenerOwners.Remove(Listener);
    }

    void FUIContext::GatherListeners(const FUIElement& Element, TVector<FListening>& Out) const
    {
        const TVector<FListenerEntry>* Entries = Element.bHasListeners ? Listeners.Find(Element.Handle) : nullptr;
        for (int32 Index = 0; Entries && Index < Entries->Num(); ++Index)
        {
            const FListenerEntry& Entry = (*Entries)[Index];
            Out.Add({ Entry.Event == EUIEvent::Custom ? Entry.Name : FName(UIEvents::NameOf(Entry.Event)), Entry.bCapture });
        }
    }

    void FUIContext::Watch(bool bOn)
    {
        if (bOn != (Trace != nullptr))
        {
            Trace = bOn ? MakeUnique<FUITrace>() : nullptr;
        }
    }

    bool FUIContext::Dispatch(FUIElement& Target, FUIElementEvent& Event)
    {
        const uint64 Traced = Trace ? Trace->Sent(Target, Event, Time) : 0;
        int32 NumHeard = 0;
        struct FCall
        {
            uint64                Element = 0;
            uint64                Id = 0;
            EUIPhase              Phase = EUIPhase::Target;
            TSharedPtr<FListener> Handler;
        };

        FChain Chain;
        GatherChain(&Target, Chain);
        TVector<FCall, 8> Calls;
        const auto Collect = [&](int32 Level, EUIPhase Phase)
        {
            const FUIElement* Element = Resolve(Chain[Level]);
            if (!Element->bHasListeners)
            {
                return;
            }
            for (const FListenerEntry& Entry : Listeners[Chain[Level]])
            {
                if (Entry.Event == Event.Id && Entry.Name == Event.Name && (Phase == EUIPhase::Target || Entry.bCapture == (Phase == EUIPhase::Capture)))
                {
                    Calls.Add({ Chain[Level], Entry.Id, Phase, Entry.Handler });
                }
            }
        };
        for (int32 Level = Chain.Num() - 1; Level > 0; --Level)
        {
            Collect(Level, EUIPhase::Capture);
        }
        Collect(0, EUIPhase::Target);
        const bool bBubbles = UIEvents::Bubbles(Event.Id);
        for (int32 Level = 1; bBubbles && Level < Chain.Num(); ++Level)
        {
            Collect(Level, EUIPhase::Bubble);
        }

        ++DispatchDepth;
        const FUIElementEvent* PreviousSubmit = std::exchange(Submitting, Event.Id == EUIEvent::Submit ? &Event : Submitting);
        Event.Target = &Target;
        uint64 Previous = 0;
        bool bActed = false;
        const auto ActFirst = [&]
        {
            FUIElement* Element = Resolve(Chain[0]);
            if (!bActed && !Event.bStoppedNow && Element && Element->Control && Element->Control->ActsFirst(Event.Id))
            {
                bActed = true;
                Event.Current = Element;
                Event.Phase = EUIPhase::Target;
                Element->Control->OnEvent(Event);
            }
        };
        for (const FCall& Call : Calls)
        {
            if (Call.Phase == EUIPhase::Bubble)
            {
                ActFirst();
            }
            if (Event.bStoppedNow || (Event.bStopped && Call.Element != Previous))
            {
                break;
            }
            Previous = Call.Element;
            Event.Current = Resolve(Call.Element);
            Event.Phase = Call.Phase;
            if (Event.Current && ListenerOwners.Contains(Call.Id))
            {
                (*Call.Handler)(Event);
                ++NumHeard;
            }
        }
        ActFirst();
        for (int32 Level = 0; Level < (bBubbles ? Chain.Num() : 1) && !Event.bStopped; ++Level)
        {
            Event.Current = Resolve(Chain[Level]);
            Event.Phase = Level == 0 ? EUIPhase::Target : EUIPhase::Bubble;
            if (Event.Current)
            {
                DefaultAction(*Event.Current, Event, Level > 0 || !bActed);
            }
        }
        Submitting = PreviousSubmit;
        if (Trace && Traced != 0)
        {
            Trace->Heard(Traced, NumHeard, Event.bStopped || Event.bStoppedNow);
        }
        if (--DispatchDepth == 0)
        {
            ReleaseDestroyed();
        }
        return !Event.bStopped;
    }

    const FString* FUIContext::FindSubmitted(const FUIElement& Form, FName Field) const
    {
        return Submitting && Submitting->Target == &Form ? Submitting->FindValue(Field) : nullptr;
    }

    void FUIContext::Queue(FUIElement& Target, FUIElementEvent Event)
    {
        FScopeLock Guard(Lock);
        if (!Queued.ContainsByPredicate([&](const FQueuedEvent& Other) { return Other.Target == Target.Handle && Other.Event.Id == Event.Id && Other.Event.Text == Event.Text; }))
        {
            Queued.Add({ Target.Handle, std::move(Event) });
        }
    }

    void FUIContext::FlushQueue()
    {
        TVector<FQueuedEvent> Ready;
        std::swap(Ready, Queued);
        for (FQueuedEvent& Entry : Ready)
        {
            if (FUIElement* Target = Resolve(Entry.Target))
            {
                Dispatch(*Target, Entry.Event);
            }
        }
    }

    void FUIContext::DefaultAction(FUIElement& Element, FUIElementEvent& Event, bool bWithControl)
    {
        const uint64 Handle = Element.Handle;
        if (Element.Control && bWithControl)
        {
            Element.Control->OnEvent(Event);
            if (Event.bStopped || Resolve(Handle) != &Element)
            {
                return;
            }
        }
        if (Event.Id == EUIEvent::MouseDown && Event.Button == 0 && !Element.bText && Element.Contains(Event.Mouse))
        {
            Element.SetPseudo(EUIPseudo::Active, true);
        }
        if (Event.Phase == EUIPhase::Target)
        {
            switch (Event.Id)
            {
            case EUIEvent::MouseOver:
            case EUIEvent::MouseOut:
                Element.SetPseudo(EUIPseudo::Hover, Event.Id == EUIEvent::MouseOver);
                break;
            case EUIEvent::Focus:
            case EUIEvent::Blur:
                Element.SetPseudo(EUIPseudo::Focus, Event.Id == EUIEvent::Focus);
                Element.SetPseudo(EUIPseudo::FocusVisible, Event.Id == EUIEvent::Focus && Event.bFocusVisible);
                break;
            default:
                break;
            }
        }
        if (Event.Id == EUIEvent::KeyDown && Element.Document && Element.Document->Root == &Element)
        {
            DocumentAction(*Element.Document, Event);
        }
    }

    void FUIContext::DocumentAction(FUIDocument& Document, FUIElementEvent& Event)
    {
        FUIElement* Next = nullptr;
        switch (Event.Key)
        {
        case EKey::Tab:
            Next = NextStop(*Event.Target, !Event.Has(UIShiftKey));
            break;
        case EKey::Up:
        case EKey::Right:
        case EKey::Down:
        case EKey::Left:
        {
            const EUISide Side = Event.Key == EKey::Up ? UITop : Event.Key == EKey::Right ? UIRight : Event.Key == EKey::Down ? UIBottom : UILeft;
            FUIElement* From = FocusLeaf(*Document.Root);
            while (From != Document.Root && StopsFocus(*From) != EFocusStop::Yes)
            {
                From = From->Parent;
            }
            Next = NavigateFrom(*From, Side);
            break;
        }
        case EKey::Enter:
        case EKey::KPEnter:
        case EKey::Space:
        {
            FUIElement* Leaf = FocusLeaf(*Document.Root);
            if (Leaf->Style.Paint.bTabStop)
            {
                Click(*Leaf);
                Event.Stop();
            }
            break;
        }
        default:
            break;
        }
        if (Next && Focus(*Next, true))
        {
            Next->ScrollIntoView();
            Event.Stop();
        }
    }

    FUIElement* FUIContext::NavigateFrom(FUIElement& From, EUISide Side)
    {
        const FUIPaintStyle& Style = From.Style.Paint;
        const bool bSideways = Side == UILeft || Side == UIRight;
        switch (Style.Nav[Side])
        {
        case EUINavigation::None:       return nullptr;
        case EUINavigation::Auto:       break;
        case EUINavigation::Horizontal: if (!bSideways) { return nullptr; } break;
        case EUINavigation::Vertical:   if (bSideways) { return nullptr; } break;
        case EUINavigation::TreeOrder:  return NextStop(From, Side == UIBottom || Side == UIRight, false);
        case EUINavigation::Target:
        {
            const FStringView Target(*Style.NavTarget[Side]);
            FUIElement* Found = Target.StartsWith("#") ? From.Document->Root->FindById(FName(Target.RightChop(1))) : nullptr;
            if (!Found)
            {
                Problems.Add({ false, Format("Trying to navigate to '{}', but there is no such element", Target) });
            }
            return Found;
        }
        }
        if (!From.Parent)
        {
            return NextStop(From, Side == UIBottom || Side == UIRight);
        }
        FUIElement* Inside = From.Parent;
        while (Inside->Parent && !Inside->Style.Box.IsScrollContainer())
        {
            Inside = Inside->Parent;
        }
        FUIElement* Best = nullptr;
        float Cost = TNumericLimits<float>::Max();
        NearestStop(*Inside, From, Side, Best, Cost);
        return Best;
    }

    // Focus

    void FUIContext::GatherChain(FUIElement* Element, FChain& Out) const
    {
        for (; Element; Element = Element->Parent)
        {
            Out.Add(Element->Handle);
        }
    }

    void FUIContext::SendDifference(const FChain& From, const FChain& Without, const FUIElementEvent& Event)
    {
        for (const uint64 Handle : From)
        {
            FUIElement* Element = Without.Contains(Handle) ? nullptr : Resolve(Handle);
            if (Element)
            {
                FUIElementEvent Copy = Event;
                Dispatch(*Element, Copy);
            }
        }
    }

    bool FUIContext::Focus(FUIElement& Element, bool bVisible)
    {
        FUIDocument* Page = Element.Document;
        if (!Page || Element.bText || !Element.Style.Ink.bFocusable || (Focused && Focused->Document != Page && Focused->Document->bModal && !Page->bModal))
        {
            return false;
        }
        const uint64 Handle = Element.Handle;
        FChain Before;
        FChain After;
        GatherChain(Focused, Before);
        GatherChain(&Element, After);
        const FUIDocument* OldPage = Focused ? Focused->Document : nullptr;

        FUIElementEvent Event;
        Event.Id = EUIEvent::Blur;
        SendDifference(Before, After, Event);
        Event.Id = EUIEvent::Focus;
        Event.bFocusVisible = bVisible;
        SendDifference(After, Before, Event);
        if (Resolve(Handle) != &Element)
        {
            return false;
        }
        Focused = &Element;
        if (Page->Root->Style.Paint.bZIndexAuto)
        {
            PullToFront(*Page);
        }
        if (OldPage != Page)
        {
            FocusHistory.Remove(Page->Root->Handle);
            FocusHistory.Add(Page->Root->Handle);
        }
        Element.FocusChild = nullptr;
        for (FUIElement* Child = &Element; Child->Parent; Child = Child->Parent)
        {
            Child->Parent->FocusChild = Child;
        }
        return true;
    }

    void FUIContext::Blur(FUIElement& Element)
    {
        if (Focused == &Element && Element.Parent)
        {
            Focus(*Element.Parent);
        }
        else if (Element.Parent && Element.Parent->FocusChild == &Element)
        {
            Element.Parent->FocusChild = nullptr;
        }
    }

    void FUIContext::Click(FUIElement& Element)
    {
        FUIElementEvent Event = MouseEvent(EUIEvent::Click, 0, 0);
        Dispatch(Element, Event);
    }

    // Input

    FUIElementEvent FUIContext::MouseEvent(EUIEvent Id, uint8 Modifiers, int32 Button) const
    {
        FUIElementEvent Event;
        Event.Id = Id;
        Event.Modifiers = Modifiers;
        Event.Button = int8(Button);
        Event.Mouse = Mouse;
        Event.Dragged = Dragging;
        return Event;
    }

    FUIElement* FUIContext::ElementAt(FVector2 Point, TSpan<const FUIElement* const> Ignore)
    {
        TVector<FUIDocument*> Visible;
        GatherVisible(Visible);
        const FUIDocument* Modal = Focused && Focused->Document->bModal ? Focused->Document : nullptr;
        for (int32 Index = Visible.Num() - 1; Index >= 0; --Index)
        {
            FUIDocument& Document = *Visible[Index];
            if ((Modal && Modal != &Document) || !Document.Styles)
            {
                continue;
            }
            if (FUIElement* Found = UIPlacement::ElementAt(*Document.Root, Point, Ignore))
            {
                return Found;
            }
        }
        return nullptr;
    }

    bool FUIContext::IsTarget(const FUIElement& Element) const
    {
        if (Element.Control && !Element.bInternal && !Element.bOnTop)
        {
            return Element.Style.Ink.bFocusable;
        }
        const TVector<FListenerEntry>* Entries = Element.bHasListeners ? Listeners.Find(Element.Handle) : nullptr;
        return Entries && Algo::AnyOf(*Entries, [](const FListenerEntry& Entry)
        {
            return Entry.Event == EUIEvent::Click || Entry.Event == EUIEvent::MouseDown || Entry.Event == EUIEvent::DragStart;
        });
    }

    bool FUIContext::IsOverTarget() const
    {
        for (const FUIElement* Element = Hovered; Element; Element = Element->Parent)
        {
            if (IsTarget(*Element))
            {
                return true;
            }
        }
        return false;
    }

    void FUIContext::GatherTargets(FUIElement& Inside, TVector<FUIElement*>& Out) const
    {
        for (FUIElement* Child = Inside.FirstChild; Child; Child = Child->Next)
        {
            if (IsHidden(*Child))
            {
                continue;
            }
            const FVector2 Extent = Child->Box.BorderSize();
            if (Extent.x > 0.0f && Extent.y > 0.0f && Child->Style.Ink.bPointerEvents && IsTarget(*Child))
            {
                Out.Add(Child);
            }
            GatherTargets(*Child, Out);
        }
    }

    void FUIContext::RankBeside(FVector2 Middle, FVector2 Half, EUISide Side, TSpan<FUIElement* const> Among, FRanked& Out)
    {
        constexpr float kAsideCost = 3.0f;
        const bool bVertical = Side == UITop || Side == UIBottom;
        const float Way = Side == UITop || Side == UILeft ? -1.0f : 1.0f;
        for (FUIElement* Target : Among)
        {
            const FVector2 Between = Target->MiddleOnPage() - Middle;
            const FVector2 Apart = Math::Abs(Between) - Half - Target->Box.BorderSize() * 0.5f;
            const float Along = (bVertical ? Between.y : Between.x) * Way;
            const float Ahead = bVertical ? Apart.y : Apart.x;
            const float Aside = bVertical ? Apart.x : Apart.y;
            // A shared or a tilted edge may overlap a little.
            if (Along > 0.0f && Ahead > -8.0f)
            {
                Out.Add({ Math::Max(Ahead, 0.0f) + kAsideCost * Math::Max(Aside, 0.0f) + 0.1f * Math::Abs(bVertical ? Between.x : Between.y), Target });
            }
        }
        Algo::Sort(Out, [](const TPair<float, FUIElement*>& A, const TPair<float, FUIElement*>& B) { return A.Key < B.Key; });
    }

    TOptional<FVector2> FUIContext::FindTarget(EUISide Side)
    {
        FVector2 Middle = Mouse;
        FVector2 Half(0.0f);
        for (const FUIElement* Element = Hovered; Element; Element = Element->Parent)
        {
            // Something as large as a map is a place to move about in and not a stop to leave.
            const FVector2 Extent = Element->Box.BorderSize();
            if (IsTarget(*Element) && Extent.x < Size.x * 0.4f && Extent.y < Size.y * 0.4f)
            {
                Middle = Element->MiddleOnPage();
                Half = Extent * 0.5f;
                break;
            }
        }

        TVector<FUIDocument*> Visible;
        GatherVisible(Visible);
        const FUIDocument* Modal = Focused && Focused->Document->bModal ? Focused->Document : nullptr;
        FRanked Ranked;
        TVector<FUIElement*> Targets;
        for (FUIDocument* Document : Visible)
        {
            if (!Document->Styles || (Modal && Modal != Document))
            {
                continue;
            }
            GatherTargets(*Document->Root, Targets);
        }
        RankBeside(Middle, Half, Side, Targets, Ranked);
        for (const TPair<float, FUIElement*>& Entry : Ranked)
        {
            FUIElement* Target = Entry.Value;
            // Whatever lies over it on another page would take the press, while its own page may only have to scroll.
            const FUIElement* Top = ElementAt(Target->MiddleOnPage());
            if (Top && Top->Document != Target->Document && Algo::IndexOf(Visible, Top->Document) > Algo::IndexOf(Visible, Target->Document))
            {
                continue;
            }
            Target->ScrollIntoView();
            return Target->MiddleOnPage();
        }
        return {};
    }

    void FUIContext::UpdateHover(FVector2 OldMouse, uint8 Modifiers)
    {
        if (Dragging && Mouse != OldMouse)
        {
            if (!bDragStarted)
            {
                bDragStarted = true;
                FUIElementEvent Start = MouseEvent(EUIEvent::DragStart, Modifiers);
                Start.Mouse = OldMouse;
                Dispatch(*Dragging, Start);
                if (Dragging && Dragging->Style.Paint.Drag == EUIDrag::Clone)
                {
                    BeginClone(OldMouse);
                }
            }
            if (Dragging)
            {
                FUIElementEvent Drag = MouseEvent(EUIEvent::Drag, Modifiers);
                Dispatch(*Dragging, Drag);
            }
            MoveClone();
        }

        Hovered = bMouseInside ? ElementAt(Mouse, DragClone) : nullptr;
        const FUIElement* CursorOwner = Dragging ? Dragging : Hovered;
        Cursor = CursorOwner ? CursorOwner->Style.Ink.Cursor : FName();

        FChain NewChain;
        GatherChain(Hovered, NewChain);
        SendDifference(HoverChain, NewChain, MouseEvent(EUIEvent::MouseOut, Modifiers));
        SendDifference(NewChain, HoverChain, MouseEvent(EUIEvent::MouseOver, Modifiers));
        if (HoverChain != NewChain)
        {
            // Tooltips count from now.
            RequestUpdate();
        }
        HoverChain = NewChain;

        if (Dragging && bMouseInside)
        {
            DragHovered = ElementAt(Mouse, DragClone ? DragClone : Dragging);
            FChain NewDragChain;
            GatherChain(DragHovered, NewDragChain);
            if (bDragStarted && bDragTellsOthers)
            {
                SendDifference(DragChain, NewDragChain, MouseEvent(EUIEvent::DragOut, Modifiers));
                SendDifference(NewDragChain, DragChain, MouseEvent(EUIEvent::DragOver, Modifiers));
            }
            DragChain = NewDragChain;
        }
    }

    bool FUIContext::MouseMove(FVector2 At, uint8 Modifiers)
    {
        const FVector2 OldMouse = Mouse;
        const bool bMoved = At != Mouse || !bMouseInside;
        Mouse = At;
        bMouseInside = true;
        UpdateHover(OldMouse, Modifiers);
        if (bMoved && Hovered)
        {
            FUIElementEvent Move = MouseEvent(EUIEvent::MouseMove, Modifiers);
            Dispatch(*Hovered, Move);
            if (DragHovered && bDragTellsOthers)
            {
                FUIElementEvent Drag = MouseEvent(EUIEvent::DragMove, Modifiers);
                Dispatch(*DragHovered, Drag);
            }
        }
        return IsUsingMouse();
    }

    bool FUIContext::MouseButton(int32 Button, bool bDown, uint8 Modifiers)
    {
        return bDown ? MouseDown(Button, Modifiers) : MouseUp(Button, Modifiers);
    }

    bool FUIContext::MouseDown(int32 Button, uint8 Modifiers)
    {
        HideTip();
        Tip.ShowAt = -1.0;
        DismissBeside(Hovered);
        bool bGoesOn = true;
        const auto Send = [&](EUIEvent Id)
        {
            FUIElementEvent Event = MouseEvent(Id, Modifiers, Button);
            return !Hovered || Dispatch(*Hovered, Event);
        };
        if (Button == 0)
        {
            FUIElement* NewFocus = FocusableFrom(Hovered);
            if (NewFocus && NewFocus != Focused && !Focus(*NewFocus))
            {
                return IsUsingMouse();
            }
            // Listeners of the focus change may have removed it again.
            Pressed = NewFocus && Focused == NewFocus ? NewFocus : nullptr;
            bGoesOn = Send(EUIEvent::MouseDown);
            if (bGoesOn)
            {
                const uint64 PressedHandle = Pressed ? Pressed->Handle : 0;
                const FVector2 Moved = Mouse - LastClickAt;
                const float Reach = kDoubleClickDistance * DpRatio;
                if (PressedHandle == LastClicked && Time - LastClickTime < kDoubleClickTime && Math::Dot(Moved, Moved) < Reach * Reach)
                {
                    bGoesOn = Send(EUIEvent::DoubleClick);
                    LastClicked = 0;
                    LastClickTime = 0.0;
                }
                else
                {
                    LastClicked = PressedHandle;
                    LastClickTime = Time;
                }
            }
            LastClickAt = Mouse;
            PressChain.Append(HoverChain.GetData(), HoverChain.Num());
            if (bGoesOn)
            {
                bDragStarted = false;
                Dragging = Hovered;
                while (Dragging && (Dragging->bText || Dragging->Style.Paint.Drag == EUIDrag::None))
                {
                    Dragging = Dragging->Parent;
                }
                Dragging = Dragging && Dragging->Style.Paint.Drag == EUIDrag::Block ? nullptr : Dragging;
                bDragTellsOthers = Dragging && Dragging->Style.Paint.Drag != EUIDrag::Drag;
            }
        }
        else
        {
            bGoesOn = Send(EUIEvent::MouseDown);
        }

        if (Scroll.Mode == EScrollMode::Auto)
        {
            Scroll = FScroll();
        }
        else if (Button == 2 && Hovered && bGoesOn && Send(EUIEvent::MouseScroll))
        {
            if (FUIElement* Target = Hovered ? Hovered->ScrollableAncestor() : nullptr)
            {
                Scroll = FScroll();
                Scroll.Mode = EScrollMode::Auto;
                Scroll.Target = Target;
                Scroll.Start = Mouse;
                Scroll.LastTime = Time;
                RequestUpdate();
            }
        }
        return IsUsingMouse();
    }

    bool FUIContext::MouseUp(int32 Button, uint8 Modifiers)
    {
        const bool bUsed = IsUsingMouse();
        const auto Send = [&](FUIElement* Target, EUIEvent Id)
        {
            if (Target)
            {
                FUIElementEvent Event = MouseEvent(Id, Modifiers, Button);
                Dispatch(*Target, Event);
            }
        };
        Send(Hovered, EUIEvent::MouseUp);
        if (Button == 0)
        {
            if (Hovered && Pressed && Pressed == FocusableFrom(Hovered))
            {
                Send(Pressed, EUIEvent::Click);
            }
            ReleasePress();
            if (Dragging)
            {
                EndDrag(Modifiers);
            }
        }
        if (Scroll.Mode == EScrollMode::Auto && Scroll.bMoved)
        {
            Scroll = FScroll();
        }
        return bUsed;
    }

    void FUIContext::ReleasePress()
    {
        for (const uint64 Handle : PressChain)
        {
            if (FUIElement* Element = Resolve(Handle))
            {
                Element->SetPseudo(EUIPseudo::Active, false);
            }
        }
        PressChain.Reset();
        Pressed = nullptr;
    }

    void FUIContext::EndDrag(uint8 Modifiers)
    {
        if (bDragStarted)
        {
            for (const EUIEvent Id : { EUIEvent::DragDrop, EUIEvent::DragOut })
            {
                if (DragHovered && bDragTellsOthers)
                {
                    FUIElementEvent Event = MouseEvent(Id, Modifiers);
                    Dispatch(*DragHovered, Event);
                }
            }
            if (Dragging)
            {
                FUIElementEvent Event = MouseEvent(EUIEvent::DragEnd, Modifiers);
                Dispatch(*Dragging, Event);
            }
            if (DragClone)
            {
                Destroy(*DragClone);
                ReleaseDestroyed();
            }
        }
        Dragging = DragHovered = nullptr;
        bDragStarted = bDragTellsOthers = false;
        DragChain.Reset();
        MouseMove(Mouse, Modifiers);
    }

    void FUIContext::BeginClone(FVector2 At)
    {
        FVector2 Grabbed = At;
        if (Dragging->Parent && !Dragging->Parent->Project(Grabbed))
        {
            Grabbed = At;
        }
        CloneOffset = Dragging->Absolute - Grabbed;
        DragClone = Clone(*Dragging, *Dragging->Document->Root, true);
        DragClone->SetProperty("position", "absolute");
        DragClone->SetProperty("margin", "0px");
        DragClone->SetProperty("z-index", "1000000");
        DragClone->SetProperty("pointer-events", "none");
        DragClone->SetPseudo(EUIPseudo::Drag, true);
    }

    void FUIContext::MoveClone()
    {
        if (DragClone)
        {
            const FUIElement& Root = *DragClone->Document->Root;
            const FVector2 At = Mouse + CloneOffset - Root.Absolute - Root.Box.PaddingOffset();
            DragClone->SetProperty(EUIProp::Left, FUIValue::MakeNumber(At.x, EUIUnit::Px));
            DragClone->SetProperty(EUIProp::Top, FUIValue::MakeNumber(At.y, EUIUnit::Px));
        }
    }

    bool FUIContext::MouseLeave()
    {
        bMouseInside = false;
        UpdateHover(Mouse, 0);
        return IsUsingMouse();
    }

    bool FUIContext::MouseWheel(FVector2 Lines, uint8 Modifiers)
    {
        if (Scroll.Mode == EScrollMode::Auto || !Hovered)
        {
            const bool bUsed = Scroll.Mode == EScrollMode::Auto;
            Scroll = FScroll();
            return bUsed;
        }
        FUIElementEvent Event = MouseEvent(EUIEvent::MouseScroll, Modifiers);
        Event.Wheel = Lines;
        if (!Dispatch(*Hovered, Event))
        {
            return true;
        }
        FUIElement* Target = Hovered ? Hovered->ScrollableAncestor() : nullptr;
        if (!Target)
        {
            return false;
        }
        ScrollBy(*Target, Lines * kWheelStep * DpRatio);
        return true;
    }

    bool FUIContext::Key(EKey Key, bool bDown, uint8 Modifiers)
    {
        if (bDown && Key == EKey::Escape && DismissNewest())
        {
            return true;
        }
        if (!Focused)
        {
            return false;
        }
        FUIElementEvent Event = MouseEvent(bDown ? EUIEvent::KeyDown : EUIEvent::KeyUp, Modifiers);
        Event.Key = Key;
        return !Dispatch(*Focused, Event);
    }

    bool FUIContext::TextInput(FStringView Text)
    {
        if (!Focused)
        {
            return false;
        }
        FUIElementEvent Event;
        Event.Id = EUIEvent::TextInput;
        Event.Text = FString(Text);
        return !Dispatch(*Focused, Event);
    }

    bool FUIContext::TextEdit(FStringView Text, int32 At)
    {
        return Focused && Focused->Control && Focused->Control->Compose(Text, At);
    }

    TOptional<FVector4> FUIContext::FindCaret() const
    {
        FVector2 At, Extent;
        if (!Focused || !Focused->Control || !Focused->Control->FindCaret(At, Extent))
        {
            return {};
        }
        const FVector2 Corner = Focused->ToPage(At);
        const FVector2 Across = Focused->ToPage(At + Extent) - Corner;
        return FVector4(Corner.x, Corner.y, Across.x, Across.y);
    }

    FName FUIContext::GetCursor() const
    {
        if (Scroll.Mode != EScrollMode::Auto)
        {
            return Cursor;
        }
        const FVector2 Pull = Mouse - Scroll.Start;
        const FVector2 Away = Math::Abs(Pull) / DpRatio;
        if (Math::Max(Away.x, Away.y) < kAutoScrollRest)
        {
            return FName("all-scroll");
        }
        return FName(Away.y >= Away.x ? (Pull.y < 0.0f ? "n-resize" : "s-resize") : (Pull.x < 0.0f ? "w-resize" : "e-resize"));
    }

    void FUIContext::SetDevice(const FUIDevice& InDevice)
    {
        if (!(Device == InDevice))
        {
            Device = InDevice;
            RequestUpdate();
        }
    }

    // Touch

    FUIContext::FTouch* FUIContext::FindTouch(uint32 Finger)
    {
        const int32 Index = Touches.IndexOfByPredicate([Finger](const FTouch& Touch) { return Touch.Finger == Finger; });
        return Index >= 0 ? &Touches[Index] : nullptr;
    }

    bool FUIContext::TouchBegin(uint32 Finger, FVector2 At, uint8 Modifiers)
    {
        if (FindTouch(Finger))
        {
            TouchCancel(Finger);
        }
        FTouch Touch{ .Finger = Finger, .Start = At, .At = At, .MovedTime = Time };
        Touch.bMouse = Algo::NoneOf(Touches, [](const FTouch& Other) { return Other.bMouse; });
        FUIElement* Under = ElementAt(At);
        FUIElement* Target = Under ? Under->ScrollableAncestor() : nullptr;
        Touch.Target = Target ? Target->Handle : 0;
        Touch.bUsed = Under != nullptr;
        if (Target && Scroll.Target == Target)
        {
            Scroll = FScroll();
        }
        Touches.Add(Touch);
        if (!Touch.bMouse)
        {
            return Touch.bUsed;
        }
        MouseMove(At, Modifiers);
        const bool bUsed = MouseDown(0, Modifiers);
        // Whatever the press did may have ended the touch already.
        if (FTouch* Held = FindTouch(Finger))
        {
            Held->bUsed = bUsed;
        }
        RequestUpdate();
        return bUsed;
    }

    bool FUIContext::TouchMove(uint32 Finger, FVector2 At, uint8 Modifiers)
    {
        FTouch* Touch = FindTouch(Finger);
        if (!Touch)
        {
            return false;
        }
        const FVector2 Step = At - Touch->At;
        const FVector2 Away = At - Touch->Start;
        const float Reach = kTouchSlack * DpRatio;
        const bool bUsed = Touch->bUsed;
        const bool bMouse = Touch->bMouse;
        Touch->At = At;
        Touch->Moved += Step;
        if (Time > Touch->MovedTime)
        {
            const float Seconds = float(Time - Touch->MovedTime);
            Touch->Speed = Math::Lerp(Touch->Speed, Touch->Moved / Seconds, 1.0f - Math::Exp(-kTouchSpeedGain * Seconds));
            Touch->Moved = FVector2(0.0f, 0.0f);
            Touch->MovedTime = Time;
        }
        if (FUIElement* Target = bMouse && Dragging ? nullptr : Resolve(Touch->Target))
        {
            const bool bStarts = !Touch->bScrolls && Math::Dot(Away, Away) >= Reach * Reach;
            Touch->bScrolls |= bStarts;
            if (Touch->bScrolls)
            {
                const FUIBoxStyle& Style = Target->Style.Box;
                const FVector2 Along(Style.OverflowX >= EUIOverflow::Auto ? Step.x : 0.0f, Style.OverflowY >= EUIOverflow::Auto ? Step.y : 0.0f);
                Target->ScrollTo(Target->ScrollOffset - Along);
            }
            if (bStarts && bMouse)
            {
                ReleasePress();
            }
        }
        if (bMouse)
        {
            MouseMove(At, Modifiers);
        }
        RequestUpdate();
        return bUsed;
    }

    bool FUIContext::TouchEnd(uint32 Finger, FVector2 At, uint8 Modifiers)
    {
        TouchMove(Finger, At, Modifiers);
        const FTouch* Found = FindTouch(Finger);
        if (!Found)
        {
            return false;
        }
        const FTouch Touch = *Found;
        Touches.RemoveAt(int32(Found - Touches.GetData()));
        if (FUIElement* Target = Touch.bScrolls && Time - Touch.MovedTime < kTouchRest ? Resolve(Touch.Target) : nullptr)
        {
            Scroll = FScroll();
            Scroll.Mode = EScrollMode::Glide;
            Scroll.Target = Target;
            Scroll.Speed = Touch.Speed * -1.0f;
            Scroll.LastTime = Time;
        }
        if (Touch.bMouse)
        {
            MouseUp(0, Modifiers);
            // Nothing stays lit up where no finger is.
            MouseLeave();
        }
        else if (FUIElement* Tapped = Touch.bScrolls ? nullptr : FocusableFrom(ElementAt(At)))
        {
            Click(*Tapped);
        }
        RequestUpdate();
        return Touch.bUsed;
    }

    bool FUIContext::TouchCancel(uint32 Finger)
    {
        const FTouch* Found = FindTouch(Finger);
        if (!Found)
        {
            return false;
        }
        const FTouch Touch = *Found;
        Touches.RemoveAt(int32(Found - Touches.GetData()));
        if (Touch.bMouse)
        {
            ReleasePress();
            MouseUp(0, 0);
            MouseLeave();
        }
        return Touch.bUsed;
    }

    // Scrolling

    void FUIContext::ScrollBy(FUIElement& Element, FVector2 Distance)
    {
        if (Scroll.Mode != EScrollMode::Smooth || Scroll.Target != &Element)
        {
            Scroll = FScroll();
            Scroll.Mode = EScrollMode::Smooth;
            Scroll.Target = &Element;
            Scroll.LastTime = Time;
        }
        const FVector2 Most = Element.ScrollSize() - Element.ClientSize();
        for (int32 Axis = 0; Axis < 2; ++Axis)
        {
            if (Distance[Axis] * (Scroll.Wanted[Axis] - Scroll.Done[Axis]) < 0.0f)
            {
                Scroll.Wanted[Axis] = Scroll.Done[Axis] = Scroll.Fraction[Axis] = 0.0f;
            }
            const float Reached = Element.ScrollOffset[Axis] + Scroll.Wanted[Axis] - Scroll.Done[Axis];
            Scroll.Wanted[Axis] += Math::Clamp(Reached + Distance[Axis], 0.0f, Math::Max(Most[Axis], 0.0f)) - Reached;
        }
        RequestUpdate();
    }

    bool FUIContext::Animate(FUIElement& Element, FStringView Name, FStringView Value, const FUITransition& Way, int32 Iterations, bool bAlternate)
    {
        TVector<FUIPropertyDecl> Decls;
        if (!Element.Document || Name.StartsWith("--") || !UIStyle::ParseDeclaration(Name, Value, Decls, Element.Document->Path))
        {
            return false;
        }
        // What it starts from has to be known first.
        const uint64 Handle = Element.Handle;
        if (Element.Document->IsDirty())
        {
            UpdateDocument(*Element.Document);
        }
        if (Resolve(Handle) != &Element)
        {
            return false;
        }
        if (!Element.Animation)
        {
            Element.Animation = MakeUnique<FUIAnimationState>();
            Element.Document->Animated.Add(&Element);
        }
        for (const FUIPropertyDecl& Decl : Decls)
        {
            FUIComputedStyle Target = Element.Style;
            FUIUnits Units = Element.Units();
            FUIPropertyDecl Known = Decl;
            if (Decl.Value.Unit == EUIUnit::Pending && !UIStyle::ReadPending(Decl, Element.Variables.Get(), Known))
            {
                continue;
            }
            const bool bAsWritten = Known.Value.Unit != EUIUnit::Inherit && Known.Value.Unit != EUIUnit::CurrentColor;
            UIStyle::Apply(Target, Known, Element.Parent ? &Element.Parent->Style : nullptr, Units);
            Element.Animation->Move(Decl.Prop, UIStyle::Read(Element.Style, Decl.Prop), bAsWritten ? Known.Value : UIStyle::Read(Target, Decl.Prop), Way, Iterations, bAlternate, Time);
        }
        Element.DirtyCompute();
        RequestUpdate();
        return true;
    }

    bool FUIContext::AnimateOn(FUIElement& Element, FStringView Name, FStringView Value, float Seconds, FUITween Tween)
    {
        TVector<FUIPropertyDecl> Decls;
        if (!Element.Animation || !UIStyle::ParseDeclaration(Name, Value, Decls))
        {
            return false;
        }
        bool bFound = false;
        for (FUITrack& Track : Element.Animation->Tracks)
        {
            const int32 Index = Decls.IndexOfByPredicate([&](const FUIPropertyDecl& Decl) { return Decl.Prop == Track.Prop; });
            if (Track.bKeep && Index >= 0)
            {
                bFound = true;
                Track.Duration += Seconds;
                Track.Keys.Add({ Track.Duration, Decls[Index].Value, Tween });
            }
        }
        return bFound;
    }

    void FUIContext::StopAnimating(FUIElement& Element)
    {
        if (Element.Animation)
        {
            Element.Animation->Tracks.Reset();
            Element.DirtyCompute();
        }
    }

    void FUIContext::ScrollTargetBy(FVector2 Distance)
    {
        const FUIBoxStyle& Style = Scroll.Target->Style.Box;
        Distance.x = Style.OverflowX >= EUIOverflow::Auto ? Distance.x : 0.0f;
        Distance.y = Style.OverflowY >= EUIOverflow::Auto ? Distance.y : 0.0f;
        if (Distance.x != 0.0f || Distance.y != 0.0f)
        {
            Scroll.Target->ScrollTo(Scroll.Target->ScrollOffset + Distance);
        }
    }

    void FUIContext::AdvanceScroll()
    {
        if (Scroll.Mode == EScrollMode::None)
        {
            return;
        }
        constexpr float kLongestStep = 1.0f / 15.0f;
        constexpr float kFirstStep = 1.0f / 100.0f;
        constexpr float kArrived = 0.1f;
        float Step = Math::Min(float(Time - Scroll.LastTime), kLongestStep);
        Scroll.LastTime = Time;
        FVector2 Whole(0.0f, 0.0f);
        if (Scroll.Mode == EScrollMode::Auto)
        {
            constexpr float kSpeed = 0.09f;
            for (int32 Axis = 0; Axis < 2; ++Axis)
            {
                const float Pull = (Mouse[Axis] - Scroll.Start[Axis]) / DpRatio;
                const float Speed = Math::Abs(Pull) < kAutoScrollRest ? 0.0f : kSpeed * Pull * Math::Abs(Pull);
                Scroll.bMoved |= Speed != 0.0f;
                Scroll.Fraction[Axis] += Speed * Step;
                Whole[Axis] = Math::Trunc(Scroll.Fraction[Axis]);
                Scroll.Fraction[Axis] -= Whole[Axis];
            }
            ScrollTargetBy(Whole);
            RequestUpdate();
            return;
        }

        if (Scroll.Mode == EScrollMode::Glide)
        {
            constexpr float kFriction = 3.0f;
            constexpr float kStops = 15.0f;
            const FVector2 Before = Scroll.Target->ScrollOffset;
            const FVector2 Moved = Scroll.Speed * Step + Scroll.Fraction;
            Whole = FVector2(Math::Trunc(Moved.x), Math::Trunc(Moved.y));
            Scroll.Fraction = Moved - Whole;
            Scroll.Speed *= Math::Exp(-kFriction * Step);
            ScrollTargetBy(Whole);
            const bool bBlocked = (Whole.x != 0.0f || Whole.y != 0.0f) && Scroll.Target->ScrollOffset == Before;
            if (bBlocked || Math::Dot(Scroll.Speed, Scroll.Speed) < kStops * kStops * DpRatio * DpRatio)
            {
                Scroll = FScroll();
                return;
            }
            RequestUpdate();
            return;
        }

        // Starts gently, speeds up with the distance that is left and slows down before the end.
        constexpr float kEaseWindow = 100.0f;
        constexpr float kSlowest = 800.0f;
        constexpr float kFastest = 10000.0f;
        constexpr float kPerDistance = 0.05f;
        constexpr FUITween kEase{ EUITweenShape::None, EUITweenShape::Exponential };
        if (Scroll.Done.x == 0.0f && Scroll.Done.y == 0.0f)
        {
            Step = Math::Max(Step, kFirstStep);
        }
        FVector2 Left = Scroll.Wanted - Scroll.Done;
        for (int32 Axis = 0; Axis < 2; ++Axis)
        {
            const float Distance = Math::Abs(Left[Axis]) / DpRatio;
            const float Window = 0.35f + 0.65f * kEase(Math::Min(Math::Abs(Scroll.Done[Axis]) / DpRatio / kEaseWindow, 1.0f)) * kEase(Math::Min(Distance / kEaseWindow, 1.0f));
            const float Speed = DpRatio * Window * Math::Min(kSlowest + kPerDistance * Distance * Distance, kFastest);
            const float Moved = (Left[Axis] > 0.0f ? Speed : Left[Axis] < 0.0f ? -Speed : 0.0f) * Step + Scroll.Fraction[Axis];
            Whole[Axis] = Math::Trunc(Moved);
            Scroll.Fraction[Axis] = Moved - Whole[Axis];
            Whole[Axis] = Left[Axis] > 0.0f ? Math::Min(Whole[Axis], Left[Axis]) : Left[Axis] < 0.0f ? Math::Max(Whole[Axis], Left[Axis]) : 0.0f;
        }
        Scroll.Done += Whole;
        ScrollTargetBy(Whole);
        Left = Scroll.Wanted - Scroll.Done;
        if (Math::Dot(Left, Left) < kArrived)
        {
            Scroll = FScroll();
            return;
        }
        RequestUpdate();
    }
}
