#include "RuntimePCH.h"
#include "PolyMeshOps.h"

#include "ModelMeshBuild.h"
#include "PolyMeshWork.h"

namespace Lumina
{
    namespace
    {
        template<typename TFunc>
        void ForEachFace(SPolyMesh& Mesh, TSpan<const int32> Faces, TFunc&& Func)
        {
            if (Faces.IsEmpty())
            {
                for (int32 Face = 0; Face < Mesh.NumFaces(); ++Face)
                {
                    Func(Face);
                }
                return;
            }
            for (int32 Face : Faces)
            {
                if (Face >= 0 && Face < Mesh.NumFaces())
                {
                    Func(Face);
                }
            }
        }

        void ClearAutoUV(SPolyMesh& Mesh, int32 Face)
        {
            Mesh.FaceFlags[Face] &= (uint8)~PolyFaceFlags::AutoUV;
        }

        // Faces on automatic UVs get their projected UVs written out before an edit that needs real values.
        void BakeAutoUVs(SPolyMesh& Mesh, int32 Face, float UVScale)
        {
            if ((Mesh.FaceFlags[Face] & PolyFaceFlags::AutoUV) == 0)
            {
                return;
            }
            const FVector3 Normal = Mesh.FaceNormal(Face);
            const TSpan<const uint32> Verts = Mesh.FaceVertices(Face);
            TSpan<FVector2> UVs = Mesh.FaceUVs(Face);
            for (int32 k = 0; k < Verts.Num(); ++k)
            {
                UVs[k] = ModelMeshBuild::PlanarUV(Mesh.Positions[Verts[k]], Normal, UVScale);
            }
            ClearAutoUV(Mesh, Face);
        }
    }

    void PolyOps::ProjectUVs(SPolyMesh& Mesh, TSpan<const int32> Faces, EPolyUVProjection Projection, float UVScale, const FVector3& Axis)
    {
        const float Scale = Math::Max(UVScale, 1e-4f);
        const FVector3 Up = PolyWork::SafeNormalize(Axis);
        const FVector3 Reference = Math::Abs(Up.y) < 0.99f ? FVector3(0.0f, 1.0f, 0.0f) : FVector3(1.0f, 0.0f, 0.0f);
        const FVector3 Side = PolyWork::SafeNormalize(Math::Cross(Reference, Up));
        const FVector3 Forward = Math::Cross(Up, Side);

        ForEachFace(Mesh, Faces, [&](int32 Face)
        {
            const FVector3 Normal = Mesh.FaceNormal(Face);
            const TSpan<const uint32> Verts = Mesh.FaceVertices(Face);
            TSpan<FVector2> UVs = Mesh.FaceUVs(Face);

            float Seam = 0.0f;
            if (Projection == EPolyUVProjection::Cylindrical)
            {
                // Faces straddling the seam unwrap from the side their center sits on.
                const FVector3 Center = Mesh.FaceCenter(Face);
                Seam = Math::Atan2(Math::Dot(Center, Forward), Math::Dot(Center, Side));
            }

            for (int32 k = 0; k < Verts.Num(); ++k)
            {
                const FVector3 P = Mesh.Positions[Verts[k]];
                switch (Projection)
                {
                    case EPolyUVProjection::Box:
                        UVs[k] = ModelMeshBuild::PlanarUV(P, Normal, Scale);
                        break;
                    case EPolyUVProjection::Planar:
                        UVs[k] = FVector2(Math::Dot(P, Side), Math::Dot(P, Forward)) / Scale;
                        break;
                    case EPolyUVProjection::Cylindrical:
                    {
                        float Angle = Math::Atan2(Math::Dot(P, Forward), Math::Dot(P, Side));
                        while (Angle - Seam > Math::Pi<float>())
                        {
                            Angle -= Math::TwoPi<float>();
                        }
                        while (Seam - Angle > Math::Pi<float>())
                        {
                            Angle += Math::TwoPi<float>();
                        }
                        const FVector3 Radial = P - Up * Math::Dot(P, Up);
                        const float Radius = Math::Max(Math::Length(Radial), 1e-3f);
                        UVs[k] = FVector2(Angle * Radius, Math::Dot(P, Up)) / Scale;
                        break;
                    }
                }
            }
            ClearAutoUV(Mesh, Face);
        });
    }

    void PolyOps::TransformUVs(SPolyMesh& Mesh, TSpan<const int32> Faces, const FVector2& Offset, const FVector2& Scale, float RotationDegrees)
    {
        const float Radians = Math::Radians(RotationDegrees);
        const float C = Math::Cos(Radians);
        const float S = Math::Sin(Radians);
        ForEachFace(Mesh, Faces, [&](int32 Face)
        {
            BakeAutoUVs(Mesh, Face, 1.0f);
            TSpan<FVector2> UVs = Mesh.FaceUVs(Face);
            FVector2 Center(0.0f);
            for (const FVector2& UV : UVs)
            {
                Center += UV;
            }
            Center /= (float)UVs.Num();
            for (FVector2& UV : UVs)
            {
                const FVector2 D = (UV - Center) * Scale;
                UV = Center + FVector2(D.x * C - D.y * S, D.x * S + D.y * C) + Offset;
            }
        });
    }

    void PolyOps::FitUVs(SPolyMesh& Mesh, TSpan<const int32> Faces)
    {
        ForEachFace(Mesh, Faces, [&](int32 Face)
        {
            BakeAutoUVs(Mesh, Face, 1.0f);
            TSpan<FVector2> UVs = Mesh.FaceUVs(Face);
            FVector2 Min(FLT_MAX);
            FVector2 Max(-FLT_MAX);
            for (const FVector2& UV : UVs)
            {
                Min = FVector2(Math::Min(Min.x, UV.x), Math::Min(Min.y, UV.y));
                Max = FVector2(Math::Max(Max.x, UV.x), Math::Max(Max.y, UV.y));
            }
            const FVector2 Size(Math::Max(Max.x - Min.x, 1e-6f), Math::Max(Max.y - Min.y, 1e-6f));
            for (FVector2& UV : UVs)
            {
                UV = (UV - Min) / Size;
            }
        });
    }

    void PolyOps::ResetUVs(SPolyMesh& Mesh, TSpan<const int32> Faces)
    {
        ForEachFace(Mesh, Faces, [&](int32 Face)
        {
            Mesh.FaceFlags[Face] |= PolyFaceFlags::AutoUV;
            for (FVector2& UV : Mesh.FaceUVs(Face))
            {
                UV = FVector2(0.0f);
            }
        });
    }
}
