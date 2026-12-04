#include "RuntimePCH.h"
#ifdef _WIN32

#include "Core/Windows/SplashScreen.h"
#include "Containers/Vector.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dwmapi.h>

#pragma comment(lib, "dwmapi.lib")

namespace Lumina::Splash::Platform
{
    namespace
    {
        constexpr wchar_t kClassName[] = L"LuminaSplash";
        constexpr UINT    kCloseMessage = WM_APP + 1;
        constexpr UINT_PTR kAnimTimer = 1;

        // Layout at 96 DPI, scaled by the monitor's DPI.
        constexpr int kWidth       = 560;
        constexpr int kHeight      = 320;
        constexpr int kLogoSize    = 128;
        constexpr int kLogoTop     = 44;
        constexpr int kTitleTop    = 184;
        constexpr int kTitleHeight = 40;
        constexpr int kStatusInset = 24;
        constexpr int kStatusBottom = 18;
        constexpr int kStatusHeight = 20;
        constexpr int kBarHeight   = 3;

        constexpr COLORREF kBackground = RGB(22, 22, 26);
        constexpr COLORREF kTitleColor = RGB(236, 236, 242);
        constexpr COLORREF kStatusColor = RGB(150, 150, 162);
        constexpr COLORREF kBarTrack   = RGB(38, 38, 44);
        constexpr COLORREF kBarColor   = RGB(122, 162, 255);

        struct FSplashState
        {
            HANDLE  Thread = nullptr;
            HANDLE  Ready  = nullptr;
            HWND    Window = nullptr;

            // Straight RGBA8 as decoded, kept so the logo can be resampled when the DPI changes.
            TVector<uint8> LogoRGBA;
            int32   LogoWidth  = 0;
            int32   LogoHeight = 0;

            // Owned by the splash thread.
            HBITMAP LogoBitmap = nullptr;
            int     LogoDrawSize = 0;
            HFONT   TitleFont  = nullptr;
            HFONT   StatusFont = nullptr;
            HICON   Icon       = nullptr;
            UINT    Dpi        = 96;
            DWORD   AnimStart  = 0;

            SRWLOCK StatusLock = SRWLOCK_INIT;
            wchar_t Status[256] = L"Starting";
        };

        FSplashState GState;

        int Scale(int Value)
        {
            return MulDiv(Value, (int)GState.Dpi, 96);
        }

        HBITMAP CreateDIB(int Width, int Height, uint8** OutBits)
        {
            BITMAPINFO Info = {};
            Info.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            Info.bmiHeader.biWidth       = Width;
            Info.bmiHeader.biHeight      = -Height; // top-down
            Info.bmiHeader.biPlanes      = 1;
            Info.bmiHeader.biBitCount    = 32;
            Info.bmiHeader.biCompression = BI_RGB;
            void* Bits = nullptr;
            HBITMAP Bitmap = CreateDIBSection(nullptr, &Info, DIB_RGB_COLORS, &Bits, nullptr, 0);
            *OutBits = static_cast<uint8*>(Bits);
            return Bitmap;
        }

        // Box-filters the logo down to Size x Size and composites it onto the background, so painting is a plain blit.
        void RebuildLogo()
        {
            if (GState.LogoBitmap != nullptr)
            {
                DeleteObject(GState.LogoBitmap);
                GState.LogoBitmap = nullptr;
            }
            if (GState.LogoRGBA.IsEmpty())
            {
                return;
            }

            const int Size = Scale(kLogoSize);
            uint8* Dest = nullptr;
            GState.LogoBitmap = CreateDIB(Size, Size, &Dest);
            if (GState.LogoBitmap == nullptr)
            {
                return;
            }
            GState.LogoDrawSize = Size;

            const int SrcW = GState.LogoWidth;
            const int SrcH = GState.LogoHeight;
            const uint8* Src = GState.LogoRGBA.GetData();
            const float BgR = GetRValue(kBackground), BgG = GetGValue(kBackground), BgB = GetBValue(kBackground);

            for (int Y = 0; Y < Size; ++Y)
            {
                const int Y0 = Y * SrcH / Size;
                const int Y1 = ((Y + 1) * SrcH + Size - 1) / Size;
                for (int X = 0; X < Size; ++X)
                {
                    const int X0 = X * SrcW / Size;
                    const int X1 = ((X + 1) * SrcW + Size - 1) / Size;

                    // Averaged premultiplied, so transparent edge texels add no dark fringe.
                    float R = 0, G = 0, B = 0, A = 0;
                    int Count = 0;
                    for (int SY = Y0; SY < Y1; ++SY)
                    {
                        for (int SX = X0; SX < X1; ++SX)
                        {
                            const uint8* P = Src + (SY * SrcW + SX) * 4;
                            const float Alpha = P[3] / 255.0f;
                            R += P[0] * Alpha;
                            G += P[1] * Alpha;
                            B += P[2] * Alpha;
                            A += Alpha;
                            ++Count;
                        }
                    }
                    if (Count > 0)
                    {
                        R /= Count; G /= Count; B /= Count; A /= Count;
                    }

                    uint8* D = Dest + (Y * Size + X) * 4;
                    D[0] = (uint8)(B + BgB * (1.0f - A) + 0.5f);
                    D[1] = (uint8)(G + BgG * (1.0f - A) + 0.5f);
                    D[2] = (uint8)(R + BgR * (1.0f - A) + 0.5f);
                    D[3] = 255;
                }
            }
        }

        HICON CreateLogoIcon()
        {
            if (GState.LogoRGBA.IsEmpty())
            {
                return nullptr;
            }

            uint8* Bits = nullptr;
            HBITMAP Color = CreateDIB(GState.LogoWidth, GState.LogoHeight, &Bits);
            if (Color == nullptr)
            {
                return nullptr;
            }
            const uint8* Src = GState.LogoRGBA.GetData();
            for (int32 I = 0; I < GState.LogoWidth * GState.LogoHeight; ++I)
            {
                Bits[I * 4 + 0] = Src[I * 4 + 2];
                Bits[I * 4 + 1] = Src[I * 4 + 1];
                Bits[I * 4 + 2] = Src[I * 4 + 0];
                Bits[I * 4 + 3] = Src[I * 4 + 3];
            }
            HBITMAP Mask = CreateBitmap(GState.LogoWidth, GState.LogoHeight, 1, 1, nullptr);

            ICONINFO Info = {};
            Info.fIcon    = TRUE;
            Info.hbmColor = Color;
            Info.hbmMask  = Mask;
            HICON Icon = CreateIconIndirect(&Info);

            DeleteObject(Color);
            DeleteObject(Mask);
            return Icon;
        }

        void RebuildFonts()
        {
            if (GState.TitleFont)  { DeleteObject(GState.TitleFont); }
            if (GState.StatusFont) { DeleteObject(GState.StatusFont); }
            GState.TitleFont  = CreateFontW(-Scale(30), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            GState.StatusFont = CreateFontW(-Scale(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        }

        void FillSolid(HDC DC, const RECT& Rect, COLORREF Color)
        {
            SetDCBrushColor(DC, Color);
            FillRect(DC, &Rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }

        // One line in Rect, vertically centered and cut with an ellipsis when too wide.
        // ExtTextOut rather than DrawText, which the PCH compiles out with NODRAWTEXT.
        void DrawLine(HDC DC, const wchar_t* Text, const RECT& Rect, bool bCenter)
        {
            const int MaxWidth = Rect.right - Rect.left;
            wchar_t Buffer[260];
            wcsncpy_s(Buffer, Text, _TRUNCATE);
            int Length = (int)wcslen(Buffer);

            SIZE Extent = {};
            GetTextExtentPoint32W(DC, Buffer, Length, &Extent);
            if (Extent.cx > MaxWidth && Length > 0)
            {
                SIZE Dots = {};
                GetTextExtentPoint32W(DC, L"...", 3, &Dots);
                int Fit = 0;
                GetTextExtentExPointW(DC, Buffer, Length, MaxWidth - Dots.cx > 0 ? MaxWidth - Dots.cx : 0, &Fit, nullptr, &Extent);
                if (Fit > (int)std::size(Buffer) - 4)
                {
                    Fit = (int)std::size(Buffer) - 4;
                }
                wcscpy_s(Buffer + Fit, std::size(Buffer) - Fit, L"...");
                Length = Fit + 3;
                GetTextExtentPoint32W(DC, Buffer, Length, &Extent);
            }

            const int X = bCenter ? Rect.left + (MaxWidth - Extent.cx) / 2 : Rect.left;
            const int Y = Rect.top + ((Rect.bottom - Rect.top) - Extent.cy) / 2;
            ExtTextOutW(DC, X, Y, ETO_CLIPPED, &Rect, Buffer, (UINT)Length, nullptr);
        }

        void Paint(HWND Window)
        {
            PAINTSTRUCT PS;
            HDC WindowDC = BeginPaint(Window, &PS);

            RECT Client;
            GetClientRect(Window, &Client);
            const int Width  = Client.right;
            const int Height = Client.bottom;

            // Drawn off screen and blitted once, so the status line never flickers as it changes.
            HDC     DC     = CreateCompatibleDC(WindowDC);
            HBITMAP Buffer = CreateCompatibleBitmap(WindowDC, Width, Height);
            HGDIOBJ OldBuffer = SelectObject(DC, Buffer);

            FillSolid(DC, Client, kBackground);

            if (GState.LogoBitmap != nullptr)
            {
                HDC LogoDC = CreateCompatibleDC(WindowDC);
                HGDIOBJ OldLogo = SelectObject(LogoDC, GState.LogoBitmap);
                BitBlt(DC, (Width - GState.LogoDrawSize) / 2, Scale(kLogoTop), GState.LogoDrawSize, GState.LogoDrawSize, LogoDC, 0, 0, SRCCOPY);
                SelectObject(LogoDC, OldLogo);
                DeleteDC(LogoDC);
            }

            SetBkMode(DC, TRANSPARENT);

            HGDIOBJ OldFont = SelectObject(DC, GState.TitleFont);
            SetTextColor(DC, kTitleColor);
            RECT TitleRect = { 0, Scale(kTitleTop), Width, Scale(kTitleTop + kTitleHeight) };
            DrawLine(DC, L"Lumina Engine", TitleRect, true);

            wchar_t Status[256];
            AcquireSRWLockShared(&GState.StatusLock);
            wcscpy_s(Status, GState.Status);
            ReleaseSRWLockShared(&GState.StatusLock);

            SelectObject(DC, GState.StatusFont);
            SetTextColor(DC, kStatusColor);
            const int Inset = Scale(kStatusInset);
            const int StatusBottom = Height - Scale(kStatusBottom);
            RECT StatusRect = { Inset, StatusBottom - Scale(kStatusHeight), Width - Inset, StatusBottom };
            DrawLine(DC, Status, StatusRect, false);
            SelectObject(DC, OldFont);

            // An indeterminate bar along the bottom edge, which shows the process is alive through long stages.
            const int BarHeight = Scale(kBarHeight);
            const RECT Track = { 0, Height - BarHeight, Width, Height };
            FillSolid(DC, Track, kBarTrack);

            const int SegmentWidth = Width / 4;
            const DWORD Period = 1600;
            const float T = (float)((GetTickCount() - GState.AnimStart) % Period) / (float)Period;
            const int SegmentLeft = (int)(T * (float)(Width + SegmentWidth)) - SegmentWidth;
            RECT Segment = { SegmentLeft < 0 ? 0 : SegmentLeft, Height - BarHeight,
                             SegmentLeft + SegmentWidth > Width ? Width : SegmentLeft + SegmentWidth, Height };
            if (Segment.right > Segment.left)
            {
                FillSolid(DC, Segment, kBarColor);
            }

            BitBlt(WindowDC, 0, 0, Width, Height, DC, 0, 0, SRCCOPY);

            SelectObject(DC, OldBuffer);
            DeleteObject(Buffer);
            DeleteDC(DC);
            EndPaint(Window, &PS);
        }

        void PlaceWindow(HWND Window)
        {
            GState.Dpi = GetDpiForWindow(Window);

            // The main window centers on the primary monitor, so the splash sits where it is about to appear.
            MONITORINFO Monitor = { sizeof(MONITORINFO) };
            GetMonitorInfoW(MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY), &Monitor);
            const RECT& Work = Monitor.rcWork;

            const int Width  = Scale(kWidth);
            const int Height = Scale(kHeight);
            SetWindowPos(Window, nullptr,
                Work.left + (Work.right - Work.left - Width) / 2,
                Work.top + (Work.bottom - Work.top - Height) / 2,
                Width, Height, SWP_NOZORDER | SWP_NOACTIVATE);
        }

        LRESULT CALLBACK WindowProc(HWND Window, UINT Message, WPARAM WParam, LPARAM LParam)
        {
            switch (Message)
            {
            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT:
                Paint(Window);
                return 0;

            case WM_TIMER:
                InvalidateRect(Window, nullptr, FALSE);
                return 0;

            case WM_NCHITTEST:
                // Draggable anywhere, like the title bar it does not have.
                return HTCAPTION;

            case WM_CLOSE:
                // Alt+F4 cannot cancel startup; only the engine closes the splash.
                return 0;

            case WM_DPICHANGED:
            {
                GState.Dpi = HIWORD(WParam);
                RebuildFonts();
                RebuildLogo();
                const RECT* Suggested = reinterpret_cast<const RECT*>(LParam);
                SetWindowPos(Window, nullptr, Suggested->left, Suggested->top,
                    Suggested->right - Suggested->left, Suggested->bottom - Suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
                InvalidateRect(Window, nullptr, FALSE);
                return 0;
            }

            case kCloseMessage:
                KillTimer(Window, kAnimTimer);
                DestroyWindow(Window);
                return 0;

            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;

            default:
                return DefWindowProcW(Window, Message, WParam, LParam);
            }
        }

        DWORD WINAPI SplashThread(LPVOID)
        {
            // GLFW may not have made the process DPI aware yet, and an unaware splash would be bitmap-stretched and blurry.
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

            const HINSTANCE Instance = GetModuleHandleW(nullptr);
            GState.Icon = CreateLogoIcon();

            WNDCLASSEXW Class = { sizeof(WNDCLASSEXW) };
            Class.style         = CS_DROPSHADOW;
            Class.lpfnWndProc   = WindowProc;
            Class.hInstance     = Instance;
            Class.hCursor       = LoadCursorW(nullptr, IDC_APPSTARTING);
            Class.hIcon         = GState.Icon;
            Class.hIconSm       = GState.Icon;
            Class.lpszClassName = kClassName;
            RegisterClassExW(&Class);

            // WS_EX_APPWINDOW gives the splash a taskbar button, so a slow start still reads as running.
            HWND Window = CreateWindowExW(WS_EX_APPWINDOW, kClassName, L"Lumina", WS_POPUP,
                0, 0, kWidth, kHeight, nullptr, nullptr, Instance, nullptr);

            if (Window != nullptr)
            {
                PlaceWindow(Window);
                RebuildFonts();
                RebuildLogo();

                const DWM_WINDOW_CORNER_PREFERENCE Corners = DWMWCP_ROUND;
                DwmSetWindowAttribute(Window, DWMWA_WINDOW_CORNER_PREFERENCE, &Corners, sizeof(Corners));

                GState.AnimStart = GetTickCount();
                SetTimer(Window, kAnimTimer, 16, nullptr);

                ShowWindow(Window, SW_SHOW);
                UpdateWindow(Window);
            }

            GState.Window = Window;
            SetEvent(GState.Ready);

            if (Window != nullptr)
            {
                MSG Msg;
                while (GetMessageW(&Msg, nullptr, 0, 0) > 0)
                {
                    TranslateMessage(&Msg);
                    DispatchMessageW(&Msg);
                }
            }

            UnregisterClassW(kClassName, Instance);
            if (GState.LogoBitmap) { DeleteObject(GState.LogoBitmap); GState.LogoBitmap = nullptr; }
            if (GState.TitleFont)  { DeleteObject(GState.TitleFont);  GState.TitleFont = nullptr; }
            if (GState.StatusFont) { DeleteObject(GState.StatusFont); GState.StatusFont = nullptr; }
            if (GState.Icon)       { DestroyIcon(GState.Icon);        GState.Icon = nullptr; }
            return 0;
        }
    }

    void Open(const uint8* LogoRGBA, int32 LogoWidth, int32 LogoHeight)
    {
        if (GState.Thread != nullptr)
        {
            return;
        }

        GState.LogoRGBA.Reset();
        if (LogoRGBA != nullptr && LogoWidth > 0 && LogoHeight > 0)
        {
            GState.LogoRGBA.Append(LogoRGBA, LogoWidth * LogoHeight * 4);
            GState.LogoWidth  = LogoWidth;
            GState.LogoHeight = LogoHeight;
        }

        GState.Ready  = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        GState.Thread = CreateThread(nullptr, 0, SplashThread, nullptr, 0, nullptr);
        if (GState.Thread == nullptr)
        {
            CloseHandle(GState.Ready);
            GState.Ready = nullptr;
            return;
        }

        // Waits for the window, so a Close right after Open always finds it.
        WaitForSingleObject(GState.Ready, 2000);
    }

    void SetStatus(FStringView Status)
    {
        if (GState.Thread == nullptr)
        {
            return;
        }

        AcquireSRWLockExclusive(&GState.StatusLock);
        const int Written = MultiByteToWideChar(CP_UTF8, 0, Status.GetData(), Status.Len(), GState.Status, (int)(std::size(GState.Status) - 1));
        GState.Status[Written > 0 ? Written : 0] = L'\0';
        ReleaseSRWLockExclusive(&GState.StatusLock);

        if (GState.Window != nullptr)
        {
            InvalidateRect(GState.Window, nullptr, FALSE);
        }
    }

    void Close()
    {
        if (GState.Thread == nullptr)
        {
            return;
        }

        if (GState.Window != nullptr)
        {
            PostMessageW(GState.Window, kCloseMessage, 0, 0);
        }
        WaitForSingleObject(GState.Thread, 2000);

        CloseHandle(GState.Thread);
        CloseHandle(GState.Ready);
        GState.Thread = nullptr;
        GState.Ready  = nullptr;
        GState.Window = nullptr;
        GState.LogoRGBA.Reset();
    }
}

#endif
