#pragma once

#include "World/ECS/Registry.h"
#include "World/Entity/Components/TerrainComponent.h"


#include "Containers/Vector.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "EditorTransaction.h"

namespace Lumina
{
    class FTerrainStore;
    class CStruct;
    class CWorld;
    struct FComponentOps;

    // Undo record for a property edit, costing O(edited component x selection) instead of O(world).
    class FEntityComponentSnapshotCommand final : public IUndoableCommand
    {
    public:

        // Captures the before-image immediately, matching FEcsRegistrySnapshotCommand's contract.
        FEntityComponentSnapshotCommand(CWorld* InWorld, TVector<ECS::FEntity> InEntities, CStruct* InComponentType);

        // False for a type with no registered component ops, which has to fall back to the registry form.
        static bool CanSnapshotComponent(const CStruct* ComponentType);

        void Undo() override;
        void Redo() override;

        // Captures the after-image.
        void Finalize() override;

        // An edit that ended where it started leaves no undo step.
        bool IsNoOp() const override { return Before == After; }
        void MarkChanged() const override;

    private:

        // A script reload replaces a component's layout, so the type is looked up again rather than trusted from the edit.
        NODISCARD CStruct* ResolveType() const;

        void Capture(TVector<uint8>& Out, TVector<TVector<FName>>& OutOverrides) const;
        void Restore(const TVector<uint8>& In, const TVector<TVector<FName>>& Overrides) const;
        void KeepTerrainStores();

        // Weak, since a strong ref would keep a torn-down world alive and stop a stale undo from no-opping.
        TWeakObjectPtr<CWorld>  World;

        TVector<ECS::FEntity>   Entities;
        CStruct*                ComponentType = nullptr;

        // Null for a type with no registered ops, which disables the command rather than half-applying it.
        const FComponentOps*    Ops = nullptr;

        TVector<uint8>          Before;
        TVector<uint8>          After;

        // Each entity's prefab override paths for the component, restored with the value so the inherited rest follows the prefab.
        TVector<TVector<FName>> OverridesBefore;
        TVector<TVector<FName>> OverridesAfter;

        // Whether each entity carried the component when the before-image was taken.
        TVector<uint8>          PresentBefore;
        // Undo rebuilds a terrain from its data file, so the step keeps its unsaved edits alive.
        TVector<TSharedPtr<FTerrainStore>> TerrainStores;
    };
}
