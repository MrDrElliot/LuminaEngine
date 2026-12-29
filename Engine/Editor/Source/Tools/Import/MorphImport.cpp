#include "EditorPCH.h"
#include "MorphImport.h"

#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Containers/Algorithm.h"
#include "Renderer/MeshData.h"
#include "Renderer/Vertex.h"
#include "SourceSceneBuilder.h"
#include "Tools/Import/ImportHelpers.h"

namespace Lumina::Import
{
    // A weight below this moves nothing anybody could see.
    static constexpr float kRestingWeight = 1.0e-4f;

    FName MorphTargetName(FStringView SourceName, uint32 Index)
    {
        const int32 Dot = SourceName.FindLast('.');
        return SourceNameOr(Dot != Constants::kIndexNone ? SourceName.Mid(Dot + 1) : SourceName, "Morph", Index);
    }

    void AddMorphCurve(FAnimationResource& Clip, FName Target, TSpan<const float> Times, TSpan<const float> Weights)
    {
        const bool bRests = Algo::AllOf(Weights, [](float Weight) { return Math::Abs(Weight) < kRestingWeight; });
        if (bRests || Algo::AnyOf(Clip.Curves, [Target](const FAnimationCurve& Other) { return Other.Name == Target; }))
        {
            return;
        }

        FAnimationCurve& Curve = Clip.Curves.AddDefaultedGetRef();
        Curve.Name = Target;
        const auto AddKey = [&](int32 i)
        {
            SCurveKey& Key = Curve.Curve.Keys.AddDefaultedGetRef();
            Key.Time  = Times[i];
            Key.Value = Weights[i];
        };

        // Each key is kept when leaving out those since the last one would bend the line past one of them.
        const int32 Last = Times.Num() - 1;
        int32 Kept = 0;
        AddKey(0);
        for (int32 End = 2; End <= Last; ++End)
        {
            for (int32 Between = Kept + 1; Between < End; ++Between)
            {
                const float Along = (Times[Between] - Times[Kept]) / Math::Max(Times[End] - Times[Kept], 1.0e-6f);
                if (Math::Abs(Weights[Kept] + (Weights[End] - Weights[Kept]) * Along - Weights[Between]) > kRestingWeight)
                {
                    Kept = End - 1;
                    AddKey(Kept);
                    break;
                }
            }
        }
        if (Last > 0)
        {
            AddKey(Last);
        }
    }

    void BindToBone(FMeshResource& Mesh, int32 Bone, const FMatrix4& World)
    {
        Mesh::BakeTransform(Mesh, World);
        const uint16 Joint = static_cast<uint16>(Math::Min(Bone, kMaxJointIndex));
        Algo::Fill(Mesh.JointIndices, FU16Vector4(Joint, 0, 0, 0));
        Algo::Fill(Mesh.JointWeights, FU8Vector4(255, 0, 0, 0));
    }
}
