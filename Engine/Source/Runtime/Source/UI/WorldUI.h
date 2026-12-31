#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Memory/SmartPtr.h"
#include "Renderer/RHI.h"
#include "UI/Core/UIFunction.h"
#include "UI/UIKeyboard.h"
#include "UI/UIPages.h"
#include "UI/UIWidgetPointer.h"

namespace Lumina
{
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
        FUIPages                    Pages;
        // What the game added for pages to call, which widgets shown later need too.
        THashMap<FName, FUIFunction> Functions;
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
