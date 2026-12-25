#include "RHITestHarness.h"
#include "Renderer/RHIDiagnostics.h"

#include <chrono>

#include "Containers/Algorithm.h"
#include "Renderer/RHI.h"
#include "Renderer/RHICore.h"
#include "Renderer/RHITexture.h"

namespace Lumina::RHITests
{
    namespace
    {
        using FAllocPerfClock = std::chrono::steady_clock;

        double AllocPerfMicrosecondsSince(FAllocPerfClock::time_point Start)
        {
            return std::chrono::duration<double, std::micro>(FAllocPerfClock::now() - Start).count();
        }
    }

    // Times the create and release paths a level load leans on, printed so a run can be compared against the last one.
    RHI_TEST(AllocPerf, BufferAndTextureChurn)
    {
        constexpr uint32 kBuffers  = 8192;
        constexpr uint32 kTextures = 1024;
        constexpr uint32 kRounds   = 3;
        constexpr uint64 kBufferSizes[] = { 4 * 1024, 16 * 1024, 64 * 1024, 256 * 1024, 1024 * 1024 };

        TVector<RHI::FGPUAllocation> Buffers;
        TVector<RHI::FTextureH> Textures;
        Buffers.Reserve(kBuffers);
        Textures.Reserve(kTextures);
        uint32 WarmPageCount = 0;

        for (uint32 Round = 0; Round < kRounds; ++Round)
        {
            FAllocPerfClock::time_point Start = FAllocPerfClock::now();
            for (uint32 Index = 0; Index < kBuffers; ++Index)
            {
                Buffers.Add(RHI::Malloc(kBufferSizes[Index % 5], RHI::EMemoryType::GPUOnly));
            }
            const double MallocUs = AllocPerfMicrosecondsSince(Start);

            Start = FAllocPerfClock::now();
            for (const RHI::FGPUAllocation& Buffer : Buffers)
            {
                RHI::Retire(Buffer);
            }
            const double RetireUs = AllocPerfMicrosecondsSince(Start);

            Start = FAllocPerfClock::now();
            for (uint32 Index = 0; Index < kTextures; ++Index)
            {
                Textures.Add(RHI::CreateTexture(MakeSampledDesc(64u << (Index % 3))));
            }
            const double CreateUs = AllocPerfMicrosecondsSince(Start);

            Start = FAllocPerfClock::now();
            for (RHI::FTextureH Texture : Textures)
            {
                RHI::Retire(Texture);
            }
            const double RetireTextureUs = AllocPerfMicrosecondsSince(Start);

            Start = FAllocPerfClock::now();
            Ctx.PumpFrames(RHI::kFramesInFlight + 1);
            const double DrainUs = AllocPerfMicrosecondsSince(Start);

            const bool bAllValid = Algo::AllOf(Buffers, [](const RHI::FGPUAllocation& Buffer) { return Buffer.Gpu != 0; })
                && Algo::AllOf(Textures, [](RHI::FTextureH Texture) { return RHI::IsValid(Texture); });
            RHI_CHECK(bAllValid);

            std::printf("[ AllocPerf ] round %u  Malloc %.3f us  Retire %.3f us  CreateTexture %.2f us  RetireTexture %.3f us  per call, drain %.2f ms\n",
                Round, MallocUs / kBuffers, RetireUs / kBuffers, CreateUs / kTextures, RetireTextureUs / kTextures, DrainUs / 1000.0);

            // Once a round has drained, the next one must fit in the pages it left rather than ask the driver for more.
            RHI::FGPUPoolStats Pools;
            RHI::GetGPUPoolStats(Pools);
            const uint32 PageCount = Pools.PageCount[(uint32)RHI::EMemoryType::GPUOnly];
            if (Round > 0)
            {
                RHI_CHECK_EQ(PageCount, WarmPageCount);
            }
            WarmPageCount = PageCount;

            Buffers.Reset();
            Textures.Reset();
        }
    }
}
