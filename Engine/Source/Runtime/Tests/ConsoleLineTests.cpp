#include <gtest/gtest.h>

#include "Containers/StringFormat.h"
#include "Core/Console/ConsoleVariable.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

using namespace Lumina;

// Nothing here sets a variable, since a successful set writes the console config to disk.

TEST(ConsoleLine, EmptyAndBlankLinesDoNothing)
{
    EXPECT_EQ(FConsoleRegistry::Get().ExecuteLine("", false).Kind, EConsoleLineResult::Empty);
    EXPECT_EQ(FConsoleRegistry::Get().ExecuteLine("   \t ", false).Kind, EConsoleLineResult::Empty);
}

TEST(ConsoleLine, ReadsAVariableIgnoringSurroundingSpace)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    const TOptional<FString> Expected = Registry.GetValueAsString("DebugDraw.MaxDistance");
    ASSERT_TRUE(Expected.IsSet());

    const FConsoleLineResult Result = Registry.ExecuteLine("  DebugDraw.MaxDistance  ", false);
    EXPECT_EQ(Result.Kind, EConsoleLineResult::ReadVariable);
    EXPECT_EQ(Result.Name, FString("DebugDraw.MaxDistance"));
    EXPECT_EQ(Result.Value, *Expected);
}

TEST(ConsoleLine, RejectsAValueOfTheWrongTypeAndKeepsTheOldOne)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    const TOptional<FString> Before = Registry.GetValueAsString("DebugDraw.MaxDistance");

    const FConsoleLineResult Result = Registry.ExecuteLine("DebugDraw.MaxDistance not-a-number", false);
    EXPECT_EQ(Result.Kind, EConsoleLineResult::RejectedValue);
    EXPECT_EQ(Result.Value, FString("not-a-number"));
    EXPECT_EQ(Registry.GetValueAsString("DebugDraw.MaxDistance"), Before);
}

TEST(ConsoleLine, ReportsAnUnknownName)
{
    const FConsoleLineResult Result = FConsoleRegistry::Get().ExecuteLine("No.Such.Variable 3", false);
    EXPECT_EQ(Result.Kind, EConsoleLineResult::Unknown);
    EXPECT_EQ(Result.Name, FString("No.Such.Variable"));
}

TEST(ConsoleLine, RunsACommand)
{
    const FConsoleLineResult Result = FConsoleRegistry::Get().ExecuteLine("Mesh.GeometryStats", false);
    EXPECT_EQ(Result.Kind, EConsoleLineResult::RanCommand);
    EXPECT_EQ(Result.Name, FString("Mesh.GeometryStats"));
}

TEST(ConsoleLine, ArgumentsSplitOnSpacesAndKeepQuotedRuns)
{
    const FConsoleArgs Args = FConsoleArgs::Parse("  give  \"tin can\" 3 2.5  ", nullptr);
    ASSERT_EQ(Args.Num(), 4);
    EXPECT_EQ(Args.Get(0), FStringView("give"));
    EXPECT_EQ(Args.Get(1), FStringView("tin can"));
    EXPECT_EQ(Args.GetInt(2, 0), 3);
    EXPECT_FLOAT_EQ(Args.GetFloat(3, 0.0f), 2.5f);
    EXPECT_EQ(Args.Get(9), FStringView());
    EXPECT_EQ(Args.GetInt(1, 7), 7);
}

TEST(ConsoleLine, UnregisteredCommandIsGone)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    Registry.RegisterCommand(FConsoleCommand("Test.TakesArgs", "", [](const FConsoleArgs&) {}));
    EXPECT_EQ(Registry.ExecuteLine("Test.TakesArgs one two", false).Kind, EConsoleLineResult::RanCommand);
    Registry.UnregisterCommand("Test.TakesArgs");
    EXPECT_EQ(Registry.ExecuteLine("Test.TakesArgs", false).Kind, EConsoleLineResult::Unknown);
}

TEST(ConsoleLine, HandsBackWhatACommandPrinted)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    Registry.RegisterCommand(FConsoleCommand("Test.Answers", "", [](const FConsoleArgs& Args)
    {
        Args.Print(Format("You said {}.", Args.Get(0)));
        Args.Print("Nothing {else}.");
    }));
    EXPECT_EQ(Registry.ExecuteLine("Test.Answers twice", false).Output, FString("You said twice.\nNothing {else}."));
    Registry.UnregisterCommand("Test.Answers");
    EXPECT_EQ(Registry.ExecuteLine("Test.Answers", false).Output, FString("Unknown console command or variable: 'Test.Answers'"));
}

TEST(ConsoleConfig, SavedValueIsRestoredOnLoad)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    const float Original = Registry.GetAs<float>("DebugDraw.MaxDistance");
    const FString Path = Filesystem::GetTempDirectory() + Format("/LuminaConsoleConfigTest_{}.json", FGuid::New());

    ASSERT_TRUE(Registry.SetAs<float>("DebugDraw.MaxDistance", 123.5f));
    ASSERT_TRUE(Registry.SaveToFile(Path));

    ASSERT_TRUE(Registry.SetAs<float>("DebugDraw.MaxDistance", 7.0f));
    ASSERT_TRUE(Registry.LoadFromFile(Path));
    EXPECT_EQ(Registry.GetAs<float>("DebugDraw.MaxDistance"), 123.5f);

    Registry.SetAs<float>("DebugDraw.MaxDistance", Original);
    ASSERT_TRUE(Registry.SaveToFile(Path));
    FString Text;
    ASSERT_TRUE(Filesystem::ReadFile(Text, Path));
    EXPECT_EQ(Text.Find("DebugDraw.MaxDistance"), Constants::kIndexNone);

    Filesystem::RemoveFile(Path);
}

TEST(ConsoleConfig, SetFromCodeDoesNotTouchSavedFile)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    const FString Path = FConsoleRegistry::GetConfigFilePath();
    const bool bExistedBefore = Filesystem::Exists(Path);
    FString Before;
    if (bExistedBefore)
    {
        ASSERT_TRUE(Filesystem::ReadFile(Before, Path));
    }
    const TOptional<FString> Original = Registry.GetValueAsString("DebugDraw.MaxDistance");
    ASSERT_TRUE(Original.IsSet());

    ASSERT_TRUE(Registry.SetValueFromString("DebugDraw.MaxDistance", "321.25"));
    ASSERT_TRUE(Registry.SetValueFromString("DebugDraw.MaxDistance", Original->View()));

    EXPECT_EQ(Filesystem::Exists(Path), bExistedBefore);
    if (bExistedBefore)
    {
        FString After;
        ASSERT_TRUE(Filesystem::ReadFile(After, Path));
        EXPECT_EQ(After, Before);
    }
}

TEST(ConsoleRegistry, StringVariableKeepsItsValueAfterTheTypedTextIsGone)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    ASSERT_NE(Registry.FindOrAdd("Test.Console.Label", CVarValueType(FString("start")), "A string the registry owns"), nullptr);
    {
        FString Typed = "typed then freed";
        ASSERT_TRUE(Registry.SetValueFromString("Test.Console.Label", Typed));
    }
    EXPECT_EQ(Registry.GetAs<FString>("Test.Console.Label"), FString("typed then freed"));
    EXPECT_EQ(Registry.GetValueAsString("Test.Console.Label"), TOptional<FString>(FString("typed then freed")));
}

TEST(ConsoleRegistry, FindOrAddKeepsTheExistingVariableAndRefusesAnotherType)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    FConsoleVariable* First = Registry.FindOrAdd("Test.Console.Owned", CVarValueType(3), "An int the registry owns");
    ASSERT_NE(First, nullptr);
    ASSERT_TRUE(Registry.SetAs<int32>("Test.Console.Owned", 9));

    EXPECT_EQ(Registry.FindOrAdd("Test.Console.Owned", CVarValueType(5), ""), First);
    EXPECT_EQ(Registry.GetAs<int32>("Test.Console.Owned"), 9);
    EXPECT_EQ(Registry.FindOrAdd("Test.Console.Owned", CVarValueType(1.0f), ""), nullptr);
}

TEST(ConsoleRegistry, SetRefusesAnotherTypeAndRunsOnChange)
{
    // OnChange takes no context, so it counts into a second variable.
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    ASSERT_NE(Registry.FindOrAdd("Test.Console.ChangeCount", CVarValueType(0), ""), nullptr);
    ASSERT_TRUE(Registry.SetAs<int32>("Test.Console.ChangeCount", 0));
    TConsoleVar<float> Scoped("Test.Console.Scoped", 1.0f, "Registered for this test only", [](const CVarValueType&)
    {
        FConsoleRegistry& Console = FConsoleRegistry::Get();
        Console.SetAs<int32>("Test.Console.ChangeCount", Console.GetAs<int32>("Test.Console.ChangeCount") + 1);
    });

    EXPECT_FALSE(Registry.SetAs<int32>("Test.Console.Scoped", 4));
    EXPECT_EQ(Registry.GetAs<int32>("Test.Console.ChangeCount"), 0);
    ASSERT_TRUE(Registry.SetAs<float>("Test.Console.Scoped", 2.5f));
    EXPECT_EQ(Registry.GetAs<int32>("Test.Console.ChangeCount"), 1);
    EXPECT_EQ(Scoped.GetValue(), 2.5f);
}

TEST(ConsoleRegistry, VariableLeavesTheRegistryWithItsOwner)
{
    {
        TConsoleVar<bool> Scoped("Test.Console.Temporary", true, "Registered for this test only");
        EXPECT_NE(FConsoleRegistry::Get().Find("Test.Console.Temporary"), nullptr);
    }
    EXPECT_EQ(FConsoleRegistry::Get().Find("Test.Console.Temporary"), nullptr);
}

TEST(ConsoleConfig, StringValueIsSavedAndRestored)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    ASSERT_NE(Registry.FindOrAdd("Test.Console.SavedLabel", CVarValueType(FString("default")), ""), nullptr);
    const FString Path = Filesystem::GetTempDirectory() + Format("/LuminaConsoleConfigTest_{}.json", FGuid::New());

    ASSERT_TRUE(Registry.SetAs<FString>("Test.Console.SavedLabel", FString("saved")));
    ASSERT_TRUE(Registry.SaveToFile(Path));
    ASSERT_TRUE(Registry.SetAs<FString>("Test.Console.SavedLabel", FString("default")));
    ASSERT_TRUE(Registry.LoadFromFile(Path));
    EXPECT_EQ(Registry.GetAs<FString>("Test.Console.SavedLabel"), FString("saved"));

    Registry.SetAs<FString>("Test.Console.SavedLabel", FString("default"));
    Filesystem::RemoveFile(Path);
}

TEST(ConsoleLine, NamesAreFoundInAnyCase)
{
    FConsoleRegistry& Registry = FConsoleRegistry::Get();
    const FConsoleLineResult Command = Registry.ExecuteLine("mesh.GEOMETRYstats", false);
    EXPECT_EQ(Command.Kind, EConsoleLineResult::RanCommand);
    EXPECT_EQ(Command.Name, FString("Mesh.GeometryStats"));

    const FConsoleLineResult Variable = Registry.ExecuteLine("DEBUGDRAW.maxdistance", false);
    EXPECT_EQ(Variable.Kind, EConsoleLineResult::ReadVariable);
    EXPECT_EQ(Variable.Name, FString("DebugDraw.MaxDistance"));
    EXPECT_EQ(Registry.Find("debugdraw.maxdistance"), Registry.Find("DebugDraw.MaxDistance"));
}
