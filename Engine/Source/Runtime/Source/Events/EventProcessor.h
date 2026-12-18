#pragma once

#include "Containers/Vector.h"
#include "Events/Event.h"

namespace Lumina
{
    /** Higher = runs first; first handler returning true stops propagation. */
    enum class EInputLayer : int32
    {
        EditorShortcuts = 1500,

        // An open console or developer overlay, which takes the keyboard and mouse ahead of the game.
        DevOverlay   = 1200,
        // The game in the active viewport, which keeps every key one of its input actions listens to.
        Viewport     = 1000,
        // The console's toggle key, reached only by keys the game left alone.
        Console      = 900,
        EditorChrome = 500,
        Default      = 0,
    };

    class IEventHandler
    {
    public:
        virtual ~IEventHandler() = default;

        virtual bool OnEvent(FEvent& Event) { return false; }
    };

    class FEventProcessor
    {
    public:

        RUNTIME_API void RegisterEventHandler(IEventHandler* InHandler, int32 Priority = (int32)EInputLayer::Default);
        RUNTIME_API void UnregisterEventHandler(IEventHandler* InHandler);

        RUNTIME_API void Clear();

        template<typename TEvent, typename... Args>
        requires(std::is_base_of_v<FEvent, TEvent> && std::is_constructible_v<TEvent, Args&&...>)
        void Dispatch(Args&&... InArgs)
        {
            TEvent Event(std::forward<Args>(InArgs)...);
            DispatchEvent(Event);
        }

    private:

        struct FEntry
        {
            IEventHandler* Handler;
            int32          Priority;
        };

        RUNTIME_API void DispatchEvent(FEvent& Event);

        TVector<FEntry> EventHandlers;

        // Index the active DispatchEvent call is on, kept valid by Register/Unregister; kIndexNone when idle.
        int32 DispatchCursor = Constants::kIndexNone;
    };
}
