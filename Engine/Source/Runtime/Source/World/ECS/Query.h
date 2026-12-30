#pragma once

#include "Registry.h"
#include "TaskSystem/TaskSystem.h"
#include "World/Entity/Systems/SystemParam.h"

namespace Lumina::ECS
{
    namespace QueryInternal
    {
        template<typename T> inline constexpr bool bIsFilter  = bIsFilterTerm<T>;
        template<typename T> inline constexpr bool bIsAdded   = bIsAddedTerm<T>;

        template<typename T> struct TFilterPredicate { static constexpr bool value = bIsFilterTerm<T>; };

        template<typename T, bool bTerm = bIsFilterTerm<T> || bIsMembershipTerm<T> || bIsOptionalTerm<T> || bIsAllowTerm<T>>
        struct TIsDataInclude { static constexpr bool value = CDataComponent<TBareComponent<T>>; };
        template<typename T> struct TIsDataInclude<T, true> { static constexpr bool value = false; };

        // The terms that become callback arguments, in order: data includes as references, optionals as pointers.
        template<typename T> struct TArgPredicate { static constexpr bool value = bIsOptionalTerm<T> || TIsDataInclude<T>::value; };
        template<typename T> struct TOptionalPredicate { static constexpr bool value = bIsOptionalTerm<T>; };

        template<typename T> using TOptionalComponent = TBareComponent<typename T::Spelling>;
        template<typename T> using TOptionalPointer   = std::conditional_t<std::is_const_v<TViewType<typename T::Spelling>>, const TOptionalComponent<T>*, TOptionalComponent<T>*>;

        template<typename... TArgs>
        constexpr size_t CountBefore(size_t Index, bool bOptional)
        {
            constexpr bool Flags[] = { bIsOptionalTerm<TArgs>..., false };
            size_t Count = 0;
            for (size_t Arg = 0; Arg < Index; ++Arg)
            {
                Count += Flags[Arg] == bOptional ? 1 : 0;
            }
            return Count;
        }

        template<typename TFunc, typename TArgList, typename TOptionalList>
        struct TOptionalAdapter;

        // Sits between a view walk and the caller's functor, inserting each optional's pointer at its term's position.
        template<typename TFunc, typename... TArgs, typename... TOptionals>
        struct TOptionalAdapter<TFunc, TTypeList<TArgs...>, TTypeList<TOptionals...>>
        {
            TFunc Func;
            TTuple<TComponentStorage<TOptionalComponent<TOptionals>>...> Storages;

            template<typename... TValues>
            FORCEINLINE auto operator()(FEntity Entity, TValues&... Values) -> void
            {
                TTuple<TValues&...> Data(Values...);
                Invoke(Entity, Data, std::index_sequence_for<TArgs...>{});
            }

        private:

            template<typename TData, size_t... Indices>
            FORCEINLINE void Invoke(FEntity Entity, TData& Data, std::index_sequence<Indices...>)
            {
                InvokeEntityCallback(Func, Entity, ArgAt<Indices, TArgs>(Entity, Data)...);
            }

            template<size_t Index, typename TArg, typename TData>
            FORCEINLINE decltype(auto) ArgAt(FEntity Entity, TData& Data) const
            {
                constexpr size_t Slot = CountBefore<TArgs...>(Index, bIsOptionalTerm<TArg>);
                if constexpr (bIsOptionalTerm<TArg>)
                {
                    const auto& Storage = Lumina::Get<Slot>(Storages);
                    if (!Storage.IsValid())
                    {
                        return static_cast<TOptionalPointer<TArg>>(nullptr);
                    }
                    if constexpr (TComponentTraits<TOptionalComponent<TArg>>::bEmpty)
                    {
                        static TOptionalComponent<TArg> Tag;
                        return static_cast<TOptionalPointer<TArg>>(Storage.Contains(Entity) ? &Tag : nullptr);
                    }
                    else if constexpr (std::is_const_v<std::remove_pointer_t<TOptionalPointer<TArg>>>)
                    {
                        return static_cast<TOptionalPointer<TArg>>(Storage.TryGetUntracked(Entity));
                    }
                    else
                    {
                        return static_cast<TOptionalPointer<TArg>>(Storage.TryGet(Entity));
                    }
                }
                else
                {
                    return static_cast<decltype(Lumina::Get<Slot>(Data))>(Lumina::Get<Slot>(Data));
                }
            }
        };

        // The component a non-filter term decides membership on: an include's bare type, or the one a With or Without names.
        template<typename T, bool bMembership = bIsMembershipTerm<T>> struct TMembershipOf { using Component = TBareComponent<T>; };
        template<typename T> struct TMembershipOf<T, true> { using Component = typename T::Component; };

        // The component any term names, so a query that mentions the disabling component in any way opts out of skipping it.
        template<typename T, bool bWrapped = bIsFilterTerm<T> || bIsMembershipTerm<T> || bIsAllowTerm<T>> struct TNamedBy { using Component = TBareComponent<T>; };
        template<typename T> struct TNamedBy<T, true> { using Component = typename T::Component; };
        template<typename T> struct TNamedBy<Optional<T>, false> { using Component = TBareComponent<T>; };

        template<typename TFilter>
        NODISCARD FORCEINLINE bool PassesFilter(const FRegistry& Registry, FEntity Entity, uint32 Since)
        {
            const FSparseSet* Pool = Registry.FindStorage(GetComponentTypeID<typename TFilter::Component>());
            if (Pool == nullptr)
            {
                return false;
            }
            return bIsAdded<TFilter> ? Pool->HasAddedSince(Entity, Since) : Pool->HasChangedSince(Entity, Since);
        }

        template<typename TFirst, typename... TRest>
        struct TFilterList
        {
            using First = TFirst;

            NODISCARD static bool RestPass(const FRegistry& Registry, FEntity Entity, uint32 Since)
            {
                return (PassesFilter<TRest>(Registry, Entity, Since) && ...);
            }
        };
    }

    // A system member that declares its access by existing and walks the world it was bound to; an instance remembers its last run.
    template<typename... TTerms>
    class TQuery
    {
        using FFilters   = typename ViewTermInternal::TSelect<QueryInternal::TFilterPredicate, TTypeList<>, TTerms...>::Type;
        using FArgs      = typename ViewTermInternal::TSelect<QueryInternal::TArgPredicate, TTypeList<>, TTerms...>::Type;
        using FOptionals = typename ViewTermInternal::TSelect<QueryInternal::TOptionalPredicate, TTypeList<>, TTerms...>::Type;
        using FViewMaker = TQueryViewOfTerms<TTerms...>;

    public:

        using FTerms = TTypeList<TTerms...>;
        using FView  = typename FViewMaker::Type;

        static constexpr bool bHasFilters   = (QueryInternal::bIsFilter<TTerms> || ...);
        static constexpr bool bHasOptionals = (bIsOptionalTerm<TTerms> || ...);

        TQuery() { RegisterSystemParam(this, GetOps()); }
        TQuery(const TQuery&) = default;
        TQuery& operator=(const TQuery&) = default;

        //~ Bound to the world of the system it belongs to.

        NODISCARD FView View() const { return View(BoundRegistry()); }
        NODISCARD bool IsEmpty() const { return IsEmpty(BoundRegistry()); }
        NODISCARD bool Contains(FEntity Entity) const { return View().Contains(Entity); }

        template<typename TFunc>
        void ForEach(TFunc Func) { ForEach(BoundRegistry(), Move(Func)); }

        const TVector<FEntity>& Collect() { return Collect(BoundRegistry()); }

        template<typename TFunc>
        void ParallelForEach(TFunc&& Func, uint32 MinRange = 64, uint32 MinToSplit = 0) { ParallelForEach(BoundRegistry(), Forward<TFunc>(Func), MinRange, MinToSplit); }

        // Random access, only to the components the query names, only as it names them, and only on an entity the query matches.
        template<typename C>
        NODISCARD auto* TryGet(FEntity Entity) const
        {
            return TryGet<C>(BoundRegistry(), Entity);
        }

        // Bevy's get_mut followed by bypass_change_detection, for runtime bookkeeping no Changed<C> reader should see.
        template<typename C>
        NODISCARD C* TryGetUntracked(FEntity Entity) const
        {
            static_assert(GrantOf<C> == 2, "TryGetUntracked writes, so the query must name C as Write");
            const TComponentStorage<C> Storage = BoundRegistry().template FindStorage<C>();
            C* Found = Storage ? Storage.TryGetUntracked(Entity) : nullptr;
            return Found != nullptr && MatchesBeside<C>(BoundRegistry(), Entity) ? Found : nullptr;
        }

        // Bevy's Ref<C>::is_changed, against a tick the caller keeps, only for a component the query names.
        template<typename C>
        NODISCARD bool HasChangedSince(FEntity Entity, uint32 Since) const
        {
            static_assert(GrantOf<C> != 0, "HasChangedSince reaches only the components this query names");
            const FSparseSet* Pool = BoundRegistry().FindStorage(GetComponentTypeID<C>());
            return Pool != nullptr && Pool->HasChangedSince(Entity, Since);
        }

        // Whether any C was stamped since, from the pool's newest stamp, so a caller skips its per-entity checks.
        template<typename C>
        NODISCARD bool HasAnyChangeSince(uint32 Since) const
        {
            static_assert(GrantOf<C> != 0, "HasAnyChangeSince reaches only the components this query names");
            const FSparseSet* Pool = BoundRegistry().FindStorage(GetComponentTypeID<C>());
            return Pool != nullptr && Pool->HasAnyChangeSince(Since);
        }

        // Whether more than Limit of C were stamped since, stopping once that is known.
        template<typename C>
        NODISCARD bool HasMoreChangesSince(uint32 Since, uint32 Limit) const
        {
            static_assert(GrantOf<C> != 0, "HasMoreChangesSince reaches only the components this query names");
            const FSparseSet* Pool = BoundRegistry().FindStorage(GetComponentTypeID<C>());
            return Pool != nullptr && Pool->HasMoreChangesSince(Since, Limit);
        }

        // Every C stamped since as Func(Entity), whether or not the entity matches the rest of the query.
        template<typename C, std::invocable<FEntity> TFunc>
        void ForEachChangedSince(uint32 Since, TFunc&& Func) const
        {
            static_assert(GrantOf<C> != 0, "ForEachChangedSince reaches only the components this query names");
            if (const FSparseSet* Pool = BoundRegistry().FindStorage(GetComponentTypeID<C>()))
            {
                Pool->ForEachChangedSince(Since, [&Func](FEntity Entity, uint32) { Func(Entity); });
            }
        }

        // For a helper that reads only components this query names, such as ECS::Utils::ComputeWorldTransform over the two transform components.
        template<typename... Cs>
        NODISCARD const FRegistry& RegistryFor() const
        {
            static_assert(((GrantOf<Cs> != 0) && ...), "RegistryFor reaches only the components this query names");
            return BoundRegistry();
        }

        // The same for a helper that writes, such as ECS::Utils::PropagateTransforms into the global transforms.
        template<typename... Cs>
        NODISCARD FRegistry& WriteRegistryFor() const
        {
            static_assert(((GrantOf<Cs> == 2) && ...), "WriteRegistryFor reaches only the components this query names as Write");
            return BoundRegistry();
        }

        template<typename C>
        NODISCARD auto& Get(FEntity Entity) const
        {
            auto* Component = TryGet<C>(Entity);
            DEBUG_ASSERT(Component != nullptr, "Get on an entity that lacks the component");
            return *Component;
        }

        //~ Against any registry, for code outside a system.

        NODISCARD FView View(FRegistry& Registry) const
        {
            return FViewMaker::Assure(Registry, FindDefaultFiltered(Registry));
        }

        template<typename C>
        NODISCARD auto* TryGet(FRegistry& Registry, FEntity Entity) const
        {
            static_assert(GrantOf<C> != 0, "TryGet reaches only the components this query names");
            using TResult = std::conditional_t<GrantOf<C> == 2, C, const C>;
            const TComponentStorage<C> Storage = Registry.template FindStorage<C>();
            const uint32 DenseIndex = Storage ? Storage.GetSet()->FindLiveDense(Entity) : FSparseSet::InvalidDenseIndex;
            if (DenseIndex == FSparseSet::InvalidDenseIndex || !MatchesBeside<C>(Registry, Entity))
            {
                return static_cast<TResult*>(nullptr);
            }
            if constexpr (GrantOf<C> == 2)
            {
                Storage.GetSet()->StampIfTracked(DenseIndex);
            }
            return static_cast<TResult*>(&Storage.GetAtDense(DenseIndex));
        }

        // Never creates a pool, so HasWork can ask from any thread. Ignores the Changed and Added filters.
        NODISCARD bool IsEmpty(const FRegistry& Registry) const
        {
            return FViewMaker::Find(Registry, FindDefaultFiltered(Registry)).IsEmpty();
        }

        // Bevy's DefaultQueryFilters, the disabling pool this query skips unless one of its terms names that component.
        NODISCARD static const FSparseSet* FindDefaultFiltered(const FRegistry& Registry)
        {
            const FComponentTypeID Disabling = Registry.GetDisablingComponent();
            return Disabling == InvalidComponentTypeID || NamesComponent(Disabling) ? nullptr : Registry.FindStorage(Disabling);
        }

        template<typename TFunc>
        void ForEach(FRegistry& Registry, TFunc InFunc)
        {
            const FView QueryView = View(Registry);
            auto&& Func = WithOptionals(Registry, Move(InFunc));
            if constexpr (!bHasFilters)
            {
                QueryView.ForEach(Move(Func));
            }
            else
            {
                WalkMatches(Registry, QueryView, [&](FEntity Entity) { QueryView.VisitEntity(Entity, Func); }, FFilters{});
                CompleteRun();
            }
        }

        // Splits the walk across the workers, running it inline when it is too small; a filtered query splits only its matches.
        template<typename TFunc>
        void ParallelForEach(FRegistry& Registry, TFunc&& InFunc, uint32 MinRange = 64, uint32 MinToSplit = 0)
        {
            auto&& Func = WithOptionals(Registry, InFunc);
            if constexpr (!bHasFilters)
            {
                const FView QueryView = View(Registry);
                const uint32 Num = static_cast<uint32>(QueryView.NumDenseSlots());
                if (Num <= MinRange || Num < MinToSplit)
                {
                    QueryView.ForEach(Func);
                    return;
                }
                Jobs::ParallelFor(Num, [&](const Jobs::FRange& Range) { QueryView.ForEachInRange(Range.Start, Range.End, Func); }, MinRange);
            }
            else
            {
                const TVector<FEntity>& Matches = Collect(Registry);
                const FView QueryView = View(Registry);
                Jobs::ParallelForOrSerial(static_cast<uint32>(Matches.Num()), MinToSplit > MinRange ? MinToSplit : MinRange, [&](uint32 Index) { QueryView.VisitEntity(Matches[Index], Func); }, MinRange);
                CompleteRun();
            }
        }

        // The matching entities, held in the query's own scratch until its next Collect; call CompleteRun after visiting them.
        const TVector<FEntity>& Collect(FRegistry& Registry)
        {
            TVector<FEntity>& Out = MatchScratch;
            Out.Reset();
            const FView QueryView = View(Registry);
            if constexpr (!bHasFilters)
            {
                QueryView.ForEachEntity([&](FEntity Entity) { Out.Add(Entity); });
            }
            else
            {
                WalkMatches(Registry, QueryView, [&](FEntity Entity) { Out.Add(Entity); }, FFilters{});
            }
            return Out;
        }

        // After the visits, so their writes carry this run's tick and are not reported back to the next one.
        void CompleteRun()
        {
            if constexpr (bHasFilters)
            {
                LastRunTick = FSparseSet::AdvanceChangeTick();
            }
        }

        void Reset() { LastRunTick = 0; }

        // What a system holding this query reads and writes, as its Declare op records it.
        static void DeclareAccess(FSystemAccess& Access)
        {
            const int32 Membership = DeclareMembership(Access);
            (DeclareTerm<TTerms>(Access, Membership), ...);
        }


    private:

        template<typename TFunc>
        NODISCARD static decltype(auto) WithOptionals(FRegistry& Registry, TFunc&& Func)
        {
            if constexpr (!bHasOptionals)
            {
                return Forward<TFunc>(Func);
            }
            else
            {
                return MakeOptionalAdapter(Registry, Forward<TFunc>(Func), FOptionals{});
            }
        }

        template<typename TFunc, typename... TOptionals>
        NODISCARD static auto MakeOptionalAdapter(FRegistry& Registry, TFunc&& Func, TTypeList<TOptionals...>)
        {
            using FAdapter = QueryInternal::TOptionalAdapter<TFunc, FArgs, FOptionals>;
            return FAdapter{ Forward<TFunc>(Func), decltype(FAdapter::Storages)(Registry.template FindStorage<QueryInternal::TOptionalComponent<TOptionals>>()...) };
        }

        template<typename TOnMatch, typename... TFilterTerms>
        void WalkMatches(FRegistry& Registry, const FView& QueryView, TOnMatch&& OnMatch, TTypeList<TFilterTerms...>)
        {
            using FFilterList = QueryInternal::TFilterList<TFilterTerms...>;
            using FFirst      = typename FFilterList::First;

            (EnsureTracked<typename TFilterTerms::Component>(Registry), ...);

            const uint32 Since = LastRunTick;
            const FSparseSet* Pool = Registry.FindStorage(GetComponentTypeID<typename FFirst::Component>());
            if (Pool != nullptr)
            {
                const uint32* Ticks  = QueryInternal::bIsAdded<FFirst> ? Pool->GetAddedTickData() : Pool->GetChangeTickData();
                const FEntity* Dense = Pool->GetDenseData();
                const uint32 TickSince = Pool->ClampSince(Since);
                for (int32 Index = Pool->GetDenseSize(); Index-- > 0;)
                {
                    const FEntity Entity = Dense[Index];
                    if (Entity.IsTombstone() || (Ticks != nullptr && !FSparseSet::IsNewerTick(Ticks[Index], TickSince)))
                    {
                        continue;
                    }
                    if (FFilterList::RestPass(Registry, Entity, Since) && QueryView.Contains(Entity))
                    {
                        OnMatch(Entity);
                    }
                }
            }
        }

        template<typename T>
        static void EnsureTracked(FRegistry& Registry)
        {
            const FSparseSet* Pool = Registry.FindStorage(GetComponentTypeID<T>());
            if (Pool != nullptr && !Pool->IsTrackingChanges())
            {
                Registry.TrackChanges<T>();
            }
        }

        // Holds every include and With besides C, which the caller already found, and no Without. Changed and Added never decide membership.
        template<typename C>
        NODISCARD static bool MatchesBeside(const FRegistry& Registry, FEntity Entity)
        {
            const FSparseSet* DefaultFiltered = FindDefaultFiltered(Registry);
            return ((bIsHeldInclude<TTerms, C> || TermMatches<TTerms>(Registry, Entity)) && ...) && (DefaultFiltered == nullptr || !DefaultFiltered->Contains(Entity));
        }

        template<typename TTerm, typename C>
        static constexpr bool bIsHeldInclude = !QueryInternal::bIsFilter<TTerm> && !bIsOptionalTerm<TTerm> && !bIsAllowTerm<TTerm> && !bIsWithoutTerm<TTerm>
                                               && std::is_same_v<typename QueryInternal::TMembershipOf<TTerm>::Component, C>;

        NODISCARD static bool NamesComponent(FComponentTypeID TypeID)
        {
            return ((GetComponentTypeID<typename QueryInternal::TNamedBy<TTerms>::Component>() == TypeID) || ...);
        }

        template<typename TTerm>
        NODISCARD static bool TermMatches(const FRegistry& Registry, FEntity Entity)
        {
            if constexpr (QueryInternal::bIsFilter<TTerm> || bIsOptionalTerm<TTerm> || bIsAllowTerm<TTerm>)
            {
                return true;
            }
            else
            {
                const FSparseSet* Pool = Registry.FindStorage(GetComponentTypeID<typename QueryInternal::TMembershipOf<TTerm>::Component>());
                const bool bHeld = Pool != nullptr && Pool->Contains(Entity);
                return bIsWithoutTerm<TTerm> ? !bHeld : bHeld;
            }
        }

        static int32 DeclareMembership(FSystemAccess& Access)
        {
            uint32 With[sizeof...(TTerms)] = {};
            uint32 Without[sizeof...(TTerms) + 1] = {};
            int32 NumWith = 0;
            int32 NumWithout = 0;
            ([&]
            {
                if constexpr (!QueryInternal::bIsFilter<TTerms> && !bIsOptionalTerm<TTerms> && !bIsAllowTerm<TTerms>)
                {
                    const uint32 Id = static_cast<uint32>(GetComponentTypeID<typename QueryInternal::TMembershipOf<TTerms>::Component>());
                    bIsWithoutTerm<TTerms> ? (void)(Without[NumWithout++] = Id) : (void)(With[NumWith++] = Id);
                }
            }(), ...);
            if (const FComponentTypeID Disabling = FComponentTypeRegistry::Get().GetDisablingComponent(); Disabling != InvalidComponentTypeID && !NamesComponent(Disabling))
            {
                Without[NumWithout++] = static_cast<uint32>(Disabling);
            }
            return DeclareParamMembership(Access, With, NumWith, Without, NumWithout);
        }

        // A component that reaches other entities is touched past the query's own, so its access is declared unscoped.
        template<typename TTerm>
        static constexpr int32 ScopeOf(int32 QueryMembership)
        {
            if constexpr (QueryInternal::bIsFilter<TTerm> || bIsAllowTerm<TTerm>)
            {
                return QueryMembership;
            }
            else if constexpr (bIsOptionalTerm<TTerm>)
            {
                return Constants::kIndexNone;
            }
            else
            {
                using TComponent = typename QueryInternal::TMembershipOf<TTerm>::Component;
                return TComponentTraits<TComponent>::bReachesOtherEntities ? Constants::kIndexNone : QueryMembership;
            }
        }

        template<typename C, typename TTerm>
        static constexpr int32 TermGrant()
        {
            if constexpr (bIsOptionalTerm<TTerm>)
            {
                return TermGrant<C, typename TTerm::Spelling>();
            }
            else if constexpr (bIsAccessWrapper<TTerm>)
            {
                return std::is_same_v<typename TTerm::Component, C> ? (TTerm::bWrite ? 2 : 1) : 0;
            }
            else if constexpr (QueryInternal::bIsFilter<TTerm>)
            {
                return std::is_same_v<typename TTerm::Component, C> ? 1 : 0;
            }
            else if constexpr (bIsMembershipTerm<TTerm> || bIsAllowTerm<TTerm>)
            {
                return 0;
            }
            else if constexpr (std::is_const_v<TTerm>)
            {
                return std::is_same_v<std::remove_const_t<TTerm>, C> ? 1 : 0;
            }
            else
            {
                return std::is_same_v<TTerm, C> ? 2 : 0;
            }
        }

        template<typename C>
        static constexpr int32 GrantOf = [] { int32 Best = 0; ((Best = TermGrant<C, TTerms>() > Best ? TermGrant<C, TTerms>() : Best), ...); return Best; }();

        template<typename TTerm>
        static void DeclareTerm(FSystemAccess& Access, int32 QueryMembership)
        {
            const int32 Membership = ScopeOf<TTerm>(QueryMembership);
            if constexpr (bIsOptionalTerm<TTerm>)
            {
                DeclareTerm<typename TTerm::Spelling>(Access, Membership);
            }
            else if constexpr (bIsAllowTerm<TTerm>)
            {
            }
            else if constexpr (bIsAccessWrapper<TTerm>)
            {
                const uint32 Id = static_cast<uint32>(GetComponentTypeID<typename TTerm::Component>());
                TTerm::bWrite ? DeclareParamWrite(Access, Id, true, Membership) : DeclareParamRead(Access, Id, true, Membership);
            }
            else if constexpr (QueryInternal::bIsFilter<TTerm>)
            {
                // The walk reads the whole pool's ticks, past the query's own entities, so it stays unfiltered.
                const uint32 Id = static_cast<uint32>(GetComponentTypeID<typename TTerm::Component>());
                DeclareParamRead(Access, Id, true);
                DeclareParamTracked(Access, Id);
            }
            else if constexpr (std::is_const_v<TTerm>)
            {
                DeclareParamRead(Access, static_cast<uint32>(GetComponentTypeID<std::remove_const_t<TTerm>>()), true, Membership);
            }
            else if constexpr (bIsMembershipTerm<TTerm>)
            {
                DeclareParamPool(Access, static_cast<uint32>(GetComponentTypeID<typename TTerm::Component>()));
            }
            else
            {
                DeclareParamWrite(Access, static_cast<uint32>(GetComponentTypeID<TTerm>()), true, Membership);
            }
        }

        TVector<FEntity> MatchScratch;
        uint32 LastRunTick = 0;
        FRegistry* Bound = nullptr;

        NODISCARD FRegistry& BoundRegistry() const
        {
            DEBUG_ASSERT(Bound != nullptr, "A query is bound to a world only as a member of an entity system");
            return *Bound;
        }

        // A function-local table, so it is built only where a system constructs the query and every component it names is complete.
        static const FSystemParamOps& GetOps()
        {
            static const FSystemParamOps Ops
            {
                .Bind    = [](void* Param, CWorld& World) { static_cast<TQuery*>(Param)->Bound = &GetSystemRegistry(World); },
                .Declare = [](const void*, FSystemAccess& Access) { DeclareAccess(Access); },
                .HasWork = [](const void* Param) { return !static_cast<const TQuery*>(Param)->IsEmpty(); },
            };
            return Ops;
        }
    };

    // A system member declaring what the system reads and writes by entity, with no walk of its own, so it never decides whether there is work.
    template<typename... TTerms>
        requires (bIsAccessWrapper<TTerms> && ...)
    class TLookup
    {
    public:

        TLookup() { RegisterSystemParam(this, GetOps()); }

        template<typename C>
        NODISCARD auto* TryGet(FEntity Entity) const
        {
            static_assert(bNames<C>, "TryGet reaches only the components this lookup names");
            return Bound->template TryGet<std::conditional_t<bWrites<C>, Write<C>, ECS::Read<C>>>(Entity);
        }

        template<typename C>
        NODISCARD auto& Get(FEntity Entity) const
        {
            auto* Component = TryGet<C>(Entity);
            DEBUG_ASSERT(Component != nullptr, "Get on an entity that lacks the component");
            return *Component;
        }

        // Reads a component the lookup may write, without marking it changed.
        template<typename C>
        NODISCARD const C* TryRead(FEntity Entity) const
        {
            static_assert(bNames<C>, "TryRead reaches only the components this lookup names");
            return Bound->template TryGet<ECS::Read<C>>(Entity);
        }

        template<typename C>
        NODISCARD bool Contains(FEntity Entity) const
        {
            static_assert(bNames<C>, "Contains reaches only the components this lookup names");
            return Bound->template HasAll<C>(Entity);
        }

    private:

        template<typename C> static constexpr bool bNames  = (std::is_same_v<typename TTerms::Component, C> || ...);
        template<typename C> static constexpr bool bWrites = ((std::is_same_v<typename TTerms::Component, C> && TTerms::bWrite) || ...);

        FRegistry* Bound = nullptr;

        template<typename TTerm>
        static void DeclareTerm(FSystemAccess& Access)
        {
            const uint32 Id = static_cast<uint32>(GetComponentTypeID<typename TTerm::Component>());
            TTerm::bWrite ? DeclareParamWrite(Access, Id, true) : DeclareParamRead(Access, Id, true);
        }

        static const FSystemParamOps& GetOps()
        {
            static const FSystemParamOps Ops
            {
                .Bind    = [](void* Param, CWorld& World) { static_cast<TLookup*>(Param)->Bound = &GetSystemRegistry(World); },
                .Declare = [](const void*, FSystemAccess& Access) { (DeclareTerm<TTerms>(Access), ...); },
            };
            return Ops;
        }
    };

    template<typename T> inline constexpr bool bIsQuery                  = false;
    template<typename... Ts> inline constexpr bool bIsQuery<TQuery<Ts...>> = true;
}
