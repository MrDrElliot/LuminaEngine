#pragma once

#include "Containers/HashTable.h"
#include "UI/Core/UIDrawList.h"
#include "UI/Core/UIPlacement.h"

namespace Lumina
{
    class FUIContext;

    // Paints whatever changed on a surface and gathers all of it into one draw list.
    class FUIRecorder
    {
    public:

        void Record(FUIContext& Context, FUIDrawList& Out);

        // Pixels the picture has for each one of the page, which letters and drawings are made for.
        float Detail = 1.0f;

    private:

        // Quads of one element, in the order everything is drawn.
        struct FItem
        {
            FUIElement* Element = nullptr;
            uint32      Place = 0;
            // Within the element's own quads.
            uint32      From = 0;
            uint32      Count = 0;
            uint32      First = 0;
            uint32      FirstExtra = 0;
        };

        // Something that happens between two items.
        struct FStep
        {
            EUICommand  Kind = EUICommand::Draw;
            FUIElement* Element = nullptr;
            int32       ItemsBefore = 0;
            uint32      Clip = 0;
        };

        void Gather(FUIContext& Context, FUIDrawList& Out);
        void GatherStack(FUIElement& Element, FUIDrawList& Out);
        void GatherElement(FUIElement& Element, FUIDrawList& Out);
        NODISCARD bool IsInSight(const FUIElement& Element, const FUIDrawList& Out) const;
        // False for something flattened to a line, which nothing can be seen of.
        bool FindTransform(const FUITransformState* State, FUIDrawList& Out, uint32& OutIndex);
        void AddMask(const FUIClipMask& Mask, FUIDrawList& Out);
        uint32 AddBackdropClip(FUIElement& Element, uint32 Outer, FUIDrawList& Out);
        void Paint(FUIContext& Context);
        void MakeCommands(FUIDrawList& Out);
        void Copy(FUIDrawList& Out);
        // The same as long as the item looks the same in the same place.
        NODISCARD static uint64 HashItem(const FItem& Item, const FUIDrawList& Out);
        static void HashClip(uint64& Hash, uint32 Clip, const FUIDrawList& Out);

        TVector<FItem>                               Items;
        TVector<FStep>                               Steps;
        TVector<FUIElement*>                         Unpainted;
        THashMap<const FUITransformState*, uint32>   Transforms;
        const FUITransformState*                     LastTransform = nullptr;
        uint32                                       LastTransformIndex = 0;
        // Where the clip areas of the page being gathered start in the list.
        uint32                                       FirstClip = 0;
    };
}
