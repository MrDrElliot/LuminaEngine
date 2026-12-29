#include "RuntimePCH.h"
#include "SaveGameSystem.h"

#include "SaveGameLibrary.h"
#include "SaveStorage.h"
#include "Containers/Algorithm.h"
#include "Platform/Time/PlatformTime.h"
#include "World/World.h"

namespace Lumina
{
    void CSaveGameSystem::Configure()
    {
        // Paused too, since a pause menu is where a player usually saves and loads.
        RequireUpdate(EUpdateStage::FrameEnd);
        RequireUpdate(EUpdateStage::Paused);
    }

    void CSaveGameSystem::OnExclusiveUpdate(const SExclusiveContext& Context)
    {
        for (const SSaveGameRequestEvent& Request : Requests.Read())
        {
            Queued.Add(Request);
        }

        CWorld* const World = Context.GetWorld();
        while (true)
        {
            while (!Queued.IsEmpty() && CanStart(Queued[0]))
            {
                Start(World, Queued[0]);
                Queued.RemoveAt(0);
            }
            if (Running.IsEmpty() || !(IsAnswered(Running[0]) || HasTimedOut(Running[0])))
            {
                return;
            }
            const FRunning Done = Move(Running[0]);
            Running.RemoveAt(0);
            Finish(World, Done);
        }
    }

    bool CSaveGameSystem::HasWork(const SSystemContext& Context)
    {
        return Super::HasWork(Context) || (!Running.IsEmpty() && (IsAnswered(Running[0]) || HasTimedOut(Running[0])));
    }

    bool CSaveGameSystem::CanStart(const SSaveGameRequestEvent& Request) const
    {
        // A save captures the world as it is now, but one behind a load belongs to the world that load is about to restore.
        return Running.IsEmpty() || (Request.Action == ESaveGameAction::Save
            && Algo::AllOf(Running, [](const FRunning& Other) { return Other.Request.Action == ESaveGameAction::Save; }));
    }

    void CSaveGameSystem::Start(CWorld* World, const SSaveGameRequestEvent& Request)
    {
        FRunning Started{ .Request = Request, .StartSeconds = PlatformTime::Seconds() };
        if (Request.Action == ESaveGameAction::Load)
        {
            Started.Ticket = SaveGame::BeginLoadFromSlot(Request.SlotName, Request.UserIndex);
        }
        else if (Request.SaveGame.Get() == nullptr)
        {
            LOG_WARN("A save request for slot '{}' carried no save game.", *Request.SlotName);
        }
        else if (Request.SaveGame->CaptureWorld(World))
        {
            Started.Ticket = SaveGame::BeginSaveToSlot(Request.SaveGame.Get(), Request.SlotName, Request.UserIndex);
        }
        Running.Add(Move(Started));
    }

    void CSaveGameSystem::Finish(CWorld* World, const FRunning& Done) const
    {
        const SSaveGameRequestEvent& Request = Done.Request;
        SSaveGameCompletedEvent Completed;
        Completed.Action     = Request.Action;
        Completed.SlotName   = Request.SlotName;
        Completed.UserIndex  = Request.UserIndex;
        Completed.SaveGame   = Request.Action == ESaveGameAction::Save ? Request.SaveGame : nullptr;
        Completed.bSucceeded = Done.Ticket != nullptr && IsAnswered(Done) && Done.Ticket->bSucceeded;

        if (!IsAnswered(Done))
        {
            LOG_ERROR("The save storage never answered for slot '{}', so the request is given up on.", Request.SlotName);
        }
        else if (Completed.bSucceeded && Request.Action == ESaveGameAction::Load)
        {
            Completed.SaveGame   = SaveGame::LoadGameFromBytes(Done.Ticket->Bytes);
            Completed.bSucceeded = Completed.SaveGame != nullptr
                && (!Completed.SaveGame->HasWorldState(World) || Completed.SaveGame->RestoreWorld(World));
        }
        Completions.Send(Completed);
    }

    bool CSaveGameSystem::IsAnswered(const FRunning& Request)
    {
        return Request.Ticket == nullptr || Request.Ticket->bAnswered.load(std::memory_order_acquire);
    }

    bool CSaveGameSystem::HasTimedOut(const FRunning& Request)
    {
        // Long enough for a slow connection, since giving up on a save that then lands is worse than waiting.
        constexpr double kGiveUpSeconds = 60.0;
        return PlatformTime::Seconds() - Request.StartSeconds > kGiveUpSeconds;
    }
}
