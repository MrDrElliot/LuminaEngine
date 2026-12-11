#include "RuntimePCH.h"
#include "ModelPrimitives.h"

#include <cmath>

#include "Containers/Algorithm.h"
#include "Core/Math/Hash/Hash.h"

namespace Lumina
{
    namespace
    {
        constexpr float kMinExtent = 0.001f;

        // Every authored field packed without padding gaps, so the hash never reads indeterminate bytes.
        struct FPrimitiveParams
        {
            float  SizeX, SizeY, SizeZ;
            float  Thickness;
            float  UVScale;
            int32  RadialSegments;
            int32  RingSegments;
            int32  Steps;
            uint8  Shape;
            uint8  Pivot;
            uint16 Padding;
        };

        // A radius of zero is a pole, which only the first or last row may be.
        struct FLatheRow
        {
            float Radius;
            float Y;
        };

        struct FLatheParams
        {
            float RadiusX    = 1.0f;
            float RadiusZ    = 1.0f;
            int32 Segments   = 16;
            float InvUVScale = 1.0f;
            bool  bInward    = false;
        };

        // Rows run top to bottom, and each ring stores its vertices in increasing angle from +X toward +Z.
        void BuildLathe(SPolyMesh& M, TSpan<const FLatheRow> Rows, const FLatheParams& P, TVector<TVector<uint32>>& OutRings)
        {
            const int32 N = P.Segments;
            const float ArcRadius = (P.RadiusX + P.RadiusZ) * 0.5f;

            OutRings.Reset();
            TVector<float> RowV;
            float ArcLength = 0.0f;
            for (int32 Row = 0; Row < Rows.Num(); ++Row)
            {
                if (Row > 0)
                {
                    const float DR = (Rows[Row].Radius - Rows[Row - 1].Radius) * ArcRadius;
                    const float DY = Rows[Row].Y - Rows[Row - 1].Y;
                    ArcLength += std::sqrt(DR * DR + DY * DY);
                }
                RowV.Add((Rows[0].Y - ArcLength) * P.InvUVScale);

                TVector<uint32>& Ring = OutRings.AddDefaultedGetRef();
                if (Rows[Row].Radius <= 0.0f)
                {
                    Ring.Add(M.AddVertex(FVector3(0.0f, Rows[Row].Y, 0.0f)));
                    continue;
                }

                for (int32 Slice = 0; Slice < N; ++Slice)
                {
                    const float Angle = Math::TwoPi<float>() * float(Slice) / float(N);
                    Ring.Add(M.AddVertex(FVector3(Rows[Row].Radius * P.RadiusX * std::cos(Angle), Rows[Row].Y,
                                                  Rows[Row].Radius * P.RadiusZ * std::sin(Angle))));
                }
            }

            const auto U = [&](float Slice) { return Math::TwoPi<float>() * Slice / float(N) * ArcRadius * P.InvUVScale; };

            for (int32 Row = 0; Row + 1 < OutRings.Num(); ++Row)
            {
                const TVector<uint32>& Upper = OutRings[Row];
                const TVector<uint32>& Lower = OutRings[Row + 1];
                const float V0 = RowV[Row];
                const float V1 = RowV[Row + 1];

                for (int32 Slice = 0; Slice < N; ++Slice)
                {
                    const int32 Next = (Slice + 1) % N;
                    const float S = float(Slice);

                    TVector<uint32>   Face;
                    TVector<FVector2> UVs;
                    if (Upper.Num() == 1)
                    {
                        Face = { Upper[0], Lower[Next], Lower[Slice] };
                        UVs  = { FVector2(U(S + 0.5f), V0), FVector2(U(S + 1.0f), V1), FVector2(U(S), V1) };
                    }
                    else if (Lower.Num() == 1)
                    {
                        Face = { Upper[Slice], Upper[Next], Lower[0] };
                        UVs  = { FVector2(U(S), V0), FVector2(U(S + 1.0f), V0), FVector2(U(S + 0.5f), V1) };
                    }
                    else
                    {
                        Face = { Upper[Slice], Upper[Next], Lower[Next], Lower[Slice] };
                        UVs  = { FVector2(U(S), V0), FVector2(U(S + 1.0f), V0), FVector2(U(S + 1.0f), V1), FVector2(U(S), V1) };
                    }

                    if (P.bInward)
                    {
                        Algo::Reverse(Face);
                        Algo::Reverse(UVs);
                    }
                    M.AddFace(Face, UVs);
                }
            }
        }

        // A ring in increasing angle faces down, so an upward cap walks it backwards.
        void AddCap(SPolyMesh& M, const TVector<uint32>& Ring, bool bUpward)
        {
            TVector<uint32> Loop = Ring;
            if (bUpward)
            {
                Algo::Reverse(Loop);
            }
            M.AddFace(Loop);
        }

        void BuildBox(SPolyMesh& M, float HalfX, float Height, float HalfZ)
        {
            const uint32 V[8] =
            {
                M.AddVertex(FVector3(-HalfX, 0.0f,   -HalfZ)),
                M.AddVertex(FVector3( HalfX, 0.0f,   -HalfZ)),
                M.AddVertex(FVector3( HalfX, 0.0f,    HalfZ)),
                M.AddVertex(FVector3(-HalfX, 0.0f,    HalfZ)),
                M.AddVertex(FVector3(-HalfX, Height, -HalfZ)),
                M.AddVertex(FVector3( HalfX, Height, -HalfZ)),
                M.AddVertex(FVector3( HalfX, Height,  HalfZ)),
                M.AddVertex(FVector3(-HalfX, Height,  HalfZ)),
            };

            M.AddFace({ V[7], V[6], V[5], V[4] });
            M.AddFace({ V[0], V[1], V[2], V[3] });
            M.AddFace({ V[3], V[2], V[6], V[7] });
            M.AddFace({ V[1], V[0], V[4], V[5] });
            M.AddFace({ V[2], V[1], V[5], V[6] });
            M.AddFace({ V[0], V[3], V[7], V[4] });
        }

        void BuildPlane(SPolyMesh& M, float HalfX, float HalfZ)
        {
            const uint32 A = M.AddVertex(FVector3(-HalfX, 0.0f,  HalfZ));
            const uint32 B = M.AddVertex(FVector3( HalfX, 0.0f,  HalfZ));
            const uint32 C = M.AddVertex(FVector3( HalfX, 0.0f, -HalfZ));
            const uint32 D = M.AddVertex(FVector3(-HalfX, 0.0f, -HalfZ));
            M.AddFace({ A, B, C, D });
        }

        void BuildRamp(SPolyMesh& M, float HalfX, float Height, float HalfZ)
        {
            const uint32 B0 = M.AddVertex(FVector3(-HalfX, 0.0f,   -HalfZ));
            const uint32 B1 = M.AddVertex(FVector3( HalfX, 0.0f,   -HalfZ));
            const uint32 B2 = M.AddVertex(FVector3( HalfX, 0.0f,    HalfZ));
            const uint32 B3 = M.AddVertex(FVector3(-HalfX, 0.0f,    HalfZ));
            const uint32 T0 = M.AddVertex(FVector3(-HalfX, Height, -HalfZ));
            const uint32 T1 = M.AddVertex(FVector3( HalfX, Height, -HalfZ));

            M.AddFace({ B0, B1, B2, B3 });
            M.AddFace({ B1, B0, T0, T1 });
            M.AddFace({ B3, B2, T1, T0 });
            M.AddFace({ B2, B1, T1 });
            M.AddFace({ B0, B3, T0 });
        }

        // The side profile runs counterclockwise in (Z, Y), so the left side faces -X as listed.
        void BuildStairs(SPolyMesh& M, float HalfX, float Height, float HalfZ, int32 Steps)
        {
            const float StepDepth  = (2.0f * HalfZ) / float(Steps);
            const float StepHeight = Height / float(Steps);

            TVector<FVector2> Profile;
            Profile.Add(FVector2(HalfZ, 0.0f));
            for (int32 Step = 0; Step < Steps; ++Step)
            {
                const float ZNear = HalfZ - float(Step) * StepDepth;
                const float YHigh = float(Step + 1) * StepHeight;
                Profile.Add(FVector2(ZNear, YHigh));
                Profile.Add(FVector2(ZNear - StepDepth, YHigh));
            }
            Profile.Add(FVector2(-HalfZ, 0.0f));

            TVector<uint32> Left;
            TVector<uint32> Right;
            for (const FVector2& P : Profile)
            {
                Left.Add(M.AddVertex(FVector3(-HalfX, P.y, P.x)));
                Right.Add(M.AddVertex(FVector3(HalfX, P.y, P.x)));
            }

            const int32 Count = Profile.Num();
            for (int32 k = 0; k < Count; ++k)
            {
                const int32 Next = (k + 1) % Count;
                M.AddFace({ Left[k], Right[k], Right[Next], Left[Next] });
            }

            M.AddFace(Left);
            Algo::Reverse(Right);
            M.AddFace(Right);
        }

        void BuildTorus(SPolyMesh& M, float MajorRadius, float TubeRadius, int32 MajorSegments, int32 MinorSegments, float InvUVScale)
        {
            TVector<uint32> Grid;
            Grid.Reserve(MajorSegments * MinorSegments);
            for (int32 Ring = 0; Ring < MajorSegments; ++Ring)
            {
                const float U = Math::TwoPi<float>() * float(Ring) / float(MajorSegments);
                for (int32 Slice = 0; Slice < MinorSegments; ++Slice)
                {
                    const float V = Math::TwoPi<float>() * float(Slice) / float(MinorSegments);
                    Grid.Add(M.AddVertex(FVector3((MajorRadius + TubeRadius * std::cos(V)) * std::cos(U),
                                                  TubeRadius + TubeRadius * std::sin(V),
                                                  (MajorRadius + TubeRadius * std::cos(V)) * std::sin(U))));
                }
            }

            const auto At = [&](int32 Ring, int32 Slice) { return Grid[(Ring % MajorSegments) * MinorSegments + (Slice % MinorSegments)]; };
            const auto UV = [&](int32 Ring, int32 Slice)
            {
                return FVector2(Math::TwoPi<float>() * float(Ring) / float(MajorSegments) * MajorRadius * InvUVScale,
                                Math::TwoPi<float>() * float(Slice) / float(MinorSegments) * TubeRadius * InvUVScale);
            };

            for (int32 Ring = 0; Ring < MajorSegments; ++Ring)
            {
                for (int32 Slice = 0; Slice < MinorSegments; ++Slice)
                {
                    const uint32 Face[4] = { At(Ring, Slice), At(Ring, Slice + 1), At(Ring + 1, Slice + 1), At(Ring + 1, Slice) };
                    const FVector2 UVs[4] = { UV(Ring, Slice), UV(Ring, Slice + 1), UV(Ring + 1, Slice + 1), UV(Ring + 1, Slice) };
                    M.AddFace(Face, UVs);
                }
            }
        }

        void BuildArch(SPolyMesh& M, float HalfX, float Height, float HalfZ, float Thickness, int32 Steps, float InvUVScale)
        {
            const float OuterX = Math::Max(HalfX, kMinExtent);
            const float OuterY = Math::Max(Height, kMinExtent);
            const float InnerX = Math::Max(OuterX - Thickness, kMinExtent);
            const float InnerY = Math::Max(OuterY - Thickness, kMinExtent);

            TVector<uint32> OuterFront, OuterBack, InnerFront, InnerBack;
            for (int32 Step = 0; Step <= Steps; ++Step)
            {
                const float T = Math::Pi<float>() * float(Step) / float(Steps);
                OuterFront.Add(M.AddVertex(FVector3(OuterX * std::cos(T), OuterY * std::sin(T),  HalfZ)));
                OuterBack.Add(M.AddVertex(FVector3(OuterX * std::cos(T), OuterY * std::sin(T), -HalfZ)));
                InnerFront.Add(M.AddVertex(FVector3(InnerX * std::cos(T), InnerY * std::sin(T),  HalfZ)));
                InnerBack.Add(M.AddVertex(FVector3(InnerX * std::cos(T), InnerY * std::sin(T), -HalfZ)));
            }

            const float DepthV0 = -HalfZ * InvUVScale;
            const float DepthV1 =  HalfZ * InvUVScale;
            for (int32 Step = 0; Step < Steps; ++Step)
            {
                const float U0 = Math::Pi<float>() * float(Step) / float(Steps) * OuterX * InvUVScale;
                const float U1 = Math::Pi<float>() * float(Step + 1) / float(Steps) * OuterX * InvUVScale;

                const uint32 Outer[4] = { OuterFront[Step], OuterBack[Step], OuterBack[Step + 1], OuterFront[Step + 1] };
                const FVector2 OuterUV[4] = { FVector2(U0, DepthV1), FVector2(U0, DepthV0), FVector2(U1, DepthV0), FVector2(U1, DepthV1) };
                M.AddFace(Outer, OuterUV);

                const uint32 Inner[4] = { InnerBack[Step], InnerFront[Step], InnerFront[Step + 1], InnerBack[Step + 1] };
                const FVector2 InnerUV[4] = { FVector2(U0, DepthV0), FVector2(U0, DepthV1), FVector2(U1, DepthV1), FVector2(U1, DepthV0) };
                M.AddFace(Inner, InnerUV);
            }

            TVector<uint32> Front = OuterFront;
            TVector<uint32> Back = InnerBack;
            for (int32 Step = Steps; Step >= 0; --Step)
            {
                Front.Add(InnerFront[Step]);
                Back.Add(OuterBack[Step]);
            }
            M.AddFace(Front);
            M.AddFace(Back);

            M.AddFace({ InnerBack[0], OuterBack[0], OuterFront[0], InnerFront[0] });
            M.AddFace({ OuterBack[Steps], InnerBack[Steps], InnerFront[Steps], OuterFront[Steps] });
        }

        void BuildPipe(SPolyMesh& M, float RadiusX, float Height, float RadiusZ, float Thickness, int32 Segments, float InvUVScale)
        {
            const FLatheRow Wall[] = { { 1.0f, Height }, { 1.0f, 0.0f } };

            TVector<TVector<uint32>> Outer;
            BuildLathe(M, Wall, FLatheParams{ RadiusX, RadiusZ, Segments, InvUVScale, false }, Outer);

            TVector<TVector<uint32>> Inner;
            const float InnerX = Math::Max(RadiusX - Thickness, kMinExtent);
            const float InnerZ = Math::Max(RadiusZ - Thickness, kMinExtent);
            BuildLathe(M, Wall, FLatheParams{ InnerX, InnerZ, Segments, InvUVScale, true }, Inner);

            for (int32 Slice = 0; Slice < Segments; ++Slice)
            {
                const int32 Next = (Slice + 1) % Segments;
                M.AddFace({ Outer[0][Slice], Inner[0][Slice], Inner[0][Next], Outer[0][Next] });
                M.AddFace({ Inner[1][Slice], Outer[1][Slice], Outer[1][Next], Inner[1][Next] });
            }
        }

        float GeneratedHeight(const SModelPrimitive& Primitive)
        {
            switch (Primitive.Shape)
            {
                case EModelShape::Plane: return 0.0f;
                case EModelShape::Torus: return 2.0f * Math::Max(Primitive.Thickness, kMinExtent);
                default:                 return Math::Max(Primitive.Size.y, kMinExtent);
            }
        }
    }

    void ModelPrimitives::Build(const SModelPrimitive& Primitive, float UVScale, SPolyMesh& Out)
    {
        Out.Reset();

        const float HalfX      = Math::Max(Primitive.Size.x, kMinExtent) * 0.5f;
        const float HalfZ      = Math::Max(Primitive.Size.z, kMinExtent) * 0.5f;
        const float Height     = Math::Max(Primitive.Size.y, kMinExtent);
        const float Thickness  = Math::Max(Primitive.Thickness, kMinExtent);
        const float InvUVScale = 1.0f / Math::Max(UVScale, kMinExtent);

        const int32 Radial = Math::Clamp(Primitive.RadialSegments, 3, 128);
        const int32 Rings  = Math::Clamp(Primitive.RingSegments, 2, 128);
        const int32 Steps  = Math::Clamp(Primitive.Steps, 1, 128);

        TVector<TVector<uint32>> LatheRings;
        const FLatheParams Lathe{ HalfX, HalfZ, Radial, InvUVScale, false };

        switch (Primitive.Shape)
        {
            case EModelShape::Box:
                BuildBox(Out, HalfX, Height, HalfZ);
                break;

            case EModelShape::Plane:
                BuildPlane(Out, HalfX, HalfZ);
                break;

            case EModelShape::Ramp:
                BuildRamp(Out, HalfX, Height, HalfZ);
                break;

            case EModelShape::Stairs:
                BuildStairs(Out, HalfX, Height, HalfZ, Steps);
                break;

            case EModelShape::Cylinder:
            {
                const FLatheRow Rows[] = { { 1.0f, Height }, { 1.0f, 0.0f } };
                BuildLathe(Out, Rows, Lathe, LatheRings);
                AddCap(Out, LatheRings[0], true);
                AddCap(Out, LatheRings[1], false);
                break;
            }

            case EModelShape::Cone:
            {
                const FLatheRow Rows[] = { { 0.0f, Height }, { 1.0f, 0.0f } };
                BuildLathe(Out, Rows, Lathe, LatheRings);
                AddCap(Out, LatheRings[1], false);
                break;
            }

            case EModelShape::Sphere:
            {
                const float RadiusY = Height * 0.5f;
                TVector<FLatheRow> Rows;
                for (int32 Ring = 0; Ring <= Rings; ++Ring)
                {
                    const float Theta = Math::Pi<float>() * float(Ring) / float(Rings);
                    const bool bPole = Ring == 0 || Ring == Rings;
                    Rows.Add({ bPole ? 0.0f : std::sin(Theta), RadiusY + RadiusY * std::cos(Theta) });
                }
                BuildLathe(Out, Rows, Lathe, LatheRings);
                break;
            }

            case EModelShape::Capsule:
            {
                // The smaller horizontal radius sets the cap height, squashed when the capsule is shorter than two caps.
                const float CapRadius = Math::Max(Math::Min(Math::Min(HalfX, HalfZ), Height * 0.5f), kMinExtent);
                const float Bottom = CapRadius;
                const float Top = Math::Max(Height - CapRadius, CapRadius);
                const int32 HalfRings = Math::Max(Rings / 2, 1);

                TVector<FLatheRow> Rows;
                for (int32 Ring = 0; Ring <= HalfRings; ++Ring)
                {
                    const float Theta = Math::HalfPi<float>() * float(Ring) / float(HalfRings);
                    Rows.Add({ Ring == 0 ? 0.0f : std::sin(Theta), Top + CapRadius * std::cos(Theta) });
                }

                const int32 FirstLower = Top > Bottom + kMinExtent ? 0 : 1;
                for (int32 Ring = FirstLower; Ring <= HalfRings; ++Ring)
                {
                    const float Theta = Math::HalfPi<float>() + Math::HalfPi<float>() * float(Ring) / float(HalfRings);
                    Rows.Add({ Ring == HalfRings ? 0.0f : std::sin(Theta), Bottom + CapRadius * std::cos(Theta) });
                }
                BuildLathe(Out, Rows, Lathe, LatheRings);
                break;
            }

            case EModelShape::Torus:
                BuildTorus(Out, Math::Max(Math::Min(HalfX, HalfZ) - Thickness, kMinExtent), Thickness, Radial, Rings, InvUVScale);
                break;

            case EModelShape::Arch:
                BuildArch(Out, HalfX, Height, HalfZ, Thickness, Steps, InvUVScale);
                break;

            case EModelShape::Pipe:
                BuildPipe(Out, HalfX, Height, HalfZ, Thickness, Radial, InvUVScale);
                break;
        }

        if (Primitive.Pivot == EModelPivot::Center)
        {
            const float Shift = GeneratedHeight(Primitive) * 0.5f;
            for (FVector3& Position : Out.Positions)
            {
                Position.y -= Shift;
            }
        }
    }

    uint32 ModelPrimitives::Hash(const SModelPrimitive& Primitive, float UVScale)
    {
        FPrimitiveParams P{};
        P.SizeX          = Primitive.Size.x;
        P.SizeY          = Primitive.Size.y;
        P.SizeZ          = Primitive.Size.z;
        P.Thickness      = Primitive.Thickness;
        P.UVScale        = UVScale;
        P.RadialSegments = Primitive.RadialSegments;
        P.RingSegments   = Primitive.RingSegments;
        P.Steps          = Primitive.Steps;
        P.Shape          = (uint8)Primitive.Shape;
        P.Pivot          = (uint8)Primitive.Pivot;
        return Lumina::Hash::XXHash::GetHash32(&P, sizeof(P));
    }

    void ModelPrimitives::GetLocalBounds(const SModelPrimitive& Primitive, FVector3& OutMin, FVector3& OutMax)
    {
        const float HalfX  = Math::Max(Primitive.Size.x, kMinExtent) * 0.5f;
        const float HalfZ  = Math::Max(Primitive.Size.z, kMinExtent) * 0.5f;
        const float Height = GeneratedHeight(Primitive);
        const float Base   = Primitive.Pivot == EModelPivot::Center ? -Height * 0.5f : 0.0f;

        OutMin = FVector3(-HalfX, Base, -HalfZ);
        OutMax = FVector3( HalfX, Base + Height, HalfZ);
    }

    const char* ModelPrimitives::GetShapeName(EModelShape Shape)
    {
        switch (Shape)
        {
            case EModelShape::Box:      return "Box";
            case EModelShape::Plane:    return "Plane";
            case EModelShape::Ramp:     return "Ramp";
            case EModelShape::Stairs:   return "Stairs";
            case EModelShape::Cylinder: return "Cylinder";
            case EModelShape::Cone:     return "Cone";
            case EModelShape::Sphere:   return "Sphere";
            case EModelShape::Capsule:  return "Capsule";
            case EModelShape::Torus:    return "Torus";
            case EModelShape::Arch:     return "Arch";
            case EModelShape::Pipe:     return "Pipe";
        }
        return "Shape";
    }
}
