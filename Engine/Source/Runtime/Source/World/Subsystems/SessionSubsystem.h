#pragma once

#include "Containers/Vector.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Core/Object/ObjectMacros.h"
#include "Networking/NetSession.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "SessionSubsystem.generated.h"

namespace Lumina
{
    // Creating, finding and joining sessions on whichever services are running, such as the local network and Steam. The session itself belongs to the process and outlives this world.
    REFLECT()
    class RUNTIME_API CSessionSubsystem : public CWorldSubsystem
    {
        GENERATED_BODY()

    public:

        // The session was listed, or with false no service could list it.
        PROPERTY(Hidden)
        TScriptDelegate<bool> OnSessionCreated;

        // A search finished with this many sessions, read with GetFoundSessions.
        PROPERTY(Hidden)
        TScriptDelegate<int32> OnSessionsFound;

        // Lists a session and, when the settings name a map, opens it as a listen server. A session this process is already in is left first.
        FUNCTION()
        bool CreateSession(const SNetSessionSettings& Settings);

        // Starts a search on one service, or on all of them when Service is empty. False when nothing could search.
        FUNCTION()
        bool FindSessions(const FString& Service);

        FUNCTION()
        bool IsFindingSessions();

        // What the last search found, nearest first, good until the next search starts.
        TSpan<const SNetSessionInfo> GetFoundSessions();

        FUNCTION()
        int32 GetFoundSessionCount();

        // One of the found sessions, or null past the end.
        FUNCTION()
        const SNetSessionInfo* GetFoundSession(int32 Index);

        // Dials a found session. Options are what the host reads from the joining player, such as password=secret?name=Ada.
        FUNCTION()
        bool JoinSession(const SNetSessionInfo& Session, const FString& Options);

        // Takes a created session off every list, or leaves a joined one. The world keeps running, so open another level to leave the game too.
        FUNCTION()
        void LeaveSession();

        FUNCTION()
        bool IsInSession();

        // The session this process created or joined, kept current on the host as players come and go, or null.
        FUNCTION()
        const SNetSessionInfo* GetSession();
    };
}
