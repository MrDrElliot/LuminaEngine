namespace Lumina;

// Factories that fill every field, since a zeroed SDebugShape has no color, thickness or rotation and draws nothing.
public partial struct SDebugShape
{
    private static SDebugShape Make(EDebugShape Shape, FVector3 Position, FVector3 Vector, FVector4 Color, float Size = 0.0f) => new()
    {
        Shape = Shape,
        FillMode = EDebugFillMode.Translucent,
        bDepthTest = true,
        Position = Position,
        Vector = Vector,
        Rotation = FQuat.Identity,
        Color = Color,
        Size = Size,
        HeadSize = 0.2f,
        Thickness = 1.0f,
    };

    public static SDebugShape Line(FVector3 Start, FVector3 End, FVector4 Color) => Make(EDebugShape.Line, Start, End, Color);

    public static SDebugShape Arrow(FVector3 Start, FVector3 End, FVector4 Color, float HeadSize = 0.2f) => Make(EDebugShape.Arrow, Start, End, Color) with { HeadSize = HeadSize };

    public static SDebugShape Box(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, FVector4 Color) => Make(EDebugShape.Box, Center, HalfExtents, Color) with { Rotation = Rotation };

    public static SDebugShape Sphere(FVector3 Center, float Radius, FVector4 Color) => Make(EDebugShape.Sphere, Center, default, Color, Radius);

    public static SDebugShape Circle(FVector3 Center, FVector3 Normal, float Radius, FVector4 Color) => Make(EDebugShape.Circle, Center, Normal, Color, Radius);

    public static SDebugShape Arc(FVector3 Center, FVector3 Normal, float Radius, float StartAngle, float SweepAngle, FVector4 Color)
        => Make(EDebugShape.Arc, Center, Normal, Color, Radius) with { Angle = StartAngle, Sweep = SweepAngle };

    public static SDebugShape Cylinder(FVector3 Start, FVector3 End, float Radius, FVector4 Color) => Make(EDebugShape.Cylinder, Start, End, Color, Radius);

    public static SDebugShape Cone(FVector3 Apex, FVector3 Direction, float AngleRadians, float Length, FVector4 Color)
        => Make(EDebugShape.Cone, Apex, Direction, Color, Length) with { Angle = AngleRadians };

    public static SDebugShape Capsule(FVector3 Start, FVector3 End, float Radius, FVector4 Color) => Make(EDebugShape.Capsule, Start, End, Color, Radius);

    public static SDebugShape Point(FVector3 Position, float Size, FVector4 Color) => Make(EDebugShape.Point, Position, default, Color, Size);

    public static SDebugShape Axes(FVector3 Origin, FQuat Rotation, float Length) => Make(EDebugShape.Axes, Origin, default, new FVector4(1.0f, 1.0f, 1.0f, 1.0f), Length) with { Rotation = Rotation };

    public static SDebugShape SolidBox(FVector3 Center, FVector3 HalfExtents, FQuat Rotation, FVector4 Color) => Make(EDebugShape.SolidBox, Center, HalfExtents, Color) with { Rotation = Rotation };

    public static SDebugShape SolidSphere(FVector3 Center, float Radius, FVector4 Color) => Make(EDebugShape.SolidSphere, Center, default, Color, Radius);

    public static SDebugShape SolidCylinder(FVector3 Start, FVector3 End, float Radius, FVector4 Color) => Make(EDebugShape.SolidCylinder, Start, End, Color, Radius);

    public static SDebugShape SolidCone(FVector3 Apex, FVector3 Direction, float AngleRadians, float Length, FVector4 Color)
        => Make(EDebugShape.SolidCone, Apex, Direction, Color, Length) with { Angle = AngleRadians };

    public static SDebugShape SolidCapsule(FVector3 Start, FVector3 End, float Radius, FVector4 Color) => Make(EDebugShape.SolidCapsule, Start, End, Color, Radius);

    public static SDebugShape SolidCircle(FVector3 Center, FVector3 Normal, float Radius, FVector4 Color) => Make(EDebugShape.SolidCircle, Center, Normal, Color, Radius);

    public static SDebugShape SolidArc(FVector3 Center, FVector3 Normal, float Radius, float StartAngle, float SweepAngle, FVector4 Color)
        => Make(EDebugShape.SolidArc, Center, Normal, Color, Radius) with { Angle = StartAngle, Sweep = SweepAngle };

    public static SDebugShape SolidArrow(FVector3 Start, FVector3 End, FVector4 Color, float HeadSize = 0.2f) => Make(EDebugShape.SolidArrow, Start, End, Color) with { HeadSize = HeadSize };

    public SDebugShape WithThickness(float Pixels) => this with { Thickness = Pixels };

    public SDebugShape WithDuration(float Seconds) => this with { Duration = Seconds };

    public SDebugShape WithFill(EDebugFillMode Mode) => this with { FillMode = Mode };

    // Drawn over the scene rather than hidden by it.
    public SDebugShape OnTop() => this with { bDepthTest = false };
}
