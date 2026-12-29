#pragma once

#include "Containers/Function.h"
#include "Containers/String.h"
#include "Containers/Vector.h"

namespace Lumina
{
    // One thing the title bar can do, described once for the menu that draws it and the palette that searches it.
    struct FEditorCommand
    {
        FString           Label;
        FString           Shortcut;
        FString           ToolTip;
        TFunction<void()> Run;
        bool              bChecked = false;
        bool              bEnabled = true;

        // What the palette runs instead for a window that is already open, which it brings to the front rather than closes.
        TFunction<void()> Reveal;

        const char*       Menu = "";
        const char*       Submenu = "";
        const char*       Heading = "";
        int32             Group = 0;
    };

    // Commands in menu order. Menu, Group and Submenu say where the ones added after them go.
    class EDITOR_API FEditorCommands
    {
    public:

        void Menu(const char* Name);

        // Set off from the commands before it by a line, under Heading when it has one.
        void Group(const char* Heading = "");

        // An empty Label goes back to the menu itself.
        void Submenu(const char* Label = "") { Current.Submenu = Label; }

        // The reference is good until the next Add.
        FEditorCommand& Add(FString Label, TFunction<void()> Run, FString Shortcut = {}, FString ToolTip = {});

        // Draws the items of one menu into the menu the caller has open.
        void DrawMenu(FStringView Name) const;

        NODISCARD TSpan<const FEditorCommand> GetAll() const { return Commands; }

    private:

        TVector<FEditorCommand> Commands;
        FEditorCommand          Current;
    };
}
