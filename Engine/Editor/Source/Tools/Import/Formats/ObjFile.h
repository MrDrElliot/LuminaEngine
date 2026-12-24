#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"

namespace Lumina::Import
{
    // A Wavefront OBJ and the MTL files beside it, as triangles whose corners all point at real data.
    class EDITOR_API FObjFile
    {
    public:

        struct FCorner
        {
            int32 Position = Constants::kIndexNone;
            int32 UV       = Constants::kIndexNone;
            int32 Normal   = Constants::kIndexNone;
        };

        struct FMaterial
        {
            FString  Name;
            FVector3 Diffuse   = FVector3(0.0f);
            FVector3 Emission  = FVector3(0.0f);
            float    Dissolve  = 1.0f;
            float    Shininess = 1.0f;
            float    Roughness = 0.0f;
            float    Metallic  = 0.0f;

            FString  DiffuseMap;
            FString  NormalMap;
            FString  BumpMap;
            FString  EmissionMap;
            FString  AmbientMap;
            FString  SpecularMap;
            FString  ShininessMap;
            FString  MetallicMap;
            FString  RoughnessMap;
        };

        // The triangles of one shape that share a material, three corners each.
        struct FSurface
        {
            int32            Shape    = 0;
            int32            Material = Constants::kIndexNone;
            TVector<FCorner> Corners;
        };

        bool Load(FStringView Path, FString& OutReason);

        TVector<FVector3>  Positions;
        TVector<FVector3>  Normals;
        TVector<FVector2>  UVs;
        TVector<FString>   ShapeNames;
        TVector<FSurface>  Surfaces;
        TVector<FMaterial> Materials;
    };
}
