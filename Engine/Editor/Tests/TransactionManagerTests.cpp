#include <gtest/gtest.h>

#include "Containers/String.h"
#include "UI/Tools/Transactions/EditorTransaction.h"

using namespace Lumina;

namespace
{
    // Logs each call, so a test can tell whether the after-image was taken before the undo.
    class FTracingCommand final : public IUndoableCommand
    {
    public:

        explicit FTracingCommand(TVector<FString>& InTrace, FString InTag)
            : Trace(InTrace), Tag(Move(InTag)) {}

        void Undo() override { Trace.Add(Tag + ".Undo"); }
        void Redo() override { Trace.Add(Tag + ".Redo"); }
        void Finalize() override { Trace.Add(Tag + ".Finalize"); }

    private:

        TVector<FString>& Trace;
        FString           Tag;
    };
}

TEST(TransactionManager, CancelPutsBackEveryRecordedCommandAndLeavesNoStep)
{
    TVector<FString> Trace;
    FTransactionManager Manager;

    Manager.BeginTransaction("Drag");
    Manager.Record(MakeUnique<FTracingCommand>(Trace, "A"));
    Manager.Record(MakeUnique<FTracingCommand>(Trace, "B"));
    Manager.CancelTransaction();

    const TVector<FString> Expected = { "A.Finalize", "B.Finalize", "B.Undo", "A.Undo" };
    EXPECT_EQ(Trace, Expected);
    EXPECT_FALSE(Manager.IsRecording());
    EXPECT_FALSE(Manager.CanUndo());
    EXPECT_FALSE(Manager.CanRedo());
}

TEST(TransactionManager, CancelWithNothingOpenLeavesHistoryAlone)
{
    TVector<FString> Trace;
    FTransactionManager Manager;

    Manager.BeginTransaction("Move");
    Manager.Record(MakeUnique<FTracingCommand>(Trace, "A"));
    Manager.CommitTransaction();
    Trace.Reset();

    Manager.CancelTransaction();

    EXPECT_TRUE(Trace.IsEmpty());
    EXPECT_TRUE(Manager.CanUndo());
}

TEST(TransactionManager, BeginningOverAnOpenStepCommitsItInsteadOfDroppingIt)
{
    TVector<FString> Trace;
    FTransactionManager Manager;

    Manager.BeginTransaction("Lost Finish");
    Manager.Record(MakeUnique<FTracingCommand>(Trace, "A"));
    Manager.BeginTransaction("Next");
    Manager.Record(MakeUnique<FTracingCommand>(Trace, "B"));
    Manager.CommitTransaction();

    EXPECT_EQ(Manager.PeekUndoName(), FName("Next"));
    Manager.Undo();
    EXPECT_EQ(Manager.PeekUndoName(), FName("Lost Finish"));
    Manager.Undo();
    EXPECT_FALSE(Manager.CanUndo());
    EXPECT_EQ(Trace.Last(), FString("A.Undo"));
}
