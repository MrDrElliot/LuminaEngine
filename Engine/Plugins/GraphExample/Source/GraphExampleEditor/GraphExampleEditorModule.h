#pragma once

#include "Core/Module/ModuleInterface.h"

namespace Lumina
{
    class FGraphExampleEditorModule : public IModuleInterface
    {
    public:

        void StartupModule() override;
        void ShutdownModule() override;
    };
}
