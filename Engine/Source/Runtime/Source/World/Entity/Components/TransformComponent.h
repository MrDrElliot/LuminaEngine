#pragma once

#include "Core/Math/Transform.h"
#include "World/ECS/ComponentType.h"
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

        FUNCTION()
        float GetMaxScale() const { return Transform.GetMaxScale(); }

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
    REFLECT(Component, Replicated = Once, HideInComponentList, ScriptFastCalls)
    struct RUNTIME_API STransformComponent
    {
        GENERATED_BODY()

        // Every renderer, physics and navigation sync asks which transforms changed since it last looked.
        static constexpr bool AlwaysTrackChanges = true;

        static constexpr bool ReachesOtherEntities = true;

        using Requires = ECS::TRequires<SGlobalTransformComponent>;

        STransformComponent() = default;
        explicit STransformComponent(const FTransform& InTransform) : Transform(InTransform) {}

        FUNCTION()
        FVector3 GetLocation() const { return Transform.GetLocation(); }

        FUNCTION()
        FQuat GetRotation() const { return Transform.GetRotation(); }

        FUNCTION()
        FVector3 GetScale() const { return Transform.GetScale(); }

        FUNCTION()
        FVector3 GetRotationAsEuler() const { return Transform.GetRotationAsEuler(); }

        // Relative to the parent, like every getter here.
        FUNCTION()
        FVector3 GetForward() const { return Transform.GetForward(); }

        FUNCTION()
        FVector3 GetRight() const { return Transform.GetRight(); }

        FUNCTION()
        FVector3 GetUp() const { return Transform.GetUp(); }

        FUNCTION()
        void SetLocation(const FVector3& InLocation) { Transform.SetLocation(InLocation); }

        FUNCTION()
        void SetRotation(const FQuat& InRotation) { Transform.SetRotation(InRotation); }

        FUNCTION()
        void SetRotationFromEuler(const FVector3& EulerDegrees) { Transform.SetRotationFromEuler(EulerDegrees); }

        FUNCTION()
        void SetScale(const FVector3& InScale) { Transform.SetScale(InScale); }

        FUNCTION()
        void SetTransform(const FTransform& InTransform) { Transform = InTransform; }

        FUNCTION()
        void AddLocation(const FVector3& Delta) { Transform.Translate(Delta); }

        FUNCTION()
        void AddRotationFromEuler(const FVector3& EulerDegrees) { Transform.Rotate(EulerDegrees); }

        FUNCTION()
        void AddYaw(float Degrees) { Transform.AddYawRadians(Math::Radians(Degrees)); }

        FUNCTION()
        void AddPitch(float Degrees, float ClampMin = -89.9f, float ClampMax = 89.9f) { Transform.AddClampedPitch(Degrees, ClampMin, ClampMax); }

        // Relative to the parent. SGlobalTransformComponent holds the propagated world pose.
        PROPERTY(Editable, Category = "Transform", Aliases = "LocalTransform")
        FTransform Transform;
    };

    static_assert(sizeof(STransformComponent) == sizeof(FTransform) && sizeof(SGlobalTransformComponent) == sizeof(FTransform),
        "Both transform pools hold one FTransform per row, which is what keeps every pass striding them at 48 bytes.");
}
