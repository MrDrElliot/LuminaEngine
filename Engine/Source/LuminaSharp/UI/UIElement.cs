using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace LuminaSharp;

// Copyable handle to an element in a loaded UIDocument; calls on an invalid element are safe no-ops.
public readonly unsafe struct UIElement
{
    internal readonly ulong World;
    internal readonly Lumina.SUIElement Handle;

    internal UIElement(ulong World, Lumina.SUIElement Handle)
    {
        this.World = World;
        this.Handle = Handle;
    }

    // Such as one a [Property(Element = "id")] of a data model holds.
    public UIElement(Lumina.CWorld World, Lumina.SUIElement Handle)
        : this(World.WorldHandle, Handle)
    {
    }

    // Indexers and properties hand elements out by readonly ref, which is what lets doc["id"].Text = ... compile.
    internal static ref readonly UIElement Hold(UIElement Value) => ref HeldElement<UIElement>.Hold(Value);

    // False if a query missed or the owning document was closed.
    public bool IsValid => Handle.IsValid;

    // The setter escapes its value, while the getter returns the markup inside.
    public string Text
    {
        get => Rml;
        set { if (IsValid) Lumina.UI.SetInnerRml(Handle, Escape(value)); }
    }

    // Set is not escaped, so pass real markup.
    public string Rml
    {
        get => IsValid ? Lumina.UI.GetInnerRml(Handle) : string.Empty;
        set { if (IsValid) Lumina.UI.SetInnerRml(Handle, value); }
    }

    // Escaped, same as the Text setter.
    public void SetText(string Value)
    {
        if (IsValid)
        {
            Lumina.UI.SetInnerRml(Handle, Escape(Value));
        }
    }

    public string GetAttribute(string Name) => IsValid ? Lumina.UI.GetAttribute(Handle, Name) : string.Empty;

    public void SetAttribute(string Name, string Value)
    {
        if (IsValid)
        {
            Lumina.UI.SetAttribute(Handle, Name, Value);
        }
    }

    public void SetStyle(string Property, string Value)
    {
        if (IsValid)
        {
            Lumina.UI.SetProperty(Handle, Property, Value);
        }
    }

    // A length in density independent pixels, the unit pages are written in.
    public void SetDp(string Property, float Value) => SetStyle(Property, Value.ToString("0.##", System.Globalization.CultureInfo.InvariantCulture) + "dp");

    // A length as a percentage of the parent, where 50 is half.
    public void SetPercent(string Property, float Value) => SetStyle(Property, Value.ToString("0.##", System.Globalization.CultureInfo.InvariantCulture) + "%");

    // Zero is invisible but still laid out, unlike hiding the element.
    public void SetOpacity(float Value) => SetStyle("opacity", Math.Clamp(Value, 0.0f, 1.0f).ToString("0.###", System.Globalization.CultureInfo.InvariantCulture));

    // Reverts to the stylesheet value.
    public void ClearStyle(string Property)
    {
        if (IsValid)
        {
            Lumina.UI.RemoveProperty(Handle, Property);
        }
    }

    public void AddClass(string Class)
    {
        if (IsValid)
        {
            Lumina.UI.SetClass(Handle, Class, true);
        }
    }

    public void RemoveClass(string Class)
    {
        if (IsValid)
        {
            Lumina.UI.SetClass(Handle, Class, false);
        }
    }

    public void ToggleClass(string Class, bool Active)
    {
        if (IsValid)
        {
            Lumina.UI.SetClass(Handle, Class, Active);
        }
    }

    public bool HasClass(string Class) => IsValid && Lumina.UI.IsClassSet(Handle, Class);

    // Chained calls off an indexer need SetVisible, since a struct property cannot be assigned on a non-variable.
    public bool Visible
    {
        set { if (IsValid) Lumina.UI.SetProperty(Handle, "display", value ? "block" : "none"); }
    }

    public void SetVisible(bool Value)
    {
        if (IsValid)
        {
            Lumina.UI.SetProperty(Handle, "display", Value ? "block" : "none");
        }
    }

    public void Focus()
    {
        if (IsValid)
        {
            Lumina.UI.FocusElement(Handle);
        }
    }

    public void Blur()
    {
        if (IsValid)
        {
            Lumina.UI.BlurElement(Handle);
        }
    }

    // Fires click listeners and follows the active state.
    public void Click()
    {
        if (IsValid)
        {
            Lumina.UI.ClickElement(Handle);
        }
    }

    // Border box in document pixels, all zero for an invalid element.
    public (float X, float Y, float Width, float Height) Box
    {
        get
        {
            if (!IsValid)
            {
                return (0, 0, 0, 0);
            }
            Lumina.FVector4 XYWH = Lumina.UI.GetElementBox(Handle);
            return (XYWH.X, XYWH.Y, XYWH.Z, XYWH.W);
        }
    }

    // First descendant matching a CSS selector, or an invalid element.
    public UIElement Query(string Selector) => new(World, IsValid ? Lumina.UI.QuerySelector(Handle, Selector) : default);

    // Every descendant matching a CSS selector, in document order.
    public UIElement[] QueryAll(string Selector) => Wrap(IsValid ? Lumina.UI.QuerySelectorAll(Handle, Selector) : null);

    // This element or the nearest one around it matching a CSS selector.
    public UIElement Closest(string Selector) => new(World, IsValid ? Lumina.UI.FindClosest(Handle, Selector) : default);

    public bool Matches(string Selector) => IsValid && Lumina.UI.MatchesSelector(Handle, Selector);

    // True for the element itself as well.
    public bool Contains(UIElement Other) => IsValid && Lumina.UI.IsElementInside(Other.Handle, Handle);

    public string Tag => IsValid ? Lumina.UI.GetElementTag(Handle) : string.Empty;

    public UIElement Parent => new(World, IsValid ? Lumina.UI.GetParentElement(Handle) : default);

    public UIElement[] Children => Wrap(IsValid ? Lumina.UI.GetChildElements(Handle) : null);

    public UIElement Next => new(World, IsValid ? Lumina.UI.GetNextElement(Handle) : default);

    public UIElement Previous => new(World, IsValid ? Lumina.UI.GetPreviousElement(Handle) : default);

    public UIDocument Document => new(World, IsValid ? Lumina.UI.GetElementDocument(Handle) : default);

    private UIElement[] Wrap(System.Collections.Generic.IReadOnlyList<Lumina.SUIElement>? Handles)
    {
        UIElement[] Elements = new UIElement[Handles?.Count ?? 0];
        for (int Index = 0; Index < Elements.Length; ++Index)
        {
            Elements[Index] = new(World, Handles![Index]);
        }
        return Elements;
    }

    // ---- building ----

    // Adds an empty element at the end of this one.
    public UIElement Add(string Tag) => new(World, IsValid ? Lumina.UI.CreateElement(Handle, Tag) : default);

    // Adds markup to what is inside already, ahead of Before or at the end, and returns the first new element.
    public UIElement AddRml(string Markup, UIElement Before = default) => new(World, IsValid ? Lumina.UI.InsertRml(Handle, Markup, Before.Handle) : default);

    // Puts a copy with everything in it at the end of Parent.
    public UIElement CloneTo(UIElement Parent) => new(World, IsValid ? Lumina.UI.CloneElement(Handle, Parent.Handle) : default);

    public void MoveTo(UIElement Parent, UIElement Before = default)
    {
        if (IsValid)
        {
            Lumina.UI.MoveElement(Handle, Parent.Handle, Before.Handle);
        }
    }

    public void Remove()
    {
        if (IsValid)
        {
            Lumina.UI.RemoveElement(Handle);
        }
    }

    // The element's own tag along with everything in it.
    public string OuterRml => IsValid ? Lumina.UI.GetOuterRml(Handle) : string.Empty;

    // ---- style and motion ----

    // What the element ends up with after every rule, for a property or a --variable.
    public string GetStyle(string Property) => IsValid ? Lumina.UI.GetProperty(Handle, Property) : string.Empty;

    // Moves a property to a value from wherever it is now. A negative count repeats forever.
    public void Animate(string Property, string Value, float Seconds, string Tween = "", int Iterations = 1, bool Alternate = false, float Delay = 0.0f)
    {
        if (IsValid)
        {
            Lumina.UI.AnimateProperty(Handle, Property, Value, Seconds, Tween, Iterations, Alternate, Delay);
        }
    }

    // Goes on to another value once the animation of that property gets to its end.
    public void ThenAnimate(string Property, string Value, float Seconds, string Tween = "")
    {
        if (IsValid)
        {
            Lumina.UI.AddAnimationKey(Handle, Property, Value, Seconds, Tween);
        }
    }

    public void StopAnimations()
    {
        if (IsValid)
        {
            Lumina.UI.StopAnimations(Handle);
        }
    }

    // A state pages have rules for, such as checked.
    public void SetState(string PseudoClass, bool Active)
    {
        if (IsValid)
        {
            Lumina.UI.SetPseudoClass(Handle, PseudoClass, Active);
        }
    }

    public bool HasState(string PseudoClass) => IsValid && Lumina.UI.IsPseudoClassSet(Handle, PseudoClass);

    // What a form control holds, or which tab of a tabset is up.
    public string Value
    {
        get => IsValid ? Lumina.UI.GetElementValue(Handle) : string.Empty;
        set { if (IsValid) Lumina.UI.SetElementValue(Handle, value); }
    }

    // ---- scrolling ----

    public Lumina.FVector2 ScrollOffset => IsValid ? Lumina.UI.GetScrollOffset(Handle) : default;

    // The furthest offset the element can be scrolled to.
    public Lumina.FVector2 ScrollRange => IsValid ? Lumina.UI.GetScrollRange(Handle) : default;

    public void ScrollTo(float X, float Y, bool Smooth = false)
    {
        if (IsValid)
        {
            Lumina.UI.ScrollElementTo(Handle, new Lumina.FVector2(X, Y), Smooth);
        }
    }

    public void ScrollIntoView(Lumina.EUIScrollTo Vertical = Lumina.EUIScrollTo.Nearest, Lumina.EUIScrollTo Horizontal = Lumina.EUIScrollTo.Nearest, bool Smooth = false)
    {
        if (IsValid)
        {
            Lumina.UI.ScrollIntoView(Handle, Vertical, Horizontal, Smooth);
        }
    }

    // Shows a row of a list made with data-for, where this is the element around the rows.
    public void ScrollToRow(int Row, Lumina.EUIScrollTo Place = Lumina.EUIScrollTo.Nearest, bool Smooth = false)
    {
        if (IsValid)
        {
            Lumina.UI.ScrollToRow(Handle, Row, Place, Smooth);
        }
    }

    // ---- text fields ----

    // Selects characters of a text field and puts the cursor behind them, up to the end of the text without an End.
    public bool SelectText(int Begin = 0, int End = -1) => IsValid && Lumina.UI.SelectText(Handle, Begin, End);

    // The first selected character and the one behind the last, the same twice when there is only a cursor. Null for anything but a text field.
    public (int Begin, int End)? SelectedText
    {
        get
        {
            Lumina.FIntVector2 Selected = IsValid ? Lumina.UI.GetTextSelection(Handle) : new Lumina.FIntVector2(-1, -1);
            return Selected.X >= 0 ? (Selected.X, Selected.Y) : null;
        }
    }

    // ---- events ----

    // Sends an event of any name, which bubbles up like the built in ones. False when a listener stopped it.
    public bool Send(string EventType, string Text = "") => IsValid && Lumina.UI.SendEvent(Handle, EventType, Text);

    // The handler runs on the game thread; dispose the subscription before the world tears down, e.g. in OnDetach.
    public UIEventSubscription On(string EventType, Action<UIEvent> Handler)
    {
        if (!IsValid || string.IsNullOrEmpty(EventType))
        {
            return UIEventSubscription.Empty;
        }

        // A struct can't be captured by a lambda, so copy the world handle into a local first.
        ulong WorldId = World;

        // Pages send events outside every script callback, so the handler re-enters the subscriber's context.
        Lumina.CEntityScript? Owner = Engine.ActiveScript;

        Lumina.SUIEventListener Listener = UIWorld.FromHandle(WorldId).UI.AddEventListener(Handle, EventType);
        if (!Listener.IsValid)
        {
            return UIEventSubscription.Empty;
        }

        // Bound through the listener's own delegate, so its destructor releases this handle whichever owner dies first.
        ulong Event = Lumina.UI.GetEventListenerDelegate(Listener);
        DelegateBinding Binding = DelegateBindings.Bind((void*)Event,
            new PayloadInvoker<UIEventData>
            {
                Handler = Data =>
                {
                    using Engine.Scope Scope = Owner != null && !Owner.Entity.IsNull
                        ? Engine.Push(Owner.World, Owner.Entity, Owner)
                        : Engine.Push(UIWorld.FromHandle(WorldId));
                    Handler(new UIEvent(WorldId, Data));
                },
            });

        if (!Binding.IsValid)
        {
            UIWorld.FromHandle(WorldId).UI.RemoveEventListener(Listener);
            return UIEventSubscription.Empty;
        }

        return new UIEventSubscription(WorldId, Listener, Binding);
    }

    public UIEventSubscription OnClick(Action<UIEvent> Handler) => On("click", Handler);

    public UIEventSubscription OnClick(Action Handler) => On("click", _ => Handler());

    private static readonly char[] MarkupChars = { '&', '<', '>' };

    private static string Escape(string Value)
    {
        if (string.IsNullOrEmpty(Value) || Value.IndexOfAny(MarkupChars) < 0)
        {
            return Value ?? string.Empty;
        }
        return Value.Replace("&", "&amp;").Replace("<", "&lt;").Replace(">", "&gt;");
    }
}
