#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Object/ObjectMacros.h"
#include "Memory/SmartPtr.h"
#include "World/ECS/Entity.h"
#include "World/Entity/Components/SplineComponent.h"
#include "World/Entity/Systems/ExclusiveSystem.h"
#include "World/Terrain/TerrainErosionStroke.h"
#include "World/Terrain/TerrainHeightImage.h"
#include "TerrainModifierSystem.generated.h"

namespace Lumina
{
    // Keeps every terrain shaped by the landforms, areas, splines and paint rules over it, reworking the ground as one is edited, moved or deleted in the editor.
    REFLECT()
    class RUNTIME_API CTerrainModifierSystem : public CExclusiveSystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;
        void OnExclusiveUpdate(const SExclusiveContext& Context) override;

    private:

        // A spline's world space samples, rebuilt only when what they are built from changes.
        struct FCachedPath
        {
            TVector<FSplineSample> Samples;
            uint64 InputHash = 0;
            uint32 SeenFrame = 0;
        };

        // Use tells apart the paths one entity's spline feeds, which are sampled at different steps.
        const TVector<FSplineSample>* FindPath(ECS::FEntity Entity, uint32 Use, const SSplineComponent& Spline, const FMatrix4& LocalToWorld, float Step, uint64& OutHash);
        const FTerrainHeightImage* FindStamp(const FString& File);

        // A simulation on a worker, which reads its own copy of the ground and leaves the field behind.
        struct FErosionJob
        {
            TAtomic<bool>            bDone{false};
            STerrainErosionComponent Settings;
            FTerrainErosionField     Field;
            float                    CellMeters = 1.0f;
            float                    MaxHeight  = 1.0f;
            float                    AreaMeters = 0.0f;
            uint64                   InputHash  = 0;
        };

        // One erosion box on one terrain, which keeps laying its last finished field while a newer one simulates.
        struct FErosionState
        {
            TSharedPtr<const FTerrainErosionField> Field;
            TSharedPtr<FErosionJob>                Job;
            uint64 FieldHash  = 0;
            uint64 SeenHash   = 0;
            uint32 SeenFrames = 0;
            uint32 SeenFrame  = 0;
        };

        // Fills the stroke's field for this terrain and gives the hash of what it was simulated from, starting a simulation when what it would wear has changed and settled.
        uint64 RefreshErosion(uint64 Key, FTerrainErosionStroke& Stroke, uint64 InputHash, const FTerrainModifierGrid& Grid, const FTerrainStore& Store,
                              const FTerrainModifierLayer& Layer, TSpan<FTerrainModifierStroke*> Under);

        THashMap<uint64, FErosionState>                      Erosions;
        THashMap<uint64, FCachedPath>                        Paths;
        THashMap<FString, TUniquePtr<FTerrainHeightImage>>   Stamps;
        uint32 Frame = 0;
    };
}
