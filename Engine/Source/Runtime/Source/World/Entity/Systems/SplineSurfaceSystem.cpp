#include "RuntimePCH.h"
#include "SplineSurfaceSystem.h"

#include "SystemContext.h"
#include "Containers/HashPrimitives.h"
#include "World/World.h"
#include "World/Entity/Components/SplineSurfaceComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TerrainSplineComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Subsystems/SplineSurfaceMesh.h"
#include "World/Subsystems/TerrainSculptSystem.h"
#include "World/Terrain/TerrainSplineStroke.h"

namespace Lumina
{
    namespace
    {
        // A ribbon waits this long on ground that keeps changing, so a sculpt stroke rebuilds it once and not every frame.
        constexpr uint32 kGroundSettleFrames = 12;
        constexpr float  kFallbackWidth      = 4.0f;
    }

    void CSplineSurfaceSystem::Configure()
    {
        RequireUpdate(EUpdateStage::FrameStart);
        RequireUpdate(EUpdateStage::Paused);
    }

    void CSplineSurfaceSystem::OnExclusiveUpdate(const SExclusiveContext& Context)
    {
        LUMINA_PROFILE_SCOPE();

        ECS::FRegistry& Registry = Context.GetRegistry();
        const auto Add = [](uint64 Seed, const auto& Value) { return Containers::CombineHash(Seed, Containers::HashBytes(&Value, sizeof(Value))); };

        TVector<FTerrainHeightView> Grounds;
        uint64 GroundHash = 0;
        Registry.View<ECS::Read<STerrainComponent>, ECS::Read<SGlobalTransformComponent>>().ForEach(
            [&](ECS::FEntity, const STerrainComponent& Terrain, const SGlobalTransformComponent& Transform)
        {
            const FVector3 Origin = Transform.GetLocation();
            Grounds.Add(FTerrainSculptSystem::MakeHeightView(Terrain, Origin));
            GroundHash = Add(Add(Add(Add(GroundHash, Terrain.CPUState.HeightmapVersion), Origin), Terrain.TileWorldSize), Terrain.MaxHeight);
        });

        const ECS::TComponentStorage<STerrainSplineComponent> Beds = Registry.FindStorage<STerrainSplineComponent>();
        TVector<FSplineSample> Samples;
        Registry.View<SSplineSurfaceComponent, ECS::Read<SSplineComponent>, SDynamicMeshComponent, ECS::Read<SGlobalTransformComponent>>().ForEach(
            [&](ECS::FEntity Entity, SSplineSurfaceComponent& Surface, const SSplineComponent& Spline, SDynamicMeshComponent& Mesh, const SGlobalTransformComponent& Transform)
        {
            const STerrainSplineComponent* Bed = Beds ? Beds.TryRead(Entity) : nullptr;
            const FMatrix4 LocalToWorld = Transform.GetMatrix();

            FSplineSurfaceShape Shape;
            Shape.Width         = Surface.Width > 0.0f ? Surface.Width : (Bed != nullptr ? Bed->Width : kFallbackWidth);
            Shape.Offset        = Surface.Offset;
            Shape.Columns       = Surface.Columns;
            Shape.TextureLength = Surface.TextureLength;
            Shape.bLevel        = Surface.HeightMode == ESplineSurfaceHeight::Spline;
            Shape.bNeverClimbs  = Shape.bLevel && Surface.bNeverClimbs;

            const bool bWanted = Surface.bEnabled && Spline.GetNumSegments() > 0 && Shape.Width > 0.0f;
            uint64 ShapeHash = Add(TerrainModifier::HashPath(Spline, LocalToWorld, Surface.RowSpacing), bWanted);
            ShapeHash = Add(Add(Add(Add(Add(Add(ShapeHash, Shape.Width), Shape.Offset), Shape.Columns), Shape.TextureLength), Shape.bLevel), Shape.bNeverClimbs);
            const uint64 Ground = Shape.bLevel ? 0ull : GroundHash;

            Surface.GroundFrames = Ground == Surface.SeenGround ? Surface.GroundFrames + 1u : 0u;
            Surface.SeenGround   = Ground;
            const bool bShapeMoved  = !Surface.bBuilt || ShapeHash != Surface.BuiltShape;
            const bool bGroundMoved = Ground != Surface.BuiltGround && Surface.GroundFrames >= kGroundSettleFrames;
            if (bShapeMoved || bGroundMoved)
            {
                Surface.BuiltShape  = ShapeHash;
                Surface.BuiltGround = Ground;
                Surface.bBuilt      = true;

                FSplineSurfaceMesh Built;
                if (bWanted)
                {
                    TerrainModifier::SamplePath(Spline, LocalToWorld, Surface.RowSpacing, Samples);
                    SplineSurface::Build(Shape, TSpan<const FSplineSample>(Samples.GetData(), (uint32)Samples.Num()), LocalToWorld,
                                         TSpan<const FTerrainHeightView>(Grounds.GetData(), (uint32)Grounds.Num()), Built);
                }
                // Restaged in place, so the old surface keeps drawing until the queued build replaces it.
                if (Built.Indices.IsEmpty())
                {
                    Mesh.ClearMesh();
                }
                else
                {
                    Mesh.SetPositionsData(reinterpret_cast<const float*>(Built.Positions.GetData()), Built.Positions.Num() * 3);
                    Mesh.SetNormalsData(reinterpret_cast<const float*>(Built.Normals.GetData()), Built.Normals.Num() * 3);
                    Mesh.SetUVsData(reinterpret_cast<const float*>(Built.UVs.GetData()), Built.UVs.Num() * 2);
                    Mesh.SetIndicesData(Built.Indices.GetData(), Built.Indices.Num());
                    Mesh.Commit();
                }
            }

            if (Mesh.MaterialOverrides.IsEmpty() || Mesh.MaterialOverrides[0].Get() != Surface.Material.Get())
            {
                Mesh.SetMaterialAtSlot(Surface.Material.Get(), 0);
                Mesh.MarkRenderStateDirty();
            }
        });
    }
}
