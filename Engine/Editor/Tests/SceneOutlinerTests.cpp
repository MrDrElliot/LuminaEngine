#include <gtest/gtest.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <filesystem>

#include "ImGuiTestHarness.h"
#include "ScriptableEditorTestTypes.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Core/Object/ObjectCore.h"
#include "Platform/Time/PlatformTime.h"
#include "Scripting/EntityScript.h"
#include "Settings/EditorSettings.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/ObjectArchiver.h"
#include "UI/Tools/EditorToolContext.h"
#include "UI/Tools/FSceneEditorTool.h"
#include "UI/Tools/OutlinerState.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/SceneFolderComponent.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/EntityUtils.h"
#include "World/World.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    class FOutlinerTestSceneTool : public FSceneEditorTool
    {
    public:
        LUMINA_EDITOR_TOOL(FOutlinerTestSceneTool)

        explicit FOutlinerTestSceneTool(CWorld* InWorld)
            : FSceneEditorTool(nullptr, "OutlinerTest", InWorld)
        {}

        void OnInitialize() override {}
        bool SupportsSceneFolders() const override { return true; }

        using FSceneEditorTool::AddSelectedEntity;
        using FSceneEditorTool::CanUndo;
        using FSceneEditorTool::ClearSelectedEntities;
        using FSceneEditorTool::CreateSceneFolder;
        using FSceneEditorTool::DeleteSelection;
        using FSceneEditorTool::Details;
        using FSceneEditorTool::DetailsWindows;
        using FSceneEditorTool::DrawOutliner;
        using FSceneEditorTool::GetComponentEditTargets;
        using FSceneEditorTool::GetDetailsEntity;
        using FSceneEditorTool::GetDetailsTargets;
        using FSceneEditorTool::DropDetails;
        using FSceneEditorTool::MoveEntitiesToFolder;
        using FSceneEditorTool::RenameEntityTransacted;
        using FSceneEditorTool::SetEntitiesDisabled;
        using FSceneEditorTool::SetEntitiesHiddenInEditor;
        using FSceneEditorTool::OutlinerToggle_Enabled;
        using FSceneEditorTool::OutlinerToggle_Visible;
        using FSceneEditorTool::OutlinerToggle_Warning;
        using FSceneEditorTool::OnPostPropertyChangeEvent;
        using FSceneEditorTool::PasteComponent;
        using FSceneEditorTool::ProcessDetailsWindows;
        using FSceneEditorTool::ProcessScriptButtonRequests;
        using FSceneEditorTool::RebuildPropertyTables;
        using FSceneEditorTool::RequestDetailsWindow;
        using FSceneEditorTool::Undo;

        void PressScriptButton(ECS::FEntity Entity, CEntityScript& Script, const char* Name)
        {
            ScriptButtonRequests.Add(FScriptButtonRequest{ Entity, TStrongObjectPtr<CEntityScript>(&Script), FName(Name) });
            ProcessScriptButtonRequests();
        }

        void Observe(CWorld* Other)
        {
            ObservedWorld = Other;
            ResetOutliner();
        }

        void Refresh()
        {
            Outliner.List.RebuildIfDirty(Outliner.Context);
            FlushOutlinerPending();
            UpdateOutlinerSearch();
        }

        void Search(const char* Text)
        {
            ImStrncpy(Outliner.Filter.FilterName.InputBuf, Text, IM_ARRAYSIZE(Outliner.Filter.FilterName.InputBuf));
            Refresh();
        }

        void FilterComponent(const char* Component) { Outliner.Filter.ComponentFilters.Add(FName(Component)); }

        void Rebuild()
        {
            Outliner.List.MarkTreeDirty();
            Refresh();
        }

        int32 LayOutRows()
        {
            Refresh();
            return Outliner.List.GetDisplayedRows(Outliner.Context).Num();
        }

        bool HasAllMatchRows() const { return Outliner.Filter.NumWithRows == Outliner.Filter.Found.Num(); }

        // The rows on display as "Parent >Child Other", a > per level.
        FString Rows()
        {
            Refresh();
            FString Out;
            for (FTreeNodeID Row : Outliner.List.GetDisplayedRows(Outliner.Context))
            {
                Out += Out.IsEmpty() ? "" : " ";
                for (FTreeNodeID Above = Outliner.List.GetParentNode(Row); Above.IsValid(); Above = Outliner.List.GetParentNode(Above))
                {
                    Out += ">";
                }
                const FString& Label = Outliner.List.Get<FTreeNodeDisplay>(Row).DisplayName;
                Out += Label.Mid(Label.Find(' ') + 1);
            }
            return Out;
        }

        void Open(ECS::FEntity Entity)
        {
            Refresh();
            Outliner.List.ExpandNode(*Outliner.EntityRows.Find(Entity), Outliner.Context);
        }

        FTreeNodeState RowState(ECS::FEntity Entity)
        {
            Refresh();
            BuildOutlinerPath(Entity);
            const FTreeNodeID Row = *Outliner.EntityRows.Find(Entity);
            PrepareOutlinerRow(Outliner.List, Row);
            return Outliner.List.Get<FTreeNodeState>(Row);
        }

        int32 RowChildCount(ECS::FEntity Entity)
        {
            RowState(Entity);
            return Outliner.List.Get<FTreeNodeDisplay>(*Outliner.EntityRows.Find(Entity)).ChildCount;
        }

        int32 TakeDeleteRequests()
        {
            int32 Count = 0;
            for (; !EntityDestroyRequests.IsEmpty(); EntityDestroyRequests.Pop())
            {
                ++Count;
            }
            return Count;
        }
    };

    CWorld* MakeWorld()
    {
        STransformComponent::StaticStruct();
        SNameComponent::StaticStruct();
        STagComponent::StaticStruct();
        SDisabledTag::StaticStruct();
        SPointLightComponent::StaticStruct();
        SSceneFolderComponent::StaticStruct();
        RegisterPendingTypes();
        CWorld* World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
        FWorldTestAccess::SetWorldType(*World, EWorldType::Editor);
        FWorldTestAccess::CreateSingletonEntity(*World);
        World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World);
        return World;
    }

    class SceneOutliner : public testing::Test
    {
    protected:

        SceneOutliner()
            : World(MakeWorld())
            , Registry(World->GetEntityRegistry())
            , Tool(World)
        {
            Registry.GetSignals<SNameComponent>().OnConstruct.Connect<&FSceneEditorTool::OnOutlinerEntityConstructed>(&Tool);
            Registry.GetSignals<SNameComponent>().OnDestroy.Connect<&FSceneEditorTool::OnOutlinerEntityDestroyed>(&Tool);
        }

        ~SceneOutliner() override
        {
            Registry.GetSignals<SNameComponent>().OnConstruct.Disconnect<&FSceneEditorTool::OnOutlinerEntityConstructed>(&Tool);
            Registry.GetSignals<SNameComponent>().OnDestroy.Disconnect<&FSceneEditorTool::OnOutlinerEntityDestroyed>(&Tool);
            GetMutableDefault<CSceneOutlinerSettings>()->bManualOrder = false;
        }

        ECS::FEntity Spawn(const char* Name, ECS::FEntity Parent = ECS::NullEntity)
        {
            const ECS::FEntity Entity = World->ConstructEntity(Name);
            if (!Parent.IsNull())
            {
                Registry.AttachChild(Entity, Parent);
            }
            return Entity;
        }

        FString ChildNames(ECS::FEntity Parent) const
        {
            FString Out;
            Registry.GetHierarchy().ForEachChild(Parent, [&](ECS::FEntity Child) { Out += *Registry.Get<SNameComponent>(Child).Name; });
            return Out;
        }

        CWorld*                 World;
        ECS::FRegistry&         Registry;
        FOutlinerTestSceneTool  Tool;
    };
}

TEST_F(SceneOutliner, RowsReadInNameOrder)
{
    Spawn("Lamp");
    Spawn("Crate_10");
    const ECS::FEntity Crate = Spawn("Crate_2");
    Spawn("Wheel", Crate);
    Spawn("Axle", Crate);
    Tool.Open(Crate);
    EXPECT_EQ(Tool.Rows(), FString("Crate_2 >Axle >Wheel Crate_10 Lamp"));

    // Added and renamed rows find their place without a rebuild.
    Spawn("Door");
    Spawn("Bolt", Crate);
    EXPECT_EQ(Tool.Rows(), FString("Crate_2 >Axle >Bolt >Wheel Crate_10 Door Lamp"));
    Tool.RenameEntityTransacted(Crate, "Zebra");
    EXPECT_EQ(Tool.Rows(), FString("Crate_10 Door Lamp Zebra >Axle >Bolt >Wheel"));
}

TEST_F(SceneOutliner, FoldersComeFirst)
{
    const ECS::FEntity Apple = Spawn("Apple");
    const ECS::FEntity Pear = Spawn("Pear");
    Tool.CreateSceneFolder("Zoo", 0);
    const uint32 Fruit = Tool.CreateSceneFolder("Fruit", 0);
    Tool.MoveEntitiesToFolder({ Pear }, Fruit);
    EXPECT_EQ(Tool.Rows(), FString("Fruit Zoo Apple"));
    EXPECT_FALSE(Registry.GetHierarchy().GetParent(Apple) == Pear);
}

TEST_F(SceneOutliner, SearchFindsRowsBelowClosedParents)
{
    const ECS::FEntity House = Spawn("House");
    const ECS::FEntity Room = Spawn("Room", House);
    Spawn("Chair", Room);
    Spawn("Table", Room);
    Spawn("Tree");
    ASSERT_EQ(Tool.Rows(), FString("House Tree"));

    Tool.Search("chair");
    EXPECT_EQ(Tool.Rows(), FString("House >Room >>Chair"));

    Tool.Search("");
    EXPECT_EQ(Tool.Rows(), FString("House Tree"));
}

TEST_F(SceneOutliner, ClearingASearchRevealsTheSelection)
{
    const ECS::FEntity House = Spawn("House");
    const ECS::FEntity Chair = Spawn("Chair", House);
    Tool.Search("chair");
    Tool.AddSelectedEntity(Chair);
    Tool.Search("");
    EXPECT_EQ(Tool.Rows(), FString("House >Chair"));
}

TEST_F(SceneOutliner, SearchTermsNarrowByComponentTagAndState)
{
    const ECS::FEntity Lamp = Spawn("Lamp");
    const ECS::FEntity Torch = Spawn("Torch");
    const ECS::FEntity Orc = Spawn("Orc");
    const ECS::FEntity Axe = Spawn("Axe", Orc);
    Registry.Emplace<SPointLightComponent>(Lamp);
    Registry.Emplace<SPointLightComponent>(Torch);
    ECS::Utils::SetEntityTag(Registry, Orc, "Enemy");
    Registry.Emplace<SDisabledTag>(Orc);
    Registry.Emplace<FHiddenInEditorTag>(Torch);

    Tool.Search("c:light");
    EXPECT_EQ(Tool.Rows(), FString("Lamp Torch"));
    Tool.Search("c:light lam");
    EXPECT_EQ(Tool.Rows(), FString("Lamp"));
    Tool.Search("tag:enemy");
    EXPECT_EQ(Tool.Rows(), FString("Orc"));
    Tool.Search("is:disabled");
    EXPECT_EQ(Tool.Rows(), FString("Orc >Axe"));
    Tool.Search("is:hidden");
    EXPECT_EQ(Tool.Rows(), FString("Torch"));
    Tool.Search("tag:nobody");
    EXPECT_EQ(Tool.Rows(), FString());

    // Nothing after the prefix yet, so nothing is filtered.
    Tool.Search("tag:");
    EXPECT_EQ(Tool.Rows(), FString("Lamp Orc Torch"));

    Tool.FilterComponent("SPointLightComponent");
    EXPECT_EQ(Tool.Rows(), FString("Lamp Torch"));
    EXPECT_TRUE(Registry.IsValid(Axe));
}

TEST_F(SceneOutliner, SearchLeavesOutWhatAMinusMatches)
{
    const ECS::FEntity Lamp = Spawn("Lamp");
    const ECS::FEntity Torch = Spawn("Torch");
    const ECS::FEntity Orc = Spawn("Orc");
    Spawn("Half-Orc");
    Registry.Emplace<SPointLightComponent>(Lamp);
    Registry.Emplace<SPointLightComponent>(Torch);
    Registry.Emplace<SDisabledTag>(Torch);
    ECS::Utils::SetEntityTag(Registry, Orc, "Enemy");

    Tool.Search("-c:light");
    EXPECT_EQ(Tool.Rows(), FString("Half-Orc Orc"));
    Tool.Search("c:light -is:disabled");
    EXPECT_EQ(Tool.Rows(), FString("Lamp"));
    Tool.Search("orc -tag:enemy -is:disabled");
    EXPECT_EQ(Tool.Rows(), FString("Half-Orc"));
    Tool.Search("-orc -torch");
    EXPECT_EQ(Tool.Rows(), FString("Lamp"));

    // Inside a word it is part of the name.
    Tool.Search("half-orc");
    EXPECT_EQ(Tool.Rows(), FString("Half-Orc"));

    // Matching nothing leaves nothing out, and half a term does nothing yet.
    for (const char* Text : { "-tag:nobody", "-", "-c:" })
    {
        Tool.Search(Text);
        EXPECT_EQ(Tool.Rows(), FString("Half-Orc Lamp Orc Torch")) << Text;
    }
}

TEST_F(SceneOutliner, SearchTakesEitherSideOfAnOr)
{
    const ECS::FEntity Lamp = Spawn("Lamp");
    const ECS::FEntity Torch = Spawn("Torch");
    const ECS::FEntity Orc = Spawn("Orc");
    Spawn("Door");
    Registry.Emplace<SPointLightComponent>(Lamp);
    Registry.Emplace<SPointLightComponent>(Torch);
    ECS::Utils::SetEntityTag(Registry, Orc, "Enemy");

    for (const char* Text : { "lamp | tag:enemy", "lamp|tag:enemy", "lamp OR tag:enemy" })
    {
        Tool.Search(Text);
        EXPECT_EQ(Tool.Rows(), FString("Lamp Orc")) << Text;
    }

    // A space binds tighter than an or.
    Tool.Search("torch c:light | orc -tag:enemy | door");
    EXPECT_EQ(Tool.Rows(), FString("Door Torch"));

    // One side still being typed must not bring in everything.
    for (const char* Text : { "lamp |", "| lamp", "lamp | c:", "lamp OR", "lamp || -" })
    {
        Tool.Search(Text);
        EXPECT_EQ(Tool.Rows(), FString("Lamp")) << Text;
    }

    // Lowercase, it is only text to look for.
    Tool.Search("or");
    EXPECT_EQ(Tool.Rows(), FString("Door Orc Torch"));

    // The filter popup narrows every side.
    Tool.FilterComponent("SPointLightComponent");
    Tool.Search("lamp | door");
    EXPECT_EQ(Tool.Rows(), FString("Lamp"));
}

TEST_F(SceneOutliner, SearchFindsPrefabsScriptsAndTheSelection)
{
    const ECS::FEntity Placed = Spawn("Placed");
    const ECS::FEntity Scripted = Spawn("Scripted");
    const ECS::FEntity Picked = Spawn("Picked");
    Registry.Emplace<SPrefabInstanceComponent>(Placed);
    Registry.Emplace<SEntityScriptComponent>(Scripted);
    Tool.AddSelectedEntity(Picked);

    Tool.Search("is:prefab");
    EXPECT_EQ(Tool.Rows(), FString("Placed"));
    Tool.Search("is:script");
    EXPECT_EQ(Tool.Rows(), FString("Scripted"));
    Tool.Search("is:selected | is:script");
    EXPECT_EQ(Tool.Rows(), FString("Picked Scripted"));
    Tool.Search("-is:selected -is:script");
    EXPECT_EQ(Tool.Rows(), FString("Placed"));
}

TEST_F(SceneOutliner, WarningsComeFromComponentsRequiredPropertiesAndScripts)
{
    const ECS::FEntity Body = Spawn("Body");
    Registry.Emplace<SRigidBodyComponent>(Body);
    const TVector<FEntityWarning> BodyWarnings = FEntityWarnings::Collect(Registry, Body);
    ASSERT_EQ(BodyWarnings.Num(), 1);
    EXPECT_EQ(BodyWarnings[0].Component, SRigidBodyComponent::StaticStruct());
    Registry.Emplace<SBoxColliderComponent>(Body);
    EXPECT_TRUE(FEntityWarnings::Collect(Registry, Body).IsEmpty());

    const ECS::FEntity Scripted = Spawn("Scripted");
    TStrongObjectPtr<CEditorSideTestScript> Script = NewObject<CEditorSideTestScript>();
    Registry.Emplace<SEntityScriptComponent>(Scripted).Scripts.Add(Script);
    EXPECT_EQ(FEntityWarnings::Collect(Registry, Scripted).Num(), 3) << "a line each for the script's two, and its empty Goal";
    EXPECT_EQ(Script->GetWorld(), nullptr) << "the world is only lent for the check";

    const THashSet<ECS::FEntity> All = FEntityWarnings::FindAll(Registry);
    EXPECT_TRUE(All.Contains(Scripted) && !All.Contains(Body) && All.Num() == 1);

    Tool.Search("is:warning");
    EXPECT_EQ(Tool.Rows(), FString("Scripted"));
    Tool.Search("-is:warning");
    EXPECT_EQ(Tool.Rows(), FString("Body"));

    constexpr uint8 WarningBit = 1u << FOutlinerTestSceneTool::OutlinerToggle_Warning;
    EXPECT_NE(Tool.RowState(Scripted).ShownToggles & WarningBit, 0);
    EXPECT_EQ(Tool.RowState(Body).ShownToggles & WarningBit, 0);

    FWorldTestAccess::SetWorldType(*World, EWorldType::Game);
    EXPECT_EQ(Tool.RowState(Scripted).ShownToggles & WarningBit, 0) << "a game may set things up as it runs";
    FWorldTestAccess::SetWorldType(*World, EWorldType::Editor);
}

TEST_F(SceneOutliner, AScriptButtonChangesTheLevelAsOneUndoStep)
{
    const ECS::FEntity Entity = Spawn("Generator");
    TStrongObjectPtr<CEditorSideTestScript> Script = NewObject<CEditorSideTestScript>();
    Registry.Emplace<SEntityScriptComponent>(Entity).Scripts.Add(Script);

    Tool.PressScriptButton(Entity, *Script, "Generate");
    EXPECT_FALSE(World->GetEntityByName("Generated").IsNull());
    EXPECT_TRUE(Registry.HasAny<SPointLightComponent>(Entity));
    EXPECT_EQ(Script->GetWorld(), nullptr);

    ASSERT_TRUE(Tool.CanUndo());
    Tool.Undo();
    EXPECT_TRUE(World->GetEntityByName("Generated").IsNull());
    const ECS::FEntity Restored = World->GetEntityByName("Generator");
    EXPECT_TRUE(Registry.IsValid(Restored) && !Registry.HasAny<SPointLightComponent>(Restored));
    EXPECT_FALSE(Tool.CanUndo());
}

TEST_F(SceneOutliner, OnEditorUpdateRunsOnlyInAnEditorWorld)
{
    TStrongObjectPtr<CEditorSideTestScript> Script = NewObject<CEditorSideTestScript>();
    Registry.Emplace<SEntityScriptComponent>(Spawn("Scripted")).Scripts.Add(Script);
    EntityScripts::EditorUpdate(Registry, 0.1f);
    EXPECT_EQ(Script->Updates, 1);

    FWorldTestAccess::SetWorldType(*World, EWorldType::Game);
    EntityScripts::EditorUpdate(Registry, 0.1f);
    FWorldTestAccess::SetWorldType(*World, EWorldType::Editor);
    EXPECT_EQ(Script->Updates, 1);
}

TEST_F(SceneOutliner, FoldersMatchOnlyByWhatIsAskedFor)
{
    const ECS::FEntity Crate = Spawn("Crate");
    Spawn("Lamp");
    Tool.MoveEntitiesToFolder({ Crate }, Tool.CreateSceneFolder("Props", 0));
    Tool.CreateSceneFolder("Lights", 0);

    Tool.Search("props | lamp");
    EXPECT_EQ(Tool.Rows(), FString("Props Lamp"));
    Tool.Search("-lamp");
    EXPECT_EQ(Tool.Rows(), FString("Props >Crate")) << "a folder is not a match for lacking a word";
    Tool.Search("-crate");
    EXPECT_EQ(Tool.Rows(), FString("Lamp"));
}

TEST_F(SceneOutliner, OpenRowsAreRememberedPerEntity)
{
    const ECS::FEntity First = Spawn("Enemy");
    const ECS::FEntity Second = Spawn("Enemy");
    Spawn("Arm", First);
    Spawn("Leg", Second);
    Tool.Open(Second);
    Tool.Rebuild();
    EXPECT_EQ(Tool.Rows(), FString("Enemy Enemy >Leg"));

    Tool.RenameEntityTransacted(Second, "Boss");
    Tool.Rebuild();
    EXPECT_EQ(Tool.Rows(), FString("Boss >Leg Enemy"));
}

TEST_F(SceneOutliner, EnablingAParentLeavesItsDisabledChildOff)
{
    constexpr uint8 Enabled = 1u << FOutlinerTestSceneTool::OutlinerToggle_Enabled;
    const ECS::FEntity Parent = Spawn("Parent");
    const ECS::FEntity Off = Spawn("Off", Parent);
    const ECS::FEntity On = Spawn("On", Parent);
    EXPECT_EQ(Tool.RowChildCount(Parent), 2) << "counted before the row is ever opened";

    Tool.SetEntitiesDisabled({ Off }, true);
    Tool.SetEntitiesDisabled({ Parent }, true);
    EXPECT_EQ(Tool.RowState(On).OffToggles & Enabled, 0);
    EXPECT_EQ(Tool.RowState(On).InheritedOffToggles & Enabled, Enabled);

    Tool.SetEntitiesDisabled({ Parent }, false);
    EXPECT_EQ(Tool.RowState(Off).OffToggles & Enabled, Enabled);
    EXPECT_EQ(Tool.RowState(On).InheritedOffToggles & Enabled, 0);

    ASSERT_TRUE(Tool.Undo());
    EXPECT_TRUE(Registry.HasAny<SDisabledTag>(Parent));
}

TEST_F(SceneOutliner, HidingIsNotAnEditAndOutlastsAnUndo)
{
    constexpr uint8 Visible = 1u << FOutlinerTestSceneTool::OutlinerToggle_Visible;
    const ECS::FEntity Parent = Spawn("Parent");
    const ECS::FEntity Child = Spawn("Child", Parent);
    Tool.SetEntitiesHiddenInEditor({ Parent }, true);
    EXPECT_FALSE(Tool.CanUndo());
    EXPECT_FALSE(Registry.HasAny<SDisabledTag>(Parent));
    EXPECT_EQ(Tool.RowState(Parent).OffToggles & Visible, Visible);
    EXPECT_EQ(Tool.RowState(Child).InheritedOffToggles & Visible, Visible);

    // A full snapshot, whose undo recreates every entity.
    Tool.RunTransacted("Edit", [&] { Registry.Get<SNameComponent>(Child).Name = "Changed"; });
    ASSERT_TRUE(Tool.Undo());
    ASSERT_EQ(Registry.Get<SNameComponent>(Child).Name, FName("Child"));
    EXPECT_TRUE(Registry.HasAny<FHiddenInEditorTag>(Parent));
    EXPECT_FALSE(Registry.HasAny<FHiddenInEditorTag>(Child));
}

TEST_F(SceneOutliner, AnInspectedWorldIsNeverMistakenForTheToolsOwn)
{
    CWorld* Other = MakeWorld();
    const ECS::FEntity Mine = Spawn("Mine");
    const ECS::FEntity MineToo = Spawn("MineToo");
    ECS::FRegistry& Theirs = Other->GetEntityRegistry();
    const ECS::FEntity Their = Other->ConstructEntity("Their");
    const ECS::FEntity TheirToo = Other->ConstructEntity("TheirToo");
    ASSERT_EQ(Mine, Their) << "the handles have to clash for this to prove anything";

    Tool.Observe(Other);
    EXPECT_EQ(Tool.Rows(), FString("Their TheirToo"));
    Tool.SetEntitiesDisabled({ Their }, true);
    EXPECT_TRUE(Theirs.HasAny<SDisabledTag>(Their));
    EXPECT_FALSE(Registry.HasAny<SDisabledTag>(Mine));

    Tool.AddSelectedEntity(Their);
    Tool.RenameEntityTransacted(Their, "Renamed");
    Tool.DeleteSelection();
    EXPECT_EQ(Tool.TakeDeleteRequests(), 0);
    EXPECT_FALSE(Tool.ReparentEntityTransacted(TheirToo, Their));
    EXPECT_TRUE(Tool.DuplicateAndSelect(TSpan<const ECS::FEntity>(&Their, 1)).IsEmpty());
    EXPECT_EQ(Theirs.Get<SNameComponent>(Their).Name, FName("Their"));
    EXPECT_EQ(Registry.Get<SNameComponent>(Mine).Name, FName("Mine"));
    EXPECT_TRUE(Registry.GetHierarchy().GetParent(MineToo).IsNull());
    EXPECT_FALSE(Tool.CanUndo());

    Tool.ClearSelectedEntities();
    Tool.Observe(nullptr);
    EXPECT_EQ(Tool.Rows(), FString("Mine MineToo"));
}

TEST_F(SceneOutliner, RowActionsCoverTheSelectionOnlyFromInsideIt)
{
    const ECS::FEntity A = Spawn("A");
    const ECS::FEntity B = Spawn("B");
    const ECS::FEntity C = Spawn("C");
    Tool.AddSelectedEntity(A);
    Tool.AddSelectedEntity(B);
    EXPECT_EQ(Tool.GetComponentEditTargets(A).Num(), 2);
    EXPECT_EQ(Tool.GetComponentEditTargets(C).Num(), 1);

    Tool.DeleteSelection();
    EXPECT_EQ(Tool.TakeDeleteRequests(), 2);

    Tool.SetEntitiesDisabled(Tool.GetComponentEditTargets(A), true);
    EXPECT_TRUE(Registry.HasAny<SDisabledTag>(A));
    EXPECT_TRUE(Registry.HasAny<SDisabledTag>(B));
    ASSERT_TRUE(Tool.Undo()) << "one step for the whole selection";
    EXPECT_FALSE(Registry.HasAny<SDisabledTag>(A));
    EXPECT_FALSE(Registry.HasAny<SDisabledTag>(B));
}

TEST_F(SceneOutliner, ReorderingMovesTheSelectionInOneUndoStep)
{
    GetMutableDefault<CSceneOutlinerSettings>()->bManualOrder = true;
    const ECS::FEntity Parent = Spawn("Parent");
    const ECS::FEntity A = Spawn("A", Parent);
    const ECS::FEntity B = Spawn("B", Parent);
    const ECS::FEntity C = Spawn("C", Parent);
    const ECS::FEntity D = Spawn("D", Parent);
    const ECS::FEntity E = Spawn("E", Parent);
    ASSERT_EQ(ChildNames(Parent), FString("ABCDE"));

    ASSERT_TRUE(Tool.ReorderEntitiesTransacted({ D, B }, A, false));
    EXPECT_EQ(ChildNames(Parent), FString("BDACE"));
    ASSERT_TRUE(Tool.Undo());
    EXPECT_EQ(ChildNames(Parent), FString("ABCDE"));

    ASSERT_TRUE(Tool.ReorderEntitiesTransacted({ A, C }, D, true));
    EXPECT_EQ(ChildNames(Parent), FString("BDACE"));
    ASSERT_TRUE(Tool.Undo());

    // Beside a row that moves too, which leaves the gap where it was.
    ASSERT_TRUE(Tool.ReorderEntitiesTransacted({ E, C }, C, true));
    EXPECT_EQ(ChildNames(Parent), FString("ABCED"));

    const ECS::FEntity Loose = Spawn("Loose");
    ASSERT_TRUE(Tool.ReorderEntitiesTransacted({ Loose }, B, false));
    EXPECT_EQ(ChildNames(Parent), FString("ALooseBCED"));
    Tool.Open(Parent);
    EXPECT_EQ(Tool.Rows(), FString("Parent >A >Loose >B >C >E >D"));

    EXPECT_FALSE(Tool.ReorderEntitiesTransacted({ A }, Parent, true)) << "unparented entities have no order of their own";
}

TEST_F(SceneOutliner, MovingAParentWithItsChildKeepsThemTogether)
{
    const ECS::FEntity Target = Spawn("Target");
    const ECS::FEntity Parent = Spawn("Parent");
    const ECS::FEntity Child = Spawn("Child", Parent);
    ASSERT_TRUE(Tool.ReparentEntitiesTransacted({ Child, Parent }, Target));
    EXPECT_EQ(Registry.GetHierarchy().GetParent(Parent), Target);
    EXPECT_EQ(Registry.GetHierarchy().GetParent(Child), Parent);

    FString Refusal;
    EXPECT_FALSE(Tool.ReparentEntitiesTransacted({ Target }, Child, true, &Refusal));
    EXPECT_FALSE(Refusal.IsEmpty());
}

namespace
{
    // The real panel under a simulated mouse and keyboard.
    class SceneOutlinerPanel : public SceneOutliner
    {
    protected:

        static constexpr int32 FramesPastADoubleClick = 30;

        void Frames(int32 Count = 1)
        {
            for (int32 Index = 0; Index < Count; ++Index)
            {
                FImGuiTestHarness::BeginFrame();
                Tool.DrawOutliner(true);
                FImGuiTestHarness::EndFrame();
            }
        }

        // Down is how far into the row, from 0 at its top to 1 at its bottom.
        static ImVec2 RowPoint(int32 Row, float FromLeft, float Down = 0.5f)
        {
            for (const ImGuiWindow* Window : ImGui::GetCurrentContext()->Windows)
            {
                if (strstr(Window->Name, "TreeViewTable") != nullptr)
                {
                    return ImVec2(FromLeft >= 0.0f ? Window->InnerClipRect.Min.x + FromLeft : Window->InnerClipRect.Max.x + FromLeft,
                        Window->InnerClipRect.Min.y + (Row + Down) * RowHeight());
                }
            }
            ADD_FAILURE() << "the outliner drew no list";
            return ImVec2();
        }

        static float RowHeight()
        {
            constexpr float ExtraPadding = 5.0f;
            return ImGui::GetFontSize() + (ImGui::GetStyle().FramePadding.y + ExtraPadding) * 2.0f;
        }

        void MoveTo(ImVec2 Point)
        {
            ImGui::GetIO().AddMousePosEvent(Point.x, Point.y);
            Frames(2);
        }

        void Click(ImVec2 Point)
        {
            Frames(FramesPastADoubleClick);
            MoveTo(Point);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            Frames(2);
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            Frames(2);
        }

        void ClickRow(int32 Row) { Click(RowPoint(Row, 200.0f)); }

        // Toggles count from the right edge, so 0 is the eye.
        void ClickToggle(int32 Row, int32 Toggle) { Click(RowPoint(Row, -(Toggle + 0.5f) * RowHeight())); }

        void Press(ImGuiKey Key)
        {
            ImGui::GetIO().AddKeyEvent(Key, true);
            Frames(2);
            ImGui::GetIO().AddKeyEvent(Key, false);
            Frames(2);
        }

        void Drag(int32 FromRow, int32 ToRow, float Down)
        {
            Frames(FramesPastADoubleClick);
            MoveTo(RowPoint(FromRow, 200.0f));
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            Frames(2);
            MoveTo(RowPoint(FromRow, 240.0f));
            MoveTo(RowPoint(ToRow, 200.0f, Down));
            ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            Frames(3);
        }

        bool IsSelected(ECS::FEntity Entity) { return Tool.RowState(Entity).bSelected; }

        FImGuiTestHarness Harness;
    };
}

TEST_F(SceneOutlinerPanel, TheEyeHidesAndThePowerButtonDisablesTheWholeSelection)
{
    const ECS::FEntity A = Spawn("A");
    const ECS::FEntity B = Spawn("B");
    const ECS::FEntity C = Spawn("C");
    Frames(2);
    ClickRow(0);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
    ClickRow(1);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
    ASSERT_TRUE(IsSelected(A) && IsSelected(B) && !IsSelected(C));

    ClickToggle(0, 0);
    EXPECT_TRUE(Registry.HasAny<FHiddenInEditorTag>(A) && Registry.HasAny<FHiddenInEditorTag>(B));
    EXPECT_FALSE(Registry.HasAny<FHiddenInEditorTag>(C) || Registry.HasAny<SDisabledTag>(A));
    EXPECT_FALSE(Tool.CanUndo());

    ClickToggle(1, 1);
    EXPECT_TRUE(Registry.HasAny<SDisabledTag>(A) && Registry.HasAny<SDisabledTag>(B));
    EXPECT_FALSE(Registry.HasAny<SDisabledTag>(C));

    // From outside the selection it is that row alone, and the selection stays.
    ClickToggle(2, 0);
    EXPECT_TRUE(Registry.HasAny<FHiddenInEditorTag>(C));
    EXPECT_TRUE(IsSelected(A) && IsSelected(B) && !IsSelected(C));
}

TEST_F(SceneOutlinerPanel, F2RenamesTheSelectedRowAndNotTheHoveredOne)
{
    const ECS::FEntity A = Spawn("A");
    const ECS::FEntity C = Spawn("C");
    Frames(2);
    ClickRow(0);
    MoveTo(RowPoint(1, 200.0f));
    Press(ImGuiKey_F2);
    ImGui::GetIO().AddInputCharactersUTF8("Zed");
    Frames(2);
    Press(ImGuiKey_Enter);
    EXPECT_EQ(Registry.Get<SNameComponent>(A).Name, FName("Zed"));
    EXPECT_EQ(Registry.Get<SNameComponent>(C).Name, FName("C"));
    EXPECT_EQ(Tool.Rows(), FString("C Zed"));

    Press(ImGuiKey_F2);
    ImGui::GetIO().AddInputCharactersUTF8("Dropped");
    Frames(2);
    Press(ImGuiKey_Escape);
    EXPECT_EQ(Registry.Get<SNameComponent>(A).Name, FName("Zed"));
}

TEST_F(SceneOutlinerPanel, TypingInTheBoxSearches)
{
    const ECS::FEntity House = Spawn("House");
    Registry.Emplace<SPointLightComponent>(Spawn("Lamp", House));
    Spawn("Chair", House);
    Spawn("Tree");
    Frames(2);
    Click(ImVec2(300.0f, ImGui::GetFrameHeight() * 0.5f));
    ImGui::GetIO().AddInputCharactersUTF8("c:light | tree -house");
    Frames(FramesPastADoubleClick);
    EXPECT_EQ(Tool.Rows(), FString("House >Lamp Tree"));
}

TEST_F(SceneOutlinerPanel, ArrowKeysWalkOpenAndCloseTheTree)
{
    const ECS::FEntity Parent = Spawn("Parent");
    const ECS::FEntity Child = Spawn("Child", Parent);
    const ECS::FEntity Other = Spawn("Zoo");
    Frames(2);
    ClickRow(0);
    Press(ImGuiKey_RightArrow);
    EXPECT_EQ(Tool.Rows(), FString("Parent >Child Zoo"));
    Press(ImGuiKey_DownArrow);
    EXPECT_TRUE(IsSelected(Child) && !IsSelected(Parent));
    Press(ImGuiKey_DownArrow);
    EXPECT_TRUE(IsSelected(Other) && !IsSelected(Child));
    Press(ImGuiKey_UpArrow);
    Press(ImGuiKey_LeftArrow);
    EXPECT_TRUE(IsSelected(Parent));
    Press(ImGuiKey_LeftArrow);
    EXPECT_EQ(Tool.Rows(), FString("Parent Zoo"));
}

TEST_F(SceneOutlinerPanel, DraggingToARowEdgeReordersAndOntoItReparents)
{
    GetMutableDefault<CSceneOutlinerSettings>()->bManualOrder = true;
    const ECS::FEntity Parent = Spawn("Parent");
    const ECS::FEntity A = Spawn("A", Parent);
    Spawn("B", Parent);
    const ECS::FEntity C = Spawn("C", Parent);
    Tool.Open(Parent);
    Frames(2);

    Drag(3, 1, 0.1f);
    EXPECT_EQ(ChildNames(Parent), FString("CAB"));
    EXPECT_EQ(Tool.Rows(), FString("Parent >C >A >B"));
    ASSERT_TRUE(Tool.Undo());
    EXPECT_EQ(ChildNames(Parent), FString("ABC"));

    // Sorted by name there is no order to change, so the same edge means onto the row.
    GetMutableDefault<CSceneOutlinerSettings>()->bManualOrder = false;
    Tool.Rebuild();
    Drag(3, 1, 0.1f);
    EXPECT_EQ(Registry.GetHierarchy().GetParent(C), A);
}

TEST_F(SceneOutlinerPanel, NothingInAnInspectedWorldCanBeDragged)
{
    CWorld* Other = MakeWorld();
    const ECS::FEntity Mine = Spawn("Mine");
    const ECS::FEntity MineToo = Spawn("MineToo");
    const ECS::FEntity Their = Other->ConstructEntity("Their");
    const ECS::FEntity TheirToo = Other->ConstructEntity("TheirToo");
    Tool.Observe(Other);
    Frames(2);

    Drag(1, 0, 0.5f);
    EXPECT_TRUE(Registry.GetHierarchy().GetParent(MineToo).IsNull());
    EXPECT_TRUE(Other->GetEntityRegistry().GetHierarchy().GetParent(TheirToo).IsNull());

    ClickToggle(0, 0);
    EXPECT_TRUE(Other->GetEntityRegistry().HasAny<FHiddenInEditorTag>(Their));
    EXPECT_FALSE(Registry.HasAny<FHiddenInEditorTag>(Mine));
    Tool.Observe(nullptr);
}

TEST(OutlinerState, EachSceneKeepsItsOwnOpenRows)
{
    const std::filesystem::path Directory = std::filesystem::temp_directory_path() / *FGuid::New().ToString();
    const FString File((Directory / "SceneGraph.json").generic_string().c_str());

    FOutlinerOpenRows Rows;
    Rows.Entities = { FString("a-guid"), FString("b-guid") };
    Rows.Folders = { 7u };
    OutlinerState::Save(File, "/Game/One", Rows);
    OutlinerState::Save(File, "/Game/Two", FOutlinerOpenRows{ { FString("c-guid") }, {} });

    const FOutlinerOpenRows One = OutlinerState::Load(File, "/Game/One");
    ASSERT_EQ(One.Entities.Num(), 2);
    EXPECT_EQ(One.Entities[1], FString("b-guid"));
    ASSERT_EQ(One.Folders.Num(), 1);
    EXPECT_EQ(One.Folders[0], 7u);

    OutlinerState::Save(File, "/Game/One", FOutlinerOpenRows{});
    EXPECT_TRUE(OutlinerState::Load(File, "/Game/One").IsEmpty());
    EXPECT_EQ(OutlinerState::Load(File, "/Game/Two").Entities.Num(), 1);
    EXPECT_TRUE(OutlinerState::Load(File, "/Game/Missing").IsEmpty());

    std::filesystem::remove_all(Directory);
}

TEST_F(SceneOutliner, DISABLED_LargeSceneTimings)
{
    constexpr int32 NumRoots = 50000;
    ECS::FEntity Middle;
    for (int32 Index = 0; Index < NumRoots; ++Index)
    {
        const ECS::FEntity Root = World->ConstructEntity(FName(*Format("Prop_{}", (Index * 7919) % NumRoots)));
        Registry.AttachChild(World->ConstructEntity(FName(*Format("Part_{}", Index))), Root);
        Middle = Index == NumRoots / 2 ? Root : Middle;
    }

    // Every run has to do the work it names, since one that is refused would pass for a fast one.
    const auto Time = [this](const char* Label, const auto& Work)
    {
        double Best = 1.0e9;
        double Worst = 0.0;
        for (int32 Run = 0; Run < 8; ++Run)
        {
            const double Start = PlatformTime::Seconds();
            Work(Run);
            Tool.LayOutRows();
            const double Taken = PlatformTime::Seconds() - Start;
            Best = Math::Min(Best, Taken);
            Worst = Math::Max(Worst, Taken);
        }
        printf("%-44s %8.3f to %8.3f ms\n", Label, Best * 1000.0, Worst * 1000.0);
    };

    const ECS::FEntity Other = World->ConstructEntity("Other");
    Tool.LayOutRows();
    Time("nothing changed", [&](int32) {});
    Time("rebuild", [&](int32) { Tool.Rebuild(); });
    Time("one new root", [&](int32) { Spawn("Prop_25000"); });
    Time("rename one root", [&](int32 Run) { Tool.RenameEntityTransacted(Middle, *Format("Prop_{}", Run)); });
    Time("reparent one root", [&](int32 Run) { EXPECT_TRUE(Tool.ReparentEntityTransacted(Middle, Run % 2 == 0 ? Other : ECS::NullEntity)); });
    Time("search, 11 matches", [&](int32 Run) { Tool.Search(*Format("part_1234{}", Run)); });

    Tool.Search("");
    double Longest = 0.0;
    int32 Frames = 0;
    const double Start = PlatformTime::Seconds();
    for (Tool.Search("part"); Frames == 0 || !Tool.HasAllMatchRows(); ++Frames)
    {
        const double FrameStart = PlatformTime::Seconds();
        Tool.LayOutRows();
        Longest = Math::Max(Longest, PlatformTime::Seconds() - FrameStart);
    }
    printf("search, 50k matches below closed rows: %d frames, %.3f ms in all, longest %.3f ms\n", Frames, (PlatformTime::Seconds() - Start) * 1000.0, Longest * 1000.0);
}

TEST_F(SceneOutliner, ALockedPanelStaysOnItsEntityAndEditsNothingElse)
{
    const ECS::FEntity First = Spawn("First");
    const ECS::FEntity Second = Spawn("Second");
    Registry.Emplace<SPointLightComponent>(First).Intensity = 1.0f;
    Registry.Emplace<SPointLightComponent>(Second).Intensity = 2.0f;
    Tool.AddSelectedEntity(First);
    Tool.AddSelectedEntity(Second);

    auto& Panel = Tool.Details;
    Tool.RebuildPropertyTables(Panel, Tool.GetDetailsEntity(Panel));
    EXPECT_EQ(Panel.Entity, Second);
    EXPECT_EQ(Tool.GetDetailsTargets(Panel).Num(), 2);

    CStruct* Type = SPointLightComponent::StaticStruct();
    FProperty* Property = Type->GetProperty(FName("Intensity"));
    const auto Edit = [&](float NewValue)
    {
        SPointLightComponent& Light = Registry.Get<SPointLightComponent>(Panel.Entity);
        Light.Intensity = NewValue;
        Tool.OnPostPropertyChangeEvent(Panel, FPropertyChangedEvent{ Type, Property, Property->Name, true, Type->OffsetWithin(&Light, &Light.Intensity) });
    };
    Edit(5.0f);
    EXPECT_EQ(Registry.Get<SPointLightComponent>(First).Intensity, 5.0f) << "an unlocked panel edits the whole selection";

    Panel.bLocked = true;
    Tool.RebuildPropertyTables(Panel, Tool.GetDetailsEntity(Panel));
    EXPECT_EQ(Tool.GetDetailsTargets(Panel).Num(), 1);
    Edit(9.0f);
    EXPECT_EQ(Registry.Get<SPointLightComponent>(Second).Intensity, 9.0f);
    EXPECT_EQ(Registry.Get<SPointLightComponent>(First).Intensity, 5.0f);

    Tool.ClearSelectedEntities();
    Tool.AddSelectedEntity(First);
    EXPECT_EQ(Tool.GetDetailsEntity(Panel), Second);
    Panel.bLocked = false;
    EXPECT_EQ(Tool.GetDetailsEntity(Panel), First);
}

TEST_F(SceneOutliner, AnEntitysOwnPanelClosesWithItOrWithTheWorld)
{
    const ECS::FEntity Crate = Spawn("Crate");
    const ECS::FEntity Lamp = Spawn("Lamp");
    Tool.RequestDetailsWindow({ Crate });
    Tool.ProcessDetailsWindows();
    Tool.RequestDetailsWindow({ Lamp });
    Tool.ProcessDetailsWindows();
    ASSERT_EQ(Tool.DetailsWindows.Num(), 2);
    EXPECT_EQ(Tool.DetailsWindows[1]->Window->Name, FName("Lamp###Details3"));

    Registry.Get<SNameComponent>(Lamp).Name = FName("Lantern");
    World->DestroyEntity(Crate);
    Tool.ProcessDetailsWindows();
    ASSERT_EQ(Tool.DetailsWindows.Num(), 1);
    EXPECT_EQ(Tool.DetailsWindows[0]->Window->Name, FName("Lantern###Details3"));

    Tool.RequestDetailsWindow({ Lamp });
    Tool.ProcessDetailsWindows();
    ASSERT_EQ(Tool.DetailsWindows.Num(), 2);
    EXPECT_EQ(Tool.DetailsWindows[1]->WindowNumber, 2) << "the lowest number free is used again, for the place saved with it";

    Tool.DetailsWindows[1]->Window->bOpen = false;
    Tool.ProcessDetailsWindows();
    EXPECT_EQ(Tool.DetailsWindows.Num(), 1);
    Tool.DropDetails();
    Tool.ProcessDetailsWindows();
    EXPECT_TRUE(Tool.DetailsWindows.IsEmpty());
}

TEST_F(SceneOutliner, PastingAComponentAddsItWhereItIsMissingAsOneUndoStep)
{
    const ECS::FEntity Lit = Spawn("Lit");
    const ECS::FEntity Dark = Spawn("Dark");
    Registry.Emplace<SPointLightComponent>(Lit).Intensity = 1.0f;

    const auto Copy = [](CStruct* Type, void* Component)
    {
        FComponentClipboard Clipboard;
        Clipboard.Type = Type;
        FMemoryWriter Writer(Clipboard.Bytes);
        FObjectProxyArchiver Ar(Writer, false);
        Type->SerializeProperties(Ar, Component);
        return Clipboard;
    };
    SPointLightComponent Bright;
    Bright.Intensity = 7.0f;
    Tool.PasteComponent(Copy(SPointLightComponent::StaticStruct(), &Bright), { Lit, Dark });
    EXPECT_EQ(Registry.Get<SPointLightComponent>(Lit).Intensity, 7.0f);
    ASSERT_TRUE(Registry.HasAny<SPointLightComponent>(Dark));
    EXPECT_EQ(Registry.Get<SPointLightComponent>(Dark).Intensity, 7.0f);

    Tool.Undo();
    EXPECT_FALSE(Tool.CanUndo());
    EXPECT_FALSE(Registry.HasAny<SPointLightComponent>(Dark));
    EXPECT_EQ(Registry.Get<SPointLightComponent>(Lit).Intensity, 1.0f);

    TStrongObjectPtr<CEditorSideTestScript> Script = NewObject<CEditorSideTestScript>();
    SEntityScriptComponent& Scripted = Registry.Emplace<SEntityScriptComponent>(Lit);
    Scripted.Scripts.Add(Script);
    Script->Goal = Script.Get();
    Tool.PasteComponent(Copy(SEntityScriptComponent::StaticStruct(), &Scripted), { Dark });
    ASSERT_TRUE(Registry.HasAny<SEntityScriptComponent>(Dark));
    const auto& Pasted = Registry.Get<SEntityScriptComponent>(Dark).Scripts;
    ASSERT_EQ(Pasted.Num(), 1);
    EXPECT_EQ(Pasted[0]->GetClass(), CEditorSideTestScript::StaticClass());
    EXPECT_NE(Pasted[0].Get(), Script.Get()) << "each entity owns its script";
    EXPECT_EQ(static_cast<CEditorSideTestScript*>(Pasted[0].Get())->Goal.Get(), Script.Get());
}
