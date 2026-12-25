#include "RHITestHarness.h"

#include "Log/Log.h"

// Negative controls that PASS when validation reports them; CPU-side ONLY, a GPU-side fault poisons the device.

namespace Lumina::RHITests
{
    // A plain core-validation violation with no instrumentation, the control for the control.
    RHI_TEST_EXPECT_VALIDATION(SelfTest, TransferInsideRenderPass)
    {
        RHI::FTextureDesc Desc;
        Desc.Type      = RHI::ETextureType::Tex2D;
        Desc.Dimension = FUIntVector3(16, 16, 1);
        Desc.Format    = EFormat::RGBA8_UNORM;
        Desc.Usage     = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::TransferDst;

        const RHI::FTextureH Target = Ctx.CreateTexture(Desc, "RHITests.SelfTestTarget");
        RHI_REQUIRE(RHI::IsValid(Target));

        RHI::FRenderPassDesc Pass;
        Pass.Color[0] = { .Texture = Target, .LoadOp = RHI::ELoadOp::Clear };

        const RHI::FCmdListH CL = Ctx.OpenCL();
        RHI::CmdBeginRenderPass(CL, Pass);
        constexpr float Black[4] = {};
        RHI::CmdClearTexture(CL, Target, Black);
        RHI::CmdEndRenderPass(CL);
        Ctx.SubmitAndWait(CL);
    }

    // A layer without the device address extension falls back to vkCmdFillBuffer, which this must still catch.
    RHI_TEST_EXPECT_VALIDATION(SelfTest, MemzeroInsideRenderPass)
    {
        RHI::FTextureDesc Desc;
        Desc.Type      = RHI::ETextureType::Tex2D;
        Desc.Dimension = FUIntVector3(16, 16, 1);
        Desc.Format    = EFormat::RGBA8_UNORM;
        Desc.Usage     = RHI::EImageUsageFlags::ColorAttachment;

        const RHI::FTextureH Target = Ctx.CreateTexture(Desc, "RHITests.MemzeroTarget");
        RHI_REQUIRE(RHI::IsValid(Target));

        RHI::FRenderPassDesc Pass;
        Pass.Color[0] = { .Texture = Target, .LoadOp = RHI::ELoadOp::Clear };

        const RHI::FGPUAllocation Buffer = Ctx.Malloc(256, RHI::EMemoryType::GPUOnly, "RHITests.MemzeroInsideRenderPass");
        RHI_REQUIRE(Buffer.Gpu != 0);

        const RHI::FCmdListH CL = Ctx.OpenCL();
        RHI::CmdBeginRenderPass(CL, Pass);
        RHI::CmdMemset(CL, { Buffer.Gpu, 256 });
        RHI::CmdEndRenderPass(CL);
        Ctx.SubmitAndWait(CL);
    }
}
