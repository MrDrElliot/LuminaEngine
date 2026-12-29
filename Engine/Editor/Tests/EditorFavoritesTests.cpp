#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "ScopedTempMountTestUtil.h"
#include "ScriptableEditorTestTypes.h"
#include "Asset/AssetOps.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Settings/EditorFavorites.h"
#include "Settings/EditorSettings.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "UI/CodeEditor/CodeDrop.h"
#include "UI/CodeEditor/CodeEditor.h"
#include "UI/Properties/PropertyTable.h"
#include "World/World.h"

using namespace Lumina;

namespace
{
    // Puts back what was starred before, since the settings outlive a test.
    class EditorFavoritesTest : public ::testing::Test
    {
    protected:

        void SetUp() override
        {
            Paths = GetDefault<CEditorSessionSettings>()->FavoritePaths;
            Properties = GetDefault<CDetailsPanelSettings>()->FavoriteProperties;
            GetMutableDefault<CEditorSessionSettings>()->FavoritePaths.Reset();
            GetMutableDefault<CDetailsPanelSettings>()->FavoriteProperties.Reset();
        }

        void TearDown() override
        {
            GetMutableDefault<CEditorSessionSettings>()->FavoritePaths = Paths;
            GetMutableDefault<CDetailsPanelSettings>()->FavoriteProperties = Properties;
        }

    private:

        TVector<FString> Paths;
        TVector<FString> Properties;
    };

    FString DropText(FStringView FileName, const DragDrop::FPayload& Payload, bool bDeclare = false)
    {
        return CodeDrop::MakeText(FileName, Payload, bDeclare);
    }
}

TEST_F(EditorFavoritesTest, AStarIsGivenAndTakenBack)
{
    EditorFavorites::TogglePath("/Game/Content/Rock.lasset");
    EditorFavorites::TogglePath("/Game/Content/Props");
    EXPECT_TRUE(EditorFavorites::HasPath("/Game/Content/Rock.lasset"));
    EXPECT_FALSE(EditorFavorites::HasPath("/Game/Content"));

    EditorFavorites::TogglePath("/Game/Content/Rock.lasset");
    ASSERT_EQ(EditorFavorites::GetPaths().Num(), 1);
    EXPECT_EQ(EditorFavorites::GetPaths()[0], "/Game/Content/Props");
}

TEST_F(EditorFavoritesTest, MovingAFolderWithADotInItsNameTakesItsStarsAlong)
{
    TestUtil::FScopedTempMount Mount("/FavoriteMove", "LuminaFavoriteTests");
    VFS::CreateDir("/FavoriteMove/Props.v2");
    VFS::WriteFile("/FavoriteMove/Props.v2/Notes.txt", FString("note"));
    VFS::WriteFile("/FavoriteMove/Props.v2x.txt", FString("other"));
    EditorFavorites::TogglePath("/FavoriteMove/Props.v2");
    EditorFavorites::TogglePath("/FavoriteMove/Props.v2/Notes.txt");
    EditorFavorites::TogglePath("/FavoriteMove/Props.v2x.txt");

    const AssetOps::FPathOpResult Moved = AssetOps::MovePath("/FavoriteMove/Props.v2", "/FavoriteMove/Stones");
    ASSERT_TRUE(Moved.bSucceeded) << *Moved.Error;
    EXPECT_TRUE(EditorFavorites::HasPath("/FavoriteMove/Stones"));
    EXPECT_TRUE(EditorFavorites::HasPath("/FavoriteMove/Stones/Notes.txt"));
    EXPECT_TRUE(EditorFavorites::HasPath("/FavoriteMove/Props.v2x.txt"));

    ASSERT_TRUE(AssetOps::MovePath("/FavoriteMove/Stones/Notes.txt", "/FavoriteMove/Stones/Readme.txt").bSucceeded);
    EXPECT_TRUE(EditorFavorites::HasPath("/FavoriteMove/Stones/Readme.txt"));
    EXPECT_EQ(EditorFavorites::GetPaths().Num(), 3);
}

TEST_F(EditorFavoritesTest, AStarredPropertyMovesToTheTopOfAnOpenPanel)
{
    FImGuiTestHarness Harness;
    RegisterPendingTypes();
    SButtonTestValue Value;
    FPropertyTable Table(&Value, SButtonTestValue::StaticStruct());

    TVector<FString> Drawn;
    Table.SetTrailingControl([&](FProperty*, FStringView Path) { Drawn.Add(FString(Path)); }, 20.0f);
    const auto DrawnOrder = [&]
    {
        for (int32 Frame = 0; Frame < 3; ++Frame)
        {
            Drawn.Reset();
            FImGuiTestHarness::BeginFrame();
            Table.DrawTree(false);
            FImGuiTestHarness::EndFrame();
        }
        return Drawn;
    };
    ASSERT_EQ(DrawnOrder(), (TVector<FString>{ "Presses", "Title" }));

    const FProperty* Title = SButtonTestValue::StaticStruct()->GetProperty(FName("Title"));
    ASSERT_NE(Title, nullptr);
    EditorFavorites::ToggleProperty(*Title);
    EXPECT_EQ(DrawnOrder(), (TVector<FString>{ "Title", "Presses" }));

    EditorFavorites::ToggleProperty(*Title);
    EXPECT_EQ(DrawnOrder(), (TVector<FString>{ "Presses", "Title" }));
}

TEST(CodeDrop, AnAssetBecomesALoadOrAPropertyInTheFilesOwnLanguage)
{
    DragDrop::FPayload Asset;
    Asset.Kind = DragDrop::EPayloadKind::Asset;
    Asset.AssetClassName = FName("CStaticMesh");
    Asset.AssetPath = "/Game/Content/3 Big-Rock.lasset";

    EXPECT_EQ(DropText("Rocks.cs", Asset), "LoadObject<CStaticMesh>(\"/Game/Content/3 Big-Rock\")");
    EXPECT_EQ(DropText("Rocks.cs", Asset, true), "[Property(Editable)] public CStaticMesh? _3BigRock;");
    EXPECT_EQ(DropText("Rocks.cpp", Asset), "LoadObject<CStaticMesh>(\"/Game/Content/3 Big-Rock\")");
    EXPECT_EQ(DropText("Rocks.h", Asset, true), "PROPERTY(Editable) TStrongObjectPtr<CStaticMesh> _3BigRock;");
    EXPECT_EQ(DropText("Rocks.json", Asset), "\"/Game/Content/3 Big-Rock\"");
    EXPECT_EQ(DropText("Rocks.md", Asset), "/Game/Content/3 Big-Rock");
}

TEST(CodeDrop, AnEntityIsFoundByItsNameAndOneThatIsGoneWritesNothing)
{
    RegisterPendingTypes();
    TStrongObjectPtr<CWorld> World = NewObject<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
    World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World.Get());

    DragDrop::FPayload Dragged;
    Dragged.Kind = DragDrop::EPayloadKind::Entity;
    Dragged.World = World.Get();
    Dragged.Entity = World->ConstructEntity("The \"Boss\"");

    EXPECT_EQ(DropText("Fight.cs", Dragged), "World.GetEntityByName(\"The \\\"Boss\\\"\")");
    EXPECT_EQ(DropText("Fight.cs", Dragged, true), "[Property(Editable)] public FEntity TheBoss;");
    EXPECT_EQ(DropText("Fight.cpp", Dragged), "GetWorld()->GetEntityByName(\"The \\\"Boss\\\"\")");
    EXPECT_EQ(DropText("Fight.h", Dragged, true), "PROPERTY(Editable) ECS::FEntity TheBoss = ECS::NullEntity;");

    Dragged.Entity = ECS::NullEntity;
    EXPECT_TRUE(DropText("Fight.cs", Dragged).IsEmpty());
}

TEST(CodeDrop, DraggingIntoTheEditorWritesAtTheCursorAsOneUndoStep)
{
    FImGuiTestHarness Harness;
    FCodeEditor Editor;
    Editor.SetText("first\nsecond");
    Editor.SetDropHandler([](const DragDrop::FPayload& Payload, bool bDeclare) { return CodeDrop::MakeText("Dropped.cs", Payload, bDeclare); });

    const auto Frame = [&]
    {
        FImGuiTestHarness::BeginFrame();
        ImGui::Button("Source", ImVec2(100.0f, 30.0f));
        if (ImGui::BeginDragDropSource())
        {
            DragDrop::SetFilePayload("/Game/Audio/Hit.wav");
            ImGui::EndDragDropSource();
        }
        Editor.Render("Code", ImVec2(0.0f, 0.0f));
        FImGuiTestHarness::EndFrame();
    };
    const auto DragToFarRight = [&]
    {
        ImGuiIO& IO = ImGui::GetIO();
        IO.AddMousePosEvent(50.0f, 15.0f);
        Frame();
        Frame();
        IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
        Frame();
        for (const float X : { 200.0f, 500.0f, 700.0f })
        {
            IO.AddMousePosEvent(X, 40.0f);
            Frame();
        }
        IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
        Frame();
        Frame();
    };
    Frame();
    Frame();

    DragToFarRight();
    EXPECT_EQ(Editor.GetText(), "first\"/Game/Audio/Hit.wav\"\nsecond");
    Editor.Undo();
    EXPECT_EQ(Editor.GetText(), "first\nsecond");

    Editor.GetSettings().bReadOnly = true;
    DragToFarRight();
    EXPECT_EQ(Editor.GetText(), "first\nsecond");
}
