#pragma once

#include "Core/Windows/WindowInput.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    // The input of one window that GLFW leaves out, which are fingers and what an input method puts together.
    class FPlatformWindowInput
    {
    public:

        struct FHandlers
        {
            TFunction<void(const FTextEditInput&)> TextEdit;
            TFunction<void(const FTouchInput&)>    Touch;
            TFunction<void(uint32)>                Char;
        };

        // The GLFW window has to outlive this.
        FPlatformWindowInput(void* InWindow, FHandlers&& InHandlers);
        ~FPlatformWindowInput();
        LE_NO_COPYMOVE(FPlatformWindowInput);

        void SetTextEntry(ETextEntry InEntry, const FVector4& InCaret);
        void SetTakesTouch(bool bTakes);
        // Whether the mouse event being handled only stands for a finger that was reported already.
        NODISCARD bool IsMouseFromTouch() const;

    private:

        struct FHook;

        void*      Window = nullptr;
        FHandlers  Handlers;
        FVector4   Caret{ 0.0f, 0.0f, 0.0f, 0.0f };
        ETextEntry Entry = ETextEntry::System;
        bool       bTakesTouch = false;
    };
}
