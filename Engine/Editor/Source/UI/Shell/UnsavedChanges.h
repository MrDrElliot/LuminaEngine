#pragma once

#include "Containers/String.h"
#include "Containers/Vector.h"

namespace Lumina
{
    class CPackage;
    class FEditorModalManager;
    class FEditorTool;
    class FEditorToolHost;
}

namespace Lumina
{
    // Asks before a closing tab or the closing editor would lose edits.
    class EDITOR_API FUnsavedChanges
    {
    public:

        static constexpr int32 MaxListedItems = 8;

        FUnsavedChanges(FEditorToolHost& InHost, FEditorModalManager& InModals)
            : Host(InHost)
            , Modals(InModals)
        {}
        LE_NO_COPYMOVE(FUnsavedChanges);

        // Keeps the dirty count fresh, and holds a requested exit back until everything unsaved is answered for.
        void Tick(float DeltaSeconds);

        // The part of Tick that decides about exiting, which has to run even while nothing is drawn. True on the frame it starts holding an exit back.
        bool TickExit();

        // Counted twice a second, since it walks every package.
        NODISCARD int32 GetNumDirtyPackages() const { return NumDirtyPackages; }

        // Closes the tools with nothing to save at once, and asks about the others together.
        void CloseTools(const TVector<FEditorTool*>& Tools);

        // Exits a few frames from now past any dialog, so an agent's reply goes out first.
        void QuitWithoutAsking();

        // False when Tool still has something unsaved afterward.
        NODISCARD static bool SaveBeforeClose(FEditorTool& Tool);

        // A count line, then up to MaxListedItems labels, then "+N more" for the rest.
        NODISCARD static TVector<FString> DescribeItems(const TVector<FString>& Labels);

    private:

        enum class ESaveState : uint8 { Pending, ReadOnly, Saved, Failed };

        // A dirty package, or a tool editing a file that belongs to none.
        struct FExitRow
        {
            CPackage*        Package = nullptr;
            FEditorTool*     FileTool = nullptr;
            FString          Name;
            FString          Path;
            TVector<FString> Items;
            ESaveState       State = ESaveState::Pending;
            bool             bSelected = true;
        };

        struct FClosingTool
        {
            FEditorTool*     Tool = nullptr;
            TVector<FString> Items;
        };

        bool HoldExit();
        void AskBeforeExit();
        NODISCARD bool HasUnsavedWork() const;
        NODISCARD TVector<FExitRow> GatherExitRows() const;
        NODISCARD bool DrawExitPrompt(TVector<FExitRow>& Rows);
        NODISCARD bool DrawClosePrompt(const TVector<FClosingTool>& Closing);
        NODISCARD bool SaveRow(FExitRow& Row) const;

        static void DrawExitTable(TVector<FExitRow>& Rows, uint32 NumSelected, float FooterHeight);
        static void DrawRowStatus(FExitRow& Row);

        FEditorToolHost&        Host;
        FEditorModalManager&    Modals;

        int32                   NumDirtyPackages = 0;
        float                   SecondsToRecount = 0.0f;
        int32                   FramesToQuit = 0;
        bool                    bQuitWithoutAsking = false;
        bool                    bAskedAboutExit = false;
        bool                    bExitHeld = false;
    };
}
