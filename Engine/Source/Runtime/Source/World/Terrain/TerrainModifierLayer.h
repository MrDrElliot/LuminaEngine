#pragma once

#include "Containers/HashTable.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "World/Entity/Components/SplineComponent.h"

namespace Lumina
{
    class FTerrainStore;

    // Samples a side of the blocks the layer tracks, which unlike store tiles share no edge.
    constexpr int32 GTerrainModifierBlock = 64;

    // Where a terrain's samples lie in the world.
    struct FTerrainModifierGrid
    {
        FVector2 OriginXZ   = FVector2(0.0f);
        float    OriginY    = 0.0f;
        float    Spacing    = 1.0f;
        float    MaxHeight  = 1.0f;
        int32    Resolution = 0;
        int32    LayerCount = 0;
    };

    // One modifier resolved against one terrain, which is all the layer needs to put it into the ground and take it back out.
    struct RUNTIME_API FTerrainModifierStroke
    {
        virtual ~FTerrainModifierStroke() = default;

        // Changes whenever anything the stroke is built from does.
        uint64      Hash     = 0;
        int32       Priority = 0;
        // Orders strokes of one priority, so landforms shape the ground before areas level it and splines cut through it.
        uint8       Pass     = 0;
        bool        bPaints  = false;
        // Set on a stroke that paints from the finished ground, which runs after every other stroke through ApplySurface.
        bool        bSurface = false;
        // Inclusive sample rect the stroke can reach.
        FIntVector2 Min      = FIntVector2(0);
        FIntVector2 Max      = FIntVector2(-1);

        // Moves and paints a rect of samples, with normalized Heights, Weights null when nothing paints, and Kept the scratch this stroke filled on its last call for the rect.
        virtual void Apply(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, float* Heights, uint64* Weights, TVector<uint8>* Kept = nullptr) const = 0;

        // Paints a rect from the finished ground, whose normalized heights come with a border of one sample on every side.
        virtual void ApplySurface(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, const float* Bordered, uint64* Weights) const {}

        // Fills Min and Max from a world space box on XZ, false when it misses the grid.
        bool SetRect(const FTerrainModifierGrid& Grid, const FVector2& Low, const FVector2& High);
    };

    namespace TerrainModifier
    {
        // Smooth value noise from 0 to 1 in x, with its gradient in y and z.
        RUNTIME_API FVector3 Noise(const FVector2& Point);

        // Layer 0 shows wherever no other layer is painted, so painting it means clearing the rest.
        RUNTIME_API void PaintLayer(uint64& Packed, int32 Layer, float Alpha);

        RUNTIME_API bool CanPaint(const FTerrainModifierGrid& Grid, int32 Layer, float Amount);

        // For each sample of a rect within Far of a world space path, the squared XZ distance to it and the key of its nearest point.
        RUNTIME_API bool NearestOnPath(const FTerrainModifierGrid& Grid, const FIntVector2& RectMin, const FIntVector2& RectSize, TSpan<const FSplineSample> Path, float Far,
                                       TVector<float>& OutDistanceSq, TVector<float>& OutKey);
    }

    // What terrain modifiers have done to a store, kept beside it so a moved or deleted one can be taken back out of the ground.
    class RUNTIME_API FTerrainModifierLayer
    {
    public:

        // Makes the store hold exactly Strokes, reworking only the blocks whose strokes changed, and reports the samples it rewrote.
        bool Update(FTerrainStore& Store, const FTerrainModifierGrid& Grid, TSpan<FTerrainModifierStroke*> Strokes,
                    FIntVector2& OutMin, FIntVector2& OutMax, bool& bOutWeights);

        // Takes every modifier back out of the store, for a store about to be resampled or replaced.
        void RemoveAll(FTerrainStore& Store);

        bool IsEmpty() const { return Blocks.IsEmpty() && Applied.IsEmpty(); }
        bool IsDirty() const { return bDirty; }
        int32 NumBlocks() const { return (int32)Blocks.Num(); }

        // A sealed layer leaves the ground as saved, since the record of what its modifiers did to it is gone.
        bool IsSealed() const { return bSealed; }
        // Lets modifiers shape the ground again, on top of whatever they left in it before the record was lost.
        void Unseal() { bSealed = false; }
        void Seal() { bSealed = true; }

        // A layer with nothing in it deletes its file, and Stamp becomes what the store keeps to recognize the file by.
        bool Save(FStringView DiskPath, uint32& Stamp);
        // Seals the layer when the store was saved with modifiers in it and the file that records them is missing or is another save's.
        void Load(FStringView DiskPath, int32 Resolution, uint32 Stamp);

        struct FBlock
        {
            // Normalized height the modifiers added to each sample.
            TVector<float>  Delta;
            // Weights before the modifiers painted and after, both empty when none painted here.
            TVector<uint64> BaseWeights;
            TVector<uint64> PaintedWeights;
        };

        // Blocks as they stood under a hand edit, where one with no delta stands for a block the layer did not hold.
        struct FCapture
        {
            TVector<uint64> Keys;
            TVector<FBlock> Blocks;
        };

        static uint64 BlockKey(int32 X, int32 Y) { return (uint64(uint32(Y)) << 32) | uint64(uint32(X)); }

        void Capture(int32 BlockX, int32 BlockY, FCapture& Out) const;
        void Restore(const FCapture& Capture);
        // Has the next update rework the block and write it whatever its strokes' hashes say.
        void MarkStale(int32 BlockX, int32 BlockY);

        // The store's heights with every modifier taken back out, which is the ground a hand edit shapes.
        void ReadBase(const FTerrainStore& Store, const FIntVector2& Min, const FIntVector2& Size, float* Out) const;
        // Counts the hand edits under the modifiers, for a stroke built from the ground it lies on.
        uint32 GetBaseVersion() const { return BaseVersion; }

        // Rewrites every recorded weight, for a store whose layers changed places, and hands back the records as they stood.
        template<typename TFunc>
            requires std::is_invocable_r_v<uint64, TFunc&, uint64>
        void RemapWeights(TFunc&& Remap, FCapture* Before)
        {
            for (auto& [Key, Block] : Blocks)
            {
                if (Block.BaseWeights.IsEmpty() && Block.PaintedWeights.IsEmpty())
                {
                    continue;
                }
                if (Before != nullptr)
                {
                    Before->Keys.Add(Key);
                    Before->Blocks.Add(Block);
                }
                for (uint64& Packed : Block.BaseWeights)    { Packed = Remap(Packed); }
                for (uint64& Packed : Block.PaintedWeights) { Packed = Remap(Packed); }
                bDirty = true;
            }
        }

    private:

        struct FApplied
        {
            uint64      Hash = 0;
            FIntVector2 Min  = FIntVector2(0);
            FIntVector2 Max  = FIntVector2(-1);
        };

        // A block part way through a rework, between its heights going into the store and its paint following them.
        struct FWork;
        // Both only read the store and the layer, so blocks run side by side and the caller writes what they made.
        void Rework(const FTerrainStore& Store, const FTerrainModifierGrid& Grid, TSpan<FTerrainModifierStroke*> Strokes, int32 BlockX, int32 BlockY, FWork& Work) const;
        void Finish(const FTerrainStore& Store, const FTerrainModifierGrid& Grid, TSpan<FTerrainModifierStroke*> Strokes, FWork& Work) const;

        THashMap<uint64, FBlock> Blocks;
        // What each stroke kept for each block of the last small update, so a block reworked for one moved stroke skips the work of the rest.
        THashMap<uint64, TVector<uint8>> Kept;
        TVector<FApplied>        Applied;
        TVector<uint64>          Stale;
        bool                     bDirty  = false;
        bool                     bSealed = false;
        uint32                   BaseVersion = 0;
    };
}
