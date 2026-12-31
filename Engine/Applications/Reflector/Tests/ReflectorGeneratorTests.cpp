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

    TEST_F(ReflectorGenerator, AMisspelledNetworkOptionFailsTheRun)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

class CEntityScript {};

REFLECT(Component, Replicated = Twice)
struct SFixtureTwice
{
    GENERATED_BODY()

    PROPERTY()
    float Value = 0.0f;
};

REFLECT(Component, Replicated = Once)
struct SFixtureOnce
{
    GENERATED_BODY()

    PROPERTY(Sync = OwnerOnly)
    float Mine = 0.0f;

    PROPERTY(Sync = SkipOwner)
    float Theirs = 0.0f;

    PROPERTY(Sync = Once)
    float Settled = 0.0f;
};

REFLECT()
class CFixtureScript : public CEntityScript
{
    GENERATED_BODY()

public:

    PROPERTY(Sync = FromOwners)
    float Misspelled = 0.0f;

    PROPERTY(Sync = Once)
    float NeedsNoMark = 0.0f;

    FUNCTION(Rpc = Server)
    virtual void ToServer() {}

    FUNCTION(Rpc = Host, NetFlags = Unreliable | Anyone)
    virtual void FromAnyone() {}

    FUNCTION(Rpc = Host, NetFlags = Unreliable | AnyCaller)
    virtual void Right() {}

    FUNCTION(NetFlags = Unreliable)
    void NotRemote() {}
};
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("Property 'Misspelled' on 'CFixtureScript' has Sync = FromOwners")) << Result.Output;
        EXPECT_TRUE(Result.Says("Property 'NeedsNoMark' on 'CFixtureScript' has Sync = Once")) << Result.Output;
        EXPECT_TRUE(Result.Says("'SFixtureTwice' has Replicated = Twice")) << Result.Output;
        EXPECT_FALSE(Result.Says("SFixtureOnce'")) << Result.Output;
        EXPECT_TRUE(Result.Says("RPC 'ToServer' has Rpc = Server")) << Result.Output;
        EXPECT_TRUE(Result.Says("RPC 'FromAnyone' has NetFlags = Unreliable")) << Result.Output;
        EXPECT_TRUE(Result.Says("Function 'NotRemote' sets NetFlags without Rpc")) << Result.Output;
        EXPECT_FALSE(Result.Says("RPC 'Right'")) << Result.Output;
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

    TEST_F(ReflectorGenerator, AFieldOfATypeWithoutCSharpStaysOutAndAnEmbeddedComponentIsReachedByRef)
    {
        WriteFixture(R"cpp(#pragma once

#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT(NoCSharp)
struct SFixtureNative
{
    GENERATED_BODY()

    PROPERTY()
    int Count = 0;
};

REFLECT(Component)
struct SFixtureInner
{
    GENERATED_BODY()

    PROPERTY()
    float Carried = 0.0f;
};

REFLECT(Event)
struct SFixtureMessage
{
    GENERATED_BODY()

    PROPERTY()
    SFixtureNative Hidden;

    PROPERTY()
    float Shown = 0.0f;
};

REFLECT(Component)
struct SFixtureOuter
{
    GENERATED_BODY()

    PROPERTY()
    SFixtureInner Inner;
};
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_EQ(Result.ExitCode, 0) << Result.Output;
        const std::string Bindings = ReadFile(Workspace / "Intermediates" / "CSharpBindings" / "Fixture" / "FixtureTypes.generated.cs");
        EXPECT_NE(Bindings.find("Shown"), std::string::npos) << Bindings;
        EXPECT_EQ(Bindings.find("SFixtureNative"), std::string::npos) << Bindings;
        EXPECT_NE(Bindings.find("public ref global::SFixtureInner Inner => ref "), std::string::npos) << Bindings;
        EXPECT_EQ(Bindings.find("new global::SFixtureInner("), std::string::npos) << Bindings;
    }

    // A property may take any name, so the helpers of the read-only view keep to names none would.
    TEST_F(ReflectorGenerator, AReadOnlyViewKeepsItsHelpersOutOfTheWayOfItsProperties)
    {
        WriteFixture(R"cpp(#pragma once

#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT(Component)
struct SFixturePlace
{
    GENERATED_BODY()

    PROPERTY()
    float At = 0.0f;

    PROPERTY()
    int Owner = 0;

    FUNCTION()
    float Read() const { return At; }
};
)cpp");

        const FRun Result = Run({}, {});
        ASSERT_EQ(Result.ExitCode, 0) << Result.Output;

        const std::string Bindings = ReadFile(Workspace / "Intermediates" / "CSharpBindings" / "Fixture" / "FixtureTypes.generated.cs");
        const size_t View = Bindings.find("public readonly struct ReadOnly");
        ASSERT_NE(View, std::string::npos) << Bindings;
        const std::string ReadOnly = Bindings.substr(View);
        EXPECT_NE(ReadOnly.find("float At => ref __At<float>("), std::string::npos) << ReadOnly;
        EXPECT_NE(ReadOnly.find("int Owner => ref __At<int>("), std::string::npos) << ReadOnly;
        EXPECT_NE(ReadOnly.find("SFixturePlace __Owner =>"), std::string::npos) << ReadOnly;
        EXPECT_EQ(ReadOnly.find(" At<"), std::string::npos) << ReadOnly;
    }

    TEST_F(ReflectorGenerator, AHelperStepsAsideForAPropertyOfItsName)
    {
        WriteFixture(R"cpp(#pragma once

#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT()
struct SFixtureClash
{
    GENERATED_BODY()

    PROPERTY()
    int Handle = 0;

    PROPERTY()
    int Self = 0;

    PROPERTY()
    int IsValid = 0;

    PROPERTY()
    int NativeName = 0;

    FUNCTION()
    int GetRef() const { return Self; }

    int Unreflected = 0;
};

REFLECT(Component)
struct SFixtureClashPlace
{
    GENERATED_BODY()

    PROPERTY()
    int NativeName = 0;
};

REFLECT()
struct SFixturePlain
{
    GENERATED_BODY()

    PROPERTY()
    int Value = 0;

    int Unreflected = 0;
};
)cpp");

        const FRun Result = Run({}, {});
        ASSERT_EQ(Result.ExitCode, 0) << Result.Output;

        const std::string Bindings = ReadFile(Workspace / "Intermediates" / "CSharpBindings" / "Fixture" / "FixtureTypes.generated.cs");
        const size_t Place = Bindings.find("partial struct SFixtureClashPlace");
        const size_t Plain = Bindings.find("partial struct SFixturePlain");
        ASSERT_NE(Place, std::string::npos) << Bindings;
        ASSERT_NE(Plain, std::string::npos) << Bindings;

        const std::string Clash = Bindings.substr(0, Place);
        EXPECT_EQ(Clash.find("IntPtr Handle"), std::string::npos) << Clash;
        EXPECT_EQ(Clash.find("IntPtr Self"), std::string::npos) << Clash;
        EXPECT_EQ(Clash.find("bool IsValid"), std::string::npos) << Clash;
        EXPECT_NE(Clash.find("NativeRef global::LuminaSharp.INativeStruct.Ref =>"), std::string::npos) << Clash;
        EXPECT_NE(Clash.find("static string global::LuminaSharp.INativeStruct<SFixtureClash>.NativeName =>"), std::string::npos) << Clash;
        EXPECT_NE(Bindings.find("static string global::LuminaSharp.IComponent<SFixtureClashPlace>.NativeName =>"), std::string::npos) << Bindings;

        const std::string Untouched = Bindings.substr(Plain);
        EXPECT_NE(Untouched.find("public global::LuminaSharp.NativeRef Ref =>"), std::string::npos) << Untouched;
        EXPECT_NE(Untouched.find("public static string NativeName =>"), std::string::npos) << Untouched;
        EXPECT_NE(Untouched.find("public bool IsValid =>"), std::string::npos) << Untouched;
    }

    TEST_F(ReflectorGenerator, BindingsOfAModuleLeftOutStayUntilTheirFormatIsOld)
    {
        WriteFixture(R"cpp(#pragma once

#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT()
struct SFixtureKept
{
    GENERATED_BODY()

    PROPERTY()
    int Value = 0;
};
)cpp");
        ASSERT_EQ(Run({}, {}).ExitCode, 0);

        const std::filesystem::path Root = Workspace / "Intermediates" / "CSharpBindings";
        const std::filesystem::path Stamp = Root / "Absent" / "Absent.Layout.generated.cs";
        const std::filesystem::path Binding = Root / "Absent" / "FixtureTypes.generated.cs";
        std::filesystem::copy(Root / "Fixture", Root / "Absent");
        std::filesystem::rename(Root / "Absent" / "Fixture.Layout.generated.cs", Stamp);

        ASSERT_EQ(Run({}, {}).ExitCode, 0);
        EXPECT_TRUE(std::filesystem::exists(Binding));

        std::ofstream(Stamp, std::ios::binary) << "// Generated by Lumina Reflection Tool - DO NOT EDIT.\n";
        ASSERT_EQ(Run({}, {}).ExitCode, 0);
        EXPECT_FALSE(std::filesystem::exists(Binding));
        EXPECT_FALSE(std::filesystem::exists(Stamp));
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

    TEST_F(ReflectorGenerator, ADefaultCSharpCannotDeclareIsPassedByAShorterOverload)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

namespace Lumina
{
    struct FTransform {};
    namespace ECS
    {
        struct FEntity { unsigned Value = 0; };
        inline constexpr FEntity NullEntity{};
    }
}

REFLECT()
struct SFixtureSpawner
{
    GENERATED_BODY()

    FUNCTION()
    void Fire(float Speed, float Damage = 1.0f, Lumina::ECS::FEntity Owner = Lumina::ECS::NullEntity) {}

    FUNCTION()
    void Aim(float Speed, float Damage = 1.0f) {}
};
)cpp");

        const FRun Result = Run({}, {});

        ASSERT_EQ(Result.ExitCode, 0) << Result.Output;
        const std::string Bindings = ReadFile(Workspace / "Intermediates" / "CSharpBindings" / "Fixture" / "FixtureTypes.generated.cs");
        EXPECT_NE(Bindings.find("Fire(float Speed, float Damage, global::LuminaSharp.FEntity Owner);"), std::string::npos) << Bindings;
        EXPECT_NE(Bindings.find("Fire(float Speed, float Damage = 1.0f) => Fire(Speed, Damage, global::LuminaSharp.FEntity.Null);"), std::string::npos) << Bindings;
        EXPECT_EQ(Bindings.find(") => Aim("), std::string::npos) << "C# declares every default of this one itself";
    }

    TEST_F(ReflectorGenerator, AListOfStringsComesBackAsAnArrayThroughOneJoinedString)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

using int32 = int;

namespace Lumina
{
    class FString {};
    class FName {};
    template<typename T> class TVector {};
}

namespace Lumina::Fixture
{
    FUNCTION()
    void GetSlotNames(int32 User, TVector<FString>& OutNames);
}

REFLECT(Component)
struct SFixtureSockets
{
    GENERATED_BODY()

    PROPERTY()
    float Scale = 1.0f;

    FUNCTION()
    Lumina::TVector<Lumina::FString> GetErrors() const { return {}; }

    FUNCTION()
    void SetErrors(const Lumina::FString& Error) {}

    FUNCTION()
    Lumina::TVector<Lumina::FName> FindSockets(int32 Kind) const { return {}; }
};
)cpp");

        const FRun Result = Run({}, {});

        ASSERT_EQ(Result.ExitCode, 0) << Result.Output;
        EXPECT_FALSE(Result.Says("LRT1018")) << Result.Output;
        const std::string Bindings = ReadFile(Workspace / "Intermediates" / "CSharpBindings" / "Fixture" / "FixtureTypes.generated.cs");
        EXPECT_NE(Bindings.find("private static partial string __joined_GetSlotNames(int User);"), std::string::npos) << Bindings;
        EXPECT_NE(Bindings.find("public static string[] GetSlotNames(int User) => __joined_GetSlotNames(User).Split('\\0')[..^1];"), std::string::npos) << Bindings;
        EXPECT_NE(Bindings.find("public string[] Errors => GetErrors();"), std::string::npos) << Bindings;
        EXPECT_NE(Bindings.find("public partial void SetErrors(string Error);"), std::string::npos) << "a setter of one element is no pair for a list";
        EXPECT_NE(Bindings.find("public partial global::Lumina.FName[] FindSockets(int Kind);"), std::string::npos) << Bindings;
        EXPECT_NE(ReadFile(GeneratedDir() / "FixtureTypes.generated.cpp").find("ReturnStringToCaller(__all, Buffer, Capacity)"), std::string::npos);
    }

    TEST_F(ReflectorGenerator, AReturnedSpanIsCopiedBeforeTheCallEndsAndHasNoFrame)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

using int32 = int;

namespace Lumina
{
    template<typename T> class TStrongObjectPtr {};
    template<typename T, typename TSize = int32> class TSpan {};
}

REFLECT()
class CFixtureHeld
{
    GENERATED_BODY()
};

REFLECT()
struct SFixtureWeights
{
    GENERATED_BODY()

    FUNCTION()
    Lumina::TSpan<const float> ReadWeights(int32 Row) const { return {}; }

    FUNCTION()
    Lumina::TSpan<const Lumina::TStrongObjectPtr<CFixtureHeld>> ReadHeld() const { return {}; }
};
)cpp");

        const FRun Result = Run({}, {});

        ASSERT_EQ(Result.ExitCode, 0) << Result.Output;
        EXPECT_FALSE(Result.Says("::ReadWeights'")) << Result.Output;
        EXPECT_TRUE(Result.Says("warning LRT1018: 'SFixtureWeights::ReadHeld' is missing from C#")) << Result.Output;
        const std::string Bindings = ReadFile(Workspace / "Intermediates" / "CSharpBindings" / "Fixture" / "FixtureTypes.generated.cs");
        EXPECT_NE(Bindings.find("public partial float[] ReadWeights(int Row);"), std::string::npos) << Bindings;
        const std::string Generated = ReadFile(GeneratedDir() / "FixtureTypes.generated.cpp");
        EXPECT_NE(Generated.find("return [&](const auto& __vec) {"), std::string::npos) << Generated;
        EXPECT_NE(Generated.find("Call_ReadWeights(Self, A0));"), std::string::npos) << Generated;
        EXPECT_EQ(Generated.find("ReadWeights_Parms"), std::string::npos) << Generated;
    }

    TEST_F(ReflectorGenerator, AFunctionMarkedTwiceInATypeFailsTheRun)
    {
        WriteFixture(R"cpp(#pragma once
#include "ReflectionMacros.h"
#include "fixturetypes.generated.h"

REFLECT()
struct SFixtureOverloads
{
    GENERATED_BODY()

    FUNCTION()
    void Twice(int A) {}

    FUNCTION()
    void Twice(float A) {}

    FUNCTION()
    void Once(int A) {}

    void Once(float A) {}
};
)cpp");

        const FRun Result = Run({}, {});

        EXPECT_NE(Result.ExitCode, 0);
        EXPECT_TRUE(Result.Says("error LRT1019: FUNCTION 'SFixtureOverloads::Twice' is reflected twice")) << Result.Output;
        EXPECT_FALSE(Result.Says("SFixtureOverloads::Once")) << Result.Output;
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
