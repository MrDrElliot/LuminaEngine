#include "RuntimePCH.h"
#include "TransformPropagationSystem.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    void CTransformPropagationSystem::Configure()
    {
        QueuesNoCommands();
        for (EUpdateStage Stage : { EUpdateStage::FrameStart, EUpdateStage::PrePhysics, EUpdateStage::PostPhysics, EUpdateStage::FrameEnd, EUpdateStage::Paused })
        {
            RequireUpdate(Stage);
        }
    }

    void CTransformPropagationSystem::OnUpdate(const SSystemContext& Context)
    {
        ECS::FRegistry& Registry = Transforms.WriteRegistryFor<SGlobalTransformComponent>();
        if (ECS::Utils::HasUnpropagatedTransforms(Registry))
        {
            ECS::Utils::PropagateTransforms(Registry);
        }
    }
}
