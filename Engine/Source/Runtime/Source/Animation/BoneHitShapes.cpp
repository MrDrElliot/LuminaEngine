#include "RuntimePCH.h"
#include "BoneHitShapes.h"

#include <cfloat>

#include "Animation/BindPose.h"
#include "Animation/SkinnedVertices.h"
#include "Renderer/SkeletonResource.h"

namespace Lumina
{
    namespace
    {
        constexpr float kEdge   = 0.70710678f;
        constexpr float kCorner = 0.57735027f;

        constexpr FVector3 kAxes[FBoneHitShapes::kNumAxes] =
        {
            FVector3(1.0f, 0.0f, 0.0f), FVector3(0.0f, 1.0f, 0.0f), FVector3(0.0f, 0.0f, 1.0f),
            FVector3(kEdge, kEdge, 0.0f), FVector3(kEdge, -kEdge, 0.0f),
            FVector3(kEdge, 0.0f, kEdge), FVector3(kEdge, 0.0f, -kEdge),
            FVector3(0.0f, kEdge, kEdge), FVector3(0.0f, kEdge, -kEdge),
            FVector3(kCorner, kCorner, kCorner), FVector3(kCorner, kCorner, -kCorner),
            FVector3(kCorner, -kCorner, kCorner), FVector3(kCorner, -kCorner, -kCorner),
        };

        // A vertex shared across a joint shapes every bone with this much of it, so bending the joint opens no gap.
        constexpr uint8 kSharedWeight = 85;
        constexpr float kReachSlack = 1.5f;
        // Flat skin has no thickness to hit without this.
        constexpr float kSkinThickness = 0.002f;
        constexpr float kCollapsedVolume = 1e-4f;
        constexpr float kParallel = 1e-8f;

        float VolumeOf(const FMatrix4& Matrix)
        {
            return Math::Abs(Math::Dot(FVector3(Matrix[0]), Math::Cross(FVector3(Matrix[1]), FVector3(Matrix[2]))));
        }
    }

    FBoneHitShapes::FBoneHitShapes(const FMeshResource& Mesh, const FSkeletonResource& Skeleton, const FKey& InKey)
        : Key(InKey)
    {
        const int32 NumBones = Skeleton.GetNumBones();
        TVector<FShape> ByBone(NumBones);
        for (FShape& Shape : ByBone)
        {
            for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
            {
                Shape.Min[Axis] = FLT_MAX;
                Shape.Max[Axis] = -FLT_MAX;
            }
        }

        SkinnedVertices::ForEach(Mesh, [&](const SkinnedVertices::FVertex& Vertex)
        {
            uint8 Heaviest = 0;
            for (uint8 Weight : Vertex.Weights)
            {
                Heaviest = Math::Max(Heaviest, Weight);
            }
            for (int32 Influence = 0; Influence < SkinnedVertices::kInfluences; ++Influence)
            {
                const int32 Bone = Vertex.Joints[Influence];
                const uint8 Weight = Vertex.Weights[Influence];
                if (Weight == 0 || Weight < Math::Min(Heaviest, kSharedWeight) || !Skeleton.IsBoneIndexValid(Bone))
                {
                    continue;
                }
                FShape& Shape = ByBone[Bone];
                Shape.Bone = Bone;
                const FVector3 Local = FVector3(Skeleton.GetBone(Bone).InvBindMatrix * FVector4(Vertex.Position, 1.0f));
                for (int32 Axis = 0; Axis < kNumAxes; ++Axis)
                {
                    const float Along = Math::Dot(kAxes[Axis], Local);
                    Shape.Min[Axis] = Math::Min(Shape.Min[Axis], Along);
                    Shape.Max[Axis] = Math::Max(Shape.Max[Axis], Along);
                }
            }
        });

        if (NumBones == 0)
        {
            return;
        }

        // Summed joint to joint, so no pose that only turns bones can get skin past it.
        const FVector3 Root = FVector3(AnimPose::GetBindGlobalMatrix(&Skeleton, 0)[3]);
        TVector<float> Path(NumBones, 0.0f);
        for (int32 Bone = 0; Bone < NumBones; ++Bone)
        {
            const FMatrix4 Bind = AnimPose::GetBindGlobalMatrix(&Skeleton, Bone);
            const int32 Parent = Skeleton.GetBone(Bone).ParentIndex;
            const FVector3 From = Parent >= 0 ? FVector3(AnimPose::GetBindGlobalMatrix(&Skeleton, Parent)[3]) : Root;
            Path[Bone] = Math::Distance(FVector3(Bind[3]), From) + (Parent >= 0 ? Path[Parent] : 0.0f);

            FShape& Shape = ByBone[Bone];
            if (Shape.Bone == Constants::kIndexNone)
            {
                continue;
            }
            Shape.BindVolume = VolumeOf(Bind);
            FVector3 Farthest(0.0f);
            for (int32 Axis = 0; Axis < 3; ++Axis)
            {
                Farthest[Axis] = Math::Max(Math::Abs(Shape.Min[Axis]), Math::Abs(Shape.Max[Axis])) * Math::Length(FVector3(Bind[Axis]));
            }
            Reach = Math::Max(Reach, (Path[Bone] + Math::Length(Farthest)) * kReachSlack);
            Shapes.Add(Shape);
        }
    }

    bool FBoneHitShapes::Raycast(const TVector<FMatrix4>& Globals, const FMatrix4& World, const FVector3& Start, const FVector3& End, float Radius, FBoneRayHit& Out, int32 OnlyBone) const
    {
        const float Width = Math::Max(Radius, kSkinThickness);
        const float WorldVolume = VolumeOf(World);
        const FVector3 Along = End - Start;
        bool bHit = false;
        for (const FShape& Shape : Shapes)
        {
            if (Shape.Bone >= Globals.Num() || (OnlyBone != Constants::kIndexNone && Shape.Bone != OnlyBone))
            {
                continue;
            }
            const FMatrix4 ToWorld = World * Globals[Shape.Bone];
            if (VolumeOf(ToWorld) <= kCollapsedVolume * Shape.BindVolume * WorldVolume)
            {
                continue;
            }

            const FMatrix4 ToBone = Math::Inverse(ToWorld);
            const FVector3 From = FVector3(ToBone * FVector4(Start, 1.0f));
            const FVector3 Way  = FVector3(ToBone * FVector4(Along, 0.0f));
            float Enter = 0.0f;
            float Exit  = 1.0f;
            FVector3 Facing = -Along;
            for (int32 Axis = 0; Axis < kNumAxes && Enter <= Exit && Enter <= Out.Fraction; ++Axis)
            {
                // A plane's normal goes to world space by the transpose, and its length there is how many bone units a meter spans.
                const FVector3 Normal(Math::Dot(kAxes[Axis], FVector3(ToBone[0])), Math::Dot(kAxes[Axis], FVector3(ToBone[1])), Math::Dot(kAxes[Axis], FVector3(ToBone[2])));
                const float Grown = Width * Math::Length(Normal);
                const float At    = Math::Dot(kAxes[Axis], From);
                const float Step  = Math::Dot(kAxes[Axis], Way);
                const float Low   = Shape.Min[Axis] - Grown - At;
                const float High  = Shape.Max[Axis] + Grown - At;
                if (Math::Abs(Step) < kParallel)
                {
                    Exit = Low > 0.0f || High < 0.0f ? -1.0f : Exit;
                    continue;
                }
                if (const float Near = (Step > 0.0f ? Low : High) / Step; Near > Enter)
                {
                    Enter  = Near;
                    Facing = Step > 0.0f ? -Normal : Normal;
                }
                Exit = Math::Min(Exit, (Step > 0.0f ? High : Low) / Step);
            }
            if (Enter > Exit || Enter > Out.Fraction || (Enter == Out.Fraction && Exit - Enter <= Out.Chord))
            {
                continue;
            }
            bHit = true;
            Out  = FBoneRayHit{ Shape.Bone, Enter, Exit - Enter, Math::Normalize(Facing) };
        }
        return bHit;
    }
}
