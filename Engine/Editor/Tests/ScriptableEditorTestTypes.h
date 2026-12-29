#pragma once

#include "Assets/AssetTypes/Sequence/Sequence.h"
#include "Assets/AssetValidator.h"
#include "Assets/PackageStep.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomizationObject.h"
#include "imgui.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/World.h"

#include "ScriptableEditorTestTypes.generated.h"

namespace Lumina
{
    REFLECT(NoCSharp)
    struct SCustomizedTestValue
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        float Amount = 0.0f;

        PROPERTY(Editable)
        int32 Count = 0;

        int32 Runtime = 0;
    };

    REFLECT(NoCSharp)
    struct SCustomizedTestOwner
    {
        GENERATED_BODY()

        PROPERTY(Editable, Customization = "CRaiseToTenTestCustomization")
        float Speed = 3.0f;

        PROPERTY(Editable, Customization = "CNoSuchTestCustomization")
        float Misspelled = 3.0f;

        PROPERTY(Editable, Customization = "CGrowListTestCustomization")
        TVector<float> Samples;

        PROPERTY(Editable, Customization = "CSequenceTestCustomization")
        TStrongObjectPtr<CSequence> Sequence;

        PROPERTY(Editable)
        TStrongObjectPtr<CObject> AnyObject;

        PROPERTY(Editable, Customization = "CFaultyTestCustomization")
        float Fragile = 3.0f;

        PROPERTY(Editable, Customization = "CUnbalancedTestCustomization")
        float Untidy = 3.0f;

        PROPERTY(Editable)
        SCustomizedTestValue Whole;

        PROPERTY(Editable)
        float Plain = 3.0f;
    };

    // Edits on its own whenever the value is below ten, so a test needs no mouse.
    REFLECT(NoCSharp)
    class CRaiseToTenTestCustomization : public CPropertyCustomization
    {
        GENERATED_BODY()

    public:

        PROPERTY()
        float Value = 0.0f;

        void Draw() override
        {
            ImGui::TextUnformatted("raise");
            Value = Value < 10.0f ? 10.0f : Value;
        }

        bool FillsRow() override { return true; }
    };

    REFLECT(NoCSharp)
    class CGrowListTestCustomization : public CPropertyCustomization
    {
        GENERATED_BODY()

    public:

        PROPERTY()
        TVector<float> Value;

        void Draw() override
        {
            if (Value.IsEmpty())
            {
                Value.Add(1.0f);
            }
        }
    };

    REFLECT(NoCSharp)
    class CSequenceTestCustomization : public CPropertyCustomization
    {
        GENERATED_BODY()

    public:

        PROPERTY()
        TStrongObjectPtr<CSequence> Value;
    };

    REFLECT(NoCSharp)
    class CFaultyTestCustomization : public CPropertyCustomization
    {
        GENERATED_BODY()

    public:

        PROPERTY()
        float Value = 0.0f;

        void Draw() override
        {
            Value = 99.0f;
            SetFault("It broke.");
        }
    };

    // Leaves tables, a tab bar, a group and a child window open, as a script that returned early would.
    REFLECT(NoCSharp)
    class CUnbalancedTestCustomization : public CPropertyCustomization
    {
        GENERATED_BODY()

    public:

        PROPERTY()
        float Value = 0.0f;

        void Draw() override
        {
            ImGui::PushID("left open");
            ImGui::BeginGroup();
            ImGui::BeginTabBar("open tabs");
            ImGui::BeginTable("open table", 2);
            ImGui::TableNextColumn();
            ImGui::BeginChild("open child", ImVec2(50.0f, 50.0f));
            ImGui::BeginTable("open table in the child", 2);
            Value = 5.0f;
        }
    };

    REFLECT(NoCSharp)
    class CWholeValueTestCustomization : public CPropertyCustomization
    {
        GENERATED_BODY()

    public:

        PROPERTY()
        SCustomizedTestValue Value;

        void Draw() override { Value.Count = 7; }

        // Answers only on an instance, as a C# override does.
        bool CustomizesType() override { return !HasAnyFlag(OF_DefaultObject); }
    };

    REFLECT(NoCSharp)
    class CSequenceTestValidator : public CAssetValidator
    {
        GENERATED_BODY()

    public:

        PROPERTY()
        TStrongObjectPtr<CSequence> Asset;

        void Validate() override
        {
            if (Asset->FrameRate == 13)
            {
                AddError("Thirteen frames a second is unlucky.");
                AddWarning("Pick another rate.");
            }
        }
    };

    // Says nothing about what it checks, so it must never run.
    REFLECT(NoCSharp)
    class CAimlessTestValidator : public CAssetValidator
    {
        GENERATED_BODY()

    public:

        void Validate() override { AddError("The aimless validator ran."); }
    };

    // A script class before and after a reload changed its shape, for a tool that has one open.
    REFLECT(NoCSharp)
    class CReshapedTestBefore : public CObject
    {
        GENERATED_BODY()

    public:

        PROPERTY(Editable)
        float Removed = 1.0f;

        PROPERTY(Editable)
        float Kept = 2.0f;
    };

    REFLECT(NoCSharp)
    class CReshapedTestAfter : public CObject
    {
        GENERATED_BODY()

    public:

        PROPERTY(Editable)
        float Added = 3.0f;

        PROPERTY(Editable)
        float Kept = 2.0f;
    };

    // Ships every sequence at twice its frame rate, and only while a test has turned it on.
    REFLECT(NoCSharp)
    class CDoublingTestPackageStep : public CPackageStep
    {
        GENERATED_BODY()

    public:

        PROPERTY()
        TStrongObjectPtr<CSequence> Asset;

        bool ShouldCreate() override { return bCreate; }

        void OnBeforeCook() override
        {
            AddAsset("/PackageStepTests/Clip", {});
            AddAsset("/PackageStepTests/Snow/", "Winter");
            AddFile("C:/Notes.txt", "/Extras/Notes.txt");
            AddWarning("Only a test.");
        }

        void OnCookAsset() override { Asset->FrameRate *= 2; }
        void OnPackaged() override { AddError("the upload failed"); }

        bool bCreate = false;
    };

    REFLECT(NoCSharp)
    struct SButtonTestValue
    {
        GENERATED_BODY()

        PROPERTY(Editable)
        int32 Presses = 0;

        PROPERTY(Editable, Required)
        FString Title;

        FUNCTION(Button = "Press Me")
        void Press() { ++Presses; }

        // Takes an argument, so no button can call it.
        FUNCTION(Button)
        void Add(int32 Count) { Presses += Count; }
    };

    // Works on the level it is placed in, which an editor world has to lend it.
    REFLECT(NoCSharp)
    class CEditorSideTestScript : public CEntityScript
    {
        GENERATED_BODY()

    public:

        PROPERTY(Editable, Required)
        TStrongObjectPtr<CObject> Goal;

        FUNCTION(Button)
        void Generate()
        {
            GetWorld()->ConstructEntity("Generated");
            GetWorld()->GetEntityRegistry().EmplaceOrReplace<SPointLightComponent>(GetOwningEntity());
        }

        void OnEditorUpdate(float DeltaTime) override { Updates += GetWorld() != nullptr ? 1 : 0; }

        FString GetSetupWarning() override
        {
            return GetWorld()->GetEntityRegistry().HasAny<SPointLightComponent>(GetOwningEntity()) ? FString() : FString("Nothing generated yet.\nPress Generate.");
        }

        int32 Updates = 0;
    };
}
