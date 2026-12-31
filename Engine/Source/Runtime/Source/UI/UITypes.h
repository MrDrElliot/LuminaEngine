#pragma once

#include "Core/Object/ObjectMacros.h"
#include "Platform/GenericPlatform.h"
#include "UITypes.generated.h"

namespace Lumina
{
    // Numbers cross as double and are coerced back to this type, so {{ Health }} formats as an int.
    REFLECT()
    enum class EUIVarType : int32
    {
        Bool   = 0,
        Int    = 1,
        Float  = 2,
        Double = 3,
        String = 4,
    };

    /** Where in the view something ends up that is scrolled to. */
    REFLECT()
    enum class EUIScrollTo : uint8
    {
        // As little as it takes, and not at all for what can be seen already.
        Nearest,
        Start,
        Center,
        End,
    };

    // Each of these names something in the UI by number, so using one that is gone does nothing.

    /** A document loaded onto a world's screen. Valid until it is unloaded. */
    REFLECT()
    struct RUNTIME_API SUIDocument
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        uint64 Handle = 0;
    };

    /** An element inside a loaded document. Valid while it is part of that document. */
    REFLECT()
    struct RUNTIME_API SUIElement
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        uint64 Handle = 0;
    };

    /** One element event listener, which goes at the latest with the world's UI. */
    REFLECT()
    struct RUNTIME_API SUIEventListener
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        uint64 Handle = 0;
    };

    /** A named data model registered with a world's UI. */
    REFLECT()
    struct RUNTIME_API SUIDataModel
    {
        GENERATED_BODY()

        PROPERTY(Hidden)
        uint64 Handle = 0;
    };

    // C# mirrors the layout of everything below.

    // One element event as a script listener receives it.
    struct FUIEventData
    {
        int32       Id = 0;
        // 1 on the way down, 2 at the element itself and 4 on the way up.
        int32       Phase = 0;
        SUIElement  CurrentElement;
        SUIElement  TargetElement;
        float       MouseX = 0.0f;
        float       MouseY = 0.0f;
        int32       MouseButton = -1;
        // An EKey.
        int32       KeyIdentifier = 0;
        // 1 for control, 2 for shift, 4 for alt and 8 for the system key.
        int32       Modifiers = 0;
        // Of Text.
        int32       TextLen = 0;
        // What was typed, the new value of a control, the property that is done changing or what a custom event was sent with.
        const char* Text = nullptr;
        SUIElement  DraggedElement;
        // In lines, down and to the right.
        float       WheelX = 0.0f;
        float       WheelY = 0.0f;
    };

    // A value a page wrote into a script's data model.
    struct FUIDataSet
    {
        int32       Field = 0;
        int32       Type = 0;
        double      Number = 0.0;
        const char* Str = nullptr;
        int32       StrLen = 0;
    };

    struct FUIArg
    {
        const char* Ptr = nullptr;
        int32       Len = 0;
    };

    // A function a page called in one of its expressions.
    struct FUIFunctionCall
    {
        // Takes the answer through UI::AnswerFunction.
        uint64        Call = 0;
        const FUIArg* Args = nullptr;
        int32         ArgCount = 0;
        int32         Pad = 0;
    };

    // A command of a script's data model that a page ran.
    struct FUIDataEvent
    {
        int32         CommandId = 0;
        int32         ArgCount = 0;
        const FUIArg* Args = nullptr;
    };
}
