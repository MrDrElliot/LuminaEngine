#pragma once

#include <atomic>

#include "Containers/BoundedQueue.h"
#include "Containers/Deque.h"
#include "Containers/Tuple.h"
#include "Containers/FunctionRef.h"
#include "Containers/Span.h"
#include "Core/Delegates/Delegate.h"
#include "Assets/Asset.h"
#include "Core/Object/SubclassOf.h"
#include "Core/UpdateContext.h"
#include "Memory/SmartPtr.h"
#include "TaskSystem/Fork/ForkRuntime.h"

#include "World/ECS/CommandBus.h"
#include "World/ECS/EventQueue.h"
#include "World/ECS/Registry.h"
#include "World/ExternalEntities/ExternalEntities.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/VisibilityComponent.h"
#include "World/Entity/Systems/EntitySystem.h"
#include "World/Entity/Systems/SystemContext.h"
#include "World/Scene/RenderScene/RenderScene.h"
#include "World/Scene/RenderScene/TexturePaintTypes.h"
#include "World/Scene/RenderScene/VirtualTextureTypes.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "World/WorldContext.h"
#include "World/WorldDebugInterface.h"
#include "World/WorldTypes.h"

#include "Physics/PhysicsScene.h"
#include "Scripting/EntityScript.h"
#include "UI/WorldUIContext.h"
#include "Simulation/Simulation.h"

#include "Containers/Name.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Quat/Quat.h"
#include "Core/Math/Transform.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "World/ECS/Entity.h"

#include "World.generated.h"

namespace Lumina
{
    class CPhysicsSubsystem;
    class CInputSubsystem;
    class CTweenSubsystem;
    class CTimerSubsystem;
    class CMessageSubsystem;
    class CAnimationSubsystem;
    class CCameraSubsystem;
    class CNavigationSubsystem;
    class CPerceptionSubsystem;
    class CSequenceSubsystem;
    class CNetSubsystem;
    class CUISubsystem;
    class CDebugSubsystem;
    class CSpawnSubsystem;
    class CEnvironmentSubsystem;
    class CSaveGameSubsystem;
    class CSplineSubsystem;
    class CSessionSubsystem;
    class CLevelStreamingSubsystem;
    class CTexture;
    class CTextureRenderTarget;
    class FDebugDrawRenderer;
    struct FResolvedSceneView;
    struct SDefaultWorldSettings;
    struct SDestructibleComponent;
    struct SSceneFolderComponent;
    class CGeometryCollection;
    class CStaticMesh;

    // One system as scheduled in a stage, as the Gameplay Insights tool shows it. Reads and Writes are component type ids.
    struct FSystemScheduleEntry
    {
        FName           Name;
        TVector<uint32> Writes;
        TVector<uint32> Reads;
        // The systems in this stage that its declarations make it wait for.
        TVector<FName>  RunsAfter;
        uint8           Stage      = 0;     // EUpdateStage
        uint8           Batch      = 0;     // Parallel batch index within the stage
        uint8           BatchSize  = 1;     // Systems running together in that batch
        // Position in the stage's declared order, which holds whether or not the system has work this frame.
        uint16          Order      = 0;
        bool            bExclusive = false;
        bool            bManaged   = false;
        bool            bHasWork   = true;
    };

    REFLECT()
    class RUNTIME_API CWorld : public CAsset
    {
        GENERATED_BODY()

        friend class FWorldManager;
        friend struct SSystemContext;
        friend struct FWorldDebugInterface;
        friend struct SRenderComponent;

        // Defined only by tests, which drive systems by hand and need the context the world hands them.
        friend struct FWorldTestAccess;

    public:

        //~ Nested types.

        // One stage's systems in the order their declared dependencies give. Systems owns the instances and this only orders them.
        struct FStageSchedule
        {
            TVector<CEntitySystem*> Systems;

            // Row First, column Second, set when First has to finish before Second starts, directly or through other systems.
            TVector<uint8>          Precedes;

            bool MustPrecede(int32 First, int32 Second) const { return Precedes[First * Systems.Num() + Second] != 0; }
        };

        // One dependency level of a stage, which the editor shows as a batch. Indices are into an FStageSchedule.
        struct FSystemBatch
        {
            TVector<uint16> Members;

            // The flush-bounded segment it belongs to, so a report can show where the stage synchronizes.
            int32           Segment = 0;
        };

        // A run of systems with no flush inside it, each starting once its own predecessors finish. Indices are into an FStageSchedule.
        struct FSystemSegment
        {
            TVector<uint16>          Members;

            // Per member, the members that wait on it and how many members it waits on.
            TVector<TVector<uint16>> Successors;
            TVector<uint16>          PredecessorCounts;

            bool                     bExclusive = false;
        };

        // One reflected engine system as the World Editor's Systems panel lists it.
        struct FSystemInfo
        {
            TSubclassOf<CEntitySystem> Class;
            FName                 Name;
            bool                  bEnabled = true;
            TVector<EUpdateStage> Stages;
            // As declared, which a disabled system still reports.
            TVector<FName>        RunsAfter;
            TVector<FName>        RunsBefore;
            // The declared names no system class or set answers to, so they order nothing.
            TVector<FName>        UnknownOrder;
        };

        //~ Construction and the CObject contract.

        CWorld();
        ~CWorld() override;

        void Serialize(FArchive& Ar) override;

        // Both registries, so a world loaded but never initialized still shows what its entities hold.
        void VisitAdditionalObjectReferences(FObjectReferenceVisitor::FSlotFunc Func) override;

        void PreLoad() override;
        void PostLoad() override;
        void PreSave() override;


        static TStrongObjectPtr<CWorld> DuplicateWorld(CWorld* OwningWorld);

        //~ Lifecycle, from creation through the per-frame stages to teardown.

        // Must run before anything else is done with the world.
        void InitializeWorld(EWorldType InWorldType);

        // Destroys systems, components and entities.
        void TeardownWorld();

        // Runs the systems of the current update stage.
        void Update(const FUpdateContext& Context);

        // Steps physics on the game thread, between the PrePhysics and PostPhysics stages.
        void TickPhysics();

        // Sends the contact events the step recorded, right after it.
        void DispatchPhysicsEvents();

        // Resolves the camera and post process and fills the scene's frame state, before RenderView reads it.
        void Extract();

        void SetActive(bool bNewActive);

        bool IsSuspended() const { return !bActive; }

        // Seconds between frames while throttled, where 0 runs every frame.
        void SetUpdateInterval(double Seconds);

        double GetUpdateInterval() const { return UpdateIntervalSeconds; }

        // Latched once a frame in FWorldManager::BeginFrame, so every update stage of a frame agrees.
        bool IsTickingThisFrame() const { return bActive && !bThrottledThisFrame; }

        // Frees the render scene once suspended longer than GraceSeconds, returning whether it did.
        bool ReclaimIdleRenderer(double NowSeconds, double GraceSeconds);

        //~ Identity and networking.

        FUNCTION()
        NODISCARD EWorldType GetWorldType() const { return WorldType; }

        FUNCTION()
        NODISCARD bool IsGameWorld() const { return WorldType == EWorldType::Game; }

        // Tags the voices and listener moves this world makes, so the audio device can silence it while another world's window has focus.
        NODISCARD uint64 GetAudioOwner() const { return reinterpret_cast<uint64>(this); }

        // Present in a game world while the project enables deterministic simulation, null otherwise.
        NODISCARD FSimulation* GetSimulation() const { return Simulation.get(); }

        // Runs the Simulation stage once at the given tick, for FSimulation, which decides when and how often.
        void RunSimulationStage(float TickSeconds, uint32 Tick);

        FUNCTION()
        NODISCARD bool IsSimulating() const { return WorldType == EWorldType::Simulation; }

        // Set once FWorldManager::CreateWorldContext has registered the world.
        NODISCARD FWorldContext* GetWorldContext() const { return OwningContext; }
        
        FUNCTION()
        EUpdateStage GetUpdateStage() const;

        // Standalone when the world has no context.
        FUNCTION()
        NODISCARD ENetMode GetNetMode() const;

        // A load-test client, which gameplay drives itself instead of reading a person's input.
        FUNCTION()
        NODISCARD bool IsBotWorld() const;

        // True on a listen or dedicated server.
        FUNCTION()
        NODISCARD bool IsNetServer() const;

        // Zero on clients and standalone worlds.
        FUNCTION()
        NODISCARD int32 GetConnectedClientCount() const;

        // False headless, on a dedicated server and in a bot world, so cosmetic work can skip all three.
        FUNCTION()
        NODISCARD bool HasPresentation() const;

        //~ Time, pausing and dilation.

        FUNCTION(ScriptInternal)
        double GetWorldDeltaTime() const { return DeltaTime; }

        // The frame's time before dilation, for things such as cinematics that keep pace with the clock.
        FUNCTION()
        double GetRealDeltaTime() const { return RealDeltaTime; }

        FUNCTION(ScriptInternal)
        double GetTimeSinceWorldCreation() const { return TimeSinceCreation; }

        // Pauses systems and physics, while UI and systems in EUpdateStage::Paused keep running.
        FUNCTION()
        void SetPaused(bool bNewPause) { bPaused = bNewPause; }

        FUNCTION()
        bool IsPaused() const { return bPaused; }

        // Runs one frame of a paused world, exactly one physics step long, and leaves it paused.
        FUNCTION()
        void StepFrame() { bStepRequested = true; }

        // Whether a paused editor world still previews animation, which an asset preview may not want.
        FUNCTION()
        void SetAnimatesWhilePaused(bool bAnimate);

        FUNCTION()
        bool AnimatesWhilePaused() const { return bAnimatesWhilePaused; }

        // True from the start of teardown, so an OnDetach can tell the world going away from its entity being removed.
        FUNCTION()
        bool IsTearingDown() const { return bTearingDown; }

        // Scales the delta time systems, scripts and physics see.
        FUNCTION()
        void SetTimeDilation(float Dilation);

        // World time scale, below 1 for slow motion and above 1 to speed up. Never below 0.
        FUNCTION()
        float GetTimeDilation() const;

        //~ Entities.

        // A named entity with a transform. The name need not be unique. From a parallel system the entity becomes valid at the flush.
        FUNCTION()
        ECS::FEntity ConstructEntity(FName Name, const FTransform& Transform = FTransform());

        // An entity with no components at all.
        NODISCARD ECS::FEntity CreateEntity() { return EntityRegistry.Create(); }

        FUNCTION()
        void DestroyEntity(ECS::FEntity Entity);

        void DuplicateEntity(ECS::FEntity& To, ECS::FEntity From, const TFunctionRef<bool(const ECS::FComponentTypeInfo&)>& Callback);

        // Deep copies Source and its children, returning the new root.
        FUNCTION()
        ECS::FEntity DuplicateEntity(ECS::FEntity Source);

        // Gives a created or copied entity its own persistent id, only in a world that gets saved, since play spawns never are.
        void AssignNewEntityGuid(ECS::FEntity Entity);

        // Gives every entity a new persistent id, so a copy of a whole world never shares one with its source.
        void AssignNewEntityGuids();

        // Destroys Entity after Seconds, where 0 never does. A second call retimes it.
        FUNCTION()
        void SetEntityLifetime(ECS::FEntity Entity, float Seconds);

        // Keeps Entity and everything under it now out of saves, undo and copies of its parent, for what a game rebuilds by itself.
        FUNCTION()
        void SetEntityTransient(ECS::FEntity Entity, bool bTransient = true);

        FUNCTION(SuppressGCTransition)
        NODISCARD bool IsValidEntity(ECS::FEntity Entity) const { return EntityRegistry.IsValid(Entity); }

        FUNCTION()
        uint32 GetNumEntities() const;

        // Destroys every entity while the component storages keep their types.
        void ClearAllEntities() { EntityRegistry.Clear(); }

        // Shatters a destructible entity from Origin, where Strength 0 uses the component's own.
        FUNCTION()
        bool FractureEntity(ECS::FEntity Entity, FVector3 Origin, float Strength = 0.0f);

        //~ Names and tags.

        FUNCTION()
        ECS::FEntity GetEntityByName(const FName& Name);

        FUNCTION()
        FName GetEntityName(ECS::FEntity Entity);

        FUNCTION()
        ECS::FEntity GetEntityByTag(const FName& Tag);

        // None when the entity carries no tag.
        FUNCTION()
        FName GetEntityTag(ECS::FEntity Entity);

        // Appends every entity carrying Tag.
        FUNCTION()
        void GetEntitiesByTag(const FName& Tag, TVector<ECS::FEntity>& Out);

        FUNCTION()
        bool EntityHasTag(ECS::FEntity Entity, const FName& Tag);

        // An entity carries one tag, so this replaces whatever it had and None clears it.
        FUNCTION()
        void SetEntityTag(ECS::FEntity Entity, const FName& Tag);

        //~ Transforms, read and written in world space.

        FUNCTION()
        FTransform GetEntityTransform(ECS::FEntity Entity) const;

        // Gives the entity a transform component when it has none.
        FUNCTION()
        void SetEntityTransform(ECS::FEntity Entity, const FTransform& NewTransform);

        FUNCTION()
        FVector3 GetEntityLocation(ECS::FEntity Entity) const;

        FUNCTION()
        FQuat GetEntityRotation(ECS::FEntity Entity) const;

        FUNCTION()
        FVector3 GetEntityScale(ECS::FEntity Entity) const;

        FUNCTION()
        void SetEntityLocation(ECS::FEntity Entity, FVector3 Location);

        FUNCTION()
        void SetEntityRotation(ECS::FEntity Entity, FQuat Rotation);

        FUNCTION()
        void SetEntityScale(ECS::FEntity Entity, FVector3 Scale);

        // One crossing and one lookup for placing an entity every frame.
        FUNCTION()
        void SetEntityLocationAndRotation(ECS::FEntity Entity, FVector3 Location, FQuat Rotation);

        FUNCTION()
        FVector3 TranslateEntity(ECS::FEntity Entity, FVector3 Translation);

        // One crossing for a pool of entities script moves every frame, pairing by index and ignoring extras.
        FUNCTION()
        void SetEntityTransforms(const ECS::FEntity* Entities, int32 EntityCount, const FTransform* Transforms, int32 TransformCount);

        //~ Visibility, inherited down the hierarchy.

        // Gives the entity an SVisibilityComponent when it has none.
        FUNCTION()
        void SetEntityVisibility(ECS::FEntity Entity, EVisibility Visibility);

        // Exact between propagations, resolved from the nearest ancestor that does not inherit.
        FUNCTION()
        bool IsEntityVisible(ECS::FEntity Entity);

        //~ Hierarchy.

        // A null Parent detaches to the world root. Without bKeepWorldTransform the local is kept, so the child lands relative to its new parent.
        FUNCTION()
        void SetParent(ECS::FEntity Child, ECS::FEntity Parent, bool bKeepWorldTransform = true);

        FUNCTION()
        ECS::FEntity GetParent(ECS::FEntity Entity);

        FUNCTION()
        ECS::FEntity GetRootEntity(ECS::FEntity Entity);

        FUNCTION()
        ECS::FEntity GetFirstChild(ECS::FEntity Entity) const;

        FUNCTION()
        ECS::FEntity GetNextSibling(ECS::FEntity Entity) const;

        // Entity first, then each parent up to the root, in one crossing.
        FUNCTION()
        void GetAncestorChain(ECS::FEntity Entity, TVector<ECS::FEntity>& Out) const;

        // Entity, then every descendant with parents ahead of their children.
        FUNCTION()
        void GetSubtree(ECS::FEntity Entity, TVector<ECS::FEntity>& Out) const;

        // The first entity called Name at any depth below Entity, or null.
        FUNCTION()
        ECS::FEntity FindChild(ECS::FEntity Entity, const FName& Name) const;

        // The first entity at any depth below Entity holding a T, or null.
        template<typename T>
        NODISCARD ECS::FEntity FindChildWith(ECS::FEntity Entity) const
        {
            return GetHierarchy().FindDescendant(Entity, [this](ECS::FEntity Child) { return HasComponent<T>(Child); });
        }

        NODISCARD const ECS::FHierarchy& GetHierarchy() const { return EntityRegistry.GetHierarchy(); }

        //~ Entity scripts.

        // Attaches and binds a script of ScriptClass, C++ or C#, returning it or null on failure.
        FUNCTION()
        CEntityScript* AddEntityScript(ECS::FEntity Entity, TSubclassOf<CEntityScript> ScriptClass);

        template<std::derived_from<CEntityScript> T>
        T* AddEntityScript(ECS::FEntity Entity);

        // The first script on Entity whose class derives ScriptClass, or null.
        FUNCTION(SuppressGCTransition)
        CEntityScript* FindEntityScript(ECS::FEntity Entity, TSubclassOf<CEntityScript> ScriptClass);

        FUNCTION()
        void FindEntityScripts(ECS::FEntity Entity, TSubclassOf<CEntityScript> ScriptClass, TVector<TStrongObjectPtr<CEntityScript>>& Out);

        // Every attached script in the world whose class derives ScriptClass, in no particular order.
        FUNCTION()
        void FindScriptsInWorld(TSubclassOf<CEntityScript> ScriptClass, TVector<TStrongObjectPtr<CEntityScript>>& Out);

        // Runs OnDetach and drops the script, false when it was not attached to Entity.
        FUNCTION()
        bool RemoveEntityScript(ECS::FEntity Entity, CEntityScript* Script);

        //~ Components. A parallel system's changes land at its segment's flush, and the reference an emplace returns is good until then.

        template<ECS::CComponent T, typename... TArgs> requires (ECS::CDataComponent<T> || sizeof...(TArgs) == 0)
        decltype(auto) EmplaceComponent(ECS::FEntity Entity, TArgs&&... Args);

        template<ECS::CComponent T, typename... TArgs> requires (ECS::CDataComponent<T> || sizeof...(TArgs) == 0)
        decltype(auto) EmplaceOrReplaceComponent(ECS::FEntity Entity, TArgs&&... Args);

        // From a parallel system a second call before the flush stages a fresh value over the first.
        template<ECS::CDataComponent T, typename... TArgs>
        T& GetOrEmplaceComponent(ECS::FEntity Entity, TArgs&&... Args);

        template<ECS::CDataComponent T, std::invocable<T&> TFunc>
        void PatchComponent(ECS::FEntity Entity, TFunc&& Func);

        template<typename T> requires ECS::CDataComponent<ECS::TBareComponent<T>>
        NODISCARD auto& GetComponent(this auto& Self, ECS::FEntity Entity);

        template<typename T> requires ECS::CDataComponent<ECS::TBareComponent<T>>
        NODISCARD auto* TryGetComponent(this auto& Self, ECS::FEntity Entity);

        template<ECS::CComponent... T>
        NODISCARD bool HasComponent(ECS::FEntity Entity) const;

        template<ECS::CComponent... T>
        NODISCARD bool HasAnyComponent(ECS::FEntity Entity) const;

        template<ECS::CComponent... T> requires (sizeof...(T) > 0)
        void RemoveComponent(ECS::FEntity Entity);

        template<ECS::CComponent T>
        void ClearComponents();

        // Every storage, for reflection-style passes over all of them.
        NODISCARD auto& ComponentStorages() const { return EntityRegistry.GetActiveStorages(); }

        template<ECS::CComponent T>
        NODISCARD auto ComponentStorage();

        // The entity holding T, for a component that only one is meant to hold, such as a level's own settings. The first found when several do, null when none does.
        template<ECS::CComponent T>
        NODISCARD ECS::FEntity FindEntityWith() const;

        // The same, handing back that entity's T to read.
        template<ECS::CDataComponent T>
        NODISCARD const T* FindComponent() const;

        //~ Views and component signals.

        template<ECS::CViewTerm... TGet>
        NODISCARD auto View();

        template<ECS::CViewComponent... TGet, ECS::CComponent... TExcluded>
        NODISCARD auto View(ECS::TExclude<TExcluded...> Exclude);

        // Keeps CObject's destroy hook visible beside the component signal of the same name.
        using CObject::OnDestroy;

        template<ECS::CComponent T>
        NODISCARD ECS::FComponentSignal& OnConstruct();

        template<ECS::CComponent T>
        NODISCARD ECS::FComponentSignal& OnDestroy();

        template<ECS::CComponent T>
        NODISCARD ECS::FComponentSignal& OnUpdate();

        NODISCARD ECS::FComponentSignal& OnEntityConstruct() { return EntityRegistry.OnEntityCreated(); }

        NODISCARD ECS::FComponentSignal& OnEntityDestroy() { return EntityRegistry.OnEntityDestroyed(); }

        //~ Singletons, one per type in the registry context.

        template<ECS::CContextValue T, typename... TArgs>
        T& EmplaceSingleton(TArgs&&... Args);

        template<ECS::CContextValue T>
        NODISCARD auto& GetSingleton(this auto& Self);

        template<ECS::CContextValue T>
        T& GetOrEmplaceSingleton();

        template<ECS::CContextValue T>
        NODISCARD auto* TryGetSingleton(this auto& Self);

        template<ECS::CContextValue T>
        NODISCARD bool HasSingleton() const;

        template<ECS::CContextValue T>
        void EraseSingleton();

        //~ Registry, deferred commands and events.

        NODISCARD auto& GetEntityRegistry(this auto& Self);

        // The entities as authored, which a world loaded as an asset and never started still holds in RegistryPending.
        NODISCARD ECS::FRegistry& GetAuthoredRegistry() { return EntityRegistry.NumEntities() != 0 ? EntityRegistry : RegistryPending; }
        NODISCARD ECS::FEventQueues& GetEventQueues() { return EventQueues; }
        NODISCARD FExternalEntityChanges& GetExternalEntityChanges() { return ExternalEntityChanges; }

        NODISCARD auto& GetCommandBus(this auto& Self);

        // Edit takes FRegistry&, and runs now on the main thread or at the next flush from a parallel system or worker.
        template<std::invocable<ECS::FRegistry&> TFunc>
        void EditStructure(TFunc&& Edit)
        {
            if (ECS::FCommandBus::ShouldDefer())
            {
                CommandBus.Enqueue(Forward<TFunc>(Edit));
                return;
            }
            Edit(EntityRegistry);
        }

        // Every event queue the world owns, sent to from anywhere and read by systems and scripts.
        NODISCARD auto& GetEvents(this auto& Self);

        // Commits sent events and applies recorded commands until both settle. Main thread, outside any batch.
        void FlushCommands();

        //~ Gameplay tags on entities.

        /** The registered tag ids the entity carries, empty when it has no tag component. */
        FUNCTION()
        void GetGameplayTags(ECS::FEntity Entity, TVector<uint32>& Out);

        //~ Stored on the tag component AddGameplayTag creates.

        FUNCTION()
        void AddGameplayTag(ECS::FEntity Entity, uint32 TagId);

        FUNCTION()
        void RemoveGameplayTag(ECS::FEntity Entity, uint32 TagId);

        /** Hierarchical, so an entity tagged with a leaf answers true for a query on its parent. */
        FUNCTION()
        bool HasGameplayTag(ECS::FEntity Entity, uint32 TagId);

        FUNCTION()
        bool HasGameplayTagExact(ECS::FEntity Entity, uint32 TagId);

        FUNCTION()
        void ClearGameplayTags(ECS::FEntity Entity);

        //~ Levels.

        // The swap runs at the next frame start, so calling this mid tick is safe.
        FUNCTION()
        void OpenLevel(const FString& Url);

        //~ Systems.

        void RegisterSystems();

        // Every reflected engine system by name, with its pending enabled state so a UI checkbox updates at once.
        void GetAllSystems(TVector<FSystemInfo>& Out) const;

        // Reads the pending state, so it answers a SetSystemEnabled made this frame.
        FUNCTION()
        bool IsSystemEnabled(TSubclassOf<CEntitySystem> System) const;

        // Persists at once and rebuilds the live system list at the start of the next frame, so it is safe mid-frame.
        FUNCTION()
        void SetSystemEnabled(TSubclassOf<CEntitySystem> System, bool bEnabled);

        // Nonzero while ParallelUpdate scripts run, which sends every managed component lookup through the checked native path.
        NODISCARD std::atomic<int32>& GetParallelScriptPasses() { return ParallelScriptPasses; }

        // Reconfigures the systems whose members learned of new access, then reschedules, at the top of the next update stage. Any thread.
        void RequestSystemRedeclare() { bSystemRedeclareRequested.store(true, std::memory_order_release); }

        // The last frame's per-stage batches with declared access, then with bIncludeIdle every system that had no work. Main thread.
        void GetSystemSchedule(TVector<FSystemScheduleEntry>& Out, bool bIncludeIdle = false) const;

        // Every stage as SystemSchedule::DescribeParallelism reports it, from the last frame's work or as if every system had work.
        FString DescribeSystemParallelism(bool bAssumeAllWork) const;

        //~ Subsystems, one per class per world, so a C++ and a C# one are the same thing to the world.

        // Matches a derived class too, and is null when the world has none.
        FUNCTION()
        NODISCARD CWorldSubsystem* GetSubsystem(TSubclassOf<CWorldSubsystem> Class) const { return WorldSubsystems::Find(Subsystems, Class.Get()); }

        template<std::derived_from<CWorldSubsystem> T>
        NODISCARD T* GetSubsystem() const;

        NODISCARD const auto& GetSubsystems() const { return Subsystems; }

        // Creates the subsystem when the world has none yet, such as a world that was never initialized.
        FUNCTION()
        CWorldSubsystem* EnsureSubsystem(TSubclassOf<CWorldSubsystem> Class);

        template<std::derived_from<CWorldSubsystem> T>
        T* EnsureSubsystem();

        //~ Engine subsystems, the grouped API, read in C# as World.Physics and the like. Never null.

        FUNCTION(ScriptProperty, NotNull)
        CPhysicsSubsystem* GetPhysics();

        FUNCTION(ScriptProperty, NotNull)
        CInputSubsystem* GetInput();

        FUNCTION(ScriptProperty, NotNull)
        CTweenSubsystem* GetTweens();

        FUNCTION(ScriptProperty, NotNull)
        CTimerSubsystem* GetTimers();

        FUNCTION(ScriptProperty, NotNull)
        CMessageSubsystem* GetMessageBus();

        FUNCTION(ScriptProperty, NotNull)
        CAnimationSubsystem* GetAnimation();

        FUNCTION(ScriptProperty, NotNull)
        CCameraSubsystem* GetCamera();

        FUNCTION(ScriptProperty, NotNull)
        CNavigationSubsystem* GetNavigation();

        FUNCTION(ScriptProperty, NotNull)
        CPerceptionSubsystem* GetPerception();

        FUNCTION(ScriptProperty, NotNull)
        CSequenceSubsystem* GetSequences();

        FUNCTION(ScriptProperty, NotNull)
        CNetSubsystem* GetNet();

        FUNCTION(ScriptProperty, NotNull)
        CUISubsystem* GetUI();

        FUNCTION(ScriptProperty, NotNull)
        CDebugSubsystem* GetDebug();

        FUNCTION(ScriptProperty, NotNull)
        CSpawnSubsystem* GetSpawner();

        FUNCTION(ScriptProperty, NotNull)
        CEnvironmentSubsystem* GetEnvironment();

        FUNCTION(ScriptProperty, NotNull)
        CSaveGameSubsystem* GetSaveGames();

        FUNCTION(ScriptProperty, NotNull)
        CSplineSubsystem* GetSplines();

        FUNCTION(ScriptProperty, NotNull)
        CSessionSubsystem* GetSessions();

        FUNCTION(ScriptProperty, NotNull)
        CLevelStreamingSubsystem* GetLevelStreaming();

        //~ Physics.

        Physics::IPhysicsScene* GetPhysicsScene() const { return PhysicsScene.get(); }

        // Editor worlds skip the physics scene at init since it reserves hundreds of MB, so a tool that simulates asks here.
        Physics::IPhysicsScene* EnsurePhysicsScene();

        // Fixed script updates ride the solver's step loop, since a force applied elsewhere is zeroed.
        void InstallPhysicsScriptHook();

        //~ Rendering.

        // Null when nothing has resolved a view this frame.
        const FResolvedSceneView* GetResolvedView() const;

        IRenderScene* GetRenderer() const { return RenderScene.get(); }

        // Both idempotent. The lifecycle calls them, and a renderer swap such as a C# render scene reload may too.
        void CreateRenderer();
        void DestroyRenderer();

        // False headless and on a dedicated server, which stays invisible even in the editor.
        NODISCARD bool ShouldRender() const;

        // Records Callback into the world's frame at every stage in Stages, until removed.
        FRenderCallbackHandle AddRenderCallback(ERenderStage Stages, FRenderCallback Callback, FName Name = "RenderCallback")
        {
            return RenderCallbacks.Add(Stages, Move(Callback), Name);
        }

        void RemoveRenderCallback(FRenderCallbackHandle& Handle) { RenderCallbacks.Remove(Handle); }

        NODISCARD auto& GetRenderCallbacks(this auto& Self);

        // The Rml context and documents, created in InitializeWorld and freed in TeardownWorld.
        FWorldUIContext* GetUIContext() const { return UIContext.get(); }

        //~ Render target painting, queued here and run during the next render.

        void EnqueueRenderTargetPaint(FTexturePaintOp&& Op);

        // A soft radial brush at UV, where RadiusUV is relative to the longer side and Hardness above 1 sharpens it.
        FUNCTION()
        void PaintRenderTarget(CTextureRenderTarget* Target, FVector2 UV, float RadiusUV, FVector4 Color, float Strength = 1.0f, float Hardness = 1.0f, CTexture* BrushMask = nullptr);

        FUNCTION()
        void ClearRenderTarget(CTextureRenderTarget* Target, FVector4 Color);

        // The render scene's Extract moves the queued paints into its frame snapshot.
        void DrainRenderTargetPaints(TVector<FTexturePaintOp>& OutOps);

        //~ Runtime virtual texture writes, queued here and run during the next render.

        // A soft round brush swept from From to To over the texture's world plane, where Opacity scales the write and Hardness is the share of Radius at full strength.
        FUNCTION()
        void StampVirtualTexture(CRuntimeVirtualTexture* Texture, FVector3 From, FVector3 To, float Radius, FVector4 Value,
                                 EVirtualTextureBlend Blend = EVirtualTextureBlend::Max, float Hardness = 0.5f, float Opacity = 1.0f);

        void DrainVirtualTextureStamps(TVector<FVirtualTextureStamp>& OutStamps);

        //~ Debug drawing, where the drawing calls themselves live on GetDebug.

        // Each overlay draws only in the views that show it, such as editor marks that a game view leaves out.
        NODISCARD FWorldDebugInterface* GetDebugInterface(ESceneOverlay Overlay = ESceneOverlay::World) { return &DebugInterfaces[SceneOverlayIndex(Overlay)]; }

        void DrawBillboard(int32 ResourceID, const FVector3& Location, float Scale);

        // Where this frame's debug drawing goes, or null when no view shows the overlay or the world is suspended.
        FDebugDrawRenderer* GetDebugDraw(ESceneOverlay Overlay = ESceneOverlay::World) const;

        //~ Settings and scene folders.

        SDefaultWorldSettings& GetDefaultWorldSettings();

        // Saved with the world, and created on first use once the world is initialized.
        SWorldRenderSettings& GetRenderSettings();

        // Null before the world is initialized or before anything set them.
        NODISCARD auto* FindRenderSettings(this auto& Self);

        // The outliner's folder table, created on first use.
        SSceneFolderComponent& GetSceneFolders();

        // Null when the world has never had a folder table.
        NODISCARD auto* FindSceneFolders(this auto& Self);

        //~ Reflected state, public so the hot reload reinstancer and tools reach it.

        // One instance of every enabled system class, which the per-stage slots point into.
        PROPERTY(Hidden, NoSerialize, ScriptHidden)
        TVector<TStrongObjectPtr<CEntitySystem>> Systems;

        PROPERTY(Hidden, NoSerialize, ScriptHidden)
        TVector<TStrongObjectPtr<CWorldSubsystem>> Subsystems;

    private:

        // Reports a shared system that reaches a component it never declared, in development builds.
        template<typename T>
        void CheckSystemAccess(this auto& Self, const char* Call);

        //~ Engine subsystem cache, refilled on the main thread whenever the list changes so workers only read it.

        using FEngineSubsystems = TTuple<CPhysicsSubsystem*, CInputSubsystem*, CTweenSubsystem*, CTimerSubsystem*,
            CMessageSubsystem*, CAnimationSubsystem*, CCameraSubsystem*, CNavigationSubsystem*, CPerceptionSubsystem*,
            CSequenceSubsystem*, CNetSubsystem*, CUISubsystem*, CDebugSubsystem*, CSpawnSubsystem*,
            CEnvironmentSubsystem*, CSaveGameSubsystem*, CSplineSubsystem*, CSessionSubsystem*, CLevelStreamingSubsystem*>;

        template<std::derived_from<CWorldSubsystem> T>
        T* GetCachedSubsystem();

        void RefreshEngineSubsystems();

        //~ System scheduling.

        void TickSystems(SSystemContext& Context);

        // Runs the FixedUpdate stage 0..MaxPhysicsSteps times at 1/PhysicsHz, from this world's own accumulator.
        void TickFixedUpdate(double FrameDeltaSeconds);

        static bool IsSegmentCheaperInline(const FStageSchedule& Stage, const FSystemSegment& Segment);
        void RunScheduledSystem(const FStageSchedule& Stage, uint16 Index, SSystemContext& Context);
        void RunSegment(const FStageSchedule& Stage, const FSystemSegment& Segment, SSystemContext& Context);

        struct FSegmentRun;
        static Jobs::TTask<void> RunSegmentRoots(FSegmentRun* Run);
        static Jobs::TTask<void> RunSegmentMember(FSegmentRun* Run, uint16 Local);

        // Rebuilds the per-stage slot lists and their parallel batches from Systems.
        void RebuildSystemSchedule();

        // Runs OnStartup on any system that has not had it, once the world's own startup pass has run.
        void StartupPendingSystems();

        // Applies a SetSystemEnabled request at the top of Update, so it never runs inside a batch.
        void ApplyPendingSystemChanges();

        // Copies the settings systems read into the registry's SWorldSettingsState.
        void SyncWorldSettingsState();

        // Latches whether this frame runs, from FWorldManager::BeginFrame.
        void AdvanceThrottle(double NowSeconds);

        //~ Registry signal handlers, connected in InitializeWorld.

        void OnDecalComponentConstruct(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnCSharpScriptComponentDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);
        void OnWidgetComponentDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity);

        //~ Entities and the buses that record against them, in construction order.

        ECS::FRegistry          RegistryPending;
        ECS::FRegistry          EntityRegistry;
        ECS::FEntity            SingletonEntity;
        FExternalEntityChanges  ExternalEntityChanges;

        // After the registry it records against, before the context that hands it out.
        ECS::FCommandBus        CommandBus;

        // After the registry its fan-outs deliver into, before the context that hands it out.
        ECS::FEventQueues       EventQueues;

        SSystemContext          SystemContext;

        FEngineSubsystems       EngineSubsystems;

        //~ Owned scenes.

        TUniquePtr<IRenderScene>            RenderScene;
        FRenderCallbackList                 RenderCallbacks;
        TUniquePtr<Physics::IPhysicsScene>  PhysicsScene;

        //~ Destruction.

        // Pieces generated for a destructible with no collection, shared by every break of the same mesh, count, variant and impact cell.
        struct FFractureCacheEntry
        {
            const CStaticMesh*                       Mesh = nullptr;
            uint32                                   GeometryVersion = 0;
            uint64                                   Key = 0;
            TStrongObjectPtr<CGeometryCollection>    Collection;
        };
        TVector<FFractureCacheEntry>        FractureCache;

        // Oldest first, so a world over its fragment budget removes what has been lying around longest.
        TDeque<ECS::FEntity>                LiveFragments;

        CGeometryCollection* FindOrGenerateFracture(CStaticMesh* Mesh, const SDestructibleComponent& Destructible, ECS::FEntity Entity, const FVector3& LocalImpact);
        void TrackFragment(ECS::FEntity Fragment);
        TUniquePtr<FWorldUIContext>         UIContext;
        TUniquePtr<FSimulation>             Simulation;

        //~ System schedule.

        // Per stage, the dependency-ordered systems TickSystems runs.
        FStageSchedule          StageSchedules[(int32)EUpdateStage::Max];

        // Every system's set configs, gathered when the schedule is built; each points into the system that declared it.
        TVector<const FSystemSetConfig*> SetConfigs;
        NODISCARD bool PassesSetConditions(const CEntitySystem& System) const;

        // Hashes of the stage, system pair and component of every ambiguity already warned about, so rebuilds only report new ones.
        THashSet<uint64>        ReportedAmbiguities;

        // Hashes of each system and declared order name already warned about for matching no system.
        THashSet<uint64>        ReportedUnknownOrder;

        // What TickSystems runs, rebuilt only when the set of systems with work changes between frames.
        TVector<FSystemSegment> SystemSegments[(int32)EUpdateStage::Max];

        // Per slot, whether it had work when SystemSegments was built. Empty forces a rebuild.
        TVector<uint8>          SystemsWithWork[(int32)EUpdateStage::Max];

        // Set once the world has run its startup pass, which gates StartupPendingSystems.
        bool                    bSystemsStarted = false;

        // The C# script generation the scripted systems were built against, so a reload rebuilds them.
        int32                   ScriptGeneration = -1;

        // NetRealm::KeyOf when the systems were last registered.
        uint32                  RegisteredRealmKey = 0;

        // The applied and the requested disabled systems, which differ only until ApplyPendingSystemChanges.
        THashSet<FName>         DisabledSystems;
        THashSet<FName>         PendingDisabledSystems;
        bool                    bSystemsDirty = false;
        std::atomic<bool>       bSystemRedeclareRequested{ false };
        std::atomic<int32>      ParallelScriptPasses{ 0 };

        //~ Debug drawing and render target painting.

        TBoundedMPSCQueue<FTexturePaintOp>  RenderTargetPaintQueue;
        TBoundedMPSCQueue<FVirtualTextureStamp> VirtualTextureStampQueue;

        // One per overlay, the first bound under World.Debug, with their World pointing back here.
        TArray<FWorldDebugInterface, kNumSceneOverlays> DebugInterfaces;

        //~ Context, time and throttling.

        FWorldContext*          OwningContext = nullptr;

        NODISCARD bool IsFrozen() const { return bPaused && !bStepping; }

        double                  DeltaTime = 0.0;
        double                  RealDeltaTime = 0.0;
        double                  TimeSinceCreation = 0.0;

        // Unspent frame time toward the next FixedUpdate step.
        float                   FixedUpdateAccumulator = 0.0f;

        // Advances by the fixed delta per FixedUpdate step, the Time those steps see.
        double                  FixedUpdateTime = 0.0;

        // Engine clock time the world went suspended, or -1 while active, for the idle reclaim grace.
        double                  SuspendedTime = -1.0;

        // Interval 0 runs every frame, and NextUpdateTime is the engine clock deadline for the next one.
        double                  UpdateIntervalSeconds = 0.0;
        double                  NextUpdateTime = 0.0;

        uint32                  bPaused:1 = true;
        uint32                  bStepRequested:1 = false;
        uint32                  bStepping:1 = false;
        uint32                  bAnimatesWhilePaused:1 = true;
        uint32                  bActive:1 = true;
        uint32                  bThrottledThisFrame:1 = false;

        EWorldType              WorldType = EWorldType::None;
        bool                    bInitializing = true;
        bool                    bTearingDown = false;
    };

    // The scheduling CWorld::TickSystems runs, as free functions so it can be tested without a world.
    namespace SystemSchedule
    {
        // True when First's or Second's own declarations, or a set either joins, put First ahead of Second.
        RUNTIME_API bool DeclaresOrder(const CEntitySystem* First, const CEntitySystem* Second, TSpan<const FSystemSetConfig* const> SetConfigs = {});

        // Declared dependencies first, then the earliest batch, the longest declared chain, shared over exclusive and the class name, so the order never depends on discovery.
        RUNTIME_API CWorld::FStageSchedule OrderStage(const TVector<CEntitySystem*>& Systems, EUpdateStage Stage, TSpan<const FSystemSetConfig* const> SetConfigs = {});

        // Whether Later must wait for a flush after Earlier rather than only for Earlier to finish: a declared order, an event it sends Later, or an exclusive side.
        RUNTIME_API bool NeedsFlushBetween(const FSystemAccess& Earlier, const FSystemAccess& Later, bool bDeclaredOrder);

        // Each system with work joins the earliest segment its predecessors allow, and systems without work are left out.
        RUNTIME_API TVector<CWorld::FSystemSegment> BuildSegments(const CWorld::FStageSchedule& Stage, const TVector<uint8>& WithWork);

        // The segments as dependency levels, which is how the editor draws a stage.
        RUNTIME_API TVector<CWorld::FSystemBatch> BuildLevels(const TVector<CWorld::FSystemSegment>& Segments);

        // The batch widths, the critical path (one system per batch, since each batch waits on the one before) and each batch's members.
        RUNTIME_API FString DescribeParallelism(const CWorld::FStageSchedule& Stage, const TVector<CWorld::FSystemSegment>& Segments, EUpdateStage StageId);

        // Two shared systems of a stage that conflict on ConflictId with no declared order, so only registration order sequences them.
        struct FAmbiguity
        {
            int32  First      = 0;
            int32  Second     = 0;
            uint32 ConflictId = 0;
        };

        // Every ambiguous pair in a stage once, First before Second; exclusive systems are skipped since they run alone anyway.
        RUNTIME_API TVector<FAmbiguity> FindAmbiguities(const CWorld::FStageSchedule& Stage);
    }
}

#include "World.inl"
