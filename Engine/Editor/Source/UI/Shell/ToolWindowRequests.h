#pragma once

#include "Containers/String.h"
#include "Core/Math/Math.h"

namespace Lumina
{
    // Focus and placement asked for outside an ImGui frame, carried out during the next one.
    class FToolWindowRequests
    {
    public:

        void Focus(FString WindowName) { FocusTarget = Move(WindowName); }

        // Undocks the window first when it sits in the main layout, which takes an extra frame.
        void Float(FString WindowName, const FVector2& Position, const FVector2& Size);

        void Apply();

    private:

        struct FFloatRequest
        {
            FString  WindowName;
            FVector2 Position = FVector2(0.0f);
            FVector2 Size = FVector2(0.0f);
            bool     bUndockQueued = false;
        };

        void ApplyFocus();
        void ApplyFloat();

        FString         FocusTarget;
        FFloatRequest   PendingFloat;
    };
}
