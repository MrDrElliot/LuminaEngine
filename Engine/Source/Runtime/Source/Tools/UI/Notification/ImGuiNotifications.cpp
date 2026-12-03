#include "RuntimePCH.h"
#include "ImGuiNotifications.h"
#include "imgui.h"
#include "Containers/Vector.h"
#include "Containers/String.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Core/Templates/LuminaTemplate.h"
#ifdef _WIN32
    #include <Windows.h>
#endif
#include "Core/Windows/GLFWInclude.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"

#if USING(WITH_DEV_UI)

namespace Lumina::ImGuiX::Notifications
{
    
    class RUNTIME_API FNotification
    {
        constexpr static float DefaultLifetime = 3.0f;
        constexpr static float DefaultFadeTime = 1.0f;

    public:
        
        enum class EPhase
        {
            FadeIn,
            Wait,
            FadeOut,
            Expired,
        };

        enum class EPosition
        {
            TopLeft,
            TopCenter,
            TopRight,
            BottomLeft,
            BottomCenter,
            BottomRight,
            Center,
        };

    public:

        FNotification(EType InType, FFixedString&& InMessage)
            : Message(Move(InMessage))
            , Type(InType)
        {
            CreationTime = glfwGetTime();
        }

        NODISCARD EType GetType() const { return Type; }

        NODISCARD bool Matches(EType InType, FStringView InMessage) const
        {
            if (Type != InType || Message.Len() != InMessage.Len())
            {
                return false;
            }

            return Message.IsEmpty() || memcmp(Message.GetData(), InMessage.GetData(), Message.Len()) == 0;
        }

        // A repeat restarts lifetime at the end of the fade-in, so the toast never blinks.
        void Refresh()
        {
            CreationTime = glfwGetTime() - DefaultFadeTime;
            RepeatCount++;
        }

        NODISCARD uint32 GetRepeatCount() const { return RepeatCount; }

        NODISCARD EPhase GetPhase() const
        {
            const float ElapsedTime = static_cast<float>(glfwGetTime() - CreationTime);

            if (ElapsedTime > DefaultFadeTime + Lifetime + DefaultFadeTime)
            {
                return EPhase::Expired;
            }
            
            if (ElapsedTime > DefaultFadeTime + Lifetime)
            {
                return EPhase::FadeOut;
            }
            
            if (ElapsedTime > DefaultFadeTime)
            {
                return EPhase::Wait;
            }

            return EPhase::FadeIn;
        }

        NODISCARD float GetFadePercentage() const
        {
            const EPhase Phase = GetPhase();
            float const ElapsedTime = static_cast<float>(glfwGetTime() - CreationTime);

            if (Phase == EPhase::FadeIn)
            {
                return ElapsedTime / DefaultFadeTime;
            }
            
            
            if (Phase == EPhase::FadeOut)
            {
                return (1.0f - ((ElapsedTime - DefaultFadeTime - Lifetime) / DefaultFadeTime));
            }

            return 1.0f;
        }

        NODISCARD ImVec4 GetColor( float opacity = 1.0f ) const
        {
            switch (Type)
            {
                case EType::Success:    return { 0, 255, 0, opacity }; // Green
                case EType::Warning:    return { 255, 255, 0, opacity }; // Yellow
                case EType::Error:      return { 255, 0, 0, opacity }; // Error
                case EType::Info:       return { 0, 157, 255, opacity }; // Blue
                default:                break;
            }

            return { 1.0f, 1.0f, 1.0f, 1.0f };
        }

        FStringView GetIcon() const
        {
            switch (Type)
            {
                case EType::Success:    return LE_ICON_CHECK_CIRCLE;
                case EType::Warning:    return LE_ICON_ALERT;
                case EType::Error:      return LE_ICON_CLOSE_CIRCLE;
                case EType::Info:       return LE_ICON_INFORMATION;
                default:                break;
            }

            return {};
        }

        FStringView GetTitle() const
        {
            switch (Type)
            {
                case EType::Success:    return "Success";
                case EType::Warning:    return "Warning";
                case EType::Error:      return "Error";
                case EType::Info:       return "Info";
                default:                break;
            }

            return {};
        }

        FStringView GetMessageContent() const { return Message; }
        
    private:

        FFixedString    Message;
        double          CreationTime = -1.0f;
        float           Lifetime = DefaultLifetime;
        uint32          RepeatCount = 1;
        EType           Type = EType::None;
    };

    // Hard cap on the live stack; anything past this evicts the oldest entry.
    constexpr static size_t MaxNotifications = 6;

    static FMutex NotificationMutex;
    static TInlineVector<FNotification, MaxNotifications> GNotifications;
    static float GBottomInset = 0.0f;

    void SetBottomInset(float Pixels)
    {
        GBottomInset = Pixels;
    }

    // Above every pane but under the lowest open popup, menu, modal or tooltip, so a toast never covers something being worked in.
    // NoBringToFrontOnFocus creates a toast at the back, under the full-screen editor dockspace, and a focused pane rises over it, so this runs every frame.
    static void RaiseToToastLayer(ImGuiWindow* Window)
    {
        constexpr ImGuiWindowFlags PopupFlags = ImGuiWindowFlags_Popup | ImGuiWindowFlags_Modal | ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_ChildMenu;

        // A closed popup keeps its slot in the list, often far back, so only ones drawn this frame count.
        for (ImGuiWindow* Other : GImGui->Windows)
        {
            if (Other != Window && Other->Active && (Other->Flags & PopupFlags) != 0 && (Other->Flags & ImGuiWindowFlags_ChildWindow) == 0)
            {
                ImGui::BringWindowToDisplayBehind(Window, Other);
                return;
            }
        }

        ImGui::BringWindowToDisplayFront(Window);
    }

    void Initialize()
    {
    }

    void Shutdown()
    {
    }

    void Render()
    {
        constexpr static float PaddingX = 20.0f; // Bottom-left X padding
        constexpr static float PaddingY = 20.0f; // Bottom-left Y padding
        constexpr static float PaddingNotificationY = 10.0f; // Padding Y between each message
        
        const ImGuiViewport* MainViewport = ImGui::GetMainViewport();
        // Anchored to the work area and lifted by GBottomInset so toasts clear an open footer drawer.
        const ImVec2 WorkPos  = MainViewport->WorkPos;
        const ImVec2 WorkSize = MainViewport->WorkSize;

        FScopeLock Lock(NotificationMutex);

        // Sweep expired entries up front so the height budget below only accounts for live toasts.
        for (int32 i = 0; i < GNotifications.Num();)
        {
            if (GNotifications[i].GetPhase() == FNotification::EPhase::Expired)
            {
                GNotifications.RemoveAt(i);
            }
            else
            {
                i++;
            }
        }

        // Stop drawing before the stack would run off the top edge of the work area.
        const float AvailableHeight = WorkSize.y - PaddingY - GBottomInset;
        if (AvailableHeight <= 0.0f)
        {
            return;
        }

        const float MinNotificationHeight = ImGui::GetTextLineHeightWithSpacing() * 2.0f;

        float NotificationStartPosY = 0.0f;
        int32 NumHidden = 0;
        int32 NumDrawn = 0;

        // Newest to oldest, so the newest sits in the corner and lost height drops the oldest.
        for (int32 i = GNotifications.Num(); i-- > 0;)
        {
            const FNotification& Notification = GNotifications[i];

            // Always draw at least one, otherwise the stack silently vanishes on tiny viewports.
            if (NumDrawn > 0 && NotificationStartPosY + MinNotificationHeight > AvailableHeight)
            {
                NumHidden = i + 1;
                break;
            }

            NumDrawn++;

            FStringView Icon        = Notification.GetIcon();
            FStringView Title       = Notification.GetTitle();
            FStringView Message     = Notification.GetMessageContent();
            const float Opacity     = Notification.GetFadePercentage();
            const ImVec4 TextColor  = Notification.GetColor(Opacity);

            const FFixedString WindowName = FormatAs<FFixedString>("##Notification{}", (int)i);
            
            ImGuiWindowFlags Flags = 
                ImGuiWindowFlags_AlwaysAutoResize |
                ImGuiWindowFlags_NoDecoration |
                ImGuiWindowFlags_NoInputs | 
                ImGuiWindowFlags_NoNav | 
                ImGuiWindowFlags_NoBringToFrontOnFocus |
                ImGuiWindowFlags_NoFocusOnAppearing;
            
            ImGui::SetNextWindowBgAlpha(Opacity);
            ImGui::SetNextWindowPos(WorkPos + ImVec2(WorkSize.x - PaddingX, WorkSize.y - PaddingY - GBottomInset - NotificationStartPosY), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1);
            ImGui::PushStyleColor(ImGuiCol_Border, TextColor);
            const bool bVisible = ImGui::Begin(*WindowName, nullptr, Flags);
            RaiseToToastLayer(ImGui::GetCurrentWindow());

            if (bVisible)
            {
                ImGui::PushTextWrapPos(WorkSize.x / 3.0f);

                bool DrawSeparator = false;

                if (!Icon.IsEmpty())
                {
                    ImGui::TextColored(TextColor, "%s", Icon.GetData());
                    DrawSeparator = true;
                }

                if (!Title.IsEmpty())
                {
                    if (!Icon.IsEmpty())
                    {
                        ImGui::SameLine();
                    }

                    if (Notification.GetRepeatCount() > 1)
                    {
                        ImGui::Text("%.*s (x%u)", Title.Len(), Title.GetData(), Notification.GetRepeatCount());
                    }
                    else
                    {
                        ImGui::TextUnformatted(Title.GetData(), Title.GetData() + Title.Len());
                    }

                    DrawSeparator = true;
                }

                if (DrawSeparator && !Message.IsEmpty())
                {
                    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5.0f);
                }

                if (!Message.IsEmpty())
                {
                    if (DrawSeparator)
                    {
                        ImGui::Separator();
                    }

                    ImGui::TextUnformatted(Message.GetData(), Message.GetData() + Message.Len());
                }

                ImGui::PopTextWrapPos();
            }

            NotificationStartPosY += ImGui::GetWindowHeight() + PaddingNotificationY;

            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }

        if (NumHidden > 0)
        {
            const ImGuiWindowFlags Flags =
                ImGuiWindowFlags_AlwaysAutoResize |
                ImGuiWindowFlags_NoDecoration |
                ImGuiWindowFlags_NoInputs |
                ImGuiWindowFlags_NoNav |
                ImGuiWindowFlags_NoBringToFrontOnFocus |
                ImGuiWindowFlags_NoFocusOnAppearing;

            ImGui::SetNextWindowBgAlpha(1.0f);
            ImGui::SetNextWindowPos(WorkPos + ImVec2(WorkSize.x - PaddingX, WorkSize.y - PaddingY - GBottomInset - NotificationStartPosY), ImGuiCond_Always, ImVec2(1.0f, 1.0f));
            
            const bool bVisible = ImGui::Begin("##NotificationOverflow", nullptr, Flags);
            RaiseToToastLayer(ImGui::GetCurrentWindow());
            
            if (bVisible)
            {
                ImGui::Text("%d more...", NumHidden);
            }

            ImGui::End();
        }
    }

    void NotifyInternal(EType Type, FStringView Msg)
    {
        FScopeLock Lock(NotificationMutex);

        // Collapse repeats of a message that's already on screen rather than stacking duplicates.
        for (FNotification& Existing : GNotifications)
        {
            if (Existing.Matches(Type, Msg))
            {
                Existing.Refresh();
                return;
            }
        }

        // Bounded stack - the oldest notification makes way for the newest.
        while (static_cast<size_t>(GNotifications.Num()) >= MaxNotifications)
        {
            GNotifications.RemoveAt(0);
        }

        FFixedString MessageContent(Msg.begin(), Msg.end());
        GNotifications.Emplace(Type, Move(MessageContent));
    }
    
}

#else

// Toasts draw with the developer UI's ImGui, so a build without it drops them.
namespace Lumina::ImGuiX::Notifications
{
    void Initialize() {}
    void Shutdown() {}
    void Render() {}
    void SetBottomInset(float Pixels) {}
    void NotifyInternal(EType Type, FStringView Msg) {}
}

#endif
