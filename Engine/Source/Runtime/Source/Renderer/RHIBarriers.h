#pragma once

#include "RHI.h"

// The barriers a frame repeats, named by what runs before and after them.
namespace Lumina::RHI::Barriers
{
    // MeshShader belongs in the source mask, since a mesh shader that reads the draw list also writes.
    inline void RasterToRead(FCmdListH CL)
    {
        // Pixel and vertex stages too, or their storage writes lose the ShaderWrite bit to the stage clamp.
        CmdBarrier(CL,
            EStageFlags::RasterColorOut | EStageFlags::FragmentTests |
            EStageFlags::MeshShader | EStageFlags::PixelShader | EStageFlags::VertexShader,
            EAccessFlags::ColorWrite | EAccessFlags::DepthStencilWrite | EAccessFlags::ShaderWrite,
            EStageFlags::PixelShader | EStageFlags::VertexShader | EStageFlags::Compute |
            EStageFlags::MeshShader |
            EStageFlags::IndirectArguments |
            EStageFlags::RasterColorOut | EStageFlags::FragmentTests |
            EStageFlags::Transfer,
            EAccessFlags::ShaderRead | EAccessFlags::ShaderWrite | EAccessFlags::IndirectRead |
            EAccessFlags::ColorRead | EAccessFlags::ColorWrite |
            EAccessFlags::DepthStencilRead | EAccessFlags::DepthStencilWrite |
            EAccessFlags::TransferRead | EAccessFlags::TransferWrite);
    }

    inline void RasterToRaster(FCmdListH CL)
    {
        CmdBarrier(CL,
            EStageFlags::RasterColorOut | EStageFlags::FragmentTests,
            EAccessFlags::ColorWrite | EAccessFlags::DepthStencilWrite,
            EStageFlags::RasterColorOut | EStageFlags::FragmentTests,
            EAccessFlags::ColorRead | EAccessFlags::ColorWrite |
            EAccessFlags::DepthStencilRead | EAccessFlags::DepthStencilWrite);
    }

    inline void TransferToTransfer(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Transfer, EAccessFlags::TransferWrite,
                       EStageFlags::Transfer, EAccessFlags::TransferRead | EAccessFlags::TransferWrite);
    }

    // Snapshots a scene target into a scratch copy, which only raster, shader and transfer writes reach.
    inline void SceneToTransfer(FCmdListH CL)
    {
        CmdBarrier(CL,
            EStageFlags::RasterColorOut | EStageFlags::PixelShader | EStageFlags::FragmentTests |
            EStageFlags::Compute | EStageFlags::Transfer,
            EAccessFlags::ColorWrite | EAccessFlags::ShaderWrite | EAccessFlags::DepthStencilWrite | EAccessFlags::TransferWrite,
            EStageFlags::Transfer, EAccessFlags::TransferRead | EAccessFlags::TransferWrite);
    }

    // Pairs with SceneToTransfer where the copy is only ever sampled, never fetched indirectly.
    inline void TransferToShaders(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Transfer, EAccessFlags::TransferWrite,
            EStageFlags::PixelShader | EStageFlags::Compute, EAccessFlags::ShaderRead);
    }

    // Uploads and clears feeding the cull dispatches and geometry front end, only where every reader is in the destination.
    inline void TransferToCompute(FCmdListH CL)
    {
        // ShaderWrite in the destination because cleared counters are then bumped by atomics.
        CmdBarrier(CL, EStageFlags::Transfer, EAccessFlags::TransferWrite,
            EStageFlags::Compute | EStageFlags::MeshShader | EStageFlags::VertexShader | EStageFlags::PixelShader |
            EStageFlags::IndirectArguments,
            EAccessFlags::ShaderRead | EAccessFlags::ShaderWrite | EAccessFlags::IndirectRead);
    }

    // A cull dispatch whose output feeds later dispatches, the task and mesh stages, and indirect fetch.
    inline void ComputeToGeometry(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Compute, EAccessFlags::ShaderWrite,
            EStageFlags::Compute | EStageFlags::MeshShader | EStageFlags::VertexShader | EStageFlags::PixelShader |
            EStageFlags::IndirectArguments,
            EAccessFlags::ShaderRead | EAccessFlags::ShaderWrite | EAccessFlags::IndirectRead);
    }

    inline void ComputeToCompute(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Compute, EAccessFlags::ShaderWrite,
                       EStageFlags::Compute, EAccessFlags::ShaderRead | EAccessFlags::ShaderWrite);
    }

    // A dispatch that writes nothing but indirect arguments.
    inline void ComputeToIndirect(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Compute, EAccessFlags::ShaderWrite,
                       EStageFlags::IndirectArguments, EAccessFlags::IndirectRead);
    }
}
