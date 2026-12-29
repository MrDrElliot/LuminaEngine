#pragma once

#include "World/Entity/Components/SceneFolderComponent.h"
#include "World/Subsystems/EngineSubsystems.h"

namespace Lumina
{
    //~ Components.

    template<ECS::CComponent T, typename... TArgs> requires (ECS::CDataComponent<T> || sizeof...(TArgs) == 0)
    decltype(auto) CWorld::EmplaceComponent(ECS::FEntity Entity, TArgs&&... Args)
    {
        if (ECS::FCommandBus::ShouldDefer())
        {
            return CommandBus.Emplace<T>(Entity, Forward<TArgs>(Args)...);
        }
        return EntityRegistry.Emplace<T>(Entity, Forward<TArgs>(Args)...);
    }

    template<ECS::CComponent T, typename... TArgs> requires (ECS::CDataComponent<T> || sizeof...(TArgs) == 0)
    decltype(auto) CWorld::EmplaceOrReplaceComponent(ECS::FEntity Entity, TArgs&&... Args)
    {
        if (ECS::FCommandBus::ShouldDefer())
        {
            return CommandBus.Emplace<T>(Entity, Forward<TArgs>(Args)...);
        }
        return EntityRegistry.EmplaceOrReplace<T>(Entity, Forward<TArgs>(Args)...);
    }

    template<ECS::CDataComponent T, typename... TArgs>
    T& CWorld::GetOrEmplaceComponent(ECS::FEntity Entity, TArgs&&... Args)
    {
        if (ECS::FCommandBus::ShouldDefer())
        {
            T* Existing = TryGetComponent<T>(Entity);
            return Existing != nullptr ? *Existing : CommandBus.Emplace<T>(Entity, Forward<TArgs>(Args)...);
        }
        return EntityRegistry.GetOrEmplace<T>(Entity, Forward<TArgs>(Args)...);
    }

    template<ECS::CDataComponent T, std::invocable<T&> TFunc>
    void CWorld::PatchComponent(ECS::FEntity Entity, TFunc&& Func)
    {
        if (ECS::FCommandBus::ShouldDefer())
        {
            CommandBus.Patch<T>(Entity, Forward<TFunc>(Func));
            return;
        }
        EntityRegistry.Patch<T>(Entity, Forward<TFunc>(Func));
    }

    template<typename T>
    void CWorld::CheckSystemAccess(this auto& Self, const char* Call)
    {
        constexpr bool bWrites = !std::is_const_v<std::remove_reference_t<decltype(Self)>> && !std::is_const_v<ECS::TViewType<T>>;
        ValidateSystemAccess(static_cast<uint32>(ECS::GetComponentTypeID<ECS::TBareComponent<T>>()), bWrites, Call);
    }

    template<typename T> requires ECS::CDataComponent<ECS::TBareComponent<T>>
    auto& CWorld::GetComponent(this auto& Self, ECS::FEntity Entity)
    {
        Self.template CheckSystemAccess<T>("GetComponent");
        return Self.EntityRegistry.template Get<T>(Entity);
    }

    template<typename T> requires ECS::CDataComponent<ECS::TBareComponent<T>>
    auto* CWorld::TryGetComponent(this auto& Self, ECS::FEntity Entity)
    {
        Self.template CheckSystemAccess<T>("TryGetComponent");
        return Self.EntityRegistry.template TryGet<T>(Entity);
    }

    template<ECS::CComponent... T>
    bool CWorld::HasComponent(ECS::FEntity Entity) const
    {
        return EntityRegistry.HasAll<T...>(Entity);
    }

    template<ECS::CComponent... T>
    bool CWorld::HasAnyComponent(ECS::FEntity Entity) const
    {
        return EntityRegistry.HasAny<T...>(Entity);
    }

    template<ECS::CComponent... T> requires (sizeof...(T) > 0)
    void CWorld::RemoveComponent(ECS::FEntity Entity)
    {
        EditStructure([Entity](ECS::FRegistry& Registry) { Registry.Remove<T...>(Entity); });
    }

    template<ECS::CComponent T>
    void CWorld::ClearComponents()
    {
        EditStructure([](ECS::FRegistry& Registry) { Registry.ClearComponent<T>(); });
    }

    template<ECS::CComponent T>
    auto CWorld::ComponentStorage()
    {
        return EntityRegistry.GetStorage<T>();
    }

    //~ Entity scripts.

    template<std::derived_from<CEntityScript> T>
    T* CWorld::AddEntityScript(ECS::FEntity Entity)
    {
        return static_cast<T*>(AddEntityScript(Entity, T::StaticClass()));
    }

    template<ECS::CComponent T>
    ECS::FEntity CWorld::FindEntityWith() const
    {
        for (const ECS::FEntity Entity : EntityRegistry.FindView<ECS::Read<T>>())
        {
            return Entity;
        }
        return ECS::NullEntity;
    }

    template<ECS::CDataComponent T>
    const T* CWorld::FindComponent() const
    {
        const ECS::FEntity Entity = FindEntityWith<T>();
        return Entity != ECS::NullEntity ? &GetComponent<T>(Entity) : nullptr;
    }

    //~ Views and component signals.

    template<ECS::CViewTerm... TGet>
    auto CWorld::View()
    {
        return EntityRegistry.View<TGet...>();
    }

    template<ECS::CViewComponent... TGet, ECS::CComponent... TExcluded>
    auto CWorld::View(ECS::TExclude<TExcluded...> Exclude)
    {
        return EntityRegistry.View<TGet...>(Exclude);
    }

    template<ECS::CComponent T>
    ECS::FComponentSignal& CWorld::OnConstruct()
    {
        return EntityRegistry.GetSignals<T>().OnConstruct;
    }

    template<ECS::CComponent T>
    ECS::FComponentSignal& CWorld::OnDestroy()
    {
        return EntityRegistry.GetSignals<T>().OnDestroy;
    }

    template<ECS::CComponent T>
    ECS::FComponentSignal& CWorld::OnUpdate()
    {
        return EntityRegistry.GetSignals<T>().OnUpdate;
    }

    //~ Singletons.

    template<ECS::CContextValue T, typename... TArgs>
    T& CWorld::EmplaceSingleton(TArgs&&... Args)
    {
        return EntityRegistry.Ctx().Emplace<T>(Forward<TArgs>(Args)...);
    }

    template<ECS::CContextValue T>
    auto& CWorld::GetSingleton(this auto& Self)
    {
        return Self.EntityRegistry.Ctx().template Get<T>();
    }

    template<ECS::CContextValue T>
    T& CWorld::GetOrEmplaceSingleton()
    {
        return EntityRegistry.Ctx().GetOrEmplace<T>();
    }

    template<ECS::CContextValue T>
    auto* CWorld::TryGetSingleton(this auto& Self)
    {
        return Self.EntityRegistry.Ctx().template Find<T>();
    }

    template<ECS::CContextValue T>
    bool CWorld::HasSingleton() const
    {
        return EntityRegistry.Ctx().Contains<T>();
    }

    template<ECS::CContextValue T>
    void CWorld::EraseSingleton()
    {
        EntityRegistry.Ctx().Erase<T>();
    }

    //~ Registry, deferred commands and events.

    auto& CWorld::GetEntityRegistry(this auto& Self)
    {
        return Self.EntityRegistry;
    }

    auto& CWorld::GetCommandBus(this auto& Self)
    {
        return Self.CommandBus;
    }

    auto& CWorld::GetEvents(this auto& Self)
    {
        return Self.EventQueues;
    }

    //~ Subsystems.

    template<std::derived_from<CWorldSubsystem> T>
    T* CWorld::GetSubsystem() const
    {
        return static_cast<T*>(GetSubsystem(T::StaticClass()));
    }

    template<std::derived_from<CWorldSubsystem> T>
    T* CWorld::EnsureSubsystem()
    {
        return static_cast<T*>(EnsureSubsystem(T::StaticClass()));
    }

    //~ Rendering and scene folders.

    auto& CWorld::GetRenderCallbacks(this auto& Self)
    {
        return Self.RenderCallbacks;
    }

    auto* CWorld::FindRenderSettings(this auto& Self)
    {
        return Self.EntityRegistry.IsValid(Self.SingletonEntity)
            ? Self.EntityRegistry.template TryGet<SWorldRenderSettings>(Self.SingletonEntity)
            : nullptr;
    }

    auto* CWorld::FindSceneFolders(this auto& Self)
    {
        return Self.EntityRegistry.IsValid(Self.SingletonEntity)
            ? Self.EntityRegistry.template TryGet<SSceneFolderComponent>(Self.SingletonEntity)
            : nullptr;
    }
}
