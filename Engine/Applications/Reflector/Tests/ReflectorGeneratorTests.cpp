#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include "Platform/Process/PlatformProcess.h"

#if defined(LE_PLATFORM_WINDOWS)

namespace LuminaReflectorGeneratorTests
{
    namespace Platform = Lumina::Platform;
    namespace fs = std::filesystem;

    constexpr const char* kFixtureHeader = R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT()
struct SFixtureThing
{
    GENERATED_BODY()

    PROPERTY(FixtureTag)
    int Tagged = 0;

    PROPERTY()
    int Untagged = 0;
};
)cpp";

    constexpr uint32_t kRunTimeoutMilliseconds = 120000;

    struct FRun
    {
        int         ExitCode = 0;
        std::string Output;

        bool Says(const std::string& Text) const { return Output.find(Text) != std::string::npos; }
    };

    // Each test drives the real Reflector over one fixture header, with ReflectorTestGenerator loaded in a given mode.
    class ReflectorGenerator : public ::testing::Test
    {
    protected:

        void SetUp() override
        {
            Binaries = fs::path(*Platform::GetCurrentProcessPath()).parent_path();
            Workspace = fs::temp_directory_path() / (std::string("LuminaReflectorTests_") + ::testing::UnitTest::GetInstance()->current_test_info()->name());
            fs::remove_all(Workspace);
            fs::create_directories(Workspace / "Fixture");
            WriteFixture(kFixtureHeader);
        }

        void WriteFixture(const char* Header) const
        {
            std::ofstream(Workspace / "Fixture" / "FixtureTypes.h", std::ios::binary) << Header;
        }

        void TearDown() override
        {
            std::error_code Ec;
            fs::remove_all(Workspace, Ec);
        }

        // An empty Library runs the built-in generators alone.
        FRun Run(const fs::path& Library, const std::string& Mode, const std::string& Arguments = {}) const
        {
            const fs::path ReflectionMacros = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path() / "Source" / "Runtime" / "Source" / "Core" / "Reflection";

            std::ostringstream Input;
            Input << "LuminaReflector 1\nWorkspace Fixture\nWorkspacePath " << Workspace.generic_string() << "\n";
            if (!Library.empty())
            {
                Input << "Generator " << Library.generic_string() << "\nGeneratorRules " << RulesFile().generic_string() << "\nGeneratorOption Mode=" << Mode << "\n";
            }
            Input << "Module Fixture\nPath " << (Workspace / "Fixture").generic_string()
                  << "\nGeneratedDir " << GeneratedDir().generic_string()
                  << "\nInclude " << ReflectionMacros.generic_string()
                  << "\nHeader " << (Workspace / "Fixture" / "FixtureTypes.h").generic_string() << "\nEnd\n";
            std::ofstream(Workspace / "Input.txt", std::ios::binary) << Input.str();

            const std::wstring Parameters = L"\"" + (Workspace / "Input.txt").wstring() + L"\" -strict-parse " + fs::path(Arguments).wstring();
            FRun Result;
            Result.ExitCode = Platform::RunProcessAndWaitCapture((Binaries / "Reflector.exe").c_str(), Parameters.c_str(), nullptr,
                [&Result](Lumina::FStringView Line) { Result.Output.append(Line.GetData(), Line.Len()).push_back('\n'); }, kRunTimeoutMilliseconds);
            return Result;
        }

        fs::path FixtureLibrary() const { return Binaries / (LUMINA_SHAREDLIB_PREFIX_NAME "ReflectorTestGenerator" LUMINA_SHAREDLIB_EXT_NAME); }
        fs::path RulesFile() const { return Workspace / "ReflectorTestGenerator.Build.cs"; }
        fs::path GeneratedDir() const { return Workspace / "Generated"; }
        fs::path FixtureReport() const { return GeneratedDir() / "Fixture.fixture.txt"; }
        fs::path BuiltinShard() const { return GeneratedDir() / "ReflectionUnity_0.gen.cpp"; }

        static std::string ReadFile(const fs::path& Path)
        {
            std::ifstream Stream(Path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>());
        }

        fs::path Binaries;
        fs::path Workspace;
    };

    TEST_F(ReflectorGenerator, AnUnclaimedSpecifierFailsTheRun)
    {
        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("error LRT1009: PROPERTY specifier 'FixtureTag' is not recognized")) << Result.Output;
    }

    TEST_F(ReflectorGenerator, AStructWithoutTheSPrefixFailsTheRun)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT()
struct FFixtureState
{
    GENERATED_BODY()

    PROPERTY()
    int Count = 0;
};
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("error LRT2004: Reflected struct 'FFixtureState' must be prefixed with 'S'. Rename it to 'SFixtureState'.")) << Result.Output;
    }

    TEST_F(ReflectorGenerator, AClassWithoutTheCPrefixFailsTheRunButAReflectedNameOverrideDoesNot)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT()
class SFixtureSystem
{
    GENERATED_BODY()
};

REFLECT(ReflectedName = "FFixtureTransform")
struct VFixtureTransform
{
    GENERATED_BODY()

    PROPERTY()
    int Count = 0;
};
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("error LRT2004: Reflected class 'SFixtureSystem' must be prefixed with 'C'. Rename it to 'CFixtureSystem'.")) << Result.Output;
        EXPECT_FALSE(Result.Says("VFixtureTransform' must be prefixed")) << Result.Output;
    }

    TEST_F(ReflectorGenerator, SyncOptionsFollowTheRulesCSharpHoldsThemTo)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

class CEntityScript {};

REFLECT(Component)
struct SFixtureHealth
{
    GENERATED_BODY()

    PROPERTY(Sync)
    float Plain = 0.0f;

    PROPERTY(Sync, Rate = 10)
    float Throttled = 0.0f;
};

REFLECT()
class CFixtureScript : public CEntityScript
{
    GENERATED_BODY()

public:

    PROPERTY(Sync = FromOwner, Change = OnGood, Validate = IsGood, Quantize = 0.25, Rate = 20)
    float Good = 0.0f;

    PROPERTY(Sync, Validate = IsGood)
    float NotFromOwner = 0.0f;

    PROPERTY(Sync = FromOwner, Validate = TakesInt)
    float WrongValidator = 0.0f;

    PROPERTY(Sync, Change = TakesInt)
    float WrongChange = 0.0f;

    PROPERTY(Sync, Quantize = 0.5)
    bool NotANumber = false;

    PROPERTY(Quantize = 1)
    float Unsynced = 0.0f;

    FUNCTION()
    void OnGood(float Old, float New) {}

    FUNCTION()
    bool IsGood(float Proposed) { return Proposed >= 0.0f; }

    FUNCTION()
    bool TakesInt(int Proposed) { return Proposed >= 0; }
};
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("Property 'Throttled' on 'SFixtureHealth' sets a Sync option on a struct field")) << Result.Output;
        EXPECT_TRUE(Result.Says("Property 'NotFromOwner' on 'CFixtureScript' names Validate without Sync = FromOwner")) << Result.Output;
        EXPECT_TRUE(Result.Says("Property 'WrongValidator' on 'CFixtureScript' names Validate function 'TakesInt'")) << Result.Output;
        EXPECT_TRUE(Result.Says("Property 'WrongChange' on 'CFixtureScript' names Change function 'TakesInt'")) << Result.Output;
        EXPECT_TRUE(Result.Says("Property 'NotANumber' on 'CFixtureScript' sets Quantize, which only a number can snap to")) << Result.Output;
        EXPECT_TRUE(Result.Says("Property 'Unsynced' on 'CFixtureScript' sets Quantize, Rate or Validate without Sync")) << Result.Output;
        EXPECT_FALSE(Result.Says("Property 'Good' on")) << Result.Output;
        EXPECT_FALSE(Result.Says("Property 'Plain' on")) << Result.Output;
    }

    TEST_F(ReflectorGenerator, EditorHooksFollowTheRulesCSharpHoldsThemTo)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

namespace Lumina { class FString {}; }

REFLECT()
class CPropertyCustomization
{
    GENERATED_BODY()
};

REFLECT()
class CFixtureDrawer : public CPropertyCustomization
{
    GENERATED_BODY()

public:

    PROPERTY()
    float Value = 0.0f;
};

REFLECT()
class CFixtureUnrelated
{
    GENERATED_BODY()

public:

    PROPERTY()
    float Value = 0.0f;
};

REFLECT()
struct SFixtureSettings
{
    GENERATED_BODY()

    PROPERTY(Customization = "CFixtureDrawer", EditValidate = "CheckFloat")
    float Good = 0.0f;

    PROPERTY(Customization = "CWrittenInCSharp")
    float Unknown = 0.0f;

    PROPERTY(Customization = "CFixtureDrawer")
    int WrongDrawer = 0;

    PROPERTY(Customization = "CFixtureUnrelated")
    float NoDrawer = 0.0f;

    PROPERTY(EditValidate = "CheckFloat")
    int WrongArgument = 0;

    PROPERTY(EditValidate = "SaysYes")
    float WrongAnswer = 0.0f;

    PROPERTY(EditValidate = "Missing")
    float NoCheck = 0.0f;

    FUNCTION()
    Lumina::FString CheckFloat(float Candidate) { return {}; }

    FUNCTION()
    bool SaysYes(float Candidate) { return true; }
};
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("error LRT1017: Property 'WrongDrawer' on 'SFixtureSettings' names customization 'CFixtureDrawer'")) << Result.Output;
        EXPECT_TRUE(Result.Says("error LRT1017: Property 'NoDrawer' on 'SFixtureSettings' names customization 'CFixtureUnrelated'")) << Result.Output;
        EXPECT_TRUE(Result.Says("error LRT1014: Property 'WrongArgument' on")) << Result.Output;
        EXPECT_TRUE(Result.Says("error LRT1014: Property 'WrongAnswer' on")) << Result.Output;
        EXPECT_TRUE(Result.Says("error LRT1014: Property 'NoCheck' on")) << Result.Output;
        EXPECT_FALSE(Result.Says("Property 'Good' on")) << Result.Output;
        EXPECT_FALSE(Result.Says("Property 'Unknown' on")) << Result.Output;
    }

    TEST_F(ReflectorGenerator, AMemberCSharpCannotCarryIsReportedUnlessItIsScriptHidden)
    {
        WriteFixture(R"cpp(#pragma once

#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT()
struct SFixtureDropped
{
    GENERATED_BODY()

    PROPERTY()
    float Carried = 0.0f;

    FUNCTION()
    void Fill(float* Value) {}

    FUNCTION(ScriptHidden)
    void FillQuietly(float* Value) {}

    FUNCTION()
    float Read(float Value) { return Value; }
};

REFLECT(NoCSharp)
struct SFixtureNative
{
    GENERATED_BODY()

    FUNCTION()
    void FillNative(float* Value) {}
};
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_EQ(Result.ExitCode, 0) << Result.Output;
        EXPECT_TRUE(Result.Says("warning LRT1018: 'SFixtureDropped::Fill' is missing from C#")) << Result.Output;
        EXPECT_FALSE(Result.Says("FillQuietly")) << Result.Output;
        EXPECT_FALSE(Result.Says("FillNative")) << Result.Output;
        EXPECT_FALSE(Result.Says("::Read'")) << Result.Output;
        EXPECT_FALSE(Result.Says("::Carried'")) << Result.Output;
    }

    TEST_F(ReflectorGenerator, PlainDataPassedByReferenceBecomesAnOutOrRefParameter)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT()
enum class EFixtureUnit : int
{
    Meters,
};

REFLECT()
struct SFixtureRange
{
    GENERATED_BODY()

    PROPERTY()
    float Low = 0.0f;

    FUNCTION()
    void GetRange(float& OutLow, bool& bInclusive, EFixtureUnit& OutUnit) const {}

    FUNCTION()
    bool Merge(SFixtureRange& Other, float Tolerance = 1e-4f) { return true; }
};
)cpp");

        const FRun Result = Run({}, {});

        ASSERT_EQ(Result.ExitCode, 0) << Result.Output;
        EXPECT_FALSE(Result.Says("LRT1018")) << Result.Output;
        const std::string Bindings = ReadFile(Workspace / "Intermediates" / "CSharpBindings" / "Fixture" / "FixtureTypes.generated.cs");
        EXPECT_NE(Bindings.find("GetRange(out float OutLow, ref bool bInclusive, out global::EFixtureUnit OutUnit);"), std::string::npos) << Bindings;
        EXPECT_NE(Bindings.find("Merge(ref global::SFixtureRange Other, float Tolerance = 1e-4f);"), std::string::npos) << Bindings;
    }

    TEST_F(ReflectorGenerator, ALoadedGeneratorClaimsItsSpecifierAndRunsOverTheModel)
    {
        const FRun Result = Run(FixtureLibrary(), "Report");

        ASSERT_EQ(Result.ExitCode, 0) << Result.Output;
        EXPECT_FALSE(Result.Says("LRT1009")) << Result.Output;
        EXPECT_EQ(ReadFile(FixtureReport()), "SFixtureThing.Tagged\n");
        EXPECT_FALSE(ReadFile(BuiltinShard()).empty());
    }

    TEST_F(ReflectorGenerator, ALibraryWithoutTheEntryPointsIsRefused)
    {
        const FRun Result = Run(Binaries / "libclang.dll", "Report");

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says(RulesFile().generic_string() + "(1,0): error LRT9006")) << Result.Output;
        EXPECT_TRUE(Result.Says("exports no LUMINA_REFLECTION_GENERATOR entry points")) << Result.Output;
    }

    TEST_F(ReflectorGenerator, ANamespaceFunctionIsGroupedUnderItsNamespace)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

namespace Lumina::Fixture
{
    FUNCTION()
    int AddInts(int A, int B);
}
)cpp");

        const FRun Result = Run({}, {});

        ASSERT_EQ(Result.ExitCode, 0) << Result.Output;
        const std::string Generated = ReadFile(GeneratedDir() / "FixtureTypes.generated.cpp");
        EXPECT_NE(Generated.find("Thunk_Fn_Lumina_Fixture_AddInts"), std::string::npos) << Generated;
        EXPECT_NE(Generated.find("\"Lumina::Fixture\""), std::string::npos) << Generated;
        EXPECT_NE(ReadFile(GeneratedDir() / "ReflectionModule.gen.cpp").find("GetFunctions_"), std::string::npos);
    }

    TEST_F(ReflectorGenerator, ANamespaceFunctionRefusesWhatOnlyAMemberCanBe)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

namespace Shallow
{
    FUNCTION()
    int TooShallow(int A);
}

namespace Lumina::Fixture
{
    FUNCTION(Button)
    int MemberOnly(int A);

    FUNCTION()
    int Twice(int A);

    FUNCTION()
    int Twice(float A);
}
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("error LRT1016: FUNCTION 'TooShallow' needs a named namespace at least two levels deep")) << Result.Output;
        EXPECT_TRUE(Result.Says("error LRT1016: FUNCTION(Button) only applies to a member function")) << Result.Output;
        EXPECT_TRUE(Result.Says("error LRT1016: FUNCTION 'Lumina::Fixture::Twice' is reflected twice")) << Result.Output;
    }

    TEST_F(ReflectorGenerator, ANamespaceCannotHoldBothFunctionsAndTypes)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

namespace Lumina::Fixture
{
    REFLECT()
    struct SFixtureHeld
    {
        GENERATED_BODY()

        PROPERTY()
        int Count = 0;
    };

    FUNCTION()
    int Clashes(int A);
}
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("error LRT1016: FUNCTION 'Lumina::Fixture::Clashes' sits in a namespace that also holds reflected types")) << Result.Output;
    }

    class ReflectorGeneratorFailure : public ReflectorGenerator, public ::testing::WithParamInterface<const char*>
    {
    };

    TEST_P(ReflectorGeneratorFailure, LeavesTheBuiltinOutputsWholeAndReportsAtTheRulesFile)
    {
        const FRun Failed = Run(FixtureLibrary(), GetParam(), "-generator-timeout=1");

        EXPECT_NE(Failed.ExitCode, 0);
        EXPECT_TRUE(Failed.Says(RulesFile().generic_string() + "(1,0): error LRT9006")) << Failed.Output;
        EXPECT_FALSE(fs::exists(FixtureReport()));
        const std::string ShardAfterFailure = ReadFile(BuiltinShard());

        ASSERT_EQ(Run(FixtureLibrary(), "Report").ExitCode, 0);
        EXPECT_EQ(ShardAfterFailure, ReadFile(BuiltinShard()));
    }

    INSTANTIATE_TEST_SUITE_P(Modes, ReflectorGeneratorFailure, ::testing::Values("Throw", "Error", "Crash", "Hang", "Clobber"));
}

#endif
