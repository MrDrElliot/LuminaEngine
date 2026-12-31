#pragma once

#include "Containers/Function.h"
#include "Input/Gamepad.h"
#include "UI/Core/UIElement.h"
#include "UI/Core/UIEvents.h"
#include "UI/Core/UIMarkup.h"
#include "UI/Core/UIPlacement.h"
#include "UI/Core/UITrace.h"

namespace Lumina
{
    class FUIContext;
    class FUIModels;
    class FUIResources;
    struct FUIImage;

    struct FUIDocument
    {
        FUIContext&                              Context;
        FUIElement*                              Root = nullptr;
        FName                                    Path;
        FString                                  Title;
        TVector<TSharedPtr<const FUIMarkup>>     Templates;
        TVector<FUIStyleSource>                  Sources;
        TVector<TSharedPtr<const FUIStyleSheet>> Sheets;
        TVector<TSharedPtr<const FUIStyleSheet>> Unsaved;
        TSharedPtr<const FUIStyleSet>            Styles;
        TVector<FUIClipArea>                     Clips;
        TVector<FUIClipMask>                     ClipMasks;
        TVector<FUIElement*>                     Animated;
        // What is open over the page, the newest last.
        TVector<FUIElement*>                     OnTop;
        // Elements with behavior, which get a turn every update.
        TVector<FUIElement*>                     Controls;
        // A page may be told to use one model under the name of another.
        FName                                    ModelFrom;
        FName                                    ModelTo;
        bool                                     bVisible = false;
        bool                                     bModal = false;
        bool                                     bStylesDirty = true;
        bool                                     bOffsetsDirty = true;
        // Anything about the picture changed since it was last recorded.
        bool                                     bPaintDirty = true;

        explicit FUIDocument(FUIContext& InContext) : Context(InContext) {}

        // Makes the page as large as its surface, for one that has a surface to itself.
        void FillScreen();
        NODISCARD bool IsDirty() const;
    };

    struct FUILoadOptions
    {
        // Problems go here instead of to the context.
        TVector<FUIDiagnostic>* Problems = nullptr;
        FName                   ModelFrom;
        FName                   ModelTo;
        // Used in place of the files of the same path, for sheets that are still being written.
        TVector<TSharedPtr<const FUIStyleSheet>> Unsaved = {};
    };

    // What the player holds, for the pictures of its buttons.
    struct FUIDevice
    {
        bool           bGamepad = false;
        EGamepadFamily Family = EGamepadFamily::Generic;
        // Changes with every key the player puts on something else.
        uint32         Bindings = 0;

        bool operator==(const FUIDevice&) const = default;
    };

    // All pages shown on one surface, together with the pointer and the keyboard focus on it.
    class FUIContext
    {
    public:

        static constexpr int32  kSlotShift = 52;
        static constexpr uint32 kMostSlots = 1u << 12;

        FUIContext(FUIResources& InResources, uint32 InSlot);
        ~FUIContext();
        FUIContext(const FUIContext&) = delete;
        FUIContext& operator=(const FUIContext&) = delete;

        // A page stays hidden until it is shown, and is null when its file cannot be read.
        FUIDocument* Load(FName Path, const FUILoadOptions& Options = {});
        FUIDocument* LoadMarkup(const TSharedPtr<const FUIMarkup>& Markup, const FUILoadOptions& Options = {});
        void Unload(FUIDocument& Document);
        void Show(FUIDocument& Document, bool bModal = false, bool bFocus = true);
        void Hide(FUIDocument& Document);
        void PullToFront(FUIDocument& Document);
        // A page goes by the handle of its root element.
        NODISCARD FUIDocument* ResolveDocument(uint64 Handle) const;
        // Back to front.
        NODISCARD TSpan<const TUniquePtr<FUIDocument>> GetDocuments() const { return Documents; }
        // Back to front with z-index taken into account.
        void GatherVisible(TVector<FUIDocument*>& Out) const;
        void ReloadStyles();
        // For pictures that were loaded before and have another size now.
        void ImagesChanged();
        // For when what was painted refers to something that is gone.
        void PaintAgain();

        NODISCARD FUIElement* Create(FName Tag);
        FUIElement* CreateChild(FUIElement& Parent, FName Tag, bool bInternal = false);
        void Destroy(FUIElement& Element);
        // Takes an element and everything in it to another place on this surface, on another page too.
        void Move(FUIElement& Element, FUIElement& Parent, FUIElement* Before = nullptr);
        NODISCARD RUNTIME_API FUIElement* Resolve(uint64 Handle) const;
        // Builds a node and everything in it, where Owner keeps the node alive for rows that are added later.
        FUIElement* Build(FUIElement& Parent, const FUIMarkupNode& Node, const TSharedPtr<const FUIMarkup>& Owner, FUIElement* Before = nullptr);
        void BuildChildren(FUIElement& Parent, const FUIMarkupNode& Node, const TSharedPtr<const FUIMarkup>& Owner);
        FUIElement* Clone(const FUIElement& Element, FUIElement& Parent, bool bInternal = false, FUIElement* Before = nullptr);

        void Resize(FVector2 InSize, float InDpRatio);
        // Has every prompt show the buttons of what the player holds now.
        void SetDevice(const FUIDevice& InDevice);
        NODISCARD const FUIDevice& GetDevice() const { return Device; }
        // Turns the media rules written for a theme on or off on every page.
        void SetTheme(FName Name, bool bOn);
        NODISCARD TSpan<const FName> GetThemes() const { return Themes; }
        void Update(double InTime);
        // Brings one page up to date outside of the frame, so that its boxes can be read.
        void UpdateDocument(FUIDocument& Document);
        void RequestUpdate(double Delay = 0.0) { NextUpdate = Math::Min(NextUpdate, Time + Delay); }
        // Whether Update has anything to do at that time.
        NODISCARD bool NeedsUpdate(double AtTime) const;

        // Each returns whether the pages used the input.
        bool MouseMove(FVector2 At, uint8 Modifiers = 0);
        bool MouseButton(int32 Button, bool bDown, uint8 Modifiers = 0);
        bool MouseWheel(FVector2 Lines, uint8 Modifiers = 0);
        bool MouseLeave();
        bool Key(EKey Key, bool bDown, uint8 Modifiers = 0);
        bool TextInput(FStringView Text);
        // Text that an input method is still putting together, shown in the focused field until it is typed or emptied. At counts bytes of it.
        bool TextEdit(FStringView Text, int32 At);
        // Fingers scroll what they lie on, and the first one presses and drags like the mouse. Any number may be down at once.
        bool TouchBegin(uint32 Finger, FVector2 At, uint8 Modifiers = 0);
        bool TouchMove(uint32 Finger, FVector2 At, uint8 Modifiers = 0);
        bool TouchEnd(uint32 Finger, FVector2 At, uint8 Modifiers = 0);
        bool TouchCancel(uint32 Finger);

        NODISCARD FUIElement* ElementAt(FVector2 Point, TSpan<const FUIElement* const> Ignore);
        NODISCARD FUIElement* ElementAt(FVector2 Point, const FUIElement* Ignore = nullptr) { return ElementAt(Point, TSpan<const FUIElement* const>(&Ignore, Ignore ? 1 : 0)); }
        NODISCARD FUIElement* GetHovered() const { return Hovered; }
        NODISCARD FUIElement* GetFocused() const { return Focused; }
        NODISCARD FVector2 GetMouse() const { return Mouse; }
        // Whether the mouse is over something it can press or drag.
        NODISCARD bool IsOverTarget() const;
        using FRanked = TVector<TPair<float, FUIElement*>>;
        // Whichever of the elements lie on one side of a box, the nearest first.
        static void RankBeside(FVector2 Middle, FVector2 Half, EUISide Side, TSpan<FUIElement* const> Among, FRanked& Out);
        // The middle of the nearest thing to press on one side of the mouse, scrolled into view.
        NODISCARD TOptional<FVector2> FindTarget(EUISide Side);
        NODISCARD bool IsUsingMouse() const { return Hovered || Pressed || Scroll.Mode == EScrollMode::Auto; }
        // The cursor style under the mouse, or an arrow for the way the page scrolls by itself.
        NODISCARD FName GetCursor() const;
        // Where the focused field types next, as the corner and the size of its caret on the page. Nothing while no field takes text.
        NODISCARD TOptional<FVector4> FindCaret() const;
        bool Focus(FUIElement& Element, bool bVisible = false);
        void Blur(FUIElement& Element);
        void Click(FUIElement& Element);
        // Glides there over the next frames.
        void ScrollBy(FUIElement& Element, FVector2 Distance);
        // Moves a property, a shorthand or a variable's users to a value from wherever they are, and leaves them there.
        bool Animate(FUIElement& Element, FStringView Name, FStringView Value, const FUITransition& Way, int32 Iterations = 1, bool bAlternate = false);
        // Goes on from the end of what Animate started.
        bool AnimateOn(FUIElement& Element, FStringView Name, FStringView Value, float Seconds, FUITween Tween);
        void StopAnimating(FUIElement& Element);

        // Has Trace keep what happens for a tool to show, or stops doing so and drops it.
        RUNTIME_API void Watch(bool bOn);
        // For a change that reaches every page at once.
        void NoteSurface(FStringView What) const;

        using FListener = TFunction<void(FUIElementEvent&)>;

        uint64 Listen(FUIElement& Element, EUIEvent Event, FListener Handler, bool bCapture = false, FName CustomName = {});
        void Unlisten(uint64 Listener);

        struct FListening
        {
            FName Event;
            bool  bCapture = false;
        };

        // What the listeners on an element wait for, where data-event attributes count as well.
        void GatherListeners(const FUIElement& Element, TVector<FListening>& Out) const;
        // The context an element or a listener belongs to.
        NODISCARD static uint32 SlotOf(uint64 Handle) { return uint32(Handle >> kSlotShift); }
        // Returns false when something stopped the event.
        bool Dispatch(FUIElement& Target, FUIElementEvent& Event);
        // A field of the form whose submit event is on its way right now.
        NODISCARD const FString* FindSubmitted(const FUIElement& Form, FName Field) const;
        // For changes noticed while styles and boxes are being worked out, sent once that is done.
        void Queue(FUIElement& Target, FUIElementEvent Event);
        // Null while the picture is still to be loaded, after which For is laid out and drawn again.
        NODISCARD const FUIImage* FindImage(FUIElement& For, FName Path);
        // Returns whether there were any, in which case the pages are up to date with them.
        bool LoadMissingImages();

        // Pages are prepared side by side, and each may add scrollbars or report an event.
        mutable FMutex        Lock;
        FUIResources&         Resources;
        TUniquePtr<FUIModels> Models;
        FVector2              Size{ 0.0f, 0.0f };
        float                 DpRatio = 1.0f;
        double                Time = 0.0;
        // Counts up with every change that can show, so that an unchanged surface is not drawn again.
        uint64                Generation = 1;
        // Receives problems found after a page finished loading.
        TVector<FUIDiagnostic> Problems;
        // Null while nobody is watching.
        TUniquePtr<FUITrace>  Trace;

    private:

        // Gives an element the behavior its tag stands for.
        void AddControl(FUIElement& Element);
        enum class EScrollMode : uint8 { None, Smooth, Auto, Glide };

        struct FScroll
        {
            EScrollMode Mode = EScrollMode::None;
            FUIElement* Target = nullptr;
            FVector2    Start{ 0.0f, 0.0f };
            FVector2    Wanted{ 0.0f, 0.0f };
            FVector2    Done{ 0.0f, 0.0f };
            FVector2    Fraction{ 0.0f, 0.0f };
            FVector2    Speed{ 0.0f, 0.0f };
            double      LastTime = 0.0;
            bool        bMoved = false;
        };

        struct FTouch
        {
            uint32   Finger = 0;
            // Handle of what it scrolls.
            uint64   Target = 0;
            FVector2 Start{ 0.0f, 0.0f };
            FVector2 At{ 0.0f, 0.0f };
            // Since the speed was last worked out.
            FVector2 Moved{ 0.0f, 0.0f };
            FVector2 Speed{ 0.0f, 0.0f };
            double   MovedTime = 0.0;
            bool     bMouse = false;
            bool     bScrolls = false;
            bool     bUsed = false;
        };

        struct FListenerEntry
        {
            uint64    Id = 0;
            EUIEvent  Event = EUIEvent::None;
            bool      bCapture = false;
            FName     Name;
            TSharedPtr<FListener> Handler;
        };

        struct FSlot
        {
            FUIElement* Element = nullptr;
            uint32      Generation = 1;
        };

        // The one tooltip that shows the tooltip attribute of whatever is pointed at.
        struct FTip
        {
            uint64  Element = 0;
            uint64  Owner = 0;
            // Less than zero once a press took it away, until something else is pointed at.
            double  ShowAt = 0.0;
            double  HiddenAt = -1.0;
            FString Text;
        };

        struct FQueuedEvent
        {
            uint64   Target = 0;
            FUIElementEvent Event;
        };

        using FChain = TVector<uint64, 16>;

        void UpdateModels();
        void UpdateDocuments();
        void GatherSheets(FUIDocument& Document, TVector<FUIDiagnostic>& Out);
        // Returns the element that takes what the page puts inside of the template.
        FUIElement* BuildTemplate(FUIElement& Parent, FName Name);
        // Safe to run for different pages at once.
        void PrepareDocument(FUIDocument& Document);
        void FlushQueue();
        void DeliverImages();
        void ReleaseDestroyed();
        void Forget(FUIElement& Element);
        void DefaultAction(FUIElement& Element, FUIElementEvent& Event, bool bWithControl);
        void DocumentAction(FUIDocument& Document, FUIElementEvent& Event);
        NODISCARD FUIElement* NavigateFrom(FUIElement& From, EUISide Side);
        NODISCARD bool IsTarget(const FUIElement& Element) const;
        void GatherTargets(FUIElement& Inside, TVector<FUIElement*>& Out) const;

        NODISCARD FUIElementEvent MouseEvent(EUIEvent Id, uint8 Modifiers, int32 Button = -1) const;
        void UpdateHover(FVector2 OldMouse, uint8 Modifiers);
        void GatherChain(FUIElement* Element, FChain& Out) const;
        void SendDifference(const FChain& From, const FChain& Without, const FUIElementEvent& Event);
        bool MouseDown(int32 Button, uint8 Modifiers);
        bool MouseUp(int32 Button, uint8 Modifiers);
        void EndDrag(uint8 Modifiers);
        void ReleasePress();
        NODISCARD FTouch* FindTouch(uint32 Finger);
        void BeginClone(FVector2 At);
        void MoveClone();
        NODISCARD FUIElement* FindTipOwner() const;
        void UpdateTip();
        void HideTip();
        // Closes every popup a press outside of it takes away.
        void DismissBeside(const FUIElement* PressedOn);
        // Returns whether Escape closed a popup that does not hold the focus.
        bool DismissNewest();
        void AdvanceScroll();
        void ScrollTargetBy(FVector2 Distance);

        FUIDevice                            Device;
        uint32                               Slot = 0;
        TVector<FSlot>                       Slots;
        TVector<uint32>                      FreeSlots;
        TVector<FUIElement*>                 Destroyed;
        TVector<TUniquePtr<FUIDocument>>     Unloaded;
        int32                                DispatchDepth = 0;
        const FUIElementEvent*               Submitting = nullptr;

        TVector<TUniquePtr<FUIDocument>>     Documents;
        TVector<uint64>                      FocusHistory;
        uint64                               NextListener = 1;

        THashMap<uint64, TVector<FListenerEntry>> Listeners;
        THashMap<uint64, uint64>             ListenerOwners;
        TVector<FQueuedEvent>                Queued;
        // Elements that asked for a picture nobody has loaded yet.
        TVector<uint64>                      AwaitingImages;

        FVector2                             Mouse{ 0.0f, 0.0f };
        FVector2                             LastClickAt{ 0.0f, 0.0f };
        double                               LastClickTime = -1.0;
        uint64                               LastClicked = 0;
        FUIElement*                          Hovered = nullptr;
        FUIElement*                          Focused = nullptr;
        FUIElement*                          Pressed = nullptr;
        FUIElement*                          Dragging = nullptr;
        FUIElement*                          DragHovered = nullptr;
        FUIElement*                          DragClone = nullptr;
        FChain                               HoverChain;
        FChain                               PressChain;
        FChain                               DragChain;
        FScroll                              Scroll;
        FTip                                 Tip;
        TVector<FTouch>                      Touches;
        FName                                Cursor;
        TVector<FName>                       Themes;
        bool                                 bMouseInside = false;
        bool                                 bDragStarted = false;
        // Whether what is dragged over hears about it.
        bool                                 bDragTellsOthers = false;
        FVector2                             CloneOffset{ 0.0f, 0.0f };
        double                               NextUpdate = 0.0;
    };
}
