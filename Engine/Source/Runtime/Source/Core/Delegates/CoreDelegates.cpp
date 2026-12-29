#include "RuntimePCH.h"
#include "CoreDelegates.h"

namespace Lumina
{
    TMulticastDelegate<void>                    FCoreDelegates::OnPreEngineInit;
    TMulticastDelegate<void>		            FCoreDelegates::OnPostEngineInit;
    TMulticastDelegate<void>                    FCoreDelegates::OnModuleLoaded;
    TMulticastDelegate<void, CWorld*, CWorld*>  FCoreDelegates::OnWorldTraveled;
    TMulticastDelegate<void, FStringView>       FCoreDelegates::OnContentFileModified;
    TMulticastDelegate<void, FStringView, FStringView> FCoreDelegates::OnContentFileRenamed;
    TMulticastDelegate<void, CClass*>           FCoreDelegates::OnSettingsSaved;
    TMulticastDelegate<void>                    FCoreDelegates::OnScriptsWillReload;

    SCoreDelegates& FCoreDelegates::Get()
    {
        static SCoreDelegates Events;
        return Events;
    }
}
