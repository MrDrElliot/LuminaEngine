#include "RuntimePCH.h"
#include "TerrainModifierSystem.h"
#include "SystemContext.h"
#include "Containers/Algorithm.h"
#include "TaskSystem/TaskSystem.h"
#include "World/World.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TerrainAreaComponent.h"
#include "World/Entity/Components/TerrainErosionComponent.h"
#include "World/Entity/Components/TerrainLandformComponent.h"
#include "World/Entity/Components/TerrainPaintRuleComponent.h"
#include "World/Entity/Components/TerrainSplineComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Terrain/TerrainAreaStroke.h"
#include "World/Terrain/TerrainLandformStroke.h"
#include "World/Terrain/TerrainPaintRuleStroke.h"
#include "World/Terrain/TerrainSplineStroke.h"

namespace Lumina
{
    namespace
    {
        // Samples sit about this far apart along a terrain spline, close enough that its chords follow a tight bend.
        constexpr float kSampleStep  = 1.5f;
        // A landform's path is sampled at this share of its radius, since its flanks hide a coarser line than a road's edge would.
        constexpr float kRangeStep   = 0.125f;
        // Frames the ground under an erosion box must hold still before it is simulated again, so dragging a mountain starts one run.
        constexpr uint32 kErosionSettleFrames = 20;

        template<typename T>
        uint64 HashValue(uint64 Seed, const T& Value)
        {
            return Containers::CombineHash(Seed, Containers::HashBytes(&Value, sizeof(T)));
        }

        // Field by field, since padding bytes inside the structs hold whatever was there before.
        uint64 HashInputs(uint64 Hash, const STerrainSplineComponent& Shape)
        {
            Hash = HashValue(Hash, Shape.Priority);
            Hash = HashValue(Hash, Shape.HeightMode);
            Hash = HashValue(Hash, Shape.Width);
            Hash = HashValue(Hash, Shape.Falloff);
            Hash = HashValue(Hash, Shape.FalloffShape);
            Hash = HashValue(Hash, Shape.HeightOffset);
            Hash = HashValue(Hash, Shape.ChannelDepth);
            Hash = HashValue(Hash, Shape.Strength);
            Hash = HashValue(Hash, Shape.bDownhillOnly);
            Hash = HashValue(Hash, Shape.EdgeNoise);
            Hash = HashValue(Hash, Shape.EdgeNoiseScale);
            Hash = HashValue(Hash, Shape.BedLayer);
            Hash = HashValue(Hash, Shape.BedPaint);
            Hash = HashValue(Hash, Shape.BankLayer);
            Hash = HashValue(Hash, Shape.BankPaint);
            return Hash;
        }

        uint64 HashInputs(const STerrainLandformComponent& Shape, const FMatrix4& LocalToWorld)
        {
            uint64 Hash = Containers::HashBytes(&LocalToWorld, sizeof(FMatrix4));
            Hash = HashValue(Hash, Shape.Priority);
            Hash = HashValue(Hash, Shape.Blend);
            Hash = HashValue(Hash, Shape.Radius);
            Hash = HashValue(Hash, Shape.Height);
            Hash = HashValue(Hash, Shape.Sharpness);
            Hash = HashValue(Hash, Shape.Roundness);
            Hash = HashValue(Hash, Shape.TopSize);
            Hash = HashValue(Hash, Shape.CraterSize);
            Hash = HashValue(Hash, Shape.CraterDepth);
            Hash = HashValue(Hash, Shape.Irregularity);
            Hash = HashValue(Hash, Shape.Strength);
            Hash = HashValue(Hash, Shape.Ruggedness);
            Hash = HashValue(Hash, Shape.FeatureSize);
            Hash = HashValue(Hash, Shape.Octaves);
            Hash = HashValue(Hash, Shape.Ridged);
            Hash = HashValue(Hash, Shape.Erosion);
            Hash = HashValue(Hash, Shape.Warp);
            Hash = HashValue(Hash, Shape.Terraces);
            Hash = HashValue(Hash, Shape.TerraceSharpness);
            Hash = HashValue(Hash, Shape.Seed);
            Hash = HashValue(Hash, Shape.BaseLayer);
            Hash = HashValue(Hash, Shape.PeakLayer);
            Hash = HashValue(Hash, Shape.PeakStart);
            Hash = HashValue(Hash, Shape.PeakBlend);
            Hash = HashValue(Hash, Shape.SlopeLayer);
            Hash = HashValue(Hash, Shape.SlopeStart);
            Hash = HashValue(Hash, Shape.SlopeBlend);
            return Containers::CombineHash(Hash, Containers::HashBytes(Shape.StampFile.GetData(), size_t(Shape.StampFile.Len())));
        }

        uint64 HashInputs(const STerrainAreaComponent& Shape, const FMatrix4& LocalToWorld)
        {
            uint64 Hash = Containers::HashBytes(&LocalToWorld, sizeof(FMatrix4));
            Hash = HashValue(Hash, Shape.Priority);
            Hash = HashValue(Hash, Shape.Shape);
            Hash = HashValue(Hash, Shape.Size);
            Hash = HashValue(Hash, Shape.HeightMode);
            Hash = HashValue(Hash, Shape.HeightOffset);
            Hash = HashValue(Hash, Shape.Slope);
            Hash = HashValue(Hash, Shape.Falloff);
            Hash = HashValue(Hash, Shape.FalloffShape);
            Hash = HashValue(Hash, Shape.Strength);
            Hash = HashValue(Hash, Shape.EdgeNoise);
            Hash = HashValue(Hash, Shape.EdgeNoiseScale);
            Hash = HashValue(Hash, Shape.PaintLayer);
            Hash = HashValue(Hash, Shape.PaintAmount);
            return Hash;
        }

        // What a simulation reads, where the rest of the component only shapes how its result is laid down.
        uint64 HashSimulation(const STerrainErosionComponent& Shape, const FMatrix4& LocalToWorld)
        {
            uint64 Hash = Containers::HashBytes(&LocalToWorld, sizeof(FMatrix4));
            Hash = HashValue(Hash, Shape.Size);
            Hash = HashValue(Hash, Shape.Rain);
            Hash = HashValue(Hash, Shape.Lifetime);
            Hash = HashValue(Hash, Shape.Radius);
            Hash = HashValue(Hash, Shape.Inertia);
            Hash = HashValue(Hash, Shape.Capacity);
            Hash = HashValue(Hash, Shape.ErosionRate);
            Hash = HashValue(Hash, Shape.DepositRate);
            Hash = HashValue(Hash, Shape.Seed);
            return HashValue(Hash, Shape.Priority);
        }

        uint64 HashInputs(uint64 Hash, const STerrainErosionComponent& Shape)
        {
            Hash = HashValue(Hash, Shape.Falloff);
            Hash = HashValue(Hash, Shape.Strength);
            Hash = HashValue(Hash, Shape.SedimentLayer);
            return HashValue(Hash, Shape.SedimentPaint);
        }

        uint64 HashInputs(const STerrainPaintRuleComponent& Rule)
        {
            uint64 Hash = HashValue(0x52554C45ull, Rule.Priority);
            Hash = HashValue(Hash, Rule.Layer);
            Hash = HashValue(Hash, Rule.Strength);
            Hash = HashValue(Hash, Rule.SlopeMin);
            Hash = HashValue(Hash, Rule.SlopeMax);
            Hash = HashValue(Hash, Rule.SlopeBlend);
            Hash = HashValue(Hash, Rule.AltitudeMin);
            Hash = HashValue(Hash, Rule.AltitudeMax);
            Hash = HashValue(Hash, Rule.AltitudeBlend);
            Hash = HashValue(Hash, Rule.Relief);
            Hash = HashValue(Hash, Rule.ReliefAmount);
            Hash = HashValue(Hash, Rule.Breakup);
            Hash = HashValue(Hash, Rule.BreakupScale);
            return Hash;
        }
    }

    void CTerrainModifierSystem::Configure()
    {
        RequireUpdate(EUpdateStage::Paused);
    }

    const TVector<FSplineSample>* CTerrainModifierSystem::FindPath(ECS::FEntity Entity, uint32 Use, const SSplineComponent& Spline, const FMatrix4& LocalToWorld, float Step, uint64& OutHash)
    {
        OutHash = TerrainModifier::HashPath(Spline, LocalToWorld, Step);
        FCachedPath& Cached = Paths.FindOrAdd((uint64(uint32(Entity)) << 2) | Use);
        const bool bFresh = Cached.InputHash != OutHash || Cached.Samples.IsEmpty();
        if (bFresh)
        {
            TerrainModifier::SamplePath(Spline, LocalToWorld, Step, Cached.Samples);
            Cached.InputHash = OutHash;
        }
        // Use 1 is a bed that never climbs, so water on it always has somewhere to run.
        for (int32 i = 1; bFresh && Use == 1u && i < Cached.Samples.Num(); ++i)
        {
            Cached.Samples[i].Position.y = Math::Min(Cached.Samples[i].Position.y, Cached.Samples[i - 1].Position.y);
        }
        Cached.SeenFrame = Frame;
        return &Cached.Samples;
    }

    const FTerrainHeightImage* CTerrainModifierSystem::FindStamp(const FString& File)
    {
        if (File.IsEmpty())
        {
            return nullptr;
        }
        TUniquePtr<FTerrainHeightImage>& Image = Stamps.FindOrAdd(File);
        if (Image == nullptr)
        {
            Image = MakeUnique<FTerrainHeightImage>();
            FString Error;
            if (!Image->Load(File, Error))
            {
                LOG_WARN("Terrain landform stamp {} was not used. {}", File, Error);
            }
        }
        return Image->IsEmpty() ? nullptr : Image.get();
    }

    uint64 CTerrainModifierSystem::RefreshErosion(uint64 Key, FTerrainErosionStroke& Stroke, uint64 InputHash, const FTerrainModifierGrid& Grid, const FTerrainStore& Store,
                                                  const FTerrainModifierLayer& Layer, TSpan<FTerrainModifierStroke*> Under)
    {
        LUMINA_PROFILE_SCOPE();
        FErosionState& State = Erosions.FindOrAdd(Key);
        State.SeenFrame = Frame;
        if (State.Job != nullptr && State.Job->bDone.load(std::memory_order_acquire))
        {
            State.FieldHash = State.Job->InputHash;
            State.Field     = MakeShared<FTerrainErosionField>(Move(State.Job->Field));
            State.Job       = nullptr;
        }

        State.SeenFrames = InputHash == State.SeenHash ? State.SeenFrames + 1u : 0u;
        State.SeenHash   = InputHash;
        const bool bSettled = State.SeenFrames >= kErosionSettleFrames || State.Field == nullptr;
        if (InputHash != State.FieldHash && State.Job == nullptr && bSettled)
        {
            TSharedPtr<FErosionJob> Job = MakeShared<FErosionJob>();
            Job->Settings   = Stroke.Shape;
            Job->InputHash  = InputHash;
            Job->MaxHeight  = Grid.MaxHeight;
            Job->AreaMeters = Stroke.HalfSize.x * Stroke.HalfSize.y * 4.0f;

            FTerrainErosionField& Field = Job->Field;
            Stroke.SimulationRect(Field.Min, Field.Size, Field.Step);
            Job->CellMeters = Grid.Spacing * float(Field.Step);

            // The ground the box wears is the hand shaped terrain with every earlier modifier laid over it.
            TVector<float> Ground(Field.Size.x * Field.Size.y);
            constexpr int32 kBandRows = 64;
            Jobs::ParallelFor(uint32((Field.Size.y + kBandRows - 1) / kBandRows), [&](uint32 Band)
            {
                const int32       Row = int32(Band) * kBandRows;
                const FIntVector2 Min(Field.Min.x, Field.Min.y + Row);
                const FIntVector2 Size(Field.Size.x, Math::Min(kBandRows, Field.Size.y - Row));
                float* Rows = Ground.GetData() + Row * Field.Size.x;
                Layer.ReadBase(Store, Min, Size, Rows);
                for (const FTerrainModifierStroke* Earlier : Under)
                {
                    Earlier->Apply(Grid, Min, Size, Rows, nullptr);
                }
            }, 1);
            Field.Delta.SetNum(Field.Width() * Field.Height());
            for (int32 Y = 0; Y < Field.Height(); ++Y)
            {
                for (int32 X = 0; X < Field.Width(); ++X)
                {
                    Field.Delta[Y * Field.Width() + X] = Ground[(Y * Field.Step) * Field.Size.x + X * Field.Step];
                }
            }

            State.Job = Job;
            Jobs::Spawn(Jobs::EJobPriority::Low, [](TSharedPtr<FErosionJob> Run) -> Jobs::TTask<void>
            {
                TerrainErosion::Simulate(Run->Settings, Run->Field.Width(), Run->Field.Height(), Run->CellMeters, Run->MaxHeight, Run->AreaMeters, Run->Field.Delta);
                Run->bDone.store(true, std::memory_order_release);
                co_return;
            }, Job);
        }
        // Wear worked out for ground that has since changed is left off until the new run lands, where it would carve the old shapes into the new ground.
        Stroke.Field = InputHash == State.FieldHash ? State.Field : nullptr;
        return State.FieldHash;
    }

    void CTerrainModifierSystem::OnExclusiveUpdate(const SExclusiveContext& Context)
    {
        LUMINA_PROFILE_SCOPE();

        // A game world plays on the ground the editor saved, and its copy of the store must not be shaped a second time.
        CWorld* World = Context.GetWorld();
        if (World == nullptr || World->GetWorldType() != EWorldType::Editor)
        {
            return;
        }
        ++Frame;

        ECS::FRegistry& Registry = Context.GetRegistry();
        const ECS::TComponentStorage<SSplineComponent> SplineStorage = Registry.FindStorage<SSplineComponent>();
        const auto SplineOf = [&](ECS::FEntity Entity) -> const SSplineComponent*
        {
            const SSplineComponent* Spline = SplineStorage ? SplineStorage.TryRead(Entity) : nullptr;
            return Spline != nullptr && Spline->GetNumSegments() > 0 ? Spline : nullptr;
        };

        // Everything below is resolved once per world and then against each terrain, where only the grid differs.
        TVector<FTerrainSplineStroke>    Splines;
        TVector<FTerrainLandformStroke>  Landforms;
        TVector<FTerrainAreaStroke>      Areas;
        TVector<FTerrainPaintRuleStroke> Rules;
        TVector<FMatrix4>                LandformPlaces;
        TVector<FMatrix4>                AreaPlaces;

        Registry.View<ECS::Read<STerrainSplineComponent>, ECS::Read<SGlobalTransformComponent>>().ForEach(
            [&](ECS::FEntity Entity, const STerrainSplineComponent& Shape, const SGlobalTransformComponent& Transform)
        {
            const SSplineComponent* Spline = SplineOf(Entity);
            if (!Shape.bEnabled || Spline == nullptr)
            {
                return;
            }
            uint64 PathHash = 0;
            const TVector<FSplineSample>* Samples = FindPath(Entity, Shape.bDownhillOnly ? 1u : 0u, *Spline, Transform.GetMatrix(), kSampleStep, PathHash);
            FTerrainSplineStroke& Stroke = Splines.EmplaceGetRef();
            Stroke.Samples = TSpan<const FSplineSample>(Samples->GetData(), (uint32)Samples->Num());
            Stroke.Shape   = Shape;
            Stroke.Hash    = HashInputs(PathHash, Shape);
        });

        Registry.View<ECS::Read<STerrainLandformComponent>, ECS::Read<SGlobalTransformComponent>>().ForEach(
            [&](ECS::FEntity Entity, const STerrainLandformComponent& Shape, const SGlobalTransformComponent& Transform)
        {
            if (!Shape.bEnabled)
            {
                return;
            }
            const FMatrix4 LocalToWorld = Transform.GetMatrix();
            FTerrainLandformStroke& Stroke = Landforms.EmplaceGetRef();
            Stroke.Shape = Shape;
            Stroke.Hash  = HashInputs(Shape, LocalToWorld);
            Stroke.Stamp = FindStamp(Shape.StampFile);
            if (const SSplineComponent* Spline = SplineOf(Entity))
            {
                uint64 PathHash = 0;
                const TVector<FSplineSample>* Samples = FindPath(Entity, 2u, *Spline, LocalToWorld, Math::Max(Shape.Radius * kRangeStep, kSampleStep), PathHash);
                Stroke.Path = TSpan<const FSplineSample>(Samples->GetData(), (uint32)Samples->Num());
                Stroke.Hash = Containers::CombineHash(Stroke.Hash, PathHash);
            }
            LandformPlaces.Add(LocalToWorld);
        });

        Registry.View<ECS::Read<STerrainAreaComponent>, ECS::Read<SGlobalTransformComponent>>().ForEach(
            [&](ECS::FEntity Entity, const STerrainAreaComponent& Shape, const SGlobalTransformComponent& Transform)
        {
            const SSplineComponent* Spline = Shape.Shape == ETerrainAreaShape::Spline ? SplineOf(Entity) : nullptr;
            if (!Shape.bEnabled || (Shape.Shape == ETerrainAreaShape::Spline && Spline == nullptr))
            {
                return;
            }
            const FMatrix4 LocalToWorld = Transform.GetMatrix();
            FTerrainAreaStroke& Stroke = Areas.EmplaceGetRef();
            Stroke.Shape = Shape;
            Stroke.Hash  = HashInputs(Shape, LocalToWorld);
            if (Spline != nullptr)
            {
                uint64 PathHash = 0;
                const TVector<FSplineSample>* Samples = FindPath(Entity, 3u, *Spline, LocalToWorld, kSampleStep * 2.0f, PathHash);
                Stroke.Outline = TSpan<const FSplineSample>(Samples->GetData(), (uint32)Samples->Num());
                Stroke.Hash    = Containers::CombineHash(Stroke.Hash, PathHash);
            }
            AreaPlaces.Add(LocalToWorld);
        });

        TVector<FTerrainErosionStroke> Wears;
        TVector<FMatrix4>              WearPlaces;
        TVector<uint64>                WearInputs;
        TVector<uint32>                WearEntities;
        Registry.View<ECS::Read<STerrainErosionComponent>, ECS::Read<SGlobalTransformComponent>>().ForEach(
            [&](ECS::FEntity Entity, const STerrainErosionComponent& Shape, const SGlobalTransformComponent& Transform)
        {
            if (Shape.bEnabled)
            {
                Wears.EmplaceGetRef().Shape = Shape;
                WearPlaces.Add(Transform.GetMatrix());
                WearInputs.Add(HashSimulation(Shape, Transform.GetMatrix()));
                WearEntities.Add(uint32(Entity));
            }
        });

        Registry.View<ECS::Read<STerrainPaintRuleComponent>>().ForEach([&](ECS::FEntity, const STerrainPaintRuleComponent& Rule)
        {
            if (Rule.bEnabled)
            {
                FTerrainPaintRuleStroke& Stroke = Rules.EmplaceGetRef();
                Stroke.Rule = Rule;
                Stroke.Hash = HashInputs(Rule);
            }
        });

        const bool bAnyModifier = !Splines.IsEmpty() || !Landforms.IsEmpty() || !Areas.IsEmpty() || !Rules.IsEmpty() || !Wears.IsEmpty();
        Registry.View<STerrainComponent, ECS::Read<SGlobalTransformComponent>>().ForEach(
            [&](ECS::FEntity TerrainEntity, STerrainComponent& Terrain, const SGlobalTransformComponent& Transform)
        {
            FTerrainStore* Store = Terrain.GetStore();
            if (Store == nullptr || Store->GetResolution() < 2)
            {
                return;
            }
            FTerrainModifierLayer& Layer = Store->GetModifierLayer();
            if (!bAnyModifier && Layer.IsEmpty())
            {
                return;
            }

            const FVector3 Origin = Transform.GetLocation();
            FTerrainModifierGrid Grid;
            Grid.OriginXZ   = FVector2(Origin.x - Terrain.TileWorldSize * 0.5f, Origin.z - Terrain.TileWorldSize * 0.5f);
            Grid.OriginY    = Origin.y;
            Grid.Resolution = Store->GetResolution();
            Grid.Spacing    = Terrain.TileWorldSize / float(Grid.Resolution - 1);
            Grid.MaxHeight  = Terrain.MaxHeight;
            Grid.LayerCount = Terrain.Layers.Num();

            uint64 GridHash = HashValue(0ull, Grid.OriginXZ);
            GridHash = HashValue(GridHash, Grid.OriginY);
            GridHash = HashValue(GridHash, Grid.Spacing);
            GridHash = HashValue(GridHash, Grid.MaxHeight);
            GridHash = HashValue(GridHash, Grid.Resolution);
            GridHash = HashValue(GridHash, Grid.LayerCount);

            LUMINA_PROFILE_SECTION("Terrain Modifier Place");
            // Copies, since a stroke's hash and rect are its own for each terrain.
            TVector<FTerrainSplineStroke>    TerrainSplines   = Splines;
            TVector<FTerrainLandformStroke>  TerrainLandforms = Landforms;
            TVector<FTerrainAreaStroke>      TerrainAreas     = Areas;
            TVector<FTerrainPaintRuleStroke> TerrainRules     = Rules;
            TVector<FTerrainModifierStroke*> All;
            const auto Keep = [&](FTerrainModifierStroke& Stroke, bool bReaches)
            {
                if (bReaches)
                {
                    Stroke.Hash = Containers::CombineHash(Stroke.Hash, GridHash);
                    All.Add(&Stroke);
                }
            };
            for (int32 i = 0; i < TerrainLandforms.Num(); ++i)
            {
                Keep(TerrainLandforms[i], TerrainLandforms[i].Place(LandformPlaces[i], Grid));
            }
            for (int32 i = 0; i < TerrainAreas.Num(); ++i)
            {
                Keep(TerrainAreas[i], TerrainAreas[i].Place(AreaPlaces[i], Grid));
            }
            for (FTerrainSplineStroke& Stroke : TerrainSplines)
            {
                Keep(Stroke, Stroke.ComputeRect(Grid));
            }
            TVector<FTerrainErosionStroke> TerrainWears = Wears;
            for (int32 i = 0; i < TerrainWears.Num(); ++i)
            {
                FTerrainErosionStroke& Stroke = TerrainWears[i];
                if (!Stroke.Place(WearPlaces[i], Grid))
                {
                    continue;
                }
                // Everything the layer lays down before this box, in the layer's own order.
                TVector<FTerrainModifierStroke*> Under;
                for (FTerrainModifierStroke* Other : All)
                {
                    const bool bEarlier = Other->Priority < Stroke.Priority || (Other->Priority == Stroke.Priority && Other->Pass < Stroke.Pass);
                    if (bEarlier && Other->Min.x <= Stroke.Max.x && Other->Min.y <= Stroke.Max.y && Other->Max.x >= Stroke.Min.x && Other->Max.y >= Stroke.Min.y)
                    {
                        Under.Add(Other);
                    }
                }
                Algo::Sort(Under, [](const FTerrainModifierStroke* A, const FTerrainModifierStroke* B)
                {
                    return A->Priority != B->Priority ? A->Priority < B->Priority : A->Pass != B->Pass ? A->Pass < B->Pass : A->Hash < B->Hash;
                });
                uint64 Input = HashValue(HashValue(WearInputs[i], GridHash), Layer.GetBaseVersion());
                for (const FTerrainModifierStroke* Other : Under)
                {
                    Input = HashValue(Input, Other->Hash);
                }
                const uint64 Key   = (uint64(uint32(TerrainEntity)) << 32) | WearEntities[i];
                const uint64 Built = RefreshErosion(Key, Stroke, Input, Grid, *Store, Layer, TSpan<FTerrainModifierStroke*>(Under.GetData(), (uint32)Under.Num()));
                if (Stroke.Field != nullptr)
                {
                    Stroke.Hash = HashInputs(HashValue(HashValue(WearInputs[i], GridHash), Built), Stroke.Shape);
                    All.Add(&Stroke);
                }
            }
            for (FTerrainPaintRuleStroke& Stroke : TerrainRules)
            {
                Keep(Stroke, Stroke.Place(Grid));
            }

            FIntVector2 Min;
            FIntVector2 Max;
            bool bWeights = false;
            if (Layer.Update(*Store, Grid, TSpan<FTerrainModifierStroke*>(All.GetData(), (uint32)All.Num()), Min, Max, bWeights))
            {
                Min = Math::Max(Min, FIntVector2(0));
                Max = Math::Min(Max, FIntVector2(Grid.Resolution - 1));
                Terrain.MarkHeightDirty(Min, Max);
                for (uint32 LayerIndex = 0; bWeights && LayerIndex < GTerrainMaxLayers; ++LayerIndex)
                {
                    Terrain.MarkWeightsDirty(LayerIndex, Min, Max);
                }
            }
        });

        Paths.RemoveAll([&](const auto& Entry) { return Entry.Value.SeenFrame != Frame; });
        Erosions.RemoveAll([&](const auto& Entry) { return Entry.Value.SeenFrame != Frame; });
    }
}
