#include "UI/UIScreen.h"

namespace Lumina
{
    namespace
    {
        // What a page is laid out in until the size of its surface is known.
        constexpr float kFirstWidth = 1920.0f;
        constexpr float kFirstHeight = 1080.0f;
    }

    FUIScreen::FUIScreen(FUIManager& InManager, uint32 InId) : Manager(InManager), Id(InId), Context(*InManager.Resources, InId)
    {
        Context.Resize(FVector2(kFirstWidth, kFirstHeight), 1.0f);
    }

    FUIDocument* FUIScreen::Load(FName Path, const TVector<TSharedPtr<FUIModel>>& Models)
    {
        if (Manager.LastFileChange != 0)
        {
            Manager.Resources->ForgetFiles();
        }
        TVector<FUIDiagnostic> Problems;
        FUIDocument* Document = Context.Load(Path, { .Problems = &Problems, .Models = Models });
        Manager.Report(Problems);
        if (Document)
        {
            Unchecked.Add(Document->Root->Handle);
        }
        return Document;
    }

    FUIDocument* FUIScreen::LoadMarkup(FStringView Markup, FName Path, TVector<FUIDiagnostic>* Problems, const TVector<TSharedPtr<const FUIStyleSheet>>& Unsaved)
    {
        if (Manager.LastFileChange != 0)
        {
            Manager.Resources->ForgetFiles();
        }
        TVector<FUIDiagnostic> Own;
        TVector<FUIDiagnostic>& Found = Problems ? *Problems : Own;
        const TSharedPtr<const FUIMarkup> Parsed = FUIMarkup::Parse(Markup, Path, Found);
        FUIDocument* Document = Parsed ? Context.LoadMarkup(Parsed, { .Problems = &Found, .Unsaved = Unsaved }) : nullptr;
        Manager.Report(Own);
        if (Document)
        {
            Unchecked.Add(Document->Root->Handle);
        }
        return Document;
    }

    SUIEventListener FUIScreen::Listen(FUIElement& Element, FStringView EventType)
    {
        const EUIEvent Event = UIEvents::Find(EventType);
        const FName CustomName = Event == EUIEvent::Custom ? FName(EventType) : FName();
        auto Delegate = MakeShared<TScriptDelegate<FUIEventData>>();
        const uint64 Listener = Context.Listen(Element, Event, [Delegate](FUIElementEvent& Sent)
        {
            if (!Delegate->IsBound())
            {
                return;
            }
            FUIEventData Data;
            Data.Id = int32(Sent.Id);
            Data.Phase = int32(Sent.Phase);
            Data.CurrentElement = { Sent.Current ? Sent.Current->Handle : 0 };
            Data.TargetElement = { Sent.Target ? Sent.Target->Handle : 0 };
            Data.MouseX = Sent.Mouse.x;
            Data.MouseY = Sent.Mouse.y;
            Data.MouseButton = Sent.Button;
            Data.KeyIdentifier = int32(Sent.Key);
            Data.Modifiers = Sent.Modifiers;
            Data.Text = *Sent.Text;
            Data.TextLen = Sent.Text.Len();
            Data.DraggedElement = { Sent.Dragged ? Sent.Dragged->Handle : 0 };
            Data.WheelX = Sent.Wheel.x;
            Data.WheelY = Sent.Wheel.y;
            Delegate->Broadcast(Data);
        }, false, CustomName);
        Listeners.FindOrAdd(Listener) = Move(Delegate);
        return { Listener };
    }

    void FUIScreen::Unlisten(SUIEventListener Listener)
    {
        Context.Unlisten(Listener.Handle);
        Listeners.Remove(Listener.Handle);
    }

    FUIPageLock::FUIPageLock() : Manager(FUIManager::TryGet())
    {
        if (Manager)
        {
            Manager->PageLock.Lock();
        }
    }

    FUIPageLock::~FUIPageLock()
    {
        if (Manager)
        {
            Manager->PageLock.Unlock();
        }
    }

    FUIScreen* FUIPageLock::FindScreen(const CWorld* World) const
    {
        return Manager ? Manager->FindScreen(World) : nullptr;
    }

    FUIScreen* FUIPageLock::FindScreen(uint32 Id) const
    {
        return Manager ? Manager->FindScreen(Id) : nullptr;
    }

    FUIScreen* FUIPageLock::OpenScreen(CWorld* World) const
    {
        return Manager ? Manager->OpenScreen(World) : nullptr;
    }

    FUIScreen* FUIPageLock::ScreenOf(uint64 Handle) const
    {
        return FindScreen(FUIContext::SlotOf(Handle));
    }

    FUIElement* FUIPageLock::Find(SUIElement Element) const
    {
        const FUIScreen* Screen = ScreenOf(Element.Handle);
        return Screen ? Screen->Context.Resolve(Element.Handle) : nullptr;
    }

    FUIDocument* FUIPageLock::Find(SUIDocument Document) const
    {
        const FUIScreen* Screen = ScreenOf(Document.Handle);
        return Screen ? Screen->Context.ResolveDocument(Document.Handle) : nullptr;
    }
}
