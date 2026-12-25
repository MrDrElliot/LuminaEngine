#include <gtest/gtest.h>

#include "ImGuiTestHarness.h"
#include "imgui_internal.h"
#include "ScriptableEditorTestTypes.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"

using namespace Lumina;

namespace
{
    struct FStubCustomization : IPropertyTypeCustomization
    {
        EPropertyChangeOp DrawProperty(const TSharedPtr<FPropertyHandle>&, const FPropertyDrawArgs&) override { return EPropertyChangeOp::None; }
        void UpdatePropertyValue(const TSharedPtr<FPropertyHandle>&) override {}
        void HandleExternalUpdate(const TSharedPtr<FPropertyHandle>&) override {}
    };

    struct FCustomizationFixture
    {
        FCustomizationFixture()
        {
            RegisterPendingTypes();
            SCustomizedTestOwner::StaticStruct();
            SCustomizedTestValue::StaticStruct();
        }

        FProperty* Property(const char* Name) const { return SCustomizedTestOwner::StaticStruct()->GetProperty(Name); }

        void Bind(const char* Name)
        {
            Handle = MakeShared<FPropertyHandle>(&Owner, Property(Name));
            Customization = Registry.FindForProperty(*Property(Name));
        }

        EPropertyChangeOp Draw(bool bReadOnly = false)
        {
            FImGuiTestHarness::BeginFrame();
            EPropertyChangeOp Op = EPropertyChangeOp::None;
            bPanelSurvived = false;
            if (ImGui::BeginTabBar("panel tabs"))
            {
                if (ImGui::BeginTable("panel", 2))
                {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(1);

                    const ImGuiContext& Context = *ImGui::GetCurrentContext();
                    const ImGuiID PanelTable = Context.CurrentTable->ID;
                    const ImGuiID PanelTabBar = Context.CurrentTabBar->ID;
                    Op = Customization->UpdateAndDraw(Handle, FPropertyDrawArgs{ bReadOnly });

                    bPanelSurvived = Context.CurrentTable != nullptr && Context.CurrentTable->ID == PanelTable
                        && Context.CurrentTabBar != nullptr && Context.CurrentTabBar->ID == PanelTabBar;
                    if (bPanelSurvived)
                    {
                        ImGui::TableNextRow();
                        ImGui::EndTable();
                    }
                }
                if (bPanelSurvived)
                {
                    ImGui::EndTabBar();
                }
            }
            FImGuiTestHarness::EndFrame();
            EXPECT_TRUE(bPanelSurvived) << "the panel's own table and tab bar must still be open after the value is drawn";
            return Op;
        }

        FImGuiTestHarness                       Harness;
        FPropertyCustomizationRegistry          Registry;
        SCustomizedTestOwner                    Owner;
        TSharedPtr<FPropertyHandle>             Handle;
        TSharedPtr<IPropertyTypeCustomization>  Customization;
        bool                                    bPanelSurvived = false;
    };
}

TEST(PropertyCustomizationObject, AnEditReachesThePropertyOnlyWhenThePanelCommitsIt)
{
    FCustomizationFixture Fixture;
    Fixture.Bind("Speed");
    ASSERT_NE(Fixture.Customization, nullptr);
    EXPECT_TRUE(Fixture.Customization->FillsRow());

    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::Started);
    EXPECT_EQ(Fixture.Owner.Speed, 3.0f) << "the undo snapshot is taken after the draw, so the draw must not have written yet";

    Fixture.Customization->UpdatePropertyValue(Fixture.Handle);
    EXPECT_EQ(Fixture.Owner.Speed, 10.0f);
    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::Finished);
    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::None);
}

TEST(PropertyCustomizationObject, AReadOnlyValueKeepsWhatItHas)
{
    FCustomizationFixture Fixture;
    Fixture.Bind("Speed");
    EXPECT_EQ(Fixture.Draw(true), EPropertyChangeOp::None);
    EXPECT_EQ(Fixture.Owner.Speed, 3.0f);
}

TEST(PropertyCustomizationObject, AClassForAnotherTypeIsNeverHandedTheValue)
{
    FCustomizationFixture Fixture;
    EXPECT_EQ(Fixture.Registry.FindForProperty(*Fixture.Property("Misspelled")), nullptr);
    EXPECT_EQ(Fixture.Registry.FindForProperty(*Fixture.Property("Plain")), nullptr);
    EXPECT_NE(Fixture.Registry.FindForProperty(*Fixture.Property("Sequence")), nullptr);
    EXPECT_EQ(ObjectCustomization::FindValueFor(*CRaiseToTenTestCustomization::StaticClass(), *Fixture.Property("Samples")), nullptr);
    EXPECT_EQ(ObjectCustomization::FindValueFor(*CSequenceTestCustomization::StaticClass(), *Fixture.Property("AnyObject")), nullptr) << "a slot for any object could hold something that is no sequence";
}

TEST(PropertyCustomizationObject, AListIsDrawnAsOneValue)
{
    FCustomizationFixture Fixture;
    Fixture.Bind("Samples");
    ASSERT_NE(Fixture.Customization, nullptr);

    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::Started);
    EXPECT_TRUE(Fixture.Owner.Samples.IsEmpty());
    Fixture.Customization->UpdatePropertyValue(Fixture.Handle);
    EXPECT_EQ(Fixture.Owner.Samples, (TVector<float>{ 1.0f }));
}

TEST(PropertyCustomizationObject, AFaultStopsItAndDropsTheEdit)
{
    FCustomizationFixture Fixture;
    Fixture.Bind("Fragile");
    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::None);
    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::None);
    EXPECT_EQ(Fixture.Owner.Fragile, 3.0f);
}

TEST(PropertyCustomizationObject, WhatADrawLeavesOpenIsClosedForIt)
{
    FCustomizationFixture Fixture;
    Fixture.Bind("Untidy");
    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::Started);
    Fixture.Customization->UpdatePropertyValue(Fixture.Handle);
    EXPECT_EQ(Fixture.Owner.Untidy, 5.0f);
}

TEST(PropertyCustomizationObject, AClassCanCoverEveryValueOfAStructAheadOfANativeOne)
{
    FCustomizationFixture Fixture;
    const CStruct& Type = *SCustomizedTestValue::StaticStruct();
    bool bNativeAsked = false;
    Fixture.Registry.RegisterPropertyCustomization(Type.GetName(), [&bNativeAsked]() -> TSharedPtr<IPropertyTypeCustomization>
    {
        bNativeAsked = true;
        return MakeShared<FStubCustomization>();
    });

    Fixture.Bind("Whole");
    ASSERT_NE(Fixture.Customization, nullptr);
    EXPECT_FALSE(bNativeAsked);
    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::Started);
    Fixture.Customization->UpdatePropertyValue(Fixture.Handle);
    EXPECT_EQ(Fixture.Owner.Whole.Count, 7);
}

TEST(PropertyCustomizationObject, AWholeStructGetsBackOnlyWhatWasEdited)
{
    FCustomizationFixture Fixture;
    SCustomizedTestValue Value;
    Fixture.Handle = MakeShared<FPropertyHandle>(&Value, nullptr);
    Fixture.Customization = Fixture.Registry.FindForType(*SCustomizedTestValue::StaticStruct());
    ASSERT_NE(Fixture.Customization, nullptr);

    EXPECT_EQ(Fixture.Draw(), EPropertyChangeOp::Started);
    Value.Runtime = 42;
    Fixture.Customization->UpdatePropertyValue(Fixture.Handle);
    EXPECT_EQ(Value.Count, 7);
    EXPECT_EQ(Value.Runtime, 42) << "state no property shows must survive the edit";
}
