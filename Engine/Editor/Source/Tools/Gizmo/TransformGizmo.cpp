#include "EditorPCH.h"
#include "TransformGizmo.h"

#include "Core/Math/SIMD/VTransform8.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/EditorColors.h"

namespace Lumina
{
    namespace
    {
        // Pixels at a UI scale of one, with a cap that keeps the gizmo inside a small viewport.
        constexpr float kAxisPixels       = 92.0f;
        constexpr float kViewportShare    = 0.095f;
        constexpr float kMaxViewportShare = 0.2f;
        constexpr float kGrabPixels       = 8.0f;
        constexpr float kLinePixels       = 2.5f;

        // Everything else is in axis lengths, so the shapes keep their proportions.
        constexpr float kCenterRadius   = 0.085f;
        constexpr float kShaftStart     = 0.13f;
        constexpr float kShaftEnd       = 0.80f;
        constexpr float kConeRadius     = 0.062f;
        constexpr float kBoxHalfSize    = 0.05f;
        constexpr float kPlaneStart     = 0.26f;
        constexpr float kPlaneEnd       = 0.48f;
        constexpr float kRingRadius     = 0.94f;
        constexpr float kViewRingRadius = 1.14f;

        // A plane is picked over an axis line only when the line is further off than this share of the grab distance.
        constexpr float kPlaneBias = 0.5f;

        // Below this much of a ring's normal facing the camera, its plane is too thin to aim at.
        constexpr float kEdgeOnFacing = 0.2f;

        // The closest a cursor may come to an axis's vanishing point, where a pixel is worth an unbounded distance.
        constexpr float kVanishingMargin = 0.01f;

        constexpr int32 kNumAxes      = 3;
        constexpr int32 kRingSegments = 64;
        constexpr int32 kRingPoints   = kRingSegments + SIMD::VFloat8::Width;
        constexpr int32 kConePoints   = 16;

        constexpr FVector4 kCenterColor = FVector4(0.92f, 0.93f, 0.95f, 0.85f);

        // Runs on past the full circle, so a batch may start at any segment and still load its end points.
        struct FUnitCircle
        {
            alignas(32) float Cos[kRingPoints];
            alignas(32) float Sin[kRingPoints];
        };

        constexpr FUnitCircle kUnitCircle = []
        {
            FUnitCircle Circle{};
            for (int32 Point = 0; Point < kRingPoints; ++Point)
            {
                const float Radians = Math::TwoPi<float>() * static_cast<float>(Point % kRingSegments) / static_cast<float>(kRingSegments);
                Circle.Cos[Point] = Math::Cos(Radians);
                Circle.Sin[Point] = Math::Sin(Radians);
            }
            return Circle;
        }();

        ImVec2 ToImVec2(FVector2 V) { return ImVec2(V.x, V.y); }

        // Pixels times depth, which stays linear in world space, so a whole shape is projected from a few vectors.
        FVector3 ToDepthPixels(const FVisualizerView& View, const FVector4& World)
        {
            const FVector4 Clip = View.ViewProjection * World;
            const FVector2 Half(View.Size.x * 0.5f, View.Size.y * 0.5f);
            return FVector3(Clip.x * Half.x + Clip.w * (View.Origin.x + Half.x), Clip.w * (View.Origin.y + Half.y) - Clip.y * Half.y, Clip.w);
        }

        FVector3 PointToDepthPixels(const FVisualizerView& View, const FVector3& Point)         { return ToDepthPixels(View, FVector4(Point, 1.0f)); }
        FVector3 DirectionToDepthPixels(const FVisualizerView& View, const FVector3& Direction) { return ToDepthPixels(View, FVector4(Direction, 0.0f)); }

        FVector2 ToPixel(const FVector3& DepthPixels)
        {
            return FVector2(DepthPixels.x, DepthPixels.y) / Math::Max(DepthPixels.z, 1e-6f);
        }

        // How far the pixel of a point moves for each step of Direction it takes.
        FVector2 PixelRate(const FVector3& Point, const FVector3& Direction)
        {
            return (FVector2(Direction.x, Direction.y) - ToPixel(Point) * Direction.z) / Point.z;
        }

        float SnapTo(float Value, float Step)
        {
            return Step > 0.0f ? Math::Round(Value / Step) * Step : Value;
        }

        // Counted from one, so the starting size is always a step, and stopping short of zero.
        float SnapScaleFactor(float Factor, float Step)
        {
            if (Step <= 0.0f)
            {
                return Math::Max(Factor, FGizmoDelta::kMinScale);
            }
            const float Smallest = Math::Ceil((FGizmoDelta::kMinScale - 1.0f) / Step);
            return 1.0f + Math::Max(Math::Round((Factor - 1.0f) / Step), Smallest) * Step;
        }

        float WrapRadians(float Radians)
        {
            return Radians - Math::TwoPi<float>() * Math::Round(Radians / Math::TwoPi<float>());
        }

        bool IsAxis(EGizmoHandle Handle)  { return Handle <= EGizmoHandle::AxisZ; }
        bool IsPlane(EGizmoHandle Handle) { return Handle >= EGizmoHandle::PlaneX && Handle <= EGizmoHandle::PlaneZ; }

        // An axis's own index, and for a plane the index of the axis it faces.
        int32 AxisIndex(EGizmoHandle Handle) { return static_cast<int32>(Handle) % kNumAxes; }

        EGizmoHandle AxisHandle(int32 Axis)  { return static_cast<EGizmoHandle>(Axis); }
        EGizmoHandle PlaneHandle(int32 Axis) { return static_cast<EGizmoHandle>(Axis + kNumAxes); }

        // Where the cursor falls along a world axis through Anchor, solved on screen so the grabbed point stays under it.
        bool DistanceAlongAxis(const FVisualizerView& View, const FVector3& Anchor, const FVector3& Axis, FVector2 Mouse, float& OutDistance)
        {
            const FVector3 Point = PointToDepthPixels(View, Anchor);
            if (Point.z <= 1e-5f)
            {
                return false;
            }

            const FVector3 Direction = DirectionToDepthPixels(View, Axis);
            const FVector2 Rate = PixelRate(Point, Direction);
            const float PixelsPerUnit = Math::Length(Rate);
            if (PixelsPerUnit < 1e-8f)
            {
                return false;
            }

            const float Along = Math::Dot(Mouse - ToPixel(Point), Rate) / PixelsPerUnit;
            const float AtAnchor = PixelsPerUnit * Point.z;
            const float Remaining = AtAnchor - Along * Direction.z;
            if (Remaining < AtAnchor * kVanishingMargin)
            {
                return false;
            }
            OutDistance = Along * Point.z / Remaining;
            return true;
        }

        // Where the cursor's ray meets a plane through Anchor, as an offset from it.
        bool OffsetOnPlane(const FVisualizerView& View, const FVector3& Anchor, const FVector3& Normal, FVector2 Mouse, FVector3& OutOffset)
        {
            FVector3 RayOrigin, RayDirection;
            View.ScreenToRay(ToImVec2(Mouse), RayOrigin, RayDirection);

            const float Facing = Math::Dot(RayDirection, Normal);
            if (Math::Abs(Facing) < kVanishingMargin)
            {
                return false;
            }

            const FVector3 ToAnchor = Anchor - RayOrigin;
            const float Distance = Math::Dot(ToAnchor, Normal) / Facing;
            if (Distance <= 0.0f && !View.bOrthographic)
            {
                return false;
            }
            OutOffset = RayDirection * Distance - ToAnchor;
            return true;
        }

        float DistanceToSegment(FVector2 Point, FVector2 Start, FVector2 End)
        {
            const FVector2 Along = End - Start;
            const float LengthSquared = Math::Max(Math::Dot(Along, Along), 1e-6f);
            return Math::Length(Point - Start - Along * Math::Saturate(Math::Dot(Point - Start, Along) / LengthSquared));
        }

        // One view's gizmo this frame. Pivot and Axes are in depth pixels, an axis reaching one gizmo length.
        struct FLayout
        {
            FVector3 Location;
            FVector3 Directions[kNumAxes];
            FVector3 ToCamera;

            FVector3 Pivot;
            FVector3 Axes[kNumAxes];

            // The end of each axis nearer the camera, where the plane handles and visible box faces are.
            float    Side[kNumAxes];

            FVector2 Center;
            float    Length = 1.0f;
            float    Pixels = 1.0f;
            float    UIScale = 1.0f;

            NODISCARD FVector2 At(int32 Axis, float Distance) const { return ToPixel(Pivot + Axes[Axis] * Distance); }

            // Fades a handle out as it turns end on, where a pixel of cursor would mean a long way.
            NODISCARD float AxisVisibility(int32 Axis) const
            {
                const float Facing = Math::Dot(Directions[Axis], ToCamera);
                return Math::SmoothStep(0.10f, 0.24f, Math::Sqrt(Math::Max(1.0f - Facing * Facing, 0.0f)));
            }

            NODISCARD float PlaneVisibility(int32 Axis) const
            {
                return Math::SmoothStep(0.10f, 0.26f, Math::Abs(Math::Dot(Directions[Axis], ToCamera)));
            }

            NODISCARD float VisibilityOf(EGizmoHandle Handle) const
            {
                return IsAxis(Handle) ? AxisVisibility(AxisIndex(Handle)) : IsPlane(Handle) ? PlaneVisibility(AxisIndex(Handle)) : 1.0f;
            }
        };

        bool BuildLayout(const FVisualizerView& View, const FVector3& Location, const FQuat& Axes, FLayout& Out)
        {
            Out.Location = Location;
            Out.Pivot = PointToDepthPixels(View, Location);
            if (Out.Pivot.z <= 1e-5f)
            {
                return false;
            }

            Out.UIScale = ImGuiX::GetUIScale();

            // Grows with a large viewport and never fills a small one.
            const float ViewportPixels = Math::Min(View.Size.x, View.Size.y);
            Out.Pixels = Math::Min(Math::Max(kAxisPixels * Out.UIScale, ViewportPixels * kViewportShare), ViewportPixels * kMaxViewportShare);
            Out.Length = Out.Pixels * View.WorldPerPixelAt(Location);
            Out.Center = ToPixel(Out.Pivot);
            Out.ToCamera = View.DirectionToCamera(Location);
            for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
            {
                FVector3 Unit(0.0f);
                Unit[Axis] = 1.0f;
                Out.Directions[Axis] = Axes * Unit;
                Out.Axes[Axis] = DirectionToDepthPixels(View, Out.Directions[Axis] * Out.Length);
                Out.Side[Axis] = Math::Dot(Out.Directions[Axis], Out.ToCamera) < 0.0f ? -1.0f : 1.0f;
            }

            const float Reach = Out.Pixels * kViewRingRadius;
            return Out.Center.x > View.Origin.x - Reach && Out.Center.x < View.Origin.x + View.Size.x + Reach
                && Out.Center.y > View.Origin.y - Reach && Out.Center.y < View.Origin.y + View.Size.y + Reach;
        }

        // A circle on screen, with how far each point leans toward the camera.
        struct FRing
        {
            alignas(32) float X[kRingPoints];
            alignas(32) float Y[kRingPoints];
            alignas(32) float Facing[kRingPoints];

            // Slightly past the silhouette, so a ring seen square on shows whole rather than flickering in halves.
            static constexpr float kFrontLimit = -0.08f;

            NODISCARD bool IsFront(int32 Segment) const { return Facing[Segment] > kFrontLimit; }
            NODISCARD ImVec2 At(int32 Point) const { return ImVec2(X[Point], Y[Point]); }
        };

        FRing ProjectRing(const FVisualizerView& View, const FLayout& Layout, const FVector3& CenterOffset, const FVector3& U, const FVector3& V, float Radius)
        {
            using namespace SIMD;
            const VVector8 Origin = BroadcastVector8(Layout.Pivot + DirectionToDepthPixels(View, CenterOffset * Layout.Length));
            const VVector8 AlongU = BroadcastVector8(DirectionToDepthPixels(View, U * (Radius * Layout.Length)));
            const VVector8 AlongV = BroadcastVector8(DirectionToDepthPixels(View, V * (Radius * Layout.Length)));
            const VFloat8 FacingU = VFloat8::Broadcast(Math::Dot(U, Layout.ToCamera));
            const VFloat8 FacingV = VFloat8::Broadcast(Math::Dot(V, Layout.ToCamera));

            FRing Ring;
            for (int32 Point = 0; Point < kRingPoints; Point += VFloat8::Width)
            {
                const VFloat8 Cos = VFloat8::LoadAligned(kUnitCircle.Cos + Point);
                const VFloat8 Sin = VFloat8::LoadAligned(kUnitCircle.Sin + Point);
                const VVector8 At = Origin + AlongU * Cos + AlongV * Sin;
                const VFloat8 InverseDepth = Reciprocal(Max(At.Z, VFloat8::Broadcast(1e-6f)));
                (At.X * InverseDepth).StoreAligned(Ring.X + Point);
                (At.Y * InverseDepth).StoreAligned(Ring.Y + Point);
                MulAdd(FacingU, Cos, FacingV * Sin).StoreAligned(Ring.Facing + Point);
            }
            return Ring;
        }

        // The two directions a ring handle is drawn along, a positive turn carrying the first toward the second.
        void RingDirections(const FVisualizerView& View, const FLayout& Layout, EGizmoHandle Handle, FVector3& OutU, FVector3& OutV)
        {
            if (Handle == EGizmoHandle::Center)
            {
                OutU = Math::Normalize(Math::Cross(View.CameraUp, Layout.ToCamera));
                OutV = Math::Cross(Layout.ToCamera, OutU);
                return;
            }
            OutU = Layout.Directions[(AxisIndex(Handle) + 1) % kNumAxes];
            OutV = Layout.Directions[(AxisIndex(Handle) + 2) % kNumAxes];
        }

        float RingRadius(EGizmoHandle Handle) { return Handle == EGizmoHandle::Center ? kViewRingRadius : kRingRadius; }

        FRing ProjectRingHandle(const FVisualizerView& View, const FLayout& Layout, EGizmoHandle Handle)
        {
            FVector3 U, V;
            RingDirections(View, Layout, Handle, U, V);
            return ProjectRing(View, Layout, FVector3(0.0f), U, V, RingRadius(Handle));
        }

        // Pixels from the cursor to the closest part of the ring in front of the pivot.
        float DistanceToRing(const FRing& Ring, FVector2 Mouse)
        {
            using namespace SIMD;
            const VFloat8 MouseX = VFloat8::Broadcast(Mouse.x);
            const VFloat8 MouseY = VFloat8::Broadcast(Mouse.y);
            const VFloat8 FrontLimit = VFloat8::Broadcast(FRing::kFrontLimit);
            const VFloat8 Far = VFloat8::Broadcast(FLT_MAX);

            VFloat8 Closest = Far;
            for (int32 Segment = 0; Segment < kRingSegments; Segment += VFloat8::Width)
            {
                const VFloat8 StartX = VFloat8::LoadAligned(Ring.X + Segment);
                const VFloat8 StartY = VFloat8::LoadAligned(Ring.Y + Segment);
                const VFloat8 AlongX = VFloat8::Load(Ring.X + Segment + 1) - StartX;
                const VFloat8 AlongY = VFloat8::Load(Ring.Y + Segment + 1) - StartY;
                const VFloat8 ToMouseX = MouseX - StartX;
                const VFloat8 ToMouseY = MouseY - StartY;

                const VFloat8 LengthSquared = Max(MulAdd(AlongX, AlongX, AlongY * AlongY), VFloat8::Broadcast(1e-6f));
                const VFloat8 T = Min(Max(MulAdd(ToMouseX, AlongX, ToMouseY * AlongY) / LengthSquared, VFloat8::Zero()), VFloat8::Broadcast(1.0f));
                const VFloat8 OffX = ToMouseX - AlongX * T;
                const VFloat8 OffY = ToMouseY - AlongY * T;
                const VFloat8 Squared = MulAdd(OffX, OffX, OffY * OffY);
                Closest = Min(Closest, Select(CmpGt(VFloat8::LoadAligned(Ring.Facing + Segment), FrontLimit), Squared, Far));
            }
            return Math::Sqrt(HorizontalMin(Closest));
        }

        EGizmoHandle PickRing(const FVisualizerView& View, const FLayout& Layout, FVector2 Mouse)
        {
            EGizmoHandle Closest = EGizmoHandle::None;
            float ClosestDistance = kGrabPixels * Layout.UIScale;
            for (EGizmoHandle Handle : { EGizmoHandle::AxisX, EGizmoHandle::AxisY, EGizmoHandle::AxisZ, EGizmoHandle::Center })
            {
                const float Distance = DistanceToRing(ProjectRingHandle(View, Layout, Handle), Mouse);
                if (Distance < ClosestDistance)
                {
                    ClosestDistance = Distance;
                    Closest = Handle;
                }
            }
            return Closest;
        }

        EGizmoHandle PickMoveOrScale(const FVisualizerView& View, const FLayout& Layout, FVector2 Mouse)
        {
            if (Math::Length(Mouse - Layout.Center) <= kCenterRadius * Layout.Pixels)
            {
                return EGizmoHandle::Center;
            }

            EGizmoHandle Closest = EGizmoHandle::None;
            float ClosestDistance = kGrabPixels * Layout.UIScale;
            const auto Offer = [&](EGizmoHandle Handle, float Distance)
            {
                if (Distance < ClosestDistance && Layout.VisibilityOf(Handle) > 0.5f)
                {
                    ClosestDistance = Distance;
                    Closest = Handle;
                }
            };

            for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
            {
                Offer(AxisHandle(Axis), DistanceToSegment(Mouse, Layout.At(Axis, kShaftStart), Layout.At(Axis, 1.0f)));
            }

            const float PlaneDistance = kGrabPixels * Layout.UIScale * kPlaneBias;
            for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
            {
                FVector3 Offset;
                if (!OffsetOnPlane(View, Layout.Location, Layout.Directions[Axis], Mouse, Offset))
                {
                    continue;
                }
                const auto IsWithin = [&](int32 Other)
                {
                    const float Along = Math::Dot(Offset, Layout.Directions[Other]) * Layout.Side[Other] / Layout.Length;
                    return Along >= kPlaneStart && Along <= kPlaneEnd;
                };
                if (IsWithin((Axis + 1) % kNumAxes) && IsWithin((Axis + 2) % kNumAxes))
                {
                    Offer(PlaneHandle(Axis), PlaneDistance);
                }
            }
            return Closest;
        }

        // ImGui softens the outside edge only of clockwise shapes, and a projected face may wind either way.
        void FillConvex(ImDrawList& DrawList, ImVec2* Points, int32 Num, ImU32 Color)
        {
            float Area = 0.0f;
            for (int32 Index = 0; Index < Num; ++Index)
            {
                const ImVec2& A = Points[Index];
                const ImVec2& B = Points[(Index + 1) % Num];
                Area += A.x * B.y - B.x * A.y;
            }
            if (Area < 0.0f)
            {
                Algo::Reverse(TSpan<ImVec2>(Points, Num));
            }
            DrawList.AddConvexPolyFilled(Points, Num, Color);
        }

        // A dark edge under every line keeps the colors readable over a bright scene.
        void DrawOutlinedLine(ImDrawList& DrawList, FVector2 Start, FVector2 End, const FVector4& Color, float Thickness)
        {
            DrawList.AddLine(ToImVec2(Start), ToImVec2(End), EditorColors::U32(FVector4(0.0f, 0.0f, 0.0f, 0.35f), Color.w), Thickness + 2.0f);
            DrawList.AddLine(ToImVec2(Start), ToImVec2(End), EditorColors::U32(Color), Thickness);
        }

        void DrawCone(ImDrawList& DrawList, const FVisualizerView& View, const FLayout& Layout, int32 Axis, const FVector4& Color)
        {
            const FRing Base = ProjectRing(View, Layout, Layout.Directions[Axis] * kShaftEnd,
                Layout.Directions[(Axis + 1) % kNumAxes], Layout.Directions[(Axis + 2) % kNumAxes], kConeRadius);
            const FVector2 Tip = Layout.At(Axis, 1.0f);
            const FVector2 Along = Tip - Layout.At(Axis, kShaftEnd);

            ImVec2 Disc[kConePoints];
            ImVec2 Sides[3] = { ToImVec2(Tip), {}, {} };
            float Least = FLT_MAX;
            float Most = -FLT_MAX;
            for (int32 Point = 0; Point < kConePoints; ++Point)
            {
                Disc[Point] = Base.At(Point * (kRingSegments / kConePoints));
                const float Across = Along.x * (Disc[Point].y - Tip.y) - Along.y * (Disc[Point].x - Tip.x);
                if (Across < Least)
                {
                    Least = Across;
                    Sides[1] = Disc[Point];
                }
                if (Across > Most)
                {
                    Most = Across;
                    Sides[2] = Disc[Point];
                }
            }

            const bool bBaseShows = Math::Dot(Layout.Directions[Axis], Layout.ToCamera) < 0.0f;
            if (!bBaseShows)
            {
                FillConvex(DrawList, Disc, kConePoints, EditorColors::U32(Color));
            }
            FillConvex(DrawList, Sides, 3, EditorColors::U32(Color));
            if (bBaseShows)
            {
                FillConvex(DrawList, Disc, kConePoints, EditorColors::U32(Color, 1.0f, 0.6f));
            }
        }

        // The eight corners are one batch, bit A of a corner's index picking its end of axis A.
        void DrawBox(ImDrawList& DrawList, const FLayout& Layout, const FVector3& Center, float HalfSize, const FVector4& Color)
        {
            using namespace SIMD;
            const VFloat8 SignX(-1, 1, -1, 1, -1, 1, -1, 1);
            const VFloat8 SignY(-1, -1, 1, 1, -1, -1, 1, 1);
            const VFloat8 SignZ(-1, -1, -1, -1, 1, 1, 1, 1);
            const VVector8 Corners = BroadcastVector8(Center)
                + BroadcastVector8(Layout.Axes[0] * HalfSize) * SignX
                + BroadcastVector8(Layout.Axes[1] * HalfSize) * SignY
                + BroadcastVector8(Layout.Axes[2] * HalfSize) * SignZ;
            const VFloat8 InverseDepth = Reciprocal(Max(Corners.Z, VFloat8::Broadcast(1e-6f)));

            alignas(32) float X[VFloat8::Width];
            alignas(32) float Y[VFloat8::Width];
            (Corners.X * InverseDepth).StoreAligned(X);
            (Corners.Y * InverseDepth).StoreAligned(Y);

            constexpr float kFaceShade[kNumAxes] = { 0.78f, 1.0f, 0.6f };
            for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
            {
                const int32 Face = Layout.Side[Axis] > 0.0f ? 1 << Axis : 0;
                const int32 U = 1 << ((Axis + 1) % kNumAxes);
                const int32 V = 1 << ((Axis + 2) % kNumAxes);
                ImVec2 Quad[4];
                int32 Point = 0;
                for (int32 Corner : { Face, Face | U, Face | U | V, Face | V })
                {
                    Quad[Point++] = ImVec2(X[Corner], Y[Corner]);
                }
                FillConvex(DrawList, Quad, 4, EditorColors::U32(Color, 1.0f, kFaceShade[Axis]));
            }
        }

        // Whole pixel widths let ImGui draw each segment as one textured quad rather than three.
        void DrawArc(ImDrawList& DrawList, TSpan<const ImVec2> Points, ImU32 Color, float Thickness)
        {
            DrawList.AddPolyline(Points.GetData(), Points.Num(), Color, Math::Max(Math::Round(Thickness), 1.0f));
        }

        void DrawRing(ImDrawList& DrawList, const FRing& Ring, const FVector4& Color, float Thickness)
        {
            // Started where the near half begins, so it comes first in one unbroken run and the far half follows it.
            int32 First = 0;
            while (First < kRingSegments && !(Ring.IsFront(First) && !Ring.IsFront((First + kRingSegments - 1) % kRingSegments)))
            {
                ++First;
            }

            ImVec2 Points[kRingSegments + 1];
            int32 NumFront = 0;
            for (int32 Point = 0; Point <= kRingSegments; ++Point)
            {
                const int32 Segment = (First + Point) % kRingSegments;
                Points[Point] = Ring.At(Segment);
                NumFront += Point == NumFront && Ring.IsFront(Segment) ? 1 : 0;
            }

            const TSpan<const ImVec2> All(Points, kRingSegments + 1);
            const TSpan<const ImVec2> Front = All.Left(NumFront);
            if (NumFront < kRingSegments)
            {
                // Faint, so the ring still reads as a circle.
                DrawArc(DrawList, All.Mid(Math::Max(NumFront - 1, 0)), EditorColors::U32(Color, 0.16f), Thickness * 0.6f);
            }
            DrawArc(DrawList, Front, EditorColors::U32(FVector4(0.0f, 0.0f, 0.0f, 0.35f), Color.w), Thickness + 2.0f);
            DrawArc(DrawList, Front, EditorColors::U32(Color), Thickness);
        }

        // The rest of the line an axis drag runs along, stopping at its vanishing point.
        void DrawConstraintLine(ImDrawList& DrawList, const FVisualizerView& View, const FLayout& Layout, int32 Axis)
        {
            const FVector3& Direction = Layout.Axes[Axis];
            const FVector2 Rate = PixelRate(Layout.Pivot, Direction);
            const float PixelsPerAxis = Math::Length(Rate);
            if (PixelsPerAxis < 1e-3f)
            {
                return;
            }

            const float Across = View.Size.x + View.Size.y;
            const float Vanishing = Direction.z != 0.0f ? PixelsPerAxis * Layout.Pivot.z / Direction.z : 0.0f;
            const float Forward  = Vanishing > 0.0f ? Math::Min(Across, Vanishing) : Across;
            const float Backward = Vanishing < 0.0f ? Math::Max(-Across, Vanishing) : -Across;
            const FVector2 Unit = Rate / PixelsPerAxis;
            DrawList.AddLine(ToImVec2(Layout.Center + Unit * Backward), ToImVec2(Layout.Center + Unit * Forward),
                EditorColors::U32(HandleColors::Axes[Axis], 0.45f), Layout.UIScale);
        }

        void DrawReadout(ImDrawList& DrawList, const FLayout& Layout, const char* Text)
        {
            const float Pad = 5.0f * Layout.UIScale;
            const ImVec2 Size = ImGui::CalcTextSize(Text);
            const ImVec2 Min(Layout.Center.x + 18.0f * Layout.UIScale, Layout.Center.y + 18.0f * Layout.UIScale);
            DrawList.AddRectFilled(ImVec2(Min.x - Pad, Min.y - Pad * 0.6f), ImVec2(Min.x + Size.x + Pad, Min.y + Size.y + Pad * 0.6f),
                IM_COL32(14, 16, 20, 205), 4.0f * Layout.UIScale);
            DrawList.AddText(Min, IM_COL32(240, 242, 246, 255), Text);
        }

        // A release belongs to whatever was pressed, such as a marquee that ends over the gizmo.
        bool TakesMouse()
        {
            return ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && !ImGui::IsAnyItemActive()
                && !ImGui::IsMouseReleased(ImGuiMouseButton_Left);
        }

        bool IsHeldOrReleased(ImGuiMouseButton Button)
        {
            return ImGui::IsMouseDown(Button) || ImGui::IsMouseReleased(Button);
        }

        // Scaling always follows the target's own axes, since no transform can hold a scale along any others.
        FQuat AxesFor(const FGizmoSettings& Settings, const FTransform& Target)
        {
            const bool bOwnAxes = Settings.Space == EGizmoSpace::Local || Settings.Operation == EGizmoOperation::Scale;
            return bOwnAxes ? Math::Normalize(Target.GetRotation()) : FQuat::Identity();
        }
    }

    const char* ToString(EGizmoOperation Operation)
    {
        switch (Operation)
        {
        case EGizmoOperation::Translate: return "Translate";
        case EGizmoOperation::Rotate:    return "Rotate";
        case EGizmoOperation::Scale:     return "Scale";
        }
        return "";
    }

    EGizmoOperation NextGizmoOperation(EGizmoOperation Operation)
    {
        return Operation == EGizmoOperation::Scale ? EGizmoOperation::Translate : static_cast<EGizmoOperation>(static_cast<uint8>(Operation) + 1);
    }

    bool FGizmoDelta::IsIdentity() const
    {
        return Translation == FVector3(0.0f) && Rotation == FQuat::Identity() && Scale == FVector3(1.0f);
    }

    FTransform FGizmoDelta::Applied() const
    {
        FTransform Now = Start;
        if (IsIdentity())
        {
            return Now;
        }

        switch (Operation)
        {
        case EGizmoOperation::Translate:
            Now.SetLocation(Start.GetLocation() + Translation);
            break;

        case EGizmoOperation::Rotate:
            Now.SetRotation(Math::Normalize(Rotation * Start.GetRotation()));
            break;

        case EGizmoOperation::Scale:
            {
                FVector3 Scaled = Start.GetScale();
                for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
                {
                    if (Scale[Axis] != 1.0f)
                    {
                        Scaled[Axis] *= Scale[Axis];
                        Scaled[Axis] = Scaled[Axis] < 0.0f ? Math::Min(Scaled[Axis], -kMinScale) : Math::Max(Scaled[Axis], kMinScale);
                    }
                }
                Now.SetScale(Scaled);
            }
            break;
        }
        return Now;
    }

    bool FTransformGizmo::OwnsMouse() const
    {
        return MouseOwnedFrame >= ImGui::GetFrameCount() - 1;
    }

    EGizmoPhase FTransformGizmo::Update(const FVisualizerView& View, const FTransform& Target, const FGizmoSettings& Settings, bool bInEnabled, const FVector3& CameraRide)
    {
        const int32 Frame = ImGui::GetFrameCount();
        const FVector2 Mouse(ImGui::GetMousePos().x, ImGui::GetMousePos().y);
        bEnabled = bInEnabled;

        if (IsDragging())
        {
            MouseOwnedFrame = Frame;
            ImGui::SetNextFrameWantCaptureMouse(true);

            if (ImGuiX::ConsumeKeyPress(ImGuiKey_Escape) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))
            {
                const FTransform Start = Delta.Start;
                Delta = FGizmoDelta{ .Operation = Current.Operation, .Space = Current.Space, .Start = Start };
                Active = EGizmoHandle::None;
                Hovered = EGizmoHandle::None;
                bAwaitingRelease = true;
                return EGizmoPhase::Canceled;
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                Active = EGizmoHandle::None;
                return EGizmoPhase::Ended;
            }
            Solve(View, Mouse, CameraRide);
            return EGizmoPhase::Dragged;
        }

        Hovered = EGizmoHandle::None;
        MouseOwnedFrame = -2;
        Current = Settings;
        Axes = AxesFor(Settings, Target);

        // Until the buttons that canceled a drag are up, letting go of them is not a click on the scene.
        if (bAwaitingRelease)
        {
            MouseOwnedFrame = Frame;
            bAwaitingRelease = IsHeldOrReleased(ImGuiMouseButton_Left) || IsHeldOrReleased(ImGuiMouseButton_Right);
            return EGizmoPhase::Idle;
        }

        FLayout Layout;
        if (!bEnabled || !TakesMouse() || !BuildLayout(View, Target.GetLocation(), Axes, Layout))
        {
            return EGizmoPhase::Idle;
        }

        Hovered = Settings.Operation == EGizmoOperation::Rotate ? PickRing(View, Layout, Mouse) : PickMoveOrScale(View, Layout, Mouse);
        if (Hovered == EGizmoHandle::None)
        {
            return EGizmoPhase::Idle;
        }

        MouseOwnedFrame = Frame;
        if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            return EGizmoPhase::Idle;
        }
        Grab(View, Target, Mouse);
        return EGizmoPhase::Began;
    }

    void FTransformGizmo::Grab(const FVisualizerView& View, const FTransform& Target, FVector2 Mouse)
    {
        FLayout Layout;
        BuildLayout(View, Target.GetLocation(), Axes, Layout);

        Active = Hovered;
        Delta = FGizmoDelta{ .Operation = Current.Operation, .Space = Current.Space, .Start = Target };
        GrabMouse = Mouse;
        GrabLength = Layout.Length;
        GrabDistance = 0.0f;
        GrabOffset = FVector3(0.0f);
        LastAngle = 0.0f;
        TurnedRadians = 0.0f;
        bAlongScreen = false;

        const FVector3 Location = Target.GetLocation();
        const int32 Axis = AxisIndex(Active);
        if (Current.Operation == EGizmoOperation::Rotate)
        {
            DragAxis = Active == EGizmoHandle::Center ? Layout.ToCamera : Layout.Directions[Axis];

            FVector3 Offset(0.0f);
            const float Facing = Math::Dot(DragAxis, Layout.ToCamera);
            bAlongScreen = Math::Abs(Facing) < kEdgeOnFacing || !OffsetOnPlane(View, Location, DragAxis, Mouse, Offset);
            if (!bAlongScreen)
            {
                TurnZero = Math::Normalize(Offset);
                return;
            }

            // Edge on, the ring is a line whose near point moves along it at a known rate.
            const float Radius = RingRadius(Active) * Layout.Length;
            TurnZero = Math::Normalize(Layout.ToCamera - DragAxis * Facing);
            const FVector2 Rate = PixelRate(PointToDepthPixels(View, Location + TurnZero * Radius),
                DirectionToDepthPixels(View, Math::Cross(DragAxis, TurnZero) * Radius));
            ScreenPixels = Math::Max(Math::Length(Rate), 1.0f);
            ScreenDirection = Rate / ScreenPixels;
            return;
        }

        if (Active == EGizmoHandle::Center)
        {
            DragAxis = View.CameraForward;
            bAlongScreen = Current.Operation == EGizmoOperation::Scale;
            ScreenDirection = Math::Normalize(FVector2(1.0f, -1.0f));
            ScreenPixels = Layout.Pixels;
        }
        else if (IsAxis(Active) || Current.Operation == EGizmoOperation::Translate)
        {
            DragAxis = Layout.Directions[Axis];
        }
        else
        {
            const int32 U = (Axis + 1) % kNumAxes;
            const int32 V = (Axis + 2) % kNumAxes;
            DragAxis = Math::Normalize(Layout.Directions[U] * Layout.Side[U] + Layout.Directions[V] * Layout.Side[V]);
        }

        if (Current.Operation == EGizmoOperation::Translate && !IsAxis(Active))
        {
            OffsetOnPlane(View, Location, DragAxis, Mouse, GrabOffset);
        }
        else if (!bAlongScreen)
        {
            DistanceAlongAxis(View, Location, DragAxis, Mouse, GrabDistance);
        }
    }

    // Each solve leaves the last good answer in place when the cursor has none, such as past an axis's vanishing point.
    void FTransformGizmo::Solve(const FVisualizerView& View, FVector2 Mouse, const FVector3& CameraRide)
    {
        const FVector3 Anchor = Delta.Start.GetLocation() + CameraRide;
        switch (Current.Operation)
        {
        case EGizmoOperation::Translate: SolveTranslation(View, Mouse, Anchor); break;
        case EGizmoOperation::Rotate:    SolveRotation(View, Mouse, Anchor);    break;
        case EGizmoOperation::Scale:     SolveScale(View, Mouse, Anchor);       break;
        }
    }

    void FTransformGizmo::SolveTranslation(const FVisualizerView& View, FVector2 Mouse, const FVector3& Anchor)
    {
        const float Step = Current.bSnap ? Current.TranslateStep : 0.0f;
        if (IsAxis(Active))
        {
            float Distance;
            if (DistanceAlongAxis(View, Anchor, DragAxis, Mouse, Distance))
            {
                Delta.Translation = DragAxis * SnapTo(Distance - GrabDistance, Step);
            }
            return;
        }

        FVector3 Offset;
        if (!OffsetOnPlane(View, Anchor, DragAxis, Mouse, Offset))
        {
            return;
        }

        FVector3 Moved = Math::Conjugate(Axes) * (Offset - GrabOffset);
        for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
        {
            Moved[Axis] = IsPlane(Active) && Axis == AxisIndex(Active) ? 0.0f : SnapTo(Moved[Axis], Step);
        }
        Delta.Translation = Axes * Moved;
    }

    void FTransformGizmo::SolveRotation(const FVisualizerView& View, FVector2 Mouse, const FVector3& Anchor)
    {
        if (bAlongScreen)
        {
            TurnedRadians = Math::Dot(Mouse - GrabMouse, ScreenDirection) / ScreenPixels;
        }
        else
        {
            // Too close to the pivot the angle is noise, so the turn waits for the cursor to come back out.
            FVector3 Offset;
            if (!OffsetOnPlane(View, Anchor, DragAxis, Mouse, Offset) || Math::Length(Offset) < GrabLength * 0.03f)
            {
                return;
            }
            const float Angle = Math::Atan2(Math::Dot(Offset, Math::Cross(DragAxis, TurnZero)), Math::Dot(Offset, TurnZero));
            TurnedRadians += WrapRadians(Angle - LastAngle);
            LastAngle = Angle;
        }

        const float Step = Current.bSnap ? Math::Radians(Current.RotateStepDegrees) : 0.0f;
        Delta.Rotation = Math::AngleAxis(SnapTo(TurnedRadians, Step), DragAxis);
    }

    void FTransformGizmo::SolveScale(const FVisualizerView& View, FVector2 Mouse, const FVector3& Anchor)
    {
        float Stretch;
        if (bAlongScreen)
        {
            Stretch = Math::Dot(Mouse - GrabMouse, ScreenDirection) / ScreenPixels;
        }
        else
        {
            float Distance;
            if (!DistanceAlongAxis(View, Anchor, DragAxis, Mouse, Distance))
            {
                return;
            }
            Stretch = (Distance - GrabDistance) / GrabLength;
        }

        const float Factor = SnapScaleFactor(1.0f + Stretch, Current.bSnap ? Current.ScaleStep : 0.0f);
        for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
        {
            const bool bScaled = Active == EGizmoHandle::Center || (Axis == AxisIndex(Active)) == IsAxis(Active);
            Delta.Scale[Axis] = bScaled ? Factor : 1.0f;
        }
    }

    void FTransformGizmo::Draw(ImDrawList& DrawList, const FVisualizerView& View, const FTransform& Target) const
    {
        FLayout Layout;
        if (!BuildLayout(View, Target.GetLocation(), Axes, Layout))
        {
            return;
        }

        DrawList.PushClipRect(View.Origin, ImVec2(View.Origin.x + View.Size.x, View.Origin.y + View.Size.y), true);

        const auto ColorOf = [&](EGizmoHandle Handle)
        {
            FVector4 Color = Handle == EGizmoHandle::Center ? kCenterColor : HandleColors::Axes[AxisIndex(Handle)];
            float Alpha = Layout.VisibilityOf(Handle);
            if (IsDragging())
            {
                Color = Handle == Active ? HandleColors::Active : Color;
                Alpha = Handle == Active ? 1.0f : Alpha * 0.3f;
            }
            else if (Handle == Hovered)
            {
                Color = HandleColors::Hover;
            }
            else if (!bEnabled)
            {
                Alpha *= 0.45f;
            }
            Color.w *= Alpha;
            return Color;
        };
        const auto ThicknessOf = [&](EGizmoHandle Handle)
        {
            return (Handle == GetHandle() ? kLinePixels + 1.0f : kLinePixels) * Layout.UIScale;
        };

        if (IsDragging())
        {
            DrawDragGuides(DrawList, View, Target);
        }

        if (Current.Operation == EGizmoOperation::Rotate)
        {
            for (EGizmoHandle Handle : { EGizmoHandle::Center, EGizmoHandle::AxisX, EGizmoHandle::AxisY, EGizmoHandle::AxisZ })
            {
                DrawRing(DrawList, ProjectRingHandle(View, Layout, Handle), ColorOf(Handle), ThicknessOf(Handle));
            }
            DrawList.PopClipRect();
            return;
        }

        const bool bScaling = Current.Operation == EGizmoOperation::Scale;
        const FVector3 Stretch = bScaling && IsDragging() ? Delta.Scale : FVector3(1.0f);

        for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
        {
            const FVector4 Color = ColorOf(PlaneHandle(Axis));
            if (Color.w <= 0.01f)
            {
                continue;
            }
            const int32 U = (Axis + 1) % kNumAxes;
            const int32 V = (Axis + 2) % kNumAxes;
            const auto Corner = [&](float AlongU, float AlongV)
            {
                return ToImVec2(ToPixel(Layout.Pivot + Layout.Axes[U] * (Layout.Side[U] * AlongU) + Layout.Axes[V] * (Layout.Side[V] * AlongV)));
            };
            ImVec2 Quad[4] = { Corner(kPlaneStart, kPlaneStart), Corner(kPlaneEnd, kPlaneStart), Corner(kPlaneEnd, kPlaneEnd), Corner(kPlaneStart, kPlaneEnd) };
            FillConvex(DrawList, Quad, 4, EditorColors::U32(Color, GetHandle() == PlaneHandle(Axis) ? 0.55f : 0.3f));
            DrawList.AddPolyline(Quad, 4, EditorColors::U32(Color), Layout.UIScale, ImDrawFlags_Closed);
        }

        // Furthest first, so the axis nearest the camera is drawn over the others.
        int32 Order[kNumAxes] = { 0, 1, 2 };
        Algo::Sort(TSpan<int32>(Order, kNumAxes), [&](int32 A, int32 B)
        {
            return Math::Dot(Layout.Directions[A], Layout.ToCamera) < Math::Dot(Layout.Directions[B], Layout.ToCamera);
        });
        for (int32 Axis : Order)
        {
            const FVector4 Color = ColorOf(AxisHandle(Axis));
            if (Color.w <= 0.01f)
            {
                continue;
            }
            const float End = bScaling ? (1.0f - kBoxHalfSize) * Stretch[Axis] : kShaftEnd;
            DrawOutlinedLine(DrawList, Layout.At(Axis, kShaftStart), Layout.At(Axis, End), Color, ThicknessOf(AxisHandle(Axis)));
            if (bScaling)
            {
                DrawBox(DrawList, Layout, Layout.Pivot + Layout.Axes[Axis] * End, kBoxHalfSize, Color);
            }
            else
            {
                DrawCone(DrawList, View, Layout, Axis, Color);
            }
        }

        const FVector4 CenterColor = ColorOf(EGizmoHandle::Center);
        if (bScaling)
        {
            DrawBox(DrawList, Layout, Layout.Pivot, kBoxHalfSize * 1.3f, CenterColor);
        }
        else
        {
            const float Radius = kCenterRadius * Layout.Pixels;
            DrawList.AddCircleFilled(ToImVec2(Layout.Center), Radius, EditorColors::U32(CenterColor, 0.3f));
            DrawList.AddCircle(ToImVec2(Layout.Center), Radius, EditorColors::U32(CenterColor), 0, 1.5f * Layout.UIScale);
        }
        DrawList.PopClipRect();
    }

    void FTransformGizmo::DrawDragGuides(ImDrawList& DrawList, const FVisualizerView& View, const FTransform& Target) const
    {
        FLayout Layout;
        BuildLayout(View, Target.GetLocation(), Axes, Layout);

        constexpr const char* kAxisNames[kNumAxes] = { "X", "Y", "Z" };
        char Text[96] = {};
        int32 Used = 0;

        if (Current.Operation == EGizmoOperation::Rotate)
        {
            const float Radius = RingRadius(Active) * Layout.Length;
            const FVector3 Ninety = Math::Cross(DragAxis, TurnZero);
            const FVector3 AlongZero = DirectionToDepthPixels(View, TurnZero * Radius);
            const FVector3 AlongNinety = DirectionToDepthPixels(View, Ninety * Radius);
            const auto OnRing = [&](float Radians, float Reach)
            {
                return ToPixel(Layout.Pivot + (AlongZero * Math::Cos(Radians) + AlongNinety * Math::Sin(Radians)) * Reach);
            };

            const float Step = Current.bSnap ? Math::Radians(Current.RotateStepDegrees) : 0.0f;
            const float Turned = SnapTo(TurnedRadians, Step);
            const float Sweep = Math::Clamp(Turned, -Math::TwoPi<float>(), Math::TwoPi<float>());

            // Fanned by hand, since soft edges between the slices of a see-through fill would show as spokes.
            const int32 Slices = Math::Max(1, static_cast<int32>(Math::Ceil(Math::Abs(Sweep) / Math::TwoPi<float>() * kRingSegments)));
            const ImU32 Fill = EditorColors::U32(HandleColors::Active, 0.22f);
            const ImVec2 White = ImGui::GetFontTexUvWhitePixel();
            const uint32 First = DrawList._VtxCurrentIdx;
            DrawList.PrimReserve(Slices * 3, Slices + 2);
            DrawList.PrimWriteVtx(ToImVec2(Layout.Center), White, Fill);
            for (int32 Slice = 0; Slice <= Slices; ++Slice)
            {
                DrawList.PrimWriteVtx(ToImVec2(OnRing(Sweep * static_cast<float>(Slice) / static_cast<float>(Slices), 1.0f)), White, Fill);
            }
            for (int32 Slice = 0; Slice < Slices; ++Slice)
            {
                DrawList.PrimWriteIdx(static_cast<ImDrawIdx>(First));
                DrawList.PrimWriteIdx(static_cast<ImDrawIdx>(First + 1 + Slice));
                DrawList.PrimWriteIdx(static_cast<ImDrawIdx>(First + 2 + Slice));
            }

            const float Thickness = 1.5f * Layout.UIScale;
            DrawList.AddLine(ToImVec2(Layout.Center), ToImVec2(OnRing(0.0f, 1.0f)), EditorColors::U32(kCenterColor, 0.6f), Thickness);
            DrawList.AddLine(ToImVec2(Layout.Center), ToImVec2(OnRing(Turned, 1.0f)), EditorColors::U32(HandleColors::Active), Thickness);

            constexpr float kMinTickDegrees = 5.0f;
            if (Current.bSnap && Current.RotateStepDegrees >= kMinTickDegrees)
            {
                const int32 Ticks = static_cast<int32>(360.0f / Current.RotateStepDegrees);
                for (int32 Tick = 0; Tick < Ticks; ++Tick)
                {
                    const float Radians = Step * static_cast<float>(Tick);
                    DrawList.AddLine(ToImVec2(OnRing(Radians, 1.02f)), ToImVec2(OnRing(Radians, 1.09f)), EditorColors::U32(kCenterColor, 0.55f), Layout.UIScale);
                }
            }

            ImFormatString(Text, sizeof(Text), "%.1f\xC2\xB0", Math::Degrees(Turned));
            DrawReadout(DrawList, Layout, Text);
            return;
        }

        const FVector3 Moved = Math::Conjugate(Axes) * (Target.GetLocation() - Delta.Start.GetLocation());
        const bool bMoving = Current.Operation == EGizmoOperation::Translate;
        for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
        {
            const bool bChanges = Active == EGizmoHandle::Center || (Axis == AxisIndex(Active)) == IsAxis(Active);
            if (!bChanges)
            {
                continue;
            }
            if (Active != EGizmoHandle::Center)
            {
                DrawConstraintLine(DrawList, View, Layout, Axis);
            }
            Used += ImFormatString(Text + Used, sizeof(Text) - Used, bMoving ? "%s%s %.3f" : "%s%s \xC3\x97%.3f",
                Used > 0 ? "   " : "", kAxisNames[Axis], bMoving ? Moved[Axis] : Delta.Scale[Axis]);
        }

        ImVec2 Start;
        if (bMoving && View.WorldToScreen(Delta.Start.GetLocation(), Start))
        {
            DrawList.AddLine(Start, ToImVec2(Layout.Center), EditorColors::U32(kCenterColor, 0.5f), Layout.UIScale);
            DrawList.AddCircle(Start, 4.0f * Layout.UIScale, EditorColors::U32(kCenterColor), 0, 1.5f * Layout.UIScale);
        }
        DrawReadout(DrawList, Layout, Text);
    }
}
