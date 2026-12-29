#pragma once

#include "SaveGameEvents.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Memory/SmartPtr.h"
#include "World/ECS/EventQueue.h"
#include "World/Entity/Systems/ExclusiveSystem.h"
#include "SaveGameSystem.generated.h"

namespace Lumina
{
    struct FSaveTicket;

    // Runs the queued SSaveGameRequestEvents alone at the end of a frame, where restoring can destroy and spawn safely, and finishes each once its storage answers.
    REFLECT()
    class RUNTIME_API CSaveGameSystem : public CExclusiveSystem
    {
        GENERATED_BODY()

    public:

        void Configure() override;
        void OnExclusiveUpdate(const SExclusiveContext& Context) override;
        bool HasWork(const SSystemContext& Context) override;

    private:

        // A request handed to the storage, with a null ticket when it failed before it got there.
        struct FRunning
        {
            SSaveGameRequestEvent         Request;
            TSharedPtr<const FSaveTicket> Ticket;
            double                        StartSeconds = 0.0;
        };

        bool CanStart(const SSaveGameRequestEvent& Request) const;
        void Start(CWorld* World, const SSaveGameRequestEvent& Request);
        void Finish(CWorld* World, const FRunning& Done) const;

        static bool IsAnswered(const FRunning& Request);
        static bool HasTimedOut(const FRunning& Request);

        // Both in the order they were asked for.
        TVector<SSaveGameRequestEvent> Queued;
        TVector<FRunning>              Running;

        ECS::TEventReader<SSaveGameRequestEvent>  Requests;
        ECS::TEventWriter<SSaveGameCompletedEvent> Completions;
    };
}
