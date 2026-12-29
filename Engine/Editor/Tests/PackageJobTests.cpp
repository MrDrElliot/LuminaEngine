#include <gtest/gtest.h>

#include "Containers/StringFormat.h"
#include "Cooker/PackageJob.h"
#include "Core/Json/Json.h"

using namespace Lumina;

namespace
{
    FString RefusalOf(FStringView Request)
    {
        FPackageBuildOptions Options;
        FString Error;
        return FPackageBuildOptions::Parse(Request, Options, Error) ? FString() : Error;
    }
}

TEST(PackageRequest, HoldsEveryOption)
{
    FPackageBuildOptions Written;
    Written.OutputDirectory = "C:/Games/José 名";
    Written.BuildConfiguration = "Development";
    Written.Platform = EPackagePlatform::Linux64;
    Written.bBuildExecutable = false;
    Written.bServer = true;
    Written.bExtractScriptsAsLooseFiles = true;
    Written.bCheckStart = false;
    Written.ExtraFiles.Add("C:/Notes.txt");
    Written.ExtraDirectories.Add("C:/Maps");

    FPackageBuildOptions Read;
    FString Error;
    ASSERT_TRUE(FPackageBuildOptions::Parse(Written.ToJson().ToString(), Read, Error)) << *Error;
    EXPECT_EQ(Read.ToJson().ToString(), Written.ToJson().ToString());
    EXPECT_NE(Read.ToJson().ToString(), FPackageBuildOptions().ToJson().ToString());
}

TEST(PackageRequest, RefusesWhatItDoesNotKnow)
{
    EXPECT_TRUE(RefusalOf(R"({"Server": true})").IsEmpty());
    EXPECT_TRUE(RefusalOf(R"({"Sevrer": true})").Contains("Sevrer"));
    EXPECT_TRUE(RefusalOf(R"({"Server": "yes"})").Contains("Server"));
    EXPECT_TRUE(RefusalOf(R"({"Configuration": "Fast"})").Contains("Fast"));
    EXPECT_TRUE(RefusalOf(R"({"Platform": "Mac64"})").Contains("Mac64"));
    EXPECT_TRUE(RefusalOf(R"({"ExtraFiles": "C:/Notes.txt"})").Contains("ExtraFiles"));
    EXPECT_FALSE(RefusalOf("[]").IsEmpty());
    EXPECT_FALSE(RefusalOf("{").IsEmpty());
}

TEST(PackageMessages, CarryTheStatusWhole)
{
    FPackageStatus Sent;
    Sent.Stage = EPackageStage::Cooking;
    Sent.AssetsDone = 3;
    Sent.AssetsTotal = 9;
    Sent.AssetsCooked = 2;
    Sent.Executable = "C:/Out/Game.exe";
    Sent.Error = "a \"quoted\" reason\nover two lines";
    Sent.Chunks.Add(FCookChunkResult{ FName("Winter"), "C:/Out/Game-Winter.pak", 4, 0, 5'000'000'000 });

    const FString Message = PackageMessages::Write(Sent);
    EXPECT_FALSE(Message.Contains("\n"));

    FPackageLog Log;
    FPackageStatus Received;
    ASSERT_TRUE(PackageMessages::Read(Message, Log, Received));
    EXPECT_EQ(PackageMessages::Write(Received), Message);
    ASSERT_EQ(Received.Chunks.Num(), 1);
    EXPECT_EQ(Received.Chunks[0].Bytes, 5'000'000'000);
    EXPECT_EQ(Received.Error, Sent.Error);
}

TEST(PackageMessages, CarryLogLinesAndIgnoreOtherOutput)
{
    FPackageLog Log;
    FPackageStatus Status;
    EXPECT_TRUE(PackageMessages::Read(PackageMessages::Write(FPackageLine{ "the build failed", EPackageLineKind::Error }), Log, Status));
    EXPECT_TRUE(PackageMessages::Read(PackageMessages::Write(FPackageLine{ "an icon is missing", EPackageLineKind::Warning }), Log, Status));
    EXPECT_FALSE(PackageMessages::Read("[12:00:00] [error] something the engine logged", Log, Status));
    EXPECT_FALSE(PackageMessages::Read("@package {\"Status\":", Log, Status));

    EXPECT_TRUE(Log.HasErrors());
    EXPECT_EQ(Log.GetNumWarnings(), 1);
    Log.Read([](const TVector<FPackageLine>& Lines) { EXPECT_EQ(Lines.Num(), 2); });
}

TEST(PackageMessages, SurviveTextThatIsNotUtf8)
{
    FPackageLog Log;
    FPackageStatus Status;
    EXPECT_TRUE(PackageMessages::Read(PackageMessages::Write(FPackageLine{ "Jos\xE9.cpp(3): error", EPackageLineKind::Info }), Log, Status));
}

TEST(PackageJob, AProcessThatDiesFailsThePackage)
{
    FPackageStatus Cooking;
    Cooking.Stage = EPackageStage::Cooking;
    const FPackageStatus Crashed = FPackageJob::Conclude(Cooking, 3, false, "C:/Game/Logs/Package.log");
    EXPECT_EQ(Crashed.Stage, EPackageStage::Failed);
    EXPECT_TRUE(Crashed.Error.Contains("exit code 3"));
    EXPECT_TRUE(Crashed.Error.Contains("Cooking"));
    EXPECT_TRUE(Crashed.Error.Contains("Package.log"));

    EXPECT_EQ(FPackageJob::Conclude(Cooking, 124, true, "").Error, "Canceled.");

    FPackageStatus Done;
    Done.Stage = EPackageStage::Succeeded;
    Done.Executable = "C:/Out/Game.exe";
    EXPECT_EQ(FPackageJob::Conclude(Done, 0, false, "").Executable, Done.Executable);
    EXPECT_EQ(FPackageJob::Conclude(Done, -1, false, "").Stage, EPackageStage::Failed);

    FPackageStatus Refused;
    Refused.Stage = EPackageStage::Failed;
    Refused.Error = "the C++ does not compile";
    EXPECT_EQ(FPackageJob::Conclude(Refused, 1, false, "").Error, Refused.Error);
}
