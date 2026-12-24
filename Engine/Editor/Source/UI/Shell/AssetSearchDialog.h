#pragma once

namespace Lumina
{
    class IEditorToolContext;
}

namespace Lumina
{
    // A filterable list of every asset, loose file and script, where Enter opens the one picked.
    void ShowAssetSearch(IEditorToolContext& Context);
}
