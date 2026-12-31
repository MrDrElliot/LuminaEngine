#include "UI/UIPages.h"

#include "Containers/Algorithm.h"
#include "UI/UIScreen.h"
#include "UI/UIStructModel.h"
#include "World/Entity/Components/UIPageComponent.h"
#include "World/World.h"

namespace Lumina
{
    void FUILoadedPage::FilesChanged(const TVector<FString>& Paths)
    {
        bStale |= Algo::AnyOf(Paths, [this](const FString& Changed) { return Changed.EqualsIgnoreCase(Path); });
    }

    void FUILoadedPage::Forget()
    {
        for (const TSharedPtr<FUIStructModel>& Model : Models)
        {
            Model->Release();
        }
        *this = FUILoadedPage();
    }

    void FUIPages::Follow(FUIManager& Manager, CWorld& World)
    {
        Wanted.Reset();
        if (World.IsGameWorld() || World.IsSimulating())
        {
            World.View<const SUIPageComponent>().ForEach([&](ECS::FEntity Entity, const SUIPageComponent& Page)
            {
                Wanted.Add({ Entity, FString(Page.Document.ResolvePath()), Page.bShown, Page.bInteractive });
            });
        }
        for (int32 Index = Pages.Num() - 1; Index >= 0; --Index)
        {
            FOpenPage& Open = Pages[Index];
            if (!Algo::AnyOf(Wanted, [&](const FWanted& Entry) { return Entry.Entity == Open.Entity; }))
            {
                FUIScreen& Screen = *Manager.OpenScreen(&World);
                Show(World, Screen, Open, {}, false);
                Manager.ClosePage(Screen, Open.Page);
                Pages.RemoveAt(Index);
            }
        }
        for (const FWanted& Entry : Wanted)
        {
            FOpenPage* Open = Pages.FindByPredicate([&](const FOpenPage& Page) { return Page.Entity == Entry.Entity; });
            if (!Open)
            {
                Open = &Pages.AddDefaultedGetRef();
                Open->Entity = Entry.Entity;
            }
            FUIScreen& Screen = *Manager.OpenScreen(&World);
            const bool bLoaded = Manager.RefreshPage(World, Entry.Entity, Screen, Open->Page, Entry.Path);
            Show(World, Screen, *Open, Entry, bLoaded);
        }
    }

    void FUIPages::Show(CWorld& World, FUIScreen& Screen, FOpenPage& Open, const FWanted& Entry, bool bLoaded)
    {
        FUIDocument* Page = Screen.Context.ResolveDocument(Open.Page.Document);
        const bool bShow = Entry.bShown && Page;
        const bool bFreesCursor = bShow && Entry.bInteractive;
        const bool bTakesFocus = bFreesCursor && Open.CursorLease == 0;
        if (bShow && (bLoaded || !Open.bShown || bTakesFocus))
        {
            Screen.Context.Show(*Page, false, Entry.bInteractive);
        }
        else if (!bShow && Page && Open.bShown)
        {
            Screen.Context.Hide(*Page);
        }
        Open.bShown = bShow;
        if (bFreesCursor && Open.CursorLease == 0)
        {
            Open.CursorLease = World.GetInput()->AcquireInputMode(EInputMode::GameAndUI, EMouseMode::Normal);
        }
        else if (!bFreesCursor && Open.CursorLease != 0)
        {
            World.GetInput()->ReleaseInputMode(std::exchange(Open.CursorLease, 0));
        }
    }

    void FUIPages::FilesChanged(const TVector<FString>& Paths)
    {
        for (FOpenPage& Open : Pages)
        {
            Open.Page.FilesChanged(Paths);
        }
    }

    void FUIPages::Forget()
    {
        for (FOpenPage& Open : Pages)
        {
            Open.Page.Forget();
        }
        Pages.Reset();
    }

    uint64 FUIPages::FindDocument(ECS::FEntity Entity) const
    {
        const FOpenPage* Open = Pages.FindByPredicate([&](const FOpenPage& Page) { return Page.Entity == Entity; });
        return Open ? Open->Page.Document : 0;
    }
}
