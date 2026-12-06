#include "$EDITORMODULEModule.h"

#include "Core/Module/ModuleManager.h"
#include "Log/Log.h"

using namespace Lumina;

IMPLEMENT_MODULE(F$EDITORMODULEModule, "$EDITORMODULE");

void F$EDITORMODULEModule::StartupModule()
{
    LOG_INFO("[$PLUGINNAME] Editor module ready");

    // Customize the editor here, such as FEditorToolRegistry::Get().RegisterAssetEditor<CMyAsset, FMyAssetEditorTool>("$PLUGINNAME").
}

void F$EDITORMODULEModule::ShutdownModule()
{
    LOG_INFO("[$PLUGINNAME] Editor module shutdown");
}
