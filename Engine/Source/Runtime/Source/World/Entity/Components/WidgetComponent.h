#pragma once

#include "Core/Math/Math.h"
#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Templates/LuminaTemplate.h"
#include "UI/UIDocumentRef.h"
#include "UI/UIPages.h"
#include "Renderer/RHITexture.h"
#include "Renderer/RenderLayers.h"
#include "WidgetComponent.generated.h"

namespace Lumina
{
    // What a widget shows right now, which a copy starts without.
    struct FWidgetRuntime
    {
        // The UI manager's, zero until the widget is first shown.
        uint32               Screen = 0;
        FUILoadedPage        Page;
        RHI::FManagedTexture Target;
        // Of Target, which is as large as the page looks on screen rather than as it is laid out.
        FUIntVector2         BuiltSize{0, 0};
        float                Detail = 1.0f;
        // Where shaders find Target.
        int32                ResourceID = -1;
        // Whether a camera could see it last frame.
        bool                 bVisible = true;

        FWidgetRuntime() = default;
        ~FWidgetRuntime() = default;
        FWidgetRuntime(const FWidgetRuntime&) {}
        FWidgetRuntime& operator=(const FWidgetRuntime&) { return *this; }
        FWidgetRuntime(FWidgetRuntime&& Other) noexcept { *this = Move(Other); }
        FWidgetRuntime& operator=(FWidgetRuntime&& Other) noexcept
        {
            Screen = std::exchange(Other.Screen, 0);
            Page = std::exchange(Other.Page, {});
            Target = std::exchange(Other.Target, {});
            BuiltSize = Other.BuiltSize;
            Detail = Other.Detail;
            ResourceID = std::exchange(Other.ResourceID, -1);
            bVisible = Other.bVisible;
            return *this;
        }
    };

    // Shows a page on a quad in the world, with the components beside it that bind anything as its data models.
    REFLECT(Component, Replicated, Category = "UI")
    struct RUNTIME_API SWidgetComponent
    {
        GENERATED_BODY()

        /** The page to show, such as "/Game/UI/MyWidget.rml". Nothing is drawn without one. */
        PROPERTY(Editable, Category = "Widget")
        SUIDocumentRef DocumentPath;

        /** Pixels the page is laid out in. It is drawn as finely as it looks on screen, whatever this is. */
        PROPERTY(Editable, Category = "Widget")
        int32 DrawWidth = 512;

        PROPERTY(Editable, Category = "Widget")
        int32 DrawHeight = 512;

        /** Physical quad size in world units. */
        PROPERTY(Editable, Category = "Widget")
        FVector2 WorldSize = FVector2(1.0f, 1.0f);

        /** When true the quad always faces the camera; otherwise it uses the entity's orientation. */
        PROPERTY(Editable, Category = "Widget")
        bool bBillboard = true;

        /** RGBA tint multiplied with the widget color. */
        PROPERTY(Editable, Color, Category = "Widget")
        FVector4 Tint = FVector4(1.0f);

        // Fades the page into fog with everything around it. Off for a page that has to be read from anywhere.
        PROPERTY(Editable, Category = "Rendering")
        bool bReceivesFog = true;

        // Drawn by any camera whose CullMask shares one of these layers.
        PROPERTY(Editable, Category = "Rendering")
        SRenderLayerMask RenderLayers;

        /** Lets a player point at the page and press what is on it, with the mouse or from the middle of the view while the mouse is captured. */
        PROPERTY(Editable, Category = "Interaction")
        bool bInteractive = false;

        /** How far from the camera the page can still be pointed at, in meters. */
        PROPERTY(Editable, Category = "Interaction")
        float InteractionDistance = 3.0f;

        FWidgetRuntime Runtime;
    };
}
