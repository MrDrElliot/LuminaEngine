#include "RuntimePCH.h"
#include "DevConsole.h"

#if USING(WITH_DEV_UI)

#include "Containers/Algorithm.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Events/Event.h"
#include "Input/InputViewport.h"
#include "World/World.h"
#include "World/WorldManager.h"
#include "Log/Log.h"
#include "Log/LogMessage.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"

#include <cctype>
#include <imgui.h>
#include <imgui_internal.h>

namespace Lumina
{
    namespace
    {
        constexpr float kConsoleHeightFraction = 0.42f;
        // Fraction of the way down the console slides each second.
        constexpr float kDropRate = 7.0f;
        constexpr int32 kMaxSuggestions = 8;

        // See-through, so the game stays in view behind the log.
        constexpr float kConsoleBackgroundAlpha = 0.45f;
        constexpr ImVec4 kConsoleInputColor(0.0f, 0.0f, 0.0f, 0.35f);
        constexpr ImU32 kConsoleEdgeColor = IM_COL32(214, 150, 60, 255);

        bool IsInputEvent(FEvent& Event)
        {
            return Event.IsA<FKeyPressedEvent>() || Event.IsA<FKeyReleasedEvent>() || Event.IsA<FCharInputEvent>()
                || Event.IsA<FMouseMovedEvent>() || Event.IsA<FMouseButtonPressedEvent>()
                || Event.IsA<FMouseButtonReleasedEvent>() || Event.IsA<FMouseScrolledEvent>();
        }

        bool IsToggleKey(FEvent& Event)
        {
            if (!Event.IsA<FKeyPressedEvent>())
            {
                return false;
            }
            const FKeyPressedEvent& Key = Event.As<FKeyPressedEvent>();
            return Key.GetKeyCode() == EKey::GraveAccent && !Key.IsRepeat() && !Key.IsCtrlDown() && !Key.IsAltDown() && !Key.IsShiftDown();
        }

        bool IsLiveWorld(const CWorld* World)
        {
            bool bLive = false;
            Global::GWorldManager->ForEachWorld([&](CWorld& Candidate)
            {
                bLive = bLive || &Candidate == World;
            });
            return bLive;
        }

        // The grave key opens and closes the overlay, so its characters never reach the command line.
        bool IsToggleCharacter(ImWchar Character)
        {
            return Character == '`' || Character == '~';
        }

        ImVec4 LevelColor(ELogLevel Level)
        {
            switch (Level)
            {
            case ELogLevel::Warn:     return ImVec4(1.00f, 0.80f, 0.30f, 1.0f);
            case ELogLevel::Error:    return ImVec4(1.00f, 0.40f, 0.35f, 1.0f);
            case ELogLevel::Critical: return ImVec4(1.00f, 0.15f, 0.15f, 1.0f);
            case ELogLevel::Debug:    return ImVec4(0.45f, 0.80f, 1.00f, 1.0f);
            case ELogLevel::Trace:    return ImVec4(0.55f, 0.55f, 0.55f, 1.0f);
            default:                  return ImVec4(0.90f, 0.90f, 0.90f, 1.0f);
            }
        }

        bool StartsWithIgnoreCase(FStringView Text, FStringView Prefix)
        {
            if (Prefix.Len() > Text.Len())
            {
                return false;
            }
            for (int32 Index = 0; Index < Prefix.Len(); ++Index)
            {
                if (std::tolower((unsigned char)Text[Index]) != std::tolower((unsigned char)Prefix[Index]))
                {
                    return false;
                }
            }
            return true;
        }

        FStringView FirstWord(const char* Line)
        {
            const FStringView View(Line);
            const int32 Space = View.FindFirstOf(' ');
            return Space == Constants::kIndexNone ? View : View.Mid(0, Space);
        }
    }

    FDevConsole::FDevConsole()
    {
        Capture.Owner = this;
        Toggle.Owner = this;
    }

    void FDevConsole::Register(FEventProcessor& Processor)
    {
        Processor.RegisterEventHandler(&Capture, (int32)EInputLayer::DevOverlay);
        Processor.RegisterEventHandler(&Toggle, (int32)EInputLayer::Console);
        // With the input pump, ahead of the world update, so a command can change the scene safely.
        PumpHandle = FCoreDelegates::Get().OnInputPumped.AddMember(this, &FDevConsole::Tick);
    }

    void FDevConsole::Unregister(FEventProcessor& Processor)
    {
        SetOpen(false);
        FCoreDelegates::Get().OnInputPumped.Remove(PumpHandle);
        Processor.UnregisterEventHandler(&Capture);
        Processor.UnregisterEventHandler(&Toggle);
    }

    void FDevConsole::SetOpen(bool bInOpen)
    {
        if (bOpen == bInOpen)
        {
            return;
        }
        bOpen = bInOpen;
        bFocusInput = bOpen;
        // Counts as drawn, since the key that opens it arrives before the frame that will draw it.
        bDrawnSinceTick = bOpen;
        FInputViewportRegistry::Get().SetDevOverlayCapturing(bOpen);
    }

    bool FDevConsole::FCaptureLayer::OnEvent(FEvent& Event)
    {
        if (!Owner->bOpen)
        {
            return false;
        }
        if (IsToggleKey(Event) || (Event.IsA<FKeyPressedEvent>() && Event.As<FKeyPressedEvent>().GetKeyCode() == EKey::Escape))
        {
            Owner->SetOpen(false);
            return true;
        }
        // ImGui reads the window itself, so swallowing these only keeps the game and the editor from acting on typing.
        return IsInputEvent(Event);
    }

    bool FDevConsole::FToggleLayer::OnEvent(FEvent& Event)
    {
        if (Owner->bOpen || !IsToggleKey(Event) || !FInputViewportRegistry::Get().IsGameOwningInput())
        {
            return false;
        }
        Owner->SetOpen(true);
        return true;
    }

    void FDevConsole::Tick()
    {
        TVector<FPendingLine> Lines = Move(Pending);
        Pending.Reset();
        for (const FPendingLine& Entry : Lines)
        {
            FConsoleRegistry::Get().ExecuteLine(Entry.Line, true, IsLiveWorld(Entry.World) ? Entry.World : nullptr);
        }
        if (bOpen && !bDrawnSinceTick)
        {
            SetOpen(false);
        }
        bDrawnSinceTick = false;
    }

    void FDevConsole::Draw(const FVector2& Min, const FVector2& Size, CWorld* World, bool* bKeepScriptWindowsVisible)
    {
        if (!bOpen)
        {
            Drop = 0.0f;
            return;
        }
        bDrawnSinceTick = true;
        Drop = Math::Min(Drop + ImGui::GetIO().DeltaTime * kDropRate, 1.0f);
        const float Eased = 1.0f - (1.0f - Drop) * (1.0f - Drop);
        const float Height = Size.y * kConsoleHeightFraction * Eased;
        if (Height < 2.0f)
        {
            return;
        }

        // Inside a tool window the console stays in that window's viewport, so a torn-off play viewport keeps it.
        if (const ImGuiWindow* Host = ImGui::GetCurrentContext()->CurrentWindow; Host != nullptr && Host->Viewport != nullptr)
        {
            ImGui::SetNextWindowViewport(Host->Viewport->ID);
        }
        ImGui::SetNextWindowPos(ImVec2(Min.x, Min.y));
        ImGui::SetNextWindowSize(ImVec2(Size.x, Height));
        ImGui::SetNextWindowBgAlpha(kConsoleBackgroundAlpha);
        if (bFocusInput)
        {
            ImGui::SetNextWindowFocus();
        }

        constexpr ImGuiWindowFlags Flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
            | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoScrollbar;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.03f, 0.03f, 0.04f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_FrameBg, kConsoleInputColor);
        if (ImGui::Begin("###ViewportConsole", nullptr, Flags))
        {
            ImGui::TextDisabled(LE_ICON_CONSOLE " Console");
            if (World != nullptr)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("  %s", *World->GetName().ToString());
            }
            if (bKeepScriptWindowsVisible != nullptr)
            {
                ImGui::SameLine();
                ImGui::Checkbox("Keep script windows when closed", bKeepScriptWindowsVisible);
            }
            ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize("` or Esc closes").x - ImGui::GetStyle().WindowPadding.x);
            ImGui::TextDisabled("` or Esc closes");

            DrawLog();
            DrawInput();
            if (ImGui::IsItemDeactivatedAfterEdit() || (ImGui::IsItemActive() && ImGui::IsKeyPressed(ImGuiKey_Enter, false)))
            {
                Submit(World);
                ImGui::SetKeyboardFocusHere(-1);
            }
            DrawSuggestions();

            const ImVec2 WindowMin = ImGui::GetWindowPos();
            const ImVec2 WindowMax(WindowMin.x + ImGui::GetWindowWidth(), WindowMin.y + ImGui::GetWindowHeight());
            ImGui::GetWindowDrawList()->AddLine(ImVec2(WindowMin.x, WindowMax.y - 1.0f), ImVec2(WindowMax.x, WindowMax.y - 1.0f), kConsoleEdgeColor, 2.0f);
        }
        ImGui::End();
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
    }

    void FDevConsole::DrawLog()
    {
        const float InputHeight = ImGui::GetFrameHeightWithSpacing() * 1.5f;
        if (ImGui::BeginChild("##DevConsoleLog", ImVec2(0.0f, -InputHeight), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar))
        {
            const bool bWasAtBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;

            const Logging::FLogQueue& Messages = Logging::GetConsoleLogQueue();
            ImGuiListClipper Clipper;
            Clipper.Begin(Messages.Num());
            while (Clipper.Step())
            {
                for (int Row = Clipper.DisplayStart; Row < Clipper.DisplayEnd; ++Row)
                {
                    const FConsoleMessage& Message = Messages[Row];
                    ImGui::TextDisabled("%s", *Message.Time);
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Text, LevelColor(Message.Level));
                    ImGui::TextUnformatted(*Message.Message);
                    ImGui::PopStyleColor();
                }
            }

            if (bScrollToBottom || bWasAtBottom)
            {
                ImGui::SetScrollHereY(1.0f);
            }
            bScrollToBottom = false;
        }
        ImGui::EndChild();
    }

    void FDevConsole::DrawInput()
    {
        constexpr ImGuiInputTextFlags Flags = ImGuiInputTextFlags_CallbackHistory
            | ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackCharFilter;

        ImGui::TextUnformatted(">");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-FLT_MIN);
        // A game build hands ImGui the keyboard a frame after the console opens, and focus asked for before then is lost.
        if (bFocusInput && (ImGui::GetIO().ConfigFlags & ImGuiConfigFlags_NoKeyboard) == 0)
        {
            ImGui::SetKeyboardFocusHere();
            bFocusInput = false;
        }
        ImGui::InputTextWithHint("##DevConsoleInput", "Command and arguments, or a variable and its value. Tab completes.", InputBuffer, kInputCapacity, Flags, &FDevConsole::InputCallback, this);
    }

    void FDevConsole::DrawSuggestions()
    {
        const FStringView Word = FirstWord(InputBuffer);
        if (Word.IsEmpty() || FStringView(InputBuffer).Find(' ') != Constants::kIndexNone || !ImGui::IsItemActive())
        {
            return;
        }

        TVector<FString> Matches;
        GatherMatches(Word, Matches);
        if (Matches.IsEmpty())
        {
            return;
        }

        // Drawn as a tooltip under the command line, so it overlaps the log rather than resizing the window.
        const ImVec2 Anchor(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + ImGui::GetStyle().ItemSpacing.y);
        ImGui::SetNextWindowPos(Anchor);
        if (ImGui::BeginTooltip())
        {
            FConsoleRegistry& Registry = FConsoleRegistry::Get();
            for (int32 Index = 0; Index < Matches.Num() && Index < kMaxSuggestions; ++Index)
            {
                const FString& Name = Matches[Index];
                if (Registry.FindCommand(Name) != nullptr)
                {
                    ImGui::Text("%s", *Name);
                    ImGui::SameLine();
                    ImGui::TextDisabled("command");
                    continue;
                }
                const TOptional<FString> Value = Registry.GetValueAsString(Name);
                ImGui::Text("%s", *Name);
                ImGui::SameLine();
                ImGui::TextDisabled("= %s", Value.IsSet() ? *(*Value) : "?");
            }
            if (Matches.Num() > kMaxSuggestions)
            {
                ImGui::TextDisabled("%d more", Matches.Num() - kMaxSuggestions);
            }
            ImGui::EndTooltip();
        }
    }

    void FDevConsole::Submit(CWorld* World)
    {
        const FStringView Line = FStringView(InputBuffer).TrimStartAndEnd();
        if (Line.IsEmpty())
        {
            return;
        }
        if (History.IsEmpty() || History.Last() != Line)
        {
            History.Emplace(Line.GetData(), Line.Len());
        }
        HistoryPosition = -1;

        Pending.Add(FPendingLine{ FString(Line), World });
        InputBuffer[0] = '\0';
        bScrollToBottom = true;
    }

    int FDevConsole::InputCallback(ImGuiInputTextCallbackData* Data)
    {
        return static_cast<FDevConsole*>(Data->UserData)->HandleInputCallback(Data);
    }

    int FDevConsole::HandleInputCallback(ImGuiInputTextCallbackData* Data)
    {
        if (Data->EventFlag == ImGuiInputTextFlags_CallbackCharFilter)
        {
            return IsToggleCharacter(Data->EventChar) ? 1 : 0;
        }

        if (Data->EventFlag == ImGuiInputTextFlags_CallbackHistory && !History.IsEmpty())
        {
            const int32 Last = History.Num() - 1;
            if (Data->EventKey == ImGuiKey_UpArrow)
            {
                HistoryPosition = HistoryPosition < 0 ? Last : Math::Max(HistoryPosition - 1, 0);
            }
            else if (Data->EventKey == ImGuiKey_DownArrow && HistoryPosition >= 0)
            {
                HistoryPosition = HistoryPosition < Last ? HistoryPosition + 1 : -1;
            }

            Data->DeleteChars(0, Data->BufTextLen);
            if (HistoryPosition >= 0)
            {
                Data->InsertChars(0, *History[HistoryPosition]);
            }
            return 0;
        }

        if (Data->EventFlag == ImGuiInputTextFlags_CallbackCompletion)
        {
            const FStringView Typed(Data->Buf, Data->BufTextLen);
            if (Typed.IsEmpty() || Typed.Find(' ') != Constants::kIndexNone)
            {
                return 0;
            }

            TVector<FString> Matches;
            GatherMatches(Typed, Matches);
            if (Matches.IsEmpty())
            {
                return 0;
            }

            // Extends to the longest prefix every match shares, and a single match gets a space ready for its value.
            int32 Common = Matches[0].Len();
            for (const FString& Match : Matches)
            {
                int32 Shared = 0;
                while (Shared < Common && Shared < Match.Len()
                    && std::tolower((unsigned char)Match[Shared]) == std::tolower((unsigned char)Matches[0][Shared]))
                {
                    ++Shared;
                }
                Common = Shared;
            }

            FString Completed = Matches[0].Mid(0, Common);
            if (Matches.Num() == 1)
            {
                Completed += " ";
            }
            Data->DeleteChars(0, Data->BufTextLen);
            Data->InsertChars(0, *Completed);
        }
        return 0;
    }

    void FDevConsole::GatherMatches(FStringView Prefix, TVector<FString>& Out) const
    {
        Out.Reset();
        FConsoleRegistry& Registry = FConsoleRegistry::Get();
        for (const auto& [Name, Variable] : Registry.GetAll())
        {
            if (StartsWithIgnoreCase(Name, Prefix))
            {
                Out.Emplace(Name.GetData(), Name.Len());
            }
        }
        for (const auto& [Name, Command] : Registry.GetAllCommands())
        {
            if (StartsWithIgnoreCase(Name, Prefix))
            {
                Out.Emplace(Name.GetData(), Name.Len());
            }
        }
        Algo::Sort(Out);
    }
}

#endif
