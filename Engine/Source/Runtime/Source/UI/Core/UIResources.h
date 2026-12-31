#pragma once

#include "Containers/FunctionRef.h"
#include "UI/Core/UIDrawing.h"
#include "UI/Core/UIMarkup.h"
#include "UI/Core/UIText.h"

namespace Lumina
{
    struct FUIImage
    {
        FName    Path;
        // In image pixels, zero while the image could not be loaded.
        FVector2 Size{ 0.0f, 0.0f };
        // What the renderer looks the picture up by, which stays the same when the file is reloaded.
        uint32   Index = 0;
        // Made of shapes, so it has no picture of its own and is asked for again at the size it shows at.
        bool     bDrawing = false;
    };

    // Names compared on every change, looked up once.
    struct FUINames
    {
        FName Id{ "id" };
        FName Class{ "class" };
        FName Style{ "style" };
        FName Body{ "body" };
        FName Template{ "template" };
        FName Src{ "src" };
        FName Sprite{ "sprite" };
        FName Rect{ "rect" };
        FName Width{ "width" };
        FName Height{ "height" };
        FName Image{ "img" };
        FName Drawing{ "svg" };
        FName Crop{ "crop-to-content" };
        FName ScrollbarVertical{ "scrollbarvertical" };
        FName ScrollbarHorizontal{ "scrollbarhorizontal" };
        FName ScrollbarCorner{ "scrollbarcorner" };
        FName SliderTrack{ "slidertrack" };
        FName SliderBar{ "sliderbar" };
        FName SliderArrowDec{ "sliderarrowdec" };
        FName SliderArrowInc{ "sliderarrowinc" };
        FName Value{ "value" };
        FName Type{ "type" };
        FName Disabled{ "disabled" };
        FName Checked{ "checked" };
        FName Autofocus{ "autofocus" };
        FName Break{ "br" };
        FName ColSpan{ "colspan" };
        FName RowSpan{ "rowspan" };
        FName Span{ "span" };
        FName DataModel{ "data-model" };
        FName DataFor{ "data-for" };
        FName DataVirtual{ "data-virtual" };
        FName DataKey{ "data-key" };
        FName Spacer{ "spacer" };
        FName SliderProgress{ "sliderprogress" };
        FName Input{ "input" };
        FName TextArea{ "textarea" };
        FName Select{ "select" };
        FName Option{ "option" };
        FName Button{ "button" };
        FName Label{ "label" };
        FName Form{ "form" };
        FName Progress{ "progress" };
        FName Fill{ "fill" };
        FName TabSet{ "tabset" };
        FName Tabs{ "tabs" };
        FName Tab{ "tab" };
        FName Panels{ "panels" };
        FName Panel{ "panel" };
        FName SelectArrow{ "selectarrow" };
        FName SelectValue{ "selectvalue" };
        FName SelectBox{ "selectbox" };
        FName TextView{ "textview" };
        FName Selection{ "selection" };
        FName TextCursor{ "textcursor" };
        FName For{ "for" };
        FName Name{ "name" };
        FName Selected{ "selected" };
        FName Placeholder{ "placeholder" };
        FName MaxLength{ "maxlength" };
        FName Size{ "size" };
        FName Cols{ "cols" };
        FName Rows{ "rows" };
        FName Wrap{ "wrap" };
        FName Min{ "min" };
        FName Max{ "max" };
        FName Step{ "step" };
        FName Orientation{ "orientation" };
        FName Direction{ "direction" };
        FName StartEdge{ "start-edge" };
        FName Handle{ "handle" };
        FName MoveTarget{ "move_target" };
        FName SizeTarget{ "size_target" };
        FName EdgeMargin{ "edge_margin" };
        FName Axis{ "axis" };
        FName HandleX{ "handle_x" };
        FName HandleY{ "handle_y" };
        FName LineBreak{ "linebreak" };
        FName ReadOnly{ "readonly" };
        FName Prompt{ "prompt" };
        FName Action{ "action" };
        FName Show{ "show" };
        FName Key{ "key" };
        FName Pad{ "pad" };
        FName Cap{ "cap" };
        FName InputMode{ "inputmode" };
        FName Layout{ "layout" };
        FName Row{ "row" };
        FName Keys{ "keys" };
        FName Shift{ "shift" };
        FName Press{ "press" };
        FName Numeric{ "numeric" };
        FName Locked{ "locked" };
        FName On{ "on" };
        FName Popup{ "popup" };
        FName Tooltip{ "tooltip" };
        FName TooltipSide{ "tooltip-side" };
        FName Side{ "side" };
        FName Align{ "align" };
        FName Trigger{ "trigger" };
        FName Delay{ "delay" };
        FName Follow{ "follow" };
        FName Open{ "open" };
        FName Closes{ "closes" };
        FName Placed{ "placed" };
    };

    // Files, fonts and pictures shared by every page of every surface.
    class FUIResources
    {
    public:

        using FImageLoader = TFunction<bool(FName Path, FUIImage& Out)>;

        NODISCARD TSharedPtr<const FUIMarkup> FindMarkup(FName Path, TVector<FUIDiagnostic>& Out);
        NODISCARD TSharedPtr<const FUIStyleSheet> FindSheet(FName Path, TVector<FUIDiagnostic>& Out);
        NODISCARD TSharedPtr<const FUIDrawing> FindDrawing(FName Path, TVector<FUIDiagnostic>& Out);
        // Gives a drawing that is in no file a path to find it by, which is the same for the same shapes.
        NODISCARD FName AddDrawing(const FUIMarkupNode& Root, FName Page, TVector<FUIDiagnostic>& Out);
        // The path of a drawing at about the size it shows at.
        NODISCARD static FName SizedPath(FName Drawing, FVector2 Size);
        // The path of a character with colors of its own.
        NODISCARD static FName GlyphPath(int32 Index);
        // Fails for every path that names an asset.
        bool MakePixels(FName Path, FUIPixels& Out);

        // Reads a file again the next time it is needed.
        void Forget(FName Path);
        void ForgetFiles();

        // Null until LoadImages has run, which has to happen on the thread that owns the pages.
        NODISCARD const FUIImage* FindImage(FName Path);
        NODISCARD const FUIImage* LoadImage(FName Path);
        void LoadWantedImages();
        // Looks again for pictures that could not be loaded, as long as Exists says they are there now.
        bool RetryImages(TFunctionRef<bool(FName Path)> Exists);
        void ForEachImage(TFunctionRef<void(const FUIImage& Image)> Function) const;
        // For drawings whose files changed.
        void RedrawDrawings();

        FUINames     Names;
        FUIFonts     Fonts;
        // Applies beneath the sheets of every page.
        FName        BaseSheet;
        FImageLoader ImageLoader;
        // Finds the picture of a button, such as Gamepad/FaceBottom, and nothing when there is none.
        TFunction<FName(FStringView Button)> FindButton;
        // How often anything was painted on any page.
        TAtomic<uint64> NumPainted{ 0 };
        TFunction<FString()>          ReadClipboard;
        TFunction<void(FStringView)>  WriteClipboard;

    private:

        void ReadImage(FUIImage& Image);

        template<typename T>
        struct TFile
        {
            TSharedPtr<const T>    Parsed;
            TVector<FUIDiagnostic> Problems;
        };

        template<typename T, typename TParse>
        TSharedPtr<const T> FindFile(THashMap<FName, TFile<T>>& Files, FName Path, TVector<FUIDiagnostic>& Out, TParse&& Parse);

        FMutex                                 FileLock;
        THashMap<FName, TFile<FUIMarkup>>      Pages;
        THashMap<FName, TFile<FUIStyleSheet>>  Sheets;
        THashMap<FName, TFile<FUIDrawing>>     Drawings;
        THashMap<FName, TSharedPtr<const FUIDrawing>> OwnDrawings;
        mutable FSharedMutex                   ImageLock;
        THashMap<FName, TUniquePtr<FUIImage>>  Images;
        TVector<FName>                         Wanted;
    };
}
