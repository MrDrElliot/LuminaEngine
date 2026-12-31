#pragma once

#include "Containers/HashTable.h"
#include "Containers/RingBuffer.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Threading/Mutex.h"
#include "Platform/Time/PlatformTime.h"

namespace Lumina
{
    struct FUIDrawList;
    struct FUIElement;
    struct FUIElementEvent;

    // The steps a change takes until it can be drawn.
    enum class EUIStep : uint8 { Models, Style, Layout, Placement, Gather, Paint, Build, Count };

    // What is done again for a single element.
    enum class EUIWork : uint8 { Style, Layout, Paint, Count };

    enum class EUIChange : uint8 { Attribute, Class, State, Property, Text, Added, Removed, Scrolled, Animated, Surface, Data };

    // What a surface spent its time on and what made it do so, kept only while a tool is watching.
    class RUNTIME_API FUITrace
    {
    public:

        // Something that made the pages be worked out again.
        struct FCause
        {
            uint64    Element = 0;
            EUIChange Kind = EUIChange::Attribute;
            int32     Times = 1;
            FString   What;
            FString   Where;
        };

        struct FUpdate
        {
            double          Time = 0.0;
            // Whether anything on screen looks different after it.
            bool            bDrawn = false;
            // In milliseconds. The whole also has listeners, controls and animation in it.
            float           Steps[int32(EUIStep::Count)] = {};
            float           Whole = 0.0f;
            int32           Work[int32(EUIWork::Count)] = {};
            int32           NumQuads = 0;
            int32           NumDraws = 0;
            int32           NumLayers = 0;
            TVector<FCause> Causes;
            int32           NumOtherCauses = 0;
        };

        // Everything one element cost since watching began.
        struct FCost
        {
            FString Where;
            float   Milliseconds[int32(EUIWork::Count)] = {};
            int32   Times[int32(EUIWork::Count)] = {};
            double  LastAt[int32(EUIWork::Count)] = {};

            NODISCARD float Sum() const { return Milliseconds[0] + Milliseconds[1] + Milliseconds[2]; }
        };

        struct FEvent
        {
            uint64  Serial = 0;
            double  Time = 0.0;
            uint64  Target = 0;
            // Events of the same kind on the same element in a row.
            int32   Times = 1;
            // How many listeners the last of them reached.
            int32   NumHeard = 0;
            bool    bStopped = false;
            FString What;
            FString Where;
        };

        FUITrace();

        void Changed(const FUIElement& Element, EUIChange Kind, FStringView What = {});
        void Took(EUIStep Step, uint64 Cycles);
        // Cycles is without what elements inside of it took.
        void Worked(const FUIElement& Element, EUIWork Work, uint64 Cycles);
        void DataChanged(FStringView Variable, int32 NumPlaces);
        // Ends one update, where null stands for one that changed nothing on screen.
        void Finish(double Time, const FUIDrawList* Drawn, float Milliseconds);

        // Returns what to report back once the event has gone everywhere.
        uint64 Sent(const FUIElement& Target, const FUIElementEvent& Event, double Time);
        void Heard(uint64 Serial, int32 NumListeners, bool bStopped);

        // Oldest first.
        NODISCARD const TRingBuffer<FUpdate>& GetUpdates() const { return Updates; }
        NODISCARD const THashMap<uint64, FCost>& GetCosts() const { return Costs; }
        NODISCARD TSpan<const FEvent> GetEvents() const { return Events; }
        // Both since watching began.
        NODISCARD uint64 GetNumUpdates() const { return NumUpdates; }
        NODISCARD uint64 GetNumDrawn() const { return NumDrawn; }
        void ForgetWork();
        void ForgetEvents() { Events.Reset(); }

        bool bKeepsEvents = true;

    private:

        // Pages are worked out side by side.
        FMutex                  Lock;
        FUpdate                 Current;
        TRingBuffer<FUpdate>    Updates;
        THashMap<uint64, FCost> Costs;
        TVector<FEvent>         Events;
        uint64                  LastEvent = 0;
        uint64                  NumUpdates = 0;
        uint64                  NumDrawn = 0;
    };

    // Counts the time until it goes away towards a step, and does nothing without a trace.
    class FUIStepTimer
    {
    public:

        FUIStepTimer(FUITrace* InTrace, EUIStep InStep) : Trace(InTrace), Start(InTrace ? PlatformTime::Cycles() : 0), Step(InStep) {}
        ~FUIStepTimer()
        {
            if (Trace)
            {
                Trace->Took(Step, PlatformTime::Cycles() - Start);
            }
        }
        FUIStepTimer(const FUIStepTimer&) = delete;
        FUIStepTimer& operator=(const FUIStepTimer&) = delete;

    private:

        FUITrace* Trace;
        uint64    Start;
        EUIStep   Step;
    };

    // The same for what is done for one element.
    class FUIWorkTimer
    {
    public:

        FUIWorkTimer(FUITrace* InTrace, const FUIElement& InElement, EUIWork InWork) : Trace(InTrace), Element(InElement), Start(InTrace ? PlatformTime::Cycles() : 0), Work(InWork) {}
        ~FUIWorkTimer()
        {
            if (Trace)
            {
                Trace->Worked(Element, Work, PlatformTime::Cycles() - Start);
            }
        }
        FUIWorkTimer(const FUIWorkTimer&) = delete;
        FUIWorkTimer& operator=(const FUIWorkTimer&) = delete;

    private:

        FUITrace*         Trace;
        const FUIElement& Element;
        uint64            Start;
        EUIWork           Work;
    };
}
