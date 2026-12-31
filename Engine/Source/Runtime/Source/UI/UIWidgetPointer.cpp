#include "UI/UIWidgetPointer.h"

#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "UI/UIScreen.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/VisibilityComponent.h"
#include "World/Entity/Components/WidgetComponent.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/Subsystems/CameraSubsystem.h"
#include "World/Subsystems/PhysicsSubsystem.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        // A page lies on whatever shows it, which must not count as something in the way.
        constexpr float kSurfaceSlack = 0.05f;

        // The quad as the renderer places it, with one step along Right and Down per width and height of the page.
        struct FWidgetPlane
        {
            FVector3 Corner;
            FVector3 Right;
            FVector3 Down;

            NODISCARD FVector3 At(FVector2 Share) const { return Corner + Right * Share.x + Down * Share.y; }
        };

        FWidgetPlane PlaneOf(CWorld& World, ECS::FEntity Entity, const SWidgetComponent& Widget)
        {
            const FMatrix4 Matrix = World.GetEntityTransform(Entity).GetMatrix();
            FVector3 Right(Matrix[0]);
            FVector3 Up(Matrix[1]);
            const FResolvedSceneView* View = World.GetResolvedView();
            if (Widget.bBillboard && View)
            {
                Right = View->ViewVolume.GetRightVector();
                Up = View->ViewVolume.GetUpVector();
            }
            FWidgetPlane Plane;
            Plane.Right = Right * Widget.WorldSize.x;
            Plane.Down = Up * -Widget.WorldSize.y;
            Plane.Corner = FVector3(Matrix[3]) - Plane.Right * 0.5f - Plane.Down * 0.5f;
            return Plane;
        }

        struct FPlaneHit
        {
            // Of the page's width and height, from its top left corner.
            FVector2 Share{ 0.0f, 0.0f };
            float    Distance = 0.0f;
        };

        // Nothing for a page seen from behind.
        TOptional<FPlaneHit> Meet(const FWidgetPlane& Plane, const FWidgetRay& Ray)
        {
            const FVector3 Away = Math::Cross(Plane.Down, Plane.Right);
            const float Along = Math::Dot(Ray.Direction, Away);
            if (Along <= 0.0f)
            {
                return {};
            }
            const float Distance = Math::Dot(Plane.Corner - Ray.Origin, Away) / Along;
            const FVector3 Offset = Ray.Origin + Ray.Direction * Distance - Plane.Corner;
            const FVector2 Share(Math::Dot(Offset, Plane.Right) / Math::Dot(Plane.Right, Plane.Right), Math::Dot(Offset, Plane.Down) / Math::Dot(Plane.Down, Plane.Down));
            return FPlaneHit{ Share, Distance };
        }

        TOptional<FWidgetRay> FindPlayerRay(CWorld& World, const FUIPageLock& Pages)
        {
            const FInputViewportRegistry& Registry = FInputViewportRegistry::Get();
            const FInputViewport* Viewport = Registry.FindViewportForWorld(&World);
            if (!Viewport || Viewport != Registry.GetActiveViewport() || !Registry.IsGameOwningInput())
            {
                return {};
            }
            const FInputContext& Input = Viewport->GetContext();
            SWorldRay Ray;
            if (Input.GetMouseMode() == EMouseMode::Captured)
            {
                Ray = World.GetCamera()->ViewportCenterRay();
            }
            else if (const FUIScreen* Front = Pages.FindScreen(&World); !Front || !Front->Context.IsUsingMouse())
            {
                Ray = World.GetCamera()->ScreenToWorldRay(FVector2(float(Input.GetMouseXRaw()), float(Input.GetMouseYRaw())));
            }
            return Ray.bValid ? FWidgetRay{ Ray.Origin, Ray.Direction } : TOptional<FWidgetRay>();
        }

        struct FWidgetHit
        {
            ECS::FEntity Entity = ECS::NullEntity;
            uint32       Screen = 0;
            FPlaneHit    Hit;
        };

        FWidgetHit FindWidget(CWorld& World, const FWidgetRay& Ray)
        {
            FWidgetHit Best;
            World.View<const SWidgetComponent, ECS::Without<SInheritedDisabledTag>, ECS::Without<SInheritedHiddenTag>>().ForEach([&](ECS::FEntity Entity, const SWidgetComponent& Widget)
            {
                if (!Widget.bInteractive || Widget.Runtime.Screen == 0)
                {
                    return;
                }
                const TOptional<FPlaneHit> Hit = Meet(PlaneOf(World, Entity, Widget), Ray);
                const bool bInside = Hit && Hit->Share.x >= 0.0f && Hit->Share.x <= 1.0f && Hit->Share.y >= 0.0f && Hit->Share.y <= 1.0f;
                if (bInside && Hit->Distance >= 0.0f && Hit->Distance <= Widget.InteractionDistance && (Best.Screen == 0 || Hit->Distance < Best.Hit.Distance))
                {
                    Best = { Entity, Widget.Runtime.Screen, *Hit };
                }
            });
            if (Best.Screen == 0)
            {
                return Best;
            }
            // The player's own body may stand between a camera behind it and the page.
            const CCameraSubsystem* Cameras = World.GetCamera();
            const ECS::FEntity Camera = Cameras ? Cameras->GetActiveCameraEntity() : ECS::FEntity(ECS::NullEntity);
            const ECS::FEntity Body = Camera != ECS::NullEntity ? World.GetRootEntity(Camera) : Camera;
            const FVector3 End = Ray.Origin + Ray.Direction * Math::Max(Best.Hit.Distance - kSurfaceSlack, 0.0f);
            CPhysicsSubsystem* Physics = World.GetPhysics();
            if (!Physics)
            {
                return Best;
            }
            // A camera of its own starts inside the body it looks out of.
            const SRayResult First = Physics->Raycast(Ray.Origin, End, Body);
            const ECS::FEntity Own = First.bHit && First.Distance <= 0.0f ? ECS::FEntity(First.Entity) : Body;
            return Physics->HasLineOfSight(Ray.Origin, End, Own, Best.Entity) ? Best : FWidgetHit();
        }

        FVector2 ToPage(const FUIContext& Page, FVector2 Share)
        {
            return Share * Page.Size;
        }
    }

    FUIScreen* FUIWidgetPointer::FindScreen(const FUIPageLock& Pages) const
    {
        return Pages.FindScreen(Screen);
    }

    FUIScreen* FUIWidgetPointer::FindTyping(const FUIPageLock& Pages) const
    {
        FUIScreen* Found = Pages.FindScreen(TypingScreen);
        return Found && Found->Context.FindCaret() ? Found : nullptr;
    }

    void FUIWidgetPointer::Leave()
    {
        const FUIPageLock Pages;
        if (FUIScreen* Left = FindScreen(Pages))
        {
            Left->Context.MouseLeave();
        }
        Widget = ECS::NullEntity;
        Screen = 0;
        Held = 0;
    }

    void FUIWidgetPointer::Follow(CWorld& World)
    {
        const FUIPageLock Pages;
        const TOptional<FWidgetRay> Ray = GivenRay ? GivenRay : FindPlayerRay(World, Pages);
        const SWidgetComponent* Holding = Held != 0 ? World.TryGetComponent<const SWidgetComponent>(Widget) : nullptr;
        if (Holding && Holding->Runtime.Screen == Screen && Ray)
        {
            // Off the edge as well, the way a mouse drags a slider past its end.
            const TOptional<FPlaneHit> Hit = Meet(PlaneOf(World, Widget, *Holding), *Ray);
            if (FUIScreen* Page = FindScreen(Pages); Page && Hit)
            {
                Page->Context.MouseMove(ToPage(Page->Context, Hit->Share), 0);
            }
            return;
        }

        const FWidgetHit Found = Ray ? FindWidget(World, *Ray) : FWidgetHit();
        if (Found.Screen != Screen)
        {
            Leave();
        }
        Widget = Found.Entity;
        Screen = Found.Screen;
        if (FUIScreen* Page = FindScreen(Pages))
        {
            Page->Context.MouseMove(ToPage(Page->Context, Found.Hit.Share), 0);
        }
    }

    bool FUIWidgetPointer::Button(int32 Button, bool bDown, uint8 Modifiers)
    {
        const FUIPageLock Pages;
        if (bDown)
        {
            PressedElsewhere();
        }
        FUIScreen* Page = FindScreen(Pages);
        const uint32 Bit = 1u << uint32(Button);
        if (!Page || (!bDown && (Held & Bit) == 0))
        {
            return false;
        }
        const bool bUsed = Page->Context.IsOverTarget() || !bDown;
        Held = bDown ? Held | Bit : Held & ~Bit;
        const ECS::FEntity Pressed = Widget;
        const uint32 PressedScreen = Screen;
        Page->Context.MouseButton(Button, bDown, Modifiers);
        // Listeners may have closed the page.
        Page = Pages.FindScreen(PressedScreen);
        if (Page && Page->Context.FindCaret())
        {
            TypingWidget = Pressed;
            TypingScreen = PressedScreen;
        }
        return bUsed;
    }

    bool FUIWidgetPointer::Wheel(FVector2 Lines, uint8 Modifiers)
    {
        const FUIPageLock Pages;
        FUIScreen* Page = FindScreen(Pages);
        return Page && Page->Context.MouseWheel(Lines, Modifiers);
    }

    void FUIWidgetPointer::PressedElsewhere()
    {
        if (TypingScreen != Screen)
        {
            StopTyping();
        }
    }

    void FUIWidgetPointer::StopTyping()
    {
        const FUIPageLock Pages;
        if (FUIScreen* Page = Pages.FindScreen(TypingScreen))
        {
            if (FUIElement* Focused = Page->Context.GetFocused())
            {
                Page->Context.Blur(*Focused);
            }
        }
        TypingScreen = 0;
        TypingWidget = ECS::NullEntity;
    }

    TOptional<FVector4> FUIWidgetPointer::FindCaret(CWorld& World) const
    {
        const FUIPageLock Pages;
        const FUIScreen* Page = FindTyping(Pages);
        const SWidgetComponent* Shown = Page ? World.TryGetComponent<const SWidgetComponent>(TypingWidget) : nullptr;
        if (!Shown)
        {
            return {};
        }
        const FVector4 Caret = *Page->Context.FindCaret();
        const FWidgetPlane Plane = PlaneOf(World, TypingWidget, *Shown);
        const FVector2 Corner = World.GetCamera()->WorldToScreen(Plane.At(FVector2(Caret.x, Caret.y) / Page->Context.Size)).Position;
        const FVector2 Opposite = World.GetCamera()->WorldToScreen(Plane.At(FVector2(Caret.x + Caret.z, Caret.y + Caret.w) / Page->Context.Size)).Position;
        return FVector4(Corner.x, Corner.y, Opposite.x - Corner.x, Opposite.y - Corner.y);
    }
}
