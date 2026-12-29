#include "RuntimePCH.h"
#include "ApplicationGlobalState.h"

#include "Core/Assertions/Assert.h"
#include "Core/Module/ModuleCompatibility.h"
#include "Core/Threading/Thread.h"
#include "Log/Log.h"
#include "Memory/Memory.h"
#include "Platform/Process/PlatformProcess.h"

#include <cstdlib>

namespace Lumina
{
    namespace
    {
        bool bGlobalStateInitialize = false;
    }
    
    FApplicationGlobalState::FApplicationGlobalState(char const* MainThreadName)
    {
        ASSERT(!bGlobalStateInitialize);
        
        Threading::Initialize(MainThreadName == nullptr ? "Main Thread" : MainThreadName);
        Logging::Init();

        // Here because every program starts with this object, before it shares any engine type that a stale one lays out differently.
        if (const FString Problem = FindStaleProgram(); !Problem.IsEmpty())
        {
            LOG_ERROR("This program {}.", Problem);
            Platform::ShowStartFailure(Format("This program {}.", Problem));
            Logging::Shutdown();
            std::_Exit(1);
        }

        bGlobalStateInitialize = true;
    }

    FApplicationGlobalState::~FApplicationGlobalState()
    {
        ASSERT(bGlobalStateInitialize);
        bGlobalStateInitialize = false;

        Logging::Shutdown();
        Threading::Shutdown();
    }
}
