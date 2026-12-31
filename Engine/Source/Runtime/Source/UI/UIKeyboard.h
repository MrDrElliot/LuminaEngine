#pragma once

#include "Events/KeyCodes.h"
#include "Input/Gamepad.h"
#include "UI/UITypes.h"

namespace Lumina
{
    class CWorld;
    class FEvent;
    class FUIPageLock;
    enum EUISide : uint8;
    struct FUIDocument;
    struct FUIElement;

    // Keys on the screen for a player without a keyboard. They send what real ones would, so nobody else has to know of them.
    class FUIKeyboard
    {
    public:

        // Opens the keys once a gamepad put somebody into a text field, and closes them after that field was left.
        void Follow(CWorld& World);
        // For the field in use, whatever the player holds.
        void Open(CWorld& World);
        void Close(CWorld& World);
        NODISCARD bool IsOpen() const { return Page != 0; }

        // Works the keys with the pad and keeps all of it from everybody else meanwhile. Returns whether they are open.
        bool TakePad(CWorld& World, FGamepadState& Pad, float DeltaSeconds);
        // Lets the keys open again on a field they were closed on.
        void FieldPressed() { Considered = 0; }
        // Whoever has a real keyboard does not need this one.
        void KeyPressed(CWorld& World);

    private:

        struct FCommand;
        enum class EShift : uint8 { Off, Once, Locked };

        static const FCommand kCommands[];

        NODISCARD FUIDocument* FindPage(const CWorld& World, const FUIPageLock& Pages) const;
        void Build(CWorld& World, FUIDocument& Document, bool bNumbers);
        // Puts the signs of the layout in use on the keys.
        void ShowLayout(FUIDocument& Document);
        void ShowTyped(FUIDocument& Document, const FUIElement& Field) const;
        void Select(FUIDocument& Document, FUIElement* Key);
        void SelectNearest(FUIDocument& Document, FVector2 Point);
        void Step(FUIDocument& Document, EUISide Side);
        void Run(CWorld& World, const FCommand& Command);
        void Press(CWorld& World, const FUIElement& Key);
        void Send(FEvent& Event);
        void SendKey(EKey Key);
        void SendText(FStringView Text);

        // The page with the keys while they are open.
        uint64         Page = 0;
        // The key the pad is on.
        uint64         Selected = 0;
        // The last field it was decided for whether to open.
        uint64         Considered = 0;
        FName          Layout;
        TVector<FName> Layouts;
        EShift         Shift = EShift::Off;
        bool           bSending = false;
        // A button that goes on doing the same while it is held down.
        EGamepadButton Held = EGamepadButton::Num;
        float          UntilRepeat = 0.0f;
        FTakenButtons  Taken;
    };
}
