using System.Runtime.InteropServices;

namespace Lumina;

// Native VTransform is NoCSharp: its three VFloat4 make 48 bytes, which the pad fields below reproduce.
[StructLayout(LayoutKind.Sequential)]
[LuminaSharp.NativeLayout("FTransform")]
public struct FTransform
{
    public FVector3 Location;   // @0
    private float Pad0;         // @12 (VFloat4 Location's unused w lane)
    public FQuat Rotation;      // @16
    public FVector3 Scale;      // @32
    private float Pad1;         // @44 (VFloat4 Scale's unused w lane)

    public FTransform(FVector3 Location, FQuat Rotation, FVector3 Scale)
    {
        this.Location = Location;
        Pad0 = 0.0f;
        this.Rotation = Rotation;
        this.Scale = Scale;
        Pad1 = 0.0f;
    }

    public static FTransform Identity => new(FVector3.Zero, FQuat.Identity, FVector3.One);

    public readonly FVector3 GetForward() => Rotation * FVector3.Forward;
    public readonly FVector3 GetRight() => Rotation * FVector3.Right;
    public readonly FVector3 GetUp() => Rotation * FVector3.Up;
    public readonly float GetMaxScale() => Scale.MaxComponent;
    public readonly FMatrix4 GetMatrix() => FMatrix4.TRS(Location, Rotation, Scale);

    // Scale, then rotate, then translate, the same order operator * composes in.
    public readonly FVector3 TransformPosition(FVector3 Point) => Rotation * (Scale * Point) + Location;
    public readonly FVector3 TransformVector(FVector3 Vector) => Rotation * (Scale * Vector);
    public readonly FVector3 TransformDirection(FVector3 Direction) => Rotation * Direction;
    public readonly FQuat TransformRotation(FQuat LocalRotation) => Rotation * LocalRotation;
    public readonly FVector3 InverseTransformPosition(FVector3 Point) => Rotation.Conjugate() * (Point - Location) / Scale;
    public readonly FVector3 InverseTransformVector(FVector3 Vector) => Rotation.Conjugate() * Vector / Scale;
    public readonly FVector3 InverseTransformDirection(FVector3 Direction) => Rotation.Conjugate() * Direction;
    public readonly FQuat InverseTransformRotation(FQuat WorldRotation) => (Rotation.Conjugate() * WorldRotation).Normalized();

    // This transform in Parent's space, exact under non-uniform parent scale where Parent.Inverse() * this is not.
    public readonly FTransform GetRelativeTo(FTransform Parent)
    {
        FQuat ToParent = Parent.Rotation.Conjugate();
        return new FTransform(ToParent * (Location - Parent.Location) / Parent.Scale, (ToParent * Rotation).Normalized(), Scale / Parent.Scale);
    }

    public readonly FTransform Inverse()
    {
        FVector3 InvScale = FVector3.One / Scale;
        FQuat InvRotation = Rotation.Conjugate();
        return new FTransform(InvRotation * (InvScale * -Location), InvRotation, InvScale);
    }

    public static FTransform operator *(FTransform A, FTransform B)
        => new(A.Rotation * (A.Scale * B.Location) + A.Location, A.Rotation * B.Rotation, A.Scale * B.Scale);

    // Each part blended on its own, the rotation along the shorter arc.
    public static FTransform Blend(FTransform From, FTransform To, float Alpha)
        => new(FVector3.Lerp(From.Location, To.Location, Alpha), FQuat.Slerp(From.Rotation, To.Rotation, Alpha), FVector3.Lerp(From.Scale, To.Scale, Alpha));
}
