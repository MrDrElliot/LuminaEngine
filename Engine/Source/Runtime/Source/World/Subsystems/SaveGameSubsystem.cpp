#include "RuntimePCH.h"
#include "World/Subsystems/SaveGameSubsystem.h"

#include "SaveGame/SaveGame.h"
#include "SaveGame/SaveGameEvents.h"
#include "World/World.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Class.h"
#include "Scripting/ScriptableObject.h"

namespace Lumina
{
    namespace
    {
        void SendRequest(CWorld* World, const SSaveGameRequestEvent& Request)
        {
            if (World == nullptr)
            {
                LOG_WARN("A save game request for slot '{}' was given no world.", *Request.SlotName);
                return;
            }
            ECS::SendEvent(World->GetEvents(), Request);
        }
    }

    void CSaveGameSubsystem::RequestSaveGame(CSaveGame* SaveGame, const FString& SlotName, int32 UserIndex)
    {
        SSaveGameRequestEvent Request;
        Request.Action    = ESaveGameAction::Save;
        Request.SlotName  = SlotName;
        Request.UserIndex = UserIndex;
        Request.SaveGame  = SaveGame;
        SendRequest(GetWorld(), Move(Request));
    }

    void CSaveGameSubsystem::RequestLoadGame(const FString& SlotName, int32 UserIndex)
    {
        SSaveGameRequestEvent Request;
        Request.Action    = ESaveGameAction::Load;
        Request.SlotName  = SlotName;
        Request.UserIndex = UserIndex;
        SendRequest(GetWorld(), Move(Request));
    }
}
