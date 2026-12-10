#pragma once

#include "World/Entity/Components/EntityTags.h"

#include "EntitySystem.h"
#include "World/Entity/Components/AudioSourceComponent.h"
#include "World/Entity/Components/AudioVolumeComponent.h"
#include "World/Entity/Components/ProceduralAudioComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "KinematicsSystem.h"
#include "SignificanceSystem.h"
#include "SystemResources.h"
#include "SystemSingletons.h"
#include "AudioSystem.generated.h"

namespace Lumina
{

    // The audio device is a process singleton, but this is the only system that touches it within a world.
    REFLECT()
    class RUNTIME_API CAudioSystem : public CEntitySystem
    {
        GENERATED_BODY()
    public:

        void Configure() override;

        void OnUpdate(const SSystemContext& Context) override;
        void OnTeardown(const SExclusiveContext& Context) override;

    private:

        ECS::TQuery<ECS::Read<SAudioListenerComponent>> Listeners;
        ECS::TQuery<ECS::Write<SAudioVolumeComponent>, ECS::Allow<SInheritedDisabledTag>> Volumes;
        ECS::TQuery<ECS::Write<SAudioSourceComponent>, ECS::Read<SGlobalTransformComponent>> Sources;
        ECS::TQuery<ECS::Write<SProceduralAudioComponent>> ProceduralSources;
        ECS::TQuery<ECS::Write<SAudioSourceComponent>, ECS::Added<SInheritedDisabledTag>> NewlyDisabledSources;
        ECS::TQuery<ECS::Write<SProceduralAudioComponent>, ECS::Added<SInheritedDisabledTag>> NewlyDisabledProcedural;
        ECS::TQuery<ECS::Read<SGlobalTransformComponent>, ECS::Allow<SInheritedDisabledTag>> Transforms;
        TRes<FKinematicsState> KinematicsState;
        TRes<FSignificanceState> SignificanceState;
        TRes<SCameraGlobalState> CameraState;
    };
}
