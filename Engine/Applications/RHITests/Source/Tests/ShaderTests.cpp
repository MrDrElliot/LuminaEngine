#include "RHITestHarness.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"

namespace Lumina::RHITests
{
    namespace
    {
        constexpr const char* kTwoStageSource = R"SLANG(
            struct FVaryings
            {
                float4 Position : SV_Position;
                float3 Color    : COLOR;
            };

            [shader("vertex")]
            FVaryings EntryPointVS(uint VertexID : SV_VertexID)
            {
                FVaryings Out;
                Out.Position = float4(float(VertexID) * 0.25 - 0.5, -0.5, 0.5, 1.0);
                Out.Color    = float3(1.0, 0.5, 0.25);
                return Out;
            }

            [shader("fragment")]
            float4 EntryPointPS(FVaryings In) : SV_Target
            {
                return float4(In.Color, 1.0);
            }
        )SLANG";

        constexpr uint32 kSpirvMagic = 0x07230203u;
    }

    // Concatenating both stages used to produce a blob that was valid SPIR-V for neither.
    RHI_TEST(Shaders, MultipleEntryPointsAreRejectedWithoutASelection)
    {
        const TVector<uint32> Spirv = Ctx.TryCompileShader(kTwoStageSource, "Shaders.Unselected");

        RHI_CHECK(Spirv.IsEmpty());
    }

    RHI_TEST(Shaders, EntryPointSelectsOneStage)
    {
        const TVector<uint32> Vertex = Ctx.CompileShader(kTwoStageSource, "Shaders.Vertex", "EntryPointVS");
        const TVector<uint32> Pixel  = Ctx.CompileShader(kTwoStageSource, "Shaders.Pixel", "EntryPointPS");

        RHI_REQUIRE(!Vertex.IsEmpty() && !Pixel.IsEmpty());

        RHI_CHECK_EQ(Vertex[0], kSpirvMagic);
        RHI_CHECK_EQ(Pixel[0], kSpirvMagic);

        // A shared cache key would hand both stages the same blob.
        RHI_CHECK(Vertex != Pixel);
    }

    RHI_TEST(Shaders, UnknownEntryPointIsRejected)
    {
        const TVector<uint32> Spirv = Ctx.TryCompileShader(kTwoStageSource, "Shaders.Missing", "NoSuchEntryPoint");

        RHI_CHECK(Spirv.IsEmpty());
    }

    // A single-stage module still compiles without naming its entry point.
    RHI_TEST(Shaders, SingleEntryPointNeedsNoSelection)
    {
        constexpr const char* Source = R"SLANG(
            [shader("compute")]
            [numthreads(1, 1, 1)]
            void EntryPointCS(uint3 Id : SV_DispatchThreadID) {}
        )SLANG";

        const TVector<uint32> Spirv = Ctx.CompileShader(Source, "Shaders.Lone");

        RHI_REQUIRE(!Spirv.IsEmpty());
        RHI_CHECK_EQ(Spirv[0], kSpirvMagic);
    }

    // The range is not a power of two, where an unsigned remainder of a negative index would look right by luck.
    RHI_TEST(Shaders, WrapIndexRepeatsBelowZero)
    {
        constexpr int32  kCount   = 3072;
        constexpr int32  kFirst   = -3 * kCount - 5;
        constexpr uint32 kIndices = 6u * kCount;

        Paths::InitializePaths();
        FString Helper;
        RHI_REQUIRE(FileHelper::LoadFileIntoString(Helper, Paths::GetEngineResourceDirectory() + "/Shaders/Includes/WrapIndex.slang"));
        const FString Source = Helper + R"SLANG(
            struct FArgs { int* Output; uint Indices; int First; int Count; };
            struct FRHIRoot { uint64_t Args; };
            [[vk::push_constant]] FRHIRoot gRHI;

            [shader("compute")]
            [numthreads(64, 1, 1)]
            void main(uint3 DTid : SV_DispatchThreadID)
            {
                FArgs* Pass = (FArgs*)gRHI.Args;
                if (DTid.x < Pass.Indices)
                {
                    Pass.Output[DTid.x] = WrapIndex(int2(Pass.First + int(DTid.x), 0), int2(Pass.Count, 1)).x;
                }
            }
        )SLANG";
        const TVector<uint32> Spirv = Ctx.CompileShader(*Source, "RHITests.WrapIndex");
        RHI_REQUIRE(!Spirv.IsEmpty());
        const RHI::FPipelineH Pipeline = Ctx.TrackPipeline(RHI::CreateComputePipeline(ShaderSource(Spirv)));
        RHI_REQUIRE(RHI::IsValid(Pipeline));

        const uint64 Bytes = kIndices * sizeof(int32);
        const RHI::FGPUAllocation Output   = Ctx.Malloc(Bytes, RHI::EMemoryType::GPUOnly, "RHITests.WrapOutput");
        const RHI::FGPUAllocation Readback = Ctx.Malloc(Bytes, RHI::EMemoryType::CPURead, "RHITests.WrapReadback");
        RHI_REQUIRE(Output.Gpu != 0 && Readback.Gpu != 0);

        struct FArgs { RHI::GPUPtr Output; uint32 Indices; int32 First; int32 Count; uint32 _Pad; };
        const RHI::GPUPtr Args = RHI::CopyTransient(FArgs{ Output.Gpu, kIndices, kFirst, kCount, 0 });

        const RHI::FCmdListH CL = Ctx.OpenCL();
        RHI::CmdSetPipeline(CL, Pipeline);
        RHI::CmdDispatch(CL, Args, kIndices / 64, 1, 1);
        RHI::CmdBarrier(CL, RHI::EStageFlags::Compute, RHI::EStageFlags::Transfer);
        RHI::CmdMemcpy(CL, { Readback.Gpu, Bytes }, { Output.Gpu, Bytes });
        RHI::CmdBarrier(CL, RHI::EStageFlags::Transfer, RHI::EStageFlags::Host);
        Ctx.SubmitAndWait(CL);

        const auto* Wrapped = Readback.CpuAs<const int32>();
        RHI_REQUIRE(Wrapped != nullptr);
        uint32 Wrong = 0;
        for (uint32 Index = 0; Index < kIndices; ++Index)
        {
            const int32 Remainder = (kFirst + int32(Index)) % kCount;
            Wrong += Wrapped[Index] != (Remainder < 0 ? Remainder + kCount : Remainder) ? 1u : 0u;
        }
        RHI_CHECK_EQ(Wrong, 0u);
    }
}
