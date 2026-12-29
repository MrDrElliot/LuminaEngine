#pragma once

#include "Containers/Name.h"
#include "Containers/Span.h"
#include "Core/Math/Math.h"
#include "ModuleAPI.h"

namespace Lumina
{
    struct FAnimationResource;
    struct FMeshResource;
}

namespace Lumina::Import
{
    // The name of a blend shape without the deformer some tools put in front, such as blendShape1.Smile.
    NODISCARD EDITOR_API FName MorphTargetName(FStringView SourceName, uint32 Index);

    // Adds the curve that plays a blend shape by its name, unless it rests throughout or the clip has one already. Keys between two others in line are left out.
    EDITOR_API void AddMorphCurve(FAnimationResource& Clip, FName Target, TSpan<const float> Times, TSpan<const float> Weights);

    // Hangs a mesh that has no skin from one bone, whose inverse bind undoes World. Only a skeletal mesh can have blend shapes.
    void BindToBone(FMeshResource& Mesh, int32 Bone, const FMatrix4& World);
}
