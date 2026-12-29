#pragma once

#include "Containers/Function.h"
#include "Containers/String.h"

namespace Lumina
{
    class FBuildTool;
    class FEditorModalManager;
}

namespace Lumina
{
    // The dialogs that open a project or make a new one.
    class EDITOR_API FProjectDialogs
    {
    public:

        FProjectDialogs(FEditorModalManager& InModals, FBuildTool& InBuildTool, TFunction<void(FStringView)> InLoadProject)
            : Modals(InModals)
            , BuildTool(InBuildTool)
            , LoadProject(Move(InLoadProject))
        {}
        LE_NO_COPYMOVE(FProjectDialogs);

        void ShowOpen();
        void ShowNew();

    private:

        void ShowCreated(FString ProjectFile);

        NODISCARD bool DrawOpen();
        NODISCARD bool DrawNew();
        void StartCreating();
        void FinishCreating();

        FEditorModalManager&            Modals;
        FBuildTool&                     BuildTool;
        TFunction<void(FStringView)>    LoadProject;

        // Kept between openings, so going back to the list does not lose what was typed.
        FString                         NewName = "MyProject";
        FString                         NewFolder;
        FString                         NewError;
        FString                         CreatingFile;
    };
}
