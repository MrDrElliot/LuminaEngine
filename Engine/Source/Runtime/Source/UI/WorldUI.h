#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Memory/SmartPtr.h"
#include "Renderer/RHI.h"
#include "UI/UIKeyboard.h"
#include "UI/UIWidgetPointer.h"

namespace Lumina
{
    class CEntityScript;
    class CWorld;
    class FUIObjectModel;

    namespace UIScripts
    {
        // A CUIScript's document and data model, held by the world the script lives in.
        struct FOpenUI
        {
            CEntityScript*             Script = nullptr;
            CWorld*                    World = nullptr;
            TSharedPtr<FUIObjectModel> Model;
            // The screen of the widget on the script's entity, or zero for the world's own.
            uint32                     Widget = 0;
            uint64                     Document = 0;
            FString                    Path;
            FString                    ModelName;
            // What the script asked for, kept across a reload that fails, so fixing the file brings the UI back.
            bool                       bWantShown = false;
            // The input mode lease this UI holds, so it is released even if Interactive changed since.
            uint64                     CursorLease = 0;
            int32                      Generation = -1;
        };
    }

    // A widget whose picture is out of date.
    struct FWidgetRenderJob
    {
        uint32         Screen = 0;
        RHI::FTextureH Target = {};
        FUIntVector2   Size{ 0, 0 };
        // Nothing was drawn to Target yet, while the widget did show something before.
        bool           bReplaced = false;
    };

    // What a world keeps about its user interface, whose pages belong to the UI manager.
    struct FWorldUI
    {
        // Zero until the first page is loaded.
        uint32                      Screen = 0;
        // Overrides the size pages are laid out in, which is the size of the picture otherwise.
        FUIntVector2                DisplaySize{ 0, 0 };
        uint64                      InlinePage = 0;
        TVector<UIScripts::FOpenUI> OpenScriptUIs;
        TVector<FWidgetRenderJob>   WidgetJobs;
        // The widget this world's budget starts at, which moves on so that the first ones are not always favored.
        uint32                      WidgetRenderCursor = 0;
        FUIWidgetPointer            WidgetPointer;
        FUIKeyboard                 Keyboard;

        uint32 NextWidgetRenderStart(uint32 JobCount)
        {
            const uint32 Start = WidgetRenderCursor % JobCount;
            WidgetRenderCursor = (Start + 1) % JobCount;
            return Start;
        }
    };
}
