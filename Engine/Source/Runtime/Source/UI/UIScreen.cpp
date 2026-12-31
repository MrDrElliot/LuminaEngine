#include "UI/UIScreen.h"

#include "UI/UIObjectModel.h"
#include "World/Entity/Components/WidgetComponent.h"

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

    FUIScreen::~FUIScreen()
    {
        for (const TSharedPtr<FUIObjectModel>& Object : Objects)
        {
            Object->Release();
        }
    }

    FUIDocument* FUIScreen::Load(FName Path, FName ModelFrom, FName ModelTo)
    {
        if (Manager.LastFileChange != 0)
        {
            Manager.Resources->ForgetFiles();
        }
        TVector<FUIDiagnostic> Problems;
        FUIDocument* Document = Context.Load(Path, { .Problems = &Problems, .ModelFrom = ModelFrom, .ModelTo = ModelTo });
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

    bool FUIScreen::AddObject(const TSharedPtr<FUIObjectModel>& Model)
    {
        if (!Context.Models->Add(Model))
        {
            LOG_WARN("[UI] There already is a data model '{}' here, so nothing else can be bound under that name.", Model->GetName());
            return false;
        }
        Objects.Add(Model);
        return true;
    }

    void FUIScreen::RemoveObject(FUIObjectModel& Model)
    {
        Model.Release();
        Context.Models->Remove(Model);
        Objects.RemoveAll([&](const TSharedPtr<FUIObjectModel>& Entry) { return Entry.Get() == &Model; });
    }

    SUIDataModel FUIScreen::AddModel(const TSharedPtr<FUIValueModel>& Model)
    {
        if (!Context.Models->Add(Model))
        {
            LOG_WARN("[UI] There already is a data model '{}' here.", Model->GetName());
            return {};
        }
        const uint64 Handle = uint64(Id) << FUIContext::kSlotShift | NextModel++;
        Models.FindOrAdd(Handle) = Model;
        return { Handle };
    }

    void FUIScreen::RemoveModel(SUIDataModel Model)
    {
        if (const TSharedPtr<FUIValueModel>* Found = Models.Find(Model.Handle))
        {
            Context.Models->Remove(**Found);
            Models.Remove(Model.Handle);
        }
    }

    void FUIScreen::PollObjects()
    {
        // What an object works out for its page may bind or unbind others.
        for (int32 Index = 0; Index < Objects.Num(); ++Index)
        {
            const TSharedPtr<FUIObjectModel> Object = Objects[Index];
            Object->Poll();
        }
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

    FUIScreen* FUIPageLock::OpenScreen(SWidgetComponent& Widget) const
    {
        return Manager ? &Manager->OpenWidgetScreen(Widget.Runtime) : nullptr;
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

    FUIValueModel* FUIPageLock::Find(SUIDataModel Model) const
    {
        const FUIScreen* Screen = ScreenOf(Model.Handle);
        const TSharedPtr<FUIValueModel>* Found = Screen ? Screen->Models.Find(Model.Handle) : nullptr;
        return Found ? Found->Get() : nullptr;
    }
}
