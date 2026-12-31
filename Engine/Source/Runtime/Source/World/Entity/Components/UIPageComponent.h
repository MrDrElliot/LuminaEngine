#pragma once

#include "Core/Object/ObjectMacros.h"
#include "UI/UIDocumentRef.h"
#include "UI/UITypes.h"
#include "World/ECS/Entity.h"
#include "UIPageComponent.generated.h"

namespace Lumina
{
    // Shows a page in front of the world. Every component beside it with PROPERTY(Bind) values or FUNCTION(Bind) commands is a data model the page can name.
    REFLECT(Component, Category = "UI")
    struct RUNTIME_API SUIPageComponent
    {
        GENERATED_BODY()

        /** The page to show. Without one it is the UIDocument that a data model on the entity declares. */
        PROPERTY(Editable, Category = "UI")
        SUIDocumentRef Document;

        /** Whether the page can be seen. It stays loaded while it cannot. */
        PROPERTY(Editable, Category = "UI")
        bool bShown = true;

        /** Frees the cursor and gives the page the focus while it is shown, for menus. Off leaves the game's input alone, for a HUD. */
        PROPERTY(Editable, Category = "UI")
        bool bInteractive = false;
    };

    // Sent each time an entity's page or widget was loaded, also after its file changed, when elements found before are gone.
    REFLECT(Event)
    struct RUNTIME_API SUIPageLoadedEvent
    {
        GENERATED_BODY()

        PROPERTY()
        ECS::FEntity Entity;

        PROPERTY()
        SUIDocument Document;
    };
}
