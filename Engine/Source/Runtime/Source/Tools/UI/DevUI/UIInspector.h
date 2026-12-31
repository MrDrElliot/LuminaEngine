#pragma once

#include "Containers/String.h"
#include "Core/Math/Vector/VectorTypes.h"

namespace Lumina
{
    class CWorld;
    class FUIContext;
    class FUIModel;
    struct FUIElement;
    struct FUIPathStep;
    struct FUIScreen;

    // Shows the pages of a world as a tree, with the rules, boxes, models and events behind every element.
    class FUIInspector
    {
    public:

        // Min and Size are the rectangle the world's picture fills. Shows nothing unless the console variable UI.Inspect is on.
        void Draw(const FVector2& Min, const FVector2& Size, const CWorld* World);

    private:

        void DrawElements(FUIContext& Context);
        void DrawTree(FUIElement& Element);
        void DrawRules(const FUIElement& Element);
        void DrawBox(const FUIElement& Element);
        void DrawValues(const FUIElement& Element);
        void DrawModels(FUIContext& Context);
        void DrawModelValue(const FUIModel& Model, int32 Variable, TVector<FUIPathStep>& Path, FStringView Name);
        void DrawEvents(FUIContext& Context);
        void Outline(const FUIElement& Element, const FUIContext& Context, const FVector2& Min, const FVector2& Size, const FVector4& Covered) const;

        static constexpr int32 kFilterCapacity = 64;

        // Handles, since pages come and go between two frames.
        uint64 Chosen = 0;
        uint64 Pointed = 0;
        char   Filter[kFilterCapacity] = {};
        bool   bPicking = false;
        // Opens the tree down to the chosen element once.
        bool   bReveal = false;
    };
}
