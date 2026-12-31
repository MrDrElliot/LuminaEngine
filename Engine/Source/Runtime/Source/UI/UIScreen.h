#pragma once

#include "Core/Delegates/ScriptDelegate.h"
#include "UI/Core/UIBindings.h"
#include "UI/Core/UIContext.h"
#include "UI/Core/UIRecorder.h"
#include "UI/Core/UIRenderer.h"
#include "UI/Core/UIResources.h"
#include "UI/UIManager.h"

namespace Lumina
{
    class FUIObjectModel;

    // The pages of one surface and the picture of them that is drawn.
    struct FUIScreen
    {
        FUIScreen(FUIManager& InManager, uint32 InId);
        ~FUIScreen();

        // A page stays hidden until it is shown, and is null when it cannot be read.
        FUIDocument* Load(FName Path, FName ModelFrom = {}, FName ModelTo = {});
        FUIDocument* LoadMarkup(FStringView Markup, FName Path, TVector<FUIDiagnostic>* Problems = nullptr, const TVector<TSharedPtr<const FUIStyleSheet>>& Unsaved = {});

        // Each fails when there is a model of that name already.
        bool AddObject(const TSharedPtr<FUIObjectModel>& Model);
        void RemoveObject(FUIObjectModel& Model);
        SUIDataModel AddModel(const TSharedPtr<FUIValueModel>& Model);
        void RemoveModel(SUIDataModel Model);
        // Shows what changed in the objects behind the pages.
        void PollObjects();

        SUIEventListener Listen(FUIElement& Element, FStringView EventType);
        void Unlisten(SUIEventListener Listener);

        FUIManager&                                                    Manager;
        const uint32                                                   Id;
        FUIContext                                                     Context;
        TVector<TSharedPtr<FUIObjectModel>>                            Objects;
        THashMap<uint64, TSharedPtr<FUIValueModel>>                    Models;
        THashMap<uint64, TSharedPtr<TScriptDelegate<FUIEventData>>>    Listeners;
        // Loaded, but not looked over for mistakes yet.
        TVector<uint64>                                                Unchecked;

        FUIRecorder                                                    Recorder;
        FUIDrawList                                                    Recorded;
        static constexpr uint64                                        kNeverRecorded = ~0ull;
        uint64                                                         RecordedGeneration = 0;
        uint64                                                         NextModel = 1;
        // Nobody wants to hear that placeholders do not suit the page.
        bool                                                           bMadeUpData = false;

        // These two belong to whoever holds the draw lock.
        FUISurface                                                     Surface;
        bool                                                           bNeedsDraw = false;
    };

    // Holds all pages still while it lives, so that what it finds can be used. Finds nothing in a process without user interface.
    class RUNTIME_API FUIPageLock
    {
    public:

        FUIPageLock();
        ~FUIPageLock();
        FUIPageLock(const FUIPageLock&) = delete;
        FUIPageLock& operator=(const FUIPageLock&) = delete;

        NODISCARD FUIScreen* FindScreen(const CWorld* World) const;
        NODISCARD FUIScreen* FindScreen(uint32 Id) const;
        // Makes the screen when the world has none yet.
        FUIScreen* OpenScreen(CWorld* World) const;
        FUIScreen* OpenScreen(SWidgetComponent& Widget) const;
        NODISCARD FUIScreen* ScreenOf(uint64 Handle) const;
        NODISCARD FUIElement* Find(SUIElement Element) const;
        NODISCARD FUIDocument* Find(SUIDocument Document) const;
        NODISCARD FUIValueModel* Find(SUIDataModel Model) const;

    private:

        FUIManager* Manager;
    };
}
