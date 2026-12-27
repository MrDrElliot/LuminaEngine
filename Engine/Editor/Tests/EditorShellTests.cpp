#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "Core/Object/ObjectCore.h"
#include "Physics/Physics.h"
#include "Physics/PhysicsScene.h"
#include "UI/Shell/FooterDrawers.h"
#include "UI/Shell/ToolWindowRequests.h"
#include "UI/Shell/UnsavedChanges.h"
#include "UI/Tools/EditorTool.h"
#include "UI/Tools/EditorToolHost.h"
#include "UI/Tools/EditorToolModal.h"
#include "UI/Tools/SimulationGrab.h"
#include "World/World.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "WorldTestAccess.h"

using namespace Lumina;

namespace
{
    class FShellTestTool : public FEditorTool
    {
    public:
        LUMINA_EDITOR_TOOL(FShellTestTool)

        explicit FShellTestTool(const char* Name, bool bInUnsaved = false)
            : FEditorTool(nullptr, Name)
            , bUnsaved(bInUnsaved)
        {}

        void OnInitialize() override {}
        bool IsUnsavedDocument() override { return bUnsaved; }

        bool bUnsaved = false;
    };

    // Holds tools without drawing them and records which ones it was asked to close.
    class FShellTestHost final : public FEditorToolHost
    {
    public:
        void PushModal(const FString&, ImVec2, TMoveOnlyFunction<bool()>) override {}
        void OpenAssetEditor(const FGuid&) override {}
        void OpenFileEditor(FStringView) override {}
        void OpenScriptEditor(FStringView) override {}
        void OpenScriptInExternalEditor(FStringView, int32) override {}
        FEditorTool* FindFileEditor(FStringView) const override { return nullptr; }
        void BrowseToAsset(FStringView) override {}
        FAssetDataPtr GetContentBrowserSelectedAsset() const override { return nullptr; }
        void SaveAllDirtyPackages() override {}
        void SavePackages(TVector<CPackage*>) override {}
        void OpenPropertyMatrix(TVector<FGuid>) override {}
        void OpenSettings(CClass*, FStringView) override {}
        bool ConfirmWritable(TVector<FString>, TMoveOnlyFunction<void()>, bool) override { return true; }
        void RequestCloseTool(FEditorTool* Tool) override { Closed.Add(Tool); }

        TVector<FEditorTool*> Closed;
    };

    struct FDrawersRig
    {
        FImGuiTestHarness   Harness;
        FToolWindowRequests Windows;
        FFooterDrawers      Drawers{ Windows };
        FShellTestTool      Browser{ "Browser" };
        FShellTestTool      Log{ "Log" };

        FDrawersRig() { Drawers.RegisterSettings(); }

        void AddBoth()
        {
            Drawers.Add(&Browser, "B", "Browser", 0);
            Drawers.Add(&Log, "L", "Log", 0);
        }

        void Frame()
        {
            ImGui::NewFrame();
            Drawers.HandleShortcuts();
            Drawers.DrawStatusBar();
            ImGui::EndFrame();
        }
    };

    struct FGrabWorld
    {
        CWorld*                  World = nullptr;
        TStrongObjectPtr<CWorld> Owner;
        FImGuiTestHarness        Harness;

        FGrabWorld()
        {
            RegisterPendingTypes();
            World = NewObjectUnowned<CWorld>(nullptr, NAME_None, FGuid::New(), OF_Transient);
            Owner = World;
            World->GetEntityRegistry().Ctx().Emplace<CWorld*>(World);
            if (Physics::GetPhysicsContext() == nullptr)
            {
                Physics::Initialize();
            }
            World->EnsurePhysicsScene();
        }

        void SpawnBall(EBodyType Type)
        {
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            const ECS::FEntity Entity = Registry.Create();
            Registry.Emplace<STransformComponent>(Entity).SetLocation(FVector3(0.0f, 0.0f, 10.0f));
            SRigidBodyComponent& Body = Registry.Emplace<SRigidBodyComponent>(Entity);
            Body.BodyType = Type;
            Body.bUseGravity = false;
            Registry.Emplace<SSphereColliderComponent>(Entity).Radius = 1.0f;
            Step();
        }

        void Step()
        {
            ECS::Utils::PropagateTransforms(World->GetEntityRegistry());
            World->GetPhysicsScene()->Update(1.0 / 60.0);
            World->GetPhysicsScene()->DispatchPendingEvents();
        }

        // One frame of a cursor looking along +Z from Eye.
        bool Frame(FSimulationGrab& Grab, const FVector3& Eye, bool bHeld, FSimulationGrab::FPull& Pull)
        {
            ImGuiIO& IO = ImGui::GetIO();
            IO.AddKeyEvent(ImGuiMod_Shift, bHeld);
            IO.AddMouseButtonEvent(ImGuiMouseButton_Left, bHeld);
            ImGui::NewFrame();
            const bool bPulling = Grab.Update(World->GetPhysicsScene(), true, 100.0f,
                [&](FVector3& Origin, FVector3& Direction) { Origin = Eye; Direction = FVector3(0.0f, 0.0f, 1.0f); return true; },
                [](const SRayResult&) { return true; }, Pull);
            ImGui::EndFrame();
            return bPulling;
        }

        // Shift lands a frame ahead of the button, as input arriving together is spread over frames.
        bool Hold(FSimulationGrab& Grab, const FVector3& Eye, FSimulationGrab::FPull& Pull)
        {
            bool bPulling = false;
            for (int32 Index = 0; Index < 4; ++Index)
            {
                bPulling = Frame(Grab, Eye, true, Pull);
            }
            return bPulling;
        }
    };
}

TEST(FooterDrawers, ADestroyedToolLeavesNoOpenDrawerBehind)
{
    FDrawersRig Rig;
    Rig.AddBoth();
    ASSERT_TRUE(Rig.Drawers.Show(&Rig.Log));
    ASSERT_TRUE(Rig.Drawers.IsOpen(&Rig.Log));

    Rig.Drawers.Remove(&Rig.Log);

    EXPECT_FALSE(Rig.Drawers.IsOpen(&Rig.Log));
    EXPECT_FALSE(Rig.Drawers.IsInFooter(&Rig.Log));
    EXPECT_FALSE(Rig.Drawers.Show(&Rig.Log));
    EXPECT_TRUE(Rig.Drawers.IsInFooter(&Rig.Browser));
    Rig.Frame();
}

TEST(FooterDrawers, ADockedDrawerComesBackDockedWhenItsToolDoes)
{
    FDrawersRig Rig;
    ImGui::LoadIniSettingsFromMemory("[LuminaDockedDrawers][State]\nDocked=Log\n");
    Rig.AddBoth();
    EXPECT_FALSE(Rig.Drawers.IsInFooter(&Rig.Log));
    EXPECT_TRUE(Rig.Drawers.IsInFooter(&Rig.Browser));

    Rig.Drawers.Remove(&Rig.Log);
    EXPECT_NE(FStringView(ImGui::SaveIniSettingsToMemory()).Find("Docked=Log"), Constants::kIndexNone);
    Rig.Drawers.Add(&Rig.Log, "L", "Log", 0);
    EXPECT_FALSE(Rig.Drawers.IsInFooter(&Rig.Log));

    ASSERT_TRUE(Rig.Drawers.Undock(&Rig.Log));
    EXPECT_TRUE(Rig.Drawers.IsInFooter(&Rig.Log));
    EXPECT_EQ(FStringView(ImGui::SaveIniSettingsToMemory()).Find("Docked=Log"), Constants::kIndexNone);
}

TEST(UnsavedChanges, EveryToolAskedToCloseInOneFrameIsAnswered)
{
    FImGuiTestHarness Harness;
    FShellTestHost Host;
    FEditorModalManager Modals;
    FUnsavedChanges Unsaved(Host, Modals);
    FShellTestTool First("First");
    FShellTestTool Edited("Edited", true);
    FShellTestTool Last("Last");

    Unsaved.CloseTools({ &First, &Edited, &Last });

    EXPECT_EQ(Host.Closed.Num(), 2);
    EXPECT_TRUE(Host.Closed.Contains(&First));
    EXPECT_TRUE(Host.Closed.Contains(&Last));
    EXPECT_TRUE(Modals.HasModal());
}

TEST(UnsavedChanges, NothingUnsavedClosesWithoutAsking)
{
    FImGuiTestHarness Harness;
    FShellTestHost Host;
    FEditorModalManager Modals;
    FUnsavedChanges Unsaved(Host, Modals);
    FShellTestTool Saved("Saved");

    Unsaved.CloseTools({ &Saved });

    EXPECT_EQ(Host.Closed.Num(), 1);
    EXPECT_FALSE(Modals.HasModal());
}

TEST(EditorModalManager, TheNextDialogWaitsForTheOneOnScreen)
{
    FImGuiTestHarness Harness;
    FEditorModalManager Modals;
    bool bFirstDone = false;
    int32 NumOpened = 0;
    Modals.CreateDialogue("First", ImVec2(200.0f, 100.0f), [&] { return bFirstDone; });
    Modals.RunWhenFree([&]
    {
        ++NumOpened;
        Modals.CreateDialogue("Second", ImVec2(200.0f, 100.0f), [] { return false; });
    });

    const auto Frame = [&]
    {
        ImGui::NewFrame();
        Modals.DrawDialogue();
        ImGui::EndFrame();
    };
    Frame();
    Frame();
    EXPECT_EQ(NumOpened, 0);

    bFirstDone = true;
    Frame();
    Frame();
    EXPECT_EQ(NumOpened, 1);
    EXPECT_TRUE(Modals.HasModal());
}

// Picking a level in the Open Asset popup asks about unsaved edits from inside that popup, and the question used to vanish.
TEST(EditorModalManager, AClosingDialogIsFollowedByTheOneItAskedFor)
{
    FImGuiTestHarness Harness;
    FEditorModalManager Modals;
    int32 NumSecondDrawn = 0;
    Modals.CreateDialogue("First", ImVec2(200.0f, 100.0f), [&]
    {
        Modals.CreateDialogue("Second", ImVec2(200.0f, 100.0f), [&] { return ++NumSecondDrawn >= 2; });
        return true;
    });

    for (int32 i = 0; i < 6; ++i)
    {
        ImGui::NewFrame();
        Modals.DrawDialogue();
        ImGui::EndFrame();
    }
    EXPECT_EQ(NumSecondDrawn, 2);
    EXPECT_FALSE(Modals.HasModal());
}

TEST(EditorModalManager, ADialogThatStaysUpKeepsTheScreen)
{
    FImGuiTestHarness Harness;
    FEditorModalManager Modals;
    int32 NumFirstDrawn = 0;
    int32 NumSecondDrawn = 0;
    Modals.CreateDialogue("First", ImVec2(200.0f, 100.0f), [&]
    {
        const bool bAsks = ++NumFirstDrawn == 1;
        if (bAsks)
        {
            Modals.CreateDialogue("Second", ImVec2(200.0f, 100.0f), [&] { ++NumSecondDrawn; return false; });
        }
        return !bAsks;
    });

    for (int32 i = 0; i < 6; ++i)
    {
        ImGui::NewFrame();
        Modals.DrawDialogue();
        ImGui::EndFrame();
    }
    EXPECT_EQ(NumFirstDrawn, 2);
    EXPECT_EQ(NumSecondDrawn, 0);
    EXPECT_FALSE(Modals.HasModal());
}

TEST(SimulationGrab, HoldsTheGrabbedPointAtTheCursorsDepthUntilLetGo)
{
    FGrabWorld Rig;
    Rig.SpawnBall(EBodyType::Dynamic);

    FSimulationGrab Grab;
    FSimulationGrab::FPull Pull;
    ASSERT_TRUE(Rig.Hold(Grab, FVector3(0.0f), Pull));
    EXPECT_NEAR(Math::Distance(Pull.AttachPoint, FVector3(0.0f, 0.0f, 9.0f)), 0.0f, 1e-3f);
    EXPECT_NEAR(Math::Distance(Pull.Target, Pull.AttachPoint), 0.0f, 1e-3f);

    // The cursor moves sideways and off the ball, which stays held.
    ASSERT_TRUE(Rig.Frame(Grab, FVector3(5.0f, 0.0f, 0.0f), true, Pull));
    EXPECT_NEAR(Math::Distance(Pull.Target, FVector3(5.0f, 0.0f, 9.0f)), 0.0f, 1e-3f);

    for (int32 Index = 0; Index < 3; ++Index)
    {
        Rig.Frame(Grab, FVector3(5.0f, 0.0f, 0.0f), false, Pull);
    }
    EXPECT_FALSE(Grab.IsActive());
}

TEST(SimulationGrab, ABodyThatCannotBePushedIsNotGrabbed)
{
    FGrabWorld Rig;
    Rig.SpawnBall(EBodyType::Static);

    FSimulationGrab Grab;
    FSimulationGrab::FPull Pull;
    EXPECT_FALSE(Rig.Hold(Grab, FVector3(0.0f), Pull));
    EXPECT_FALSE(Grab.IsActive());
}
