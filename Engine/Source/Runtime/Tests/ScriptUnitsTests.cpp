#include <gtest/gtest.h>

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "FileSystem/FileSystem.h"
#include "GUID/GUID.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/FileHelper.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Scripting/DotNet/ScriptUnits.h"

using namespace Lumina;

namespace ScriptUnitsTestsInternal
{
    TVector<FString> GatheredNames(const DotNet::FScriptUnit& Unit)
    {
        TVector<DotNet::FGatheredSource> Sources;
        DotNet::GatherSources(Unit, Sources);

        TVector<FString> Names;
        for (const DotNet::FGatheredSource& Source : Sources)
        {
            Names.Add(FString(VFS::FileName(Source.Path)));
        }
        Algo::Sort(Names);
        return Names;
    }

    const DotNet::FScriptUnit* FindUnit(const TVector<DotNet::FScriptUnit>& Units, FStringView Name)
    {
        return Units.FindByPredicate([Name](const DotNet::FScriptUnit& Unit) { return Unit.Name.View() == Name; });
    }
}

using namespace ScriptUnitsTestsInternal;

// A unit and its editor half split one Scripts folder, so neither may compile the other's files.
TEST(ScriptUnitsTests, TheEditorFolderBelongsToTheEditorHalfAlone)
{
    const FString Root = Format("{}/LuminaScriptUnitsTest_{}", Filesystem::GetTempDirectory(), FGuid::New());
    ASSERT_TRUE(Filesystem::MakeDirectoryTree(Root + "/Editor/Nested"));
    ASSERT_TRUE(Filesystem::MakeDirectoryTree(Root + "/EditorTools"));
    ASSERT_TRUE(Filesystem::MakeDirectoryTree(Root + "/obj"));
    for (const char* File : { "/Runtime.cs", "/EditorTools/Sibling.cs", "/Editor/Tool.cs", "/Editor/Nested/Deep.cs", "/obj/Stale.cs" })
    {
        ASSERT_TRUE(FileHelper::SaveStringToFile("class Placeholder {}", Root + File));
    }

    DotNet::FScriptUnit Unit;
    Unit.DiskDir = Root;
    Unit.ExcludedDir = Root + "/" + DotNet::kEditorScriptFolder;

    DotNet::FScriptUnit Editor;
    Editor.DiskDir = Unit.ExcludedDir;

    const TVector<FString> UnitNames = GatheredNames(Unit);
    const TVector<FString> EditorNames = GatheredNames(Editor);
    Filesystem::RemoveTree(Root);

    EXPECT_EQ(UnitNames, (TVector<FString>{ "Runtime.cs", "Sibling.cs" }));
    EXPECT_EQ(EditorNames, (TVector<FString>{ "Deep.cs", "Tool.cs" }));
}

#if WITH_EDITOR
// The editor half sees its unit and the compiler the engine ships, and no package ever carries it.
TEST(ScriptUnitsTests, EveryUnitGetsAnEditorHalfThatSeesItAndTheCompiler)
{
    Paths::InitializePaths();
    const TVector<DotNet::FScriptUnit> Units = DotNet::BuildScriptUnits();

    const DotNet::FScriptUnit* Engine = FindUnit(Units, DotNet::kEngineScriptUnitName);
    const DotNet::FScriptUnit* Editor = FindUnit(Units, "Engine.Editor");
    ASSERT_NE(Engine, nullptr);
    ASSERT_NE(Editor, nullptr);

    EXPECT_FALSE(Engine->bEditorOnly);
    EXPECT_TRUE(Editor->bEditorOnly);
    EXPECT_EQ(Editor->DiskDir, Engine->ExcludedDir);
    EXPECT_TRUE(Editor->Deps.Contains(Engine->Name));
    EXPECT_NE(Editor->AssemblyPath, Engine->AssemblyPath);
    EXPECT_TRUE(Algo::AnyOf(Editor->References, [](const FString& Path) { return Path.EndsWith("Microsoft.CodeAnalysis.CSharp.dll"); }));
    EXPECT_FALSE(Algo::AnyOf(Engine->References, [](const FString& Path) { return Path.View().Contains("Microsoft.CodeAnalysis"); }));
}
#endif

class FScriptToolingTest : public ::testing::Test
{
public:

    static void SetUpTestSuite()
    {
        Paths::InitializePaths();
        DotNet::Initialize();
    }

    static void TearDownTestSuite()
    {
        if (DotNet::IsInitialized())
        {
            DotNet::Shutdown();
        }
    }

    void SetUp() override
    {
        if (!DotNet::IsInitialized())
        {
            GTEST_SKIP() << "the managed host did not start in this process";
        }
    }
};

// A graph tool hands the engine's compilation to its own code, so both must mean one CSharpCompilation type.
TEST_F(FScriptToolingTest, AnEditorUnitUsesTheCompilerTheEngineLoaded)
{
    auto* Probe = (int32(*)())DotNet::ResolveManagedExport("Test_EditorUnitSharesTheCompiler");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}

TEST_F(FScriptToolingTest, AScriptCallsANativeLibraryThatCameWithItsPackage)
{
    auto* Probe = (int32(*)())DotNet::ResolveManagedExport("Test_ScriptNativeLibrary");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}

TEST_F(FScriptToolingTest, TextPassedAsANameIsSharedWithoutChangingWhatItMeans)
{
    auto* Probe = (int32(*)())DotNet::ResolveManagedExport("Test_ScriptNameLiterals");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}

// What a tool is handed is the code editor's own compilation, so it reads text nobody has saved yet.
TEST_F(FScriptToolingTest, AUnitsCompilationCarriesUnsavedTextAndOnlyAnEditorUnitSeesTheCompiler)
{
    auto* Probe = (int32(*)())DotNet::ResolveManagedExport("Test_ScriptWorkspaceCompilation");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}

// A game's own generator writes fields the engine must still store natively, and its analyzer can refuse a script.
TEST_F(FScriptToolingTest, AUnitsOwnGeneratorsAndAnalyzersRunInTheCompileAndTheCodeEditor)
{
    auto* Probe = (int32(*)())DotNet::ResolveManagedExport("Test_UnitAnalyzers");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}

TEST_F(FScriptToolingTest, ScriptsDeclareValidatorsAndCustomizationsAndAMistypedOneFailsTheCompile)
{
    auto* Probe = (int32(*)())DotNet::ResolveManagedExport("Test_CompileEditorExtensions");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}

TEST_F(FScriptToolingTest, AScriptPropertyNamesItsValidatorAndAnUnusableOneFailsTheCompile)
{
    auto* Probe = (int32(*)())DotNet::ResolveManagedExport("Test_CompileEditValidate");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}

TEST_F(FScriptToolingTest, AnRpcTakesOnlyWhatCanBeSent)
{
    auto* Probe = (int32(*)())DotNet::ResolveManagedExport("Test_CompileRpcParameters");
    ASSERT_NE(Probe, nullptr);
    EXPECT_EQ(Probe(), 0);
}
