#pragma once

#include "Containers/Name.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "ModuleAPI.h"
#include "Renderer/MorphTargets.h"
#include "Renderer/SkinnedSurface.h"
#include "World/Subsystems/TerrainSculptSystem.h"

namespace Lumina
{
    enum class EMorphBrush : uint8
    {
        Grab,
        Inflate,
        Smooth,
        Erase,
        Count,
    };

    struct FMorphBrushSettings
    {
        EMorphBrush          Brush    = EMorphBrush::Grab;
        float                Radius   = 0.1f;
        float                Strength = 0.5f;
        float                Falloff  = 1.0f;
        ETerrainBrushFalloff Curve    = ETerrainBrushFalloff::Smooth;
        bool                 bSymmetric = true;
    };

    // One drag of a brush over a shape, holding the offset of every point while it lasts.
    class EDITOR_API FMorphStroke
    {
    public:

        // Surface must outlive the stroke. Center is a point of the mesh as Rest, all the other shapes together, leaves it.
        FMorphStroke(const FSkinnedSurface& InSurface, const FMorphFrame& Frame, TVector<FVector3>&& InRest, const FMorphBrushSettings& InSettings, const FVector3& Center);

        // Grab follows Move, the whole way since the stroke began.
        void Drag(const FVector3& Move);

        // The other brushes work on what is under them for as long as they are held.
        void Dab(const FVector3& Center, float Seconds, bool bInvert);

        NODISCARD TVector<FMorphOffset> GetOffsets() const;

    private:

        void GatherWeights(const FVector3& Center, TVector<float>& OutWeights) const;

        const FSkinnedSurface& Surface;
        FMorphBrushSettings  Settings;
        TVector<FVector3>    Rest;
        TVector<FVector3>    Offsets;
        TVector<FVector3>    Start;
        TVector<float>       Near;
        TVector<float>       Across;
    };

    namespace MorphOps
    {
        enum class ESide : uint8 { Left, Right };

        // One position offset per source vertex, summed over every target at its weight.
        EDITOR_API void SumOffsets(const FMorphTargetSet& Set, TSpan<const float> Weights, TVector<FVector3>& OutOffsets, int32 Skip = Constants::kIndexNone);

        // The shape turned over to the other side of the mesh.
        EDITOR_API FMorphTarget Mirror(const FMorphTarget& Target, const FSkinnedSurface& Surface);

        // What a target does on one side, fading out over Blend either way of the middle so both sides add up to the whole.
        EDITOR_API FMorphTarget KeepSide(const FMorphTarget& Target, const FSkinnedSurface& Surface, ESide Side, float Blend);

        EDITOR_API void Scale(FMorphTarget& Target, float Factor);

        // Every target at its weight, as a single shape.
        EDITOR_API FMorphFrame Combine(const FMorphTargetSet& Set, TSpan<const float> Weights);

        // Adds the shape Target has at Weight as an in-between there, for sculpting it apart from the rest. False when it has one already.
        EDITOR_API bool AddInBetween(FMorphTarget& Target, float Weight);

        EDITOR_API float LargestMove(const FMorphFrame& Frame);

        // The name on the other side, such as EyeBlinkRight for EyeBlinkLeft or Smile_R for Smile_L. The same name when it has no side.
        EDITOR_API FName OtherSide(FName Name);

        // The first word of a name, which is what blink shapes, jaw shapes and so on have in common.
        EDITOR_API FStringView FirstWord(FStringView Name);
    }
}
