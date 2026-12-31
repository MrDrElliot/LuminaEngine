#pragma once

#include "UI/Core/UIControl.h"

namespace Lumina
{
    // A control that holds a value the user can change, kept in its value attribute.
    class FUIFormControl : public FUIControl
    {
    public:

        using FUIControl::FUIControl;

        void Begin() override;
        void OnAttribute(FName Name) override;

        NODISCARD bool HasValue() const override { return true; }
        NODISCARD FString GetValue() const override;
        void SetValue(FStringView Value) override;
        // A key the control uses must not reach the page around it as well.
        NODISCARD bool ActsFirst(EUIEvent Event) const override { return Event == EUIEvent::KeyDown || Event == EUIEvent::TextInput; }

    protected:

        NODISCARD bool IsDisabled() const { return Element.HasPseudo(EUIPseudo::Disabled); }
        // Tells listeners and bound variables about a value the user picked.
        void SendChange(FStringView Value, bool bLineBreak = false);
        // Presses the submit button of the form around the control, if there is one.
        void SubmitForm();
    };

    // The rail, the handle and the two arrows that scrollbars and sliders are made of.
    struct FUITrack
    {
        FUIElement& Owner;
        bool        bVertical = false;
        FUIElement* Rail = nullptr;
        FUIElement* Handle = nullptr;
        FUIElement* Arrows[2] = {};

        FUITrack(FUIElement& InOwner, bool bInVertical) : Owner(InOwner), bVertical(bInVertical) {}

        void Create();
        // Shares Length out between the rail and the arrows, inside of a box with that content.
        void Arrange(FVector2 Content, float Length);

        // Holding an arrow down asks for one step, and for more of them after a while.
        NODISCARD float Press(const FUIElementEvent& Event);
        // How many steps are due, negative towards the start.
        NODISCARD int32 Repeat();

        static float Along(FVector2 Value, bool bVertical) { return bVertical ? Value.y : Value.x; }
        NODISCARD float Along(FVector2 Value) const { return Along(Value, bVertical); }
        NODISCARD FVector2 OnAxis(float Length, float Across) const { return bVertical ? FVector2(Across, Length) : FVector2(Length, Across); }
        void SetAlong(FVector2& Value, float Length) const { (bVertical ? Value.y : Value.x) = Length; }
        NODISCARD float EdgesAlong(const FUIBox& Box) const { return bVertical ? Box.FrameY() + Box.MarginY() : Box.FrameX() + Box.MarginX(); }

    private:

        float  Held = 0.0f;
        double NextRepeat = 0.0;
    };

    namespace UIFormControls
    {
        NODISCARD TUniquePtr<FUIControl> MakeInput(FUIElement& Element);
        NODISCARD TUniquePtr<FUIControl> MakeButton(FUIElement& Element);
        NODISCARD TUniquePtr<FUIControl> MakeTextField(FUIElement& Element);
        NODISCARD TUniquePtr<FUIControl> MakeSelect(FUIElement& Element);
        NODISCARD TUniquePtr<FUIControl> MakePrompt(FUIElement& Element);
    }
}
