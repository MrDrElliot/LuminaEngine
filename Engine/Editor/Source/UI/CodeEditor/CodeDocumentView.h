#pragma once

#include "Containers/Function.h"
#include "Containers/String.h"
#include "Memory/SmartPtr.h"
#include "imgui.h"

namespace Lumina
{
    class FCodeEditor;

    // A second surface over one open code document, such as a graph that writes the text. It lives while the document stays open.
    class ICodeDocumentView
    {
    public:

        virtual ~ICodeDocumentView() = default;

        // What the workspace's view switch calls this surface.
        virtual FStringView GetLabel() const = 0;

        // Editor holds the document's text, which the view may read and replace.
        virtual void Draw(FCodeEditor& Editor, const ImVec2& Size) = 0;

        // Draws on the workspace toolbar's line while the document is the active one.
        virtual void DrawToolbar(FCodeEditor& Editor) {}
    };

    // Returns null for a file the view does not apply to.
    using FCodeDocumentViewFactory = TFunction<TUniquePtr<ICodeDocumentView>(FStringView VirtualPath)>;
}
