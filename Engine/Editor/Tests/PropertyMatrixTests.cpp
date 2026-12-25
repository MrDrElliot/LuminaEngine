#include <gtest/gtest.h>

#include "Assets/AssetTypes/Sequence/Sequence.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "ScriptableEditorTestTypes.h"
#include "Tools/UI/DevelopmentToolUI.h"
#include "UI/Tools/PropertyMatrixTool.h"

namespace Lumina
{
    struct FPropertyMatrixTestAccess
    {
        static void BeginEdit(FPropertyMatrixTool& Tool, TVector<CObject*> Targets, CObject* Source, FProperty* Property)
        {
            Tool.BeginEdit(Property->Name, Move(Targets), Source, Property);
        }

        static void SpreadEdit(FPropertyMatrixTool& Tool) { Tool.SpreadEdit(); }
        static void FinishEdit(FPropertyMatrixTool& Tool) { Tool.FinishEdit(); }
        static bool IsEditing(const FPropertyMatrixTool& Tool) { return Tool.Edit.IsSet(); }
        static const TVector<CObject*>& Targets(const FPropertyMatrixTool& Tool) { return Tool.Edit->Targets; }
        static bool IsRecording(FPropertyMatrixTool& Tool) { return Tool.GetTransactionManager().IsRecording(); }
        static bool CanUndo(const FPropertyMatrixTool& Tool) { return Tool.CanUndo(); }

        static void Open(FPropertyMatrixTool& Tool, const TVector<CObject*>& Objects)
        {
            for (CObject* Object : Objects)
            {
                Tool.Rows.Emplace(Object);
            }
            Tool.BindColumns();
        }

        static void Pin(FPropertyMatrixTool& Tool, const TVector<FProperty*>& Properties)
        {
            Tool.Columns = Properties;
            Tool.RebuildCells();
        }

        static const TVector<FProperty*>& Columns(const FPropertyMatrixTool& Tool) { return Tool.Columns; }
        static const TVector<FProperty*>& Candidates(const FPropertyMatrixTool& Tool) { return Tool.ColumnCandidates; }
    };
}

using namespace Lumina;

namespace
{
    // Two sequences open in a matrix, with Source A spreading FrameRate to B, plus C waiting to stand in for one of them.
    struct FMatrixFixture
    {
        explicit FMatrixFixture(const char* PackagePath)
        {
            RegisterPendingTypes();
            CSequence::StaticClass()->GetDefaultObject();
            CPackage* Package = CPackage::CreatePackage(PackagePath);
            A = NewObjectUnowned<CSequence>(Package, "A");
            B = NewObjectUnowned<CSequence>(Package, "B");
            C = NewObjectUnowned<CSequence>(Package, "C");
            Property = CSequence::StaticClass()->GetProperty("FrameRate");

            Tool = MakeUnique<FPropertyMatrixTool>(nullptr, TVector<FGuid>{});
            FPropertyMatrixTestAccess::BeginEdit(*Tool, { A, B }, A, Property);
            A->FrameRate = 7;
        }

        void Remap(CObject* From, CObject* To)
        {
            Tool->VisitObjectReferences([From, To](CObject* Object) { return Object == From ? To : Object; });
        }

        CSequence*                      A = nullptr;
        CSequence*                      B = nullptr;
        CSequence*                      C = nullptr;
        FProperty*                      Property = nullptr;
        TUniquePtr<FPropertyMatrixTool> Tool;
    };

    // Stands in as the engine while it lives, since a cell finds its widget through the running editor's registry.
    class FEngineWithWidgets : public FEngine
    {
    public:

        FEngineWithWidgets()
            : Previous(Global::GEngine)
        {
            DeveloperToolUI = MakeUnique<FWidgetsOnlyUI>();
            Global::GEngine = this;
        }

        ~FEngineWithWidgets() override { Global::GEngine = Previous; }

    private:

        class FWidgetsOnlyUI : public IDevelopmentToolUI
        {
        public:

            FWidgetsOnlyUI() { PropertyCustomizationRegistry = &Registry; }

            void Initialize(const FUpdateContext&) override {}
            void Deinitialize(const FUpdateContext&) override {}

        private:

            FPropertyCustomizationRegistry Registry;
        };

        FEngine* Previous;
    };
}

TEST(PropertyMatrix, ReinstancedTargetReceivesTheSpreadInsteadOfTheOldObject)
{
    FMatrixFixture Matrix("/PropertyMatrix/Retarget");
    ASSERT_NE(Matrix.Property, nullptr);

    Matrix.Remap(Matrix.B, Matrix.C);
    ASSERT_TRUE(FPropertyMatrixTestAccess::IsEditing(*Matrix.Tool));
    EXPECT_EQ(FPropertyMatrixTestAccess::Targets(*Matrix.Tool), (TVector<CObject*>{ Matrix.A, Matrix.C }));

    FPropertyMatrixTestAccess::SpreadEdit(*Matrix.Tool);
    FPropertyMatrixTestAccess::FinishEdit(*Matrix.Tool);
    EXPECT_EQ(Matrix.C->FrameRate, 7);
    EXPECT_EQ(Matrix.B->FrameRate, 30);
    EXPECT_TRUE(FPropertyMatrixTestAccess::CanUndo(*Matrix.Tool));
}

TEST(PropertyMatrix, NulledTargetLeavesTheEdit)
{
    FMatrixFixture Matrix("/PropertyMatrix/NullTarget");
    ASSERT_NE(Matrix.Property, nullptr);

    Matrix.Remap(Matrix.B, nullptr);
    ASSERT_TRUE(FPropertyMatrixTestAccess::IsEditing(*Matrix.Tool));
    EXPECT_EQ(FPropertyMatrixTestAccess::Targets(*Matrix.Tool), TVector<CObject*>{ Matrix.A });

    FPropertyMatrixTestAccess::SpreadEdit(*Matrix.Tool);
    FPropertyMatrixTestAccess::FinishEdit(*Matrix.Tool);
    EXPECT_EQ(Matrix.B->FrameRate, 30);
    EXPECT_TRUE(FPropertyMatrixTestAccess::CanUndo(*Matrix.Tool));
}

TEST(PropertyMatrix, NulledSourceRollsTheEditBack)
{
    FMatrixFixture Matrix("/PropertyMatrix/NullSource");
    ASSERT_NE(Matrix.Property, nullptr);
    FPropertyMatrixTestAccess::SpreadEdit(*Matrix.Tool);
    ASSERT_EQ(Matrix.B->FrameRate, 7);

    Matrix.Remap(Matrix.A, nullptr);
    EXPECT_FALSE(FPropertyMatrixTestAccess::IsEditing(*Matrix.Tool));
    EXPECT_EQ(Matrix.B->FrameRate, 30);
    EXPECT_FALSE(FPropertyMatrixTestAccess::IsRecording(*Matrix.Tool));

    FPropertyMatrixTestAccess::SpreadEdit(*Matrix.Tool);
    FPropertyMatrixTestAccess::FinishEdit(*Matrix.Tool);
    EXPECT_FALSE(FPropertyMatrixTestAccess::CanUndo(*Matrix.Tool));
}

TEST(PropertyMatrix, ColumnsFollowTheRowsOntoAReshapedClass)
{
    RegisterPendingTypes();
    FEngineWithWidgets Engine;
    CPackage* Package = CPackage::CreatePackage("/PropertyMatrix/Reshaped");
    CObject* const Before = NewObjectUnowned<CReshapedTestBefore>(Package, "Before");
    CObject* const After = NewObjectUnowned<CReshapedTestAfter>(Package, "After");
    CClass* const OldClass = Before->GetClass();
    CClass* const NewClass = After->GetClass();

    FPropertyMatrixTool Tool(nullptr, {});
    FPropertyMatrixTestAccess::Open(Tool, { Before });
    FPropertyMatrixTestAccess::Pin(Tool, { OldClass->GetProperty("Kept"), OldClass->GetProperty("Removed") });

    Tool.VisitObjectReferences([&](CObject* Object) { return Object == Before ? After : Object; });
    EXPECT_EQ(FPropertyMatrixTestAccess::Columns(Tool), TVector<FProperty*>{ NewClass->GetProperty("Kept") });
    EXPECT_EQ(FPropertyMatrixTestAccess::Candidates(Tool), (TVector<FProperty*>{ NewClass->GetProperty("Added"), NewClass->GetProperty("Kept") }));
}

TEST(PropertyMatrix, ClosingTheLastRowLetsGoOfItsClass)
{
    RegisterPendingTypes();
    FEngineWithWidgets Engine;
    CPackage* Package = CPackage::CreatePackage("/PropertyMatrix/Emptied");
    CObject* const Only = NewObjectUnowned<CReshapedTestBefore>(Package, "Only");

    FPropertyMatrixTool Tool(nullptr, {});
    FPropertyMatrixTestAccess::Open(Tool, { Only });
    ASSERT_FALSE(FPropertyMatrixTestAccess::Columns(Tool).IsEmpty());

    Tool.VisitObjectReferences([](CObject*) -> CObject* { return nullptr; });
    EXPECT_TRUE(FPropertyMatrixTestAccess::Columns(Tool).IsEmpty());
    EXPECT_TRUE(FPropertyMatrixTestAccess::Candidates(Tool).IsEmpty());
}

TEST(PropertyMatrix, AScriptReloadFinishesTheOpenEdit)
{
    FMatrixFixture Matrix("/PropertyMatrix/Reload");
    FPropertyMatrixTestAccess::SpreadEdit(*Matrix.Tool);

    FCoreDelegates::OnScriptsWillReload.Broadcast();
    EXPECT_FALSE(FPropertyMatrixTestAccess::IsEditing(*Matrix.Tool));
    EXPECT_FALSE(FPropertyMatrixTestAccess::IsRecording(*Matrix.Tool));
    EXPECT_EQ(Matrix.B->FrameRate, 7);
    EXPECT_TRUE(FPropertyMatrixTestAccess::CanUndo(*Matrix.Tool));
}
