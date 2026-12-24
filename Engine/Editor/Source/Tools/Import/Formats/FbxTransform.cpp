#include "EditorPCH.h"
#include "FbxReader.h"

#include <cmath>
#include <numbers>

namespace Lumina::Import
{
    namespace
    {
        constexpr double kDegreesToRadians = std::numbers::pi / 180.0;
        constexpr int32  kSphericOrder     = 6;

        // The axes of each order from the first one turned around to the last, by the number the format has for it.
        constexpr int32  kOrders[kSphericOrder][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 2, 0 }, { 1, 0, 2 }, { 2, 0, 1 }, { 2, 1, 0 } };

        FDoubleQuat AroundAxis(int32 Axis, double Degrees)
        {
            const double Half = Degrees * (kDegreesToRadians * 0.5);
            FDVector3 Imaginary(0.0);
            Imaginary[Axis] = std::sin(Half);
            return FDoubleQuat(std::cos(Half), Imaginary.x, Imaginary.y, Imaginary.z);
        }

        struct FPropertyName
        {
            FStringView   Name;
            ENodeProperty Property;
        };

        constexpr FPropertyName kPropertyNames[] =
        {
            { "Lcl Translation",           ENodeProperty::Translation },
            { "Lcl Rotation",              ENodeProperty::Rotation },
            { "Lcl Scaling",               ENodeProperty::Scaling },
            { "PreRotation",               ENodeProperty::PreRotation },
            { "PostRotation",              ENodeProperty::PostRotation },
            { "RotationOffset",            ENodeProperty::RotationOffset },
            { "RotationPivot",             ENodeProperty::RotationPivot },
            { "ScalingOffset",             ENodeProperty::ScalingOffset },
            { "ScalingPivot",              ENodeProperty::ScalingPivot },
            { "RotationOrder",             ENodeProperty::RotationOrder },
            { "RotationActive",            ENodeProperty::RotationActive },
            { "RotationSpaceForLimitOnly", ENodeProperty::RotationSpaceForLimitOnly },
            { "InheritType",               ENodeProperty::InheritType },
            { "GeometricTranslation",      ENodeProperty::GeometricTranslation },
            { "GeometricRotation",         ENodeProperty::GeometricRotation },
            { "GeometricScaling",          ENodeProperty::GeometricScaling },
        };
    }

    FDoubleQuat EulerToQuat(const FDVector3& Degrees, int32 Order)
    {
        if (Order < 0 || Order >= kSphericOrder)
        {
            return FDoubleQuat(1.0, 0.0, 0.0, 0.0);
        }
        const int32* Axes = kOrders[Order];
        return AroundAxis(Axes[2], Degrees[Axes[2]]) * AroundAxis(Axes[1], Degrees[Axes[1]]) * AroundAxis(Axes[0], Degrees[Axes[0]]);
    }

    FDVector3 QuatToEuler(const FDoubleQuat& Rotation, int32 Order)
    {
        constexpr double kGimbalLock = 0.999999999;
        FDVector3 Degrees(0.0);
        if (Order < 0 || Order >= kSphericOrder)
        {
            return Degrees;
        }

        const FDVector3 Q(Rotation.x, Rotation.y, Rotation.z);
        const double W     = Rotation.w;
        const int32  First = kOrders[Order][0];
        const int32  Mid   = kOrders[Order][1];
        const int32  Last  = kOrders[Order][2];
        const double Sign  = Mid == (First + 1) % 3 ? 1.0 : -1.0;
        const double Sine  = 2.0 * (W * Q[Mid] - Sign * Q[First] * Q[Last]);
        if (std::abs(Sine) < kGimbalLock)
        {
            Degrees[Mid]   = std::asin(Sine);
            Degrees[Last]  = std::atan2(2.0 * (W * Q[Last] + Sign * Q[First] * Q[Mid]), 2.0 * (W * W + Q[First] * Q[First]) - 1.0);
            Degrees[First] = std::atan2(2.0 * (W * Q[First] + Sign * Q[Mid] * Q[Last]), 2.0 * (W * W + Q[Last] * Q[Last]) - 1.0);
        }
        else
        {
            Degrees[Mid]  = std::copysign(std::numbers::pi * 0.5, Sine);
            Degrees[Last] = std::atan2(-Sign * 2.0 * Sine * (W * Q[First] - Sign * Q[Mid] * Q[Last]), 2.0 * Sine * (W * Q[Mid] + Sign * Q[First] * Q[Last]));
        }
        return Degrees / kDegreesToRadians;
    }

    ENodeProperty FindNodeProperty(FStringView Name)
    {
        const FPropertyName* Found = Algo::FindIf(kPropertyNames, [=](const FPropertyName& Entry) { return Entry.Name == Name; });
        return Found != std::end(kPropertyNames) ? Found->Property : ENodeProperty::Count;
    }

    FNodeProperties::FNodeProperties()
    {
        Algo::Fill(Values, FDVector3(0.0));
        (*this)[ENodeProperty::Scaling]          = FDVector3(1.0);
        (*this)[ENodeProperty::GeometricScaling] = FDVector3(1.0);
        (*this)[ENodeProperty::RotationActive]   = FDVector3(1.0);
        (*this)[ENodeProperty::InheritType]      = FDVector3(-1.0);
    }

    int32 FNodeProperties::RotationOrder() const
    {
        const double Order = (*this)[ENodeProperty::RotationOrder].x;
        return Order >= 0.0 && Order <= kSphericOrder ? static_cast<int32>(Order) : 0;
    }

    bool FNodeProperties::HasPivots() const
    {
        const FDVector3 Zero(0.0);
        return (*this)[ENodeProperty::RotationOffset] != Zero || (*this)[ENodeProperty::RotationPivot] != Zero
            || (*this)[ENodeProperty::ScalingOffset] != Zero || (*this)[ENodeProperty::ScalingPivot] != Zero;
    }

    FDVector3 FNodeProperties::Translation(const FDVector3& ParentScale) const
    {
        const FDVector3 Own = (*this)[ENodeProperty::Translation] * ParentScale;
        if (!HasPivots())
        {
            return Own;
        }
        const FDVector3 ScalingPivot  = (*this)[ENodeProperty::ScalingPivot];
        const FDVector3 RotationPivot = (*this)[ENodeProperty::RotationPivot];
        const FDVector3 Unturned      = ScalingPivot - ScalingPivot * (*this)[ENodeProperty::Scaling] + (*this)[ENodeProperty::ScalingOffset] - RotationPivot;
        return Rotation() * Unturned + RotationPivot + (*this)[ENodeProperty::RotationOffset] + Own;
    }

    FDoubleQuat FNodeProperties::Rotation() const
    {
        // Without a space of its own, a node ignores everything but its plain rotation.
        const bool bOwnSpace = (*this)[ENodeProperty::RotationActive].x != 0.0 && (*this)[ENodeProperty::RotationSpaceForLimitOnly].x == 0.0;
        const FDVector3& Own = (*this)[ENodeProperty::Rotation];
        if (!bOwnSpace)
        {
            return EulerToQuat(Own, 0);
        }

        const FDVector3 Zero(0.0);
        const FDVector3& Before = (*this)[ENodeProperty::PreRotation];
        const FDVector3& After  = (*this)[ENodeProperty::PostRotation];
        FDoubleQuat Turned = EulerToQuat(Own, RotationOrder());
        Turned = Before != Zero ? EulerToQuat(Before, 0) * Turned : Turned;
        return After != Zero ? Turned * Math::Conjugate(EulerToQuat(After, 0)) : Turned;
    }

    FFbxFile::FTransform FNodeProperties::Transform(const FDVector3& ParentScale) const
    {
        return { Translation(ParentScale), Rotation(), (*this)[ENodeProperty::Scaling] };
    }

    FDoubleMatrix4 FFbxFile::FTransform::ToMatrix() const
    {
        FDoubleMatrix4 Matrix = Math::ToMatrix4(Rotation);
        for (int32 Axis = 0; Axis < 3; ++Axis)
        {
            Matrix[Axis] = Matrix[Axis] * Scale[Axis];
        }
        Matrix[3] = FDVector4(Translation.x, Translation.y, Translation.z, 1.0);
        return Matrix;
    }
}
