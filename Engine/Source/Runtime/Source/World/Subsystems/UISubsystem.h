#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "Containers/Function.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Scripting/ScriptCallback.h"
#include "UI/UITypes.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "UISubsystem.generated.h"

namespace Lumina
{
    class CEntityScript;
    class FUIObjectModel;

    struct FUIData;

    // Works out one value from others, for expressions such as {{ Price | money }}.
    using FUIFunction = TFunction<FUIData(TSpan<const FUIData> Arguments)>;

    // One element event as a native handler sees it, with its elements as handles the UI library takes.
    struct FUIEvent
    {
        SUIElement Current;
        SUIElement Target;
        FVector2   Mouse = FVector2(0.0f);
        int32      MouseButton = -1;
        // An EKey.
        int32      KeyIdentifier = 0;
        bool       bCtrl = false;
        bool       bShift = false;
        bool       bAlt = false;
        bool       bMeta = false;
        // What was typed, the new value of a control or the property that is done changing.
        FString    Text;
        FVector2   Wheel = FVector2(0.0f);
        SUIElement Dragged;
    };

    using FUIEventHandler = TFunction<void(const FUIEvent&)>;

    // UI documents, their event listeners and data models.
    REFLECT()
    class RUNTIME_API CUISubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        /** The size pages are laid out in, which in the editor is that of the panel and not of the picture. */
        FUNCTION()
        FVector2 GetLayoutSize();

        // A viewport pixel, such as the mouse position, in the pixels UI is laid out in.
        FUNCTION()
        FVector2 ScreenToLayout(FVector2 ScreenPosition);

        // Where to put an element so it sits over a world point.
        FUNCTION()
        SScreenProjection WorldToLayout(FVector3 WorldLocation);

        /** True while the cursor is on an interface element, so a click to move can ignore that click. */
        FUNCTION()
        bool IsCursorOverUI();

        /** Shows keys to type on for the text field in use, as happens by itself when a gamepad put somebody there. */
        FUNCTION()
        void OpenKeyboard();

        FUNCTION()
        void CloseKeyboard();

        FUNCTION()
        bool IsKeyboardOpen();

        /** Turns the media rules written for a theme on or off on every page. */
        FUNCTION()
        void SetTheme(const FString& Name, bool bActive);

        FUNCTION()
        bool IsThemeActive(const FString& Name);

        //~ Documents

        /** Loads the page at a virtual path onto the world's screen. It starts hidden. */
        FUNCTION()
        SUIDocument LoadDocument(const FString& Path);

        /** SourceUrl resolves the document's relative includes such as stylesheets and images. */
        FUNCTION()
        SUIDocument LoadDocumentFromMemory(const FString& Rml, const FString& SourceUrl);

        FUNCTION()
        void UnloadDocument(SUIDocument Document);

        //~ Pages on widgets in the world. A UI script on the entity of one shows its page there.

        /** The page a widget's DocumentPath shows, loaded if it was not yet. */
        FUNCTION()
        SUIDocument GetWidgetDocument(ECS::FEntity Entity);

        /** The interactive widget the player points at, or null. */
        FUNCTION()
        ECS::FEntity GetPointedWidget();

        /** Presses what is pointed at on a widget as the left mouse button would, or lets go of it, for a game's own use key while it has the mouse. False when nothing there takes a press. */
        FUNCTION()
        bool PressWidget(bool bDown);

        /** Scrolls what is pointed at on a widget, down for more than zero. */
        FUNCTION()
        bool ScrollWidget(float Lines);

        /** Points at widgets along this ray until PointWithMouse, for a hand or a cursor of the game's own. */
        FUNCTION()
        void PointWithRay(FVector3 Origin, FVector3 Direction);

        /** Points at widgets with the mouse again, or from the middle of the view while that is captured. */
        FUNCTION()
        void PointWithMouse();

        //~ Event listeners

        FUNCTION()
        SUIEventListener AddEventListener(SUIElement Element, const FString& EventType);

        FUNCTION()
        void RemoveEventListener(SUIEventListener Listener);

        // Runs Handler for each EventType event on Element, and RemoveEventListener drops it like any other listener.
        SUIEventListener AddEventHandler(SUIElement Element, const FString& EventType, FUIEventHandler Handler);

        //~ Data models

        // OnSet gets an FUIDataSet and OnEvent an FUIDataEvent by address, and the model owns both from here.
        FUNCTION(ScriptInternal)
        SUIDataModel CreateDataModel(const FString& Name, SScriptCallback OnSet, SScriptCallback OnEvent);

        // Pages call it as {{ Name(Value) }} or {{ Value | Name }}. Add it before loading the pages that use it.
        void AddFunction(const FString& Name, FUIFunction Function);

        // Function gets an FUIFunctionCall by address.
        FUNCTION(ScriptInternal)
        void AddScriptFunction(const FString& Name, SScriptCallback Function);

        FUNCTION()
        void RemoveFunction(const FString& Name);

        // Binds Object's PROPERTY(Bind) values and FUNCTION(Bind) commands as a UI script's are, held until UnbindObject; an empty Name uses the class's model name.
        FUNCTION()
        SUIDataModel BindObject(CObject* Object, const FString& Name);

        FUNCTION()
        void UnbindObject(SUIDataModel Model);

        void OnTeardown() override;

    private:

        struct FBoundObject
        {
            uint64                     Handle = 0;
            TSharedPtr<FUIObjectModel> Model;
            TStrongObjectPtr<CObject>  Object;
        };

        void Release(FBoundObject& Bound);

        TVector<FBoundObject> BoundObjects;
        uint64                NextBoundObject = 1;
    };
}
