#pragma once

#include "RHI.h"

// The barriers a frame repeats, named by what runs before and after them.
namespace Lumina::RHI::Barriers
{
    // Shaders belong on both sides, since a pass's draws also write storage and the mesh stage appends to the draw list.
    inline void RasterToRead(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Raster | EStageFlags::MeshShader | EStageFlags::PixelShader | EStageFlags::VertexShader,
                       EStageFlags::Raster | EStageFlags::AnyShader | EStageFlags::IndirectArguments | EStageFlags::Transfer);
    }

    inline void RasterToRaster(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Raster, EStageFlags::Raster);
    }

    // Snapshots a scene target into a scratch copy, which only raster, shader and transfer writes reach.
    inline void SceneToTransfer(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Raster | EStageFlags::PixelShader | EStageFlags::Compute | EStageFlags::Transfer, EStageFlags::Transfer);
    }

    // Pairs with SceneToTransfer where the copy is only ever sampled, never fetched indirectly.
    inline void TransferToShaders(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Transfer, EStageFlags::PixelShader | EStageFlags::Compute);
    }

    // Uploads and clears feeding the cull dispatches and geometry front end, only where every reader is in the destination.
    inline void TransferToCompute(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Transfer, EStageFlags::AnyShader | EStageFlags::IndirectArguments);
    }

    // A cull dispatch whose output feeds later dispatches, the mesh stage and indirect fetch.
    inline void ComputeToGeometry(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Compute, EStageFlags::AnyShader | EStageFlags::IndirectArguments);
    }

    inline void ComputeToCompute(FCmdListH CL)
    {
        CmdBarrier(CL, EStageFlags::Compute, EStageFlags::Compute);
    }
}
