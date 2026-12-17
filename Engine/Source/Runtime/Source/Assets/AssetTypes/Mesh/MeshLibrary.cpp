#include "RuntimePCH.h"
#include "MeshLibrary.h"

#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Containers/StringFormat.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Package/Package.h"
#include "Renderer/Vertex.h"
#include "Tools/PrimitiveManager/PrimitiveManager.h"
#include "World/Entity/Components/DynamicMeshComponent.h"

#include <atomic>

namespace Lumina
{
    CStaticMesh* Meshes::GetPrimitiveMesh(EPrimitiveShape Shape)
    {
        const FPrimitiveManager* Primitives = Global::GEngine != nullptr ? Global::GEngine->GetPrimitiveManager() : nullptr;
        return Primitives != nullptr ? Primitives->Get(Shape) : nullptr;
    }
}
