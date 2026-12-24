#pragma once

#include "Containers/Function.h"
#include "Containers/String.h"

namespace Lumina
{
    class FEditorModalManager;
}

namespace Lumina
{
    // The dialogs that open a project or make a new one.
    class FProjectDialogs
    {
    public:

        FProjectDialogs(FEditorModalManager& InModals, TFunction<void(FStringView)> InLoadProject)
            : Modals(InModals)
            , LoadProject(Move(InLoadProject))
        {}
        LE_NO_COPYMOVE(FProjectDialogs);

        void ShowOpen();
        void ShowNew();

    private:

        // Its solution builds in the background, so this waits for it with a button that opens it.
        void ShowCreated(FString ProjectFile);

        NODISCARD bool DrawOpen();
        NODISCARD bool DrawNew();
        NODISCARD bool CreateProject();

        FEditorModalManager&            Modals;
        TFunction<void(FStringView)>    LoadProject;

        // Kept between openings, so going back to the list does not lose what was typed.
        FString                         NewName = "MyProject";
        FString                         NewFolder;
        FString                         NewError;
    };
}
