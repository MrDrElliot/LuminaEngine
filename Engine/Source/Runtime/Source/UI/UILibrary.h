#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "Containers/String.h"
#include "Scripting/ScriptCallback.h"
#include "UI/UITypes.h"
#include "UILibrary.generated.h"

namespace Lumina
{
    class CEntityScript;

    // The script-facing half of the RmlUi bridge, reflected so C# binds it instead of hand-written thunks.
    namespace UI
    {
        //~ UI scripts, callable on any CUIScript from either language

        FUNCTION()
        RUNTIME_API void ShowScriptUI(CEntityScript* Script);

        FUNCTION()
        RUNTIME_API void HideScriptUI(CEntityScript* Script);

        FUNCTION()
        RUNTIME_API bool IsScriptUIShown(CEntityScript* Script);

        FUNCTION()
        RUNTIME_API SUIDocument GetScriptDocument(CEntityScript* Script);

        /** Modal blocks focus to other documents, AutoFocus focuses the document's first autofocus element. */
        FUNCTION()
        RUNTIME_API void ShowDocument(SUIDocument Document, bool bModal = false, bool bAutoFocus = true);

        FUNCTION()
        RUNTIME_API void HideDocument(SUIDocument Document);

        FUNCTION()
        RUNTIME_API void BringDocumentToFront(SUIDocument Document);

        /** The document's body element. */
        FUNCTION()
        RUNTIME_API SUIElement GetDocumentRoot(SUIDocument Document);

        FUNCTION()
        RUNTIME_API SUIElement GetElementById(SUIDocument Document, const FString& Id);

        //~ Elements

        FUNCTION()
        RUNTIME_API SUIElement QuerySelector(SUIElement Element, const FString& Selector);

        FUNCTION()
        RUNTIME_API void SetInnerRml(SUIElement Element, const FString& Rml);

        FUNCTION()
        RUNTIME_API FString GetInnerRml(SUIElement Element);

        FUNCTION()
        RUNTIME_API void SetAttribute(SUIElement Element, const FString& Name, const FString& Value);

        FUNCTION()
        RUNTIME_API FString GetAttribute(SUIElement Element, const FString& Name);

        /** Sets an inline CSS property. */
        FUNCTION()
        RUNTIME_API void SetProperty(SUIElement Element, const FString& Name, const FString& Value);

        FUNCTION()
        RUNTIME_API void RemoveProperty(SUIElement Element, const FString& Name);

        FUNCTION()
        RUNTIME_API void SetClass(SUIElement Element, const FString& Class, bool bActive);

        FUNCTION()
        RUNTIME_API bool IsClassSet(SUIElement Element, const FString& Class);

        FUNCTION()
        RUNTIME_API void FocusElement(SUIElement Element);

        FUNCTION()
        RUNTIME_API void BlurElement(SUIElement Element);

        FUNCTION()
        RUNTIME_API void ClickElement(SUIElement Element);

        /** Border box in document pixels as X, Y, Width, Height. Zeroes when the element is gone. */
        FUNCTION()
        RUNTIME_API FVector4 GetElementBox(SUIElement Element);

        /** The listener's FScriptDelegateBase, which script binds its handler to. */
        FUNCTION()
        RUNTIME_API uint64 GetEventListenerDelegate(SUIEventListener Listener);

        FUNCTION()
        RUNTIME_API void DestroyDataModel(SUIDataModel Model);

        /** Registers a scalar variable and returns its field id, or -1 on failure. */
        FUNCTION()
        RUNTIME_API int32 BindScalar(SUIDataModel Model, const FString& Name, EUIVarType Type);

        /** Registers a callback bound by data-event-*, dispatched back under CommandId. */
        FUNCTION()
        RUNTIME_API void BindCommand(SUIDataModel Model, const FString& Name, int32 CommandId);

        FUNCTION()
        RUNTIME_API void SetNumber(SUIDataModel Model, int32 Field, double Value);

        FUNCTION()
        RUNTIME_API void SetString(SUIDataModel Model, int32 Field, const FString& Value);

        /** Marks a variable dirty so RmlUi refreshes its views on the next context update. */
        FUNCTION()
        RUNTIME_API void MarkDirty(SUIDataModel Model, int32 Field);

        FUNCTION()
        RUNTIME_API void MarkAllDirty(SUIDataModel Model);

        //~ Data model lists, the array-of-struct variables data-for iterates

        /** Returns a list field id in its own index space, separate from the scalar fields, or -1. */
        FUNCTION()
        RUNTIME_API int32 BindList(SUIDataModel Model, const FString& Name);

        /** Adds a named column reachable in RML as {{ item.Name }} and returns its index. */
        FUNCTION()
        RUNTIME_API int32 BindListMember(SUIDataModel Model, int32 ListField, const FString& MemberName);

        /** Clears the list to RowCount empty rows. Set every cell next, then mark it dirty. */
        FUNCTION()
        RUNTIME_API void ResizeList(SUIDataModel Model, int32 ListField, int32 RowCount);

        FUNCTION()
        RUNTIME_API void SetListCell(SUIDataModel Model, int32 ListField, int32 Row, int32 Col, const FString& Value);

        FUNCTION()
        RUNTIME_API void MarkListDirty(SUIDataModel Model, int32 ListField);
    }
}
