#include <gtest/gtest.h>

#include "Core/Object/ObjectBase.h"
#include "Core/Object/ObjectCore.h"
#include "Events/Event.h"
#include "Input/InputActionMap.h"
#include "Input/InputContext.h"
#include "Paths/Paths.h"
#include "Scripting/DotNet/DotNetHost.h"

using namespace Lumina;

class FManagedInputTest : public ::testing::Test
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
        RegisterPendingTypes();
        FInputActionMap::Get().SetPlayerSettings(SPlayerInputSettings());
    }

    void TearDown() override
    {
        FInputActionMap::Get().SetDefinitions({});
    }
};

TEST_F(FManagedInputTest, AScriptDefinesActionsAndAMappingContext)
{
    using FHookFn = int32(*)();
    const FHookFn Define = (FHookFn)DotNet::ResolveManagedExport("Test_InputDefine");
    const FHookFn Remove = (FHookFn)DotNet::ResolveManagedExport("Test_InputRemove");
    ASSERT_NE(Define, nullptr);
    ASSERT_NE(Remove, nullptr);
    ASSERT_EQ(Define(), 0);

    const FInputActionMap& Map = FInputActionMap::Get();
    const SInputAction* Dash = Map.FindAction(FName("Test.Script.Dash"));
    ASSERT_NE(Dash, nullptr);
    EXPECT_FLOAT_EQ(Dash->BufferTime, 0.25f);
    ASSERT_EQ(Dash->Bindings.Num(), 2);

    // The script's constructors restate the native defaults, so they are held to them here.
    const SInputActionBinding Native(SKey(Lumina::EKey::F, true));
    EXPECT_TRUE(Dash->Bindings[0].Key == Native.Key);
    EXPECT_EQ(Dash->Bindings[0].Scale, Native.Scale);
    EXPECT_EQ(Dash->Bindings[0].Source, Native.Source);
    EXPECT_EQ(Dash->Bindings[0].Channel, Native.Channel);
    EXPECT_EQ(Dash->Bindings[0].DeadZone, Native.DeadZone);
    EXPECT_EQ(Dash->Bindings[0].ResponseExponent, Native.ResponseExponent);
    EXPECT_TRUE(Dash->Bindings[1].Key == SKey(Lumina::EGamepadButton::FaceBottom));

    const SInputAction* Look = Map.FindAction(FName("Test.Script.Look"));
    ASSERT_NE(Look, nullptr);
    ASSERT_EQ(Look->Bindings.Num(), 2);
    EXPECT_TRUE(Look->Bindings[0].Key == SKey());

    FInputContext Context;
    Context.PushInputLayer(FName("Test.Script.Menu"));
    FKeyPressedEvent Control(Lumina::EKey::LeftControl, false, false, false, false);
    FKeyPressedEvent Press(Lumina::EKey::F, false, false, false, false);
    FMouseMovedEvent Move(0.0f, 0.0f, 10.0f, 4.0f);
    Context.OnEvent(Control);
    Context.OnEvent(Press);
    Context.OnEvent(Move);
    Map.UpdateContext(Context, 0.125f);
    EXPECT_FALSE(Map.GetActionState(SInputActionHandle(FName("Test.Script.Dash")), Context).IsDown()) << "the script's layer does not list it";
    EXPECT_FLOAT_EQ(Map.GetActionState(SInputActionHandle(FName("Test.Script.Look")), Context).X, 5.0f);
    EXPECT_FLOAT_EQ(Map.GetActionState(SInputActionHandle(FName("Test.Script.Look")), Context).Y, -2.0f);

    Context.ClearInputLayers();
    Map.UpdateContext(Context, 0.125f);
    EXPECT_TRUE(Map.GetActionState(SInputActionHandle(FName("Test.Script.Dash")), Context).IsPressed());

    ASSERT_EQ(Remove(), 0);
    EXPECT_EQ(Map.FindAction(FName("Test.Script.Dash")), nullptr);
}
