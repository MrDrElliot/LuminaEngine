#pragma once

#include "Containers/Function.h"
#include "Containers/HashTable.h"
#include "Containers/Name.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Core/Math/Matrix/Matrix.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    struct FUIColor
    {
        uint8 R = 0;
        uint8 G = 0;
        uint8 B = 0;
        uint8 A = 0;

        constexpr bool operator==(const FUIColor&) const = default;

        constexpr uint32 Packed() const { return uint32(R) | uint32(G) << 8 | uint32(B) << 16 | uint32(A) << 24; }

        FUIColor Premultiplied(float Opacity) const
        {
            const float Alpha = Math::Clamp(float(A) * Opacity, 0.0f, 255.0f);
            const float Scale = Alpha / 255.0f;
            return FUIColor{ uint8(float(R) * Scale), uint8(float(G) * Scale), uint8(float(B) * Scale), uint8(Alpha) };
        }
    };

    namespace UIColors
    {
        inline constexpr FUIColor White{ 255, 255, 255, 255 };
        inline constexpr FUIColor Black{ 0, 0, 0, 255 };
        inline constexpr FUIColor Transparent{ 0, 0, 0, 0 };
    }

    // X(Enum, CssName, Syntax, Keywords, Default, Flags)
#define LUMINA_UI_PROPERTIES(X) \
    X(MarginTop,            "margin-top",               LengthPercent, "auto", "0px", Layout) \
    X(MarginRight,          "margin-right",             LengthPercent, "auto", "0px", Layout) \
    X(MarginBottom,         "margin-bottom",            LengthPercent, "auto", "0px", Layout) \
    X(MarginLeft,           "margin-left",              LengthPercent, "auto", "0px", Layout) \
    X(PaddingTop,           "padding-top",              LengthPercent, "", "0px", Layout) \
    X(PaddingRight,         "padding-right",            LengthPercent, "", "0px", Layout) \
    X(PaddingBottom,        "padding-bottom",           LengthPercent, "", "0px", Layout) \
    X(PaddingLeft,          "padding-left",             LengthPercent, "", "0px", Layout) \
    X(BorderTopWidth,       "border-top-width",         Length, "", "0px", Layout) \
    X(BorderRightWidth,     "border-right-width",       Length, "", "0px", Layout) \
    X(BorderBottomWidth,    "border-bottom-width",      Length, "", "0px", Layout) \
    X(BorderLeftWidth,      "border-left-width",        Length, "", "0px", Layout) \
    X(BorderTopColor,       "border-top-color",         Color, "", "black", None) \
    X(BorderRightColor,     "border-right-color",       Color, "", "black", None) \
    X(BorderBottomColor,    "border-bottom-color",      Color, "", "black", None) \
    X(BorderLeftColor,      "border-left-color",        Color, "", "black", None) \
    X(BorderTopLeftRadius,  "border-top-left-radius",   LengthPercent, "", "0px", None) \
    X(BorderTopRightRadius, "border-top-right-radius",  LengthPercent, "", "0px", None) \
    X(BorderBottomRightRadius, "border-bottom-right-radius", LengthPercent, "", "0px", None) \
    X(BorderBottomLeftRadius, "border-bottom-left-radius", LengthPercent, "", "0px", None) \
    X(Display,              "display",                  Keyword, "none,block,inline,inline-block,flow-root,flex,inline-flex,table,inline-table,table-row,table-row-group,table-column,table-column-group,table-cell,grid,inline-grid", "inline", Layout) \
    X(Position,             "position",                 Keyword, "static,relative,absolute,fixed", "static", Layout) \
    X(Top,                  "top",                      LengthPercent, "auto", "auto", Layout) \
    X(Right,                "right",                    LengthPercent, "auto", "auto", Layout) \
    X(Bottom,               "bottom",                   LengthPercent, "auto", "auto", Layout) \
    X(Left,                 "left",                     LengthPercent, "auto", "auto", Layout) \
    X(Float,                "float",                    Keyword, "none,left,right", "none", Layout) \
    X(Clear,                "clear",                    Keyword, "none,left,right,both", "none", Layout) \
    X(BoxSizing,            "box-sizing",               Keyword, "content-box,border-box", "content-box", Layout) \
    X(ZIndex,               "z-index",                  Number, "auto", "auto", None) \
    X(Width,                "width",                    LengthPercent, "auto", "auto", Layout) \
    X(MinWidth,             "min-width",                LengthPercent, "", "0px", Layout) \
    X(MaxWidth,             "max-width",                LengthPercent, "none", "none", Layout) \
    X(Height,               "height",                   LengthPercent, "auto", "auto", Layout) \
    X(MinHeight,            "min-height",               LengthPercent, "", "0px", Layout) \
    X(MaxHeight,            "max-height",               LengthPercent, "none", "none", Layout) \
    X(LineHeight,           "line-height",              NumberLengthPercent, "", "1.2", InheritedLayout) \
    X(VerticalAlign,        "vertical-align",           LengthPercent, "baseline,middle,sub,super,text-top,text-bottom,top,center,bottom", "baseline", Layout) \
    X(OverflowX,            "overflow-x",               Keyword, "visible,hidden,auto,scroll", "visible", Layout) \
    X(OverflowY,            "overflow-y",               Keyword, "visible,hidden,auto,scroll", "visible", Layout) \
    X(Clip,                 "clip",                     Number, "auto,none,always", "auto", None) \
    X(Visibility,           "visibility",               Keyword, "visible,hidden", "visible", None) \
    X(TextOverflow,         "text-overflow",            String, "clip,ellipsis", "clip", None) \
    X(BackgroundColor,      "background-color",         Color, "", "transparent", None) \
    X(Color,                "color",                    Color, "", "white", Inherited) \
    X(CaretColor,           "caret-color",              Color, "auto", "auto", Inherited) \
    X(ImageColor,           "image-color",              Color, "", "white", None) \
    X(Opacity,              "opacity",                  Number, "", "1", Inherited) \
    X(FontFamily,           "font-family",              String, "", "", InheritedLayout) \
    X(FontStyle,            "font-style",               Keyword, "normal,italic", "normal", InheritedLayout) \
    X(FontWeight,           "font-weight",              Number, "normal,bold", "normal", InheritedLayout) \
    X(FontSize,             "font-size",                LengthPercent, "", "12px", InheritedLayout) \
    X(FontKerning,          "font-kerning",             Keyword, "auto,normal,none", "auto", InheritedLayout) \
    X(LetterSpacing,        "letter-spacing",           Length, "normal", "normal", InheritedLayout) \
    X(TextAlign,            "text-align",               Keyword, "left,right,center,justify", "left", InheritedLayout) \
    X(TextDecoration,       "text-decoration",          Keyword, "none,underline,overline,line-through", "none", Inherited) \
    X(TextTransform,        "text-transform",           Keyword, "none,capitalize,uppercase,lowercase", "none", InheritedLayout) \
    X(WhiteSpace,           "white-space",              Keyword, "normal,pre,nowrap,pre-wrap,pre-line", "normal", InheritedLayout) \
    X(WordBreak,            "word-break",               Keyword, "normal,break-all,break-word", "normal", InheritedLayout) \
    X(RowGap,               "row-gap",                  LengthPercent, "", "0px", Layout) \
    X(ColumnGap,            "column-gap",               LengthPercent, "", "0px", Layout) \
    X(Cursor,               "cursor",                   String, "", "", Inherited) \
    X(Drag,                 "drag",                     Keyword, "none,drag,drag-drop,block,clone", "none", None) \
    X(TabIndex,             "tab-index",                Keyword, "none,auto", "none", None) \
    X(Focus,                "focus",                    Keyword, "none,auto", "auto", Inherited) \
    X(NavUp,                "nav-up",                   String, "none,auto,horizontal,vertical,tree-order", "none", None) \
    X(NavRight,             "nav-right",                String, "none,auto,horizontal,vertical,tree-order", "none", None) \
    X(NavDown,              "nav-down",                 String, "none,auto,horizontal,vertical,tree-order", "none", None) \
    X(NavLeft,              "nav-left",                 String, "none,auto,horizontal,vertical,tree-order", "none", None) \
    X(ScrollbarMargin,      "scrollbar-margin",         Length, "", "0px", None) \
    X(OverscrollBehavior,   "overscroll-behavior",      Keyword, "auto,contain", "auto", None) \
    X(PointerEvents,        "pointer-events",           Keyword, "none,auto", "auto", Inherited) \
    X(Perspective,          "perspective",              Length, "none", "none", None) \
    X(PerspectiveOriginX,   "perspective-origin-x",     LengthPercent, "left,center,right", "50%", None) \
    X(PerspectiveOriginY,   "perspective-origin-y",     LengthPercent, "top,center,bottom", "50%", None) \
    X(Transform,            "transform",                Transform, "", "none", None) \
    X(TransformOriginX,     "transform-origin-x",       LengthPercent, "left,center,right", "50%", None) \
    X(TransformOriginY,     "transform-origin-y",       LengthPercent, "top,center,bottom", "50%", None) \
    X(TransformOriginZ,     "transform-origin-z",       Length, "", "0px", None) \
    X(Transition,           "transition",               Transition, "", "none", None) \
    X(Animation,            "animation",                Animation, "", "none", None) \
    X(Decorator,            "decorator",                Decorator, "", "none", None) \
    X(MaskImage,            "mask-image",               Decorator, "", "none", None) \
    X(FontEffect,           "font-effect",              FontEffect, "", "none", Inherited) \
    X(Filter,               "filter",                   Filter, "", "none", None) \
    X(BackdropFilter,       "backdrop-filter",          Filter, "", "none", None) \
    X(MixBlendMode,         "mix-blend-mode",           Keyword, "normal,plus-lighter,multiply,screen", "normal", None) \
    X(BoxShadow,            "box-shadow",               BoxShadow, "", "none", None) \
    X(FillImage,            "fill-image",               String, "", "", None) \
    X(AlignContent,         "align-content",            Keyword, "flex-start,flex-end,center,space-between,space-around,space-evenly,stretch", "stretch", Layout) \
    X(AlignItems,           "align-items",              Keyword, "flex-start,flex-end,center,baseline,stretch", "stretch", Layout) \
    X(AlignSelf,            "align-self",               Keyword, "auto,flex-start,flex-end,center,baseline,stretch", "auto", Layout) \
    X(FlexBasis,            "flex-basis",               LengthPercent, "auto", "auto", Layout) \
    X(FlexDirection,        "flex-direction",           Keyword, "row,row-reverse,column,column-reverse", "row", Layout) \
    X(FlexGrow,             "flex-grow",                Number, "", "0", Layout) \
    X(FlexShrink,           "flex-shrink",              Number, "", "1", Layout) \
    X(FlexWrap,             "flex-wrap",                Keyword, "nowrap,wrap,wrap-reverse", "nowrap", Layout) \
    X(JustifyContent,       "justify-content",          Keyword, "flex-start,flex-end,center,space-between,space-around,space-evenly,stretch,normal", "normal", Layout) \
    X(JustifyItems,         "justify-items",            Keyword, "flex-start,flex-end,center,baseline,stretch", "stretch", Layout) \
    X(JustifySelf,          "justify-self",             Keyword, "auto,flex-start,flex-end,center,baseline,stretch", "auto", Layout) \
    X(Order,                "order",                    Number, "", "0", Layout) \
    X(AspectRatio,          "aspect-ratio",             Ratio, "auto", "auto", Layout) \
    X(OutlineWidth,         "outline-width",            Length, "", "0px", None) \
    X(OutlineColor,         "outline-color",            Color, "", "currentcolor", None) \
    X(OutlineOffset,        "outline-offset",           Length, "", "0px", None) \
    X(GridTemplateColumns,  "grid-template-columns",    Tracks, "", "none", Layout) \
    X(GridTemplateRows,     "grid-template-rows",       Tracks, "", "none", Layout) \
    X(GridTemplateAreas,    "grid-template-areas",      Areas, "", "none", Layout) \
    X(GridAutoColumns,      "grid-auto-columns",        Tracks, "", "none", Layout) \
    X(GridAutoRows,         "grid-auto-rows",           Tracks, "", "none", Layout) \
    X(GridAutoFlow,         "grid-auto-flow",           Keyword, "row,column,dense,row dense,column dense", "row", Layout) \
    X(GridRowStart,         "grid-row-start",           GridLine, "auto", "auto", Layout) \
    X(GridColumnStart,      "grid-column-start",        GridLine, "auto", "auto", Layout) \
    X(GridRowEnd,           "grid-row-end",             GridLine, "auto", "auto", Layout) \
    X(GridColumnEnd,        "grid-column-end",          GridLine, "auto", "auto", Layout)

    enum class EUIProp : uint8
    {
#define LUMINA_UI_PROPERTY_ENUM(Enum, ...) Enum,
        LUMINA_UI_PROPERTIES(LUMINA_UI_PROPERTY_ENUM)
#undef LUMINA_UI_PROPERTY_ENUM
        Count
    };

    inline constexpr uint32 kUIPropCount = uint32(EUIProp::Count);

    // The order of every enum below is the keyword order of its property in the table above.
    enum class EUIDisplay : uint8 { None, Block, Inline, InlineBlock, FlowRoot, Flex, InlineFlex, Table, InlineTable, TableRow, TableRowGroup, TableColumn, TableColumnGroup, TableCell, Grid, InlineGrid };
    enum class EUIPosition : uint8 { Static, Relative, Absolute, Fixed };
    enum class EUIFloat : uint8 { None, Left, Right };
    enum class EUIClear : uint8 { None, Left, Right, Both };
    enum class EUIBoxSizing : uint8 { ContentBox, BorderBox };
    enum class EUIVerticalAlign : uint8 { Baseline, Middle, Sub, Super, TextTop, TextBottom, Top, Center, Bottom, Length };
    enum class EUIOverflow : uint8 { Visible, Hidden, Auto, Scroll };
    enum class EUIClip : uint8 { Auto, None, Always, Number };
    enum class EUIKerning : uint8 { Auto, Normal, None };
    enum class EUITextAlign : uint8 { Left, Right, Center, Justify };
    enum class EUITextDecoration : uint8 { None, Underline, Overline, LineThrough };
    enum class EUITextTransform : uint8 { None, Capitalize, Uppercase, Lowercase };
    enum class EUIWhiteSpace : uint8 { Normal, Pre, Nowrap, PreWrap, PreLine };
    enum class EUIWordBreak : uint8 { Normal, BreakAll, BreakWord };
    enum class EUIDrag : uint8 { None, Drag, DragDrop, Block, Clone };
    enum class EUINavigation : uint8 { None, Auto, Horizontal, Vertical, TreeOrder, Target };
    enum class EUIAlign : uint8 { FlexStart, FlexEnd, Center, Baseline, Stretch };
    enum class EUIDistribute : uint8 { FlexStart, FlexEnd, Center, SpaceBetween, SpaceAround, SpaceEvenly, Stretch, Normal };
    enum class EUIFlexDirection : uint8 { Row, RowReverse, Column, ColumnReverse };
    enum class EUIFlexWrap : uint8 { Nowrap, Wrap, WrapReverse };
    enum class EUIBlend : uint8 { Normal, PlusLighter, Multiply, Screen };

    enum class EUIUnit : uint8
    {
        None,
        Keyword,
        Number,
        Percent,
        Px,
        Dp,
        Em,
        Rem,
        Vw,
        Vh,
        Inch,
        Cm,
        Mm,
        Pt,
        Pc,
        X,
        Deg,
        Rad,
        Color,
        String,
        Data,
        // A calculation that mixes units, with the FUICalc as its data.
        Calc,
        // The color property of the element itself.
        CurrentColor,
        Inherit,
        // Text with variables in it, with the FUISourceText as its data.
        Pending,
    };

    NODISCARD constexpr bool IsUILengthUnit(EUIUnit Unit) { return Unit >= EUIUnit::Px && Unit <= EUIUnit::Pc; }

    // The payload of a value too large to sit inside FUIValue, shared by every element it applies to.
    struct FUIValueData
    {
        virtual ~FUIValueData() = default;
        virtual bool Equals(const FUIValueData& Other) const = 0;

        // As it was written, empty for a value halfway through an animation.
        FString Written;
    };

    // Text that is read once the variables in it are known, or what a variable itself stands for.
    struct FUISourceText final : FUIValueData
    {
        // The property or shorthand it was given to.
        FString Name;
        FName   File;

        bool Equals(const FUIValueData& Other) const override { const auto& Source = static_cast<const FUISourceText&>(Other); return Written == Source.Written && Name == Source.Name && File == Source.File; }
    };

    struct FUIValue
    {
        EUIUnit                       Unit = EUIUnit::None;
        FUIColor                      Color;
        float                         Number = 0.0f;
        FName                         Text;
        TSharedPtr<const FUIValueData> Data;

        static FUIValue MakeNumber(float InNumber, EUIUnit InUnit = EUIUnit::Number) { FUIValue Value; Value.Unit = InUnit; Value.Number = InNumber; return Value; }
        static FUIValue MakeKeyword(int32 Index) { return MakeNumber(float(Index), EUIUnit::Keyword); }
        static FUIValue MakeColor(FUIColor InColor) { FUIValue Value; Value.Unit = EUIUnit::Color; Value.Color = InColor; return Value; }

        int32 Keyword() const { return int32(Number); }
        bool IsKeyword() const { return Unit == EUIUnit::Keyword; }
        bool IsLength() const { return IsUILengthUnit(Unit); }

        bool operator==(const FUIValue& Other) const
        {
            return Unit == Other.Unit && Color == Other.Color && Number == Other.Number && Text == Other.Text
                && (Data == Other.Data || (Data && Other.Data && Data->Equals(*Other.Data)));
        }
    };

    struct FUIPropertyDecl
    {
        // Count for a variable, whose name is the text of the value.
        EUIProp  Prop = EUIProp::Count;
        FUIValue Value;
        bool     bImportant = false;

        NODISCARD bool IsVariable() const { return Prop == EUIProp::Count; }
        NODISCARD bool SetsSame(const FUIPropertyDecl& Other) const { return Prop == Other.Prop && (!IsVariable() || Value.Text == Other.Value.Text); }
        NODISCARD RUNTIME_API FStringView GetName() const;
        NODISCARD FStringView SourceText() const { return static_cast<const FUISourceText&>(*Value.Data).Written.View(); }
    };

    // Every variable an element can use, its ancestors' included, with nothing left to look up in the values.
    struct FUIVariables
    {
        THashMap<FName, FString> Values;

        NODISCARD const FString* Find(FName Name) const { return Values.Find(Name); }
        NODISCARD bool operator==(const FUIVariables& Other) const;
        // A variable that depends on itself or on a missing one is left out.
        NODISCARD static TSharedPtr<const FUIVariables> Extend(const FUIVariables* Parent, TSpan<const FUIPropertyDecl> Sheet, TSpan<const FUIPropertyDecl> Inline);
    };

    // A number with a unit inside a payload, resolved where the element's size is known.
    struct FUINumeric
    {
        float   Number = 0.0f;
        EUIUnit Unit = EUIUnit::Px;

        bool operator==(const FUINumeric&) const = default;
    };

    enum class EUITransformKind : uint8 { Matrix, Translate, Scale, Rotate, Skew, Perspective };

    struct FUITransformOp
    {
        EUITransformKind Kind = EUITransformKind::Matrix;
        EUIUnit          Units[3] = { EUIUnit::Number, EUIUnit::Number, EUIUnit::Number };
        // A matrix is column major, a rotation is the axis then radians, everything else is up to three components.
        float            Values[16] = {};

        bool operator==(const FUITransformOp&) const = default;
    };

    struct FUITransformList final : FUIValueData
    {
        TVector<FUITransformOp> Ops;

        bool Equals(const FUIValueData& Other) const override { return Ops == static_cast<const FUITransformList&>(Other).Ops; }
    };

    enum class EUITweenShape : uint8 { None, Back, Bounce, Circular, Cubic, Elastic, Exponential, Linear, Quadratic, Quartic, Quintic, Sine };

    struct FUITween
    {
        EUITweenShape In = EUITweenShape::None;
        EUITweenShape Out = EUITweenShape::Linear;

        RUNTIME_API float operator()(float T) const;
        bool operator==(const FUITween&) const = default;
    };

    struct FUITransition
    {
        EUIProp  Prop = EUIProp::Count;
        FUITween Tween;
        float    Duration = 0.0f;
        float    Delay = 0.0f;
        float    ReverseAdjustment = 0.0f;

        bool operator==(const FUITransition&) const = default;
    };

    struct FUITransitionList final : FUIValueData
    {
        // One entry whose property is Count stands for "all".
        TVector<FUITransition> Transitions;

        bool Equals(const FUIValueData& Other) const override { return Transitions == static_cast<const FUITransitionList&>(Other).Transitions; }
        const FUITransition* Find(EUIProp Prop) const;
    };

    struct FUIAnimationDesc
    {
        FName    Name;
        FUITween Tween;
        float    Duration = 0.0f;
        float    Delay = 0.0f;
        int32    Iterations = 1;
        bool     bAlternate = false;
        bool     bPaused = false;

        bool operator==(const FUIAnimationDesc&) const = default;
    };

    struct FUIAnimationList final : FUIValueData
    {
        TVector<FUIAnimationDesc> Animations;

        bool Equals(const FUIValueData& Other) const override { return Animations == static_cast<const FUIAnimationList&>(Other).Animations; }
    };

    struct FUIBoxShadow
    {
        FUINumeric OffsetX, OffsetY, Blur, Spread;
        FUIColor   Color = UIColors::Black;
        bool       bInset = false;

        bool operator==(const FUIBoxShadow&) const = default;
    };

    struct FUIBoxShadowList final : FUIValueData
    {
        TVector<FUIBoxShadow> Shadows;

        bool Equals(const FUIValueData& Other) const override { return Shadows == static_cast<const FUIBoxShadowList&>(Other).Shadows; }
    };

    enum class EUIFontEffect : uint8 { Shadow, Outline, Glow, Blur };

    struct FUIFontEffect
    {
        EUIFontEffect Kind = EUIFontEffect::Shadow;
        FUINumeric    Width, Blur, OffsetX, OffsetY;
        FUIColor      Color = UIColors::White;

        bool operator==(const FUIFontEffect&) const = default;
    };

    struct FUIFontEffectList final : FUIValueData
    {
        // Back to front, and an outline is the only effect drawn in front of nothing.
        TVector<FUIFontEffect> Effects;

        bool Equals(const FUIValueData& Other) const override { return Effects == static_cast<const FUIFontEffectList&>(Other).Effects; }
    };

    enum class EUIFilter : uint8 { Brightness, Contrast, Invert, Grayscale, Sepia, Saturate, HueRotate, Opacity, Blur, DropShadow };

    struct FUIFilter
    {
        EUIFilter  Kind = EUIFilter::Opacity;
        float      Value = 1.0f;
        FUINumeric Sigma, OffsetX, OffsetY;
        FUIColor   Color;

        bool operator==(const FUIFilter&) const = default;
    };

    struct FUIFilterList final : FUIValueData
    {
        TVector<FUIFilter> Filters;

        bool Equals(const FUIValueData& Other) const override { return Filters == static_cast<const FUIFilterList&>(Other).Filters; }
    };

    enum class EUIBoxArea : uint8 { Margin, Border, Padding, Content, Auto };
    enum class EUIImageFit : uint8 { Fill, Contain, Cover, ScaleNone, ScaleDown, Repeat, RepeatX, RepeatY };
    enum class EUIImageFlip : uint8 { None, Horizontal, Vertical, Both };

    struct FUIImageTile
    {
        FName        Source;
        EUIImageFit  Fit = EUIImageFit::Fill;
        EUIImageFlip Flip = EUIImageFlip::None;
        FUINumeric   Align[2] = { { 50.0f, EUIUnit::Percent }, { 50.0f, EUIUnit::Percent } };

        bool operator==(const FUIImageTile&) const = default;
    };

    struct FUIColorStop
    {
        FUIColor   Color;
        // The unit is None for a stop the browser places on its own.
        FUINumeric At{ 0.0f, EUIUnit::None };

        bool operator==(const FUIColorStop&) const = default;
    };

    enum class EUIDecorator : uint8 { Named, Image, NinePatch, TiledHorizontal, TiledVertical, TiledBox, StraightGradient, LinearGradient, RadialGradient, ConicGradient, Text };
    enum class EUIRadialSize : uint8 { ClosestSide, FarthestSide, ClosestCorner, FarthestCorner, Explicit };

    struct FUIDecorator
    {
        EUIDecorator          Kind = EUIDecorator::Image;
        EUIBoxArea            Area = EUIBoxArea::Auto;
        FName                 Name;
        // The page or sheet it was written in, which relative image paths continue from.
        FName                 File;

        // An image has one, a strip has three from start to end, a box has nine in reading order.
        TVector<FUIImageTile> Tiles;

        // Nine patch, where an edge without a unit counts in image pixels.
        FName                 Inner;
        FUINumeric            Edges[4];

        // Gradients
        TVector<FUIColorStop> Stops;
        bool                  bRepeating = false;
        bool                  bVertical = false;
        bool                  bCircle = false;
        // Bits of the sides a linear gradient runs to, top 1, right 2, bottom 4, left 8, and zero means use the angle.
        uint8                 ToSides = 0;
        EUIRadialSize         RadialSize = EUIRadialSize::FarthestCorner;
        float                 Angle = 0.0f;
        FUINumeric            Size[2];
        FUINumeric            Center[2] = { { 50.0f, EUIUnit::Percent }, { 50.0f, EUIUnit::Percent } };

        // Text
        FString               Text;
        FUIColor              Color;
        bool                  bInheritColor = true;

        bool operator==(const FUIDecorator&) const;
    };

    struct FUIDecoratorList final : FUIValueData
    {
        TVector<FUIDecorator> Decorators;

        bool Equals(const FUIValueData& Other) const override { return Decorators == static_cast<const FUIDecoratorList&>(Other).Decorators; }
    };

    enum class EUILengthKind : uint8 { Px, Percent, Auto, Mixed };

    struct FUILength
    {
        float         Value = 0.0f;
        EUILengthKind Kind = EUILengthKind::Px;
        // A mixed length is Value in pixels plus this many percent, kept between the two limits.
        float         Percent = 0.0f;
        float         Least = -FLT_MAX;
        float         Most = FLT_MAX;

        constexpr bool operator==(const FUILength&) const = default;

        bool IsAuto() const { return Kind == EUILengthKind::Auto; }
        bool IsPx() const { return Kind == EUILengthKind::Px; }

        // Auto resolves to zero, and so does a percentage of a size that is still unknown.
        float Resolve(float Base) const
        {
            switch (Kind)
            {
            case EUILengthKind::Px:      return Value;
            case EUILengthKind::Percent: return Base >= 0.0f ? Value * 0.01f * Base : 0.0f;
            case EUILengthKind::Mixed:   return Base >= 0.0f ? Math::Max(Least, Math::Min(Value + Percent * 0.01f * Base, Most)) : 0.0f;
            default:                     return 0.0f;
            }
        }

        float ResolveOr(float Base, float Fallback) const
        {
            if (Kind == EUILengthKind::Px)
            {
                return Value;
            }
            return Kind != EUILengthKind::Auto && Base >= 0.0f ? Resolve(Base) : Fallback;
        }
    };

    struct FUIUnits;

    enum class EUICalc : uint8 { Value, Add, Subtract, Multiply, Divide, Min, Max };

    // calc(), min(), max() and clamp() with units that only meet once the element is known.
    struct FUICalc final : FUIValueData
    {
        struct FNode
        {
            EUICalc    Kind = EUICalc::Value;
            int16      A = -1;
            int16      B = -1;
            FUINumeric Value;

            bool operator==(const FNode&) const = default;
        };

        // The last one is the result.
        TVector<FNode> Nodes;
        // Stands instead of the nodes for a length that is known already.
        FUILength      Known;

        bool Equals(const FUIValueData& Other) const override { const auto& Calc = static_cast<const FUICalc&>(Other); return Nodes == Calc.Nodes && Known == Calc.Known; }
        // False for what no mixed length can hold, such as the smaller of two different mixtures.
        NODISCARD bool Evaluate(const FUIUnits& Units, FUILength& Out) const;
    };

    // One track of a grid between a least and a most size, where a share of the free space has the unit X.
    struct FUIGridTrack
    {
        enum class EFit : uint8 { Size, Auto, MinContent, MaxContent, Share, FitContent };

        FUINumeric Least, Most;
        EFit       LeastFit = EFit::Auto;
        EFit       MostFit = EFit::Auto;

        bool operator==(const FUIGridTrack&) const = default;
    };

    struct FUIGridTrackList final : FUIValueData
    {
        TVector<FUIGridTrack> Tracks;
        // The tracks that repeat as often as they fit, none when the count is zero.
        int32                 RepeatFirst = 0;
        int32                 RepeatNum = 0;
        // Tracks nothing was placed in are dropped.
        bool                  bRepeatFits = false;

        bool Equals(const FUIValueData& Other) const override { const auto& List = static_cast<const FUIGridTrackList&>(Other); return Tracks == List.Tracks && RepeatFirst == List.RepeatFirst && RepeatNum == List.RepeatNum && bRepeatFits == List.bRepeatFits; }
    };

    struct FUIGridAreas final : FUIValueData
    {
        // Row after row, with no name where a dot was written.
        TVector<FName> Cells;
        int32          NumColumns = 0;

        bool Equals(const FUIValueData& Other) const override { const auto& Areas = static_cast<const FUIGridAreas&>(Other); return Cells == Areas.Cells && NumColumns == Areas.NumColumns; }
    };

    // Where an item starts or ends, as a line counted from one side or as a number of tracks.
    struct FUIGridLine
    {
        FName Area;
        int16 Line = 0;
        int16 Span = 0;

        bool operator==(const FUIGridLine&) const = default;
    };

    enum EUISide : uint8 { UITop, UIRight, UIBottom, UILeft };

    // Everything that decides where boxes go and does not inherit.
    struct FUIBoxStyle
    {
        FUILength        Margin[4];
        FUILength        Padding[4];
        float            Border[4] = {};
        FUILength        Inset[4] = { { 0, EUILengthKind::Auto }, { 0, EUILengthKind::Auto }, { 0, EUILengthKind::Auto }, { 0, EUILengthKind::Auto } };
        FUILength        Width{ 0, EUILengthKind::Auto };
        FUILength        Height{ 0, EUILengthKind::Auto };
        FUILength        MinWidth, MinHeight;
        FUILength        MaxWidth{ FLT_MAX }, MaxHeight{ FLT_MAX };
        FUILength        RowGap, ColumnGap;
        FUILength        FlexBasis{ 0, EUILengthKind::Auto };
        float            FlexGrow = 0.0f;
        float            FlexShrink = 1.0f;
        float            VerticalAlignLength = 0.0f;
        EUIVerticalAlign VerticalAlign = EUIVerticalAlign::Baseline;
        EUIDisplay       Display = EUIDisplay::Inline;
        EUIPosition      Position = EUIPosition::Static;
        EUIFloat         Float = EUIFloat::None;
        EUIClear         Clear = EUIClear::None;
        EUIBoxSizing     BoxSizing = EUIBoxSizing::ContentBox;
        EUIOverflow      OverflowX = EUIOverflow::Visible;
        EUIOverflow      OverflowY = EUIOverflow::Visible;
        EUIDistribute    AlignContent = EUIDistribute::Stretch;
        EUIDistribute    JustifyContent = EUIDistribute::Normal;
        EUIAlign         AlignItems = EUIAlign::Stretch;
        EUIAlign         AlignSelf = EUIAlign::Stretch;
        EUIAlign         JustifyItems = EUIAlign::Stretch;
        EUIAlign         JustifySelf = EUIAlign::Stretch;
        bool             bAlignSelfAuto = true;
        bool             bJustifySelfAuto = true;
        bool             bGridByColumn = false;
        bool             bGridDense = false;
        int16            Order = 0;
        // Width over height, zero for none.
        float            AspectRatio = 0.0f;
        // Row start, column start, row end and column end.
        FUIGridLine      GridLines[4];
        TSharedPtr<const FUIGridTrackList> GridColumns;
        TSharedPtr<const FUIGridTrackList> GridRows;
        TSharedPtr<const FUIGridTrackList> GridAutoColumns;
        TSharedPtr<const FUIGridTrackList> GridAutoRows;
        TSharedPtr<const FUIGridAreas>     GridAreas;
        EUIFlexDirection FlexDirection = EUIFlexDirection::Row;
        EUIFlexWrap      FlexWrap = EUIFlexWrap::Nowrap;

        bool operator==(const FUIBoxStyle&) const = default;

        bool IsOutOfFlow() const { return Position == EUIPosition::Absolute || Position == EUIPosition::Fixed; }
        bool ClipsX() const { return OverflowX != EUIOverflow::Visible; }
        bool ClipsY() const { return OverflowY != EUIOverflow::Visible; }
        bool IsScrollContainer() const { return ClipsX() || ClipsY(); }
        bool IsGrid() const { return Display == EUIDisplay::Grid || Display == EUIDisplay::InlineGrid; }
        bool ArrangesItems() const { return Display == EUIDisplay::Flex || Display == EUIDisplay::InlineFlex || IsGrid(); }
    };

    // The inherited half that text is measured with.
    struct FUIFontStyle
    {
        FName            Family;
        float            Size = 12.0f;
        float            LineHeight = 14.4f;
        // Negative when the line height was given as a length, which children take as it is.
        float            LineHeightFactor = 1.2f;
        float            LetterSpacing = 0.0f;
        uint16           Weight = 400;
        bool             bItalic = false;
        EUIKerning       Kerning = EUIKerning::Auto;
        EUITextAlign     Align = EUITextAlign::Left;
        EUITextTransform Transform = EUITextTransform::None;
        EUIWhiteSpace    WhiteSpace = EUIWhiteSpace::Normal;
        EUIWordBreak     WordBreak = EUIWordBreak::Normal;

        bool operator==(const FUIFontStyle&) const = default;
    };

    // The inherited half that only changes how things look or react.
    struct FUIInkStyle
    {
        FUIColor                            Color = UIColors::White;
        FUIColor                            CaretColor = UIColors::White;
        bool                                bCaretAuto = true;
        bool                                bFocusable = true;
        bool                                bPointerEvents = true;
        EUITextDecoration                   Decoration = EUITextDecoration::None;
        float                               Opacity = 1.0f;
        FName                               Cursor;
        TSharedPtr<const FUIFontEffectList> FontEffects;

        bool operator==(const FUIInkStyle&) const = default;
    };

    // Everything that only changes how an element's own box is drawn.
    struct FUIPaintStyle
    {
        FUIColor                            Background = UIColors::Transparent;
        FUIColor                            BorderColor[4] = { UIColors::Black, UIColors::Black, UIColors::Black, UIColors::Black };
        FUIColor                            ImageColor = UIColors::White;
        // Clockwise from the top left corner, where percentages count in the shorter side.
        FUILength                           Radius[4];
        float                               OutlineWidth = 0.0f;
        float                               OutlineOffset = 0.0f;
        FUIColor                            OutlineColor = UIColors::White;
        bool                                bOutlineInColor = true;
        float                               ZIndex = 0.0f;
        bool                                bZIndexAuto = true;
        bool                                bVisible = true;
        bool                                bTabStop = false;
        bool                                bOverscrollContain = false;
        bool                                bEllipsis = false;
        EUIClip                             Clip = EUIClip::Auto;
        int8                                ClipNumber = 0;
        EUIDrag                             Drag = EUIDrag::None;
        EUIBlend                            Blend = EUIBlend::Normal;
        EUINavigation                       Nav[4] = {};
        FName                               NavTarget[4];
        FName                               OverflowText;
        FName                               FillImage;
        float                               ScrollbarMargin = 0.0f;
        float                               Perspective = 0.0f;
        FUILength                           PerspectiveOrigin[2] = { { 50.0f, EUILengthKind::Percent }, { 50.0f, EUILengthKind::Percent } };
        FUILength                           TransformOrigin[2] = { { 50.0f, EUILengthKind::Percent }, { 50.0f, EUILengthKind::Percent } };
        float                               TransformOriginZ = 0.0f;
        TSharedPtr<const FUITransformList>  Transform;
        TSharedPtr<const FUITransitionList> Transition;
        TSharedPtr<const FUIAnimationList>  Animation;
        TSharedPtr<const FUIDecoratorList>  Decorators;
        TSharedPtr<const FUIDecoratorList>  MaskImage;
        TSharedPtr<const FUIFilterList>     Filter;
        TSharedPtr<const FUIFilterList>     BackdropFilter;
        TSharedPtr<const FUIBoxShadowList>  BoxShadow;

        bool operator==(const FUIPaintStyle&) const = default;

        // Such an element is drawn on its own first and then onto the page as one picture.
        bool NeedsLayer() const { return Filter || MaskImage || Blend != EUIBlend::Normal; }
        // Such an element is the containing block of everything positioned inside it.
        bool ContainsPositioned() const { return Transform || Perspective > 0.0f || BackdropFilter || NeedsLayer(); }
    };

    struct FUIComputedStyle
    {
        FUIBoxStyle   Box;
        FUIFontStyle  Font;
        FUIInkStyle   Ink;
        FUIPaintStyle Paint;
    };

    // What relative units resolve against.
    struct FUIUnits
    {
        float FontSize = 12.0f;
        float RootFontSize = 12.0f;
        float DpRatio = 1.0f;
        float ViewWidth = 0.0f;
        float ViewHeight = 0.0f;

        float Length(float Number, EUIUnit Unit) const;
        float Length(const FUINumeric& Value) const { return Length(Value.Number, Value.Unit); }
        // A percentage is taken from Base and a bare number is already in pixels.
        float Resolve(const FUINumeric& Value, float Base) const;
    };

    namespace UIStyle
    {
        NODISCARD RUNTIME_API EUIProp FindProperty(FStringView Name);
        NODISCARD RUNTIME_API FStringView PropertyName(EUIProp Prop);
        NODISCARD bool IsInherited(EUIProp Prop);
        NODISCARD bool AffectsLayout(EUIProp Prop);

        // Appends every longhand a property or shorthand name stands for.
        bool ExpandProperty(FStringView Name, TVector<EUIProp>& Out);

        NODISCARD RUNTIME_API bool ParseValue(EUIProp Prop, FStringView Text, FUIValue& Out, FName File = {});
        // Handles shorthands, takes image paths relative to File, and leaves Out alone when any part fails to parse.
        NODISCARD RUNTIME_API bool ParseDeclaration(FStringView Name, FStringView Text, TVector<FUIPropertyDecl>& Out, FName File = {});

        NODISCARD RUNTIME_API bool ParseColor(FStringView Text, FUIColor& Out);
        // Works out calculations that end up in a single unit.
        NODISCARD bool ParseNumeric(FStringView Text, FUINumeric& Out);
        // Accepts leading and trailing blanks and returns how many characters the number took, zero when there is none.
        NODISCARD RUNTIME_API int32 ParseFloat(FStringView Text, float& Out);

        // Splits on Separator outside of brackets and quotes, trimming each part and dropping empty ones.
        void SplitTopLevel(FStringView Text, char Separator, TVector<FStringView>& Out);

        // Replaces every var() in a text, false when Find knows one of the names as little as the text has a fallback for it.
        NODISCARD bool Substitute(FStringView Text, TFunctionRef<bool(FName Name, FString& Out)> Find, FString& Out);
        // Reads a pending value with the variables put in.
        NODISCARD bool ReadPending(const FUIPropertyDecl& Pending, const FUIVariables* Variables, FUIPropertyDecl& Out);
        // A backslash makes the character after it part of a name, or the one with that hexadecimal number.
        NODISCARD FName UnescapeName(FStringView Text);
        // How much of a text that begins with a backslash belongs to it.
        NODISCARD int32 EscapeLength(FStringView Text);
        // A shape with where it applies, such as cubic-in-out.
        NODISCARD bool ParseTween(FStringView Text, FUITween& Out);

        // Everything inherited comes from the parent and everything else starts at its initial value.
        void Begin(FUIComputedStyle& Out, const FUIComputedStyle* Parent, FUIUnits& Units);
        // The font size has to be applied first, then the line height and the color, because other values count in them.
        void Apply(FUIComputedStyle& Out, const FUIPropertyDecl& Decl, const FUIComputedStyle* Parent, FUIUnits& Units);
        NODISCARD constexpr uint32 ApplyOrder(EUIProp Prop) { return Prop == EUIProp::FontSize ? 0u : Prop == EUIProp::LineHeight || Prop == EUIProp::Color ? 1u : 2u; }

        // The current value of a property as a declaration, which is what animations start from.
        NODISCARD RUNTIME_API FUIValue Read(const FUIComputedStyle& Style, EUIProp Prop);
        // A value the way a sheet would spell it.
        NODISCARD RUNTIME_API FString ToText(EUIProp Prop, const FUIValue& Value);

        // Size is the border box that percentages count in.
        NODISCARD FMatrix4 MakeMatrix(const FUITransformOp& Op, const FUIUnits& Units, FVector2 Size);

        // Halfway values between two of the same property, false when the two kinds cannot blend.
        NODISCARD bool Interpolate(EUIProp Prop, const FUIValue& From, const FUIValue& To, float T, const FUIUnits& Units, FUIValue& Out);
    }
}
