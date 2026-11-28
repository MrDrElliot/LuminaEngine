#pragma once

#include "World/ECS/Registry.h"
#include "World/Entity/Systems/ResourceRegistry.h"
#include "World/Entity/Systems/SystemParam.h"
#include "World/Entity/Systems/RunCondition.h"

#include <type_traits>

namespace Lumina::ECS
{
    // A world singleton derives from this, so systems declare it like a component without it ever getting a pool.
    struct FResource {};

    template<typename T>
    concept CResource = std::is_base_of_v<FResource, T>;
}

namespace Lumina::Meta
{
    // Emitted for every reflected FResource, so a script finds it by name and reaches the world's instance.
    template<ECS::CResource T>
    void RegisterResourceMeta()
    {
        ECS::FResourceTypeRegistry::Get().Register(ECS::FResourceType
        {
            .Struct       = T::StaticStruct(),
            .TypeId       = static_cast<uint32>(ECS::GetComponentTypeID<T>()),
            .GetOrEmplace = [](ECS::FRegistry& Registry) -> void* { return &Registry.Ctx().template GetOrEmplace<T>(); },
            .Find         = [](ECS::FRegistry& Registry) -> void* { return Registry.Ctx().template Find<T>(); },
        });
    }
}

namespace Lumina::RunConditions
{
    // Bevy's resource_changed, resource_added and resource_exists, for CEntitySystem::RunIf.
    template<ECS::CResource T>
    FRunCondition ResourceChanged()
    {
        return [](const FRunConditionContext& Context) { return Context.Registry.Ctx().template HasChangedSince<T>(Context.LastRun); };
    }

    template<ECS::CResource T>
    FRunCondition ResourceAdded()
    {
        return [](const FRunConditionContext& Context) { return Context.Registry.Ctx().template HasAddedSince<T>(Context.LastRun); };
    }

    template<ECS::CResource T>
    FRunCondition ResourceExists()
    {
        return [](const FRunConditionContext& Context) { return Context.Registry.Ctx().template Contains<T>(); };
    }
}

namespace Lumina
{
    // A system member reading the world's T, created on the main thread when the system is set up.
    template<ECS::CResource T>
    class TRes
    {
    public:

        TRes() { RegisterSystemParam(this, GetOps()); }

        NODISCARD const T& Get() const { return std::as_const(*Registry).Ctx().template Get<T>(); }
        NODISCARD const T& operator*() const { return Get(); }
        NODISCARD const T* operator->() const { return &Get(); }

        // Bevy's Res::is_changed and is_added, against the end of this system's last run.
        NODISCARD bool IsChanged() const { return Registry->Ctx().template HasChangedSince<T>(LastRunTick); }
        NODISCARD bool IsAdded() const { return Registry->Ctx().template HasAddedSince<T>(LastRunTick); }

    private:

        ECS::FRegistry* Registry = nullptr;
        uint32 LastRunTick = 0;

        static const FSystemParamOps& GetOps()
        {
            static const FSystemParamOps Ops
            {
                .Bind = [](void* Param, CWorld& World)
                {
                    ECS::FRegistry& Bound = GetSystemRegistry(World);
                    Bound.Ctx().template GetOrEmplace<T>();
                    static_cast<TRes*>(Param)->Registry = &Bound;
                },
                .Declare = [](const void*, FSystemAccess& Access) { DeclareParamRead(Access, static_cast<uint32>(ECS::GetComponentTypeID<T>()), false); },
                .CompleteRun = [](void* Param) { static_cast<TRes*>(Param)->LastRunTick = ECS::FSparseSet::AdvanceChangeTick(); },
            };
            return Ops;
        }
    };

    // A system member writing the world's T; only one system writing it runs at a time.
    template<ECS::CResource T>
    class TResMut
    {
    public:

        TResMut() { RegisterSystemParam(this, GetOps()); }

        // Bevy's ResMut, where mutable access is the change and Read is the plain Deref that is not.
        NODISCARD T& Get() const
        {
            Registry->Ctx().template MarkChanged<T>();
            return Registry->Ctx().template Get<T>();
        }
        NODISCARD T& operator*() const { return Get(); }
        NODISCARD T* operator->() const { return &Get(); }
        NODISCARD const T& Read() const { return std::as_const(*Registry).Ctx().template Get<T>(); }

        // Bevy's set_if_neq, which leaves Changed quiet when the value is already what it would write.
        template<typename TValue>
        bool SetIfChanged(TValue T::* Field, const std::type_identity_t<TValue>& Value) const
        {
            if (Read().*Field == Value)
            {
                return false;
            }
            Get().*Field = Value;
            return true;
        }

        NODISCARD bool IsChanged() const { return Registry->Ctx().template HasChangedSince<T>(LastRunTick); }
        NODISCARD bool IsAdded() const { return Registry->Ctx().template HasAddedSince<T>(LastRunTick); }

    private:

        ECS::FRegistry* Registry = nullptr;
        uint32 LastRunTick = 0;

        static const FSystemParamOps& GetOps()
        {
            static const FSystemParamOps Ops
            {
                .Bind = [](void* Param, CWorld& World)
                {
                    ECS::FRegistry& Bound = GetSystemRegistry(World);
                    Bound.Ctx().template GetOrEmplace<T>();
                    static_cast<TResMut*>(Param)->Registry = &Bound;
                },
                .Declare = [](const void*, FSystemAccess& Access) { DeclareParamWrite(Access, static_cast<uint32>(ECS::GetComponentTypeID<T>()), false); },
                .CompleteRun = [](void* Param) { static_cast<TResMut*>(Param)->LastRunTick = ECS::FSparseSet::AdvanceChangeTick(); },
            };
            return Ops;
        }
    };
}
