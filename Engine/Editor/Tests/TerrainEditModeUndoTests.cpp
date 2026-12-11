#include <gtest/gtest.h>
#include <imgui.h>

#include "Core/Object/ObjectCore.h"
#include "UI/Tools/FSceneEditorTool.h"
#include "UI/Tools/TerrainEditMode.h"
#include "UI/Tools/WorldEditorMode.h"
#include "World/World.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    class FTerrainUndoTestSceneTool : public FSceneEditorTool
    {
    public:
        LUMINA_EDITOR_TOOL(FTerrainUndoTestSceneTool)

        explicit FTerrainUndoTestSceneTool(CWorld* InWorld)
            : FSceneEditorTool(nullptr, "TerrainUndoTest", InWorld)
        {}

        void OnInitialize() override {}

        using FSceneEditorTool::BeginTransaction;
        using FSceneEditorTool::BeginCreationTransaction;
        using FSceneEditorTool::EndTransaction;
        using FSceneEditorTool::BeginComponentTransaction;
        using FSceneEditorTool::AbortTransaction;
        using FSceneEditorTool::GetTransactionManager;
    };

    // Mirrors FWorldEditorTool's own forwarding, so the test drives the mode's real transaction calls.
    class FTestEditorModeContext final : public IEditorModeContext
    {
    public:
        explicit FTestEditorModeContext(FTerrainUndoTestSceneTool& InTool) : Tool(&InTool) {}

        void BeginModeTransaction() override { Tool->BeginTransaction(); }
        void EndModeTransaction(const char* Name) override { Tool->EndTransaction(FName(Name)); }
        void BeginModeCreationTransaction() override { Tool->BeginCreationTransaction(); }
        void BeginModeObjectTransaction(CObject*, const FObjectSnapshotCommand::FSerializer&) override {}
        void RunModeObjectTransaction(const char*, CObject*, const FObjectSnapshotCommand::FSerializer&, const TFunction<void()>& Edit) override
        {
            if (Edit)
            {
                Edit();
            }
        }
        void RecordModeCommand(TUniquePtr<IUndoableCommand> Command) override { Tool->RecordCommand(Move(Command)); }
        void BeginModeComponentTransaction(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType) override { Tool->BeginComponentTransaction(Entities, ComponentType); }
        void AbortModeTransaction() override { Tool->AbortTransaction(); }
        FModeGizmoSettings GetModeGizmoSettings() const override { return {}; }
        void SetModeGizmoHovered(bool) override {}
        ECS::FEntity GetModeSelectionFocus() const override { return ECS::NullEntity; }
        void SetModeSelection(ECS::FEntity) override {}

    private:
        FTerrainUndoTestSceneTool* Tool;
    };

    CWorld* MakeTerrainTestWorld()
    {
        STransformComponent::StaticStruct();
        SNameComponent::StaticStruct();
        STerrainComponent::StaticStruct();
        RegisterPendingTypes();

        CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        FWorldTestAccess::SetWorldType(*World, EWorldType::Editor);
        return World;
    }
}

TEST(TerrainEditModeUndo, UndoAfterEnteringAnEmptyWorldRemovesTheTerrain)
{
    CWorld* World = MakeTerrainTestWorld();
    ECS::FRegistry& Registry = World->GetEntityRegistry();

    FTerrainUndoTestSceneTool Tool(World);
    FTestEditorModeContext ModeContext(Tool);

    FTerrainEditMode Mode;
    Mode.SetContext(&ModeContext);
    Mode.OnEnter(World);

    ECS::FEntity Created = ECS::NullEntity;
    Registry.View<STerrainComponent>().ForEach([&](ECS::FEntity Entity, STerrainComponent&) { Created = Entity; });
    ASSERT_TRUE(Registry.IsValid(Created));

    ASSERT_TRUE(Tool.Undo());
    EXPECT_FALSE(Registry.IsValid(Created));
}

TEST(TerrainEditModeUndo, UndoAfterASculptOutsideTheModePutsTheGroundBack)
{
    CWorld* World = MakeTerrainTestWorld();
    FTerrainUndoTestSceneTool Tool(World);

    const ECS::FEntity Entity = FTerrainEditMode::CreateDefaultTerrain(World);
    const FVector3 Origin = World->GetEntityTransform(Entity).GetLocation();

    FTerrainSculptDab Dab;
    Dab.TerrainOrigin = Origin;
    Dab.WorldPosition = Origin;
    Dab.Radius        = 200.0f;
    Dab.Strength      = 1.0f;
    Dab.DeltaSeconds  = 1.0f;

    const FName Label("Sculpt Terrain");
    Tool.RunTransacted(Label, [&]
    {
        STerrainComponent& Terrain = World->GetComponent<STerrainComponent>(Entity);
        const TSharedPtr<FTerrainStore> Store = Terrain.Store;
        Store->BeginEdit();
        FTerrainSculptSystem::ApplyDab(Terrain, Dab);
        Tool.RecordCommand(FTerrainEditMode::MakeStoreEditCommand(Label, Store, Store->EndEdit()));
    }, { Entity });

    const auto HeightAtOrigin = [&]
    {
        float Height = 0.0f;
        FTerrainSculptSystem::SampleHeight(World->GetComponent<STerrainComponent>(Entity), Origin, Origin.x, Origin.z, Height);
        return Height;
    };
    const float Raised = HeightAtOrigin();
    ASSERT_GT(Raised, 1.0f);

    ASSERT_TRUE(Tool.Undo());
    EXPECT_NEAR(HeightAtOrigin(), 0.0f, 0.01f);

    ASSERT_TRUE(Tool.Redo());
    EXPECT_NEAR(HeightAtOrigin(), Raised, 0.01f);
}

TEST(TerrainEditModeUndo, UndoAfterCreatingDefaultTerrainRemovesTheEntity)
{
    CWorld* World = MakeTerrainTestWorld();
    ECS::FRegistry& Registry = World->GetEntityRegistry();

    FTerrainUndoTestSceneTool Tool(World);
    FTestEditorModeContext ModeContext(Tool);

    FTerrainEditMode Mode;
    Mode.SetContext(&ModeContext);

    const ECS::FEntity Created = Mode.CreateTerrainTransacted(World);

    ASSERT_TRUE(Registry.IsValid(Created));
    ASSERT_TRUE(Tool.Undo());
    EXPECT_FALSE(Registry.IsValid(Created));

    ASSERT_TRUE(Tool.Redo());
    EXPECT_TRUE(Registry.IsValid(Created));
}
