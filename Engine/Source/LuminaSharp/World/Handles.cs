using System;

namespace Lumina
{
    // Handwritten ergonomics over the reflected STimerHandle, where zero names no timer.
    public partial struct STimerHandle : IEquatable<STimerHandle>
    {
        public bool IsValid => Id != 0;

        public bool Equals(STimerHandle Other) => Id == Other.Id;

        public override bool Equals(object? Obj) => Obj is STimerHandle Other && Equals(Other);

        public override int GetHashCode() => (int)Id;

        public static bool operator ==(STimerHandle Left, STimerHandle Right) => Left.Id == Right.Id;

        public static bool operator !=(STimerHandle Left, STimerHandle Right) => Left.Id != Right.Id;
    }

    // Handwritten ergonomics over the reflected STweenHandle, where zero names no tween.
    public partial struct STweenHandle : IEquatable<STweenHandle>
    {
        public bool IsValid => Id != 0;

        public bool Equals(STweenHandle Other) => Id == Other.Id;

        public override bool Equals(object? Obj) => Obj is STweenHandle Other && Equals(Other);

        public override int GetHashCode() => (int)Id;

        public static bool operator ==(STweenHandle Left, STweenHandle Right) => Left.Id == Right.Id;

        public static bool operator !=(STweenHandle Left, STweenHandle Right) => Left.Id != Right.Id;
    }

    // Handwritten ergonomics over the reflected SCameraShakeHandle, where zero names no shake.
    public partial struct SCameraShakeHandle : IEquatable<SCameraShakeHandle>
    {
        public bool IsValid => Id != 0;

        public bool Equals(SCameraShakeHandle Other) => Id == Other.Id;

        public override bool Equals(object? Obj) => Obj is SCameraShakeHandle Other && Equals(Other);

        public override int GetHashCode() => (int)Id;

        public static bool operator ==(SCameraShakeHandle Left, SCameraShakeHandle Right) => Left.Id == Right.Id;

        public static bool operator !=(SCameraShakeHandle Left, SCameraShakeHandle Right) => Left.Id != Right.Id;
    }
}

namespace Lumina.Physics
{
    // Handwritten ergonomics over the reflected SConstraintHandle, where zero names no constraint.
    public partial struct SConstraintHandle : IEquatable<SConstraintHandle>
    {
        public bool IsValid => Id != 0;

        public bool Equals(SConstraintHandle Other) => Id == Other.Id;

        public override bool Equals(object? Obj) => Obj is SConstraintHandle Other && Equals(Other);

        public override int GetHashCode() => (int)Id;

        public static bool operator ==(SConstraintHandle Left, SConstraintHandle Right) => Left.Id == Right.Id;

        public static bool operator !=(SConstraintHandle Left, SConstraintHandle Right) => Left.Id != Right.Id;
    }
}
