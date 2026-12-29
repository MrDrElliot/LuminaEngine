#include "RuntimePCH.h"
#include "WorldDebugInterface.h"

#include "Core/Math/AABB.h"
#include "Core/Math/Math.h"
#include "Core/Math/Transform.h"
#include "Renderer/DebugDrawRenderer.h"
#include "Renderer/Vertex.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/VelocityComponent.h"
#include "World/World.h"

namespace Lumina
{
    #if !defined(LE_SHIPPING)
    namespace
    {
        using FDebug = FDebugDrawRenderer;

        constexpr float kAxisHeadFraction = 0.15f;
        constexpr float kTextLift = 0.15f;

        // Slower than this an entity reads as standing still, and its arrow and label would only clutter it.
        constexpr float kMinShownSpeed = 0.05f;

        FORCEINLINE FDebug::EDepth ToDepth(bool bDepthTest)
        {
            return bDepthTest ? FDebug::DepthTested : FDebug::XRay;
        }

        // The basis the CPU shapes always used, so an arc's start angle lands where it did before.
        void MakePerpendicular(const FVector3& Axis, FVector3& Right, FVector3& Up)
        {
            const FVector3 Reference = Math::Abs(Axis.y) < 0.99f ? FVector3(0.0f, 1.0f, 0.0f) : FVector3(1.0f, 0.0f, 0.0f);
            Right = Math::Normalize(Math::Cross(Reference, Axis));
            Up = Math::Cross(Axis, Right);
        }

        bool MakeBasis(const FVector3& Direction, FVector3& Axis, FVector3& Right, FVector3& Up)
        {
            const float Length = Math::Length(Direction);
            if (!(Length > 1e-8f))
            {
                return false;
            }

            Axis = Direction / Length;
            MakePerpendicular(Axis, Right, Up);
            return true;
        }

        FDebugShapeInstance MakeInstance(const FVector3& Position, const FVector3& AxisX, const FVector3& AxisY, const FVector3& AxisZ,
            const FVector4& Color, float Param0 = 0.0f, float Param1 = 0.0f, float Thickness = 1.0f)
        {
            FDebugShapeInstance Instance;
            Instance.Position  = Position;
            Instance.Color     = PackColor(Color);
            Instance.AxisX     = AxisX;
            Instance.Param0    = Param0;
            Instance.AxisY     = AxisY;
            Instance.Param1    = Param1;
            Instance.AxisZ     = AxisZ;
            Instance.Thickness = Thickness;
            return Instance;
        }

        // Built on the stack and copied once, since the mapped buffer is write-combined and reading it back for the retained copy would stall.
        void Emit(FDebug& Debug, uint32 Stream, const void* Elements, uint32 Count, float Duration)
        {
            if (void* Destination = Debug.Alloc(Stream, Count))
            {
                Memory::Memcpy(Destination, Elements, (size_t)Count * FDebug::GetStride(Stream));
            }
            Debug.Retain(Stream, Elements, Count, Duration);
        }

        void EmitWire(FDebug& Debug, EDebugWireShape Shape, const FDebugShapeInstance& Instance, bool bDepthTest, float Duration)
        {
            Emit(Debug, FDebug::WireStream(Shape, ToDepth(bDepthTest), Instance.Thickness > 1.0f), &Instance, 1, Duration);
        }

        void EmitSolid(FDebug& Debug, EDebugSolidShape Shape, EDebugFillMode Mode, const FDebugShapeInstance& Instance, float Duration)
        {
            Emit(Debug, FDebug::SolidStream(Shape, Mode), &Instance, 1, Duration);
        }

        void EmitLine(FDebug& Debug, const FVector3& Start, const FVector3& End, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
        {
            EmitWire(Debug, EDebugWireShape::Line, MakeInstance(Start, FVector3(0.0f), FVector3(0.0f), End - Start, Color, 0.0f, 0.0f, Thickness), bDepthTest, Duration);
        }

        void EmitArrow(FDebug& Debug, const FVector3& Start, const FVector3& Axis, float Length, const FVector4& Color, float Thickness, bool bDepthTest, float Duration, float HeadSize)
        {
            FVector3 Right, Up;
            MakePerpendicular(Axis, Right, Up);
            EmitWire(Debug, EDebugWireShape::Arrow, MakeInstance(Start, Right, Up, Axis * Length, Color, HeadSize, 0.0f, Thickness), bDepthTest, Duration);
        }
    }
    #endif

    FDebugDrawRenderer* FWorldDebugInterface::GetRenderer() const
    {
        #if !defined(LE_SHIPPING)
        return World != nullptr ? World->GetDebugDraw(Overlay) : nullptr;
        #else
        return nullptr;
        #endif
    }

    void FWorldDebugInterface::DrawLine(const FVector3& Start, const FVector3& End, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (FDebug* Debug = GetRenderer())
        {
            EmitLine(*Debug, Start, End, Color, Thickness, bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawLines(TSpan<const FVector3> Pairs, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FDebug* Debug = GetRenderer();
        if (Debug == nullptr)
        {
            return;
        }

        for (int32 Index = 0; Index + 1 < Pairs.Num(); Index += 2)
        {
            EmitLine(*Debug, Pairs[Index], Pairs[Index + 1], Color, Thickness, bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawPolyline(TSpan<const FVector3> Points, const FVector4& Color, bool bClosed, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FDebug* Debug = GetRenderer();
        if (Debug == nullptr || Points.Num() < 2)
        {
            return;
        }

        for (int32 Index = 0; Index + 1 < Points.Num(); ++Index)
        {
            EmitLine(*Debug, Points[Index], Points[Index + 1], Color, Thickness, bDepthTest, Duration);
        }
        if (bClosed && Points.Num() > 2)
        {
            EmitLine(*Debug, Points[Points.Num() - 1], Points[0], Color, Thickness, bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawBox(const FVector3& Center, const FVector3& HalfExtents, const FQuat& Rotation, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (FDebug* Debug = GetRenderer())
        {
            const FVector3 AxisX = Math::Rotate(Rotation, FVector3(HalfExtents.x, 0.0f, 0.0f));
            const FVector3 AxisY = Math::Rotate(Rotation, FVector3(0.0f, HalfExtents.y, 0.0f));
            const FVector3 AxisZ = Math::Rotate(Rotation, FVector3(0.0f, 0.0f, HalfExtents.z));
            EmitWire(*Debug, EDebugWireShape::Box, MakeInstance(Center, AxisX, AxisY, AxisZ, Color, 0.0f, 0.0f, Thickness), bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawBox(const SAABB& Bounds, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        DrawBox(Bounds.GetCenter(), Bounds.GetSize() * 0.5f, FQuat(1.0f, 0.0f, 0.0f, 0.0f), Color, Thickness, bDepthTest, Duration);
    }

    void FWorldDebugInterface::DrawBoxCorners(const FVector3& Center, const FVector3& HalfExtents, const FQuat& Rotation, const FVector4& Color,
        float CornerFraction, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FDebug* Debug = GetRenderer();
        if (Debug == nullptr)
        {
            return;
        }

        const float Fraction = Math::Clamp(CornerFraction, 0.0f, 0.5f) * 2.0f;
        const FVector3 Axes[3] =
        {
            Math::Rotate(Rotation, FVector3(HalfExtents.x, 0.0f, 0.0f)),
            Math::Rotate(Rotation, FVector3(0.0f, HalfExtents.y, 0.0f)),
            Math::Rotate(Rotation, FVector3(0.0f, 0.0f, HalfExtents.z)),
        };

        for (uint32 Corner = 0; Corner < 8; ++Corner)
        {
            const float Signs[3] = { (Corner & 1u) ? 1.0f : -1.0f, (Corner & 2u) ? 1.0f : -1.0f, (Corner & 4u) ? 1.0f : -1.0f };
            const FVector3 Point = Center + Axes[0] * Signs[0] + Axes[1] * Signs[1] + Axes[2] * Signs[2];
            for (uint32 Axis = 0; Axis < 3; ++Axis)
            {
                EmitLine(*Debug, Point, Point - Axes[Axis] * (Signs[Axis] * Fraction), Color, Thickness, bDepthTest, Duration);
            }
        }
        #endif
    }

    void FWorldDebugInterface::DrawSphere(const FVector3& Center, float Radius, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (Radius <= 0.0f)
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            EmitWire(*Debug, EDebugWireShape::Sphere, MakeInstance(Center, FVector3(Radius, 0.0f, 0.0f), FVector3(0.0f, Radius, 0.0f), FVector3(0.0f, 0.0f, Radius),
                Color, 0.0f, 0.0f, Thickness), bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawCircle(const FVector3& Center, const FVector3& Normal, float Radius, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        DrawArc(Center, Normal, Radius, 0.0f, Math::TwoPi<float>(), Color, Thickness, bDepthTest, Duration);
    }

    void FWorldDebugInterface::DrawArc(const FVector3& Center, const FVector3& Normal, float Radius, float StartAngle, float SweepAngle, const FVector4& Color,
        float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FVector3 Axis, Right, Up;
        if (Radius <= 0.0f || SweepAngle == 0.0f || !MakeBasis(Normal, Axis, Right, Up))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const float Cos = Math::Cos(StartAngle);
            const float Sin = Math::Sin(StartAngle);
            const FVector3 AxisX = (Right * Cos + Up * Sin) * Radius;
            const FVector3 AxisY = (Up * Cos - Right * Sin) * Radius;
            EmitWire(*Debug, EDebugWireShape::Circle, MakeInstance(Center, AxisX, AxisY, Axis * Radius, Color, SweepAngle, 0.0f, Thickness), bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawCylinder(const FVector3& Start, const FVector3& End, float Radius, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FVector3 Axis, Right, Up;
        if (Radius <= 0.0f || !MakeBasis(End - Start, Axis, Right, Up))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            EmitWire(*Debug, EDebugWireShape::Cylinder, MakeInstance((Start + End) * 0.5f, Right * Radius, Up * Radius, (End - Start) * 0.5f,
                Color, 0.0f, 0.0f, Thickness), bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawCone(const FVector3& Apex, const FVector3& Direction, float AngleRadians, float Length, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FVector3 Axis, Right, Up;
        if (Length <= 0.0f || AngleRadians <= 0.0f || AngleRadians >= Math::HalfPi<float>() || !MakeBasis(Direction, Axis, Right, Up))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const float Radius = Math::Tan(AngleRadians) * Length;
            EmitWire(*Debug, EDebugWireShape::Cone, MakeInstance(Apex, Right * Radius, Up * Radius, Axis * Length, Color, 0.0f, 0.0f, Thickness), bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawCapsule(const FVector3& Start, const FVector3& End, float Radius, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (Radius <= 0.0f)
        {
            return;
        }

        FVector3 Axis, Right, Up;
        if (!MakeBasis(End - Start, Axis, Right, Up))
        {
            DrawSphere(Start, Radius, Color, Thickness, bDepthTest, Duration);
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const float HalfLengthInRadii = Math::Length(End - Start) * 0.5f / Radius;
            EmitWire(*Debug, EDebugWireShape::Capsule, MakeInstance((Start + End) * 0.5f, Right * Radius, Up * Radius, Axis * Radius,
                Color, HalfLengthInRadii, 0.0f, Thickness), bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawArrow(const FVector3& Start, const FVector3& Direction, float Length, const FVector4& Color, float Thickness, bool bDepthTest, float Duration, float HeadSize)
    {
        #if !defined(LE_SHIPPING)
        const float DirectionLength = Math::Length(Direction);
        if (Length <= 0.0f || !(DirectionLength > 1e-8f))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            EmitArrow(*Debug, Start, Direction / DirectionLength, Length, Color, Thickness, bDepthTest, Duration, HeadSize);
        }
        #endif
    }

    void FWorldDebugInterface::DrawArrowBetween(const FVector3& Start, const FVector3& End, const FVector4& Color, float Thickness, bool bDepthTest, float Duration, float HeadSize)
    {
        DrawArrow(Start, End - Start, Math::Length(End - Start), Color, Thickness, bDepthTest, Duration, HeadSize);
    }

    void FWorldDebugInterface::DrawPoint(const FVector3& Position, float Size, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (Size <= 0.0f)
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            EmitWire(*Debug, EDebugWireShape::Point, MakeInstance(Position, FVector3(Size, 0.0f, 0.0f), FVector3(0.0f, Size, 0.0f), FVector3(0.0f, 0.0f, Size),
                Color, 0.0f, 0.0f, Thickness), bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawAxes(const FVector3& Origin, const FQuat& Rotation, float Length, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (Length <= 0.0f)
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const float HeadSize = Length * kAxisHeadFraction;
            EmitArrow(*Debug, Origin, Math::Rotate(Rotation, FVector3(1.0f, 0.0f, 0.0f)), Length, FVector4(1.0f, 0.2f, 0.2f, 1.0f), Thickness, bDepthTest, Duration, HeadSize);
            EmitArrow(*Debug, Origin, Math::Rotate(Rotation, FVector3(0.0f, 1.0f, 0.0f)), Length, FVector4(0.2f, 1.0f, 0.2f, 1.0f), Thickness, bDepthTest, Duration, HeadSize);
            EmitArrow(*Debug, Origin, Math::Rotate(Rotation, FVector3(0.0f, 0.0f, 1.0f)), Length, FVector4(0.2f, 0.4f, 1.0f, 1.0f), Thickness, bDepthTest, Duration, HeadSize);
        }
        #endif
    }

    void FWorldDebugInterface::DrawFrustum(const FMatrix4& ViewProjection, float NearDepth, float FarDepth, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FDebug* Debug = GetRenderer();
        if (Debug == nullptr)
        {
            return;
        }

        const FMatrix4 Inverse = Math::Inverse(ViewProjection);
        FVector3 Corners[8];
        for (uint32 Corner = 0; Corner < 8; ++Corner)
        {
            const float X = (Corner == 1 || Corner == 2 || Corner == 5 || Corner == 6) ? 1.0f : -1.0f;
            const float Y = (Corner == 2 || Corner == 3 || Corner == 6 || Corner == 7) ? 1.0f : -1.0f;
            const FVector4 Point = Inverse * FVector4(X, Y, Corner < 4 ? NearDepth : FarDepth, 1.0f);
            Corners[Corner] = FVector3(Point) / Point.w;
        }

        for (uint32 Edge = 0; Edge < 4; ++Edge)
        {
            EmitLine(*Debug, Corners[Edge], Corners[(Edge + 1) % 4], Color, Thickness, bDepthTest, Duration);
            EmitLine(*Debug, Corners[Edge + 4], Corners[(Edge + 1) % 4 + 4], Color, Thickness, bDepthTest, Duration);
            EmitLine(*Debug, Corners[Edge], Corners[Edge + 4], Color, Thickness, bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawGrid(const FVector3& Center, const FQuat& Rotation, float CellSize, int32 CellCount, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FDebug* Debug = GetRenderer();
        if (Debug == nullptr || CellSize <= 0.0f || CellCount <= 0)
        {
            return;
        }

        const FVector3 Right   = Math::Rotate(Rotation, FVector3(1.0f, 0.0f, 0.0f));
        const FVector3 Forward = Math::Rotate(Rotation, FVector3(0.0f, 0.0f, 1.0f));
        const float    Half    = CellSize * (float)CellCount * 0.5f;
        for (int32 Line = 0; Line <= CellCount; ++Line)
        {
            const float Offset = -Half + CellSize * (float)Line;
            EmitLine(*Debug, Center + Right * Offset - Forward * Half, Center + Right * Offset + Forward * Half, Color, Thickness, bDepthTest, Duration);
            EmitLine(*Debug, Center + Forward * Offset - Right * Half, Center + Forward * Offset + Right * Half, Color, Thickness, bDepthTest, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawPlane(const FVector3& Point, const FVector3& Normal, float HalfSize, const FVector4& Color, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FVector3 Axis, Right, Up;
        if (HalfSize <= 0.0f || !MakeBasis(Normal, Axis, Right, Up))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const FVector3 Corners[4] =
            {
                Point + (Right + Up) * HalfSize, Point + (Up - Right) * HalfSize, Point - (Right + Up) * HalfSize, Point + (Right - Up) * HalfSize,
            };
            for (uint32 Edge = 0; Edge < 4; ++Edge)
            {
                EmitLine(*Debug, Corners[Edge], Corners[(Edge + 1) % 4], Color, Thickness, bDepthTest, Duration);
            }
            EmitArrow(*Debug, Point, Axis, HalfSize, Color, Thickness, bDepthTest, Duration, HalfSize * 0.2f);
        }
        #endif
    }

    void FWorldDebugInterface::DrawShapes(TSpan<const SDebugShape> Shapes)
    {
        #if !defined(LE_SHIPPING)
        if (GetRenderer() == nullptr)
        {
            return;
        }

        for (const SDebugShape& S : Shapes)
        {
            switch (S.Shape)
            {
            case EDebugShape::Line:          DrawLine(S.Position, S.Vector, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Box:           DrawBox(S.Position, S.Vector, S.Rotation, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Sphere:        DrawSphere(S.Position, S.Size, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Circle:        DrawCircle(S.Position, S.Vector, S.Size, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Arc:           DrawArc(S.Position, S.Vector, S.Size, S.Angle, S.Sweep, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Cylinder:      DrawCylinder(S.Position, S.Vector, S.Size, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Cone:          DrawCone(S.Position, S.Vector, S.Angle, S.Size, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Capsule:       DrawCapsule(S.Position, S.Vector, S.Size, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Arrow:         DrawArrowBetween(S.Position, S.Vector, S.Color, S.Thickness, S.bDepthTest, S.Duration, S.HeadSize); break;
            case EDebugShape::Point:         DrawPoint(S.Position, S.Size, S.Color, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::Axes:          DrawAxes(S.Position, S.Rotation, S.Size, S.Thickness, S.bDepthTest, S.Duration); break;
            case EDebugShape::SolidBox:      DrawSolidBox(S.Position, S.Vector, S.Rotation, S.Color, S.FillMode, S.Duration); break;
            case EDebugShape::SolidSphere:   DrawSolidSphere(S.Position, S.Size, S.Color, S.FillMode, S.Duration); break;
            case EDebugShape::SolidCylinder: DrawSolidCylinder(S.Position, S.Vector, S.Size, S.Color, S.FillMode, S.Duration); break;
            case EDebugShape::SolidCone:     DrawSolidCone(S.Position, S.Vector, S.Angle, S.Size, S.Color, S.FillMode, S.Duration); break;
            case EDebugShape::SolidCapsule:  DrawSolidCapsule(S.Position, S.Vector, S.Size, S.Color, S.FillMode, S.Duration); break;
            case EDebugShape::SolidCircle:   DrawSolidCircle(S.Position, S.Vector, S.Size, S.Color, S.FillMode, S.Duration); break;
            case EDebugShape::SolidArc:      DrawSolidArc(S.Position, S.Vector, S.Size, S.Angle, S.Sweep, S.Color, S.FillMode, S.Duration); break;
            case EDebugShape::SolidArrow:    DrawSolidArrow(S.Position, S.Vector - S.Position, Math::Length(S.Vector - S.Position), S.Color, S.HeadSize, S.FillMode, S.Duration); break;
            }
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidTriangle(const FVector3& A, const FVector3& B, const FVector3& C, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (FDebug* Debug = GetRenderer())
        {
            const uint32 Packed = PackColor(Color);
            const FSimpleElementVertex Triangle[3] = { { A, Packed }, { B, Packed }, { C, Packed } };
            Emit(*Debug, FDebug::TriangleStream(Mode), Triangle, 1, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidQuad(const FVector3& A, const FVector3& B, const FVector3& C, const FVector3& D, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (FDebug* Debug = GetRenderer())
        {
            const uint32 Packed = PackColor(Color);
            const FSimpleElementVertex Triangles[6] = { { A, Packed }, { B, Packed }, { C, Packed }, { A, Packed }, { C, Packed }, { D, Packed } };
            Emit(*Debug, FDebug::TriangleStream(Mode), Triangles, 2, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidTriangles(TSpan<const SDebugDrawVertex> Vertices, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FDebug* Debug = GetRenderer();
        const uint32 TriangleCount = (uint32)(Vertices.Num() / 3);
        if (Debug == nullptr || TriangleCount == 0)
        {
            return;
        }

        const uint32 Stream = FDebug::TriangleStream(Mode);
        if (FSimpleElementVertex* Out = static_cast<FSimpleElementVertex*>(Debug->Alloc(Stream, TriangleCount)))
        {
            for (uint32 Index = 0; Index < TriangleCount * 3; ++Index)
            {
                Out[Index] = FSimpleElementVertex(Vertices[Index].Position, PackColor(Vertices[Index].Color));
            }
        }

        if (Duration > 0.0f)
        {
            TVector<FSimpleElementVertex> Copy;
            Copy.Reserve(TriangleCount * 3);
            for (uint32 Index = 0; Index < TriangleCount * 3; ++Index)
            {
                Copy.Emplace(Vertices[Index].Position, PackColor(Vertices[Index].Color));
            }
            Debug->Retain(Stream, Copy.GetData(), TriangleCount, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidTriangles(TSpan<const FSimpleElementVertex> Vertices, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        const uint32 TriangleCount = (uint32)(Vertices.Num() / 3);
        if (TriangleCount == 0)
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            Emit(*Debug, FDebug::TriangleStream(Mode), Vertices.GetData(), TriangleCount, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidBox(const FVector3& Center, const FVector3& HalfExtents, const FQuat& Rotation, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (FDebug* Debug = GetRenderer())
        {
            const FVector3 AxisX = Math::Rotate(Rotation, FVector3(HalfExtents.x, 0.0f, 0.0f));
            const FVector3 AxisY = Math::Rotate(Rotation, FVector3(0.0f, HalfExtents.y, 0.0f));
            const FVector3 AxisZ = Math::Rotate(Rotation, FVector3(0.0f, 0.0f, HalfExtents.z));
            EmitSolid(*Debug, EDebugSolidShape::Box, Mode, MakeInstance(Center, AxisX, AxisY, AxisZ, Color), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidSphere(const FVector3& Center, float Radius, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (Radius <= 0.0f)
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            EmitSolid(*Debug, EDebugSolidShape::Sphere, Mode, MakeInstance(Center, FVector3(Radius, 0.0f, 0.0f), FVector3(0.0f, Radius, 0.0f), FVector3(0.0f, 0.0f, Radius), Color), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidCylinder(const FVector3& Start, const FVector3& End, float Radius, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FVector3 Axis, Right, Up;
        if (Radius <= 0.0f || !MakeBasis(End - Start, Axis, Right, Up))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            EmitSolid(*Debug, EDebugSolidShape::Cylinder, Mode, MakeInstance((Start + End) * 0.5f, Right * Radius, Up * Radius, (End - Start) * 0.5f, Color), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidCone(const FVector3& Apex, const FVector3& Direction, float AngleRadians, float Length, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FVector3 Axis, Right, Up;
        if (Length <= 0.0f || AngleRadians <= 0.0f || AngleRadians >= Math::HalfPi<float>() || !MakeBasis(Direction, Axis, Right, Up))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const float Radius = Math::Tan(AngleRadians) * Length;
            EmitSolid(*Debug, EDebugSolidShape::Cone, Mode, MakeInstance(Apex, Right * Radius, Up * Radius, Axis * Length, Color), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidCapsule(const FVector3& Start, const FVector3& End, float Radius, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (Radius <= 0.0f)
        {
            return;
        }

        FVector3 Axis, Right, Up;
        if (!MakeBasis(End - Start, Axis, Right, Up))
        {
            DrawSolidSphere(Start, Radius, Color, Mode, Duration);
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const float HalfLengthInRadii = Math::Length(End - Start) * 0.5f / Radius;
            EmitSolid(*Debug, EDebugSolidShape::Capsule, Mode, MakeInstance((Start + End) * 0.5f, Right * Radius, Up * Radius, Axis * Radius, Color, HalfLengthInRadii), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidCircle(const FVector3& Center, const FVector3& Normal, float Radius, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        DrawSolidArc(Center, Normal, Radius, 0.0f, Math::TwoPi<float>(), Color, Mode, Duration);
    }

    void FWorldDebugInterface::DrawSolidArc(const FVector3& Center, const FVector3& Normal, float Radius, float StartAngle, float SweepAngle, const FVector4& Color, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FVector3 Axis, Right, Up;
        if (Radius <= 0.0f || SweepAngle == 0.0f || !MakeBasis(Normal, Axis, Right, Up))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const float Cos = Math::Cos(StartAngle);
            const float Sin = Math::Sin(StartAngle);
            const FVector3 AxisX = (Right * Cos + Up * Sin) * Radius;
            const FVector3 AxisY = (Up * Cos - Right * Sin) * Radius;
            EmitSolid(*Debug, EDebugSolidShape::Disc, Mode, MakeInstance(Center, AxisX, AxisY, Axis * Radius, Color, SweepAngle), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawSolidArrow(const FVector3& Start, const FVector3& Direction, float Length, const FVector4& Color, float HeadSize, EDebugFillMode Mode, float Duration)
    {
        #if !defined(LE_SHIPPING)
        FVector3 Axis, Right, Up;
        if (Length <= 0.0f || HeadSize <= 0.0f || !MakeBasis(Direction, Axis, Right, Up))
        {
            return;
        }

        if (FDebug* Debug = GetRenderer())
        {
            const float HeadLength = Math::Min(Length * 0.3f, HeadSize * 2.0f);
            EmitSolid(*Debug, EDebugSolidShape::Arrow, Mode, MakeInstance(Start, Right, Up, Axis * Length, Color, HeadLength, HeadSize), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawText(FStringView Text, const FVector4& Color, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (FDebug* Debug = GetRenderer())
        {
            FDebugTextLine Line;
            Line.Text  = FString(Text);
            Line.Color = Color;
            Debug->AddText(Move(Line), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawWorldText(FStringView Text, const FVector3& Location, const FVector4& Color, float Scale, bool bBackground, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (FDebug* Debug = GetRenderer())
        {
            FDebugTextLine Line;
            Line.Text        = FString(Text);
            Line.Color       = Color;
            Line.Location    = Location;
            Line.Scale       = Scale;
            Line.bBackground = bBackground;
            Debug->AddText(Move(Line), Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawVelocity(const FVector3& Position, const FVector3& Velocity, const FVector4& Color, bool bLabel, float Thickness, bool bDepthTest, float Duration)
    {
        #if !defined(LE_SHIPPING)
        const float Speed = Math::Length(Velocity);
        if (!(Speed > 1e-4f))
        {
            return;
        }

        DrawArrow(Position, Velocity, Speed, Color, Thickness, bDepthTest, Duration, Math::Min(0.25f, Speed * 0.3f));
        if (bLabel)
        {
            DrawWorldText(Format("{:.2f} m/s", Speed), Position + Velocity + FVector3(0.0f, kTextLift, 0.0f), Color, 0.8f, true, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawEntity(ECS::FEntity Entity, EDebugEntityParts Parts, const FVector4& Color, float Duration)
    {
        #if !defined(LE_SHIPPING)
        if (World == nullptr || GetRenderer() == nullptr)
        {
            return;
        }

        const ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (!Registry.IsValid(Entity))
        {
            return;
        }

        const FTransform Transform = World->GetEntityTransform(Entity);

        SAABB Bounds;
        if (const SStaticMeshComponent* Mesh = Registry.TryGet<ECS::Read<SStaticMeshComponent>>(Entity))
        {
            Bounds = Mesh->GetAABB();
        }
        else if (const SSkeletalMeshComponent* Skinned = Registry.TryGet<ECS::Read<SSkeletalMeshComponent>>(Entity))
        {
            Bounds = Skinned->GetAABB();
        }
        else if (const SDynamicMeshComponent* Dynamic = Registry.TryGet<ECS::Read<SDynamicMeshComponent>>(Entity))
        {
            Bounds = Dynamic->GetAABB();
        }

        TInlineVector<FVector3, 16> Children;
        if (EnumHasAnyFlags(Parts, EDebugEntityParts::Hierarchy))
        {
            Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
            {
                Children.Add(World->GetEntityTransform(Child).GetLocation());
            });
        }

        const SVelocityComponent* Velocity = Registry.TryGet<ECS::Read<SVelocityComponent>>(Entity);
        const FString Name = EnumHasAnyFlags(Parts, EDebugEntityParts::Name) ? World->GetEntityName(Entity).ToString() : FString();

        FDebugEntityView View;
        View.Location    = Transform.GetLocation();
        View.Rotation    = Transform.GetRotation();
        View.Matrix      = Transform.GetMatrix();
        View.LocalBounds = Bounds.IsValid() ? &Bounds : nullptr;
        View.Velocity    = Velocity != nullptr ? &Velocity->Velocity : nullptr;
        View.Name        = Name;
        View.Children    = Children;
        DrawEntityView(View, Parts, Color, Duration);
        #endif
    }

    void FWorldDebugInterface::DrawEntityView(const FDebugEntityView& View, EDebugEntityParts Parts, const FVector4& Color, float Duration)
    {
        #if !defined(LE_SHIPPING)
        const FVector3 Location   = View.Location;
        const SAABB    WorldBounds = View.LocalBounds != nullptr ? View.LocalBounds->ToWorld(View.Matrix) : SAABB(Location, Location);
        const float    Size        = View.LocalBounds != nullptr ? Math::Max(Math::Length(WorldBounds.GetSize()) * 0.5f, 0.25f) : 0.5f;
        const FVector4 Faded       = FVector4(Color.x, Color.y, Color.z, Color.w * 0.6f);

        if (EnumHasAnyFlags(Parts, EDebugEntityParts::Axes))
        {
            DrawAxes(Location, View.Rotation, Size * 0.6f, 2.0f, false, Duration);
        }

        if (EnumHasAnyFlags(Parts, EDebugEntityParts::Bounds) && View.LocalBounds != nullptr)
        {
            DrawBox(WorldBounds, Color, 1.5f, true, Duration);
        }

        if (EnumHasAnyFlags(Parts, EDebugEntityParts::Velocity) && View.Velocity != nullptr && Math::Length(*View.Velocity) >= kMinShownSpeed)
        {
            DrawVelocity(Location, *View.Velocity, FVector4(1.0f, 0.85f, 0.2f, 1.0f), true, 2.0f, false, Duration);
        }

        if (EnumHasAnyFlags(Parts, EDebugEntityParts::Trail) && View.Trail.Num() > 1)
        {
            DrawPolyline(View.Trail, Faded, false, 1.5f, true, Duration);
        }

        if (EnumHasAnyFlags(Parts, EDebugEntityParts::Hierarchy))
        {
            for (const FVector3& Child : View.Children)
            {
                DrawLine(Location, Child, Faded, 1.0f, false, Duration);
            }
        }

        if (EnumHasAnyFlags(Parts, EDebugEntityParts::Name) && !View.Name.IsEmpty())
        {
            const FVector3 Top = View.LocalBounds != nullptr ? FVector3(WorldBounds.GetCenter().x, WorldBounds.Max.y, WorldBounds.GetCenter().z) : Location + FVector3(0.0f, Size * 0.6f, 0.0f);
            DrawWorldText(View.Name, Top + FVector3(0.0f, kTextLift, 0.0f), Color, 1.0f, true, Duration);
        }
        #endif
    }

    void FWorldDebugInterface::DrawBillboard(int32 ResourceID, const FVector3& Location, float Scale)
    {
        #if !defined(LE_SHIPPING)
        if (World != nullptr)
        {
            World->DrawBillboard(ResourceID, Location, Scale);
        }
        #endif
    }
}
