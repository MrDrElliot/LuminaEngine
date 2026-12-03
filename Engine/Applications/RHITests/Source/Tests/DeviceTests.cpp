#include "RHITestHarness.h"

#include "Log/Log.h"
#include "Renderer/RHITexture.h"

namespace Lumina::RHITests
{
    RHI_TEST(Device, DeviceInfoIsPopulated)
    {
        const RHI::FDeviceCaps& Info = RHI::GetDeviceCaps();
        RHI_CHECK(!Info.Name.IsEmpty());
        RHI_CHECK(!Info.APIName.IsEmpty());
        RHI_CHECK(Info.VendorID != 0);
    }

    RHI_MESH_TEST(Device, MeshWorkGroupLimitIsUsable)
    {
        // Every meshlet draw folds its grid against this. Zero would silently drop every draw.
        RHI_CHECK(RHI::GetDeviceCaps().MaxMeshWorkGroupCount > 0);
    }

    RHI_TEST(Device, CPUWriteSliceCapLeavesRoom)
    {
        // Every CPU-written ring is sized from this, so zero would leave the transient and staging rings empty.
        RHI_CHECK(RHI::GetCPUWriteSliceCap(RHI::kFramesInFlight) > 0);
    }

    RHI_TEST(Device, GlobalHeapExists)
    {
        RHI_CHECK(RHI::IsValid(RHI::GetGlobalHeap()));
    }

    RHI_TEST(Device, FallbackTextureIsRegistered)
    {
        // Without this a missing texture reads whatever the slot happened to contain.
        RHI_CHECK(RHI::Textures::DefaultResourceID() != RHI::kInvalidHeapSlot);
    }

    RHI_TEST(Device, QueueTimelinesAreDistinct)
    {
        const RHI::FSemaphoreH Graphics = RHI::GetQueueTimeline(RHI::EQueueType::Graphics);
        const RHI::FSemaphoreH Transfer = RHI::GetQueueTimeline(RHI::EQueueType::Transfer);
        const RHI::FSemaphoreH Compute  = RHI::GetQueueTimeline(RHI::EQueueType::Compute);

        RHI_CHECK(RHI::IsValid(Graphics));
        RHI_CHECK(RHI::IsValid(Transfer));
        RHI_CHECK(RHI::IsValid(Compute));
        RHI_CHECK(Graphics.Handle != Transfer.Handle);
        RHI_CHECK(Graphics.Handle != Compute.Handle);
    }

    RHI_TEST(Device, FramePumpIsStable)
    {
        // Well past a full ring rotation with nothing else running should be completely inert.
        Ctx.PumpFrames(RHI::kFramesInFlight * 8);
    }
}
