#pragma once

#include "Containers/Function.h"
#include "Containers/HashTable.h"
#include "Containers/String.h"
#include "Containers/Span.h"
#include "Containers/Vector.h"
#include "Core/Math/Vector/VectorTypes.h"
#include "Core/Templates/Optional.h"
#include "Tools/UI/ImGui/Widgets/TreeListView.h"
#include "UI/Core/UITrace.h"
#include "UI/UIWidgetPointer.h"

struct ImDrawList;

namespace Lumina
{
    class CWorld;
    class FUIContext;
    class FUIManager;
    class FUIModel;
    class FUIModels;
    class FUIPageLock;
    class FUIPreview;
    enum class EUIProp : uint8;
    struct FUIBox;
    struct FUIDocument;
    struct FUIElement;
    struct FUIPathStep;
    struct FUIPropertyDecl;

    // Something about one element that was changed by hand.
    struct FUIInspectorEdit
    {
        enum class EKind : uint8 { Property, Class, Attribute };

        EKind   Kind = EKind::Property;
        FString Name;
        // Nothing takes it off.
        TOptional<FString> Value;
    };

    // What every panel of the inspector looks at.
    struct FUIInspectorFocus
    {
        // Handles, since pages come and go between two frames.
        uint64 Chosen = 0;
        uint64 Pointed = 0;
        // Opens the tree down to the chosen element once.
        bool   bReveal = false;
        // Shows a page or a sheet at one of its lines, where the program for such files opens without it.
        TFunction<void(FStringView Path, int32 Line)> OpenSource;

        // For whoever has the text of a file open. Its elements keep what is changed about them, others only try it out.
        FName                                                                 KeptFile;
        TFunction<void(const FUIElement& Element, const FUIInspectorEdit& Edit)> Keep;
        // More for the menu of an element that keeps its changes.
        TFunction<void(const FUIElement& Element)>                              DrawMenu;

        NODISCARD bool Keeps(const FUIElement& Element) const;
        RUNTIME_API void Changed(const FUIElement& Element, FUIInspectorEdit::EKind Kind, FStringView Name, TOptional<FStringView> Value) const;

        void Choose(uint64 Element)
        {
            Chosen = Element;
            bReveal = true;
        }
    };

    // Where on the screen of a tool a page is seen.
    struct FUIPageView
    {
        // The rectangle the picture of the page fills, or the one of the whole world when the page is on a widget in it.
        FVector2                Min{ 0.0f, 0.0f };
        FVector2                Size{ 0.0f, 0.0f };
        CWorld*                 World = nullptr;
        TOptional<FWidgetPlane> Plane;

        // Nothing for a point behind the view.
        NODISCARD TOptional<FVector2> ToScreen(const FUIContext& Page, FVector2 Point) const;
        NODISCARD TOptional<FVector2> ToPage(const FUIContext& Page, FVector2 Point) const;
    };

    // The pages of a surface as one tree, or the parts of it a search finds.
    class FUIInspectorTree
    {
    public:

        void Draw(FUIContext& Context, FUIInspectorFocus& Focus);

    private:

        NODISCARD FTreeListViewContext MakeRows(FUIContext& Context, FUIInspectorFocus& Focus);
        void Rebuild(FUIContext& Context);
        FTreeNodeID AddRow(FTreeNodeID Above, const FUIElement& Element, uint64 Key);
        void AddRows(FTreeNodeID Above, const FUIElement& Element, uint64 AboveKey);
        void PrepareRow(FUIContext& Context, FTreeNodeID Row);
        void Reveal(const FUIContext& Context, const FUIInspectorFocus& Focus);
        void Find(FUIContext& Context);
        void DrawMenu(FUIElement& Element, const FUIInspectorFocus& Focus);

        static constexpr int32 kSearchCapacity = 128;

        FTreeListView                 List;
        THashMap<uint64, FTreeNodeID> Rows;
        // Pages that were already opened for whoever looks, who may have closed them since.
        THashSet<uint64>              Known;
        THashSet<uint64>              Found;
        // Differs once an element came, went or moved.
        uint64                        Shape = 0;
        uint64                        Selected = 0;
        uint64                        FoundVersion = 1;
        double                        SearchedAt = 0.0;
        // Rows stay open by where they are in the page, for one that is loaded again with every change.
        bool                          bByPlace = false;
        // Taken away once the tree is done with it.
        uint64                        Doomed = 0;
        char                          Search[kSearchCapacity] = {};
    };

    // Everything about one element, most of which can be changed while the page runs.
    class FUIInspectorDetails
    {
    public:

        void Draw(FUIContext& Context, FUIInspectorFocus& Focus);
        // Switches states on again that the mouse or the page switched off.
        void HoldStates(FUIContext& Context) const;
        void ReleaseStates(FUIContext& Context);

    private:

        struct FHeld
        {
            uint64 Element = 0;
            uint16 States = 0;
        };

        void DrawHeader(FUIElement& Element, FUIInspectorFocus& Focus);
        void DrawStyles(FUIElement& Element, const FUIInspectorFocus& Focus);
        void DrawStates(FUIElement& Element);
        void DrawClasses(FUIElement& Element, const FUIInspectorFocus& Focus);
        void DrawAttributes(FUIElement& Element, const FUIInspectorFocus& Focus);
        void DrawOwnProperties(FUIElement& Element, const FUIInspectorFocus& Focus);
        void DrawRules(FUIElement& Element, const FUIInspectorFocus& Focus);
        void DrawBox(const FUIElement& Element);
        void DrawValues(const FUIElement& Element, FUIInspectorFocus& Focus);
        void DrawData(FUIElement& Element);

        static constexpr int32 kNameCapacity = 64;
        static constexpr int32 kTextCapacity = 256;

        TVector<FHeld>  Held;
        // Classes taken off the element by hand, which can be put back.
        TVector<FName>  ClassesOff;
        uint64          Shown = 0;
        char            Filter[kNameCapacity] = {};
        char            NewClass[kNameCapacity] = {};
        char            NewAttribute[kTextCapacity] = {};
        char            NewProperty[kTextCapacity] = {};
        char            Question[kTextCapacity] = {};
        char            Commands[kTextCapacity] = {};
        FString         CommandProblem;
        bool            bOnlySet = true;
    };

    // How long every update of a surface took and what made it necessary.
    class FUIInspectorSpeed
    {
    public:

        void Draw(FUIManager& Manager, FUIContext& Context, FUIInspectorFocus& Focus);

    private:

        void DrawGraph(FUIContext& Context);
        void DrawUpdate(FUIContext& Context, FUIInspectorFocus& Focus);
        // What keeps coming back is what is worth looking into.
        void DrawHabits(FUIContext& Context, FUIInspectorFocus& Focus) const;
        static void DrawCauses(const FUITrace::FUpdate& Shown, FUIInspectorFocus& Focus);
        static void DrawCause(const FUITrace::FCause& Cause, FUIInspectorFocus& Focus);
        void DrawCosts(FUIContext& Context, FUIInspectorFocus& Focus);
        static void DrawMemory(FUIManager& Manager);

        // Counted from the first one ever, or zero to follow the latest.
        uint64 Update = 0;
    };

    // The data models of a surface, whose values can be changed.
    class FUIInspectorModels
    {
    public:

        void Draw(FUIContext& Context, FUIInspectorFocus& Focus);

    private:

        void DrawValue(FUIModel& Model, int32 Variable, TVector<FUIPathStep>& Path, FStringView Name);
        void DrawReaders(const FUIModels& Models, const FUIModel& Model, int32 Variable, FUIInspectorFocus& Focus);

        FString Refused;
    };

    class FUIInspectorEvents
    {
    public:

        void Draw(FUIContext& Context, FUIInspectorFocus& Focus);

    private:

        static constexpr int32 kFilterCapacity = 64;

        char Filter[kFilterCapacity] = {};
        bool bMoves = false;
        bool bPaused = false;
    };

    enum class EUIInspectorPanel : uint8 { Elements, Details, Speed, Models, Events, Problems, Count };

    // Looks into the pages of worlds or of an editor preview and lets everything about them be changed. Whoever owns it decides where its panels go.
    class RUNTIME_API FUIInspector
    {
    public:

        // Once a frame, ahead of the panels. The pages of the first world are looked at until somebody chooses others.
        void Begin(TSpan<CWorld* const> Worlds);
        void Begin(const FUIPreview& Preview);
        // Gives the pages back the way they are without anybody watching.
        void End();

        // Which pages to look at, picking, and what is marked on the picture.
        void DrawToolbar();
        // The part of the toolbar about what is marked on the picture.
        void DrawMarkSwitches();
        void DrawPanel(EUIInspectorPanel Panel);
        NODISCARD static const char* NameOf(EUIInspectorPanel Panel);

        // Over the picture that fills this rectangle, of a world or, with none, of the preview.
        void DrawMarks(ImDrawList& List, CWorld* World, const FVector2& Min, const FVector2& Size, bool bHovered);
        NODISCARD bool IsPicking() const { return bPicking; }
        // The next click on the picture chooses what is under it.
        void SetPicking(bool bOn) { bPicking = bOn; }
        // Chooses the first element a selector finds, once there is a page with one.
        void Seek(FStringView Selector) { Sought = Selector; }

        // Everything in one window, for a game without an editor around it. Returns false once it is closed.
        NODISCARD bool DrawWindow(const FVector2& Min, const FVector2& Size, CWorld* World);

        FUIInspectorFocus Focus;

    private:

        // Something that shows pages.
        struct FSurface
        {
            FString      Name;
            CWorld*      World = nullptr;
            // None for the pages in front of the world.
            ECS::FEntity Widget = ECS::NullEntity;
            uint32       Screen = 0;
        };

        void GatherSurfaces(const FUIPageLock& Pages, CWorld& World);
        void Watch(const FUIPageLock& Pages);
        void Leave(const FUIPageLock& Pages);
        void DrawProblems(FUIManager& Manager) const;
        const FUIElement* FindBehind(FUIContext& Context, const FVector2& At);
        void Outline(ImDrawList& List, const FUIElement& Element, const FUIPageView& View, bool bTinted) const;
        void MarkChanges(ImDrawList& List, const FUIContext& Context, const FUIPageView& View) const;

        FUIInspectorTree    Tree;
        FUIInspectorDetails Details;
        FUIInspectorSpeed   Speed;
        FUIInspectorModels  Models;
        FUIInspectorEvents  Events;
        // As of the last Begin.
        TVector<FSurface>   Surfaces;
        FSurface            Watched;
        FString             Sought;
        // What the panels pointed at in the last frame, since the picture may be drawn before them.
        uint64              Marked = 0;
        // What clicks in one and the same place have gone through so far.
        TVector<uint64>     PickedThrough;
        FVector2            PickedAt{ -1.0f, -1.0f };
        bool                bChosen = false;
        bool                bPicking = false;
        bool                bMarkChanges = false;
        bool                bOutlineAll = false;
    };
}
