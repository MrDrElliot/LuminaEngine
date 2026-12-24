#include "RuntimePCH.h"
#include "VisibilityComponent.h"
#include "EditorComponent.h"
#include "Containers/HashTable.h"
#include "Memory/SmartPtr.h"
#include "World/ECS/Registry.h"

namespace Lumina::ECS::Utils
{
    namespace
    {
        struct FVisibilityPropagationState
        {
            uint32 CheckedTick = 0;
            bool bHierarchyChanged = true;
        };

        void OnVisibilityHierarchyChanged(FVisibilityPropagationState* State, ECS::FRegistry&, ECS::FEntity)
        {
            State->bHierarchyChanged = true;
        }
    }

    void PropagateVisibility(ECS::FRegistry& Registry)
    {
        const ECS::FSparseSet* Settings = Registry.FindStorage(ECS::GetComponentTypeID<SVisibilityComponent>());
        const ECS::FSparseSet* Hidden   = Registry.FindStorage(ECS::GetComponentTypeID<SInheritedHiddenTag>());
        const ECS::FSparseSet* EditorHidden = Registry.FindStorage(ECS::GetComponentTypeID<FHiddenInEditorTag>());
        const auto IsMissingOrEmpty = [](const ECS::FSparseSet* Storage) { return Storage == nullptr || Storage->IsEmpty(); };
        if (IsMissingOrEmpty(Settings) && IsMissingOrEmpty(Hidden) && IsMissingOrEmpty(EditorHidden))
        {
            return;
        }

        // Boxed, so the hierarchy listener keeps its address while the context grows.
        FVisibilityPropagationState* State = nullptr;
        if (TUniquePtr<FVisibilityPropagationState>* Holder = Registry.Ctx().Find<TUniquePtr<FVisibilityPropagationState>>())
        {
            State = Holder->get();
        }
        else
        {
            State = Registry.Ctx().Emplace<TUniquePtr<FVisibilityPropagationState>>(MakeUnique<FVisibilityPropagationState>()).get();
            Registry.OnHierarchyChanged().Connect<&OnVisibilityHierarchyChanged>(State);
        }

        const uint32 Since = State->CheckedTick;
        const auto HasMoved = [Since](const ECS::FSparseSet* Storage)
        {
            return Storage != nullptr && (Storage->HasAnyChangeSince(Since) || Storage->HasRemovalsSince(Since));
        };
        if (!HasMoved(Settings) && !HasMoved(EditorHidden) && !State->bHierarchyChanged)
        {
            return;
        }
        State->bHierarchyChanged = false;
        State->CheckedTick = ECS::FSparseSet::AdvanceChangeTick();

        // Each Hidden entity hides its subtree down to any descendant that sets its own visibility, which is a root of its own if Hidden.
        THashSet<ECS::FEntity> NowHidden;
        if (Settings != nullptr)
        {
            const auto Visibility = Registry.GetStorage<SVisibilityComponent>();
            const ECS::FHierarchy& Hierarchy = Registry.GetHierarchy();
            TVector<ECS::FEntity> Stack;
            for (ECS::FEntity Root : *Settings)
            {
                if (Visibility.Read(Root).Visibility != EVisibility::Hidden)
                {
                    continue;
                }
                Stack.Add(Root);
                while (!Stack.IsEmpty())
                {
                    const ECS::FEntity Entity = Stack.Pop();
                    NowHidden.Add(Entity);
                    Hierarchy.ForEachChild(Entity, [&](ECS::FEntity Child)
                    {
                        const SVisibilityComponent* Own = Visibility.TryRead(Child);
                        if (Own == nullptr || Own->Visibility == EVisibility::Inherited)
                        {
                            Stack.Add(Child);
                        }
                    });
                }
            }
        }

        // The editor's own hide covers the whole subtree, whatever its descendants set for the game.
        if (EditorHidden != nullptr)
        {
            for (ECS::FEntity Root : *EditorHidden)
            {
                NowHidden.Add(Root);
                Registry.GetHierarchy().ForEachDescendant(Root, [&NowHidden](ECS::FEntity Entity) { NowHidden.Add(Entity); });
            }
        }

        TVector<ECS::FEntity> Shown;
        if (Hidden != nullptr)
        {
            for (ECS::FEntity Entity : *Hidden)
            {
                if (!NowHidden.Contains(Entity))
                {
                    Shown.Add(Entity);
                }
            }
        }
        for (ECS::FEntity Entity : Shown)
        {
            Registry.Remove<SInheritedHiddenTag>(Entity);
        }
        for (ECS::FEntity Entity : NowHidden)
        {
            if (Registry.IsValid(Entity) && !Registry.HasAll<SInheritedHiddenTag>(Entity))
            {
                Registry.Emplace<SInheritedHiddenTag>(Entity);
            }
        }
    }
}
