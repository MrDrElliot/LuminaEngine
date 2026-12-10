#include <gtest/gtest.h>

#include "Renderer/DebugDrawRenderer.h"
#include "TaskSystem/TaskSystem.h"

using namespace Lumina;

// Without a GPU every stream lives in its CPU spill, which is the path these tests read back.
namespace
{
    constexpr float kFrame = 1.0f / 60.0f;

    using FDebug = FDebugDrawRenderer;

    uint32 Drawn(const FDebug::FFrame& Frame, uint32 Stream)
    {
        return Frame.Streams[Stream].Count + Frame.Streams[Stream].SpillCount;
    }

    bool HasGeometry(const FDebug::FFrame& Frame)
    {
        for (const FDebug::FStreamRange& Range : Frame.Streams)
        {
            if (Range.Count + Range.SpillCount > 0)
            {
                return true;
            }
        }
        return false;
    }

    const FDebugShapeInstance& SpilledShape(const FDebug::FFrame& Frame, uint32 Stream, uint32 Index)
    {
        const uint64 Offset = Frame.Streams[Stream].SpillOffset + (uint64)Index * sizeof(FDebugShapeInstance);
        return *reinterpret_cast<const FDebugShapeInstance*>(Frame.Spill.GetData() + Offset);
    }

    FDebugShapeInstance MakeSphere(const FVector3& Center, float Radius)
    {
        FDebugShapeInstance Shape = {};
        Shape.Position  = Center;
        Shape.AxisX     = FVector3(Radius, 0.0f, 0.0f);
        Shape.AxisY     = FVector3(0.0f, Radius, 0.0f);
        Shape.AxisZ     = FVector3(0.0f, 0.0f, Radius);
        Shape.Color     = 0xffffffffu;
        Shape.Thickness = 1.0f;
        return Shape;
    }

    void DrawSphere(FDebug& Debug, const FVector3& Center, float Duration = 0.0f)
    {
        const FDebugShapeInstance Shape = MakeSphere(Center, 1.0f);
        if (FDebugShapeInstance* Out = Debug.AllocWire(EDebugWireShape::Sphere, FDebug::DepthTested, 1.0f))
        {
            *Out = Shape;
        }
        if (Duration > 0.0f)
        {
            Debug.Retain(FDebug::WireStream(EDebugWireShape::Sphere, FDebug::DepthTested, false), &Shape, 1, Duration);
        }
    }
}

TEST(DebugDrawRenderer, ShapesLandInTheirOwnStream)
{
    FDebug Debug;
    FDebug::FFrame Frame;

    Debug.BeginFrame();
    DrawSphere(Debug, FVector3(1.0f, 2.0f, 3.0f));
    if (FDebugShapeInstance* Out = Debug.AllocSolid(EDebugSolidShape::Box, EDebugFillMode::Opaque, 2))
    {
        Out[0] = MakeSphere(FVector3(0.0f), 1.0f);
        Out[1] = MakeSphere(FVector3(0.0f), 1.0f);
    }
    Debug.Line(FVector3(0.0f), FVector3(1.0f), FVector4(1.0f), FDebug::XRay);
    Debug.Snapshot(kFrame, Frame);

    const uint32 SphereStream = FDebug::WireStream(EDebugWireShape::Sphere, FDebug::DepthTested, false);
    EXPECT_EQ(Drawn(Frame, SphereStream), 1u);
    EXPECT_EQ(SpilledShape(Frame, SphereStream, 0).Position, FVector3(1.0f, 2.0f, 3.0f));
    EXPECT_EQ(Drawn(Frame, FDebug::SolidStream(EDebugSolidShape::Box, EDebugFillMode::Opaque)), 2u);
    EXPECT_EQ(Drawn(Frame, FDebug::LineStream(FDebug::XRay)), 1u);
    EXPECT_EQ(Drawn(Frame, FDebug::LineStream(FDebug::DepthTested)), 0u);
    EXPECT_EQ(Drawn(Frame, FDebug::WireStream(EDebugWireShape::Sphere, FDebug::DepthTested, true)), 0u);
    EXPECT_TRUE(HasGeometry(Frame));
}

TEST(DebugDrawRenderer, ThickWiresUseTheirOwnStream)
{
    FDebug Debug;
    FDebug::FFrame Frame;

    Debug.BeginFrame();
    (void)Debug.AllocWire(EDebugWireShape::Box, FDebug::XRay, 3.0f);
    (void)Debug.AllocWire(EDebugWireShape::Box, FDebug::XRay, 1.0f);
    Debug.Snapshot(kFrame, Frame);

    EXPECT_EQ(Drawn(Frame, FDebug::WireStream(EDebugWireShape::Box, FDebug::XRay, true)), 1u);
    EXPECT_EQ(Drawn(Frame, FDebug::WireStream(EDebugWireShape::Box, FDebug::XRay, false)), 1u);
}

TEST(DebugDrawRenderer, OneFrameDrawsDoNotCarryOver)
{
    FDebug Debug;
    FDebug::FFrame Frame;

    Debug.BeginFrame();
    DrawSphere(Debug, FVector3(0.0f));
    Debug.Snapshot(kFrame, Frame);
    EXPECT_TRUE(HasGeometry(Frame));

    Debug.BeginFrame();
    Debug.Snapshot(kFrame, Frame);
    EXPECT_FALSE(HasGeometry(Frame));
}

TEST(DebugDrawRenderer, RetainedShapesDrawUntilTheirDurationPasses)
{
    FDebug Debug;
    FDebug::FFrame Frame;
    const uint32 Stream = FDebug::WireStream(EDebugWireShape::Sphere, FDebug::DepthTested, false);

    Debug.BeginFrame();
    DrawSphere(Debug, FVector3(5.0f, 0.0f, 0.0f), 0.1f);
    Debug.Snapshot(0.04f, Frame);
    EXPECT_EQ(Drawn(Frame, Stream), 1u);

    Debug.BeginFrame();
    Debug.Snapshot(0.04f, Frame);
    ASSERT_EQ(Drawn(Frame, Stream), 1u);
    EXPECT_EQ(SpilledShape(Frame, Stream, 0).Position, FVector3(5.0f, 0.0f, 0.0f));

    Debug.BeginFrame();
    Debug.Snapshot(0.04f, Frame);
    EXPECT_EQ(Drawn(Frame, Stream), 1u);

    Debug.BeginFrame();
    Debug.Snapshot(0.04f, Frame);
    EXPECT_EQ(Drawn(Frame, Stream), 0u);
}

TEST(DebugDrawRenderer, ClosedFrameDropsWhatWasDrawn)
{
    FDebug Debug;
    FDebug::FFrame Frame;

    Debug.BeginFrame();
    DrawSphere(Debug, FVector3(0.0f));
    Debug.AddText(FDebugTextLine{ .Text = "Gone" }, 0.0f);
    Debug.CloseFrame();

    Debug.BeginFrame();
    Debug.Snapshot(kFrame, Frame);
    EXPECT_FALSE(HasGeometry(Frame));
    EXPECT_TRUE(Frame.Text.IsEmpty());
}

TEST(DebugDrawRenderer, TextKeepsItsSettingsAndDuration)
{
    FDebug Debug;
    FDebug::FFrame Frame;

    Debug.BeginFrame();
    Debug.AddText(FDebugTextLine{ .Text = "Once" }, 0.0f);
    Debug.AddText(FDebugTextLine{ .Text = "Kept", .Location = FVector3(1.0f), .Scale = 2.0f, .bBackground = true }, 0.05f);
    Debug.Snapshot(0.02f, Frame);
    ASSERT_EQ(Frame.Text.Num(), 2);

    Debug.BeginFrame();
    Debug.Snapshot(0.02f, Frame);
    ASSERT_EQ(Frame.Text.Num(), 1);
    EXPECT_EQ(Frame.Text[0].Text, FString("Kept"));
    EXPECT_TRUE(Frame.Text[0].bBackground);
    EXPECT_FLOAT_EQ(Frame.Text[0].Scale, 2.0f);
    ASSERT_TRUE(Frame.Text[0].Location.IsSet());

    Debug.BeginFrame();
    Debug.Snapshot(0.02f, Frame);
    EXPECT_EQ(Frame.Text.Num(), 1);

    Debug.BeginFrame();
    Debug.Snapshot(0.02f, Frame);
    EXPECT_TRUE(Frame.Text.IsEmpty());
}

TEST(DebugDrawRenderer, EveryThreadsDrawsArrive)
{
    FDebug Debug;
    FDebug::FFrame Frame;
    constexpr uint32 Count = 20000;

    Debug.BeginFrame();
    Jobs::ParallelFor(Count, [&](uint32 Index)
    {
        DrawSphere(Debug, FVector3((float)Index, 0.0f, 0.0f));
        if (Index % 100 == 0)
        {
            Debug.AddText(FDebugTextLine{ .Text = "Label" }, 0.0f);
        }
    });
    Debug.Snapshot(kFrame, Frame);

    const uint32 Stream = FDebug::WireStream(EDebugWireShape::Sphere, FDebug::DepthTested, false);
    ASSERT_EQ(Drawn(Frame, Stream), Count);
    EXPECT_EQ(Frame.Text.Num(), (int32)(Count / 100));

    TVector<uint8> Seen;
    Seen.Init(0, Count);
    for (uint32 Index = 0; Index < Count; ++Index)
    {
        const uint32 Which = (uint32)SpilledShape(Frame, Stream, Index).Position.x;
        ASSERT_LT(Which, Count);
        Seen[Which]++;
    }
    for (uint32 Index = 0; Index < Count; ++Index)
    {
        ASSERT_EQ(Seen[Index], 1) << "sphere " << Index;
    }
}
