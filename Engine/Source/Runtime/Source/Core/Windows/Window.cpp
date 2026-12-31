#include "RuntimePCH.h"
#include "Memory/MemoryTracking.h"
#include "Window.h"
#include "Core/Windows/GLFWInclude.h"
#include "stb_image.h"
#include "Core/Application/Application.h"
#include "Core/Templates/LuminaTemplate.h"
#include "Events/Event.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "Platform/Input/PlatformInput.h"
#include "Platform/Platform.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Log/Log.h"

namespace
{
	void GLFWErrorCallback(int error, const char* description)
	{
		// 65540 = invalid scancode; spammed by some keyboard layouts.
		if (error == 65540 || error == GLFW_FORMAT_UNAVAILABLE)
		{
			return;
		}
		LOG_CRITICAL("GLFW Error: {0} | {1}", error, description);
	}

	void* CustomGLFWAllocate(size_t size, void* user)
	{
		LUMINA_MEMORY_SCOPE("Windowing");
		return Lumina::Memory::Malloc(size);
	}

	void* CustomGLFWReallocate(void* block, size_t size, void* user)
	{
		LUMINA_MEMORY_SCOPE("Windowing");
		return Lumina::Memory::Realloc(block, size);
	}

	void CustomGLFWDeallocate(void* block, void* user)
	{
		Lumina::Memory::Free(block);
	}

	GLFWallocator CustomAllocator =
	{
		CustomGLFWAllocate,
		CustomGLFWReallocate,
		CustomGLFWDeallocate,
		nullptr
	};
}


namespace Lumina
{
	// All GLFW-facing state lives here so glfw3.h never reaches the public header.
	struct FWindowImpl
	{
		GLFWwindow*		Window = nullptr;
		FWindow*		Owner = nullptr;
		FWindowSpecs	Specs;
		double			LastMouseX = 0.0;
		double			LastMouseY = 0.0;
		bool			bFirstMouseUpdate = true;
		bool			bInitialized = false;
		bool			bTitleBarHovered = false;
		FWindowEventGate Gate;
		TUniquePtr<FPlatformWindowInput> PlatformInput;

		EWindowMode		Mode = EWindowMode::Windowed;

		// Where the window sat before it went fullscreen, so returning to Windowed puts it back.
		int				WindowedX = 0;
		int				WindowedY = 0;
		int				WindowedWidth = 0;
		int				WindowedHeight = 0;
	};

	FWindowResizeDelegate FWindow::OnWindowResized;

	namespace
	{
		FWindowImpl* ImplFrom(GLFWwindow* Window)
		{
			return static_cast<FWindowImpl*>(glfwGetWindowUserPointer(Window));
		}

		template<auto Delegate, typename... TArgs>
		void BroadcastFrom(GLFWwindow* Window, TArgs... Args)
		{
			if (FWindowImpl* Impl = ImplFrom(Window))
			{
				Impl->Gate.Dispatch([Owner = Impl->Owner, ...Args = Move(Args)]
				{
					(Owner->*Delegate).Broadcast(Owner, Args...);
				});
			}
		}

		void MouseButtonCallback(GLFWwindow* Window, int Button, int Action, int /*Mods*/)
		{
			if (Action != GLFW_PRESS && Action != GLFW_RELEASE)
			{
				return;
			}

			if (FWindowImpl* Impl = ImplFrom(Window); Impl && Impl->PlatformInput->IsMouseFromTouch())
			{
				return;
			}

			double xpos, ypos;
			glfwGetCursorPos(Window, &xpos, &ypos);

			FMouseButtonInput Input;
			Input.Button   = static_cast<EMouseKey>(Button);
			Input.bPressed = Action == GLFW_PRESS;
			Input.X        = (float)xpos;
			Input.Y        = (float)ypos;

			BroadcastFrom<&FWindow::OnMouseButton>(Window, Input);
		}

		void MousePosCallback(GLFWwindow* Window, double xpos, double ypos)
		{
			FWindowImpl* Impl = ImplFrom(Window);
			if (Impl == nullptr || Impl->PlatformInput->IsMouseFromTouch())
			{
				return;
			}

			FMouseMoveInput Input;
			Input.X = (float)xpos;
			Input.Y = (float)ypos;

			if (!Impl->bFirstMouseUpdate)
			{
				Input.DeltaX = (float)(xpos - Impl->LastMouseX);
				Input.DeltaY = (float)(ypos - Impl->LastMouseY);
			}

			Impl->LastMouseX = xpos;
			Impl->LastMouseY = ypos;
			Impl->bFirstMouseUpdate = false;

			Impl->Gate.Dispatch([Owner = Impl->Owner, Input]
			{
				Owner->OnMouseMove.Broadcast(Owner, Input);
			}, FVector2(Input.DeltaX, Input.DeltaY));
		}

		void MouseScrollCallback(GLFWwindow* Window, double /*xoffset*/, double yoffset)
		{
			// Vertical scroll only.
			BroadcastFrom<&FWindow::OnScroll>(Window, FMouseScrollInput{ (float)yoffset });
		}

		void KeyCallback(GLFWwindow* Window, int Key, int /*Scancode*/, int Action, int Mods)
		{
			if (Key == GLFW_KEY_UNKNOWN)
			{
				return;
			}

			FKeyInput Input;
			Input.Key      = static_cast<EKey>(Key);
			Input.bPressed = Action != GLFW_RELEASE;
			Input.bRepeat  = Action == GLFW_REPEAT;
			Input.bCtrl    = (Mods & GLFW_MOD_CONTROL) != 0;
			Input.bShift   = (Mods & GLFW_MOD_SHIFT) != 0;
			Input.bAlt     = (Mods & GLFW_MOD_ALT) != 0;
			Input.bSuper   = (Mods & GLFW_MOD_SUPER) != 0;

			BroadcastFrom<&FWindow::OnKey>(Window, Input);
		}

		void CharCallback(GLFWwindow* Window, unsigned int Codepoint)
		{
			BroadcastFrom<&FWindow::OnChar>(Window, (uint32)Codepoint);
		}

		void WindowResizeCallback(GLFWwindow* Window, int width, int height)
		{
			FWindowImpl* Impl = ImplFrom(Window);
			Impl->Gate.Dispatch([Impl, width, height]
			{
				Impl->Specs.Extent.x = width;
				Impl->Specs.Extent.y = height;

				FWindow::OnWindowResized.Broadcast(Impl->Owner, Impl->Specs.Extent);
			});
		}

		void WindowDropCallback(GLFWwindow* Window, int PathCount, const char* Paths[])
		{
			double xpos, ypos;
			glfwGetCursorPos(Window, &xpos, &ypos);

			TVector<FFixedString> StringPaths;

			for (int i = 0; i < PathCount; ++i)
			{
				StringPaths.Emplace(Paths[i]);
			}

			BroadcastFrom<&FWindow::OnFileDrop>(Window, StringPaths, static_cast<float>(xpos), static_cast<float>(ypos));
		}

		void WindowCloseCallback(GLFWwindow* Window)
		{
			BroadcastFrom<&FWindow::OnCloseRequested>(Window);
		}

		void TitleBarHitTestCallback(GLFWwindow* Window, int /*x*/, int /*y*/, int* hit)
		{
			const FWindowImpl* Impl = ImplFrom(Window);
			*hit = (Impl != nullptr && Impl->bTitleBarHovered) ? 1 : 0;
		}

		[[maybe_unused]] GLFWmonitor* GetCurrentMonitor(GLFWwindow* window)
		{
			int windowX, windowY, windowWidth, windowHeight;
			glfwGetWindowPos(window, &windowX, &windowY);
			glfwGetWindowSize(window, &windowWidth, &windowHeight);

			int monitorCount;
			GLFWmonitor** monitors = glfwGetMonitors(&monitorCount);

			GLFWmonitor* bestMonitor = nullptr;
			int maxOverlap = 0;

			for (int i = 0; i < monitorCount; ++i)
			{
				int monitorX, monitorY, monitorWidth, monitorHeight;
				glfwGetMonitorWorkarea(monitors[i], &monitorX, &monitorY, &monitorWidth, &monitorHeight);

				int overlapX = Math::Max(0, Math::Min(windowX + windowWidth, monitorX + monitorWidth) - Math::Max(windowX, monitorX));
				int overlapY = Math::Max(0, Math::Min(windowY + windowHeight, monitorY + monitorHeight) - Math::Max(windowY, monitorY));
				int overlapArea = overlapX * overlapY;

				if (overlapArea > maxOverlap)
				{
					maxOverlap = overlapArea;
					bestMonitor = monitors[i];
				}
			}

			return bestMonitor;
		}
	}

	FWindow::FWindow(const FWindowSpecs& InSpecs)
		: Impl(MakeUnique<FWindowImpl>())
	{
		Impl->Owner = this;
		Impl->Specs = InSpecs;
		Init();
	}

	FWindow::~FWindow()
	{
		Impl->PlatformInput.Reset();
		glfwDestroyWindow(Impl->Window);
		glfwTerminate();
	}

	void FWindow::Init()
	{
		if (LIKELY(!Impl->bInitialized))
		{
			glfwInitAllocator(&CustomAllocator);
			glfwInit();
			glfwSetErrorCallback(GLFWErrorCallback);

			glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
			glfwWindowHint(GLFW_TITLEBAR, Impl->Specs.bShowTitlebar ? GLFW_TRUE : GLFW_FALSE);
			// Shown only after the icon is set, or the taskbar button can keep the default class icon.
			glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

			GLFWmonitor* Monitor = glfwGetPrimaryMonitor();
			const GLFWvidmode* Mode = glfwGetVideoMode(Monitor);

			int PosX = 0;
			int PosY = 0;
			if (Impl->Specs.bStartMaximized)
			{
				// Made at the size it maximizes to, so the frame drawn while it is hidden is the one that fits when it shows.
				int Width = 0;
				int Height = 0;
				glfwGetMonitorWorkarea(Monitor, &PosX, &PosY, &Width, &Height);
				Impl->Specs.Extent = FUIntVector2((uint32)Width, (uint32)Height);
			}
			else
			{
				if (Impl->Specs.Extent.x == 0 || Impl->Specs.Extent.y == 0)
				{
					Impl->Specs.Extent.x = Mode->width - 300;
					Impl->Specs.Extent.y = Mode->height - 300;
				}
				PosX = (Mode->width  - (int)Impl->Specs.Extent.x) / 2;
				PosY = (Mode->height - (int)Impl->Specs.Extent.y) / 2;
			}

			Impl->Window = glfwCreateWindow(Impl->Specs.Extent.x, Impl->Specs.Extent.y, *Impl->Specs.Title, nullptr, nullptr);
			glfwSetWindowAttrib(Impl->Window, GLFW_RESIZABLE, GLFW_TRUE);
			
			glfwSetWindowSizeLimits(Impl->Window, 640, 360, GLFW_DONT_CARE, GLFW_DONT_CARE);
			

			glfwSetWindowPos(Impl->Window, PosX, PosY);
			if (Impl->Specs.bStartMaximized)
			{
				glfwSetWindowSize(Impl->Window, (int)Impl->Specs.Extent.x, (int)Impl->Specs.Extent.y);
			}

			LOG_TRACE("Initializing Window: {} (Width: {}p Height: {}p)", Impl->Specs.Title, Impl->Specs.Extent.x, Impl->Specs.Extent.y);

			// A packaged game reads the icon from its pak, which mounts later.
			if (!Paths::IsPackagedGame())
			{
				SetIcon(Paths::GetEngineResourceDirectory() + "/Textures/Lumina.png");
			}

			if (!Impl->Specs.bStartHidden)
			{
				Show();
			}

			FPlatformWindowInput::FHandlers Handlers;
			Handlers.TextEdit = [Window = Impl->Window](const FTextEditInput& Input) { BroadcastFrom<&FWindow::OnTextEdit>(Window, Input); };
			Handlers.Touch = [Window = Impl->Window](const FTouchInput& Input) { BroadcastFrom<&FWindow::OnTouch>(Window, Input); };
			Handlers.Char = [Window = Impl->Window](uint32 Codepoint) { BroadcastFrom<&FWindow::OnChar>(Window, Codepoint); };
			Impl->PlatformInput = MakeUnique<FPlatformWindowInput>(Impl->Window, Move(Handlers));

			glfwSetWindowUserPointer(Impl->Window, Impl.get());
			glfwSetMouseButtonCallback(Impl->Window, MouseButtonCallback);
			glfwSetCursorPosCallback(Impl->Window, MousePosCallback);
			glfwSetScrollCallback(Impl->Window, MouseScrollCallback);
			glfwSetKeyCallback(Impl->Window, KeyCallback);
			glfwSetCharCallback(Impl->Window, CharCallback);
			glfwSetWindowSizeCallback(Impl->Window, WindowResizeCallback);
			glfwSetDropCallback(Impl->Window, WindowDropCallback);
			glfwSetWindowCloseCallback(Impl->Window, WindowCloseCallback);

			if (!Impl->Specs.bShowTitlebar)
			{
				// Route title-bar hit-test through OS for native Aero Snap / drag-to-maximize.
				glfwSetTitlebarHitTestCallback(Impl->Window, TitleBarHitTestCallback);
			}
		}
	}

	void FWindow::Show()
	{
		// Maximizing shows the window as well.
		if (Impl->Specs.bStartMaximized)
		{
			glfwMaximizeWindow(Impl->Window);
		}
		else
		{
			glfwShowWindow(Impl->Window);
		}
	}

	void FWindowEventGate::Dispatch(TFunction<void()>&& Event, FVector2 MouseDelta)
	{
		if (!bHolding)
		{
			Event();
			return;
		}
		Held.Add(Move(Event));
		HeldMouseDelta += MouseDelta;
	}

	void FWindowEventGate::Release()
	{
		TVector<TFunction<void()>> Events = Move(Held);
		Held.Reset();
		HeldMouseDelta = FVector2(0.0f);
		for (TFunction<void()>& Event : Events)
		{
			Event();
		}
	}

	void FWindow::ProcessMessages()
	{
		Impl->Gate.Release();
		glfwPollEvents();
	}

	void FWindow::SetTextEntry(ETextEntry Entry, const FVector4& Caret)
	{
		Impl->PlatformInput->SetTextEntry(Entry, Caret);
	}

	void FWindow::SetTakesTouch(bool bTakes)
	{
		Impl->PlatformInput->SetTakesTouch(bTakes);
	}

	void FWindow::PumpLateMessages()
	{
		Impl->Gate.BeginHold();
		glfwPollEvents();
		Impl->Gate.EndHold();
	}

	FVector2 FWindow::GetLateMouseDelta() const
	{
		return Impl->Gate.GetHeldMouseDelta();
	}

	GLFWwindow* FWindow::GetWindow() const
	{
		return Impl->Window;
	}

	FUIntVector2 FWindow::GetExtent() const
	{
		FIntVector2 ReturnVal;
		glfwGetWindowSize(Impl->Window, &ReturnVal.x, &ReturnVal.y);

		return ReturnVal;
	}

	uint32 FWindow::GetWidth() const
	{
		return GetExtent().x;
	}

	float FWindow::GetContentScale() const
	{
		float XScale = 1.0f;
		float YScale = 1.0f;
		glfwGetWindowContentScale(Impl->Window, &XScale, &YScale);
		return Math::Max(XScale, YScale);
	}

	FUIntVector2 FWindow::GetMonitorResolution() const
	{
		GLFWmonitor* Monitor = GetCurrentMonitor(Impl->Window);
		if (Monitor == nullptr)
		{
			Monitor = glfwGetPrimaryMonitor();
		}
		if (const GLFWvidmode* Mode = glfwGetVideoMode(Monitor))
		{
			return FUIntVector2(Mode->width, Mode->height);
		}
		return FUIntVector2(1920, 1080);
	}

	float FWindow::GetRefreshRate() const
	{
		GLFWmonitor* Monitor = GetCurrentMonitor(Impl->Window);
		if (Monitor == nullptr)
		{
			Monitor = glfwGetPrimaryMonitor();
		}
		const GLFWvidmode* Mode = Monitor != nullptr ? glfwGetVideoMode(Monitor) : nullptr;
		return Mode != nullptr ? (float)Mode->refreshRate : 0.0f;
	}

	uint32 FWindow::GetHeight() const
	{
		return GetExtent().y;
	}

	bool FWindow::IsWindowMaximized() const
	{
		return glfwGetWindowAttrib(Impl->Window, GLFW_MAXIMIZED);
	}

	void FWindow::GetWindowPosition(int& X, int& Y)
	{
		glfwGetWindowPos(Impl->Window, &X, &Y);
	}

	void FWindow::SetWindowPosition(int X, int Y)
	{
		glfwSetWindowPos(Impl->Window, X, Y);
	}

	void FWindow::SetWindowSize(int X, int Y)
	{
		glfwSetWindowSize(Impl->Window, X, Y);
	}

	void FWindow::SetWindowMode(EWindowMode Mode, FUIntVector2 Resolution, int32 RefreshRate)
	{
		GLFWwindow* Window = Impl->Window;
		GLFWmonitor* Monitor = glfwGetWindowMonitor(Window);
		if (Monitor == nullptr)
		{
			Monitor = GetCurrentMonitor(Window);
		}
		if (Monitor == nullptr)
		{
			Monitor = glfwGetPrimaryMonitor();
		}
		const GLFWvidmode* Desktop = glfwGetVideoMode(Monitor);
		if (Desktop == nullptr)
		{
			return;
		}

		if (Impl->Mode == EWindowMode::Windowed)
		{
			glfwGetWindowPos(Window, &Impl->WindowedX, &Impl->WindowedY);
			glfwGetWindowSize(Window, &Impl->WindowedWidth, &Impl->WindowedHeight);
		}

		const int Width  = Resolution.x != 0 ? (int)Resolution.x : Desktop->width;
		const int Height = Resolution.y != 0 ? (int)Resolution.y : Desktop->height;

		int MonitorX = 0;
		int MonitorY = 0;
		glfwGetMonitorPos(Monitor, &MonitorX, &MonitorY);

		switch (Mode)
		{
		case EWindowMode::Fullscreen:
			glfwSetWindowMonitor(Window, Monitor, 0, 0, Width, Height, RefreshRate > 0 ? RefreshRate : GLFW_DONT_CARE);
			break;

		case EWindowMode::BorderlessFullscreen:
			glfwSetWindowAttrib(Window, GLFW_DECORATED, GLFW_FALSE);
			glfwSetWindowMonitor(Window, nullptr, MonitorX, MonitorY, Desktop->width, Desktop->height, GLFW_DONT_CARE);
			break;

		case EWindowMode::Windowed:
		{
			// An explicit size is centered on the monitor, and no size returns to where the window last was.
			const bool bExplicit = Resolution.x != 0 && Resolution.y != 0;
			const int TargetWidth  = bExplicit ? Width : (Impl->WindowedWidth > 0 ? Impl->WindowedWidth : Desktop->width - 300);
			const int TargetHeight = bExplicit ? Height : (Impl->WindowedHeight > 0 ? Impl->WindowedHeight : Desktop->height - 300);
			const int TargetX = bExplicit || Impl->WindowedWidth == 0 ? MonitorX + (Desktop->width - TargetWidth) / 2 : Impl->WindowedX;
			const int TargetY = bExplicit || Impl->WindowedHeight == 0 ? MonitorY + (Desktop->height - TargetHeight) / 2 : Impl->WindowedY;

			// Decorated first, since adding the frame afterward resizes the client area off the requested size.
			glfwSetWindowAttrib(Window, GLFW_DECORATED, GLFW_TRUE);
			glfwSetWindowMonitor(Window, nullptr, TargetX, TargetY, TargetWidth, TargetHeight, GLFW_DONT_CARE);
			glfwSetWindowSize(Window, TargetWidth, TargetHeight);
			break;
		}
		}

		Impl->Mode = Mode;
	}

	EWindowMode FWindow::GetWindowMode() const
	{
		return Impl->Mode;
	}

	TVector<SDisplayMode> FWindow::GetDisplayModes() const
	{
		TVector<SDisplayMode> Modes;

		GLFWmonitor* Monitor = glfwGetWindowMonitor(Impl->Window);
		if (Monitor == nullptr)
		{
			Monitor = GetCurrentMonitor(Impl->Window);
		}
		if (Monitor == nullptr)
		{
			Monitor = glfwGetPrimaryMonitor();
		}

		int Count = 0;
		const GLFWvidmode* VideoModes = Monitor != nullptr ? glfwGetVideoModes(Monitor, &Count) : nullptr;
		for (int Index = 0; Index < Count; ++Index)
		{
			SDisplayMode Mode;
			Mode.Width = VideoModes[Index].width;
			Mode.Height = VideoModes[Index].height;
			Mode.RefreshRate = VideoModes[Index].refreshRate;

			// The same size and rate repeats once per bit depth, which a settings menu has no use for.
			const bool bSeen = Algo::AnyOf(Modes, [&Mode](const SDisplayMode& Existing)
			{
				return Existing.Width == Mode.Width && Existing.Height == Mode.Height && Existing.RefreshRate == Mode.RefreshRate;
			});
			if (!bSeen)
			{
				Modes.Add(Mode);
			}
		}

		Algo::Sort(Modes, [](const SDisplayMode& A, const SDisplayMode& B)
		{
			if (A.Width != B.Width)
			{
				return A.Width > B.Width;
			}
			if (A.Height != B.Height)
			{
				return A.Height > B.Height;
			}
			return A.RefreshRate > B.RefreshRate;
		});
		return Modes;
	}

	void FWindow::SetTitle(const FString& Title)
	{
		Impl->Specs.Title = Title;
		glfwSetWindowTitle(Impl->Window, *Title);
	}

	void FWindow::SetIcon(FStringView Path)
	{
		Windowing::FWindowIcon Icon;
		if (Windowing::LoadWindowIcon(Path, Icon))
		{
			GLFWimage Image = { Icon.Width, Icon.Height, Icon.Pixels.GetData() };
			glfwSetWindowIcon(Impl->Window, 1, &Image);
		}
	}

	void FWindow::SetTitleBarHovered(bool bHovered)
	{
		Impl->bTitleBarHovered = bHovered;
	}

	void FWindow::SetCursorMode(ECursorMode Mode)
	{
		int Value = GLFW_CURSOR_NORMAL;
		switch (Mode)
		{
		case ECursorMode::Normal:   Value = GLFW_CURSOR_NORMAL;   break;
		case ECursorMode::Hidden:   Value = GLFW_CURSOR_HIDDEN;   break;
		case ECursorMode::Disabled: Value = GLFW_CURSOR_DISABLED; break;
		}
		glfwSetInputMode(Impl->Window, GLFW_CURSOR, Value);
	}

	bool FWindow::ShouldClose() const
	{
		return glfwWindowShouldClose(Impl->Window);
	}

	bool FWindow::IsWindowMinimized() const
	{
		return glfwGetWindowAttrib(Impl->Window, GLFW_ICONIFIED);
	}

	void FWindow::Minimize()
	{
		glfwIconifyWindow(Impl->Window);
	}

	void FWindow::Restore()
	{
		glfwRestoreWindow(Impl->Window);
	}

	void FWindow::Maximize()
	{
		glfwMaximizeWindow(Impl->Window);
	}

	void FWindow::Close()
	{
		glfwSetWindowShouldClose(Impl->Window, GLFW_TRUE);
	}

	void FWindow::CancelClose()
	{
		glfwSetWindowShouldClose(Impl->Window, GLFW_FALSE);
	}

	namespace Global
	{
		FWindow* PrimaryWindow = nullptr;
	}

	namespace Windowing
	{
		FWindow* GetPrimaryWindowHandle()
		{
			ASSERT(Global::PrimaryWindow != nullptr);
			return Global::PrimaryWindow;
		}

		FWindow* TryGetPrimaryWindowHandle()
		{
			return Global::PrimaryWindow;
		}

		void SetPrimaryWindowHandle(FWindow* InWindow)
		{
			ASSERT(Global::PrimaryWindow == nullptr);
			Global::PrimaryWindow = InWindow;
		}

		void SetCursorModeForNativeWindow(void* NativeWindow, ECursorMode Mode, bool bRawMotion)
		{
			GLFWwindow* Window = static_cast<GLFWwindow*>(NativeWindow);
			if (Window == nullptr)
			{
				Window = Global::PrimaryWindow ? Global::PrimaryWindow->GetWindow() : nullptr;
			}
			if (Window == nullptr)
			{
				return;
			}

			int Value = GLFW_CURSOR_NORMAL;
			switch (Mode)
			{
			case ECursorMode::Normal:   Value = GLFW_CURSOR_NORMAL;   break;
			case ECursorMode::Hidden:   Value = GLFW_CURSOR_HIDDEN;   break;
			case ECursorMode::Disabled: Value = GLFW_CURSOR_DISABLED; break;
			}
			glfwSetInputMode(Window, GLFW_CURSOR, Value);
			if (glfwRawMouseMotionSupported())
			{
				glfwSetInputMode(Window, GLFW_RAW_MOUSE_MOTION, (bRawMotion && Mode == ECursorMode::Disabled) ? GLFW_TRUE : GLFW_FALSE);
			}
		}

		void* CreateCursorFromImage(FStringView Path, FVector2 Hotspot)
		{
			FWindowIcon Image;
			if (!LoadWindowIcon(Path, Image))
			{
				return nullptr;
			}
			const GLFWimage Pixels = { Image.Width, Image.Height, Image.Pixels.GetData() };
			const int HotspotX = Math::Clamp(static_cast<int>(Hotspot.x * static_cast<float>(Image.Width)), 0, Image.Width - 1);
			const int HotspotY = Math::Clamp(static_cast<int>(Hotspot.y * static_cast<float>(Image.Height)), 0, Image.Height - 1);
			GLFWcursor* Cursor = glfwCreateCursor(&Pixels, HotspotX, HotspotY);
			if (Cursor == nullptr)
			{
				LOG_WARN("Failed to create a cursor from {}", Path);
			}
			return Cursor;
		}

		void* CreateSystemCursor(ESystemCursor Shape)
		{
			if (Shape == ESystemCursor::Hidden)
			{
				uint8 Blank[4] = {};
				const GLFWimage Pixels = { 1, 1, Blank };
				return glfwCreateCursor(&Pixels, 0, 0);
			}
			int GlfwShape = GLFW_ARROW_CURSOR;
			switch (Shape)
			{
			case ESystemCursor::Arrow:                    GlfwShape = GLFW_ARROW_CURSOR;         break;
			case ESystemCursor::TextBeam:                 GlfwShape = GLFW_IBEAM_CURSOR;         break;
			case ESystemCursor::Crosshair:                GlfwShape = GLFW_CROSSHAIR_CURSOR;     break;
			case ESystemCursor::PointingHand:             GlfwShape = GLFW_POINTING_HAND_CURSOR; break;
			case ESystemCursor::ResizeEastWest:           GlfwShape = GLFW_RESIZE_EW_CURSOR;     break;
			case ESystemCursor::ResizeNorthSouth:         GlfwShape = GLFW_RESIZE_NS_CURSOR;     break;
			case ESystemCursor::ResizeNorthWestSouthEast: GlfwShape = GLFW_RESIZE_NWSE_CURSOR;   break;
			case ESystemCursor::ResizeNorthEastSouthWest: GlfwShape = GLFW_RESIZE_NESW_CURSOR;   break;
			case ESystemCursor::ResizeAll:                GlfwShape = GLFW_RESIZE_ALL_CURSOR;    break;
			case ESystemCursor::NotAllowed:               GlfwShape = GLFW_NOT_ALLOWED_CURSOR;   break;
			case ESystemCursor::Hidden:                   break;
			}
			return glfwCreateStandardCursor(GlfwShape);
		}

		void SetCursorForNativeWindow(void* NativeWindow, void* Cursor)
		{
			GLFWwindow* Window = static_cast<GLFWwindow*>(NativeWindow);
			if (Window == nullptr)
			{
				Window = Global::PrimaryWindow ? Global::PrimaryWindow->GetWindow() : nullptr;
			}
			if (Window != nullptr)
			{
				glfwSetCursor(Window, static_cast<GLFWcursor*>(Cursor));
			}
		}

		void MoveCursor(void* NativeWindow, FVector2 To)
		{
			GLFWwindow* Window = static_cast<GLFWwindow*>(NativeWindow);
			if (Window == nullptr)
			{
				Window = Global::PrimaryWindow ? Global::PrimaryWindow->GetWindow() : nullptr;
			}
			if (Window == nullptr || !IsNativeWindowFocused(Window))
			{
				return;
			}
			if (FWindowImpl* Impl = ImplFrom(Window))
			{
				Impl->LastMouseX = std::floor(To.x);
				Impl->LastMouseY = std::floor(To.y);
			}
			glfwSetCursorPos(Window, std::floor(To.x), std::floor(To.y));
		}

		bool IsNativeWindowFocused(void* NativeWindow)
		{
			GLFWwindow* Window = static_cast<GLFWwindow*>(NativeWindow);
			if (Window == nullptr)
			{
				return false;
			}
			return glfwGetWindowAttrib(Window, GLFW_FOCUSED) != 0;
		}

		FString GetClipboardText()
		{
			const char* Text = glfwGetClipboardString(nullptr);
			return Text != nullptr ? FString(Text) : FString();
		}

		void SetClipboardText(const FString& Text)
		{
			glfwSetClipboardString(nullptr, *Text);
		}

		bool LoadWindowIcon(FStringView Path, FWindowIcon& Out)
		{
			if (Path.IsEmpty())
			{
				return false;
			}

			TVector<uint8> Bytes;
			if (!VFS::ReadFile(Bytes, Path) && !Filesystem::ReadFile(Bytes, Path))
			{
				LOG_WARN("Failed to load window icon {}: file could not be read", Path);
				return false;
			}

			int Channels;
			uint8* Pixels = stbi_load_from_memory(Bytes.GetData(), (int)Bytes.Num(), &Out.Width, &Out.Height, &Channels, 4);
			if (Pixels == nullptr)
			{
				LOG_WARN("Failed to load window icon {}: {}", Path, stbi_failure_reason());
				return false;
			}

			Out.Pixels.Reset();
			Out.Pixels.Append(Pixels, Out.Width * Out.Height * 4);
			stbi_image_free(Pixels);
			return true;
		}

		bool ReadGamepad(int32 Index, FRawGamepad& Out)
		{
			const int Joystick = GLFW_JOYSTICK_1 + Index;
			GLFWgamepadstate State;
			if (Joystick > GLFW_JOYSTICK_LAST || !glfwJoystickIsGamepad(Joystick) || !glfwGetGamepadState(Joystick, &State))
			{
				return false;
			}

			static_assert(sizeof(Out.Axes) / sizeof(float) == GLFW_GAMEPAD_AXIS_LAST + 1);
			static_assert(sizeof(Out.Buttons) == GLFW_GAMEPAD_BUTTON_LAST + 1);
			Memory::Memcpy(Out.Axes, State.axes, sizeof(Out.Axes));
			Memory::Memcpy(Out.Buttons, State.buttons, sizeof(Out.Buttons));
			Out.Name = glfwGetGamepadName(Joystick);
			return true;
		}

		void ScanGamepads()
		{
			glfwJoystickPresent(GLFW_JOYSTICK_1);
		}
	}
}
