#include "UI/Core/UITrace.h"

#include "Containers/Algorithm.h"
#include "UI/Core/UIDrawList.h"
#include "UI/Core/UIElement.h"
#include "UI/Core/UIEvents.h"

namespace Lumina
{
    namespace
    {
        constexpr int32 kUpdatesKept = 240;
        constexpr int32 kMostCauses = 64;
        // A list that is built again and again leaves many elements behind.
        constexpr int32 kMostCosts = 1 << 14;
        constexpr int32 kMostEvents = 512;
    }

    FUITrace::FUITrace()
    {
        Updates.SetCapacity(kUpdatesKept);
    }

    void FUITrace::Changed(const FUIElement& Element, EUIChange Kind, FStringView What)
    {
        FScopeLock Guard(Lock);
        FCause* Known = Algo::FindIf(Current.Causes, [&](const FCause& Cause) { return Cause.Element == Element.Handle && Cause.Kind == Kind && Cause.What.View() == What; });
        if (Known != Current.Causes.end())
        {
            ++Known->Times;
            return;
        }
        if (Current.Causes.Num() >= kMostCauses)
        {
            ++Current.NumOtherCauses;
            return;
        }
        Current.Causes.Add({ Element.Handle, Kind, 1, FString(What), Element.bText && Element.Parent ? Element.Parent->Describe() : Element.Describe() });
    }

    void FUITrace::Took(EUIStep Step, uint64 Cycles)
    {
        FScopeLock Guard(Lock);
        Current.Steps[int32(Step)] += float(PlatformTime::ToMilliseconds(Cycles));
    }

    void FUITrace::Worked(const FUIElement& Element, EUIWork Work, uint64 Cycles)
    {
        FScopeLock Guard(Lock);
        FCost& Cost = Costs[Element.Handle];
        if (Cost.Where.IsEmpty())
        {
            Cost.Where = Element.bText && Element.Parent ? Format("text in {}", Element.Parent->Describe()) : Element.Describe();
        }
        const int32 Kind = int32(Work);
        Cost.Milliseconds[Kind] += float(PlatformTime::ToMilliseconds(Cycles));
        Cost.LastAt[Kind] = PlatformTime::Seconds();
        ++Cost.Times[Kind];
        ++Current.Work[Kind];
    }

    void FUITrace::DataChanged(FStringView Variable, int32 NumPlaces)
    {
        FScopeLock Guard(Lock);
        FCause* Known = Algo::FindIf(Current.Causes, [&](const FCause& Cause) { return Cause.Kind == EUIChange::Data && Cause.What.View() == Variable; });
        if (Known != Current.Causes.end())
        {
            ++Known->Times;
        }
        else if (Current.Causes.Num() >= kMostCauses)
        {
            ++Current.NumOtherCauses;
        }
        else
        {
            Current.Causes.Add({ 0, EUIChange::Data, 1, FString(Variable), Format("read in {} places", NumPlaces) });
        }
    }

    void FUITrace::Finish(double Time, const FUIDrawList* Drawn, float Milliseconds)
    {
        if (Drawn || !Current.Causes.IsEmpty())
        {
            Current.Time = Time;
            Current.Whole = Milliseconds;
            ++NumUpdates;
        }
        if (Drawn)
        {
            Current.bDrawn = true;
            ++NumDrawn;
            Current.NumQuads = Drawn->Quads.Num();
            for (const FUICommand& Command : Drawn->Commands)
            {
                Current.NumDraws += Command.Kind == EUICommand::Draw ? 1 : 0;
                Current.NumLayers += Command.Kind == EUICommand::PushLayer || Command.Kind == EUICommand::Backdrop ? 1 : 0;
            }
        }
        if (Drawn || !Current.Causes.IsEmpty())
        {
            Updates.Add(Move(Current));
        }
        Current = FUpdate();
        if (Costs.Num() > kMostCosts)
        {
            Costs.Reset();
        }
    }

    uint64 FUITrace::Sent(const FUIElement& Target, const FUIElementEvent& Event, double Time)
    {
        if (!bKeepsEvents)
        {
            return 0;
        }
        FString What(Event.Id == EUIEvent::Custom ? FStringView(*Event.Name) : UIEvents::NameOf(Event.Id));
        if (Event.Key != EKey{})
        {
            What.Append(Format(" {}", uint16(Event.Key)));
        }
        if (!Event.Text.IsEmpty())
        {
            What.Append(Format(" \"{}\"", Event.Text));
        }
        if (FEvent* Last = Events.IsEmpty() ? nullptr : &Events.Last(); Last && Last->Target == Target.Handle && Last->What == What)
        {
            ++Last->Times;
            Last->Time = Time;
            return Last->Serial;
        }
        if (Events.Num() >= kMostEvents)
        {
            Events.RemoveAt(0, kMostEvents / 4);
        }
        Events.Add({ .Serial = ++LastEvent, .Time = Time, .Target = Target.Handle, .What = Move(What), .Where = Target.Describe() });
        return LastEvent;
    }

    void FUITrace::Heard(uint64 Serial, int32 NumListeners, bool bStopped)
    {
        FEvent* Event = Algo::FindIf(Events, [&](const FEvent& Entry) { return Entry.Serial == Serial; });
        if (Event != Events.end())
        {
            Event->NumHeard = NumListeners;
            Event->bStopped = bStopped;
        }
    }

    void FUITrace::ForgetWork()
    {
        FScopeLock Guard(Lock);
        Costs.Reset();
        Updates.Reset();
        NumUpdates = NumDrawn = 0;
    }
}
