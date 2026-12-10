using Lumina;

namespace LuminaSharp;

/// <summary>
/// Immediate-mode debug drawing for the current world (Dev/Debug only). State-driven like s&amp;box's Gizmo:
/// set <see cref="Color"/> / <see cref="Thickness"/> / <see cref="Duration"/> once, then draw. Forwards to the World debug drawing. Duration &lt;= 0 draws for one frame.
/// </summary>
public static class Gizmo
{
    public static Color Color = LuminaSharp.Color.White;
    public static float Thickness = 1.0f;
    public static float Duration = 0.0f;
    public static bool DepthTest = true;
    public static EDebugFillMode FillMode = EDebugFillMode.Translucent;

    // Lines between one batch of points, sent to the engine in chunks this size.
    private const int PolylineChunk = 256;

    public static void Line(FVector3 Start, FVector3 End)
        => Engine.World.Debug.DrawLine(Start, End, Color, Thickness, Duration, DepthTest);

    public static void Line(FVector3 Start, FVector3 End, Color Color)
        => Engine.World.Debug.DrawLine(Start, End, Color, Thickness, Duration, DepthTest);

    public static void Polyline(System.ReadOnlySpan<FVector3> Points, bool Closed = false)
    {
        int Count = Closed && Points.Length > 2 ? Points.Length : Points.Length - 1;
        if (Count <= 0)
        {
            return;
        }

        System.Span<SDebugShape> Chunk = stackalloc SDebugShape[System.Math.Min(Count, PolylineChunk)];
        CDebugSubsystem Debug = Engine.World.Debug;
        for (int First = 0; First < Count; First += Chunk.Length)
        {
            int Size = System.Math.Min(Chunk.Length, Count - First);
            for (int Index = 0; Index < Size; ++Index)
            {
                int Segment = First + Index;
                Chunk[Index] = Styled(SDebugShape.Line(Points[Segment], Points[(Segment + 1) % Points.Length], Color));
            }
            Debug.DrawShapes(Chunk[..Size]);
        }
    }

    public static void Sphere(FVector3 Center, float Radius)
        => Engine.World.Debug.DrawSphere(Center, Radius, Color, Thickness, Duration, DepthTest);

    public static void Box(FVector3 Center, FVector3 HalfExtents)
        => Engine.World.Debug.DrawBox(Center, HalfExtents, FQuat.Identity, Color, Thickness, Duration, DepthTest);

    public static void Box(FVector3 Center, FVector3 HalfExtents, FQuat Rotation)
        => Engine.World.Debug.DrawBox(Center, HalfExtents, Rotation, Color, Thickness, Duration, DepthTest);

    public static void BoxCorners(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, float CornerFraction = 0.25f)
        => Engine.World.Debug.DrawBoxCorners(Center, HalfExtents, Rotation, Color, CornerFraction, Thickness, Duration, DepthTest);

    public static void Capsule(FVector3 Start, FVector3 End, float Radius)
        => Engine.World.Debug.DrawCapsule(Start, End, Radius, Color, Thickness, Duration, DepthTest);

    public static void Cone(FVector3 Apex, FVector3 Direction, float AngleRadians, float Length)
        => Engine.World.Debug.DrawCone(Apex, Direction, AngleRadians, Length, Color, Thickness, Duration, DepthTest);

    public static void Arrow(FVector3 Start, FVector3 Direction, float Length, float HeadSize = 0.2f)
        => Engine.World.Debug.DrawArrow(Start, Direction, Length, Color, HeadSize, Thickness, Duration, DepthTest);

    public static void ArrowTo(FVector3 Start, FVector3 End, float HeadSize = 0.2f)
        => Engine.World.Debug.DrawArrowBetween(Start, End, Color, HeadSize, Thickness, Duration, DepthTest);

    public static void Circle(FVector3 Center, FVector3 Normal, float Radius)
        => Engine.World.Debug.DrawCircle(Center, Normal, Radius, Color, Thickness, Duration, DepthTest);

    public static void Arc(FVector3 Center, FVector3 Normal, float Radius, float StartAngle, float SweepAngle)
        => Engine.World.Debug.DrawArc(Center, Normal, Radius, StartAngle, SweepAngle, Color, Thickness, Duration, DepthTest);

    public static void Cylinder(FVector3 Start, FVector3 End, float Radius)
        => Engine.World.Debug.DrawCylinder(Start, End, Radius, Color, Thickness, Duration, DepthTest);

    public static void Axes(FVector3 Origin, FQuat Rotation, float Length)
        => Engine.World.Debug.DrawAxes(Origin, Rotation, Length, Thickness, Duration, DepthTest);

    public static void Point(FVector3 Position, float Size)
        => Engine.World.Debug.DrawPoint(Position, Size, Color, Thickness, Duration, DepthTest);

    // CellCount cells across each side, lying in the plane whose up is Rotation's Y.
    public static void Grid(FVector3 Center, FQuat Rotation, float CellSize, int CellCount)
        => Engine.World.Debug.DrawGrid(Center, Rotation, CellSize, CellCount, Color, Thickness, Duration, DepthTest);

    public static void Plane(FVector3 Point, FVector3 Normal, float HalfSize)
        => Engine.World.Debug.DrawPlane(Point, Normal, HalfSize, Color, Thickness, Duration, DepthTest);

    // An arrow covering one second of travel, labeled with the speed.
    public static void Velocity(FVector3 Position, FVector3 Velocity, bool Label = true)
        => Engine.World.Debug.DrawVelocity(Position, Velocity, Color, Label, System.MathF.Max(Thickness, 2.0f), Duration, DepthTest);

    public static void Entity(FEntity Target, EDebugEntityParts Parts = EDebugEntityParts.Axes | EDebugEntityParts.Name)
        => Engine.World.Debug.DrawEntity(Target, Parts, Color, Duration);

    // Every shape in one engine call, the fast path for drawing thousands a frame.
    public static void Shapes(System.ReadOnlySpan<SDebugShape> Batch)
        => Engine.World.Debug.DrawShapes(Batch);

    public static void SolidTriangles(System.ReadOnlySpan<SDebugDrawVertex> Vertices)
        => Engine.World.Debug.DrawSolidTriangles(Vertices, FillMode, Duration);

    public static void SolidTriangle(FVector3 A, FVector3 B, FVector3 C)
        => Engine.World.Debug.DrawSolidTriangle(A, B, C, Color, FillMode, Duration);

    public static void SolidQuad(FVector3 A, FVector3 B, FVector3 C, FVector3 D)
        => Engine.World.Debug.DrawSolidQuad(A, B, C, D, Color, FillMode, Duration);

    public static void SolidBox(FVector3 Center, FVector3 HalfExtents, FQuat Rotation)
        => Engine.World.Debug.DrawSolidBox(Center, HalfExtents, Rotation, Color, FillMode, Duration);

    public static void SolidSphere(FVector3 Center, float Radius)
        => Engine.World.Debug.DrawSolidSphere(Center, Radius, Color, FillMode, Duration);

    public static void SolidCylinder(FVector3 Start, FVector3 End, float Radius)
        => Engine.World.Debug.DrawSolidCylinder(Start, End, Radius, Color, FillMode, Duration);

    public static void SolidCone(FVector3 Apex, FVector3 Direction, float AngleRadians, float Length)
        => Engine.World.Debug.DrawSolidCone(Apex, Direction, AngleRadians, Length, Color, FillMode, Duration);

    public static void SolidCapsule(FVector3 Start, FVector3 End, float Radius)
        => Engine.World.Debug.DrawSolidCapsule(Start, End, Radius, Color, FillMode, Duration);

    public static void SolidCircle(FVector3 Center, FVector3 Normal, float Radius)
        => Engine.World.Debug.DrawSolidCircle(Center, Normal, Radius, Color, FillMode, Duration);

    public static void SolidArc(FVector3 Center, FVector3 Normal, float Radius, float StartAngle, float SweepAngle)
        => Engine.World.Debug.DrawSolidArc(Center, Normal, Radius, StartAngle, SweepAngle, Color, FillMode, Duration);

    public static void SolidArrow(FVector3 Start, FVector3 Direction, float Length, float HeadSize = 0.2f)
        => Engine.World.Debug.DrawSolidArrow(Start, Direction, Length, Color, HeadSize, FillMode, Duration);

    /// <summary>Screen-space text for this frame (stacked top-left).</summary>
    public static void Text(string Message)
        => Engine.World.Debug.DrawText(Message, Color, Duration);

    // Centered where Location lands on screen, shrinking with distance and multiplied by Scale; Background puts a dark panel behind it.
    public static void Text(string Message, FVector3 Location, float Scale = 1.0f, bool Background = false)
        => Engine.World.Debug.DrawWorldText(Message, Location, Color, Scale, Background, Duration);

    private static SDebugShape Styled(SDebugShape Shape)
        => Shape with { Thickness = Thickness, Duration = Duration, bDepthTest = DepthTest, FillMode = FillMode };
}
