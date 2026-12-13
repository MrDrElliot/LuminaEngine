#pragma once

#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Simulation/SimulationSettings.h"
#include "World/Entity/Systems/SystemContext.h"
#include "SimulationLibrary.generated.h"

namespace Lumina
{
    class CWorld;

    // The FSimulation a C# system reaches through its SSystemContext, and the game reaches through its world. Every call is inert without a running session.
    namespace Simulation
    {
        //~ For systems in the Simulation stage.

        FUNCTION(ScriptInternal)
        RUNTIME_API bool IsRunning(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API uint32 GetTick(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API float GetTickSeconds(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API bool IsResimulating(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API uint32 GetNumPlayers(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API uint32 GetLocalPlayer(const SSystemContext& Context);

        // Null when there is no session or its input is not InputStruct, so a caller never reads the wrong type.
        FUNCTION(ScriptInternal)
        RUNTIME_API void* GetInput(const SSystemContext& Context, uint32 Player, FName InputStruct);

        FUNCTION(ScriptInternal)
        RUNTIME_API ECS::FEntity Spawn(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API void Destroy(const SSystemContext& Context, ECS::FEntity Entity);

        FUNCTION(ScriptInternal)
        RUNTIME_API ECS::FEntity FindEntity(const SSystemContext& Context, uint32 SimId);

        FUNCTION(ScriptInternal)
        RUNTIME_API void GetEntities(const SSystemContext& Context, TVector<ECS::FEntity>& Out);

        FUNCTION(ScriptInternal)
        RUNTIME_API uint32 RandomUInt32(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API int32 RandomRange(const SSystemContext& Context, int32 Min, int32 Max);

        FUNCTION(ScriptInternal)
        RUNTIME_API float RandomFloat(const SSystemContext& Context);

        FUNCTION(ScriptInternal)
        RUNTIME_API float RandomFloatRange(const SSystemContext& Context, float Min, float Max);

        FUNCTION(ScriptInternal)
        RUNTIME_API bool RandomBool(const SSystemContext& Context);

        //~ For the game.

        // A standalone world plays alone, a server hands its ready clients a session, and a client joins the one its host starts.
        FUNCTION(ScriptInternal)
        RUNTIME_API bool StartSession(CWorld* World, FName InputStruct, uint64 Seed);

        FUNCTION(ScriptInternal)
        RUNTIME_API bool IsSessionRunning(CWorld* World);

        FUNCTION(ScriptInternal)
        RUNTIME_API ESimulationMode GetMode(CWorld* World);

        FUNCTION(ScriptInternal)
        RUNTIME_API uint32 GetSessionPlayers(CWorld* World);

        FUNCTION(ScriptInternal)
        RUNTIME_API uint32 GetSessionLocalPlayer(CWorld* World);

        // The input the next stamped tick takes, written in place. Null when there is no session or its input is not InputStruct.
        FUNCTION(ScriptInternal)
        RUNTIME_API void* GetLocalInput(CWorld* World, FName InputStruct);

        FUNCTION(ScriptInternal)
        RUNTIME_API float GetInterpolationAlpha(CWorld* World);

        FUNCTION(ScriptInternal)
        RUNTIME_API uint32 GetCurrentTick(CWorld* World);

        FUNCTION(ScriptInternal)
        RUNTIME_API int64 GetConfirmedTick(CWorld* World);

        FUNCTION(ScriptInternal)
        RUNTIME_API uint32 GetRollbackCount(CWorld* World);

        FUNCTION(ScriptInternal)
        RUNTIME_API bool HasDesynced(CWorld* World);
    }
}
