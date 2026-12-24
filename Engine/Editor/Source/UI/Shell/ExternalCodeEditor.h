#pragma once

#include "Containers/String.h"
#include "Settings/EditorSettings.h"

namespace Lumina
{
    // Opens source files in the code editor the Scripting settings name.
    class FExternalCodeEditor
    {
    public:

        // Falls back to whatever the OS opens File with when that editor is missing.
        void Open(FStringView File, int32 Line);

    private:

        FString FindConfiguredEditor();

        // Finding one starts a process, so the last one found is kept until the setting names another.
        FString         FoundExe;
        EScriptEditor   FoundFor = EScriptEditor::SystemDefault;
    };
}
