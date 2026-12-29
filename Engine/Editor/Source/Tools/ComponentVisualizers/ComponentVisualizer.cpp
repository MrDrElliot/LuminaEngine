#include "Core/Threading/Thread.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "World/ECS/Registry.h"
#include "EditorPCH.h"
#include "ComponentVisualizer.h"
#include "ComponentVisualizerContext.h"
#include "Core/Math/Color.h"
#include "World/WorldDebugInterface.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "UI/Tools/BrushModeUI.h"
#include "Audio/AudioTypes.h"
#include "Assets/AssetTypes/Audio/SoundBase.h"
#include "World/Entity/Components/AudioSourceComponent.h"
#include "World/Entity/Components/AudioVolumeComponent.h"
#include "World/Entity/Components/ProceduralAudioComponent.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/CharacterComponent.h"
#include "World/Entity/Components/DecalComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/PerceptionComponent.h"
#include "World/Entity/Components/ReflectionProbeComponent.h"
#include "World/Entity/Components/SplineComponent.h"
#include "World/Entity/Components/TerrainAreaComponent.h"
#include "World/Entity/Components/TerrainErosionComponent.h"
#include "World/Entity/Components/TerrainLandformComponent.h"
#include "World/Entity/Components/TerrainSplineComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/WindBlockerComponent.h"

namespace Lumina
{
    TVector<CComponentVisualizer*> CComponentVisualizer::GetVisualizers()
    {
        // A subclass inheriting its parent's component type would draw it twice, so the first one found keeps it.
        TVector<CComponentVisualizer*> Visualizers;
        ForEachSubclassDefault<CComponentVisualizer>([&Visualizers](CComponentVisualizer& Visualizer)
        {
            const CStruct* Type = Visualizer.GetSupportedComponentType();
            const bool bTaken = Algo::AnyOf(Visualizers, [Type](const CComponentVisualizer* Existing) { return Existing->GetSupportedComponentType() == Type; });
            if (Type != nullptr && !bTaken)
            {
                Visualizers.Add(&Visualizer);
            }
        });
        return Visualizers;
    }

    CComponentVisualizer* CComponentVisualizer::FindVisualizer(const CStruct* Component)
    {
        const TVector<CComponentVisualizer*> Visualizers = GetVisualizers();
        const auto Found = Algo::FindIf(Visualizers, [Component](const CComponentVisualizer* Visualizer) { return Visualizer->GetSupportedComponentType() == Component; });
        return Found != Visualizers.end() ? *Found : nullptr;
    }

    namespace
    {
        // Solid colliders draw blue; triggers (sensors) draw green so the two read differently at a glance.
        FVector4 ColliderColor(bool bIsTrigger)
        {
            return bIsTrigger ? FColor::Green : FColor::Blue;
        }

        struct FBoxFace
        {
            FVector3 Center;
            FVector3 Normal;
            FVector3 HalfU;
            FVector3 HalfV;
            int32    Axis = 0;
            float    Sign = 1.0f;
        };

        void BuildBoxFaces(const FVector3& Center, const FQuat& Rotation, const FVector3& HalfExtent, FBoxFace (&OutFaces)[6])
        {
            const FVector3 Axes[3] =
            {
                Rotation * FVector3(1.0f, 0.0f, 0.0f),
                Rotation * FVector3(0.0f, 1.0f, 0.0f),
                Rotation * FVector3(0.0f, 0.0f, 1.0f),
            };

            int32 Index = 0;
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                const int32 U = (Axis + 1) % 3;
                const int32 V = (Axis + 2) % 3;

                for (int32 Side = 0; Side < 2; ++Side)
                {
                    const float Sign = (Side == 0) ? 1.0f : -1.0f;

                    FBoxFace& Face = OutFaces[Index++];
                    Face.Axis   = Axis;
                    Face.Sign   = Sign;
                    Face.Normal = Axes[Axis] * Sign;
                    Face.Center = Center + Face.Normal * HalfExtent[Axis];
                    Face.HalfU  = Axes[U] * HalfExtent[U];
                    Face.HalfV  = Axes[V] * HalfExtent[V];
                }
            }
        }

        constexpr float kMinColliderExtent = 0.001f;

        FVector3 UnitAxis(int32 Axis)
        {
            FVector3 Result(0.0f);
            Result[Axis] = 1.0f;
            return Result;
        }

        const char* BoxFaceName(int32 Axis, float Sign)
        {
            static const char* Names[6] = { "-X", "+X", "-Y", "+Y", "-Z", "+Z" };
            return Names[Axis * 2 + (Sign > 0.0f ? 1 : 0)];
        }

        FVisualizerHandleStyle FaceStyle(bool bIsTrigger)
        {
            FVisualizerHandleStyle Style;
            Style.Color = bIsTrigger ? FVector4(0.25f, 0.90f, 0.45f, 1.0f) : FVector4(0.30f, 0.62f, 1.00f, 1.0f);
            Style.Shape = EVisualizerHandleShape::Square;
            Style.PixelRadius = 4.5f;
            Style.GrabPixelRadius = 9.0f;
            Style.SurfaceOpacity = 0.07f;
            Style.Tooltip = "Drag to move this face; the opposite face stays put.";
            return Style;
        }

        FVisualizerHandleStyle ScalarStyle(const char* Tooltip)
        {
            FVisualizerHandleStyle Style;
            Style.Shape = EVisualizerHandleShape::Diamond;
            Style.PixelRadius = 6.0f;
            Style.GrabPixelRadius = 12.0f;
            Style.Tooltip = Tooltip;
            return Style;
        }

        // Screen-right at the point, so a radius handle stays grabbable from any camera angle.
        FVector3 ScreenRightAt(const FVisualizerView& View, const FVector3& Point)
        {
            const FVector3 ToCamera = View.DirectionToCamera(Point);
            const FVector3 Right = Math::Cross(View.CameraUp, ToCamera);
            return Math::LengthSquared(Right) > 1e-8f ? Math::Normalize(Right) : View.CameraRight;
        }

        constexpr FVector4 kAudioInner(0.25f, 0.85f, 1.00f, 1.0f);
        constexpr FVector4 kAudioOuter(0.20f, 0.45f, 0.85f, 1.0f);
        constexpr FVector4 kAudioFlat(0.75f, 0.75f, 0.80f, 1.0f);
        constexpr FVector4 kAudioActive(0.40f, 1.00f, 0.80f, 1.0f);
        constexpr FVector4 kAudioAsset(1.00f, 0.78f, 0.30f, 1.0f);

        void DrawAudioAttenuation(FWorldDebugInterface* PDI, const FVector3& Center, const FQuat& Rotation,
            const SAudioAttenuation& Attenuation, bool bSpatialized, bool bPlaying)
        {
            if (!bSpatialized || Attenuation.Model == EAudioAttenuationModel::None)
            {
                PDI->DrawSphere(Center, 0.3f, kAudioFlat, 2.0f, true, 0.0f);
                return;
            }

            const FVector4 Inner = bPlaying ? kAudioActive : kAudioInner;
            const FVector4 Outer = bPlaying ? kAudioActive : kAudioOuter;

            PDI->DrawSphere(Center, Attenuation.MinDistance, Inner, 1.5f, true, 0.0f);
            PDI->DrawSphere(Center, Attenuation.MaxDistance, Outer, 2.0f, true, 0.0f);

            if (Attenuation.ConeOuterAngle >= 360.0f)
            {
                return;
            }

            // Cone angles are full widths, while DrawCone takes the half angle from the axis.
            const FVector3 Forward = Rotation * FViewVolume::ForwardAxis;
            PDI->DrawCone(Center, Forward, Math::Radians(Attenuation.ConeOuterAngle * 0.5f), Attenuation.MaxDistance, Outer, 1.5f, true, 0.0f);

            if (Attenuation.ConeInnerAngle < Attenuation.ConeOuterAngle)
            {
                PDI->DrawCone(Center, Forward, Math::Radians(Attenuation.ConeInnerAngle * 0.5f), Attenuation.MaxDistance, Inner, 1.5f, true, 0.0f);
            }
        }

        void DrawAudioAttenuationHandles(FComponentVisualizerContext& Context, SAudioAttenuationSettings& Settings,
            const FVector3& Center, const FQuat& Rotation, bool bSpatialized, FName EditLabel)
        {
            if (!bSpatialized)
            {
                return;
            }

            const SAudioAttenuation& Resolved = Settings.Resolve();
            if (Resolved.Model == EAudioAttenuationModel::None)
            {
                return;
            }

            const FVector3 Axis = ScreenRightAt(Context.View, Center);

            // Editing a shared asset through one emitter would silently retune every other user of it.
            if (Settings.AttenuationSettings != nullptr && !Settings.bOverrideAttenuation)
            {
                const FString AssetName = Settings.AttenuationSettings->GetName().ToString();
                Context.Label(Center + Axis * Resolved.MaxDistance, kAudioAsset, "%s", *AssetName);
                return;
            }

            SAudioAttenuation& Editable = Settings.Overrides;

            const FVisualizerHandleResult MinResult = Context.AxisHandle(0, Center + Axis * Editable.MinDistance, Axis,
                ScalarStyle("Drag to set the full-gain distance."));

            if (MinResult.bChanged)
            {
                Context.NameEdit(EditLabel);
                Editable.MinDistance = Math::Clamp(Editable.MinDistance + MinResult.ScalarDelta, 0.0f, Editable.MaxDistance);
                Context.MarkDirty();
            }

            const FVisualizerHandleResult MaxResult = Context.AxisHandle(1, Center + Axis * Editable.MaxDistance, Axis,
                ScalarStyle("Drag to set the distance the falloff reaches silence."));

            if (MaxResult.bChanged)
            {
                Context.NameEdit(EditLabel);
                Editable.MaxDistance = Math::Max(Editable.MaxDistance + MaxResult.ScalarDelta, Editable.MinDistance);
                Context.MarkDirty();
            }

            if (MinResult.bHovered || MinResult.bActive)
            {
                Context.Measurement(Center, Center + Axis * Editable.MinDistance, kAudioInner, "min %.2f m", Editable.MinDistance);
            }
            else if (MaxResult.bHovered || MaxResult.bActive)
            {
                Context.Measurement(Center, Center + Axis * Editable.MaxDistance, kAudioOuter, "max %.2f m", Editable.MaxDistance);
            }

            if (Editable.ConeOuterAngle >= 360.0f)
            {
                return;
            }

            const FVector3 Forward = Rotation * FViewVolume::ForwardAxis;

            FVector3 Side = Math::Cross(Forward, Context.View.DirectionToCamera(Center));
            if (Math::LengthSquared(Side) < 1e-8f)
            {
                Side = Math::Cross(Forward, Context.View.CameraUp);
            }
            Side = Math::Normalize(Side);

            const FVector3 PlaneNormal = Math::Normalize(Math::Cross(Forward, Side));

            auto ConeHandle = [&](uint32 ID, float& FullAngle, float SideSign, const char* Tooltip)
            {
                const float Half = Math::Radians(FullAngle * 0.5f);
                const FVector3 Rim = Center
                                   + Forward * (Editable.MaxDistance * Math::Cos(Half))
                                   + Side * (SideSign * Editable.MaxDistance * Math::Sin(Half));

                const FVisualizerHandleResult Result = Context.PlaneHandle(ID, Rim, PlaneNormal, ScalarStyle(Tooltip));
                if (Result.bChanged)
                {
                    const FVector3 Local = Result.Position - Center;
                    const float Across = Math::Abs(Math::Dot(Local, Side));
                    const float Along = Math::Dot(Local, Forward);

                    Context.NameEdit(EditLabel);
                    FullAngle = Math::Clamp(Math::Degrees(std::atan2(Across, Along)) * 2.0f, 1.0f, 360.0f);
                    Context.MarkDirty();
                }

                return Result;
            };

            const FVisualizerHandleResult Outer = ConeHandle(2, Editable.ConeOuterAngle, 1.0f, "Drag to set the outer cone angle.");
            const FVisualizerHandleResult Inner = ConeHandle(3, Editable.ConeInnerAngle, -1.0f, "Drag to set the inner cone angle.");

            if (Editable.ConeInnerAngle > Editable.ConeOuterAngle)
            {
                Editable.ConeInnerAngle = Editable.ConeOuterAngle;
            }

            if (Outer.bHovered || Outer.bActive)
            {
                Context.Label(Center + Forward * (Editable.MaxDistance * 0.55f), kAudioOuter, "outer %.0f deg", Editable.ConeOuterAngle);
            }
            else if (Inner.bHovered || Inner.bActive)
            {
                Context.Label(Center + Forward * (Editable.MaxDistance * 0.55f), kAudioInner, "inner %.0f deg", Editable.ConeInnerAngle);
            }
        }

        void LabelAudioEmitter(FComponentVisualizerContext& Context, const FVector3& Center, const char* Name,
            EAudioBus Bus, float Volume, bool bSpatialized, bool bPlaying)
        {
            const FVector4 Color = bPlaying ? kAudioActive : kAudioFlat;
            const FVector3 Anchor = Center + Context.View.CameraUp * (Context.View.WorldPerPixelAt(Center) * 30.0f);

            Context.Label(Anchor, Color, "%s   %s   x%.2f%s", Name, ToString(Bus), Volume, bSpatialized ? "" : "   2D");
        }

        // A spline sub-element packs the point index and which of its three handles is meant.
        enum class ESplineHandle : int32
        {
            Point = 0,
            Arrive = 1,
            Leave = 2,
        };

        constexpr int32 kSplineHandleKinds = 3;

        // Hermite tangents are three times the chord they produce, so handles sit at a third of one.
        constexpr float kTangentHandleScale = 1.0f / 3.0f;

        constexpr FVector4 kSplinePoint(1.00f, 0.80f, 0.31f, 1.0f);
        constexpr FVector4 kSplineArrive(0.35f, 0.75f, 1.00f, 1.0f);
        constexpr FVector4 kSplineLeave(0.35f, 1.00f, 0.55f, 1.0f);

        int32 PackSplineHandle(int32 PointIndex, ESplineHandle Handle)
        {
            return PointIndex * kSplineHandleKinds + (int32)Handle;
        }

        FVector3 SplineHandleLocal(const SSplinePoint& Point, ESplineHandle Handle)
        {
            switch (Handle)
            {
            case ESplineHandle::Arrive: return Point.Location - Point.ArriveTangent * kTangentHandleScale;
            case ESplineHandle::Leave:  return Point.Location + Point.LeaveTangent * kTangentHandleScale;
            default:                    return Point.Location;
            }
        }

        void ApplySplineHandleLocal(SSplinePoint& Point, ESplineHandle Handle, const FVector3& Local)
        {
            switch (Handle)
            {
            case ESplineHandle::Arrive:
                // Flipping to User is what stops UpdateTangents overwriting the drag on the next frame.
                Point.TangentMode = ESplineTangentMode::User;
                Point.ArriveTangent = (Point.Location - Local) / kTangentHandleScale;
                break;

            case ESplineHandle::Leave:
                Point.TangentMode = ESplineTangentMode::User;
                Point.LeaveTangent = (Local - Point.Location) / kTangentHandleScale;
                break;

            default:
                Point.Location = Local;
                break;
            }
        }

        FVector4 SplineHandleColor(ESplineHandle Handle)
        {
            switch (Handle)
            {
            case ESplineHandle::Arrive: return kSplineArrive;
            case ESplineHandle::Leave:  return kSplineLeave;
            default:                    return kSplinePoint;
            }
        }

        // Two rings joined by vertical spokes, optionally tapered, shared by the cylinder visualizers.
        void DrawWireCylinder(FWorldDebugInterface* PDI, const FVector3& Center, const FQuat& Rot,
            float TopRadius, float BottomRadius, float HalfHeight, const FVector4& Color, float Thickness)
        {
            const FVector3 Up     = Rot * FVector3(0.0f, 1.0f, 0.0f);
            const FVector3 Right  = Rot * FVector3(1.0f, 0.0f, 0.0f);
            const FVector3 Fwd    = Rot * FVector3(0.0f, 0.0f, 1.0f);
            const FVector3 Top    = Center + Up * HalfHeight;
            const FVector3 Bottom = Center - Up * HalfHeight;

            constexpr int kSegments = 24;
            FVector3 PrevTop, PrevBottom;
            for (int i = 0; i <= kSegments; ++i)
            {
                const float A  = (float(i) / float(kSegments)) * Math::TwoPi<float>();
                const FVector3 Dir = Right * Math::Cos(A) + Fwd * Math::Sin(A);
                const FVector3 T = Top    + Dir * TopRadius;
                const FVector3 B = Bottom + Dir * BottomRadius;
                if (i > 0)
                {
                    PDI->DrawLine(PrevTop,    T, Color, Thickness, true, 0.0f);
                    PDI->DrawLine(PrevBottom, B, Color, Thickness, true, 0.0f);
                    if ((i % 6) == 0)
                    {
                        PDI->DrawLine(T, B, Color, Thickness, true, 0.0f);
                    }
                }
                PrevTop = T;
                PrevBottom = B;
            }
        }
    }

    CStruct* CComponentVisualizer_PointLight::GetSupportedComponentType() const
    {
        return SPointLightComponent::StaticStruct();
    }

    void CComponentVisualizer_PointLight::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SPointLightComponent& PointLight = Registry.Get<ECS::Read<SPointLightComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        
        PDI->DrawSphere(Transform.GetLocation(), PointLight.Attenuation, 
            FVector4(PointLight.LightColor, 1.0f), 1.0f, true, 0.0f);
    }

    void CComponentVisualizer_PointLight::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SPointLightComponent& Light = Context.Get<SPointLightComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const FVector3 Center = Transform.GetLocation();
        const FVector4 Color(Light.LightColor, 1.0f);
        const FVector3 Axis = ScreenRightAt(Context.View, Center);

        const FVisualizerHandleResult Result = Context.AxisHandle(0, Center + Axis * Light.Attenuation, Axis,
            ScalarStyle("Drag to set the light radius."));

        if (Result.bChanged)
        {
            Context.NameEdit("Set Light Radius");
            Light.Attenuation = Math::Max(Light.Attenuation + Result.ScalarDelta, 0.01f);
            Context.MarkDirty();
        }

        if (Result.bHovered || Result.bActive)
        {
            Context.Measurement(Center, Center + Axis * Light.Attenuation, Color, "%.2f m", Light.Attenuation);
        }
        else
        {
            Context.Label(Center + Context.View.CameraUp * (Context.View.WorldPerPixelAt(Center) * 24.0f), Color,
                "%.1f m   %.0f lm", Light.Attenuation, Light.Intensity);
        }
    }


    CStruct* CComponentVisualizer_AreaLight::GetSupportedComponentType() const
    {
        return SAreaLightComponent::StaticStruct();
    }

    void CComponentVisualizer_AreaLight::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SAreaLightComponent& Light     = Registry.Get<ECS::Read<SAreaLightComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        const FQuat    Rotation = Transform.GetRotation();
        const FVector3 Center   = Transform.GetLocation();
        const FVector3 Right    = Rotation * FViewVolume::RightAxis * (Light.Width * 0.5f);
        const FVector3 Up       = Rotation * FViewVolume::UpAxis * (Light.Height * 0.5f);
        const FVector3 Forward  = Rotation * FViewVolume::ForwardAxis;
        const FVector4 Color(Light.LightColor, 1.0f);

        const FVector3 Corners[4] = { Center - Right - Up, Center + Right - Up, Center + Right + Up, Center - Right + Up };
        for (uint32 i = 0; i < 4; ++i)
        {
            PDI->DrawLine(Corners[i], Corners[(i + 1) % 4], Color);
        }
        // Only the front face emits, so the stem shows which way that is.
        PDI->DrawLine(Center, Center + Forward * Math::Max(Light.Width, Light.Height) * 0.5f, Color);
    }

    CStruct* CComponentVisualizer_SpotLight::GetSupportedComponentType() const
    {
        return SSpotLightComponent::StaticStruct();
    }

    void CComponentVisualizer_SpotLight::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SSpotLightComponent& SpotLight    = Registry.Get<ECS::Read<SSpotLightComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        FVector3 Forward                       = Transform.TransformDirection(FViewVolume::ForwardAxis);

        // The cone opens along the transform forward, which is the direction it lights.
        PDI->DrawCone(Transform.GetLocation(), Forward, Math::Radians(SpotLight.OuterConeAngle), SpotLight.Attenuation, FVector4(SpotLight.LightColor, 1.0f));
        PDI->DrawCone(Transform.GetLocation(), Forward, Math::Radians(SpotLight.InnerConeAngle), SpotLight.Attenuation, FVector4(SpotLight.LightColor, 1.0f));
    }

    void CComponentVisualizer_SpotLight::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SSpotLightComponent& Light = Context.Get<SSpotLightComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const FVector3 Apex = Transform.GetLocation();
        const FVector3 Forward = Transform.TransformDirection(FViewVolume::ForwardAxis);
        const FVector4 Color(Light.LightColor, 1.0f);

        FVector3 Side = Math::Cross(Forward, Context.View.DirectionToCamera(Apex));
        if (Math::LengthSquared(Side) < 1e-8f)
        {
            Side = Math::Cross(Forward, Context.View.CameraUp);
        }
        Side = Math::Normalize(Side);

        const FVector3 PlaneNormal = Math::Normalize(Math::Cross(Forward, Side));

        auto ConeHandle = [&](uint32 ID, float& AngleDegrees, float SideSign, const char* Tooltip)
        {
            const float Radians = Math::Radians(AngleDegrees);
            const FVector3 Rim = Apex
                               + Forward * (Light.Attenuation * Math::Cos(Radians))
                               + Side * (SideSign * Light.Attenuation * Math::Sin(Radians));

            const FVisualizerHandleResult Result = Context.PlaneHandle(ID, Rim, PlaneNormal, ScalarStyle(Tooltip));
            if (Result.bChanged)
            {
                const FVector3 Local = Result.Position - Apex;
                const float Along = Math::Dot(Local, Forward);
                const float Across = Math::Abs(Math::Dot(Local, Side));

                Context.NameEdit("Set Cone Angle");
                AngleDegrees = Math::Clamp(Math::Degrees(std::atan2(Across, Along)), 1.0f, 89.0f);
                Context.MarkDirty();
            }

            return Result;
        };

        const FVisualizerHandleResult Outer = ConeHandle(0, Light.OuterConeAngle, 1.0f, "Drag to set the outer cone angle.");
        const FVisualizerHandleResult Inner = ConeHandle(1, Light.InnerConeAngle, -1.0f, "Drag to set the inner cone angle.");

        if (Light.InnerConeAngle > Light.OuterConeAngle)
        {
            Light.InnerConeAngle = Light.OuterConeAngle;
        }

        const FVisualizerHandleResult Range = Context.AxisHandle(2, Apex + Forward * Light.Attenuation, Forward,
            ScalarStyle("Drag to set the light range."));

        if (Range.bChanged)
        {
            Context.NameEdit("Set Light Range");
            Light.Attenuation = Math::Max(Light.Attenuation + Range.ScalarDelta, 0.01f);
            Context.MarkDirty();
        }

        if (Outer.bHovered || Outer.bActive)
        {
            Context.Label(Apex + Forward * (Light.Attenuation * 0.5f), Color, "outer %.1f deg", Light.OuterConeAngle);
        }
        else if (Inner.bHovered || Inner.bActive)
        {
            Context.Label(Apex + Forward * (Light.Attenuation * 0.5f), Color, "inner %.1f deg", Light.InnerConeAngle);
        }
        else if (Range.bHovered || Range.bActive)
        {
            Context.Measurement(Apex, Apex + Forward * Light.Attenuation, Color, "%.2f m", Light.Attenuation);
        }
    }


    CStruct* CComponentVisualizer_DirectionalLight::GetSupportedComponentType() const
    {
        return SDirectionalLightComponent::StaticStruct();
    }

    void CComponentVisualizer_DirectionalLight::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const auto& Light       = Registry.Get<ECS::Read<SDirectionalLightComponent>>(Entity);
        const auto& Transform   = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        
        PDI->DrawArrow(Transform.GetLocation(), -Light.Direction, 1.5f, FColor::Yellow, 4.0f);
    }

    CStruct* CComponentVisualizer_SphereCollider::GetSupportedComponentType() const
    {
        return SSphereColliderComponent::StaticStruct();
    }

    // Collider offsets are scaled by the entity, as physics builds them, so a scaled body draws its shape where it collides.
    void CComponentVisualizer_SphereCollider::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SSphereColliderComponent& Sphere = Registry.Get<ECS::Read<SSphereColliderComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 Center = Transform.TransformPosition(Sphere.TranslationOffset);
        PDI->DrawSphere(Center, Sphere.Radius * Transform.GetMaxScale(), ColliderColor(Sphere.bIsTrigger), 3.5f, true, 0.0f);
    }

    void CComponentVisualizer_SphereCollider::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SSphereColliderComponent& Sphere = Context.Get<SSphereColliderComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const float Scale = Math::Max(Transform.GetMaxScale(), 1e-4f);
        const FVector3 Center = Transform.TransformPosition(Sphere.TranslationOffset);
        const FVector3 Axis = ScreenRightAt(Context.View, Center);

        const FVisualizerHandleResult Result = Context.AxisHandle(0, Center + Axis * (Sphere.Radius * Scale), Axis,
            ScalarStyle("Drag to set the collider radius."));

        if (Result.bChanged)
        {
            Context.NameEdit("Resize Sphere Collider");
            Sphere.Radius = Math::Max(Sphere.Radius + Result.ScalarDelta / Scale, kMinColliderExtent);
            Context.MarkDirty();
        }

        if (Result.bHovered || Result.bActive)
        {
            Context.Measurement(Center, Center + Axis * (Sphere.Radius * Scale), ColliderColor(Sphere.bIsTrigger),
                "r %.3f m", Sphere.Radius);
        }
    }


    CStruct* CComponentVisualizer_BoxCollider::GetSupportedComponentType() const
    {
        return SBoxColliderComponent::StaticStruct();
    }

    void CComponentVisualizer_BoxCollider::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SBoxColliderComponent& Box = Registry.Get<ECS::Read<SBoxColliderComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 Center  = Transform.TransformPosition(Box.TranslationOffset);
        const FQuat    WorldRot = Transform.GetRotation() * FQuat(Box.RotationOffset);
        PDI->DrawBox(Center, Box.HalfExtent * Transform.GetScale(), WorldRot, ColliderColor(Box.bIsTrigger), 3.5f, true, 0.0f);
    }

    void CComponentVisualizer_BoxCollider::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SBoxColliderComponent& Box = Context.Get<SBoxColliderComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const FQuat EntityRotation = Transform.GetRotation();
        const FQuat LocalRotation = FQuat(Box.RotationOffset);
        const FVector3 Scale = Transform.GetScale();
        const FVector3 Center = Transform.TransformPosition(Box.TranslationOffset);

        FBoxFace Faces[6];
        BuildBoxFaces(Center, EntityRotation * LocalRotation, Box.HalfExtent * Scale, Faces);

        const FVisualizerHandleStyle Style = FaceStyle(Box.bIsTrigger);

        for (int32 FaceIndex = 0; FaceIndex < 6; ++FaceIndex)
        {
            const FBoxFace& Face = Faces[FaceIndex];
            const FVisualizerHandleResult Result =
                Context.FaceHandle((uint32)FaceIndex, Face.Center, Face.Normal, Face.HalfU, Face.HalfV, Style);

            if (!Result.bChanged)
            {
                continue;
            }

            Context.NameEdit("Resize Box Collider");

            const float AxisScale = Math::Max(Math::Abs(Scale[Face.Axis]), 1e-4f);
            const float Desired = Box.HalfExtent[Face.Axis] + (Result.ScalarDelta * 0.5f) / AxisScale;
            const float Clamped = Math::Max(Desired, kMinColliderExtent);
            const float HalfDelta = Clamped - Box.HalfExtent[Face.Axis];

            Box.HalfExtent[Face.Axis] = Clamped;

            // Shift the box by half the face delta so the opposite face stays put, unscaled since physics scales the offset by the entity.
            Box.TranslationOffset += (LocalRotation * (UnitAxis(Face.Axis) * Face.Sign)) * HalfDelta;

            Context.MarkDirty();
        }

        const int32 SelectedFace = Context.GetSelectedSubElement();
        if (SelectedFace < 0 || SelectedFace >= 6)
        {
            return;
        }

        FBoxFace Current[6];
        BuildBoxFaces(Transform.TransformPosition(Box.TranslationOffset),
            EntityRotation * LocalRotation, Box.HalfExtent * Scale, Current);

        const FBoxFace& Face = Current[SelectedFace];
        const float WorldSize = Box.HalfExtent[Face.Axis] * Math::Abs(Scale[Face.Axis]) * 2.0f;

        Context.Measurement(Face.Center - Face.Normal * WorldSize, Face.Center,
            FVector4(1.0f, 0.85f, 0.35f, 1.0f), "%s  %.3f m", BoxFaceName(Face.Axis, Face.Sign), WorldSize);

        ImGui::PushID((int)Context.GetEntity().GetPacked());
        if (Context.BeginPanel("##BoxColliderFace", Face.Center))
        {
            const bool bClosed = Context.PanelHeader(BoxFaceName(Face.Axis, Face.Sign), "face");

            float LocalSize = Box.HalfExtent[Face.Axis] * 2.0f;
            BrushUI::RowLabel("Size");
            const bool bSizeEdited = ImGuiX::DragFloat("##Size", &LocalSize, 0.01f, kMinColliderExtent * 2.0f, 100000.0f, "%.3f m");
            if (ImGui::IsItemActivated())
            {
                Context.BeginEdit("Resize Box Collider");
            }
            if (bSizeEdited)
            {
                Box.HalfExtent[Face.Axis] = Math::Max(LocalSize * 0.5f, kMinColliderExtent);
                Context.MarkDirty();
            }
            if (ImGui::IsItemDeactivatedAfterEdit())
            {
                Context.EndEdit();
            }

            bool bTrigger = Box.bIsTrigger;
            if (ImGui::Checkbox("Trigger", &bTrigger))
            {
                Context.BeginEdit("Toggle Collider Trigger");
                Box.bIsTrigger = bTrigger;
                Context.MarkDirty();
                Context.EndEdit();
            }

            if (ImGui::Button("Center on Entity", ImVec2(-FLT_MIN, 0.0f)))
            {
                Context.BeginEdit("Center Box Collider");
                Box.TranslationOffset = FVector3(0.0f);
                Context.MarkDirty();
                Context.EndEdit();
            }

            if (bClosed)
            {
                Context.ClearSubElementSelection();
            }

            Context.EndPanel();
        }
        ImGui::PopID();
    }


    CStruct* CComponentVisualizer_CapsuleCollider::GetSupportedComponentType() const
    {
        return SCapsuleColliderComponent::StaticStruct();
    }

    void CComponentVisualizer_CapsuleCollider::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SCapsuleColliderComponent& Capsule = Registry.Get<ECS::Read<SCapsuleColliderComponent>>(Entity);
        const SGlobalTransformComponent& Transform     = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        // DrawCapsule wants the two cylinder-axis endpoints (caps tangent there), Y-aligned in local space.
        const float Scale     = Transform.GetMaxScale();
        const FQuat WorldRot  = Transform.GetRotation() * FQuat(Capsule.RotationOffset);
        const FVector3 Center = Transform.TransformPosition(Capsule.TranslationOffset);
        const FVector3 Axis   = WorldRot * FVector3(0.0f, Capsule.HalfHeight * Scale, 0.0f);

        PDI->DrawCapsule(Center - Axis, Center + Axis, Capsule.Radius * Scale, ColliderColor(Capsule.bIsTrigger), 3.5f, true, 0.0f);
    }

    void CComponentVisualizer_CapsuleCollider::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SCapsuleColliderComponent& Capsule = Context.Get<SCapsuleColliderComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const float Scale = Math::Max(Transform.GetMaxScale(), 1e-4f);
        const FQuat EntityRotation = Transform.GetRotation();
        const FQuat LocalRotation = FQuat(Capsule.RotationOffset);
        const FQuat WorldRotation = EntityRotation * LocalRotation;

        const FVector3 Center = Transform.TransformPosition(Capsule.TranslationOffset);
        const FVector3 Up = WorldRotation * FVector3(0.0f, 1.0f, 0.0f);
        const FVector4 Color = ColliderColor(Capsule.bIsTrigger);

        const FVector3 RadiusAxis = ScreenRightAt(Context.View, Center);
        const FVisualizerHandleResult RadiusResult = Context.AxisHandle(0, Center + RadiusAxis * (Capsule.Radius * Scale),
            RadiusAxis, ScalarStyle("Drag to set the capsule radius."));

        if (RadiusResult.bChanged)
        {
            Context.NameEdit("Resize Capsule Collider");
            Capsule.Radius = Math::Max(Capsule.Radius + RadiusResult.ScalarDelta / Scale, kMinColliderExtent);
            Context.MarkDirty();
        }

        for (int32 Side = 0; Side < 2; ++Side)
        {
            const float Sign = (Side == 0) ? 1.0f : -1.0f;
            const FVector3 Cap = Center + Up * (Sign * Capsule.HalfHeight * Scale);

            const FVisualizerHandleResult Result = Context.AxisHandle((uint32)(1 + Side), Cap, Up * Sign,
                ScalarStyle("Drag to move this end; the other end stays put."));

            if (!Result.bChanged)
            {
                continue;
            }

            Context.NameEdit("Resize Capsule Collider");

            const float Desired = Capsule.HalfHeight + (Result.ScalarDelta * 0.5f) / Scale;
            const float Clamped = Math::Max(Desired, kMinColliderExtent);
            const float HalfDelta = Clamped - Capsule.HalfHeight;

            Capsule.HalfHeight = Clamped;
            Capsule.TranslationOffset += (LocalRotation * FVector3(0.0f, Sign, 0.0f)) * HalfDelta;

            Context.MarkDirty();
        }

        if (RadiusResult.bHovered || RadiusResult.bActive)
        {
            Context.Measurement(Center, Center + RadiusAxis * (Capsule.Radius * Scale), Color, "r %.3f m", Capsule.Radius);
        }
        else
        {
            const float Total = (Capsule.HalfHeight + Capsule.Radius) * 2.0f * Scale;
            Context.Measurement(Center - Up * (Total * 0.5f), Center + Up * (Total * 0.5f), Color, "h %.3f m", Total);
        }
    }


    CStruct* CComponentVisualizer_CylinderCollider::GetSupportedComponentType() const
    {
        return SCylinderColliderComponent::StaticStruct();
    }

    void CComponentVisualizer_CylinderCollider::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SCylinderColliderComponent& Cyl = Registry.Get<ECS::Read<SCylinderColliderComponent>>(Entity);
        const SGlobalTransformComponent& Transform  = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const float Scale     = Transform.GetMaxScale();
        const FQuat WorldRot  = Transform.GetRotation() * FQuat(Cyl.RotationOffset);
        const FVector3 Center = Transform.TransformPosition(Cyl.TranslationOffset);
        const float Radius    = Cyl.Radius * Scale;

        DrawWireCylinder(PDI, Center, WorldRot, Radius, Radius, Cyl.HalfHeight * Scale, ColliderColor(Cyl.bIsTrigger), 3.5f);
    }

    CStruct* CComponentVisualizer_CharacterPhysics::GetSupportedComponentType() const
    {
        return SCharacterPhysicsComponent::StaticStruct();
    }

    void CComponentVisualizer_CharacterPhysics::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SCharacterPhysicsComponent& Character = Registry.Get<ECS::Read<SCharacterPhysicsComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        // The mover's own capsule, unscaled and lowered while crouched, rather than the authored standing one.
        float HalfHeight = 0.0f;
        float CenterDrop = 0.0f;
        Character.GetActiveCapsule(Registry.TryGet<SCharacterMovementComponent>(Entity), HalfHeight, CenterDrop);

        const FQuat Rotation = Transform.GetRotation();
        const FVector3 Center = Transform.GetLocation() + Rotation * (Character.TranslationOffset - FVector3(0.0f, CenterDrop, 0.0f));
        const FVector3 Axis = Rotation * FVector3(0.0f, HalfHeight, 0.0f);

        PDI->DrawCapsule(Center - Axis, Center + Axis, Character.Radius, FColor::Blue, 2.0f, true, 0.0f);
    }

    CStruct* CComponentVisualizer_RigidBody::GetSupportedComponentType() const
    {
        return SRigidBodyComponent::StaticStruct();
    }

    void CComponentVisualizer_RigidBody::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SRigidBodyComponent& Body      = Registry.Get<SRigidBodyComponent>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        if (Math::Dot(Body.CenterOfMassOffset, Body.CenterOfMassOffset) <= 0.0f)
        {
            return;
        }

        const FVector3 WorldCOM = Transform.TransformPosition(Body.CenterOfMassOffset);

        PDI->DrawSphere(WorldCOM, 0.08f, FVector4(1.0f, 0.0f, 1.0f, 1.0f), 2.0f, false, 0.0f);
        PDI->DrawLine(Transform.GetLocation(), WorldCOM, FVector4(1.0f, 0.0f, 1.0f, 1.0f), 2.0f, false, 0.0f);
    }

    CStruct* CComponentVisualizer_Camera::GetSupportedComponentType() const
    {
        return SCameraComponent::StaticStruct();
    }

    void CComponentVisualizer_Camera::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const auto& Transform   = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        const auto& Camera      = Registry.Get<SCameraComponent>(Entity);

        // The cached ViewVolume only refreshes at runtime, so rebuild the view-projection from the transform.
        constexpr float GizmoFar = 25.0f;
        const FVector3 Location = Transform.GetLocation();
        const FQuat    Rotation = Transform.GetRotation();
        const FVector3 Forward  = Rotation * FViewVolume::ForwardAxis;
        const FVector3 Up       = Rotation * FViewVolume::UpAxis;

        FViewVolume Volume;
        Volume.SetAspectRatio(Camera.GetAspectRatio()).SetLens(Camera.GetLens(), Camera.GetNearPlane(), GizmoFar).SetView(Location, Forward, Up);

        // Reverse-Z Vulkan NDC puts the near plane at z=1 and the far plane at z=0.
        PDI->DrawFrustum(Volume.GetViewProjectionMatrix(), 1.0f, 0.0f, FColor::White, 4.0f);
        PDI->DrawArrow(Location, Forward, 3.5f, FColor::Green, 4.0f);
    }

    CStruct* CComponentVisualizer_Decal::GetSupportedComponentType() const
    {
        return SDecalComponent::StaticStruct();
    }

    void CComponentVisualizer_Decal::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SDecalComponent& Decal         = Registry.Get<ECS::Read<SDecalComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 Location  = Transform.GetLocation();
        const FQuat    Rotation  = Transform.GetRotation();
        const FVector3 HalfExtent = Decal.Size * 0.5f * Transform.GetScale();

        // Projection volume + the -Z axis the material projects along.
        const FVector4 BoxColor(1.0f, 0.2f, 0.8f, 1.0f);
        PDI->DrawBox(Location, HalfExtent, Rotation, BoxColor, 2.5f, true, 0.0f);

        const FVector3 ProjectDir = Rotation * FVector3(0.0f, 0.0f, -1.0f);
        PDI->DrawArrow(Location, ProjectDir, HalfExtent.z, FVector4(1.0f, 0.85f, 0.2f, 1.0f), 3.0f);
    }

    void CComponentVisualizer_Decal::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SDecalComponent& Decal = Context.Get<SDecalComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const FVector3 Scale = Transform.GetScale();
        const FVector3 Center = Transform.GetLocation();
        const FQuat Rotation = Transform.GetRotation();

        FBoxFace Faces[6];
        BuildBoxFaces(Center, Rotation, Decal.Size * 0.5f * Scale, Faces);

        FVisualizerHandleStyle Style;
        Style.Color = FVector4(1.0f, 0.35f, 0.85f, 1.0f);
        Style.Shape = EVisualizerHandleShape::Square;
        Style.PixelRadius = 4.5f;
        Style.GrabPixelRadius = 9.0f;
        Style.SurfaceOpacity = 0.07f;
        Style.Tooltip = "Drag to resize the projection volume.";

        for (int32 FaceIndex = 0; FaceIndex < 6; ++FaceIndex)
        {
            const FBoxFace& Face = Faces[FaceIndex];
            const FVisualizerHandleResult Result =
                Context.FaceHandle((uint32)FaceIndex, Face.Center, Face.Normal, Face.HalfU, Face.HalfV, Style);

            if (!Result.bChanged)
            {
                continue;
            }

            Context.NameEdit("Resize Decal");

            // A decal has no local offset, so both faces move and the volume stays centered on the entity.
            const float AxisScale = Math::Max(Math::Abs(Scale[Face.Axis]), 1e-4f);
            Decal.Size[Face.Axis] = Math::Max(Decal.Size[Face.Axis] + (Result.ScalarDelta * 2.0f) / AxisScale, kMinColliderExtent);

            Context.MarkDirty();
        }

        const int32 SelectedFace = Context.GetSelectedSubElement();
        if (SelectedFace >= 0 && SelectedFace < 6)
        {
            const FBoxFace& Face = Faces[SelectedFace];
            Context.Label(Face.Center, Style.Color, "%s  %.3f m", BoxFaceName(Face.Axis, Face.Sign), Decal.Size[Face.Axis]);
        }
    }


    CStruct* CComponentVisualizer_ReflectionProbe::GetSupportedComponentType() const
    {
        return SReflectionProbeComponent::StaticStruct();
    }

    void CComponentVisualizer_ReflectionProbe::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SReflectionProbeComponent& Probe = Registry.Get<ECS::Read<SReflectionProbeComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 Location = Transform.GetLocation();
        const FQuat    Rotation = Transform.GetRotation();
        const FVector3 Scale    = Transform.GetScale();
        const float    MaxScale = Transform.GetMaxScale();

        // Dimmed when switched off, so a disabled probe shows where it sits without reading as active.
        const float Alpha = Probe.bEnabled ? 1.0f : 0.35f;

        // The gap between the shells is the fade band outside the volume, which is what matters for overlapping probes.
        const float Band = Math::Max(Probe.BlendDistance, 0.0f);

        // Always probes cost six scene renders per turn, so one left on by accident is worth seeing.
        const bool bAlways = (Probe.UpdateMode == EReflectionProbeUpdateMode::Always);
        const FVector3 Hue = bAlways ? FVector3(1.00f, 0.45f, 0.25f) : FVector3(0.30f, 0.85f, 1.00f);

        const FVector4 OuterColor(Hue.x, Hue.y, Hue.z, Alpha);
        const FVector4 BandColor(Hue.x, Hue.y, Hue.z, Alpha * 0.45f);

        if (Probe.Shape == EReflectionProbeShape::Sphere)
        {
            // Sphere mode ignores Y and Z, and extraction collapses them too, so the shader test matches.
            const float Radius = Math::Max(Probe.Extent.x, 0.001f) * MaxScale;
            PDI->DrawSphere(Location, Radius, OuterColor, 2.0f, true, 0.0f);
            if (Band > 0.01f)
            {
                PDI->DrawSphere(Location, Radius + Band, BandColor, 1.0f, true, 0.0f);
            }
        }
        else
        {
            const FVector3 HalfExtent = Math::Max(Probe.Extent, FVector3(0.001f)) * Scale;
            PDI->DrawBox(Location, HalfExtent, Rotation, OuterColor, 2.0f, true, 0.0f);
            if (Band > 0.01f)
            {
                PDI->DrawBox(Location, HalfExtent + FVector3(Band), Rotation, BandColor, 1.0f, true, 0.0f);
            }
        }

        // CaptureOffset can put the origin well away from the entity, so drawing it explains an offset probe.
        const FVector3 CaptureWorld = Location + Rotation * (Probe.CaptureOffset * Scale);
        const FVector4 CaptureColor(1.00f, 0.80f, 0.25f, Alpha);

        // Scaled off the volume so the marker stays readable on both a 1 m prop probe and a 50 m room.
        const float MarkerRadius = Math::Max(Math::Max(Probe.Extent.x, Probe.Extent.y), Probe.Extent.z)
                                 * MaxScale * 0.05f;
        PDI->DrawSphere(CaptureWorld, Math::Max(MarkerRadius, 0.05f), CaptureColor, 2.0f, false, 0.0f);

        if (Math::LengthSquared(Probe.CaptureOffset) > 1e-6f)
        {
            PDI->DrawLine(Location, CaptureWorld, CaptureColor, 1.5f, false, 0.0f);
        }
    }

    CStruct* CComponentVisualizer_TaperedCapsuleCollider::GetSupportedComponentType() const
    {
        return STaperedCapsuleColliderComponent::StaticStruct();
    }

    void CComponentVisualizer_TaperedCapsuleCollider::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const STaperedCapsuleColliderComponent& TC = Registry.Get<ECS::Read<STaperedCapsuleColliderComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const float Scale     = Transform.GetMaxScale();
        const FQuat WorldRot  = Transform.GetRotation() * FQuat(TC.RotationOffset);
        const FVector3 Center = Transform.TransformPosition(TC.TranslationOffset);
        const float TopR  = TC.TopRadius * Scale;
        const float BotR  = TC.BottomRadius * Scale;
        const float HalfH = TC.HalfHeight * Scale;
        const FVector4 Color = ColliderColor(TC.bIsTrigger);
        const FVector3 Up    = WorldRot * FVector3(0.0f, 1.0f, 0.0f);

        DrawWireCylinder(PDI, Center, WorldRot, TopR, BotR, HalfH, Color, 3.5f);
        PDI->DrawSphere(Center + Up * HalfH, TopR, Color, 3.5f, true, 0.0f);
        PDI->DrawSphere(Center - Up * HalfH, BotR, Color, 3.5f, true, 0.0f);
    }

    CStruct* CComponentVisualizer_TaperedCylinderCollider::GetSupportedComponentType() const
    {
        return STaperedCylinderColliderComponent::StaticStruct();
    }

    void CComponentVisualizer_TaperedCylinderCollider::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const STaperedCylinderColliderComponent& TC = Registry.Get<ECS::Read<STaperedCylinderColliderComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const float Scale     = Transform.GetMaxScale();
        const FQuat WorldRot  = Transform.GetRotation() * FQuat(TC.RotationOffset);
        const FVector3 Center = Transform.TransformPosition(TC.TranslationOffset);

        DrawWireCylinder(PDI, Center, WorldRot, TC.TopRadius * Scale, TC.BottomRadius * Scale, TC.HalfHeight * Scale, ColliderColor(TC.bIsTrigger), 3.5f);
    }

    CStruct* CComponentVisualizer_PlaneCollider::GetSupportedComponentType() const
    {
        return SPlaneColliderComponent::StaticStruct();
    }

    void CComponentVisualizer_PlaneCollider::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SPlaneColliderComponent& Plane = Registry.Get<ECS::Read<SPlaneColliderComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 Center = Transform.GetLocation();
        const FQuat    Rot    = Transform.GetRotation();
        const FVector3 Right  = Rot * FVector3(1.0f, 0.0f, 0.0f);
        const FVector3 Fwd    = Rot * FVector3(0.0f, 0.0f, 1.0f);
        const FVector3 Up     = Rot * FVector3(0.0f, 1.0f, 0.0f);
        const FVector4 Color  = ColliderColor(Plane.bIsTrigger);

        // Collision is effectively infinite, so a fixed patch, a cross and the +Y normal keep it readable.
        constexpr float kHalf = 2.5f;
        const FVector3 Corners[4] =
        {
            Center + Right * kHalf + Fwd * kHalf,
            Center - Right * kHalf + Fwd * kHalf,
            Center - Right * kHalf - Fwd * kHalf,
            Center + Right * kHalf - Fwd * kHalf,
        };
        for (int i = 0; i < 4; ++i)
        {
            PDI->DrawLine(Corners[i], Corners[(i + 1) % 4], Color, 3.0f, true, 0.0f);
        }
        PDI->DrawLine(Center - Right * kHalf, Center + Right * kHalf, Color, 1.5f, true, 0.0f);
        PDI->DrawLine(Center - Fwd * kHalf,   Center + Fwd * kHalf,   Color, 1.5f, true, 0.0f);
        PDI->DrawArrow(Center, Up, 1.5f, FVector4(0.2f, 1.0f, 1.0f, 1.0f), 3.0f, true, 0.0f, 0.2f);
    }

    CStruct* CComponentVisualizer_CompoundCollider::GetSupportedComponentType() const
    {
        return SCompoundColliderComponent::StaticStruct();
    }

    void CComponentVisualizer_CompoundCollider::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SCompoundColliderComponent& Comp = Registry.Get<ECS::Read<SCompoundColliderComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 WorldLoc = Transform.GetLocation();
        const FQuat    WorldRot = Transform.GetRotation();
        const float    Scale    = Transform.GetMaxScale();
        const FVector4 Color    = ColliderColor(Comp.bIsTrigger);

        // Draw each child at its local offset/rotation so designers can see the merged shape they're building.
        for (const SCompoundSubShape& Sub : Comp.Shapes)
        {
            const FVector3 Center = WorldLoc + WorldRot * (Sub.Offset * Scale);
            const FQuat    Rot    = WorldRot * FQuat(Sub.Rotation);
            switch (Sub.Type)
            {
            case ECompoundShapeType::Box:
                PDI->DrawBox(Center, Sub.HalfExtent * Scale, Rot, Color, 3.0f, true, 0.0f);
                break;
            case ECompoundShapeType::Sphere:
                PDI->DrawSphere(Center, Sub.Radius * Scale, Color, 3.0f, true, 0.0f);
                break;
            case ECompoundShapeType::Capsule:
            {
                const FVector3 Axis = Rot * FVector3(0.0f, Sub.HalfHeight * Scale, 0.0f);
                PDI->DrawCapsule(Center - Axis, Center + Axis, Sub.Radius * Scale, Color, 3.0f, true, 0.0f);
                break;
            }
            case ECompoundShapeType::Cylinder:
                DrawWireCylinder(PDI, Center, Rot, Sub.Radius * Scale, Sub.Radius * Scale, Sub.HalfHeight * Scale, Color, 3.0f);
                break;
            }
        }
    }

    CStruct* CComponentVisualizer_Conveyor::GetSupportedComponentType() const
    {
        return SConveyorComponent::StaticStruct();
    }

    void CComponentVisualizer_Conveyor::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SConveyorComponent& Conveyor   = Registry.Get<SConveyorComponent>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        // SurfaceVelocity is world space; draw it as an arrow whose length scales (clamped) with speed.
        const FVector3 Center = Transform.GetLocation();
        const float Speed = Math::Length(Conveyor.SurfaceVelocity);
        if (Speed > 1.0e-3f)
        {
            const FVector3 Dir = Conveyor.SurfaceVelocity / Speed;
            const float Len = Math::Clamp(Speed * 0.25f, 0.5f, 5.0f);
            PDI->DrawArrow(Center, Dir, Len, FVector4(1.0f, 0.6f, 0.0f, 1.0f), 4.0f, true, 0.0f, 0.25f);
        }
    }

    CStruct* CComponentVisualizer_PhysicsConstraint::GetSupportedComponentType() const
    {
        return SPhysicsConstraintComponent::StaticStruct();
    }

    void CComponentVisualizer_PhysicsConstraint::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SPhysicsConstraintComponent& Con = Registry.Get<ECS::Read<SPhysicsConstraintComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 WorldLoc = Transform.GetLocation();
        const FQuat    WorldRot = Transform.GetRotation();
        const FVector3 Pivot    = WorldLoc + WorldRot * Con.PivotOffset;

        // Pivot marker.
        PDI->DrawSphere(Pivot, 0.08f, FVector4(1.0f, 0.9f, 0.2f, 1.0f), 3.0f, false, 0.0f);

        // Constraint axis (hinge rotation / slider direction / cone & twist axis), drawn both ways.
        const FVector4 AxisColor(0.2f, 0.8f, 1.0f, 1.0f);
        const FVector3 AxisN = Math::LengthSquared(Con.Axis) > 1.0e-6f
            ? Math::Normalize(WorldRot * Con.Axis) : (WorldRot * FVector3(0.0f, 1.0f, 0.0f));
        PDI->DrawArrow(Pivot,  AxisN, 0.6f, AxisColor, 3.0f, false, 0.0f, 0.2f);
        PDI->DrawArrow(Pivot, -AxisN, 0.6f, AxisColor, 3.0f, false, 0.0f, 0.2f);

        // Shows the allowed swing half-angle for a cone limit.
        if (Con.Type == EPhysicsConstraintType::Cone)
        {
            PDI->DrawCone(Pivot, AxisN, Math::Radians(Con.ConeHalfAngle), 0.6f, AxisColor, 2.0f, false, 0.0f);
        }

        // Line to the connected body (nothing drawn when anchored to the world).
        if (Con.TargetEntity != ECS::NullEntity)
        {
            const ECS::FEntity Target = Con.TargetEntity;
            const SGlobalTransformComponent* TargetTransform =
                Registry.IsValid(Target) ? Registry.TryGet<ECS::Read<SGlobalTransformComponent>>(Target) : nullptr;
            if (TargetTransform != nullptr)
            {
                const FVector3 TargetLoc = TargetTransform->GetLocation();
                PDI->DrawLine(Pivot, TargetLoc, FVector4(1.0f, 0.4f, 0.4f, 1.0f), 2.0f, false, 0.0f);
            }
        }
    }

    CStruct* CComponentVisualizer_AIPerception::GetSupportedComponentType() const
    {
        return SPerceptionComponent::StaticStruct();
    }

    void CComponentVisualizer_AIPerception::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SPerceptionComponent& Perception = Registry.Get<ECS::Read<SPerceptionComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 Location = Transform.GetLocation();
        const FVector3 Eye      = Location + Perception.EyeOffset;
        const FVector3 Forward  = Transform.TransformDirection(FViewVolume::ForwardAxis);

        if (Perception.bSightEnabled)
        {
            PDI->DrawCone(Eye, Forward, Math::Radians(Perception.SightFOVDegrees * 0.5f), Perception.SightRadius,
                FVector4(0.2f, 0.8f, 1.0f, 1.0f), 2.0f, true, 0.0f);
            PDI->DrawSphere(Eye, Perception.LoseSightRadius, FVector4(0.25f, 0.3f, 0.6f, 1.0f), 1.5f, true, 0.0f);
        }
        if (Perception.bHearingEnabled)
        {
            PDI->DrawSphere(Location, Perception.HearingRadius, FVector4(1.0f, 0.85f, 0.2f, 1.0f), 1.5f, true, 0.0f);
        }
    }

    CStruct* CComponentVisualizer_Spline::GetSupportedComponentType() const
    {
        return SSplineComponent::StaticStruct();
    }

    void CComponentVisualizer_Spline::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SSplineComponent&    Spline    = Registry.Get<ECS::Read<SSplineComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        if (!Spline.bDrawDebug || Spline.Points.IsEmpty())
        {
            return;
        }

        const FTransform LocalToWorld = Transform.Transform;
        auto ToWorld = [&](const FVector3& Local) { return LocalToWorld.TransformPosition(Local); };

        const FVector4 CurveColor(1.0f, 0.55f, 0.15f, 1.0f);
        const FVector4 PointColor(1.0f, 0.85f, 0.30f, 1.0f);
        const FVector4 ArriveColor(0.35f, 0.75f, 1.0f, 1.0f);
        const FVector4 LeaveColor(0.35f, 1.00f, 0.55f, 1.0f);

        // Sized from the curve's own extent so a 1 m spline and a 200 m road both read sensibly.
        float Extent = 0.0f;
        for (const SSplinePoint& Point : Spline.Points)
        {
            Extent = Math::Max(Extent, Math::Distance(Spline.Points[0].Location, Point.Location));
        }
        const float MarkerRadius = Math::Clamp(Extent * 0.02f, 0.05f, 0.5f);

        const int32 NumSegments = Spline.GetNumSegments();

        // Independent of SamplesPerSegment, since that knob sizes the GPU table, not the viewport.
        constexpr int32 kStepsPerSegment = 16;
        if (NumSegments > 0)
        {
            FVector3 Prev = ToWorld(Spline.EvaluatePosition(0.0f));
            const int32 TotalSteps = NumSegments * kStepsPerSegment;
            for (int32 Step = 1; Step <= TotalSteps; ++Step)
            {
                const float Key = (static_cast<float>(Step) / static_cast<float>(kStepsPerSegment));
                const FVector3 Curr = ToWorld(Spline.EvaluatePosition(Key));
                PDI->DrawLine(Prev, Curr, CurveColor, 2.5f, true, 0.0f);
                Prev = Curr;
            }
        }

        for (const SSplinePoint& Point : Spline.Points)
        {
            const FVector3 World = ToWorld(Point.Location);
            PDI->DrawSphere(World, MarkerRadius, PointColor, 2.0f, false, 0.0f);

            // A Hermite tangent is three times the chord it produces, so draw the handle at a third length.
            if (Point.TangentMode == ESplineTangentMode::User)
            {
                const FVector3 Arrive = ToWorld(Point.Location - Point.ArriveTangent / 3.0f);
                const FVector3 Leave  = ToWorld(Point.Location + Point.LeaveTangent / 3.0f);

                PDI->DrawLine(World, Arrive, ArriveColor, 1.5f, false, 0.0f);
                PDI->DrawSphere(Arrive, MarkerRadius * 0.6f, ArriveColor, 1.5f, false, 0.0f);

                PDI->DrawLine(World, Leave, LeaveColor, 1.5f, false, 0.0f);
                PDI->DrawSphere(Leave, MarkerRadius * 0.6f, LeaveColor, 1.5f, false, 0.0f);
            }
        }
    }

    CStruct* CComponentVisualizer_TerrainSpline::GetSupportedComponentType() const
    {
        return STerrainSplineComponent::StaticStruct();
    }

    void CComponentVisualizer_TerrainSpline::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const ECS::TComponentStorage<SSplineComponent> Splines = Registry.FindStorage<SSplineComponent>();
        const SSplineComponent* Spline = Splines ? Splines.TryRead(Entity) : nullptr;
        if (Spline == nullptr || Spline->GetNumSegments() == 0)
        {
            return;
        }
        const STerrainSplineComponent&   Shape     = Registry.Get<ECS::Read<STerrainSplineComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        const FTransform LocalToWorld = Transform.Transform;

        const FVector4 BedColor(0.30f, 0.85f, 1.00f, 1.0f);
        const FVector4 FalloffColor(0.30f, 0.85f, 1.00f, 0.45f);

        constexpr int32 kStepsPerSegment = 12;
        const int32 TotalSteps = Spline->GetNumSegments() * kStepsPerSegment;
        FVector3 Previous[4];
        for (int32 Step = 0; Step <= TotalSteps; ++Step)
        {
            const float    Key     = float(Step) / float(kStepsPerSegment);
            const FVector3 Center  = LocalToWorld.TransformPosition(Spline->EvaluatePosition(Key));
            const FVector3 Along   = LocalToWorld.TransformVector(Spline->EvaluateTangent(Key));
            const FVector3 Scale   = Spline->EvaluateScale(Key);
            const FVector3 Flat    = FVector3(Along.z, 0.0f, -Along.x);
            const FVector3 Side    = Math::Length(Flat) > 1e-4f ? Math::Normalize(Flat) : FVector3(1.0f, 0.0f, 0.0f);
            const float    Bed     = 0.5f * Shape.Width * Math::Max(Scale.x, 0.0f);
            const float    Outer   = Bed + Shape.Falloff * Math::Max(Scale.z, 0.0f);
            const FVector3 Edges[4] = { Center - Side * Bed, Center + Side * Bed, Center - Side * Outer, Center + Side * Outer };
            for (int32 Edge = 0; Step > 0 && Edge < 4; ++Edge)
            {
                // The bed shows through the ground, since a cut buries the line that would mark it.
                PDI->DrawLine(Previous[Edge], Edges[Edge], Edge < 2 ? BedColor : FalloffColor, Edge < 2 ? 2.0f : 1.0f, Edge >= 2, 0.0f);
            }
            if (Step % kStepsPerSegment == 0)
            {
                PDI->DrawLine(Edges[2], Edges[3], FalloffColor, 1.0f, true, 0.0f);
            }
            Memory::Memcpy(Previous, Edges, sizeof(Edges));
        }
    }

    void CComponentVisualizer_TerrainSpline::DrawVisualization(FComponentVisualizerContext& Context)
    {
        STerrainSplineComponent& Shape = Context.Get<STerrainSplineComponent>();
        const ECS::TComponentStorage<SSplineComponent> Splines = Context.GetRegistry().FindStorage<SSplineComponent>();
        const SSplineComponent* Spline = Splines ? Splines.TryRead(Context.GetEntity()) : nullptr;
        if (Spline == nullptr || Spline->GetNumSegments() == 0)
        {
            return;
        }
        const FTransform LocalToWorld = Context.Get<ECS::Read<SGlobalTransformComponent>>().Transform;

        // The handles ride the middle of the spline, where they are least likely to sit on a point's own.
        const float    Key    = float(Spline->GetNumSegments()) * 0.5f;
        const FVector3 Center = LocalToWorld.TransformPosition(Spline->EvaluatePosition(Key));
        const FVector3 Along  = LocalToWorld.TransformVector(Spline->EvaluateTangent(Key));
        const FVector3 Scale  = Math::Max(Spline->EvaluateScale(Key), FVector3(1e-3f));
        const FVector3 Flat   = FVector3(Along.z, 0.0f, -Along.x);
        const FVector3 Side   = Math::Length(Flat) > 1e-4f ? Math::Normalize(Flat) : FVector3(1.0f, 0.0f, 0.0f);
        const float    Bed    = 0.5f * Shape.Width * Scale.x;
        const float    Outer  = Bed + Shape.Falloff * Scale.z;

        const FVisualizerHandleResult WidthResult = Context.AxisHandle(0, Center + Side * Bed, Side, ScalarStyle("Drag to set the bed width."));
        if (WidthResult.bChanged)
        {
            Context.NameEdit("Set Terrain Spline Width");
            Shape.Width  = Math::Max(Shape.Width + 2.0f * WidthResult.ScalarDelta / Scale.x, 0.0f);
            Shape.Preset = ETerrainSplinePreset::Custom;
            Context.MarkDirty();
        }
        const FVisualizerHandleResult FalloffResult = Context.AxisHandle(1, Center + Side * Outer, Side, ScalarStyle("Drag to set the falloff."));
        if (FalloffResult.bChanged)
        {
            Context.NameEdit("Set Terrain Spline Falloff");
            Shape.Falloff = Math::Max(Shape.Falloff + FalloffResult.ScalarDelta / Scale.z, 0.0f);
            Shape.Preset  = ETerrainSplinePreset::Custom;
            Context.MarkDirty();
        }

        const FVector4 Color(0.30f, 0.85f, 1.00f, 1.0f);
        if (WidthResult.bHovered || WidthResult.bActive)
        {
            Context.Measurement(Center - Side * Bed, Center + Side * Bed, Color, "%.1f m wide", Shape.Width * Scale.x);
        }
        else if (FalloffResult.bHovered || FalloffResult.bActive)
        {
            Context.Measurement(Center + Side * Bed, Center + Side * Outer, Color, "%.1f m falloff", Shape.Falloff * Scale.z);
        }
    }

    CStruct* CComponentVisualizer_TerrainLandform::GetSupportedComponentType() const
    {
        return STerrainLandformComponent::StaticStruct();
    }

    void CComponentVisualizer_TerrainLandform::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const STerrainLandformComponent& Shape     = Registry.Get<ECS::Read<STerrainLandformComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        const FMatrix4 LocalToWorld = Transform.GetMatrix();
        const FVector3 Center = FVector3(LocalToWorld[3]);
        const FVector3 AxisX(LocalToWorld[0].x, 0.0f, LocalToWorld[0].z);
        const FVector3 AxisZ(LocalToWorld[2].x, 0.0f, LocalToWorld[2].z);
        const FVector3 Summit = Center + FVector3(0.0f, Shape.Height * Math::Length(FVector3(LocalToWorld[1])), 0.0f);

        const FVector4 FootColor(1.00f, 0.72f, 0.25f, 1.0f);
        const FVector4 InnerColor(1.00f, 0.72f, 0.25f, 0.45f);

        constexpr int32 kRingSteps = 64;
        const auto DrawRing = [&](float Radius, const FVector3& Origin, const FVector4& Color, float Thickness)
        {
            FVector3 Previous = Origin + AxisX * Radius;
            for (int32 Step = 1; Step <= kRingSteps; ++Step)
            {
                const float    Angle = Math::TwoPi<float>() * float(Step) / float(kRingSteps);
                const FVector3 Point = Origin + (AxisX * std::cos(Angle) + AxisZ * std::sin(Angle)) * Radius;
                PDI->DrawLine(Previous, Point, Color, Thickness, false, 0.0f);
                Previous = Point;
            }
        };

        DrawRing(Shape.Radius, Center, FootColor, 2.0f);
        if (Shape.TopSize > 0.0f)
        {
            DrawRing(Shape.Radius * Shape.TopSize, Summit, InnerColor, 1.0f);
        }
        if (Shape.CraterSize > 0.0f)
        {
            DrawRing(Shape.Radius * Shape.CraterSize, Summit, InnerColor, 1.0f);
        }
        PDI->DrawLine(Center, Summit, FootColor, 2.0f, false, 0.0f);
    }

    void CComponentVisualizer_TerrainLandform::DrawVisualization(FComponentVisualizerContext& Context)
    {
        STerrainLandformComponent& Shape = Context.Get<STerrainLandformComponent>();
        const FMatrix4 LocalToWorld = Context.Get<ECS::Read<SGlobalTransformComponent>>().GetMatrix();
        const FVector3 Center = FVector3(LocalToWorld[3]);
        const FVector3 AxisX(LocalToWorld[0].x, 0.0f, LocalToWorld[0].z);
        const float    ScaleX = Math::Max(Math::Length(AxisX), 1e-4f);
        const float    ScaleY = Math::Max(Math::Length(FVector3(LocalToWorld[1])), 1e-4f);
        const FVector3 Out    = AxisX / ScaleX;
        const FVector3 Up(0.0f, 1.0f, 0.0f);
        const FVector3 Summit = Center + Up * (Shape.Height * ScaleY);
        const FVector4 Color(1.00f, 0.72f, 0.25f, 1.0f);

        const FVisualizerHandleResult RadiusResult = Context.AxisHandle(0, Center + Out * (Shape.Radius * ScaleX), Out, ScalarStyle("Drag to set the radius."));
        if (RadiusResult.bChanged)
        {
            Context.NameEdit("Set Landform Radius");
            Shape.Radius = Math::Max(Shape.Radius + RadiusResult.ScalarDelta / ScaleX, 1.0f);
            Shape.Preset = ETerrainLandformPreset::Custom;
            Context.MarkDirty();
        }
        const FVisualizerHandleResult HeightResult = Context.AxisHandle(1, Summit, Up, ScalarStyle("Drag to set the height."));
        if (HeightResult.bChanged)
        {
            Context.NameEdit("Set Landform Height");
            Shape.Height = Shape.Height + HeightResult.ScalarDelta / ScaleY;
            Shape.Preset = ETerrainLandformPreset::Custom;
            Context.MarkDirty();
        }

        if (RadiusResult.bHovered || RadiusResult.bActive)
        {
            Context.Measurement(Center, Center + Out * (Shape.Radius * ScaleX), Color, "%.0f m radius", Shape.Radius * ScaleX);
        }
        else if (HeightResult.bHovered || HeightResult.bActive)
        {
            Context.Measurement(Center, Summit, Color, "%.0f m high", Shape.Height * ScaleY);
        }
    }

    namespace
    {
        // A box on the ground under an entity, as terrain areas and erosion boxes both lay one out.
        struct FGroundBox
        {
            FVector3 Center;
            FVector3 AxisX;
            FVector3 AxisZ;
            FVector2 Scale;

            explicit FGroundBox(const FMatrix4& LocalToWorld)
                : Center(LocalToWorld[3])
            {
                const FVector3 X(LocalToWorld[0].x, 0.0f, LocalToWorld[0].z);
                const FVector3 Z(LocalToWorld[2].x, 0.0f, LocalToWorld[2].z);
                Scale = FVector2(Math::Max(Math::Length(X), 1e-4f), Math::Max(Math::Length(Z), 1e-4f));
                AxisX = X / Scale.x;
                AxisZ = Z / Scale.y;
            }

            void Draw(FWorldDebugInterface* PDI, const FVector2& Half, bool bEllipse, const FVector4& Color, float Thickness) const
            {
                constexpr int32 kSteps = 64;
                const auto At = [&](int32 Step)
                {
                    if (bEllipse)
                    {
                        const float Angle = Math::TwoPi<float>() * float(Step) / float(kSteps);
                        return Center + AxisX * (std::cos(Angle) * Half.x) + AxisZ * (std::sin(Angle) * Half.y);
                    }
                    const int32    Corner = (Step * 4) / kSteps;
                    const FVector2 Signs[] = { FVector2(-1.0f, -1.0f), FVector2(1.0f, -1.0f), FVector2(1.0f, 1.0f), FVector2(-1.0f, 1.0f), FVector2(-1.0f, -1.0f) };
                    const FVector2 Point = Math::Mix(Signs[Corner % 4], Signs[Corner % 4 + 1], FVector2(float((Step * 4) % kSteps) / float(kSteps)));
                    return Center + AxisX * (Point.x * Half.x) + AxisZ * (Point.y * Half.y);
                };
                for (int32 Step = 0; Step < kSteps; ++Step)
                {
                    PDI->DrawLine(At(Step), At(Step + 1), Color, Thickness, false, 0.0f);
                }
            }

            // Handles on the +X and +Z sides, which grow the box about its center.
            bool SizeHandles(FComponentVisualizerContext& Context, FVector2& Size, const char* EditName, const FVector4& Color) const
            {
                bool bChanged = false;
                const FVector3 Axes[] = { AxisX, AxisZ };
                for (int32 Axis = 0; Axis < 2; ++Axis)
                {
                    const float Half = Size[Axis] * 0.5f * Scale[Axis];
                    const FVisualizerHandleResult Result = Context.AxisHandle(uint32(Axis), Center + Axes[Axis] * Half, Axes[Axis], ScalarStyle("Drag to set the size."));
                    if (Result.bChanged)
                    {
                        Context.NameEdit(EditName);
                        Size[Axis] = Math::Max(Size[Axis] + 2.0f * Result.ScalarDelta / Scale[Axis], 1.0f);
                        Context.MarkDirty();
                        bChanged = true;
                    }
                    if (Result.bHovered || Result.bActive)
                    {
                        Context.Measurement(Center - Axes[Axis] * Half, Center + Axes[Axis] * Half, Color, "%.0f m", Size[Axis] * Scale[Axis]);
                    }
                }
                return bChanged;
            }
        };

        constexpr FVector4 kAreaColor(0.55f, 1.00f, 0.45f, 1.0f);
        constexpr FVector4 kErosionColor(0.75f, 0.60f, 1.00f, 1.0f);
    }

    CStruct* CComponentVisualizer_TerrainArea::GetSupportedComponentType() const
    {
        return STerrainAreaComponent::StaticStruct();
    }

    void CComponentVisualizer_TerrainArea::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const STerrainAreaComponent& Shape = Registry.Get<ECS::Read<STerrainAreaComponent>>(Entity);
        if (Shape.Shape == ETerrainAreaShape::Spline)
        {
            return;
        }
        const FGroundBox Box(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity).GetMatrix());
        const FVector2 Half    = Shape.Size * 0.5f * Box.Scale;
        const bool     bRound  = Shape.Shape == ETerrainAreaShape::Ellipse;
        Box.Draw(PDI, Half, bRound, kAreaColor, 2.0f);
        Box.Draw(PDI, Half + FVector2(Shape.Falloff), bRound, kAreaColor * FVector4(1.0f, 1.0f, 1.0f, 0.45f), 1.0f);
    }

    void CComponentVisualizer_TerrainArea::DrawVisualization(FComponentVisualizerContext& Context)
    {
        STerrainAreaComponent& Shape = Context.Get<STerrainAreaComponent>();
        if (Shape.Shape != ETerrainAreaShape::Spline)
        {
            const FGroundBox Box(Context.Get<ECS::Read<SGlobalTransformComponent>>().GetMatrix());
            Box.SizeHandles(Context, Shape.Size, "Set Terrain Area Size", kAreaColor);
        }
    }

    CStruct* CComponentVisualizer_TerrainErosion::GetSupportedComponentType() const
    {
        return STerrainErosionComponent::StaticStruct();
    }

    void CComponentVisualizer_TerrainErosion::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const STerrainErosionComponent& Shape = Registry.Get<ECS::Read<STerrainErosionComponent>>(Entity);
        const FGroundBox Box(Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity).GetMatrix());
        const FVector2 Half  = Shape.Size * 0.5f * Box.Scale;
        const FVector2 Inner = Half - FVector2(Shape.Falloff);
        Box.Draw(PDI, Half, false, kErosionColor, 2.0f);
        if (Inner.x > 0.0f && Inner.y > 0.0f)
        {
            Box.Draw(PDI, Inner, false, kErosionColor * FVector4(1.0f, 1.0f, 1.0f, 0.45f), 1.0f);
        }
    }

    void CComponentVisualizer_TerrainErosion::DrawVisualization(FComponentVisualizerContext& Context)
    {
        STerrainErosionComponent& Shape = Context.Get<STerrainErosionComponent>();
        const FGroundBox Box(Context.Get<ECS::Read<SGlobalTransformComponent>>().GetMatrix());
        Box.SizeHandles(Context, Shape.Size, "Set Terrain Erosion Size", kErosionColor);
    }

    CStruct* CComponentVisualizer_AudioSource::GetSupportedComponentType() const
    {
        return SAudioSourceComponent::StaticStruct();
    }

    void CComponentVisualizer_AudioSource::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SAudioSourceComponent& Source = Registry.Get<ECS::Read<SAudioSourceComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        DrawAudioAttenuation(PDI, Transform.GetLocation(), Transform.GetRotation(),
            Source.Attenuation.Resolve(), Source.bSpatialized, Source.bPlaying);
    }

    void CComponentVisualizer_AudioSource::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SAudioSourceComponent& Source = Context.Get<SAudioSourceComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const FVector3 Center = Transform.GetLocation();

        DrawAudioAttenuationHandles(Context, Source.Attenuation, Center, Transform.GetRotation(),
            Source.bSpatialized, "Edit Audio Attenuation");

        const FString SoundName = Source.Sound.IsValid() ? Source.Sound->GetName().ToString() : FString("No Sound");
        LabelAudioEmitter(Context, Center, *SoundName, Source.Bus, Source.Volume, Source.bSpatialized, Source.bPlaying);
    }

    CStruct* CComponentVisualizer_WindBlocker::GetSupportedComponentType() const
    {
        return SWindBlockerComponent::StaticStruct();
    }

    void CComponentVisualizer_WindBlocker::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        constexpr FVector4 kWindBlockerColor(0.55f, 0.85f, 1.0f, 1.0f);

        const SWindBlockerComponent& Blocker = Registry.Get<ECS::Read<SWindBlockerComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        const FVector3 Half  = Math::Abs(Blocker.Extent * Transform.Transform.GetScale());
        const FVector4 Color = Blocker.bEnabled ? kWindBlockerColor : kWindBlockerColor * 0.4f;
        PDI->DrawBox(Transform.GetLocation(), Half, Transform.GetRotation(), Color, 1.0f, true);

        // The inner box is where the shelter reaches full strength.
        const FVector3 Inner = Half - FVector3(Blocker.Falloff);
        if (Blocker.Falloff > 0.0f && Inner.x > 0.0f && Inner.y > 0.0f && Inner.z > 0.0f)
        {
            PDI->DrawBox(Transform.GetLocation(), Inner, Transform.GetRotation(), Color * 0.6f, 1.0f, true);
        }
    }

    CStruct* CComponentVisualizer_AudioVolume::GetSupportedComponentType() const
    {
        return SAudioVolumeComponent::StaticStruct();
    }

    void CComponentVisualizer_AudioVolume::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SAudioVolumeComponent& Volume = Registry.Get<ECS::Read<SAudioVolumeComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);
        const FVector3 Scale = Math::Abs(Transform.Transform.GetScale());
        const FVector4 Color = Volume.bListenerInside ? kAudioActive : kAudioFlat;

        if (Volume.Shape == EAudioVolumeShape::Sphere)
        {
            const float Radius = Volume.Radius * Math::Max(Scale.x, Math::Max(Scale.y, Scale.z));
            PDI->DrawSphere(Transform.GetLocation(), Radius, Color, 1.0f, true);
            if (Volume.BlendDistance > 0.0f && Volume.BlendDistance < Radius)
            {
                PDI->DrawSphere(Transform.GetLocation(), Radius - Volume.BlendDistance, Color * 0.6f, 1.0f, true);
            }
            return;
        }

        const FVector3 Half = Volume.Extent * Scale;
        PDI->DrawBox(Transform.GetLocation(), Half, Transform.GetRotation(), Color, 1.0f, true);
        const FVector3 Inner = Half - FVector3(Volume.BlendDistance);
        if (Volume.BlendDistance > 0.0f && Inner.x > 0.0f && Inner.y > 0.0f && Inner.z > 0.0f)
        {
            PDI->DrawBox(Transform.GetLocation(), Inner, Transform.GetRotation(), Color * 0.6f, 1.0f, true);
        }
    }

    void CComponentVisualizer_AudioVolume::DrawVisualization(FComponentVisualizerContext& Context)
    {
        const SAudioVolumeComponent& Volume = Context.Get<SAudioVolumeComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();
        const FString SoundName = Volume.Sound.IsValid() ? Volume.Sound->GetName().ToString() : FString("No Sound");
        LabelAudioEmitter(Context, Transform.GetLocation(), *SoundName, Volume.Bus, Volume.Volume * Volume.Gain, false, Volume.bPlaying);
    }

    CStruct* CComponentVisualizer_ProceduralAudio::GetSupportedComponentType() const
    {
        return SProceduralAudioComponent::StaticStruct();
    }

    void CComponentVisualizer_ProceduralAudio::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SProceduralAudioComponent& Source = Registry.Get<ECS::Read<SProceduralAudioComponent>>(Entity);
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        DrawAudioAttenuation(PDI, Transform.GetLocation(), Transform.GetRotation(),
            Source.Attenuation.Resolve(), Source.bSpatialized, Source.bPlaying);
    }

    void CComponentVisualizer_ProceduralAudio::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SProceduralAudioComponent& Source = Context.Get<SProceduralAudioComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const FVector3 Center = Transform.GetLocation();

        DrawAudioAttenuationHandles(Context, Source.Attenuation, Center, Transform.GetRotation(),
            Source.bSpatialized, "Edit Audio Attenuation");

        const FFixedString Name = FormatAs<FFixedString>("Procedural {} Hz", Source.SampleRate);
        LabelAudioEmitter(Context, Center, *Name, Source.Bus, Source.Volume, Source.bSpatialized, Source.bPlaying);
    }

    CStruct* CComponentVisualizer_AudioListener::GetSupportedComponentType() const
    {
        return SAudioListenerComponent::StaticStruct();
    }

    void CComponentVisualizer_AudioListener::Draw(FWorldDebugInterface* PDI, ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        const SGlobalTransformComponent& Transform = Registry.Get<ECS::Read<SGlobalTransformComponent>>(Entity);

        const FVector3 Location = Transform.GetLocation();
        const FQuat    Rotation = Transform.GetRotation();
        const FVector3 Forward  = Rotation * FViewVolume::ForwardAxis;
        const FVector3 Right    = Rotation * FViewVolume::RightAxis;

        constexpr float EarOffset = 0.32f;

        PDI->DrawSphere(Location, 0.22f, kAudioFlat, 1.5f, true, 0.0f);
        PDI->DrawArrow(Location, Forward, 1.1f, kAudioInner, 3.0f);
        PDI->DrawLine(Location - Right * EarOffset, Location + Right * EarOffset, kAudioOuter, 2.5f, true, 0.0f);
        PDI->DrawSphere(Location + Right * EarOffset, 0.09f, kAudioOuter, 2.0f, true, 0.0f);
        PDI->DrawSphere(Location - Right * EarOffset, 0.09f, kAudioOuter, 2.0f, true, 0.0f);
    }

    void CComponentVisualizer_AudioListener::DrawVisualization(FComponentVisualizerContext& Context)
    {
        const SAudioListenerComponent& Listener = Context.Get<SAudioListenerComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        const FVector3 Center = Transform.GetLocation();
        const FVector3 Anchor = Center + Context.View.CameraUp * (Context.View.WorldPerPixelAt(Center) * 30.0f);

        // Two components on one slot means the second silently wins, which is worth flagging in place.
        int32 SharingSlot = 0;
        Context.GetRegistry().View<SAudioListenerComponent>().ForEach(
            [&](ECS::FEntity Other, const SAudioListenerComponent& OtherListener)
        {
            if (Other != Context.GetEntity() && OtherListener.ListenerIndex == Listener.ListenerIndex)
            {
                ++SharingSlot;
            }
        });

        if (SharingSlot > 0)
        {
            Context.Label(Anchor, FVector4(1.0f, 0.35f, 0.35f, 1.0f), "Listener %d   shared with %d other", Listener.ListenerIndex, SharingSlot);
            return;
        }

        Context.Label(Anchor, kAudioInner, "Listener %d%s", Listener.ListenerIndex, Listener.bApplyDoppler ? "   doppler" : "");
    }

    void CComponentVisualizer_Spline::DrawPointPanel(FComponentVisualizerContext& Context, SSplineComponent& Spline,
        const FVector3& Anchor, int32 PointIndex)
    {
        ImGui::PushID((int)Context.GetEntity().GetPacked());

        if (Context.BeginPanel("##SplinePoint", Anchor))
        {
            const bool bHasPoint = PointIndex >= 0 && PointIndex < Spline.Points.Num();

            char Title[32];
            char Detail[32];
            ImFormatString(Title, sizeof(Title), bHasPoint ? "Point %d" : "Spline", PointIndex);
            ImFormatString(Detail, sizeof(Detail), bHasPoint ? "of %d" : "%d points", Spline.Points.Num());
            const bool bClosed = Context.PanelHeader(Title, Detail);

            ImGui::BeginDisabled(!bHasPoint);
            {
                static const char* const ModeNames[] = { "Auto", "Linear", "User" };
                int32 Mode = bHasPoint ? (int32)Spline.Points[PointIndex].TangentMode : 0;
                if (BrushUI::Combo("Tangent", &Mode, ModeNames, IM_ARRAYSIZE(ModeNames)) && bHasPoint)
                {
                    Context.BeginEdit("Set Tangent Mode");

                    Spline.Points[PointIndex].TangentMode = (ESplineTangentMode)Mode;
                    Spline.UpdateTangents();

                    Context.MarkDirty();
                    Context.EndEdit();
                }
            }
            ImGui::EndDisabled();

            const float HalfWidth = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
            if (ImGui::Button(LE_ICON_VECTOR_POINT_PLUS " Add", ImVec2(HalfWidth, 0.0f)))
            {
                Context.BeginEdit("Add Spline Point");

                SSplinePoint NewPoint;
                if (!Spline.Points.IsEmpty())
                {
                    // Continues the curve so a new point lands somewhere visible rather than on the last.
                    const SSplinePoint& Last = Spline.Points.Last();
                    FVector3 Direction = Last.LeaveTangent;
                    if (Math::LengthSquared(Direction) <= 1.0e-6f)
                    {
                        Direction = (Spline.Points.Num() >= 2)
                                  ? (Last.Location - Spline.Points[Spline.Points.Num() - 2].Location)
                                  : FVector3(0.0f, 0.0f, 1.0f);
                    }
                    if (Math::LengthSquared(Direction) <= 1.0e-6f)
                    {
                        Direction = FVector3(0.0f, 0.0f, 1.0f);
                    }

                    NewPoint.Location = Last.Location + Math::Normalize(Direction);
                    NewPoint.Scale = Last.Scale;
                    NewPoint.Roll = Last.Roll;
                }

                Spline.Points.Add(NewPoint);
                Spline.UpdateTangents();
                Context.SelectSubElement(PackSplineHandle(Spline.Points.Num() - 1, ESplineHandle::Point));

                Context.MarkDirty();
                Context.EndEdit();
            }
            ImGui::SetItemTooltip("Add a point at the end of the spline");

            ImGui::SameLine();
            ImGui::BeginDisabled(!bHasPoint);
            if (ImGui::Button(LE_ICON_VECTOR_POINT_MINUS " Delete", ImVec2(HalfWidth, 0.0f)))
            {
                Context.BeginEdit("Delete Spline Point");

                Spline.Points.RemoveAt(PointIndex);
                Spline.UpdateTangents();
                Context.ClearSubElementSelection();

                Context.MarkDirty();
                Context.EndEdit();
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("Delete the selected point (Del)");

            if (ImGui::Button("Reset Tangents", ImVec2(-FLT_MIN, 0.0f)))
            {
                Context.BeginEdit("Reset Spline Tangents");

                for (SSplinePoint& Point : Spline.Points)
                {
                    if (Point.TangentMode == ESplineTangentMode::User)
                    {
                        Point.TangentMode = ESplineTangentMode::Auto;
                    }
                }
                Spline.UpdateTangents();

                Context.MarkDirty();
                Context.EndEdit();
            }
            ImGui::SetItemTooltip("Return every hand-authored tangent to Auto");

            bool bClosedLoop = Spline.bClosedLoop;
            if (ImGui::Checkbox("Closed loop", &bClosedLoop))
            {
                Context.BeginEdit("Toggle Spline Loop");

                Spline.bClosedLoop = bClosedLoop;
                Spline.UpdateTangents();

                Context.MarkDirty();
                Context.EndEdit();
            }

            ImGui::SameLine(HalfWidth + ImGui::GetStyle().ItemSpacing.x);
            ImGui::Checkbox("Indices", &bShowPointIndices);

            if (bClosed)
            {
                Context.ClearSubElementSelection();
            }

            BrushUI::Hint("Ctrl+Click the curve to insert a point.");

            Context.EndPanel();
        }

        ImGui::PopID();
    }

    void CComponentVisualizer_Spline::DrawVisualization(FComponentVisualizerContext& Context)
    {
        SSplineComponent& Spline = Context.Get<SSplineComponent>();
        const SGlobalTransformComponent& Transform = Context.Get<ECS::Read<SGlobalTransformComponent>>();

        if (!Spline.bDrawDebug)
        {
            return;
        }

        const FTransform LocalToWorld = Transform.Transform;

        auto ToWorld = [&](const FVector3& Local) { return LocalToWorld.TransformPosition(Local); };
        auto ToLocal = [&](const FVector3& World) { return LocalToWorld.InverseTransformPosition(World); };

        const int32 NumPoints = Spline.Points.Num();

        // A point removed from the details panel or by undo can leave the selection past the end.
        int32 Selected = Context.GetSelectedSubElement();
        if (Selected >= NumPoints * kSplineHandleKinds)
        {
            Context.ClearSubElementSelection();
            Selected = Constants::kIndexNone;
        }

        const int32 SelectedPoint = (Selected >= 0) ? (Selected / kSplineHandleKinds) : Constants::kIndexNone;
        const ESplineHandle SelectedHandle = (Selected >= 0) ? (ESplineHandle)(Selected % kSplineHandleKinds) : ESplineHandle::Point;

        if (NumPoints == 0)
        {
            DrawPointPanel(Context, Spline, Transform.GetLocation(), Constants::kIndexNone);
            return;
        }

        for (int32 Index = 0; Index < NumPoints; ++Index)
        {
            const bool bPointSelected = (Index == SelectedPoint);

            // Every point showing two extra handles turns a dense spline into an unpickable cloud.
            const int32 NumHandles = bPointSelected ? kSplineHandleKinds : 1;

            if (bPointSelected)
            {
                const FVector3 PointWorld = ToWorld(Spline.Points[Index].Location);
                Context.Line(PointWorld, ToWorld(SplineHandleLocal(Spline.Points[Index], ESplineHandle::Arrive)), kSplineArrive, 2.0f);
                Context.Line(PointWorld, ToWorld(SplineHandleLocal(Spline.Points[Index], ESplineHandle::Leave)), kSplineLeave, 2.0f);
            }

            for (int32 Kind = 0; Kind < NumHandles; ++Kind)
            {
                const ESplineHandle Handle = (ESplineHandle)Kind;
                const int32 SubElement = PackSplineHandle(Index, Handle);
                const FVector3 World = ToWorld(SplineHandleLocal(Spline.Points[Index], Handle));

                FVisualizerHandleStyle Style;
                Style.Color = SplineHandleColor(Handle);
                Style.PixelRadius = (Handle == ESplineHandle::Point) ? 5.5f : 4.5f;
                Style.GrabPixelRadius = 11.0f;
                Style.Tooltip = (Handle == ESplineHandle::Point) ? "Drag to move this point." : "Drag to shape the tangent.";

                const bool bIsActiveHandle = bPointSelected && (Handle == SelectedHandle);

                const FVisualizerHandleResult Result = bIsActiveHandle
                    ? Context.TranslateHandle((uint32)SubElement, World, Style)
                    : Context.PointHandle((uint32)SubElement, World, Style);

                if (Result.bPressed)
                {
                    Context.SelectSubElement(SubElement);
                }

                if (Result.bChanged)
                {
                    Context.NameEdit("Edit Spline");
                    ApplySplineHandleLocal(Spline.Points[Index], Handle, ToLocal(Result.Position));

                    // Auto and Linear neighbors re-derive, so the curve updates live rather than on release.
                    Spline.UpdateTangents();
                    Context.MarkDirty();
                }

                if (bShowPointIndices && Handle == ESplineHandle::Point && !bIsActiveHandle)
                {
                    const FVector3 LabelAt = World + Context.View.CameraRight * (Context.View.WorldPerPixelAt(World) * 9.0f);
                    Context.Text(LabelAt, FVector4(1.0f, 1.0f, 1.0f, 0.92f), "%d", Index);
                }
            }
        }

        // Ctrl and click on the curve inserts a point there, splitting that segment.
        const int32 NumSegments = Spline.GetNumSegments();
        if (Context.bInputEnabled && !Context.IsInteracting() && NumSegments > 0
            && ImGui::GetIO().KeyCtrl && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            constexpr int32 kStepsPerSegment = 24;
            constexpr float kInsertPixelRadius = 28.0f;

            const ImVec2 Mouse = ImGui::GetMousePos();
            float BestDistanceSquared = kInsertPixelRadius * kInsertPixelRadius;
            float BestKey = -1.0f;

            for (int32 Step = 0; Step <= NumSegments * kStepsPerSegment; ++Step)
            {
                const float Key = (float)Step / (float)kStepsPerSegment;

                ImVec2 Screen;
                if (!Context.View.WorldToScreen(ToWorld(Spline.EvaluatePosition(Key)), Screen))
                {
                    continue;
                }

                const float DX = Mouse.x - Screen.x;
                const float DY = Mouse.y - Screen.y;
                const float DistanceSquared = DX * DX + DY * DY;
                if (DistanceSquared < BestDistanceSquared)
                {
                    BestDistanceSquared = DistanceSquared;
                    BestKey = Key;
                }
            }

            if (BestKey >= 0.0f)
            {
                Context.BeginEdit("Insert Spline Point");

                SSplinePoint NewPoint;
                NewPoint.Location = Spline.EvaluatePosition(BestKey);
                NewPoint.Scale = Spline.EvaluateScale(BestKey);
                NewPoint.Roll = Spline.EvaluateRoll(BestKey);
                NewPoint.TangentMode = ESplineTangentMode::Auto;

                const int32 Segment = Math::Clamp((int32)Math::Floor(BestKey), 0, NumSegments - 1);
                const int32 InsertAt = Segment + 1;

                Spline.Points.Insert(NewPoint, InsertAt);
                Spline.UpdateTangents();
                Context.SelectSubElement(PackSplineHandle(InsertAt, ESplineHandle::Point));

                Context.MarkDirty();
                Context.EndEdit();
                return;
            }
        }

        if (SelectedPoint == Constants::kIndexNone)
        {
            return;
        }

        if (Context.bInputEnabled && !ImGui::GetIO().WantTextInput
            && (ImGui::IsKeyPressed(ImGuiKey_Delete) || ImGui::IsKeyPressed(ImGuiKey_Backspace)))
        {
            Context.BeginEdit("Delete Spline Point");

            Spline.Points.RemoveAt(SelectedPoint);
            Spline.UpdateTangents();
            Context.ClearSubElementSelection();

            Context.MarkDirty();
            Context.EndEdit();
            return;
        }

        DrawPointPanel(Context, Spline, ToWorld(Spline.Points[SelectedPoint].Location), SelectedPoint);
    }
}
