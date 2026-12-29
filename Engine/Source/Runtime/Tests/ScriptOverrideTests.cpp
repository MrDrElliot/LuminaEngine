#include "ScriptTestUtil.h"

#include "Core/Object/Cast.h"
#include "Core/Reflection/PropertyValidation.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Networking/NetBackend.h"
#include "Scripting/EntityScript.h"

namespace LuminaScriptOverrideTests
{
    using namespace Lumina;

    constexpr const char* kSource = R"(
        using Lumina;
        using LuminaSharp;

        [Reflect]
        public partial class EditorSideProbe : CEntityScript
        {
            [Property(Required)] public string Title = "";
            [Property] public int Presses;
            [Property] public float Edited;

            [Function(Button = "Press Me")] public void Press() { ++Presses; }

            public override void OnEditorUpdate(float DeltaTime) { Edited += DeltaTime; }

            public override string GetSetupWarning()
                => Presses == 0 ? "Press the button, caf\u00e9 owner." : Presses == 1 ? base.GetSetupWarning() : null!;
        }

        [Reflect]
        public partial class AddressProbe : CNetBackend
        {
            public override bool ShouldCreate() => false;
            public override string GetClientAddress(uint Connection) => $"10.0.0.{Connection}:7777?name=Ann";
        }
    )";

    class FScriptOverrideTest : public ScriptTest::FScriptSourceTest
    {
    protected:

        template<typename T>
        static TStrongObjectPtr<T> Make(const char* ClassName)
        {
            CClass* Class = FindObject<CClass>(FName(ClassName));
            return Class != nullptr ? TStrongObjectPtr<T>(Cast<T>(NewObject(Class, nullptr, NAME_None, FGuid::New(), OF_Transient).Get())) : nullptr;
        }
    };

    TEST_F(FScriptOverrideTest, AScriptWorksInTheEditorAndSaysWhatIsWrongWithIt)
    {
        ASSERT_TRUE(LoadScripts(kSource)) << "the test script compiles";
        {
            const TStrongObjectPtr<CEntityScript> Script = Make<CEntityScript>("EditorSideProbe");
            ASSERT_NE(Script.Get(), nullptr);
            CClass* Class = Script->GetClass();
            EXPECT_STREQ(*Class->MakeDisplayName(), "EditorSideProbe") << "only a prefix is dropped from a name";
            EXPECT_STREQ(*CEntityScript::StaticClass()->MakeDisplayName(), "EntityScript");
            EXPECT_EQ(Script->GetSetupWarning(), "Press the button, caf\xc3\xa9 owner.");

            const FFunction* Press = Class->FindFunction(FName("Press"));
            ASSERT_NE(Press, nullptr);
            EXPECT_TRUE(Press->HasMetadata("Button"));
            EXPECT_TRUE(Class->GetProperty(FName("Title"))->HasEditorFlag(EPropertyEditorFlags::Required));

            FFunctionFrame(*Press).Invoke(Script.Get());
            EXPECT_TRUE(Script->GetSetupWarning().IsEmpty()) << "calling the base reaches the C++ default";
            FFunctionFrame(*Press).Invoke(Script.Get());
            EXPECT_TRUE(Script->GetSetupWarning().IsEmpty()) << "a script that answers null has nothing to say";

            Script->OnEditorUpdate(0.5f);
            Script->OnEditorUpdate(0.25f);
            EXPECT_FLOAT_EQ(*Class->GetProperty(FName("Edited"))->GetValuePtr<float>(Script.Get()), 0.75f);
        }
    }

    TEST_F(FScriptOverrideTest, ANetworkBackendSaysWhereItsClientsCameFrom)
    {
        ASSERT_TRUE(LoadScripts(kSource)) << "the test script compiles";
        const TStrongObjectPtr<CNetBackend> Backend = Make<CNetBackend>("AddressProbe");
        ASSERT_NE(Backend.Get(), nullptr);
        EXPECT_EQ(Backend->GetClientAddress(4), "10.0.0.4:7777?name=Ann");
    }
}
