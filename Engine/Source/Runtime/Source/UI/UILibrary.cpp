#include "UI/UILibrary.h"

#include "Core/Math/Hash/Hash.h"
#include "UI/UIScreen.h"
#include "UI/UIScript.h"

namespace Lumina
{
    namespace
    {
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
        const FUIElement* Target = Pages.Find(Element);
        if (!Target)
        {
            return FVector4(0.0f);
        }
        if (Target->Document->IsDirty())
        {
            Target->Document->Context.UpdateDocument(*Target->Document);
            // Bringing the page up to date may have replaced what is on it.
            Target = Pages.Find(Element);
        }
        const FVector2 Size = Target ? Target->Box.BorderSize() : FVector2(0.0f);
        return Target ? FVector4(Target->Absolute.x, Target->Absolute.y, Size.x, Size.y) : FVector4(0.0f);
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
