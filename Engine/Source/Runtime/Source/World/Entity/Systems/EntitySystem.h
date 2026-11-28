#pragma once

#include "World/ECS/Registry.h"

#include "SystemContext.h"
#include "SystemAccess.h"
#include "RunCondition.h"
#include "Scripting/ScriptCallback.h"
#include "Containers/FunctionRef.h"
#include "Containers/HashTable.h"
#include "Containers/Vector.h"
#include "Core/Object/Class.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/UpdateStage.h"
#include "EntitySystem.generated.h"

namespace Lumina
{
    class CSaveGame;
    class CWorld;

    // Bevy's configure_sets, the order and conditions a set gives every system that joins it. Any system may configure any set, and the world merges them.
    struct FSystemSetConfig
    {
        FName                  Set;
        TVector<FName>         RunsAfter;
        TVector<FName>         RunsBefore;
        TVector<FRunCondition> Conditions;

        FSystemSetConfig& After(FName System) { RunsAfter.Add(System); return *this; }
        FSystemSetConfig& Before(FName System) { RunsBefore.Add(System); return *this; }
        FSystemSetConfig& RunIf(FRunCondition Condition) { Conditions.Add(Move(Condition)); return *this; }
    };

    // One stage-scheduled worker over a world's component store, instanced once per world.
    REFLECT(Scriptable)
    class RUNTIME_API CEntitySystem : public CObject
    {
        GENERATED_BODY()

    public:

        // Opens member registration, so the queries, resources and events a system holds declare themselves as they are built.
        CEntitySystem();

        //~ Lifecycle.

        // Answered on the default object before an instance exists, so a system can decline a world.
        FUNCTION()
        virtual bool ShouldCreate() { return true; }

        // Declares this system's stages and ordering, before it is scheduled and before any startup; members declare the access.
        FUNCTION()
        virtual void Configure() {}

        // Runs once on the main thread when the world starts, after every system has been created and configured.
        FUNCTION()
        virtual void OnStartup(const SExclusiveContext& Context) {}

        // Runs every frame on each stage this system required, possibly on a worker thread.
        FUNCTION()
        virtual void OnUpdate(const SSystemContext& Context) {}

        // Asked on the main thread as each stage starts; by default a system has work when any query it holds matches or any event reader has unread events, skipping members passed to ExcludeFromHasWork.
        FUNCTION()
        virtual bool HasWork(const SSystemContext& Context);

        // Runs once on the main thread when the world tears down, or when this system is disabled.
        FUNCTION()
        virtual void OnTeardown(const SExclusiveContext& Context) {}

        // The world is about to be captured into SaveGame, so state kept outside SaveGame fields can be folded in.
        FUNCTION()
        virtual void OnWorldSaving(CSaveGame* SaveGame) {}

        // SaveGame just restored the world, so anything this system derived from saved fields is stale.
        FUNCTION()
        virtual void OnWorldRestored(CSaveGame* SaveGame) {}

        //~ Scheduling, called from Configure.

        // Schedules this system in Stage, where only the systems it declares to run after or before order it.
        FUNCTION()
        void RequireUpdate(EUpdateStage Stage);

        // Runs after the named system and any system deriving from it, in every stage both tick in. A name reaches a system in a module this one does not link.
        FUNCTION()
        void RunsAfterSystem(FName System);

        FUNCTION()
        void RunsBeforeSystem(FName System);

        // Answers to Set as well as its class names, so one RunsAfterSystem or RunsBeforeSystem orders against every member.
        FUNCTION()
        void JoinSet(FName Set);

        // Promises this system never defers a structural change or callable, so a system ordered after it starts without waiting for a flush.
        FUNCTION()
        void QueuesNoCommands();

        // Bevy's run_if, asked with HasWork as each stage starts; every condition must pass, and a skipped run leaves the last run where it was.
        void RunIf(FRunCondition Condition);

        // Orders and gates every member of Set, which this system need not join. Cleared with the rest of this system's declarations when it is configured again.
        FSystemSetConfig& ConfigureSet(FName Set);
        const TVector<FSystemSetConfig>& GetSetConfigs() const { return SetConfigs; }
        uint32 GetLastRunTick() const { return LastRunTick; }

        // RunIf for C#, whose closure answers nonzero to run and is handed this system's last run tick.
        FUNCTION(ScriptInternal)
        void RunIfScript(SScriptCallback Condition);

        // ConfigureSet for C#, one clause per call.
        FUNCTION(ScriptInternal)
        void SetRunsAfter(FName Set, FName System);

        FUNCTION(ScriptInternal)
        void SetRunsBefore(FName Set, FName System);

        FUNCTION(ScriptInternal)
        void SetRunIfScript(FName Set, SScriptCallback Condition);

        // The world a C# run condition reads its resources from, taken while Configure runs.
        FUNCTION(ScriptInternal)
        uint64 GetOwningWorldHandle() const { return reinterpret_cast<uint64>(OwningWorld); }

        template<typename... Ts>
        void RunsAfter() { (RunsAfterSystem(Ts::StaticClass()->GetName()), ...); }

        template<typename... Ts>
        void RunsBefore() { (RunsBeforeSystem(Ts::StaticClass()->GetName()), ...); }

        //~ C# entry points.

        // Named rather than typed, for a C# system member declaring a component or event it only knows by name.
        FUNCTION(ScriptInternal)
        void DeclareWrite(FName Component);

        FUNCTION(ScriptInternal)
        void DeclareRead(FName Component);

        // A C# system member's native block, bound to the world and asked for work like a C++ member; LuminaSharp's SystemParamBlock lays it out.
        FUNCTION(ScriptInternal)
        void DeclareManagedParam(void* Param);

        //~ Driver.

        bool RunsInStage(EUpdateStage Stage) const { return (StageMask & (1u << (uint32)Stage)) != 0; }
        const TVector<FName>& GetRunsAfter() const { return After; }
        const TVector<FName>& GetRunsBefore() const { return Before; }
        const TVector<FName>& GetSets() const { return Sets; }
        const FSystemAccess& GetAccess() const { return Access; }

        // Set by the driver before Configure runs.
        void SetOwningWorld(CWorld* InWorld) { OwningWorld = InWorld; }

        // Binds the members, runs Configure, and gathers what the members declare into the access set.
        void ConfigureSystem();

        // True when a member has access to add, so the world reconfigures this system between update stages.
        bool NeedsRedeclare() const;
        void UnbindParams();

        bool HasStarted() const { return bStarted; }
        void MarkStarted() { bStarted = true; }

        // The world calls this after OnUpdate, so every member that keeps a last run measures from the end of this one.
        void CompleteParamRuns();

        // Every run condition and then HasWork, which the world asks on the main thread as each stage starts.
        NODISCARD bool ShouldRun(const SSystemContext& Context);

        // Stamped by the world, which keeps a segment of systems this cheap on the calling thread.
        uint64 GetLastUpdateCycles() const { return LastUpdateCycles; }
        void SetLastUpdateCycles(uint64 Cycles) { LastUpdateCycles = Cycles; }

    protected:

        CWorld* GetOwningWorld() const { return OwningWorld; }

        // Called from Configure for lookup-only members, so the default HasWork asks only the members that drive the update.
        template<typename... TParams>
        void ExcludeFromHasWork(const TParams&... Members) { (ExcludeParamFromHasWork(&Members), ...); }

        // Set by CExclusiveSystem, so the system always runs alone.
        bool                bExclusiveClass = false;

    private:

        friend RUNTIME_API void RegisterSystemParam(void* Param, const FSystemParamOps& Ops);

        void ExcludeParamFromHasWork(const void* Param);

        TVector<FRunCondition> Conditions;
        TVector<FSystemSetConfig> SetConfigs;
        uint32 LastRunTick = 0;
        uint64 LastUpdateCycles = 0;

        struct FRegisteredParam
        {
            void*                  Param = nullptr;
            const FSystemParamOps* Ops   = nullptr;
            bool                   bCountsAsWork = true;
        };

        TVector<FRegisteredParam> Params;

        CWorld*             OwningWorld = nullptr;
        TVector<FName>      After;
        TVector<FName>      Before;
        TVector<FName>      Sets;
        FSystemAccess       Access;
        uint8               StageMask = 0;
        bool                bStarted = false;
    };

    // Language agnostic like the world subsystem driver, so a C# system costs nothing beyond its class.
    namespace EntitySystems
    {
        // Creates and configures any system class not already instanced and not named in Disabled.
        RUNTIME_API int32 CreateMissing(CWorld& World, const THashSet<FName>& Disabled, TVector<TStrongObjectPtr<CEntitySystem>>& Out);

        // Tears down the systems backed by a script class, so a hot reload can rebuild them.
        RUNTIME_API void DropScripted(const SSystemContext& Context, TVector<TStrongObjectPtr<CEntitySystem>>& Systems);

        // Tears down the systems whose HostOnly, ClientOnly or Cosmetic no longer fits the world, after its net mode changed.
        RUNTIME_API void DropOutsideRealm(const SSystemContext& Context, CWorld& World, TVector<TStrongObjectPtr<CEntitySystem>>& Systems);

        // Tears down the systems the editor just disabled.
        RUNTIME_API void DropDisabled(const SSystemContext& Context, const THashSet<FName>& Disabled, TVector<TStrongObjectPtr<CEntitySystem>>& Systems);

        // Runs OnStartup on every system that has not had it yet.
        RUNTIME_API void StartupPending(const SSystemContext& Context, TVector<TStrongObjectPtr<CEntitySystem>>& Systems);

        // Every system class in the process, for the editor's system list. Includes disabled ones.
        RUNTIME_API void ForEachSystemClass(TFunctionRef<void(CClass*)> Visitor);

        // Runs OnTeardown on each and empties the list.
        RUNTIME_API void DestroyAll(const SSystemContext& Context, TVector<TStrongObjectPtr<CEntitySystem>>& Systems);

        // The first system whose class derives from Class, or null.
        RUNTIME_API CEntitySystem* Find(const TVector<TStrongObjectPtr<CEntitySystem>>& Systems, const CClass* Class);
    }
}
