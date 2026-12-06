#pragma once

#include "Core/Module/ModuleInterface.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    class FSteamPlatform;

    // Owns Steam for the process and offers it to the Networking plugin as a transport.
    class FSteamNetworkingModule : public IModuleInterface
    {
    public:

        void StartupModule() override;
        void ShutdownModule() override;

    private:

        TUniquePtr<FSteamPlatform> Platform;
    };
}
