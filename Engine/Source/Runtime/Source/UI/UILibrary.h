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

    // Everything script does with pages. A handle to something that is gone is accepted and does nothing.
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

        /** Everything below the element that the selector matches, in document order. */
        FUNCTION()
        RUNTIME_API TVector<SUIElement> QuerySelectorAll(SUIElement Element, const FString& Selector);

        /** The element itself or the nearest one around it that the selector matches. */
        FUNCTION()
        RUNTIME_API SUIElement FindClosest(SUIElement Element, const FString& Selector);

        FUNCTION()
        RUNTIME_API bool MatchesSelector(SUIElement Element, const FString& Selector);

        /** True for the element itself as well. */
        FUNCTION()
        RUNTIME_API bool IsElementInside(SUIElement Element, SUIElement Ancestor);

        FUNCTION()
        RUNTIME_API SUIElement GetParentElement(SUIElement Element);

        FUNCTION()
        RUNTIME_API TVector<SUIElement> GetChildElements(SUIElement Element);

        FUNCTION()
        RUNTIME_API SUIElement GetNextElement(SUIElement Element);

        FUNCTION()
        RUNTIME_API SUIElement GetPreviousElement(SUIElement Element);

        FUNCTION()
        RUNTIME_API SUIDocument GetElementDocument(SUIElement Element);

        FUNCTION()
        RUNTIME_API FString GetElementTag(SUIElement Element);

        /** Adds an empty element at the end of Parent. */
        FUNCTION()
        RUNTIME_API SUIElement CreateElement(SUIElement Parent, const FString& Tag);

        /** Adds markup to what is inside Parent already, ahead of Before or at the end, and returns the first new element. */
        FUNCTION()
        RUNTIME_API SUIElement InsertRml(SUIElement Parent, const FString& Rml, SUIElement Before);

        /** Adds a copy with everything in it at the end of Parent. */
        FUNCTION()
        RUNTIME_API SUIElement CloneElement(SUIElement Element, SUIElement Parent);

        /** Takes the element elsewhere on the same screen, ahead of Before or to the end of Parent. */
        FUNCTION()
        RUNTIME_API void MoveElement(SUIElement Element, SUIElement Parent, SUIElement Before);

        FUNCTION()
        RUNTIME_API void RemoveElement(SUIElement Element);

        /** The element's own tag along with everything in it. */
        FUNCTION()
        RUNTIME_API FString GetOuterRml(SUIElement Element);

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

        /** What the element ends up with after every rule, as a sheet would spell it. Reads variables too. */
        FUNCTION()
        RUNTIME_API FString GetProperty(SUIElement Element, const FString& Name);

        /** Moves a CSS property to a value from wherever it is now. Tween is a name such as cubic-in-out, and a negative count repeats forever. */
        FUNCTION()
        RUNTIME_API void AnimateProperty(SUIElement Element, const FString& Name, const FString& Value, float Seconds, const FString& Tween, int32 Iterations = 1, bool bAlternate = false, float Delay = 0.0f);

        /** Goes on to another value once the animation of that property gets to its end. */
        FUNCTION()
        RUNTIME_API void AddAnimationKey(SUIElement Element, const FString& Name, const FString& Value, float Seconds, const FString& Tween);

        FUNCTION()
        RUNTIME_API void StopAnimations(SUIElement Element);

        FUNCTION()
        RUNTIME_API void SetClass(SUIElement Element, const FString& Class, bool bActive);

        FUNCTION()
        RUNTIME_API bool IsClassSet(SUIElement Element, const FString& Class);

        /** Such as checked or hover, for a state that pages have rules for. */
        FUNCTION()
        RUNTIME_API void SetPseudoClass(SUIElement Element, const FString& Name, bool bActive);

        FUNCTION()
        RUNTIME_API bool IsPseudoClassSet(SUIElement Element, const FString& Name);

        /** What a form control holds, or which tab of a tabset is up. */
        FUNCTION()
        RUNTIME_API FString GetElementValue(SUIElement Element);

        FUNCTION()
        RUNTIME_API void SetElementValue(SUIElement Element, const FString& Value);

        FUNCTION()
        RUNTIME_API void FocusElement(SUIElement Element);

        FUNCTION()
        RUNTIME_API void BlurElement(SUIElement Element);

        FUNCTION()
        RUNTIME_API void ClickElement(SUIElement Element);

        /** Border box in document pixels as X, Y, Width, Height. Zeroes when the element is gone. */
        FUNCTION()
        RUNTIME_API FVector4 GetElementBox(SUIElement Element);

        /** Sends an event of any name, which bubbles up like the built in ones. False when a listener stopped it. */
        FUNCTION()
        RUNTIME_API bool SendEvent(SUIElement Element, const FString& Name, const FString& Text);

        //~ Scrolling

        FUNCTION()
        RUNTIME_API FVector2 GetScrollOffset(SUIElement Element);

        /** The furthest offset the element can be scrolled to. */
        FUNCTION()
        RUNTIME_API FVector2 GetScrollRange(SUIElement Element);

        FUNCTION()
        RUNTIME_API void ScrollElementTo(SUIElement Element, FVector2 Offset, bool bSmooth = false);

        FUNCTION()
        RUNTIME_API void ScrollIntoView(SUIElement Element, EUIScrollTo Vertical = EUIScrollTo::Nearest, EUIScrollTo Horizontal = EUIScrollTo::Nearest, bool bSmooth = false);

        /** Shows a row of a list made with data-for, even one that does not exist yet. List is the element around the rows. */
        FUNCTION()
        RUNTIME_API void ScrollToRow(SUIElement List, int32 Row, EUIScrollTo Place = EUIScrollTo::Nearest, bool bSmooth = false);

        //~ Text fields

        /** Selects characters of a text field and puts the cursor behind them. A negative end stands for the end of the text. */
        FUNCTION()
        RUNTIME_API bool SelectText(SUIElement Element, int32 Begin = 0, int32 End = -1);

        /** The first selected character and the one behind the last, the same twice when there is only a cursor. Negative for anything but a text field. */
        FUNCTION()
        RUNTIME_API FIntVector2 GetTextSelection(SUIElement Element);

        /** The value of a named field while a submit event is being handled, empty for one that was not filled in. */
        FUNCTION()
        RUNTIME_API FString GetSubmittedValue(SUIElement Form, const FString& Field);

        FUNCTION(ScriptInternal)
        RUNTIME_API void AnswerFunction(uint64 Call, const FString& Answer);

        /** The listener's FScriptDelegateBase, which script binds its handler to. */
        FUNCTION()
        RUNTIME_API uint64 GetEventListenerDelegate(SUIEventListener Listener);

        FUNCTION()
        RUNTIME_API void DestroyDataModel(SUIDataModel Model);

        /** Registers a scalar variable and returns its field id, or -1 on failure. */
        FUNCTION()
        RUNTIME_API int32 BindScalar(SUIDataModel Model, const FString& Name, EUIVarType Type);

        /** Registers a command for data-event-* and returns the id it is passed back under, or -1 on failure. */
        FUNCTION()
        RUNTIME_API int32 BindCommand(SUIDataModel Model, const FString& Name);

        FUNCTION()
        RUNTIME_API void SetNumber(SUIDataModel Model, int32 Field, double Value);

        FUNCTION()
        RUNTIME_API void SetString(SUIDataModel Model, int32 Field, const FString& Value);

        /** Shows the variable's new value on the next update. */
        FUNCTION()
        RUNTIME_API void MarkDirty(SUIDataModel Model, int32 Field);

        FUNCTION()
        RUNTIME_API void MarkAllDirty(SUIDataModel Model);

        //~ Data model lists, the array-of-struct variables data-for iterates

        /** Returns the list's field id, or -1. */
        FUNCTION()
        RUNTIME_API int32 BindList(SUIDataModel Model, const FString& Name);

        /** Adds a named column that a page reads as {{ item.Name }} and returns its index. */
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
