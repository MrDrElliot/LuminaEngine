#pragma once

#include "Core/Math/Math.h"
#include "Core/Math/Transform.h"
#include "World/Entity/EntityUtils.h"
#include "TransformComponent.generated.h"

namespace Lumina
{
    // Bevy's GlobalTransform, the world pose PropagateTransforms computes from the hierarchy. Nothing else writes it, so a reader asking what moved watches this pool.
    REFLECT(Component, HideInComponentList, HideInDetails, ScriptFastCalls)
    struct RUNTIME_API SGlobalTransformComponent
    {
        GENERATED_BODY()

        static constexpr bool AlwaysTrackChanges = true;

        // ECS::Utils::ComputeWorldTransform reads the ancestors too, so a query filter never proves two transform users apart.
        static constexpr bool ReachesOtherEntities = true;

        // Recomputed from STransformComponent and the hierarchy, so saves, prefabs and their override diffs leave it out.
        static constexpr bool Derived = true;

        NODISCARD FORCEINLINE const FTransform& Get() const { return Transform; }

        FUNCTION()
        FVector3 GetLocation() const { return Transform.GetLocation(); }

        FUNCTION()
        FQuat GetRotation() const { return Transform.GetRotation(); }

        FUNCTION()
        FVector3 GetScale() const { return Transform.GetScale(); }

        // Composed on demand, since a stored matrix would add 64 bytes to every row every pass strides.
        FUNCTION()
        FMatrix4 GetMatrix() const { return Transform.GetMatrix(); }

        FUNCTION()
        FVector3 GetForward() const { return Transform.GetForward(); }

        FUNCTION()
        FVector3 GetRight() const { return Transform.GetRight(); }

        FUNCTION()
        FVector3 GetUp() const { return Transform.GetUp(); }

        // The largest world scale axis, which is what physics sizes a sphere, capsule or cylinder by.
        FUNCTION()
        float GetMaxScale() const
        {
            const FVector3 S = Transform.GetScale();
            return Math::Max(S.x, Math::Max(S.y, S.z));
        }

        FUNCTION()
        FVector3 TransformPosition(const FVector3& LocalPoint) const { return Transform.TransformPosition(LocalPoint); }

        FUNCTION()
        FVector3 TransformVector(const FVector3& LocalVector) const { return Transform.TransformVector(LocalVector); }

        FUNCTION()
        FVector3 TransformDirection(const FVector3& LocalDirection) const { return Transform.TransformDirection(LocalDirection); }

        FUNCTION()
        FQuat TransformRotation(const FQuat& LocalRotation) const { return Transform.TransformRotation(LocalRotation); }

        FUNCTION()
        FVector3 InverseTransformPosition(const FVector3& WorldPoint) const { return Transform.InverseTransformPosition(WorldPoint); }

        FUNCTION()
        FVector3 InverseTransformVector(const FVector3& WorldVector) const { return Transform.InverseTransformVector(WorldVector); }

        FUNCTION()
        FVector3 InverseTransformDirection(const FVector3& WorldDirection) const { return Transform.InverseTransformDirection(WorldDirection); }

        FUNCTION()
        FQuat InverseTransformRotation(const FQuat& WorldRotation) const { return Transform.InverseTransformRotation(WorldRotation); }

        PROPERTY()
        FTransform Transform;
    };

    // Bevy's Transform, the pose relative to the parent that gameplay writes. Mutable access is the change, so a reader asks for ECS::Read<STransformComponent>.
    REFLECT(Component, HideInComponentList, ScriptFastCalls)
    struct RUNTIME_API STransformComponent
    {
        GENERATED_BODY()

        // Every renderer, physics and navigation sync asks which transforms changed since it last looked.
        static constexpr bool AlwaysTrackChanges = true;

        static constexpr bool ReachesOtherEntities = true;

        using Requires = ECS::TRequires<SGlobalTransformComponent>;

        STransformComponent() = default;
        explicit STransformComponent(const FTransform& InTransform)
            : LocalTransform(InTransform)
        {}

        FUNCTION()
        FVector3 GetLocalLocation() const { return LocalTransform.GetLocation(); }

        FUNCTION()
        FQuat GetLocalRotation() const { return LocalTransform.GetRotation(); }

        FUNCTION()
        FVector3 GetLocalScale()    const { return LocalTransform.GetScale(); }

        FUNCTION()
        FVector3 GetLocalRotationAsEuler() const
        {
            return Math::Degrees(Math::EulerAngles(LocalTransform.GetRotation()));
        }

        FUNCTION()
        void SetLocalLocation(const FVector3& InLocation)
        {
            LocalTransform.SetLocation(InLocation);
        }

        // Both at once, for a caller placing an entity.
        void SetLocalLocationAndRotation(const FVector3& InLocation, const FQuat& InRotation)
        {
            LocalTransform.SetLocation(InLocation);
            LocalTransform.SetRotation(InRotation);
        }

        FUNCTION()
        void AddLocalLocation(const FVector3& Delta)
        {
            LocalTransform.Translate(Delta);
        }

        FUNCTION()
        void SetLocalRotation(const FQuat& InRotation)
        {
            LocalTransform.SetRotation(InRotation);
        }

        FUNCTION()
        void SetLocalRotationFromEuler(const FVector3& EulerDegrees)
        {
            LocalTransform.SetRotationFromEuler(EulerDegrees);
        }

        FUNCTION()
        void AddLocalRotationFromEuler(const FVector3& EulerDegrees)
        {
            LocalTransform.Rotate(EulerDegrees);
        }

        FUNCTION()
        void AddYaw(float Degrees)
        {
            LocalTransform.AddYawRadians(Math::Radians(Degrees));
        }

        // Clamps the pitch it ends at, measured nose down from the horizon the way a positive Degrees turns it.
        FUNCTION()
        void AddPitch(float Degrees, float ClampMin = -89.9f, float ClampMax = 89.9f)
        {
            const float Current = -Math::Degrees(Math::Asin(Math::Clamp(LocalTransform.GetForward().y, -1.0f, 1.0f)));
            const float Target = Math::Clamp(Current + Degrees, ClampMin, ClampMax);
            LocalTransform.AddPitchRadians(Math::Radians(Target - Current));
        }

        FUNCTION()
        void SetLocalScale(const FVector3& InScale)
        {
            LocalTransform.SetScale(InScale);
        }

        FUNCTION()
        void SetLocalTransform(const FTransform& InTransform)
        {
            LocalTransform = InTransform;
        }

        // Relative to the parent, like every Local getter.
        FUNCTION()
        FVector3 GetLocalForward() const
        {
            return LocalTransform.GetForward();
        }

        FUNCTION()
        FVector3 GetLocalRight() const
        {
            return LocalTransform.GetRight();
        }

        FUNCTION()
        FVector3 GetLocalUp() const
        {
            return LocalTransform.GetUp();
        }

        PROPERTY(Editable, Category = "Transform")
        FTransform LocalTransform;
    };

    static_assert(sizeof(STransformComponent) == sizeof(FTransform) && sizeof(SGlobalTransformComponent) == sizeof(FTransform),
        "Both transform pools hold one FTransform per row, which is what keeps every pass striding them at 48 bytes.");
}
