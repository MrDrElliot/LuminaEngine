#include <gtest/gtest.h>

#include "Core/Object/InstancedStruct.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Scripting/ScriptableObject.h"
#include "ScriptTestUtil.h"
#include "UI/UIPreview.h"
#include "UI/UIStructModel.h"
#include "UIPageTestUtil.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/UIPageComponent.h"
#include "World/Entity/Components/WidgetComponent.h"
#include "World/Entity/Systems/EntitySystem.h"

using namespace Lumina;

namespace
{
    constexpr const char* kHud = "ProbeHud";
    constexpr const char* kPagePath = "/ModelTests/Hud.rml";

    constexpr const char* kPage = R"rml(<rml><body data-model="ProbeHud"><p id="health">{{Health}}</p><p id="note">{{Note}}</p><p id="shout">{{Shout}}</p>
        <button id="heal" data-event-click="Heal(8)"/><input id="field" type="text" data-value="Note"/></body></rml>)rml";

    constexpr const char* kFields = "[Property(Bind)] public int Health = 42; [Property(Bind)] public string Note = \"fine\";";
    constexpr const char* kShout = "[Property(Bind)] public string Shout => Note + \"!\";";
    constexpr const char* kHeal = "[Function(Bind)] public void Heal(int Amount) { Health += Amount; }";

    // Pages that show C# components, through the real compiler and the same steps a reload in the editor takes.
    class UIStructModels : public UITest::TPageTest<ScriptTest::FScriptSourceTest>
    {
    protected:

        void SetUp() override
        {
            TPageTest::SetUp();
            if (IsSkipped())
            {
                return;
            }
            FWorldTestAccess::SetWorldType(*World, EWorldType::Game);
            VFS::Mount<VFS::FMemoryFileSystem>("/ModelTests");
            VFS::Mount<VFS::FNativeFileSystem>("/Engine", FStringView(Paths::GetEngineDirectory()));
            VFS::WriteFile(kPagePath, FStringView(kPage));
        }

        void TearDown() override
        {
            if (World)
            {
                VFS::Unmount("/ModelTests");
                VFS::Unmount("/Engine");
            }
            TPageTest::TearDown();
        }

        static FString Component(FStringView Members, FStringView Name = kHud, FStringView Specifiers = {})
        {
            return Format("[Reflect{}]\npublic partial struct {} : IComponent<{}>\n{{\n{}\npublic {}() {{ }}\n}}\n", Specifiers, Name, Name, Members, Name);
        }

        static bool Load(const FString& Types) { return LoadScripts("using Lumina;\nusing LuminaSharp;\n" + Types); }

        void Add(ECS::FEntity Entity, const char* Type)
        {
            const FComponentOps* Ops = FindComponentOps(Type);
            ASSERT_NE(Ops, nullptr) << Type;
            Ops->Emplace(World->GetEntityRegistry(), Entity);
        }

        ECS::FEntity ShowPage(const char* Type = kHud, FStringView Path = kPagePath)
        {
            const ECS::FEntity Entity = World->ConstructEntity("Page");
            Add(Entity, Type);
            World->EmplaceComponent<SUIPageComponent>(Entity).Document.Path = FString(Path);
            Tick();
            return Entity;
        }

        FString TextOf(ECS::FEntity Entity, const char* Id) const
        {
            return UI::GetInnerRml(UI::GetElementById(Subsystem->GetPageDocument(Entity), Id));
        }

        bool IsShown(ECS::FEntity Entity) const
        {
            const FUIPageLock Pages;
            const FUIDocument* Page = Pages.FindScreen(World.Get())->Context.ResolveDocument(Subsystem->GetPageDocument(Entity).Handle);
            return Page && Page->bVisible;
        }

        void ClickOn(ECS::FEntity Entity, const char* Id)
        {
            UI::ClickElement(UI::GetElementById(Subsystem->GetPageDocument(Entity), Id));
            Tick();
        }

        template<typename T>
        T& Field(ECS::FEntity Entity, const char* Name, const char* Type = kHud)
        {
            const FComponentOps* Ops = FindComponentOps(Type);
            FProperty* Property = Ops->StaticStruct()->GetProperty(FName(Name));
            EXPECT_NE(Property, nullptr) << Name;
            return *Property->GetValuePtr<T>(Ops->Get(World->GetEntityRegistry(), Entity));
        }
    };
}

TEST_F(UIStructModels, AComponentIsTheModelOfItsPage)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    const ECS::FEntity Entity = ShowPage();
    ASSERT_NE(Subsystem->GetPageDocument(Entity).Handle, 0u);
    EXPECT_EQ(TextOf(Entity, "health"), FString("42"));
    EXPECT_EQ(TextOf(Entity, "note"), FString("fine"));
    EXPECT_EQ(TextOf(Entity, "shout"), FString("fine!"));

    Field<int32>(Entity, "Health") = 30;
    Field<FString>(Entity, "Note") = "hurt";
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("30"));
    EXPECT_EQ(TextOf(Entity, "shout"), FString("hurt!")) << "a worked out value follows what it is made of";

    ClickOn(Entity, "heal");
    EXPECT_EQ(Field<int32>(Entity, "Health"), 38) << "a command runs on the component itself";
    EXPECT_EQ(TextOf(Entity, "health"), FString("38"));

    UI::FocusElement(UI::GetElementById(Subsystem->GetPageDocument(Entity), "field"));
    Press(EKey::A, true);
    Type("typed");
    EXPECT_EQ(Field<FString>(Entity, "Note"), FString("typed"));
    EXPECT_EQ(TextOf(Entity, "shout"), FString("typed!"));
}

TEST_F(UIStructModels, AWriteFromThePageIsAChangeEverybodySees)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kHeal)));
    const ECS::FEntity Entity = ShowPage();
    ECS::FRegistry& Registry = World->GetEntityRegistry();
    ECS::FSparseSet* Pool = Registry.FindStorage(FindComponentOps(kHud)->GetTypeID());
    ECS::FChangeCursor Cursor;
    std::ignore = Cursor.Advance();
    Tick();
    EXPECT_FALSE(Pool->HasChangedSince(Entity, Cursor.Advance())) << "a page that only reads must not count as a writer";
    ClickOn(Entity, "heal");
    EXPECT_TRUE(Pool->HasChangedSince(Entity, Cursor.Advance()));
}

TEST_F(UIStructModels, TwoPagesOfOneTypeKeepTheirOwnValues)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    const ECS::FEntity First = ShowPage();
    const ECS::FEntity Second = ShowPage();
    ClickOn(First, "heal");
    EXPECT_EQ(TextOf(First, "health"), FString("50"));
    EXPECT_EQ(TextOf(Second, "health"), FString("42"));
    World->DestroyEntity(First);
    Tick();
    EXPECT_EQ(Subsystem->GetPageDocument(First).Handle, 0u);
    ClickOn(Second, "heal");
    EXPECT_EQ(TextOf(Second, "health"), FString("50"));
}

TEST_F(UIStructModels, AModelMayComeLaterAndGoFirst)
{
    ASSERT_TRUE(Load(Component(kFields)));
    const ECS::FEntity Entity = World->ConstructEntity("Page");
    World->EmplaceComponent<SUIPageComponent>(Entity).Document.Path = kPagePath;
    Tick();
    EXPECT_NE(Subsystem->GetPageDocument(Entity).Handle, 0u);
    Add(Entity, kHud);
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("42"));
    FindComponentOps(kHud)->Remove(World->GetEntityRegistry(), Entity);
    Tick();
    Tick();
    EXPECT_NE(TextOf(Entity, "health"), FString("42"));
    World->RemoveComponent<SUIPageComponent>(Entity);
    Tick();
    EXPECT_EQ(Subsystem->GetPageDocument(Entity).Handle, 0u);
}

TEST_F(UIStructModels, AModelNamesItsPageAndFindsElementsOfIt)
{
    ASSERT_TRUE(Load(Component("[Property(Bind)] public int Health = 3; [Property(Element = \"note\")] public SUIElement Line;", kHud,
        "(UIDocument = \"/ModelTests/Hud.rml\")")));
    const ECS::FEntity Entity = ShowPage(kHud, "");
    EXPECT_EQ(TextOf(Entity, "health"), FString("3"));
    EXPECT_NE(Field<SUIElement>(Entity, "Line").Handle, 0u);
    EXPECT_EQ(Field<SUIElement>(Entity, "Line").Handle, UI::GetElementById(Subsystem->GetPageDocument(Entity), "note").Handle);

    const SUIElement Before = Field<SUIElement>(Entity, "Line");
    World->GetUIState()->Pages.FilesChanged({ kPagePath });
    Tick();
    EXPECT_NE(Field<SUIElement>(Entity, "Line").Handle, Before.Handle) << "a page that was loaded again has other elements";
    EXPECT_EQ(Field<SUIElement>(Entity, "Line").Handle, UI::GetElementById(Subsystem->GetPageDocument(Entity), "note").Handle);
}

TEST_F(UIStructModels, AWidgetShowsTheModelsBesideIt)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout)));
    const ECS::FEntity Entity = World->ConstructEntity("Sign");
    Add(Entity, kHud);
    SWidgetComponent& Widget = World->EmplaceComponent<SWidgetComponent>(Entity);
    Widget.DocumentPath.Path = kPagePath;
    std::ignore = Engine.GetUserInterface()->OpenWidgetPage(*World, Entity, Widget);
    const SUIDocument Document = Subsystem->GetWidgetDocument(Entity);
    ASSERT_NE(Document.Handle, 0u);
    EXPECT_EQ(UI::GetInnerRml(UI::GetElementById(Document, "shout")), FString("fine!"));
}

TEST_F(UIStructModels, HidingKeepsThePageAndAMenuFreesTheCursor)
{
    ASSERT_TRUE(Load(Component(kFields)));
    const ECS::FEntity Entity = ShowPage();
    const uint64 Document = Subsystem->GetPageDocument(Entity).Handle;
    World->GetComponent<SUIPageComponent>(Entity).bShown = false;
    Tick();
    EXPECT_EQ(Subsystem->GetPageDocument(Entity).Handle, Document);
    EXPECT_FALSE(IsShown(Entity));
    World->GetComponent<SUIPageComponent>(Entity) = { .Document = World->GetComponent<SUIPageComponent>(Entity).Document, .bShown = true, .bInteractive = true };
    Tick();
    EXPECT_TRUE(IsShown(Entity));
}

// A native name comes back spelled the way it was first seen anywhere, which need not be how the script spells it.
TEST_F(UIStructModels, CommandsRunWhateverCapitalsTheirNameWasFirstSeenIn)
{
    const FName Seen("mendIT");
    VFS::WriteFile("/ModelTests/Mend.rml", FStringView(R"rml(<rml><body data-model="ProbeHud"><p id="health">{{ Health }}</p><button id="mend" data-event-click="MendIt()"/></body></rml>)rml"));
    ASSERT_TRUE(Load(Component(FString(kFields) + "[Function(Bind)] public void MendIt() { Health = 7; }")));
    const ECS::FEntity Entity = ShowPage(kHud, "/ModelTests/Mend.rml");
    ClickOn(Entity, "mend");
    EXPECT_EQ(TextOf(Entity, "health"), FString("7")) << *Seen;
}

// A reload that only changed what a function does keeps the page, its focus and what was typed.
TEST_F(UIStructModels, NewCodeLeavesThePageOpen)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    const ECS::FEntity Entity = ShowPage();
    ClickOn(Entity, "heal");
    const uint64 Document = Subsystem->GetPageDocument(Entity).Handle;

    ASSERT_TRUE(Load(Component(FString(kFields) + "[Property(Bind)] public string Shout => Note + \"?\";"
        + "[Function(Bind)] public void Heal(int Amount) { Health += Amount * 10; }")));
    Tick();
    EXPECT_EQ(Subsystem->GetPageDocument(Entity).Handle, Document);
    EXPECT_EQ(TextOf(Entity, "health"), FString("50"));
    EXPECT_EQ(TextOf(Entity, "shout"), FString("fine?")) << "shown although no data changed";
    ClickOn(Entity, "heal");
    EXPECT_EQ(TextOf(Entity, "health"), FString("130")) << "the new code ran";
}

TEST_F(UIStructModels, AFieldMayMoveComeAndGoWhileThePageIsOpen)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    const ECS::FEntity Entity = ShowPage();
    ClickOn(Entity, "heal");
    Field<FString>(Entity, "Note") = "kept through all of it, and too long to sit inside of the string";
    Tick();

    // In front of everything, so that every field behind it moves.
    ASSERT_TRUE(Load(Component(FString("[Property] public double First = 7; [Property(Bind)] public int Armor = 5;") + kFields + kShout + kHeal)));
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("50"));
    EXPECT_EQ(TextOf(Entity, "note"), FString("kept through all of it, and too long to sit inside of the string"));
    ClickOn(Entity, "heal");
    EXPECT_EQ(Field<int32>(Entity, "Health"), 58);
    EXPECT_EQ(TextOf(Entity, "health"), FString("58"));

    // The other way around and without one of them.
    ASSERT_TRUE(Load(Component(FString("[Property(Bind)] public int Health = 42;") + kHeal)));
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("58"));
    ClickOn(Entity, "heal");
    EXPECT_EQ(TextOf(Entity, "health"), FString("66"));
    EXPECT_TRUE(TextOf(Entity, "note").IsEmpty() || TextOf(Entity, "note").Contains("Note")) << "a value that is gone shows nothing";

    // Back with another type.
    ASSERT_TRUE(Load(Component(FString("[Property(Bind)] public float Health = 42; [Property(Bind)] public string Note = \"new\";") + kShout)));
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("66"));
    EXPECT_EQ(TextOf(Entity, "shout"), TextOf(Entity, "note") + "!");
    ClickOn(Entity, "heal");
    EXPECT_EQ(TextOf(Entity, "health"), FString("66")) << "a command that is gone does nothing";
}

TEST_F(UIStructModels, AFieldMayStartAndStopBeingBound)
{
    ASSERT_TRUE(Load(Component("[Property] public int Health = 42;")));
    const ECS::FEntity Entity = ShowPage();
    EXPECT_NE(TextOf(Entity, "health"), FString("42"));
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("42"));
    ClickOn(Entity, "heal");
    EXPECT_EQ(TextOf(Entity, "health"), FString("50"));
    ASSERT_TRUE(Load(Component("[Property] public int Health = 42;")));
    Tick();
    EXPECT_NE(TextOf(Entity, "health"), FString("50"));
}

TEST_F(UIStructModels, AStructInsideOfAModelMayChangeToo)
{
    const FString Holder = "[Property(Bind)] public ProbeStats Stats; [Property(Bind)] public TVector<ProbeStats> Rows;";
    VFS::WriteFile("/ModelTests/Stats.rml", FStringView(R"(<rml><body data-model="ProbeHud"><p id="armor">{{Stats.Armor}}</p><p id="speed">{{Stats.Speed}}</p>
        <div id="rows"><p data-for="Row : Rows">{{Row.Armor}}</p></div></body></rml>)"));
    const auto Stats = [](FStringView Members) { return Format("[Reflect]\npublic partial struct ProbeStats\n{{\n{}\npublic ProbeStats() {{ }}\n}}\n", Members); };
    ASSERT_TRUE(Load(Stats("[Property] public int Armor = 4;") + Component(Holder)));
    const ECS::FEntity Entity = ShowPage(kHud, "/ModelTests/Stats.rml");
    EXPECT_EQ(TextOf(Entity, "armor"), FString("4"));
    ASSERT_TRUE(Load(Stats("[Property] public string Speed = \"fast\"; [Property] public double Pad; [Property] public int Armor = 4;") + Component(Holder)));
    Tick();
    EXPECT_EQ(TextOf(Entity, "armor"), FString("4"));
}

TEST_F(UIStructModels, ATypeMayGoAwayAndComeBackWhileItsPageIsOpen)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    const ECS::FEntity Entity = ShowPage();
    EXPECT_EQ(TextOf(Entity, "health"), FString("42"));
    ASSERT_TRUE(Load(Component("[Property] public int Other;", "ProbeOther")));
    Tick();
    ClickOn(Entity, "heal");
    EXPECT_NE(TextOf(Entity, "health"), FString("50"));

    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    if (!FindComponentOps(kHud)->Has(World->GetEntityRegistry(), Entity))
    {
        Add(Entity, kHud);
    }
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("42"));
    ClickOn(Entity, "heal");
    EXPECT_EQ(TextOf(Entity, "health"), FString("50"));
}

TEST_F(UIStructModels, ATypeMayBeRenamedWhileItsPageIsOpen)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal, kHud, "(DataModel = \"ProbeHud\")")));
    const ECS::FEntity Entity = ShowPage();
    ClickOn(Entity, "heal");
    ASSERT_TRUE(Load("[Alias(\"ProbeHud\")]\n" + Component(FString(kFields) + kShout + kHeal, "ProbeStatus", "(DataModel = \"ProbeHud\")")));
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("50"));
    ClickOn(Entity, "heal");
    EXPECT_EQ(TextOf(Entity, "health"), FString("58"));
}

TEST_F(UIStructModels, AFunctionNobodyOutsideCanCallDoesNotCompile)
{
    EXPECT_FALSE(Load(Component("[Function(Bind)] public void Take(System.Action Callback) { }")));
    EXPECT_FALSE(Load(Component("[Function(Bind)] public void Twice(int A) { } [Function(Bind)] public void Twice(string A) { }")));
    EXPECT_TRUE(Load(Component("[Function(Bind)] public void Take(string Name, float Share, bool bAll, SUIElement Where) { } public void Take(System.Action Callback) { }")));
}

// Something of the last reload that does not compile keeps running as it was.
TEST_F(UIStructModels, AReloadThatFailsLeavesThePageAsItWas)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    const ECS::FEntity Entity = ShowPage();
    EXPECT_FALSE(Load(Component(FString(kFields) + "this does not compile")));
    Tick();
    EXPECT_EQ(TextOf(Entity, "health"), FString("42"));
    ClickOn(Entity, "heal");
    EXPECT_EQ(TextOf(Entity, "health"), FString("50"));
}

TEST_F(UIStructModels, APreviewShowsAStructAndOnlyRecordsItsCommands)
{
    ASSERT_TRUE(Load(Component(FString(kFields) + kShout + kHeal)));
    CStruct* Type = UIBinding::FindModelType(kHud);
    ASSERT_NE(Type, nullptr);
    FInstancedStruct Data(Type);
    FUIDesignModel Design;
    UIBinding::Describe(*Type, Data.GetMemory(), Design);
    EXPECT_EQ(Design.Scalars.Num(), 3);
    ASSERT_EQ(Design.Commands.Num(), 1);
    EXPECT_EQ(Design.Commands[0].Params.Num(), 1);

    FUIStructModel Model(kHud, *Type, Data.GetMutableMemory());
    EXPECT_EQ(Model.GetText("Health"), FString("42"));
    EXPECT_TRUE(Model.SetText("Health", "9"));
    EXPECT_EQ(Model.GetText("Health"), FString("9"));
    const FUIData Amount(8);
    Model.Run(0, { &Amount, 1 });
    ASSERT_EQ(Model.Fired.Num(), 1);
    EXPECT_EQ(Model.Fired[0], FString("Heal(8)"));
    EXPECT_EQ(Model.GetText("Health"), FString("9")) << "no code of the project runs in the editor";
}

// The scripts the engine ships, over the pages they were written for.
TEST_F(UIStructModels, TheExamplesShowTheirPagesWithoutProblems)
{
    struct FExample { const char* File; const char* Type; const char* Shows; };
    constexpr FExample kExamples[] = {
        { "HudExample", "HudExample", "Reach the relay tower" }, { "MenuExample", "MenuExample", "Light theme" },
        { "MenuExample", "SettingsExample", "Master volume" }, { "UIShowcaseExample", "UIShowcaseExample", "Commander" } };
    for (const FExample& Example : kExamples)
    {
        SCOPED_TRACE(Example.Type);
        FString Source;
        ASSERT_TRUE(FileHelper::LoadFileIntoString(Source, Format("{}/Scripts/{}.cs", Paths::GetEngineResourceDirectory(), Example.File)));
        ASSERT_TRUE(LoadScripts(Source));
        Engine.GetUserInterface()->ForgetProblems();
        const ECS::FEntity Entity = ShowPage(Example.Type, "");
        const SUIDocument Document = Subsystem->GetPageDocument(Entity);
        ASSERT_NE(Document.Handle, 0u);
        const FUIPageLock Pages;
        EXPECT_TRUE(UI::GetInnerRml({ Document.Handle }).Contains(Example.Shows));
        for (const FUIKnownProblem& Problem : Engine.GetUserInterface()->GetProblems())
        {
            ADD_FAILURE() << *Problem.Message;
        }
        CClass* SystemClass = FScriptableRegistry::FindClass(FName(Format("Lumina.Examples.{}System", Example.File)));
        ASSERT_NE(SystemClass, nullptr);
        const TStrongObjectPtr<CEntitySystem> System = NewObject<CEntitySystem>(SystemClass);
        System->SetOwningWorld(World.Get());
        System->ConfigureSystem();
        EXPECT_TRUE(System->RunsInStage(EUpdateStage::PrePhysics)) << "nothing would ever move";
    }
}
