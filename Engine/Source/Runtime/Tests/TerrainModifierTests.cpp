#include <gtest/gtest.h>

#include "Core/Math/Math.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "World/Terrain/TerrainAreaStroke.h"
#include "World/Terrain/TerrainHeightImage.h"
#include "World/Terrain/TerrainLandformStroke.h"
#include "World/Terrain/TerrainPaintRuleStroke.h"
#include "World/Terrain/TerrainSplineStroke.h"
#include "World/Terrain/TerrainStore.h"

#include <cmath>

using namespace Lumina;

namespace
{
    constexpr int32 kRes        = 257;
    constexpr int32 kLayers     = 2;
    constexpr float kTolerance  = 2.0f / 65535.0f;

    TVector<float> MakeHills()
    {
        TVector<float> Heights(kRes * kRes);
        for (int32 Y = 0; Y < kRes; ++Y)
        {
            for (int32 X = 0; X < kRes; ++X)
            {
                Heights[Y * kRes + X] = 0.5f + 0.2f * std::sin((float)X * 0.07f) * std::cos((float)Y * 0.05f);
            }
        }
        return Heights;
    }

    TSharedPtr<FTerrainStore> MakeStore()
    {
        TVector<uint8> Weights(kRes * kRes * kLayers, 0);
        return FTerrainStore::CreateFromArrays(kRes, MakeHills(), Weights, kLayers);
    }

    FTerrainModifierGrid MakeGrid()
    {
        FTerrainModifierGrid Grid;
        Grid.Spacing    = 1.0f;
        Grid.MaxHeight  = 100.0f;
        Grid.Resolution = kRes;
        Grid.LayerCount = kLayers;
        return Grid;
    }

    TVector<FSplineSample> MakeLine(const FVector3& From, const FVector3& To)
    {
        constexpr int32 kCount = 96;
        TVector<FSplineSample> Samples(kCount);
        const float Length = Math::Length(To - From);
        for (int32 Index = 0; Index < kCount; ++Index)
        {
            const float Alpha = (float)Index / (float)(kCount - 1);
            Samples[Index].Position      = Math::Mix(From, To, Alpha);
            Samples[Index].DistanceAlong = Alpha * Length;
        }
        return Samples;
    }

    FTerrainSplineStroke MakeStroke(const TVector<FSplineSample>& Samples, ETerrainSplinePreset Preset, uint64 Hash, const FTerrainModifierGrid& Grid)
    {
        FTerrainSplineStroke Stroke;
        Stroke.Samples      = TSpan<const FSplineSample>(Samples.GetData(), (uint32)Samples.Num());
        Stroke.Shape.Preset = Preset;
        Stroke.Shape.ApplyPreset();
        Stroke.Hash         = Hash;
        EXPECT_TRUE(Stroke.ComputeRect(Grid));
        return Stroke;
    }

    struct FSnapshot
    {
        TVector<float>  Heights;
        TVector<uint64> Weights;

        explicit FSnapshot(const FTerrainStore& Store)
            : Heights(kRes * kRes)
            , Weights(kRes * kRes)
        {
            Store.ReadHeights(0, FIntVector2(0), FIntVector2(kRes), Heights.GetData());
            Store.ReadWeights(0, FIntVector2(0), FIntVector2(kRes), Weights.GetData());
        }

        void ExpectMatches(const FSnapshot& Other) const
        {
            for (int32 Index = 0; Index < kRes * kRes; ++Index)
            {
                ASSERT_NEAR(Heights[Index], Other.Heights[Index], kTolerance) << "sample " << Index % kRes << "," << Index / kRes;
                ASSERT_EQ(Weights[Index], Other.Weights[Index]) << "sample " << Index % kRes << "," << Index / kRes;
            }
        }

        float Height(int32 X, int32 Y) const { return Heights[Y * kRes + X]; }
    };

    bool UpdateLayer(FTerrainModifierLayer& Layer, FTerrainStore& Store, const FTerrainModifierGrid& Grid, TVector<FTerrainModifierStroke*> All)
    {
        FIntVector2 Min, Max;
        bool bWeights = false;
        return Layer.Update(Store, Grid, TSpan<FTerrainModifierStroke*>(All.GetData(), (uint32)All.Num()), Min, Max, bWeights);
    }

    bool UpdateLayer(FTerrainModifierLayer& Layer, FTerrainStore& Store, const FTerrainModifierGrid& Grid, TVector<FTerrainSplineStroke>& Strokes)
    {
        TVector<FTerrainModifierStroke*> All;
        for (FTerrainSplineStroke& Stroke : Strokes)
        {
            All.Add(&Stroke);
        }
        return UpdateLayer(Layer, Store, Grid, All);
    }

    FTerrainLandformStroke MakeLandform(ETerrainLandformPreset Preset, const FVector3& Center, float Radius, float Height, uint64 Hash, const FTerrainModifierGrid& Grid)
    {
        FTerrainLandformStroke Stroke;
        Stroke.Shape.Preset = Preset;
        Stroke.Shape.ApplyPreset();
        Stroke.Shape.Radius = Radius;
        Stroke.Shape.Height = Height;
        Stroke.Hash         = Hash;
        FMatrix4 Placement(1.0f);
        Placement[3] = FVector4(Center, 1.0f);
        EXPECT_TRUE(Stroke.Place(Placement, Grid));
        return Stroke;
    }
}

TEST(TerrainSpline, RoadLevelsTheGroundToTheSpline)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid  Grid  = MakeGrid();
    const TVector<FSplineSample> Line = MakeLine(FVector3(40.0f, 50.0f, 128.0f), FVector3(210.0f, 50.0f, 128.0f));

    FTerrainModifierLayer Layer;
    TVector<FTerrainSplineStroke> Strokes = { MakeStroke(Line, ETerrainSplinePreset::Road, 1, Grid) };
    Strokes[0].Shape.ChannelDepth = 0.0f;
    const FSnapshot Before(*Store);
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
    const FSnapshot After(*Store);

    for (int32 X = 60; X <= 190; X += 10)
    {
        EXPECT_NEAR(After.Height(X, 128), 0.5f, 1e-3f) << "bed at " << X;
        EXPECT_NEAR(After.Height(X, 131), 0.5f, 1e-3f) << "bed edge at " << X;
    }
    EXPECT_NEAR(After.Height(128, 128 + 40), Before.Height(128, 128 + 40), kTolerance);
}

TEST(TerrainSpline, CutNeverRaisesAndFillNeverLowers)
{
    const FTerrainModifierGrid Grid = MakeGrid();
    const TVector<FSplineSample> Line = MakeLine(FVector3(30.0f, 50.0f, 100.0f), FVector3(220.0f, 50.0f, 160.0f));

    for (const ETerrainSplineHeight Mode : { ETerrainSplineHeight::Cut, ETerrainSplineHeight::Fill })
    {
        TSharedPtr<FTerrainStore> Store = MakeStore();
        FTerrainModifierLayer Layer;
        TVector<FTerrainSplineStroke> Strokes = { MakeStroke(Line, ETerrainSplinePreset::Road, 1, Grid) };
        Strokes[0].Shape.HeightMode = Mode;
        const FSnapshot Before(*Store);
        ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
        const FSnapshot After(*Store);

        bool bMoved = false;
        for (int32 Index = 0; Index < kRes * kRes; ++Index)
        {
            const float Change = After.Heights[Index] - Before.Heights[Index];
            bMoved |= Math::Abs(Change) > 1e-3f;
            if (Mode == ETerrainSplineHeight::Cut)
            {
                ASSERT_LE(Change, kTolerance);
            }
            else
            {
                ASSERT_GE(Change, -kTolerance);
            }
        }
        EXPECT_TRUE(bMoved);
    }
}

TEST(TerrainSpline, UnchangedStrokesLeaveTheStoreAlone)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid  Grid  = MakeGrid();
    const TVector<FSplineSample> Line = MakeLine(FVector3(40.0f, 45.0f, 60.0f), FVector3(200.0f, 40.0f, 200.0f));

    FTerrainModifierLayer Layer;
    TVector<FTerrainSplineStroke> Strokes = { MakeStroke(Line, ETerrainSplinePreset::River, 7, Grid) };
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
    const FSnapshot Once(*Store);
    EXPECT_FALSE(UpdateLayer(Layer, *Store, Grid, Strokes));
    FSnapshot(*Store).ExpectMatches(Once);
}

TEST(TerrainSpline, RemovingASplineRestoresHeightsAndWeights)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid  Grid  = MakeGrid();
    const TVector<FSplineSample> Line = MakeLine(FVector3(40.0f, 45.0f, 60.0f), FVector3(200.0f, 40.0f, 200.0f));
    const FSnapshot Before(*Store);

    FTerrainModifierLayer Layer;
    TVector<FTerrainSplineStroke> Strokes = { MakeStroke(Line, ETerrainSplinePreset::River, 7, Grid) };
    Strokes[0].Shape.BedLayer  = 1;
    Strokes[0].Shape.BankLayer = 0;
    ASSERT_TRUE(Strokes[0].ComputeRect(Grid));
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));

    const FSnapshot Carved(*Store);
    EXPECT_LT(Carved.Height(120, 130), Before.Height(120, 130) - 0.01f);
    EXPECT_NE(Carved.Weights[130 * kRes + 120], 0u);

    Strokes.Empty();
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
    FSnapshot(*Store).ExpectMatches(Before);
    EXPECT_TRUE(Layer.IsEmpty());
}

TEST(TerrainSpline, MovingASplineMatchesCarvingItThereFirst)
{
    const FTerrainModifierGrid Grid = MakeGrid();
    const TVector<FSplineSample> First  = MakeLine(FVector3(40.0f, 45.0f, 60.0f), FVector3(200.0f, 40.0f, 200.0f));
    const TVector<FSplineSample> Second = MakeLine(FVector3(40.0f, 45.0f, 110.0f), FVector3(200.0f, 40.0f, 90.0f));

    TSharedPtr<FTerrainStore> Moved = MakeStore();
    FTerrainModifierLayer MovedLayer;
    TVector<FTerrainSplineStroke> Strokes = { MakeStroke(First, ETerrainSplinePreset::River, 1, Grid) };
    ASSERT_TRUE(UpdateLayer(MovedLayer, *Moved, Grid, Strokes));
    Strokes = { MakeStroke(Second, ETerrainSplinePreset::River, 2, Grid) };
    ASSERT_TRUE(UpdateLayer(MovedLayer, *Moved, Grid, Strokes));

    TSharedPtr<FTerrainStore> Direct = MakeStore();
    FTerrainModifierLayer DirectLayer;
    ASSERT_TRUE(UpdateLayer(DirectLayer, *Direct, Grid, Strokes));

    FSnapshot(*Moved).ExpectMatches(FSnapshot(*Direct));
}

TEST(TerrainSpline, HigherPriorityShapesWhatLowerLeft)
{
    const FTerrainModifierGrid Grid = MakeGrid();
    const TVector<FSplineSample> River = MakeLine(FVector3(128.0f, 40.0f, 30.0f), FVector3(128.0f, 40.0f, 220.0f));
    const TVector<FSplineSample> Road  = MakeLine(FVector3(30.0f, 55.0f, 128.0f), FVector3(220.0f, 55.0f, 128.0f));

    for (const bool bRoadGivenFirst : { true, false })
    {
        TSharedPtr<FTerrainStore> Store = MakeStore();
        FTerrainModifierLayer Layer;
        FTerrainSplineStroke RiverStroke = MakeStroke(River, ETerrainSplinePreset::River, 5, Grid);
        FTerrainSplineStroke RoadStroke  = MakeStroke(Road, ETerrainSplinePreset::Road, 3, Grid);
        RoadStroke.Shape.Priority     = 1;
        RoadStroke.Priority           = 1;
        RoadStroke.Shape.ChannelDepth = 0.0f;
        TVector<FTerrainSplineStroke> Strokes = bRoadGivenFirst ? TVector<FTerrainSplineStroke>{ RoadStroke, RiverStroke } : TVector<FTerrainSplineStroke>{ RiverStroke, RoadStroke };
        ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
        EXPECT_NEAR(FSnapshot(*Store).Height(128, 128), 0.55f, 1e-3f);
    }
}

TEST(TerrainSpline, LayerSurvivesSaveAndLoad)
{
    const FString Path = "TerrainSplineTests.modifiers";
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid  Grid  = MakeGrid();
    const TVector<FSplineSample> Line = MakeLine(FVector3(40.0f, 45.0f, 60.0f), FVector3(200.0f, 40.0f, 200.0f));
    const FSnapshot Before(*Store);

    TVector<FTerrainSplineStroke> Strokes = { MakeStroke(Line, ETerrainSplinePreset::River, 7, Grid) };
    Strokes[0].Shape.BedLayer = 1;
    ASSERT_TRUE(Strokes[0].ComputeRect(Grid));
    uint32 Stamp = 0;
    {
        FTerrainModifierLayer Layer;
        ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
        ASSERT_TRUE(Layer.Save(Path, Stamp));
        EXPECT_NE(Stamp, 0u);
    }
    const FSnapshot Carved(*Store);

    FTerrainModifierLayer Loaded;
    Loaded.Load(Path, kRes, Stamp);
    EXPECT_FALSE(Loaded.IsSealed());
    EXPECT_FALSE(Loaded.IsEmpty());
    EXPECT_FALSE(UpdateLayer(Loaded, *Store, Grid, Strokes));
    FSnapshot(*Store).ExpectMatches(Carved);

    Strokes.Empty();
    ASSERT_TRUE(UpdateLayer(Loaded, *Store, Grid, Strokes));
    FSnapshot(*Store).ExpectMatches(Before);

    ASSERT_TRUE(Loaded.Save(Path, Stamp));
    EXPECT_EQ(Stamp, 0u);
    EXPECT_FALSE(Filesystem::Exists(Path));
}

TEST(TerrainSpline, LayerSealsWhenItsRecordIsLost)
{
    const FString Path = "TerrainSplineSealTests.modifiers";
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid  Grid  = MakeGrid();
    const TVector<FSplineSample> Line = MakeLine(FVector3(40.0f, 45.0f, 60.0f), FVector3(200.0f, 40.0f, 200.0f));

    TVector<FTerrainSplineStroke> Strokes = { MakeStroke(Line, ETerrainSplinePreset::River, 7, Grid) };
    uint32 Stamp = 0;
    {
        FTerrainModifierLayer Layer;
        ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
        ASSERT_TRUE(Layer.Save(Path, Stamp));
    }
    const FSnapshot Carved(*Store);

    FTerrainModifierLayer Other;
    Other.Load(Path, kRes, Stamp + 2u);
    EXPECT_TRUE(Other.IsSealed());
    ASSERT_TRUE(Filesystem::RemoveFile(Path));

    FTerrainModifierLayer Lost;
    Lost.Load(Path, kRes, Stamp);
    EXPECT_TRUE(Lost.IsSealed());
    EXPECT_FALSE(UpdateLayer(Lost, *Store, Grid, Strokes));
    FSnapshot(*Store).ExpectMatches(Carved);

    uint32 Kept = Stamp;
    ASSERT_TRUE(Lost.Save(Path, Kept));
    EXPECT_EQ(Kept, Stamp);
    EXPECT_FALSE(Filesystem::Exists(Path));

    FTerrainModifierLayer Never;
    Never.Load(Path, kRes, 0u);
    EXPECT_FALSE(Never.IsSealed());
}

namespace
{
    void RaisePatch(FTerrainStore& Store, const FIntVector2& Min, const FIntVector2& Size, float Amount)
    {
        TVector<float> Heights(Size.x * Size.y);
        Store.ReadHeights(0, Min, Size, Heights.GetData());
        for (float& Height : Heights)
        {
            Height += Amount;
        }
        Store.WriteHeights(Min, Size, Heights.GetData());
    }

    void ExpectNear(const FSnapshot& A, const FSnapshot& B, float Tolerance)
    {
        for (int32 Index = 0; Index < kRes * kRes; ++Index)
        {
            ASSERT_NEAR(A.Heights[Index], B.Heights[Index], Tolerance) << "sample " << Index % kRes << "," << Index / kRes;
        }
    }
}

TEST(TerrainSpline, SculptUndoKeepsLaterModifierChanges)
{
    const FTerrainModifierGrid Grid = MakeGrid();
    const TVector<FSplineSample> River = MakeLine(FVector3(40.0f, 45.0f, 60.0f), FVector3(200.0f, 40.0f, 200.0f));
    const TVector<FSplineSample> Road  = MakeLine(FVector3(30.0f, 55.0f, 128.0f), FVector3(220.0f, 55.0f, 128.0f));
    const FIntVector2 PatchMin(100, 100);
    const FIntVector2 PatchSize(50, 50);
    constexpr float kDrift = 6.0f / 65535.0f;

    TSharedPtr<FTerrainStore> Store = MakeStore();
    FTerrainModifierLayer& Layer = Store->GetModifierLayer();
    TVector<FTerrainSplineStroke> Strokes = { MakeStroke(River, ETerrainSplinePreset::River, 1, Grid) };
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));

    Store->BeginEdit();
    RaisePatch(*Store, PatchMin, PatchSize, 0.04f);
    EXPECT_FALSE(UpdateLayer(Layer, *Store, Grid, Strokes));
    const FTerrainStore::FEdit Edit = Store->EndEdit();
    ASSERT_FALSE(Edit.Nodes.IsEmpty());
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));

    {
        TSharedPtr<FTerrainStore> Direct = MakeStore();
        RaisePatch(*Direct, PatchMin, PatchSize, 0.04f);
        ASSERT_TRUE(UpdateLayer(Direct->GetModifierLayer(), *Direct, Grid, Strokes));
        ExpectNear(FSnapshot(*Store), FSnapshot(*Direct), kDrift);
    }

    Strokes = { MakeStroke(Road, ETerrainSplinePreset::Road, 2, Grid) };
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));

    Store->ApplyEdit(Edit, true);
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
    {
        TSharedPtr<FTerrainStore> Direct = MakeStore();
        ASSERT_TRUE(UpdateLayer(Direct->GetModifierLayer(), *Direct, Grid, Strokes));
        ExpectNear(FSnapshot(*Store), FSnapshot(*Direct), kDrift);
    }

    Store->ApplyEdit(Edit, false);
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
    Strokes.Empty();
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, Strokes));
    {
        TSharedPtr<FTerrainStore> Direct = MakeStore();
        RaisePatch(*Direct, PatchMin, PatchSize, 0.04f);
        ExpectNear(FSnapshot(*Store), FSnapshot(*Direct), kDrift);
    }
}

TEST(TerrainLandform, MountainRisesAndComesBackOut)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Before(*Store);

    FTerrainModifierLayer Layer;
    FTerrainLandformStroke Mountain = MakeLandform(ETerrainLandformPreset::Mountain, FVector3(128.0f, 0.0f, 128.0f), 60.0f, 25.0f, 11, Grid);
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Mountain }));

    const FSnapshot Raised(*Store);
    EXPECT_GT(Raised.Height(128, 128), Before.Height(128, 128) + 0.05f);
    EXPECT_NEAR(Raised.Height(10, 10), Before.Height(10, 10), kTolerance);
    for (int32 Index = 0; Index < kRes * kRes; ++Index)
    {
        ASSERT_GE(Raised.Heights[Index], Before.Heights[Index] - kTolerance);
    }

    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, {}));
    FSnapshot(*Store).ExpectMatches(Before);
    EXPECT_TRUE(Layer.IsEmpty());
}

TEST(TerrainLandform, BlocksMatchOneWholeRect)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    FSnapshot Whole(*Store);

    FTerrainLandformStroke Mountain = MakeLandform(ETerrainLandformPreset::AlpinePeak, FVector3(120.0f, 0.0f, 136.0f), 90.0f, 28.0f, 12, Grid);
    Mountain.Shape.BaseLayer  = 0;
    Mountain.Shape.PeakLayer  = 1;
    Mountain.Shape.PeakStart  = 0.3f;
    Mountain.Shape.SlopeLayer = 1;
    Mountain.Shape.SlopeStart = 12.0f;
    FMatrix4 Placement(1.0f);
    Placement[3] = FVector4(120.0f, 0.0f, 136.0f, 1.0f);
    ASSERT_TRUE(Mountain.Place(Placement, Grid));
    ASSERT_TRUE(Mountain.bPaints);
    Mountain.Apply(Grid, FIntVector2(0), FIntVector2(kRes), Whole.Heights.GetData(), Whole.Weights.GetData());

    FTerrainModifierLayer Layer;
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Mountain }));
    const FSnapshot Blocks(*Store);
    Blocks.ExpectMatches(Whole);

    bool bPainted = false;
    for (const uint64 Packed : Blocks.Weights)
    {
        bPainted = bPainted || Packed != 0u;
    }
    EXPECT_TRUE(bPainted);
}

TEST(TerrainModifier, PaintingAHighLayerClearsEveryOther)
{
    uint64 Packed = (uint64(255u) << 8) | (uint64(120u) << 40);
    TerrainModifier::PaintLayer(Packed, 6, 1.0f);
    EXPECT_EQ(Packed, uint64(255u) << 48);
    TerrainModifier::PaintLayer(Packed, 0, 1.0f);
    EXPECT_EQ(Packed, 0u);
}

TEST(TerrainPaintRule, LayerMoveUndoPutsModifierPaintBack)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Bare(*Store);

    FTerrainPaintRuleStroke Rule;
    Rule.Rule.Layer      = 1;
    Rule.Rule.SlopeMin   = 35.0f;
    Rule.Rule.SlopeBlend = 4.0f;
    Rule.Hash            = 31;
    ASSERT_TRUE(Rule.Place(Grid));

    FTerrainModifierLayer& Layer = Store->GetModifierLayer();
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Rule }));
    const FSnapshot Painted(*Store);

    int32 Source[GTerrainMaxLayers];
    for (int32 Channel = 0; Channel < (int32)GTerrainMaxLayers; ++Channel)
    {
        Source[Channel] = Channel;
    }
    Source[1] = 2;
    Source[2] = 1;

    Store->BeginEdit();
    Store->RemapLayers(Source);
    const FTerrainStore::FEdit Edit = Store->EndEdit();
    ASSERT_FALSE(Edit.Nodes.IsEmpty());
    UpdateLayer(Layer, *Store, Grid, { &Rule });

    Store->ApplyEdit(Edit, true);
    UpdateLayer(Layer, *Store, Grid, { &Rule });
    FSnapshot(*Store).ExpectMatches(Painted);

    UpdateLayer(Layer, *Store, Grid, {});
    FSnapshot(*Store).ExpectMatches(Bare);

    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Rule }));
    Store->ApplyEdit(Edit, false);
    UpdateLayer(Layer, *Store, Grid, {});
    FSnapshot(*Store).ExpectMatches(Bare);
}

TEST(TerrainLandform, SealingAgainTakesBackWhatUnsealingLetIn)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Saved(*Store);

    FTerrainModifierLayer& Layer = Store->GetModifierLayer();
    FTerrainLandformStroke Mesa = MakeLandform(ETerrainLandformPreset::Mesa, FVector3(128.0f, 40.0f, 128.0f), 70.0f, 15.0f, 13, Grid);
    Layer.Seal();
    EXPECT_FALSE(UpdateLayer(Layer, *Store, Grid, { &Mesa }));
    FSnapshot(*Store).ExpectMatches(Saved);

    Layer.Unseal();
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Mesa }));

    Layer.RemoveAll(*Store);
    Layer.Seal();
    EXPECT_FALSE(UpdateLayer(Layer, *Store, Grid, { &Mesa }));
    FSnapshot(*Store).ExpectMatches(Saved);
    EXPECT_TRUE(Layer.IsEmpty());
}

TEST(TerrainLandform, RaiseLeavesHigherGroundAlone)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Before(*Store);

    FTerrainModifierLayer Layer;
    FTerrainLandformStroke Mesa = MakeLandform(ETerrainLandformPreset::Mesa, FVector3(128.0f, 40.0f, 128.0f), 70.0f, 15.0f, 13, Grid);
    Mesa.Shape.Blend = ETerrainLandformBlend::Raise;
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Mesa }));
    const FSnapshot After(*Store);

    bool bRaised = false;
    for (int32 Index = 0; Index < kRes * kRes; ++Index)
    {
        ASSERT_GE(After.Heights[Index], Before.Heights[Index] - kTolerance);
        ASSERT_LE(After.Heights[Index], Math::Max(Before.Heights[Index], 0.4f + 0.15f * 1.3f) + kTolerance);
        bRaised = bRaised || After.Heights[Index] > Before.Heights[Index] + 0.01f;
    }
    EXPECT_TRUE(bRaised);
}

TEST(TerrainLandform, SplinesCutThroughLandformsOfTheSamePriority)
{
    const FTerrainModifierGrid Grid = MakeGrid();
    const TVector<FSplineSample> Road = MakeLine(FVector3(30.0f, 55.0f, 128.0f), FVector3(220.0f, 55.0f, 128.0f));

    for (const bool bRoadGivenFirst : { true, false })
    {
        TSharedPtr<FTerrainStore> Store = MakeStore();
        FTerrainModifierLayer Layer;
        FTerrainLandformStroke Mountain   = MakeLandform(ETerrainLandformPreset::Mountain, FVector3(128.0f, 0.0f, 128.0f), 60.0f, 25.0f, 2, Grid);
        FTerrainSplineStroke   RoadStroke = MakeStroke(Road, ETerrainSplinePreset::Road, bRoadGivenFirst ? 1 : 3, Grid);
        RoadStroke.Shape.ChannelDepth = 0.0f;
        ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, bRoadGivenFirst ? TVector<FTerrainModifierStroke*>{ &RoadStroke, &Mountain } : TVector<FTerrainModifierStroke*>{ &Mountain, &RoadStroke }));
        EXPECT_NEAR(FSnapshot(*Store).Height(128, 128), 0.55f, 1e-3f);
    }
}

namespace
{
    FTerrainAreaStroke MakeArea(ETerrainAreaShape Shape, const FVector3& Center, const FVector2& Size, uint64 Hash, const FTerrainModifierGrid& Grid)
    {
        FTerrainAreaStroke Stroke;
        Stroke.Shape.Shape   = Shape;
        Stroke.Shape.Size    = Size;
        Stroke.Shape.Falloff = 10.0f;
        Stroke.Hash          = Hash;
        FMatrix4 Placement(1.0f);
        Placement[3] = FVector4(Center, 1.0f);
        EXPECT_TRUE(Stroke.Place(Placement, Grid));
        return Stroke;
    }

    uint32 LayerWeight(const FSnapshot& Snapshot, int32 X, int32 Y, int32 Layer)
    {
        return (Snapshot.Weights[Y * kRes + X] >> (8 * Layer)) & 0xFFu;
    }
}

TEST(TerrainArea, FlattensInsideAndLeavesTheRestAlone)
{
    const FTerrainModifierGrid Grid = MakeGrid();
    for (const ETerrainAreaShape Shape : { ETerrainAreaShape::Box, ETerrainAreaShape::Ellipse })
    {
        TSharedPtr<FTerrainStore> Store = MakeStore();
        const FSnapshot Before(*Store);

        FTerrainModifierLayer Layer;
        FTerrainAreaStroke Area = MakeArea(Shape, FVector3(128.0f, 62.0f, 128.0f), FVector2(60.0f, 40.0f), 21, Grid);
        ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Area }));

        const FSnapshot Flat(*Store);
        for (int32 X = 110; X <= 146; X += 6)
        {
            EXPECT_NEAR(Flat.Height(X, 128), 0.62f, kTolerance);
        }
        EXPECT_NEAR(Flat.Height(128, 128 + 40), Before.Height(128, 128 + 40), kTolerance);
        EXPECT_NEAR(Flat.Height(128 + 50, 128), Before.Height(128 + 50, 128), kTolerance);

        ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, {}));
        FSnapshot(*Store).ExpectMatches(Before);
    }
}

TEST(TerrainArea, SplineOutlineBoundsTheArea)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Before(*Store);

    const FVector3 Corners[] = { FVector3(90.0f, 0.0f, 90.0f), FVector3(170.0f, 0.0f, 90.0f), FVector3(128.0f, 0.0f, 170.0f), FVector3(90.0f, 0.0f, 90.0f) };
    TVector<FSplineSample> Outline;
    for (int32 Corner = 0; Corner < 3; ++Corner)
    {
        for (const FSplineSample& Sample : MakeLine(Corners[Corner], Corners[Corner + 1]))
        {
            Outline.Add(Sample);
        }
    }

    FTerrainModifierLayer Layer;
    FTerrainAreaStroke Area;
    Area.Shape.Shape   = ETerrainAreaShape::Spline;
    Area.Shape.Falloff = 4.0f;
    Area.Outline       = TSpan<const FSplineSample>(Outline.GetData(), (uint32)Outline.Num());
    Area.Hash          = 22;
    FMatrix4 Placement(1.0f);
    Placement[3] = FVector4(128.0f, 70.0f, 128.0f, 1.0f);
    ASSERT_TRUE(Area.Place(Placement, Grid));
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Area }));

    const FSnapshot Flat(*Store);
    EXPECT_NEAR(Flat.Height(128, 115), 0.70f, kTolerance);
    EXPECT_NEAR(Flat.Height(95, 160), Before.Height(95, 160), kTolerance);
    EXPECT_NEAR(Flat.Height(128, 70), Before.Height(128, 70), kTolerance);
}

TEST(TerrainPaintRule, PaintsSteepGroundAndFollowsLaterShaping)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Before(*Store);

    FTerrainPaintRuleStroke Rule;
    Rule.Rule.Layer      = 1;
    Rule.Rule.SlopeMin   = 35.0f;
    Rule.Rule.SlopeBlend = 4.0f;
    Rule.Hash            = 31;
    ASSERT_TRUE(Rule.Place(Grid));

    FTerrainModifierLayer Layer;
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Rule }));
    const FSnapshot Painted(*Store);

    int32 Steep = 0;
    int32 Level = 0;
    for (int32 Y = 2; Y < kRes - 2; ++Y)
    {
        for (int32 X = 2; X < kRes - 2; ++X)
        {
            const float RiseX = (Before.Height(X + 1, Y) - Before.Height(X - 1, Y)) * Grid.MaxHeight * 0.5f;
            const float RiseY = (Before.Height(X, Y + 1) - Before.Height(X, Y - 1)) * Grid.MaxHeight * 0.5f;
            const float Angle = Math::Degrees(std::atan(std::sqrt(RiseX * RiseX + RiseY * RiseY)));
            if (Angle > 45.0f)
            {
                EXPECT_EQ(LayerWeight(Painted, X, Y, 1), 255u) << X << "," << Y;
                ++Steep;
            }
            else if (Angle < 25.0f)
            {
                EXPECT_EQ(LayerWeight(Painted, X, Y, 1), 0u) << X << "," << Y;
                ++Level;
            }
        }
    }
    EXPECT_GT(Steep, 100);
    EXPECT_GT(Level, 100);

    FTerrainAreaStroke Area = MakeArea(ETerrainAreaShape::Box, FVector3(128.0f, 50.0f, 128.0f), FVector2(240.0f, 240.0f), 32, Grid);
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Rule, &Area }));
    const FSnapshot Leveled(*Store);
    for (int32 Y = 40; Y <= 216; Y += 8)
    {
        for (int32 X = 40; X <= 216; X += 8)
        {
            EXPECT_EQ(LayerWeight(Leveled, X, Y, 1), 0u) << X << "," << Y;
        }
    }

    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Rule }));
    FSnapshot(*Store).ExpectMatches(Painted);
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, {}));
    FSnapshot(*Store).ExpectMatches(Before);
}

TEST(TerrainLandform, RunsAlongASpline)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Before(*Store);
    const TVector<FSplineSample> Line = MakeLine(FVector3(50.0f, 0.0f, 128.0f), FVector3(206.0f, 0.0f, 128.0f));

    FTerrainLandformStroke Range;
    Range.Shape.Preset = ETerrainLandformPreset::Mountain;
    Range.Shape.ApplyPreset();
    Range.Shape.Radius = 30.0f;
    Range.Shape.Height = 25.0f;
    Range.Path         = TSpan<const FSplineSample>(Line.GetData(), (uint32)Line.Num());
    Range.Hash         = 41;
    ASSERT_TRUE(Range.Place(FMatrix4(1.0f), Grid));

    FTerrainModifierLayer Layer;
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Range }));
    const FSnapshot Raised(*Store);
    for (int32 X = 60; X <= 196; X += 17)
    {
        EXPECT_GT(Raised.Height(X, 128), Before.Height(X, 128) + 0.05f) << X;
    }
    EXPECT_NEAR(Raised.Height(128, 128 + 45), Before.Height(128, 128 + 45), kTolerance);
    EXPECT_NEAR(Raised.Height(128, 128 - 45), Before.Height(128, 128 - 45), kTolerance);

    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, {}));
    FSnapshot(*Store).ExpectMatches(Before);
}

TEST(TerrainLandform, StampSetsTheShape)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Before(*Store);

    FTerrainHeightImage Image;
    Image.Width  = 2;
    Image.Height = 2;
    Image.Heights = { 1.0f, 0.0f, 1.0f, 0.0f };
    EXPECT_NEAR(Image.Sample(0.5f, 0.5f), 0.5f, 1e-5f);

    FTerrainLandformStroke Stamped = MakeLandform(ETerrainLandformPreset::Hill, FVector3(128.0f, 0.0f, 128.0f), 50.0f, 20.0f, 51, Grid);
    Stamped.Stamp = &Image;
    FMatrix4 Placement(1.0f);
    Placement[3] = FVector4(128.0f, 0.0f, 128.0f, 1.0f);
    ASSERT_TRUE(Stamped.Place(Placement, Grid));

    FTerrainModifierLayer Layer;
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Stamped }));
    const FSnapshot Raised(*Store);
    EXPECT_GT(Raised.Height(128 - 20, 128), Before.Height(128 - 20, 128) + 0.05f);
    EXPECT_GT(Raised.Height(128 - 20, 128) - Before.Height(128 - 20, 128), Raised.Height(128 + 20, 128) - Before.Height(128 + 20, 128) + 0.03f);
}

#include "World/Subsystems/SplineSurfaceMesh.h"

TEST(SplineSurface, RibbonFollowsThePathFaceUp)
{
    const TVector<FSplineSample> Line = MakeLine(FVector3(10.0f, 5.0f, 20.0f), FVector3(110.0f, 9.0f, 20.0f));
    FSplineSurfaceShape Shape;
    Shape.Width   = 6.0f;
    Shape.Offset  = 0.5f;
    Shape.Columns = 3;
    Shape.bLevel  = true;

    FMatrix4 Placement(1.0f);
    Placement[3] = FVector4(10.0f, 5.0f, 20.0f, 1.0f);
    FSplineSurfaceMesh Mesh;
    SplineSurface::Build(Shape, TSpan<const FSplineSample>(Line.GetData(), (uint32)Line.Num()), Placement, {}, Mesh);

    ASSERT_EQ(Mesh.Positions.Num(), Line.Num() * 4);
    ASSERT_EQ(Mesh.Indices.Num(), (Line.Num() - 1) * 3 * 6);
    EXPECT_NEAR(Mesh.Positions[0].y, 0.5f, 1e-4f);
    EXPECT_NEAR(Math::Abs(Mesh.Positions[0].z), 3.0f, 1e-4f);
    EXPECT_NEAR(Mesh.Positions[Mesh.Positions.Num() - 1].y, 4.5f, 1e-3f);
    EXPECT_NEAR(Mesh.UVs[3].x, 1.0f, 1e-5f);

    for (int32 Index = 0; Index < Mesh.Indices.Num(); Index += 3)
    {
        const FVector3 A = Mesh.Positions[Mesh.Indices[Index]];
        const FVector3 B = Mesh.Positions[Mesh.Indices[Index + 1]];
        const FVector3 C = Mesh.Positions[Mesh.Indices[Index + 2]];
        ASSERT_GT(Math::Cross(B - A, C - A).y, 0.0f) << "triangle " << Index / 3;
    }

    Shape.bNeverClimbs = true;
    SplineSurface::Build(Shape, TSpan<const FSplineSample>(Line.GetData(), (uint32)Line.Num()), Placement, {}, Mesh);
    EXPECT_NEAR(Mesh.Positions[Mesh.Positions.Num() - 1].y, 0.5f, 1e-4f);
}

#include "World/Terrain/TerrainErosionStroke.h"

TEST(TerrainErosion, RainCutsSlopesAndRepeatsExactly)
{
    constexpr int32 kSide = 128;
    const auto MakeCone = []
    {
        TVector<float> Heights(kSide * kSide);
        for (int32 Y = 0; Y < kSide; ++Y)
        {
            for (int32 X = 0; X < kSide; ++X)
            {
                const float Distance = std::sqrt(float((X - 64) * (X - 64) + (Y - 64) * (Y - 64)));
                Heights[Y * kSide + X] = 0.1f + 0.6f * Math::Max(1.0f - Distance / 60.0f, 0.0f) + 0.004f * std::sin(float(X) * 0.9f) * std::cos(float(Y) * 0.7f);
            }
        }
        return Heights;
    };

    STerrainErosionComponent Settings;
    TVector<float> First = MakeCone();
    TerrainErosion::Simulate(Settings, kSide, kSide, 1.0f, 100.0f, float(kSide * kSide), First);
    TVector<float> Second = MakeCone();
    TerrainErosion::Simulate(Settings, kSide, kSide, 1.0f, 100.0f, float(kSide * kSide), Second);
    ASSERT_EQ(First.Num(), kSide * kSide);

    float Cut  = 0.0f;
    float Laid = 0.0f;
    for (int32 Index = 0; Index < First.Num(); ++Index)
    {
        ASSERT_EQ(First[Index], Second[Index]);
        ASSERT_TRUE(std::isfinite(First[Index]));
        Cut  += Math::Max(-First[Index], 0.0f);
        Laid += Math::Max(First[Index], 0.0f);
    }
    EXPECT_GT(Cut, 0.5f);
    EXPECT_GT(Laid, 0.1f);
    // Drops that run off the grid or dry up take their soil with them, so less is laid than was cut.
    EXPECT_LT(Laid, Cut * 1.05f);
}

TEST(TerrainErosion, FieldFadesOutAtTheBoxEdge)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Before(*Store);

    FTerrainErosionStroke Wear;
    Wear.Shape.Size    = FVector2(120.0f, 120.0f);
    Wear.Shape.Falloff = 20.0f;
    Wear.Hash          = 61;
    FMatrix4 Placement(1.0f);
    Placement[3] = FVector4(128.0f, 0.0f, 128.0f, 1.0f);
    ASSERT_TRUE(Wear.Place(Placement, Grid));

    TSharedPtr<FTerrainErosionField> Field = MakeShared<FTerrainErosionField>();
    Wear.SimulationRect(Field->Min, Field->Size, Field->Step);
    EXPECT_EQ(Field->Step, 1);
    Field->Delta.SetNum(Field->Width() * Field->Height());
    for (float& Change : Field->Delta)
    {
        Change = -0.05f;
    }
    Wear.Field = Field;

    FTerrainModifierLayer Layer;
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Wear }));
    const FSnapshot Worn(*Store);
    EXPECT_NEAR(Worn.Height(128, 128), Before.Height(128, 128) - 0.05f, kTolerance);
    EXPECT_NEAR(Worn.Height(68, 128), Before.Height(68, 128), kTolerance);
    EXPECT_NEAR(Worn.Height(128, 190), Before.Height(128, 190), kTolerance);
    EXPECT_LT(Worn.Height(78, 128), Before.Height(78, 128) - 0.005f);
    EXPECT_GT(Worn.Height(78, 128), Before.Height(78, 128) - 0.045f);

    TVector<float> Base(kRes * kRes);
    Layer.ReadBase(*Store, FIntVector2(0), FIntVector2(kRes), Base.GetData());
    for (int32 Index = 0; Index < kRes * kRes; ++Index)
    {
        ASSERT_NEAR(Base[Index], Before.Heights[Index], kTolerance);
    }
}

TEST(TerrainLandform, DraggingOneAmongOthersMatchesPlacingItThereFirst)
{
    const FTerrainModifierGrid Grid = MakeGrid();
    FTerrainLandformStroke Peak = MakeLandform(ETerrainLandformPreset::AlpinePeak, FVector3(150.0f, 0.0f, 120.0f), 70.0f, 30.0f, 1, Grid);
    FTerrainPaintRuleStroke Rule;
    Rule.Rule.Layer    = 1;
    Rule.Rule.SlopeMin = 35.0f;
    Rule.Hash          = 2;
    ASSERT_TRUE(Rule.Place(Grid));

    TSharedPtr<FTerrainStore> Dragged = MakeStore();
    FTerrainModifierLayer DraggedLayer;
    FTerrainLandformStroke Mesa;
    for (int32 Step = 0; Step < 40; ++Step)
    {
        Mesa = MakeLandform(ETerrainLandformPreset::Mesa, FVector3(60.0f + 3.0f * float(Step), 0.0f, 90.0f + float(Step % 7)), 45.0f, 12.0f, 100 + uint64(Step), Grid);
        ASSERT_TRUE(UpdateLayer(DraggedLayer, *Dragged, Grid, { &Peak, &Mesa, &Rule }));
    }

    TSharedPtr<FTerrainStore> Direct = MakeStore();
    FTerrainModifierLayer DirectLayer;
    ASSERT_TRUE(UpdateLayer(DirectLayer, *Direct, Grid, { &Peak, &Mesa, &Rule }));

    FSnapshot(*Dragged).ExpectMatches(FSnapshot(*Direct));
}

TEST(TerrainErosion, WearPastTheFloorComesBackOutAfterReworks)
{
    TSharedPtr<FTerrainStore> Store = MakeStore();
    const FTerrainModifierGrid Grid = MakeGrid();
    const FSnapshot Before(*Store);

    FTerrainErosionStroke Wear;
    Wear.Shape.Size = FVector2(120.0f, 120.0f);
    FMatrix4 Placement(1.0f);
    Placement[3] = FVector4(128.0f, 0.0f, 128.0f, 1.0f);
    ASSERT_TRUE(Wear.Place(Placement, Grid));
    TSharedPtr<FTerrainErosionField> Field = MakeShared<FTerrainErosionField>();
    Wear.SimulationRect(Field->Min, Field->Size, Field->Step);
    Field->Delta.SetNum(Field->Width() * Field->Height());
    for (float& Change : Field->Delta)
    {
        Change = -0.9f;
    }
    Wear.Field = Field;

    FTerrainModifierLayer Layer;
    for (uint64 Pass = 0; Pass < 4; ++Pass)
    {
        Wear.Hash = 70 + Pass;
        ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, { &Wear }));
        EXPECT_NEAR(FSnapshot(*Store).Height(128, 128), 0.0f, kTolerance);
    }
    ASSERT_TRUE(UpdateLayer(Layer, *Store, Grid, TVector<FTerrainModifierStroke*>()));
    FSnapshot(*Store).ExpectMatches(Before);
}
