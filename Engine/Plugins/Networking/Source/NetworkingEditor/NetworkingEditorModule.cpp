#include "NetworkingEditorModule.h"

#include "NetworkEditorTool.h"
#include "Core/Engine/Engine.h"
#include "Core/Module/ModuleManager.h"
#include "LuminaEditor.h"
#include "Log/Log.h"
#include "UI/EditorUI.h"
#include "UI/Tools/ToolsMenuRegistry.h"

using namespace Lumina;

IMPLEMENT_MODULE(FNetworkingEditorModule, "NetworkingEditor");

void FNetworkingEditorModule::StartupModule()
{
    FToolsMenuEntry Entry;
    Entry.Label    = LE_ICON_LAN " Network";
    Entry.IsActive = []() -> bool
    {
        FEditorUI* UI = FEditorUI::Get();
        return UI != nullptr && UI->IsToolActive<FNetworkEditorTool>();
    };
    Entry.OnToggle = []()
    {
        if (FEditorUI* UI = FEditorUI::Get())
        {
            UI->ToggleTool<FNetworkEditorTool>(UI);
        }
    };

    ToolsMenuHandle = FToolsMenuRegistry::Get().Register(Move(Entry));
}

void FNetworkingEditorModule::ShutdownModule()
{
    // Before the DLL goes, since the entry holds callables whose code lives here.
    FToolsMenuRegistry::Get().Unregister(ToolsMenuHandle);
    ToolsMenuHandle = 0;
}
