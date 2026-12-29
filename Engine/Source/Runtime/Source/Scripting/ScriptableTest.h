#pragma once

#include "Containers/Name.h"
#include "Core/Object/Class.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Templates/Optional.h"
#include "Core/Threading/Thread.h"
#include "Input/InputEvent.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/Components/ComponentRef.h"
#include "World/Entity/Components/EntityGuidComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/VisibilityComponent.h"
#include "World/Entity/Systems/EntitySystem.h"
#include "World/Entity/Systems/ExclusiveSystem.h"
#include "Networking/NetBackend.h"
#include "World/Subsystems/WorldSubsystem.h"
#include "ScriptableTest.generated.h"

namespace Lumina
{
    class CWorld;

    // Test type for the overridable-event pipeline, a C# subclass overriding OnTest and OnEchoWorld.
    REFLECT(Scriptable)
    class RUNTIME_API CScriptableTest : public CObject
    {
        GENERATED_BODY()
    public:

        // A native property, so a test proves one appended to a minted subclass coexists with it.
        PROPERTY(Hidden)
        float NativeValue = 1.5f;

        FUNCTION()
        virtual int32 OnTest(int32 X) { return X * 2; }

        // Object arg + return: the C++ default echoes the input; a C# override could return a different object.
        FUNCTION()
        virtual CWorld* OnEchoWorld(CWorld* In) { return In; }

        // A reflected optional, so the frame marshaller has a real TOptional slot to bind a C# nullable to.
        FUNCTION(ScriptHidden)
        virtual TOptional<float> OnEchoOptional(TOptional<float> In) { return In; }

        // A reflected container, so the frame marshaller has a real vector slot to bind a C# view to.
        FUNCTION(ScriptHidden)
        virtual void OnAppendSum(TVector<float>& Values) { Values.Add(0.0f); }

        // A native inspector button, so the generated function table has metadata to carry.
        FUNCTION(Button = "Reset Value", ToolTip = "Puts NativeValue back to its default")
        void ResetNativeValue() { NativeValue = 1.5f; }
    };

    // A base with a pure virtual, which C# can still derive from and supply the event for.
    REFLECT(Scriptable, Abstract)
    class RUNTIME_API CAbstractShapeTest : public CObject
    {
        GENERATED_BODY()
    public:

        PROPERTY(Hidden)
        float Scale = 2.0f;

        FUNCTION()
        virtual float Area() = 0;
    };

    REFLECT()
    class RUNTIME_API CSquareShapeTest : public CAbstractShapeTest
    {
        GENERATED_BODY()
    public:

        PROPERTY(Hidden)
        float Side = 3.0f;

        float Area() override { return Side * Side * Scale; }
    };

    /// Test C++ entity script, ticked by the same driver as a C# one, counting what ran so a test can assert the order.
    REFLECT()
    class RUNTIME_API CEntityScriptTest : public CEntityScript
    {
        GENERATED_BODY()
    public:

        void OnAttach() override      { ++AttachCount; Record('A'); }
        void OnReady() override       { ++ReadyCount; Record('R'); if (ReadyHook != nullptr) { ReadyHook(*this, HookContext); } }
        void OnUpdate(float Dt) override      { ++UpdateCount; AccumulatedTime += Dt; if (UpdateHook != nullptr) { UpdateHook(*this, HookContext); } }
        void OnFixedUpdate(float Dt) override { ++FixedUpdateCount; }
        void OnDetach() override      { ++DetachCount; if (DetachHook != nullptr) { DetachHook(*this, HookContext); } }

        // Bound to an SInputComponent's OnInput by the tests that need it, so input proves the delegate path.
        void RecordInput(SInputEvent) { Record('I'); }

        // Appends Phase and Label to a test's log, so a test can read back the order callbacks ran in. Unreflected.
        TVector<FString>* EventLog = nullptr;
        FString           Label;

        void Record(char Phase)
        {
            if (EventLog != nullptr)
            {
                EventLog->Add(FString(1, Phase) + ":" + Label);
            }
        }

        // Lets a test make OnReady, OnUpdate or OnDetach mutate the registry. Unreflected, so a clone never carries them over.
        void (*ReadyHook)(CEntityScriptTest&, void*) = nullptr;
        void (*UpdateHook)(CEntityScriptTest&, void*) = nullptr;
        void (*DetachHook)(CEntityScriptTest&, void*) = nullptr;
        void* HookContext = nullptr;

        // A container property, so a duplicate test proves the copy gets this member's address rather than the object base.
        PROPERTY(Hidden)
        TVector<FName> Values;

        PROPERTY(Hidden, Sync)
        int32 NetValue = 0;

        int32 AttachCount = 0;
        int32 ReadyCount = 0;
        int32 UpdateCount = 0;
        int32 FixedUpdateCount = 0;
        int32 DetachCount = 0;
        float AccumulatedTime = 0.0f;
    };

    // One reference of each binding, recording what OnAttach already saw.
    REFLECT()
    class RUNTIME_API CComponentRefScriptTest : public CEntityScript
    {
        GENERATED_BODY()
    public:

        void OnAttach() override { bTransformAtAttach = Placement.Get() != nullptr; }

        PROPERTY(Hidden, Component)
        TComponentRef<STransformComponent> Placement;

        PROPERTY(Hidden, Component = Get)
        TComponentRef<SNameComponent> Name;

        bool bTransformAtAttach = false;
    };

    // Opted into the parallel pass, recording the thread that ran it so a test can tell the pass fanned out.
    REFLECT(ParallelUpdate)
    class RUNTIME_API CParallelEntityScriptTest : public CEntityScriptTest
    {
        GENERATED_BODY()
    public:

        void OnUpdate(float Dt) override
        {
            CEntityScriptTest::OnUpdate(Dt);
            LastThreadID = Threading::GetThreadID();
            if (UpdateHook != nullptr)
            {
                UpdateHook(*this, HookContext);
            }
        }

        void OnFixedUpdate(float Dt) override
        {
            CEntityScriptTest::OnFixedUpdate(Dt);
            LastThreadID = Threading::GetThreadID();
        }

        // Lets a test break the promise from inside the parallel pass. Unreflected, so a clone never carries it over.
        void (*UpdateHook)(CParallelEntityScriptTest&, void*) = nullptr;

        uint64 LastThreadID = 0;
    };

    // Throwaway owner of a strong reference, so a test can assign out of the object being released.
    REFLECT()
    class RUNTIME_API CObjectRefTest : public CObject
    {
        GENERATED_BODY()
    public:

        TStrongObjectPtr<CObject> Child;
    };

    // Throwaway counter of its own teardown, so a test can prove OnDestroy is not reentered.
    REFLECT()
    class RUNTIME_API CDestroyCountTest : public CObject
    {
        GENERATED_BODY()
    public:

        void OnDestroy() override
        {
            ++DestroyCount;
            if (bReenterOnDestroy)
            {
                DestroyIfUnreferenced();
            }
        }

        // Defined in the .cpp so the runtime and the test binary share one count.
        static int32 DestroyCount;

        bool bReenterOnDestroy = false;
    };

    // Test world subsystem, gated off so discovery never puts one in a real world.
    REFLECT()
    class RUNTIME_API CWorldSubsystemTest : public CWorldSubsystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return bAllowCreation; }

        void OnInitialize() override  { ++InitializeCount; }
        void OnWorldReady() override  { ++ReadyCount; bReadySawInitialize = InitializeCount > 0; }
        void OnUpdate(float Dt) override { ++UpdateCount; AccumulatedTime += Dt; }
        void OnTeardown() override    { ++TeardownCount; }

        // Defined in the library, since an inline one would be a separate copy in each binary on Linux.
        static bool bAllowCreation;

        int32 InitializeCount = 0;
        int32 ReadyCount = 0;
        int32 UpdateCount = 0;
        int32 TeardownCount = 0;
        float AccumulatedTime = 0.0f;
        bool  bReadySawInitialize = false;
    };

    // Never created, so a test can prove a declining class is skipped in the same pass that creates another.
    REFLECT()
    class RUNTIME_API CWorldSubsystemDeclineTest : public CWorldSubsystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return false; }
    };

    struct FSystemParamTestEvent
    {
        int32 Value = 0;
    };

    struct FSystemParamTestState : ECS::FResource
    {
        int32 Value = 0;
    };

    struct FSystemParamTestMarker
    {
        int32 Value = 0;
    };

    // Holds one of each system member, so a test can see them declare themselves without any Configure call.
    REFLECT()
    class RUNTIME_API CSystemParamTest : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return false; }

        ECS::TQuery<ECS::Write<STransformComponent>, ECS::Read<SNameComponent>> Movers;
        ECS::TQuery<ECS::Read<STransformComponent>, ECS::Changed<STransformComponent>> Moved;
        ECS::TEventWriter<FSystemParamTestEvent>                                Sent;
        ECS::TEventReader<FSystemParamTestEvent>                                Received;
        TResMut<FSystemParamTestState>                                          State;
        ECS::TQuery<ECS::Read<SNameComponent>, ECS::With<FSystemParamTestMarker>> Marked;
        ECS::TLookup<ECS::Write<SVisibilityComponent>, ECS::Read<SEntityGuidComponent>> Others;
    };

    // Throwaway entity system, gated off so discovery never puts one in a real world.
    REFLECT()
    class RUNTIME_API CEntitySystemTest : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        // Defined in the library, since an inline one would be a separate copy in each binary on Linux.
        static bool bAllowCreation;

        bool ShouldCreate() override { return bAllowCreation; }

        void Configure() override
        {
            ++ConfigureCount;
            RequireUpdate(EUpdateStage::PrePhysics);
            RequireUpdate(EUpdateStage::FrameEnd);
            DeclareWrite("STransformComponent");
            DeclareRead("SStaticMeshComponent");
        }

        void OnStartup(const SExclusiveContext& Context) override  { ++StartupCount; }
        void OnUpdate(const SSystemContext& Context) override   { ++UpdateCount; }
        void OnTeardown(const SExclusiveContext& Context) override { ++TeardownCount; }

        CWorld* GetOwningWorldForTest() const { return GetOwningWorld(); }

        int32 ConfigureCount = 0;
        int32 StartupCount = 0;
        int32 UpdateCount = 0;
        int32 TeardownCount = 0;
    };

    // Exclusive by class, so a test can prove the driver runs it alone.
    REFLECT()
    class RUNTIME_API CEntitySystemExclusiveTest : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return CEntitySystemTest::bAllowCreation; }

        void Configure() override { RequireUpdate(EUpdateStage::FrameStart); }
    };

    // Counts its FixedUpdate ticks, so a test can prove the world steps at a fixed rate whatever the frame delta.
    REFLECT()
    class RUNTIME_API CEntitySystemFixedUpdateTest : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return CEntitySystemTest::bAllowCreation; }

        void Configure() override { RequireUpdate(EUpdateStage::FixedUpdate); }

        void OnUpdate(const SSystemContext& Context) override
        {
            ++TickCount;
            LastStage     = Context.GetUpdateStage();
            LastDeltaTime = Context.GetDeltaTime();
        }

        int32        TickCount = 0;
        EUpdateStage LastStage = EUpdateStage::Max;
        float        LastDeltaTime = 0.0f;
    };

    // Only reads what CEntitySystemTest reads, so the two never conflict and may share a batch.
    REFLECT()
    class RUNTIME_API CEntitySystemReaderTest : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return CEntitySystemTest::bAllowCreation; }

        void Configure() override
        {
            RequireUpdate(EUpdateStage::PrePhysics);
            DeclareRead("SStaticMeshComponent");
        }
    };

    // Reads what CEntitySystemTest writes and declares no order, so only the data conflict sequences the two.
    REFLECT()
    class RUNTIME_API CEntitySystemTransformReaderTest : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return CEntitySystemTest::bAllowCreation; }

        void Configure() override
        {
            RequireUpdate(EUpdateStage::PrePhysics);
            DeclareRead("STransformComponent");
        }
    };

    // Shares only reads with CEntitySystemReaderTest, so nothing but its declared order keeps it after that system.
    REFLECT()
    class RUNTIME_API CEntitySystemAfterTest : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return CEntitySystemTest::bAllowCreation; }

        void Configure() override
        {
            RequireUpdate(EUpdateStage::PrePhysics);
            RunsAfter<CEntitySystemReaderTest>();
            // By name, the way a script or a module that cannot see the class declares it.
            RunsBeforeSystem("CEntitySystemLastTest");
            DeclareRead("SStaticMeshComponent");
        }
    };

    // Ordered after CEntitySystemAfterTest from the other side, with a RunsBefore on its predecessor.
    REFLECT()
    class RUNTIME_API CEntitySystemLastTest : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return CEntitySystemTest::bAllowCreation; }

        void Configure() override
        {
            RequireUpdate(EUpdateStage::PrePhysics);
            DeclareRead("SStaticMeshComponent");
        }
    };

    // Closes a loop through the other ordered test systems, so a test can prove a cycle still schedules every system.
    REFLECT()
    class RUNTIME_API CEntitySystemCycleTest : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return CEntitySystemTest::bAllowCreation; }

        void Configure() override
        {
            RequireUpdate(EUpdateStage::PrePhysics);
            RunsAfter<CEntitySystemLastTest>();
            RunsBefore<CEntitySystemReaderTest>();
            DeclareRead("SStaticMeshComponent");
        }
    };

    // Records what its own constructor could see, so a test can prove identity lands before the body runs.
    REFLECT()
    class RUNTIME_API CConstructorIdentityTest : public CObject
    {
        GENERATED_BODY()
    public:

        CConstructorIdentityTest()
            : SeenClass(GetClass())
            , SeenName(GetName())
            , SeenPackage(GetPackage())
        {}

        CClass*   SeenClass;
        FName     SeenName;
        CPackage* SeenPackage;
    };

    // Asks for its own default object from its constructor, which without a guard recurses forever.
    REFLECT()
    class RUNTIME_API CSelfDefaultTest : public CObject
    {
        GENERATED_BODY()
    public:

        CSelfDefaultTest()
            : OwnDefault(bAskForOwnDefault ? StaticClass()->GetDefaultObject() : nullptr)
        {}

        // Off by default so startup does not log the guard; defined in the library so tests share its copy.
        static bool bAskForOwnDefault;

        CObject* OwnDefault;
    };

    // Simulation test state, an integer position plus a float that drifts apart if any peer computes it differently.
    REFLECT(Component, Rollback, HideInComponentList)
    struct RUNTIME_API SSimTestBody
    {
        GENERATED_BODY()

        // The player who drives it, or -1 for a projectile.
        PROPERTY()
        int32 Owner = -1;

        PROPERTY()
        int32 X = 0;

        PROPERTY()
        float Energy = 0.0f;

        PROPERTY()
        int32 Hits = 0;
    };

    REFLECT()
    struct RUNTIME_API SSimTestInput
    {
        GENERATED_BODY()

        PROPERTY()
        int32 MoveX = 0;

        PROPERTY()
        bool bFire = false;
    };

    // Moves each player's body by its input, fires projectiles that fly, draw random hits and despawn, all in SimId order.
    REFLECT()
    class RUNTIME_API CSimTestSystem : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return CEntitySystemTest::bAllowCreation; }

        void Configure() override { RequireUpdate(EUpdateStage::Simulation); }

        void OnExclusiveUpdate(const SExclusiveContext& Context) override;

        // Nudges this peer's state at one tick, so a test can prove the checksums catch a desync.
        int32 CorruptAtTick = -1;

        // Runs a C# port of this system's tick instead, so a test can hold the two languages to the same state.
        void (*ManagedTick)(const SExclusiveContext*) = nullptr;

        int32 ProjectilesSpawned = 0;
    };

    // A native RPC, so a test proves a plain call goes through the generated override and still runs the body here.
    REFLECT()
    class RUNTIME_API CEntityScriptRpcTest : public CEntityScript
    {
        GENERATED_BODY()
    public:

        FUNCTION(Rpc = Host)
        virtual void Ping(int32 Value, const FString& Label) { Received.Add(Lumina::Format("base {} {}", Value, Label)); }

        // Any client may call it, as for a door every player can open.
        FUNCTION(Rpc = Host, NetFlags = AnyCaller)
        virtual void Knock(int32 Value) { Received.Add(Lumina::Format("knock {}", Value)); }

        TVector<FString> Received;
    };

    // Inherits Ping and replaces its body, so the generated override has to reach the most derived one.
    REFLECT()
    class RUNTIME_API CEntityScriptRpcDerivedTest : public CEntityScriptRpcTest
    {
        GENERATED_BODY()
    public:

        void Ping(int32 Value, const FString& Label) override { Received.Add(Lumina::Format("derived {} {}", Value, Label)); }
    };

    // A replicated field with a change handler, so a test proves arriving values reach the handler only at the sync point.
    REFLECT()
    class RUNTIME_API CEntityScriptSyncTest : public CEntityScript
    {
        GENERATED_BODY()
    public:

        PROPERTY(Sync, Change = OnHealthChanged)
        int32 Health = 100;

        FUNCTION()
        void OnHealthChanged(int32 Old, int32 New) { Changes.Add(Lumina::Format("{} {}", Old, New)); }

        TVector<FString> Changes;
    };

    // A field the owner writes and the host snaps and validates, so tests cover every Sync option on a C++ script.
    REFLECT()
    class RUNTIME_API CEntityScriptOwnerSyncTest : public CEntityScript
    {
        GENERATED_BODY()
    public:

        PROPERTY(Sync = FromOwner, Change = OnSpeedChanged, Validate = IsSpeedAllowed, Quantize = 0.5, Rate = 20)
        float Speed = 0.0f;

        FUNCTION()
        bool IsSpeedAllowed(float Proposed) { return Proposed <= 10.0f; }

        FUNCTION()
        void OnSpeedChanged(float Old, float New) { Changes.Add(Lumina::Format("{} {}", Old, New)); }

        TVector<FString> Changes;
    };

    REFLECT()
    class RUNTIME_API CEntityScriptBroadcastTest : public CEntityScript
    {
        GENERATED_BODY()
    public:

        FUNCTION(Rpc = Broadcast)
        virtual void Shout(int32 Value) { ++Shouts; }

        int32 Shouts = 0;
    };

    // Hands each packet straight to the backends it is linked to, so a test runs a whole session with no socket.
    REFLECT()
    class RUNTIME_API CNetBackendTest : public CNetBackend
    {
        GENERATED_BODY()
    public:

        bool ShouldCreate() override { return bCreate; }
        void OnStart() override { Log.Add("start"); }
        void OnUpdate(float DeltaTime) override { ++Updates; }
        void OnWorldChanged() override { Log.Add("world"); }
        void OnStop() override { Log.Add("stop"); }
        bool OnConnect(const SNetAddress& Address) override;
        bool OnHost(const SNetAddress& Address) override;
        void OnSend(const SNetPacket& Packet) override;
        bool OnKick(uint32 Connection, bool bBan) override;

        // Set on the default object by a test that wants game worlds to pick this backend up, and off for every other.
        bool bCreate = false;
        bool bAccept = true;

        // The other end of the link, and the id this peer is known by there.
        CNetBackendTest*          Host = nullptr;
        TVector<CNetBackendTest*> Peers;
        uint32                    Id = 0;

        TVector<FString>    Log;
        TVector<SNetPacket> Sent;
        int32               Updates = 0;
    };
}
