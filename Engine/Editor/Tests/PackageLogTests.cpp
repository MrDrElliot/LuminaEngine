#include <gtest/gtest.h>

#include "Cooker/PackageLog.h"

using namespace Lumina;

TEST(PackageLog, ClassifiesToolOutput)
{
    using enum EPackageLineKind;
    EXPECT_EQ(FPackageLog::Classify("1>main.cpp(10): error C2039: not a member"), Error);
    EXPECT_EQ(FPackageLog::Classify("Runtime.lib : fatal error LNK1207: incompatible PDB"), Error);
    EXPECT_EQ(FPackageLog::Classify("Retry 1/3 failed, retrying"), Error);
    EXPECT_EQ(FPackageLog::Classify("1>main.cpp(20): warning C4100: unreferenced parameter"), Warning);
    EXPECT_EQ(FPackageLog::Classify("  [warn] failed to copy X"), Warning);
    EXPECT_EQ(FPackageLog::Classify("Lumina built with 0 error(s)"), Info);
}

TEST(PackageLog, OnlyItsOwnErrorsFailTheRun)
{
    FPackageLog Log;
    Log.Info("cooking");
    Log.Warn("an icon is missing");
    Log.Output("main.cpp(10): error C2039: not a member");
    EXPECT_FALSE(Log.HasErrors());
    EXPECT_EQ(Log.GetNumWarnings(), 1);

    Log.Error("the build failed");
    EXPECT_TRUE(Log.HasErrors());

    int32 NumLines = 0;
    Log.Read([&](const TVector<FPackageLine>& Lines) { NumLines = Lines.Num(); });
    EXPECT_EQ(NumLines, 4);

    Log.Clear();
    EXPECT_FALSE(Log.HasErrors());
    EXPECT_EQ(Log.GetNumWarnings(), 0);
    EXPECT_TRUE(Log.SummarizeErrors().IsEmpty());
}

TEST(PackageLog, SummaryKeepsTheFirstErrorsAndCountsTheRest)
{
    FPackageLog Log;
    Log.Output("a.cpp(1): error C1: first");
    Log.Warn("not listed");
    Log.Error("second");
    Log.Error("third");
    EXPECT_EQ(Log.SummarizeErrors(2), FString("  | a.cpp(1): error C1: first\n[error] second\nand 1 more, listed in the log"));
}
