#pragma once

#include "Core/Math/Math.h"
#include "Containers/String.h"
#include "Core/Object/ObjectMacros.h"
#include "Core/Templates/LuminaTemplate.h"
#include "UI/UIDocumentRef.h"
#include "Renderer/RHITexture.h"
#include "Renderer/RenderLayers.h"
#include "WidgetComponent.generated.h"

namespace Lumina
{
    // What a widget shows right now, which a copy starts without.
    struct FWidgetRuntime
    {
        // The UI manager's screen and page, both zero until the widget is first shown.
        uint32               Screen = 0;
        uint64               Document = 0;
        RHI::FManagedTexture Target;
        FUIntVector2         BuiltSize{0, 0};
        FString              LoadedPath;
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
            Document = std::exchange(Other.Document, 0);
            Target = std::exchange(Other.Target, {});
            BuiltSize = Other.BuiltSize;
            LoadedPath = Move(Other.LoadedPath);
            ResourceID = std::exchange(Other.ResourceID, -1);
            bVisible = Other.bVisible;
            return *this;
        }
    };

    // Shows a page on a quad in the world.
    REFLECT(Component, Replicated, Category = "UI")
    struct RUNTIME_API SWidgetComponent
    {
        GENERATED_BODY()

        /** The page to show, such as "/Game/UI/MyWidget.rml". Nothing is drawn without one. */
        PROPERTY(Editable, Category = "Widget")
        SUIDocumentRef DocumentPath;

        /** Offscreen render-target resolution the document is laid out at (pixels). */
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

        // Drawn by any camera whose CullMask shares one of these layers.
        PROPERTY(Editable, Category = "Rendering")
        SRenderLayerMask RenderLayers;

        FWidgetRuntime Runtime;
    };
}
