#include "UI/UILibrary.h"
#include "UI/UIScript.h"

#include "UI/RmlUiBridge.h"

namespace Lumina
{
    namespace
    {
        template<typename THandle>
        void* AsPtr(THandle Handle)
        {
            return reinterpret_cast<void*>(Handle.Handle);
        }

        template<typename THandle>
        THandle FromPtr(void* Ptr)
        {
            THandle Handle;
            Handle.Handle = reinterpret_cast<uint64>(Ptr);
            return Handle;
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
        return FromPtr<SUIDocument>(UIScripts::GetDocument(Script));
    }

    void UI::ShowDocument(SUIDocument Document, bool bModal, bool bAutoFocus)
    {
        RmlUi::ShowDocument(AsPtr(Document), bModal, bAutoFocus);
    }

    void UI::HideDocument(SUIDocument Document)
    {
        RmlUi::HideDocument(AsPtr(Document));
    }

    void UI::BringDocumentToFront(SUIDocument Document)
    {
        RmlUi::PullDocumentToFront(AsPtr(Document));
    }

    SUIElement UI::GetDocumentRoot(SUIDocument Document)
    {
        return FromPtr<SUIElement>(RmlUi::GetDocumentRoot(AsPtr(Document)));
    }

    SUIElement UI::GetElementById(SUIDocument Document, const FString& Id)
    {
        return FromPtr<SUIElement>(RmlUi::DocumentGetElementById(AsPtr(Document), Id));
    }

    SUIElement UI::QuerySelector(SUIElement Element, const FString& Selector)
    {
        return FromPtr<SUIElement>(RmlUi::ElementQuerySelector(AsPtr(Element), Selector));
    }

    void UI::SetInnerRml(SUIElement Element, const FString& Rml)
    {
        RmlUi::ElementSetInnerRml(AsPtr(Element), Rml);
    }

    FString UI::GetInnerRml(SUIElement Element)
    {
        return RmlUi::ElementGetInnerRml(AsPtr(Element));
    }

    void UI::SetAttribute(SUIElement Element, const FString& Name, const FString& Value)
    {
        RmlUi::ElementSetAttribute(AsPtr(Element), Name, Value);
    }

    FString UI::GetAttribute(SUIElement Element, const FString& Name)
    {
        return RmlUi::ElementGetAttribute(AsPtr(Element), Name);
    }

    void UI::SetProperty(SUIElement Element, const FString& Name, const FString& Value)
    {
        RmlUi::ElementSetProperty(AsPtr(Element), Name, Value);
    }

    void UI::RemoveProperty(SUIElement Element, const FString& Name)
    {
        RmlUi::ElementRemoveProperty(AsPtr(Element), Name);
    }

    void UI::SetClass(SUIElement Element, const FString& Class, bool bActive)
    {
        RmlUi::ElementSetClass(AsPtr(Element), Class, bActive);
    }

    bool UI::IsClassSet(SUIElement Element, const FString& Class)
    {
        return RmlUi::ElementIsClassSet(AsPtr(Element), Class);
    }

    void UI::FocusElement(SUIElement Element)
    {
        RmlUi::ElementFocus(AsPtr(Element));
    }

    void UI::BlurElement(SUIElement Element)
    {
        RmlUi::ElementBlur(AsPtr(Element));
    }

    void UI::ClickElement(SUIElement Element)
    {
        RmlUi::ElementClick(AsPtr(Element));
    }

    FVector4 UI::GetElementBox(SUIElement Element)
    {
        float XYWH[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        RmlUi::ElementGetBox(AsPtr(Element), XYWH);
        return FVector4(XYWH[0], XYWH[1], XYWH[2], XYWH[3]);
    }

    uint64 UI::GetEventListenerDelegate(SUIEventListener Listener)
    {
        return reinterpret_cast<uint64>(RmlUi::GetElementEventListenerDelegate(AsPtr(Listener)));
    }

    void UI::DestroyDataModel(SUIDataModel Model)
    {
        RmlUi::DestroyDataModel(AsPtr(Model));
    }

    int32 UI::BindScalar(SUIDataModel Model, const FString& Name, EUIVarType Type)
    {
        return RmlUi::DataModelBindScalar(AsPtr(Model), Name, (int32)Type);
    }

    void UI::BindCommand(SUIDataModel Model, const FString& Name, int32 CommandId)
    {
        RmlUi::DataModelBindCommand(AsPtr(Model), Name, CommandId);
    }

    void UI::SetNumber(SUIDataModel Model, int32 Field, double Value)
    {
        RmlUi::DataModelSetNumber(AsPtr(Model), Field, Value);
    }

    void UI::SetString(SUIDataModel Model, int32 Field, const FString& Value)
    {
        RmlUi::DataModelSetString(AsPtr(Model), Field, Value);
    }

    void UI::MarkDirty(SUIDataModel Model, int32 Field)
    {
        RmlUi::DataModelDirty(AsPtr(Model), Field);
    }

    void UI::MarkAllDirty(SUIDataModel Model)
    {
        RmlUi::DataModelDirtyAll(AsPtr(Model));
    }

    int32 UI::BindList(SUIDataModel Model, const FString& Name)
    {
        return RmlUi::DataModelBindList(AsPtr(Model), Name);
    }

    int32 UI::BindListMember(SUIDataModel Model, int32 ListField, const FString& MemberName)
    {
        return RmlUi::DataModelBindListMember(AsPtr(Model), ListField, MemberName);
    }

    void UI::ResizeList(SUIDataModel Model, int32 ListField, int32 RowCount)
    {
        RmlUi::DataModelListResize(AsPtr(Model), ListField, RowCount);
    }

    void UI::SetListCell(SUIDataModel Model, int32 ListField, int32 Row, int32 Col, const FString& Value)
    {
        RmlUi::DataModelListSetCell(AsPtr(Model), ListField, Row, Col, Value);
    }

    void UI::MarkListDirty(SUIDataModel Model, int32 ListField)
    {
        RmlUi::DataModelListDirty(AsPtr(Model), ListField);
    }
}
