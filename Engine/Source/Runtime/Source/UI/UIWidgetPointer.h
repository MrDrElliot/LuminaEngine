#pragma once

#include "Core/Math/Math.h"
#include "Core/Templates/Optional.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
    class CWorld;
    class FUIPageLock;
    struct FUIScreen;
    struct SWidgetComponent;

    struct FWidgetRay
    {
        FVector3 Origin{ 0.0f, 0.0f, 0.0f };
        FVector3 Direction{ 0.0f, 0.0f, 1.0f };
    };

    // The quad a widget shows its page on, with one step along Right and Down per width and height of the page.
    struct FWidgetPlane
    {
        struct FHit
        {
            // Of the page's width and height, from its top left corner.
            FVector2 Share{ 0.0f, 0.0f };
            float    Distance = 0.0f;
        };

        FVector3 Corner;
        FVector3 Right;
        FVector3 Down;

        // The way the renderer places it.
        NODISCARD static FWidgetPlane Of(CWorld& World, ECS::FEntity Entity, const SWidgetComponent& Widget);
        NODISCARD FVector3 At(FVector2 Share) const { return Corner + Right * Share.x + Down * Share.y; }
        // Nothing for a page seen from behind.
        NODISCARD TOptional<FHit> Meet(const FWidgetRay& Ray) const;
    };

    // What the player points at among the pages on widgets in a world, and what they press and type there.
    class FUIWidgetPointer
    {
    public:

        // Once a frame, since the view or the widget may move while the mouse does not.
        void Follow(CWorld& World);

        // Points along this until it is empty again, instead of with the mouse or the middle of the view.
        void SetRay(const TOptional<FWidgetRay>& NewRay) { GivenRay = NewRay; }

        // Each returns whether the page pointed at has anything to do with it.
        bool Button(int32 Button, bool bDown, uint8 Modifiers);
        bool Wheel(FVector2 Lines, uint8 Modifiers);

        // Stops typing on a widget that is not pointed at.
        void PressedElsewhere();
        void StopTyping();

        NODISCARD ECS::FEntity GetWidget() const { return Widget; }
        NODISCARD uint32 GetScreen() const { return Screen; }
        // Null while no page is pointed at.
        NODISCARD FUIScreen* FindScreen(const FUIPageLock& Pages) const;
        // The page with the field somebody types in, or null.
        NODISCARD FUIScreen* FindTyping(const FUIPageLock& Pages) const;
        // Where that field types next, in pixels of the viewport.
        NODISCARD TOptional<FVector4> FindCaret(CWorld& World) const;

    private:

        void Leave();

        TOptional<FWidgetRay> GivenRay;
        ECS::FEntity          Widget = ECS::NullEntity;
        uint32                Screen = 0;
        ECS::FEntity          TypingWidget = ECS::NullEntity;
        uint32                TypingScreen = 0;
        // One bit per button. A page keeps the pointer for as long as one is down.
        uint32                Held = 0;
    };
}
