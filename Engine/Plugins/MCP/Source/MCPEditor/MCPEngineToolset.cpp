#include "MCPEngineToolset.h"

#include "Agent/AgentObjectEdit.h"
#include "Agent/AgentToolMarshal.h"
#include "Audio/AudioGlobals.h"
#include "Core/Engine/Engine.h"
#include "Config/Config.h"
#include "Core/Delegates/ScriptDelegate.h"
#include "Core/Engine/FrameStats.h"
#include "Core/Math/Math.h"
#include "Core/Object/ObjectArray.h"
#include "Memory/MemoryTracking.h"
#include "Memory/Memory.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Containers/Algorithm.h"
#include "Platform/Process/PlatformProcess.h"
#include "Renderer/GPUProfiler.h"
#include "Renderer/RHI.h"
#include "Renderer/RHIDiagnostics.h"
#include "Renderer/RenderManager.h"
#include "Renderer/MaterialManager.h"
#include "Assets/AssetTypes/Material/MaterialOverrideSlots.h"
#include "World/ECS/Registry.h"
#include "World/World.h"
#include "World/WorldManager.h"

namespace Lumina::MCP
{
    namespace MCPEngineToolsetInternal
    {
        const char* EngineWorldTypeName(EWorldType Type)
        {
            switch (Type)
            {
            case EWorldType::Game:       return "Game";
            case EWorldType::Simulation: return "Simulation";
            case EWorldType::Editor:     return "Editor";
            default:                     return "None";
            }
        }

        void FillEngineStats(const SEngineStatsParams& In, SEngineStats& Out)
        {
            const FrameStats::FSummary Summary = FrameStats::Summarize(Math::Clamp(In.Worst, 0, 100));
            Out.Frames = (int32)Summary.Frames;
            Out.WindowSeconds = (float)Summary.WindowSeconds;
            Out.MeanMs = Summary.MeanMs;
            Out.P50Ms = Summary.P50Ms;
            Out.P95Ms = Summary.P95Ms;
            Out.P99Ms = Summary.P99Ms;
            Out.MaxMs = Summary.MaxMs;
            Out.Over33Ms = (int32)Summary.Over33Ms;
            Out.Over50Ms = (int32)Summary.Over50Ms;
            Out.Over100Ms = (int32)Summary.Over100Ms;
            Out.Over250Ms = (int32)Summary.Over250Ms;
            for (const FrameStats::FHitch& Hitch : Summary.Worst)
            {
                SEngineFrame& Frame = Out.Worst.EmplaceGetRef();
                Frame.AtSeconds = Hitch.TimeSeconds;
                Frame.FrameMs = Hitch.FrameMs;
            }

            Out.ProcessMemoryMB = (int32)Platform::GetProcessMemoryUsageMegaBytes();

            RHI::FGPUMemoryStats Gpu;
            RHI::GetGPUMemoryStats(Gpu);
            Out.GpuUsageMB = (int32)(Gpu.TotalUsage / Constants::kMiB);
            Out.GpuBudgetMB = (int32)(Gpu.TotalBudget / Constants::kMiB);
            Out.GpuAllocations = (int32)Gpu.TotalAllocations;

            Out.TrackedNativeMB = (int32)(Memory::GetTrackedLiveBytes() / Constants::kMiB);
            if (FRenderManager* Render = TryRender())
            {
                Out.RenderPercentage = Render->GetDynamicResolution().GetDrawnScale() * 100.0f;
                Out.MaterialSlots = (int32)Render->GetMaterialManager().GetNumMaterials();
                Out.MaterialOverrideSlots = (int32)Render->GetMaterialOverrideSlots()->GetNumSlots();
            }
            DotNet::FScriptDiagnostics Managed;
            if (DotNet::GetRuntimeDiagnostics(Managed, false))
            {
                Out.ManagedHeapMB = (int32)(Managed.ManagedHeapBytes / (int64)Constants::kMiB);
            }

            Out.LiveObjects = Object::Internal::GetNumAliveObjects();
            Out.ManagedBindings = (int32)GetLiveManagedBindingCount();

            const IAudioContext& Audio = Audio::Context();
            Out.Voices = (int32)Audio.GetActiveVoiceCount();
            Out.VoicesHeard = (int32)Audio.GetAudibleVoiceCount();
            Out.VoiceLimit = (int32)Audio.GetMaxVoiceCount();
            Out.VoicesDropped = (int32)Audio.GetDroppedVoiceCount();

            if (Global::GWorldManager != nullptr)
            {
                Global::GWorldManager->ForEachWorld([&Out](CWorld& World)
                {
                    SEngineWorldStats& Stats = Out.Worlds.EmplaceGetRef();
                    Stats.Name = World.GetName().ToString();
                    Stats.Type = EngineWorldTypeName(World.GetWorldType());
                    Stats.Entities = World.GetEntityRegistry().NumEntities();
                });
            }

            if (In.bResetFrames)
            {
                FrameStats::Reset();
            }
        }

        float EngineBytesToMB(uint64 Bytes) { return (float)((double)Bytes / (double)Constants::kMiB); }

        // The tracker and allocator wrappers sit at the top of every stack, and say nothing about who allocated.
        bool IsEngineAllocatorFrame(const FString& Frame)
        {
            return Frame.Find("MemoryTracking") != Constants::kIndexNone || Frame.Find("Memory::Malloc") != Constants::kIndexNone
                || Frame.Find("Memory::Realloc") != Constants::kIndexNone || Frame.Find("FPagedHeap") != Constants::kIndexNone
                || Frame.Find("operator new") != Constants::kIndexNone || Frame.Find("Memory::New") != Constants::kIndexNone;
        }

        void FillEngineMemoryReport(const SMemoryReportParams& In, SMemoryReport& Out)
        {
            if (In.Callstacks == "On" || In.Callstacks == "Off")
            {
                Memory::SetCaptureCallstacks(In.Callstacks == "On");
            }
            Out.bCallstacks = Memory::IsCapturingCallstacks();

            Out.ProcessMB = (int32)Platform::GetProcessMemoryUsageMegaBytes();
            Out.TrackedNativeMB = EngineBytesToMB(Memory::GetTrackedLiveBytes());
            Out.TrackedAllocations = (int32)Memory::GetTrackedLiveCount();
            if (!In.StatsFile.IsEmpty())
            {
                Memory::DumpHeapStats(*In.StatsFile);
            }

            DotNet::FScriptDiagnostics Managed;
            if (DotNet::GetRuntimeDiagnostics(Managed, In.bCollectManaged))
            {
                Out.ManagedHeapMB = EngineBytesToMB((uint64)Managed.ManagedHeapBytes);
                Out.ManagedCommittedMB = EngineBytesToMB((uint64)Managed.CommittedBytes);
                Out.ScriptContexts = Managed.AliveScriptAlcCount;
            }

            Platform::FAddressSpaceStats Space;
            Platform::GetAddressSpaceStats(Space, In.bIncludeHeaps);
            const Memory::FHeapStats EngineHeap = Memory::GetHeapStats();
            const uint64 Heap = Space.bHeapWalkValid ? Space.HeapCommitted : 0;
            const uint64 ManagedCommit = (uint64)Math::Max<int64>(Managed.CommittedBytes, 0);
            Out.PrivateCommittedMB = EngineBytesToMB(Space.PrivateCommitted);
            Out.EngineHeapReservedMB = EngineBytesToMB(EngineHeap.ReservedBytes);
            Out.EngineHeapCommittedMB = EngineBytesToMB(EngineHeap.CommittedBytes);
            Out.EngineHeapFreeMB = EngineBytesToMB(EngineHeap.RetainedBytes + EngineHeap.ThreadCachedBytes);
            Out.HeapCommittedMB = EngineBytesToMB(Heap);
            Out.ReservedMB = EngineBytesToMB(Space.Reserved);
            const uint64 Explained = EngineHeap.CommittedBytes + Heap + ManagedCommit;
            Out.UnattributedMB = EngineBytesToMB(Space.PrivateCommitted > Explained ? Space.PrivateCommitted - Explained : 0);

            const int32 Top = Math::Clamp(In.Top, 1, 64);
            constexpr uint32 MaxCategories = 128;
            TVector<Memory::FMemoryCategoryStats> Categories(MaxCategories);
            Categories.SetNum(Memory::GetCategoryStats(Categories.GetData(), MaxCategories));
            Algo::Sort(Categories, [](const Memory::FMemoryCategoryStats& A, const Memory::FMemoryCategoryStats& B) { return A.LiveBytes > B.LiveBytes; });
            for (const Memory::FMemoryCategoryStats& Stats : Categories)
            {
                if (Out.Categories.Num() >= Top || Stats.LiveBytes == 0)
                {
                    break;
                }
                SMemoryCategory& Category = Out.Categories.EmplaceGetRef();
                Category.Name = Stats.Name;
                Category.LiveMB = EngineBytesToMB(Stats.LiveBytes);
                Category.LiveCount = (int32)Stats.LiveCount;
                Category.PeakMB = EngineBytesToMB(Stats.PeakBytes);
            }

            if (Out.bCallstacks)
            {
                TVector<Memory::FCallSiteStat> Sites((size_t)Top);
                Sites.SetNum(Memory::GetTopCallSites(Sites.GetData(), (uint32)Top, Memory::ECallSiteSort::LiveBytes,
                    In.Category.IsEmpty() ? nullptr : *In.Category));
                for (const Memory::FCallSiteStat& Site : Sites)
                {
                    SMemoryCallSite& Entry = Out.CallSites.EmplaceGetRef();
                    Entry.Category = Site.CatName;
                    Entry.LiveKB = (float)((double)Site.LiveBytes / 1024.0);
                    Entry.LiveCount = (int32)Site.LiveCount;
                    for (uint32 Frame = 0; Frame < Site.FrameCount && Entry.Frames.Num() < 8; ++Frame)
                    {
                        char Text[512];
                        Memory::ResolveSymbol(Site.Frames[Frame], Text, sizeof(Text));
                        FString Resolved(Text);
                        if (!IsEngineAllocatorFrame(Resolved))
                        {
                            Entry.Frames.Add(Move(Resolved));
                        }
                    }
                }
            }

            RHI::FGPUMemoryStats GpuStats;
            RHI::GetGPUMemoryStats(GpuStats);
            for (const RHI::FGPUMemoryHeapStats& Heap : GpuStats.Heaps)
            {
                SMemoryGpuHeap& Row = Out.GpuHeaps.EmplaceGetRef();
                Row.Index = (int32)Heap.HeapIndex;
                Row.bDeviceLocal = Heap.bDeviceLocal;
                Row.bHostVisible = Heap.bHostVisible;
                Row.UsageMB = EngineBytesToMB(Heap.UsageBytes);
                Row.BlockMB = EngineBytesToMB(Heap.BlockBytes);
                Row.BudgetMB = EngineBytesToMB(Heap.BudgetBytes);
            }

            TVector<RHI::FGPUAllocationInfo> GpuAllocations;
            RHI::GetGPUAllocations(GpuAllocations);
            THashMap<FString, SMemoryGpuCategory> GpuByCategory;
            for (const RHI::FGPUAllocationInfo& Allocation : GpuAllocations)
            {
                const bool bTexture = Allocation.Kind == RHI::EGPUAllocationKind::Texture;
                const bool bHostVisible = !bTexture && Allocation.Memory != RHI::EMemoryType::GPUOnly;
                (bHostVisible ? Out.GpuHostVisibleMB : Out.GpuDeviceLocalMB) += EngineBytesToMB(Allocation.Size);

                const FStringView FullName(Allocation.Name);
                const int32 PrefixEnd = FullName.Find('.');
                const FStringView Prefix = FullName.IsEmpty() ? FStringView("<unnamed>") : (PrefixEnd == Constants::kIndexNone || In.bGpuFullNames ? FullName : FullName.Left(PrefixEnd));
                const char* MemoryName = bTexture ? "Texture"
                    : Allocation.Memory == RHI::EMemoryType::CPUWrite ? "CPUWrite"
                    : Allocation.Memory == RHI::EMemoryType::CPURead ? "CPURead" : "GPUOnly";

                FString Key(Prefix);
                Key += '|';
                Key += MemoryName;
                SMemoryGpuCategory& Row = GpuByCategory.FindOrAdd(Key);
                Row.Name = FString(Prefix);
                Row.Memory = MemoryName;
                Row.MB += EngineBytesToMB(Allocation.Size);
                ++Row.Count;
            }
            for (auto& [Key, Row] : GpuByCategory)
            {
                Out.GpuCategories.Add(Move(Row));
            }
            Algo::Sort(Out.GpuCategories, [](const SMemoryGpuCategory& A, const SMemoryGpuCategory& B) { return A.MB > B.MB; });
            if (Out.GpuCategories.Num() > Top)
            {
                Out.GpuCategories.SetNum(Top);
            }

            if (In.bReset)
            {
                Memory::ResetTracking();
            }
        }

        CClass* FindEngineSettingsClass(FStringView Wanted)
        {
            CClass* Found = nullptr;
            Global::GConfig->ForEachSettingsClass([&](CClass* Class)
            {
                const FString Name(*Class->GetName().ToString());
                const FString Display = Class->HasMeta("DisplayName") ? Class->GetMeta("DisplayName") : FString();
                const FStringView Bare = FStringView(Name).StartsWith('C') ? FStringView(Name).Mid(1) : FStringView(Name);
                if (Found == nullptr && (EqualsIgnoreCase(Wanted, FStringView(Name)) || EqualsIgnoreCase(Wanted, Bare)
                    || EqualsIgnoreCase(Wanted, FStringView(Display))))
                {
                    Found = Class;
                }
            });
            return Found;
        }

        SSettingsClassInfo DescribeEngineSettingsClass(CClass* Class)
        {
            SSettingsClassInfo Info;
            Info.Name        = FString(*Class->GetName().ToString());
            Info.DisplayName = Class->HasMeta("DisplayName") ? Class->GetMeta("DisplayName") : Info.Name;
            Info.ConfigFile  = Class->HasMeta("ConfigFile") ? Class->GetMeta("ConfigFile") : FString();
            return Info;
        }

        FString GetEngineSettings(const SEngineSettingsParams& In, SEngineSettingsResult& Out)
        {
            if (In.Class.IsEmpty())
            {
                Global::GConfig->ForEachSettingsClass([&](CClass* Class) { Out.Classes.Add(DescribeEngineSettingsClass(Class)); });
                return {};
            }

            CClass* Class = FindEngineSettingsClass(FStringView(In.Class));
            if (Class == nullptr)
            {
                return Lumina::Format("No settings class named '{}'.", In.Class);
            }

            FJsonValue Values;
            if (const Agent::FMarshalResult Written = Agent::WriteStruct(Class, Class->GetDefaultObject(), Values);
                !Written.IsValid())
            {
                return Written.Error;
            }

            SSettingsClassInfo& Info = Out.Classes.EmplaceGetRef(DescribeEngineSettingsClass(Class));
            Info.Values = Values.ToString();
            return {};
        }

        FString SetEngineSetting(const SEngineSettingsParams& In, SEngineSettingsResult& Out)
        {
            CClass* Class = FindEngineSettingsClass(FStringView(In.Class));
            if (Class == nullptr)
            {
                return Lumina::Format("No settings class named '{}'.", In.Class);
            }

            FJsonValue Value;
            if (!FJsonValue::Parse(In.Value, Value))
            {
                return "Value is not JSON. Strings and enum names need quotes.";
            }

            CObject* Defaults = Class->GetDefaultObject();
            const Agent::FObjectEditResult Edit = Agent::SetObjectProperty(
                Class, Defaults, Defaults, FStringView(In.Path), Value, "Set Setting (agent)");
            if (!Edit.IsValid())
            {
                return Edit.Error;
            }

            Global::GConfig->SaveSettings(Class);
            Out.Previous = Edit.Previous;
            Out.Current  = Edit.Current;
            return {};
        }

        FString ProfileEngineGpu(int32 Top, SGpuProfile& Out)
        {
            FGPUProfiler& Profiler = FGPUProfiler::Get();
            if (!Profiler.IsEnabled())
            {
                Profiler.SetEnabled(true);
                return {};
            }
            if (!Profiler.HasResolvedFrame())
            {
                return {};
            }

            const FGPUProfileFrame& Frame = Profiler.GetLatest();
            Out.bReady  = true;
            Out.TotalMs        = (float)Frame.TotalMs;
            Out.GraphicsMs     = (float)Frame.QueueBusyMs[(uint32)RHI::EQueueType::Graphics];
            Out.AsyncComputeMs = (float)Frame.QueueBusyMs[(uint32)RHI::EQueueType::Compute];
            Out.AsyncOverlapMs = (float)Frame.AsyncOverlapMs;
            Out.GraphicsIdleBeforeMs = (float)Frame.GraphicsIdleBeforeMs;
            for (const FGPUProfileScope& Scope : Frame.Scopes)
            {
                SGpuPassTime& Pass = Out.Passes.EmplaceGetRef();
                Pass.Name  = *Scope.Name;
                Pass.Ms     = (float)Scope.DurationMs();
                Pass.StartMs = (float)Scope.StartMs;
                Pass.SelfMs = (float)Scope.SelfMs;
                Pass.Depth  = Scope.Depth;
                Pass.Queue  = GPUProfileQueueName(Scope.Queue);
                if (Scope.ParentIndex != Constants::kIndexNone)
                {
                    Pass.Parent = *Frame.Scopes[Scope.ParentIndex].Name;
                }
            }
            Algo::Sort(Out.Passes, [](const SGpuPassTime& A, const SGpuPassTime& B) { return A.Ms > B.Ms; });
            Out.Passes.SetNum(Math::Min(Out.Passes.Num(), Math::Max(Top, 1)));
            return {};
        }
    }
}

namespace Lumina
{
    FString CEngineToolset::Status(FString& ProjectName, FString& ProjectPath, bool& bHasProject)
    {
        using namespace MCP::MCPEngineToolsetInternal;
        if (Global::GEngine == nullptr)
        {
            return "The engine is not running.";
        }

        bHasProject = Global::GEngine->HasLoadedProject();
        ProjectName = Global::GEngine->GetProjectName();
        ProjectPath = Global::GEngine->GetProjectPath();
        return {};
    }

    FString CEngineToolset::Stats(const SEngineStatsParams& Params, SEngineStats& Result)
    {
        using namespace MCP::MCPEngineToolsetInternal;
        FillEngineStats(Params, Result);
        return {};
    }

    FString CEngineToolset::GpuProfile(SGpuProfile& Result, int32 Top)
    {
        using namespace MCP::MCPEngineToolsetInternal;
        return ProfileEngineGpu(Top, Result);
    }

    FString CEngineToolset::Memory(const SMemoryReportParams& Params, SMemoryReport& Result)
    {
        using namespace MCP::MCPEngineToolsetInternal;
        FillEngineMemoryReport(Params, Result);
        return {};
    }

    FString CEngineToolset::Settings(const SEngineSettingsParams& Params, SEngineSettingsResult& Result)
    {
        using namespace MCP::MCPEngineToolsetInternal;
        return Params.Action == EEngineSettingsAction::Set ? SetEngineSetting(Params, Result) : GetEngineSettings(Params, Result);
    }
}
