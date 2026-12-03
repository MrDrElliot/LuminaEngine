#include "RHITestHarness.h"
#include "Log/Log.h"

namespace Lumina::RHITests
{
    RHI_TEST(UserQueue, AcquireHandsOutEachQueueOnce)
    {
        RHI_CHECK(!RHI::AcquireQueue(RHI::EQueueType::Graphics));

        TVector<RHI::FQueueH> Queues;
        while (const RHI::FQueueH Queue = RHI::AcquireQueue(RHI::EQueueType::Compute))
        {
            Queues.Add(Queue);
        }
        if (Queues.IsEmpty())
        {
            LOG_INFO("(no spare compute queue on this device, nothing to exercise)");
            return;
        }

        for (int32 Index = 0; Index < Queues.Num(); ++Index)
        {
            const RHI::FSemaphoreH Timeline = RHI::GetQueueTimeline(Queues[Index]);
            RHI_CHECK(Timeline != RHI::GetQueueTimeline(RHI::EQueueType::Compute));
            RHI_CHECK(Index == 0 || Queues[Index] != Queues[Index - 1]);
        }

        RHI::FQueueH Released = Queues[0];
        RHI::ReleaseQueue(Released);
        RHI_CHECK(!Released);
        RHI_CHECK(RHI::AcquireQueue(RHI::EQueueType::Compute) == Queues[0]);

        for (RHI::FQueueH& Queue : Queues)
        {
            RHI::ReleaseQueue(Queue);
        }
    }

    // Gated on a graphics value nobody has submitted, so a user queue that joined the frame fence would hang here.
    RHI_TEST(UserQueue, PendingWorkDoesNotHoldTheFrame)
    {
        RHI::FQueueH Queue = RHI::AcquireQueue(RHI::EQueueType::Compute);
        if (!Queue)
        {
            LOG_INFO("(no spare compute queue on this device, nothing to exercise)");
            return;
        }

        const RHI::FGPUAllocation Buffer = Ctx.Malloc(256, RHI::EMemoryType::GPUOnly, "RHITests.UserQueuePending");
        RHI_REQUIRE(Buffer.Gpu != 0);

        const RHI::FCmdListH Probe = Ctx.OpenCL();
        const uint64 GraphicsNow = RHI::Submit(RHI::EQueueType::Graphics, TSpan{ &Probe, 1 });
        const RHI::FSemaphoreInfo Gate{ RHI::GetQueueTimeline(RHI::EQueueType::Graphics), GraphicsNow + 1 };

        const RHI::FCmdListH CL = RHI::OpenCommandList(RHI::EQueueType::Compute);
        RHI::CmdMemset(CL, { Buffer.Gpu, 256 }, 7u);
        const uint64 Value = RHI::Submit(Queue, TSpan{ &CL, 1 }, TSpan{ &Gate, 1 });

        Ctx.PumpFrames(2 * RHI::kFramesInFlight);
        RHI_CHECK(RHI::GetSemaphoreValue(RHI::GetQueueTimeline(Queue)) < Value);

        const RHI::FCmdListH Release = Ctx.OpenCL();
        RHI::Submit(RHI::EQueueType::Graphics, TSpan{ &Release, 1 });
        RHI::WaitSemaphore(RHI::GetQueueTimeline(Queue), Value);

        RHI::ReleaseQueue(Queue);
    }

    RHI_TEST(UserQueue, ResultLandsAndListRecycles)
    {
        RHI::FQueueH Queue = RHI::AcquireQueue(RHI::EQueueType::Compute);
        if (!Queue)
        {
            LOG_INFO("(no spare compute queue on this device, nothing to exercise)");
            return;
        }

        const RHI::FGPUAllocation Readback = Ctx.Malloc(256, RHI::EMemoryType::CPURead, "RHITests.UserQueueReadback");
        RHI_REQUIRE(Readback.Gpu != 0 && Readback.Cpu != nullptr);

        const RHI::FCmdListH CL = RHI::OpenCommandList(RHI::EQueueType::Compute);
        RHI::CmdMemset(CL, { Readback.Gpu, 256 }, 0xC0FFEEu);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite, RHI::EStageFlags::Host, RHI::EAccessFlags::HostRead);
        const uint64 Value = RHI::Submit(Queue, TSpan{ &CL, 1 });

        RHI::WaitSemaphore(RHI::GetQueueTimeline(Queue), Value);
        RHI_CHECK_EQ(Readback.CpuAs<const uint32>()[63], 0xC0FFEEu);

        // The free list is last in, first out, so the next open hands back the list the frame just recycled.
        Ctx.PumpFrames(1);
        const RHI::FCmdListH Reopened = RHI::OpenCommandList(RHI::EQueueType::Compute);
        RHI_CHECK(Reopened == CL);
        RHI::ResetCommandList(Reopened);

        RHI::ReleaseQueue(Queue);
    }
}
