#include "RuntimePCH.h"
#ifdef __linux__

#include "Platform/Input/PlatformInput.h"

namespace Lumina
{
    FPlatformWindowInput::FPlatformWindowInput(void* InWindow, FHandlers&& InHandlers) : Window(InWindow), Handlers(Move(InHandlers)) {}
    FPlatformWindowInput::~FPlatformWindowInput() = default;

    void FPlatformWindowInput::SetTextEntry(ETextEntry InEntry, const FVector4& InCaret)
    {
        Entry = InEntry;
        Caret = InCaret;
    }

    void FPlatformWindowInput::SetTakesTouch(bool bTakes) { bTakesTouch = bTakes; }
    bool FPlatformWindowInput::IsMouseFromTouch() const { return false; }
}

#endif
