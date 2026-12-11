#include "RuntimePCH.h"
#include "ModelComponent.h"

#include "Core/Math/Hash/Hash.h"

namespace Lumina
{
    uint32 SModelComponent::ComputeBuildHash() const
    {
        struct FSettings
        {
            uint32 Source;
            float  UVScale;
            float  SmoothAngle;
            uint8  bParametric;
            uint8  bSubtractive;
            uint16 Padding;
        };

        FSettings Settings{};
        Settings.Source       = bParametric ? ModelPrimitives::Hash(Primitive, UVScale) : Mesh.Hash();
        Settings.UVScale      = UVScale;
        Settings.SmoothAngle  = SmoothAngle;
        Settings.bParametric  = bParametric ? 1 : 0;
        Settings.bSubtractive = bSubtractive ? 1 : 0;
        return Lumina::Hash::XXHash::GetHash32(&Settings, sizeof(Settings));
    }

    uint64 SModelComponent::ComputeMaterialsKey() const
    {
        uint64 Key = 0xcbf29ce484222325ull ^ (uint64)Materials.Num();
        for (const TStrongObjectPtr<CMaterialInterface>& Material : Materials)
        {
            Key = (Key ^ (uint64)(uintptr_t)Material.Get()) * 0x100000001b3ull;
        }
        return Key;
    }

    void SModelComponent::SyncParametricMesh()
    {
        if (bParametric)
        {
            ModelPrimitives::Build(Primitive, UVScale, Mesh);
        }
    }
}
