#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>

#include "SplashWindow.h"
#include "Core/Threading/Thread.h"

namespace Lumina
{
    namespace
    {
        constexpr wchar_t  ClassName[]    = L"LuminaSplash";
        constexpr UINT     CloseMessage   = WM_APP + 1;
        constexpr UINT_PTR AnimationTimer = 1;
        constexpr UINT     FrameMs        = 16;
        constexpr DWORD    BarPeriodMs    = 1600;
        constexpr int      TextCapacity   = 256;

        // Layout at 96 DPI, scaled to the monitor the splash is on.
        constexpr int Width          = 560;
        constexpr int Height         = 320;
        constexpr int LogoSize       = 128;
        constexpr int LogoTop        = 44;
        constexpr int TitleTop       = 184;
        constexpr int TitleHeight    = 40;
        constexpr int TitleFontSize  = 30;
        constexpr int StatusInset    = 24;
        constexpr int StatusBottom   = 18;
        constexpr int StatusHeight   = 20;
        constexpr int StatusFontSize = 13;
        constexpr int BarHeight      = 3;

        constexpr COLORREF Background  = RGB(22, 22, 26);
        constexpr COLORREF TitleColor  = RGB(236, 236, 242);
        constexpr COLORREF StatusColor = RGB(150, 150, 162);
        constexpr COLORREF BarTrack    = RGB(38, 38, 44);
        constexpr COLORREF BarColor    = RGB(122, 162, 255);

        void ToWide(FStringView Text, wchar_t* Out)
        {
            const int Written = MultiByteToWideChar(CP_UTF8, 0, Text.GetData(), static_cast<int>(Text.Len()), Out, TextCapacity - 1);
            Out[Written > 0 ? Written : 0] = L'\0';
        }

        void Fill(HDC DC, const RECT& Rect, COLORREF Color)
        {
            SetDCBrushColor(DC, Color);
            FillRect(DC, &Rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }

        HFONT CreateUIFont(int PixelHeight, int Weight)
        {
            return CreateFontW(-PixelHeight, 0, 0, 0, Weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        }
    }

    struct FSplashWindow::FImpl
    {
        FImpl(FStringView InTitle, TVector<uint8>&& InLogo, int32 InLogoWidth, int32 InLogoHeight)
            : LogoRGBA(Move(InLogo))
            , LogoWidth(InLogoWidth)
            , LogoHeight(InLogoHeight)
        {
            if (LogoWidth <= 0 || LogoHeight <= 0 || LogoRGBA.Num() != LogoWidth * LogoHeight * 4)
            {
                LogoRGBA.Reset();
            }
            ToWide(InTitle, Title);

            Thread = FThread(FThreadOptions{ .Name = "Splash" }, [this] { Run(); });
            // The window exists once this returns, so a status or a close right after always finds it.
            WaitForSingleObject(Ready, INFINITE);
        }

        ~FImpl()
        {
            if (Window != nullptr)
            {
                PostMessageW(Window, CloseMessage, 0, 0);
            }
            Thread.Join();
            CloseHandle(Ready);
        }

        void SetStatus(FStringView NewStatus)
        {
            AcquireSRWLockExclusive(&StatusLock);
            ToWide(NewStatus, Status);
            ReleaseSRWLockExclusive(&StatusLock);

            if (Window != nullptr)
            {
                InvalidateRect(Window, nullptr, FALSE);
            }
        }

    private:

        int Scale(int Value) const
        {
            return MulDiv(Value, static_cast<int>(Dpi), USER_DEFAULT_SCREEN_DPI);
        }

        void Run()
        {
            // GLFW may not have made the process DPI aware yet, and an unaware splash is stretched and blurry.
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

            const HINSTANCE Instance = GetModuleHandleW(nullptr);

            WNDCLASSEXW Class = { sizeof(WNDCLASSEXW) };
            Class.style         = CS_DROPSHADOW;
            Class.lpfnWndProc   = WindowProc;
            Class.hInstance     = Instance;
            Class.hCursor       = LoadCursorW(nullptr, IDC_APPSTARTING);
            // The executable's first icon, which is what its taskbar button shows once the main window is up.
            Class.hIcon         = LoadIconW(Instance, MAKEINTRESOURCEW(1));
            Class.lpszClassName = ClassName;
            RegisterClassExW(&Class);

            // WS_EX_APPWINDOW gives the splash a taskbar button, so a slow start still reads as running.
            Window = CreateWindowExW(WS_EX_APPWINDOW, ClassName, Title, WS_POPUP, 0, 0, Width, Height, nullptr, nullptr, Instance, this);
            if (Window != nullptr)
            {
                Dpi = GetDpiForWindow(Window);
                RebuildForDpi();
                CenterOnPrimaryMonitor();

                const DWM_WINDOW_CORNER_PREFERENCE Corners = DWMWCP_ROUND;
                DwmSetWindowAttribute(Window, DWMWA_WINDOW_CORNER_PREFERENCE, &Corners, sizeof(Corners));

                AnimationStart = GetTickCount();
                SetTimer(Window, AnimationTimer, FrameMs, nullptr);

                ShowWindow(Window, SW_SHOW);
                UpdateWindow(Window);
            }
            SetEvent(Ready);

            MSG Message;
            while (Window != nullptr && GetMessageW(&Message, nullptr, 0, 0) > 0)
            {
                TranslateMessage(&Message);
                DispatchMessageW(&Message);
            }

            UnregisterClassW(ClassName, Instance);
            DeleteObject(LogoBitmap);
            DeleteObject(TitleFont);
            DeleteObject(StatusFont);
        }

        // The main window centers on the primary monitor, so the splash sits where that is about to appear.
        void CenterOnPrimaryMonitor() const
        {
            MONITORINFO Monitor = { sizeof(MONITORINFO) };
            GetMonitorInfoW(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &Monitor);
            const RECT& Work = Monitor.rcWork;

            const int ScaledWidth  = Scale(Width);
            const int ScaledHeight = Scale(Height);
            SetWindowPos(Window, nullptr,
                Work.left + (Work.right - Work.left - ScaledWidth) / 2,
                Work.top + (Work.bottom - Work.top - ScaledHeight) / 2,
                ScaledWidth, ScaledHeight, SWP_NOZORDER | SWP_NOACTIVATE);
        }

        void RebuildForDpi()
        {
            DeleteObject(TitleFont);
            DeleteObject(StatusFont);
            TitleFont  = CreateUIFont(Scale(TitleFontSize), FW_SEMIBOLD);
            StatusFont = CreateUIFont(Scale(StatusFontSize), FW_NORMAL);
            RebuildLogo();
        }

        // Box filters the logo to its drawn size over the background color, so painting it is a plain blit.
        void RebuildLogo()
        {
            DeleteObject(LogoBitmap);
            LogoBitmap = nullptr;
            if (LogoRGBA.IsEmpty())
            {
                return;
            }

            const int Size = Scale(LogoSize);

            BITMAPINFO Info = {};
            Info.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            Info.bmiHeader.biWidth       = Size;
            Info.bmiHeader.biHeight      = -Size;
            Info.bmiHeader.biPlanes      = 1;
            Info.bmiHeader.biBitCount    = 32;
            Info.bmiHeader.biCompression = BI_RGB;
            void* Bits = nullptr;
            LogoBitmap = CreateDIBSection(nullptr, &Info, DIB_RGB_COLORS, &Bits, nullptr, 0);
            if (LogoBitmap == nullptr)
            {
                return;
            }
            LogoDrawSize = Size;

            // A DIB stores blue first.
            const float Back[3] = { float(GetBValue(Background)), float(GetGValue(Background)), float(GetRValue(Background)) };
            uint8* Dest = static_cast<uint8*>(Bits);

            for (int Y = 0; Y < Size; ++Y)
            {
                const int Y0 = Y * LogoHeight / Size;
                const int Y1 = ((Y + 1) * LogoHeight + Size - 1) / Size;
                for (int X = 0; X < Size; ++X)
                {
                    const int X0 = X * LogoWidth / Size;
                    const int X1 = ((X + 1) * LogoWidth + Size - 1) / Size;

                    // Summed premultiplied, so transparent edge texels add no dark fringe.
                    float Sum[3] = {};
                    float Alpha  = 0.0f;
                    for (int SourceY = Y0; SourceY < Y1; ++SourceY)
                    {
                        for (int SourceX = X0; SourceX < X1; ++SourceX)
                        {
                            const uint8* Texel = LogoRGBA.GetData() + (SourceY * LogoWidth + SourceX) * 4;
                            const float TexelAlpha = Texel[3] / 255.0f;
                            Sum[0] += Texel[2] * TexelAlpha;
                            Sum[1] += Texel[1] * TexelAlpha;
                            Sum[2] += Texel[0] * TexelAlpha;
                            Alpha  += TexelAlpha;
                        }
                    }

                    const float Count = float((X1 - X0) * (Y1 - Y0));
                    for (int Channel = 0; Channel < 3; ++Channel)
                    {
                        Dest[Channel] = static_cast<uint8>((Sum[Channel] + Back[Channel] * (Count - Alpha)) / Count + 0.5f);
                    }
                    Dest[3] = 255;
                    Dest += 4;
                }
            }
        }

        void Paint()
        {
            PAINTSTRUCT PaintInfo;
            const HDC WindowDC = BeginPaint(Window, &PaintInfo);

            RECT Client;
            GetClientRect(Window, &Client);

            // Drawn off screen and copied once, so the status line never flickers as it changes.
            const HDC     DC        = CreateCompatibleDC(WindowDC);
            const HBITMAP Buffer    = CreateCompatibleBitmap(WindowDC, Client.right, Client.bottom);
            const HGDIOBJ OldBuffer = SelectObject(DC, Buffer);

            Fill(DC, Client, Background);

            if (LogoBitmap != nullptr)
            {
                const HDC     LogoDC  = CreateCompatibleDC(WindowDC);
                const HGDIOBJ OldLogo = SelectObject(LogoDC, LogoBitmap);
                BitBlt(DC, (Client.right - LogoDrawSize) / 2, Scale(LogoTop), LogoDrawSize, LogoDrawSize, LogoDC, 0, 0, SRCCOPY);
                SelectObject(LogoDC, OldLogo);
                DeleteDC(LogoDC);
            }

            SetBkMode(DC, TRANSPARENT);
            const UINT LineFormat = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX;

            const HGDIOBJ OldFont = SelectObject(DC, TitleFont);
            SetTextColor(DC, TitleColor);
            RECT TitleRect = { 0, Scale(TitleTop), Client.right, Scale(TitleTop + TitleHeight) };
            DrawTextW(DC, Title, -1, &TitleRect, LineFormat | DT_CENTER);

            wchar_t StatusNow[TextCapacity];
            AcquireSRWLockShared(&StatusLock);
            wcscpy_s(StatusNow, Status);
            ReleaseSRWLockShared(&StatusLock);

            SelectObject(DC, StatusFont);
            SetTextColor(DC, StatusColor);
            const int Inset = Scale(StatusInset);
            const int Base  = Client.bottom - Scale(StatusBottom);
            RECT StatusRect = { Inset, Base - Scale(StatusHeight), Client.right - Inset, Base };
            DrawTextW(DC, StatusNow, -1, &StatusRect, LineFormat);
            SelectObject(DC, OldFont);

            // A bar sweeping along the bottom edge shows the process is alive through a long stage.
            const int BarTop = Client.bottom - Scale(BarHeight);
            Fill(DC, RECT{ 0, BarTop, Client.right, Client.bottom }, BarTrack);

            const int   SegmentWidth = Client.right / 4;
            const float Phase        = float((GetTickCount() - AnimationStart) % BarPeriodMs) / float(BarPeriodMs);
            const int   SegmentLeft  = int(Phase * float(Client.right + SegmentWidth)) - SegmentWidth;
            const RECT  Segment      = { SegmentLeft > 0 ? SegmentLeft : 0, BarTop,
                                         SegmentLeft + SegmentWidth < Client.right ? SegmentLeft + SegmentWidth : Client.right, Client.bottom };
            if (Segment.right > Segment.left)
            {
                Fill(DC, Segment, BarColor);
            }

            BitBlt(WindowDC, 0, 0, Client.right, Client.bottom, DC, 0, 0, SRCCOPY);

            SelectObject(DC, OldBuffer);
            DeleteObject(Buffer);
            DeleteDC(DC);
            EndPaint(Window, &PaintInfo);
        }

        LRESULT HandleMessage(UINT Message, WPARAM WParam, LPARAM LParam)
        {
            switch (Message)
            {
            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT:
                Paint();
                return 0;

            case WM_TIMER:
                InvalidateRect(Window, nullptr, FALSE);
                return 0;

            // Draggable anywhere, like the title bar it does not have.
            case WM_NCHITTEST:
                return HTCAPTION;

            // Alt+F4 cannot cancel startup, since only its owner closes the splash.
            case WM_CLOSE:
                return 0;

            case WM_DPICHANGED:
            {
                Dpi = HIWORD(WParam);
                RebuildForDpi();
                const RECT* Suggested = reinterpret_cast<const RECT*>(LParam);
                SetWindowPos(Window, nullptr, Suggested->left, Suggested->top,
                    Suggested->right - Suggested->left, Suggested->bottom - Suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
                InvalidateRect(Window, nullptr, FALSE);
                return 0;
            }

            case CloseMessage:
                KillTimer(Window, AnimationTimer);
                DestroyWindow(Window);
                return 0;

            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;

            default:
                return DefWindowProcW(Window, Message, WParam, LParam);
            }
        }

        static LRESULT CALLBACK WindowProc(HWND Handle, UINT Message, WPARAM WParam, LPARAM LParam)
        {
            if (Message == WM_NCCREATE)
            {
                FImpl* Created = static_cast<FImpl*>(reinterpret_cast<const CREATESTRUCTW*>(LParam)->lpCreateParams);
                Created->Window = Handle;
                SetWindowLongPtrW(Handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(Created));
            }

            FImpl* Self = reinterpret_cast<FImpl*>(GetWindowLongPtrW(Handle, GWLP_USERDATA));
            return Self != nullptr ? Self->HandleMessage(Message, WParam, LParam) : DefWindowProcW(Handle, Message, WParam, LParam);
        }

        TVector<uint8> LogoRGBA;
        int32          LogoWidth  = 0;
        int32          LogoHeight = 0;
        wchar_t        Title[TextCapacity] = L"";

        SRWLOCK StatusLock = SRWLOCK_INIT;
        wchar_t Status[TextCapacity] = L"Starting";

        // Written by the splash thread before Ready is set, and only read after it.
        HWND   Window = nullptr;
        HANDLE Ready  = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        //~ Touched only by the splash thread.

        HBITMAP LogoBitmap     = nullptr;
        int     LogoDrawSize   = 0;
        HFONT   TitleFont      = nullptr;
        HFONT   StatusFont     = nullptr;
        UINT    Dpi            = USER_DEFAULT_SCREEN_DPI;
        DWORD   AnimationStart = 0;

        FThread Thread;
    };

    FSplashWindow::FSplashWindow(FStringView Title, TVector<uint8>&& LogoRGBA, int32 LogoWidth, int32 LogoHeight)
        : Impl(MakeUnique<FImpl>(Title, Move(LogoRGBA), LogoWidth, LogoHeight))
    {
    }

    FSplashWindow::~FSplashWindow() = default;

    void FSplashWindow::SetStatus(FStringView Status)
    {
        Impl->SetStatus(Status);
    }
}
