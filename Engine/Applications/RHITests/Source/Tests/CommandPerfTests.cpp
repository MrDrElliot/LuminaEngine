#include "RHITestHarness.h"
#include "Renderer/RHIBarriers.h"

#include <algorithm>
#include <chrono>

#include "Renderer/RHI.h"
#include "Renderer/RHICore.h"

namespace Lumina::RHITests
{
    namespace
    {
        constexpr uint32 kCommandsPerRound = 4096;
        constexpr uint32 kCommandRounds    = 40;

        constexpr const char* kCommandPerfShader = R"SLANG(
            struct FRHIRoot { uint64_t Args; };
            [[vk::push_constant]] FRHIRoot gRHI;

            [shader("compute")]
            [numthreads(1, 1, 1)]
            void CSMain() { *(uint*)gRHI.Args = 1; }

            [shader("vertex")]
            float4 VSMain(uint Id : SV_VertexID) : SV_Position { return float4(float(Id), 0.0, 0.0, 1.0); }

            [shader("fragment")]
            float4 PSMain() : SV_Target { return float4(0.0, 1.0, 0.0, 1.0); }
        )SLANG";

        // Records into lists that are thrown away, so only the CPU cost of recording is timed.
        template<typename TBeginFn, typename TRecordFn, typename TEndFn>
        void TimeCommand(FTestContext& Ctx, const char* Name, TBeginFn&& Begin, TRecordFn&& Record, TEndFn&& End)
        {
            using FClock = std::chrono::steady_clock;

            double BestNs = 1e9;
            for (uint32 Round = 0; Round < kCommandRounds; ++Round)
            {
                const RHI::FCmdListH CL = Ctx.OpenCL();
                Begin(CL);
                const FClock::time_point Start = FClock::now();
                for (uint32 Index = 0; Index < kCommandsPerRound; ++Index)
                {
                    Record(CL, Index);
                }
                const double Ns = std::chrono::duration<double, std::nano>(FClock::now() - Start).count() / kCommandsPerRound;
                End(CL);
                RHI::ResetCommandList(CL);
                BestNs = std::min(BestNs, Ns);
            }
            std::printf("[ CommandPerf ] %-24s %7.2f ns\n", Name, BestNs);
        }
    }

    // Prints the best round per command, so a run with --novalidation can be compared against the last one.
    RHI_TEST(CommandPerf, RecordCost)
    {
        const RHI::FPipelineH Compute = Ctx.TrackPipeline(RHI::CreateComputePipeline(
            ShaderSource(Ctx.CompileShader(kCommandPerfShader, "RHITests.PerfCompute", "CSMain"))));

        const TVector<uint32> Vertex   = Ctx.CompileShader(kCommandPerfShader, "RHITests.PerfVertex", "VSMain");
        const TVector<uint32> Fragment = Ctx.CompileShader(kCommandPerfShader, "RHITests.PerfFragment", "PSMain");

        RHI::FTextureDesc TargetDesc = MakeSampledDesc(64, EFormat::RGBA8_UNORM, RHI::EImageUsageFlags::ColorAttachment);
        const RHI::FTextureH Target = Ctx.CreateTexture(TargetDesc, "RHITests.PerfTarget");

        const RHI::FColorTarget ColorTarget{ .Format = EFormat::RGBA8_UNORM };
        const RHI::FPipelineH Graphics = Ctx.TrackPipeline(RHI::CreateGraphicsPipeline(ShaderSource(Vertex), ShaderSource(Fragment),
            RHI::FRasterDesc{ .ColorTargets = TSpan<const RHI::FColorTarget>(&ColorTarget, 1) }));
        RHI_REQUIRE(RHI::IsValid(Compute) && RHI::IsValid(Graphics) && RHI::IsValid(Target));

        // Each copy gets its own region, since two into one without a barrier is a hazard validation reports.
        constexpr uint64 kRegionBytes   = 16;
        constexpr uint64 kArgumentBytes = kCommandsPerRound * kRegionBytes;
        const RHI::FGPUAllocation Source = Ctx.Malloc(kArgumentBytes, RHI::EMemoryType::GPUOnly, "RHITests.PerfSource");
        const RHI::FGPUAllocation Dest   = Ctx.Malloc(kArgumentBytes, RHI::EMemoryType::GPUOnly, "RHITests.PerfDest");
        RHI_REQUIRE(Source.Gpu != 0 && Dest.Gpu != 0);

        auto Nothing     = [](RHI::FCmdListH) {};
        auto BindCompute = [&](RHI::FCmdListH CL) { RHI::CmdSetPipeline(CL, Compute); };
        auto BeginPass   = [&](RHI::FCmdListH CL)
        {
            const RHI::FRenderAttachment Color{ .Texture = Target, .LoadOp = RHI::ELoadOp::Clear };
            RHI::CmdBeginRenderPass(CL, RHI::FRenderPassDesc
            {
                .ColorAttachments = TSpan<const RHI::FRenderAttachment>(&Color, 1),
                .RenderArea       = FUIntVector2(64, 64),
            });
            RHI::CmdSetDepthStencil(CL, RHI::FDepthStencilDesc{});
            RHI::CmdSetCullMode(CL, RHI::ECullMode::None);
            RHI::CmdSetFrontFace(CL, RHI::EFrontFace::CW);
            RHI::CmdSetPipeline(CL, Graphics);
        };
        auto EndPass = [](RHI::FCmdListH CL) { RHI::CmdEndRenderPass(CL); };

        const RHI::GPUPtr Args = Source.Gpu;
        constexpr uint32 kDrawStride = sizeof(RHI::FDrawIndirectArguments);

        TimeCommand(Ctx, "Dispatch", BindCompute, [&](RHI::FCmdListH CL, uint32) { RHI::CmdDispatch(CL, Args, 1, 1, 1); }, Nothing);
        TimeCommand(Ctx, "DispatchIndirect", BindCompute, [&](RHI::FCmdListH CL, uint32) { RHI::CmdDispatchIndirect(CL, Args, Source.Sub(256, 12)); }, Nothing);
        TimeCommand(Ctx, "Barrier", Nothing, [&](RHI::FCmdListH CL, uint32) { RHI::Barriers::ComputeToCompute(CL); }, Nothing);
        TimeCommand(Ctx, "Memcpy", Nothing, [&](RHI::FCmdListH CL, uint32 Index) { RHI::CmdMemcpy(CL, Dest.Sub(Index * kRegionBytes, kRegionBytes), Source.Sub(Index * kRegionBytes, kRegionBytes)); }, Nothing);
        TimeCommand(Ctx, "Memset", Nothing, [&](RHI::FCmdListH CL, uint32 Index) { RHI::CmdMemset(CL, Dest.Sub(Index * kRegionBytes, kRegionBytes), 0u); }, Nothing);
        TimeCommand(Ctx, "SetPipeline same", BindCompute, [&](RHI::FCmdListH CL, uint32) { RHI::CmdSetPipeline(CL, Compute); }, Nothing);
        TimeCommand(Ctx, "Draw", BeginPass, [&](RHI::FCmdListH CL, uint32) { RHI::CmdDraw(CL, Args, 3); }, EndPass);
        TimeCommand(Ctx, "DrawIndirect", BeginPass, [&](RHI::FCmdListH CL, uint32) { RHI::CmdDrawIndirect(CL, Args, Source.Sub(0, kDrawStride), 1, kDrawStride); }, EndPass);
        TimeCommand(Ctx, "SetCullMode same", BeginPass, [&](RHI::FCmdListH CL, uint32) { RHI::CmdSetCullMode(CL, RHI::ECullMode::None); }, EndPass);
        TimeCommand(Ctx, "SetDepthStencil depth", BeginPass, [&](RHI::FCmdListH CL, uint32 Index)
        {
            RHI::CmdSetDepthStencil(CL, RHI::FDepthStencilDesc
            {
                .DepthMode = (Index & 1u) != 0u ? RHI::EDepthFlags::Read : RHI::EDepthFlags::None,
                .DepthTest = RHI::EOp::Greater,
            });
        }, EndPass);
    }
}
