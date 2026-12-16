#include "RuntimePCH.h"
#include "MeshComponent.h"

#include "World/Scene/RenderScene/MeshResolveCache.h"
#include "Log/Log.h"

namespace Lumina
{
    void SMeshComponent::InvalidateRenderResolve()
    {
        // This component's copy only; the shared entry goes through InvalidateDependency.
        CachedEntryState = MESH_RESOLVE_STATE_STALE;
    }
}
