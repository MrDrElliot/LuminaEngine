#include "RuntimePCH.h"
#ifdef _WIN32

#include "Platform/Input/PlatformInput.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commctrl.h>
#include <imm.h>

#include "Core/Windows/GLFWInclude.h"
#include "Platform/PlatformString.h"

#define GLFW_EXPOSE_NATIVE_WIN32
#include "GLFW/glfw3native.h"

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "imm32.lib")

namespace Lumina
{
    namespace
    {
        constexpr UINT_PTR kInputHook = 1;
        // Windows marks a mouse message it made up from a pen or a finger, and the last bit of this tells the finger.
        constexpr LPARAM kFromPointerMask = 0xFFFFFF80;
        constexpr LPARAM kFromFinger = 0xFF515780;

        FString Narrow(std::wstring_view Text)
        {
            return FString(TStringConversion<ANSICHAR, WIDECHAR>(Text.data(), int32(Text.size())).Get());
        }

        // Closes the input context of a window again.
        struct FInputMethod
        {
            explicit FInputMethod(HWND InWindow) : Window(InWindow), Context(ImmGetContext(InWindow)) {}
            ~FInputMethod()
            {
                if (Context)
                {
                    ImmReleaseContext(Window, Context);
                }
            }
            LE_NO_COPYMOVE(FInputMethod);

            std::wstring Read(DWORD What) const
            {
                const LONG Bytes = Context ? ImmGetCompositionStringW(Context, What, nullptr, 0) : 0;
                std::wstring Text(size_t(Math::Max(Bytes, LONG(0))) / sizeof(wchar_t), L'\0');
                if (!Text.empty())
                {
                    ImmGetCompositionStringW(Context, What, Text.data(), DWORD(Bytes));
                }
                return Text;
            }

            HWND Window;
            HIMC Context;
        };
    }

    struct FPlatformWindowInput::FHook
    {
        static HWND HandleOf(void* Window) { return glfwGetWin32Window(static_cast<GLFWwindow*>(Window)); }

        static LRESULT CALLBACK Procedure(HWND Window, UINT Message, WPARAM W, LPARAM L, UINT_PTR, DWORD_PTR Data)
        {
            FPlatformWindowInput& Input = *reinterpret_cast<FPlatformWindowInput*>(Data);
            const bool bInline = Input.Entry == ETextEntry::Inline;
            switch (Message)
            {
            case WM_TOUCH:
                if (Input.bTakesTouch)
                {
                    SendTouches(Input, Window, W, L);
                    return 0;
                }
                break;
            case WM_IME_SETCONTEXT:
                L &= bInline ? ~LPARAM(ISC_SHOWUICOMPOSITIONWINDOW) : ~LPARAM(0);
                break;
            case WM_IME_STARTCOMPOSITION:
                if (bInline)
                {
                    PlaceSuggestions(Input, Window);
                    return 0;
                }
                break;
            case WM_IME_COMPOSITION:
                if (bInline)
                {
                    ReadComposition(Input, Window, L);
                    return 0;
                }
                break;
            case WM_IME_ENDCOMPOSITION:
                if (bInline)
                {
                    Input.Handlers.TextEdit({});
                    return 0;
                }
                break;
            default:
                break;
            }
            return DefSubclassProc(Window, Message, W, L);
        }

        static void SendTouches(FPlatformWindowInput& Input, HWND Window, WPARAM W, LPARAM L)
        {
            const HTOUCHINPUT Handle = reinterpret_cast<HTOUCHINPUT>(L);
            TVector<TOUCHINPUT, 10> Points;
            Points.SetNum(int32(LOWORD(W)));
            if (GetTouchInputInfo(Handle, UINT(Points.Num()), Points.GetData(), sizeof(TOUCHINPUT)))
            {
                for (const TOUCHINPUT& Point : Points)
                {
                    POINT Corner{ 0, 0 };
                    ClientToScreen(Window, &Corner);
                    FTouchInput Touch;
                    Touch.Finger = uint32(Point.dwID);
                    Touch.Phase = (Point.dwFlags & TOUCHEVENTF_DOWN) != 0 ? ETouchPhase::Began : (Point.dwFlags & TOUCHEVENTF_UP) != 0 ? ETouchPhase::Ended : ETouchPhase::Moved;
                    // Touches come in hundredths of a pixel.
                    Touch.X = float(Point.x) * 0.01f - float(Corner.x);
                    Touch.Y = float(Point.y) * 0.01f - float(Corner.y);
                    Input.Handlers.Touch(Touch);
                }
            }
            CloseTouchInputHandle(Handle);
        }

        static void ReadComposition(FPlatformWindowInput& Input, HWND Window, LPARAM Changed)
        {
            const FInputMethod Method(Window);
            if ((Changed & GCS_RESULTSTR) != 0)
            {
                Input.Handlers.TextEdit({});
                const std::wstring Typed = Method.Read(GCS_RESULTSTR);
                for (size_t Index = 0; Index < Typed.size(); ++Index)
                {
                    const bool bPair = IS_HIGH_SURROGATE(Typed[Index]) && Index + 1 < Typed.size() && IS_LOW_SURROGATE(Typed[Index + 1]);
                    const uint32 Codepoint = bPair ? 0x10000u + ((uint32(Typed[Index]) - 0xD800u) << 10) + (uint32(Typed[Index + 1]) - 0xDC00u) : uint32(Typed[Index]);
                    Index += bPair ? 1 : 0;
                    Input.Handlers.Char(Codepoint);
                }
            }
            if ((Changed & (GCS_COMPSTR | GCS_CURSORPOS)) != 0)
            {
                const std::wstring Text = Method.Read(GCS_COMPSTR);
                const LONG At = Method.Context ? ImmGetCompositionStringW(Method.Context, GCS_CURSORPOS, nullptr, 0) : 0;
                const size_t Before = Math::Min(size_t(Math::Max(At & 0xFFFF, LONG(0))), Text.size());
                FTextEditInput Edit;
                Edit.Text = Narrow(std::wstring_view(Text).substr(0, Before));
                Edit.Cursor = Edit.Text.Len();
                Edit.Text.Append(Narrow(std::wstring_view(Text).substr(Before)));
                Input.Handlers.TextEdit(Edit);
            }
            PlaceSuggestions(Input, Window);
        }

        static void PlaceSuggestions(const FPlatformWindowInput& Input, HWND Window)
        {
            const FInputMethod Method(Window);
            if (!Method.Context)
            {
                return;
            }
            const FVector4& Caret = Input.Caret;
            CANDIDATEFORM Form{};
            Form.dwStyle = CFS_EXCLUDE;
            Form.ptCurrentPos = { LONG(Caret.x), LONG(Caret.y) };
            Form.rcArea = { LONG(Caret.x), LONG(Caret.y), LONG(Caret.x + Math::Max(Caret.z, 1.0f)), LONG(Caret.y + Caret.w) };
            ImmSetCandidateWindow(Method.Context, &Form);
        }
    };

    FPlatformWindowInput::FPlatformWindowInput(void* InWindow, FHandlers&& InHandlers) : Window(InWindow), Handlers(Move(InHandlers))
    {
        SetWindowSubclass(FHook::HandleOf(Window), &FHook::Procedure, kInputHook, reinterpret_cast<DWORD_PTR>(this));
    }

    FPlatformWindowInput::~FPlatformWindowInput()
    {
        RemoveWindowSubclass(FHook::HandleOf(Window), &FHook::Procedure, kInputHook);
    }

    void FPlatformWindowInput::SetTextEntry(ETextEntry InEntry, const FVector4& InCaret)
    {
        const HWND Handle = FHook::HandleOf(Window);
        if (InEntry != Entry)
        {
            const bool bWasOff = Entry == ETextEntry::Off;
            const bool bInline = Entry == ETextEntry::Inline;
            if (const FInputMethod Method(Handle); bInline && Method.Context)
            {
                ImmNotifyIME(Method.Context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            }
            Entry = InEntry;
            if (bWasOff || Entry == ETextEntry::Off)
            {
                ImmAssociateContextEx(Handle, nullptr, Entry == ETextEntry::Off ? 0 : IACE_DEFAULT);
            }
        }
        if (Entry == ETextEntry::Inline && InCaret != Caret)
        {
            Caret = InCaret;
            FHook::PlaceSuggestions(*this, Handle);
        }
    }

    void FPlatformWindowInput::SetTakesTouch(bool bTakes)
    {
        if (bTakes == bTakesTouch)
        {
            return;
        }
        bTakesTouch = bTakes;
        const HWND Handle = FHook::HandleOf(Window);
        bTakes ? RegisterTouchWindow(Handle, 0) : UnregisterTouchWindow(Handle);
    }

    bool FPlatformWindowInput::IsMouseFromTouch() const
    {
        return bTakesTouch && (GetMessageExtraInfo() & kFromPointerMask) == kFromFinger;
    }
}

#endif
