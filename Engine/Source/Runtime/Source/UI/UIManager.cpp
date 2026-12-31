#include "UI/UIManager.h"

#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Font/Font.h"
#include "Config/UISettings.h"
#include "Containers/Algorithm.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Profiler/Profile.h"
#include "Core/Windows/Window.h"
#include "FileSystem/FileSystem.h"
#include "Input/InputActionMap.h"
#include "Input/InputQuery.h"
#include "Log/Log.h"
#include "Platform/Time/PlatformTime.h"
#include "Renderer/RHITexture.h"
#include "UI/Core/UIControl.h"
#include "UI/UIPreview.h"
#include "UI/UIScreen.h"
#include "UI/UIStructModel.h"
#include "UI/WorldUI.h"
#include "World/Entity/Components/UIPageComponent.h"
#include "World/Entity/Components/WidgetComponent.h"
#include "World/Entity/Systems/SystemSingletons.h"
#include "World/Scene/RenderScene/RenderScene.h"
#include "World/World.h"
#include "World/WorldManager.h"

#if USING(WITH_EDITOR)
#include "Tools/UI/ImGui/ImGuiX.h"
#endif

namespace Lumina
{
    static TConsoleVar<int32> CVarWidgetMaxRendersPerFrame("UI.Widget.MaxRendersPerFrame", 8,
        "How many widgets in a world are drawn per frame at most, while the others show what they showed before. 0 for no limit.");

    static TConsoleVar<int32> CVarWidgetMaxResolution("UI.Widget.MaxResolution", 2048,
        "Longest side in pixels a widget in a world is drawn at when it fills the view, unless its page is laid out larger than that.");

    namespace
    {
        // Editors save a file in several steps, so a page is read again only once nothing changed for this long.
        constexpr double kReloadQuietSeconds = 0.5;
        // One density independent pixel is one pixel at this height.
        constexpr float kNominalHeight = 1080.0f;
        constexpr const char* kDefaultFamily = "Lumina";
        // Cursor styles by the names browsers know them by.
        constexpr TPair<FStringView, EMouseCursor> kCursors[] =
        {
            { "default", EMouseCursor::Default }, { "arrow", EMouseCursor::Default }, { "none", EMouseCursor::None },
            { "text", EMouseCursor::TextEditBeam }, { "vertical-text", EMouseCursor::TextEditBeam },
            { "pointer", EMouseCursor::Hand }, { "help", EMouseCursor::Hand },
            { "grab", EMouseCursor::GrabHand }, { "grabbing", EMouseCursor::GrabHandClosed },
            { "crosshair", EMouseCursor::Crosshairs }, { "cross", EMouseCursor::Crosshairs }, { "cell", EMouseCursor::Crosshairs },
            { "move", EMouseCursor::CardinalCross }, { "all-scroll", EMouseCursor::CardinalCross },
            { "resize", EMouseCursor::ResizeSouthEast }, { "nwse-resize", EMouseCursor::ResizeSouthEast },
            { "nw-resize", EMouseCursor::ResizeSouthEast }, { "se-resize", EMouseCursor::ResizeSouthEast },
            { "nesw-resize", EMouseCursor::ResizeSouthWest }, { "ne-resize", EMouseCursor::ResizeSouthWest }, { "sw-resize", EMouseCursor::ResizeSouthWest },
            { "ew-resize", EMouseCursor::ResizeLeftRight }, { "col-resize", EMouseCursor::ResizeLeftRight },
            { "e-resize", EMouseCursor::ResizeLeftRight }, { "w-resize", EMouseCursor::ResizeLeftRight },
            { "ns-resize", EMouseCursor::ResizeUpDown }, { "row-resize", EMouseCursor::ResizeUpDown },
            { "n-resize", EMouseCursor::ResizeUpDown }, { "s-resize", EMouseCursor::ResizeUpDown },
            { "not-allowed", EMouseCursor::SlashedCircle }, { "no-drop", EMouseCursor::SlashedCircle }, { "unavailable", EMouseCursor::SlashedCircle },
            { "eyedropper", EMouseCursor::EyeDropper },
        };

        EMouseCursor CursorOf(const FUIScreen* Screen, EMouseCursor Otherwise)
        {
            const FName Wanted = Screen ? Screen->Context.GetCursor() : FName();
            const auto* Known = Algo::FindIf(kCursors, [&](const TPair<FStringView, EMouseCursor>& Entry) { return EqualsIgnoreCase(Entry.Key, *Wanted); });
            return !Wanted.IsNone() && Known != std::end(kCursors) ? Known->Value : Otherwise;
        }

        // A font can be an asset as well as a plain file.
        bool ReadFont(FStringView Path, TVector<uint8>& Out)
        {
            const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path);
            if (Data != nullptr && Data->AssetClass == CFont::StaticClass()->GetName())
            {
                CFont* Font = LoadObject<CFont>(Path);
                if (Font && Font->IsValid())
                {
                    Out = Font->GetFontData();
                    return true;
                }
            }
            return VFS::ReadFile(Out, Path);
        }

        struct FWorldPicture
        {
            RHI::FTextureH Texture;
            FUIntVector2   Size{ 0, 0 };
        };

        FWorldPicture FindWorldPicture(const CWorld& World)
        {
            const IRenderScene* Scene = World.GetRenderer();
            const RHI::FTextureH Texture = Scene ? Scene->GetDisplayTexture() : RHI::FTextureH{};
            if (!RHI::IsValid(Texture))
            {
                return {};
            }
            const RHI::FTextureDesc Desc = RHI::GetTextureDesc(Texture);
            return { Texture, FUIntVector2(Desc.Dimension.x, Desc.Dimension.y) };
        }

        FUIntVector2 LayoutSizeOf(const FWorldUI& UI, FUIntVector2 PictureSize)
        {
            return UI.DisplaySize.x > 0 && UI.DisplaySize.y > 0 ? UI.DisplaySize : PictureSize;
        }

        // How many pixels of the view one of the page takes up where the page is nearest.
        float FindWidgetScale(CWorld& World, ECS::FEntity Entity, const SWidgetComponent& Widget)
        {
            const FResolvedSceneView* View = World.GetResolvedView();
            const float ViewHeight = float(FindWorldPicture(World).Size.y);
            if (!View || ViewHeight <= 0.0f)
            {
                return 1.0f;
            }
            constexpr float kNearest = 0.05f;
            const FMatrix4 Matrix = World.GetEntityTransform(Entity).GetMatrix();
            const FVector3 HalfRight = FVector3(Matrix[0]) * Widget.WorldSize.x * 0.5f;
            const FVector3 HalfUp = FVector3(Matrix[1]) * Widget.WorldSize.y * 0.5f;
            const FVector3 Offset = View->ViewVolume.GetViewPosition() - FVector3(Matrix[3]);
            const float Across = Math::Clamp(Math::Dot(Offset, HalfRight) / Math::Max(Math::Dot(HalfRight, HalfRight), FLT_EPSILON), -1.0f, 1.0f);
            const float Along = Math::Clamp(Math::Dot(Offset, HalfUp) / Math::Max(Math::Dot(HalfUp, HalfUp), FLT_EPSILON), -1.0f, 1.0f);
            const float Distance = View->ViewVolume.IsOrthographic() ? 1.0f : Math::Max(Math::Length(Offset - HalfRight * Across - HalfUp * Along), kNearest);
            const float PixelsPerUnit = Math::Abs(View->ViewVolume.GetProjectionMatrix()[1][1]) * ViewHeight * 0.5f / Distance;
            return PixelsPerUnit * Math::Length(HalfUp) * 2.0f / float(Math::Max(1, Widget.DrawHeight));
        }

        #if !defined(LE_SHIPPING)
        // Finds text that spills out of its lines, which is easy to miss while writing a page.
        void CheckLineHeights(const FUIDocument& Document, TVector<FUIDiagnostic>& Out)
        {
            constexpr float kLeastOfFont = 0.75f;
            constexpr int32 kMostWarnings = 8;
            int32 Warnings = 0;
            Document.Root->ForEachBelow([&](const FUIElement& Element)
            {
                const FUIElement* Owner = Element.bText && !Element.Text.View().TrimStartAndEnd().IsEmpty() ? Element.Parent : nullptr;
                const FUIFont* Font = Owner ? Owner->Font : nullptr;
                const float FontHeight = Font ? Font->Ascent + Font->Descent : 0.0f;
                if (Font && Owner->Style.Font.LineHeight < FontHeight * kLeastOfFont && Warnings++ < kMostWarnings)
                {
                    const FUISource& Source = Owner->FindWritten().Written;
                    Out.Add({ .Message = Format("{}: '{}' has a {:.0f}px line-height but its font is {:.0f}px tall, so the text spills out of its box. Raise line-height or lower font-size.",
                        Document.Path, Owner->Describe(), Owner->Style.Font.LineHeight, FontHeight), .Path = Source.Path, .Line = Source.Line });
                }
            });
        }
        #endif
    }

    namespace
    {
        FUIDevice FindDevice(const CWorld& World)
        {
            return FUIDevice{ Input::GetLastUsedDevice(&World) == EInputDevice::Gamepad, Input::GetGamepadFamily(), FInputActionMap::Get().GetSerial() };
        }

        FName FindButtonPicture(FStringView Button)
        {
            const FStringView Own = GetDefault<CUISettings>()->ButtonPictures;
            for (const FStringView Folder : { Own, FStringView("/Engine/Resources/UI/Buttons") })
            {
                if (const FString Path = Format("{}/{}.svg", Folder, Button); !Folder.IsEmpty() && VFS::Exists(Path))
                {
                    return FName(Path);
                }
            }
            return FName();
        }
    }

    FUIManager* FUIManager::TryGet()
    {
        return Global::GEngine ? Global::GEngine->GetUserInterface() : nullptr;
    }

    FUIManager::FUIManager(bool bWithRenderer) : Resources(MakeUnique<FUIResources>()), ModelTypes(MakeUnique<FUIModelTypes>()), StartTime(PlatformTime::Seconds())
    {
        Resources->BaseSheet = "/Engine/Resources/UI/Default.rcss";
        Resources->Fonts.Reader = &ReadFont;
        Resources->FindButton = &FindButtonPicture;
        // Without a window there is no desktop to share a clipboard with.
        Resources->ReadClipboard = [this] { return Windowing::TryGetPrimaryWindowHandle() ? Windowing::GetClipboardText() : OwnClipboard; };
        Resources->WriteClipboard = [this](FStringView Text)
        {
            if (Windowing::TryGetPrimaryWindowHandle())
            {
                Windowing::SetClipboardText(FString(Text));
            }
            else
            {
                OwnClipboard = FString(Text);
            }
        };
        if (bWithRenderer)
        {
            Renderer = MakeUnique<FUIRenderer>(*Resources);
        }

        constexpr const char* kDefaultFonts[] = { "/Engine/Resources/UI/Fonts/LatoLatin-Regular.ttf", "/Engine/Resources/Fonts/Lexend/Lexend-Regular.ttf" };
        const bool bHasFont = Algo::AnyOf(kDefaultFonts, [this](const char* Path) { return LoadFont(Path, kDefaultFamily, 0, false, true); });
        if (!bHasFont)
        {
            LOG_ERROR("[UI] There is no default font, so pages that do not name their own show no text. Check that the engine's content is mounted.");
        }
        LoadFont("/Engine/Resources/Fonts/JetbrainsMono/JetBrainsMono-ExtraBold.ttf", FName(), 0, false, false);
        LoadFont("/Engine/Resources/Fonts/JetbrainsMono/JetBrainsMono-Bold.ttf", FName(), 0, false, false);
        LoadProjectFonts();
        FileChangedHandle = FCoreDelegates::OnContentFileModified.AddLambda([this](FStringView Path) { FileChanged(Path); });
    }

    FUIManager::~FUIManager()
    {
        FCoreDelegates::OnContentFileModified.Remove(FileChangedHandle);
        Screens.Reset();
    }

    bool FUIManager::LoadFont(FStringView Path, FName Family, uint16 Weight, bool bItalic, bool bFallback)
    {
        FUIFontFace Face;
        Face.Path = FString(Path);
        Face.Family = Family;
        Face.Weight = Weight;
        Face.bItalic = bItalic;
        Face.bFallback = bFallback;
        TVector<FUIDiagnostic> Problems;
        const bool bLoaded = Resources->Fonts.Load(Face, Problems);
        Report(Problems);
        return bLoaded;
    }

    void FUIManager::LoadProjectFonts()
    {
        constexpr uint16 kNormal = 400;
        constexpr uint16 kBold = 700;
        FRecursiveScopeLock Guard(PageLock);
        const int32 NumBefore = ProjectFonts.Num();
        for (const SUIFontFace& Face : GetDefault<CUISettings>()->FontFaces)
        {
            FString Key = Format("{}|{}|{}|{}|{}", Face.Path, Face.Family, Face.bBold, Face.bItalic, Face.bFallback);
            if (Face.Path.IsEmpty() || ProjectFonts.Contains(Key))
            {
                continue;
            }
            LoadFont(Face.Path, FName(Face.Family), Face.bBold ? kBold : kNormal, Face.bItalic, Face.bFallback);
            ProjectFonts.Add(Move(Key));
        }
        if (ProjectFonts.Num() != NumBefore)
        {
            for (const auto& [Id, Screen] : Screens)
            {
                Screen->Context.ReloadStyles();
            }
        }
    }

    FUIKnownProblem& FUIManager::Remember(const FUIDiagnostic& Problem)
    {
        constexpr int32 kMostRemembered = 128;
        Problem.bError ? LOG_ERROR("[UI] {}", Problem.Message) : LOG_WARN("[UI] {}", Problem.Message);
        FUIKnownProblem* Known = Algo::FindIf(KnownProblems, [&](const FUIKnownProblem& Entry) { return Entry.Message == Problem.Message; });
        if (Known == KnownProblems.end())
        {
            if (KnownProblems.Num() >= kMostRemembered)
            {
                KnownProblems.RemoveAt(0);
            }
            Known = &KnownProblems.AddGetRef({ .bError = Problem.bError, .Message = Problem.Message });
            Known->Path = Problem.Path;
        }
        ++Known->Times;
        Known->Line = Problem.Line;
        Known->LastTime = PlatformTime::Seconds();
        return *Known;
    }

    void FUIManager::Report(TVector<FUIDiagnostic>& Problems)
    {
        for (const FUIDiagnostic& Problem : Problems)
        {
            [[maybe_unused]] FUIKnownProblem& Known = Remember(Problem);
            #if USING(WITH_EDITOR)
            constexpr double kMutedSeconds = 10.0;
            if (Known.LastShown == 0.0 || Known.LastTime - Known.LastShown > kMutedSeconds)
            {
                Known.LastShown = Known.LastTime;
                ImGuiX::Notifications::NotifyInternal(Problem.bError ? ImGuiX::Notifications::EType::Error : ImGuiX::Notifications::EType::Warning, Problem.Message);
            }
            #endif
        }
        Problems.Reset();
    }

    FUIScreen* FUIManager::FindScreen(uint32 Id) const
    {
        const TUniquePtr<FUIScreen>* Found = Screens.Find(Id);
        return Found ? Found->Get() : nullptr;
    }

    FUIScreen* FUIManager::FindScreen(const CWorld* World) const
    {
        const FWorldUI* UI = World ? World->GetUIState() : nullptr;
        return UI ? FindScreen(UI->Screen) : nullptr;
    }

    FUIScreen* FUIManager::OpenScreen(CWorld* World)
    {
        FWorldUI* UI = World ? World->GetUIState() : nullptr;
        if (!UI)
        {
            return nullptr;
        }
        if (FUIScreen* Existing = FindScreen(UI->Screen))
        {
            return Existing;
        }
        FUIScreen* Screen = CreateScreen(UI);
        UI->Screen = Screen->Id;
        return Screen;
    }

    FUIScreen* FUIManager::CreateScreen(const FWorldUI* UI)
    {
        LUMINA_ASSERT(Screens.Num() + 1 < int32(FUIContext::kMostSlots));
        FScopeLock Guard(DrawLock);
        // Numbers are used again as late as possible, since a stale handle may still name the old one.
        do
        {
            LastScreen = LastScreen % (FUIContext::kMostSlots - 1) + 1;
        }
        while (Screens.Contains(LastScreen));
        TUniquePtr<FUIScreen>& Screen = Screens.FindOrAdd(LastScreen);
        Screen = MakeUnique<FUIScreen>(*this, LastScreen);
        if (UI)
        {
            for (const auto& [Name, Function] : UI->Functions)
            {
                Screen->Context.Models->AddFunction(Name, Function);
            }
        }
        return Screen.Get();
    }

    void FUIManager::DestroyScreen(uint32 Id)
    {
        TUniquePtr<FUIScreen> Gone;
        {
            FScopeLock Guard(DrawLock);
            if (TUniquePtr<FUIScreen>* Found = Screens.Find(Id))
            {
                Gone = Move(*Found);
                Screens.Remove(Id);
            }
        }
    }

    void FUIManager::ForgetWorld(CWorld& World)
    {
        FRecursiveScopeLock Guard(PageLock);
        if (FWorldUI* UI = World.GetUIState())
        {
            UI->Pages.Forget();
            DestroyScreen(UI->Screen);
            UI->Screen = 0;
            UI->InlinePage = 0;
            UI->Keyboard = FUIKeyboard();
        }
    }

    void FUIManager::FileChanged(FStringView Path)
    {
        const bool bPage = Path.EndsWith(".rml");
        if (bPage || Path.EndsWith(".rcss") || Path.EndsWith(".svg"))
        {
            if (bPage)
            {
                ChangedPages.Lock()->AddUnique(FString(Path));
            }
            LastFileChange = PlatformTime::Cycles();
        }
    }

    void FUIManager::ReloadChangedFiles()
    {
        const uint64 Changed = LastFileChange;
        if (Changed == 0 || PlatformTime::ToSeconds(PlatformTime::Cycles() - Changed) < kReloadQuietSeconds)
        {
            return;
        }
        LastFileChange = 0;
        Resources->ForgetFiles();
        Resources->RedrawDrawings();
        for (const auto& [Id, Screen] : Screens)
        {
            Screen->Context.ReloadStyles();
            Screen->Context.ImagesChanged();
        }
        TVector<FString> Pages;
        {
            auto Waiting = ChangedPages.Lock();
            std::swap(Pages, *Waiting);
        }
        if (Pages.Num() > 0 && Global::GWorldManager)
        {
            Global::GWorldManager->ForEachWorld([&](CWorld& World)
            {
                if (FWorldUI* UI = World.GetUIState())
                {
                    UI->Pages.FilesChanged(Pages);
                }
                World.View<ECS::Write<SWidgetComponent>>().ForEach([&](ECS::FEntity, ECS::TMut<SWidgetComponent> Widget)
                {
                    Widget.BypassChangeDetection().Runtime.Page.FilesChanged(Pages);
                });
            });
        }
    }

    bool FUIManager::RefreshPage(CWorld& World, ECS::FEntity Entity, FUIScreen& Screen, FUILoadedPage& Page, FStringView Path)
    {
        ModelTypes->Refresh();
        ECS::FRegistry& Registry = World.GetEntityRegistry();
        TVector<const FUIModelTypes::FEntry*, 8> Found;
        for (const FUIModelTypes::FEntry& Entry : ModelTypes->GetEntries())
        {
            const ECS::FSparseSet* Pool = Registry.FindStorage(Entry.Id);
            if (Pool && Pool->Contains(Entity))
            {
                Found.Add(&Entry);
                Path = Path.IsEmpty() ? Entry.Document.View() : Path;
            }
        }
        bool bSame = !Page.bStale && Page.Path.View() == Path && Page.Models.Num() == Found.Num();
        for (int32 Index = 0; Index < Found.Num() && bSame; ++Index)
        {
            bSame = Page.Models[Index]->Shows(*Found[Index]);
        }
        if (bSame)
        {
            for (const TSharedPtr<FUIStructModel>& Model : Page.Models)
            {
                Model->Poll();
            }
            return false;
        }

        ClosePage(Screen, Page);
        Page.bStale = false;
        Page.Path = FString(Path);
        if (Path.IsEmpty())
        {
            return true;
        }
        TVector<TSharedPtr<FUIModel>> Models;
        for (const FUIModelTypes::FEntry* Entry : Found)
        {
            Page.Models.Add(MakeShared<FUIStructModel>(*Entry, Registry, Entity));
            Models.Add(Page.Models.Last());
        }
        if (const FUIDocument* Loaded = Screen.Load(FName(Path), Models))
        {
            Page.Document = Loaded->Root->Handle;
            for (const TSharedPtr<FUIStructModel>& Model : Page.Models)
            {
                Model->FindElements(*Loaded);
            }
            ECS::SendEventIfRead(&World.GetEventQueues(), SUIPageLoadedEvent{ Entity, { Page.Document } });
        }
        return true;
    }

    void FUIManager::ClosePage(FUIScreen& Screen, FUILoadedPage& Page)
    {
        if (FUIDocument* Loaded = Screen.Context.ResolveDocument(Page.Document))
        {
            Screen.Context.Unload(*Loaded);
        }
        Page.Forget();
    }

    void FUIManager::AddFunction(CWorld& World, FName Name, FUIFunction Function)
    {
        FRecursiveScopeLock Guard(PageLock);
        FWorldUI* UI = World.GetUIState();
        if (!UI)
        {
            return;
        }
        const auto AddTo = [&](FUIScreen* Screen)
        {
            if (Screen)
            {
                Screen->Context.Models->AddFunction(Name, Function);
            }
        };
        AddTo(FindScreen(UI->Screen));
        World.View<const SWidgetComponent>().ForEach([&](ECS::FEntity, const SWidgetComponent& Widget) { AddTo(FindScreen(Widget.Runtime.Screen)); });
        if (Function)
        {
            UI->Functions[Name] = Move(Function);
        }
        else
        {
            UI->Functions.Remove(Name);
        }
    }

    void FUIManager::TickWorld(CWorld& World)
    {
        LUMINA_PROFILE_SCOPE();
        FRecursiveScopeLock Guard(PageLock);
        FWorldUI* UI = World.GetUIState();
        if (!UI)
        {
            return;
        }
        ReloadChangedFiles();
        TrimGlyphs();
        if (Renderer && Renderer->RefreshImages())
        {
            for (const auto& [Id, Screen] : Screens)
            {
                Screen->Context.ImagesChanged();
            }
        }

        UI->Pages.Follow(*this, World);
        UI->Keyboard.Follow(World);
        if (FUIScreen* Screen = FindScreen(UI->Screen))
        {
            const FWorldPicture Picture = FindWorldPicture(World);
            const FUIntVector2 Size = RHI::IsValid(Picture.Texture) ? LayoutSizeOf(*UI, Picture.Size) : FUIntVector2(uint32(Screen->Context.Size.x), uint32(Screen->Context.Size.y));
            TickScreen(*Screen, Size, Math::Max(1.0f, float(Size.y) / kNominalHeight), FindDevice(World));
        }
        UI->WidgetPointer.Follow(World);
        TickWidgets(World, *UI);
    }

    void FUIManager::TickScreen(FUIScreen& Screen, FUIntVector2 Size, float DpRatio, const FUIDevice& Device)
    {
        Screen.Context.SetDevice(Device);
        Screen.Context.Resize(FVector2(float(Size.x), float(Size.y)), DpRatio);
        UpdateScreen(Screen);
    }

    void FUIManager::TrimGlyphs()
    {
        if (!Renderer)
        {
            return;
        }
        Resources->Fonts.Trim([this]
        {
            LUMINA_PROFILE_SECTION("UI::TrimGlyphs");
            // Pages that hear about it may open and close others.
            TVector<uint32> Ids;
            Screens.GenerateKeyArray(Ids);
            for (const uint32 Id : Ids)
            {
                if (FUIScreen* Screen = FindScreen(Id))
                {
                    Screen->Context.PaintAgain();
                    UpdateScreen(*Screen);
                }
            }
        });
    }

    void FUIManager::UpdateScreen(FUIScreen& Screen)
    {
        FUIContext& Context = Screen.Context;
        const PlatformTime::FStopwatch Stopwatch;
        const uint64 Before = Context.Generation;
        const double Now = PlatformTime::Seconds() - StartTime;
        if (Context.NeedsUpdate(Now))
        {
            LUMINA_PROFILE_SECTION("UI::Update");
            Context.Update(Now);
            #if !defined(LE_SHIPPING)
            TVector<FUIDiagnostic> Spilling;
            for (const uint64 Page : Screen.Unchecked)
            {
                if (const FUIDocument* Document = Context.ResolveDocument(Page))
                {
                    CheckLineHeights(*Document, Spilling);
                }
            }
            for (const FUIDiagnostic& Problem : Spilling)
            {
                std::ignore = Remember(Problem);
            }
            #endif
            Screen.Unchecked.Reset();
        }
        if (Context.Problems.Num() > 0)
        {
            if (Screen.bMadeUpData)
            {
                Context.Problems.RemoveAll([](const FUIDiagnostic& Problem) { return Problem.bAboutData; });
            }
            Report(Context.Problems);
        }
        const bool bRecords = Renderer && Context.Generation != Screen.RecordedGeneration;
        if (bRecords)
        {
            LUMINA_PROFILE_SECTION("UI::Record");
            Screen.Recorder.Record(Context, Screen.Recorded);
            Screen.RecordedGeneration = Context.Generation;
        }
        else if (!Renderer)
        {
            // Nothing else ever takes the mark away, and a page that has it is worked out every frame.
            for (const TUniquePtr<FUIDocument>& Document : Context.GetDocuments())
            {
                Document->bPaintDirty = false;
            }
        }
        if (Context.Trace)
        {
            Context.Trace->Finish(Now, bRecords || Context.Generation != Before ? &Screen.Recorded : nullptr, float(Stopwatch.ElapsedMilliseconds()));
        }
        if (bRecords)
        {
            FScopeLock Guard(DrawLock);
            std::swap(Screen.Surface.List, Screen.Recorded);
            Screen.Surface.MarkChanged();
            Screen.bNeedsDraw = true;
        }
    }

    void FUIManager::DrawTo(FUIScreen& Screen, RHI::FCmdListH List, RHI::FTextureH Target, FUIntVector2 Size, bool bClear)
    {
        const FVector4 Transparent(0.0f, 0.0f, 0.0f, 0.0f);
        Renderer->Draw(List, Screen.Surface, { .Texture = Target, .Size = Size, .Clear = bClear ? &Transparent : nullptr });
        Screen.bNeedsDraw = false;
    }

    void FUIManager::RenderWorld(const CWorld& World, RHI::FCmdListH List)
    {
        FScopeLock Guard(DrawLock);
        FUIScreen* Screen = Renderer ? FindScreen(&World) : nullptr;
        const FWorldPicture Picture = Screen ? FindWorldPicture(World) : FWorldPicture{};
        if (RHI::IsValid(Picture.Texture) && Screen->Surface.List.Commands.Num() > 0)
        {
            DrawTo(*Screen, List, Picture.Texture, Picture.Size, false);
        }
    }

    void FUIManager::TickWidgets(CWorld& World, FWorldUI& UI)
    {
        UI.WidgetJobs.Reset();
        World.View<ECS::Write<SWidgetComponent>>().ForEach([&](ECS::FEntity Entity, ECS::TMut<SWidgetComponent> Widget)
        {
            TickWidget(World, UI, Entity, Widget.BypassChangeDetection());
        });
    }

    FUIScreen& FUIManager::OpenWidgetScreen(const FWorldUI* UI, FWidgetRuntime& Widget)
    {
        FUIScreen* Screen = FindScreen(Widget.Screen);
        if (!Screen)
        {
            Screen = CreateScreen(UI);
            Widget.Screen = Screen->Id;
        }
        return *Screen;
    }

    FUIDocument* FUIManager::OpenWidgetPage(CWorld& World, ECS::FEntity Entity, SWidgetComponent& Widget)
    {
        FRecursiveScopeLock Guard(PageLock);
        FWidgetRuntime& Runtime = Widget.Runtime;
        FUIScreen& Screen = OpenWidgetScreen(World.GetUIState(), Runtime);
        const bool bLoaded = RefreshPage(World, Entity, Screen, Runtime.Page, Widget.DocumentPath.ResolvePath());
        FUIDocument* Page = Screen.Context.ResolveDocument(Runtime.Page.Document);
        if (Page && bLoaded)
        {
            Page->FillScreen();
            Screen.Context.Show(*Page);
        }
        return Page;
    }

    bool FUIManager::FitWidgetTarget(const FWorldUI& UI, SWidgetComponent& Widget, float Scale)
    {
        constexpr float kSteps[] = { 0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f };
        // Between these a texture is kept, so a page that looks almost as large as the next step does not change all the time.
        constexpr float kTooCoarse = 1.15f;
        constexpr float kTooFine = 0.45f;
        FWidgetRuntime& Runtime = Widget.Runtime;
        const bool bExists = Runtime.Target.IsValid();
        const int32 Budget = CVarWidgetMaxRendersPerFrame.GetValue();
        if (bExists && Budget > 0 && UI.WidgetJobs.Num() >= Budget)
        {
            return false;
        }
        const FVector2 Page(float(Math::Max(1, Widget.DrawWidth)), float(Math::Max(1, Widget.DrawHeight)));
        const float Finest = Math::Max(1.0f, float(CVarWidgetMaxResolution.GetValue()) / Math::Max(Page.x, Page.y));
        const float Wanted = Math::Min(Scale, Finest);
        float Detail = Runtime.Detail;
        if (!bExists || Wanted > Detail * kTooCoarse || Wanted < Detail * kTooFine)
        {
            const float* Step = Algo::FindIf(kSteps, [&](float Entry) { return Wanted <= Entry * kTooCoarse; });
            Detail = Math::Min(Step != std::end(kSteps) ? *Step : kSteps[std::size(kSteps) - 1], Finest);
        }
        const FUIntVector2 Size(uint32(Math::Ceil(Page.x * Detail)), uint32(Math::Ceil(Page.y * Detail)));
        if (bExists && Runtime.BuiltSize == Size)
        {
            return false;
        }
        RHI::FManagedTexture Made = RHI::Textures::Create({ .Width = Size.x, .Height = Size.y, .Format = EFormat::RGBA8_UNORM, .bRenderTarget = true, .DebugName = "UI.Widget" });
        if (!Made.IsValid())
        {
            return false;
        }
        if (bExists)
        {
            RHI::Textures::Release(Runtime.Target);
        }
        Runtime.Target = Move(Made);
        Runtime.ResourceID = int32(Runtime.Target.SampledSlot);
        Runtime.BuiltSize = Size;
        Runtime.Detail = Detail;
        FUIScreen& Screen = OpenWidgetScreen(&UI, Runtime);
        Screen.Recorder.Detail = Detail;
        Screen.RecordedGeneration = FUIScreen::kNeverRecorded;
        return bExists;
    }

    void FUIManager::TickWidget(CWorld& World, FWorldUI& UI, ECS::FEntity Entity, SWidgetComponent& Widget)
    {
        FWidgetRuntime& Runtime = Widget.Runtime;
        if (Runtime.Target.IsValid() && !Runtime.bVisible)
        {
            return;
        }
        std::ignore = OpenWidgetPage(World, Entity, Widget);
        FUIScreen& Screen = OpenWidgetScreen(&UI, Runtime);
        const bool bReplaced = Renderer && FitWidgetTarget(UI, Widget, FindWidgetScale(World, Entity, Widget));

        constexpr float kLeastRatio = 0.1f;
        const FUIntVector2 Size(uint32(Math::Max(1, Widget.DrawWidth)), uint32(Math::Max(1, Widget.DrawHeight)));
        TickScreen(Screen, Size, Math::Max(kLeastRatio, float(Size.y) / kNominalHeight), FindDevice(World));
        if (Runtime.Target.IsValid() && (Screen.bNeedsDraw || Screen.Surface.HasBrushes()))
        {
            UI.WidgetJobs.Emplace(Runtime.Screen, Runtime.Target.Texture, Runtime.BuiltSize, bReplaced);
        }
    }

    void FUIManager::RenderWidgets(const CWorld& World, RHI::FCmdListH List)
    {
        FScopeLock Guard(DrawLock);
        FWorldUI* UI = Renderer ? World.GetUIState() : nullptr;
        if (!UI || UI->WidgetJobs.IsEmpty())
        {
            return;
        }
        const int32 NumJobs = UI->WidgetJobs.Num();
        const int32 Budget = CVarWidgetMaxRendersPerFrame.GetValue();
        const int32 NumDrawn = Budget > 0 ? Math::Min(NumJobs, Budget) : NumJobs;
        const uint32 Start = UI->NextWidgetRenderStart(uint32(NumJobs));
        // The frame before may still be reading what is drawn over here.
        RHI::CmdBarrier(List, RHI::EStageFlags::PixelShader, RHI::EStageFlags::RasterColorOut);
        for (int32 Index = 0; Index < NumJobs; ++Index)
        {
            const FWidgetRenderJob& Job = UI->WidgetJobs[int32((Start + uint32(Index)) % uint32(NumJobs))];
            FUIScreen* Screen = Index < NumDrawn || Job.bReplaced ? FindScreen(Job.Screen) : nullptr;
            if (Screen)
            {
                DrawTo(*Screen, List, Job.Target, Job.Size, true);
            }
        }
        RHI::CmdBarrier(List, RHI::EStageFlags::RasterColorOut, RHI::EStageFlags::PixelShader);
    }

    void FUIManager::ReleaseWidget(CWorld& World, FWidgetRuntime& Widget)
    {
        FRecursiveScopeLock Guard(PageLock);
        if (FWorldUI* UI = World.GetUIState())
        {
            FScopeLock Drawing(DrawLock);
            UI->WidgetJobs.RemoveAll([&](const FWidgetRenderJob& Job) { return Job.Screen == Widget.Screen; });
        }
        // Closing a page can still run its commands, and the components they are for are going.
        Widget.Page.Forget();
        DestroyScreen(Widget.Screen);
        if (Widget.Target.IsValid())
        {
            RHI::Textures::Release(Widget.Target);
        }
        const bool bVisible = Widget.bVisible;
        Widget = FWidgetRuntime();
        Widget.bVisible = bVisible;
    }

    void FUIManager::TickPreviews()
    {
        FRecursiveScopeLock Guard(PageLock);
        for (FUIPreview* Preview : Previews)
        {
            if (FUIScreen* Screen = FindScreen(Preview->Screen); Screen && RHI::IsValid(Preview->Target))
            {
                Preview->Poll();
                TickScreen(*Screen, Preview->Size, Preview->Scale, FUIDevice());
            }
        }
    }

    void FUIManager::RenderPreviews(RHI::FCmdListH List)
    {
        FScopeLock Guard(DrawLock);
        bool bDrawn = false;
        for (const FUIPreview* Preview : Previews)
        {
            FUIScreen* Screen = Renderer ? FindScreen(Preview->Screen) : nullptr;
            if (Screen && RHI::IsValid(Preview->Target) && (Screen->bNeedsDraw || Screen->Surface.HasBrushes()))
            {
                if (!bDrawn)
                {
                    RHI::CmdBarrier(List, RHI::EStageFlags::PixelShader, RHI::EStageFlags::RasterColorOut);
                }
                DrawTo(*Screen, List, Preview->Target, Preview->Size, true);
                bDrawn = true;
            }
        }
        if (bDrawn)
        {
            RHI::CmdBarrier(List, RHI::EStageFlags::RasterColorOut, RHI::EStageFlags::PixelShader);
        }
    }

    bool FUIManager::ShowInlinePage(CWorld& World, FStringView Markup, FStringView Path)
    {
        FRecursiveScopeLock Guard(PageLock);
        FUIScreen* Screen = Markup.IsEmpty() ? FindScreen(&World) : OpenScreen(&World);
        if (!Screen)
        {
            return false;
        }
        FWorldUI& UI = *World.GetUIState();
        if (FUIDocument* Before = Screen->Context.ResolveDocument(UI.InlinePage))
        {
            Screen->Context.Unload(*Before);
        }
        FUIDocument* Page = Markup.IsEmpty() ? nullptr : Screen->LoadMarkup(Markup, FName(Path));
        UI.InlinePage = Page ? Page->Root->Handle : 0;
        if (Page)
        {
            Screen->Context.Show(*Page);
        }
        return Page != nullptr;
    }

    FUIntVector2 FUIManager::GetLayoutSize(const CWorld& World)
    {
        FRecursiveScopeLock Guard(PageLock);
        const FWorldUI* UI = World.GetUIState();
        return UI ? LayoutSizeOf(*UI, FindWorldPicture(World).Size) : FUIntVector2(0, 0);
    }

    bool FUIManager::WantsMouse(const CWorld& World)
    {
        FRecursiveScopeLock Guard(PageLock);
        const FUIScreen* Screen = FindScreen(&World);
        const FWorldUI* UI = World.GetUIState();
        return (Screen && Screen->Context.IsUsingMouse()) || (UI && FindScreen(UI->WidgetPointer.GetScreen()));
    }

    bool FUIManager::WantsKeyboard(const CWorld& World)
    {
        FRecursiveScopeLock Guard(PageLock);
        const FUIScreen* Screen = FindScreen(&World);
        const FUIElement* Focused = Screen ? Screen->Context.GetFocused() : nullptr;
        const FWorldUI* UI = World.GetUIState();
        return (Focused && Focused->Control && Focused->Control->HasValue()) || (UI && UI->WidgetPointer.FindTyping(FUIPageLock()));
    }

    EMouseCursor FUIManager::GetCursor(const CWorld& World, EMouseCursor Otherwise)
    {
        FRecursiveScopeLock Guard(PageLock);
        const FUIScreen* Screen = FindScreen(&World);
        const FWorldUI* UI = World.GetUIState();
        const FUIScreen* Widget = UI && !(Screen && Screen->Context.IsUsingMouse()) ? FindScreen(UI->WidgetPointer.GetScreen()) : nullptr;
        return CursorOf(Widget ? Widget : Screen, Otherwise);
    }

    EMouseCursor FUIManager::GetCursor(const FUIPreview& Preview)
    {
        FRecursiveScopeLock Guard(PageLock);
        return CursorOf(FindScreen(Preview.Screen), EMouseCursor::Default);
    }

    TOptional<FVector4> FUIManager::FindCaret(const CWorld& World)
    {
        FRecursiveScopeLock Guard(PageLock);
        const FUIScreen* Screen = FindScreen(&World);
        return Screen ? Screen->Context.FindCaret() : TOptional<FVector4>();
    }
}
