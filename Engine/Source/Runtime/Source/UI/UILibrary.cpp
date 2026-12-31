#include "UI/UILibrary.h"

#include "Core/Math/Hash/Hash.h"
#include "UI/Core/UIControl.h"
#include "UI/UIScreen.h"
#include "UI/UIScript.h"

namespace Lumina
{
    namespace
    {
        SUIElement HandleOf(const FUIElement* Element) { return { Element ? Element->Handle : 0 }; }

        FUITween ReadTween(const FString& Name)
        {
            FUITween Tween;
            if (!Name.IsEmpty() && !UIStyle::ParseTween(Name, Tween))
            {
                LOG_WARN("[UI] '{}' is not a tween, which are named like cubic-in-out.", Name);
            }
            return Tween;
        }

        // Boxes and styles can only be read once everything that changed has been worked out, which may replace what is on the page.
        FUIElement* FindSettled(const FUIPageLock& Pages, SUIElement Element)
        {
            FUIElement* Target = Pages.Find(Element);
            if (Target && Target->Document && Target->Document->IsDirty())
            {
                Target->Document->Context.UpdateDocument(*Target->Document);
                Target = Pages.Find(Element);
            }
            return Target;
        }

        // What was set as an element's insides no longer describes them once a script changes any of it.
        void ForgetMarkup(FUIElement* Element)
        {
            for (; Element; Element = Element->Parent)
            {
                Element->InnerMarkupHash = 0;
            }
        }
    }

    void UI::ShowScriptUI(CEntityScript* Script)
    {
        UIScripts::Show(Script);
    }

    void UI::HideScriptUI(CEntityScript* Script)
    {
        UIScripts::Hide(Script);
    }

    bool UI::IsScriptUIShown(CEntityScript* Script)
    {
        return UIScripts::IsShown(Script);
    }

    SUIDocument UI::GetScriptDocument(CEntityScript* Script)
    {
        return UIScripts::GetDocument(Script);
    }

    void UI::ShowDocument(SUIDocument Document, bool bModal, bool bAutoFocus)
    {
        const FUIPageLock Pages;
        if (FUIDocument* Page = Pages.Find(Document))
        {
            Page->Context.Show(*Page, bModal, bAutoFocus);
        }
    }

    void UI::HideDocument(SUIDocument Document)
    {
        const FUIPageLock Pages;
        if (FUIDocument* Page = Pages.Find(Document))
        {
            Page->Context.Hide(*Page);
        }
    }

    void UI::BringDocumentToFront(SUIDocument Document)
    {
        const FUIPageLock Pages;
        if (FUIDocument* Page = Pages.Find(Document))
        {
            Page->Context.PullToFront(*Page);
        }
    }

    SUIElement UI::GetDocumentRoot(SUIDocument Document)
    {
        const FUIPageLock Pages;
        const FUIDocument* Page = Pages.Find(Document);
        return { Page ? Page->Root->Handle : 0 };
    }

    SUIElement UI::GetElementById(SUIDocument Document, const FString& Id)
    {
        const FUIPageLock Pages;
        const FUIDocument* Page = Pages.Find(Document);
        const FUIElement* Found = Page ? Page->Root->FindById(FName(Id)) : nullptr;
        return { Found ? Found->Handle : 0 };
    }

    SUIElement UI::QuerySelector(SUIElement Element, const FString& Selector)
    {
        const FUIPageLock Pages;
        FUIElement* Within = Pages.Find(Element);
        const FUIElement* Found = Within ? Within->Query(Selector) : nullptr;
        return { Found ? Found->Handle : 0 };
    }

    TVector<SUIElement> UI::QuerySelectorAll(SUIElement Element, const FString& Selector)
    {
        const FUIPageLock Pages;
        TVector<SUIElement> Out;
        if (FUIElement* Within = Pages.Find(Element))
        {
            Within->QueryEach(Selector, [&](FUIElement& Found) { Out.Add({ Found.Handle }); return true; });
        }
        return Out;
    }

    SUIElement UI::FindClosest(SUIElement Element, const FString& Selector)
    {
        const FUIPageLock Pages;
        const FUIElement* Around = Pages.Find(Element);
        while (Around && !Around->Matches(Selector))
        {
            Around = Around->Parent;
        }
        return HandleOf(Around);
    }

    bool UI::MatchesSelector(SUIElement Element, const FString& Selector)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return Target && Target->Matches(Selector);
    }

    bool UI::IsElementInside(SUIElement Element, SUIElement Ancestor)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        const FUIElement* Around = Pages.Find(Ancestor);
        return Target && Around && Target->IsInside(Around);
    }

    SUIElement UI::GetParentElement(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return HandleOf(Target ? Target->Parent : nullptr);
    }

    TVector<SUIElement> UI::GetChildElements(SUIElement Element)
    {
        const FUIPageLock Pages;
        TVector<SUIElement> Out;
        const FUIElement* Target = Pages.Find(Element);
        for (const FUIElement* Child = Target ? Target->FirstElement() : nullptr; Child; Child = Child->NextElement())
        {
            Out.Add({ Child->Handle });
        }
        return Out;
    }

    SUIElement UI::GetNextElement(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return HandleOf(Target ? Target->NextElement() : nullptr);
    }

    SUIElement UI::GetPreviousElement(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return HandleOf(Target ? Target->PreviousElement() : nullptr);
    }

    SUIDocument UI::GetElementDocument(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return { Target && Target->Document ? Target->Document->Root->Handle : 0 };
    }

    FString UI::GetElementTag(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return Target ? UIMarkup::LowerName(Target->Tag) : FString();
    }

    SUIElement UI::CreateElement(SUIElement Parent, const FString& Tag)
    {
        const FUIPageLock Pages;
        FUIElement* Around = Tag.IsEmpty() ? nullptr : Pages.Find(Parent);
        if (!Around)
        {
            return {};
        }
        ForgetMarkup(Around);
        FUIElement* Added = Around->Context.CreateChild(*Around, FName(Tag));
        Around->Context.AddControl(*Added);
        if (Added->Control)
        {
            Added->Control->Finish();
        }
        return HandleOf(Added);
    }

    SUIElement UI::InsertRml(SUIElement Parent, const FString& Rml, SUIElement Before)
    {
        const FUIPageLock Pages;
        FUIElement* Around = Pages.Find(Parent);
        if (!Around)
        {
            return {};
        }
        ForgetMarkup(Around);
        FUIElement* Following = Pages.Find(Before);
        return HandleOf(Around->InsertMarkup(Rml, Following && Following->Parent == Around ? Following : nullptr));
    }

    SUIElement UI::CloneElement(SUIElement Element, SUIElement Parent)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        FUIElement* Around = Pages.Find(Parent);
        if (!Target || !Around || Around->IsInside(Target))
        {
            return {};
        }
        ForgetMarkup(Around);
        return HandleOf(Around->Context.Clone(*Target, *Around));
    }

    void UI::MoveElement(SUIElement Element, SUIElement Parent, SUIElement Before)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        FUIElement* Around = Pages.Find(Parent);
        FUIElement* Following = Pages.Find(Before);
        if (!Target || !Around || !Target->Parent || &Target->Context != &Around->Context || Around->IsInside(Target) || Following == Target)
        {
            return;
        }
        ForgetMarkup(Target->Parent);
        ForgetMarkup(Around);
        Target->Context.Move(*Target, *Around, Following && Following->Parent == Around ? Following : nullptr);
    }

    void UI::RemoveElement(SUIElement Element)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        if (Target && Target->Parent)
        {
            ForgetMarkup(Target->Parent);
            Target->Context.Destroy(*Target);
        }
    }

    FString UI::GetOuterRml(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        FString Out;
        if (Target)
        {
            Target->WriteMarkup(Out);
        }
        return Out;
    }

    void UI::SetInnerRml(SUIElement Element, const FString& Rml)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        const uint64 Hash = Hash::GetHash64(Rml.GetData(), Rml.Len()) | 1;
        if (!Target || Target->InnerMarkupHash == Hash)
        {
            return;
        }
        Target->SetInnerMarkup(Rml);
        ForgetMarkup(Target);
        // Form controls and bindings change their own insides.
        const auto Has = [&Rml](FStringView Text) { return Rml.Contains(Text); };
        if (!Has("<input") && !Has("<textarea") && !Has("<select") && !Has("data-"))
        {
            Target->InnerMarkupHash = Hash;
        }
    }

    FString UI::GetInnerRml(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return Target ? Target->InnerMarkup() : FString();
    }

    void UI::SetAttribute(SUIElement Element, const FString& Name, const FString& Value)
    {
        const FUIPageLock Pages;
        const FName Key(Name);
        FUIElement* Target = Key.IsNone() ? nullptr : Pages.Find(Element);
        const FString* Current = Target ? Target->FindAttribute(Key) : nullptr;
        if (Target && !(Current && *Current == Value))
        {
            Target->SetAttribute(Key, Value);
            ForgetMarkup(Target->Parent);
        }
    }

    FString UI::GetAttribute(SUIElement Element, const FString& Name)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return Target ? FString(Target->Attribute(FName(Name))) : FString();
    }

    void UI::SetProperty(SUIElement Element, const FString& Name, const FString& Value)
    {
        const FUIPageLock Pages;
        if (FUIElement* Target = Pages.Find(Element))
        {
            if (!Target->SetProperty(Name, Value))
            {
                LOG_WARN("[UI] '{}: {}' is not a style that an element can have.", Name, Value);
            }
            ForgetMarkup(Target->Parent);
        }
    }

    void UI::RemoveProperty(SUIElement Element, const FString& Name)
    {
        const FUIPageLock Pages;
        if (FUIElement* Target = Pages.Find(Element))
        {
            std::ignore = Target->RemoveProperty(Name);
            ForgetMarkup(Target->Parent);
        }
    }

    FString UI::GetProperty(SUIElement Element, const FString& Name)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = FindSettled(Pages, Element);
        return Target ? Target->ReadProperty(Name) : FString();
    }

    void UI::AnimateProperty(SUIElement Element, const FString& Name, const FString& Value, float Seconds, const FString& Tween, int32 Iterations, bool bAlternate, float Delay)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        const FUITransition Way{ .Tween = ReadTween(Tween), .Duration = Math::Max(Seconds, 0.0f), .Delay = Math::Max(Delay, 0.0f) };
        if (Target && !Target->Context.Animate(*Target, Name, Value, Way, Iterations, bAlternate))
        {
            LOG_WARN("[UI] '{}: {}' is not a style that can be animated.", Name, Value);
        }
    }

    void UI::AddAnimationKey(SUIElement Element, const FString& Name, const FString& Value, float Seconds, const FString& Tween)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        if (Target && !Target->Context.AnimateOn(*Target, Name, Value, Math::Max(Seconds, 0.0f), ReadTween(Tween)))
        {
            LOG_WARN("[UI] There is no animation of '{}' to go on with.", Name);
        }
    }

    void UI::StopAnimations(SUIElement Element)
    {
        const FUIPageLock Pages;
        if (FUIElement* Target = Pages.Find(Element))
        {
            Target->Context.StopAnimating(*Target);
        }
    }

    void UI::SetPseudoClass(SUIElement Element, const FString& Name, bool bActive)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        const EUIPseudo State = FUIStyleSheet::FindPseudo(Name);
        if (Target && State != EUIPseudo::None)
        {
            Target->SetPseudo(State, bActive);
        }
    }

    bool UI::IsPseudoClassSet(SUIElement Element, const FString& Name)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        const EUIPseudo State = FUIStyleSheet::FindPseudo(Name);
        return Target && State != EUIPseudo::None && Target->HasPseudo(State);
    }

    FString UI::GetElementValue(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return !Target ? FString() : Target->Control && Target->Control->HasValue() ? Target->Control->GetValue() : FString(Target->Attribute(Target->Context.Resources.Names.Value));
    }

    void UI::SetElementValue(SUIElement Element, const FString& Value)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        if (Target && Target->Control && Target->Control->HasValue())
        {
            Target->Control->SetValue(Value);
        }
        else if (Target)
        {
            Target->SetAttribute(Target->Context.Resources.Names.Value, Value);
        }
    }

    void UI::SetClass(SUIElement Element, const FString& Class, bool bActive)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Class.IsEmpty() ? nullptr : Pages.Find(Element);
        if (Target && Target->HasClass(FName(Class)) != bActive)
        {
            Target->SetClass(FName(Class), bActive);
            ForgetMarkup(Target->Parent);
        }
    }

    bool UI::IsClassSet(SUIElement Element, const FString& Class)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Element);
        return Target && Target->HasClass(FName(Class));
    }

    void UI::FocusElement(SUIElement Element)
    {
        const FUIPageLock Pages;
        if (FUIElement* Target = Pages.Find(Element))
        {
            std::ignore = Target->Document->Context.Focus(*Target);
        }
    }

    void UI::BlurElement(SUIElement Element)
    {
        const FUIPageLock Pages;
        if (FUIElement* Target = Pages.Find(Element))
        {
            Target->Document->Context.Blur(*Target);
        }
    }

    void UI::ClickElement(SUIElement Element)
    {
        const FUIPageLock Pages;
        if (FUIElement* Target = Pages.Find(Element))
        {
            Target->Document->Context.Click(*Target);
        }
    }

    FVector4 UI::GetElementBox(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = FindSettled(Pages, Element);
        const FVector2 Size = Target ? Target->Box.BorderSize() : FVector2(0.0f);
        return Target ? FVector4(Target->Absolute.x, Target->Absolute.y, Size.x, Size.y) : FVector4(0.0f);
    }

    bool UI::SendEvent(SUIElement Element, const FString& Name, const FString& Text)
    {
        const FUIPageLock Pages;
        FUIElement* Target = Pages.Find(Element);
        FUIElementEvent Event;
        Event.Id = UIEvents::Find(Name);
        Event.Name = Event.Id == EUIEvent::Custom ? FName(Name) : FName();
        Event.Text = Text;
        return !Target || Event.Id == EUIEvent::None || Target->Context.Dispatch(*Target, Event);
    }

    bool UI::SelectText(SUIElement Element, int32 Begin, int32 End)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = FindSettled(Pages, Element);
        return Target && Target->Control && Target->Control->SelectText(Begin, End);
    }

    FIntVector2 UI::GetTextSelection(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = FindSettled(Pages, Element);
        FIntVector2 Selected(-1, -1);
        return Target && Target->Control && Target->Control->FindSelection(Selected.x, Selected.y) ? Selected : FIntVector2(-1, -1);
    }

    FVector2 UI::GetScrollOffset(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = FindSettled(Pages, Element);
        return Target ? Target->ScrollOffset : FVector2(0.0f);
    }

    FVector2 UI::GetScrollRange(SUIElement Element)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = FindSettled(Pages, Element);
        return Target ? Math::Max(Target->ScrollSize() - Target->ClientSize(), FVector2(0.0f)) : FVector2(0.0f);
    }

    void UI::ScrollElementTo(SUIElement Element, FVector2 Offset, bool bSmooth)
    {
        const FUIPageLock Pages;
        FUIElement* Target = FindSettled(Pages, Element);
        if (Target && bSmooth)
        {
            Target->Context.ScrollBy(*Target, Offset - Target->ScrollOffset);
        }
        else if (Target)
        {
            Target->ScrollTo(Offset);
        }
    }

    void UI::ScrollIntoView(SUIElement Element, EUIScrollTo Vertical, EUIScrollTo Horizontal, bool bSmooth)
    {
        const FUIPageLock Pages;
        if (FUIElement* Target = FindSettled(Pages, Element))
        {
            Target->ScrollIntoView(Vertical, Horizontal, bSmooth);
        }
    }

    void UI::ScrollToRow(SUIElement List, int32 Row, EUIScrollTo Place, bool bSmooth)
    {
        const FUIPageLock Pages;
        FUIElement* Target = FindSettled(Pages, List);
        if (!Target)
        {
            return;
        }
        FUIModels& Models = *Target->Context.Models;
        FUIElement* Found = Models.FindRow(*Target, Row);
        if (!Found)
        {
            Target->Context.UpdateDocument(*Target->Document);
            Found = Models.FindRow(*Target, Row);
        }
        if (Found)
        {
            Found->ScrollIntoView(Place, EUIScrollTo::Nearest, bSmooth);
        }
    }

    FString UI::GetSubmittedValue(SUIElement Form, const FString& Field)
    {
        const FUIPageLock Pages;
        const FUIElement* Target = Pages.Find(Form);
        const FString* Found = Target ? Target->Context.FindSubmitted(*Target, FName(Field)) : nullptr;
        return Found ? *Found : FString();
    }

    void UI::AnswerFunction(uint64 Call, const FString& Answer)
    {
        *reinterpret_cast<FString*>(Call) = Answer;
    }

    uint64 UI::GetEventListenerDelegate(SUIEventListener Listener)
    {
        const FUIPageLock Pages;
        const FUIScreen* Screen = Pages.ScreenOf(Listener.Handle);
        const auto* Found = Screen ? Screen->Listeners.Find(Listener.Handle) : nullptr;
        return Found ? reinterpret_cast<uint64>(static_cast<FScriptDelegateBase*>(Found->Get())) : 0;
    }

    void UI::DestroyDataModel(SUIDataModel Model)
    {
        const FUIPageLock Pages;
        if (FUIScreen* Screen = Pages.ScreenOf(Model.Handle))
        {
            Screen->RemoveModel(Model);
        }
    }

    int32 UI::BindScalar(SUIDataModel Model, const FString& Name, EUIVarType Type)
    {
        const FUIPageLock Pages;
        FUIValueModel* Found = Pages.Find(Model);
        return Found ? Found->AddValue(FName(Name), Type) : Constants::kIndexNone;
    }

    int32 UI::BindCommand(SUIDataModel Model, const FString& Name)
    {
        const FUIPageLock Pages;
        FUIValueModel* Found = Pages.Find(Model);
        return Found ? Found->AddCommand(FName(Name)) : Constants::kIndexNone;
    }

    void UI::SetNumber(SUIDataModel Model, int32 Field, double Value)
    {
        const FUIPageLock Pages;
        if (FUIValueModel* Found = Pages.Find(Model))
        {
            Found->SetNumber(Field, Value);
        }
    }

    void UI::SetString(SUIDataModel Model, int32 Field, const FString& Value)
    {
        const FUIPageLock Pages;
        if (FUIValueModel* Found = Pages.Find(Model))
        {
            Found->SetText(Field, Value);
        }
    }

    void UI::MarkDirty(SUIDataModel Model, int32 Field)
    {
        const FUIPageLock Pages;
        if (FUIValueModel* Found = Pages.Find(Model))
        {
            Found->TouchValue(Field);
        }
    }

    void UI::MarkAllDirty(SUIDataModel Model)
    {
        const FUIPageLock Pages;
        if (FUIValueModel* Found = Pages.Find(Model))
        {
            Found->TouchAll();
        }
    }

    int32 UI::BindList(SUIDataModel Model, const FString& Name)
    {
        const FUIPageLock Pages;
        FUIValueModel* Found = Pages.Find(Model);
        return Found ? Found->AddList(FName(Name)) : Constants::kIndexNone;
    }

    int32 UI::BindListMember(SUIDataModel Model, int32 ListField, const FString& MemberName)
    {
        const FUIPageLock Pages;
        FUIValueModel* Found = Pages.Find(Model);
        return Found ? Found->AddListMember(ListField, FName(MemberName)) : Constants::kIndexNone;
    }

    void UI::ResizeList(SUIDataModel Model, int32 ListField, int32 RowCount)
    {
        const FUIPageLock Pages;
        if (FUIValueModel* Found = Pages.Find(Model))
        {
            Found->ResizeList(ListField, RowCount);
        }
    }

    void UI::SetListCell(SUIDataModel Model, int32 ListField, int32 Row, int32 Col, const FString& Value)
    {
        const FUIPageLock Pages;
        if (FUIValueModel* Found = Pages.Find(Model))
        {
            Found->SetCell(ListField, Row, Col, Value);
        }
    }

    void UI::MarkListDirty(SUIDataModel Model, int32 ListField)
    {
        const FUIPageLock Pages;
        if (FUIValueModel* Found = Pages.Find(Model))
        {
            Found->TouchList(ListField);
        }
    }
}
