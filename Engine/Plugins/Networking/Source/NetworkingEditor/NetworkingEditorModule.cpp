#include "NetworkingEditorModule.h"

#include "NetworkEditorTool.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Engine/Engine.h"
#include "Core/Module/ModuleManager.h"
#include "LuminaEditor.h"
#include "Log/Log.h"
#include "UI/EditorUI.h"
#include "UI/Tools/ToolsMenuRegistry.h"

using namespace Lumina;

IMPLEMENT_MODULE(FNetworkingEditorModule, "NetworkingEditor");

namespace
{
    constexpr const char* kTrafficCommand = "Net.Traffic";

    void PrintTraffic(const FConsoleArgs& Args)
    {
        FEditorUI* UI = FEditorUI::Get();
        if (UI == nullptr)
        {
            return;
        }
        FNetworkEditorTool* Tool = UI->FindTool<FNetworkEditorTool>();
        if (Tool == nullptr)
        {
            UI->ToggleTool<FNetworkEditorTool>(UI);
            Args.Print("Opened the Network tool, which records from now on. Run this again to see what was sent.");
            return;
        }

        FNetTrafficView View;
        double Seconds = 5.0;
        for (int32 Index = 0; Index < Args.Num(); ++Index)
        {
            const FStringView Word = Args.Get(Index);
            if (Word == "received")     { View.bSent = false; }
            else if (Word == "entity")  { View.Group = ENetTrafficGroup::Entity; }
            else if (Word == "player")  { View.Group = ENetTrafficGroup::Player; }
            else                        { Seconds = Args.GetFloat(Index, static_cast<float>(Seconds)); }
        }
        Args.Print(Tool->DescribeTraffic(View, Seconds));
    }
}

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

    FConsoleRegistry::Get().RegisterCommand({ kTrafficCommand,
        "Lists what each networked world's traffic is made of over the last 5 seconds, and opens the Network tool if it is closed. Words after it narrow it down, such as received, entity, player or a number of seconds.",
        &PrintTraffic });
}

void FNetworkingEditorModule::ShutdownModule()
{
    FConsoleRegistry::Get().UnregisterCommand(kTrafficCommand);

    // Before the DLL goes, since the entry holds callables whose code lives here.
    FToolsMenuRegistry::Get().Unregister(ToolsMenuHandle);
    ToolsMenuHandle = 0;
}
