#include "RuntimePCH.h"


#if LE_PLATFORM_WINDOWS
#include <windows.h>

#include "Memory/Memory.h"


BOOL APIENTRY DllMain(HMODULE, DWORD Reason, LPVOID)
{
    if (Reason == DLL_THREAD_DETACH)
    {
        Lumina::Memory::ReleaseThreadCache();
    }
    return TRUE;
}

#endif
