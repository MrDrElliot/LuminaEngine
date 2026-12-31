#pragma once

#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Delegates/Delegate.h"
#include "Core/Threading/Mutex.h"
#include "Core/Templates/Optional.h"
#include "Input/InputMode.h"
#include "Memory/SmartPtr.h"
#include "Renderer/RHI.h"
#include "UI/Core/UIFunction.h"
#include "UI/UITypes.h"
#include "World/ECS/Entity.h"

namespace Lumina
{
    class CWorld;
    class FUIModelTypes;
    class FUIPreview;
    class FUIRenderer;
    class FUIResources;
    struct FUIDevice;
    struct FUIDiagnostic;
    struct FUIDocument;
    struct FUIScreen;
    struct FUIImage;
    struct FUILoadedPage;
    struct FWidgetRuntime;
    struct FWorldUI;
    struct SWidgetComponent;

    // Something wrong with a page, kept so that a tool opened later still shows it.
    struct FUIKnownProblem
    {
        bool    bError = false;
        int32   Times = 0;
        FString Message;
        FName   Path;
        int32   Line = 0;
        double  LastTime = 0.0;
        // When its author was last told about it.
        double  LastShown = 0.0;
    };

    // Every page on screen, on widgets in worlds and in editor previews, together with the fonts and pictures they share.
    class RUNTIME_API FUIManager
    {
    public:

        // Without a renderer pages behave the same and are never seen.
        explicit FUIManager(bool bWithRenderer);
        ~FUIManager();
        FUIManager(const FUIManager&) = delete;
        FUIManager& operator=(const FUIManager&) = delete;

        // Null in a process without user interface.
        NODISCARD static FUIManager* TryGet();

        void TickWorld(CWorld& World);
        void TickPreviews();
        // Drops everything the world shows.
        void ForgetWorld(CWorld& World);
        void ReleaseWidget(CWorld& World, FWidgetRuntime& Widget);
        // The page on a widget, loaded if that did not happen yet, or null without one.
        NODISCARD FUIDocument* OpenWidgetPage(CWorld& World, ECS::FEntity Entity, SWidgetComponent& Widget);
        // Has every page of the world call it by that name, those shown later included. An empty one takes it away.
        void AddFunction(CWorld& World, FName Name, FUIFunction Function);

        void RenderWorld(const CWorld& World, RHI::FCmdListH List);
        void RenderWidgets(const CWorld& World, RHI::FCmdListH List);
        void RenderPreviews(RHI::FCmdListH List);

        // Loads the fonts the project's settings name, as far as they are not loaded yet.
        void LoadProjectFonts();

        // Shows markup that is in no file in place of what this showed before, where nothing takes it away.
        bool ShowInlinePage(CWorld& World, FStringView Markup, FStringView Path);
        // In pixels of the layout.
        NODISCARD FUIntVector2 GetLayoutSize(const CWorld& World);
        // Whether the pointer is over a page or was pressed on one.
        NODISCARD bool WantsMouse(const CWorld& World);
        // Whether somebody is typing in a page, or changing one of its controls.
        NODISCARD bool WantsKeyboard(const CWorld& World);
        // What the page under the mouse asks for in its cursor style, or Otherwise when it leaves that to the game.
        NODISCARD EMouseCursor GetCursor(const CWorld& World, EMouseCursor Otherwise);
        NODISCARD EMouseCursor GetCursor(const FUIPreview& Preview);
        // Corner and size of the caret in the field somebody types in, in pixels of the layout.
        NODISCARD TOptional<FVector4> FindCaret(const CWorld& World);

        // Both only while a page lock is held, with the latest new problem last.
        NODISCARD TSpan<const FUIKnownProblem> GetProblems() const { return KnownProblems; }
        void ForgetProblems() { KnownProblems.Reset(); }
        NODISCARD FUIResources& GetResources() const { return *Resources; }
        // Null without a renderer.
        NODISCARD FUIRenderer* GetRenderer() const { return Renderer.Get(); }

    private:

        friend class FUIPageLock;
        friend class FUIPages;
        friend class FUIPreview;
        friend struct FUIScreen;

        // Knows the functions of the world whose pages it is for.
        FUIScreen* CreateScreen(const FWorldUI* UI);
        void DestroyScreen(uint32 Id);
        // Null for zero and for a screen that is gone.
        NODISCARD FUIScreen* FindScreen(uint32 Id) const;
        NODISCARD FUIScreen* FindScreen(const CWorld* World) const;
        FUIScreen* OpenScreen(CWorld* World);

        // Loads what an entity shows, unless that is on the page already as it is now. Returns whether it did.
        bool RefreshPage(CWorld& World, ECS::FEntity Entity, FUIScreen& Screen, FUILoadedPage& Page, FStringView Path);
        static void ClosePage(FUIScreen& Screen, FUILoadedPage& Page);

        void TickWidgets(CWorld& World, FWorldUI& UI);
        void TickWidget(CWorld& World, FWorldUI& UI, ECS::FEntity Entity, SWidgetComponent& Widget);
        FUIScreen& OpenWidgetScreen(const FWorldUI* UI, FWidgetRuntime& Widget);
        // Makes the texture anew once the page looks much larger or smaller than it. Returns whether it did.
        bool FitWidgetTarget(const FWorldUI& UI, SWidgetComponent& Widget, float Scale);
        void TickScreen(FUIScreen& Screen, FUIntVector2 Size, float DpRatio, const FUIDevice& Device);
        void UpdateScreen(FUIScreen& Screen);
        // Starts over with the letters that are on screen once those that were have piled up.
        void TrimGlyphs();
        void DrawTo(FUIScreen& Screen, RHI::FCmdListH List, RHI::FTextureH Target, FUIntVector2 Size, bool bClear);

        bool LoadFont(FStringView Path, FName Family, uint16 Weight, bool bItalic, bool bFallback);
        void FileChanged(FStringView Path);
        void ReloadChangedFiles();
        // Tells the author of the pages and empties the list.
        void Report(TVector<FUIDiagnostic>& Problems);
        FUIKnownProblem& Remember(const FUIDiagnostic& Problem);

        // Events on a page run code that uses pages again.
        FRecursiveMutex                            PageLock;
        // Held while a picture is drawn or handed over, so pages never wait for a whole frame.
        FMutex                                     DrawLock;
        TUniquePtr<FUIResources>                   Resources;
        TUniquePtr<FUIRenderer>                    Renderer;
        // Changed with both locks held.
        THashMap<uint32, TUniquePtr<FUIScreen>>    Screens;
        TVector<FUIPreview*>                       Previews;
        TUniquePtr<FUIModelTypes>                  ModelTypes;
        uint32                                     LastScreen = 0;
        double                                     StartTime = 0.0;
        TVector<FString>                           ProjectFonts;
        FString                                    OwnClipboard;

        TMutex<TVector<FString>>                   ChangedPages;
        // When a page or sheet was last saved, zero once that was taken care of.
        TAtomic<uint64>                            LastFileChange{ 0 };
        FDelegateHandle                            FileChangedHandle;
        TVector<FUIKnownProblem>                   KnownProblems;
    };
}
