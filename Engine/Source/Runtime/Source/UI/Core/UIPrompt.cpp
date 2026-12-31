#include "UI/Core/UIFormControl.h"

#include "Containers/String.h"
#include "Input/InputQuery.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        constexpr FStringView kPadCap = "pad:";
        constexpr FStringView kMouseCap = "mouse:";

        [[nodiscard]] FName FindButtonPicture(const FUIResources& Resources, FStringView Cap, EGamepadFamily Family)
        {
            if (!Resources.FindButton)
            {
                return FName();
            }
            if (Cap.StartsWith(kMouseCap))
            {
                return Resources.FindButton("Mouse/" + FString(Cap.RightChop(kMouseCap.Len())));
            }
            const FString Button(Cap.RightChop(kPadCap.Len()));
            const FName Own = Family == EGamepadFamily::PlayStation ? Resources.FindButton("PlayStation/" + Button)
                : Family == EGamepadFamily::Switch ? Resources.FindButton("Switch/" + Button) : FName();
            return Own.IsNone() ? Resources.FindButton("Gamepad/" + Button) : Own;
        }

        // The keys or the buttons that do something, on whatever the player holds.
        class FPrompt final : public FUIControl
        {
        public:

            using FUIControl::FUIControl;

            void OnAttribute(FName Name) override
            {
                const FUINames& Names = Element.Context.Resources.Names;
                if (Name == Names.Action || Name == Names.Show || Name == Names.Key || Name == Names.Pad)
                {
                    bStale = true;
                    Element.Context.RequestUpdate();
                }
            }

            void Tick() override
            {
                const FUIDevice& Now = Element.Context.GetDevice();
                if (!bStale && Now == Device)
                {
                    return;
                }
                bStale = false;
                const bool bOtherPictures = Now.Family != Device.Family;
                Device = Now;
                if (FString Wanted = FindCaps(); Wanted != Caps || bOtherPictures)
                {
                    Caps = Move(Wanted);
                    ShowCaps();
                }
            }

        private:

            FString FindCaps() const
            {
                const FUINames& Names = Element.Context.Resources.Names;
                if (const FString* Show = Element.FindAttribute(Names.Show))
                {
                    return *Show;
                }
                if (const FString* Action = Element.FindAttribute(Names.Action))
                {
                    return Input::GetActionCaps(SInputActionHandle{ FName(*Action) }, Device.bGamepad);
                }
                const FStringView Button = Device.bGamepad ? Element.Attribute(Names.Pad) : FStringView();
                return Button.IsEmpty() ? FString(Element.Attribute(Names.Key)) : FString(kPadCap) + FString(Button);
            }

            void ShowCaps()
            {
                const FUINames& Names = Element.Context.Resources.Names;
                Element.RemoveChildren();
                StringUtils::ForEachPart(Caps, '+', [&](FStringView Cap)
                {
                    const bool bButton = Cap.StartsWith(kPadCap) || Cap.StartsWith(kMouseCap);
                    if (const FName Picture = bButton ? FindButtonPicture(Element.Context.Resources, Cap, Device.Family) : FName(); !Picture.IsNone())
                    {
                        Element.Context.CreateChild(Element, Names.Image)->SetAttribute(Names.Src, Picture.ToString());
                    }
                    else if (!Cap.IsEmpty())
                    {
                        Element.Context.CreateChild(Element, Names.Cap)->SetInnerText(bButton ? Cap.RightChop(Cap.Find(':') + 1) : Cap);
                    }
                    return true;
                });
                // The plus key itself.
                if (Caps == "+")
                {
                    Element.Context.CreateChild(Element, Names.Cap)->SetInnerText(Caps);
                }
            }

            FUIDevice Device;
            FString   Caps;
            bool      bStale = true;
        };
    }

    TUniquePtr<FUIControl> UIFormControls::MakePrompt(FUIElement& Element)
    {
        return MakeUnique<FPrompt>(Element);
    }
}
