#include "RuntimePCH.h"
#include "WorldManager.h"
#include "Core/Object/Package/Package.h"
#include "Core/Console/ConsoleVariable.h"
#include "Audio/AudioContext.h"
#include "Audio/AudioGlobals.h"
#include "Core/Engine/Engine.h"
#include "Core/Profiler/Profile.h"
#include "Input/InputViewport.h"
#include "Renderer/ImmediateLineRenderer.h"
#include "Renderer/RenderManager.h"
#include "TaskSystem/TaskSystem.h"


namespace Lumina
{
    RUNTIME_API FWorldManager* Global::GWorldManager = nullptr;

    static TConsoleVar<float> CVarIdleReclaimSeconds("Editor.RenderScene.IdleReclaimSeconds", 3.0f,
        "Seconds a hidden world's render scene is kept resident before being freed.");

    static TConsoleVar<bool> CVarParallelWorldRender("r.ParallelWorldRender", true,
        "Record each world's render commands on a separate task thread (only engages with >1 live world).");

    FWorldManager::~FWorldManager()
    {
        // Tear down in reverse so PIE/derived contexts go before their source.
        for (auto It = Contexts.rbegin(); It != Contexts.rend(); ++It)
        {
            if ((*It)->World.IsValid())
            {
                (*It)->World->TeardownWorld();
            }
        }
        Contexts.Reset();
    }

    void FWorldManager::BeginFrame(double NowSeconds)
    {
        LUMINA_PROFILE_SCOPE();

        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            if (CWorld* World = Context->World.Get())
            {
                World->AdvanceThrottle(NowSeconds);
            }
        }

        // Several game worlds share the one audio device in multiplayer play, so only the focused window's is heard.
        Audio::Context().SetAudibleOwner(FindAudibleOwner());
    }

    uint64 FWorldManager::FindAudibleOwner() const
    {
        int32  NumGameWorlds = 0;
        CWorld* FirstShown   = nullptr;
        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            CWorld* World = Context->World.Get();
            if (World != nullptr && World->IsGameWorld() && World->IsTickingThisFrame())
            {
                ++NumGameWorlds;
                FirstShown = FirstShown == nullptr && World->GetRenderer() != nullptr ? World : FirstShown;
            }
        }

        if (NumGameWorlds < 2)
        {
            return 0;
        }

        const FInputViewport* Active = FInputViewportRegistry::Get().GetActiveViewport();
        const CWorld* Focused = Active != nullptr ? Active->GetWorld() : nullptr;
        if (Focused != nullptr && Focused->IsGameWorld() && Focused->IsTickingThisFrame())
        {
            return Focused->GetAudioOwner();
        }

        // No game window has focus yet, so the first one that draws is heard rather than all of them at once.
        return FirstShown != nullptr ? FirstShown->GetAudioOwner() : 0;
    }

    void FWorldManager::UpdateWorlds(const FUpdateContext& UpdateContext)
    {
        LUMINA_PROFILE_SCOPE();

        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            CWorld* World = Context->World.Get();
            if (World == nullptr || !World->IsTickingThisFrame())
            {
                continue;
            }

            // Whatever this world starts playing is its own, which is how a world without focus is silenced.
            Audio::Context().SetVoiceOwner(World->GetAudioOwner());
            World->Update(UpdateContext);
        }
        Audio::Context().SetVoiceOwner(0);
    }

    void FWorldManager::BeginImmediateLines()
    {
        LUMINA_PROFILE_SCOPE();

        // Mirrors ExtractWorlds's filter exactly, or a producer fills a buffer nobody snapshots.
        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            CWorld* World = Context->World.Get();
            if (World == nullptr || World->GetRenderer() == nullptr)
            {
                continue;
            }

            if (!World->IsTickingThisFrame())
            {
                if (FImmediateLineRenderer* Lines = World->GetRenderer()->GetImmediateLines())
                {
                    Lines->CloseFrame();
                }
                continue;
            }

            World->GetRenderer()->BeginImmediateLines();
        }
    }

    void FWorldManager::ReclaimIdleRenderers(double NowSeconds)
    {
        LUMINA_PROFILE_SCOPE();

        const double Grace = (double)CVarIdleReclaimSeconds.GetValue();

        // A play session returns to the world it started from, so that scene is not idle, only hidden.
        auto IsPlaySource = [this](const CWorld* World)
        {
            for (const TUniquePtr<FWorldContext>& Context : Contexts)
            {
                if (Context->bPIE && Context->SourceWorld.Get() == World)
                {
                    return true;
                }
            }
            return false;
        };

        // One reclaim per frame, since DestroyRenderer calls WaitIdle and batching stalls hard.
        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            CWorld* World = Context->World.Get();
            if (World != nullptr && !IsPlaySource(World) && World->ReclaimIdleRenderer(NowSeconds, Grace))
            {
                break;
            }
        }
    }

    void FWorldManager::TickPhysics()
    {
        LUMINA_PROFILE_SCOPE();

        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            CWorld* World = Context->World.Get();
            if (World == nullptr || !World->IsTickingThisFrame())
            {
                continue;
            }

            World->TickPhysics();

            // Dispatched on the thread that stepped it, so the queue never outlives its frame.
            Audio::Context().SetVoiceOwner(World->GetAudioOwner());
            World->DispatchPhysicsEvents();
            World->FlushCommands();
        }
        Audio::Context().SetVoiceOwner(0);
    }

    void FWorldManager::ExtractWorlds()
    {
        LUMINA_PROFILE_SCOPE();

        // Opens a new extract generation, which is what keeps retained slots alive while drawn.
        if (FRenderManager* RenderManager = TryRender())
        {
            RenderManager->GetReleaseQueue().BeginExtract();
        }

        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            CWorld* World = Context->World.Get();
            // Skip renderer-less worlds (dedicated server) so the editor never extracts an invisible world.
            if (World == nullptr || !World->IsTickingThisFrame() || World->GetRenderer() == nullptr)
            {
                continue;
            }

            World->Extract();
        }
    }

    void FWorldManager::RenderWorlds(uint8 FrameIndex)
    {
        LUMINA_PROFILE_SCOPE();
        
        // bExtractedThisFrame clears at the start of Extract, so a idle world keeps it set.
        uint32 LiveWorlds = 0;
        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            CWorld* World = Context->World.Get();
            IRenderScene* Renderer = World ? World->GetRenderer() : nullptr;
            if (Renderer == nullptr || !World->IsTickingThisFrame())
            {
                // A world that has never composited shows undefined Output, which the editor draws as red.
                if (Renderer != nullptr && !Renderer->HasCompositedFrame() && !Context->bWarnedRenderSkip)
                {
                    Context->bWarnedRenderSkip = true;
                    LOG_WARN("World '{}' skipped by the render gate before its first composite (suspended={}); "
                             "its viewport stays empty until it ticks.",
                             World->GetName(), World->IsSuspended());
                }
                continue;
            }
            Context->bWarnedRenderSkip = false;
            Renderer->PrepareRender(FrameIndex);
            ++LiveWorlds;
        }
        
        auto RecordContext = [&](uint32 i)
        {
            CWorld* World = Contexts[i]->World.Get();
            IRenderScene* Renderer = World ? World->GetRenderer() : nullptr;
            if (Renderer == nullptr)
            {
                return;
            }
            // Same gate as the prepare loop, so a throttled viewport keeps showing its last frame.
            if (World->IsTickingThisFrame())
            {
                Renderer->RenderView(FrameIndex);
            }
        };

        // Parallel only earns its keep with multiple live worlds; one world takes the serial path.
        if (CVarParallelWorldRender.GetValue() && LiveWorlds > 1)
        {
            Jobs::ParallelFor((uint32)Contexts.Num(), [&](const Jobs::FRange& Range)
            {
                for (uint32 i = Range.Start; i < Range.End; ++i)
                {
                    RecordContext(i);
                }
            }, 1);
        }
        else
        {
            for (int32 i = 0; i < Contexts.Num(); ++i)
            {
                RecordContext(i);
            }
        }

        // Must stay after the record loop, including the parallel branch.
        if (FRenderManager* RenderManager = TryRender())
        {
            RenderManager->GetReleaseQueue().EndRender();
        }
    }

    FWorldContext* FWorldManager::CreateWorldContext(CWorld* World, EWorldType Type, ENetMode NetMode, bool bBot)
    {
        LUMINA_PROFILE_SCOPE();
        if (World == nullptr)
        {
            return nullptr;
        }

        if (FWorldContext* Existing = FindContext(World))
        {
            return Existing;
        }

        TUniquePtr<FWorldContext> Context = MakeUnique<FWorldContext>();
        Context->World   = World;
        Context->Type    = Type;
        Context->NetMode = NetMode;
        Context->bBot    = bBot;

        FWorldContext* Raw = Context.get();
        
        Contexts.Add(Move(Context));

        World->OwningContext = Raw;

        World->InitializeWorld(Type);

        // Loading frees far more than it keeps, and without a trim those spans stay cached for the session.
        if (Global::GEngine != nullptr)
        {
            Global::GEngine->ScheduleCacheTrim();
        }

        return Raw;
    }

    void FWorldManager::DestroyWorldContext(CWorld* World)
    {
        if (World == nullptr)
        {
            return;
        }

        for (int32 i = 0; i < Contexts.Num(); ++i)
        {
            if (Contexts[i]->World.Get() == World)
            {
                if (Global::GEngine != nullptr)
                {
                    Global::GEngine->ScheduleCacheTrim();
                }
                World->TeardownWorld();
                World->OwningContext = nullptr;

                int32 Last = Contexts.Num() - 1;
                if (i != Last)
                {
                    std::swap(Contexts[i], Contexts[Last]);
                }
                Contexts.Pop();
                return;
            }
        }

        // Not registered, tear down anyway so the caller's expectations hold.
        World->TeardownWorld();
    }

    FWorldContext* FWorldManager::FindContext(CWorld* World)
    {
        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            if (Context->World.Get() == World)
            {
                return Context.get();
            }
        }
        return nullptr;
    }

    FWorldContext* FWorldManager::GetPrimaryGameContext()
    {
        for (const TUniquePtr<FWorldContext>& Context : Contexts)
        {
            if (Context->Type == EWorldType::Game)
            {
                return Context.get();
            }
        }
        return nullptr;
    }

    CWorld* FWorldManager::StartPIE(CWorld* SourceWorld, EWorldType SessionType, ENetMode NetMode)
    {
        LUMINA_PROFILE_SCOPE();
        if (SourceWorld == nullptr)
        {
            return nullptr;
        }

        TStrongObjectPtr<CWorld> PIEWorld = CWorld::DuplicateWorld(SourceWorld);
        if (PIEWorld == nullptr)
        {
            return nullptr;
        }

        FWorldContext* Ctx = CreateWorldContext(PIEWorld.Get(), SessionType, NetMode);
        if (Ctx != nullptr)
        {
            Ctx->bPIE = true;
            Ctx->SourceWorld = SourceWorld;

            // Map identity is the editor source map's path, which lets a PIE client skip travel.
            if (CPackage* Pkg = SourceWorld->GetPackage())
            {
                Ctx->MapPath = FString(*Pkg->GetName());
            }
        }

        return PIEWorld.Get();
    }

    void FWorldManager::StopPIE(CWorld* PIEWorld)
    {
        DestroyWorldContext(PIEWorld);
    }
}
