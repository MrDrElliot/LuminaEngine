#include "RuntimePCH.h"
#include "SteamNetworkingModule.h"

#include "Core/Module/ModuleManager.h"
#include "LuminaNetworkRuntime.h"
#include "SteamPlatform.h"

using namespace Lumina;

IMPLEMENT_MODULE(FSteamNetworkingModule, "SteamNetworkingRuntime");

void FSteamNetworkingModule::StartupModule()
{
    Platform = MakeUnique<FSteamPlatform>();
    FLuminaNetworkRuntime::Get().RegisterTransportProvider(Platform.get());
    FLuminaNetworkRuntime::Get().RegisterSessionService(Platform.get());
}

void FSteamNetworkingModule::ShutdownModule()
{
    FLuminaNetworkRuntime::Get().UnregisterSessionService(Platform.get());
    FLuminaNetworkRuntime::Get().UnregisterTransportProvider(Platform.get());
    Platform.reset();
}
