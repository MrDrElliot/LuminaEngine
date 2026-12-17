#pragma once

#include "Core/Object/ObjectHandleTyped.h"

namespace Lumina
{
    class CFont;

    namespace Fonts
    {
        // Bakes the engine's default font (Lexend), which FEngine creates once and holds.
        RUNTIME_API TStrongObjectPtr<CFont> CreateDefaultFont();

        // The font world text falls back to when it has no usable one, null with no engine or on a headless one.
        RUNTIME_API CFont* GetDefaultFont();
    }
}
