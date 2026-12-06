#include "GraphExampleEditorModule.h"

#include "Formula.h"
#include "FormulaEditorTool.h"
#include "Core/Module/ModuleManager.h"
#include "UI/Tools/EditorToolRegistry.h"

using namespace Lumina;

IMPLEMENT_MODULE(FGraphExampleEditorModule, "GraphExampleEditor");

namespace
{
    constexpr const char* kOwner = "GraphExample";
}

void FGraphExampleEditorModule::StartupModule()
{
    // Nodes and the factory are found through reflection, so the editor tool is the only thing to register.
    FEditorToolRegistry::Get().RegisterAssetEditor<CFormula, FFormulaEditorTool>(kOwner);
}

void FGraphExampleEditorModule::ShutdownModule()
{
    FEditorToolRegistry::Get().UnregisterAll(kOwner);
}
