#pragma once

#include "Assets/AssetManager/AssetManager.h"
#include "Containers/String.h"
#include "GUID/GUID.h"
#include "imgui.h"
#include "ThumbnailManager.h"

namespace Lumina
{
    class CClass;
    class CObject;
    struct FAssetData;

    // The one preview tile actions run at a time, owned by the tool drawing the tiles and stopped when that tool goes.
    class EDITOR_API FAssetTilePreviewSlot
    {
    public:

        ~FAssetTilePreviewSlot() { Stop(); }

        // Replaces whatever ran before, and starts once Tick sees the asset loaded.
        void Request(const FAssetTileAction& InAction, const FAssetData& InAsset);
        void Stop();

        // Called every frame the tiles draw, since a hidden drawer or background tab still ticks.
        void MarkShown() { bShown = true; }

        // Also stops a preview that ended, whose asset was deleted or renamed, or whose tiles went undrawn since the last Tick.
        void Tick();

        NODISCARD bool IsActiveFor(const FGuid& InAsset) const { return Asset.IsValid() && Asset == InAsset; }

    private:

        void Advance();

        FAssetTileAction  Action;
        FAssetHandle      Load;
        FGuid             Asset;
        FFixedString      AssetPath;
        FAssetTilePreview Preview;
        bool              bShown = false;
    };

    namespace AssetTilePainters
    {
        // Also registers the matching FThumbnailManager painters, so call it after the thumbnail manager exists.
        void RegisterBuiltin();
    }
}
