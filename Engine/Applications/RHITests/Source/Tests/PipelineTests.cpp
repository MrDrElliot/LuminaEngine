#include "RHITestHarness.h"
#include "Renderer/RHIBarriers.h"
#include "Renderer/RHIDiagnostics.h"

#include "Log/Log.h"
#include "Renderer/RHINative.h"
#include "Renderer/RHITexture.h"
#include "Renderer/RHIUpload.h"

namespace Lumina::RHITests
{
    namespace
    {
        // Every source here is self-contained, since the harness never mounts a VFS for Slang to include through.
        constexpr const char* kRHIPrelude = R"SLANG(
            struct FRHIRoot { uint64_t Args; };
            [[vk::push_constant]] FRHIRoot gRHI;
            Ptr<T> GetArgs<T>() { return (T*)gRHI.Args; }
        )SLANG";

        FString WithPrelude(const char* Body)
        {
            return FString(kRHIPrelude) + Body;
        }

        RHI::FTextureDesc ColorTargetDesc(uint32 Size)
        {
            RHI::FTextureDesc Desc;
            Desc.Type      = RHI::ETextureType::Tex2D;
            Desc.Dimension = FUIntVector3(Size, Size, 1);
            Desc.Format    = EFormat::RGBA8_UNORM;
            Desc.Usage     = RHI::EImageUsageFlags::ColorAttachment | RHI::EImageUsageFlags::Sampled
                           | RHI::EImageUsageFlags::TransferSrc | RHI::EImageUsageFlags::TransferDst;
            return Desc;
        }

        constexpr uint32 kTargetSize = 32;

        // Draws a triangle over the whole target, in the color its args point at.
        RHI::FPipelineH CreateFullscreenPipeline(FTestContext& Ctx, RHI::FRasterDesc Raster = {})
        {
            const TVector<uint32> Vertex = Ctx.CompileShader(*WithPrelude(R"SLANG(
                [shader("vertex")]
                float4 main(uint VertexID : SV_VertexID) : SV_Position
                {
                    float2 UV = float2((VertexID << 1) & 2, VertexID & 2);
                    return float4(UV * 2.0 - 1.0, 0.5, 1.0);
                }
            )SLANG"), "RHITests.FullscreenVS");
            const TVector<uint32> Fragment = Ctx.CompileShader(*WithPrelude(R"SLANG(
                [shader("fragment")]
                float4 main() : SV_Target { return *GetArgs<float4>(); }
            )SLANG"), "RHITests.FullscreenPS");
            if (Vertex.IsEmpty() || Fragment.IsEmpty())
            {
                return {};
            }

            const RHI::FColorTarget ColorTarget{ .Format = EFormat::RGBA8_UNORM };
            Raster.ColorTargets = TSpan<const RHI::FColorTarget>(&ColorTarget, 1);
            return Ctx.TrackPipeline(RHI::CreateGraphicsPipeline(ShaderSource(Vertex), ShaderSource(Fragment), Raster));
        }

        RHI::GPUPtr ColorArgs(float R, float G, float B) { return RHI::CopyTransient(FVector4(R, G, B, 1.0f)); }

        // Clears a target to black, records the draws into it and returns its RGBA bytes, or nothing on a failure.
        template<typename TRecordFn>
        TVector<uint8> RenderPixels(FTestContext& Ctx, const char* Name, TRecordFn&& Record, RHI::FTextureH DepthStencil = {},
                                    void (*BeforePass)(RHI::FCmdListH) = nullptr)
        {
            const RHI::FTextureH Target = Ctx.CreateTexture(ColorTargetDesc(kTargetSize), Name);
            const uint64 Bytes = (uint64)kTargetSize * kTargetSize * 4;
            const RHI::FGPUAllocation Readback = Ctx.Malloc(Bytes, RHI::EMemoryType::CPURead, "RHITests.PixelReadback");
            if (!RHI::IsValid(Target) || Readback.Cpu == nullptr)
            {
                Ctx.Failf("%s: could not create the target and its readback", Name);
                return {};
            }

            const RHI::FCmdListH CL = Ctx.OpenCL();
            if (BeforePass != nullptr)
            {
                BeforePass(CL);
            }

            RHI::FRenderPassDesc Pass;
            Pass.Color[0] = { .Texture = Target, .LoadOp = RHI::ELoadOp::Clear, .Clear = { 0.0f, 0.0f, 0.0f, 1.0f } };
            Pass.Depth    = { .Texture = DepthStencil, .LoadOp = RHI::ELoadOp::Clear };
            Pass.Stencil  = Pass.Depth;
            RHI::CmdBeginRenderPass(CL, Pass);

            Record(CL);

            RHI::CmdEndRenderPass(CL);

            RHI::Barriers::RasterToRead(CL);
            RHI::FTextureSlice Slice;
            Slice.Extent = FUIntVector3(kTargetSize, kTargetSize, 1);
            RHI::CmdCopyTextureToMemory(CL, Target, Slice, Readback, kTargetSize);
            RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EStageFlags::Host);

            Ctx.SubmitAndWait(CL);

            TVector<uint8> Pixels;
            Pixels.Append(Readback.CpuAs<const uint8>(), (int32)Bytes);
            return Pixels;
        }

        // Black, red, green and blue as 0 to 3, or 4 for anything else.
        uint32 ColorAt(const TVector<uint8>& Pixels, uint32 X, uint32 Y)
        {
            const uint32 At = (Y * kTargetSize + X) * 4;
            if (Pixels.Num() < (int32)At + 4)
            {
                return 4;
            }
            const uint32 Lit = (Pixels[At] == 255) + (Pixels[At + 1] == 255) * 2 + (Pixels[At + 2] == 255) * 4;
            const uint32 Any = (Pixels[At] != 0) + (Pixels[At + 1] != 0) * 2 + (Pixels[At + 2] != 0) * 4;
            return Lit != Any ? 4 : Lit == 0 ? 0 : Lit == 1 ? 1 : Lit == 2 ? 2 : Lit == 4 ? 3 : 4;
        }
        constexpr uint32 kBlack = 0;
        constexpr uint32 kGreenOnly = 2;

        // One pixel in view, with every test failing.
        void SetHostileState(RHI::FCmdListH CL, RHI::ECullMode CullMode)
        {
            const RHI::FStencil NeverPass{ .Test = RHI::EOp::Never };
            RHI::CmdSetViewport(CL, RHI::FRect{ 0, 1, 0, 1 });
            RHI::CmdSetScissor(CL, RHI::FRect{ 0, 1, 0, 1 });
            RHI::CmdSetCullMode(CL, CullMode);
            RHI::CmdSetDepthStencil(CL, { .DepthMode = RHI::EDepthFlags::ReadWrite, .DepthTest = RHI::EOp::Never,
                                          .StencilFront = NeverPass, .StencilBack = NeverPass });
        }

        template<typename TRecordFn>
        void RenderAndCheckPixel(FTestContext& Ctx, const char* Name, TRecordFn&& Record)
        {
            RHI_CHECK_EQ(ColorAt(RenderPixels(Ctx, Name, static_cast<TRecordFn&&>(Record)), 0, 0), kGreenOnly);
        }
    }

    RHI_TEST(Pipelines, CompileComputeShader)
    {
        const TVector<uint32> Spirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            [shader("compute")]
            [numthreads(1, 1, 1)]
            void main() { }
        )SLANG"), "RHITests.CompileOnly");

        RHI_REQUIRE(!Spirv.IsEmpty());
        RHI_CHECK_EQ(Spirv[0], 0x07230203u);   // SPIR-V magic
    }

    RHI_TEST(Pipelines, ComputeDispatchWritesBuffer)
    {
        constexpr uint32 Count = 256;

        const TVector<uint32> Spirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            struct FArgs { uint* Output; uint Count; };
            FArgs* Pass() { return GetArgs<FArgs>(); }

            [shader("compute")]
            [numthreads(64, 1, 1)]
            void main(uint3 DTid : SV_DispatchThreadID)
            {
                if (DTid.x >= Pass().Count) { return; }
                Pass().Output[DTid.x] = DTid.x * 3 + 1;
            }
        )SLANG"), "RHITests.ComputeWrite");
        RHI_REQUIRE(!Spirv.IsEmpty());

        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateComputePipeline(ShaderSource(Spirv)));
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        const uint64 Bytes = Count * sizeof(uint32);
        const RHI::FGPUAllocation Output   = Ctx.Malloc(Bytes, RHI::EMemoryType::GPUOnly, "RHITests.ComputeOutput");
        const RHI::FGPUAllocation Readback = Ctx.Malloc(Bytes, RHI::EMemoryType::CPURead, "RHITests.ComputeReadback");
        RHI_REQUIRE(Output.Gpu != 0 && Readback.Gpu != 0);

        struct FArgs { RHI::GPUPtr Output; uint32 Count; uint32 _Pad; };
        const RHI::GPUPtr Args = RHI::CopyTransient(FArgs{ Output.Gpu, Count, 0 });

        const RHI::FCmdListH CL = Ctx.OpenCL();
        RHI::CmdSetPipeline(CL, Pipeline);
        RHI::CmdDispatch(CL, Args, Count / 64, 1, 1);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Compute, RHI::EStageFlags::Transfer);
        RHI::CmdMemcpy(CL, { Readback.Gpu, Bytes }, { Output.Gpu, Bytes });
        RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EStageFlags::Host);
        Ctx.SubmitAndWait(CL);

        const auto* Words = Readback.CpuAs<const uint32>();
        RHI_REQUIRE(Words != nullptr);
        RHI_CHECK_EQ(Words[0], 1u);
        RHI_CHECK_EQ(Words[1], 4u);
        RHI_CHECK_EQ(Words[Count - 1], (Count - 1) * 3 + 1);
    }

    // The argument buffer is produced by one dispatch and consumed by the next with no host round trip.
    RHI_TEST(Pipelines, ComputeDispatchIndirect)
    {
        const TVector<uint32> Spirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            struct FArgs { uint* Output; };
            FArgs* Pass() { return GetArgs<FArgs>(); }

            [shader("compute")]
            [numthreads(1, 1, 1)]
            void main(uint3 Gid : SV_GroupID)
            {
                Pass().Output[Gid.x] = Gid.x + 100;
            }
        )SLANG"), "RHITests.ComputeIndirect");
        RHI_REQUIRE(!Spirv.IsEmpty());

        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateComputePipeline(ShaderSource(Spirv)));
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        constexpr uint32 Groups = 8;
        const RHI::FGPUAllocation IndirectArgs = Ctx.Malloc(sizeof(RHI::FDispatchIndirectArguments),
                                                    RHI::EMemoryType::GPUOnly, "RHITests.IndirectArgs");
        const RHI::FGPUAllocation Output   = Ctx.Malloc(Groups * sizeof(uint32), RHI::EMemoryType::GPUOnly, "RHITests.IndirectOut");
        const RHI::FGPUAllocation Readback = Ctx.Malloc(Groups * sizeof(uint32), RHI::EMemoryType::CPURead, "RHITests.IndirectReadback");
        RHI_REQUIRE(IndirectArgs.Gpu != 0 && Output.Gpu != 0 && Readback.Gpu != 0);

        const RHI::FDispatchIndirectArguments Dispatch{ Groups, 1, 1 };

        struct FArgs { RHI::GPUPtr Output; };
        const RHI::GPUPtr Args = RHI::CopyTransient(FArgs{ Output.Gpu });

        const RHI::FCmdListH CL = Ctx.OpenCL();
        RHI::CmdWriteMemory(CL, { IndirectArgs.Gpu, sizeof(Dispatch) }, &Dispatch);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EStageFlags::IndirectArguments);

        RHI::CmdSetPipeline(CL, Pipeline);
        RHI::CmdDispatchIndirect(CL, Args, IndirectArgs);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Compute, RHI::EStageFlags::Transfer);

        RHI::CmdMemcpy(CL, { Readback.Gpu, Groups * sizeof(uint32) }, { Output.Gpu, Groups * sizeof(uint32) });
        RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EStageFlags::Host);
        Ctx.SubmitAndWait(CL);

        const auto* Words = Readback.CpuAs<const uint32>();
        RHI_REQUIRE(Words != nullptr);
        RHI_CHECK_EQ(Words[0], 100u);
        RHI_CHECK_EQ(Words[Groups - 1], 100u + Groups - 1);
    }

    // Writes through the bindless storage heap, the half GPU-AV's descriptor checks actually look at.
    RHI_TEST(Pipelines, ComputeWritesBindlessStorageTexture)
    {
        constexpr uint32 Size = 8;

        const TVector<uint32> Spirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            [[vk::binding(2, 0)]] RWTexture2D<float4> gRWTextures2D[];

            struct FArgs { uint OutUAV; uint Size; };
            FArgs* Pass() { return GetArgs<FArgs>(); }

            [shader("compute")]
            [numthreads(8, 8, 1)]
            void main(uint3 DTid : SV_DispatchThreadID)
            {
                if (DTid.x >= Pass().Size || DTid.y >= Pass().Size) { return; }
                gRWTextures2D[Pass().OutUAV][DTid.xy] = float4(0.0, 1.0, 0.0, 1.0);
            }
        )SLANG"), "RHITests.ComputeStorageImage");
        RHI_REQUIRE(!Spirv.IsEmpty());

        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateComputePipeline(ShaderSource(Spirv)));
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        RHI::FManagedTexture Managed = RHI::Textures::Create(RHI::FManagedTextureDesc
        {
            .Width    = Size,
            .Height   = Size,
            .Format   = EFormat::RGBA8_UNORM,
            .bStorage = true,
            .DebugName = "RHITests.StorageTarget",
        });
        RHI_REQUIRE(Managed.IsValid());

        const uint32 UAV = RHI::Textures::StorageSlot(Managed, 0);
        RHI_REQUIRE(UAV != RHI::kInvalidHeapSlot);

        const uint64 Bytes = (uint64)Size * Size * 4;
        const RHI::FGPUAllocation Readback = Ctx.Malloc(Bytes, RHI::EMemoryType::CPURead, "RHITests.StorageReadback");
        RHI_REQUIRE(Readback.Gpu != 0);

        struct FArgs { uint32 OutUAV; uint32 Size; };
        const RHI::GPUPtr Args = RHI::CopyTransient(FArgs{ UAV, Size });

        const RHI::FCmdListH CL = Ctx.OpenCL();
        RHI::CmdSetPipeline(CL, Pipeline);
        RHI::CmdDispatch(CL, Args, 1, 1, 1);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Compute, RHI::EStageFlags::Transfer);

        RHI::FTextureSlice Slice;
        Slice.Extent = FUIntVector3(Size, Size, 1);
        RHI::CmdCopyTextureToMemory(CL, Managed.Texture, Slice, Readback, Size);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EStageFlags::Host);
        Ctx.SubmitAndWait(CL);

        const auto* Pixels = Readback.CpuAs<const uint8>();
        RHI_REQUIRE(Pixels != nullptr);
        RHI_CHECK_EQ(Pixels[0], 0u);
        RHI_CHECK_EQ(Pixels[1], 255u);
        RHI_CHECK_EQ(Pixels[3], 255u);

        RHI::Textures::Release(Managed);
    }

    // Two pipelines from ONE SPIR-V module, so a silently ignored spec constant leaves them identical.
    RHI_TEST(Pipelines, SpecializationConstantChangesResult)
    {
        const TVector<uint32> Spirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            [vk::constant_id(0)] const uint SPEC_ADDEND = 7;

            struct FArgs { uint* Output; };
            FArgs* Pass() { return GetArgs<FArgs>(); }

            [shader("compute")]
            [numthreads(1, 1, 1)]
            void main() { Pass().Output[0] = SPEC_ADDEND; }
        )SLANG"), "RHITests.SpecConstant");
        RHI_REQUIRE(!Spirv.IsEmpty());

        const RHI::FGPUAllocation Output   = Ctx.Malloc(sizeof(uint32), RHI::EMemoryType::GPUOnly, "RHITests.SpecOutput");
        const RHI::FGPUAllocation Readback = Ctx.Malloc(sizeof(uint32), RHI::EMemoryType::CPURead, "RHITests.SpecReadback");
        RHI_REQUIRE(Output.Gpu != 0 && Readback.Gpu != 0);

        struct FArgs { RHI::GPUPtr Output; };
        const RHI::GPUPtr Args = RHI::CopyTransient(FArgs{ Output.Gpu });

        auto RunWith = [&](uint32 Value) -> uint32
        {
            RHI::FSpecializationConstant Constant{};
            Constant.ConstantID = 0;
            Constant.AsInt      = Value;
            Constant.Type       = RHI::ESpecializationConstantType::UInt32;

            const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateComputePipeline(
                ShaderSource(Spirv), TSpan<const RHI::FSpecializationConstant>(&Constant, 1)));
            if (!RHI::IsValid(Pipeline))
            {
                Ctx.Failf("specialized pipeline creation failed for value %u", Value);
                return ~0u;
            }

            const RHI::FCmdListH CL = Ctx.OpenCL();
            RHI::CmdSetPipeline(CL, Pipeline);
            RHI::CmdDispatch(CL, Args, 1, 1, 1);
            RHI::CmdBarrier(CL, RHI::EStageFlags::Compute, RHI::EStageFlags::Transfer);
            RHI::CmdMemcpy(CL, { Readback.Gpu, sizeof(uint32) }, { Output.Gpu, sizeof(uint32) });
            RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EStageFlags::Host);
            Ctx.SubmitAndWait(CL);

            const auto* Word = Readback.CpuAs<const uint32>();
            return Word != nullptr ? *Word : ~0u;
        };

        RHI_CHECK_EQ(RunWith(11u), 11u);
        RHI_CHECK_EQ(RunWith(42u), 42u);
    }

    RHI_TEST(Pipelines, GraphicsFullscreenTriangle)
    {
        const RHI::FPipelineH Pipeline = CreateFullscreenPipeline(Ctx);
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        RenderAndCheckPixel(Ctx, "RHITests.GraphicsTarget", [&](RHI::FCmdListH CL)
        {
            RHI::CmdSetPipeline(CL, Pipeline);
            RHI::CmdDraw(CL, ColorArgs(0.0f, 1.0f, 0.0f), 3);
        });
    }

    // Covers the explicit-args form, where the push-constant pointer is not the indirect buffer.
    RHI_TEST(Pipelines, GraphicsDrawIndexedIndirect)
    {
        const RHI::FPipelineH Pipeline = CreateFullscreenPipeline(Ctx);
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        const uint32 Indices[3] = { 0u, 1u, 2u };
        const RHI::FGPUAllocation IndexBuffer = Ctx.Malloc(sizeof(Indices), RHI::EMemoryType::GPUOnly,
                                                          "RHITests.IndexedIndirectIndices");
        const RHI::FDrawIndexedIndirectArguments DrawArgs{ 3u, 1u, 0u, 0, 0u };
        const RHI::FGPUAllocation IndirectBuffer = Ctx.Malloc(sizeof(DrawArgs), RHI::EMemoryType::GPUOnly,
                                                             "RHITests.IndexedIndirectArgs");
        RHI_REQUIRE(IndexBuffer.Gpu != 0 && IndirectBuffer.Gpu != 0);

        RHI_REQUIRE(RHI::UploadBuffer(IndexBuffer, Indices, sizeof(Indices)));
        RHI_REQUIRE(RHI::UploadBuffer(IndirectBuffer, &DrawArgs, sizeof(DrawArgs)));
        RHI::FlushUploadsAndWait();

        RenderAndCheckPixel(Ctx, "RHITests.IndexedIndirectTarget", [&](RHI::FCmdListH CL)
        {
            RHI::CmdSetPipeline(CL, Pipeline);
            RHI::CmdDrawIndexedIndirect(CL, ColorArgs(0.0f, 1.0f, 0.0f), IndexBuffer, IndirectBuffer, 1,
                                        sizeof(RHI::FDrawIndexedIndirectArguments));
        });
    }

    RHI_TEST(Pipelines, GraphicsDrawIndirectCount)
    {
        const RHI::FPipelineH Pipeline = CreateFullscreenPipeline(Ctx);
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        // The count sits in the same buffer as the draws and holds back the second one.
        struct FCommands
        {
            RHI::FDrawIndirectArguments Draws[2];
            uint32                      Counts[2];
        };
        const FCommands Commands{ .Draws = { { 3u, 1u, 0u, 0u }, { 3u, 1u, 0u, 0u } }, .Counts = { 0u, 1u } };
        const RHI::FGPUAllocation Buffer = Ctx.Malloc(sizeof(FCommands), RHI::EMemoryType::GPUOnly, "RHITests.IndirectCount");
        RHI_REQUIRE(Buffer.Gpu != 0 && RHI::UploadBuffer(Buffer, &Commands, sizeof(Commands)));
        RHI::FlushUploadsAndWait();

        const auto DrawWithCount = [&](uint32 CountIndex)
        {
            return RenderPixels(Ctx, "RHITests.IndirectCountTarget", [&](RHI::FCmdListH CL)
            {
                RHI::CmdSetPipeline(CL, Pipeline);
                RHI::CmdDrawIndirectCount(CL, ColorArgs(0.0f, 1.0f, 0.0f), Buffer.Sub(0, sizeof(Commands.Draws)),
                                          Buffer.Sub(offsetof(FCommands, Counts) + CountIndex * sizeof(uint32), sizeof(uint32)), 2, sizeof(RHI::FDrawIndirectArguments));
            });
        };
        RHI_CHECK_EQ(ColorAt(DrawWithCount(0), 0, 0), kBlack);
        RHI_CHECK_EQ(ColorAt(DrawWithCount(1), 0, 0), kGreenOnly);
    }

    // The usual mask, one draw that always passes and writes the stencil, then one that only lands where it did.
    RHI_TEST(Pipelines, StencilMasksTheNextDraw)
    {
        RHI::FTextureDesc DepthDesc = MakeSampledDesc(kTargetSize, EFormat::D32S8, RHI::EImageUsageFlags::DepthAttachment);
        const RHI::FTextureH DepthStencil = Ctx.CreateTexture(DepthDesc, "RHITests.StencilTarget");
        const RHI::FPipelineH Pipeline = CreateFullscreenPipeline(Ctx, RHI::FRasterDesc{ .DepthFormat = EFormat::D32S8, .StencilFormat = EFormat::D32S8 });
        RHI_REQUIRE(RHI::IsValid(DepthStencil) && RHI::IsValid(Pipeline));

        const auto StencilState = [](RHI::EOp Test, RHI::EStencilOp PassOp)
        {
            const RHI::FStencil Face{ .Test = Test, .PassOp = PassOp, .Reference = 1 };
            return RHI::FDepthStencilDesc{ .StencilFront = Face, .StencilBack = Face };
        };

        constexpr uint32 Half = kTargetSize / 2;
        const TVector<uint8> Pixels = RenderPixels(Ctx, "RHITests.StencilColor", [&](RHI::FCmdListH CL)
        {
            RHI::CmdSetPipeline(CL, Pipeline);

            RHI::CmdSetDepthStencil(CL, StencilState(RHI::EOp::Always, RHI::EStencilOp::Replace));
            RHI::CmdSetScissor(CL, RHI::FRect{ 0, (int)Half, 0, (int)kTargetSize });
            RHI::CmdDraw(CL, ColorArgs(0.0f, 0.0f, 1.0f), 3);

            RHI::CmdSetDepthStencil(CL, StencilState(RHI::EOp::Equal, RHI::EStencilOp::Keep));
            RHI::CmdSetScissor(CL, RHI::FRect{ 0, (int)kTargetSize, 0, (int)kTargetSize });
            RHI::CmdDraw(CL, ColorArgs(0.0f, 1.0f, 0.0f), 3);

            // Off again, so the last draw lands in its own corner whatever the stencil holds.
            RHI::CmdSetDepthStencil(CL, RHI::FDepthStencilDesc{});
            RHI::CmdSetScissor(CL, RHI::FRect{ (int)kTargetSize - 1, (int)kTargetSize, 0, 1 });
            RHI::CmdDraw(CL, ColorArgs(0.0f, 1.0f, 0.0f), 3);
        }, DepthStencil);

        RHI_CHECK_EQ(ColorAt(Pixels, 0, 0), kGreenOnly);
        RHI_CHECK_EQ(ColorAt(Pixels, Half - 1, kTargetSize - 1), kGreenOnly);
        RHI_CHECK_EQ(ColorAt(Pixels, Half, kTargetSize - 1), kBlack);
        RHI_CHECK_EQ(ColorAt(Pixels, kTargetSize - 1, 0), kGreenOnly);
    }

    // Whatever an earlier pass left behind, a new one sees its whole area with nothing tested or culled.
    RHI_TEST(Pipelines, PassStartsInDefaultState)
    {
        RHI::FTextureDesc DepthDesc = MakeSampledDesc(kTargetSize, EFormat::D32S8, RHI::EImageUsageFlags::DepthAttachment);
        const RHI::FTextureH DepthStencil = Ctx.CreateTexture(DepthDesc, "RHITests.DefaultStateDepth");
        const RHI::FPipelineH Pipeline = CreateFullscreenPipeline(Ctx, RHI::FRasterDesc{ .DepthFormat = EFormat::D32S8, .StencilFormat = EFormat::D32S8 });
        RHI_REQUIRE(RHI::IsValid(DepthStencil) && RHI::IsValid(Pipeline));

        const auto Draw = [&](RHI::FCmdListH CL)
        {
            RHI::CmdSetPipeline(CL, Pipeline);
            RHI::CmdDraw(CL, ColorArgs(0.0f, 1.0f, 0.0f), 3);
        };

        // Both directions, since only one of them would drop this triangle.
        const auto CheckAfter = [&](void (*BeforePass)(RHI::FCmdListH))
        {
            constexpr uint32 Last = kTargetSize - 1;
            const TVector<uint8> Pixels = RenderPixels(Ctx, "RHITests.DefaultStateColor", Draw, DepthStencil, BeforePass);
            RHI_CHECK_EQ(ColorAt(Pixels, 0, 0), kGreenOnly);
            RHI_CHECK_EQ(ColorAt(Pixels, Last, 0), kGreenOnly);
            RHI_CHECK_EQ(ColorAt(Pixels, 0, Last), kGreenOnly);
            RHI_CHECK_EQ(ColorAt(Pixels, Last, Last), kGreenOnly);
        };
        CheckAfter([](RHI::FCmdListH CL) { SetHostileState(CL, RHI::ECullMode::Front); });
        CheckAfter([](RHI::FCmdListH CL) { SetHostileState(CL, RHI::ECullMode::Back); });
    }

    // Set before a pipeline, changed after one, and still there once an SDK has recorded its own bindings.
    RHI_TEST(Pipelines, SharedRootsLastForTheList)
    {
        const TVector<uint32> Spirv = Ctx.CompileShader(R"SLANG(
            struct FRoot { uint64_t Args; uint64_t Shared[4]; };
            [[vk::push_constant]] FRoot gRoot;

            [shader("compute")]
            [numthreads(1, 1, 1)]
            void main()
            {
                uint Sum = 0;
                for (uint i = 0; i < 4; ++i) { Sum = Sum * 10 + *(uint*)gRoot.Shared[i]; }
                *(uint*)gRoot.Args = Sum;
            }
        )SLANG", "RHITests.SharedRoots");
        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateComputePipeline(ShaderSource(Spirv)));
        const RHI::FGPUAllocation Output = Ctx.Malloc(3 * RHI::kRootDataAlign, RHI::EMemoryType::CPURead, "RHITests.SharedRootsOutput");
        RHI_REQUIRE(RHI::IsValid(Pipeline) && Output.Cpu != nullptr);

        const auto SetRoots = [](RHI::FCmdListH CL, uint32 First)
        {
            RHI::GPUPtr Roots[RHI::kNumSharedRoots];
            for (uint32 i = 0; i < RHI::kNumSharedRoots; ++i)
            {
                Roots[i] = RHI::CopyTransient(First + i);
            }
            RHI::CmdSetSharedRoots(CL, Roots);
        };

        const RHI::FCmdListH CL = Ctx.OpenCL();
        SetRoots(CL, 1u);
        RHI::CmdSetPipeline(CL, Pipeline);
        RHI::CmdDispatch(CL, Output.Gpu, 1, 1, 1);
        SetRoots(CL, 5u);
        RHI::CmdDispatch(CL, Output.Gpu + RHI::kRootDataAlign, 1, 1, 1);
        RHI_CHECK(RHI::Native::GetNativeCommandBuffer(CL) != nullptr);
        RHI::CmdSetPipeline(CL, Pipeline);
        RHI::CmdDispatch(CL, Output.Gpu + 2 * RHI::kRootDataAlign, 1, 1, 1);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Compute, RHI::EStageFlags::Host);
        Ctx.SubmitAndWait(CL);

        const uint32* Sums = Output.CpuAs<const uint32>();
        constexpr uint32 kSumStride = RHI::kRootDataAlign / sizeof(uint32);
        RHI_CHECK_EQ(Sums[0], 1234u);
        RHI_CHECK_EQ(Sums[kSumStride], 5678u);
        RHI_CHECK_EQ(Sums[2 * kSumStride], 5678u);
    }

    // A pipeline that never built is a null handle, and a dispatch without one has to be skipped.
    RHI_TEST(Pipelines, NoPipelineSkipsTheDispatch)
    {
        const TVector<uint32> Spirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            [shader("compute")]
            [numthreads(1, 1, 1)]
            void main() { InterlockedAdd(*GetArgs<uint>(), 1); }
        )SLANG"), "RHITests.CountDispatch");
        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateComputePipeline(ShaderSource(Spirv)));
        const RHI::FGPUAllocation Output = Ctx.Malloc(sizeof(uint32), RHI::EMemoryType::CPURead, "RHITests.CountDispatchOutput");
        RHI_REQUIRE(RHI::IsValid(Pipeline) && Output.Cpu != nullptr);
        *Output.CpuAs<uint32>() = 0;

        const RHI::FCmdListH CL = Ctx.OpenCL();
        RHI::CmdDispatch(CL, Output.Gpu, 1, 1, 1);
        RHI::CmdSetPipeline(CL, Pipeline);
        RHI::CmdDispatch(CL, Output.Gpu, 1, 1, 1);
        RHI::CmdSetPipeline(CL, RHI::FPipelineH{});
        RHI::CmdDispatch(CL, Output.Gpu, 1, 1, 1);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Compute, RHI::EStageFlags::Host);
        Ctx.SubmitAndWait(CL);

        RHI_CHECK_EQ(*Output.CpuAs<const uint32>(), 1u);
    }

    RHI_MESH_TEST(Pipelines, MeshShaderDraw)
    {
        const TVector<uint32> MSSpirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            struct FVertexOut { float4 Position : SV_Position; };

            [shader("mesh")]
            [outputtopology("triangle")]
            [numthreads(1, 1, 1)]
            void main(out vertices FVertexOut Verts[3], out indices uint3 Tris[1])
            {
                SetMeshOutputCounts(3, 1);
                Verts[0].Position = float4(-1.0, -1.0, 0.5, 1.0);
                Verts[1].Position = float4( 3.0, -1.0, 0.5, 1.0);
                Verts[2].Position = float4(-1.0,  3.0, 0.5, 1.0);
                Tris[0] = uint3(0, 1, 2);
            }
        )SLANG"), "RHITests.MeshMS");

        const TVector<uint32> PSSpirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            [shader("fragment")]
            float4 main() : SV_Target { return float4(0.0, 1.0, 0.0, 1.0); }
        )SLANG"), "RHITests.MeshPS");

        RHI_REQUIRE(!MSSpirv.IsEmpty() && !PSSpirv.IsEmpty());

        const RHI::FColorTarget ColorTarget{ .Format = EFormat::RGBA8_UNORM };
        RHI::FRasterDesc Raster;
        Raster.Topology     = RHI::ETopology::TriangleList;
        Raster.ColorTargets = TSpan<const RHI::FColorTarget>(&ColorTarget, 1);

        // Task-less, exactly as the engine builds meshlet pipelines once culling has run as compute.
        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateMeshShaderPipeline(
            RHI::FShaderSource{}, ShaderSource(MSSpirv), ShaderSource(PSSpirv), Raster));
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        RenderAndCheckPixel(Ctx, "RHITests.MeshTarget", [&](RHI::FCmdListH CL)
        {
            RHI::CmdSetPipeline(CL, Pipeline);
            RHI::CmdDrawMeshTasks(CL, 0, 1, 1, 1);
        });
    }

    RHI_MESH_TEST(Pipelines, MeshShaderDrawIndirect)
    {
        const TVector<uint32> MSSpirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            struct FVertexOut { float4 Position : SV_Position; };

            [shader("mesh")]
            [outputtopology("triangle")]
            [numthreads(1, 1, 1)]
            void main(out vertices FVertexOut Verts[3], out indices uint3 Tris[1])
            {
                SetMeshOutputCounts(3, 1);
                Verts[0].Position = float4(-1.0, -1.0, 0.5, 1.0);
                Verts[1].Position = float4( 3.0, -1.0, 0.5, 1.0);
                Verts[2].Position = float4(-1.0,  3.0, 0.5, 1.0);
                Tris[0] = uint3(0, 1, 2);
            }
        )SLANG"), "RHITests.MeshIndirectMS");

        const TVector<uint32> PSSpirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            [shader("fragment")]
            float4 main() : SV_Target { return float4(0.0, 1.0, 0.0, 1.0); }
        )SLANG"), "RHITests.MeshIndirectPS");

        RHI_REQUIRE(!MSSpirv.IsEmpty() && !PSSpirv.IsEmpty());

        const RHI::FColorTarget ColorTarget{ .Format = EFormat::RGBA8_UNORM };
        RHI::FRasterDesc Raster;
        Raster.Topology     = RHI::ETopology::TriangleList;
        Raster.ColorTargets = TSpan<const RHI::FColorTarget>(&ColorTarget, 1);

        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateMeshShaderPipeline(
            RHI::FShaderSource{}, ShaderSource(MSSpirv), ShaderSource(PSSpirv), Raster));
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        const RHI::FGPUAllocation IndirectArgs = Ctx.Malloc(sizeof(RHI::FDrawMeshTasksIndirectArguments),
                                                    RHI::EMemoryType::GPUOnly, "RHITests.MeshIndirectArgs");
        RHI_REQUIRE(IndirectArgs.Gpu != 0);

        const RHI::FDrawMeshTasksIndirectArguments DrawArgs{ 1, 1, 1 };

        // A transfer write is illegal inside a render pass, so this has to complete before one opens.
        const RHI::FCmdListH Stage = Ctx.OpenCL();
        RHI::CmdWriteMemory(Stage, { IndirectArgs.Gpu, sizeof(DrawArgs) }, &DrawArgs);
        RHI::CmdBarrier(Stage, RHI::EStageFlags::Transfer, RHI::EStageFlags::IndirectArguments);
        Ctx.SubmitAndWait(Stage);

        RenderAndCheckPixel(Ctx, "RHITests.MeshIndirectTarget", [&](RHI::FCmdListH CL)
        {
            RHI::CmdSetPipeline(CL, Pipeline);
            RHI::CmdDrawMeshTasksIndirect(CL, 0, IndirectArgs, 1, sizeof(RHI::FDrawMeshTasksIndirectArguments));
        });
    }

    RHI_TEST(Pipelines, PipelineStatistics)
    {
        const TVector<uint32> Spirv = Ctx.CompileShader(*WithPrelude(R"SLANG(
            struct FArgs { uint* Output; };
            FArgs* Pass() { return GetArgs<FArgs>(); }

            [shader("compute")]
            [numthreads(64, 1, 1)]
            void main(uint3 DTid : SV_DispatchThreadID)
            {
                float Accum = 0.0;
                for (uint i = 0; i < 16; ++i) { Accum += sin((float)(DTid.x + i)); }
                Pass().Output[DTid.x] = (uint)(Accum * 1000.0);
            }
        )SLANG"), "RHITests.Stats");
        RHI_REQUIRE(!Spirv.IsEmpty());

        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateComputePipeline(ShaderSource(Spirv)));
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        // Statistics capture is opt-in at device creation, so absent it this must report cleanly.
        TVector<RHI::FPipelineStat> Stats;
        if (!RHI::GetPipelineStatistics(Pipeline, Stats))
        {
            LOG_INFO("             (pipeline statistics unavailable on this device/config)");
            return;
        }

        RHI_CHECK(!Stats.IsEmpty());
        for (const RHI::FPipelineStat& Stat : Stats)
        {
            RHI_CHECK(!Stat.Name.IsEmpty());
        }
    }
}
